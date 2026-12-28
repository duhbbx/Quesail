// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/object_management.hpp"
#include "quesail/partition_spec.hpp"
#include "quesail/table_design.hpp"
#include "quesail/table_partition_ddl.hpp"
#include "sqlite_fixture.hpp"

#include <QBuffer>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUuid>
#include <QTest>
#include <optional>

using namespace quesail;

namespace {

std::optional<ConnectionProfile> loadLiveProfile(const char* prefix,
                                                 DatabaseKind kind,
                                                 int defaultPort,
                                                 const QString& defaultUser = {},
                                                 const QString& defaultSchema = {}) {
    const QByteArray portVar = QByteArray(prefix) + "_PORT";
    bool ok = false;
    const int port = qEnvironmentVariableIntValue(portVar.constData(), &ok);
    if (!ok || port <= 0)
        return std::nullopt;

    ConnectionProfile p;
    p.id = QStringLiteral("tier1-%1").arg(QString::fromLatin1(prefix).toLower());
    p.name = QStringLiteral("Tier1 Golden %1").arg(QString::fromLatin1(prefix));
    p.driver = kind;
    p.host = qEnvironmentVariable((QByteArray(prefix) + "_HOST").constData(), QStringLiteral("127.0.0.1"));
    p.port = port > 0 ? port : defaultPort;
    p.user = qEnvironmentVariable((QByteArray(prefix) + "_USER").constData(), defaultUser);
    p.password = qEnvironmentVariable((QByteArray(prefix) + "_PASSWORD").constData());
    p.database = qEnvironmentVariable((QByteArray(prefix) + "_DB").constData());
    if (p.database.isEmpty() && !defaultSchema.isEmpty() &&
        (kind == DatabaseKind::MySQL || kind == DatabaseKind::PostgreSQL)) {
        p.database = defaultSchema;
    }
    p.jdbcDriverJar = qEnvironmentVariable((QByteArray(prefix) + "_JAR").constData());
    p.tls = qEnvironmentVariableIntValue((QByteArray(prefix) + "_TLS").constData()) == 1;
    p.credentialSource = p.password.isEmpty()
        ? CredentialSource::Passwordless
        : CredentialSource::Prompt;
    p.advanced.connectTimeout = 5;
    p.advanced.readTimeout = 20;
    p.advanced.writeTimeout = 15;
    return p;
}

QString uniqueTableName(const QString& prefix) {
    const QString tag = QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
    return prefix + tag;
}

QString qualifyName(DatabaseKind kind, const QString& schema, const QString& table) {
    const QString qTbl = quoteIdentifier(table, kind);
    return schema.trimmed().isEmpty() ? qTbl : quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') + qTbl;
}

void execOrFail(Database& db, const QString& sql, const Cancellation& cancel) {
    const auto res = db.execute(sql, {200, 2 * 1024 * 1024, 65536}, cancel);
    QVERIFY2(!res.cancelled, qPrintable(QStringLiteral("Cancelled SQL: ") + sql));
    QVERIFY2(res.error.isEmpty(), qPrintable(QStringLiteral("SQL failed: %1\nError: %2").arg(sql, res.error)));
}

void execBestEffort(Database& db, const QString& sql, const Cancellation& cancel) {
    try {
        (void)db.execute(sql, {50, 256 * 1024, 4096}, cancel);
    } catch (const std::exception&) {
    }
}

void verifySingleObjectBatchSql(const ConnectionProfile& profile,
                                const CatalogNode& tableNode,
                                const Cancellation& cancel) {
    QBuffer buf;
    QVERIFY(buf.open(QIODevice::WriteOnly));
    writeCatalogBatchSql(profile, QVector<CatalogNode>{tableNode}, {}, buf, {cancel, {}});
    const QString ddl = QString::fromUtf8(buf.data());
    QVERIFY2(ddl.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive), qPrintable(ddl));
}

