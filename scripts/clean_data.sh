#!/bin/sh
# List downloaded and rebuilt data with sizes, then delete it. Results stay.
set -eu
cd "$(dirname "$0")/.."
[ -d data ] || { echo "nothing to delete"; exit 0; }
du -sh data/* 2>/dev/null || true
rm -rf data
echo "deleted data/"
