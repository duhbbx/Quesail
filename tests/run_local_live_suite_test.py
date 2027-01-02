#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""Unit tests for scripts/run-local-live-suite.py."""

from __future__ import annotations

import importlib.util
import pathlib
import tempfile
import unittest

SCRIPT_PATH = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "run-local-live-suite.py"
SPEC = importlib.util.spec_from_file_location("run_local_live_suite", SCRIPT_PATH)
assert SPEC and SPEC.loader
MOD = importlib.util.module_from_spec(SPEC)
import sys
sys.modules["run_local_live_suite"] = MOD
SPEC.loader.exec_module(MOD)


class RunLocalLiveSuiteTest(unittest.TestCase):
    def test_select_suites_all_and_subset(self) -> None:
        all_suites = MOD.select_suites("all")
        self.assertEqual(len(all_suites), 5)
        subset = MOD.select_suites("rbac-ops,storage-xmig,business-ops")
        self.assertEqual([s.key for s in subset], ["rbac-ops", "storage-xmig", "business-ops"])
        with self.assertRaises(ValueError):
            MOD.select_suites("nonexistent")

    def test_env_template_has_no_secret_values(self) -> None:
        tpl = MOD.render_env_template()
        self.assertIn("QUESAIL_LIVE_ORACLE_PORT", tpl)
        self.assertIn("QUESAIL_LIVE_OPENGAUSS_PORT", tpl)
        self.assertIn("QUESAIL_LIVE_DAMENG_PORT", tpl)
        self.assertNotIn("Quesail_Dev_", tpl)
        self.assertNotIn("OpenGauss@2026", tpl)

    def test_load_env_file_does_not_override_existing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            env_path = pathlib.Path(tmp) / "live.env"
            env_path.write_text(
                "# comment\n"
                "QUESAIL_LIVE_ORACLE_PORT=1521\n"
                "QUESAIL_LIVE_ORACLE_USER='custom_user'\n",
                encoding="utf-8",
            )
            env = {"QUESAIL_LIVE_ORACLE_PORT": "19999"}
            MOD.load_env_file(env_path, env)
            self.assertEqual(env["QUESAIL_LIVE_ORACLE_PORT"], "19999")
            self.assertEqual(env["QUESAIL_LIVE_ORACLE_USER"], "custom_user")

    def test_compose_tier_defaults(self) -> None:
        core_env = {}
        MOD.apply_compose_tier_defaults("core", core_env)
        self.assertEqual(core_env["QUESAIL_LIVE_MYSQL_PORT"], "33106")
        self.assertEqual(core_env["QUESAIL_LIVE_PG_PORT"], "54432")
        ent_env = {}
        MOD.apply_compose_tier_defaults("enterprise", ent_env)
        self.assertEqual(ent_env["QUESAIL_LIVE_SQLSERVER_PORT"], "14433")
        self.assertEqual(ent_env["QUESAIL_LIVE_OPENGAUSS_PORT"], "55432")
        ora_env = {}
        MOD.apply_compose_tier_defaults("oracle", ora_env)
        self.assertEqual(ora_env["QUESAIL_LIVE_ORACLE_PORT"], "15211")
        self.assertEqual(ora_env["QUESAIL_LIVE_ORACLE_DB"], "FREEPDB1")
        olap_env = {}
        MOD.apply_compose_tier_defaults("olap", olap_env)
        self.assertEqual(olap_env["QUESAIL_LIVE_DORIS_PORT"], "39030")

    def test_render_markdown_report(self) -> None:
        md = MOD.render_markdown_report([
            {"key": "rbac-ops", "binary": "quesail-live-rbac-ops-tests", "status": "pass", "elapsedMs": 1200},
        ])
        self.assertIn("Live-DB Suites Scorecard", md)
        self.assertIn("`rbac-ops`", md)
        self.assertIn("**pass**", md)


if __name__ == "__main__":
    unittest.main()
