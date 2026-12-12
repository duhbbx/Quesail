#include "connection_controller.hpp"
#include "editor.hpp"
#include "result_model.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/result_export.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/types.hpp"
#include "quesail/xlsx_codec.hpp"

#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <stdexcept>

class DbxRegressionTest final : public QObject {
    Q_OBJECT

private slots:
    void testMetadataSchemaTableSearch();
    void testSqlServerAuthModes();
    void testOpenSshIncludeExpansion();
    void testResultModelTypeColorsAndUnixTimestamp();
    void testSqlCodeScreenshotRendering();
    void testDbxBugCsvCommaQuoting();
    void testDbxBugXlsxDecimalAndLeadingZeros();
    void testDbxBugPostgresDateCastAndCteCompletion();
    void testDbxBugMigrationBigintPreservation();
};

void DbxRegressionTest::testMetadataSchemaTableSearch() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    quesail::MetadataStore store(dir.filePath("metadata.sqlite"));

    quesail::MetadataSnapshot snap;
    snap.key = QStringLiteral("p1|mydb|order");
    snap.profileId = QStringLiteral("p1");
    snap.identity = QStringLiteral("id1");
    snap.database = QStringLiteral("mydb");
    snap.schema = QStringLiteral("order");
    snap.driver = quesail::DatabaseKind::PostgreSQL;
    snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snap.verified = true;
    snap.tablesComplete = true;
    snap.columnsComplete = true;

    quesail::MetadataObject tbl1;
    tbl1.key = QStringLiteral("order.order_info");
    tbl1.kind = QStringLiteral("table");
    tbl1.database = QStringLiteral("mydb");
    tbl1.schema = QStringLiteral("order");
    tbl1.name = QStringLiteral("order_info");
    tbl1.columns = {
        {QStringLiteral("id"), QStringLiteral("bigint"), {}, 1},
        {QStringLiteral("user_id"), QStringLiteral("bigint"), {}, 2},
    };
    snap.objects.append(tbl1);

    quesail::MetadataObject tbl2;
    tbl2.key = QStringLiteral("archive.order_info");
    tbl2.kind = QStringLiteral("table");
    tbl2.database = QStringLiteral("mydb");
    tbl2.schema = QStringLiteral("archive");
    tbl2.name = QStringLiteral("order_info");
    tbl2.columns = {{QStringLiteral("id"), QStringLiteral("bigint"), {}, 1}};
    snap.objects.append(tbl2);

    store.replace(snap);

    const auto bySchemaTable = store.searchObjectNames("p1", "id1", "order.order_info", 20);
    QCOMPARE(bySchemaTable.size(), 1);
    QCOMPARE(bySchemaTable.first().schema, QStringLiteral("order"));
    QCOMPARE(bySchemaTable.first().name, QStringLiteral("order_info"));

    const auto byDbSchemaTable = store.searchObjectNames("p1", "id1", "mydb.archive.order_info", 20);
    QCOMPARE(byDbSchemaTable.size(), 1);
    QCOMPARE(byDbSchemaTable.first().schema, QStringLiteral("archive"));

    const auto byName = store.searchObjectNames("p1", "id1", "order_info", 20);
    QCOMPARE(byName.size(), 2);

    const auto byTableCol = store.searchObjectNames("p1", "id1", "order_info.user_id", 20);
    QCOMPARE(byTableCol.size(), 1);
    QCOMPARE(byTableCol.first().kind, QStringLiteral("column"));
    QCOMPARE(byTableCol.first().name, QStringLiteral("user_id"));
    QCOMPARE(byTableCol.first().parent, QStringLiteral("order_info"));
}

