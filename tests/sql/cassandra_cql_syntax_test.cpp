// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace qs = quesail::sql;
namespace sc = quesail::sql::compiler;
namespace cst = quesail::sql::cst;

int gFailures = 0;

void fail(std::string_view name, const std::string &reason) {
  std::cerr << "FAIL [" << name << "]: " << reason << '\n';
  ++gFailures;
}

std::string diagText(const std::vector<sc::Diagnostic> &diags) {
  std::string out;
  for (const auto &d : diags) {
    out += " | ";
    out += std::to_string(static_cast<int>(d.code)) + ": " + d.message;
  }
  return out;
}

void expect(bool cond, std::string_view name, const std::string &reason) {
  if (!cond) fail(name, reason);
}

void expectError(std::string_view name, const std::string &sql, sc::DiagnosticCode expected,
                 sc::LanguageOptions opts = {}) {
  const auto res = sc::compile(sc::Dialect::Cassandra, sql, opts);
  if (res->ok()) {
    fail(name, "expected error, but compiled ok: " + sql);
    return;
  }
  bool matched = false;
  for (const auto &d : res->diagnostics) {
    if (d.code == expected) matched = true;
  }
  if (!matched) fail(name, "unexpected diagnostics:" + diagText(res->diagnostics));
}

void expectPipelineOk(std::string_view name, const std::string &sql, sc::LanguageOptions opts = {}) {
  // 1. splitStatements
  try {
    const auto spans = qs::splitStatements(sql, qs::Dialect::Cassandra);
    expect(!spans.empty(), std::string(name) + "-split-nonempty", "no statements split");
  } catch (const std::exception &ex) {
    fail(std::string(name) + "-split", ex.what());
  }

  // 2. compile
  const auto compiled = sc::compile(sc::Dialect::Cassandra, sql, opts);
  expect(compiled->ok(), std::string(name) + "-compile", diagText(compiled->diagnostics));

  // 3. checkSqlScript
  const auto script = sc::checkSqlScript(sc::Dialect::Cassandra, sql, opts);
  expect(script.ok(), std::string(name) + "-script", diagText(script.diagnostics));

  // 4. CST lossless parse with zero errors
  const auto tree = cst::parseSqlCst(sc::Dialect::Cassandra, sql, opts);
  expect(tree.green != nullptr, std::string(name) + "-cst-root", "missing CST root");
  if (tree.green) {
    expect(tree.green->toText() == sql, std::string(name) + "-cst-lossless", "CST round-trip text mismatch");
    expect(!tree.green->hasErrors, std::string(name) + "-cst-errors", "CST hasErrors=true");
  }

  // 5. formatSql
  sc::FormatOptions fmtOpts;
  fmtOpts.language = opts;
  const auto formatted = sc::formatSql(sc::Dialect::Cassandra, sql, {}, fmtOpts);
  expect(formatted.ok(), std::string(name) + "-format", diagText(formatted.diagnostics));
  if (formatted.ok() && !formatted.sql.empty()) {
    const auto recompiled = sc::compile(sc::Dialect::Cassandra, formatted.sql, opts);
    expect(recompiled->ok(), std::string(name) + "-format-recompile", diagText(recompiled->diagnostics));
  }
}

} // namespace

