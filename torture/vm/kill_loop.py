"""Kill whole virtual machines while they write, then check what their disks hold.

    kill_loop.py --cycles N [--jobs J] [--seed S] [--worker FILE] [--out FILE]

The guest has its own kernel, page cache and ext4 file system, so this covers
what LazyFS only models. Killing QEMU loses the guest's memory, and with a
qcow2 disk also any new blocks the guest had not flushed. The disk is then
mounted on the host, which replays the ext4 journal, and the store is reopened.
"""

import argparse
import json
import multiprocessing
import os
import random
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import checker  # noqa: E402
import workload  # noqa: E402

REPO = os.path.dirname(os.path.dirname(HERE))
VM = os.path.join(REPO, "data", "vm")
SCRATCH = os.environ.get("CP_SCRATCH", "/dev/shm")


class HarnessError(Exception):
    pass


def make_plan(seed):
    rng = random.Random(seed)
    threads = rng.choice([1, 2, 4, 8])
    args = ["--mem", str(rng.choice([2048, 8192, 32768, 262144])),
            "--file", str(rng.choice([4096, 16384, 65536])), "--l0", str(rng.choice([2, 3, 4]))]
    txns = workload.make_txns(rng, 0, 20000, threads, rng.choice([10, 100, 1000]),
                              rng.choice([50, 400, 3000]), True)
    return threads, args, txns, rng.random()


def read_port(path, n):
    """Turn the stream of S<i> and C<i> lines into (sent, confirmed) tickets."""
    with open(path, "rb") as f:
        text = f.read()
    text = text[:text.rfind(b"\n") + 1].decode(errors="replace")
    times = [[0, 0] for _ in range(n)]
    ended = None
    for at, line in enumerate(text.splitlines(), 1):
        m = re.fullmatch(r"([SC])(\d+)", line)
        if m:
            times[int(m[2])][m[1] == "C"] = at
        elif line.startswith("exit"):
            ended = line
    return times, ended


def sh(*args):
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        raise HarnessError(f"{' '.join(args)}: {r.stderr.strip()}")


