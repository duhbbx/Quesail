#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Quesail Contributors
"""End-to-end validation suite for scripts/generate-package-manifests.py (all 5 targets)."""

from __future__ import annotations

import hashlib
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

try:
    import yaml  # type: ignore[import-untyped]
except ImportError:
    yaml = None

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
GENERATOR = REPO_ROOT / "scripts" / "generate-package-manifests.py"

EXPECTED_MANIFESTS = (
    "homebrew/quesail.rb",
    "homebrew/quesail-cli.rb",
    "winget/Quesail.Quesail.yaml",
    "scoop/quesail.json",
    "flatpak/io.quesail.Quesail.yml",
)
PLACEHOLDER_RE = re.compile(r"\{\{[A-Z0-9_]+\}\}")
HEX64_LOWER_RE = re.compile(r"^[0-9a-f]{64}$")
HEX64_UPPER_RE = re.compile(r"^[0-9A-F]{64}$")


def _sha256_lower(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().lower()


def _create_synthetic_release(root: pathlib.Path, version: str) -> tuple[pathlib.Path, pathlib.Path, dict[str, str], str]:
    artifacts_dir = root / "artifacts"
    artifacts_dir.mkdir(parents=True, exist_ok=True)

    payloads = {
        f"Quesail-{version}-macOS-Arm-Portable.zip": b"synthetic-macos-arm-zip",
        f"Quesail-{version}-macOS-Intel-Portable.zip": b"synthetic-macos-intel-zip",
        f"Quesail-{version}-Win10-x64-Setup.exe": b"synthetic-win10-setup-exe",
        f"Quesail-{version}-Win10-x64-Portable.zip": b"synthetic-win10-portable-zip",
    }

    digests: dict[str, str] = {}
    sum_lines: list[str] = []
    manifest_entries: list[dict[str, object]] = []
    for name, content in payloads.items():
        (artifacts_dir / name).write_bytes(content)
        digest = _sha256_lower(content)
        digests[name] = digest
        sum_lines.append(f"{digest}  {name}\n")
        manifest_entries.append({
            "downloadUrl": f"https://github.com/duhbbx/Quesail/releases/download/v{version}/{name}",
            "sha256Hex": digest,
            "byteSize": len(content),
        })

    (artifacts_dir / "SHA256SUMS.txt").write_text("".join(sum_lines), encoding="utf-8")
    (artifacts_dir / "quesail-release-manifest.json").write_text(
        json.dumps({"version": version, "artifacts": manifest_entries}, indent=2),
        encoding="utf-8",
    )

    source_tarball = root / f"v{version}.tar.gz"
    source_bytes = b"synthetic-source-tarball-payload"
    source_tarball.write_bytes(source_bytes)
    source_sha = _sha256_lower(source_bytes)

    return artifacts_dir, source_tarball, digests, source_sha


def _run_generator(args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(GENERATOR), *args],
        capture_output=True,
        text=True,
        check=False,
    )


class PackageManifestScriptTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.tmp_path = pathlib.Path(self.tmp.name)
        self.version = "0.99.0"
        self.tag = f"v{self.version}"
        (
            self.artifacts_dir,
            self.source_tarball,
            self.digests,
            self.source_sha,
        ) = _create_synthetic_release(self.tmp_path, self.version)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def test_dry_run_validates_all_five_targets_without_writing(self) -> None:
        out_dir = self.tmp_path / "dry-out"
        proc = _run_generator([
            "--version", self.version,
            "--tag", self.tag,
            "--repo", "duhbbx/Quesail",
            "--dir", str(self.artifacts_dir),
            "--source-tarball", str(self.source_tarball),
            "--targets", "all",
            "--output-dir", str(out_dir),
            "--dry-run",
            "--json-summary",
        ])
        self.assertEqual(proc.returncode, 0, msg=proc.stderr or proc.stdout)
        summary = json.loads(proc.stdout)
        self.assertTrue(summary["dryRun"])
        self.assertEqual(summary["version"], self.version)
        self.assertEqual(summary["tag"], self.tag)
        self.assertEqual(
            set(summary["targets"].keys()),
            {"homebrew", "homebrew-cli", "winget", "scoop", "flatpak"},
        )
        self.assertFalse(out_dir.exists(), "dry-run must not create output directory")
        for target, meta in summary["targets"].items():
            self.assertFalse(meta["written"], f"{target} must not be marked written in dry-run")
            self.assertGreater(meta["bytes"], 0, f"{target} rendered output must be non-empty")

    def test_render_all_five_manifests_and_validate_contents(self) -> None:
        out_dir = self.tmp_path / "rendered"
        proc = _run_generator([
            "--version", self.version,
            "--tag", self.tag,
            "--repo", "duhbbx/Quesail",
            "--dir", str(self.artifacts_dir),
            "--source-tarball", str(self.source_tarball),
            "--targets", "all",
            "--output-dir", str(out_dir),
            "--json-summary",
        ])
        self.assertEqual(proc.returncode, 0, msg=proc.stderr or proc.stdout)

        for rel in EXPECTED_MANIFESTS:
            path = out_dir / rel
            self.assertTrue(path.is_file(), f"missing manifest: {rel}")
            text = path.read_text(encoding="utf-8")
            leftover = PLACEHOLDER_RE.findall(text)
            self.assertEqual(leftover, [], f"leftover placeholders in {rel}: {leftover}")

        # 1. Homebrew Cask
        cask_path = out_dir / "homebrew/quesail.rb"
        cask_text = cask_path.read_text(encoding="utf-8")
        self.assertIn(f'version "{self.version}"', cask_text)
        self.assertIn(self.digests[f"Quesail-{self.version}-macOS-Arm-Portable.zip"], cask_text)
        self.assertIn(self.digests[f"Quesail-{self.version}-macOS-Intel-Portable.zip"], cask_text)
        self.assertNotIn(":no_check", cask_text)

        # 2. Homebrew CLI Formula
        formula_path = out_dir / "homebrew/quesail-cli.rb"
        formula_text = formula_path.read_text(encoding="utf-8")
        self.assertIn("class QuesailCli < Formula", formula_text)
        self.assertIn(f'version "{self.version}"', formula_text)
        self.assertIn(f'sha256 "{self.source_sha}"', formula_text)

        ruby = shutil.which("ruby")
        if ruby:
            for rb_path in (cask_path, formula_path):
                rb_check = subprocess.run([ruby, "-c", str(rb_path)], capture_output=True, text=True, check=False)
                self.assertEqual(
                    rb_check.returncode,
                    0,
                    msg=f"ruby -c failed for {rb_path.name}: {rb_check.stderr or rb_check.stdout}",
                )

        # 3. Scoop JSON
        scoop_text = (out_dir / "scoop/quesail.json").read_text(encoding="utf-8")
        scoop_doc = json.loads(scoop_text)
        self.assertEqual(scoop_doc["version"], self.version)
        scoop_arch = scoop_doc["architecture"]["64bit"]
        self.assertRegex(scoop_arch["hash"], HEX64_LOWER_RE)
        self.assertEqual(scoop_arch["hash"], self.digests[f"Quesail-{self.version}-Win10-x64-Portable.zip"])
        self.assertTrue(scoop_arch["url"].startswith("https://"))
        self.assertIn("quesail.exe", scoop_doc["bin"])

        # 4. Winget YAML
        winget_text = (out_dir / "winget/Quesail.Quesail.yaml").read_text(encoding="utf-8")
        self.assertIn("PackageIdentifier: Quesail.Quesail", winget_text)
        self.assertIn(f"PackageVersion: {self.version}", winget_text)
        expected_win_sha = self.digests[f"Quesail-{self.version}-Win10-x64-Setup.exe"].upper()
        self.assertIn(f"InstallerSha256: {expected_win_sha}", winget_text)
        sha_m = re.search(r"^\s*InstallerSha256:\s+([0-9A-F]{64})\s*$", winget_text, re.MULTILINE)
        self.assertIsNotNone(sha_m)
        self.assertRegex(sha_m.group(1), HEX64_UPPER_RE)
        self.assertIn("ManifestType: singleton", winget_text)
        self.assertIn("ManifestVersion: 1.6.0", winget_text)
        if yaml is not None:
            winget_doc = yaml.safe_load(winget_text)
            self.assertEqual(winget_doc["PackageIdentifier"], "Quesail.Quesail")
            self.assertEqual(str(winget_doc["PackageVersion"]), self.version)
            self.assertEqual(winget_doc["Installers"][0]["InstallerSha256"], expected_win_sha)

        # 5. Flatpak YAML
        flatpak_text = (out_dir / "flatpak/io.quesail.Quesail.yml").read_text(encoding="utf-8")
        self.assertIn("app-id: io.quesail.Quesail", flatpak_text)
        self.assertIn(f"sha256: {self.source_sha}", flatpak_text)
        self.assertIn(f"https://github.com/duhbbx/Quesail/archive/refs/tags/{self.tag}.tar.gz", flatpak_text)
        if yaml is not None:
            flatpak_doc = yaml.safe_load(flatpak_text)
            self.assertEqual(flatpak_doc["app-id"], "io.quesail.Quesail")
            self.assertEqual(flatpak_doc["modules"][0]["sources"][0]["sha256"], self.source_sha)

    def test_prerelease_dry_run_supports_asset_version(self) -> None:
        proc = _run_generator([
            "--version", "0.99.0-beta.1",
            "--asset-version", self.version,
            "--tag", "v0.99.0-beta.1",
            "--dir", str(self.artifacts_dir),
            "--source-tarball", str(self.source_tarball),
            "--targets", "all",
            "--output-dir", str(self.tmp_path / "beta-dry"),
            "--dry-run",
            "--json-summary",
        ])
        self.assertEqual(proc.returncode, 0, msg=proc.stderr or proc.stdout)
        summary = json.loads(proc.stdout)
        self.assertEqual(summary["version"], "0.99.0-beta.1")
        self.assertEqual(summary["assetVersion"], self.version)
        self.assertEqual(summary["tag"], "v0.99.0-beta.1")

    def test_error_on_invalid_version(self) -> None:
        proc = _run_generator([
            "--version", "not-a-semver",
            "--dir", str(self.artifacts_dir),
            "--source-tarball", str(self.source_tarball),
            "--targets", "all",
            "--output-dir", str(self.tmp_path / "err-ver"),
            "--dry-run",
        ])
        self.assertNotEqual(proc.returncode, 0, "invalid version must exit non-zero")
        self.assertIn("Invalid version", proc.stderr)

    def test_error_on_missing_checksum(self) -> None:
        incomplete = self.tmp_path / "incomplete"
        incomplete.mkdir()
        (incomplete / "SHA256SUMS.txt").write_text(
            f"{self.digests[f'Quesail-{self.version}-macOS-Arm-Portable.zip']}  Quesail-{self.version}-macOS-Arm-Portable.zip\n",
            encoding="utf-8",
        )
        proc = _run_generator([
            "--version", self.version,
            "--dir", str(incomplete),
            "--source-tarball", str(self.source_tarball),
            "--targets", "all",
            "--output-dir", str(self.tmp_path / "err-missing"),
            "--dry-run",
        ])
        self.assertNotEqual(proc.returncode, 0, "missing asset checksum must exit non-zero")
        self.assertIn("Missing checksum", proc.stderr)

    def test_error_on_missing_source_checksum(self) -> None:
        proc = _run_generator([
            "--version", self.version,
            "--dir", str(self.artifacts_dir),
            "--targets", "homebrew-cli,flatpak",
            "--output-dir", str(self.tmp_path / "err-src"),
            "--dry-run",
        ])
        self.assertNotEqual(proc.returncode, 0, "missing source checksum must exit non-zero")
        self.assertIn("source-sha256", proc.stderr)


if __name__ == "__main__":
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(PackageManifestScriptTest)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    raise SystemExit(0 if result.wasSuccessful() else 1)
