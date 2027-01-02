#!/usr/bin/env python3
"""Unit tests for scripts/check-table-autofit.py."""

from __future__ import annotations

import importlib.util
import pathlib
import tempfile
import unittest

SCRIPT_PATH = pathlib.Path(__file__).resolve().parent / "check-table-autofit.py"
SPEC = importlib.util.spec_from_file_location("check_table_autofit", SCRIPT_PATH)
assert SPEC and SPEC.loader
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class CheckTableAutoFitTest(unittest.TestCase):
    def _write(self, root: pathlib.Path, rel: str, content: str) -> pathlib.Path:
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8")
        return p

    def test_catches_blanket_stretch_and_fixed(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            p = self._write(
                root,
                "apps/desktop/bad.cpp",
                "t->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);\n"
                "t->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);\n",
            )
            violations, _ = MOD.scan_files([p], root)
            self.assertEqual(len(violations), 2)

    def test_allows_annotated_stretch_and_disable_prop(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            p = self._write(
                root,
                "apps/desktop/ok.cpp",
                't->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed); // autofit-allow: fixed actions\n'
                't->setProperty("quesailDisableAutoFit", true); // autofit-allow: mirror owner grid\n',
            )
            violations, _ = MOD.scan_files([p], root)
            self.assertEqual(violations, [])

    def test_catches_unannotated_disable_and_duplicate_helper(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            p = self._write(
                root,
                "apps/desktop/dup.cpp",
                't->setProperty("quesailDisableAutoFit", true);\n'
                "void autoFitBoundedColumns(QTableWidget *table) {}\n",
            )
            violations, _ = MOD.scan_files([p], root)
            self.assertEqual(len(violations), 2)

    def test_counts_legacy_resize_columns_to_contents(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            p = self._write(
                root,
                "apps/desktop/legacy.cpp",
                "t->resizeColumnsToContents();\n"
                "t->resizeColumnsToContents();\n",
            )
            violations, rc_counts = MOD.scan_files([p], root)
            self.assertEqual(violations, [])
            self.assertEqual(rc_counts, {"apps/desktop/legacy.cpp": 2})

    def test_global_wiring_detects_missing_and_valid(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            self.assertTrue(MOD.check_global_wiring(root))
            self._write(
                root,
                "apps/desktop/table_auto_fit.hpp",
                "void autoFitTableColumns(); void attachTableAutoFit(); void installGlobalTableAutoFit();",
            )
            self._write(
                root,
                "apps/desktop/table_auto_fit.cpp",
                "void autoFitTableColumns() {} void attachTableAutoFit() {} "
                "void installGlobalTableAutoFit() {} int maxSampleRows = 120; headerData();",
            )
            self._write(root, "apps/desktop/main.cpp", "quesail::ui::installGlobalTableAutoFit(&app);")
            self.assertEqual(MOD.check_global_wiring(root), [])


if __name__ == "__main__":
    unittest.main()
