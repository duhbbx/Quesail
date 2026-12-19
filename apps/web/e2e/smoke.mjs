// Zero-dependency Node 20+ smoke verification suite for Quesail Web & Control Plane.
// Usage:
//   QUESAIL_BASE_URL=http://127.0.0.1:8080 node e2e/smoke.mjs
// Optional authenticated checks:
//   QUESAIL_E2E_USER=admin QUESAIL_E2E_PASS='...' node e2e/smoke.mjs

import assert from 'node:assert/strict';

const BASE = (process.env.QUESAIL_BASE_URL || 'http://127.0.0.1:8080').replace(/\/+$/, '');
const USER = process.env.QUESAIL_E2E_USER || '';
const PASS = process.env.QUESAIL_E2E_PASS || '';

async function req(path, opts = {}) {
  const res = await fetch(`${BASE}${path}`, opts);
  const text = await res.text();
  let json = null;
  try {
    json = text ? JSON.parse(text) : null;
  } catch {
    json = null;
  }
  return { status: res.status, text, json };
}

async function main() {
  console.log(`[smoke] Target: ${BASE}`);

  // 1. Health check
  const health = await req('/api/v1/health');
  assert.equal(health.status, 200, `health HTTP ${health.status}: ${health.text}`);
  assert.equal(health.json?.status, 'ok', `health status != ok: ${health.text}`);
  console.log(`[smoke] PASS /api/v1/health (db=${health.json?.dbDriver}, worker=${health.json?.workerStatus})`);

  // 2. SPA entry
  const root = await req('/');
  assert.equal(root.status, 200, `SPA root HTTP ${root.status}`);
  assert.match(root.text, /<div id="root"/, 'SPA root missing #root mount node');
  console.log('[smoke] PASS GET / (SPA HTML served)');

  if (!USER || !PASS) {
    console.log('[smoke] SKIP authenticated checks (set QUESAIL_E2E_USER and QUESAIL_E2E_PASS to enable)');
    return;
  }

  // 3. Login
  const login = await req('/api/v1/auth/login', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ mode: 'local', username: USER, password: PASS })
  });
  assert.equal(login.status, 200, `login HTTP ${login.status}: ${login.text}`);
  const token = login.json?.accessToken;
  assert.ok(token, 'login did not return accessToken');
  const authHeaders = {
    Authorization: `Bearer ${token}`,
    'Content-Type': 'application/json'
  };
  console.log('[smoke] PASS /api/v1/auth/login');

  // 4. C++ SQL Kernel status
  const kStatus = await req('/api/v1/sql/kernel/status', { headers: authHeaders });
  assert.equal(kStatus.status, 200, `kernel/status HTTP ${kStatus.status}`);
  assert.equal(kStatus.json?.available, true, `expected libquesail_sql_c available=true, got ${kStatus.text}`);
  assert.ok(Number(kStatus.json?.abiVersion) >= 1, `unexpected abiVersion: ${kStatus.text}`);
  console.log(`[smoke] PASS /api/v1/sql/kernel/status (abi=v${kStatus.json.abiVersion}, lib=${kStatus.json.libPath})`);

  // 5. SQL Lint via C++ kernel
  const lint = await req('/api/v1/sql/lint', {
    method: 'POST',
    headers: authHeaders,
    body: JSON.stringify({ dialect: 'postgresql', sql: 'SELECT * FROM orders; DELETE FROM logs;' })
  });
  assert.equal(lint.status, 200, `sql/lint HTTP ${lint.status}: ${lint.text}`);
  console.log(`[smoke] PASS /api/v1/sql/lint (engine=${lint.json?.engine}, diags=${lint.json?.diagnostics?.length ?? 0})`);

  // 6. EXPLAIN ANALYZE feedback
  const explain = await req('/api/v1/sql/explain-feedback', {
    method: 'POST',
    headers: authHeaders,
    body: JSON.stringify({
      dialect: 'postgresql',
      sql: 'SELECT * FROM orders WHERE status = \'OPEN\';',
      explainText: 'Seq Scan on orders  (cost=0.00..12.00 rows=10 width=64) (actual time=0.01..1.20 rows=5000 loops=1)'
    })
  });
  assert.equal(explain.status, 200, `explain-feedback HTTP ${explain.status}: ${explain.text}`);
  console.log(`[smoke] PASS /api/v1/sql/explain-feedback (parsed=${explain.json?.parsed})`);

  // 7. Custom lint pack GET
  const pack = await req('/api/v1/sql-lint/custom-pack', { headers: authHeaders });
  assert.equal(pack.status, 200, `custom-pack HTTP ${pack.status}`);
  console.log('[smoke] PASS GET /api/v1/sql-lint/custom-pack');

  // 8. Local file analytics SQL sandbox
  const ana = await req('/api/v1/workbench/file-analytics/query', {
    method: 'POST',
    headers: authHeaders,
    body: JSON.stringify({
      tables: [{ name: 't', columns: ['k', 'v'], rows: [['a', 10], ['a', 5], ['b', 20]] }],
      sql: 'SELECT k, SUM(v) AS s FROM t GROUP BY k ORDER BY s DESC;'
    })
  });
  assert.equal(ana.status, 200, `file-analytics HTTP ${ana.status}: ${ana.text}`);
  assert.equal(ana.json?.rowCount, 2, `unexpected rowCount: ${ana.text}`);
  console.log('[smoke] PASS POST /api/v1/workbench/file-analytics/query');

  // 9. Wave A–B endpoints smoke checks
  for (const ep of [
    '/api/v1/notebooks',
    '/api/v1/governance/rls-policies',
    '/api/v1/security/ueba/config',
    '/api/v1/ai/runbooks/templates',
    '/api/v1/bi/dashboards',
    '/api/v1/datalake/connections',
    '/api/v1/catalog/wiki',
    '/api/v1/dqc/rules',
    '/api/v1/schema-history'
  ]) {
    const r = await req(ep, { headers: authHeaders });
    assert.equal(r.status, 200, `${ep} HTTP ${r.status}`);
    console.log(`[smoke] PASS GET ${ep}`);
  }
}

main().catch((err) => {
  console.error('[smoke] FAIL:', err);
  process.exit(1);
});
