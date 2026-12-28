"""Run crash cycles against the store on LazyFS.

    driver.py run    --bin BIN --cycles N [--seed S] [--jobs J] [--name NAME] [--free]
    driver.py twice  --bin BIN --cycles N    check that seeds repeat exactly
    driver.py replay --bin BIN --seed S [--free]

Each cycle: run writers, kill them at a chosen point, throw away everything no
sync covered (file contents through LazyFS, names through dirstate.py), reopen,
and apply the checker's rules. Results are appended as they finish, so an
interrupted run continues where it stopped.
"""

import argparse
import glob
import json
import multiprocessing
import os
import random
import shutil
import signal
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import checker  # noqa: E402
import workload  # noqa: E402
from dirstate import DirState  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
LAZYFS = os.environ.get("CP_LAZYFS", os.path.join(REPO, "data", "lazyfs"))
SCRATCH = os.environ.get("CP_SCRATCH", "/dev/shm")
CONFIG = open(os.path.join(HERE, "lazyfs.toml")).read()


class HarnessError(Exception):
    """The harness itself went wrong. Never counted as a pass or a loss."""


class Machine:
    """One simulated computer: a LazyFS mount whose power can be cut."""

    def __init__(self, base):
        self.base = base
        self.root, self.mnt = os.path.join(base, "root"), os.path.join(base, "mnt")
        self.fifo, self.logfile = os.path.join(base, "fifo"), os.path.join(base, "lazyfs.log")
        self.proc = None
        shutil.rmtree(base, ignore_errors=True)
        os.makedirs(self.root)
        os.makedirs(self.mnt)
        self.dirs = DirState(self.root)

    def boot(self, torn=None):
        text = CONFIG.replace("@FIFO@", self.fifo).replace("@LOG@", self.logfile)
        if torn:
            text += (f'\n[[injection]]\ntype="torn-op"\nfile="{self.root}/db/{torn["file"]}"\n'
                     f'occurrence={torn["occurrence"]}\nparts={torn["parts"]}\n'
                     f'persist={torn["persist"]}\n')
        conf = os.path.join(self.base, "lazyfs.toml")
        with open(conf, "w") as f:
            f.write(text)
        for p in (self.fifo, self.logfile):
            if os.path.lexists(p):
                os.unlink(p)
        env = dict(os.environ, LD_LIBRARY_PATH=f"{LAZYFS}/libs/libpcache/build")
        before = os.stat(self.mnt).st_dev
        self.proc = subprocess.Popen(
            ["setpriv", "--pdeathsig", "KILL",
             f"{LAZYFS}/lazyfs/build/lazyfs", self.mnt, "--config-path", conf,
             "-o", "modules=subdir", "-o", f"subdir={self.root}", "-s", "-f"],
            env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL)
        for _ in range(5000):
            try:
                if os.stat(self.mnt).st_dev != before:
                    return
            except OSError:
                pass
            if self.proc.poll() is not None:
                break
            time.sleep(0.002)
        raise HarnessError("LazyFS did not mount")

    def died(self):
        """Did a torn write end LazyFS? Its exit can come just after the store sees the error."""
        try:
            self.proc.wait(2)
            return True
        except subprocess.TimeoutExpired:
            return False

    def write_back(self):
        """The kernel happened to write everything out just before the cut."""
        if self.proc.poll() is not None:
            return
        with open(self.fifo, "w") as f:
            f.write("lazyfs::cache-checkpoint\n")
        for _ in range(2000):
            if "checkpoint is done" in open(self.logfile, errors="replace").read():
                return
            time.sleep(0.002)
        raise HarnessError("LazyFS did not finish a checkpoint")

    def unmount(self):
        if self.proc:
            self.proc.kill()
            self.proc.wait()
            self.proc = None
            r = subprocess.run(["fusermount3", "-u", "-z", self.mnt], capture_output=True)
            if os.path.ismount(self.mnt):
                raise HarnessError(f"could not unmount: {r.stderr!r}")

    def power_cut(self, seed):
        self.unmount()
        return self.dirs.power_cut(seed)

    def close(self):
        self.unmount()
        shutil.rmtree(self.base, ignore_errors=True)


