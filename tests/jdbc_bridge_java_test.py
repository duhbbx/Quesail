import pathlib
import shutil
import subprocess
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
PROD_JAVA_FILES = [
    REPO_ROOT / "src" / "drivers" / "jdbc" / "GaussDriverResolver.java",
    REPO_ROOT / "src" / "drivers" / "jdbc" / "DamengTls.java",
    REPO_ROOT / "src" / "drivers" / "jdbc" / "ServerOutputCollector.java",
]
TEST_JAVA_FILES = [
    REPO_ROOT / "tests" / "java" / "dm" / "jdbc" / "driver" / "DmdbConnection.java",
    REPO_ROOT / "tests" / "java" / "app" / "quesail" / "jdbc" / "JdbcBridgeUnitTest.java",
]


class JdbcBridgeJavaUnitTest(unittest.TestCase):
    def test_java_helpers(self):
        javac = shutil.which("javac")
        java = shutil.which("java")
        if not javac or not java:
            self.skipTest("javac/java not available in PATH")

        sources = PROD_JAVA_FILES + TEST_JAVA_FILES
        for src in sources:
            self.assertTrue(src.is_file(), f"Missing Java source: {src}")

        with tempfile.TemporaryDirectory(prefix="quesail-jdbc-test-") as build_dir:
            compile_cmd = [
                javac,
                "-encoding",
                "UTF-8",
                "-d",
                build_dir,
                *[str(src) for src in sources],
            ]
            compile_proc = subprocess.run(
                compile_cmd,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(
                compile_proc.returncode,
                0,
                f"javac failed:\nstdout:\n{compile_proc.stdout}\nstderr:\n{compile_proc.stderr}",
            )

            run_cmd = [
                java,
                "-cp",
                build_dir,
                "app.quesail.jdbc.JdbcBridgeUnitTest",
            ]
            run_proc = subprocess.run(
                run_cmd,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(
                run_proc.returncode,
                0,
                f"java unit test failed:\nstdout:\n{run_proc.stdout}\nstderr:\n{run_proc.stderr}",
            )
            self.assertIn("PASSED ", run_proc.stdout)


if __name__ == "__main__":
    unittest.main()
