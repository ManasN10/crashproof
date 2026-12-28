# Incidents

Real failures met while building, and what now catches each one.

1. **Failures did not replay.** The planted `batch-split` bug was caught at seed 277, but replaying
   that seed passed 50 times out of 50. With several threads, the crash landed somewhere else each
   time. Test builds now run threads under a scheduler driven by the seed (`torture/sched.c`), and
   `make replay-check` runs seeds twice and compares every disk call.
2. **A false alarm from the harness.** Seed 20043 reported that reopening failed. The torn write
   armed for the crash had not fired yet, and hit a file that recovery was writing. The harness now
   treats that as one more power cut, during recovery, and checks the store after it. Two more false
   alarms came in the first full run: the store saw the error a moment before LazyFS had finished
   exiting, so the driver blamed the store. It now waits for LazyFS. That run was started again from
   zero with new seeds.
3. **A confirmed write could be invisible for a moment.** GitHub's test run failed once in the thread
   test; hundreds of local runs did not. The skip list search stopped at the right entry but then
   loaded the link to it a second time. If another thread had just added an entry there, the search
   returned that one and reported "not found". Nothing on disk was wrong. Fixed in `memtable.c`, and
   `test_memtable_race` fails at once on the old code.
4. **Stopped runs left mounts behind.** Ending a run early left its LazyFS processes alive, about
   80 MB each. After 141 of them, a fuzz run was killed for lack of memory. Each LazyFS now ends with
   its worker, and the driver removes leftover mounts.
