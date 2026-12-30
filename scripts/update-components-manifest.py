#!/usr/bin/env python3
"""Merge packaged worker archives into a protocol-bucketed components-manifest.json."""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import subprocess
import tarfile
import tempfile
import zipfile
from pathlib import Path


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(256 * 1024):
            h.update(chunk)
    return h.hexdigest().lower()


def read_embedded_manifest(archive_path: Path) -> dict | None:
    if archive_path.name.endswith(".zip"):
        with zipfile.ZipFile(archive_path, "r") as zf:
            for name in zf.namelist():
                if Path(name).name == "manifest.json":
                    return json.loads(zf.read(name).decode("utf-8"))
        return None
    if archive_path.name.endswith((".tar.gz", ".tgz")):
        with tarfile.open(archive_path, "r:gz") as tf:
            for member in tf.getmembers():
                if member.isfile() and Path(member.name).name == "manifest.json":
                    extracted = tf.extractfile(member)
                    if extracted:
                        return json.loads(extracted.read().decode("utf-8"))
        return None
    return None


def sign_ed25519_bytes(payload: bytes, raw_key_material: str) -> str:
    material = raw_key_material.strip()
    if not material:
        raise ValueError("Empty Ed25519 signing key material")

    # Prefer Python cryptography if installed.
    try:
        from cryptography.hazmat.primitives import serialization
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

        if len(material) == 64 and all(c in "0123456789abcdefABCDEF" for c in material):
            priv = Ed25519PrivateKey.from_private_bytes(bytes.fromhex(material))
        else:
            priv = serialization.load_pem_private_key(material.encode("utf-8"), password=None)
            if not isinstance(priv, Ed25519PrivateKey):
                raise ValueError("PEM key is not Ed25519")
        return priv.sign(payload).hex().lower()
    except ImportError:
        pass

    # Fallback to openssl pkeyutl.
    with tempfile.TemporaryDirectory(prefix="quesail-sign-") as tmp:
        tmp_path = Path(tmp)
        key_file = tmp_path / "key.pem"
        msg_file = tmp_path / "msg.bin"
        sig_file = tmp_path / "sig.bin"
        msg_file.write_bytes(payload)
        if len(material) == 64 and all(c in "0123456789abcdefABCDEF" for c in material):
            # Wrap 32-byte raw Ed25519 seed in PKCS#8 DER prefix.
            pkcs8_prefix = bytes.fromhex("302e020100300506032b657004220420")
            der = pkcs8_prefix + bytes.fromhex(material)
            der_file = tmp_path / "key.der"
            der_file.write_bytes(der)
            subprocess.check_call(
                ["openssl", "pkey", "-inform", "DER", "-in", str(der_file), "-out", str(key_file)]
            )
        else:
            key_file.write_text(material + "\n", encoding="utf-8")
        subprocess.check_call(
            ["openssl", "pkeyutl", "-sign", "-inkey", str(key_file), "-rawin",
             "-in", str(msg_file), "-out", str(sig_file)]
        )
        return sig_file.read_bytes().hex().lower()


def parse_semver_tuple(raw: str) -> tuple[int, ...]:
    s = raw.strip()
    if s.startswith(("v", "V")):
        s = s[1:]
    if "-" in s:
        s = s.split("-", 1)[0]
    if not s:
        return ()
    parts: list[int] = []
    for part in s.split("."):
        if not part.isdigit():
            return ()
        parts.append(int(part))
    return tuple(parts)


def is_strictly_older_version(incoming: str, existing: str) -> bool:
    inc = parse_semver_tuple(incoming)
    ext = parse_semver_tuple(existing)
    if not inc or not ext:
        return False
    width = max(len(inc), len(ext))
    inc_pad = inc + (0,) * (width - len(inc))
    ext_pad = ext + (0,) * (width - len(ext))
    return inc_pad < ext_pad


