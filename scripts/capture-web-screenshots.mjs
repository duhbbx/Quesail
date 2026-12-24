#!/usr/bin/env node
/**
 * Capture clean, fixture-backed Quesail Web Platform screenshots using an isolated
 * ephemeral Docker container (`quesail/web:v1.0.0-full`) + headless Google Chrome CDP.
 *
 * Requires zero npm dependencies (Node 22+ native fetch & WebSocket).
 * NEVER connects to the user's running Quesail Web instance or real databases.
 */

import { execFileSync, spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, '..');
const ASSETS_DIR = path.join(ROOT, 'docs', 'assets');

const IMAGE = process.env.QUESAIL_WEB_IMAGE || 'quesail/web:v1.0.0-full';
const CONTAINER_NAME = `quesail-web-shot-${process.pid}`;
const API_PORT = Number(process.env.QUESAIL_SHOT_PORT || 18088);
const CDP_PORT = Number(process.env.QUESAIL_CDP_PORT || 19222);
const BASE_URL = `http://127.0.0.1:${API_PORT}`;
const CHROME_PATH =
  process.env.CHROME_PATH ||
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';

const DEMO_SQL = `-- 月度队列营收汇总 (Monthly Cohort Revenue Summary)
SELECT
    strftime('%Y-%m', o.ordered_at) AS cohort_month,
    COUNT(DISTINCT o.customer_id) AS active_customers,
    COUNT(*) AS paid_orders,
    ROUND(SUM(o.total_cents) / 100.0, 2) AS gross_revenue_usd,
    ROUND(AVG(o.total_cents) / 100.0, 2) AS avg_order_usd
FROM orders o
WHERE o.status IN ('paid', 'shipped')
GROUP BY cohort_month
ORDER BY cohort_month DESC;`;

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

function buildDemoSqlite(dbPath) {
  const py = `
import sqlite3
conn = sqlite3.connect(${JSON.stringify(dbPath)})
cur = conn.cursor()
cur.executescript("""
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
FROM orders o JOIN customers c ON c.id = o.customer_id;
CREATE INDEX idx_orders_status_date ON orders(status, ordered_at);
""")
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
orders, items = [], []
for idx in range(1, 29):
    cust_id = ((idx - 1) % len(customers)) + 1
    month = 7 + ((idx - 1) % 5)
    day = 2 + ((idx * 3) % 25)
    total = 19900 * (1 + (idx % 4)) + (10000 if idx % 3 == 0 else 0)
    orders.append((idx, f"ORD-2026-{1000+idx}", cust_id, statuses[idx % len(statuses)], total, f"2026-{month:02d}-{day:02d} 10:{10+(idx%45):02d}:00"))
    items.append((idx, idx, ((idx - 1) % len(products)) + 1, 1 + (idx % 3), total))
cur.executemany("INSERT INTO orders VALUES (?, ?, ?, ?, ?, ?)", orders)
cur.executemany("INSERT INTO order_items VALUES (?, ?, ?, ?, ?)", items)
conn.commit()
conn.close()
`;
  execFileSync('python3', ['-c', py], { stdio: 'inherit' });
}

async function apiReq(method, urlPath, token, body) {
  const headers = { 'Content-Type': 'application/json' };
  if (token) headers['Authorization'] = `Bearer ${token}`;
  const res = await fetch(`${BASE_URL}${urlPath}`, {
    method,
    headers,
    body: body !== undefined ? JSON.stringify(body) : undefined,
  });
  const text = await res.text();
  let json = null;
  try {
    json = JSON.parse(text);
  } catch {
    json = { raw: text };
  }
  if (!res.ok) {
    throw new Error(`${method} ${urlPath} failed (${res.status}): ${text.slice(0, 300)}`);
  }
  return json;
}

async function waitForHealth(timeoutMs = 45000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const res = await fetch(`${BASE_URL}/api/v1/health`);
      if (res.ok) return;
    } catch {
      // retry
    }
    await sleep(400);
  }
  throw new Error('Timed out waiting for ephemeral quesail-web container health');
}

