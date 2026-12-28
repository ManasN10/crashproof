#!/bin/sh
# Fuzz the three file readers side by side, SECONDS each. The corpus and the
# seconds done so far are kept, so a long run can be done in pieces.
set -eu
cd "$(dirname "$0")/.."
seconds=${1:-1200}
mkdir -p build data/fuzz/wal data/fuzz/manifest data/fuzz/sstable
gcc -std=c17 -D_GNU_SOURCE -Iinclude -Isrc -pthread -O1 fuzz/seeds.c src/*.c -o build/fuzz-seeds
rm -f data/fuzz/sstable/000001.sst
build/fuzz-seeds data/fuzz
pids=""
for t in wal manifest sstable; do
  clang -std=c17 -D_GNU_SOURCE -Iinclude -Isrc -pthread -g -O1 \
    -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all "fuzz/fuzz_$t.c" src/*.c -o "build/fuzz-$t"
done
for t in wal manifest sstable; do
  "build/fuzz-$t" -max_total_time="$seconds" -timeout=10 -rss_limit_mb=2048 -max_len=16384 \
    -print_final_stats=1 -artifact_prefix="data/fuzz/$t-" "data/fuzz/$t" >"data/fuzz/$t.log" 2>&1 &
  pids="$pids $!"
done
ok=1
for p in $pids; do wait "$p" || ok=0; done
if [ $ok = 0 ]; then
  tail -n 30 data/fuzz/*.log
  exit 1
fi
python3 - "$seconds" <<'PY'
import json, re, sys
path = "docs/results/fuzz.json"
try:
    total = json.load(open(path))
except FileNotFoundError:
    total = {}
for t in ("wal", "manifest", "sstable"):
    runs = int(re.search(r"number_of_executed_units: (\d+)", open(f"data/fuzz/{t}.log").read()).group(1))
    row = total.setdefault(t, {"seconds": 0, "inputs": 0, "problems": 0})
    row["seconds"] += int(sys.argv[1])
    row["inputs"] += runs
json.dump(total, open(path, "w"), indent=1)
print(json.dumps(total))
PY
