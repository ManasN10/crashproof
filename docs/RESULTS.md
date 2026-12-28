# Results

All runs: December 28, 2026, on a cloud Linux machine with 4 CPUs and no KVM, so virtual machines ran
under software emulation. The store's code was at commit `583daf8`, and has not changed since. The
harness was at `6388baf`.

| ID | Target | Measured | Pass | Command and evidence |
|---|---|---|---|---|
| AC1 | 10,000 crash cycles, zero confirmed losses | 10,000 cycles, 0 losses, 862,952 confirmed writes checked, 54,995 power cuts, 1,252 of them during a torn write. Seeds 966349323476 to 966349333475 | Yes | `make torture N=10000`, [torture.json](results/torture.json) |
| AC2 | 500 virtual machine kills, zero confirmed losses | 500 kills, 0 losses, 158,442 confirmed writes checked. Seeds 1 to 500 | Yes | `make vm-torture N=500`, [vm.json](results/vm.json) |
| AC3 | Any one removed sync is caught within 1,000 cycles | All 7 caught, the slowest within 65 cycles | Yes | `make mutants`, [mutants.json](results/mutants.json) |
| AC4 | Unconfirmed writes whole or absent, batches all or nothing | Rules 2 and 3 held in every cycle above. A build that splits batches was caught | Yes | Same files as AC1 and AC3 |
| AC5 | Any failure replays from its seed | 100 seeds of the store and 100 of a broken build, run twice: every trace the same, including all 69 failures | Yes | `make replay-check`, [replay.json](results/replay.json) |
| AC6 | Memory checks and an hour of fuzzing are clean | AddressSanitizer, UndefinedBehaviorSanitizer, ThreadSanitizer and Valgrind clean. One hour per file reader, 0 problems | Yes | `make sanitize valgrind`, `scripts/fuzz.sh 1200` three times, [fuzz.json](results/fuzz.json) |
| AC7 | Group commit measured at 1, 8 and 32 writers | See below | Yes | `make bench`, [bench.json](results/bench.json) |

AC5 covers the seeded runs, which are the ones AC1 counts. Runs with real parallel threads may not
repeat exactly.

## Other runs

- **Real threads and timers:** 2,000 cycles, 0 losses ([free.json](results/free.json)).
- **M0 gate:** the correct 100-line log passed 500 cycles. Without its data sync it lost data
  ([gate-m0.json](results/gate-m0.json)).
- **Removed syncs in virtual machines, 40 kills each:** without the log sync, 39 lost data. Without
  sync 2, 4 or 6, none did, because ext4's journal covers for them ([durability.md](durability.md)).

## Group commit

Writes per second, median of three 3-second runs, 1,000-byte values, nothing else running:

| Writers | One sync each | Group commit | No sync (not safe) |
|---|---|---|---|
| 1 | 10,388 | 9,746 | 176,537 |
| 8 | 7,959 | 20,422 | 86,021 |
| 32 | 7,653 | 42,493 | 87,816 |

The virtual disk syncs in under 0.1 ms, which is fast. On a slower disk, syncs cost more and sharing
them should help more. That was not measured.
