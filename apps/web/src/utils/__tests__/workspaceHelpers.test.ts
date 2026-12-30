import assert from 'node:assert/strict';
import { describe, it } from 'node:test';
import {
  getGrantedDatabases,
  getGrantedSchemas,
  isDatabaseAllowedByGrants,
  isSchemaAllowedByGrants,
  resolvePreferredDatabase
} from '../assetScope.ts';
import {
  canDdlAssetDirectly,
  canWriteAssetDirectly,
  pickPreferredSchema,
  resolveContextSelectorMode,
  resolveEngineFamily,
  resolveEngineProfile
} from '../engineProfiles.ts';
import {
  buildPresetKeymap,
  KEYMAP_CHANGE_EVENT,
  KEYMAP_PRESETS,
  KEYMAP_STORAGE_KEY
} from '../keymapPresets.ts';
import {
  parseDelimitedText,
  parseJsonRecords,
  parseLocalFileToTable,
  sanitizeTableIdent
} from '../localFileParser.ts';
import {
  getDefaultContinueOnError,
  setDefaultContinueOnError,
  subscribeDefaultContinueOnError
} from '../queryExecPrefs.ts';
import { computeAutoColumnWidth, measureTextPx } from '../tableColumnSizing.ts';
import {
  detectSqlKindMismatch,
  getTicketKindColor,
  inferChangeTicketKind,
  isChangeTicketKind,
  normalizeCreateTicketKind
} from '../ticketKinds.ts';
import type { AssetItem } from '../../types/api.ts';

function makeAsset(overrides: Partial<AssetItem> = {}): AssetItem {
  return {
    id: 'a1',
    name: 'Test DB',
    assetKind: 'database',
    driverKey: 'postgresql',
    host: 'localhost',
    port: 5432,
    dbName: 'app',
    username: 'tester',
    envTier: 'dev',
    readOnly: false,
    ...overrides
  } as AssetItem;
}

describe('assetScope', () => {
  const future = Date.now() + 60_000;
  const past = Date.now() - 60_000;

  it('computes granted databases and ignores expired or wildcard scopes', () => {
    assert.deepEqual(getGrantedDatabases(null), { restricted: false, databases: [] });
    assert.deepEqual(getGrantedDatabases(makeAsset({ grantedScopes: [] })), { restricted: false, databases: [] });
    assert.deepEqual(
      getGrantedDatabases(makeAsset({ grantedScopes: [{ databaseName: 'old_db', schemaName: '*', accessMode: 'read', expireMs: past }] })),
      { restricted: false, databases: [] }
    );
    assert.deepEqual(
      getGrantedDatabases(makeAsset({ grantedScopes: [{ databaseName: '*', schemaName: '*', accessMode: 'read', expireMs: future }] })),
      { restricted: false, databases: [] }
    );
    assert.deepEqual(
      getGrantedDatabases(makeAsset({ grantedScopes: [{ databaseName: '   ', schemaName: '*', accessMode: 'read', expireMs: future }] })),
      { restricted: false, databases: [] }
    );

    const scoped = makeAsset({
      grantedScopes: [
        { databaseName: 'app_prod', schemaName: 'public', accessMode: 'read', expireMs: future },
        { databaseName: 'app_prod', schemaName: 'analytics', accessMode: 'read', expireMs: future },
        { databaseName: 'rpt_*', schemaName: '*', accessMode: 'read', expireMs: future },
        { databaseName: 'expired_db', schemaName: '*', accessMode: 'read', expireMs: past }
      ]
    });
    assert.deepEqual(getGrantedDatabases(scoped), { restricted: true, databases: ['app_prod', 'rpt_*'] });
    assert.equal(isDatabaseAllowedByGrants(scoped, 'APP_PROD'), true);
    assert.equal(isDatabaseAllowedByGrants(scoped, 'rpt_2025'), true);
    assert.equal(isDatabaseAllowedByGrants(scoped, 'expired_db'), false);
    assert.equal(isDatabaseAllowedByGrants(scoped, ''), false);
    assert.equal(isDatabaseAllowedByGrants(makeAsset(), 'anything'), true);
  });

  it('resolves preferred database respecting grant restrictions', () => {
    assert.equal(resolvePreferredDatabase(makeAsset({ dbName: 'app' }), 'custom'), 'custom');
    assert.equal(resolvePreferredDatabase(makeAsset({ dbName: 'app' }), ''), 'app');

    const scoped = makeAsset({
      dbName: 'admin',
      grantedScopes: [
        { databaseName: 'rpt_*', schemaName: '*', accessMode: 'read', expireMs: future },
        { databaseName: 'test', schemaName: '*', accessMode: 'read', expireMs: future }
      ]
    });
    assert.equal(resolvePreferredDatabase(scoped, 'rpt_daily'), 'rpt_daily');
    assert.equal(resolvePreferredDatabase(scoped, 'ungranted'), 'test');

    const defaultAllowed = makeAsset({
      dbName: 'rpt_main',
      grantedScopes: [{ databaseName: 'rpt_*', schemaName: '*', accessMode: 'read', expireMs: future }]
    });
    assert.equal(resolvePreferredDatabase(defaultAllowed, 'forbidden'), 'rpt_main');
    assert.equal(resolvePreferredDatabase(makeAsset({ dbName: 'admin', grantedScopes: [{ databaseName: 'rpt_*', schemaName: '*', accessMode: 'read', expireMs: future }] })), 'rpt_*');
  });

  it('computes granted schemas with wildcard and regex-metacharacter matching', () => {
    assert.deepEqual(getGrantedSchemas(null), { restricted: false, schemas: [] });

    const asset = makeAsset({
      dbName: 'app.v1',
      grantedScopes: [
        { databaseName: 'app.v1', schemaName: 'sales', accessMode: 'read', expireMs: future },
        { databaseName: 'app.v1', schemaName: 'pub_*', accessMode: 'read', expireMs: future },
        { databaseName: 'other_db', schemaName: '*', accessMode: 'read', expireMs: future },
        { databaseName: 'blank_schema', schemaName: '  ', accessMode: 'read', expireMs: future }
      ]
    });
    assert.deepEqual(getGrantedSchemas(asset, 'app.v1'), { restricted: true, schemas: ['sales', 'pub_*'] });
    assert.equal(isSchemaAllowedByGrants(asset, 'app.v1', 'sales'), true);
    assert.equal(isSchemaAllowedByGrants(asset, 'app.v1', 'pub_reporting'), true);
    assert.equal(isSchemaAllowedByGrants(asset, 'app.v1', 'secret'), false);
    assert.equal(isSchemaAllowedByGrants(asset, 'app.v1', ''), false);
    assert.equal(isSchemaAllowedByGrants(asset, 'appXv1', 'sales'), false);
    assert.deepEqual(getGrantedSchemas(asset, 'missing_db'), { restricted: true, schemas: [] });
    assert.deepEqual(getGrantedSchemas(asset, 'other_db'), { restricted: false, schemas: [] });
    assert.deepEqual(getGrantedSchemas(asset, 'blank_schema'), { restricted: false, schemas: [] });
  });
});

