#!/usr/bin/env python3
"""Render DBX-style Geek Black README hero banners for English and Simplified Chinese."""

from __future__ import annotations

import base64
import html
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ASSETS_DIR = ROOT / "docs" / "assets"
ICONS_DIR = ROOT / "resources" / "database-icons" / "originals"
BRAND_ICON = ROOT / "resources" / "branding" / "quesail-256.png"

CHROME_CANDIDATES = (
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
    "/Applications/Chromium.app/Contents/MacOS/Chromium",
    "google-chrome",
    "chromium",
)

# 29 real database icons + 1 "More..." card = 5x6 grid
ENGINE_GRID = [
    ("MySQL", "mysql.svg"),
    ("PostgreSQL", "postgres.svg"),
    ("SQLite", "sqlite.svg"),
    ("SQL Server", "sqlserver.svg"),
    ("Oracle", "oracle.svg"),
    ("MongoDB", "mongodb.svg"),
    ("Redis", "redis.svg"),
    ("ClickHouse", "clickhouse.svg"),
    ("TiDB", "tidb.svg"),
    ("Elasticsearch", "elasticsearch.svg"),
    ("MariaDB", "mariadb.svg"),
    ("OceanBase", "oceanbase.svg"),
    ("GaussDB", "gaussdb.svg"),
    ("TDengine", "tdengine.svg"),
    ("DM (Dameng)", "dm.svg"),
    ("KingbaseES", "kingbase.svg"),
    ("GoldenDB", "goldendb.png"),
    ("Doris", "doris.svg"),
    ("StarRocks", "starrocks.svg"),
    ("PolarDB", "polardb.webp"),
    ("Hive", "hive.svg"),
    ("Cassandra", "cassandra.svg"),
    ("Snowflake", "snowflake.svg"),
    ("Neo4j", "neo4j.svg"),
    ("Informix", "informix.svg"),
    ("CockroachDB", "cockroachdb.svg"),
    ("H2", "h2.svg"),
    ("IBM Db2", "db2.svg"),
    ("SunDB", "sundb.svg"),
]

FEATURE_ICONS = [
    '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2z"/><path d="M8 9h8"/><path d="M8 13h5"/></svg>',
    '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polygon points="13 2 3 14 12 14 11 22 21 10 12 10 13 2"/></svg>',
    '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="2" y="3" width="20" height="14" rx="2"/><line x1="8" y1="21" x2="16" y2="21"/><line x1="12" y1="17" x2="12" y2="21"/></svg>',
    '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polyline points="4 17 10 11 4 5"/><line x1="12" y1="19" x2="20" y2="19"/></svg>',
    '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><ellipse cx="12" cy="5" rx="9" ry="3"/><path d="M3 5v14c0 1.66 4.03 3 9 3s9-1.34 9-3V5"/><path d="M3 12c0 1.66 4.03 3 9 3s9-1.34 9-3"/></svg>',
]


def data_uri(path: Path) -> str:
    raw = path.read_bytes()
    ext = path.suffix.lower()
    mime = {
        ".png": "image/png",
        ".svg": "image/svg+xml",
        ".webp": "image/webp",
        ".jpg": "image/jpeg",
    }[ext]
    return f"data:{mime};base64,{base64.b64encode(raw).decode('ascii')}"


def find_chrome() -> str:
    for candidate in CHROME_CANDIDATES:
        if os.path.isabs(candidate) and Path(candidate).is_file():
            return candidate
        resolved = shutil.which(candidate)
        if resolved:
            return resolved
    raise RuntimeError("Google Chrome or Chromium not found for headless rendering")


VARIANTS = {
    "zh": {
        "out": ASSETS_DIR / "readme-hero-zh.png",
        "lang": "zh-CN",
        "subtitle": "现代化跨平台数据库与基础设施工作台",
        "features": [
            ("AI 助手 · MCP Server", "SQL 生成、人工审校与 quesail-cli 联动"),
            ("C++20 / Qt 原生架构", "后台线程执行、有界内存、低延迟响应"),
            ("全平台支持", "Windows 7~11 / macOS / Linux"),
            ("SSH 运维 · 对象存储", "终端 / SFTP / Docker / S3 / OSS"),
            ("130+ 数据源全覆盖", "关系型、国产信创、时序与 NoSQL 全囊括"),
        ],
        "more_label": "更多...",
    },
    "en": {
        "out": ASSETS_DIR / "readme-hero-en.png",
        "lang": "en",
        "subtitle": "Modern Cross-Platform Database & Ops Workbench",
        "features": [
            ("AI Copilot · MCP Server", "SQL drafting, review queue & quesail-cli"),
            ("Native C++20 / Qt Speed", "Off-UI worker threads & bounded memory"),
            ("Cross-Platform", "Windows 7–11 / macOS / Linux"),
            ("SSH Ops · Object Storage", "Terminal / SFTP / Docker / S3 / OSS"),
            ("130+ Engines Supported", "Relational, analytical, regional & NoSQL"),
        ],
        "more_label": "100+ more...",
    },
}


