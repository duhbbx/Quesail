#include "quesail/query_history.hpp"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>
#include <sqlite3.h>

using namespace quesail;

class QueryHistoryTest final : public QObject {
    Q_OBJECT

private slots:
    void walDatabaseAndSchemaCreated() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = queryHistoryPath(dir.path());
        QVERIFY(dbPath.endsWith(QStringLiteral("query-history.sqlite")));

        QueryHistoryStore store(dbPath);
        QVERIFY(QFileInfo::exists(dbPath));
        QCOMPARE(store.count(), 0);

        sqlite3 *raw = nullptr;
        const QByteArray encoded = QFile::encodeName(dbPath);
        QCOMPARE(sqlite3_open_v2(encoded.constData(), &raw, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
        QVERIFY(raw != nullptr);

        sqlite3_stmt *stmt = nullptr;
        QCOMPARE(sqlite3_prepare_v2(raw, "PRAGMA journal_mode", -1, &stmt, nullptr), SQLITE_OK);
        QCOMPARE(sqlite3_step(stmt), SQLITE_ROW);
        const QString mode = QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0))).toLower();
        sqlite3_finalize(stmt);
        QCOMPARE(mode, QStringLiteral("wal"));

        QCOMPARE(sqlite3_prepare_v2(raw,
                                    "SELECT name FROM sqlite_master WHERE type='index' "
                                    "AND name IN ('idx_query_history_executed_at','idx_query_history_profile_id')",
                                    -1, &stmt, nullptr),
                 SQLITE_OK);
        int indexCount = 0;
        while (sqlite3_step(stmt) == SQLITE_ROW)
            ++indexCount;
        sqlite3_finalize(stmt);
        QCOMPARE(indexCount, 2);

        sqlite3_close(raw);
    }

    void sanitizeRedactsCredentialsAndTruncatesUtf8() {
        bool truncated = true;
        const QString sql1 = sanitizeHistorySql(
            QStringLiteral("CREATE USER 'alice'@'%' IDENTIFIED BY 'secret123'; "
                           "ALTER USER bob PASSWORD = 'abc'; "
                           "CREATE ROLE carol WITH PASSWORD 'xyz'; "
                           "ALTER USER dave PASSWORD 'p''w'; "
                           "CREATE KEY s SECRET 'tok_999';"),
            &truncated);
        QVERIFY(!truncated);
        QVERIFY(!sql1.contains(QStringLiteral("secret123")));
        QVERIFY(!sql1.contains(QStringLiteral("'abc'")));
        QVERIFY(!sql1.contains(QStringLiteral("'xyz'")));
        QVERIFY(!sql1.contains(QStringLiteral("'p''w'")));
        QVERIFY(!sql1.contains(QStringLiteral("tok_999")));
        QVERIFY(sql1.contains(QStringLiteral("IDENTIFIED BY '***'")));
        QVERIFY(sql1.contains(QStringLiteral("PASSWORD = '***'")));
        QVERIFY(sql1.contains(QStringLiteral("WITH PASSWORD '***'")));
        QVERIFY(sql1.contains(QStringLiteral("PASSWORD '***'")));
        QVERIFY(sql1.contains(QStringLiteral("SECRET '***'")));

        // Case-insensitive redaction and untouched ordinary SQL
        const QString sql2 = sanitizeHistorySql(
            QStringLiteral("select password_hash from users where name = 'alice'; "
                           "alter user u identified by 'Mix3d!'"),
            &truncated);
        QVERIFY(!truncated);
        QVERIFY(sql2.contains(QStringLiteral("select password_hash from users where name = 'alice'")));
        QVERIFY(!sql2.contains(QStringLiteral("Mix3d!")));
        QVERIFY(sql2.contains(QStringLiteral("identified by '***'")));

        // 64 KiB UTF-8 boundary truncation with 3-byte CJK and 4-byte emoji characters
        QString largeSql = QStringLiteral("SELECT '");
        // Prefix 10 bytes + 22000 * 3-byte CJK chars = 66010 bytes (> 65536)
        largeSql += QString(22000, QChar(0x6D4B));
        largeSql += QStringLiteral("'");
        bool bigTruncated = false;
        const QString clipped = sanitizeHistorySql(largeSql, &bigTruncated);
        QVERIFY(bigTruncated);
        QVERIFY(clipped.toUtf8().size() <= 65536);
        QVERIFY(!clipped.contains(QChar(0xFFFD)));

        // Store-level errorSummary truncation (1024 chars) and credential redaction
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryHistoryStore store(queryHistoryPath(dir.path()));

        QueryHistoryEntry entry;
        entry.executedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
        entry.profileId = QStringLiteral("p1");
        entry.connectionName = QStringLiteral("prod-mysql");
        entry.sql = QStringLiteral("CREATE USER u IDENTIFIED BY 'topsecret'");
        entry.status = QueryHistoryStatus::Failed;
        entry.errorSummary = QString(1500, QLatin1Char('E'));

        const qint64 id = store.record(entry);
        QVERIFY(id > 0);
        const auto rows = store.query();
        QCOMPARE(rows.size(), 1);
        QVERIFY(!rows.first().sql.contains(QStringLiteral("topsecret")));
        QVERIFY(rows.first().sql.contains(QStringLiteral("IDENTIFIED BY '***'")));
        QCOMPARE(rows.first().errorSummary.size(), 1024);
    }

    void recordAndFilterQueries() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryHistoryStore store(queryHistoryPath(dir.path()));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();

        QueryHistoryEntry e1;
        e1.executedAtUtcMs = now - 3000;
        e1.profileId = QStringLiteral("prof-a");
        e1.connectionName = QStringLiteral("Orders DB");
        e1.environment = ConnectionEnvironment::Production;
        e1.driver = DatabaseKind::PostgreSQL;
        e1.database = QStringLiteral("orders");
        e1.schema = QStringLiteral("public");
        e1.sql = QStringLiteral("SELECT * FROM invoices WHERE total > 100");
        e1.durationMs = 42;
        e1.returnedRows = 15;
        e1.affectedRows = 0;
        e1.status = QueryHistoryStatus::Succeeded;

        QueryHistoryEntry e2;
        e2.executedAtUtcMs = now - 2000;
        e2.profileId = QStringLiteral("prof-b");
        e2.connectionName = QStringLiteral("Analytics");
        e2.environment = ConnectionEnvironment::Staging;
        e2.driver = DatabaseKind::MySQL;
        e2.database = QStringLiteral("warehouse");
        e2.sql = QStringLiteral("UPDATE metrics SET count = count + 1");
        e2.durationMs = 120;
        e2.affectedRows = 0;
        e2.status = QueryHistoryStatus::Failed;
        e2.errorSummary = QStringLiteral("Table warehouse.metrics lock wait timeout");

        QueryHistoryEntry e3;
        e3.executedAtUtcMs = now - 1000;
        e3.profileId = QStringLiteral("prof-a");
        e3.connectionName = QStringLiteral("Orders DB");
        e3.environment = ConnectionEnvironment::Production;
        e3.driver = DatabaseKind::PostgreSQL;
        e3.database = QStringLiteral("orders");
        e3.schema = QStringLiteral("audit");
        e3.sql = QStringLiteral("SELECT count(*) FROM audit_logs");
        e3.durationMs = 5000;
        e3.status = QueryHistoryStatus::Cancelled;
        e3.errorSummary = QStringLiteral("Query cancelled by user");

        const qint64 id1 = store.record(e1);
        const qint64 id2 = store.record(e2);
        const qint64 id3 = store.record(e3);
        QVERIFY(id1 > 0 && id2 > id1 && id3 > id2);
        QCOMPARE(store.count(), 3);

        // Default order is newest first
        const auto all = store.query();
        QCOMPARE(all.size(), 3);
        QCOMPARE(all.at(0).id, id3);
        QCOMPARE(all.at(1).id, id2);
        QCOMPARE(all.at(2).id, id1);
        QCOMPARE(all.at(2).environment, ConnectionEnvironment::Production);
        QCOMPARE(all.at(2).driver, DatabaseKind::PostgreSQL);
        QCOMPARE(all.at(2).schema, QStringLiteral("public"));
        QCOMPARE(all.at(2).returnedRows, 15);
        QCOMPARE(all.at(2).durationMs, 42);

        // Filter by profileId
        QueryHistoryFilter byProfile;
        byProfile.profileId = QStringLiteral("prof-a");
        const auto profARows = store.query(byProfile);
        QCOMPARE(profARows.size(), 2);
        QCOMPARE(profARows.at(0).id, id3);
        QCOMPARE(profARows.at(1).id, id1);

        // Filter by status
        QueryHistoryFilter byStatus;
        byStatus.status = QueryHistoryStatus::Failed;
        const auto failedRows = store.query(byStatus);
        QCOMPARE(failedRows.size(), 1);
        QCOMPARE(failedRows.first().id, id2);

        // Filter by text (case-insensitive across SQL and error summary)
        QueryHistoryFilter bySqlText;
        bySqlText.searchText = QStringLiteral("INVOICES");
        QCOMPARE(store.query(bySqlText).size(), 1);
        QCOMPARE(store.query(bySqlText).first().id, id1);

        QueryHistoryFilter byErrorText;
        byErrorText.searchText = QStringLiteral("lock wait");
        QCOMPARE(store.query(byErrorText).size(), 1);
        QCOMPARE(store.query(byErrorText).first().id, id2);

        // Filter by time
        QueryHistoryFilter byTime;
        byTime.sinceUtcMs = now - 2500;
        const auto recentRows = store.query(byTime);
        QCOMPARE(recentRows.size(), 2);
        QCOMPARE(recentRows.at(0).id, id3);
        QCOMPARE(recentRows.at(1).id, id2);

        // Pagination
        QueryHistoryFilter paged;
        paged.limit = 1;
        paged.offset = 1;
        const auto page = store.query(paged);
        QCOMPARE(page.size(), 1);
        QCOMPARE(page.first().id, id2);
    }

    void retentionPruning() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryHistoryStore store(queryHistoryPath(dir.path()));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int i = 0; i < 12; ++i) {
            QueryHistoryEntry entry;
            entry.executedAtUtcMs = now + i;
            entry.profileId = QStringLiteral("p1");
            entry.sql = QStringLiteral("SELECT %1").arg(i);
            store.record(entry, /*maxEntries=*/5, /*maxDays=*/90);
        }
        QCOMPARE(store.count(), 5);
        const auto rows = store.query();
        QCOMPARE(rows.size(), 5);
        QCOMPARE(rows.first().sql, QStringLiteral("SELECT 11"));
        QCOMPARE(rows.last().sql, QStringLiteral("SELECT 7"));

        // Age-based pruning: insert an entry 100 days old, then record a fresh entry with maxDays=90
        QueryHistoryEntry stale;
        stale.executedAtUtcMs = now - 100LL * 86400LL * 1000LL;
        stale.profileId = QStringLiteral("p-old");
        stale.sql = QStringLiteral("SELECT 'stale'");
        store.record(stale, /*maxEntries=*/100, /*maxDays=*/0);
        QCOMPARE(store.count(), 6);

        QueryHistoryEntry fresh;
        fresh.executedAtUtcMs = now + 100;
        fresh.profileId = QStringLiteral("p1");
        fresh.sql = QStringLiteral("SELECT 'fresh'");
        store.record(fresh, /*maxEntries=*/100, /*maxDays=*/90);

        QueryHistoryFilter staleFilter;
        staleFilter.profileId = QStringLiteral("p-old");
        QCOMPARE(store.query(staleFilter).size(), 0);
        QCOMPARE(store.count(), 6);
    }

    void removeAndClearOperations() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryHistoryStore store(queryHistoryPath(dir.path()));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        auto makeEntry = [now](const QString &profileId, const QString &sql) {
            QueryHistoryEntry e;
            e.executedAtUtcMs = now;
            e.profileId = profileId;
            e.sql = sql;
            return e;
        };

        const qint64 id1 = store.record(makeEntry(QStringLiteral("p1"), QStringLiteral("SELECT 1")));
        const qint64 id2 = store.record(makeEntry(QStringLiteral("p1"), QStringLiteral("SELECT 2")));
        const qint64 id3 = store.record(makeEntry(QStringLiteral("p2"), QStringLiteral("SELECT 3")));
        Q_UNUSED(id2);
        Q_UNUSED(id3);
        QCOMPARE(store.count(), 3);

        QVERIFY(store.remove(id1));
        QVERIFY(!store.remove(id1));
        QCOMPARE(store.count(), 2);

        QCOMPARE(store.clearProfile(QStringLiteral("p1")), 1);
        QCOMPARE(store.clearProfile(QStringLiteral("p1")), 0);
        QCOMPARE(store.count(), 1);

        QVERIFY(store.clearAll());
        QCOMPARE(store.count(), 0);
    }
};

QTEST_GUILESS_MAIN(QueryHistoryTest)
#include "query_history_test.moc"