void verifyCrudRoundTrip(Database& db,
                         DatabaseKind kind,
                         const QString& schema,
                         const QString& tableName,
                         const Cancellation& cancel) {
    const QString qTbl = qualifyName(kind, schema, tableName);
    const QString qId = quoteIdentifier(QStringLiteral("id"), kind);
    const QString qPayload = quoteIdentifier(QStringLiteral("payload"), kind);

    execOrFail(db, QStringLiteral("INSERT INTO %1 (%2, %3) VALUES (10, 'alpha')").arg(qTbl, qId, qPayload), cancel);
    execOrFail(db, QStringLiteral("INSERT INTO %1 (%2, %3) VALUES (40, 'beta')").arg(qTbl, qId, qPayload), cancel);
    execOrFail(db, QStringLiteral("INSERT INTO %1 (%2, %3) VALUES (75, 'gamma')").arg(qTbl, qId, qPayload), cancel);

    const auto sel = db.execute(QStringLiteral("SELECT %1, %2 FROM %3 ORDER BY %1").arg(qId, qPayload, qTbl),
                                {50, 1024 * 1024, 65536}, cancel);
    QVERIFY2(sel.error.isEmpty(), qPrintable(sel.error));
    QCOMPARE(int(sel.rows.size()), 3);
    QCOMPARE(sel.rows.at(1).value(1).toString(), QStringLiteral("beta"));

    execOrFail(db, QStringLiteral("UPDATE %1 SET %2 = 'beta-2' WHERE %3 = 40").arg(qTbl, qPayload, qId), cancel);
    const auto upd = db.execute(QStringLiteral("SELECT %1 FROM %2 WHERE %3 = 40").arg(qPayload, qTbl, qId),
                                {10, 256 * 1024, 4096}, cancel);
    QVERIFY2(upd.error.isEmpty(), qPrintable(upd.error));
    QCOMPARE(int(upd.rows.size()), 1);
    QCOMPARE(upd.rows.at(0).value(0).toString(), QStringLiteral("beta-2"));
}

