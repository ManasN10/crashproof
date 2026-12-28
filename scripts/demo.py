"""Write, cut the power, recover, and show what survived. Then do the same with
a build that skips the sync."""

import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, "torture"))
import checker  # noqa: E402
import workload  # noqa: E402
from driver import Machine, read_state, run_worker  # noqa: E402


def show(title, binary):
    txns = [(0, [(False, b"order-%02d" % i, b"paid, receipt %d" % (1000 + i))]) for i in range(20)]
    base = f"/dev/shm/cp-demo-{os.getpid()}"
    m = Machine(base)
    db, plan, state, dump = m.mnt + "/db", base + "/plan", base + "/state", base + "/dump"
    try:
        with open(plan, "wb") as f:
            f.write(workload.encode(1, txns))
        m.boot()
        run_worker(m, [binary, "run", db, plan, state, "--inline"], crash_at=62)
        times = read_state(state, len(txns))[2]
        confirmed = sum(1 for _, c in times if c)
        print(f"\n{title}\n  the store confirmed {confirmed} orders, then the power went out")
        m.power_cut(1)
        m.boot()
        code, err = run_worker(m, [binary, "dump", db, dump, base + "/state2", "--inline"])
        if code:
            print("  reopening failed:", err.strip())
            return
        after = checker.read_dump(dump)
        print(f"  after reopening, {len(after)} orders are there")
        bad = checker.check({}, txns, times, after)
        print(f"  confirmed orders lost: {sum(1 for r, _ in bad if r == 1)}")
    finally:
        m.close()


subprocess.run(["make", "-s", "build/worker", "build/mutant-1"], cwd=REPO, check=True)
show("The store as built", os.path.join(REPO, "build", "worker"))
show("The same store with one sync removed", os.path.join(REPO, "build", "mutant-1"))
