#!/usr/bin/env python3
"""Unit tests for scripts/check-coverage.py."""

from __future__ import annotations

import importlib.util
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT_PATH = ROOT / "scripts" / "check-coverage.py"

SPEC = importlib.util.spec_from_file_location("check_coverage", SCRIPT_PATH)
assert SPEC and SPEC.loader
cc = importlib.util.module_from_spec(SPEC)
sys.modules["check_coverage"] = cc
SPEC.loader.exec_module(cc)


class CheckCoverageTests(unittest.TestCase):
    def test_path_normalization_and_layer_classification(self) -> None:
        self.assertIsNone(cc.normalize_rel_path("/tmp/outside/foo.cpp"))
        self.assertIsNone(cc.normalize_rel_path("tests/core_test.cpp"))
        self.assertIsNone(cc.normalize_rel_path("build/_deps/foo.cpp"))
        self.assertIsNone(cc.normalize_rel_path("foo_autogen/mocs.cpp"))

        self.assertEqual(cc.normalize_rel_path("./src/core/query.cpp"), "src/core/query.cpp")
        self.assertEqual(cc.classify_layer("src/sql/compiler/parser.cpp"), "sql_compiler")
        self.assertEqual(cc.classify_layer("src/sql/lexer.cpp"), "sql_compiler")
        self.assertEqual(cc.classify_layer("src/sql/optimizer/hep.cpp"), "sql_optimizer")
        self.assertEqual(cc.classify_layer("src/sql/lsp/server.cpp"), "sql_optimizer")
        self.assertEqual(cc.classify_layer("src/core/multi_query.cpp"), "core")
        self.assertEqual(cc.classify_layer("src/drivers/oracle.cpp"), "drivers")
        self.assertEqual(cc.classify_layer("apps/desktop/main_window.cpp"), "desktop")
        self.assertEqual(cc.classify_layer("apps/tools/federate.cpp"), "tools")
        self.assertEqual(cc.classify_layer("services/web-api/main.go"), "go_services")
        self.assertEqual(cc.classify_layer("apps/tools/mongo_worker/main.go"), "go_workers")
        self.assertEqual(cc.classify_layer("deploy/terraform/terraform-provider-quesail/main.go"), "go_terraform")
        self.assertEqual(cc.classify_layer("apps/web/src/utils/sqlIdentifiers.ts"), "web")
        self.assertIsNone(cc.classify_layer("apps/web/src/utils/__tests__/sqlHelpers.test.ts"))
        self.assertEqual(cc.classify_layer("src/drivers/jdbc/Bridge.java"), "java_bridge")

    def test_branch_coverage_and_web_path_prefix(self) -> None:
        lcov_text = "\n".join(
            [
                "SF:src/utils/sqlIdentifiers.ts",
                "DA:1,1",
                "DA:2,0",
                "BRDA:1,0,0,1",
                "BRDA:1,0,1,0",
                "BRDA:2,0,0,-",
                "end_of_record",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            lcov_path = pathlib.Path(tmp) / "web.lcov"
            json_out = pathlib.Path(tmp) / "cov.json"
            lcov_path.write_text(lcov_text + "\n", encoding="utf-8")
            files_cov: dict[str, cc.FileCoverage] = {}
            cc.parse_lcov(lcov_path, files_cov, path_prefix="apps/web/")
            self.assertIn("apps/web/src/utils/sqlIdentifiers.ts", files_cov)
            layers = cc.summarize_layers(files_cov)
            self.assertEqual(layers["web"].covered_lines, 1)
            self.assertEqual(layers["web"].total_lines, 2)
            self.assertEqual(layers["web"].covered_branches, 1)
            self.assertEqual(layers["web"].total_branches, 3)
            self.assertAlmostEqual(layers["web"].branch_pct, 33.33)
            md = cc.render_markdown(layers, None, [], None, branch_summary=True)
            self.assertIn("Branch Coverage", md)
            self.assertIn("1/3 (33.33%)", md)
            proc = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--lcov", str(lcov_path), "--json-out", str(json_out)],
                capture_output=True,
                text=True,
                check=False,
            )
            # Without path_prefix, standalone raw SF:src/utils/... won't match web layer; test explicit Java file too.
            self.assertNotEqual(proc.returncode, 0)
            java_lcov = pathlib.Path(tmp) / "java.lcov"
            java_lcov.write_text("SF:src/drivers/jdbc/DamengTls.java\nDA:1,1\nBRDA:1,0,0,1\nBRDA:1,0,1,1\nend_of_record\n", encoding="utf-8")
            proc2 = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--lcov", str(java_lcov), "--branch-summary", "--json-out", str(json_out)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc2.returncode, 0, proc2.stderr)
            report = json.loads(json_out.read_text(encoding="utf-8"))
            self.assertEqual(report["layers"]["java_bridge"]["covered_branches"], 2)
            self.assertEqual(report["layers"]["java_bridge"]["total_branches"], 2)
            self.assertAlmostEqual(report["layers"]["java_bridge"]["branch_pct"], 100.0)

    def test_parse_lcov_diff_stats_and_top_uncovered(self) -> None:
        lcov_text = "\n".join(
            [
                "TN:",
                "SF:src/core/alpha.cpp",
                "DA:10,2",
                "DA:11,0",
                "DA:12,1",
                "end_of_record",
                "SF:src/drivers/beta.cpp",
                "DA:1,0",
                "DA:2,0",
                "DA:3,0",
                "DA:4,1",
                "end_of_record",
                "SF:tests/ignore_me.cpp",
                "DA:1,0",
                "end_of_record",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            lcov_path = pathlib.Path(tmp) / "test.lcov"
            lcov_path.write_text(lcov_text + "\n", encoding="utf-8")
            files_cov: dict[str, cc.FileCoverage] = {}
            cc.parse_lcov(lcov_path, files_cov)

        self.assertEqual(set(files_cov.keys()), {"src/core/alpha.cpp", "src/drivers/beta.cpp"})
        layers = cc.summarize_layers(files_cov)
        self.assertEqual(layers["core"].covered_lines, 2)
        self.assertEqual(layers["core"].total_lines, 3)
        self.assertAlmostEqual(layers["core"].pct, 66.67)
        self.assertEqual(layers["drivers"].covered_lines, 1)
        self.assertEqual(layers["drivers"].total_lines, 4)

        changed = {"src/core/alpha.cpp": {10, 11, 999}}  # 999 is non-executable comment line
        diff_layers, gaps = cc.compute_diff_stats(files_cov, changed)
        self.assertEqual(diff_layers["core"].covered_lines, 1)
        self.assertEqual(diff_layers["core"].total_lines, 2)
        self.assertEqual(gaps, [("src/core/alpha.cpp", 1, 2)])

        md = cc.render_markdown(
            layers,
            diff_layers,
            gaps,
            baseline_data={"layers": {"core": {"line_pct": 60.0}}},
            files_cov=files_cov,
            top_uncovered=1,
        )
        self.assertIn("Top 1 Uncovered Files", md)
        self.assertIn("src/drivers/beta.cpp", md)
        self.assertNotIn("src/core/alpha.cpp` | `core` | 2", md)

    def test_cli_enforce_baseline_and_ratchet(self) -> None:
        lcov_text = "\n".join(
            [
                "SF:src/core/a.cpp",
                "DA:1,1",
                "DA:2,1",
                "DA:3,0",
                "end_of_record",
                "SF:apps/desktop/b.cpp",
                "DA:1,1",
                "DA:2,0",
                "end_of_record",
            ]
        )
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = pathlib.Path(tmp)
            lcov_path = tmp_dir / "cov.lcov"
            base_path = tmp_dir / "baseline.json"
            lcov_path.write_text(lcov_text + "\n", encoding="utf-8")

            # Seed baseline: core=60% (improved to 66.67%), desktop=80% (regressed to 50%)
            base_path.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "tolerance_pct": 0.5,
                        "layers": {
                            "core": {"covered_lines": 6, "total_lines": 10, "line_pct": 60.0},
                            "desktop": {"covered_lines": 8, "total_lines": 10, "line_pct": 80.0},
                        },
                    }
                ),
                encoding="utf-8",
            )

            fail_proc = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--lcov", str(lcov_path), "--baseline", str(base_path), "--enforce-baseline"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(fail_proc.returncode, 0)
            self.assertIn("Baseline regression in desktop", fail_proc.stderr)

            # Ratchet raises core (60->66.67) and keeps desktop at 80 (never lowers)
            ratchet_proc = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--lcov", str(lcov_path), "--baseline", str(base_path), "--ratchet", "--top-uncovered", "5"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(ratchet_proc.returncode, 0, ratchet_proc.stderr)
            updated = json.loads(base_path.read_text(encoding="utf-8"))
            self.assertAlmostEqual(updated["layers"]["core"]["line_pct"], 66.67)
            self.assertAlmostEqual(updated["layers"]["desktop"]["line_pct"], 80.0)
            self.assertIn("Top 2 Uncovered Files", ratchet_proc.stdout)


if __name__ == "__main__":
    unittest.main()