void DbxRegressionTest::testSqlServerAuthModes() {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::SQLServer;
    p.host = QStringLiteral("sql.corp.local");
    p.port = 1433;
    p.database = QStringLiteral("Orders");
    p.user = QStringLiteral("alice");
    p.password = QStringLiteral("secret");
    p.tls = true;
    p.ssl.verification = quesail::SslVerification::Identity;

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::SqlPassword;
    QVERIFY(!quesail::sqlServerUsesExternalAuth(p));
    const QString sqlPwd = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(sqlPwd.contains(QStringLiteral(";UID={alice};PWD={secret};")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::WindowsIntegrated;
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString winAuth = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(winAuth.contains(QStringLiteral(";Trusted_Connection=yes;")));
    QVERIFY(!winAuth.contains(QStringLiteral(";PWD=")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraPassword;
    QVERIFY(!quesail::sqlServerUsesExternalAuth(p));
    const QString entraPwd = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraPwd.contains(QStringLiteral(";Authentication=ActiveDirectoryPassword;UID={alice};PWD={secret};")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraInteractive;
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString entraInt = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraInt.contains(QStringLiteral(";Authentication=ActiveDirectoryInteractive;UID={alice};")));
    QVERIFY(!entraInt.contains(QStringLiteral(";PWD=")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraDefault;
    p.user.clear();
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString entraDef = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraDef.contains(QStringLiteral(";Authentication=ActiveDirectoryDefault;")));
    QVERIFY(!entraDef.contains(QStringLiteral(";UID=")));

    // JSON roundtrip
    const QJsonObject json = quesail::connectionOptionsJson(p);
    quesail::ConnectionProfile restored;
    restored.driver = quesail::DatabaseKind::SQLServer;
    quesail::readConnectionOptions(restored, json);
    QCOMPARE(restored.advanced.sqlServerAuthMode, quesail::SqlServerAuthMode::AzureEntraDefault);

    // Reject delimiter injection in host
    p.host = QStringLiteral("bad;host");
    bool threw = false;
    try {
        (void)quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    } catch (const std::runtime_error &) {
        threw = true;
    }
    QVERIFY(threw);
}

void DbxRegressionTest::testOpenSshIncludeExpansion() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("conf.d")));

    const QString inc1Path = dir.filePath(QStringLiteral("conf.d/01-prod.conf"));
    const QString inc2Path = dir.filePath(QStringLiteral("conf.d/02-loop.conf"));
    const QString mainPath = dir.filePath(QStringLiteral("config"));

    {
        QFile f(inc1Path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("Host prod-db\n  HostName 10.10.1.5\n  User deploy\n  Port 2222\n");
    }
    {
        // Mutual include cycle back to 01-prod.conf should be safely guarded without infinite recursion.
        QFile f(inc2Path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("Include 01-prod.conf\nHost staging-db\n  HostName 10.10.2.8\n  User ops\n");
    }
    const QByteArray mainCfg =
        "Include conf.d/*.conf\n"
        "Host jump-box\n"
        "  HostName 192.168.1.10\n"
        "  User admin\n";

    QStringList issues;
    const auto parsed = parseOpenSshConfigData(mainCfg, dir.path(), issues);
    QStringList names;
    for (const auto &c : parsed.connections)
        names << c.name;
    QVERIFY(names.contains(QStringLiteral("prod-db")));
    QVERIFY(names.contains(QStringLiteral("staging-db")));
    QVERIFY(names.contains(QStringLiteral("jump-box")));

    const auto prodIt = std::find_if(parsed.connections.cbegin(), parsed.connections.cend(), [](const auto &c) {
        return c.name == QLatin1String("prod-db");
    });
    QVERIFY(prodIt != parsed.connections.cend());
    QCOMPARE(prodIt->host, QStringLiteral("10.10.1.5"));
    QCOMPARE(prodIt->port, 2222);
    QCOMPARE(prodIt->user, QStringLiteral("deploy"));
    Q_UNUSED(mainPath);
}

void DbxRegressionTest::testResultModelTypeColorsAndUnixTimestamp() {
    ResultModel model;
    quesail::QueryResult res;
    res.columns = {QStringLiteral("id"), QStringLiteral("ok"), QStringLiteral("raw"), QStringLiteral("created_at"), QStringLiteral("note")};
    res.columnTypes = {QStringLiteral("BIGINT"), QStringLiteral("BOOLEAN"), QStringLiteral("BLOB"), QStringLiteral("BIGINT"), QStringLiteral("VARCHAR")};
    res.rows = {
        {QVariant(qint64(42)), QVariant(true), QVariant(QByteArray("\x01\x02", 2)), QVariant(qint64(1700000000)), QVariant()},
        {QVariant(qint64(7)), QVariant(false), QVariant(QByteArray("\x03", 1)), QVariant(qint64(1700000100)), QVariant(QStringLiteral("2025-01-01 10:00:00"))},
    };
    model.setResult(res);

    // Type color-coding enabled by default
    QVERIFY(model.typeColorCodingEnabled());
    QVERIFY(model.data(model.index(0, 0), Qt::ForegroundRole).value<QColor>().isValid()); // int
    QVERIFY(model.data(model.index(0, 1), Qt::ForegroundRole).value<QColor>().isValid()); // bool
    QVERIFY(model.data(model.index(0, 2), Qt::ForegroundRole).value<QColor>().isValid()); // blob
    QVERIFY(model.data(model.index(0, 4), Qt::ForegroundRole).value<QColor>().isValid()); // null
    QVERIFY(model.data(model.index(1, 4), Qt::ForegroundRole).value<QColor>().isValid()); // temporal string

    // UnixSeconds formatting + raw value in tooltip
    model.setColumnFormat(3, ResultModel::ColumnDisplayFormat::UnixSeconds);
    const QString formattedSec = model.data(model.index(0, 3), Qt::DisplayRole).toString();
    const QString expectedSec = QDateTime::fromSecsSinceEpoch(1700000000).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    QCOMPARE(formattedSec, expectedSec);
    QVERIFY(model.data(model.index(0, 3), Qt::ToolTipRole).toString().contains(QStringLiteral("1700000000")));

    // UnixMilliseconds formatting
    res.rows[0][3] = QVariant(qint64(1700000000123LL));
    model.setResultPreservingView(res);
    QCOMPARE(model.columnFormat(3), ResultModel::ColumnDisplayFormat::UnixSeconds);
    model.setColumnFormat(3, ResultModel::ColumnDisplayFormat::UnixMilliseconds);
    const QString expectedMs = QDateTime::fromMSecsSinceEpoch(1700000000123LL).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    QCOMPARE(model.data(model.index(0, 3), Qt::DisplayRole).toString(), expectedMs);

    // Filter + sort preserved across setResultPreservingView
    model.setFilter(ResultModel::Filter{0, ResultModel::FilterOperator::Equals, QStringLiteral("42")});
    model.setSortColumn(0, Qt::DescendingOrder);
    QCOMPARE(model.rowCount(), 1);
    model.setResultPreservingView(res);
    QVERIFY(model.hasFilter());
    QCOMPARE(model.sortColumns().size(), 1);
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.data(model.index(0, 0), Qt::UserRole).toLongLong(), qint64(42));
}

void DbxRegressionTest::testSqlCodeScreenshotRendering() {
    const QImage normal = renderSqlCodeScreenshot(
        QStringLiteral("SELECT id, name\nFROM orders\nWHERE created_at >= '2026-01-01';"),
        quesail::DatabaseKind::PostgreSQL, false);
    QVERIFY(!normal.isNull());
    QVERIFY(normal.width() > 300);
    QVERIFY(normal.height() > 80);

    QStringList manyLines;
    for (int i = 0; i < 160; ++i)
        manyLines << QStringLiteral("SELECT %1 AS col_%1;").arg(i);
    const QImage bounded = renderSqlCodeScreenshot(manyLines.join('\n'), quesail::DatabaseKind::MySQL, true);
    QVERIFY(!bounded.isNull());
    // Bounded to 120 lines + truncation banner, so height remains strictly bounded.
    QVERIFY(bounded.deviceIndependentSize().height() < 4000);
}

void DbxRegressionTest::testDbxBugCsvCommaQuoting() {
    // Regression for DBX #8994: CSV export must quote fields containing commas, quotes, or newlines.
    quesail::QueryResult res;
    res.columns = {QStringLiteral("id"), QStringLiteral("note")};
    res.rows = {
        {1, QStringLiteral("hello, world")},
        {2, QStringLiteral("say \"hi\"")},
    };
    const QByteArray csv = quesail::exportResult(res, quesail::ResultExportFormat::Csv, quesail::DatabaseKind::MySQL);
    const QString text = QString::fromUtf8(csv);
    QVERIFY(text.contains(QStringLiteral("\"hello, world\"")));
    QVERIFY(text.contains(QStringLiteral("\"say \"\"hi\"\"\"")));
}

void DbxRegressionTest::testDbxBugXlsxDecimalAndLeadingZeros() {
    // Regression for DBX #8225: XLSX export/import preserves decimals, leading zeros, Chinese, and NULL.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("export.xlsx"));

    quesail::XlsxSheetData sheet;
    sheet.name = QStringLiteral("Data");
    sheet.columns = {QStringLiteral("code"), QStringLiteral("amount"), QStringLiteral("label"), QStringLiteral("empty")};
    sheet.rows = {
        {QStringLiteral("001234"), QStringLiteral("123456.78901234"), QStringLiteral("测试中文"), QVariant()},
    };
    const auto writeRes = quesail::writeXlsxFile(path, {sheet});
    QVERIFY2(writeRes.error.isEmpty(), qPrintable(writeRes.error));

    QVector<QVector<QVariant>> readRows;
    QVERIFY(quesail::streamXlsxRows(path, 0, [&](const QVector<QVariant> &row) {
        readRows.append(row);
        return true;
    }));
    QCOMPARE(readRows.size(), 2); // header + 1 data row
    QCOMPARE(readRows[1][0].toString(), QStringLiteral("001234"));
    QCOMPARE(readRows[1][1].toString(), QStringLiteral("123456.78901234"));
    QCOMPARE(readRows[1][2].toString(), QStringLiteral("测试中文"));
    QVERIFY(!readRows[1][3].isValid() || readRows[1][3].isNull());
}

void DbxRegressionTest::testDbxBugPostgresDateCastAndCteCompletion() {
    // Regression for DBX #16810 (PostgreSQL DATE_TRUNC + ::DATE / ::pg_catalog.date) and #8381 (CTE completion).
    const auto compiled = quesail::sql::compiler::compile(
        quesail::sql::compiler::Dialect::PostgreSQL,
        "SELECT DATE_TRUNC('year', CURRENT_DATE)::DATE, CURRENT_DATE::pg_catalog.date;");
    QVERIFY(compiled);
    QVERIFY(compiled->syntaxValid);

    const std::string cteSql = "WITH active_users AS (SELECT 1 AS id) SELECT * FROM act";
    const auto completed = quesail::sql::compiler::completeSql(
        quesail::sql::compiler::Dialect::PostgreSQL, cteSql, cteSql.size());
    const bool hasCte = std::any_of(completed.items.cbegin(), completed.items.cend(), [](const auto &item) {
        return item.label == "active_users";
    });
    QVERIFY(hasCte);
}

void DbxRegressionTest::testDbxBugMigrationBigintPreservation() {
    // Regression for DBX #15967: BIGINT must never be narrowed to INT during cross-dialect mapping.
    const QString mssqlToPg = quesail::mapColumnTypeBetweenDialects(
        QStringLiteral("BIGINT"), quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::PostgreSQL);
    QCOMPARE(mssqlToPg.toUpper(), QStringLiteral("BIGINT"));

    const QString mysqlToMssql = quesail::mapColumnTypeBetweenDialects(
        QStringLiteral("BIGINT"), quesail::DatabaseKind::MySQL, quesail::DatabaseKind::SQLServer);
    QCOMPARE(mysqlToMssql.toUpper(), QStringLiteral("BIGINT"));
}

QTEST_MAIN(DbxRegressionTest)
#include "dbx_regression_test.moc"
