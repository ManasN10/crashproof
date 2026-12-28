"""The four rules a store must satisfy after a crash. Nothing here knows how
the store works: it sees what was sent, what was confirmed, and what came back.

A write is (txn, value or None, sent, confirmed). Times are tickets from one
counter. An unconfirmed write has confirmed = INF: it may land at any time
after it was sent, or never.
"""

import struct

INF = float("inf")


def read_dump(path, ordered=True):
    data = open(path, "rb").read()
    out, at, last = {}, 0, None
    while at < len(data):
        klen, vlen = struct.unpack_from("<II", data, at)
        at += 8
        key = data[at:at + klen]
        if key in out or (ordered and last is not None and key <= last):
            raise ValueError(f"scan out of order at {key!r}")
        out[key] = data[at + klen:at + klen + vlen]
        at += klen + vlen
        last = key
    return out


def writes_by_key(before, txns, times):
    """Every write that could explain a key, starting from what was there before."""
    by_key = {k: [(-1, v, 0, 0)] for k, v in before.items()}
    for i, (_, ops) in enumerate(txns):
        sent, confirmed = times[i]
        if not sent:
            continue
        for is_delete, key, val in {k: (d, k, v) for d, k, v in ops}.values():
            w = (i, None if is_delete else val, sent, confirmed or INF)
            by_key.setdefault(key, [(-1, None, 0, 0)]).append(w)
    return by_key


def explained(writes, seen):
    """Could `seen` be the last write? Not if a confirmed write came entirely later."""
    newest_start = max((s for _, _, s, c in writes if c != INF), default=0)
    return any(v == seen and c >= newest_start for _, v, _, c in writes)


def check(before, txns, times, after):
    """Return a list of (rule, message). Empty means every rule held."""
    bad = []
    by_key = writes_by_key(before, txns, times)
    for key in after:
        if key not in by_key:
            bad.append((3, f"{key!r} was never written"))
    for key, writes in by_key.items():
        seen = after.get(key)
        if seen is not None and all(v != seen for _, v, _, _ in writes):
            whole = [v for _, v, _, _ in writes if v]
            partial = any(v.startswith(seen[:8]) for v in whole)
            bad.append((2 if partial else 3, f"{key!r} holds bytes no write sent"))
        elif not explained(writes, seen):
            lost = max((w for w in writes if w[3] != INF), key=lambda w: w[2])
            bad.append((1, f"{key!r}: confirmed write {lost[0]} is gone"))
    if bad:
        return bad
    # Rule 2 for batches: one answer, applied or not, must fit every key.
    for i, (_, ops) in enumerate(txns):
        if len(ops) < 2 or not times[i][0] or times[i][1]:
            continue
        fits_yes = fits_no = True
        for key in {k for _, k, _ in ops}:
            seen, writes = after.get(key), by_key[key]
            yes = [(t, v, s, INF if t != i else 1 << 62) if t == i else (t, v, s, c)
                   for t, v, s, c in writes]
            fits_yes &= explained(yes, seen)
            fits_no &= explained([w for w in writes if w[0] != i], seen)
        if not fits_yes and not fits_no:
            bad.append((2, f"batch {i} was applied in part"))
    return bad
