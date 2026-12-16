#!/usr/bin/env python3
"""Self-test and dry-run validator for package manager manifest templates and generator."""

from __future__ import annotations

import hashlib
import importlib.util
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
SCRIPT_PATH = ROOT / "scripts" / "generate-package-manifests.py"
TEMPLATES_DIR = ROOT / "deploy" / "packaging"

_spec = importlib.util.spec_from_file_location("generate_package_manifests", SCRIPT_PATH)
assert _spec is not None and _spec.loader is not None
gpm = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gpm)


def _sha256(payload: bytes) -> str:
    return hashlib.sha256(payload).hexdigest().lower()


class PackageManifestGeneratorTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.tmp_path = pathlib.Path(self.tmp.name)
        self.artifacts_dir = self.tmp_path / "upload"
        self.artifacts_dir.mkdir(parents=True)

        self.version = "0.62.0"
        self.assets = {
            f"Quesail-{self.version}-macOS-Arm-Portable.zip": b"fake-macos-arm-zip",
            f"Quesail-{self.version}-macOS-Intel-Portable.zip": b"fake-macos-intel-zip",
            f"Quesail-{self.version}-Win10-x64-Setup.exe": b"fake-win10-setup-exe",
            f"Quesail-{self.version}-Win10-x64-Portable.zip": b"fake-win10-portable-zip",
        }
        sha_lines = []
        manifest_artifacts = []
        for name, content in self.assets.items():
            p = self.artifacts_dir / name
            p.write_bytes(content)
            digest = _sha256(content)
            sha_lines.append(f"{digest}  {name}\n")
            manifest_artifacts.append({
                "downloadUrl": f"https://github.com/duhbbx/Quesail/releases/download/v{self.version}/{name}",
                "sha256Hex": digest,
                "byteSize": len(content),
            })

        (self.artifacts_dir / "SHA256SUMS.txt").write_text("".join(sha_lines), encoding="utf-8")
        (self.artifacts_dir / "quesail-release-manifest.json").write_text(
            json.dumps({"version": self.version, "artifacts": manifest_artifacts}, indent=2),
            encoding="utf-8",
        )
        self.source_tarball = self.tmp_path / f"v{self.version}.tar.gz"
        self.source_tarball.write_bytes(b"fake-source-tarball")
        self.source_sha = _sha256(b"fake-source-tarball")

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def test_dry_run_does_not_write_files(self) -> None:
        out_dir = self.tmp_path / "out-dry"
        summary = gpm.generate_manifests(
            version=self.version,
            templates_dir=TEMPLATES_DIR,
            output_dir=out_dir,
            artifacts_dir=self.artifacts_dir,
            source_tarball=self.source_tarball,
            dry_run=True,
        )
        self.assertTrue(summary["dryRun"])
        self.assertEqual(set(summary["targets"].keys()), {"homebrew", "winget", "scoop", "flatpak"})
        self.assertFalse(out_dir.exists())

    def test_renders_all_four_verified_manifests(self) -> None:
        out_dir = self.tmp_path / "out-real"
        summary = gpm.generate_manifests(
            version=self.version,
            templates_dir=TEMPLATES_DIR,
            output_dir=out_dir,
            artifacts_dir=self.artifacts_dir,
            source_sha256=self.source_sha,
            dry_run=False,
        )
        self.assertFalse(summary["dryRun"])

        cask = (out_dir / "homebrew/quesail.rb").read_text(encoding="utf-8")
        self.assertIn(f'version "{self.version}"', cask)
        self.assertIn(_sha256(self.assets[f"Quesail-{self.version}-macOS-Arm-Portable.zip"]), cask)
        self.assertIn(_sha256(self.assets[f"Quesail-{self.version}-macOS-Intel-Portable.zip"]), cask)
        self.assertNotIn(":no_check", cask)

        winget = (out_dir / "winget/Quesail.Quesail.yaml").read_text(encoding="utf-8")
        self.assertIn(f"PackageVersion: {self.version}", winget)
        self.assertIn(_sha256(self.assets[f"Quesail-{self.version}-Win10-x64-Setup.exe"]).upper(), winget)

        scoop = json.loads((out_dir / "scoop/quesail.json").read_text(encoding="utf-8"))
        self.assertEqual(scoop["version"], self.version)
        self.assertEqual(
            scoop["architecture"]["64bit"]["hash"],
            _sha256(self.assets[f"Quesail-{self.version}-Win10-x64-Portable.zip"]),
        )

        flatpak = (out_dir / "flatpak/io.quesail.Quesail.yml").read_text(encoding="utf-8")
        self.assertIn("app-id: io.quesail.Quesail", flatpak)
        self.assertIn(f"sha256: {self.source_sha}", flatpak)
        self.assertIn(f"https://github.com/duhbbx/Quesail/archive/refs/tags/v{self.version}.tar.gz", flatpak)

    def test_prerelease_version_and_cli_execution(self) -> None:
        out_dir = self.tmp_path / "out-cli"
        proc = subprocess.run(
            [
                sys.executable,
                str(SCRIPT_PATH),
                "--version",
                "0.62.0-beta.1",
                "--asset-version",
                "0.62.0",
                "--dir",
                str(self.artifacts_dir),
                "--source-tarball",
                str(self.source_tarball),
                "--output-dir",
                str(out_dir),
                "--dry-run",
                "--json-summary",
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        payload = json.loads(proc.stdout)
        self.assertEqual(payload["tag"], "v0.62.0-beta.1")
        self.assertEqual(payload["assetVersion"], "0.62.0")

    def test_rejects_missing_or_tampered_checksums(self) -> None:
        sums_file = self.artifacts_dir / "SHA256SUMS.txt"
        raw_sums = sums_file.read_text(encoding="utf-8")
        flipped = ("1" if raw_sums[0] == "0" else "0") + raw_sums[1:]
        sums_file.write_text(flipped, encoding="utf-8")
        with self.assertRaises(gpm.ManifestError):
            gpm.generate_manifests(
                version=self.version,
                templates_dir=TEMPLATES_DIR,
                output_dir=self.tmp_path / "out-err",
                artifacts_dir=self.artifacts_dir,
                source_sha256=self.source_sha,
                dry_run=True,
            )


if __name__ == "__main__":
    unittest.main(verbosity=2)
