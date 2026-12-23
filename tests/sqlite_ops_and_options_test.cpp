// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/object_management.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sqlite_ops.hpp"
#include "sqlite_connection_options.hpp"
#include "sqlite_runtime.hpp"
#include "sqlcipher_driver.hpp"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <iostream>
#include <sqlite3.h>
#include <stdexcept>

namespace {

using namespace quesail;

#define SQ_REQUIRE(cond)                                                                         \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::cerr << "FAIL at line " << __LINE__ << ": " #cond << "\n";                      \
            std::exit(1);                                                                        \
        }                                                                                        \
    } while (0)

void execRaw(sqlite3 *db, const char *sql) {
    char *err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        std::cerr << "Raw SQLite error: " << (err ? err : sqlite3_errmsg(db)) << " SQL=" << sql << "\n";
        if (err) sqlite3_free(err);
        std::exit(1);
    }
}

void createFixtureDb(const QString &path) {
    sqlite3 *db = nullptr;
    SQ_REQUIRE(sqlite3_open_v2(path.toUtf8().constData(), &db,
                               SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
    execRaw(db, "CREATE TABLE t_item (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, data BLOB);");
    execRaw(db, "INSERT INTO t_item(name, data) VALUES ('alpha', X'000102FF'), ('o''brien', X'ABCD');");
    execRaw(db, "CREATE TABLE t_kv (k TEXT PRIMARY KEY, v INT NOT NULL) WITHOUT ROWID;");
    execRaw(db, "INSERT INTO t_kv(k, v) VALUES ('x', 10), ('y', 20);");
    execRaw(db, "CREATE INDEX idx_item_name ON t_item(name);");
    execRaw(db, "CREATE VIEW v_item AS SELECT id, name FROM t_item;");
    execRaw(db, "CREATE TABLE t_audit (note TEXT);");
    execRaw(db, "CREATE TRIGGER trg_item_ins AFTER INSERT ON t_item BEGIN INSERT INTO t_audit(note) VALUES (NEW.name); END;");

    // Add NUL-byte text check row.
    sqlite3_stmt *st = nullptr;
    SQ_REQUIRE(sqlite3_prepare_v2(db, "INSERT INTO t_item(name, data) VALUES (?, X'01')", -1, &st, nullptr) == SQLITE_OK);
    const char nulText[] = {'a', '\0', 'b'};
    SQ_REQUIRE(sqlite3_bind_text(st, 1, nulText, sizeof(nulText), SQLITE_TRANSIENT) == SQLITE_OK);
    SQ_REQUIRE(sqlite3_step(st) == SQLITE_DONE);
    sqlite3_finalize(st);

    // Optional FTS5 check (if linked libsqlite3 supports FTS5).
    char *ftsErr = nullptr;
    if (sqlite3_exec(db, "CREATE VIRTUAL TABLE fts_docs USING fts5(title, body);", nullptr, nullptr, &ftsErr) == SQLITE_OK) {
        execRaw(db, "INSERT INTO fts_docs(title, body) VALUES ('hello', 'world sqlite fts5');");
    } else if (ftsErr) {
        sqlite3_free(ftsErr);
    }

    sqlite3_close(db);
}

void createExtraDb(const QString &path) {
    sqlite3 *db = nullptr;
    SQ_REQUIRE(sqlite3_open_v2(path.toUtf8().constData(), &db,
                               SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
    execRaw(db, "CREATE TABLE extra_tbl (id INTEGER PRIMARY KEY, label TEXT);");
    execRaw(db, "INSERT INTO extra_tbl VALUES (1, 'from_extra');");
    sqlite3_close(db);
}

void testOptionsJsonAndConcurrency() {
    ConnectionProfile p;
    p.driver = DatabaseKind::SQLite;
    p.database = QStringLiteral("/tmp/example.db");
    p.password = QStringLiteral("SHOULD_NOT_APPEAR");
    p.sqlite.busyTimeoutMs = 9000;
    p.sqlite.foreignKeys = false;
    p.sqlite.immutable = true;
    p.sqlite.inMemory = false;
    p.sqlite.journalMode = QStringLiteral("WAL");
    p.sqlite.extensionPaths = QStringList{QStringLiteral("/opt/ext/vec.dylib")};
    p.sqlite.attachedDatabases.push_back(qMakePair(QStringLiteral("ext1"), QStringLiteral("/tmp/ext1.db")));
    p.sqlite.sqlCipherEnabled = true;
    p.sqlite.sqlCipherCompatibility = 3;
    p.sqlite.sqlCipherKdfIter = 64000;
    p.sqlite.sqlCipherPageSize = 4096;
    p.sqlite.sqlCipherLibraryPath = QStringLiteral("/opt/libsqlcipher.dylib");

    const QJsonObject json = connectionOptionsJson(p);
    const QByteArray raw = QJsonDocument(json).toJson(QJsonDocument::Compact);
    SQ_REQUIRE(!raw.contains("SHOULD_NOT_APPEAR"));

    ConnectionProfile loaded;
    loaded.driver = DatabaseKind::SQLite;
    readConnectionOptions(loaded, json);
    SQ_REQUIRE(loaded.sqlite == p.sqlite);
    SQ_REQUIRE(loaded.password.isEmpty());

    SQ_REQUIRE(validateSqliteConnectionOptions(p).isEmpty());
    SQ_REQUIRE(sqliteAllowsWalReadConcurrency(p));
    SQ_REQUIRE(effectiveConnectionMaxSessions(p) == 4);
    SQ_REQUIRE(allowsConcurrentReadOnlyQueries(p, 1));

    p.sqlite.journalMode = QStringLiteral("DELETE");
    p.sqlite.immutable = false;
    p.readOnly = false;
    SQ_REQUIRE(!sqliteAllowsWalReadConcurrency(p));
    SQ_REQUIRE(effectiveConnectionMaxSessions(p) == 1);
}

void testInMemoryImmutableAttachAndOps(const QString &dirPath) {
    const Cancellation cancel = cancellation();

    // :memory:
    ConnectionProfile mem;
    mem.driver = DatabaseKind::SQLite;
    mem.sqlite.inMemory = true;
    mem.database = QStringLiteral(":memory:");
    {
        auto db = connectDatabase(mem);
        SQ_REQUIRE(db->execute(QStringLiteral("CREATE TABLE m(id INT)"), {10, 4096, 1024}, cancel).error.isEmpty());
        SQ_REQUIRE(db->execute(QStringLiteral("INSERT INTO m VALUES (42)"), {10, 4096, 1024}, cancel).error.isEmpty());
        const auto r = db->execute(QStringLiteral("SELECT id FROM m"), {10, 4096, 1024}, cancel);
        SQ_REQUIRE(r.error.isEmpty() && r.rows.size() == 1 && r.rows.front().value(0).toInt() == 42);
    }

    const QString srcDb = QDir(dirPath).filePath(QStringLiteral("src.db"));
    const QString extraDb = QDir(dirPath).filePath(QStringLiteral("extra.db"));
    const QString restoreDb = QDir(dirPath).filePath(QStringLiteral("restored.db"));
    const QString vacDb = QDir(dirPath).filePath(QStringLiteral("vacuumed.db"));
    createFixtureDb(srcDb);
    createExtraDb(extraDb);

    ConnectionProfile p;
    p.driver = DatabaseKind::SQLite;
    p.database = srcDb;
    p.sqlite.busyTimeoutMs = 7000;
    p.sqlite.foreignKeys = true;
    p.sqlite.journalMode = QStringLiteral("WAL");
    p.sqlite.attachedDatabases.push_back(qMakePair(QStringLiteral("extra"), extraDb));

    // ATTACH auto-mount + listSqliteAttachedDatabases
    const auto attached = listSqliteAttachedDatabases(p, cancel);
    bool foundExtra = false;
    for (int i = 0; i < int(attached.size()); ++i) {
        if (attached.at(i).alias == QLatin1String("extra"))
            foundExtra = true;
    }
    SQ_REQUIRE(foundExtra);

    // Pure-libsqlite3 SQL dump + re-import round-trip (zero sqlite3 CLI).
    QByteArray dumpBytes;
    QBuffer buf(&dumpBytes);
    SQ_REQUIRE(buf.open(QIODevice::WriteOnly));
    const QString dumpErr = exportSqliteDatabaseSql(p, QStringLiteral("main"), true, buf, cancel);
    buf.close();
    if (!dumpErr.isEmpty())
        std::cerr << "Dump error: " << dumpErr.toStdString() << "\n";
    SQ_REQUIRE(dumpErr.isEmpty());
    SQ_REQUIRE(dumpBytes.contains("CREATE TABLE"));
    SQ_REQUIRE(dumpBytes.contains("INSERT INTO"));
    SQ_REQUIRE(dumpBytes.contains("CREATE INDEX"));
    SQ_REQUIRE(dumpBytes.contains("CREATE VIEW"));
    SQ_REQUIRE(dumpBytes.contains("CREATE TRIGGER"));
    SQ_REQUIRE(dumpBytes.contains("sqlite_sequence"));

    // Verify FTS5 shadow tables are excluded if FTS5 table exists.
    if (dumpBytes.contains("fts_docs")) {
        SQ_REQUIRE(!dumpBytes.contains("fts_docs_data"));
        SQ_REQUIRE(!dumpBytes.contains("fts_docs_idx"));
        SQ_REQUIRE(!dumpBytes.contains("fts_docs_config"));
        const QString ftsOk = runSqliteFts5Command(p, QStringLiteral("main"), QStringLiteral("fts_docs"),
                                                   QStringLiteral("integrity-check"), cancel);
        SQ_REQUIRE(ftsOk.contains(QStringLiteral("integrity-check")));
        (void)runSqliteFts5Command(p, QStringLiteral("main"), QStringLiteral("fts_docs"),
                                   QStringLiteral("optimize"), cancel);
        (void)runSqliteFts5Command(p, QStringLiteral("main"), QStringLiteral("fts_docs"),
                                   QStringLiteral("rebuild"), cancel);
    }

    // Re-import dumped SQL into fresh database.
    sqlite3 *dst = nullptr;
    SQ_REQUIRE(sqlite3_open_v2(restoreDb.toUtf8().constData(), &dst,
                               SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
    execRaw(dst, dumpBytes.constData());
    sqlite3_close(dst);

    ConnectionProfile rp;
    rp.driver = DatabaseKind::SQLite;
    rp.database = restoreDb;
    {
        auto rdb = connectDatabase(rp);
        const auto c = rdb->execute(QStringLiteral("SELECT COUNT(*) FROM t_item"), {1, 4096, 1024}, cancel);
        SQ_REQUIRE(c.error.isEmpty() && c.rows.front().value(0).toInt() == 3);
        const auto kv = rdb->execute(QStringLiteral("SELECT COUNT(*) FROM t_kv"), {1, 4096, 1024}, cancel);
        SQ_REQUIRE(kv.error.isEmpty() && kv.rows.front().value(0).toInt() == 2);
        const auto vw = rdb->execute(QStringLiteral("SELECT COUNT(*) FROM v_item"), {1, 4096, 1024}, cancel);
        SQ_REQUIRE(vw.error.isEmpty() && vw.rows.front().value(0).toInt() == 3);
    }

    // immutable=1 URI read-only open
    ConnectionProfile imm;
    imm.driver = DatabaseKind::SQLite;
    imm.database = srcDb;
    imm.sqlite.immutable = true;
    {
        auto idb = connectDatabase(imm);
        const auto c = idb->execute(QStringLiteral("SELECT COUNT(*) FROM t_item"), {1, 4096, 1024}, cancel);
        SQ_REQUIRE(c.error.isEmpty() && c.rows.front().value(0).toInt() == 3);
    }

    // PRAGMA read/apply
    SqlitePragmaConfig cfg = readSqlitePragmaConfig(p, cancel);
    SQ_REQUIRE(!cfg.sqliteVersion.isEmpty());
    SQ_REQUIRE(cfg.journalMode == QLatin1String("WAL"));
    cfg.userVersion = 42;
    cfg.applicationId = 12345;
    cfg.cacheSize = -4000;
    const QString applied = applySqlitePragmaConfig(p, cfg, cancel);
    SQ_REQUIRE(applied.contains(QStringLiteral("user_version = 42")));
    SqlitePragmaConfig cfg2 = readSqlitePragmaConfig(p, cancel);
    SQ_REQUIRE(cfg2.userVersion == 42 && cfg2.applicationId == 12345);

    // Maintenance ops & VACUUM INTO
    SQ_REQUIRE(!runSqliteMaintenanceOp(p, SqliteMaintenanceOp::IntegrityCheck, cancel).isEmpty());
    SQ_REQUIRE(!runSqliteMaintenanceOp(p, SqliteMaintenanceOp::QuickCheck, cancel).isEmpty());
    SQ_REQUIRE(!runSqliteMaintenanceOp(p, SqliteMaintenanceOp::ForeignKeyCheck, cancel).isEmpty());
    SQ_REQUIRE(!runSqliteMaintenanceOp(p, SqliteMaintenanceOp::Analyze, cancel).isEmpty());
    SQ_REQUIRE(!runSqliteMaintenanceOp(p, SqliteMaintenanceOp::Reindex, cancel).isEmpty());
    SQ_REQUIRE(!runSqliteMaintenanceOp(p, SqliteMaintenanceOp::Optimize, cancel).isEmpty());
    SQ_REQUIRE(!runSqliteMaintenanceOp(p, SqliteMaintenanceOp::WalCheckpointTruncate, cancel).isEmpty());
    SQ_REQUIRE(!runSqliteMaintenanceOp(p, SqliteMaintenanceOp::Vacuum, cancel).isEmpty());
    const QString vacMsg = sqliteVacuumInto(p, vacDb, cancel);
    SQ_REQUIRE(QFileInfo::exists(vacDb) && !vacMsg.isEmpty());

    // Compile options & storage stats (dbstat or fallback)
    const QStringList opts = readSqliteCompileOptions(p, cancel);
    SQ_REQUIRE(!opts.isEmpty());
    const SqliteStorageReport stats = readSqliteStorageStats(p, cancel);
    SQ_REQUIRE(stats.totalBytes > 0 && !stats.entries.isEmpty());

    // Phase 3: ATTACH catalog discovery, virtual table tagging & shadow-table hiding.
    {
        auto db = connectDatabase(p);
        CatalogNode connNode;
        connNode.kind = QStringLiteral("connection");
        const CatalogResult dbRes = loadCatalog(*db, p, connNode, cancel);
        bool sawMain = false, sawExtra = false;
        for (int i = 0; i < int(dbRes.nodes.size()); ++i) {
            if (dbRes.nodes.at(i).name == QLatin1String("main")) sawMain = true;
            if (dbRes.nodes.at(i).name == QLatin1String("extra")) sawExtra = true;
        }
        SQ_REQUIRE(sawMain && sawExtra);

        CatalogNode extraTables;
        extraTables.kind = QStringLiteral("tables");
        extraTables.schema = QStringLiteral("extra");
        const CatalogResult extraRes = loadCatalog(*db, p, extraTables, cancel);
        bool foundExtraTbl = false;
        for (int i = 0; i < int(extraRes.nodes.size()); ++i) {
            if (extraRes.nodes.at(i).name == QLatin1String("extra_tbl")) foundExtraTbl = true;
        }
        SQ_REQUIRE(foundExtraTbl);

        CatalogNode mainTables;
        mainTables.kind = QStringLiteral("tables");
        mainTables.schema = QStringLiteral("main");
        const CatalogResult mainRes = loadCatalog(*db, p, mainTables, cancel);
        bool sawFts = false, sawShadow = false;
        for (int i = 0; i < int(mainRes.nodes.size()); ++i) {
            const auto &node = mainRes.nodes.at(i);
            if (node.name == QLatin1String("fts_docs")) {
                sawFts = node.tableProperties.value(QStringLiteral("sqliteVirtualTable")).toBool() &&
                         node.tableProperties.value(QStringLiteral("sqliteVirtualModule")).toString() == QLatin1String("FTS5");
            }
            if (node.name == QLatin1String("fts_docs_data") ||
                node.name == QLatin1String("fts_docs_idx") ||
                node.name == QLatin1String("fts_docs_docsize") ||
                node.name == QLatin1String("fts_docs_config")) {
                sawShadow = true;
            }
        }
        if (dumpBytes.contains("fts_docs")) {
            SQ_REQUIRE(sawFts);
            SQ_REQUIRE(!sawShadow);
        }
    }

    // Phase 3: sqlite_sequence read & reset.
    const auto seqsBefore = readSqliteSequences(p, QStringLiteral("main"), cancel);
    SQ_REQUIRE(!seqsBefore.isEmpty());
    SQ_REQUIRE(seqsBefore.front().tableName == QLatin1String("t_item"));
    SQ_REQUIRE(seqsBefore.front().seq >= 3);
    const QString resetMsg = resetSqliteSequence(p, QStringLiteral("main"), QStringLiteral("t_item"), 100, cancel);
    SQ_REQUIRE(resetMsg.contains(QStringLiteral("100")));
    const auto seqsAfter = readSqliteSequences(p, QStringLiteral("main"), cancel);
    SQ_REQUIRE(!seqsAfter.isEmpty() && seqsAfter.front().seq == 100);

    // Phase 3: EXPLAIN VDBE bytecode & buildExplainSql toggle.
    const QString bytecode = explainSqliteBytecode(
        p, QStringLiteral("SELECT * FROM t_item WHERE name = 'alpha'"), cancel);
    SQ_REQUIRE(bytecode.contains(QStringLiteral("opcode"), Qt::CaseInsensitive));
    SQ_REQUIRE(bytecode.contains(QStringLiteral("Init"), Qt::CaseInsensitive));
    SQ_REQUIRE(buildDialectExplainSql(DatabaseKind::SQLite, QStringLiteral("SELECT 1"), false) ==
               QStringLiteral("EXPLAIN QUERY PLAN SELECT 1"));
    SQ_REQUIRE(buildDialectExplainSql(DatabaseKind::SQLite, QStringLiteral("SELECT 1"), true) ==
               QStringLiteral("EXPLAIN SELECT 1"));
}

void testEncryptedHeaderAndSqlCipherProbe(const QString &dirPath) {
    const QString fakeEnc = QDir(dirPath).filePath(QStringLiteral("encrypted.db"));
    QFile f(fakeEnc);
    SQ_REQUIRE(f.open(QIODevice::WriteOnly));
    // Write 4096 bytes of deterministic non-SQLite header data.
    QByteArray page(4096, '\xA5');
    f.write(page);
    f.close();

    ConnectionProfile p;
    p.driver = DatabaseKind::SQLite;
    p.database = fakeEnc;
    bool threwHint = false;
    try {
        checkUnencryptedHeaderOrThrow(p);
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        threwHint = msg.contains(QStringLiteral("SQLCipher"));
    }
    SQ_REQUIRE(threwHint);

    // Ensure probe returns cleanly and openSqlCipherDatabase throws clearly if library missing.
    const QString foundLib = sqliteCipherProbeLibrary();
    if (foundLib.isEmpty()) {
        p.sqlite.sqlCipherEnabled = true;
        p.password = QStringLiteral("dummy");
        bool threwMissing = false;
        try {
            (void)openSqlCipherDatabase(p);
        } catch (const std::exception &e) {
            threwMissing = QString::fromUtf8(e.what()).contains(QStringLiteral("SQLCipher"));
        }
        SQ_REQUIRE(threwMissing);
    }
}

void testSqliteViewColumnsHideTableEditAndRenameActions(const QString &dirPath) {
    const QString dbPath = QDir(dirPath).filePath(QStringLiteral("view_cols.db"));
    sqlite3 *raw = nullptr;
    SQ_REQUIRE(sqlite3_open_v2(dbPath.toUtf8().constData(), &raw,
                               SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
    execRaw(raw, "CREATE TABLE items (id INTEGER PRIMARY KEY, title TEXT);");
    execRaw(raw, "CREATE VIEW v_items AS SELECT id, title FROM items;");
    sqlite3_close(raw);

    ConnectionProfile p;
    p.driver = DatabaseKind::SQLite;
    p.database = dbPath;
    const Cancellation cancel = cancellation();
    auto db = connectDatabase(p);

    // Table -> columns -> column
    CatalogNode tblNode;
    tblNode.kind = QStringLiteral("table");
    tblNode.schema = QStringLiteral("main");
    tblNode.name = QStringLiteral("items");
    tblNode.object = QStringLiteral("items");
    const CatalogResult tblFolders = loadCatalog(*db, p, tblNode, cancel);
    SQ_REQUIRE(tblFolders.error.isEmpty());
    CatalogNode tblColsFolder;
    for (int i = 0; i < int(tblFolders.nodes.size()); ++i)
        if (tblFolders.nodes.at(i).kind == QLatin1String("columns")) tblColsFolder = tblFolders.nodes.at(i);
    SQ_REQUIRE(!tblColsFolder.kind.isEmpty());
    SQ_REQUIRE(tblColsFolder.tableProperties.value(QStringLiteral("parentKind")).toString().isEmpty());
    const CatalogResult tblCols = loadCatalog(*db, p, tblColsFolder, cancel);
    SQ_REQUIRE(tblCols.error.isEmpty() && !tblCols.nodes.isEmpty());
    const CatalogNode &tableCol = tblCols.nodes.front();
    SQ_REQUIRE(tableCol.tableProperties.value(QStringLiteral("parentKind")).toString().isEmpty());
    SQ_REQUIRE(supportsObjectRename(DatabaseKind::SQLite, tableCol));
    const auto tableColActions = nodeActions(tableCol, true, DatabaseKind::SQLite);
    SQ_REQUIRE(tableColActions.contains(NodeAction::EditTableChild));
    SQ_REQUIRE(tableColActions.contains(NodeAction::RenameObject));
    SQ_REQUIRE(tableColActions.contains(NodeAction::DeleteTableChild));

    // View -> columns -> column
    CatalogNode viewNode;
    viewNode.kind = QStringLiteral("view");
    viewNode.schema = QStringLiteral("main");
    viewNode.name = QStringLiteral("v_items");
    viewNode.object = QStringLiteral("v_items");
    const CatalogResult viewFolders = loadCatalog(*db, p, viewNode, cancel);
    SQ_REQUIRE(viewFolders.error.isEmpty());
    CatalogNode viewColsFolder;
    for (int i = 0; i < int(viewFolders.nodes.size()); ++i)
        if (viewFolders.nodes.at(i).kind == QLatin1String("columns")) viewColsFolder = viewFolders.nodes.at(i);
    SQ_REQUIRE(!viewColsFolder.kind.isEmpty());
    SQ_REQUIRE(viewColsFolder.tableProperties.value(QStringLiteral("parentKind")).toString() == QLatin1String("view"));
    const auto viewColsFolderActions = nodeActions(viewColsFolder, true, DatabaseKind::SQLite);
    SQ_REQUIRE(!viewColsFolderActions.contains(NodeAction::NewTableChild));
    SQ_REQUIRE(viewColsFolderActions.isEmpty() || viewColsFolderActions.first() != NodeAction::Separator);

    const CatalogResult viewCols = loadCatalog(*db, p, viewColsFolder, cancel);
    SQ_REQUIRE(viewCols.error.isEmpty() && !viewCols.nodes.isEmpty());
    const CatalogNode &viewCol = viewCols.nodes.front();
    SQ_REQUIRE(viewCol.tableProperties.value(QStringLiteral("parentKind")).toString() == QLatin1String("view"));
    SQ_REQUIRE(!supportsObjectRename(DatabaseKind::SQLite, viewCol));
    const auto viewColActions = nodeActions(viewCol, true, DatabaseKind::SQLite);
    SQ_REQUIRE(!viewColActions.contains(NodeAction::RenameObject));
    SQ_REQUIRE(!viewColActions.contains(NodeAction::EditTableChild));
    SQ_REQUIRE(!viewColActions.contains(NodeAction::NewTableChild));
    SQ_REQUIRE(!viewColActions.contains(NodeAction::DeleteTableChild));
    SQ_REQUIRE(viewColActions.isEmpty() || viewColActions.first() != NodeAction::Separator);
    SQ_REQUIRE(viewColActions.contains(NodeAction::CopyName));
    SQ_REQUIRE(viewColActions.contains(NodeAction::Refresh));

    // PostgreSQL materializedView column
    CatalogNode mvCol;
    mvCol.kind = QStringLiteral("column");
    mvCol.database = QStringLiteral("app");
    mvCol.schema = QStringLiteral("public");
    mvCol.object = QStringLiteral("mv_orders");
    mvCol.name = QStringLiteral("total");
    mvCol.tableProperties[QStringLiteral("parentKind")] = QStringLiteral("materializedView");
    SQ_REQUIRE(!supportsObjectRename(DatabaseKind::PostgreSQL, mvCol));
    const auto mvColActions = nodeActions(mvCol, true, DatabaseKind::PostgreSQL);
    SQ_REQUIRE(!mvColActions.contains(NodeAction::RenameObject));
    SQ_REQUIRE(!mvColActions.contains(NodeAction::EditTableChild));
}

void testSqliteBrokenViewAndTriggerDetectionAndDiagnostics(const QString &dirPath) {
    const QString dbPath = QDir(dirPath).filePath(QStringLiteral("broken_objs.db"));
    const QString viewSql = QStringLiteral(
        "CREATE VIEW v_user_orders AS\n"
        "SELECT u.id AS user_id,\n"
        "       u.name AS user_name,\n"
        "       COUNT(o.id) AS order_count,\n"
        "       COALESCE(SUM(o.total), 0) AS total_spent\n"
        "FROM users u\n"
        "LEFT JOIN orders o ON o.user_id = u.id\n"
        "GROUP BY u.id, u.name");
    const QString triggerSql = QStringLiteral(
        "CREATE TRIGGER trg_v_user_orders_insert\n"
        "INSTEAD OF INSERT ON v_user_orders\n"
        "BEGIN\n"
        "    INSERT INTO orders(user_id, total) VALUES (NEW.user_id, NEW.total_spent);\n"
        "END");
    sqlite3 *raw = nullptr;
    SQ_REQUIRE(sqlite3_open_v2(dbPath.toUtf8().constData(), &raw,
                               SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK);
    execRaw(raw, "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT);");
    execRaw(raw, "CREATE TABLE orders (id INTEGER PRIMARY KEY, user_id INTEGER, total REAL);");
    execRaw(raw, viewSql.toUtf8().constData());
    execRaw(raw, "CREATE VIEW v_users_ok AS SELECT id, name FROM users;");
    execRaw(raw, triggerSql.toUtf8().constData());
    execRaw(raw, "CREATE TRIGGER trg_users_ok AFTER INSERT ON users BEGIN SELECT 1; END;");
    execRaw(raw, "CREATE TRIGGER trg_users_bad AFTER INSERT ON users BEGIN INSERT INTO orders(user_id, total) VALUES (NEW.id, 0); END;");
    execRaw(raw, "DROP TABLE orders;");
    sqlite3_close(raw);

    ConnectionProfile p;
    p.driver = DatabaseKind::SQLite;
    p.database = dbPath;
    const Cancellation cancel = cancellation();
    auto db = connectDatabase(p);

    // 1. Fault-tolerant metadata collection succeeds with tablesComplete == true.
    const MetadataSnapshot snapVal = collectMetadata(*db, p, QStringLiteral("main"), cancel);
    auto snap = std::make_shared<MetadataSnapshot>(snapVal);
    SQ_REQUIRE(snap->tablesComplete);
    bool sawUsers = false, sawBrokenView = false, sawOrders = false;
    for (int i = 0; i < int(snap->objects.size()); ++i) {
        const auto &obj = snap->objects.at(i);
        if (obj.name == QLatin1String("users")) {
            sawUsers = (obj.columns.size() == 2);
        } else if (obj.name == QLatin1String("v_user_orders")) {
            sawBrokenView = (obj.kind == QLatin1String("view") && obj.columns.isEmpty());
        } else if (obj.name == QLatin1String("orders")) {
            sawOrders = true;
        }
    }
    SQ_REQUIRE(sawUsers && sawBrokenView && !sawOrders);

    // 2. Compiler diagnostics flag missing table 'orders' in both view & trigger definitions.
    MetadataCatalog catalog(snap);
    sql::compiler::LanguageOptions langOpts;
    configureSqliteCompiler(langOpts);
    sql::compiler::NameResolutionContext scope{dbPath.toStdString(), "main", sql::compiler::Dialect::SQLite, {}};

    const auto viewCheck = sql::compiler::checkSqlScript(
        sql::compiler::Dialect::SQLite, viewSql.toStdString(), langOpts, &catalog, scope);
    bool viewFlaggedOrders = false;
    for (std::size_t i = 0; i < viewCheck.diagnostics.size(); ++i) {
        const auto &d = viewCheck.diagnostics[i];
        if (d.code == sql::compiler::DiagnosticCode::UnknownTable) {
            const QString span = viewSql.toUtf8().mid(int(d.range.begin), int(d.range.end - d.range.begin));
            if (span.compare(QLatin1String("orders"), Qt::CaseInsensitive) == 0)
                viewFlaggedOrders = true;
        }
    }
    SQ_REQUIRE(viewFlaggedOrders);

    const auto trigCheck = sql::compiler::checkSqlScript(
        sql::compiler::Dialect::SQLite, triggerSql.toStdString(), langOpts, &catalog, scope);
    bool trigFlaggedOrders = false;
    bool trigFalseUnknownColumn = false;
    for (std::size_t i = 0; i < trigCheck.diagnostics.size(); ++i) {
        const auto &d = trigCheck.diagnostics[i];
        if (d.code == sql::compiler::DiagnosticCode::UnknownTable) {
            const QString span = triggerSql.toUtf8().mid(int(d.range.begin), int(d.range.end - d.range.begin));
            if (span.compare(QLatin1String("orders"), Qt::CaseInsensitive) == 0)
                trigFlaggedOrders = true;
        }
        if (d.code == sql::compiler::DiagnosticCode::UnknownColumn)
            trigFalseUnknownColumn = true;
    }
    SQ_REQUIRE(trigFlaggedOrders);
    SQ_REQUIRE(!trigFalseUnknownColumn);

    // 3. loadCatalog on views marks v_user_orders INVALID (with reason mentioning orders) and v_users_ok Normal.
    CatalogNode viewsFolder;
    viewsFolder.kind = QStringLiteral("views");
    viewsFolder.schema = QStringLiteral("main");
    const CatalogResult viewsRes = loadCatalog(*db, p, viewsFolder, cancel);
    SQ_REQUIRE(viewsRes.error.isEmpty());
    bool foundBadView = false, foundGoodView = false;
    for (int i = 0; i < int(viewsRes.nodes.size()); ++i) {
        const auto &v = viewsRes.nodes.at(i);
        if (v.name == QLatin1String("v_user_orders")) {
            foundBadView = (catalogObjectHealth(v) == CatalogObjectHealth::Invalid &&
                            v.tableProperties.value(QStringLiteral("objectStatus")).toString() == QLatin1String("INVALID") &&
                            v.tableProperties.value(QStringLiteral("invalidReason")).toString().contains(QStringLiteral("orders"), Qt::CaseInsensitive));
        } else if (v.name == QLatin1String("v_users_ok")) {
            foundGoodView = (catalogObjectHealth(v) == CatalogObjectHealth::Normal);
        }
    }
    SQ_REQUIRE(foundBadView && foundGoodView);

    // 4. loadCatalog on triggers marks broken triggers INVALID while sibling valid trigger stays Normal.
    CatalogNode triggersFolder;
    triggersFolder.kind = QStringLiteral("triggers");
    triggersFolder.schema = QStringLiteral("main");
    const CatalogResult triggersRes = loadCatalog(*db, p, triggersFolder, cancel);
    SQ_REQUIRE(triggersRes.error.isEmpty());
    bool foundBadViewTrig = false, foundBadSiblingTrig = false, foundGoodSiblingTrig = false;
    for (int i = 0; i < int(triggersRes.nodes.size()); ++i) {
        const auto &t = triggersRes.nodes.at(i);
        if (t.name == QLatin1String("trg_v_user_orders_insert")) {
            foundBadViewTrig = (catalogObjectHealth(t) == CatalogObjectHealth::Invalid &&
                                t.tableProperties.value(QStringLiteral("invalidReason")).toString().contains(QStringLiteral("orders"), Qt::CaseInsensitive));
        } else if (t.name == QLatin1String("trg_users_bad")) {
            foundBadSiblingTrig = (catalogObjectHealth(t) == CatalogObjectHealth::Invalid &&
                                   t.tableProperties.value(QStringLiteral("invalidReason")).toString().contains(QStringLiteral("orders"), Qt::CaseInsensitive));
        } else if (t.name == QLatin1String("trg_users_ok")) {
            foundGoodSiblingTrig = (catalogObjectHealth(t) == CatalogObjectHealth::Normal);
        }
    }
    SQ_REQUIRE(foundBadViewTrig && foundBadSiblingTrig && foundGoodSiblingTrig);

    // 5. listSqliteInvalidObjects & InvalidObjectsCheck maintenance report.
    const auto invalids = listSqliteInvalidObjects(p, {}, cancel);
    SQ_REQUIRE(invalids.size() == 3);
    const QString report = runSqliteMaintenanceOp(p, SqliteMaintenanceOp::InvalidObjectsCheck, cancel);
    SQ_REQUIRE(report.contains(QStringLiteral("v_user_orders")));
    SQ_REQUIRE(report.contains(QStringLiteral("trg_v_user_orders_insert")));
    SQ_REQUIRE(report.contains(QStringLiteral("trg_users_bad")));
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    SQ_REQUIRE(dir.isValid());
    testOptionsJsonAndConcurrency();
    testInMemoryImmutableAttachAndOps(dir.path());
    testEncryptedHeaderAndSqlCipherProbe(dir.path());
    testSqliteViewColumnsHideTableEditAndRenameActions(dir.path());
    testSqliteBrokenViewAndTriggerDetectionAndDiagnostics(dir.path());
    std::cout << "sqlite_ops_and_options_test: all checks passed\n";
    return 0;
}
