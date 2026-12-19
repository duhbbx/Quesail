import importlib.util
import pathlib
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "check-include-fanout.py"
SPEC = importlib.util.spec_from_file_location("check_include_fanout", SCRIPT)
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class IncludeFanoutTest(unittest.TestCase):
    def test_computes_transitive_local_and_qt_includes(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            (root / "apps/desktop").mkdir(parents=True)
            (root / "apps/desktop/a.hpp").write_text('#include "b.hpp"\n#include <QWidget>\n')
            (root / "apps/desktop/b.hpp").write_text('#include "c.hpp"\n#include <QString>\n')
            (root / "apps/desktop/c.hpp").write_text('#include <QWidget>\n#include <QList>\n')
            res = MOD.compute_header_fanout("apps/desktop/a.hpp", root)
            self.assertEqual(res, {"direct_local": 1, "transitive_local": 2, "transitive_qt": 3})

    def test_detects_cmake_cycles_and_renders_mermaid(self):
        targets = {"quesail_a", "quesail_b", "quesail_c"}
        acyclic = {"quesail_a": {"quesail_b"}, "quesail_b": {"quesail_c"}}
        self.assertEqual(MOD.find_cycles(targets, acyclic), [])
        mmd = MOD.render_mermaid(targets, acyclic)
        self.assertIn('quesail_a["quesail_a"] --> quesail_b["quesail_b"]', mmd)

        cyclic = {"quesail_a": {"quesail_b"}, "quesail_b": {"quesail_a"}}
        cycles = MOD.find_cycles(targets, cyclic)
        self.assertTrue(len(cycles) >= 1)


if __name__ == "__main__":
    unittest.main()
