#!/usr/bin/env python3
"""Quesail plugin manifest SHA-256 & Ed25519 signing/verification helper (RFC 8032)."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import secrets
import sys
from typing import Any

# Pure-Python RFC 8032 Ed25519 implementation (matches OpenSSL EVP_PKEY_ED25519).
_P = (1 << 255) - 19
_Q = (1 << 252) + 27742317777372353535851937790883648493
_D = (-121665 * pow(121666, _P - 2, _P)) % _P
_I = pow(2, (_P - 1) // 4, _P)
_BY = (4 * pow(5, _P - 2, _P)) % _P


def _xrecover(y: int) -> int:
    xx = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P)
    x = pow(xx, (_P + 3) // 8, _P)
    if (x * x - xx) % _P != 0:
        x = (x * _I) % _P
    if x % 2 != 0:
        x = _P - x
    return x


_BX = _xrecover(_BY)
_B = (_BX % _P, _BY % _P, 1, (_BX * _BY) % _P)


def _edwards_add(p1: tuple[int, int, int, int], p2: tuple[int, int, int, int]) -> tuple[int, int, int, int]:
    x1, y1, z1, t1 = p1
    x2, y2, z2, t2 = p2
    a = ((y1 - x1) * (y2 - x2)) % _P
    b = ((y1 + x1) * (y2 + x2)) % _P
    c = (t1 * 2 * _D * t2) % _P
    d = (z1 * 2 * z2) % _P
    e = b - a
    f = d - c
    g = d + c
    h = b + a
    return ((e * f) % _P, (g * h) % _P, (f * g) % _P, (e * h) % _P)


def _scalarmult(pt: tuple[int, int, int, int], e: int) -> tuple[int, int, int, int]:
    res = (0, 1, 1, 0)
    cur = pt
    while e > 0:
        if e & 1:
            res = _edwards_add(res, cur)
        cur = _edwards_add(cur, cur)
        e >>= 1
    return res


def _encode_point(pt: tuple[int, int, int, int]) -> bytes:
    x, y, z, _ = pt
    zi = pow(z, _P - 2, _P)
    xp = (x * zi) % _P
    yp = (y * zi) % _P
    bits = yp | ((xp & 1) << 255)
    return bits.to_bytes(32, "little")


def _decode_point(raw: bytes) -> tuple[int, int, int, int]:
    if len(raw) != 32:
        raise ValueError("Ed25519 point must be 32 bytes")
    val = int.from_bytes(raw, "little")
    y = val & ((1 << 255) - 1)
    if y >= _P:
        raise ValueError("Invalid y coordinate")
    x = _xrecover(y)
    if (x & 1) != (val >> 255):
        x = _P - x
    pt = (x, y, 1, (x * y) % _P)
    # Check curve equation: -x^2 + y^2 == 1 + d*x^2*y^2 (mod p)
    if (-x * x + y * y - 1 - _D * x * x * y * y) % _P != 0:
        raise ValueError("Point not on Ed25519 curve")
    return pt


def _secret_expand(seed: bytes) -> tuple[int, bytes]:
    if len(seed) != 32:
        raise ValueError("Ed25519 private seed must be 32 bytes")
    digest = hashlib.sha512(seed).digest()
    a = int.from_bytes(digest[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, digest[32:]


def ed25519_keygen() -> tuple[str, str]:
    seed = secrets.token_bytes(32)
    a, _ = _secret_expand(seed)
    pub = _encode_point(_scalarmult(_B, a))
    return pub.hex(), seed.hex()


def ed25519_public_from_seed(seed_hex: str) -> str:
    seed = bytes.fromhex(seed_hex.strip())
    a, _ = _secret_expand(seed)
    return _encode_point(_scalarmult(_B, a)).hex()


def ed25519_sign(message: bytes, seed_hex: str) -> str:
    seed = bytes.fromhex(seed_hex.strip())
    a, prefix = _secret_expand(seed)
    pub = _encode_point(_scalarmult(_B, a))
    r = int.from_bytes(hashlib.sha512(prefix + message).digest(), "little") % _Q
    r_pt = _encode_point(_scalarmult(_B, r))
    k = int.from_bytes(hashlib.sha512(r_pt + pub + message).digest(), "little") % _Q
    s = (r + k * a) % _Q
    return (r_pt + s.to_bytes(32, "little")).hex()


def ed25519_verify(message: bytes, sig_hex: str, pub_hex: str) -> bool:
    try:
        sig = bytes.fromhex(sig_hex.strip())
        pub = bytes.fromhex(pub_hex.strip())
    except ValueError:
        return False
    if len(sig) != 64 or len(pub) != 32:
        return False
    try:
        a_pt = _decode_point(pub)
        r_pt = _decode_point(sig[:32])
    except ValueError:
        return False
    s = int.from_bytes(sig[32:], "little")
    if s >= _Q:
        return False
    k = int.from_bytes(hashlib.sha512(sig[:32] + pub + message).digest(), "little") % _Q
    lhs = _scalarmult(_B, s)
    rhs = _edwards_add(r_pt, _scalarmult(a_pt, k))
    return _encode_point(lhs) == _encode_point(rhs)


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def resolve_executable(plugin_dir: pathlib.Path, rel_path: str) -> pathlib.Path:
    clean = rel_path.strip().replace("\\", "/")
    if not clean or clean.startswith("/") or ".." in clean.split("/"):
        raise ValueError(f"Invalid executableRelPath: {rel_path!r}")
    root_real = plugin_dir.resolve()
    exe_real = (root_real / clean).resolve()
    if os.path.commonpath([str(root_real), str(exe_real)]) != str(root_real) or not exe_real.is_file():
        raise ValueError(f"Executable missing or escapes plugin directory: {rel_path!r}")
    return exe_real


def canonical_signing_payload(manifest: dict[str, Any], computed_sha256: str) -> bytes:
    """Matches quesail::verifyPluginPackageWithTrust payload: '<id>:<version>:<sha256>'."""
    return f"{manifest['id']}:{manifest.get('version', '')}:{computed_sha256}".encode("utf-8")


def cmd_keygen(args: argparse.Namespace) -> int:
    pub_hex, priv_hex = ed25519_keygen()
    out = {"publicKeyHex": pub_hex, "privateKeyHex": priv_hex}
    if args.out:
        pathlib.Path(args.out).write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")
    else:
        print(json.dumps(out, indent=2))
    return 0


def cmd_sign(args: argparse.Namespace) -> int:
    plugin_dir = pathlib.Path(args.plugin_dir).resolve()
    manifest_path = pathlib.Path(args.manifest) if args.manifest else plugin_dir / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    exe_path = resolve_executable(plugin_dir, str(manifest["executableRelPath"]))
    digest = sha256_file(exe_path)
    manifest["packageSha256"] = digest
    if args.private_key_hex:
        payload = canonical_signing_payload(manifest, digest)
        manifest["ed25519SignatureHex"] = ed25519_sign(payload, args.private_key_hex)
    out_path = pathlib.Path(args.out) if args.out else manifest_path
    out_path.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Updated {out_path} (sha256={digest}, signed={bool(args.private_key_hex)})")
    return 0


def cmd_verify(args: argparse.Namespace) -> int:
    plugin_dir = pathlib.Path(args.plugin_dir).resolve()
    manifest_path = plugin_dir / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    exe_path = resolve_executable(plugin_dir, str(manifest["executableRelPath"]))
    computed = sha256_file(exe_path)
    expected = str(manifest.get("packageSha256") or "").lower()
    if expected and expected != computed:
        sys.stderr.write(f"SHA-256 mismatch: expected {expected}, got {computed}\n")
        return 1
    sig_hex = str(manifest.get("ed25519SignatureHex") or "").strip()
    if args.public_key_hex:
        if not sig_hex:
            sys.stderr.write("Missing ed25519SignatureHex\n")
            return 1
        payload = canonical_signing_payload(manifest, computed)
        if not ed25519_verify(payload, sig_hex, args.public_key_hex):
            sys.stderr.write("Ed25519 signature verification failed\n")
            return 1
    print(f"Verified {manifest['id']}@{manifest.get('version', '')} (sha256={computed})")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Quesail plugin manifest SHA-256 & Ed25519 helper")
    sub = parser.add_subparsers(dest="command", required=True)

    p_kg = sub.add_parser("keygen", help="Generate a 32-byte Ed25519 keypair as hex")
    p_kg.add_argument("--out", default="", help="Optional output JSON path")
    p_kg.set_defaults(func=cmd_keygen)

    p_sign = sub.add_parser("sign", help="Compute packageSha256 and optional Ed25519 signature")
    p_sign.add_argument("--plugin-dir", required=True, help="Plugin directory containing executableRelPath")
    p_sign.add_argument("--manifest", default="", help="Optional input manifest/template JSON path")
    p_sign.add_argument("--out", default="", help="Optional output manifest.json path")
    p_sign.add_argument("--private-key-hex", default="", help="Optional 32-byte Ed25519 private key hex")
    p_sign.set_defaults(func=cmd_sign)

    p_ver = sub.add_parser("verify", help="Verify plugin SHA-256 and optional Ed25519 signature")
    p_ver.add_argument("--plugin-dir", required=True, help="Plugin directory containing manifest.json")
    p_ver.add_argument("--public-key-hex", default="", help="Optional 32-byte Ed25519 public key hex")
    p_ver.set_defaults(func=cmd_verify)

    args = parser.parse_args()
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