def run_worker(m, args, crash_at=0, kill_after=None, crash_rename=0):
    env = dict(os.environ, CP_DIRLOG=m.dirs.log, CP_GRAVE=m.dirs.grave, CP_CRASH_AT=str(crash_at),
               CP_CRASH_RENAME=str(crash_rename))
    err = open(os.path.join(m.base, "stderr"), "w+")
    p = subprocess.Popen(args, env=env, stdin=subprocess.DEVNULL, stdout=err, stderr=err)
    try:
        if kill_after is not None:
            try:
                p.wait(0.004 + kill_after)
            except subprocess.TimeoutExpired:
                p.send_signal(signal.SIGKILL)
        code = p.wait(60)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait()
        raise HarnessError("the store hung for 60 seconds") from None
    err.seek(0)
    return code, err.read()[-400:]


def read_state(path, n):
    data = open(path, "rb").read()
    points, trace, _, _ = struct.unpack_from("<4Q", data)
    return points, trace, [struct.unpack_from("<2Q", data, 32 + 16 * i) for i in range(n)]


def torn_target(torn, names):
    """Name the file to tear: one of the next few the store is about to create."""
    if torn["name"] == "MANIFEST.tmp":
        return dict(torn, file="MANIFEST.tmp")
    newest = max([int(n[:6]) for n in names if n[:6].isdigit()], default=0)
    return dict(torn, file="%06d.%s" % (newest + torn["ahead"], torn["name"]))


def run_cycle(binary, seed, base, toy=False, free=False, verbose=False):
    cycle = workload.make_cycle(seed, toy, free)
    out = {"seed": seed, "ok": True, "threads": cycle["threads"], "traces": [], "killed": 0,
           "confirmed": 0, "in_flight": 0, "names_pending": 0, "names_lost": 0, "torn": 0,
           "cuts": 0}
    m = Machine(base)
    db, dump = os.path.join(m.mnt, "db"), os.path.join(base, "dump")
    plan, state = os.path.join(base, "plan"), os.path.join(base, "state")
    options = cycle["args"] + cycle["sched"]
    before = {}

    def say(*a):
        if verbose:
            print(*a, flush=True)

    def cut(r, extra=0):
        pending, lost = m.power_cut(r["dir_seed"] + extra)
        out["names_pending"] += pending
        out["names_lost"] += lost
        out["cuts"] += 1
        say(f"  power cut: {pending} name changes not synced, {lost} of them lost")

    def fail(rule, message):
        out.update(ok=False, rule=rule, message=message)
        say(f"  RULE {rule} BROKEN: {message}")

    def read_back(crash_at=0):
        fresh_state = os.path.join(base, "state2")
        if os.path.exists(fresh_state):
            os.unlink(fresh_state)
        return run_worker(m, [binary, "dump", db, dump, fresh_state] + options, crash_at)

    try:
        for n, r in enumerate(cycle["rounds"]):
            how = (f"tear a write to a {r['torn']['name']} file" if r["torn"]
                   else f"crash after rename {r['crash_rename']}" if r["crash_rename"]
                   else f"crash at disk call {r['crash_at']}" if r["crash_at"]
                   else f"kill after {r['kill_after'] * 1000:.0f} ms")
            say(f"round {n + 1}: {len(r['txns'])} writes, {cycle['threads']} threads, {how}, "
                f"fault: {r['fault']}")
            with open(plan, "wb") as f:
                f.write(workload.encode(cycle["threads"], r["txns"]))
            if os.path.exists(state):
                os.unlink(state)
            if m.proc is None:
                m.boot(torn_target(r["torn"], m.dirs.names) if r["torn"] else None)
            code, err = run_worker(m, [binary, "run", db, plan, state] + options,
                                   r["crash_at"], r["kill_after"], r["crash_rename"])
            points, trace, times = 0, 0, [(0, 0)] * len(r["txns"])
            if os.path.exists(state) and os.path.getsize(state) >= 32 + 16 * len(times):
                points, trace, times = read_state(state, len(times))
            torn_hit = bool(r["torn"]) and code not in (0, -signal.SIGKILL) and m.died()
            if code not in (0, -signal.SIGKILL) and not torn_hit:
                fail(0, f"the store stopped with code {code}: {err}")
                break
            confirmed = sum(1 for s, c in times if c)
            out["traces"].append(f"{points}:{trace:x}:{confirmed}")
            out["killed"] += code != 0
            out["torn"] += torn_hit
            out["confirmed"] += confirmed
            out["in_flight"] += sum(1 for s, c in times if s and not c)
            say(f"  stopped after {points} disk calls, {confirmed} writes confirmed, "
                f"exit {code}, trace {trace:x}")
            if r["fault"] == "writeback":
                m.write_back()
            if r["fault"] != "process" or m.proc.poll() is not None:
                cut(r)
                m.boot()
            if r["recovery_crash"]:
                code, _ = read_back(r["recovery_crash"])
                say(f"  crashed again during recovery, exit {code}")
                cut(r, 1)
                m.boot()
            code, err = read_back()
            if code and r["torn"] and m.died():
                # A tear armed for this round hit a file that recovery wrote.
                say("  a torn write cut the power during recovery")
                out["torn"] += 1
                cut(r, 4)
                m.boot()
                code, err = read_back()
            if code:
                fail(1 if "corrupt" in err else 0, f"reopening failed with code {code}: {err}")
                break
            after = checker.read_dump(dump, not toy)
            bad = checker.check(before, r["txns"], times, after)
            if bad:
                fail(*bad[0])
                break
            # What recovery showed must itself survive the next cut.
            cut(r, 2)
            m.boot()
            code, err = read_back()
            if code:
                fail(4, f"second reopen failed with code {code}: {err}")
                break
            if checker.read_dump(dump, not toy) != after:
                fail(4, "a second power cut changed the contents")
                break
            cut(r, 3)
            before = after
            say(f"  recovered {len(after)} keys, all rules hold")
    finally:
        m.close()
    return out


