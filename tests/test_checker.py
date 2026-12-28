"""The checker decides what counts as a loss, so it gets its own tests."""

import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "torture"))
import checker  # noqa: E402
import workload  # noqa: E402


def put(key, val):
    return (0, [(False, key, val)])


def rules(before, txns, times, after):
    return [r for r, _ in checker.check(before, txns, times, after)]


class Checker(unittest.TestCase):
    def test_confirmed_write_must_survive(self):
        t = [put(b"a", b"one")]
        self.assertEqual(rules({}, t, [(1, 2)], {b"a": b"one"}), [])
        self.assertEqual(rules({}, t, [(1, 2)], {}), [1])

    def test_unconfirmed_write_may_go_either_way(self):
        t = [put(b"a", b"one")]
        self.assertEqual(rules({}, t, [(1, 0)], {b"a": b"one"}), [])
        self.assertEqual(rules({}, t, [(1, 0)], {}), [])
        self.assertEqual(rules({}, t, [(0, 0)], {b"a": b"one"}), [3])

    def test_older_value_is_a_loss_only_if_newer_was_confirmed(self):
        t = [put(b"a", b"one"), put(b"a", b"two")]
        self.assertEqual(rules({}, t, [(1, 2), (3, 4)], {b"a": b"one"}), [1])
        self.assertEqual(rules({}, t, [(1, 2), (3, 0)], {b"a": b"one"}), [])
        # Overlapping confirmed writes: either order is fair.
        self.assertEqual(rules({}, t, [(1, 3), (2, 4)], {b"a": b"one"}), [])

    def test_removal(self):
        t = [(0, [(True, b"a", b"")])]
        self.assertEqual(rules({b"a": b"old"}, t, [(1, 2)], {b"a": b"old"}), [1])
        self.assertEqual(rules({b"a": b"old"}, t, [(1, 2)], {}), [])

    def test_contents_from_before_must_stay(self):
        self.assertEqual(rules({b"a": b"old"}, [], [], {}), [1])

    def test_damaged_value(self):
        self.assertEqual(rules({}, [put(b"a", b"0.0:abcdefgh")], [(1, 0)], {b"a": b"0.0:abcd"}), [2])
        self.assertEqual(rules({}, [], [], {b"x": b"y"}), [3])

    def test_batch_is_all_or_nothing(self):
        t = [(0, [(False, b"a", b"A"), (False, b"b", b"B"), (True, b"c", b"")])]
        before = {b"c": b"C"}
        self.assertEqual(rules(before, t, [(1, 0)], {b"a": b"A", b"b": b"B"}), [])
        self.assertEqual(rules(before, t, [(1, 0)], {b"c": b"C"}), [])
        self.assertEqual(rules(before, t, [(1, 0)], {b"a": b"A", b"c": b"C"}), [2])
        self.assertEqual(rules(before, t, [(1, 0)], {b"a": b"A", b"b": b"B", b"c": b"C"}), [2])

    def test_cycles_depend_only_on_the_seed(self):
        for seed in range(20):
            self.assertEqual(workload.make_cycle(seed), workload.make_cycle(seed))


if __name__ == "__main__":
    unittest.main()
