import assert from 'node:assert/strict';
import { registerHooks } from 'node:module';
import { describe, it } from 'node:test';
import { buildSelectRowLimitSql } from '../sqlDmlTemplates.ts';
import {
  formatQualifiedSqlName,
  identifierNeedsQuoting,
  quoteSqlIdentifier,
  quoteSqlTableRef,
  RESERVED_SQL_IDENTIFIERS
} from '../sqlIdentifiers.ts';
import {
  formatSqlParamLiteral,
  scanSqlParameters,
  substituteSqlParameters
} from '../sqlParameters.ts';
import { classifyMongoCommandObject, transpileMongoInput } from '../mongoShellParser.ts';

// sqlStarExpand.ts imports './sqlIdentifiers' without an explicit .ts extension.
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (specifier.startsWith('./') && !/\.[a-z]+$/i.test(specifier)) {
      try {
        return nextResolve(`${specifier}.ts`, context);
      } catch {
        // Fall through to default resolution.
      }
    }
    return nextResolve(specifier, context);
  }
});

const {
  expandStatementStars,
  findAllStarExpansionsInStatement,
  findProjectionStarOffsets,
  findStarExpansionAtCursor,
  quoteIdentIfNeeded
} = await import('../sqlStarExpand.ts');

describe('sqlIdentifiers', () => {
  it('exposes reserved SQL identifiers', () => {
    assert.ok(RESERVED_SQL_IDENTIFIERS.has('SELECT'));
    assert.ok(RESERVED_SQL_IDENTIFIERS.has('ORDER'));
    assert.ok(!RESERVED_SQL_IDENTIFIERS.has('CUSTOMER_ID'));
  });

  it('detects whether identifiers need quoting by dialect', () => {
    assert.equal(identifierNeedsQuoting(''), true);
    assert.equal(identifierNeedsQuoting('order items'), true);
    assert.equal(identifierNeedsQuoting('123abc'), true);
    assert.equal(identifierNeedsQuoting('用户表'), true);
    assert.equal(identifierNeedsQuoting('user_id$1'), false);
    assert.equal(identifierNeedsQuoting('select'), true);
    assert.equal(identifierNeedsQuoting('USER', 'mysql'), true);

    // Uppercase-folding dialects
    for (const d of ['oracle', 'dameng', 'dm', 'dm8', 'yashan', 'db2', 'snowflake', 'firebird', 'oceanbase_oracle']) {
      assert.equal(identifierNeedsQuoting('USERS', d), false, d);
      assert.equal(identifierNeedsQuoting('users', d), true, d);
      assert.equal(identifierNeedsQuoting('Users', d), true, d);
    }
    // OceanBase MySQL modes do not fold uppercase
    assert.equal(identifierNeedsQuoting('Users', 'obmysql'), false);
    assert.equal(identifierNeedsQuoting('Users', 'oceanbase_mysql'), false);
    assert.equal(identifierNeedsQuoting('Users', 'oceanbase'), false);

    // Lowercase-folding dialects
    for (const d of ['postgres', 'postgresql', 'pg', 'kingbase', 'opengauss', 'vastbase', 'gauss', 'highgo', 'ivorysql', 'duckdb', 'redshift', 'hologres', 'spanner_postgres']) {
      assert.equal(identifierNeedsQuoting('users', d), false, d);
      assert.equal(identifierNeedsQuoting('USERS', d), true, d);
      assert.equal(identifierNeedsQuoting('Users', d), true, d);
    }

    // Non-folding dialects
    assert.equal(identifierNeedsQuoting('Users', 'mysql'), false);
    assert.equal(identifierNeedsQuoting('Users', 'sqlite'), false);
    assert.equal(identifierNeedsQuoting('Users', 'sqlserver'), false);
    assert.equal(identifierNeedsQuoting('Users'), false);
  });

  it('quotes identifiers with dialect-specific delimiters and escaping', () => {
    assert.equal(quoteSqlIdentifier('', 'mysql'), '');
    assert.equal(quoteSqlIdentifier('users', 'mysql', 'minimal'), 'users');
    assert.equal(quoteSqlIdentifier('users', 'mysql', 'always'), '`users`');
    assert.equal(quoteSqlIdentifier('a`b', 'mysql'), '`a``b`');
    assert.equal(quoteSqlIdentifier('order', 'mariadb'), '`order`');
    assert.equal(quoteSqlIdentifier('order', 'tidb'), '`order`');
    assert.equal(quoteSqlIdentifier('order', 'doris'), '`order`');
    assert.equal(quoteSqlIdentifier('order', 'starrocks'), '`order`');
    assert.equal(quoteSqlIdentifier('order', 'bigquery'), '`order`');
    assert.equal(quoteSqlIdentifier('order', 'spanner'), '`order`');
    assert.equal(quoteSqlIdentifier('order', 'spanner_postgres'), '"order"');
    assert.equal(quoteSqlIdentifier('order', 'obmysql'), '`order`');

    assert.equal(quoteSqlIdentifier('a]b', 'sqlserver'), '[a]]b]');
    assert.equal(quoteSqlIdentifier('order', 'mssql'), '[order]');
    assert.equal(quoteSqlIdentifier('order', 'access'), '[order]');

    assert.equal(quoteSqlIdentifier('a\\b"c', 'highgo'), 'U&"a\\\\b""c"');
    assert.equal(quoteSqlIdentifier('MyCol', 'ivorysql'), 'U&"MyCol"');

    assert.equal(quoteSqlIdentifier('a\\b`c', 'clickhouse'), '`a\\\\b\\`c`');
    assert.equal(quoteSqlIdentifier('order', 'ch'), '`order`');

    assert.equal(quoteSqlIdentifier('a"b', 'postgresql'), '"a""b"');
    assert.equal(quoteSqlIdentifier('users', 'oracle'), '"users"');
    assert.equal(quoteSqlIdentifier('USERS', 'oracle'), 'USERS');
    assert.equal(quoteSqlIdentifier('USERS', 'oracle', 'always'), '"USERS"');
    assert.equal(quoteSqlIdentifier('a"b'), '"a""b"');
  });

  it('formats qualified names and raw table references', () => {
    assert.equal(formatQualifiedSqlName([' shop ', undefined, '', null, 'order'], 'mysql'), 'shop.`order`');
    assert.equal(formatQualifiedSqlName(['public', 'users'], 'postgresql', 'always'), '"public"."users"');

    assert.equal(quoteSqlTableRef('   ', 'mysql'), '');
    assert.equal(quoteSqlTableRef('"already"."quoted"', 'postgresql'), '"already"."quoted"');
    assert.equal(quoteSqlTableRef('`already`', 'mysql'), '`already`');
    assert.equal(quoteSqlTableRef('[already]', 'sqlserver'), '[already]');
    assert.equal(quoteSqlTableRef('U&"already"', 'highgo'), 'U&"already"');
    assert.equal(quoteSqlTableRef('shop.order items', 'mysql'), 'shop.`order items`');
    assert.equal(quoteSqlTableRef('public.Users', 'postgresql'), 'public."Users"');
    assert.equal(quoteSqlTableRef('...', 'mysql'), '...');
  });
});

