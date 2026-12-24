#!/usr/bin/env python3
"""Capture real Quesail desktop screenshots against a disposable SQLite demo database."""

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

SQL_DEMO = """-- 1. 月度队列营收汇总 (Monthly Cohort Revenue Summary)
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

-- 2. 重点客户成交排行 (Top Customer Breakdown)
SELECT
    c.company_name,
    c.tier,
    c.region,
    COUNT(o.id) AS order_count,
    ROUND(SUM(o.total_cents) / 100.0, 2) AS total_spent_usd
FROM customers c
JOIN orders o ON o.customer_id = c.id
WHERE o.status IN ('paid', 'shipped')
GROUP BY c.id
ORDER BY total_spent_usd DESC
LIMIT 10;

-- 3. 产品销售明细视图 (Product Revenue View)
SELECT
    p.sku,
    p.product_name,
    p.category,
    SUM(oi.quantity) AS units_sold,
    ROUND(SUM(oi.subtotal_cents) / 100.0, 2) AS revenue_usd
FROM order_items oi
JOIN products p ON p.id = oi.product_id
GROUP BY p.id
ORDER BY revenue_usd DESC;
"""


def find_quesail_binary(explicit: str | None = None) -> Path:
    if explicit:
        path = Path(explicit)
        if path.is_file() and os.access(path, os.X_OK):
            return path
        raise RuntimeError(f"Explicit Quesail executable not runnable: {explicit}")
    candidates = [
        Path("/Applications/Quesail.app/Contents/MacOS/quesail"),
        Path("/Users/a9/Library/Caches/quesail-builds/build-shot/quesail.app/Contents/MacOS/quesail"),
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


def _col(name: str, col_type: str, *, nullable: bool = True, pk: int = 0, auto_inc: bool = False, comment: str = "", default: str = "", original_name: str | None = None) -> dict:
    return {
        "originalName": name if original_name is None else original_name,
        "name": name,
        "type": col_type,
        "default": default,
        "nullable": nullable,
        "primaryKey": pk,
        "autoIncrement": auto_inc,
        "comment": comment,
    }


def _fk(name: str, cols: list[str], ref_table: str, ref_cols: list[str], on_delete: str = "NO ACTION") -> dict:
    return {
        "kind": 1,  # TableObjectKind::ForeignKey
        "originalName": name,
        "name": name,
        "columns": cols,
        "referenceDatabase": "main",
        "referenceSchema": "",
        "referenceTable": ref_table,
        "referenceColumns": ref_cols,
        "onDelete": on_delete,
        "onUpdate": "NO ACTION",
        "constraint": True,
        "enabled": True,
    }


def _idx(name: str, cols: list[str], *, unique: bool = False) -> dict:
    return {
        "kind": 0,  # TableObjectKind::Index
        "originalName": name,
        "name": name,
        "columns": cols,
        "unique": unique,
        "enabled": True,
    }


def write_demo_qmodel(path: Path) -> None:
    def entity(eid: int, name: str, pos: list[float], columns: list[dict], objects: list[dict], comment: str = "") -> dict:
        return {
            "id": eid,
            "group": "核心交易",
            "removed": False,
            "position": pos,
            "baseline": True,
            "table": {
                "node": {"kind": "table", "name": name, "database": "main", "schema": ""},
                "comment": comment,
                "columns": columns,
                "objects": objects,
                "detailsLoaded": True,
            },
        }

    model = {
        "format": "quesail-er",
        "version": 1,
        "title": "电商核心模型 (E-Commerce)",
        "dialect": "sqlite",
        "databaseVersion": "auto",
        "profile": "demo-sqlite",
        "database": "main",
        "schema": "",
        "layout": 0,
        "grouping": 0,
        "objects": [
            entity(
                1,
                "customers",
                [80, 70],
                [
                    _col("id", "INTEGER", nullable=False, pk=1, auto_inc=True, comment="客户主键"),
                    _col("company_name", "TEXT", nullable=False, comment="企业名称"),
                    _col("contact_email", "TEXT", nullable=False, comment="联系邮箱"),
                    _col("tier", "TEXT", nullable=False, default="'pro'", comment="套餐等级"),
                    _col("region", "TEXT", nullable=False, comment="所属大区"),
                    _col("created_at", "TEXT", nullable=False, comment="创建时间"),
                ],
                [_idx("ux_customers_email", ["contact_email"], unique=True)],
                "客户主数据",
            ),
            entity(
                2,
                "orders",
                [430, 70],
                [
                    _col("id", "INTEGER", nullable=False, pk=1, auto_inc=True, comment="订单主键"),
                    _col("order_no", "TEXT", nullable=False, comment="订单编号"),
                    _col("customer_id", "INTEGER", nullable=False, comment="客户ID"),
                    _col("status", "TEXT", nullable=False, comment="订单状态"),
                    _col("total_cents", "INTEGER", nullable=False, comment="总金额(分)"),
                    _col("ordered_at", "TEXT", nullable=False, comment="下单时间"),
                ],
                [
                    _idx("ux_orders_no", ["order_no"], unique=True),
                    _idx("idx_orders_status_date", ["status", "ordered_at"]),
                    _fk("fk_orders_customer", ["customer_id"], "customers", ["id"]),
                ],
                "销售订单",
            ),
            entity(
                3,
                "order_items",
                [780, 70],
                [
                    _col("id", "INTEGER", nullable=False, pk=1, auto_inc=True, comment="明细主键"),
                    _col("order_id", "INTEGER", nullable=False, comment="订单ID"),
                    _col("product_id", "INTEGER", nullable=False, comment="产品ID"),
                    _col("quantity", "INTEGER", nullable=False, comment="购买数量"),
                    _col("subtotal_cents", "INTEGER", nullable=False, comment="小计金额(分)"),
                ],
                [
                    _fk("fk_items_order", ["order_id"], "orders", ["id"], on_delete="CASCADE"),
                    _fk("fk_items_product", ["product_id"], "products", ["id"]),
                ],
                "订单明细",
            ),
            entity(
                4,
                "products",
                [430, 360],
                [
                    _col("id", "INTEGER", nullable=False, pk=1, auto_inc=True, comment="产品主键"),
                    _col("sku", "TEXT", nullable=False, comment="SKU编码"),
                    _col("product_name", "TEXT", nullable=False, comment="产品名称"),
                    _col("category", "TEXT", nullable=False, comment="产品分类"),
                    _col("unit_price_cents", "INTEGER", nullable=False, comment="单价(分)"),
                ],
                [_idx("ux_products_sku", ["sku"], unique=True)],
                "产品目录",
            ),
        ],
    }
    path.write_text(json.dumps(model, ensure_ascii=False, indent=2), encoding="utf-8")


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

    qmodel_path = data_dir / "ecommerce_core.qmodel"
    write_demo_qmodel(qmodel_path)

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
                "host": "app-01.example.internal",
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
            "outlineOpen": True,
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
            "kind": "erModel",
            "title": "电商核心模型.qmodel",
            "draft": "a1b2c3d4e5f64789a0b1c2d3e4f56789",
            "file": str(qmodel_path),
            "dirty": False,
        },
        {
            "kind": "alterTable",
            "title": "orders · 表结构",
            "profileId": "demo-sqlite",
            "database": "main",
            "schema": "",
            "object": "orders",
            "tableName": "orders",
            "baseline": {
                "comment": "销售订单主表",
                "detailsLoaded": True,
                "columns": [
                    _col("id", "INTEGER", nullable=False, pk=1, auto_inc=True, comment="订单主键"),
                    _col("order_no", "TEXT", nullable=False, comment="唯一订单编号"),
                    _col("customer_id", "INTEGER", nullable=False, comment="关联客户 ID"),
                    _col("status", "TEXT", nullable=False, default="'pending'", comment="订单状态 (pending/paid/shipped)"),
                    _col("total_cents", "INTEGER", nullable=False, comment="订单总金额 (分)"),
                    _col("ordered_at", "TEXT", nullable=False, comment="下单时间 (UTC)"),
                ],
                "objects": [
                    _idx("ux_orders_no", ["order_no"], unique=True),
                    _idx("idx_orders_status_date", ["status", "ordered_at"]),
                    _fk("fk_orders_customer", ["customer_id"], "customers", ["id"]),
                ],
            },
            "draft": {
                "comment": "销售订单主表",
                "detailsLoaded": True,
                "columns": [
                    _col("id", "INTEGER", nullable=False, pk=1, auto_inc=True, comment="订单主键"),
                    _col("order_no", "TEXT", nullable=False, comment="唯一订单编号"),
                    _col("customer_id", "INTEGER", nullable=False, comment="关联客户 ID"),
                    _col("status", "TEXT", nullable=False, default="'pending'", comment="订单状态 (pending/paid/shipped)"),
                    _col("total_cents", "INTEGER", nullable=False, comment="订单总金额 (分)"),
                    _col("ordered_at", "TEXT", nullable=False, comment="下单时间 (UTC)"),
                    _col("currency", "TEXT", nullable=False, default="'USD'", comment="结算币种 (ISO-4217)", original_name=""),
                ],
                "objects": [
                    _idx("ux_orders_no", ["order_no"], unique=True),
                    _idx("idx_orders_status_date", ["status", "ordered_at"]),
                    _fk("fk_orders_customer", ["customer_id"], "customers", ["id"]),
                ],
            },
        },
        {
            "kind": "driverManager",
            "title": "驱动与运行环境管理",
            "section": 0,
        },
    ]
    kind_to_index = {
        "query": 0,
        "data": 1,
        "erModel": 2,
        "alterTable": 3,
        "driverManager": 4,
    }
    active_index = kind_to_index.get(active_kind, 0)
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
    with tempfile.TemporaryDirectory(prefix=f"quesail-shot-{theme_mode}-{active_kind}-") as tmp:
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
    parser.add_argument(
        "--only",
        default=None,
        help="Comma-separated shot names to capture (light,dark,er,table,drivers)",
    )
    args = parser.parse_args()

    shots = [
        ("light", "light", "query", ASSETS_DIR / "screenshot-light.png"),
        ("dark", "dark", "data", ASSETS_DIR / "screenshot-dark.png"),
        ("er", "light", "erModel", ASSETS_DIR / "screenshot-desktop-er.png"),
        ("table", "light-green", "alterTable", ASSETS_DIR / "screenshot-desktop-table-designer.png"),
        ("drivers", "light-yellow", "driverManager", ASSETS_DIR / "screenshot-desktop-drivers.png"),
    ]
    if args.only:
        allowed = {s.strip() for s in args.only.split(",") if s.strip()}
        shots = [s for s in shots if s[0] in allowed]

    binary = find_quesail_binary(args.binary)
    ASSETS_DIR.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="quesail-demo-db-") as tmp:
        db_path = Path(tmp) / "sales_demo.db"
        build_demo_sqlite(db_path)
        for name, theme, kind, out_path in shots:
            capture_variant(binary, db_path, theme, kind, out_path, not args.no_activate)
            print(f"[{name}] Captured {out_path} ({out_path.stat().st_size / 1024:.1f} KiB)")


if __name__ == "__main__":
    main()
