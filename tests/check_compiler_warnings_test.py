import importlib.util
import pathlib
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "check-compiler-warnings.py"
SPEC = importlib.util.spec_from_file_location("check_compiler_warnings", SCRIPT)
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class CompilerWarningsTest(unittest.TestCase):
    def test_parses_clang_gcc_and_msvc_and_excludes_third_party(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            (root / "src/core").mkdir(parents=True)
            (root / "src/core/foo.cpp").write_text("")
            (root / "apps/desktop").mkdir(parents=True)
            (root / "apps/desktop/bar.cpp").write_text("")
            lines = [
                f"{root}/src/core/foo.cpp:12:5: warning: unused variable 'x' [-Wunused-variable]",
                f"{root}/src/core/foo.cpp:20:3: warning: enumeration value 'A' not handled [-Wswitch]",
                f"{root}/apps/desktop/bar.cpp(44,7): warning C4244: conversion from 'double' to 'int'",
                f"{root}/build/_deps/vterm-src/src/term.c:10:1: warning: ignored [-Wsign-compare]",
                "/opt/homebrew/include/qt/qobject.h:5:1: warning: external [-Wdeprecated]",
            ]
            parsed = MOD.parse_warnings(lines, root=root)
            self.assertEqual(
                parsed,
                {
                    "apps/desktop/bar.cpp": {"C4244": 1},
                    "src/core/foo.cpp": {"-Wswitch": 1, "-Wunused-variable": 1},
                },
            )
            self.assertEqual(MOD.total_warnings(parsed), 3)

    def test_ratchet_enforcement_and_tightening(self):
        counts = {"src/core/foo.cpp": {"-Wswitch": 2}}
        baseline = {"version": 1, "total_max": 2, "files": {"src/core/foo.cpp": 2}}
        ok, errs = MOD.evaluate_ratchet(counts, baseline)
        self.assertTrue(ok)
        self.assertEqual(errs, [])

        regressed = {"src/core/foo.cpp": {"-Wswitch": 3}, "src/core/new.cpp": {"-Wsign-compare": 1}}
        ok, errs = MOD.evaluate_ratchet(regressed, baseline)
        self.assertFalse(ok)
        self.assertEqual(len(errs), 3)

        improved = {"src/core/foo.cpp": {"-Wswitch": 1}}
        tightened = MOD.ratchet_baseline(improved, baseline)
        self.assertEqual(tightened, {"version": 1, "total_max": 1, "files": {"src/core/foo.cpp": 1}})


if __name__ == "__main__":
    unittest.main()