describe('sqlParameters', () => {
  it('scans supported parameter syntaxes and ignores strings, identifiers, comments, casts, and globals', () => {
    const sql = [
      '-- :ignored_line @ignored_line {{ignored_line}}',
      '/* :ignored_block ${ignored_block} */',
      "SELECT :id, {{ status }}, ${tenant}, @owner, 'not :str '' :still'' \\' :esc',",
      '"col:name""x", `col@name`, @@global_var, amount::numeric, email@domain.com, {{123}}, ${123}',
      'FROM orders WHERE id = :id AND status = {{ status }}'
    ].join('\n');

    const { params, spans } = scanSqlParameters(sql);
    assert.deepEqual(params, [':id', '{{ status }}', '${tenant}', '@owner']);
    assert.equal(spans.length, 6);
    for (const sp of spans) {
      assert.equal(sql.slice(sp.start, sp.end), sp.key);
    }
  });

  it('formats SQL parameter literals with and without autoQuote', () => {
    assert.equal(formatSqlParamLiteral('', true), "''");
    assert.equal(formatSqlParamLiteral('   ', false), "''");
    assert.equal(formatSqlParamLiteral('raw text', false), 'raw text');
    assert.equal(formatSqlParamLiteral('42', true), '42');
    assert.equal(formatSqlParamLiteral('-3.14', true), '-3.14');
    assert.equal(formatSqlParamLiteral('null', true), 'NULL');
    assert.equal(formatSqlParamLiteral('true', true), 'TRUE');
    assert.equal(formatSqlParamLiteral('False', true), 'FALSE');
    assert.equal(formatSqlParamLiteral("'already'", true), "'already'");
    assert.equal(formatSqlParamLiteral("O'Brien", true), "'O''Brien'");
  });

  it('substitutes SQL parameters and leaves plain SQL untouched', () => {
    assert.equal(substituteSqlParameters('SELECT 1', { ':id': '9' }, true), 'SELECT 1');
    const sql = 'SELECT * FROM t WHERE id = :id AND name = {{name}} AND id2 = :id AND missing = @m';
    assert.equal(
      substituteSqlParameters(sql, { ':id': '100', '{{name}}': "O'Connor" }, true),
      "SELECT * FROM t WHERE id = 100 AND name = 'O''Connor' AND id2 = 100 AND missing = ''"
    );
    assert.equal(
      substituteSqlParameters('SELECT :x', { ':x': '1 + 1' }, false),
      'SELECT 1 + 1'
    );
  });
});