describe('ticketKinds', () => {
  it('identifies change ticket kinds and colors', () => {
    assert.equal(isChangeTicketKind('ddl_change'), true);
    assert.equal(isChangeTicketKind('dml_change'), true);
    assert.equal(isChangeTicketKind('sql_change'), true);
    assert.equal(isChangeTicketKind('data_export'), false);
    assert.equal(isChangeTicketKind('perm_grant'), false);
    assert.equal(isChangeTicketKind(undefined), false);

    assert.equal(getTicketKindColor('ddl_change'), 'purple');
    assert.equal(getTicketKindColor('dml_change'), 'blue');
    assert.equal(getTicketKindColor('data_export'), 'cyan');
    assert.equal(getTicketKindColor('perm_grant'), 'gold');
    assert.equal(getTicketKindColor('other'), 'default');
  });

  it('infers DDL vs DML for SQL (with comments and quotes) and JSON commands', () => {
    assert.equal(inferChangeTicketKind(''), 'dml_change');
    assert.equal(inferChangeTicketKind('  UPDATE users SET a = 1; '), 'dml_change');
    assert.equal(inferChangeTicketKind("INSERT INTO logs VALUES ('x; DROP TABLE users');"), 'dml_change');
    assert.equal(inferChangeTicketKind('/* head */\n-- line\nSELECT 1; ALTER TABLE users ADD c INT;'), 'ddl_change');
    assert.equal(inferChangeTicketKind('/* unclosed comment'), 'dml_change');
    assert.equal(inferChangeTicketKind('-- only comment'), 'dml_change');
    assert.equal(inferChangeTicketKind('TRUNCATE TABLE tmp_data'), 'ddl_change');
    assert.equal(inferChangeTicketKind('COMMENT ON TABLE users IS "ok"'), 'ddl_change');

    assert.equal(inferChangeTicketKind(JSON.stringify({ createIndexes: 'orders' })), 'ddl_change');
    assert.equal(inferChangeTicketKind(JSON.stringify({ action: 'CREATE_TOPIC', name: 't1' })), 'ddl_change');
    assert.equal(inferChangeTicketKind(JSON.stringify({ action: 'send_message' })), 'dml_change');
    assert.equal(inferChangeTicketKind(JSON.stringify({ update: 'orders' })), 'dml_change');
    assert.equal(inferChangeTicketKind('{invalid json\nCREATE TABLE x (id INT)'), 'dml_change');
  });

  it('normalizes create ticket kinds and detects mismatches', () => {
    assert.equal(normalizeCreateTicketKind('data_export', 'CREATE TABLE t(a INT)'), 'data_export');
    assert.equal(normalizeCreateTicketKind('perm_grant', 'DELETE FROM t'), 'perm_grant');
    assert.equal(normalizeCreateTicketKind('sql_change', 'DROP TABLE t'), 'ddl_change');
    assert.equal(normalizeCreateTicketKind(undefined, 'DELETE FROM t'), 'dml_change');

    assert.equal(detectSqlKindMismatch('dml_change', 'ALTER TABLE t ADD a INT'), 'ddl_change');
    assert.equal(detectSqlKindMismatch('ddl_change', 'UPDATE t SET a = 1'), 'dml_change');
    assert.equal(detectSqlKindMismatch('ddl_change', 'CREATE TABLE t (a INT)'), null);
    assert.equal(detectSqlKindMismatch('data_export', 'CREATE TABLE t (a INT)'), null);
    assert.equal(detectSqlKindMismatch('ddl_change', '   '), null);
  });
});

