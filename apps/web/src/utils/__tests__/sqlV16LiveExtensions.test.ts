import { describe, it } from 'node:test';
import assert from 'node:assert/strict';
import {
  expandSqlPostfixAtCursor,
  mergeDeepLintIntoEditorDiagnostics
} from '../sqlV16LiveExtensions.ts';

describe('sqlV16LiveExtensions', () => {
  it('expands dialect-aware postfix templates', () => {
    const pg = expandSqlPostfixAtCursor('orders.lim', 10, 'postgresql');
    assert.ok(pg);
    assert.equal(pg.apply, 'SELECT * FROM orders LIMIT 100');

    const mssql = expandSqlPostfixAtCursor('orders.lim', 10, 'sqlserver');
    assert.ok(mssql);
    assert.equal(mssql.apply, 'SELECT TOP 100 * FROM orders');

    const oracle = expandSqlPostfixAtCursor('orders.lim', 10, 'oracle');
    assert.ok(oracle);
    assert.equal(oracle.apply, 'SELECT * FROM orders FETCH FIRST 100 ROWS ONLY');

    const nn = expandSqlPostfixAtCursor('WHERE amount.nn', 15, 'mysql');
    assert.ok(nn);
    assert.equal(nn.apply, 'amount IS NOT NULL');
  });

  it('merges and deduplicates deep lint diagnostics with UTF-8 byte offsets', () => {
    const sql = '-- 中文注释\nSELECT * FROM orders WHERE YEAR(created_at) = 2025';
    const begin = new TextEncoder().encode('-- 中文注释\nSELECT * FROM orders WHERE ').length;
    const merged = mergeDeepLintIntoEditorDiagnostics(
      [],
      {
        ok: true,
        abiVersion: 1,
        diagnostics: [
          {
            code: 0,
            ruleId: 'V16_LINT_NON_SARGABLE',
            severity: 'warning',
            message: 'Non-SARGable predicate',
            line: 0,
            column: 0,
            endLine: 0,
            endColumn: 0,
            range: { begin, end: begin + 16 },
            quickFixes: []
          },
          {
            code: 0,
            ruleId: 'V16_LINT_NON_SARGABLE',
            severity: 'warning',
            message: 'Non-SARGable predicate',
            line: 0,
            column: 0,
            endLine: 0,
            endColumn: 0,
            range: { begin, end: begin + 16 },
            quickFixes: []
          }
        ]
      },
      sql
    );
    assert.equal(merged.length, 1);
    assert.equal(merged[0].line, 2);
    assert.equal((merged[0] as { ruleId?: string }).ruleId, 'V16_LINT_NON_SARGABLE');
  });
});
