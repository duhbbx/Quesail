import importlib.util
import pathlib
import unittest

SCRIPT_PATH = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "detect-ci-code-change.py"
SPEC = importlib.util.spec_from_file_location("detect_ci_code_change", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class DetectCiCodeChangeTest(unittest.TestCase):
    def test_is_doc_only_path(self) -> None:
        self.assertTrue(MOD.is_doc_only_path("docs/release-0.62.0.md"))
        self.assertTrue(MOD.is_doc_only_path("README.md"))
        self.assertTrue(MOD.is_doc_only_path(".github/release.yml"))
        self.assertTrue(MOD.is_doc_only_path(".github/ISSUE_TEMPLATE/bug.yml"))
        self.assertFalse(MOD.is_doc_only_path("CMakeLists.txt"))
        self.assertFalse(MOD.is_doc_only_path("src/core/database.cpp"))
        self.assertFalse(MOD.is_doc_only_path("apps/web/src/App.tsx"))

    def test_is_version_only_cmake_diff(self) -> None:
        version_bump = """\
diff --git a/CMakeLists.txt b/CMakeLists.txt
index 1111111..2222222 100644
--- a/CMakeLists.txt
+++ b/CMakeLists.txt
@@ -2 +2 @@
-project(Quesail VERSION 0.62.0 LANGUAGES C CXX)
+project(Quesail VERSION 0.63.0 LANGUAGES C CXX)
@@ -9 +9 @@
-set(QUESAIL_VERSION_SUFFIX "" CACHE STRING "Optional SemVer pre-release suffix")
+set(QUESAIL_VERSION_SUFFIX "dev" CACHE STRING "Optional SemVer pre-release suffix")
"""
        self.assertTrue(MOD.is_version_only_cmake_diff(version_bump))

        mixed_change = version_bump + """\
@@ -50 +50 @@
+option(QUESAIL_NEW_FLAG "enable something" ON)
"""
        self.assertFalse(MOD.is_version_only_cmake_diff(mixed_change))
        self.assertFalse(MOD.is_version_only_cmake_diff(""))

    def test_non_push_events_always_run(self) -> None:
        for ev in ("workflow_call", "workflow_dispatch", "schedule"):
            run, _ = MOD.should_run_code_ci(
                event=ev,
                ref="refs/tags/v0.62.0",
                push_before="0" * 40,
                diff_files=["docs/release-0.62.0.md"],
            )
            self.assertTrue(run, msg=ev)

    def test_tag_push_always_runs(self) -> None:
        cmake_diff = (
            "--- a/CMakeLists.txt\n"
            "+++ b/CMakeLists.txt\n"
            "-project(Quesail VERSION 0.62.0 LANGUAGES C CXX)\n"
            "+project(Quesail VERSION 0.62.1 LANGUAGES C CXX)\n"
        )
        run, _ = MOD.should_run_code_ci(
            event="push",
            ref="refs/tags/v0.62.1",
            push_before="0" * 40,
            diff_files=["CMakeLists.txt", "docs/release-0.62.1.md"],
            cmake_diff_text=cmake_diff,
        )
        self.assertTrue(run)

        run_beta, _ = MOD.should_run_code_ci(
            event="push",
            ref="refs/tags/v0.62.1-beta.1",
            push_before="0" * 40,
            diff_files=["docs/release-0.62.1-beta.1.md"],
        )
        self.assertTrue(run_beta)

    def test_release_branch_rules(self) -> None:
        # Newly created release/* branch (all-zero before SHA) skips heavy CI.
        run, _ = MOD.should_run_code_ci(
            event="push",
            ref="refs/heads/release/0.62",
            push_before="0" * 40,
            diff_files=["src/core/database.cpp"],
        )
        self.assertFalse(run)

        # release/* branch HEAD carrying a v* release tag skips heavy CI.
        run, _ = MOD.should_run_code_ci(
            event="push",
            ref="refs/heads/release/0.62",
            push_before="a" * 40,
            head_tags=["v0.62.0"],
            diff_files=["src/core/database.cpp"],
        )
        self.assertFalse(run)

        # Subsequent hotfix push on release/* runs full CI.
        run, _ = MOD.should_run_code_ci(
            event="push",
            ref="refs/heads/release/0.62",
            push_before="a" * 40,
            head_tags=[],
            diff_files=["src/core/database.cpp"],
        )
        self.assertTrue(run)

    def test_main_version_only_skips_heavy_ci(self) -> None:
        cmake_diff = (
            "--- a/CMakeLists.txt\n"
            "+++ b/CMakeLists.txt\n"
            '-project(Quesail VERSION 0.62.0 LANGUAGES C CXX)\n'
            '+project(Quesail VERSION 0.62.0 LANGUAGES C CXX)\n'
            '-set(QUESAIL_VERSION_SUFFIX "dev" CACHE STRING "suffix")\n'
            '+set(QUESAIL_VERSION_SUFFIX "" CACHE STRING "suffix")\n'
        )
        run, _ = MOD.should_run_code_ci(
            event="push",
            ref="refs/heads/main",
            push_before="a" * 40,
            diff_files=["CMakeLists.txt", "docs/release-0.62.0.md"],
            cmake_diff_text=cmake_diff,
        )
        self.assertFalse(run)

        # Real CMakeLists.txt change still runs CI.
        run, _ = MOD.should_run_code_ci(
            event="push",
            ref="refs/heads/main",
            push_before="a" * 40,
            diff_files=["CMakeLists.txt", "docs/release-0.62.0.md"],
            cmake_diff_text="+add_subdirectory(extra)\n",
        )
        self.assertTrue(run)

        # Real code change still runs CI.
        run, _ = MOD.should_run_code_ci(
            event="push",
            ref="refs/heads/main",
            push_before="a" * 40,
            diff_files=["src/sql/compiler/outline.cpp"],
        )
        self.assertTrue(run)


if __name__ == "__main__":
    unittest.main()
