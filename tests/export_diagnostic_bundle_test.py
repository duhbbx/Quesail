import importlib.util
import pathlib
import tempfile
import unittest
import zipfile

SCRIPT = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "export-diagnostic-bundle.py"
SPEC = importlib.util.spec_from_file_location("export_diagnostic_bundle", SCRIPT)
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class ExportDiagnosticBundleTest(unittest.TestCase):
    def test_redacts_all_secret_patterns(self):
        raw = (
            "dsn=postgresql://alice:SuperPass!@db.local:5432/app\n"
            "password=InlineSecret99\n"
            "Authorization: Bearer eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9\n"
            "openai=sk-1234567890abcdef1234\n"
            "-----BEGIN RSA PRIVATE KEY-----\nMIIEpAIBAAKCAQEA...\n-----END RSA PRIVATE KEY-----\n"
        )
        scrubbed = MOD.redact_text(raw)
        for leak in ("SuperPass!", "InlineSecret99", "eyJhbGciOi", "sk-1234567890", "MIIEpAIBAAKCAQEA"):
            self.assertNotIn(leak, scrubbed)
        self.assertIn("[REDACTED]", scrubbed)
        self.assertIn("[REDACTED_PRIVATE_KEY]", scrubbed)

    def test_builds_bundle_with_bounding_and_handles_missing_dir(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            data_dir = root / "data"
            (data_dir / "crash-reports").mkdir(parents=True)
            (data_dir / "startup.log").write_text("window_show_returned\t10\t500\n", encoding="utf-8")
            (data_dir / "app.log").write_text("x" * 4096 + "\npassword=SecretTail\n", encoding="utf-8")
            (data_dir / "crash-reports" / "crash-1.txt").write_text("Bearer tok_abcdef12345678\n", encoding="utf-8")

            out_zip = root / "bundle.zip"
            included = MOD.build_bundle(data_dir, out_zip, max_bytes=1024)
            self.assertIn("logs/app.log", included)
            self.assertIn("crash-reports/crash-1.txt", included)
            self.assertIn("SYMBOLICATION_GUIDE.txt", included)

            with zipfile.ZipFile(out_zip) as zf:
                app_log = zf.read("logs/app.log").decode("utf-8")
                crash = zf.read("crash-reports/crash-1.txt").decode("utf-8")
                self.assertIn("[truncated to last 1024", app_log)
                self.assertNotIn("SecretTail", app_log)
                self.assertNotIn("tok_abcdef12345678", crash)

            missing_zip = root / "missing.zip"
            included_missing = MOD.build_bundle(root / "does-not-exist", missing_zip)
            self.assertIn("system-info.json", included_missing)


if __name__ == "__main__":
    unittest.main()