bool catalogContainsTable(Database& db,
                          const ConnectionProfile& profile,
                          const CatalogNode& tableNode,
                          const Cancellation& cancel) {
    CatalogNode folder;
    folder.kind = QStringLiteral("tables");
    folder.database = tableNode.database;
    folder.schema = tableNode.schema;
    const auto res = loadCatalog(db, profile, folder, cancel);
    if (!res.error.isEmpty())
        return false;
    for (const auto& n : res.nodes) {
        if (n.object.compare(tableNode.object, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

TableDefinition makeBaseTableDef(DatabaseKind kind,
                                 const QString& database,
                                 const QString& schema,
                                 const QString& tableName) {
    TableDefinition d;
    d.node.kind = QStringLiteral("table");
    d.node.database = database;
    d.node.schema = schema;
    d.node.object = d.node.name = tableName;

    TableColumn idCol;
    idCol.name = QStringLiteral("id");
    idCol.type = (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng)
        ? QStringLiteral("INTEGER")
        : QStringLiteral("INT");
    idCol.nullable = false;
    idCol.primaryKey = 1;
    d.columns.append(idCol);

    TableColumn payloadCol;
    payloadCol.name = QStringLiteral("payload");
    payloadCol.type = QStringLiteral("VARCHAR(64)");
    payloadCol.nullable = true;
    d.columns.append(payloadCol);
    return d;
}

QVector<TablePartitionItem> makeRangeLessThanPartitions(bool withComments) {
    TablePartitionItem p1;
    p1.name = QStringLiteral("p1");
    p1.boundKind = PartitionBoundKind::LessThan;
    p1.upperBound = QStringLiteral("30");
    if (withComments)
        p1.comment = QStringLiteral("tier1-p1");

    TablePartitionItem p2;
    p2.name = QStringLiteral("p2");
    p2.boundKind = PartitionBoundKind::LessThan;
    p2.upperBound = QStringLiteral("60");

    TablePartitionItem pMax;
    pMax.name = QStringLiteral("p_max");
    pMax.boundKind = PartitionBoundKind::LessThan;
    pMax.upperBound = QStringLiteral("MAXVALUE");

    return QVector<TablePartitionItem>{p1, p2, pMax};
}

} // namespace

class Tier1LiveGoldenTest final : public QObject {
    Q_OBJECT

private slots:
    void sqliteLocalGoldenPath() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile p;
        p.id = QStringLiteral("tier1-sqlite");
        p.name = QStringLiteral("Tier1 SQLite");
        p.driver = DatabaseKind::SQLite;
        p.database = quesail::test::sqliteFixture(dir.path());
        const auto cancel = cancellation();

        auto db = connectDatabase(p);
        QVERIFY(db != nullptr && db->healthy());

        const QString tblName = uniqueTableName(QStringLiteral("t1_sq_"));
        const auto draft = makeBaseTableDef(DatabaseKind::SQLite, p.database, QStringLiteral("main"), tblName);
        const auto ddl = tableChangeSql(p, TableDefinition{}, draft);
        for (const QString& s : ddl)
            execOrFail(*db, s, cancel);

        QVERIFY(catalogContainsTable(*db, p, draft.node, cancel));
        verifyCrudRoundTrip(*db, DatabaseKind::SQLite, QStringLiteral("main"), tblName, cancel);

        const auto loaded = readTableDefinition(*db, p, draft.node, cancel, true);
        QCOMPARE(int(loaded.columns.size()), 2);
        verifySingleObjectBatchSql(p, draft.node, cancel);
    }

    void mysqlLiveGoldenPath() {
        const auto opt = loadLiveProfile("QUESAIL_LIVE_MYSQL", DatabaseKind::MySQL, 3306, QStringLiteral("root"));
        if (!opt)
            QSKIP("QUESAIL_LIVE_MYSQL_PORT not set");
        const auto p = *opt;
        if (!availableDrivers().contains(p.driver))
            QSKIP("MySQL driver not compiled in this build");
        const auto cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY(db != nullptr && db->healthy());

        const QString dbName = p.database.isEmpty() ? QStringLiteral("test") : p.database;
        const QString tblName = uniqueTableName(QStringLiteral("t1_my_"));
        const auto cleanup = qScopeGuard([&] {
            execBestEffort(*db, QStringLiteral("DROP TABLE IF EXISTS %1").arg(qualifyName(p.driver, dbName, tblName)), cancel);
        });

        auto draft = makeBaseTableDef(p.driver, dbName, dbName, tblName);
        draft.partitionSpec.enabled = true;
        draft.partitionSpec.strategy = PartitionStrategy::Range;
        draft.partitionSpec.keyExpression = QStringLiteral("id");
        draft.partitionSpec.partitions = makeRangeLessThanPartitions(true);

        const auto ddl = tableChangeSql(p, TableDefinition{}, draft);
        for (const QString& s : ddl)
            execOrFail(*db, s, cancel);

        QVERIFY(catalogContainsTable(*db, p, draft.node, cancel));
        CatalogNode partFolder = draft.node;
        partFolder.kind = QStringLiteral("partitions");
        const auto partRes = loadRelationalTablePartitions(*db, p, partFolder, cancel);
        QVERIFY2(partRes.error.isEmpty(), qPrintable(partRes.error));
        QCOMPARE(int(partRes.nodes.size()), 3);
        QCOMPARE(partRes.nodes.at(0).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("id < 30"));
        QCOMPARE(partRes.nodes.at(1).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("30 ≤ id < 60"));
        QCOMPARE(partRes.nodes.at(2).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("id ≥ 60 (MAXVALUE)"));
        QCOMPARE(partRes.nodes.at(0).comment, QStringLiteral("tier1-p1"));

        verifyCrudRoundTrip(*db, p.driver, dbName, tblName, cancel);
        verifySingleObjectBatchSql(p, draft.node, cancel);

        PartitionOpRequest trunc;
        trunc.op = PartitionOpKind::Truncate;
        trunc.schema = dbName;
        trunc.tableName = tblName;
        trunc.partitionName = QStringLiteral("p1");
        QString err;
        const auto truncSql = buildPartitionOpSql(p.driver, trunc, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        for (const QString& s : truncSql)
            execOrFail(*db, s, cancel);
    }

    void postgresLiveGoldenPath() {
        const auto opt = loadLiveProfile("QUESAIL_LIVE_PG", DatabaseKind::PostgreSQL, 5432, QStringLiteral("postgres"), QStringLiteral("postgres"));
        if (!opt)
            QSKIP("QUESAIL_LIVE_PG_PORT not set");
        const auto p = *opt;
        if (!availableDrivers().contains(p.driver))
            QSKIP("PostgreSQL driver not compiled in this build");
        const auto cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY(db != nullptr && db->healthy());

        const QString schema = qEnvironmentVariable("QUESAIL_LIVE_PG_SCHEMA", QStringLiteral("public"));
        const QString tblName = uniqueTableName(QStringLiteral("t1_pg_"));
        const auto cleanup = qScopeGuard([&] {
            execBestEffort(*db, QStringLiteral("DROP TABLE IF EXISTS %1 CASCADE").arg(qualifyName(p.driver, schema, tblName)), cancel);
        });

        auto draft = makeBaseTableDef(p.driver, p.database, schema, tblName);
        draft.partitionSpec.enabled = true;
        draft.partitionSpec.strategy = PartitionStrategy::Range;
        draft.partitionSpec.keyColumns = QStringList{QStringLiteral("id")};

        TablePartitionItem p1;
        p1.name = tblName + QStringLiteral("_p1");
        p1.schema = schema;
        p1.boundKind = PartitionBoundKind::RangeFromTo;
        p1.lowerBound = QStringLiteral("0");
        p1.upperBound = QStringLiteral("50");
        p1.comment = QStringLiteral("tier1-pg-p1");

        TablePartitionItem pDef;
        pDef.name = tblName + QStringLiteral("_def");
        pDef.schema = schema;
        pDef.boundKind = PartitionBoundKind::Default;

        draft.partitionSpec.partitions = QVector<TablePartitionItem>{p1, pDef};
        const auto ddl = tableChangeSql(p, TableDefinition{}, draft);
        for (const QString& s : ddl)
            execOrFail(*db, s, cancel);

        QVERIFY(catalogContainsTable(*db, p, draft.node, cancel));
        CatalogNode partFolder = draft.node;
        partFolder.kind = QStringLiteral("partitions");
        const auto partRes = loadRelationalTablePartitions(*db, p, partFolder, cancel);
        QVERIFY2(partRes.error.isEmpty(), qPrintable(partRes.error));
        QCOMPARE(int(partRes.nodes.size()), 2);
        bool sawComment = false;
        for (const auto& n : partRes.nodes) {
            if (n.name == p1.name) {
                sawComment = (n.comment == QStringLiteral("tier1-pg-p1"));
                QCOMPARE(n.tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("id: [0, 50)"));
            }
        }
        QVERIFY(sawComment);

        verifyCrudRoundTrip(*db, p.driver, schema, tblName, cancel);
        verifySingleObjectBatchSql(p, draft.node, cancel);
    }

    void damengLiveGoldenPath() {
        const auto opt = loadLiveProfile("QUESAIL_LIVE_DAMENG", DatabaseKind::Dameng, 5236, QStringLiteral("SYSDBA"));
        if (!opt)
            QSKIP("QUESAIL_LIVE_DAMENG_PORT not set");
        const auto p = *opt;
        if (!availableDrivers().contains(p.driver))
            QSKIP("Dameng driver not compiled in this build");
        const auto cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY(db != nullptr && db->healthy());

        const QString schema = qEnvironmentVariable("QUESAIL_LIVE_DAMENG_SCHEMA", p.user.toUpper());
        const QString tblName = uniqueTableName(QStringLiteral("t1_dm_"));
        const auto cleanup = qScopeGuard([&] {
            execBestEffort(*db, QStringLiteral("DROP TABLE %1").arg(qualifyName(p.driver, schema, tblName)), cancel);
        });

        auto draft = makeBaseTableDef(p.driver, p.database, schema, tblName);
        draft.partitionSpec.enabled = true;
        draft.partitionSpec.strategy = PartitionStrategy::Range;
        // Intentionally typed unquoted keyExpression to verify Dameng quoting fix live.
        draft.partitionSpec.keyExpression = QStringLiteral("id");
        draft.partitionSpec.partitions = makeRangeLessThanPartitions(false);

        const auto ddl = tableChangeSql(p, TableDefinition{}, draft);
        for (const QString& s : ddl)
            execOrFail(*db, s, cancel);

        QVERIFY(catalogContainsTable(*db, p, draft.node, cancel));
        CatalogNode partFolder = draft.node;
        partFolder.kind = QStringLiteral("partitions");
        const auto partRes = loadRelationalTablePartitions(*db, p, partFolder, cancel);
        QVERIFY2(partRes.error.isEmpty(), qPrintable(partRes.error));
        QCOMPARE(int(partRes.nodes.size()), 3);
        QCOMPARE(partRes.nodes.at(0).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("id < 30"));
        QCOMPARE(partRes.nodes.at(1).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("30 ≤ id < 60"));
        QCOMPARE(partRes.nodes.at(2).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("id ≥ 60 (MAXVALUE)"));

        verifyCrudRoundTrip(*db, p.driver, schema, tblName, cancel);
        verifySingleObjectBatchSql(p, draft.node, cancel);

        PartitionOpRequest trunc;
        trunc.op = PartitionOpKind::Truncate;
        trunc.schema = schema;
        trunc.tableName = tblName;
        trunc.partitionName = QStringLiteral("p1");
        QString err;
        const auto truncSql = buildPartitionOpSql(p.driver, trunc, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        for (QString s : truncSql) {
            if (s.endsWith(QLatin1Char(';')))
                s.chop(1);
            execOrFail(*db, s, cancel);
        }
    }

    void oracleLiveGoldenPath() {
        const auto opt = loadLiveProfile("QUESAIL_LIVE_ORACLE", DatabaseKind::Oracle, 1521);
        if (!opt)
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const auto p = *opt;
        if (!availableDrivers().contains(p.driver))
            QSKIP("Oracle driver not compiled in this build");
        const auto cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY(db != nullptr && db->healthy());

        const QString schema = qEnvironmentVariable("QUESAIL_LIVE_ORACLE_SCHEMA", p.user.toUpper());
        const QString tblName = uniqueTableName(QStringLiteral("t1_ora_"));
        const auto cleanup = qScopeGuard([&] {
            execBestEffort(*db, QStringLiteral("DROP TABLE %1 PURGE").arg(qualifyName(p.driver, schema, tblName)), cancel);
        });

        auto draft = makeBaseTableDef(p.driver, p.database, schema, tblName);
        draft.partitionSpec.enabled = true;
        draft.partitionSpec.strategy = PartitionStrategy::Range;
        draft.partitionSpec.keyExpression = QStringLiteral("id");
        draft.partitionSpec.partitions = makeRangeLessThanPartitions(false);

        const auto ddl = tableChangeSql(p, TableDefinition{}, draft);
        for (const QString& s : ddl)
            execOrFail(*db, s, cancel);

        QVERIFY(catalogContainsTable(*db, p, draft.node, cancel));
        CatalogNode partFolder = draft.node;
        partFolder.kind = QStringLiteral("partitions");
        const auto partRes = loadRelationalTablePartitions(*db, p, partFolder, cancel);
        QVERIFY2(partRes.error.isEmpty(), qPrintable(partRes.error));
        QCOMPARE(int(partRes.nodes.size()), 3);

        verifyCrudRoundTrip(*db, p.driver, schema, tblName, cancel);
        verifySingleObjectBatchSql(p, draft.node, cancel);
    }

    void sqlServerLiveGoldenPath() {
        const auto opt = loadLiveProfile("QUESAIL_LIVE_MSSQL", DatabaseKind::SQLServer, 1433, QStringLiteral("sa"));
        if (!opt)
            QSKIP("QUESAIL_LIVE_MSSQL_PORT not set");
        const auto p = *opt;
        if (!availableDrivers().contains(p.driver))
            QSKIP("SQL Server driver not compiled in this build");
        const auto cancel = cancellation();
        auto db = connectDatabase(p);
        QVERIFY(db != nullptr && db->healthy());

        const QString schema = qEnvironmentVariable("QUESAIL_LIVE_MSSQL_SCHEMA", QStringLiteral("dbo"));
        const QString tblName = uniqueTableName(QStringLiteral("t1_ms_"));
        const auto cleanup = qScopeGuard([&] {
            execBestEffort(*db, QStringLiteral("DROP TABLE %1").arg(qualifyName(p.driver, schema, tblName)), cancel);
        });

        const auto draft = makeBaseTableDef(p.driver, p.database, schema, tblName);
        const auto ddl = tableChangeSql(p, TableDefinition{}, draft);
        for (const QString& s : ddl)
            execOrFail(*db, s, cancel);

        QVERIFY(catalogContainsTable(*db, p, draft.node, cancel));
        verifyCrudRoundTrip(*db, p.driver, schema, tblName, cancel);
        const auto loaded = readTableDefinition(*db, p, draft.node, cancel, true);
        QCOMPARE(int(loaded.columns.size()), 2);
        verifySingleObjectBatchSql(p, draft.node, cancel);
    }
};

QTEST_MAIN(Tier1LiveGoldenTest)
#include "tier1_live_golden_test.moc"
