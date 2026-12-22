import os
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))

import pgo_activity

GEN = str(REPO / "app" / "generated")
PGO = str(REPO / "pgo-inplace")


class DistilledActivity(unittest.TestCase):
    def test_distilled_file_gives_the_same_activity(self):
        expected = pgo_activity.activity(PGO, GEN)
        with tempfile.TemporaryDirectory() as tmp:
            pgo_activity.distill(PGO, GEN, os.path.join(tmp, pgo_activity.DISTILLED))
            self.assertEqual(os.listdir(tmp), [pgo_activity.DISTILLED])
            self.assertEqual(pgo_activity.activity(tmp, GEN), expected)

    def test_distilled_file_needs_no_generated_tree(self):
        expected = pgo_activity.activity(PGO, GEN)
        with tempfile.TemporaryDirectory() as tmp:
            pgo_activity.distill(PGO, GEN, os.path.join(tmp, pgo_activity.DISTILLED))
            self.assertEqual(pgo_activity.activity(tmp, os.path.join(tmp, "no-such-dir")), expected)


if __name__ == "__main__":
    unittest.main()