describe('sqlDmlTemplates', () => {
  it('builds dialect-appropriate row limit queries', () => {
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'mysql'),
      'SELECT *\nFROM users\nLIMIT 100;'
    );
    assert.equal(
      buildSelectRowLimitSql('id, name', 'users', 'postgresql', { whereClause: '  active = true  ', limit: 25.9 }),
      'SELECT id, name\nFROM users\nWHERE active = true\nLIMIT 25;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'mysql', { whereClause: '   ', limit: -5 }),
      'SELECT *\nFROM users\nLIMIT 100;'
    );
    assert.equal(
      buildSelectRowLimitSql('\n  id', 'users', 'sqlserver', { limit: 10 }),
      'SELECT TOP 10\n  id\nFROM users;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'mssql', { limit: 5 }),
      'SELECT TOP 5 *\nFROM users;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'access', { limit: 5 }),
      'SELECT TOP 5 *\nFROM users;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'sybase', { limit: 5 }),
      'SELECT TOP 5 *\nFROM users;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'firebird', { limit: 15 }),
      'SELECT FIRST 15 *\nFROM users;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'informix', { limit: 15 }),
      'SELECT FIRST 15 *\nFROM users;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'oracle', { limit: 20 }),
      'SELECT *\nFROM users\nFETCH FIRST 20 ROWS ONLY;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'db2', { limit: 20 }),
      'SELECT *\nFROM users\nFETCH FIRST 20 ROWS ONLY;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'derby', { limit: 20 }),
      'SELECT *\nFROM users\nFETCH FIRST 20 ROWS ONLY;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'oceanbase_oracle', { limit: 20 }),
      'SELECT *\nFROM users\nFETCH FIRST 20 ROWS ONLY;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'obmysql', { limit: 20 }),
      'SELECT *\nFROM users\nLIMIT 20;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'oceanbase_mysql', { limit: 20 }),
      'SELECT *\nFROM users\nLIMIT 20;'
    );
    assert.equal(
      buildSelectRowLimitSql('*', 'users', 'oceanbase', { limit: 20 }),
      'SELECT *\nFROM users\nLIMIT 20;'
    );
  });
});

