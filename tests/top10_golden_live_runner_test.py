#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Unit tests for scripts/run-top10-golden-live.py."""

from __future__ import annotations

import importlib.util
import pathlib
import sys
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT_PATH = REPO_ROOT / "scripts" / "run-top10-golden-live.py"

SPEC = importlib.util.spec_from_file_location("run_top10_golden_live", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
MOD = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MOD
SPEC.loader.exec_module(MOD)


class Top10GoldenRunnerTest(unittest.TestCase):
    def test_select_engines_tiers(self) -> None:
        self.assertEqual([e.kind_key for e in MOD.select_engines("embedded", None)], ["sqlite"])
        self.assertEqual(
            [e.kind_key for e in MOD.select_engines("core", None)],
            ["sqlite", "mysql", "postgres", "clickhouse", "redis"],
        )
        self.assertEqual(
            [e.kind_key for e in MOD.select_engines("enterprise", None)],
            ["sqlite", "sqlserver", "opengauss"],
        )
        self.assertEqual(
            [e.kind_key for e in MOD.select_engines("oracle", None)],
            ["sqlite", "oracle"],
        )
        self.assertEqual(
            [e.kind_key for e in MOD.select_engines("olap", None)],
            ["sqlite", "doris"],
        )
        self.assertEqual(
            [e.kind_key for e in MOD.select_engines("domestic", None)],
            ["sqlite", "dameng", "opengauss", "kingbase"],
        )
        self.assertEqual(len(MOD.select_engines("all", None)), 12)

    def test_select_engines_override_and_unknown(self) -> None:
        chosen = MOD.select_engines("embedded", "mysql,Redis")
        self.assertEqual([e.kind_key for e in chosen], ["mysql", "redis"])
        with self.assertRaises(ValueError):
            MOD.select_engines("embedded", "no_such_db")

    def test_env_template_contains_no_real_passwords(self) -> None:
        tmpl = MOD.render_env_template()
        self.assertIn("QUESAIL_LIVE_MYSQL_PORT=", tmpl)
        self.assertIn("QUESAIL_LIVE_OPENGAUSS_ORACLE_DB=test_ora", tmpl)
        self.assertIn("QUESAIL_LIVE_ORACLE_PORT=15211", tmpl)
        self.assertIn("QUESAIL_LIVE_OB_PORT=28811", tmpl)
        self.assertNotIn("Quesail_CI_Only_1!", tmpl)
        self.assertNotIn("quesail_ci_only", tmpl)

    def test_scorecard_markdown_rendering(self) -> None:
        records = [
            {
                "rank": 1,
                "engine": "SQLite",
                "kindKey": "sqlite",
                "tier": "embedded",
                "status": "pass",
                "elapsedMs": 120,
                "serverVersion": "3.45.0",
                "detail": "embedded temp file",
                "journeys": [
                    {"key": "catalog_metadata", "status": "pass"},
                    {"key": "grid_query_edit", "status": "pass"},
                    {"key": "table_designer_ddl", "status": "pass"},
                    {"key": "export_dump_datagen", "status": "pass"},
                    {"key": "schema_data_compare", "status": "pass"},
                    {"key": "migration_e2e", "status": "pass"},
                ],
            },
            {
                "rank": 12,
                "engine": "Redis",
                "kindKey": "redis",
                "tier": "core",
                "status": "pass",
                "elapsedMs": 40,
                "serverVersion": "7.4",
                "detail": "",
                "journeys": [
                    {"key": "catalog_metadata", "status": "pass"},
                    {"key": "grid_query_edit", "status": "pass"},
                    {"key": "table_designer_ddl", "status": "na"},
                    {"key": "export_dump_datagen", "status": "na"},
                    {"key": "schema_data_compare", "status": "na"},
                    {"key": "migration_e2e", "status": "na"},
                ],
            },
        ]
        md = MOD.build_scorecard_markdown(records, "core")
        self.assertIn("## Quesail Top-10 Golden Journeys Scorecard (`tier=core`)", md)
        self.assertIn("J1 Catalog", md)
        self.assertIn("J6 Migration", md)
        self.assertIn("J7 Objects", md)
        self.assertIn("J11 Rename/XMig", md)
        self.assertIn("| 1 | SQLite | embedded | PASS | PASS | PASS | PASS | PASS | PASS | PASS | - | - | - | - | - | 120 | 3.45.0 |", md)
        self.assertIn("| 12 | Redis | core | PASS | PASS | PASS | N/A | N/A | N/A | N/A | - | - | - | - | - | 40 | 7.4 |", md)

    def test_clickhouse_http_port_mapping(self) -> None:
        selected = MOD.select_engines("embedded", "clickhouse")
        env: dict[str, str] = {}
        MOD.apply_compose_defaults(selected, env)
        self.assertNotIn("QUESAIL_LIVE_CLICKHOUSE_PORT", env)
        self.assertEqual(env.get("QUESAIL_LIVE_CLICKHOUSE_HTTP_PORT"), "18123")
        test_env = MOD.apply_test_runtime_env(selected, env)
        self.assertEqual(test_env.get("QUESAIL_LIVE_CLICKHOUSE_PORT"), "18123")

    def test_evaluate_ci_gate(self) -> None:
        ok, _ = MOD.evaluate_ci_gate(
            [{"kindKey": "sqlite", "engine": "SQLite", "status": "pass"}],
            ["sqlite"],
            True,
        )
        self.assertTrue(ok)

        ok, msg = MOD.evaluate_ci_gate(
            [{"kindKey": "sqlite", "engine": "SQLite", "status": "skip"}],
            ["sqlite"],
            True,
        )
        self.assertFalse(ok)
        self.assertIn("sqlite(skip)", msg)

        ok, msg = MOD.evaluate_ci_gate(
            [{"kindKey": "mysql", "engine": "MySQL", "status": "fail"}],
            ["sqlite"],
            False,
        )
        self.assertFalse(ok)
        self.assertIn("MySQL", msg)


if __name__ == "__main__":
    unittest.main()
