#!/usr/bin/env python3
"""Capture real Light & Dark Quesail screenshots against a disposable SQLite demo database."""

from __future__ import annotations

import json
import os
import shutil
import sqlite3
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ASSETS_DIR = ROOT / "docs" / "assets"

SQL_DEMO = """-- Quesail SQLite Analytics: Monthly Cohort Revenue Summary
SELECT
    strftime('%Y-%m', o.ordered_at) AS cohort_month,
    COUNT(DISTINCT o.customer_id) AS active_customers,
    COUNT(*) AS paid_orders,
    ROUND(SUM(o.total_cents) / 100.0, 2) AS gross_revenue_usd,
    ROUND(AVG(o.total_cents) / 100.0, 2) AS avg_order_usd
FROM orders o
WHERE o.status IN ('paid', 'shipped')
GROUP BY cohort_month
ORDER BY cohort_month DESC;
"""


def find_quesail_binary(explicit: str | None = None) -> Path:
    if explicit:
        path = Path(explicit)
        if path.is_file() and os.access(path, os.X_OK):
            return path
        raise RuntimeError(f"Explicit Quesail executable not runnable: {explicit}")
    candidates = [
        Path("/Users/a9/Library/Caches/quesail-builds/build-shot/quesail.app/Contents/MacOS/quesail"),
        Path("/Applications/Quesail.app/Contents/MacOS/quesail"),
        ROOT / "build" / "quesail.app" / "Contents" / "MacOS" / "quesail",
        ROOT / "build" / "quesail",
    ]
    for path in candidates:
        if path.is_file() and os.access(path, os.X_OK):
            return path
    found = shutil.which("quesail")
    if found:
        return Path(found)
    raise RuntimeError("Quesail executable not found (checked /Applications/Quesail.app)")


def build_demo_sqlite(db_path: Path) -> None:
    conn = sqlite3.connect(db_path)
    cur = conn.cursor()
    cur.executescript(
        """
        PRAGMA foreign_keys = ON;
        CREATE TABLE customers (
            id INTEGER PRIMARY KEY,
            company_name TEXT NOT NULL,
            contact_email TEXT NOT NULL UNIQUE,
            tier TEXT NOT NULL DEFAULT 'pro',
            region TEXT NOT NULL,
            created_at TEXT NOT NULL
        );
        CREATE TABLE products (
            id INTEGER PRIMARY KEY,
            sku TEXT NOT NULL UNIQUE,
            product_name TEXT NOT NULL,
            category TEXT NOT NULL,
            unit_price_cents INTEGER NOT NULL
        );
        CREATE TABLE orders (
            id INTEGER PRIMARY KEY,
            order_no TEXT NOT NULL UNIQUE,
            customer_id INTEGER NOT NULL REFERENCES customers(id),
            status TEXT NOT NULL,
            total_cents INTEGER NOT NULL,
            ordered_at TEXT NOT NULL
        );
        CREATE TABLE order_items (
            id INTEGER PRIMARY KEY,
            order_id INTEGER NOT NULL REFERENCES orders(id) ON DELETE CASCADE,
            product_id INTEGER NOT NULL REFERENCES products(id),
            quantity INTEGER NOT NULL,
            subtotal_cents INTEGER NOT NULL
        );
        CREATE VIEW v_customer_orders AS
        SELECT c.company_name, c.tier, c.region, o.order_no, o.status,
               ROUND(o.total_cents / 100.0, 2) AS total_usd, o.ordered_at
        FROM orders o
        JOIN customers c ON c.id = o.customer_id;
        CREATE INDEX idx_orders_status_date ON orders(status, ordered_at);
        """
    )
    customers = [
        (1, "Northstar Cloud", "ops@northstar.example", "enterprise", "us-west", "2026-01-12"),
        (2, "Harbor FinTech", "db@harborfin.example", "enterprise", "ap-east", "2026-02-04"),
        (3, "BluePeak AI", "infra@bluepeak.example", "pro", "us-east", "2026-03-19"),
        (4, "CloudMint Labs", "eng@cloudmint.example", "pro", "eu-central", "2026-04-08"),
        (5, "Vertex Logistics", "data@vertexlog.example", "enterprise", "ap-south", "2026-05-15"),
        (6, "SignalForge IO", "platform@signalforge.example", "team", "us-west", "2026-06-21"),
    ]
    cur.executemany("INSERT INTO customers VALUES (?, ?, ?, ?, ?, ?)", customers)

    products = [
        (1, "QS-ENT-01", "Quesail Enterprise Cluster", "license", 49900),
        (2, "QS-PRO-01", "Quesail Pro Seat (Annual)", "license", 19900),
        (3, "QS-MCP-01", "MCP Gateway & Audit Add-on", "addon", 29900),
        (4, "QS-SUP-01", "24x7 Architecture Support", "service", 89900),
    ]
    cur.executemany("INSERT INTO products VALUES (?, ?, ?, ?, ?)", products)

    statuses = ["paid", "shipped", "paid", "pending", "paid", "shipped"]
    orders = []
    items = []
    for idx in range(1, 29):
        cust_id = ((idx - 1) % len(customers)) + 1
        month = 7 + ((idx - 1) % 5)
        day = 2 + ((idx * 3) % 25)
        total = 19900 * (1 + (idx % 4)) + (10000 if idx % 3 == 0 else 0)
        status = statuses[idx % len(statuses)]
        orders.append(
            (
                idx,
                f"ORD-2026-{1000 + idx}",
                cust_id,
                status,
                total,
                f"2026-{month:02d}-{day:02d} 10:{10 + (idx % 45):02d}:00",
            )
        )
        items.append((idx, idx, ((idx - 1) % len(products)) + 1, 1 + (idx % 3), total))
    cur.executemany("INSERT INTO orders VALUES (?, ?, ?, ?, ?, ?)", orders)
    cur.executemany("INSERT INTO order_items VALUES (?, ?, ?, ?, ?)", items)
    conn.commit()
    conn.close()


