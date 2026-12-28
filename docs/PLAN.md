# Plan and progress

To resume: run `git status`, then start at the first unchecked box. Long runs
append to `data/runs/<name>.jsonl` and pick up where they stopped when the same
command is run again.

- [x] M0: LazyFS, name-change model, driver, checker, 100-line log. `make gate-m0`
- [x] M1: log, memory table, recovery (built together with M2 and M3)
- [x] M2: sorted files, manifest, folder syncs
- [x] M3: merging, Bloom filters, batches, planted bugs, exact replay
- [x] Full run: `make torture N=10000`
- [x] M4: `make vm-torture N=500`, then `make vm-mutant-1`, `-2`, `-4` and `-6`
- [x] M5: three rounds of `scripts/fuzz.sh 1200`, then `make bench` on a quiet machine
- [x] 2,000 cycles with real threads (`driver.py run --free --name free`)
- [ ] M6: README numbers, `make release-check`, merge
- [ ] Tag `v1.0.0` after the owner's review

| Milestone | Estimate | Actual (UTC) |
|---|---|---|
| M0 to M5, building | 1.5 to 2 hours | Dec 27 23:38 to Dec 28 00:25, with long runs alongside after 00:16 |
| Unattended runs | 8 to 14 hours | Dec 28 00:25 to 01:36 |
