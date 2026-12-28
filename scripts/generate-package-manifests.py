#!/usr/bin/env python3
"""Render and verify versioned package manager manifests (Homebrew, Winget, Scoop, Flatpak)."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import sys
from typing import Any

SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
SEMVER_RE = re.compile(r"^(\d+\.\d+\.\d+)(?:-((?:beta|rc)\.\d+))?$")
PLACEHOLDER_RE = re.compile(r"\{\{[A-Z0-9_]+\}\}")
ALL_TARGETS = ("homebrew", "homebrew-cli", "winget", "scoop", "flatpak")

TEMPLATE_REL_PATHS = {
    "homebrew": pathlib.Path("homebrew/quesail.rb.tmpl"),
    "homebrew-cli": pathlib.Path("homebrew/quesail-cli.rb.tmpl"),
    "winget": pathlib.Path("winget/quesail.yaml.tmpl"),
    "scoop": pathlib.Path("scoop/quesail.json.tmpl"),
    "flatpak": pathlib.Path("flatpak/io.quesail.Quesail.yml.tmpl"),
}

OUTPUT_REL_PATHS = {
    "homebrew": pathlib.Path("homebrew/quesail.rb"),
    "homebrew-cli": pathlib.Path("homebrew/quesail-cli.rb"),
    "winget": pathlib.Path("winget/Quesail.Quesail.yaml"),
    "scoop": pathlib.Path("scoop/quesail.json"),
    "flatpak": pathlib.Path("flatpak/io.quesail.Quesail.yml"),
}


class ManifestError(ValueError):
    """Raised when input checksums, template placeholders, or rendered manifests fail validation."""


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def parse_sha256sums(text: str) -> dict[str, str]:
    """Parse standard sha256sum / shasum output lines into {filename: lowercase_hex}."""
    checksums: dict[str, str] = {}
    for line_no, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        m = re.match(r"^([0-9a-fA-F]{64})\s+\*?(.+)$", line)
        if not m:
            raise ManifestError(f"Invalid SHA256SUMS line {line_no}: {raw!r}")
        digest = m.group(1).lower()
        name = pathlib.PurePosixPath(m.group(2).strip().replace("\\", "/")).name
        checksums[name] = digest
    return checksums


def load_checksums(
    checksums_path: pathlib.Path | None,
    manifest_path: pathlib.Path | None,
    artifacts_dir: pathlib.Path | None,
) -> dict[str, str]:
    """Collect verified SHA-256 digests from SHA256SUMS, release manifest, sidecars, or files."""
    digests: dict[str, str] = {}

    if artifacts_dir is not None:
        if not artifacts_dir.is_dir():
            raise ManifestError(f"Artifacts directory does not exist: {artifacts_dir}")
        default_sums = artifacts_dir / "SHA256SUMS.txt"
        if checksums_path is None and default_sums.is_file():
            checksums_path = default_sums
        default_manifest = artifacts_dir / "quesail-release-manifest.json"
        if manifest_path is None and default_manifest.is_file():
            manifest_path = default_manifest

    if checksums_path is not None:
        if not checksums_path.is_file():
            raise ManifestError(f"Checksum file not found: {checksums_path}")
        digests.update(parse_sha256sums(checksums_path.read_text(encoding="utf-8")))

    if manifest_path is not None:
        if not manifest_path.is_file():
            raise ManifestError(f"Release manifest not found: {manifest_path}")
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
        for entry in data.get("artifacts", []):
            url = str(entry.get("downloadUrl", ""))
            digest = str(entry.get("sha256Hex", "")).lower()
            filename = pathlib.PurePosixPath(url).name
            if filename and SHA256_RE.fullmatch(digest):
                if filename in digests and digests[filename] != digest:
                    raise ManifestError(
                        f"Checksum mismatch for {filename} between SHA256SUMS and release manifest"
                    )
                digests[filename] = digest

    if artifacts_dir is not None:
        for sidecar in sorted(artifacts_dir.glob("*.sha256")):
            parsed = parse_sha256sums(sidecar.read_text(encoding="utf-8"))
            for name, digest in parsed.items():
                if name in digests and digests[name] != digest:
                    raise ManifestError(f"Checksum mismatch in sidecar {sidecar.name} for {name}")
                digests[name] = digest
        for item in sorted(artifacts_dir.iterdir()):
            if not item.is_file():
                continue
            low = item.name.lower()
            if low.endswith((".sha256", ".json", ".txt", ".xml", ".md")):
                continue
            if item.name not in digests:
                digests[item.name] = sha256_file(item)

    if not digests:
        raise ManifestError("No artifact checksums found from --checksums, --manifest, or --dir")
    return digests


def find_first_asset(digests: dict[str, str], candidates: list[str], label: str) -> tuple[str, str]:
    for name in candidates:
        if name in digests:
            digest = digests[name].lower()
            if not SHA256_RE.fullmatch(digest):
                raise ManifestError(f"Invalid SHA-256 digest for {name}: {digest!r}")
            return name, digest
    raise ManifestError(f"Missing checksum for {label} (tried: {', '.join(candidates)})")


def validate_rendered_manifest(target: str, content: str) -> None:
    leftover = PLACEHOLDER_RE.findall(content)
    if leftover:
        raise ManifestError(f"{target}: unresolved template placeholders: {', '.join(sorted(set(leftover)))}")

    if target == "homebrew":
        if ":no_check" in content:
            raise ManifestError("homebrew: cask must not use :no_check")
        if 'cask "quesail" do' not in content:
            raise ManifestError("homebrew: missing cask header")
        arm_m = re.search(r'arm:\s+"([0-9a-f]{64})"', content)
        intel_m = re.search(r'intel:\s+"([0-9a-f]{64})"', content)
        if not arm_m or not intel_m:
            raise ManifestError("homebrew: missing 64-char sha256 digests for arm/intel")
        if 'app "Quesail.app"' not in content:
            raise ManifestError("homebrew: missing app stanza")
    elif target == "homebrew-cli":
        if "class QuesailCli < Formula" not in content:
            raise ManifestError("homebrew-cli: missing Formula header")
        sha_m = re.search(r'sha256\s+"([0-9a-f]{64})"', content)
        if not sha_m:
            raise ManifestError("homebrew-cli: missing 64-char lowercase sha256")
        if 'bin.install "build/quesail-cli"' not in content:
            raise ManifestError("homebrew-cli: missing quesail-cli install step")
    elif target == "winget":
        for key in (
            "PackageIdentifier: Quesail.Quesail",
            "PackageVersion:",
            "InstallerUrl: https://",
            "InstallerSha256:",
            "ManifestType: singleton",
            "ManifestVersion: 1.6.0",
        ):
            if key not in content:
                raise ManifestError(f"winget: missing required field {key!r}")
        sha_m = re.search(r"^    InstallerSha256:\s+([0-9A-F]{64})\s*$", content, re.MULTILINE)
        if not sha_m:
            raise ManifestError("winget: InstallerSha256 must be 64 uppercase hex characters")
    elif target == "scoop":
        try:
            doc = json.loads(content)
        except json.JSONDecodeError as exc:
            raise ManifestError(f"scoop: invalid JSON ({exc})") from exc
        arch64 = doc.get("architecture", {}).get("64bit", {})
        if not SHA256_RE.fullmatch(str(arch64.get("hash", ""))):
            raise ManifestError("scoop: architecture.64bit.hash must be 64 lowercase hex characters")
        if not str(arch64.get("url", "")).startswith("https://"):
            raise ManifestError("scoop: architecture.64bit.url must be HTTPS")
        if "quesail.exe" not in doc.get("bin", []):
            raise ManifestError("scoop: bin must include quesail.exe")
    elif target == "flatpak":
        if "app-id: io.quesail.Quesail" not in content:
            raise ManifestError("flatpak: missing app-id io.quesail.Quesail")
        sha_m = re.search(r"^\s+sha256:\s+([0-9a-f]{64})\s*$", content, re.MULTILINE)
        if not sha_m:
            raise ManifestError("flatpak: missing valid 64-char lowercase sha256")
        if "type: archive" not in content or "url: https://" not in content:
            raise ManifestError("flatpak: missing HTTPS archive source")


def render_template(template_text: str, variables: dict[str, str]) -> str:
    rendered = template_text
    for key, value in variables.items():
        rendered = rendered.replace(f"{{{{{key}}}}}", value)
    return rendered


def build_variables(
    version: str,
    asset_version: str,
    tag: str,
    repo: str,
    targets: tuple[str, ...],
    digests: dict[str, str],
    source_tarball_url: str,
    source_sha256: str,
) -> dict[str, str]:
    m = SEMVER_RE.fullmatch(version)
    if not m:
        raise ManifestError(f"Invalid version {version!r}; expected X.Y.Z or X.Y.Z-beta.N / -rc.N")

    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repo):
        raise ManifestError(f"Invalid GitHub repo {repo!r}")

    variables: dict[str, str] = {
        "VERSION": version,
        "ASSET_VERSION": asset_version or m.group(1),
        "TAG": tag or f"v{version}",
        "REPO": repo,
    }
    av = variables["ASSET_VERSION"]

    if "homebrew" in targets:
        arm_name, arm_sha = find_first_asset(
            digests, [f"Quesail-{av}-macOS-Arm-Portable.zip"], "macOS Arm portable zip"
        )
        intel_name, intel_sha = find_first_asset(
            digests, [f"Quesail-{av}-macOS-Intel-Portable.zip"], "macOS Intel portable zip"
        )
        variables.update({
            "MACOS_ARM_ASSET": arm_name,
            "MACOS_ARM_SHA256": arm_sha,
            "MACOS_INTEL_ASSET": intel_name,
            "MACOS_INTEL_SHA256": intel_sha,
        })

    if "winget" in targets:
        win_setup_name, win_setup_sha = find_first_asset(
            digests,
            [f"Quesail-{av}-Win10-x64-Setup.exe", f"Quesail-{av}-Win11-x64-Setup.exe"],
            "Windows x64 installer",
        )
        variables.update({
            "WIN_SETUP_ASSET": win_setup_name,
            "WIN_SETUP_SHA256_UPPER": win_setup_sha.upper(),
        })

    if "scoop" in targets:
        win_zip_name, win_zip_sha = find_first_asset(
            digests,
            [f"Quesail-{av}-Win10-x64-Portable.zip", f"Quesail-{av}-Win11-x64-Portable.zip"],
            "Windows x64 portable zip",
        )
        extract_dir = "Quesail-Win11-x64" if "Win11" in win_zip_name else "Quesail-Win10-x64"
        variables.update({
            "WIN_PORTABLE_ASSET": win_zip_name,
            "WIN_PORTABLE_SHA256": win_zip_sha,
            "WIN_PORTABLE_EXTRACT_DIR": extract_dir,
        })

    if "flatpak" in targets or "homebrew-cli" in targets:
        resolved_url = source_tarball_url or f"https://github.com/{repo}/archive/refs/tags/{variables['TAG']}.tar.gz"
        resolved_sha = source_sha256.lower().strip()
        if not resolved_sha:
            for candidate in (
                f"Quesail-{av}-Source.tar.gz",
                f"Quesail-{version}-Source.tar.gz",
                f"{variables['TAG']}.tar.gz",
            ):
                if candidate in digests:
                    resolved_sha = digests[candidate]
                    break
        if not SHA256_RE.fullmatch(resolved_sha):
            raise ManifestError(
                "Flatpak / Homebrew-CLI manifest requires a valid 64-char --source-sha256 (or source archive checksum in SHA256SUMS.txt)"
            )
        variables.update({
            "SOURCE_TARBALL_URL": resolved_url,
            "SOURCE_TARBALL_SHA256": resolved_sha,
        })

    return variables


def generate_manifests(
    *,
    version: str,
    asset_version: str = "",
    tag: str = "",
    repo: str = "duhbbx/Quesail",
    templates_dir: pathlib.Path,
    output_dir: pathlib.Path,
    targets: tuple[str, ...] = ALL_TARGETS,
    checksums_path: pathlib.Path | None = None,
    manifest_path: pathlib.Path | None = None,
    artifacts_dir: pathlib.Path | None = None,
    source_tarball: pathlib.Path | None = None,
    source_tarball_url: str = "",
    source_sha256: str = "",
    dry_run: bool = False,
) -> dict[str, Any]:
    digests = load_checksums(checksums_path, manifest_path, artifacts_dir)
    if source_tarball is not None:
        if not source_tarball.is_file():
            raise ManifestError(f"Source tarball not found: {source_tarball}")
        computed_src = sha256_file(source_tarball)
        if source_sha256 and source_sha256.lower() != computed_src:
            raise ManifestError("--source-sha256 does not match --source-tarball digest")
        source_sha256 = computed_src

    variables = build_variables(
        version=version,
        asset_version=asset_version,
        tag=tag,
        repo=repo,
        targets=targets,
        digests=digests,
        source_tarball_url=source_tarball_url,
        source_sha256=source_sha256,
    )

    rendered_outputs: dict[str, dict[str, Any]] = {}
    for target in targets:
        tmpl_path = templates_dir / TEMPLATE_REL_PATHS[target]
        if not tmpl_path.is_file():
            raise ManifestError(f"Template file missing: {tmpl_path}")
        rendered = render_template(tmpl_path.read_text(encoding="utf-8"), variables)
        validate_rendered_manifest(target, rendered)
        out_path = output_dir / OUTPUT_REL_PATHS[target]
        if not dry_run:
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_text(rendered, encoding="utf-8")
        rendered_outputs[target] = {
            "template": str(tmpl_path),
            "output": str(out_path),
            "bytes": len(rendered.encode("utf-8")),
            "written": not dry_run,
        }

    return {
        "version": version,
        "assetVersion": variables["ASSET_VERSION"],
        "tag": variables["TAG"],
        "repo": repo,
        "dryRun": dry_run,
        "targets": rendered_outputs,
    }


def parse_targets(raw: str) -> tuple[str, ...]:
    if raw.strip().lower() == "all":
        return ALL_TARGETS
    parts = tuple(p.strip().lower() for p in raw.split(",") if p.strip())
    if not parts:
        raise ManifestError("At least one target must be specified")
    unknown = [p for p in parts if p not in ALL_TARGETS]
    if unknown:
        raise ManifestError(f"Unknown target(s): {', '.join(unknown)}")
    return parts


def main() -> int:
    root = pathlib.Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(
        description="Render verified Homebrew, Winget, Scoop, and Flatpak manifests from release checksums."
    )
    parser.add_argument("--version", required=True, help="Release version (e.g. 0.62.0 or 0.62.0-beta.1)")
    parser.add_argument("--asset-version", default="", help="Optional numeric asset version (defaults to SemVer core)")
    parser.add_argument("--tag", default="", help="Git release tag (defaults to v<version>)")
    parser.add_argument("--repo", default="duhbbx/Quesail", help="GitHub repository owner/name")
    parser.add_argument("--dir", type=pathlib.Path, default=None, help="Release upload directory containing artifacts/SHA256SUMS.txt")
    parser.add_argument("--checksums", type=pathlib.Path, default=None, help="Path to SHA256SUMS.txt")
    parser.add_argument("--manifest", type=pathlib.Path, default=None, help="Path to quesail-release-manifest.json")
    parser.add_argument("--source-tarball", type=pathlib.Path, default=None, help="Optional source tarball path to hash for Flatpak")
    parser.add_argument("--source-tarball-url", default="", help="Optional source tarball URL override for Flatpak")
    parser.add_argument("--source-sha256", default="", help="Source archive SHA-256 hex for Flatpak")
    parser.add_argument("--templates-dir", type=pathlib.Path, default=root / "deploy" / "packaging")
    parser.add_argument("--output-dir", type=pathlib.Path, default=root / "dist" / "package-manifests")
    parser.add_argument("--targets", default="all", help="Comma-separated targets: homebrew,homebrew-cli,winget,scoop,flatpak or all")
    parser.add_argument("--dry-run", action="store_true", help="Validate and render in memory without writing output files")
    parser.add_argument("--sync-repo-packaging", action="store_true", help="Mirror generated manifests into packaging/ directory")
    parser.add_argument("--json-summary", action="store_true", help="Print machine-readable JSON summary")
    args = parser.parse_args()

    try:
        summary = generate_manifests(
            version=args.version,
            asset_version=args.asset_version,
            tag=args.tag,
            repo=args.repo,
            templates_dir=args.templates_dir,
            output_dir=args.output_dir,
            targets=parse_targets(args.targets),
            checksums_path=args.checksums,
            manifest_path=args.manifest,
            artifacts_dir=args.dir,
            source_tarball=args.source_tarball,
            source_tarball_url=args.source_tarball_url,
            source_sha256=args.source_sha256,
            dry_run=args.dry_run,
        )
    except ManifestError as exc:
        sys.stderr.write(f"Error: {exc}\n")
        return 1

    if args.sync_repo_packaging and not args.dry_run:
        pkg_dir = root / "packaging"
        for target, meta in summary["targets"].items():
            src = pathlib.Path(meta["output"])
            rel = OUTPUT_REL_PATHS[target]
            if target == "winget":
                dst = pkg_dir / "winget" / "quesail.yaml"
            elif target == "flatpak":
                dst = pkg_dir / "flatpak" / "app.quesail.Database.yml"
            else:
                dst = pkg_dir / rel
            if src.is_file():
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_text(src.read_text(encoding="utf-8"), encoding="utf-8")

    if args.json_summary:
        print(json.dumps(summary, indent=2, ensure_ascii=False))
    else:
        mode = "DRY-RUN" if args.dry_run else "GENERATED"
        print(f"[{mode}] {len(summary['targets'])} package manifest(s) for Quesail {summary['version']} ({summary['tag']}):")
        for target, meta in summary["targets"].items():
            print(f"  - {target}: {meta['output']} ({meta['bytes']} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