int main() {
  const std::string kFullUserScript = R"CQL(
CREATE KEYSPACE demo_ks WITH replication = {'class':'SimpleStrategy','replication_factor':1};
USE demo_ks;

-- ---------- 1. Native data types ----------
CREATE TABLE IF NOT EXISTS type_demo (
    id uuid PRIMARY KEY,
    c_ascii ascii,
    c_bigint bigint,
    c_blob blob,
    c_boolean boolean,
    c_counter counter,
    c_date date,
    c_decimal decimal,
    c_double double,
    c_duration duration,
    c_float float,
    c_inet inet,
    c_int int,
    c_smallint smallint,
    c_text text,
    c_time time,
    c_timestamp timestamp,
    c_timeuuid timeuuid,
    c_tinyint tinyint,
    c_uuid uuid,
    c_varchar varchar,
    c_varint varint
);

INSERT INTO type_demo (
    id, c_ascii, c_bigint, c_blob, c_boolean,
    c_date, c_decimal, c_double, c_duration,
    c_float, c_inet, c_int, c_smallint, c_text,
    c_time, c_timestamp, c_timeuuid, c_tinyint,
    c_uuid, c_varchar, c_varint
) VALUES (
    uuid(),
    'abc',
    9223372036854775807,
    0xdeadbeef,
    true,
    '2025-01-15',
    123.45,
    3.14159,
    1y2mo3d4h5m6s,
    1.5,
    '192.168.1.1',
    42,
    32767,
    'hello cassandra',
    '12:30:00',
    '2025-01-15 12:30:00+0000',
    now(),
    127,
    uuid(),
    'varchar 与 text 等价',
    99999999999999999999999999999999999999
);

-- ---------- 2. Collections & frozen ----------
CREATE TABLE IF NOT EXISTS collection_demo (
    id uuid PRIMARY KEY,
    tags set<text>,
    scores list<int>,
    props map<text, text>,
    frozen_tags frozen<set<text>>
);

INSERT INTO collection_demo (id, tags, scores, props, frozen_tags)
VALUES (uuid(), {'a','b'}, [10,20,30], {'k1':'v1'}, {'x','y'});

-- ---------- 3. Scalar / timeuuid functions ----------
SELECT CAST(c_int AS text) FROM type_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;
SELECT CAST(c_bigint AS varint) FROM type_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;
SELECT token(id) FROM type_demo;
SELECT uuid() FROM system.local;
INSERT INTO type_demo (id, c_timeuuid) VALUES (uuid(), now());
SELECT * FROM type_demo
WHERE c_timeuuid > maxTimeuuid('2025-01-01 00:00+0000')
  AND c_timeuuid < minTimeuuid('2025-02-01 00:00+0000');
SELECT currentTimestamp(), currentDate(), currentTime(), currentTimeUUID() FROM system.local;
SELECT to_timestamp(c_date) FROM type_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;
SELECT to_date(c_timestamp) FROM type_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;
SELECT to_unix_timestamp(c_timestamp) FROM type_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;
SELECT unixTimestampOf(c_timeuuid) FROM type_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;

-- ---------- 4. Collection functions ----------
SELECT collection_count(tags) FROM collection_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;
SELECT collection_min(scores), collection_max(scores) FROM collection_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;
SELECT collection_sum(scores), collection_avg(scores) FROM collection_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;
SELECT map_keys(props), map_values(props) FROM collection_demo WHERE id = 550e8400-e29b-41d4-a716-446655440000;

-- ---------- 5. Aggregates ----------
CREATE TABLE IF NOT EXISTS plays (
    game text,
    player_id int,
    players int,
    scores int,
    PRIMARY KEY (game, player_id)
);
INSERT INTO plays (game, player_id, players, scores) VALUES ('quake', 1, 10, 100);
INSERT INTO plays (game, player_id, players, scores) VALUES ('quake', 2, 20, 200);
INSERT INTO plays (game, player_id, players, scores) VALUES ('quake', 3, 30, 300);
SELECT COUNT(*) FROM plays WHERE game = 'quake';
SELECT COUNT(scores) FROM plays WHERE game = 'quake';
SELECT MIN(players), MAX(players) FROM plays WHERE game = 'quake';
SELECT SUM(players) FROM plays WHERE game = 'quake';
SELECT SUM(CAST(players AS VARINT)) FROM plays WHERE game = 'quake';
SELECT AVG(players) FROM plays WHERE game = 'quake';
SELECT AVG(CAST(players AS FLOAT)) FROM plays WHERE game = 'quake';

-- ---------- 6. UDF ----------
CREATE OR REPLACE FUNCTION demo_ks.add_one (val int)
CALLED ON NULL INPUT
RETURNS int
LANGUAGE java
AS 'return val + 1;';
SELECT add_one(players) FROM plays WHERE game = 'quake';

-- ---------- 7. UDA ----------
CREATE OR REPLACE FUNCTION demo_ks.avg_state (state tuple<int, bigint>, val int)
CALLED ON NULL INPUT
RETURNS tuple<int, bigint>
LANGUAGE java
AS '
if (val != null) {
    state.setInt(0, state.getInt(0) + 1);
    state.setLong(1, state.getLong(1) + val.intValue());
}
return state;
';
CREATE OR REPLACE FUNCTION demo_ks.avg_final (state tuple<int, bigint>)
CALLED ON NULL INPUT
RETURNS double
LANGUAGE java
AS '
if (state.getInt(0) == 0) return null;
return Double.valueOf((double) state.getLong(1) / state.getInt(0));
';
CREATE OR REPLACE AGGREGATE demo_ks.my_avg (int)
SFUNC avg_state
STYPE tuple<int, bigint>
FINALFUNC avg_final
INITCOND (0, 0);
SELECT my_avg(players) FROM plays WHERE game = 'quake';

-- ---------- 8. Composite PK, clustering, static ----------
CREATE TABLE IF NOT EXISTS events (
    tenant_id text,
    event_date date,
    event_time timeuuid,
    event_type text,
    payload text,
    PRIMARY KEY ((tenant_id, event_date), event_time)
) WITH CLUSTERING ORDER BY (event_time DESC);

CREATE TABLE IF NOT EXISTS user_profiles (
    user_id uuid,
    profile_version int,
    nickname text,
    bio text,
    created_at timestamp STATIC,
    PRIMARY KEY (user_id, profile_version)
);

-- ---------- 9. Collection inserts & updates ----------
CREATE TABLE IF NOT EXISTS articles (
    article_id uuid PRIMARY KEY,
    tags set<text>,
    categories list<text>,
    metrics map<text, int>
);
INSERT INTO articles (article_id, tags, categories, metrics)
VALUES (uuid(), {'cassandra', 'nosql'}, ['db', 'distributed'], {'views': 0, 'likes': 0});
UPDATE articles SET tags = tags + {'cql'} WHERE article_id = 550e8400-e29b-41d4-a716-446655440000;
UPDATE articles SET tags = tags - {'nosql'} WHERE article_id = 550e8400-e29b-41d4-a716-446655440000;
UPDATE articles SET categories = categories + ['storage'] WHERE article_id = 550e8400-e29b-41d4-a716-446655440000;
UPDATE articles SET categories = ['intro'] + categories WHERE article_id = 550e8400-e29b-41d4-a716-446655440000;
UPDATE articles SET metrics['views'] = 100 WHERE article_id = 550e8400-e29b-41d4-a716-446655440000;
UPDATE articles SET metrics = metrics + {'shares': 5} WHERE article_id = 550e8400-e29b-41d4-a716-446655440000;
UPDATE articles SET categories[1] = 'database' WHERE article_id = 550e8400-e29b-41d4-a716-446655440000;

-- ---------- 10. LWT / CAS ----------
CREATE TABLE IF NOT EXISTS accounts (
    account_id text PRIMARY KEY,
    email text,
    balance int
);
INSERT INTO accounts (account_id, email, balance)
VALUES ('alice', 'alice@example.com', 0)
IF NOT EXISTS;
UPDATE accounts SET balance = balance - 10
WHERE account_id = 'alice'
IF balance >= 10;

-- ---------- 11. TTL / WRITETIME ----------
CREATE TABLE IF NOT EXISTS sessions (
    session_id uuid PRIMARY KEY,
    user_id text,
    data text
);
INSERT INTO sessions (session_id, user_id, data)
VALUES (uuid(), 'alice', 'token-abc')
USING TTL 3600;
SELECT TTL(data), WRITETIME(data) FROM sessions WHERE session_id = 550e8400-e29b-41d4-a716-446655440000;

-- ---------- 12. Range & tuple comparison ----------
CREATE TABLE IF NOT EXISTS posts (
    userid text,
    blog_title text,
    posted_at timestamp,
    entry_title text,
    PRIMARY KEY (userid, blog_title, posted_at)
);
SELECT entry_title FROM posts
WHERE userid = 'john'
  AND blog_title = 'tech'
  AND posted_at >= '2025-01-01' AND posted_at < '2025-02-01';
SELECT * FROM posts
WHERE userid = 'john'
  AND (blog_title, posted_at) > ('tech', '2025-01-01');

-- ---------- 13. Secondary index & CONTAINS KEY ----------
CREATE TABLE IF NOT EXISTS products (
    product_id uuid PRIMARY KEY,
    name text,
    category text,
    attributes map<text, text>
);
CREATE INDEX IF NOT EXISTS products_category_idx ON products (category);
CREATE INDEX IF NOT EXISTS products_attr_keys_idx ON products (KEYS(attributes));
SELECT * FROM products WHERE category = 'electronics';
SELECT * FROM products WHERE attributes CONTAINS KEY 'color';

-- ---------- 14. Materialized view ----------
CREATE TABLE IF NOT EXISTS users_by_id (
    user_id uuid PRIMARY KEY,
    username text,
    email text
);
CREATE MATERIALIZED VIEW IF NOT EXISTS users_by_username AS
SELECT * FROM users_by_id
WHERE username IS NOT NULL AND user_id IS NOT NULL
PRIMARY KEY (username, user_id);
SELECT * FROM users_by_username WHERE username = 'alice';

-- ---------- 15. BATCH ----------
BEGIN BATCH
    INSERT INTO accounts (account_id, email, balance) VALUES ('bob', 'bob@example.com', 100);
    UPDATE accounts SET balance = 50 WHERE account_id = 'bob';
    DELETE email FROM accounts WHERE account_id = 'bob';
APPLY BATCH;

-- ---------- 16. UDT & frozen collections ----------
CREATE TYPE IF NOT EXISTS contact_info (
    phone text,
    address text
);
CREATE TABLE IF NOT EXISTS contacts (
    contact_id uuid PRIMARY KEY,
    info frozen<contact_info>,
    history frozen<list<text>>
);
INSERT INTO contacts (contact_id, info, history)
VALUES (uuid(),
        {phone: '13800000000', address: 'Beijing'},
        ['created', 'verified']);
UPDATE contacts SET info = {phone: '13900000000', address: 'Shanghai'}
WHERE contact_id = 550e8400-e29b-41d4-a716-446655440000;

-- ---------- 17. Conditional delete & DISTINCT ----------
DELETE FROM accounts WHERE account_id = 'bob' IF balance = 50;
SELECT COUNT(*) FROM accounts;
SELECT DISTINCT category FROM products;
)CQL";

  expectPipelineOk("cassandra-full-user-script", kFullUserScript);

  // ScyllaDB profile check on shared CQL constructs
  sc::LanguageOptions scylla;
  scylla.extension = sc::SqlExtension::ScyllaDb;
  const std::string kScyllaSubset = R"CQL(
