#!/usr/bin/env python3
"""Unit tests for C++/Qt crash-prevention guardrail scripts."""

from __future__ import annotations

import importlib.util
import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def load_module(name: str, rel_path: str):
    path = ROOT / rel_path
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


reentrancy = load_module("check_event_bus_reentrancy", "scripts/check-event-bus-reentrancy.py")
qt_lifetime = load_module("check_qt_lifetime", "scripts/check-qt-lifetime.py")
symbolicate = load_module("symbolicate_crash", "scripts/symbolicate-crash.py")
engine_ratchet = load_module("check_engine_switch_ratchet", "scripts/check-engine-switch-ratchet.py")


class CrashGuardrailsTest(unittest.TestCase):
    def test_event_bus_reentrancy_passes_on_repo(self) -> None:
        self.assertEqual(reentrancy.check_emitter(), [])
        self.assertEqual(reentrancy.check_controller(), [])
        count, errs = reentrancy.check_listeners()
        self.assertGreaterEqual(count, 10)
        self.assertEqual(errs, [])

    def test_qt_lifetime_catches_contextless_singleshot_and_connect(self) -> None:
        sample = """
        void Foo::bar() {
            QTimer::singleShot(0, [this] { doWork(); });
            connect(sender_, &QObject::destroyed, [this] { cleanup(); });
            QTimer::singleShot(0, this, [this] { safeWork(); });
            connect(sender_, &QObject::destroyed, this, [this] { safeCleanup(); });
            connect(sender_, &QObject::destroyed, [flag] { flag->store(true); });
        }
        """
        errs, _ = qt_lifetime.check_text_rules("apps/desktop/fake.cpp", sample, None)
        self.assertEqual(len(errs), 2)
        self.assertIn("QTimer::singleShot", errs[0])
        self.assertIn("3-arg connect()", errs[1])

    def test_qt_lifetime_catches_unguarded_exec_and_allows_qpointer_or_suppression(self) -> None:
        unguarded = """
        void Foo::openModal() {
            QDialog dlg(this);
            dlg.exec();
            status_->setText("done");
        }
        """
        errs, _ = qt_lifetime.check_text_rules("apps/desktop/fake.cpp", unguarded, {4})
        self.assertEqual(len(errs), 1)
        self.assertIn("modal exec()", errs[0])

        guarded = """
        void Foo::openModal() {
            QPointer<Foo> self(this);
            QDialog dlg(this);
            dlg.exec();
            if (self) self->status_->setText("done");
        }
        """
        errs_g, _ = qt_lifetime.check_text_rules("apps/desktop/fake.cpp", guarded, {5})
        self.assertEqual(errs_g, [])

        suppressed = """
        void Foo::openModal() {
            QDialog dlg(this);
            dlg.exec(); // qt-lifetime-ok: dialog is synchronous modal owned by stack frame
            status_->setText("done");
        }
        """
        errs_s, _ = qt_lifetime.check_text_rules("apps/desktop/fake.cpp", suppressed, {4})
        self.assertEqual(errs_s, [])

    def test_symbolicate_parses_translated_report_and_ips_json(self) -> None:
        report = """
Version:             0.67.0 (0.67.0)
Code Type:           ARM-64 (Native)
1   quesail                       0x105743ef8 0x10488c000 + 15433464
4   quesail                       0x1048adce8 ScopeCatalogService::profileAuthenticated(QString const&) + 52
Binary Images:
       0x10488c000 -        0x106ca7fff app.quesail.database (0.67.0) <6acda650-2fa0-388b-ae21-6a5d4081376c> /Applications/Quesail.app/Contents/MacOS/quesail
"""
        parsed = symbolicate.parse_translated_report(report)
        self.assertEqual(parsed["version"], "0.67.0")
        self.assertEqual(parsed["arch"], "arm64")
        self.assertEqual(len(parsed["frames"]), 1)
        self.assertEqual(parsed["frames"][0]["addr"], "0x105743ef8")
        self.assertEqual(parsed["frames"][0]["load"], "0x10488c000")

        ips = (
            json.dumps({"app_version": "0.67.0"})
            + "\n"
            + json.dumps(
                {
                    "cpuType": "ARM-64",
                    "faultingThread": 0,
                    "usedImages": [
                        {"name": "quesail", "base": 0x10488C000, "uuid": "abc", "path": "/Applications/Quesail.app/Contents/MacOS/quesail"}
                    ],
                    "threads": [
                        {"frames": [{"imageIndex": 0, "imageOffset": 15433464}]}
                    ],
                }
            )
        )
        parsed_ips = symbolicate.parse_ips_json(ips)
        self.assertEqual(parsed_ips["version"], "0.67.0")
        self.assertEqual(parsed_ips["arch"], "arm64")
        self.assertEqual(parsed_ips["frames"][0]["addr"], hex(0x10488C000 + 15433464))

        with tempfile.TemporaryDirectory() as tmp:
            dwarf = Path(tmp) / "quesail.dSYM" / "Contents" / "Resources" / "DWARF" / "quesail"
            dwarf.parent.mkdir(parents=True)
            dwarf.write_bytes(b"stub")
            found = symbolicate.find_dwarf_binary("quesail", [Path(tmp)])
            self.assertEqual(found, dwarf)

    def test_longtail_engine_freeze_catches_non_flagship_branches(self) -> None:
        errs = engine_ratchet.check_longtail_lines(
            "apps/desktop/query_pane.cpp",
            [
                (10, "if (driver == DatabaseKind::Firebird) return;"),
                (11, "if (driver == DatabaseKind::OpenGauss) return;"),
                (12, "if (driver == DatabaseKind::Firebird) return; // longtail-ok: legacy compat"),
            ],
        )
        self.assertEqual(len(errs), 1)
        self.assertIn("DatabaseKind::Firebird", errs[0])

        exempt = engine_ratchet.check_longtail_lines(
            "apps/desktop/catalog_surface_spec.cpp",
            [(5, "if (d == K::Firebird) return true;")],
        )
        self.assertEqual(exempt, [])


if __name__ == "__main__":
    unittest.main()