def pool_task(job):
    binary, seed, toy, free = job
    base = os.path.join(SCRATCH, f"cp-{os.getppid()}-{os.getpid()}")
    try:
        return run_cycle(binary, seed, base, toy, free)
    except (HarnessError, OSError, ValueError, KeyError) as e:
        return {"seed": seed, "ok": False, "rule": "harness", "message": f"{type(e).__name__}: {e}"}


def clean_up():
    """Remove mounts left by workers that were stopped in the middle of a cycle."""
    for base in glob.glob(os.path.join(SCRATCH, f"cp-{os.getpid()}-*")):
        subprocess.run(["fusermount3", "-u", "-z", os.path.join(base, "mnt")], capture_output=True)
        shutil.rmtree(base, ignore_errors=True)


def cmd_run(a):
    """Exit 0 if every cycle passed, 1 if any rule broke, 3 if the harness failed."""
    folder = os.path.join(REPO, "data", "runs")
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, a.name + ".jsonl")
    if a.fresh and os.path.exists(path):
        os.unlink(path)
    done = {}
    if os.path.exists(path):
        for line in open(path):
            try:
                r = json.loads(line)
            except ValueError:
                continue  # a line cut short when the run was stopped
            if r.get("rule") != "harness":
                done[r["seed"]] = r
        base_seed = min(done) if done else a.seed
    else:
        base_seed = a.seed
    if a.seed is not None and base_seed != a.seed:
        sys.exit(f"{path} used seed {base_seed}; pass --fresh to start again")
    if base_seed is None:
        base_seed = random.SystemRandom().randrange(1 << 40)
    todo = [s for s in range(base_seed, base_seed + a.cycles) if s not in done]
    print(f"{a.name}: seeds {base_seed} to {base_seed + a.cycles - 1}, "
          f"{len(todo)} of {a.cycles} still to run", flush=True)
    start, stop = time.time(), time.time() + a.max_seconds if a.max_seconds else None
    failures = [r for r in done.values() if not r["ok"]]
    with open(path, "a") as f, multiprocessing.Pool(a.jobs) as pool:
        results = pool.imap_unordered(pool_task, [(a.bin, s, a.toy, a.free) for s in todo])
        for n, r in enumerate(results, 1):
            f.write(json.dumps(r) + "\n")
            f.flush()
            if r.get("rule") != "harness":
                done[r["seed"]] = r
            if not r["ok"]:
                failures.append(r)
                if len(failures) <= (1 if a.quiet else 5):
                    print(f"seed {r['seed']}: rule {r['rule']}: {r['message']}", flush=True)
                if a.stop_on_failure:
                    pool.terminate()
                    break
            if n % 500 == 0:
                print(f"  {len(done)} done, {len(failures)} failed, "
                      f"{n / (time.time() - start):.0f} per second", flush=True)
            if stop and time.time() > stop:
                pool.terminate()
                break
    clean_up()
    rows = list(done.values())
    harness = sum(1 for r in failures if r["rule"] == "harness")
    total = {k: sum(r.get(k, 0) for r in rows) for k in
             ("cuts", "killed", "torn", "confirmed", "in_flight", "names_pending", "names_lost")}
    summary = {"name": a.name, "first_seed": base_seed, "cycles_wanted": a.cycles,
               "cycles_done": len(rows), "failed": len(failures) - harness,
               "harness_errors": harness, **total,
               "with_several_writers": sum(1 for r in rows if r.get("threads", 1) > 1),
               "real_threads": a.free}
    if a.out:
        with open(a.out, "w") as f:
            json.dump(summary, f, indent=1)
            f.write("\n")
    print(json.dumps(summary))
    if summary["failed"]:
        return 1
    return 3 if harness or len(rows) < a.cycles else 0