describe('sqlStarExpand', () => {
  const schema = {
    'shop.orders': ['id', 'user_id', 'order'],
    users: ['id', 'UserName']
  };

  it('quotes identifiers minimally', () => {
    assert.equal(quoteIdentIfNeeded('id', 'postgresql'), 'id');
    assert.equal(quoteIdentIfNeeded('UserName', 'postgresql'), '"UserName"');
    assert.equal(quoteIdentIfNeeded('order', 'mysql'), '`order`');
  });

  it('finds projection star offsets and ignores non-projection stars', () => {
    const sql = 'SELECT DISTINCT *, o.*, COUNT(*), 2 * 3 FROM shop.orders o; -- comment\nSELECT * FROM users;';
    const offsets = findProjectionStarOffsets(sql, 10);
    assert.equal(offsets.length, 2);
    assert.equal(sql.slice(offsets[0] - 1, offsets[0]), '*');
    assert.equal(sql.slice(offsets[1] - 1, offsets[1]), '*');

    const secondOffsets = findProjectionStarOffsets(sql, sql.length);
    assert.equal(secondOffsets.length, 1);
    assert.equal(sql.slice(secondOffsets[0] - 1, secondOffsets[0]), '*');

    const trailingSemi = 'SELECT * FROM users;';
    assert.equal(findProjectionStarOffsets(trailingSemi, trailingSemi.length).length, 1);
  });

  it('expands single-table bare and qualified stars', () => {
    const bare = 'SELECT * FROM shop.orders WHERE id > 0';
    const bareMatches = findAllStarExpansionsInStatement(bare, 8, schema, 'mysql');
    assert.equal(bareMatches.length, 1);
    assert.equal(bareMatches[0].insertText, 'id, user_id, `order`');
    assert.equal(bareMatches[0].ownerLabel, 'orders');
    assert.equal(bareMatches[0].isQualified, false);

    const qual = 'SELECT o.* FROM shop.orders AS o';
    const qualMatches = findAllStarExpansionsInStatement(qual, 9, schema, 'mysql');
    assert.equal(qualMatches.length, 1);
    assert.equal(qualMatches[0].insertText, 'id, o.user_id, o.`order`');
    assert.equal(qualMatches[0].previewText, 'o.id, o.user_id, o.`order`');
    assert.equal(qualMatches[0].isQualified, true);

    const schemaQual = 'SELECT shop.orders.* FROM shop.orders';
    const sMatches = findAllStarExpansionsInStatement(schemaQual, 19, schema, 'mysql');
    assert.equal(sMatches.length, 1);
    assert.equal(sMatches[0].ownerLabel, 'shop.orders');
    assert.equal(sMatches[0].columnCount, 3);
  });

  it('expands multi-table joins and skips derived subqueries safely', () => {
    const joinSql = 'SELECT * FROM shop.orders o LEFT JOIN users u ON o.user_id = u.id';
    const res = expandStatementStars(joinSql, 8, schema, 'postgresql');
    assert.ok(res);
    assert.equal(res.expandedCount, 1);
    assert.equal(res.columnCount, 5);
    assert.equal(
      res.sql,
      'SELECT o.id, o.user_id, o."order", u.id, u."UserName" FROM shop.orders o LEFT JOIN users u ON o.user_id = u.id'
    );

    const missingSchema = 'SELECT * FROM shop.orders o INNER JOIN unknown_tbl x ON o.id = x.id';
    assert.equal(expandStatementStars(missingSchema, 8, schema, 'mysql'), null);

    const derivedSql = 'SELECT u.* FROM (SELECT id FROM shop.orders) sub, users u';
    const derivedRes = expandStatementStars(derivedSql, 9, schema, 'mysql');
    assert.ok(derivedRes);
    assert.equal(derivedRes.sql, 'SELECT u.id, u.UserName FROM (SELECT id FROM shop.orders) sub, users u');
  });

  it('handles quoted aliases, nested subqueries, and empty schemas', () => {
    const quotedAliasSql = 'SELECT "u".* FROM users "u"';
    const quotedAliasRes = expandStatementStars(quotedAliasSql, 10, { users: ['id', 'UserName'] }, 'postgresql');
    assert.ok(quotedAliasRes);
    assert.equal(quotedAliasRes.sql, 'SELECT "u".id, "u"."UserName" FROM users "u"');

    // Known limitation in sqlStarExpand.ts (line 329): parseFromClauseTables guards
    // the entire block with `!t.quoted`, so quoted table names are skipped.
    assert.equal(expandStatementStars('SELECT * FROM "users"', 8, { users: ['id', 'UserName'] }, 'postgresql'), null);

    const nestedSql = 'SELECT * FROM users WHERE id IN (SELECT * FROM shop.orders)';
    const nested = findAllStarExpansionsInStatement(nestedSql, 0, schema, 'mysql');
    assert.equal(nested.length, 2);
    const expanded = expandStatementStars(nestedSql, 0, schema, 'mysql');
    assert.ok(expanded);
    assert.equal(expanded.expandedCount, 2);
    assert.equal(expanded.columnCount, 5);

    assert.deepEqual(findAllStarExpansionsInStatement('SELECT * FROM users', 8), []);
    assert.deepEqual(findAllStarExpansionsInStatement('SELECT * FROM users', 8, {}), []);
    assert.equal(expandStatementStars('SELECT id FROM users', 8, schema), null);
  });

  it('supports cursor lookup and dot-prefix expansion', () => {
    const sql = 'SELECT o.* FROM shop.orders o';
    assert.ok(findStarExpansionAtCursor(sql, 9, schema, 'mysql'));
    assert.ok(findStarExpansionAtCursor(sql, 10, schema, 'mysql'));
    assert.equal(findStarExpansionAtCursor(sql, 2, schema, 'mysql'), null);

    const dotSql = 'SELECT o. FROM shop.orders o';
    assert.equal(findStarExpansionAtCursor(dotSql, 9, schema, 'mysql', false), null);
    const dotMatch = findStarExpansionAtCursor(dotSql, 9, schema, 'mysql', true);
    assert.ok(dotMatch);
    assert.equal(dotMatch.from, 9);
    assert.equal(dotMatch.to, 9);
    assert.equal(dotMatch.insertText, 'id, o.user_id, o.`order`');
  });
});

