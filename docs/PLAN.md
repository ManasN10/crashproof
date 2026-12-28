# Plan and progress

To resume: run `git status`, then start at the first unchecked box. Long runs
append to `data/runs/<name>.jsonl` and pick up where they stopped when the same
command is run again.

- [x] M0: LazyFS, name-change model, driver, checker, 100-line log. `make gate-m0`
- [x] M1: log, memory table, recovery (built together with M2 and M3)
- [x] M2: sorted files, manifest, folder syncs
- [x] M3: merging, Bloom filters, batches, planted bugs, exact replay
- [ ] M1 to M3 checks: 1,000 cycles each, `make mutants`
- [ ] M4: QEMU image, kill loop, `make vm-torture N=500`
- [ ] M5: group commit benchmark, YCSB mixes, an hour of fuzzing, Valgrind
- [ ] Full run: `make torture N=10000`, plus 2,000 cycles with real threads
- [ ] M6: README, `make release-check`, tag `v1.0.0` after the owner's review

| Milestone | Estimate | Start (UTC) | End (UTC) |
|---|---|---|---|
| M0 | part of 1.5 to 2 hours | Dec 27 23:38 | Dec 27 23:53 |
| M1 to M3 | part of 1.5 to 2 hours | Dec 27 23:53 | |
