# What the store promises, and the code that keeps each promise

The promise: once `db_put`, `db_delete` or `db_batch` returns `CP_OK`, that write survives a crash of
the process, the kernel or the power, on a disk that honors flushes. A disk that says "flushed" when
it isn't can break any of this.

## The syncs

Each one was removed in turn, and the crash harness caught every removal (`docs/results/mutants.json`).

| Id | Sync | Where | Without it |
|---|---|---|---|
| 1 | Log data, before confirming | `append` in `src/commit.c` | Confirmed writes sit in memory and vanish |
| 2 | Folder, after creating a log | `new_log` in `src/db.c` | The new log's name can vanish, with every write in it |
| 3 | Sorted file contents | `sst_finish` in `src/sstable.c` | The manifest lists a file with holes |
| 4 | Folder, after creating sorted files | `sync_new_names` in `src/compact.c` | The manifest lists a file that isn't there |
| 5 | New manifest, before the rename | `manifest_write` in `src/manifest.c` | The rename can put an empty manifest in place |
| 6 | Folder, after the rename | `manifest_write` in `src/manifest.c` | The old manifest can come back after its logs were deleted |
| 7 | Parent folder, on open | `db_open` in `src/db.c` | The whole database folder can vanish |

## The promises

| Promise | How it is kept | Code |
|---|---|---|
| A confirmed write is on disk | The log is synced before anyone is told, and before readers can see it | `commit` in `src/commit.c` |
| An unconfirmed write is whole or absent | Each log record has a checksum over everything after it, length included | `wal_decode` in `src/wal.c` |
| A batch is all or nothing | A batch is one record, with one checksum. Readers see it only once all of it is in memory | `wal_encode`; `visible_seq` in `src/commit.c` |
| Old files outlive their replacements | New files, their names, then the manifest are synced before anything is deleted | `flush` and `compact` in `src/compact.c` |
| What recovery shows stays true | Opening deletes nothing until it has synced a new manifest, because a visible rename may not be on disk yet | `recover` in `src/recover.c` |
| Damage is reported, not hidden | Every block, index, filter, manifest and log record is checked. Sequence numbers must have no gaps | `wal_replay`, `sst_open`, `manifest_decode` |
| A failed sync ends all writing | The kernel may drop the pages after a failed sync, so trying again can falsely succeed | `go_read_only` in `src/db.c` |
| A full disk confirms nothing | The partial log record is cut off. If that fails too, the store becomes read-only | `append` in `src/commit.c` |

## A torn tail or a hole?

A crash can leave the end of the last log half written. That is normal, and those writes were never
confirmed. Damage anywhere else is not normal. Two rules tell them apart:

- A new log starts only when the one before it is complete. A damaged log with a later log behind it is corruption.
- The first record of each synced group is marked. A group starts only after the one before it is on
  disk. Damage with an intact later group behind it is corruption.

One case can't be told apart: damage inside the very last synced group looks the same as a torn write.
Those writes would be dropped without a report.

## What each test can and can't show

| Test | Loses | Doesn't model |
|---|---|---|
| LazyFS | File contents that were never synced, and parts of a single write | Names, renames and removals |
| `torture/dirstate.py` | Any subset of name changes no folder sync covered | A real file system. It is stricter than ext4 |
| Killing a virtual machine | The guest's memory, and new disk blocks it had not flushed | A drive that loses its own cache |

**ext4 hides missing folder syncs.** Syncing a file on ext4 also commits the journal, and the journal
holds the pending name changes. In virtual machines, builds without sync 2, 4 or 6 lost nothing in
40 kills each (`docs/results/vm-mutant-*.json`). Those syncs still matter, because POSIX doesn't promise what ext4
does. Only the model in `dirstate.py` shows what they are for.