describe('mongoShellParser', () => {
  it('classifies MongoDB command objects', () => {
    assert.deepEqual(classifyMongoCommandObject({}), { commandName: '', isWrite: false, isDDL: false });
    assert.deepEqual(classifyMongoCommandObject({ find: 'orders' }), { commandName: 'find', isWrite: false, isDDL: false });
    assert.deepEqual(classifyMongoCommandObject({ dbStats: 1 }), { commandName: 'dbstats', isWrite: false, isDDL: false });
    assert.deepEqual(
      classifyMongoCommandObject({ aggregate: 'orders', pipeline: [{ $match: { ok: true } }] }),
      { commandName: 'aggregate', isWrite: false, isDDL: false }
    );
    assert.deepEqual(
      classifyMongoCommandObject({ aggregate: 'orders', pipeline: [{ $merge: 'out' }] }),
      { commandName: 'aggregate', isWrite: true, isDDL: false }
    );
    assert.deepEqual(
      classifyMongoCommandObject({ aggregate: 'orders', pipeline: [{ $out: 'out' }] }),
      { commandName: 'aggregate', isWrite: true, isDDL: false }
    );
    assert.deepEqual(classifyMongoCommandObject({ createIndexes: 'orders' }), { commandName: 'createindexes', isWrite: true, isDDL: true });
    assert.deepEqual(classifyMongoCommandObject({ insert: 'orders' }), { commandName: 'insert', isWrite: true, isDDL: false });
  });

  it('transpiles native JSON and JS-like shell literals', () => {
    assert.equal(transpileMongoInput('   ').ok, false);

    const jsonRes = transpileMongoInput(`{
      // line comment
      find: 'orders', /* block */
      filter: {
        _id: ObjectId("507f1f77bcf86cd799439011"),
        ts: ISODate("2025-01-01T00:00:00Z"),
        created: new Date("2025-01-02T00:00:00Z"),
        qty: NumberLong("9007199254740993"),
        rank: NumberInt(3),
        price: NumberDecimal("12.34"),
        uid: UUID("abc-123"),
        code: /foo\\/bar/i,
        plainRe: /baz/,
        note: "a\\nb\\tc\\r\\u0041",
        flag: true,
        off: false,
        empty: null,
        arr: [1, -2.5, 1e2,],
      },
    };`);
    assert.equal(jsonRes.ok, true);
    assert.equal(jsonRes.mode, 'json');
    assert.equal(jsonRes.isWrite, false);
    assert.deepEqual(jsonRes.commandObj, {
      find: 'orders',
      filter: {
        _id: { $oid: '507f1f77bcf86cd799439011' },
        ts: { $date: '2025-01-01T00:00:00Z' },
        created: { $date: '2025-01-02T00:00:00Z' },
        qty: { $numberLong: '9007199254740993' },
        rank: 3,
        price: { $numberDecimal: '12.34' },
        uid: 'abc-123',
        code: { $regex: 'foo/bar', $options: 'i' },
        plainRe: { $regex: 'baz' },
        note: 'a\nb\tc\rA',
        flag: true,
        off: false,
        empty: null,
        arr: [1, -2.5, 100]
      }
    });

    assert.equal(transpileMongoInput('{ find: "a" } trailing').ok, false);
    assert.equal(transpileMongoInput('{ x: UnknownFn() }').ok, false);
    assert.equal(transpileMongoInput('{ x: "unterminated }').ok, false);
    assert.equal(transpileMongoInput('{ x: bareword }').ok, false);
    assert.equal(transpileMongoInput('{ x: 1 y: 2 }').ok, false);
    assert.equal(transpileMongoInput('{ x: [1 2] }').ok, false);
  });

  it('transpiles shell shortcuts and db-level helpers', () => {
    assert.deepEqual(transpileMongoInput('show dbs').commandObj, { listDatabases: 1 });
    assert.deepEqual(transpileMongoInput('SHOW DATABASES').commandObj, { listDatabases: 1 });
    assert.deepEqual(transpileMongoInput('show collections').commandObj, { listCollections: 1 });
    assert.deepEqual(transpileMongoInput('show tables').commandObj, { listCollections: 1 });
    assert.deepEqual(transpileMongoInput('db.stats()').commandObj, { dbStats: 1 });
    assert.deepEqual(transpileMongoInput('db.getCollectionNames()').commandObj, { listCollections: 1 });
    assert.deepEqual(transpileMongoInput('db.getCollectionInfos()').commandObj, { listCollections: 1 });
    assert.deepEqual(transpileMongoInput('db.runCommand({ ping: 1 })').commandObj, { ping: 1 });
    assert.deepEqual(transpileMongoInput('db.adminCommand({ serverStatus: 1 })').commandObj, { serverStatus: 1 });
    assert.equal(transpileMongoInput('db.unsupportedHelper()').ok, false);
    assert.equal(transpileMongoInput('invalid syntax').ok, false);
  });

  it('transpiles collection methods and reports invalid usage', () => {
    const findRes = transpileMongoInput("db.orders.find({ status: 'paid' }, { total: 1 }).sort({ total: -1 }).skip(10).limit(25)");
    assert.equal(findRes.ok, true);
    assert.equal(findRes.isWrite, false);
    assert.deepEqual(findRes.commandObj, {
      find: 'orders',
      filter: { status: 'paid' },
      projection: { total: 1 },
      sort: { total: -1 },
      skip: 10,
      limit: 25
    });

    assert.equal(transpileMongoInput('db.orders.find()').commandObj?.limit, 100);
    assert.equal(transpileMongoInput('db.orders.find().badChain()').ok, false);
    assert.deepEqual(transpileMongoInput("db.getCollection('my-orders').findOne({ id: 1 }, { name: 1 })").commandObj, {
      find: 'my-orders',
      filter: { id: 1 },
      limit: 1,
      projection: { name: 1 }
    });
    assert.deepEqual(transpileMongoInput('db.orders.count({ ok: true })').commandObj, {
      count: 'orders',
      query: { ok: true }
    });
    assert.deepEqual(transpileMongoInput('db.orders.countDocuments()').commandObj, {
      count: 'orders',
      query: {}
    });
    assert.deepEqual(transpileMongoInput("db.orders.distinct('status', { active: true })").commandObj, {
      distinct: 'orders',
      key: 'status',
      query: { active: true }
    });
    assert.equal(transpileMongoInput('db.orders.distinct(123)').ok, false);

    assert.deepEqual(transpileMongoInput('db.orders.aggregate([{ $limit: 5 }])').commandObj, {
      aggregate: 'orders',
      pipeline: [{ $limit: 5 }],
      cursor: {}
    });
    assert.equal(transpileMongoInput('db.orders.aggregate([{ $out: "bak" }])').isWrite, true);

    assert.deepEqual(transpileMongoInput('db.orders.insertOne({ a: 1 })').commandObj, {
      insert: 'orders',
      documents: [{ a: 1 }]
    });
    assert.deepEqual(transpileMongoInput('db.orders.insertMany([{ a: 1 }, { a: 2 }])').commandObj, {
      insert: 'orders',
      documents: [{ a: 1 }, { a: 2 }]
    });
    assert.equal(transpileMongoInput('db.orders.insertMany({ a: 1 })').ok, false);

    assert.deepEqual(
      transpileMongoInput('db.orders.updateMany({ a: 1 }, { $set: { b: 2 } }, { upsert: true })').commandObj,
      { update: 'orders', updates: [{ q: { a: 1 }, u: { $set: { b: 2 } }, multi: true, upsert: true }] }
    );
    assert.deepEqual(
      transpileMongoInput('db.orders.updateOne({ a: 1 }, { $set: { b: 2 } })').commandObj,
      { update: 'orders', updates: [{ q: { a: 1 }, u: { $set: { b: 2 } }, multi: false, upsert: false }] }
    );
    assert.deepEqual(transpileMongoInput('db.orders.deleteOne({ a: 1 })').commandObj, {
      delete: 'orders',
      deletes: [{ q: { a: 1 }, limit: 1 }]
    });
    assert.deepEqual(transpileMongoInput('db.orders.deleteMany({ a: 1 })').commandObj, {
      delete: 'orders',
      deletes: [{ q: { a: 1 }, limit: 0 }]
    });

    assert.deepEqual(transpileMongoInput('db.orders.getIndexes()').commandObj, { listIndexes: 'orders' });
    assert.deepEqual(transpileMongoInput('db.orders.createIndex({ user_id: 1, created_at: -1 }, { unique: true })').commandObj, {
      createIndexes: 'orders',
      indexes: [{ key: { user_id: 1, created_at: -1 }, name: 'user_id_1_created_at_-1', unique: true }]
    });
    assert.deepEqual(transpileMongoInput("db.orders.createIndex({ code: 1 }, { name: 'idx_code' })").commandObj, {
      createIndexes: 'orders',
      indexes: [{ key: { code: 1 }, name: 'idx_code' }]
    });
    assert.deepEqual(transpileMongoInput("db.orders.dropIndex('idx_code')").commandObj, {
      dropIndexes: 'orders',
      index: 'idx_code'
    });
    assert.equal(transpileMongoInput('db.orders.dropIndex(123)').ok, false);
    const dropRes = transpileMongoInput('db.orders.drop()');
    assert.equal(dropRes.isDDL, true);
    assert.deepEqual(dropRes.commandObj, { drop: 'orders' });
    assert.deepEqual(transpileMongoInput('db.orders.stats()').commandObj, { collStats: 'orders' });
    assert.equal(transpileMongoInput('db.orders.unknownMethod()').ok, false);
    assert.equal(transpileMongoInput('db.orders.find({ a: 1 }').ok, false);
  });
});
