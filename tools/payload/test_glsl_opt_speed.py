import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import deko3d_glsl_opt  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
SHADERS = REPO / "out" / "deko3d_shaders"


class Matching(unittest.TestCase):
    def test_brackets(self):
        text = "f(a[1](b), {c(d)}) + (e"
        self.assertEqual(deko3d_glsl_opt.matching(text, 1, "(", ")"), 17)
        self.assertEqual(deko3d_glsl_opt.matching(text, 3, "[", "]"), 5)
        self.assertEqual(deko3d_glsl_opt.matching(text, 11, "{", "}"), 16)
        self.assertEqual(deko3d_glsl_opt.matching(text, 21, "(", ")"), -1)
        self.assertEqual(deko3d_glsl_opt.matching(text, 23, "(", ")"), -1)


class Passes(unittest.TestCase):
    def test_patterns_stay_compiled_between_shaders(self):
        pattern = re.compile("one shader's name")
        for i in range(2000):
            re.compile(f"another name {i}")
        self.assertIs(re.compile("one shader's name"), pattern)

    @unittest.skipUnless((SHADERS / "glsl").is_dir(), "no game shaders here")
    def test_same_shaders_as_the_developer_build(self):
        names = sorted(p.stem for p in (SHADERS / "glsl").glob("*.glsl"))[::120]
        for name in names:
            text = (SHADERS / "glsl" / f"{name}.glsl").read_text(encoding="utf-8")
            stage = "frag" if name.startswith("ps_") else "vert"
            got = deko3d_glsl_opt.optimise(text, deko3d_glsl_opt.DEFAULT, stage, name[3:])
            self.assertEqual(got, (SHADERS / "glsl_opt" / f"{name}.glsl").read_text(encoding="utf-8"), name)


if __name__ == "__main__":
    unittest.main()
