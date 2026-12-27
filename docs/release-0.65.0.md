# Quesail 0.65.0

> **Stable Release / 正式版** · Released `2026-12-28` · Based on `v0.64.0`

## 重点更新 / Highlights

- **clone**: polish copy dialog layout, persistent mode selection, and table rename mapping (`a0f3c2de`)
- **desktop**: add dedicated SSH and SSL transport connection tests (`47a9d91c`)
- **clone**: add same-engine fast database/schema clone with full relational coverage (`3109ac4d`)
- **sql**: add Salsa table-granular query graph, RelEGraph/U-Semiring verifier, and SIMD/subtree CST (`6efb7753`)
- **desktop**: wire CST lint quick-fixes and lossless conversion toggle (`ad641153`)

## 新功能 / Features

- **clone**: polish copy dialog layout, persistent mode selection, and table rename mapping (`a0f3c2de`)
- **desktop**: add dedicated SSH and SSL transport connection tests (`47a9d91c`)
- **clone**: add same-engine fast database/schema clone with full relational coverage (`3109ac4d`)
- **sql**: add Salsa table-granular query graph, RelEGraph/U-Semiring verifier, and SIMD/subtree CST (`6efb7753`)
- **desktop**: wire CST lint quick-fixes and lossless conversion toggle (`ad641153`)
- **sql**: expand CST lint rules with quick-fixes and add smart GROUP BY / JOIN ON completion (`47330e9e`)
- **desktop,lsp**: wire cached CST completion, range formatting, and lossless conversion guard (`92b17602`)
- **connections**: deepen K8s/LDAP/Comm, MQ, Config, NoSQL, SSH/SFTP, and SQL OLAP/Lakehouse workbenches (`30c5f925`)
- **object-storage**: add MinIO/RustFS/Ceph/OBS/R2/WebDAV providers and full storage workbench (`108af2b5`)
- **optimizer**: add stats-driven DP join ordering, expanded CST-to-Rel provenance, and explain anti-pattern rewrite pipeline (`0d872bf6`)
- **sql**: add CST-first completion context, smart FK/type scoring, and cached CST fast path (`ec6b0005`)
- **sql/cst**: raise CST coverage to 99.76%, add MissingToken, expose node reuse stats (`fd7db7c0`)
- **sql**: remove ParseArena from dumpAST and delete legacy syntax dumpers (Wave P9 complete) (`69e51229`)
- **sql**: decouple DDL/row-lock/CTE-ordering/dump_ddl from ParseArena onto Pure-CST (Waves P7-P9) (`9a8e0a83`)
- **sql**: migrate outline off ParseArena, populate Compilation::cstRoot, and expand Pure-CST lowering (Waves P6 & P9) (`63d60fd2`)
- **sql**: emit fine-grained Pure-CST nodes across parser, clauses, DML/DDL, and 107 frontends (Waves P2-P5) (`aecfab5d`)
- **desktop,sql**: add conversion equivalence verifier and optimization virtual index advisor (`f4b1ad91`)
- **tablespaces,desktop**: redesign TablespacePane with create wizard, split actions/widgets, and tests (`dd432bb2`)

## 问题修复 / Bug Fixes

- **tests**: read exact MySQL SSLRequest on raw fd in loopback TLS test server (`dfda5b73`)
- **sql,desktop**: fix unspecified arg evaluation use-after-move, ObjectStorage teardown crash, and schema copy menu test (`98843688`)
- **tests,ci**: include QJsonDocument in password_persistence_test and persist Linux ccache on failure (`a215b739`)
- **ci,desktop**: fix Win7 Qt5 build, core/UI tests, ObjectStorage Qt6.4 guards, and Linux crash diagnostics (`a1375575`)
- **desktop**: move env badge left, add read-only guard UX, and persist remembered secrets atomically (`d6b40734`)
- **tablespaces**: make action dialog scrollable and restore height after inline errors (`12f712df`)
- **cassandra,editor**: use system.local CQL probe, clamp multi-line diagnostics, and align gutter dots (`2d1a399e`)
- **tablespaces**: show MySQL auto-extend default hint and unify detail display (`95dd418d`)
- **sql/formatter**: preserve Oracle DB link password, MySQL KEY hint, and CTE SEARCH/CYCLE identifier roles via CST (`023d1f7f`)
- **tablespaces**: polish action dialog, toolbar menus, MySQL path/size, status column, and tree refresh (`1f075d4b`)
- **migration**: support same-dialect nullable unique keys and MySQL prefix indexes in IR (`0623e274`)
- **desktop**: enable connection test in read-only view and theme-color test results (`26efbcaf`)
- **desktop**: left-align action icons across rows in TaskHoverPopup (`d841e805`)
- **desktop**: use QButtonGroup::idClicked for Qt 5.15 compatibility (`05c9ee8b`)

## 其他改进 / Improvements

- **sql**: add fmt off/on, SQLite COALESCE/IFNULL interpreter, and split 4 legacy SQL files (`40db4cbf`)
- **sql**: split conversion.cpp, add CST-aware lossless patch mode and equivalence verifier integration (`cc8b9839`)
- **sql**: decouple parser.hpp/parser.cpp and harden clause-level CST recovery (`18fb6b0f`)
- **sql**: delete side-channels, shrink ModelStatement 58%, add IncrementalScriptSession (`d83cec4e`)
- **sql**: decouple formatter from side-channels, add CST range formatting, and enforce 3-invariant corpus gate (`9b7c9cac`)
- **sql**: split lexer_scanners.cpp and add stateful IncrementalLexerSession (`9e289cf7`)
- **sql**: harden transactional ParserCheckpoint, partial CST recovery, and corpus CST coverage gate (`ea20fa7e`)
- **sql**: delete ParseArena, Statement, and parse_arena.hpp; complete Wave P10 Pure-CST rewrite (`4b372632`)
- **sql**: unify Statement command and dialect-statement structs to Model types (Wave P10 Stage 3C-3B) (`7ad37b63`)
- **sql**: delete DdlSyntax and build ModelDdl directly in Parser (Wave P10 Stage 3C-3A) (`a9bd2fc4`)
- **sql**: delete struct TableSource and build ModelTable directly in Parser (Wave P10 Stage 3C-2) (`b992a690`)
- **sql**: delete NamedWindowDefinition, CommonTableExpression, and Projection (Wave P10 Stage 3C-1) (`eb2ab821`)
- **sql**: delete struct Expr and build ModelExpression directly in Parser (Wave P10 Stage 3B) (`2e3cd87d`)
- **sql**: unify BasicTypeSpec to canonical strings and delete lowerTypeSpec (Wave P10 Stage 3A-1) (`636a1154`)
- **sql**: remove IdentifierId and ParseArena identifier interning (Wave P10 Stage 2) (`aa62eae4`)
- **tablespaces**: simplify TablespacePane into list-first layout with unified action dialog (`cd119f59`)

## 完整变更记录 / Full Changelog

- https://github.com/duhbbx/Quesail/compare/v0.64.0...v0.65.0