def run_cycle(seed, initrd, base):
    threads, args, txns, when = make_plan(seed)
    shutil.rmtree(base, ignore_errors=True)
    os.makedirs(base)
    port, disk, planfile = base + "/port", base + "/disk.qcow2", base + "/plan"
    shutil.copy(os.path.join(VM, "empty.qcow2"), disk)
    plan = workload.encode(threads, txns)
    head = f"{len(plan)}\n{' '.join(args)}\n".encode().ljust(4096, b"\n")
    with open(planfile, "wb") as f:
        f.write((head + plan).ljust((len(plan) + 4096 + 511) // 512 * 512, b"\0"))
    console = open(base + "/console", "wb")
    vm = subprocess.Popen(
        ["qemu-system-x86_64", "-M", "q35", "-accel", "kvm", "-accel", "tcg", "-m", "192",
         "-smp", "1", "-kernel", VM + "/vmlinuz", "-initrd", initrd, "-append",
         "console=ttyS0 quiet panic=-1 mitigations=off nokaslr tsc=unstable", "-nographic",
         "-nodefaults", "-serial", "stdio", "-drive", f"file={disk},if=virtio,format=qcow2",
         "-drive", f"file={planfile},if=virtio,format=raw,readonly=on", "-device", "virtio-serial",
         "-chardev", f"file,id=p,path={port}", "-device", "virtserialport,chardev=p,name=log"],
        stdin=subprocess.DEVNULL, stdout=console, stderr=console)
    try:
        # Start the clock at the first line from the store, so boot time doesn't matter.
        deadline = time.time() + 120
        while not (os.path.exists(port) and os.path.getsize(port) > 3):
            if vm.poll() is not None or time.time() > deadline:
                with open(base + "/console", errors="replace") as f:
                    raise HarnessError("the guest did not start: " + f.read()[-300:])
            time.sleep(0.01)
        time.sleep(0.02 + when * when * 2.5)
    finally:
        vm.kill()
        vm.wait()
        console.close()
    times, ended = read_port(port, len(txns))
    out = {"seed": seed, "ok": True, "confirmed": sum(1 for _, c in times if c),
           "in_flight": sum(1 for s, c in times if s and not c)}
    if ended and ended != "exit 0":
        with open(base + "/console", errors="replace") as f:
            return dict(out, ok=False, rule=0, message=f"the store stopped: {ended}: {f.read()[-300:]}")
    # A sent line can still be in the guest's queue when it dies, so treat the
    # next write of each thread as possibly sent.
    waiting = set(range(threads))
    for i, (thread, _) in enumerate(txns):
        if thread in waiting and not times[i][0]:
            times[i][0] = 1 << 60
            waiting.discard(thread)
    raw, mnt, dump = base + "/disk.raw", base + "/mnt", base + "/dump"
    os.mkdir(mnt)
    sh("qemu-img", "convert", "-O", "raw", disk, raw)
    sh("mount", "-o", "loop", raw, mnt)
    try:
        worker = os.path.join(REPO, "build", "worker")
        for n in (1, 2):
            r = subprocess.run([worker, "dump", mnt + "/db", f"{dump}{n}", base + f"/state{n}", *args],
                               capture_output=True, text=True, timeout=60)
            if r.returncode:
                return dict(out, ok=False, rule=1, message=f"reopening failed: {r.stderr.strip()}")
    finally:
        sh("umount", mnt)
    after = checker.read_dump(dump + "1")
    bad = checker.check({}, txns, times, after)
    if not bad and checker.read_dump(dump + "2") != after:
        bad = [(4, "a second reopen changed the contents")]
    if bad:
        out.update(ok=False, rule=bad[0][0], message=bad[0][1])
    return dict(out, keys=len(after))


def task(job):
    seed, initrd = job
    base = os.path.join(SCRATCH, f"cp-vm-{os.getpid()}")
    try:
        return run_cycle(seed, initrd, base)
    except (HarnessError, OSError, ValueError, subprocess.TimeoutExpired) as e:
        return {"seed": seed, "ok": False, "rule": "harness", "message": str(e)}
    finally:
        shutil.rmtree(base, ignore_errors=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cycles", type=int, required=True)
    p.add_argument("--jobs", type=int, default=4)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--name", default="vm")
    p.add_argument("--initrd", default=os.path.join(VM, "initrd.gz"))
    p.add_argument("--fresh", action="store_true")
    p.add_argument("--max-seconds", type=float, default=0)
    p.add_argument("--out")
    a = p.parse_args()
    if os.geteuid() != 0:
        sys.exit("This needs root, to mount the guests' disks. Try: sudo make vm-torture")
    path = os.path.join(REPO, "data", "runs", a.name + ".jsonl")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if a.fresh and os.path.exists(path):
        os.unlink(path)
    done = {}
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                r = json.loads(line) if line.endswith("\n") else {"rule": "harness"}
                if r.get("rule") != "harness":
                    done[r["seed"]] = r
    todo = [(s, a.initrd) for s in range(a.seed, a.seed + a.cycles) if s not in done]
    print(f"{a.name}: {len(todo)} of {a.cycles} still to run", flush=True)
    start, harness = time.time(), 0
    with open(path, "a") as f, multiprocessing.Pool(a.jobs) as pool:
        for n, r in enumerate(pool.imap_unordered(task, todo), 1):
            f.write(json.dumps(r) + "\n")
            f.flush()
            if r.get("rule") == "harness":
                harness += 1
            else:
                done[r["seed"]] = r
            if not r["ok"]:
                print(f"seed {r['seed']}: rule {r['rule']}: {r['message']}", flush=True)
            if n % 50 == 0:
                print(f"  {len(done)} done, {(time.time() - start) / n:.1f} s each", flush=True)
            if a.max_seconds and time.time() - start > a.max_seconds:
                pool.terminate()
                break
    rows = list(done.values())
    summary = {"first_seed": a.seed, "cycles_wanted": a.cycles, "cycles_done": len(rows),
               "failed": sum(1 for r in rows if not r["ok"]), "harness_errors": harness,
               "confirmed": sum(r["confirmed"] for r in rows),
               "in_flight": sum(r["in_flight"] for r in rows)}
    print(json.dumps(summary))
    if a.out:
        with open(a.out, "w") as f:
            json.dump(summary, f, indent=1)
            f.write("\n")
    if summary["failed"]:
        sys.exit(1)
    sys.exit(3 if len(rows) < a.cycles else 0)


if __name__ == "__main__":
    main()
