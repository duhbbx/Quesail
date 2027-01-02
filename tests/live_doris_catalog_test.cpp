// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cancellation.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/olap_designer.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/table_actions.hpp"

#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QTest>
#include <QUuid>
#include <memory>
#include <stdexcept>

using namespace quesail;

namespace {

QString shortTag() {
    return QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
}

std::optional<ConnectionProfile> loadDorisLiveProfile() {
    const auto env = QProcessEnvironment::systemEnvironment();
    const QString portStr = env.value(QStringLiteral("QUESAIL_LIVE_DORIS_PORT")).trimmed();
    if (portStr.isEmpty())
        return std::nullopt;
    bool ok = false;
    const int port = portStr.toInt(&ok);
    if (!ok || port <= 0)
        return std::nullopt;

    ConnectionProfile p;
    p.id = QStringLiteral("live-doris-catalog-") + shortTag();
    p.name = QStringLiteral("Live Doris 4.1");
    p.driver = DatabaseKind::Doris;
    p.host = env.value(QStringLiteral("QUESAIL_LIVE_DORIS_HOST"), QStringLiteral("127.0.0.1")).trimmed();
    p.port = port;
    p.user = env.value(QStringLiteral("QUESAIL_LIVE_DORIS_USER"), QStringLiteral("root")).trimmed();
    p.password = env.value(QStringLiteral("QUESAIL_LIVE_DORIS_PASSWORD"));
    p.tls = false;
    p.credentialSource = p.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::LocalEncrypted;
    return p;
}

QueryResult mustExec(Database &db, const QString &sql) {
    const auto res = db.execute(sql, {200, 1024 * 1024, 65536}, cancellation());
    if (res.cancelled)
        throw std::runtime_error("Query cancelled");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    return res;
}

} // namespace

