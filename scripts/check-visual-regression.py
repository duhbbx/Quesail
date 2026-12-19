#!/usr/bin/env python3
"""Pure-Python 4-theme screenshot visual regression check for Quesail."""

from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

THEMES = ("light", "dark", "light-yellow", "light-green")
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png_rgb(data: bytes) -> tuple[int, int, bytes]:
    """Decode an 8-bit non-interlaced RGB/RGBA PNG into raw RGB bytes."""
    if not data.startswith(PNG_SIGNATURE):
        raise ValueError("Not a valid PNG signature")
    pos = len(PNG_SIGNATURE)
    width = height = bit_depth = color_type = interlace = 0
    idat = bytearray()
    while pos + 8 <= len(data):
        length, ctype = struct.unpack(">I4s", data[pos : pos + 8])
        pos += 8
        chunk = data[pos : pos + length]
        pos += length + 4  # skip CRC
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break

    if bit_depth != 8 or interlace != 0 or color_type not in (2, 6):
        raise ValueError(f"Unsupported PNG format (depth={bit_depth}, color={color_type}, interlace={interlace})")
    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(bytes(idat))
    expected = height * (1 + stride)
    if len(raw) < expected:
        raise ValueError("Truncated PNG image data")

    recon = bytearray(height * stride)
    in_pos = 0
    for y in range(height):
        flt = raw[in_pos]
        in_pos += 1
        row_start = y * stride
        prev_start = (y - 1) * stride
        for x in range(stride):
            val = raw[in_pos + x]
            a = recon[row_start + x - bpp] if x >= bpp else 0
            b = recon[prev_start + x] if y > 0 else 0
            c = recon[prev_start + x - bpp] if (y > 0 and x >= bpp) else 0
            if flt == 0:
                recon[row_start + x] = val
            elif flt == 1:
                recon[row_start + x] = (val + a) & 0xFF
            elif flt == 2:
                recon[row_start + x] = (val + b) & 0xFF
            elif flt == 3:
                recon[row_start + x] = (val + ((a + b) >> 1)) & 0xFF
            elif flt == 4:
                recon[row_start + x] = (val + _paeth(a, b, c)) & 0xFF
            else:
                raise ValueError(f"Unknown PNG filter type: {flt}")
        in_pos += stride

    if bpp == 3:
        return width, height, bytes(recon)
    rgb = bytearray(width * height * 3)
    for i in range(width * height):
        rgb[i * 3 : i * 3 + 3] = recon[i * 4 : i * 4 + 3]
    return width, height, bytes(rgb)


def mean_luminance(rgb: bytes) -> float:
    pixels = len(rgb) // 3
    if pixels == 0:
        return 0.0
    total = 0.0
    for i in range(0, len(rgb), 3):
        total += 0.2126 * rgb[i] + 0.7152 * rgb[i + 1] + 0.0722 * rgb[i + 2]
    return total / pixels


def compare_rgb(a: bytes, b: bytes, channel_tol: int = 8) -> dict[str, float]:
    if len(a) != len(b):
        return {"rmse": 255.0, "changed_pct": 100.0}
    pixels = len(a) // 3
    if pixels == 0:
        return {"rmse": 0.0, "changed_pct": 0.0}
    sq_sum = 0.0
    changed = 0
    for i in range(0, len(a), 3):
        dr = a[i] - b[i]
        dg = a[i + 1] - b[i + 1]
        db = a[i + 2] - b[i + 2]
        sq_sum += dr * dr + dg * dg + db * db
        if abs(dr) > channel_tol or abs(dg) > channel_tol or abs(db) > channel_tol:
            changed += 1
    rmse = math.sqrt(sq_sum / (pixels * 3))
    return {"rmse": round(rmse, 3), "changed_pct": round(100.0 * changed / pixels, 3)}


def check_theme_polarity(theme: str, lum: float) -> str | None:
    if theme == "dark" and lum >= 115.0:
        return f"theme 'dark' mean luminance {lum:.1f} is too bright (expected < 115)"
    if theme.startswith("light") and lum <= 140.0:
        return f"theme '{theme}' mean luminance {lum:.1f} is too dark (expected > 140)"
    return None