def load_base_manifest(path: Path | None) -> dict:
    if path and path.is_file():
        data = json.loads(path.read_text(encoding="utf-8"))
        if isinstance(data, dict) and data.get("schemaVersion") == 1 and isinstance(data.get("components"), dict):
            return data
    return {
        "schemaVersion": 1,
        "publishedAt": "",
        "components": {},
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archives-dir", type=Path, required=True)
    parser.add_argument("--repo", required=True, help="GitHub repository (owner/name)")
    parser.add_argument("--tag", required=True, help="Release tag hosting the uploaded worker archives")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--base", type=Path, default=None, help="Existing components-manifest.json to merge into")
    parser.add_argument("--skip-older", action="store_true",
                        help="Do not overwrite an existing (package, protocol) slot with an older workerVersion/engineVersion")
    parser.add_argument("--sign-key-env", default="", help="Env var holding Ed25519 private key (PEM or 64-hex seed)")
    parser.add_argument("--sig-output", type=Path, default=None, help="Signature output path (default <output>.sig)")
    args = parser.parse_args()

    manifest = load_base_manifest(args.base)
    components: dict = manifest.setdefault("components", {})

    archives = sorted(
        p for p in args.archives_dir.iterdir()
        if p.is_file() and (p.name.endswith(".tar.gz") or p.name.endswith(".tgz") or p.name.endswith(".zip"))
        and ("-Worker-" in p.name or "-Driver-" in p.name)
    )
    updated_count = 0
    for archive in archives:
        embedded = read_embedded_manifest(archive)
        if not embedded:
            print(f"Skipping {archive.name}: no embedded manifest.json")
            continue
        pkg_key = str(embedded.get("package", "")).strip()
        platform = str(embedded.get("platform", "")).strip()
        proto_ver = int(embedded.get("protocolVersion", 0) or 0)
        worker_ver = str(embedded.get("workerVersion", "")).strip()
        engine_ver = str(embedded.get("engineVersion", "")).strip()
        if not pkg_key or not platform or proto_ver < 1:
            print(f"Skipping {archive.name}: incomplete embedded manifest {embedded}")
            continue

        proto_slot = f"p{proto_ver}"
        pkg_entry = components.setdefault(pkg_key, {})
        slot_entry = pkg_entry.setdefault(proto_slot, {})
        if args.skip_older:
            existing_eng = str(slot_entry.get("engineVersion", "")).strip()
            existing_wrk = str(slot_entry.get("workerVersion", "")).strip()
            if engine_ver and existing_eng and is_strictly_older_version(engine_ver, existing_eng):
                print(f"Skipping {archive.name}: engineVersion {engine_ver} < existing {existing_eng} for {pkg_key}/{proto_slot}")
                continue
            if worker_ver and existing_wrk and is_strictly_older_version(worker_ver, existing_wrk):
                print(f"Skipping {archive.name}: workerVersion {worker_ver} < existing {existing_wrk} for {pkg_key}/{proto_slot}")
                continue
        if worker_ver:
            slot_entry["workerVersion"] = worker_ver
        if engine_ver:
            slot_entry["engineVersion"] = engine_ver
        assets = slot_entry.setdefault("assets", {})
        assets[platform] = {
            "file": archive.name,
            "url": f"https://github.com/{args.repo}/releases/download/{args.tag}/{archive.name}",
            "sha256": sha256_file(archive),
            "size": archive.stat().st_size,
        }
        updated_count += 1
        print(f"Merged {pkg_key}/{proto_slot}/{platform} -> {archive.name}")

    if updated_count == 0 and not (args.base and args.base.is_file()):
        raise SystemExit(f"No valid worker archives found in {args.archives_dir}")

    manifest["schemaVersion"] = 1
    manifest["publishedAt"] = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    rendered = (json.dumps(manifest, ensure_ascii=False, indent=2, sort_keys=True) + "\n").encode("utf-8")
    args.output.write_bytes(rendered)
    print(f"Wrote {args.output} ({updated_count} archive(s) merged)")

    if args.sign_key_env:
        key_val = os.environ.get(args.sign_key_env, "").strip()
        if key_val:
            sig_hex = sign_ed25519_bytes(rendered, key_val)
            sig_out = args.sig_output or args.output.with_suffix(args.output.suffix + ".sig")
            sig_out.write_text(sig_hex + "\n", encoding="ascii")
            print(f"Signed manifest -> {sig_out}")
        else:
            print(f"Notice: {args.sign_key_env} is unset; skipping Ed25519 signature")


if __name__ == "__main__":
    main()
