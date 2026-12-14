#!/usr/bin/env python3
"""Scan staged diff or tracked files for accidental secrets, private keys, or URI credentials."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

EXCLUDED_PREFIXES = (
    "tests/",
    "docs/",
    "scripts/fixtures/",
    ".cache/",
)
EXCLUDED_FILES = {
    "scripts/check-staged-secrets.py",
}
TEXT_EXT_SKIP = {
    ".png", ".jpg", ".jpeg", ".gif", ".ico", ".icns", ".webp",
    ".gz", ".tar", ".zip", ".xz", ".zst", ".pdf", ".ttf", ".otf",
    ".woff", ".woff2", ".bin", ".exe", ".dll", ".so", ".dylib", ".jar",
}

PRIVATE_KEY_RE = re.compile(
    r"-----BEGIN (?:RSA |EC |DSA |OPENSSH |PGP )?PRIVATE KEY-----"
)
CLOUD_TOKEN_RE = re.compile(
    r"\b(?:AKIA[0-9A-Z]{16}|ghp_[A-Za-z0-9]{36}|github_pat_[A-Za-z0-9_]{22,})\b"
)
URI_PASSWORD_RE = re.compile(
    r"\b(?:postgres|postgresql|mysql|mariadb|mongodb(?:\+srv)?|redis|rediss)://([^:\s/@\"'`<>]+):([^@\s\"'`<>]{6,})@([^\s\"'`<>]+)",
    re.IGNORECASE,
)

PLACEHOLDER_PASSWORDS = {
    "example", "changeme", "your_password", "placeholder", "redacted",
    "[redacted]", "secret", "test", "demo", "123456", "password", "passwd",
    "pass", "dummy", "sample", "fixture", "localhost", "quesail",
}


def is_excluded(rel: str) -> bool:
    norm = rel.replace("\\", "/")
    if norm in EXCLUDED_FILES:
        return True
    if any(norm.startswith(p) for p in EXCLUDED_PREFIXES):
        return True
    p = pathlib.PurePosixPath(norm)
    if p.suffix.lower() in TEXT_EXT_SKIP:
        return True
    return False


def is_placeholder_password(pw: str) -> bool:
    low = pw.strip().lower()
    if low in PLACEHOLDER_PASSWORDS:
        return True
    if any(tok in low for tok in ("example", "changeme", "placeholder", "your_", "redacted", "<", ">", "${", "{{")):
        return True
    return False


HEADER_CHECK_RE = re.compile(
    r'(?:contains|startsWith|endsWith|==|!=)\s*\(?\s*"-----BEGIN (?:RSA |EC |DSA |OPENSSH |PGP |ENCRYPTED )?PRIVATE KEY-----"'
)


def check_line(rel: str, lineno: int, line: str) -> str | None:
    if PRIVATE_KEY_RE.search(line) and not HEADER_CHECK_RE.search(line):
        return f"{rel}:{lineno}: private key header detected ([redacted])"
    m_tok = CLOUD_TOKEN_RE.search(line)
    if m_tok:
        prefix = m_tok.group(0)[:6]
        return f"{rel}:{lineno}: cloud/API token prefix '{prefix}...' detected ([redacted])"
    for m_uri in URI_PASSWORD_RE.finditer(line):
        user, pw, host = m_uri.group(1), m_uri.group(2), m_uri.group(3)
        if not is_placeholder_password(pw):
            return f"{rel}:{lineno}: database URI with embedded credential for user '{user}' @ '{host}' ([redacted])"
    return None


def scan_staged() -> list[str]:
    cmd = ["git", "-C", str(ROOT), "diff", "--cached", "--no-color", "-U0"]
    raw = subprocess.check_output(cmd).decode("utf-8", errors="replace")
    findings: list[str] = []
    current_file: str | None = None
    current_line = 0
    for line in raw.splitlines():
        if line.startswith("+++ b/"):
            current_file = line[6:].strip()
            current_line = 0
            continue
        if line.startswith("+++ /dev/null"):
            current_file = None
            continue
        if line.startswith("@@ "):
            m = re.search(r"\+(\d+)(?:,\d+)?", line)
            if m:
                current_line = int(m.group(1))
            continue
        if current_file is None or is_excluded(current_file):
            continue
        if line.startswith("+") and not line.startswith("+++"):
            finding = check_line(current_file, current_line, line[1:])
            if finding:
                findings.append(finding)
            current_line += 1
    return findings


def scan_all() -> list[str]:
    cmd = ["git", "-C", str(ROOT), "ls-files", "-z"]
    raw = subprocess.check_output(cmd)
    findings: list[str] = []
    for item in raw.split(b"\x00"):
        if not item:
            continue
        rel = item.decode("utf-8", errors="replace")
        if is_excluded(rel):
            continue
        path = ROOT / rel
        if not path.is_file():
            continue
        try:
            text = path.read_text(encoding="utf-8", errors="strict")
        except (UnicodeDecodeError, OSError):
            continue
        for lineno, line in enumerate(text.splitlines(), 1):
            finding = check_line(rel, lineno, line)
            if finding:
                findings.append(finding)
    return findings


def main() -> int:
    parser = argparse.ArgumentParser(description="Check staged or tracked files for secrets.")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--staged", action="store_true", help="Scan staged diff lines")
    group.add_argument("--all", action="store_true", help="Scan all tracked files")
    args = parser.parse_args()

    findings = scan_staged() if args.staged else scan_all()
    if findings:
        sys.stderr.write("Secret guard blocked potential credential exposure:\n")
        for item in findings:
            sys.stderr.write(f"  - {item}\n")
        return 1
    print(f"Secret guard passed ({'staged' if args.staged else 'all tracked'} files clean).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