def write_workspace_config(data_dir: Path, db_path: Path, theme_mode: str, active_kind: str) -> None:
    (data_dir / "settings.json").write_text(
        json.dumps(
            {
                "version": 1,
                "themeMode": theme_mode,
                "uiLanguage": "zh_CN",
                "restoreWorkspace": True,
                "prodDefaultReadOnly": True,
            },
            indent=2,
        ),
        encoding="utf-8",
    )

    connections = {
        "version": 3,
        "groups": [
            {"id": "grp-demo", "name": "工作区示例"},
            {"id": "grp-prod", "name": "多引擎连接"},
        ],
        "connections": [
            {
                "id": "demo-sqlite",
                "groupId": "grp-demo",
                "name": "电商分析示例库 (SQLite)",
                "driver": "sqlite",
                "targetVersion": "auto",
                "detectedVersion": "unknown",
                "serverVersion": "",
                "credentialSource": "passwordless",
                "host": "",
                "database": str(db_path),
                "user": "",
                "port": 0,
                "environment": "dev",
                "readOnly": False,
                "tls": False,
                "options": {},
            },
            {
                "id": "demo-pg",
                "groupId": "grp-prod",
                "name": "prod-analytics (PostgreSQL)",
                "driver": "postgres",
                "targetVersion": "auto",
                "credentialSource": "prompt",
                "host": "pg-analytics.internal",
                "database": "analytics",
                "user": "readonly",
                "port": 5432,
                "environment": "prod",
                "readOnly": True,
                "tls": True,
            },
            {
                "id": "demo-mysql",
                "groupId": "grp-prod",
                "name": "billing-core (MySQL 8.0)",
                "driver": "mysql",
                "targetVersion": "auto",
                "credentialSource": "prompt",
                "host": "mysql-billing.internal",
                "database": "billing",
                "user": "auditor",
                "port": 3306,
                "environment": "staging",
                "readOnly": True,
                "tls": True,
            },
            {
                "id": "demo-redis",
                "groupId": "grp-prod",
                "name": "session-cache (Redis)",
                "driver": "redis",
                "targetVersion": "auto",
                "credentialSource": "prompt",
                "host": "redis-cluster.internal",
                "database": "0",
                "user": "default",
                "port": 6379,
                "environment": "test",
                "readOnly": False,
                "tls": False,
            },
            {
                "id": "demo-ssh",
                "groupId": "grp-prod",
                "name": "prod-app-01 (SSH / SFTP)",
                "driver": "ssh",
                "targetVersion": "auto",
                "credentialSource": "prompt",
                "host": "10.20.1.15",
                "database": "",
                "user": "deploy",
                "port": 22,
                "environment": "prod",
                "readOnly": False,
                "tls": False,
            },
        ],
    }
    (data_dir / "connections.json").write_text(json.dumps(connections, indent=2), encoding="utf-8")

    tabs = [
        {
            "kind": "query",
            "title": "cohort_revenue.sql",
            "profileId": "demo-sqlite",
            "database": "main",
            "schema": "",
            "sql": SQL_DEMO,
            "resultLayout": "below",
            "rowLimit": 1000,
            "autoCommit": True,
        },
        {
            "kind": "data",
            "title": "orders · 数据",
            "profileId": "demo-sqlite",
            "database": "main",
            "schema": "",
            "object": "orders",
            "nodeKind": "table",
        },
        {
            "kind": "data",
            "title": "customers · 数据",
            "profileId": "demo-sqlite",
            "database": "main",
            "schema": "",
            "object": "customers",
            "nodeKind": "table",
        },
    ]
    active_index = 0 if active_kind == "query" else 1
    (data_dir / "session.json").write_text(
        json.dumps(
            {
                "queries": tabs,
                "active": active_index,
                "sidebarVisible": True,
            },
            indent=2,
        ),
        encoding="utf-8",
    )


def capture_variant(
    binary: Path, db_path: Path, theme_mode: str, active_kind: str, out_path: Path, activate: bool
) -> None:
    with tempfile.TemporaryDirectory(prefix=f"quesail-shot-{theme_mode}-") as tmp:
        data_dir = Path(tmp) / "workspace"
        data_dir.mkdir(parents=True, exist_ok=True)
        write_workspace_config(data_dir, db_path, theme_mode, active_kind)
        env = dict(os.environ)
        env.pop("QT_QPA_PLATFORM", None)
        cmd = [str(binary), "--data-dir", str(data_dir), "--screenshot", str(out_path)]
        if activate:
            cmd.append("--screenshot-activate")
        subprocess.run(
            cmd,
            env=env,
            check=True,
            timeout=60,
        )


def main() -> None:
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default=None, help="Path to quesail executable")
    parser.add_argument("--no-activate", action="store_true", help="Skip --screenshot-activate")
    args = parser.parse_args()

    binary = find_quesail_binary(args.binary)
    ASSETS_DIR.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="quesail-demo-db-") as tmp:
        db_path = Path(tmp) / "sales_demo.db"
        build_demo_sqlite(db_path)
        light_out = ASSETS_DIR / "screenshot-light.png"
        dark_out = ASSETS_DIR / "screenshot-dark.png"
        capture_variant(binary, db_path, "light", "query", light_out, not args.no_activate)
        capture_variant(binary, db_path, "dark", "data", dark_out, not args.no_activate)
        print(f"Captured {light_out} ({light_out.stat().st_size / 1024:.1f} KiB)")
        print(f"Captured {dark_out} ({dark_out.stat().st_size / 1024:.1f} KiB)")


if __name__ == "__main__":
    main()