describe('keymapPresets', () => {
  it('exposes metadata and builds key bindings per preset', () => {
    assert.equal(typeof KEYMAP_STORAGE_KEY, 'string');
    assert.equal(typeof KEYMAP_CHANGE_EVENT, 'string');
    assert.equal(Object.keys(KEYMAP_PRESETS).length, 4);

    let runCalls = 0;
    let fmtCalls = 0;
    const onRun = () => {
      runCalls += 1;
    };
    const onFormat = () => {
      fmtCalls += 1;
    };

    const def = buildPresetKeymap({ preset: 'default', onRun, onFormat });
    assert.deepEqual(def.map((b) => b.key), ['Mod-Enter', 'Shift-Alt-f', 'Mod-/', 'Shift-Alt-ArrowDown']);
    assert.equal(def[0].run?.({} as never), true);
    assert.equal(def[1].run?.({} as never), true);
    assert.equal(runCalls, 1);
    assert.equal(fmtCalls, 1);

    const dg = buildPresetKeymap({ preset: 'datagrip', onRun, onFormat });
    assert.deepEqual(dg.map((b) => b.key), ['Mod-Enter', 'Mod-Alt-l', 'Mod-/', 'Mod-d']);

    const vs = buildPresetKeymap({ preset: 'vscode', onRun, onFormat });
    assert.deepEqual(vs.map((b) => b.key), ['Mod-Enter', 'Shift-Alt-f', 'Mod-/', 'Shift-Alt-ArrowDown']);

    const nav = buildPresetKeymap({ preset: 'navicat', onRun, onFormat });
    assert.deepEqual(nav.map((b) => b.key), ['Mod-r', 'Mod-Shift-f', 'Mod-/', 'Mod-d']);

    const minimal = buildPresetKeymap({ preset: 'default' });
    assert.deepEqual(minimal.map((b) => b.key), ['Mod-/', 'Shift-Alt-ArrowDown']);
  });
});

