import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import pass_groups

APPEND = "import glob,sys,os\nfor p in glob.glob(os.path.join(sys.argv[2],'*_recomp.*.cpp')):\n    open(p,'a',newline='').write(%r)\n"
COUNT = ("import glob,sys,os\nn=len(glob.glob(os.path.join(sys.argv[2],'*_recomp.*.cpp')))\n"
         "open(os.path.join(sys.argv[2],'x_pch.h'),'w').write(str(n))\n")
ONE = ("import glob,sys,os\nif os.path.isfile(os.path.join(sys.argv[2],'x_recomp.6.cpp')):\n"
       "    open(os.path.join(sys.argv[2],'x_pch.h'),'a').write('!')\n")
DROP = "import glob,sys,os\nfor p in glob.glob(os.path.join(sys.argv[2],'hot','n_*.h')):\n    os.remove(p)\n"
FAIL = "import sys\nsys.exit('broken on purpose')\n"


class PassGroups(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = Path(self.dir.name)
        self.gen = self.root / "app" / "generated"
        (self.gen / "hot").mkdir(parents=True)
        (self.root / "out").mkdir()
        for k in range(7):
            (self.gen / f"x_recomp.{k}.cpp").write_text("line\n" * (k + 1), newline="")
        for k in range(3):
            (self.gen / "hot" / f"n_8200000{k}.h").write_text("h")
            (self.gen / "hot" / f"n_8200000{k}.blocks.json").write_text("{}")
        (self.gen / "x_pch.h").write_text("pch")
        old = pass_groups.SPLIT
        self.addCleanup(setattr, pass_groups, "SPLIT", old)
        pass_groups.SPLIT = frozenset(["a.py", "b.py", "count.py", "drop.py", "fail.py", "one.py"])

    def script(self, name, text):
        path = self.root / name
        path.write_text(text)
        return str(path)

    def tree(self):
        return {p.relative_to(self.gen).as_posix(): p.read_bytes() for p in self.gen.rglob("*") if p.is_file()}

    def steps(self, jobs):
        groups = pass_groups.Groups(str(self.root), str(self.gen), jobs)
        groups.run(self.script("a.py", APPEND % "A\n"), "--gen", str(self.gen))
        groups.run(self.script("b.py", APPEND % "B\n"), "--gen", str(self.gen))
        groups.flush()

    def test_group_gives_the_text_of_the_single_run(self):
        before = self.tree()
        self.steps(3)
        want = {k: v + b"A\nB\n" if "_recomp." in k else v for k, v in before.items()}
        self.assertEqual(self.tree(), want)
        self.assertFalse((self.root / "out" / "post_codegen_shares").exists())

    def test_one_job_runs_the_steps_alone(self):
        self.steps(1)
        self.assertTrue(self.tree()["x_recomp.0.cpp"].endswith(b"A\nB\n"))

    def test_shares_cover_every_file_once_and_keep_a_copy_whole(self):
        files = pass_groups.listing(str(self.gen))
        shares = pass_groups.shares(files, 3)
        taken = [rel for s in shares for rel in s]
        self.assertEqual(sorted(taken), sorted(r for r in files if r != "x_pch.h"))
        for s in shares:
            self.assertEqual({r[:14] for r in s if r.endswith(".h")}, {r[:14] for r in s if r.endswith(".json")})

    def test_step_that_needs_the_whole_tree_stops_the_run_and_leaves_the_tree(self):
        before = self.tree()
        groups = pass_groups.Groups(str(self.root), str(self.gen), 3)
        groups.run(self.script("count.py", COUNT), "--gen", str(self.gen))
        with self.assertRaisesRegex(SystemExit, "x_pch.h differs between two shares"):
            groups.flush()
        self.assertEqual(self.tree(), before)

    def test_shared_file_written_by_one_share_only_stops_the_run(self):
        before = self.tree()
        groups = pass_groups.Groups(str(self.root), str(self.gen), 3)
        groups.run(self.script("one.py", ONE), "--gen", str(self.gen))
        with self.assertRaisesRegex(SystemExit, "x_pch.h differs between two shares"):
            groups.flush()
        self.assertEqual(self.tree(), before)

    def test_deleted_files_go(self):
        groups = pass_groups.Groups(str(self.root), str(self.gen), 2)
        groups.run(self.script("drop.py", DROP), "--gen", str(self.gen))
        groups.flush()
        self.assertFalse([k for k in self.tree() if k.endswith(".h") and k.startswith("hot/")])

    def test_failing_step_is_reported_with_its_output(self):
        for jobs in (1, 2):
            groups = pass_groups.Groups(str(self.root), str(self.gen), jobs)
            with self.assertRaisesRegex(SystemExit, "fail.py: failed"):
                groups.run(self.script("fail.py", FAIL), "--gen", str(self.gen))
                groups.flush()


if __name__ == "__main__":
    unittest.main()
