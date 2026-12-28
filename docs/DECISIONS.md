# Decisions

| Decision | Why | How to undo |
|---|---|---|
| A power cut kills LazyFS and mounts it again, instead of clearing its cache | Its cache lives in its own memory, so killing it drops the same data, and no state is left over between cuts | Send `lazyfs::clear-cache` in `driver.py` |
| `torture/dirstate.py` models lost names, renames and removals | LazyFS passes these straight through, so without this no missing folder sync could be caught | Skip `power_cut` in `dirstate.py` |
| Any subset of unsynced name changes may be lost | POSIX promises no order. ext4 and XFS are kinder | Use only the `prefix` mode |
| LazyFS keeps its files on a RAM disk | The faults come from LazyFS and the model, not the drive, and it avoids wearing one out | Set `CP_SCRATCH` to a folder on a drive |
| Test builds can run threads under a seeded scheduler | A crash with several writers must replay from its seed | Pass `--free` for real threads |
| Opening always writes a new manifest and starts a new log | A torn log tail is retired at once, so a later log behind a torn one can only mean corruption | None planned |
| Nothing is deleted on open until that manifest is synced | The last process may have been killed between a rename and its folder sync. What is visible is not proof of what is on disk | None planned |
| The top bit of a log record's type marks the start of a synced group | It tells a torn tail from damage to data that was already confirmed | Would need a new log version |
| The manifest also stores the next file number and the oldest log still needed | Recovery needs both | Would need a new manifest version |
| Milestones M1 to M3 were built as one piece | The harness was ready first, so each layer could be tested by changing only the settings | None needed |
| One background thread does both flushing and merging | Only one thread ever writes the manifest | Add a second thread and a manifest lock |