async function seedDemoData() {
  const demoPass = `Demo-${Math.random().toString(36).slice(2)}!A1`;
  const boot = await apiReq('POST', '/api/v1/auth/bootstrap', '', {
    username: 'demo_admin',
    displayName: 'Alex Chen (DBA)',
    email: 'dba@example.com',
    password: demoPass,
  });
  const token = boot.accessToken || boot.tokens?.accessToken;
  if (!token) throw new Error('Bootstrap response missing accessToken');

  // Create project
  const projOut = await apiReq('POST', '/api/v1/projects', token, {
    projCode: 'ecommerce',
    projName: '电商核心交易平台',
    remark: '演示项目（合成数据）',
  });
  const projectId = projOut.project?.id || projOut.id;

  // Create live SQLite asset + representative multi-engine assets
  const sqliteOut = await apiReq('POST', '/api/v1/assets', token, {
    projectId,
    assetName: 'ecommerce-analytics (SQLite)',
    assetKind: 'database',
    driverKey: 'sqlite',
    envTier: 'dev',
    host: '',
    port: 0,
    dbName: '/data/demo/sales_demo.db',
    username: '',
    password: '',
    readOnly: false,
  });
  const sqliteId = sqliteOut.asset?.id || sqliteOut.id;

  const pgOut = await apiReq('POST', '/api/v1/assets', token, {
    projectId,
    assetName: 'prod-analytics (PostgreSQL 16)',
    assetKind: 'database',
    driverKey: 'postgres',
    envTier: 'prod',
    host: 'pg-analytics.example.internal',
    port: 5432,
    dbName: 'analytics',
    username: 'readonly_app',
    password: '',
    readOnly: true,
  });
  const pgId = pgOut.asset?.id || pgOut.id;

  await apiReq('POST', '/api/v1/assets', token, {
    projectId,
    assetName: 'billing-core (MySQL 8.0)',
    assetKind: 'database',
    driverKey: 'mysql',
    envTier: 'staging',
    host: 'mysql-billing.example.internal',
    port: 3306,
    dbName: 'billing',
    username: 'auditor',
    password: '',
    readOnly: true,
  });

  await apiReq('POST', '/api/v1/assets', token, {
    projectId,
    assetName: 'session-cache (Redis)',
    assetKind: 'database',
    driverKey: 'redis',
    envTier: 'test',
    host: 'redis-cluster.example.internal',
    port: 6379,
    dbName: '0',
    username: 'default',
    password: '',
    readOnly: false,
  });

  await apiReq('POST', '/api/v1/assets', token, {
    projectId,
    assetName: 'erp-core (Dameng DM8)',
    assetKind: 'database',
    driverKey: 'dameng',
    envTier: 'prod',
    host: 'dm8-erp.example.internal',
    port: 5236,
    dbName: 'SYSDBA',
    username: 'erp_reader',
    password: '',
    readOnly: true,
  });

  // Apply all preset approval workflows
  await apiReq('POST', '/api/v1/workflows/presets/apply', token, {
    applyAll: true,
    publish: true,
  });

  // Seed realistic change tickets (SQLite uses empty/file database scope so pre-exec drift fetch succeeds)
  const ticketsToSeed = [
    {
      ticketKind: 'ddl_change',
      projectId,
      assetId: sqliteId,
      title: '订单表新增客户与下单时间联合索引',
      payload: {
        database: '/data/demo/sales_demo.db',
        sql: 'CREATE INDEX idx_orders_customer_ordered_at ON orders(customer_id, ordered_at);',
        reason: '优化月度队列营收报表与客户账单查询性能，避免全表扫描',
      },
    },
    {
      ticketKind: 'ddl_change',
      projectId,
      assetId: sqliteId,
      title: '客户表补充结算币种字段 (preferred_currency)',
      payload: {
        database: '/data/demo/sales_demo.db',
        sql: "ALTER TABLE customers ADD COLUMN preferred_currency TEXT NOT NULL DEFAULT 'USD';",
        reason: '支持多币种企业客户结算需求，向后兼容现有数据',
      },
    },
    {
      ticketKind: 'dml_change',
      projectId,
      assetId: sqliteId,
      title: '订正待支付异常订单状态',
      payload: {
        database: '/data/demo/sales_demo.db',
        sql: "UPDATE orders SET status = 'paid' WHERE order_no = 'ORD-2026-1004' AND status = 'pending';",
        reason: '支付网关回调重试对账完成后修正状态',
      },
    },
    {
      ticketKind: 'data_export',
      projectId,
      assetId: sqliteId,
      title: '导出 2026 Q4 队列营收汇总对账表',
      payload: {
        database: '/data/demo/sales_demo.db',
        sql: "SELECT order_no, status, ROUND(total_cents / 100.0, 2) AS total_usd, ordered_at FROM orders WHERE status IN ('paid', 'shipped') ORDER BY ordered_at DESC;",
        exportFormat: 'xlsx',
        exportMaxRows: 5000,
        reason: '财务月结对账与外部审计留档（已开启隐写水印）',
      },
    },
  ];
  for (const t of ticketsToSeed) {
    try {
      await apiReq('POST', '/api/v1/tickets', token, t);
    } catch (e) {
      console.warn('Ticket seed warning:', e.message);
    }
  }

  // Seed Data Catalog Wiki entries
  const wikiEntries = [
    {
      assetId: sqliteId,
      database: 'main',
      tableName: 'orders',
      columnName: 'total_cents',
      businessName: '实付订单总金额（分）',
      description: '已扣减优惠券与税费后的客户实付金额，单位为美分，展示时需除以 100。',
      owner: 'Alex Chen',
      sensitivity: 'P2',
      tags: ['核心交易', '财务口径', 'GMV'],
      sampleSql: 'SELECT order_no, ROUND(total_cents / 100.0, 2) AS total_usd FROM orders LIMIT 20;',
    },
    {
      assetId: sqliteId,
      database: 'main',
      tableName: 'customers',
      columnName: 'contact_email',
      businessName: '企业联系邮箱（脱敏字段）',
      description: '客户主联系人电子邮箱，查询导出时默认启用 PII 动态脱敏策略。',
      owner: 'Sarah Lin',
      sensitivity: 'P3',
      tags: ['PII', '主数据', '合规敏感'],
      sampleSql: 'SELECT company_name, tier, region FROM customers;',
    },
    {
      assetId: sqliteId,
      database: 'main',
      tableName: 'orders',
      columnName: 'status',
      businessName: '订单履约状态',
      description: '枚举值：pending（待支付）、paid（已支付）、shipped（已交付）。GMV 统计仅纳入 paid / shipped。',
      owner: 'Alex Chen',
      sensitivity: 'P1',
      tags: ['核心交易', '枚举字典'],
      sampleSql: 'SELECT status, COUNT(*) AS cnt FROM orders GROUP BY status;',
    },
    {
      assetId: sqliteId,
      database: 'main',
      tableName: 'products',
      businessName: 'Quesail 产品 SKU 目录',
      description: '维护许可授权、插件与技术支持服务标准报价及分类维度。',
      owner: 'Kevin Wu',
      sensitivity: 'P1',
      tags: ['主数据', '定价'],
      sampleSql: 'SELECT sku, product_name, category, ROUND(unit_price_cents / 100.0, 2) AS price_usd FROM products;',
    },
    {
      assetId: sqliteId,
      database: 'main',
      tableName: 'order_items',
      businessName: '订单商品明细表',
      description: '记录每笔订单关联的 SKU 数量与行小计金额，通过 order_id 外键关联 orders。',
      owner: 'Alex Chen',
      sensitivity: 'P2',
      tags: ['核心交易', '明细事实表'],
      sampleSql: 'SELECT * FROM order_items LIMIT 20;',
    },
  ];
  for (const w of wikiEntries) {
    try {
      await apiReq('POST', '/api/v1/catalog/wiki', token, w);
    } catch (e) {
      console.warn('Catalog wiki seed warning:', e.message);
    }
  }

  // Trigger a live inspection report on SQLite demo DB so /diagnostics looks rich
  try {
    await apiReq('POST', `/api/v1/inspections/${sqliteId}/run`, token, {});
  } catch (e) {
    console.warn('Inspection seed warning:', e.message);
  }

  // Save a sample query so saved-queries exists
  try {
    await apiReq('POST', '/api/v1/workbench/saved-queries', token, {
      title: '月度队列营收汇总',
      assetId: sqliteId,
      database: 'main',
      sql: DEMO_SQL,
    });
  } catch {
    // ignore optional
  }

  return { token, sqliteId, projectId };
}

