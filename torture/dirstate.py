"""What happens to file names in a power cut.

LazyFS drops file contents that were never synced, but a new name, a rename or
a removal reaches the real folder at once. A real file system promises none of
those until the folder itself is synced. This module supplies the missing half:
it reads the store's log of name changes, works out which ones a folder sync
covered, and takes back some or all of the others.

Any subset may be lost, because POSIX promises no order between them. Real
journaling file systems are kinder than this.
"""

import os
import random
import shutil


class DirState:
    def __init__(self, root):
        self.root = root
        self.db = os.path.join(root, "db")
        self.grave = os.path.join(root, "grave")
        self.log = os.path.join(root, "dirlog")
        os.makedirs(self.grave, exist_ok=True)
        self.names = {}       # durable: name -> id of the contents
        self.exists = False   # is the database folder itself durable?

    def _read_log(self):
        """Return the changes not yet durable, after folding in the durable ones."""
        try:
            lines = open(self.log).read().splitlines()
        except FileNotFoundError:
            return []
        ops, order = {}, []
        now = dict(self.names)
        pending = []
        actual = set(os.listdir(self.db)) if os.path.isdir(self.db) else set()
        ended = {ln[2:] for ln in lines if ln[0] == "E"}

        def finished(o):
            if o["id"] in ended:
                return True
            later = any(p is not o and p["pos"] > o["pos"] and p["kind"] == o["kind"]
                        and p["a"] == o["a"] for p in ops.values())
            if later:
                return False  # the call failed and the store went on
            if o["kind"] == "C":
                if o["a"] not in actual:
                    return False
                kept = os.path.join(self.grave, o["id"])
                if not os.path.exists(kept):
                    os.link(os.path.join(self.db, o["a"]), kept)
                return True
            if o["kind"] == "M":
                return os.path.isdir(self.db) and not self.exists and not any(
                    p["kind"] == "M" and p["pos"] < o["pos"] for p in ops.values())
            return o["kind"] in "RU" and o["a"] not in actual

        for pos, ln in enumerate(lines):
            f = ln.split(" ")
            if f[0] == "B":
                ops[f[1]] = {"id": f[1], "kind": f[2], "a": f[3], "b": f[4], "pos": pos}
        for pos, ln in enumerate(lines):
            f = ln.split(" ")
            o = ops[f[1]]
            if f[0] == "B":
                if f[1] in ended or not finished(o):
                    continue
            order.append((pos, o))
        for pos, o in order:
            k, a, b = o["kind"], o["a"], o["b"]
            if k == "C":
                now[a] = o["id"]
                pending.append((pos, {"set": {a: o["id"]}, "del": []}))
            elif k == "R":
                now[b] = now.pop(a)
                pending.append((pos, {"set": {b: now[b]}, "del": [a]}))
            elif k == "U":
                now.pop(a, None)
                pending.append((pos, {"set": {}, "del": [a]}))
            elif k == "M":
                pending.append((pos, "mkdir"))
            elif k in "DP":
                rest = []
                for when, change in pending:
                    covered = when < o["pos"] and (change == "mkdir") == (k == "P")
                    if covered:
                        self._apply(change)
                    else:
                        rest.append((when, change))
                pending = rest
        return [c for _, c in pending]

    def _apply(self, change):
        if change == "mkdir":
            self.exists = True
            return
        for name in change["del"]:
            self.names.pop(name, None)
        self.names.update(change["set"])

    def power_cut(self, seed):
        """Rebuild the folder as it could look after the cut. Returns (pending, lost)."""
        pending = self._read_log()
        rng = random.Random(seed)
        how = rng.choices(["none", "all", "prefix", "any"], [35, 15, 25, 25])[0]
        cut = rng.randint(0, len(pending))
        kept = [c for i, c in enumerate(pending)
                if how == "all" or (how == "prefix" and i < cut)
                or (how == "any" and rng.random() < 0.5)]
        for change in kept:
            self._apply(change)
        if os.path.isdir(self.db):
            shutil.rmtree(self.db)
        if self.exists:
            os.mkdir(self.db)
            for name, ident in self.names.items():
                os.link(os.path.join(self.grave, ident), os.path.join(self.db, name))
        else:
            self.names = {}
        keep = set(self.names.values())
        for ident in os.listdir(self.grave):
            if ident not in keep:
                os.unlink(os.path.join(self.grave, ident))
        if os.path.exists(self.log):
            os.unlink(self.log)
        return len(pending), len(pending) - len(kept)
