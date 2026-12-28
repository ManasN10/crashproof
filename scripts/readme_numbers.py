"""Fill the README's measured numbers from docs/results, or with --check, fail
if any of them differ. Numbers sit between <!-- numbers:NAME --> markers."""

import json
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load(name):
    with open(os.path.join(REPO, "docs", "results", name + ".json")) as f:
        return json.load(f)


def top():
    t, vm, m = load("torture"), load("vm"), load("mutants")["mutants"]
    syncs = [x for x in m if x["id"] < 100]
    caught = sum(x["caught"] for x in syncs)
    return (f"- **{t['failed']} confirmed writes lost in {t['cycles_done']:,} crash cycles.** They cut the "
            f"power {t['cuts']:,} times and checked {t['confirmed']:,} confirmed writes.\n"
            f"- **{vm['failed']} lost in {vm['cycles_done']} kills of a whole virtual machine**, with "
            f"{vm['confirmed']:,} confirmed writes.\n"
            f"- **{caught} of {len(syncs)} removed syncs caught**, each within "
            f"{max(x['cycles'] for x in syncs)} cycles, so the harness does find lost writes.")


def runs():
    t, f, vm = load("torture"), load("free"), load("vm")
    out = ["| Run | Cycles | Cycles that broke a rule | First seed |", "|---|---|---|---|"]
    out.append(f"| LazyFS, seeded threads | {t['cycles_done']:,} | {t['failed']} | {t['first_seed']} |")
    out.append(f"| LazyFS, real threads and timers | {f['cycles_done']:,} | {f['failed']} | "
               f"{f['first_seed']} |")
    out.append(f"| Virtual machine kills | {vm['cycles_done']:,} | {vm['failed']} | {vm['first_seed']} |")
    return "\n".join(out)


def bench():
    rows = {(r["mix"], r["writers"], r["mode"]): r for r in load("bench")["rows"]}
    out = ["| Writers | One sync each | Group commit | No sync (not safe) |", "|---|---|---|---|"]
    for w in (1, 8, 32):
        cells = [f"{rows[('W', w, m)]['writes_per_s']:,}" for m in ("single", "group", "nosync")]
        out.append(f"| {w} | " + " | ".join(cells) + " |")
    return "\n".join(out)


def mixes():
    names = {"A": "A: half reads, half updates", "B": "B: 95% reads", "C": "C: reads only",
             "F": "F: read, half then written back"}
    out = ["| YCSB mix, 8 clients | Operations per second |", "|---|---|"]
    out += [f"| {names[r['mix']]} | {r['ops_per_s']:,} |" for r in load("bench")["rows"] if r["mix"] in names]
    return "\n".join(out)


def main():
    path = os.path.join(REPO, "README.md")
    with open(path) as f:
        old = f.read()
    new = old
    for name, make in {"top": top, "runs": runs, "bench": bench, "mixes": mixes}.items():
        block = rf"(<!-- numbers:{name} -->\n).*?(<!-- end -->)"
        text = make() + "\n"
        new, n = re.subn(block, lambda m, text=text: m[1] + text + m[2], new, flags=re.S)
        if n != 1:
            sys.exit(f"README has no single block for {name}")
    if "--check" in sys.argv:
        if new != old:
            sys.exit("README numbers differ from docs/results; run scripts/readme_numbers.py")
        print("README numbers match docs/results")
        return
    with open(path, "w") as f:
        f.write(new)


if __name__ == "__main__":
    main()
