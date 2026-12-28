"""Measure what durability costs and what group commit wins back. Every setting
runs three times in a shuffled order; the table shows the median.

    bench.py [--seconds 3] [--repeats 3]"""

import argparse
import json
import os
import platform
import random
import shutil
import statistics
import subprocess

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIR = os.path.join(os.environ.get("CP_DIR", os.path.join(REPO, "data")), "bench-db")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--seconds", type=float, default=3)
    p.add_argument("--repeats", type=int, default=3)
    p.add_argument("--records", type=int, default=20000)
    a = p.parse_args()
    settings = [("W", w, mode) for w in (1, 8, 32) for mode in ("group", "single", "nosync")]
    settings += [(m, 8, "group") for m in "ABCF"]
    runs = [s for s in settings for _ in range(a.repeats)]
    random.Random(1).shuffle(runs)
    seen = {}
    os.makedirs(os.path.dirname(DIR), exist_ok=True)
    for mix, writers, mode in runs:
        shutil.rmtree(DIR, ignore_errors=True)
        r = subprocess.run([os.path.join(REPO, "build", "ycsb"), DIR, mix, str(writers), mode,
                            str(a.seconds), str(a.records)], capture_output=True, text=True, check=True)
        seen.setdefault((mix, writers, mode), []).append(json.loads(r.stdout))
    shutil.rmtree(DIR, ignore_errors=True)
    rows = []
    for s in settings:
        got = seen[s]
        row = {"mix": s[0], "writers": s[1], "mode": s[2], "runs": len(got)}
        for k in ("ops_per_s", "writes_per_s", "write_p50_us", "write_p99_us"):
            row[k] = round(statistics.median(r[k] for r in got))
        row["ops_per_s_range"] = [min(r["ops_per_s"] for r in got), max(r["ops_per_s"] for r in got)]
        rows.append(row)
        print("{mix} {writers:3} {mode:7} {ops_per_s:>9,} ops/s  p50 {write_p50_us:>7,} us  "
              "p99 {write_p99_us:>7,} us".format(**row))
    out = {"machine": f"{platform.system()} {platform.release()}, {os.cpu_count()} CPUs",
           "records": a.records, "value_bytes": 1000, "seconds": a.seconds, "rows": rows}
    with open(os.path.join(REPO, "docs", "results", "bench.json"), "w") as f:
        json.dump(out, f, indent=1)
        f.write("\n")


if __name__ == "__main__":
    main()