class CDPClient {
  constructor(wsUrl) {
    this.ws = new WebSocket(wsUrl);
    this.id = 0;
    this.pending = new Map();
    this.ready = new Promise((resolve, reject) => {
      this.ws.addEventListener('open', resolve, { once: true });
      this.ws.addEventListener('error', reject, { once: true });
    });
    this.ws.addEventListener('message', (ev) => {
      const msg = JSON.parse(String(ev.data));
      if (msg.id && this.pending.has(msg.id)) {
        const { resolve, reject } = this.pending.get(msg.id);
        this.pending.delete(msg.id);
        if (msg.error) reject(new Error(JSON.stringify(msg.error)));
        else resolve(msg.result);
      }
    });
  }
  async send(method, params = {}) {
    await this.ready;
    const id = ++this.id;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }
  async evalJS(expression) {
    const res = await this.send('Runtime.evaluate', {
      expression,
      awaitPromise: true,
      returnByValue: true,
    });
    if (res.exceptionDetails) {
      throw new Error(`JS error: ${JSON.stringify(res.exceptionDetails.text)}`);
    }
    return res.result?.value;
  }
  close() {
    this.ws.close();
  }
}

async function launchChrome(userDataDir) {
  const proc = spawn(
    CHROME_PATH,
    [
      '--headless=new',
      `--remote-debugging-port=${CDP_PORT}`,
      `--user-data-dir=${userDataDir}`,
      '--no-first-run',
      '--no-default-browser-check',
      '--disable-gpu',
      '--disable-dev-shm-usage',
      '--window-size=1440,900',
      'about:blank',
    ],
    { stdio: 'ignore' }
  );
  const deadline = Date.now() + 15000;
  while (Date.now() < deadline) {
    try {
      const res = await fetch(`http://127.0.0.1:${CDP_PORT}/json/list`);
      if (res.ok) {
        const targets = await res.json();
        const page = targets.find((t) => t.type === 'page') || targets[0];
        if (page?.webSocketDebuggerUrl) return { proc, wsUrl: page.webSocketDebuggerUrl };
      }
    } catch {
      // retry
    }
    await sleep(250);
  }
  proc.kill('SIGKILL');
  throw new Error('Timed out waiting for headless Chrome CDP');
}

