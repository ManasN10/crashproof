# Crash-Proof Store: spec

> A key-value database in C that never loses a confirmed write, proven by simulating power loss thousands of times.

**Project 16 of 30** · Systems · Repo: `crashproof` · Spec version 3, December 27, 2026

This file is the single source of truth for what to build and what "done" means. How it's built is in `ARCHITECTURE.md`.

## 1. Overview

When a database says "saved", the data should survive pulling the plug a millisecond later. Many programs get this wrong because the operating system quietly holds writes in memory. This project builds a small storage engine and then attacks it: thousands of simulated power cuts at random moments, each checked for lost data.

**The question:** can it be shown, not claimed, that no confirmed write is ever lost?

**Output:** a small store, a crash harness, and a record of every crash cycle that can be replayed.

**Audience:** systems, database and infrastructure recruiters. The proof is the project.

## 2. Goals

- **G1.** Confirm a write only when it's truly on disk.
- **G2.** Recover to a correct state after a crash at any point.
- **G3.** Prove it with faults that really drop unsynced data.
- **G4.** Prove the harness works by planting bugs it must catch.
- **G5.** Measure what durability costs, and what group commit wins back.

## 3. Non-goals

- Networking, SQL or replication.
- Full transactions. Atomic batches are enough.
- Disk hardware that lies about flushing.
- Beating RocksDB.

## 4. Deliverables

1. C library with a small public API and a command-line tool.
2. Crash harness: LazyFS cycles, virtual-machine kills, checker, seeds.
3. Results table for all three proofs.
4. Performance report with YCSB-style workloads.
5. `docs/durability.md`: each promise and the exact code that keeps it.

## 5. Acceptance criteria

The project is done when every row is true, with evidence in `docs/RESULTS.md`. Thresholds are targets to test against, not results. If one is missed, publish the measured value and the reason.

| ID | Must be true | How it is checked | Type |
|---|---|---|---|
| AC1 | 10,000 crash cycles with unsynced data dropped show zero confirmed losses | `make torture N=10000` | Build |
| AC2 | 500 cycles that kill a whole virtual machine show zero confirmed losses | `make vm-torture N=500` | Build |
| AC3 | Removing any one sync on purpose is caught within 1,000 cycles | `make mutants`, one build per removed sync | Build |
| AC4 | Unconfirmed writes are whole or absent, and batches are all or nothing | Checker rules 2 and 3 | Build |
| AC5 | Any failure replays from its seed | `make replay SEED=...` | Build |
| AC6 | Memory checks and an hour of fuzzing on the file readers are clean | Sanitizer, Valgrind and libFuzzer logs | Build |
| AC7 | Group commit's effect on throughput is measured | Benchmark at 1, 8 and 32 writers | Build |

## 6. Build plan

**Build this as fast as quality allows.** There's no deadline and no padding. It's ready when the rows in section 5 are met, whether that takes 30 minutes or two days, and nothing in section 5 gets cut to save time.

| Part | Estimate |
|---|---|
| Building, including tests and fixes | 1.5 to 2 hours |
| Runs unattended | 8 to 14 hours: 10,000 crash cycles and 500 machine kills |
| Owner's time | 10 minutes: reading the results |
| Ready to publish | Next day |

These are estimates made before building. They leave out pauses for usage limits. Building and unattended runs overlap. Actual times go in `docs/PLAN.md`.

**Fastest order:** build the crash harness before the database. After that, crash cycles run in the background against every finished version.

| ID | Milestone | Work | Done when |
|---|---|---|---|
| M0 | Harness first | A 100-line append-only log, LazyFS, driver and checker | The correct log passes 500 cycles, and a version without `fdatasync` fails |
| M1 | Log and memory table | Checksums, recovery, get, put, delete | 1,000 cycles pass |
| M2 | Sorted files | Flush, manifest, directory syncs, reads across files | 1,000 cycles pass with frequent flushes |
| M3 | Compaction and batches | Background merge, Bloom filters, atomic batches, mutants | AC1, AC3, AC4 and AC5 pass |
| M4 | Virtual-machine kills | QEMU image, kill script | AC2 passes |
| M5 | Performance | Group commit, YCSB mixes, report | AC6 and AC7 pass |
| M6 | **Publish** | README, final check from a fresh clone, tag `v1.0.0` | Every Build row has evidence, `make release-check` passes, and the owner makes the repo public |

**M0 is a gate.** M0 is the most important step. If the harness can't catch a missing sync in a tiny log, nothing it says later counts. Don't write the database until it does.

## 7. Rules for data and claims

- State the promise exactly: confirmed writes survive a crash of the process, the kernel or the power, on a disk that honors flushes.
- Publish the number of cycles, the settings and the seed range. Never write "can't lose data".
- If a loss is found, keep the seed and write it up. It's the best part of the project.

## 8. Changes from the original plan

| Plan said | Now | Why |
|---|---|---|
| Build the store, then the harness | Harness first | A harness that has never caught a bug proves nothing |
| LazyFS drops unsynced data | Also list what LazyFS doesn't model | It drops file contents, not unsynced directory entries. Renames and new file names need the virtual-machine test |
| Remove one sync | Remove each sync, one at a time | Every sync should earn its place |

## 9. Decisions open to the owner

None blocking. The harness needs Linux. On a Mac it runs in a VM, and QEMU guests run on macOS directly.

## 10. Later versions

The project is complete without these. Each can be added at any time, in any order. `ARCHITECTURE.md` section 13 shows where each kind of change goes.

| Feature | What it adds | Where it plugs in |
|---|---|---|
| Transactions | Several reads and writes as one unit | Sequence numbers already give a point-in-time view |
| Compression | Smaller files | New block type; the footer has a version |
| Network server | Use it from other programs | New app on the public API |