def build_html(cfg: dict) -> str:
    brand_uri = data_uri(BRAND_ICON)
    accent_colors = ("#3ee6b4", "#38bdf8", "#60a5fa", "#a78bfa", "#fbbf24")
    feature_items = []
    for (title, desc), svg, color in zip(cfg["features"], FEATURE_ICONS, accent_colors):
        feature_items.append(
            f'<div class="feature-row">'
            f'  <div class="feature-icon" style="color:{color}; border-color: rgba(148,163,184,0.18)">{svg}</div>'
            f'  <div class="feature-text">'
            f'    <div class="feature-title">{html.escape(title)}</div>'
            f'    <div class="feature-desc">{html.escape(desc)}</div>'
            f'  </div>'
            f'</div>'
        )
    features_html = "\n".join(feature_items)

    cards_html = []
    for label, filename in ENGINE_GRID:
        icon_uri = data_uri(ICONS_DIR / filename)
        cards_html.append(
            f'<div class="db-card">'
            f'  <div class="db-icon-well"><img src="{icon_uri}" alt="{html.escape(label)}" /></div>'
            f'  <div class="db-label">{html.escape(label)}</div>'
            f'</div>'
        )
    cards_html.append(
        f'<div class="db-card db-card-more">'
        f'  <div class="db-more-dots">•••</div>'
        f'  <div class="db-label">{html.escape(cfg["more_label"])}</div>'
        f'</div>'
    )
    grid_html = "\n".join(cards_html)

    return f"""<!DOCTYPE html>
<html lang="{html.escape(cfg['lang'])}">
<head>
<meta charset="utf-8" />
<style>
  * {{ box-sizing: border-box; margin: 0; padding: 0; }}
  html, body {{
    width: 1200px;
    height: 600px;
    overflow: hidden;
    background: #06090f;
    color: #f8fafc;
    font-family: -apple-system, BlinkMacSystemFont, "SF Pro Display", "Segoe UI", "PingFang SC", "Hiragino Sans GB", "Microsoft YaHei", sans-serif;
    -webkit-font-smoothing: antialiased;
  }}
  .stage {{
    position: relative;
    width: 1200px;
    height: 600px;
    background:
      radial-gradient(520px 380px at 14% 20%, rgba(62, 230, 180, 0.14), transparent 72%),
      radial-gradient(560px 420px at 84% 78%, rgba(37, 99, 235, 0.16), transparent 72%),
      radial-gradient(460px 320px at 56% 14%, rgba(14, 165, 233, 0.10), transparent 70%),
      linear-gradient(135deg, #06090f 0%, #0a101b 52%, #060a12 100%);
    padding: 36px 42px;
    display: flex;
    align-items: center;
    gap: 34px;
  }}
  .grid-overlay {{
    position: absolute;
    inset: 0;
    background-image:
      linear-gradient(rgba(148, 163, 184, 0.045) 1px, transparent 1px),
      linear-gradient(90deg, rgba(148, 163, 184, 0.045) 1px, transparent 1px);
    background-size: 32px 32px;
    mask-image: radial-gradient(ellipse 92% 88% at 50% 50%, #000 35%, transparent 100%);
    pointer-events: none;
  }}

  /* Left Brand & Features Column */
  .left {{
    position: relative;
    z-index: 2;
    width: 404px;
    flex-shrink: 0;
    display: flex;
    flex-direction: column;
    justify-content: center;
  }}
  .brand-header {{
    display: flex;
    align-items: center;
    gap: 16px;
    margin-bottom: 12px;
  }}
  .brand-icon {{
    width: 74px;
    height: 74px;
    border-radius: 18px;
    box-shadow: 0 0 32px rgba(62, 230, 180, 0.22), 0 12px 26px rgba(0, 0, 0, 0.55);
    border: 1px solid rgba(148, 163, 184, 0.22);
  }}
  .brand-title {{
    font-size: 52px;
    font-weight: 800;
    letter-spacing: -0.03em;
    line-height: 1;
    color: #f8fafc;
  }}
  .subtitle {{
    font-size: 16.5px;
    font-weight: 500;
    color: #cbd5e1;
    margin-bottom: 24px;
    letter-spacing: 0.01em;
  }}
  .features {{
    display: flex;
    flex-direction: column;
    gap: 15px;
  }}
  .feature-row {{
    display: flex;
    align-items: center;
    gap: 13px;
  }}
  .feature-icon {{
    width: 36px;
    height: 36px;
    border-radius: 9px;
    background: rgba(15, 23, 42, 0.9);
    border: 1px solid rgba(148, 163, 184, 0.16);
    display: flex;
    align-items: center;
    justify-content: center;
    flex-shrink: 0;
    box-shadow: inset 0 1px 0 rgba(255, 255, 255, 0.04);
  }}
  .feature-icon svg {{
    width: 17px;
    height: 17px;
  }}
  .feature-title {{
    font-size: 14.5px;
    font-weight: 700;
    color: #f1f5f9;
    line-height: 1.25;
  }}
  .feature-desc {{
    font-size: 12px;
    color: #94a3b8;
    margin-top: 2px;
    line-height: 1.3;
  }}

  /* Right 5x6 Database Grid */
  .right {{
    position: relative;
    z-index: 2;
    flex: 1;
    display: grid;
    grid-template-columns: repeat(5, 1fr);
    grid-template-rows: repeat(6, 1fr);
    gap: 10px;
    height: 528px;
  }}
  .db-card {{
    background: rgba(15, 23, 42, 0.78);
    border: 1px solid rgba(148, 163, 184, 0.15);
    border-radius: 10px;
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    gap: 6px;
    padding: 7px 6px 6px;
    box-shadow: inset 0 1px 0 rgba(255, 255, 255, 0.04), 0 4px 12px rgba(0, 0, 0, 0.28);
  }}
  .db-icon-well {{
    width: 36px;
    height: 36px;
    border-radius: 9px;
    background: rgba(248, 250, 252, 0.94);
    display: flex;
    align-items: center;
    justify-content: center;
    padding: 5px;
    box-shadow: 0 2px 6px rgba(0, 0, 0, 0.35);
  }}
  .db-icon-well img {{
    width: 26px;
    height: 26px;
    object-fit: contain;
  }}
  .db-label {{
    font-size: 11px;
    font-weight: 500;
    color: #cbd5e1;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
    max-width: 100%;
  }}
  .db-card-more {{
    background: rgba(17, 27, 46, 0.92);
    border-color: rgba(62, 230, 180, 0.25);
  }}
  .db-more-dots {{
    height: 36px;
    display: flex;
    align-items: center;
    font-size: 18px;
    font-weight: 700;
    letter-spacing: 3px;
    color: #3ee6b4;
  }}
</style>
</head>
<body>
  <div class="stage">
    <div class="grid-overlay"></div>
    <div class="left">
      <div class="brand-header">
        <img class="brand-icon" src="{brand_uri}" alt="Quesail" />
        <div class="brand-title">Quesail</div>
      </div>
      <div class="subtitle">{html.escape(cfg['subtitle'])}</div>
      <div class="features">
        {features_html}
      </div>
    </div>
    <div class="right">
      {grid_html}
    </div>
  </div>
</body>
</html>
"""


def main() -> None:
    chrome = find_chrome()
    ASSETS_DIR.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="quesail-hero-") as tmp:
        tmp_dir = Path(tmp)
        for key, cfg in VARIANTS.items():
            html_file = tmp_dir / f"hero-{key}.html"
            html_file.write_text(build_html(cfg), encoding="utf-8")
            out_path = cfg["out"]
            subprocess.run(
                [
                    chrome,
                    "--headless=new",
                    "--disable-gpu",
                    "--hide-scrollbars",
                    "--window-size=1200,600",
                    "--force-device-scale-factor=2",
                    f"--screenshot={out_path}",
                    html_file.as_uri(),
                ],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            size_kb = out_path.stat().st_size / 1024.0
            print(f"Generated {out_path.relative_to(ROOT)} ({size_kb:.1f} KiB)")


if __name__ == "__main__":
    main()
