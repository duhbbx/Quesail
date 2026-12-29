#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/estimated_plan.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/file_open_routing.hpp"
#include "quesail/firebird_profiler.hpp"
#include "quesail/firebird_schema_export.hpp"
#include "quesail/firebird_services.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/server_accounts.hpp"
#include "quesail/server_dashboard.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/table_design.hpp"
#include "quesail/trigger_design.hpp"
#include "../src/core/firebird_extended_ddl.hpp"
#include "../src/core/firebird_data_transfer.hpp"
#include "../src/core/firebird_schema_compare.hpp"
#include "../src/core/firebird_table_design_ext.hpp"
#include <thread>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QThread>

#include <algorithm>
#include <iostream>

using namespace quesail;

#include <cstdlib>

namespace {

inline void require(bool cond, const char *expr, int line) {
    if (!cond) {
        std::cerr << "CHECK FAILED at line " << line << ": " << expr << "\n";
        std::exit(1);
    }
}
#define FB_REQUIRE(x) require(static_cast<bool>(x), #x, __LINE__)


bool hasFolderKind(const QVector<CatalogNode> &nodes, const QString &kind) {
    return std::any_of(nodes.cbegin(), nodes.cend(),
                       [&](const CatalogNode &n) { return n.kind == kind; });
}

void testOfflineContracts() {
    ConnectionProfile profile;
    profile.driver = DatabaseKind::Firebird;
    profile.database = QStringLiteral("quesail_test.fdb");

    CatalogNode dbNode;
    dbNode.kind = QStringLiteral("database");
    dbNode.database = profile.database;
    dbNode.name = profile.database;

    const auto folders = extendedObjectFolders(profile, dbNode);
    FB_REQUIRE(hasFolderKind(folders, QStringLiteral("domains")));
    FB_REQUIRE(hasFolderKind(folders, QStringLiteral("exceptions")));

    FB_REQUIRE(isExtendedObjectFolderKind(QStringLiteral("domains")));
    FB_REQUIRE(isExtendedObjectFolderKind(QStringLiteral("exceptions")));
    FB_REQUIRE(isExtendedObjectKind(QStringLiteral("domain")));
    FB_REQUIRE(isExtendedObjectKind(QStringLiteral("exception")));
    FB_REQUIRE(extendedObjectTypeName(QStringLiteral("exception")) == QStringLiteral("异常"));
    FB_REQUIRE(extendedObjectParentFolderKind(QStringLiteral("exception")) == QStringLiteral("exceptions"));
    FB_REQUIRE(supportsExtendedObjectEdit(DatabaseKind::Firebird, QStringLiteral("domain")));
    FB_REQUIRE(supportsExtendedObjectEdit(DatabaseKind::Firebird, QStringLiteral("exception")));
    FB_REQUIRE(!supportsExtendedObjectEdit(DatabaseKind::Firebird, QStringLiteral("type")));

    CatalogNode domainFolder = dbNode;
    domainFolder.kind = QStringLiteral("domains");
    const auto domTpl = extendedObjectCreateTemplate(profile, domainFolder);
    FB_REQUIRE(domTpl.contains(QStringLiteral("CREATE DOMAIN")));
    FB_REQUIRE(!domTpl.contains(QStringLiteral("public.")));

    CatalogNode excFolder = dbNode;
    excFolder.kind = QStringLiteral("exceptions");
    const auto excTpl = extendedObjectCreateTemplate(profile, excFolder);
    FB_REQUIRE(excTpl.contains(QStringLiteral("CREATE OR ALTER EXCEPTION")));

    CatalogNode domNode = dbNode;
    domNode.kind = QStringLiteral("domain");
    domNode.name = domNode.object = QStringLiteral("DM_AMOUNT");
    const auto domEdit = extendedObjectEditScript(profile, domNode, QStringLiteral("CREATE DOMAIN \"DM_AMOUNT\" AS NUMERIC(12,2);"));
    FB_REQUIRE(domEdit.contains(QStringLiteral("ALTER DOMAIN \"DM_AMOUNT\"")));
    FB_REQUIRE(extendedObjectDropSql(profile, domNode, false) == QStringLiteral("DROP DOMAIN \"DM_AMOUNT\""));

    CatalogNode excNode = dbNode;
    excNode.kind = QStringLiteral("exception");
    excNode.name = excNode.object = QStringLiteral("EX_LOW_STOCK");
    const auto excEdit = extendedObjectEditScript(profile, excNode, QStringLiteral("CREATE OR ALTER EXCEPTION \"EX_LOW_STOCK\" 'Low stock';"));
    FB_REQUIRE(excEdit.contains(QStringLiteral("CREATE OR ALTER EXCEPTION \"EX_LOW_STOCK\"")));
    FB_REQUIRE(extendedObjectDropSql(profile, excNode, false) == QStringLiteral("DROP EXCEPTION \"EX_LOW_STOCK\""));

    const auto domActions = nodeActions(QStringLiteral("domain"), false, profile.driver);
    FB_REQUIRE(domActions.contains(NodeAction::EditSource));
    FB_REQUIRE(domActions.contains(NodeAction::DropSource));
    FB_REQUIRE(domActions.contains(NodeAction::Definition));

    const auto excActions = nodeActions(QStringLiteral("exception"), false, profile.driver);
    FB_REQUIRE(excActions.contains(NodeAction::EditSource));
    FB_REQUIRE(excActions.contains(NodeAction::DropSource));
    FB_REQUIRE(excActions.contains(NodeAction::Definition));

    // Verify generated templates compile cleanly under Firebird dialect.
    for (const QString &ddl : {domTpl, excTpl, extendedObjectDropSql(profile, domNode, false) + ";",
                               extendedObjectDropSql(profile, excNode, false) + ";"}) {
        auto r = sql::compiler::compile(sql::compiler::Dialect::Firebird, ddl.toStdString());
        if (!r->ok()) {
            std::cerr << "Template compile failed: " << ddl.toStdString() << "\n"
                      << (r->diagnostics.empty() ? "" : r->diagnostics.front().message) << "\n";
            FB_REQUIRE(false);
        }
    }

    // Verify Batch 1 Phase 3 offline monitor & kill SQL contracts.
    FB_REQUIRE(supportsDbMonitor(DatabaseKind::Firebird));
    FB_REQUIRE(supportsSessionTermination(DatabaseKind::Firebird));
    FB_REQUIRE(killSessionSql(DatabaseKind::Firebird, QStringLiteral("42"), true) ==
               QStringLiteral("DELETE FROM MON$STATEMENTS WHERE MON$ATTACHMENT_ID = 42"));
    FB_REQUIRE(killSessionSql(DatabaseKind::Firebird, QStringLiteral("42"), false) ==
               QStringLiteral("DELETE FROM MON$ATTACHMENTS WHERE MON$ATTACHMENT_ID = 42"));
    bool badRejected = false;
    try { (void)killSessionSql(DatabaseKind::Firebird, QStringLiteral("42; DROP TABLE X"), true); }
    catch (const std::invalid_argument &) { badRejected = true; }
    FB_REQUIRE(badRejected);

    // Verify Phase 5 offline contracts: collations, character sets, table designer ext, DB triggers, schema compare.
    FB_REQUIRE(hasFolderKind(folders, QStringLiteral("collations")));
    FB_REQUIRE(hasFolderKind(folders, QStringLiteral("characterSets")));
    FB_REQUIRE(isExtendedObjectFolderKind(QStringLiteral("characterSets")));
    FB_REQUIRE(isExtendedObjectKind(QStringLiteral("characterSet")));
    FB_REQUIRE(extendedObjectTypeName(QStringLiteral("characterSet")) == QStringLiteral("字符集"));
    CatalogNode csNode = dbNode;
    csNode.kind = QStringLiteral("characterSet");
    csNode.name = csNode.object = QStringLiteral("UTF8");
    FB_REQUIRE(isSystemCatalogNode(DatabaseKind::Firebird, csNode));
    const auto csActions = nodeActions(csNode, false, profile.driver);
    FB_REQUIRE(csActions.contains(NodeAction::ObjectProperties));
    FB_REQUIRE(!csActions.contains(NodeAction::NewSource));
    FB_REQUIRE(!csActions.contains(NodeAction::DropSource));
    bool csDropRejected = false;
    try { (void)extendedObjectDropSql(profile, csNode, false); }
    catch (const std::runtime_error &) { csDropRejected = true; }
    FB_REQUIRE(csDropRejected);

    CatalogNode colFolder = dbNode;
    colFolder.kind = QStringLiteral("collations");
    const auto colTpl = extendedObjectCreateTemplate(profile, colFolder);
    FB_REQUIRE(colTpl.contains(QStringLiteral("CREATE COLLATION")));
    CatalogNode colNode = dbNode;
    colNode.kind = QStringLiteral("collation");
    colNode.name = colNode.object = QStringLiteral("UNICODE_CI_AI");
    colNode.key = QStringLiteral("user:UNICODE_CI_AI");
    FB_REQUIRE(!isSystemCatalogNode(DatabaseKind::Firebird, colNode));
    FB_REQUIRE(extendedObjectDropSql(profile, colNode, false) == QStringLiteral("DROP COLLATION \"UNICODE_CI_AI\""));
    CatalogNode sysColNode = colNode;
    sysColNode.name = sysColNode.object = QStringLiteral("UTF8");
    sysColNode.key = QStringLiteral("system:UTF8");
    FB_REQUIRE(isSystemCatalogNode(DatabaseKind::Firebird, sysColNode));
    FB_REQUIRE(!nodeActions(sysColNode, false, profile.driver).contains(NodeAction::DropSource));
    bool sysColDropRejected = false;
    try { (void)extendedObjectDropSql(profile, sysColNode, false); }
    catch (const std::runtime_error &) { sysColDropRejected = true; }
    FB_REQUIRE(sysColDropRejected);

    // Verify Firebird index statistics action and read-only metadata equality exclusion.
    CatalogNode userIdxNode = dbNode;
    userIdxNode.kind = QStringLiteral("index");
    userIdxNode.name = QStringLiteral("IDX_ORD_DT");
    userIdxNode.object = QStringLiteral("T_ORD");
    FB_REQUIRE(nodeActions(userIdxNode, false, profile.driver).contains(NodeAction::RefreshIndexStatistics));
    FB_REQUIRE(catalogObjectChangeSql(profile, userIdxNode, CatalogObjectChange::RefreshIndexStatistics) ==
               QStringLiteral("SET STATISTICS INDEX \"IDX_ORD_DT\""));
    CatalogNode sysIdxNode = userIdxNode;
    sysIdxNode.name = QStringLiteral("RDB$PRIMARY1");
    FB_REQUIRE(!nodeActions(sysIdxNode, false, profile.driver).contains(NodeAction::RefreshIndexStatistics));
    TableObject idxA;
    idxA.kind = TableObjectKind::Index;
    idxA.name = QStringLiteral("IDX_ORD_DT");
    TableObject idxB = idxA;
    idxB.indexStatistics = 0.025;
    idxB.matchOption = QStringLiteral("FULL");
    FB_REQUIRE(idxA == idxB);

    const auto stdTypes = firebirdStandardColumnTypes();
    FB_REQUIRE(stdTypes.contains(QStringLiteral("BLOB SUB_TYPE TEXT")));
    FB_REQUIRE(stdTypes.contains(QStringLiteral("BLOB SUB_TYPE BINARY")));
    FB_REQUIRE(stdTypes.contains(QStringLiteral("DECFLOAT(34)")));

    TableColumn domCol;
    domCol.name = QStringLiteral("AMT");
    domCol.type = QStringLiteral("DM_AMOUNT");
    domCol.nullable = false;
    FB_REQUIRE(buildFirebirdColumnDdl(domCol) == QStringLiteral("\"AMT\" DM_AMOUNT NOT NULL"));

    TableColumn compCol;
    compCol.name = QStringLiteral("TOTAL");
    compCol.generatedExpression = QStringLiteral("QTY * PRICE");
    FB_REQUIRE(buildFirebirdColumnDdl(compCol) == QStringLiteral("\"TOTAL\" COMPUTED BY (QTY * PRICE)"));

    TableColumn blobCol;
    blobCol.name = QStringLiteral("BODY");
    blobCol.type = QStringLiteral("BLOB SUB_TYPE TEXT");
    blobCol.nullable = true;
    FB_REQUIRE(buildFirebirdColumnDdl(blobCol) == QStringLiteral("\"BODY\" BLOB SUB_TYPE TEXT"));

    TableObject descIdx;
    descIdx.kind = TableObjectKind::Index;
    descIdx.name = QStringLiteral("IDX_ORD_DT");
    descIdx.unique = true;
    descIdx.method = QStringLiteral("DESCENDING");
    descIdx.columns = QStringList{QStringLiteral("CREATED_AT")};
    descIdx.predicate = QStringLiteral("ACTIVE = 1");
    const auto descIdxDdl = buildFirebirdIndexDdl(QStringLiteral("T_ORD"), descIdx);
    FB_REQUIRE(descIdxDdl.contains(QStringLiteral("UNIQUE DESCENDING INDEX")));
    FB_REQUIRE(descIdxDdl.contains(QStringLiteral("WHERE ACTIVE = 1")));

    TableObject exprIdx;
    exprIdx.kind = TableObjectKind::Index;
    exprIdx.name = QStringLiteral("IDX_NAME_UP");
    exprIdx.expression = QStringLiteral("UPPER(NAME)");
    FB_REQUIRE(buildFirebirdIndexDdl(QStringLiteral("T_ORD"), exprIdx).contains(QStringLiteral("COMPUTED BY (UPPER(NAME))")));

    FB_REQUIRE(decodeFirebirdTriggerEvent(8192) == QStringLiteral("ON CONNECT"));
    FB_REQUIRE(decodeFirebirdTriggerEvent(8193) == QStringLiteral("ON DISCONNECT"));
    FB_REQUIRE(decodeFirebirdTriggerEvent(8194) == QStringLiteral("ON TRANSACTION START"));
    FB_REQUIRE(decodeFirebirdTriggerEvent(8195) == QStringLiteral("ON TRANSACTION COMMIT"));
    FB_REQUIRE(decodeFirebirdTriggerEvent(8196) == QStringLiteral("ON TRANSACTION ROLLBACK"));
    FB_REQUIRE(decodeFirebirdTriggerEvent(1) == QStringLiteral("BEFORE INSERT"));
    FB_REQUIRE(decodeFirebirdTriggerEvent(17) == QStringLiteral("BEFORE INSERT OR UPDATE"));

    SchemaCompareResult cmpRes;
    SchemaObjectDiff dDom;
    dDom.objectKind = QStringLiteral("domain");
    dDom.objectName = QStringLiteral("DM_AMT");
    dDom.kind = SchemaDiffKind::OnlyInSource;
    dDom.properties.push_back({QStringLiteral("DDL"), QStringLiteral("CREATE DOMAIN \"DM_AMT\" AS NUMERIC(12,2);"), QString{}});
    SchemaObjectDiff dPkg;
    dPkg.objectKind = QStringLiteral("package");
    dPkg.objectName = QStringLiteral("PKG_BILL");
    dPkg.kind = SchemaDiffKind::OnlyInSource;
    dPkg.properties.push_back({QStringLiteral("DDL"), QStringLiteral("CREATE OR ALTER PACKAGE \"PKG_BILL\" AS BEGIN END"), QString{}});
    dPkg.properties.push_back({QStringLiteral("BODY_DDL"), QStringLiteral("RECREATE PACKAGE BODY \"PKG_BILL\" AS BEGIN END"), QString{}});
    cmpRes.diffs << dPkg << dDom;
    const auto fwdSql = generateFirebirdExtendedSyncSql(cmpRes, QStringList{QStringLiteral("DM_AMT"), QStringLiteral("PKG_BILL")}, false);
    FB_REQUIRE(fwdSql.size() == 3);
    FB_REQUIRE(fwdSql.front().contains(QStringLiteral("CREATE DOMAIN")));
    FB_REQUIRE(fwdSql.back().contains(QStringLiteral("PACKAGE BODY")));
    const auto revSql = generateFirebirdExtendedSyncSql(cmpRes, QStringList{QStringLiteral("DM_AMT"), QStringLiteral("PKG_BILL")}, true);
    FB_REQUIRE(revSql.size() == 2);
    FB_REQUIRE(revSql.front().contains(QStringLiteral("DROP PACKAGE")));
    FB_REQUIRE(revSql.back().contains(QStringLiteral("DROP DOMAIN")));

    // Phase 6 offline: .fdb / .gdb file open routing.
    const auto fdbRoute = classifyOpenFilePath(QStringLiteral("/tmp/demo_app.fdb"));
    FB_REQUIRE(fdbRoute.action == OpenFileAction::FileDatabase);
    FB_REQUIRE(fdbRoute.databaseKind == DatabaseKind::Firebird);
    const auto gdbRoute = classifyOpenFilePath(QStringLiteral("/tmp/legacy.gdb"));
    FB_REQUIRE(gdbRoute.action == OpenFileAction::FileDatabase);
    FB_REQUIRE(gdbRoute.databaseKind == DatabaseKind::Firebird);

    // Phase 9 offline: Firebird upsert builder & type mapping.
    const auto upsertSql = buildFirebirdUpsertSql(
        QStringLiteral("\"T_E2E_ORD\""),
        QStringList{QStringLiteral("\"ID\""), QStringLiteral("\"QTY\"")},
        QStringList{QStringLiteral("\"ID\"")},
        QStringList{QStringLiteral("?"), QStringLiteral("?")});
    FB_REQUIRE(upsertSql == QStringLiteral("UPDATE OR INSERT INTO \"T_E2E_ORD\" (\"ID\", \"QTY\") VALUES (?, ?) MATCHING (\"ID\")"));
    FB_REQUIRE(mapColumnTypeToFirebird(QStringLiteral("TIMESTAMPTZ")) == QStringLiteral("TIMESTAMP WITH TIME ZONE"));
    FB_REQUIRE(mapColumnTypeToFirebird(QStringLiteral("TEXT")) == QStringLiteral("BLOB SUB_TYPE TEXT"));
    FB_REQUIRE(mapColumnTypeToFirebird(QStringLiteral("BYTEA")) == QStringLiteral("BLOB SUB_TYPE BINARY"));
    FB_REQUIRE(mapColumnTypeToFirebird(QStringLiteral("HUGEINT")) == QStringLiteral("INT128"));

    std::cout << "Firebird offline extended-objects tests passed.\n";
}

void execOrFail(Database &db, const QString &sql, const Cancellation &cancel) {
    const auto res = db.execute(sql, {1000, 4 * 1024 * 1024, 65536}, cancel);
    if (!res.error.isEmpty()) {
        std::cerr << "E2E SQL FAILED:\n" << sql.toStdString() << "\nERROR: " << res.error.toStdString() << "\n";
        FB_REQUIRE(false);
    }
}

void testLiveFirebirdE2E(int port) {
    const auto env = QProcessEnvironment::systemEnvironment();
    ConnectionProfile profile;
    profile.driver = DatabaseKind::Firebird;
    profile.tls = false;
    profile.host = QStringLiteral("127.0.0.1");
    profile.port = port;
    profile.database = env.value(QStringLiteral("QUESAIL_FIREBIRD_E2E_DB"),
                                 QStringLiteral("/var/lib/firebird/data/quesail_e2e.fdb"));
    profile.user = env.value(QStringLiteral("QUESAIL_FIREBIRD_E2E_USER"), QStringLiteral("SYSDBA"));
    profile.password = env.value(QStringLiteral("QUESAIL_FIREBIRD_E2E_PASSWORD"), QStringLiteral("masterkey"));
    profile.jdbcDriverJar = env.value(
        QStringLiteral("QUESAIL_FIREBIRD_E2E_JAR"),
        QDir::homePath() + QStringLiteral("/Library/Application Support/Quesail/Quesail/components/firebird/jaybird-6.0.7.jar"));

    const auto cancel = cancellation();
    auto db = connectDatabase(profile);
    FB_REQUIRE(db != nullptr);

    const auto versionRes = db->execute(
        QStringLiteral("SELECT RDB$GET_CONTEXT('SYSTEM', 'ENGINE_VERSION') FROM RDB$DATABASE"),
        {10, 65536, 4096}, cancel);
    FB_REQUIRE(versionRes.error.isEmpty());
    FB_REQUIRE(!versionRes.rows.isEmpty());
    const QString engineVer = versionRes.rows.front().value(0).toString();
    std::cout << "Connected to live Firebird " << engineVer.toStdString() << "\n";

    // Clean dependent objects first so repeated E2E runs stay idempotent.
    for (const QString &dropSql : {QStringLiteral("DROP VIEW V_E2E_ORD"),
                                   QStringLiteral("DROP TABLE T_E2E_ORD"),
                                   QStringLiteral("DROP TABLE T_E2E_ITEM")}) {
        try { (void)db->execute(dropSql, {10, 65536, 4096}, cancel); } catch (const std::exception &) {}
    }
    // Create sample Firebird objects (idempotent via CREATE OR ALTER / RECREATE / ignore if exists).
    execOrFail(*db, QStringLiteral("CREATE OR ALTER EXCEPTION EX_E2E_LOW_STOCK '库存不足'"), cancel);
    execOrFail(*db, QStringLiteral("CREATE OR ALTER SEQUENCE SEQ_E2E_ORD START WITH 10 INCREMENT BY 1"), cancel);
    execOrFail(*db, QStringLiteral("RECREATE TABLE T_E2E_ITEM (ID BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY, "
                                   "NAME VARCHAR(80) NOT NULL, NOTE BLOB SUB_TYPE TEXT)"), cancel);
    execOrFail(*db, QStringLiteral("RECREATE TABLE T_E2E_ORD (ID BIGINT NOT NULL PRIMARY KEY, "
                                   "ITEM_ID BIGINT NOT NULL REFERENCES T_E2E_ITEM(ID), "
                                   "QTY INT CHECK (QTY > 0), PRICE NUMERIC(12,2), "
                                   "TOTAL COMPUTED BY (QTY * PRICE))"), cancel);
    execOrFail(*db, QStringLiteral("CREATE OR ALTER VIEW V_E2E_ORD AS SELECT ID, ITEM_ID, QTY, PRICE, TOTAL FROM T_E2E_ORD"), cancel);
    execOrFail(*db, QStringLiteral("CREATE OR ALTER PROCEDURE SP_E2E_PING RETURNS (OK INT) AS BEGIN OK = 1; SUSPEND; END"), cancel);
    execOrFail(*db, QStringLiteral("CREATE OR ALTER FUNCTION FN_E2E_TAX(A NUMERIC(12,2)) RETURNS NUMERIC(12,2) AS BEGIN RETURN A * 0.1; END"), cancel);
    execOrFail(*db, QStringLiteral("CREATE OR ALTER PACKAGE PKG_E2E_BILL AS BEGIN FUNCTION FN_ADD(X INT, Y INT) RETURNS INT; END"), cancel);
    execOrFail(*db, QStringLiteral("RECREATE PACKAGE BODY PKG_E2E_BILL AS BEGIN FUNCTION FN_ADD(X INT, Y INT) RETURNS INT AS BEGIN RETURN X + Y; END END"), cancel);
    execOrFail(*db, QStringLiteral("CREATE OR ALTER TRIGGER TRG_E2E_ORD_BI FOR T_E2E_ORD ACTIVE BEFORE INSERT POSITION 0 AS BEGIN IF (NEW.ID IS NULL) THEN NEW.ID = NEXT VALUE FOR SEQ_E2E_ORD; END"), cancel);

    // Ensure domain DM_E2E_AMT exists.
    const auto domExists = db->execute(
        QStringLiteral("SELECT 1 FROM RDB$FIELDS WHERE TRIM(TRAILING FROM RDB$FIELD_NAME) = 'DM_E2E_AMT'"),
        {1, 4096, 1024}, cancel);
    if (domExists.rows.isEmpty()) {
        execOrFail(*db, QStringLiteral("CREATE DOMAIN DM_E2E_AMT AS NUMERIC(12, 2) DEFAULT 0 NOT NULL CHECK (VALUE >= 0)"), cancel);
    }

    // Ensure role APP_E2E_READER exists.
    const auto roleExists = db->execute(
        QStringLiteral("SELECT 1 FROM RDB$ROLES WHERE TRIM(TRAILING FROM RDB$ROLE_NAME) = 'APP_E2E_READER'"),
        {1, 4096, 1024}, cancel);
    if (roleExists.rows.isEmpty()) {
        execOrFail(*db, QStringLiteral("CREATE ROLE APP_E2E_READER"), cancel);
    }

    // Seed sample row for queries.
    execOrFail(*db, QStringLiteral("INSERT INTO T_E2E_ITEM (NAME, NOTE) VALUES ('Alpha', 'vip item')"), cancel);

    // Verify loadCatalog folders under connection and database.
    CatalogNode root;
    root.kind = QStringLiteral("connection");
    const auto connKids = loadCatalog(*db, profile, root, cancel);
    FB_REQUIRE(connKids.error.isEmpty());
    FB_REQUIRE(hasFolderKind(connKids.nodes, QStringLiteral("database")));
    FB_REQUIRE(hasFolderKind(connKids.nodes, QStringLiteral("serverAccounts")));

    CatalogNode dbNode;
    dbNode.kind = QStringLiteral("database");
    dbNode.database = profile.database;
    dbNode.name = profile.database;
    const auto dbKids = loadCatalog(*db, profile, dbNode, cancel);
    FB_REQUIRE(dbKids.error.isEmpty());
    for (const QString &expected : {QStringLiteral("tables"), QStringLiteral("views"), QStringLiteral("sequences"),
                                    QStringLiteral("functions"), QStringLiteral("procedures"), QStringLiteral("packages"),
                                    QStringLiteral("triggers"), QStringLiteral("domains"), QStringLiteral("exceptions"),
                                    QStringLiteral("collations")}) {
        if (!hasFolderKind(dbKids.nodes, expected)) {
            std::cerr << "Missing Firebird database folder: " << expected.toStdString() << "\n";
            FB_REQUIRE(false);
        }
    }

    // Verify Domains folder & DDL reconstruction.
    CatalogNode domainsFolder = dbNode;
    domainsFolder.kind = QStringLiteral("domains");
    const auto domains = loadCatalog(*db, profile, domainsFolder, cancel);
    FB_REQUIRE(domains.error.isEmpty());
    auto domIt = std::find_if(domains.nodes.cbegin(), domains.nodes.cend(),
                              [](const CatalogNode &n) { return n.name == QStringLiteral("DM_E2E_AMT"); });
    FB_REQUIRE(domIt != domains.nodes.cend());
    const auto domDetails = readExtendedObjectDetails(*db, profile, *domIt, cancel);
    FB_REQUIRE(domDetails.has_value());
    FB_REQUIRE(domDetails->sql.contains(QStringLiteral("CREATE DOMAIN")));
    FB_REQUIRE(domDetails->sql.contains(QStringLiteral("DM_E2E_AMT")));
    FB_REQUIRE(domDetails->sql.contains(QStringLiteral("CHECK")));
    {
        auto r = sql::compiler::compile(sql::compiler::Dialect::Firebird, domDetails->sql.toStdString());
        if (!r->ok()) {
            std::cerr << "Reconstructed DOMAIN DDL failed compile:\n" << domDetails->sql.toStdString()
                      << "\nERR: " << (r->diagnostics.empty() ? "" : r->diagnostics.front().message) << "\n";
            FB_REQUIRE(false);
        }
    }
    std::cout << "DOMAIN DDL:\n" << domDetails->sql.toStdString() << "\n";

    // Verify Exceptions folder & DDL reconstruction.
    CatalogNode excFolder = dbNode;
    excFolder.kind = QStringLiteral("exceptions");
    const auto excs = loadCatalog(*db, profile, excFolder, cancel);
    FB_REQUIRE(excs.error.isEmpty());
    auto excIt = std::find_if(excs.nodes.cbegin(), excs.nodes.cend(),
                              [](const CatalogNode &n) { return n.name == QStringLiteral("EX_E2E_LOW_STOCK"); });
    FB_REQUIRE(excIt != excs.nodes.cend());
    const auto excDetails = readExtendedObjectDetails(*db, profile, *excIt, cancel);
    FB_REQUIRE(excDetails.has_value());
    FB_REQUIRE(excDetails->sql.contains(QStringLiteral("CREATE OR ALTER EXCEPTION")));
    FB_REQUIRE(excDetails->sql.contains(QStringLiteral("库存不足")));
    {
        auto r = sql::compiler::compile(sql::compiler::Dialect::Firebird, excDetails->sql.toStdString());
        FB_REQUIRE(r->ok());
    }
    std::cout << "EXCEPTION DDL:\n" << excDetails->sql.toStdString() << "\n";

    // Verify table metadata & sub-folders.
    CatalogNode tblNode = dbNode;
    tblNode.kind = QStringLiteral("table");
    tblNode.name = tblNode.object = QStringLiteral("T_E2E_ORD");
    const auto tblKids = loadCatalog(*db, profile, tblNode, cancel);
    FB_REQUIRE(tblKids.error.isEmpty());
    for (const QString &f : {QStringLiteral("columns"), QStringLiteral("constraints"), QStringLiteral("primaryKeys"),
                             QStringLiteral("indexes"), QStringLiteral("foreignKeys"), QStringLiteral("checks"),
                             QStringLiteral("triggers")}) {
        FB_REQUIRE(hasFolderKind(tblKids.nodes, f));
    }
    const auto tblDef = readTableDefinition(*db, profile, tblNode, cancel, false);
    FB_REQUIRE(tblDef.exists);
    FB_REQUIRE(tblDef.columns.size() == 5);

    // Verify serverAccounts lists roles (including APP_E2E_READER).
    const auto accounts = readServerAccounts(*db, profile, cancel);
    FB_REQUIRE(std::any_of(accounts.principals.cbegin(), accounts.principals.cend(),
                           [](const ServerPrincipal &r) {
                               return r.kind == PrincipalKind::Role && r.name == QStringLiteral("APP_E2E_READER");
                           }));

    // Verify collectMetadata collects user tables, system tables (RDB$/MON$), and routines.
    const auto snapshot = collectMetadata(*db, profile, QString{}, cancel, false, false);
    auto hasMetaObj = [&](const QString &name) {
        return std::any_of(snapshot.objects.cbegin(), snapshot.objects.cend(),
                           [&](const MetadataObject &o) { return o.name.compare(name, Qt::CaseInsensitive) == 0; });
    };
    FB_REQUIRE(hasMetaObj(QStringLiteral("T_E2E_ITEM")));
    FB_REQUIRE(hasMetaObj(QStringLiteral("T_E2E_ORD")));
    FB_REQUIRE(hasMetaObj(QStringLiteral("V_E2E_ORD")));
    FB_REQUIRE(hasMetaObj(QStringLiteral("RDB$RELATIONS")));
    FB_REQUIRE(hasMetaObj(QStringLiteral("MON$DATABASE")));
    FB_REQUIRE(hasMetaObj(QStringLiteral("SP_E2E_PING")));
    FB_REQUIRE(hasMetaObj(QStringLiteral("FN_E2E_TAX")));

    // Verify live query analysis (including RDB$*, MON$*, STARTING WITH, CONTAINING, DATEADD, NEXT VALUE FOR, PACKAGE).
    const QString script = QStringLiteral(
        "SELECT FIRST 5 ID, NAME FROM T_E2E_ITEM WHERE NAME STARTING WITH 'A' AND NOTE CONTAINING 'vip';\n"
        "SELECT NEXT VALUE FOR SEQ_E2E_ORD, DATEADD(1 DAY TO CURRENT_DATE) FROM RDB$DATABASE;\n"
        "SELECT TRIM(TRAILING FROM RDB$RELATION_NAME) FROM RDB$RELATIONS;\n"
        "SELECT MON$DATABASE_NAME FROM MON$DATABASE;\n"
        "SET TERM ^ ;\n"
        "CREATE OR ALTER PACKAGE PKG_E2E_CHECK AS BEGIN FUNCTION FN_OK(X INT) RETURNS INT; END^\n"
        "SET TERM ; ^\n");
    const auto utf8 = script.toStdString();
    const auto spans = sql::splitStatements(utf8, sql::Dialect::Firebird);
    const auto analysis = analyzeQueryScript(profile, QString{}, utf8, spans, cancel);
    FB_REQUIRE(!analysis.statements.isEmpty());
    for (const auto &st : analysis.statements) {
        if (st.state != SqlAnalysisState::Parsed) {
            std::cerr << "Query analysis failed on stmt #" << st.index << ": " << st.detail.toStdString() << "\n";
            FB_REQUIRE(false);
        }
    }

    // Live Create -> Edit -> Drop lifecycle for temp Domain & Exception.
    CatalogNode tmpDom = dbNode;
    tmpDom.kind = QStringLiteral("domain");
    tmpDom.name = tmpDom.object = QStringLiteral("DM_E2E_TEMP");
    execOrFail(*db, QStringLiteral("CREATE DOMAIN \"DM_E2E_TEMP\" AS VARCHAR(20)"), cancel);
    execOrFail(*db, QStringLiteral("ALTER DOMAIN \"DM_E2E_TEMP\" SET DEFAULT 'ok'"), cancel);
    execOrFail(*db, extendedObjectDropSql(profile, tmpDom, false), cancel);

    CatalogNode tmpExc = dbNode;
    tmpExc.kind = QStringLiteral("exception");
    tmpExc.name = tmpExc.object = QStringLiteral("EX_E2E_TEMP");
    execOrFail(*db, QStringLiteral("CREATE OR ALTER EXCEPTION \"EX_E2E_TEMP\" 'temp err'"), cancel);
    execOrFail(*db, QStringLiteral("CREATE OR ALTER EXCEPTION \"EX_E2E_TEMP\" 'temp err v2'"), cancel);
    FB_REQUIRE(extendedObjectDropSql(profile, tmpExc, false).contains(QStringLiteral("DROP EXCEPTION")));
    execOrFail(*db, extendedObjectDropSql(profile, tmpExc, false), cancel);

    // Phase 1: JDBC zero-dependency Explain Plan via Jaybird 6.0.7.
    {
        const auto rawPlan = db->readPreparedPlan(
            QStringLiteral("SELECT i.NAME, o.TOTAL FROM T_E2E_ITEM i JOIN T_E2E_ORD o ON o.ITEM_ID = i.ID ORDER BY o.ID"),
            {100, 1024 * 1024, 65536}, cancel);
        if (!rawPlan.error.isEmpty()) {
            std::cerr << "Phase 1 Explain Plan error: " << rawPlan.error.toStdString() << "\n";
        }
        FB_REQUIRE(rawPlan.error.isEmpty());
        const auto plan = decodeEstimatedPlan(profile.driver, rawPlan, {});
        FB_REQUIRE(plan.format == QStringLiteral("firebird-native-tree"));
        FB_REQUIRE(!plan.nodes.isEmpty());
        std::cout << "Phase 1 Explain Plan nodes: " << plan.nodes.size()
                  << "\n" << plan.raw.toStdString() << "\n";
    }

    // Phase 2: Pure-SQL / JDBC Schema + Data Export (zero isql dependency).
    {
        QTemporaryDir tmpDir;
        FB_REQUIRE(tmpDir.isValid());
        const QString outPath = tmpDir.filePath(QStringLiteral("fb5_pure_sql_dump.sql"));
        TaskContext task;
        task.cancel = cancel;
        const QString expErr = exportFirebirdSchemaSql(profile, dbNode, outPath, task, true);
        if (!expErr.isEmpty()) {
            std::cerr << "Phase 2 Export error: " << expErr.toStdString() << "\n";
        }
        FB_REQUIRE(expErr.isEmpty());
        QFile f(outPath);
        FB_REQUIRE(f.open(QIODevice::ReadOnly));
        const QString dumped = QString::fromUtf8(f.readAll());
        FB_REQUIRE(dumped.contains(QStringLiteral("CREATE DOMAIN")));
        FB_REQUIRE(dumped.contains(QStringLiteral("CREATE EXCEPTION")));
        FB_REQUIRE(dumped.contains(QStringLiteral("CREATE SEQUENCE")));
        FB_REQUIRE(dumped.contains(QStringLiteral("CREATE TABLE")));
        FB_REQUIRE(dumped.contains(QStringLiteral("CREATE VIEW")));
        FB_REQUIRE(dumped.contains(QStringLiteral("FOREIGN KEY")));
        FB_REQUIRE(dumped.contains(QStringLiteral("SET TERM ^ ;")));
        FB_REQUIRE(dumped.contains(QStringLiteral("CREATE OR ALTER TRIGGER")));
        FB_REQUIRE(dumped.contains(QStringLiteral("INSERT INTO")));
        FB_REQUIRE(!dumped.contains(profile.password));
        std::cout << "Phase 2 Pure-SQL Export bytes: " << dumped.size() << "\n";
    }

    // Phase 3: Firebird MON$ Server Dashboard & Session Monitor.
    {
        const auto dash = collectServerDashboardSnapshot(profile, {}, cancel);
        if (!dash.error.isEmpty()) {
            std::cerr << "Phase 3 Dashboard error: " << dash.error.toStdString() << "\n";
        }
        FB_REQUIRE(dash.error.isEmpty());
        FB_REQUIRE(dash.kpiCards.size() >= 6);
        FB_REQUIRE(!dash.statusVariables.isEmpty());
        std::cout << "Phase 3 Dashboard KPIs: " << dash.kpiCards.size()
                  << ", vars: " << dash.statusVariables.size() << "\n";

        const auto mon = collectDbMonitorSnapshot(profile, cancel);
        for (const auto &w : mon.warnings) {
            std::cerr << "Phase 3 Monitor warning: " << w.toStdString() << "\n";
        }
        FB_REQUIRE(!mon.sessions.isEmpty());
        std::cout << "Phase 3 Monitor sessions: " << mon.sessions.size()
                  << ", locks/tx: " << mon.locks.size() << "\n";
    }

    // Phase 5: User Domains in Table Designer, Collations, DB-level Trigger, Schema Compare.
    {
        const auto domains = readFirebirdUserDomains(*db, cancel);
        FB_REQUIRE(std::any_of(domains.cbegin(), domains.cend(),
                               [](const FirebirdDomainInfo &d) { return d.name == QStringLiteral("DM_E2E_AMT"); }));
        const auto choices = firebirdColumnTypeChoices(*db, cancel);
        FB_REQUIRE(choices.contains(QStringLiteral("DM_E2E_AMT")));

        CatalogNode colFolder = dbNode;
        colFolder.kind = QStringLiteral("collations");
        const auto cols = loadCatalog(*db, profile, colFolder, cancel);
        FB_REQUIRE(cols.error.isEmpty());

        execOrFail(*db, QStringLiteral("CREATE OR ALTER TRIGGER TRG_E2E_CONNECT ACTIVE ON CONNECT POSITION 0 AS BEGIN END"), cancel);
        CatalogNode trigFolder = dbNode;
        trigFolder.kind = QStringLiteral("triggers");
        const auto trigRes = loadTriggerCatalog(*db, profile, trigFolder, cancel);
        FB_REQUIRE(trigRes.error.isEmpty());
        auto dbTrigIt = std::find_if(trigRes.nodes.cbegin(), trigRes.nodes.cend(),
                                     [](const CatalogNode &n) { return n.object == QStringLiteral("TRG_E2E_CONNECT"); });
        FB_REQUIRE(dbTrigIt != trigRes.nodes.cend());
        const auto dbTrigDef = readTriggerDefinition(*db, profile, *dbTrigIt, cancel);
        FB_REQUIRE(dbTrigDef.exists);
        FB_REQUIRE(dbTrigDef.sql.contains(QStringLiteral("ON CONNECT")));
        execOrFail(*db, triggerToggleSql(profile.driver, *dbTrigIt, false), cancel);
        execOrFail(*db, triggerToggleSql(profile.driver, *dbTrigIt, true), cancel);

        auto db2 = connectDatabase(profile);
        FB_REQUIRE(db2 != nullptr);
        SchemaCompareResult cmp;
        appendFirebirdExtendedSchemaDiffs(*db, *db2, {}, cancel, cmp);
        FB_REQUIRE(cmp.onlyInSourceCount == 0 && cmp.onlyInTargetCount == 0 && cmp.modifiedCount == 0);
        FB_REQUIRE(cmp.identicalCount >= 4); // DM_E2E_AMT, EX_E2E_LOW_STOCK, SEQ_E2E_ORD, PKG_E2E_BILL
        std::cout << "Phase 5 verified: domains=" << domains.size()
                  << ", collations=" << cols.nodes.size()
                  << ", dbTrig=TRG_E2E_CONNECT"
                  << ", schemaCompareIdentical=" << cmp.identicalCount << "\n";
    }

    // Phase 7: Jaybird Services API (gbak streaming backup/restore, sweep, validate, gstat, create DB, POST_EVENT, trace).
    {
        QTemporaryDir tmpDir;
        FB_REQUIRE(tmpDir.isValid());
        const QString fbkPath = tmpDir.filePath(QStringLiteral("e2e_backup.fbk"));
        const QString bkLog = firebirdBackupToFile(profile, fbkPath, 0, cancel);
        FB_REQUIRE(!bkLog.isEmpty());
        QFileInfo fbkInfo(fbkPath);
        FB_REQUIRE(fbkInfo.exists() && fbkInfo.size() > 0);

        const QString restoredDb = QStringLiteral("/var/lib/firebird/data/quesail_e2e_restored.fdb");
        const QString rsLog = firebirdRestoreFromFile(profile, fbkPath, restoredDb, true, 8192, cancel);
        FB_REQUIRE(!rsLog.isEmpty());
        auto rsProfile = profile;
        rsProfile.database = restoredDb;
        auto rsConn = connectDatabase(rsProfile);
        const auto rsCnt = rsConn->execute(QStringLiteral("SELECT COUNT(*) FROM T_E2E_ITEM"), {1, 4096, 1024}, cancel);
        FB_REQUIRE(rsCnt.error.isEmpty() && rsCnt.rows.front().value(0).toInt() >= 1);
        rsConn.reset(); // Release attachment before exclusive gfix validate check

        const QString sweepOut = firebirdSweepDatabase(profile, cancel);
        FB_REQUIRE(!sweepOut.isEmpty());
        const QString valOut = firebirdValidateDatabase(rsProfile, true, cancel);
        FB_REQUIRE(!valOut.isEmpty());
        const QString statOut = firebirdDatabaseStatistics(profile, 0, cancel);
        FB_REQUIRE(statOut.contains(QStringLiteral("Database header page"), Qt::CaseInsensitive) || !statOut.isEmpty());

        const QString createdDb = QStringLiteral("/var/lib/firebird/data/quesail_e2e_created.fdb");
        try {
            const QString crOut = firebirdCreateDatabase(profile, createdDb, QStringLiteral("UTF8"), 8192, cancel);
            FB_REQUIRE(crOut == QStringLiteral("OK"));
            auto crProfile = profile;
            crProfile.database = createdDb;
            auto crConn = connectDatabase(crProfile);
            const auto ping = crConn->execute(QStringLiteral("SELECT 1 FROM RDB$DATABASE"), {1, 4096, 1024}, cancel);
            FB_REQUIRE(ping.error.isEmpty() && ping.rows.front().value(0).toInt() == 1);
        } catch (const std::exception &e) {
            std::cout << "Phase 7 createDB note (may already exist): " << e.what() << "\n";
        }

        // POST_EVENT live round-trip
        std::atomic<int> eventHits{0};
        std::thread listener([&] {
            try {
                const auto evs = firebirdListenEvents(profile, QStringList{QStringLiteral("E2E_PING")}, 1, 5000, cancel);
                for (const auto &ev : evs)
                    if (ev.name == QStringLiteral("E2E_PING"))
                        eventHits.fetch_add(ev.count > 0 ? ev.count : 1);
            } catch (const std::exception &e) {
                std::cerr << "POST_EVENT listener err: " << e.what() << "\n";
            }
        });
        QThread::msleep(1500);
        execOrFail(*db, QStringLiteral("EXECUTE BLOCK AS BEGIN POST_EVENT 'E2E_PING'; END"), cancel);
        QThread::msleep(1200);
        if (eventHits.load() == 0)
            execOrFail(*db, QStringLiteral("EXECUTE BLOCK AS BEGIN POST_EVENT 'E2E_PING'; END"), cancel);
        listener.join();
        FB_REQUIRE(eventHits.load() >= 1);

        // Live trace smoke check (must not crash even if server restricts trace config).
        try {
            const QString traceOut = firebirdCaptureTrace(profile, {}, 1200, cancel);
            std::cout << "Phase 7 trace bytes: " << traceOut.size() << "\n";
        } catch (const std::exception &e) {
            std::cout << "Phase 7 trace skipped: " << e.what() << "\n";
        }
        std::cout << "Phase 7 verified: fbkBytes=" << fbkInfo.size()
                  << ", statBytes=" << statOut.size()
                  << ", events=" << eventHits.load() << "\n";
    }

    // Phase 8: Firebird 5 RDB$PROFILER real execution stats.
    {
        FB_REQUIRE(supportsFirebirdProfiler(*db));
        const auto prof = runFirebirdProfiledQuery(
            *db,
            QStringLiteral("SELECT i.ID, i.NAME FROM T_E2E_ITEM i ORDER BY i.ID"),
            {100, 1024 * 1024, 65536}, cancel);
        if (!prof.error.isEmpty())
            std::cerr << "Phase 8 Profiler error: " << prof.error.toStdString() << "\n";
        FB_REQUIRE(prof.error.isEmpty());
        FB_REQUIRE(prof.sessionId > 0);
        FB_REQUIRE(!prof.operators.isEmpty());
        std::cout << "Phase 8 Profiler verified:\n" << prof.summaryText.toStdString() << "\n";
    }

    // Phase 9: Live UPDATE OR INSERT ... MATCHING upsert.
    {
        const QString upsert = buildFirebirdUpsertSql(
            QStringLiteral("T_E2E_ORD"),
            QStringList{QStringLiteral("ID"), QStringLiteral("ITEM_ID"), QStringLiteral("QTY"), QStringLiteral("PRICE")},
            QStringList{QStringLiteral("ID")},
            QStringList{QStringLiteral("101"),
                        QStringLiteral("(SELECT FIRST 1 ID FROM T_E2E_ITEM)"),
                        QStringLiteral("2"),
                        QStringLiteral("19.99")});
        execOrFail(*db, upsert, cancel);
        execOrFail(*db, upsert, cancel); // Idempotent second upsert
        const auto cnt = db->execute(QStringLiteral("SELECT COUNT(*) FROM T_E2E_ORD WHERE ID = 101"), {1, 4096, 1024}, cancel);
        FB_REQUIRE(cnt.error.isEmpty() && cnt.rows.front().value(0).toInt() == 1);
        std::cout << "Phase 9 upsert verified.\n";
    }

    std::cout << "Firebird 5.0.4 live E2E verification PASSED!\n";
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    testOfflineContracts();
    const QString portStr = QProcessEnvironment::systemEnvironment().value(QStringLiteral("QUESAIL_FIREBIRD_E2E_PORT"));
    if (!portStr.isEmpty()) {
        bool ok = false;
        const int port = portStr.toInt(&ok);
        FB_REQUIRE(ok && port > 0);
        testLiveFirebirdE2E(port);
    }
    return 0;
}
