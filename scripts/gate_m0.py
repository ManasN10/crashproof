"""M0's gate: the harness must pass a correct 100-line log for 500 cycles, and
must catch that log once each of its syncs is removed."""

import json
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAMES = {0: "correct", 1: "no data sync", 2: "no folder sync", 3: "no sync before rename",
         7: "no parent folder sync"}
rows, good = [], True
for m, name in NAMES.items():
    out = os.path.join(REPO, "data", f"toy-{m}.json")
    subprocess.run([sys.executable, "torture/driver.py", "run", "--bin", f"build/toy-{m}", "--toy",
                    "--cycles", "500" if m == 0 else "100", "--seed", "1000", "--fresh", "--quiet",
                    "--name", f"toy-{m}", "--out", out], cwd=REPO, stdout=subprocess.DEVNULL, check=False)
    with open(out) as f:
        r = json.load(f)
    good &= r["harness_errors"] == 0 and (r["failed"] == 0) == (m == 0)
    rows.append({"build": name, "cycles": r["cycles_done"], "cycles_that_lost_data": r["failed"]})
    print(f"{name:24} {r['failed']:4} of {r['cycles_done']} cycles lost data")
with open(os.path.join(REPO, "docs", "results", "gate-m0.json"), "w") as f:
    json.dump(rows, f, indent=1)
    f.write("\n")
sys.exit(0 if good else 1)
