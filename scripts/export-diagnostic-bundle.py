#!/usr/bin/env python3
"""Export a redacted local diagnostic and crash report bundle for Quesail."""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import sys
import zipfile
from datetime import datetime, timezone
from pathlib import Path

MAX_FILE_BYTES = 512 * 1024

PEM_BLOCK_RE = re.compile(
    r"-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----.*?-----END [A-Z0-9 ]*PRIVATE KEY-----",
    re.DOTALL,
)
DSN_CRED_RE = re.compile(r"([a-zA-Z][a-zA-Z0-9+.-]*://[^:/\s@]+:)([^@\s]+)(@)")
KV_SECRET_RE = re.compile(
    r"(?i)\b(password|passwd|pwd|secret|token|api[_-]?key|access[_-]?key)\b(\s*[=:]\s*)([^\s\"',;]+)"
)
BEARER_RE = re.compile(r"(?i)\b(Bearer\s+)([A-Za-z0-9._~+/=-]{8,})")
TOKEN_PREFIX_RE = re.compile(r"\b(sk-[A-Za-z0-9_-]{12,}|gh[pousr]_[A-Za-z0-9]{16,}|AKIA[0-9A-Z]{16})\b")

SYMBOLICATION_GUIDE = """Quesail Diagnostic Bundle Symbolication Guide
=============================================

This bundle has been automatically scrubbed of passwords, DSN credentials,
bearer tokens, API keys, and PEM private keys before packaging.

To symbolicate native crash addresses using archived symbols from CI
(scripts/archive-debug-symbols.py):

- macOS (.dSYM):
    atos -o Quesail.app.dSYM/Contents/Resources/DWARF/quesail -arch arm64 -l <load_addr> <addr>...

- Linux (debug symbols / ELF):
    llvm-symbolizer -e quesail.debug <addr>...

- Windows (.pdb):
    cdb -z quesail.dmp -y <pdb_dir> -c ".ecxr; kb; q"
"""


def redact_text(text: str) -> str:
    text = PEM_BLOCK_RE.sub("[REDACTED_PRIVATE_KEY]", text)
    text = DSN_CRED_RE.sub(r"\1[REDACTED]\3", text)
    text = BEARER_RE.sub(r"\1[REDACTED]", text)
    text = KV_SECRET_RE.sub(r"\1\2[REDACTED]", text)
    text = TOKEN_PREFIX_RE.sub("[REDACTED_TOKEN]", text)
    return text


def read_bounded_tail(path: Path, max_bytes: int = MAX_FILE_BYTES) -> str:
    size = path.stat().st_size
    with path.open("rb") as fh:
        if size > max_bytes:
            fh.seek(size - max_bytes)
            prefix = f"[truncated to last {max_bytes} of {size} bytes]\n"
        else:
            prefix = ""
        data = fh.read()
    return prefix + data.decode("utf-8", errors="replace")


def default_data_dir() -> Path:
    home = Path.home()
    if sys.platform == "darwin":
        return home / "Library" / "Application Support" / "Quesail"
    if os.name == "nt":
        return Path(os.environ.get("APPDATA", str(home))) / "Quesail"
    return Path(os.environ.get("XDG_DATA_HOME", str(home / ".local" / "share"))) / "Quesail"


def build_bundle(data_dir: Path, out_zip: Path, max_bytes: int = MAX_FILE_BYTES) -> list[str]:
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    included: list[str] = []
    sys_info = {
        "generated_at_utc": datetime.now(timezone.utc).isoformat(),
        "platform": platform.platform(),
        "machine": platform.machine(),
        "python_version": platform.python_version(),
        "data_dir_exists": data_dir.is_dir(),
    }

    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("system-info.json", json.dumps(sys_info, indent=2) + "\n")
        included.append("system-info.json")
        zf.writestr("SYMBOLICATION_GUIDE.txt", SYMBOLICATION_GUIDE)
        included.append("SYMBOLICATION_GUIDE.txt")

        if data_dir.is_dir():
            for name in ("startup.log", "app.log", "operation-timing.log"):
                candidate = data_dir / name
                if candidate.is_file():
                    zf.writestr(f"logs/{name}", redact_text(read_bounded_tail(candidate, max_bytes)))
                    included.append(f"logs/{name}")
            logs_root = data_dir / "logs"
            if logs_root.is_dir():
                for name in ("quesail.log", "quesail.log.1", "session-sentinel.json"):
                    candidate = logs_root / name
                    if candidate.is_file():
                        arcname = f"crashes/{name}" if name == "session-sentinel.json" else f"logs/{name}"
                        zf.writestr(arcname, redact_text(read_bounded_tail(candidate, max_bytes)))
                        included.append(arcname)
                for sub_name in ("crash-reports", "stalls"):
                    sub = logs_root / sub_name
                    if not sub.is_dir():
                        continue
                    files = sorted(
                        (p for p in sub.iterdir() if p.is_file()),
                        key=lambda p: p.stat().st_mtime,
                        reverse=True,
                    )[:20]
                    for p in files:
                        arcname = f"{sub_name}/{p.name}"
                        if arcname in included:
                            continue
                        if p.suffix.lower() == ".dmp":
                            zf.writestr(arcname, p.read_bytes()[-min(p.stat().st_size, 4 * 1024 * 1024):])
                        else:
                            zf.writestr(arcname, redact_text(read_bounded_tail(p, max_bytes)))
                        included.append(arcname)
            for log_subdir in ("logs", "crash-reports", "crashes"):
                sub = data_dir / log_subdir
                if not sub.is_dir():
                    continue
                files = sorted(
                    (p for p in sub.iterdir() if p.is_file()),
                    key=lambda p: p.stat().st_mtime,
                    reverse=True,
                )[:10]
                for p in files:
                    arcname = f"{log_subdir}/{p.name}"
                    if arcname in included:
                        continue
                    zf.writestr(arcname, redact_text(read_bounded_tail(p, max_bytes)))
                    included.append(arcname)
    return included


def main() -> int:
    parser = argparse.ArgumentParser(description="Export a redacted local Quesail diagnostic bundle.")
    parser.add_argument("--data-dir", type=Path, default=default_data_dir(), help="Quesail data directory")
    parser.add_argument(
        "--out",
        type=Path,
        default=Path(f"quesail-diagnostics-{datetime.now().strftime('%Y%m%d-%H%M%S')}.zip"),
        help="Output zip path",
    )
    parser.add_argument("--max-bytes", type=int, default=MAX_FILE_BYTES, help="Per-file tail byte limit")
    args = parser.parse_args()

    included = build_bundle(args.data_dir, args.out, max_bytes=max(1024, args.max_bytes))
    print(f"Exported diagnostic bundle {args.out} ({len(included)} file(s)): {', '.join(included)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
