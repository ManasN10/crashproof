# Incidents

Real failures met while building, and what now catches each one.

1. **Failures did not replay.** The planted `batch-split` bug was caught at seed 277, but replaying
   that seed passed 50 times out of 50. With several threads, the crash landed somewhere else each
   time. Test builds now run threads under a scheduler driven by the seed (`torture/sched.c`), and
   `make replay-check` runs seeds twice and compares every disk call.
2. **A false alarm from the harness.** Seed 20043 reported that reopening failed. The torn write
   armed for the crash had not fired yet, and hit a file that recovery was writing. The harness now
   treats that as one more power cut, during recovery, and checks the store after it.