def capture_theme_screenshot(binary: Path, theme: str, out_path: Path, timeout: int = 45) -> Path:
    tmp_dir = Path(tempfile.mkdtemp(prefix=f"quesail-visual-{theme}-"))
    try:
        (tmp_dir / "settings.json").write_text(json.dumps({"version": 1, "themeMode": theme}) + "\n", encoding="utf-8")
        env = dict(os.environ)
        if sys.platform.startswith("linux") and not env.get("DISPLAY") and not env.get("WAYLAND_DISPLAY"):
            env.setdefault("QT_QPA_PLATFORM", "offscreen")
        out_path.parent.mkdir(parents=True, exist_ok=True)
        proc = subprocess.run(
            [str(binary), "--data-dir", str(tmp_dir), "--no-auto-connect", "--screenshot", str(out_path)],
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        if proc.returncode != 0 or not out_path.is_file():
            raise RuntimeError(f"Screenshot failed for theme '{theme}' (rc={proc.returncode}): {proc.stderr.strip()}")
        return out_path
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(description="Run 4-theme screenshot visual regression checks.")
    parser.add_argument("--binary", type=Path, required=True, help="Path to quesail executable")
    parser.add_argument("--output-dir", type=Path, default=Path("visual-snapshots"))
    parser.add_argument("--baseline-dir", type=Path, help="Optional golden PNG directory to diff against")
    parser.add_argument("--update-baselines", action="store_true", help="Write captured PNGs into --baseline-dir")
    parser.add_argument("--max-diff-pct", type=float, default=2.5, help="Max allowed changed pixel percentage")
    parser.add_argument("--markdown-out", type=Path, help="Write Markdown report")
    args = parser.parse_args()

    errors: list[str] = []
    rows: list[str] = []
    captured: dict[str, tuple[int, int, bytes]] = {}

    for theme in THEMES:
        shot = args.output_dir / f"{theme}.png"
        capture_theme_screenshot(args.binary, theme, shot)
        w, h, rgb = decode_png_rgb(shot.read_bytes())
        lum = mean_luminance(rgb)
        captured[theme] = (w, h, rgb)
        pol_err = check_theme_polarity(theme, lum)
        if pol_err:
            errors.append(pol_err)

        diff_info = "-"
        if args.baseline_dir:
            base_png = args.baseline_dir / f"{theme}.png"
            if args.update_baselines:
                args.baseline_dir.mkdir(parents=True, exist_ok=True)
                shutil.copy2(shot, base_png)
                diff_info = "updated"
            elif base_png.is_file():
                bw, bh, brgb = decode_png_rgb(base_png.read_bytes())
                if (bw, bh) != (w, h):
                    diff_info = f"size {bw}x{bh} != {w}x{h}"
                    errors.append(f"theme '{theme}' dimensions changed from {bw}x{bh} to {w}x{h}")
                else:
                    stats = compare_rgb(rgb, brgb)
                    diff_info = f"{stats['changed_pct']:.2f}% (RMSE {stats['rmse']:.2f})"
                    if stats["changed_pct"] > args.max_diff_pct:
                        errors.append(
                            f"theme '{theme}' visual diff {stats['changed_pct']:.2f}% exceeds {args.max_diff_pct:.2f}%"
                        )
            else:
                diff_info = "no baseline"
        rows.append(f"| `{theme}` | {w}×{h} | {lum:.1f} | {diff_info} |")

    if "light" in captured and "dark" in captured:
        lw, lh, lrgb = captured["light"]
        dw, dh, drgb = captured["dark"]
        if (lw, lh) == (dw, dh):
            pair = compare_rgb(lrgb, drgb)
            if pair["changed_pct"] < 20.0:
                errors.append(f"light vs dark screenshots are too similar ({pair['changed_pct']:.2f}% changed)")

    status = "PASS" if not errors else "FAIL"
    md = "\n".join(
        [
            f"### 4-Theme Visual Regression: {status}",
            "",
            "| Theme | Size | Mean Luminance | Baseline Diff |",
            "|---|---|---:|---|",
            *rows,
            *(["", "**Failures:**", *[f"- {e}" for e in errors]] if errors else []),
            "",
        ]
    )
    if args.markdown_out:
        args.markdown_out.parent.mkdir(parents=True, exist_ok=True)
        args.markdown_out.write_text(md, encoding="utf-8")
    print(md.strip())
    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