CREATE KEYSPACE sc_ks WITH replication = {'class':'SimpleStrategy','replication_factor':1};
USE sc_ks;
CREATE TYPE IF NOT EXISTS contact_info (phone text, address text);
CREATE TABLE IF NOT EXISTS items (id uuid PRIMARY KEY, dur duration, tags set<text>, props map<text, text>, info frozen<contact_info>, bal int);
INSERT INTO items (id, dur, tags, props, info, bal) VALUES (uuid(), 10ms, {'a','b'}, {'k':'v'}, {phone: '123', address: 'BJ'}, 100) IF NOT EXISTS;
UPDATE items SET bal = 50, props['k'] = 'v2' WHERE id = 550e8400-e29b-41d4-a716-446655440000 IF bal >= 100;
SELECT * FROM items WHERE props CONTAINS KEY 'k';
CREATE TABLE IF NOT EXISTS base_t (id uuid PRIMARY KEY, name text);
CREATE MATERIALIZED VIEW IF NOT EXISTS mv_t AS SELECT * FROM base_t WHERE name IS NOT NULL AND id IS NOT NULL PRIMARY KEY (name, id);
BEGIN UNLOGGED BATCH
  INSERT INTO items (id, bal) VALUES (uuid(), 1);
  DELETE props FROM items WHERE id = 550e8400-e29b-41d4-a716-446655440000;
