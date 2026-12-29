import assert from 'node:assert/strict';
import { describe, it } from 'node:test';
import { decodeCellSmart } from '../cellSmartDecoders.ts';
import {
  buildHostPort,
  buildPasswordlessConnectionUrl,
  buildPasswordlessJdbcUrl
} from '../connectionCopyHelper.ts';
import { escapeHtmlForReport } from '../compareReportHtml.ts';
import { matchLiveTemplates } from '../sqlLiveTemplates.ts';
import { computeSimpleLineDiff } from '../sqlLocalHistory.ts';
import { generateVisualQuerySql } from '../visualQuerySqlGen.ts';

describe('cellSmartDecoders', () => {
  it('decodes Unix seconds and milliseconds timestamps', () => {
    const sec = decodeCellSmart('1700000000');
    assert.ok(sec.some((r) => r.format === 'Unix 时间戳' && r.summary.includes('2023-11-14')));
    const ms = decodeCellSmart('1700000000000');
    assert.ok(ms.some((r) => r.format === 'Unix 时间戳' && r.summary.includes('毫秒')));
  });

  it('decodes JWT token header and payload', () => {
    const header = Buffer.from(JSON.stringify({ alg: 'HS256', typ: 'JWT' })).toString('base64url');
    const payload = Buffer.from(JSON.stringify({ sub: 'u_42', role: 'analyst' })).toString('base64url');
    const res = decodeCellSmart(`${header}.${payload}.sig`);
    const jwt = res.find((r) => r.format === 'JWT Token');
    assert.ok(jwt);
    assert.ok(jwt.summary.includes('HS256'));
    assert.ok(jwt.summary.includes('u_42'));
  });

  it('decodes Base64 and Hex dumps', () => {
    const b64 = Buffer.from('hello-quesail').toString('base64');
    assert.ok(decodeCellSmart(b64).some((r) => r.format === 'Base64 解码' && r.detail.includes('hello-quesail')));
    assert.ok(decodeCellSmart('0x48656c6c6f').some((r) => r.format === 'Hex Dump' && r.detail.includes('Hello')));
  });
});

describe('connectionCopyHelper', () => {
  it('builds strictly passwordless URLs and JDBC URLs', () => {
    const asset = { driverKey: 'postgresql', host: 'db.internal', port: 5432, username: 'reader', dbName: 'app' };
    const url = buildPasswordlessConnectionUrl(asset, { schema: 'analytics' });
    assert.equal(url, 'postgresql://reader@db.internal:5432/app?currentSchema=analytics');
    assert.equal(buildHostPort(asset), 'db.internal:5432');
    const jdbc = buildPasswordlessJdbcUrl(asset, { schema: 'analytics' });
    assert.equal(jdbc, 'jdbc:postgresql://db.internal:5432/app?currentSchema=analytics');
    assert.ok(!url.includes('password') && !jdbc.includes('password'));
  });
});

describe('sqlLiveTemplates & diff helpers', () => {
  it('filters live templates by dialect and trigger prefix', () => {
    const pg = matchLiveTemplates('postgresql', 'exp');
    assert.ok(pg.some((t) => t.id === 'pg_explain'));
    const mysql = matchLiveTemplates('mysql', 'exp');
    assert.ok(!mysql.some((t) => t.id === 'pg_explain'));
  });

  it('escapes HTML report characters safely', () => {
    assert.equal(escapeHtmlForReport('<script>"x"&y</script>'), '&lt;script&gt;&quot;x&quot;&amp;y&lt;/script&gt;');
  });

  it('computes line diffs cleanly', () => {
    const diff = computeSimpleLineDiff('SELECT 1\nFROM a', 'SELECT 1\nFROM b');
    assert.ok(diff.some((d) => d.kind === 'removed' && d.text === 'FROM a'));
    assert.ok(diff.some((d) => d.kind === 'added' && d.text === 'FROM b'));
  });
});

describe('generateVisualQuerySql', () => {
  it('generates multi-table JOIN query with WHERE, GROUP BY, aggregate, ORDER BY, LIMIT', () => {
    const sql = generateVisualQuerySql({
      dialect: 'mysql',
      tables: [
        { id: 't1', schema: 'shop', table: 'orders', alias: 'o', selectedColumns: ['user_id'], columns: ['id', 'user_id', 'amount'] },
        { id: 't2', schema: 'shop', table: 'users', alias: 'u', selectedColumns: ['name'], columns: ['id', 'name'] }
      ],
      joins: [{ id: 'j1', sourceTableId: 't1', sourceColumn: 'user_id', targetTableId: 't2', targetColumn: 'id', joinType: 'LEFT' }],
      filters: [{ id: 'f1', tableAlias: 'o', column: 'amount', op: '>', value: '100' }],
      aggregates: [{ fn: 'SUM', tableAlias: 'o', column: 'amount', alias: 'total_amt' }],
      groupBy: ['o.user_id', 'u.name'],
      orderBy: 'total_amt',
      orderDir: 'DESC',
      limit: 50
    });
    assert.ok(sql.includes('SELECT `o`.`user_id`, `u`.`name`, SUM(`o`.`amount`) AS `total_amt`'));
    assert.ok(sql.includes('FROM `shop`.`orders` `o`'));
    assert.ok(sql.includes('LEFT JOIN `shop`.`users` `u` ON `o`.`user_id` = `u`.`id`'));
    assert.ok(sql.includes('WHERE `o`.`amount` > 100'));
    assert.ok(sql.includes('GROUP BY `o`.`user_id`, `u`.`name`'));
    assert.ok(sql.includes('LIMIT 50;'));
  });
});