class LiveDorisCatalogTest final : public QObject {
    Q_OBJECT

private slots:
    void internalAndExternalCatalogLifecycle() {
        const auto profileOpt = loadDorisLiveProfile();
        if (!profileOpt)
            QSKIP("QUESAIL_LIVE_DORIS_PORT not set");
        if (!availableDrivers().contains(DatabaseKind::Doris))
            QSKIP("Doris driver not available in this build");

        const ConnectionProfile base = *profileOpt;
        const QString tag = shortTag();
        const QString internalDb = QStringLiteral("qs_int_") + tag;
        const QString extCat = QStringLiteral("qs_cat_") + tag;
        const QString extDb = QStringLiteral("qs_extdb_") + tag;
        const QString extTbl = QStringLiteral("t_user_") + tag;

        auto db = connectDatabase(base);
        QVERIFY(db && db->healthy());

        const auto cleanup = qScopeGuard([&] {
            try { mustExec(*db, buildOlapDropDatabaseSql(DatabaseKind::Doris, {}, internalDb, true)); } catch (...) {}
            try { mustExec(*db, buildOlapDropDatabaseSql(DatabaseKind::Doris, extCat, extDb, true)); } catch (...) {}
            try { mustExec(*db, buildOlapDropCatalogSql(DatabaseKind::Doris, extCat, true)); } catch (...) {}
        });

        // 1. Internal DB + OLAP table CRUD
        mustExec(*db, buildOlapCreateDatabaseSql(DatabaseKind::Doris, {}, internalDb, true));
        DorisTableSpec intSpec;
        intSpec.database = internalDb;
        intSpec.tableName = QStringLiteral("t_int_") + tag;
        OlapColumnSpec cId;
        cId.name = QStringLiteral("id");
        cId.type = QStringLiteral("BIGINT");
        cId.isKey = true;
        OlapColumnSpec cName;
        cName.name = QStringLiteral("name");
        cName.type = QStringLiteral("VARCHAR(64)");
        cName.nullable = true;
        intSpec.columns = {cId, cName};
        intSpec.buckets = 1;
        intSpec.replicationNum = 1;
        const QString intDdl = buildDorisCreateTableSql(intSpec);
        QVERIFY(!intDdl.isEmpty());
        mustExec(*db, intDdl);

        CatalogNode intTblNode;
        intTblNode.kind = QStringLiteral("table");
        intTblNode.database = internalDb;
        intTblNode.object = intSpec.tableName;
        TableTask intDrop;
        intDrop.node = intTblNode;
        intDrop.action = TableAction::Drop;
        mustExec(*db, tableTaskSql(base, intDrop));
        mustExec(*db, buildOlapDropDatabaseSql(DatabaseKind::Doris, {}, internalDb, true));

        // 2. External Iceberg Catalog (S3/MinIO via env, or local hadoop warehouse fallback)
        const auto env = QProcessEnvironment::systemEnvironment();
        const QString s3Endpoint = env.value(QStringLiteral("QUESAIL_LIVE_MINIO_ENDPOINT")).trimmed();
        OlapCreateCatalogSpec catSpec;
        catSpec.name = extCat;
        catSpec.catalogType = QStringLiteral("iceberg");
        catSpec.ifNotExists = true;
        if (!s3Endpoint.isEmpty()) {
            const QString s3Access = env.value(QStringLiteral("QUESAIL_LIVE_MINIO_USER"), QStringLiteral("minioadmin"));
            const QString s3Secret = env.value(QStringLiteral("QUESAIL_LIVE_MINIO_PASSWORD"), QStringLiteral("minioadmin"));
            const QString s3Region = env.value(QStringLiteral("QUESAIL_LIVE_MINIO_REGION"), QStringLiteral("us-east-1"));
            const QString s3Bucket = env.value(QStringLiteral("QUESAIL_LIVE_MINIO_BUCKET"), QStringLiteral("warehouse"));
            catSpec.properties = {
                {QStringLiteral("type"), QStringLiteral("iceberg")},
                {QStringLiteral("iceberg.catalog.type"), QStringLiteral("hadoop")},
                {QStringLiteral("warehouse"), QStringLiteral("s3://%1/quesail_%2").arg(s3Bucket, tag)},
                {QStringLiteral("s3.endpoint"), s3Endpoint},
                {QStringLiteral("s3.access_key"), s3Access},
                {QStringLiteral("s3.secret_key"), s3Secret},
                {QStringLiteral("s3.region"), s3Region},
                {QStringLiteral("use_path_style"), QStringLiteral("true")},
            };
        } else {
            catSpec.properties = {
                {QStringLiteral("type"), QStringLiteral("iceberg")},
                {QStringLiteral("iceberg.catalog.type"), QStringLiteral("hadoop")},
                {QStringLiteral("warehouse"), QStringLiteral("file:///tmp/quesail_iceberg_%1").arg(tag)},
            };
        }
        const QString createCatSql = buildOlapCreateCatalogSql(DatabaseKind::Doris, catSpec);
        QVERIFY(!createCatSql.isEmpty());
        mustExec(*db, createCatSql);

        // 3. Catalog tree discovery marks default catalog and lists externalCatalogs -> externalCatalog
        ConnectionProfile defaultCatProfile = base;
        defaultCatProfile.database = encodeOlapCatalogDatabase(extCat, {});
        CatalogNode rootConn;
        rootConn.kind = QStringLiteral("connection");
        const CatalogResult connRes = loadCatalog(*db, defaultCatProfile, rootConn, cancellation());
        QVERIFY2(connRes.error.isEmpty(), qPrintable(connRes.error));
        bool sawExtFolder = false;
        for (const auto &n : connRes.nodes)
            if (n.kind == QLatin1String("externalCatalogs"))
                sawExtFolder = true;
        QVERIFY(sawExtFolder);

        CatalogNode extFolder;
        extFolder.kind = QStringLiteral("externalCatalogs");
        const CatalogResult catRes = loadCatalog(*db, defaultCatProfile, extFolder, cancellation());
        QVERIFY2(catRes.error.isEmpty(), qPrintable(catRes.error));
        std::optional<CatalogNode> foundCat;
        for (const auto &n : catRes.nodes) {
            if (n.kind == QLatin1String("externalCatalog") && n.name.compare(extCat, Qt::CaseInsensitive) == 0)
                foundCat = n;
        }
        QVERIFY(foundCat.has_value());
        QVERIFY(foundCat->detail.contains(QStringLiteral("默认")));

        // 4. External DB creation & catalog tree expansion
        mustExec(*db, buildOlapCreateDatabaseSql(DatabaseKind::Doris, extCat, extDb, true));
        const CatalogResult dbListRes = loadCatalog(*db, base, *foundCat, cancellation());
        QVERIFY2(dbListRes.error.isEmpty(), qPrintable(dbListRes.error));
        std::optional<CatalogNode> foundDb;
        for (const auto &n : dbListRes.nodes) {
            if (n.kind == QLatin1String("externalCatalogDb") && n.database == extDb)
                foundDb = n;
        }
        QVERIFY(foundDb.has_value());

        // 5. External 3-part CREATE TABLE & column discovery
        DorisTableSpec extSpec;
        extSpec.catalog = extCat;
        extSpec.database = extDb;
        extSpec.tableName = extTbl;
        OlapColumnSpec eId;
        eId.name = QStringLiteral("id");
        eId.type = QStringLiteral("VARCHAR(50)");
        eId.nullable = false;
        OlapColumnSpec eName;
        eName.name = QStringLiteral("name");
        eName.type = QStringLiteral("VARCHAR(100)");
        eName.nullable = true;
        extSpec.columns = {eId, eName};
        const QString extDdl = buildDorisCreateTableSql(extSpec);
        QVERIFY(extDdl.startsWith(QStringLiteral("CREATE TABLE `%1`.`%2`.`%3`").arg(extCat, extDb, extTbl)));
        mustExec(*db, extDdl);

        const CatalogResult tblListRes = loadCatalog(*db, base, *foundDb, cancellation());
        QVERIFY2(tblListRes.error.isEmpty(), qPrintable(tblListRes.error));
        std::optional<CatalogNode> foundTbl;
        for (const auto &n : tblListRes.nodes) {
            if (n.kind == QLatin1String("externalCatalogTable") && n.object == extTbl)
                foundTbl = n;
        }
        QVERIFY(foundTbl.has_value());
        const CatalogResult colRes = loadCatalog(*db, base, *foundTbl, cancellation());
        QVERIFY2(colRes.error.isEmpty(), qPrintable(colRes.error));
        QCOMPARE(colRes.nodes.size(), 2);

        // 6. Connect directly using scopeDatabase(base, *foundDb) — must NOT throw ERROR 1049 Unknown database!
        const ConnectionProfile scopedProfile = scopeDatabase(base, *foundDb);
        QCOMPARE(scopedProfile.database, encodeOlapCatalogDatabase(extCat, extDb));
        auto extSession = connectDatabase(scopedProfile);
        QVERIFY(extSession && extSession->healthy());

        mustExec(*extSession, QStringLiteral("INSERT INTO %1 VALUES ('u1', 'Alice');").arg(olapName(scopedProfile, *foundTbl)));
        const QueryResult sel = mustExec(*extSession, previewSql(scopedProfile, *foundTbl));
        QCOMPARE(sel.rows.size(), 1);
        QCOMPARE(sel.rows.front().value(0).toString(), QStringLiteral("u1"));
        QCOMPARE(sel.rows.front().value(1).toString(), QStringLiteral("Alice"));

        const QueryResult def = mustExec(*extSession, definitionSql(scopedProfile, *foundTbl));
        QVERIFY(!def.rows.isEmpty());

        // 7. Three-part DROP TABLE, DROP DATABASE, DROP CATALOG
        TableTask extDrop;
        extDrop.node = *foundTbl;
        extDrop.action = TableAction::Drop;
        const QString dropSql = tableTaskSql(base, extDrop);
        QCOMPARE(dropSql, QStringLiteral("DROP TABLE `%1`.`%2`.`%3`").arg(extCat, extDb, extTbl));
        mustExec(*db, dropSql);
        mustExec(*db, buildOlapDropDatabaseSql(DatabaseKind::Doris, extCat, extDb, true));
        mustExec(*db, buildOlapDropCatalogSql(DatabaseKind::Doris, extCat, true));
    }
};

QTEST_MAIN(LiveDorisCatalogTest)
#include "live_doris_catalog_test.moc"