def cmd_replay(a):
    base = os.path.join(SCRATCH, f"cp-replay-{os.getpid()}")
    print(f"seed {a.seed}" + (": real threads, so each try may differ" if a.free else ""))
    for n in range(1, (a.tries if a.free else 1) + 1):
        r = run_cycle(a.bin, a.seed, base, a.toy, a.free, verbose=n == 1)
        if not r["ok"]:
            print(f"try {n}: rule {r['rule']}: {r['message']}")
            return 1
    print("every rule held")
    return 0


def cmd_twice(a):
    """Run each seed twice and compare the trace of every disk call."""
    base_seed = a.seed if a.seed is not None else 1
    jobs = [(a.bin, s, a.toy, False) for s in range(base_seed, base_seed + a.cycles)]
    with multiprocessing.Pool(a.jobs) as pool:
        first, second = pool.map(pool_task, jobs), pool.map(pool_task, jobs)
    differ = [x["seed"] for x, y in zip(first, second, strict=True) if x != y or x.get("rule") == "harness"]
    result = {"seeds": a.cycles, "first_seed": base_seed, "differ": len(differ),
              "failing_seeds": sum(1 for r in first if not r["ok"])}
    print(json.dumps(result), differ[:10])
    if a.out:
        with open(a.out, "w") as f:
            json.dump(result, f, indent=1)
            f.write("\n")
    return 1 if differ else 0


def main():
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)
    for name in ("run", "twice", "replay"):
        s = sub.add_parser(name)
        s.add_argument("--bin", required=True)
        s.add_argument("--toy", action="store_true")
        s.add_argument("--free", action="store_true", help="real parallel threads and timers")
        s.add_argument("--seed", type=int, default=None)
        if name != "replay":
            s.add_argument("--cycles", type=int, required=True)
            s.add_argument("--jobs", type=int, default=int(os.environ.get("CP_JOBS", "4")))
            s.add_argument("--name", default="torture")
            s.add_argument("--fresh", action="store_true")
            s.add_argument("--quiet", action="store_true")
            s.add_argument("--stop-on-failure", action="store_true")
            s.add_argument("--max-seconds", type=float, default=0)
            s.add_argument("--out")
        else:
            s.add_argument("--tries", type=int, default=50)
    a = p.parse_args()
    a.bin = os.path.abspath(a.bin)
    if a.cmd == "replay" and a.seed is None:
        p.error("replay needs --seed")
    sys.exit({"run": cmd_run, "twice": cmd_twice, "replay": cmd_replay}[a.cmd](a))


if __name__ == "__main__":
    main()
