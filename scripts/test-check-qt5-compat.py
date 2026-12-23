#!/usr/bin/env python3
"""Self-test for scripts/check-qt5-compat.py."""

from __future__ import annotations

import importlib.util
import pathlib
import sys
import unittest

SCRIPT_PATH = pathlib.Path(__file__).resolve().parent / "check-qt5-compat.py"
SPEC = importlib.util.spec_from_file_location("check_qt5_compat", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
MOD = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MOD
SPEC.loader.exec_module(MOD)

FAKE_FIELDS = (
    frozenset({"compressionAlgorithms", "commands", "excludeTablePatterns"}),
    frozenset({"compressionAlgorithms", "commands", "excludeTablePatterns", "columns"}),
)


def run_check(code: str) -> list[tuple[str, int, str]]:
    return MOD.check_text("src/core/sample.cpp", code, qsl_fields=FAKE_FIELDS)


class Qt5CompatCheckerTest(unittest.TestCase):
    def test_catches_qstringlist_brace_assign(self) -> None:
        self.assertTrue(run_check('cap.compressionAlgorithms = {QStringLiteral("gzip")};\n'))
        self.assertTrue(run_check('plan.request.commands = {sql.trimmed()};\n'))
        self.assertTrue(run_check('r.columns = {QStringLiteral("a")};\n'))
        self.assertTrue(run_check("QStringList xs;\nxs = {a};\n"))

    def test_allows_safe_qstringlist_forms(self) -> None:
        self.assertEqual(run_check('cap.compressionAlgorithms = QStringList{QStringLiteral("gzip")};\n'), [])
        self.assertEqual(run_check("cap.compressionAlgorithms = {};\n"), [])
        self.assertEqual(run_check('const QStringList xs = {QStringLiteral("a")};\n'), [])
        self.assertEqual(run_check("tbl.columns = {colA, colB};\n"), [])

    def test_catches_qsizetype_indexing(self) -> None:
        self.assertTrue(run_check("char c = bytes[qsizetype(i)];\n"))
        self.assertTrue(run_check("QChar c = text.at(qsizetype(i));\n"))
        self.assertEqual(run_check("char c = bytes[int(i)];\n"), [])

    def test_catches_cpp20_constructs(self) -> None:
        self.assertTrue(run_check("result = CatalogResult{.cancelled = true};\n"))
        self.assertTrue(run_check("std::erase(vec, 1);\n"))
        self.assertTrue(run_check("std::erase_if(vec, fn);\n"))
        self.assertTrue(run_check('if (s.starts_with("a")) {}\n'))
        self.assertTrue(run_check("#include <filesystem>\n"))

    def test_catches_qt6_only_apis(self) -> None:
        for snippet in (
            "QMutexLocker<QMutex> lock(&m);\n",
            "auto f = QFontDatabase::families();\n",
            "connect(cb, &QCheckBox::checkStateChanged, this, fn);\n",
            "auto p = mouse->position();\n",
            "auto p = event->globalPosition();\n",
            "auto p = event->position();\n",
            'auto c = QColor::fromString("#fff");\n',
            "auto s = arr.sliced(1, 2);\n",
            "auto t = v.typeId();\n",
        ):
            with self.subTest(snippet=snippet.strip()):
                self.assertTrue(run_check(snippet), f"Expected finding for: {snippet.strip()}")

    def test_allows_cross_version_and_wheel_event(self) -> None:
        safe = """
        auto sys = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        QMutexLocker lock(&m);
        auto t = v.userType();
        void Canvas::wheelEvent(QWheelEvent *event) {
            auto p = event->position();
            event->accept();
        }
        """
        self.assertEqual(run_check(safe), [])

    def test_respects_preprocessor_guards_and_allow_marker(self) -> None:
        guarded = """
        #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        auto p = event->position();
        #else
        auto p = event->pos();
        #endif

        #if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        auto f = QFontDatabase().families();
        #else
        auto f = QFontDatabase::families();
        #endif

        #ifndef QUESAIL_WIN7
        auto c = QColor::fromString("red");
        #endif

        #if defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9
        #include <windows.h>
        #else
        #include <filesystem>
        #endif

        auto s = arr.sliced(1, 2); // qt5-compat-allow: guarded caller
        """
        self.assertEqual(run_check(guarded), [])


if __name__ == "__main__":
    unittest.main(verbosity=2)