describe('engineProfiles', () => {
  it('resolves engine families and profiles', () => {
    assert.equal(resolveEngineFamily(undefined, 'ssh'), 'ssh');
    assert.equal(resolveEngineFamily('ssh'), 'ssh');
    assert.equal(resolveEngineFamily(''), 'sql');
    assert.equal(resolveEngineFamily('documentdb'), 'mongo');
    assert.equal(resolveEngineFamily('valkey'), 'redis');
    assert.equal(resolveEngineFamily('opensearch'), 'search');
    assert.equal(resolveEngineFamily('kafka'), 'mq');
    assert.equal(resolveEngineFamily('zk'), 'config');
    assert.equal(resolveEngineFamily('neo4j'), 'graph');
    assert.equal(resolveEngineFamily('influxdb'), 'timeseries');
    assert.equal(resolveEngineFamily('mysql'), 'sql');

    assert.equal(resolveEngineProfile(null).family, 'sql');
    assert.equal(resolveEngineProfile({ driverKey: 'postgresql', assetKind: 'database' }).supportsSqlTools, true);
    assert.equal(resolveEngineProfile({ driverKey: 'redis', assetKind: 'database' }).defaultTabKind, 'redis_browser');
    assert.equal(resolveEngineProfile({ driverKey: 'mongodb', assetKind: 'database' }).supportsSqlTools, false);
  });

  it('enforces direct write and DDL permissions by env tier, readOnly, and grants', () => {
    const future = Date.now() + 60_000;
    const past = Date.now() - 60_000;

    assert.equal(canWriteAssetDirectly(null, true), false);
    assert.equal(canWriteAssetDirectly(makeAsset({ envTier: 'prod' }), true), false);
    assert.equal(canWriteAssetDirectly(makeAsset({ readOnly: true }), true), false);
    assert.equal(canWriteAssetDirectly(makeAsset({ envTier: 'staging' }), true), true);
    assert.equal(canWriteAssetDirectly(makeAsset({ envTier: 'staging' }), false), false);

    const writeScoped = makeAsset({
      envTier: 'staging',
      grantedScopes: [
        { databaseName: 'app_*', schemaName: '*', accessMode: 'write', expireMs: future },
        { databaseName: 'ro_db', schemaName: '*', accessMode: 'read', expireMs: future },
        { databaseName: 'old_db', schemaName: '*', accessMode: 'ddl', expireMs: past }
      ]
    });
    assert.equal(canWriteAssetDirectly(writeScoped, false, 'app_1'), true);
    assert.equal(canWriteAssetDirectly(writeScoped, false, 'ro_db'), false);
    assert.equal(canWriteAssetDirectly(writeScoped, false, 'old_db'), false);

    assert.equal(canDdlAssetDirectly(null, true, true), false);
    assert.equal(canDdlAssetDirectly(makeAsset({ envTier: 'prod' }), true, true), false);
    assert.equal(canDdlAssetDirectly(makeAsset({ readOnly: true }), true, true), false);
    assert.equal(canDdlAssetDirectly(makeAsset({ envTier: 'staging' }), true, true), true);
    assert.equal(canDdlAssetDirectly(makeAsset({ envTier: 'staging' }), true, false), false);
    assert.equal(canDdlAssetDirectly(makeAsset({ envTier: 'dev' }), true, false), true);

    const ddlScoped = makeAsset({
      envTier: 'dev',
      grantedScopes: [
        { databaseName: 'dev_db', schemaName: '*', accessMode: 'ddl', expireMs: future },
        { databaseName: 'rw_db', schemaName: '*', accessMode: 'write', expireMs: future }
      ]
    });
    assert.equal(canDdlAssetDirectly(ddlScoped, false, false, 'dev_db'), true);
    assert.equal(canDdlAssetDirectly(ddlScoped, false, false, 'rw_db'), false);
  });

  it('resolves context selector modes and preferred schemas', () => {
    assert.equal(resolveContextSelectorMode(), 'database_only');
    assert.equal(resolveContextSelectorMode('sqlite'), 'none');
    assert.equal(resolveContextSelectorMode('access'), 'none');
    assert.equal(resolveContextSelectorMode('oracle'), 'schema_only');
    assert.equal(resolveContextSelectorMode('dm8'), 'schema_only');
    assert.equal(resolveContextSelectorMode('oceanbase_oracle'), 'schema_only');
    assert.equal(resolveContextSelectorMode('obmysql'), 'database_only');
    assert.equal(resolveContextSelectorMode('oceanbase_mysql'), 'database_only');
    assert.equal(resolveContextSelectorMode('postgresql'), 'database_and_schema');
    assert.equal(resolveContextSelectorMode('sqlserver'), 'database_and_schema');
    assert.equal(resolveContextSelectorMode('snowflake'), 'database_and_schema');
    assert.equal(resolveContextSelectorMode('duckdb'), 'database_and_schema');
    assert.equal(resolveContextSelectorMode('mysql'), 'database_only');
    assert.equal(resolveContextSelectorMode('clickhouse'), 'database_only');

    assert.equal(pickPreferredSchema([], 'postgresql', 'u', 'cur'), 'cur');
    assert.equal(pickPreferredSchema(['public', 'analytics'], 'postgresql', 'u', 'ANALYTICS'), 'analytics');
    assert.equal(pickPreferredSchema(['guest', 'dbo', 'public'], 'sqlserver'), 'dbo');
    assert.equal(pickPreferredSchema(['SYS', 'APP_USER'], 'oracle', 'app_user'), 'APP_USER');
    assert.equal(pickPreferredSchema(['other', 'public'], 'postgresql'), 'public');
    assert.equal(pickPreferredSchema(['first', 'second'], 'postgresql'), 'first');
  });
});