APPLY BATCH;
)CQL";
  expectPipelineOk("scylladb-shared-cql", kScyllaSubset, scylla);

  // Extra duration unit forms
  expectPipelineOk("cql-duration-units",
                   "CREATE TABLE d (id int PRIMARY KEY, v duration);\n"
                   "INSERT INTO d (id, v) VALUES (1, 2w);\n"
                   "INSERT INTO d (id, v) VALUES (2, 10ms);\n"
                   "INSERT INTO d (id, v) VALUES (3, 500us);\n"
                   "INSERT INTO d (id, v) VALUES (4, 100ns);\n"
                   "INSERT INTO d (id, v) VALUES (5, -1y2mo);\n");

  // Negative tests
  expectError("neg-bad-duration-suffix",
              "CREATE TABLE d (id int PRIMARY KEY, v duration);\nINSERT INTO d (id, v) VALUES (1, 123abc);",
              sc::DiagnosticCode::LexicalError);
  expectError("neg-duration-out-of-order",
              "CREATE TABLE d (id int PRIMARY KEY, v duration);\nINSERT INTO d (id, v) VALUES (1, 1s2y);",
              sc::DiagnosticCode::LexicalError);
  expectError("neg-update-if-unknown-col",
              "CREATE TABLE a (id text PRIMARY KEY, bal int);\nUPDATE a SET bal = 1 WHERE id = 'x' IF bogus >= 10;",
              sc::DiagnosticCode::UnknownColumn);
  expectError("neg-delete-unknown-col",
              "CREATE TABLE a (id text PRIMARY KEY, bal int);\nDELETE bogus FROM a WHERE id = 'x';",
              sc::DiagnosticCode::UnknownColumn);
  expectError("neg-update-if-with-timestamp",
              "CREATE TABLE a (id text PRIMARY KEY, bal int);\nUPDATE a USING TIMESTAMP 1 SET bal = 1 WHERE id = 'x' IF bal >= 10;",
              sc::DiagnosticCode::InvalidQueryShape);
  expectError("neg-batch-rejects-select",
              "CREATE TABLE a (id text PRIMARY KEY, bal int);\nBEGIN BATCH SELECT * FROM a; APPLY BATCH;",
              sc::DiagnosticCode::ExpectedToken);

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "All Cassandra CQL tests passed\n";
  return 0;
}
