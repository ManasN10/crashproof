"""Everything a crash cycle does, decided by its seed alone."""

import random
import struct


def value(rng, txn, i, size):
    """A value that names the write it came from, so the checker can trace it."""
    head = f"{txn}.{i}:".encode()
    return head + rng.randbytes(max(0, size - len(head)))


def make_txns(rng, first_id, count, threads, keys, max_value, batches):
    """Return [(thread, [(is_delete, key, value)])]. Values are never reused."""
    txns = []
    for t in range(count):
        n = rng.randint(2, 8) if batches and rng.random() < 0.25 else 1
        ops = []
        for i in range(n):
            key = b"k%05d" % int(keys * rng.random() ** 2)
            if rng.random() < 0.15:
                ops.append((True, key, b""))
            else:
                size = int(max_value ** rng.random()) + 8
                ops.append((False, key, value(rng, first_id + t, i, size)))
        txns.append((rng.randrange(threads), ops))
    return txns


def encode(threads, txns):
    out = [struct.pack("<II", threads, len(txns))]
    for thread, ops in txns:
        out.append(struct.pack("<BH", thread, len(ops)))
        for is_delete, key, val in ops:
            out.append(struct.pack("<BHI", is_delete, len(key), len(val)) + key + val)
    return b"".join(out)


def make_cycle(seed, toy=False, free=False):
    """One cycle: a store configuration and 1 to 3 rounds of write, crash, check.

    Normally the store's threads run under the seeded scheduler, so the seed
    fixes everything. A free cycle uses real parallel threads and a timer, which
    covers what the scheduler can't, but may not repeat exactly.
    """
    rng = random.Random(seed)
    inline = rng.random() < 0.3
    threads = rng.choice([1, 1, 2, 4, 8])
    small = rng.random() < 0.5
    cycle = {
        "seed": seed,
        "free": free,
        "threads": threads,
        "args": [] if toy else [
            "--mem", str(rng.choice([2048, 8192, 32768, 262144])),
            "--file", str(rng.choice([4096, 16384, 65536])),
            "--l0", str(rng.choice([2, 3, 4])),
        ] + (["--inline"] if inline else []) + (["--no-group"] if rng.random() < 0.1 else []),
        "sched": [] if free else ["--sched", str(rng.randrange(1, 1 << 40))],
        "rounds": [],
    }
    keys = rng.choice([10, 100, 1000])
    first = 0
    for _ in range(rng.choice([1, 1, 2, 3])):
        count = rng.randint(5, 60 if small else 300)
        txns = make_txns(rng, first, count, threads, keys, rng.choice([50, 400, 3000]), not toy)
        first += count
        r = {"txns": txns, "crash_at": 0, "crash_rename": 0, "kill_after": None, "torn": None}
        how = rng.random()
        if how < 0.15 and not toy:
            # LazyFS writes only some parts of one write, then dies.
            parts = rng.randint(2, 6)
            keep = sorted(rng.sample(range(1, parts + 1), rng.randint(1, parts - 1)))
            name = rng.choice(["wal", "wal", "wal", "sst", "MANIFEST.tmp"])
            r["torn"] = {"name": name, "ahead": rng.choice([1, 1, 2, 2, 3, 4]), "parts": parts,
                         "persist": keep,
                         "occurrence": rng.randint(1, 2 + count // 8) if name == "wal" else 1}
        elif how < 0.35 and not toy:
            # Between a rename and the folder sync after it is where order matters most.
            r["crash_rename"] = rng.randint(1, 8)
        elif not free or how < 0.5:
            r["crash_at"] = (rng.randint(1, 60) if rng.random() < 0.25
                             else rng.randint(1, 40 + count * 6))
        else:
            r["kill_after"] = rng.random() ** 2 * 0.06
        # "process": the store dies but the machine lives on, until the next cut.
        r["fault"] = rng.choices(["power", "writeback", "process"], [70, 15, 15])[0]
        r["recovery_crash"] = rng.randint(1, 40) if rng.random() < 0.3 else 0
        r["dir_seed"] = rng.randrange(1 << 30)
        cycle["rounds"].append(r)
    return cycle
