"""Build the store once per planted bug and count the cycles until it is caught.

    mutants.py [--limit 1000] [--only ID,ID] [--out FILE]
"""

import argparse
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)


def load():
    for line in open(os.path.join(HERE, "mutants.txt")):
        if line.strip() and not line.startswith("#"):
            ident, name, what = line.split(None, 2)
            yield int(ident), name, what.strip()


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--limit", type=int, default=1000)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--only", default="")
    p.add_argument("--out")
    a = p.parse_args()
    only = {int(x) for x in a.only.split(",") if x}
    rows, missed = [], 0
    for ident, name, what in load():
        if only and ident not in only:
            continue
        subprocess.run(["make", "-s", f"build/mutant-{ident}"], cwd=REPO, check=True)
        run = f"mutant-{ident}"
        subprocess.run([sys.executable, os.path.join(HERE, "driver.py"), "run", "--bin",
                        os.path.join(REPO, "build", run), "--cycles", str(a.limit),
                        "--seed", str(a.seed), "--name", run, "--fresh", "--quiet",
                        "--stop-on-failure"], stdout=subprocess.DEVNULL, check=False)
        results = [json.loads(ln) for ln in open(os.path.join(REPO, "data", "runs", run + ".jsonl"))]
        broke = [r for r in results if not r["ok"] and r["rule"] != "harness"]
        hit = broke[0] if broke else None
        rows.append({"id": ident, "name": name, "what": what, "caught": bool(hit),
                     "cycles": len(results), "seed": hit and hit["seed"],
                     "rule": hit and hit["rule"], "message": hit and hit["message"].strip()})
        missed += not hit
        print(f"{ident:4} {name:14} " + (f"caught after {len(results)} cycles, seed {hit['seed']}, "
                                         f"rule {hit['rule']}" if hit else
                                         f"NOT CAUGHT in {len(results)} cycles"), flush=True)
    if a.out:
        with open(a.out, "w") as f:
            json.dump({"limit": a.limit, "first_seed": a.seed, "mutants": rows}, f, indent=1)
            f.write("\n")
    return 1 if missed else 0


if __name__ == "__main__":
    sys.exit(main())