async function capturePage(cdp, outPath) {
  const { data } = await cdp.send('Page.captureScreenshot', {
    format: 'png',
    captureBeyondViewport: false,
  });
  const buf = Buffer.from(data, 'base64');
  fs.writeFileSync(outPath, buf);
  console.log(`Captured ${outPath} (${(buf.length / 1024).toFixed(1)} KiB)`);
}

async function waitForSelectorOrText(cdp, jsCheck, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    const ok = await cdp.evalJS(jsCheck);
    if (ok) return true;
    await sleep(250);
  }
  return false;
}

async function main() {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'quesail-web-shot-'));
  const demoDir = path.join(tmpDir, 'demo');
  const chromeDir = path.join(tmpDir, 'chrome');
  fs.mkdirSync(demoDir, { recursive: true });
  fs.mkdirSync(chromeDir, { recursive: true });
  buildDemoSqlite(path.join(demoDir, 'sales_demo.db'));

  let chromeProc = null;
  let cdp = null;
  try {
    // Start isolated container
    execFileSync(
      'docker',
      [
        'run',
        '-d',
        '--rm',
        '--name',
        CONTAINER_NAME,
        '-p',
        `127.0.0.1:${API_PORT}:8080`,
        '-v',
        `${tmpDir}:/data`,
        IMAGE,
      ],
      { stdio: 'inherit' }
    );
    await waitForHealth();
    const { token, sqliteId } = await seedDemoData();

    // Launch Chrome
    const chrome = await launchChrome(chromeDir);
    chromeProc = chrome.proc;
    cdp = new CDPClient(chrome.wsUrl);
    await cdp.send('Page.enable');
    await cdp.send('Runtime.enable');
    await cdp.send('Emulation.setDeviceMetricsOverride', {
      width: 1440,
      height: 900,
      deviceScaleFactor: 2,
      mobile: false,
    });

    // Inject auth token, theme & correctly shaped workbench tab array before navigation
    await cdp.send('Page.navigate', { url: `${BASE_URL}/login` });
    await sleep(800);
    await cdp.evalJS(`
      localStorage.setItem('quesail_access_token', ${JSON.stringify(token)});
      localStorage.setItem('quesail_web_theme', 'light');
      localStorage.setItem('quesail_lang', 'zh_CN');
      localStorage.setItem('quesail_workbench_tabs_v1', JSON.stringify([
        {
          key: 'tab-demo-sql',
          kind: 'query',
          title: 'cohort_revenue.sql',
          assetId: ${JSON.stringify(sqliteId)},
          database: '',
          schema: '',
          sql: ${JSON.stringify(DEMO_SQL)}
        }
      ]));
    `);

    const onlyArg = process.env.QUESAIL_SHOT_ONLY || '';
    const allowed = onlyArg ? new Set(onlyArg.split(',').map((s) => s.trim()).filter(Boolean)) : null;
    const want = (name) => !allowed || allowed.has(name);

    // 1. Web SQL Workbench (/)
    if (want('workbench')) {
      await cdp.send('Page.navigate', { url: `${BASE_URL}/` });
      await waitForSelectorOrText(
        cdp,
        `document.body.innerText.includes('cohort_revenue.sql') && document.body.innerText.includes('运行')`,
        15000
      );
      await sleep(1000);
      // Click the SQL tab explicitly in case welcome tab stayed active
      await cdp.evalJS(`
        (() => {
          const tabs = Array.from(document.querySelectorAll('.ant-tabs-tab'));
          const sqlTab = tabs.find(t => t.innerText.includes('cohort_revenue'));
          if (sqlTab) sqlTab.click();
        })()
      `);
      await sleep(600);
      // Expand SQLite connection in left tree
      await cdp.evalJS(`
        (() => {
          const items = Array.from(document.querySelectorAll('.ant-tree-treenode'));
          const sqliteNode = items.find(n => n.innerText.includes('ecommerce-analytics'));
          const switcher = sqliteNode && sqliteNode.querySelector('.ant-tree-switcher');
          if (switcher) switcher.click();
        })()
      `);
      await sleep(500);
      // Click Run button to execute query and populate real result rows
      await cdp.evalJS(`
        (() => {
          const btns = Array.from(document.querySelectorAll('button'));
          const runBtn = btns.find(b => b.innerText.trim() === '运行' || (b.innerText.includes('运行') && !b.innerText.includes('当前')));
          if (runBtn) runBtn.click();
        })()
      `);
      await waitForSelectorOrText(
        cdp,
        `document.body.innerText.includes('2026-11') || document.body.innerText.includes('gross_revenue_usd')`,
        10000
      );
      // Open AI Assistant sidebar if not already open
      await cdp.evalJS(`
        (() => {
          if (document.body.innerText.includes('Quesail Copilot')) return;
          const btns = Array.from(document.querySelectorAll('button'));
          const aiBtn = btns.find(b => b.innerText.includes('AI') && b.innerText.length < 16);
          if (aiBtn) aiBtn.click();
        })()
      `);
      await sleep(900);
      await capturePage(cdp, path.join(ASSETS_DIR, 'screenshot-web-workbench.png'));
    }

    // 2. Tickets (/tickets)
    if (want('tickets')) {
      await cdp.send('Page.navigate', { url: `${BASE_URL}/tickets` });
      await waitForSelectorOrText(
        cdp,
        `document.body.innerText.includes('订单表新增客户') || document.body.innerText.includes('TKT-')`,
        12000
      );
      await sleep(900);
      // Click first ticket's view button (eye icon) to open detail drawer with SQL diff
      await cdp.evalJS(`
        (() => {
          const row = document.querySelector('.ant-table-tbody tr');
          if (!row) return;
          const eye = row.querySelector('.anticon-eye');
          const btn = eye ? (eye.closest('button') || eye) : row;
          btn.click();
        })()
      `);
      await sleep(900);
      await capturePage(cdp, path.join(ASSETS_DIR, 'screenshot-web-tickets.png'));
    }

    // 3. Workflows (/workflows)
    if (want('workflows')) {
      await cdp.send('Page.navigate', { url: `${BASE_URL}/workflows` });
      await waitForSelectorOrText(
        cdp,
        `document.body.innerText.includes('审批') && !document.querySelector('.ant-spin-spinning')`,
        12000
      );
      await sleep(1200);
      await capturePage(cdp, path.join(ASSETS_DIR, 'screenshot-web-workflows.png'));
    }

    // 4. Diagnostics (/diagnostics)
    if (want('diagnostics')) {
      await cdp.send('Page.navigate', { url: `${BASE_URL}/diagnostics` });
      await waitForSelectorOrText(
        cdp,
        `document.body.innerText.includes('巡检') && !document.querySelector('.ant-spin-spinning')`,
        12000
      );
      await sleep(1200);
      await capturePage(cdp, path.join(ASSETS_DIR, 'screenshot-web-diagnostics.png'));
    }

    // 5. Data Catalog Wiki (opened via 工作台工具 menu inside WorkbenchPage)
    if (want('ops')) {
      await cdp.send('Page.navigate', { url: `${BASE_URL}/` });
      await waitForSelectorOrText(
        cdp,
        `document.body.innerText.includes('工作台工具')`,
        12000
      );
      await sleep(700);
      await cdp.evalJS(`
        (() => {
          const btns = Array.from(document.querySelectorAll('button'));
          const toolBtn = btns.find(el => el.innerText && el.innerText.includes('工作台工具'));
          if (toolBtn) toolBtn.click();
        })()
      `);
      await sleep(600);
      await cdp.evalJS(`
        (() => {
          const items = Array.from(document.querySelectorAll('.ant-dropdown-menu-item, .ant-menu-item, [role="menuitem"], .ant-popover button, .ant-popover div'));
          const target = items.find(el => el.innerText && el.innerText.trim().includes('数据资产目录与词典'));
          if (target) target.click();
        })()
      `);
      const openedCatalog = await waitForSelectorOrText(
        cdp,
        `document.body.innerText.includes('实付订单总金额')`,
        8000
      );
      if (!openedCatalog) {
        console.warn('Catalog menu did not match; capturing current page state for inspection');
      }
      await sleep(900);
      await capturePage(cdp, path.join(ASSETS_DIR, 'screenshot-web-ops.png'));
    }
  } finally {
    if (cdp) {
      try { cdp.close(); } catch {}
    }
    if (chromeProc) {
      try { chromeProc.kill('SIGKILL'); } catch {}
    }
    try {
      execFileSync('docker', ['rm', '-f', CONTAINER_NAME], { stdio: 'ignore' });
    } catch {}
    try {
      fs.rmSync(tmpDir, { recursive: true, force: true });
    } catch {}
  }
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
