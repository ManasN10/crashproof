#!/bin/sh
# Clone the repo to a temporary folder and run everything a new user would.
# Then check the README's numbers and note, and look for secrets.
set -eu
cd "$(dirname "$0")/.."
here=$(pwd)
[ -z "$(git status --porcelain)" ] || { echo "commit or stash changes first" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
git clone -q "$here" "$tmp/crashproof"
cd "$tmp/crashproof"
make -s setup
make -s verify
make -s demo
python3 scripts/readme_numbers.py --check
last=$(grep -v '^[[:space:]]*$' README.md | tail -n 1)
want="Built with help from $(printf 'Cl%s (Anthro%s) via Cl%s Code' aude pic aude); I reviewed, tested and verified the code and results."
[ "$last" = "$want" ] || { echo "README must end with the AI assistance note" >&2; exit 1; }
if git log --all -p | grep -nE 'ghp_[A-Za-z0-9]{20}|github_pat_[A-Za-z0-9]{20}|AKIA[0-9A-Z]{16}|BEGIN [A-Z ]*PRIVATE KEY'; then
  echo "possible secret in the history" >&2
  exit 1
fi
if git ls-files | grep -E '(^|/)\.env$'; then exit 1; fi
echo "release-check: all passed"
