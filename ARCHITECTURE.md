# Crash-Proof Store: architecture

> How `SPEC.md` gets built. If the two disagree, `SPEC.md` wins.

Versions were checked on December 27, 2026. Pin exact versions in the lockfile during setup, and use the newest patch release of the version shown.

## 1. System at a glance

```mermaid
flowchart LR
  W[writers] --> GC[group commit] --> WAL[(log)] --> OK[confirm]
  GC --> MEM[skip list] -->|4 MB| SST[(sorted files)]
  SST --> CP[compaction] --> SST
  MAN[(manifest)] -.lists live files.-> SST
  DRV[driver] --> W
  DRV --> LOG[(sent + confirmed log, other disk)] --> CHK[checker]
  CRASH[LazyFS / VM kill] -.-> WAL & SST & MAN
```

## 2. Tech stack

| Tool | Version | Job, and why this one |
|---|---|---|
| C17, Make | Clang and GCC | The store |
| Linux | Ubuntu LTS, ext4 | `fdatasync`, `O_DIRECT`, `rename` |
| LazyFS | 0.3 | Drops unsynced writes, and can tear writes |
| QEMU | Current | Whole-machine kills |
| Python | 3.13 | Driver, checker, reports |
| AddressSanitizer, Valgrind, libFuzzer | Current | Memory safety |

## 3. Folder tree

```text
crashproof/
  include/crashproof.h
  src/
    wal.c  crc32c.c  memtable.c  sstable.c  bloom.c
    manifest.c  compact.c  recover.c  commit.c  db.c
    io.c                        # every system call goes through here
  tools/cpdb.c                  # get, put, scan, dump-wal, check
  torture/
    driver.py  checker.py  workload.py  lazyfs.toml
    vm/{build_image.sh,kill_loop.sh}  mutants.txt
  tests/  fuzz/{fuzz_wal,fuzz_sstable,fuzz_manifest}.c
  bench/ycsb.c
  lima.yaml
```

Every repo also has `README.md`, `SPEC.md`, `ARCHITECTURE.md`, `Makefile`, `.env.example`, `.github/workflows/ci.yml`, and `docs/` with `PLAN.md`, `DECISIONS.md`, `INCIDENTS.md` and `RESULTS.md`.

## 4. Data and external services

| Source or service | Access | Limits and traps |
|---|---|---|
| Workloads | Generated, following YCSB mixes A, B, C and F | Fixed seeds |
| LazyFS | GitHub, built in the VM | Needs FUSE. Clear its cache to simulate power loss |

## 5. Schemas and interfaces

```c
int  db_open (db_t **out, const char *dir, const db_opts *o);
int  db_put  (db_t *, slice key, slice val);          // returns after the write is durable
int  db_get  (db_t *, slice key, buf *out);           // CP_NOTFOUND if absent
int  db_delete(db_t *, slice key);
int  db_batch(db_t *, const op *ops, size_t n);       // all or nothing
int  db_scan (db_t *, slice from, slice to, scan_cb, void *arg);
int  db_close(db_t *);
```
```text
Log record    crc32c u32 | length u32 | sequence u64 | type u8 | n_ops u32 | ops...
              checksum covers everything after it, including length
Sorted file   data blocks (4 KB, checksummed) | Bloom filter | index | footer + magic
Manifest      version | next_sequence | live files with key ranges | crc32c
Files         000012.wal  000013.sst  MANIFEST  LOCK
```

## 6. Core logic

**Write path.** Append to the log, `fdatasync`, insert into the skip list, confirm. Group commit: the first waiting writer writes for everyone in the queue with one sync.

**New file rule.** Write, `fsync` the file, then `fsync` the directory. A file isn't durable until its name is.

**Flush order.** Sync the sorted file, sync the directory, write the new manifest to a temporary name, sync it, rename, sync the directory. Only then delete the old log.

**Recovery.** Read the manifest, delete files it doesn't list, replay logs in order. Stop at the first bad checksum. If a later log exists after a bad record in an earlier one, refuse to open and report corruption. A torn tail is normal; a hole isn't.

**Sync errors.** If any sync fails, go read-only for good. The kernel may drop the failed pages, so a retry can falsely succeed.

**Checker,** after every crash and reopen:
1. Every confirmed write is present, or a later write to that key is.
2. Every unconfirmed write is entirely present or entirely absent.
3. No key or value appears that was never sent.
4. A second reopen gives the same contents.

**Crash points.** Random times, plus targeted ones: after each call in `io.c`, chosen by counter.

## 7. Environment variables

"Human" means a person must create the value. Everything else has a working default in `.env.example`.

| Variable | Purpose | Who | Where it goes |
|---|---|---|---|
| `CP_DIR` | Database folder | Default `./data` | Shell |
| `CP_SEED` | Torture seed | Random, always printed | Shell |
| `CP_JOBS` | Parallel torture workers | Default `4` | Shell |

## 8. Commands

| Command | What it does |
|---|---|
| `make setup` | VM, compilers, LazyFS, hooks |
| `make verify` | Both compilers, unit tests, sanitizers, 200 crash cycles, two mutants |
| `make demo` | Write, crash, recover and show what survived |
| `make torture N=10000` | Full LazyFS run |
| `make vm-torture N=500` | Virtual-machine kills |
| `make mutants` | One run per removed sync |
| `make replay SEED=...` | Repeat one cycle with a full trace |
| `make bench` | YCSB mixes and group commit |
| `make release-check` | Fresh clone, full verify, README numbers against result files, AI assistance note, secrets scan |
| `make clean-data` | List downloaded and rebuilt data with sizes, then delete it. Results and fixtures stay |

## 9. Testing

- **Unit:** record encoding, every truncation length of a log, skip list order, block search, Bloom false-positive rate.
- **Recovery:** corrupted byte at every position in a small log, manifest and sorted file. Opening either works or reports corruption, never crashes.
- **Mutants:** each sync in `io.c` has a build flag that removes it.

## 10. Failure handling

| What goes wrong | What the system does |
|---|---|
| Disk full | Write fails, nothing is confirmed, reads continue |
| Sync error | Read-only until reopened |
| Second process opens the folder | Refused by the lock file |
| Compaction interrupted | Old files stay live, since the manifest never changed |

## 11. Decisions already made

| Decision | Why | Reconsider when |
|---|---|---|
| All system calls in one file | Makes crash points and mutants possible |  |
| Rewrite the manifest, not append | Simple, and the file is small | Thousands of live files |
| `fdatasync` on the log | Enough for appended data and size, and cheaper than `fsync` |  |

## 12. Cost and limits

$0. A 10,000-cycle run may take several hours; run it overnight. Use a scratch disk image so the laptop's drive isn't worn by syncs.

Downloaded and rebuilt data stays in `data/`, out of git. `make clean-data` frees that space once the results are saved.

## 13. Extension points

New work goes through these, so what already works keeps working.

| To add | Do this | Keep stable |
|---|---|---|
| System call | Add it to `io.c` with a crash point | Nothing else may touch the disk |
| File format | Raise the version in the footer | Old files must still open |
| Torture workload | Add a mix to `workload.py` | The four checker rules |
