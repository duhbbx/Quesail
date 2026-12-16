#!/usr/bin/env python3
"""Validate Quesail JSON theme packs against theme-schema.json and WCAG AA contrast checks."""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
THEMES_DIR = ROOT / "resources" / "themes"
HEX_RE = re.compile(r"^#(?:[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$")
RGBA_RE = re.compile(r"^rgba\(\s*\d{1,3}\s*,\s*\d{1,3}\s*,\s*\d{1,3}\s*,\s*(?:0?\.\d+|1(?:\.0+)?|0)\s*\)$")
ID_RE = re.compile(r"^[a-z0-9][a-z0-9-]{1,47}$")


def parse_hex_rgb(value: str) -> tuple[float, float, float] | None:
    if not isinstance(value, str):
        return None
    v = value.strip()
    if HEX_RE.match(v):
        if len(v) == 9:
            v = "#" + v[3:]
        r = int(v[1:3], 16) / 255.0
        g = int(v[3:5], 16) / 255.0
        b = int(v[5:7], 16) / 255.0
        return (r, g, b)
    if RGBA_RE.match(v):
        nums = [x.strip() for x in v[5:-1].split(",")]
        return (int(nums[0]) / 255.0, int(nums[1]) / 255.0, int(nums[2]) / 255.0)
    return None


def rel_luminance(rgb: tuple[float, float, float]) -> float:
    def lin(c: float) -> float:
        return c / 12.92 if c <= 0.03928 else ((c + 0.055) / 1.055) ** 2.4

    r, g, b = lin(rgb[0]), lin(rgb[1]), lin(rgb[2])
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def contrast_ratio(c1: tuple[float, float, float], c2: tuple[float, float, float]) -> float:
    l1 = rel_luminance(c1)
    l2 = rel_luminance(c2)
    hi, lo = max(l1, l2), min(l1, l2)
    return (hi + 0.05) / (lo + 0.05)


def main() -> int:
    schema_path = THEMES_DIR / "theme-schema.json"
    if not schema_path.is_file():
        print(f"ERROR: missing {schema_path}", file=sys.stderr)
        return 1
    schema = json.loads(schema_path.read_text(encoding="utf-8"))
    req_top = schema.get("required", [])
    req_colors = schema["properties"]["colors"]["required"]
    req_editor = schema["properties"]["editor"]["required"]

    errors: list[str] = []
    theme_files = sorted(
        p for p in THEMES_DIR.glob("*.json")
        if p.name not in ("theme-schema.json", "ssh_terminal_themes.json")
    )
    if not theme_files:
        print("ERROR: no theme JSON files found", file=sys.stderr)
        return 1

    print("Theme ID       | Dark  | Canvas/Text | Surface/Text | Editor Contrast")
    print("---------------+-------+-------------+--------------+----------------")

    for path in theme_files:
        doc = json.loads(path.read_text(encoding="utf-8"))
        for key in req_top:
            if key not in doc:
                errors.append(f"{path.name}: missing top-level field '{key}'")

        theme_id = str(doc.get("id", ""))
        if not ID_RE.match(theme_id):
            errors.append(f"{path.name}: invalid theme id {theme_id!r}")

        colors = doc.get("colors", {})
        editor = doc.get("editor", {})
        for key in req_colors:
            if not colors.get(key):
                errors.append(f"{path.name}: missing required colors.{key}")
        for key in req_editor:
            if not editor.get(key):
                errors.append(f"{path.name}: missing required editor.{key}")

        for sec_name, sec in (("colors", colors), ("editor", editor)):
            if not isinstance(sec, dict):
                continue
            for token, val in sec.items():
                if parse_hex_rgb(val) is None:
                    errors.append(f"{path.name}: invalid color in {sec_name}.{token}: {val!r}")

        c_canvas = parse_hex_rgb(colors.get("bgCanvas", ""))
        c_surface = parse_hex_rgb(colors.get("bgSurface", ""))
        c_text = parse_hex_rgb(colors.get("textPrimary", ""))
        e_bg = parse_hex_rgb(editor.get("background", ""))
        e_fg = parse_hex_rgb(editor.get("foreground", ""))

        r_canvas = contrast_ratio(c_canvas, c_text) if (c_canvas and c_text) else 0.0
        r_surface = contrast_ratio(c_surface, c_text) if (c_surface and c_text) else 0.0
        r_editor = contrast_ratio(e_bg, e_fg) if (e_bg and e_fg) else 0.0

        if r_canvas < 4.5:
            errors.append(f"{path.name}: bgCanvas/textPrimary contrast {r_canvas:.2f} < 4.5")
        if r_surface < 4.5:
            errors.append(f"{path.name}: bgSurface/textPrimary contrast {r_surface:.2f} < 4.5")
        if r_editor < 4.5:
            errors.append(f"{path.name}: editor background/foreground contrast {r_editor:.2f} < 4.5")

        is_dark = "yes" if doc.get("isDark") else "no"
        print(f"{theme_id:<14} | {is_dark:<5} | {r_canvas:>10.2f}x | {r_surface:>11.2f}x | {r_editor:>14.2f}x")

    ssh_themes_path = THEMES_DIR / "ssh_terminal_themes.json"
    if ssh_themes_path.is_file():
        ssh_doc = json.loads(ssh_themes_path.read_text(encoding="utf-8"))
        ssh_themes = ssh_doc.get("themes", [])
        if not isinstance(ssh_themes, list) or len(ssh_themes) < 8:
            errors.append("ssh_terminal_themes.json: expected at least 8 terminal themes")
        else:
            for item in ssh_themes:
                tid = str(item.get("id", ""))
                bg = parse_hex_rgb(item.get("background", ""))
                fg = parse_hex_rgb(item.get("foreground", ""))
                if not ID_RE.match(tid):
                    errors.append(f"ssh_terminal_themes.json: invalid id {tid!r}")
                if not (bg and fg) or contrast_ratio(bg, fg) < 4.5:
                    errors.append(f"ssh_terminal_themes.json:{tid}: background/foreground contrast < 4.5")

    if errors:
        print("\nValidation FAILED:", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print("\nAll JSON theme packs validated successfully.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
