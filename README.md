# Crash-Proof Store

**Can it be shown, not claimed, that a database never loses a write it confirmed?** For a small one,
over a stated number of crashes, yes. This is a key-value store in C, and a harness that cuts its
power thousands of times and checks every confirmed write.

<!-- numbers:top -->
- **0 confirmed writes lost in 10,000 crash cycles.** They cut the power 54,995 times and checked 862,952 confirmed writes.
- **0 lost in 500 kills of a whole virtual machine**, with 158,442 confirmed writes.
- **7 of 7 removed syncs caught**, each within 65 cycles, so the harness does find lost writes.
<!-- end -->

The promise: once a write is confirmed, it survives a crash of the process, the kernel or the power,
on a disk that honors flushes.

```mermaid
flowchart LR
  W[writers] --> GC[group commit] --> WAL[(log)] -->|synced| OK[confirm]
  GC --> MEM[memory table] -->|4 MB| SST[(sorted files)]
  SST --> CP[merge] --> SST
  MAN[(manifest)] -.lists live files.-> SST
  CUT[power cut] -.-> WAL & SST & MAN
  WAL & SST & MAN --> REOPEN[reopen] --> CHK{checker: is every confirmed write there?}
```

## Run it

On Linux (Ubuntu 24.04). On a Mac, start the machine in `lima.yaml` first.

```sh
make setup    # compilers, LazyFS, QEMU
make demo     # write, cut the power, recover, show what survived
make verify   # both compilers, unit tests, sanitizers, 200 crash cycles
```

`make torture N=10000` and `sudo make vm-torture N=500` repeat the full runs. `make replay SEED=...`
repeats one cycle with a full trace. `build/cpdb` is a command-line tool for the store.

## How sure is this?

<!-- numbers:runs -->
| Run | Cycles | Cycles that broke a rule | First seed |
|---|---|---|---|
| LazyFS, seeded threads | 10,000 | 0 | 966349323476 |
| LazyFS, real threads and timers | 2,000 | 0 | 100000 |
| Virtual machine kills | 500 | 0 | 1 |
<!-- end -->

Each cycle runs writers, kills them at a chosen disk call, throws away what was never synced, reopens
the store, and applies four rules. Confirmed writes are present. Unconfirmed ones are whole or absent.
Nothing appears that was never sent. A second power cut changes nothing. Some cycles also tear a write
in half or crash again during recovery.

**The harness is tested too.** Each of the store's syncs was removed, one at a time, and each removal
was caught. So were four other planted mistakes, such as confirming too early. See
[docs/results/mutants.json](docs/results/mutants.json).

**What this doesn't show.** It is evidence, not proof, and it covers these crashes only. A drive that
lies about flushing can still lose data. In virtual machines, ext4 hid the missing folder syncs, so
those rest on a model of lost file names, not on a real file system. Damage inside the last synced
group of the log looks the same as a torn write. Details are in [docs/durability.md](docs/durability.md).

## What does durability cost?

Writes per second, 1,000-byte values, median of three runs:

<!-- numbers:bench -->
| Writers | One sync each | Group commit | No sync (not safe) |
|---|---|---|---|
| 1 | 10,388 | 9,746 | 176,537 |
| 8 | 7,959 | 20,422 | 86,021 |
| 32 | 7,653 | 42,493 | 87,816 |
<!-- end -->

With one writer there is nobody to share a sync with, so group commit can't help. These ran in a cloud
machine, whose virtual disk may flush faster than a real drive.

<!-- numbers:mixes -->
| YCSB mix, 8 clients | Operations per second |
|---|---|
| A: half reads, half updates | 45,908 |
| B: 95% reads | 377,933 |
| C: reads only | 1,303,388 |
| F: read, half then written back | 42,770 |
<!-- end -->

## What went wrong

- **Failures did not replay.** A planted bug was caught, but its seed then passed 50 times in a row,
  because threads ran in a different order each time. Test builds now run threads under a scheduler
  driven by the seed.
- **A confirmed write could be invisible for a moment.** A search in the memory table loaded one link
  twice, and another thread could change it in between. One test run on GitHub caught it after hundreds
  of local runs had not.
- **The harness raised a false alarm.** A torn write meant for the crash hit a file that recovery was
  writing instead.

More in [docs/INCIDENTS.md](docs/INCIDENTS.md).

## What could come next

Transactions over several reads and writes, compressed blocks, and a network server.

## Sources

- [LazyFS](https://github.com/dsrhaslab/lazyfs), and Ramos et al., "When Amnesia Strikes", VLDB 2024
- Pillai et al., "All File Systems Are Not Created Equal", OSDI 2014
- Rebello et al., "Can Applications Recover from fsync Failures?", USENIX ATC 2020
- Cooper et al., "Benchmarking Cloud Serving Systems with YCSB", SoCC 2010

## AI assistance

Built with help from Claude (Anthropic) via Claude Code; I reviewed, tested and verified the code and results.