describe('tableColumnSizing', () => {
  it('measures fallback widths in zero-DOM environments and computes bounded column widths', () => {
    assert.equal(measureTextPx(''), 0);
    const asciiW = measureTextPx('abcd');
    const cjkW = measureTextPx('中文测试');
    assert.equal(asciiW, 30);
    assert.equal(cjkW, 52);

    assert.equal(computeAutoColumnWidth('id', [1, 2, 3]), 64);
    assert.equal(computeAutoColumnWidth('x', ['a'.repeat(200)]), 420);
    assert.equal(computeAutoColumnWidth('x', [null, undefined]), 64);
    assert.equal(
      computeAutoColumnWidth('x', ['short\n' + 'z'.repeat(200)]),
      Math.round(measureTextPx('short') + 26)
    );
    assert.equal(
      computeAutoColumnWidth('x', ['s', 'l'.repeat(40)], { maxSamples: 1, minPx: 50 }),
      50
    );
  });
});

describe('queryExecPrefs', () => {
  it('degrades gracefully without window or localStorage', () => {
    assert.equal(getDefaultContinueOnError(), false);
    assert.doesNotThrow(() => setDefaultContinueOnError(true));
    const unsub = subscribeDefaultContinueOnError(() => {});
    assert.equal(typeof unsub, 'function');
    assert.doesNotThrow(() => unsub());
  });
});

describe('localFileParser', () => {
  it('sanitizes file names into SQL table identifiers', () => {
    assert.equal(sanitizeTableIdent('Sales-2025.csv', 't1'), 'sales_2025');
    assert.equal(sanitizeTableIdent('2025_report.json', 't1'), 't_2025_report');
    assert.equal(sanitizeTableIdent('.csv', 'fallback_t'), 'fallback_t');
  });

  it('parses CSV and TSV text with quotes, CRLF, blank lines, and scalar coercion', () => {
    assert.deepEqual(parseDelimitedText('', ','), { columns: [], rows: [] });
    const csv = 'id,,note,big\r\n1,hello,"a, ""b""\nc",9007199254740993\r\n\r\n-2.5,NULL,,\n';
    assert.deepEqual(parseDelimitedText(csv, ','), {
      columns: ['id', 'col_2', 'note', 'big'],
      rows: [
        [1, 'hello', 'a, "b"\nc', '9007199254740993'],
        [-2.5, null, null, null]
      ]
    });

    const tsv = 'k\tv\nalpha\t10\nbeta\t20';
    assert.deepEqual(parseDelimitedText(tsv, '\t'), {
      columns: ['k', 'v'],
      rows: [
        ['alpha', 10],
        ['beta', 20]
      ]
    });
  });

  it('parses JSON arrays, single objects, and NDJSON records', () => {
    assert.deepEqual(parseJsonRecords('   '), { columns: [], rows: [] });
    assert.deepEqual(
      parseJsonRecords(JSON.stringify([{ a: 1, b: true }, { a: 2, c: { nested: 1 } }, 'raw'])),
      {
        columns: ['a', 'b', 'c', 'value'],
        rows: [
          [1, true, null, null],
          [2, null, '{"nested":1}', null],
          [null, null, null, 'raw']
        ]
      }
    );
    assert.deepEqual(parseJsonRecords('{"id":1}\n{"id":2,"name":"x"}\n'), {
      columns: ['id', 'name'],
      rows: [
        [1, null],
        [2, 'x']
      ]
    });
  });

  it('parses local files and rejects oversized payloads', async () => {
    const csvFile = new File(['id,name\n1,alice'], 'Users.csv', { type: 'text/csv' });
    assert.deepEqual(await parseLocalFileToTable(csvFile, 0), {
      name: 'users',
      columns: ['id', 'name'],
      rows: [[1, 'alice']]
    });

    const tsvFile = new File(['k\tv\na\t1'], 'pairs.tsv');
    assert.deepEqual(await parseLocalFileToTable(tsvFile, 1), {
      name: 'pairs',
      columns: ['k', 'v'],
      rows: [['a', 1]]
    });

    const ndjsonFile = new File(['{"x":1}\n{"x":2}'], 'events.jsonl');
    assert.deepEqual(await parseLocalFileToTable(ndjsonFile, 2), {
      name: 'events',
      columns: ['x'],
      rows: [[1], [2]]
    });

    const bigFile = {
      name: 'huge.csv',
      size: 9 * 1024 * 1024,
      text: async () => ''
    } as File;
    await assert.rejects(() => parseLocalFileToTable(bigFile, 0), /8 MB/);
  });
});
