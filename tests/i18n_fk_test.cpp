#include "quesail/catalog.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"
#include "quesail/fk_navigation.hpp"
#include "quesail/i18n.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_memory.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/trigger_design.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>
#include <algorithm>

using namespace quesail;

namespace {

bool containsCjk(const QString &s) {
    for (const QChar ch : s) {
        const ushort u = ch.unicode();
        if ((u >= 0x4E00 && u <= 0x9FFF) || (u >= 0x3400 && u <= 0x4DBF))
            return true;
    }
    return false;
}

TableDefinition makeUsersTable() {
    TableDefinition def;
    def.node.kind = QStringLiteral("table");
    def.node.schema = QStringLiteral("public");
    def.node.object = QStringLiteral("users");
    def.node.name = QStringLiteral("users");

    TableColumn idCol;
    idCol.name = QStringLiteral("id");
    idCol.type = QStringLiteral("bigint");
    idCol.primaryKey = 1;
    idCol.nullable = false;
    def.columns.append(idCol);

    TableColumn emailCol;
    emailCol.name = QStringLiteral("email");
    emailCol.type = QStringLiteral("varchar(255)");
    def.columns.append(emailCol);

    return def;
}

TableDefinition makeOrdersTable() {
    TableDefinition def;
    def.node.kind = QStringLiteral("table");
    def.node.schema = QStringLiteral("sales");
    def.node.object = QStringLiteral("orders");
    def.node.name = QStringLiteral("orders");

    TableColumn idCol;
    idCol.name = QStringLiteral("id");
    idCol.primaryKey = 1;
    def.columns.append(idCol);

    TableColumn userIdCol;
    userIdCol.name = QStringLiteral("user_id");
    def.columns.append(userIdCol);

    TableObject fk;
    fk.kind = TableObjectKind::ForeignKey;
    fk.name = QStringLiteral("fk_orders_user");
    fk.columns = {QStringLiteral("user_id")};
    fk.referenceSchema = QStringLiteral("public");
    fk.referenceTable = QStringLiteral("users");
    fk.referenceColumns = {QStringLiteral("id")};
    def.objects.append(fk);

    TableObject idx;
    idx.kind = TableObjectKind::Index;
    idx.name = QStringLiteral("idx_orders_user");
    idx.columns = {QStringLiteral("user_id")};
    def.objects.append(idx);

    return def;
}

} // namespace

class I18nFkTest : public QObject {
    Q_OBJECT

private slots:
    void languageKeysAndStorageRoundTrip();
    void builtinDictionaryAndFallback();
    void customTranslationJsonImportExport();
    void allEightLanguagesAndModules();
    void externalDirectoryDropInAndCoverage();
    void outgoingFkJumpsDialectsAndEscaping();
    void incomingFkReferencesReverseLookup();
    void compositeTranslationCoversStructuredUiStrings();
    void onDemandPackLoadingAndEviction();
    void preloadAndAsyncWarmupCachesAllLanguages();
    void queryAnalysisTextEnglishAndObjectList();
    void versionedWindowTitleTranslations();
    void damengTriggerCatalogSkipsInvalidTriggerTypeColumn();
    void damengTriggerDefinitionPreservesLeadingCommentsWithoutDuplicateCreate();
};

#ifndef Q_MOC_RUN

void I18nFkTest::languageKeysAndStorageRoundTrip() {
    QCOMPARE(uiLanguageKey(UiLanguage::ZhCn), QStringLiteral("zh_CN"));
    QCOMPARE(uiLanguageKey(UiLanguage::EnUs), QStringLiteral("en_US"));

    QCOMPARE(uiLanguageFromKey(QStringLiteral("zh_CN")), UiLanguage::ZhCn);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("en_US")), UiLanguage::EnUs);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("en-us")), UiLanguage::EnUs);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("EN")), UiLanguage::EnUs);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("unknown")), UiLanguage::ZhCn);
    QCOMPARE(uiLanguageFromKey(QString()), UiLanguage::ZhCn);

    QCOMPARE(uiLanguageLabel(UiLanguage::ZhCn), QStringLiteral("简体中文"));
    QCOMPARE(uiLanguageLabel(UiLanguage::EnUs), QStringLiteral("English"));

    QCOMPARE(currentUiLanguage(), UiLanguage::ZhCn);
    setCurrentUiLanguage(UiLanguage::EnUs);
    QCOMPARE(currentUiLanguage(), UiLanguage::EnUs);
    QCOMPARE(currentUiLanguageStorage(), UiLanguage::EnUs);

    currentUiLanguageStorage() = UiLanguage::ZhCn;
    QCOMPARE(currentUiLanguage(), UiLanguage::ZhCn);
}

void I18nFkTest::builtinDictionaryAndFallback() {
    const QStringList keys = availableTranslationKeys();
    QVERIFY(keys.size() >= 80);

    // Verify sorted order
    QStringList sorted = keys;
    std::sort(sorted.begin(), sorted.end());
    QCOMPARE(keys, sorted);

    // ZhCn returns original string
    QCOMPARE(trText(QStringLiteral("新建查询"), UiLanguage::ZhCn), QStringLiteral("新建查询"));

    // EnUs covers core categories
    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::EnUs), QStringLiteral("File"));
    QCOMPARE(trText(QStringLiteral("运行"), UiLanguage::EnUs), QStringLiteral("Run"));
    QCOMPARE(trText(QStringLiteral("就绪"), UiLanguage::EnUs), QStringLiteral("Ready"));
    QCOMPARE(trText(QStringLiteral("新建连接"), UiLanguage::EnUs), QStringLiteral("New Connection"));
    QCOMPARE(trText(QStringLiteral("新建查询"), UiLanguage::EnUs), QStringLiteral("New Query"));
    QCOMPARE(trText(QStringLiteral("结构比对"), UiLanguage::EnUs), QStringLiteral("Schema Compare"));
    QCOMPARE(trText(QStringLiteral("跨库迁移"), UiLanguage::EnUs), QStringLiteral("Data Transfer"));
    QCOMPARE(trText(QStringLiteral("执行历史"), UiLanguage::EnUs), QStringLiteral("Query History"));
    QCOMPARE(trText(QStringLiteral("数据库监控"), UiLanguage::EnUs), QStringLiteral("Database Monitor"));
    QCOMPARE(trText(QStringLiteral("本地文件分析"), UiLanguage::EnUs), QStringLiteral("Local File Analytics"));
    QCOMPARE(trText(QStringLiteral("血缘与计划对比"), UiLanguage::EnUs), QStringLiteral("Lineage & Plan Diff"));
    QCOMPARE(trText(QStringLiteral("跨库联邦查询"), UiLanguage::EnUs), QStringLiteral("Federated Query"));
    QCOMPARE(trText(QStringLiteral("BI 看板"), UiLanguage::EnUs), QStringLiteral("BI Dashboard"));
    QCOMPARE(trText(QStringLiteral("自动化批处理"), UiLanguage::EnUs), QStringLiteral("Automation Pipeline"));
    QCOMPARE(trText(QStringLiteral("团队工作区同步"), UiLanguage::EnUs), QStringLiteral("Team Workspace Sync"));
    QCOMPARE(trText(QStringLiteral("插件管理"), UiLanguage::EnUs), QStringLiteral("Plugin Manager"));

    // Missing key falls back to zhCnText
    QCOMPARE(trText(QStringLiteral("未翻译词条_XYZ"), UiLanguage::EnUs), QStringLiteral("未翻译词条_XYZ"));
}

void I18nFkTest::customTranslationJsonImportExport() {
    QString err;
    QVERIFY(!loadCustomTranslations(QByteArray("{bad json"), &err));
    QVERIFY(!err.isEmpty());

    QVERIFY(!loadCustomTranslations(QByteArray("[\"not-an-object\"]"), &err));
    QVERIFY(!err.isEmpty());

    QVERIFY(!loadCustomTranslations(QByteArray("{\"文件\": 123}"), &err));
    QVERIFY(!err.isEmpty());

    const QByteArray customJson =
        QByteArray("{\"文件\":\"FilesCustom\",\"自定义按钮\":\"Custom Action\"}");
    QVERIFY(loadCustomTranslations(customJson, &err));
    QVERIFY(err.isEmpty());

    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::EnUs), QStringLiteral("FilesCustom"));
    QCOMPARE(trText(QStringLiteral("自定义按钮"), UiLanguage::EnUs), QStringLiteral("Custom Action"));
    QCOMPARE(trText(QStringLiteral("自定义按钮"), UiLanguage::ZhCn), QStringLiteral("自定义按钮"));
    QVERIFY(availableTranslationKeys().contains(QStringLiteral("自定义按钮")));

    const QByteArray exported = exportTranslationJson();
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(exported, &parseErr);
    QCOMPARE(parseErr.error, QJsonParseError::NoError);
    QVERIFY(doc.isObject());
    const QJsonObject obj = doc.object();
    QCOMPARE(obj.value(QStringLiteral("文件")).toString(), QStringLiteral("FilesCustom"));
    QCOMPARE(obj.value(QStringLiteral("自定义按钮")).toString(), QStringLiteral("Custom Action"));
    QCOMPARE(obj.value(QStringLiteral("结构比对")).toString(), QStringLiteral("Schema Compare"));

    // Clear custom overrides
    QVERIFY(loadCustomTranslations(QByteArray("{}"), &err));
    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::EnUs), QStringLiteral("File"));
}

void I18nFkTest::outgoingFkJumpsDialectsAndEscaping() {
    // 1. PostgreSQL with case-insensitive column match & schema qualification
    const TableDefinition ordersPg = makeOrdersTable();
    const auto pgJumps = findOutgoingFkJumps(
        ordersPg, QStringLiteral("USER_ID"), 42, DatabaseKind::PostgreSQL);
    QCOMPARE(pgJumps.size(), 1);
    QCOMPARE(pgJumps[0].constraintName, QStringLiteral("fk_orders_user"));
    QCOMPARE(pgJumps[0].sourceTable, QStringLiteral("orders"));
    QCOMPARE(pgJumps[0].sourceColumn, QStringLiteral("user_id"));
    QCOMPARE(pgJumps[0].targetSchema, QStringLiteral("public"));
    QCOMPARE(pgJumps[0].targetTable, QStringLiteral("users"));
    QCOMPARE(pgJumps[0].targetColumn, QStringLiteral("id"));
    QVERIFY(pgJumps[0].isOutgoing);
    QCOMPARE(pgJumps[0].filterSql,
             QStringLiteral("SELECT * FROM \"public\".\"users\" WHERE \"id\" = 42"));

    // Non-FK column produces no jumps
    QVERIFY(findOutgoingFkJumps(ordersPg, QStringLiteral("id"), 42, DatabaseKind::PostgreSQL).isEmpty());

    // 2. MySQL with backtick escaping, composite FK, and string backslash/quote escaping
    TableDefinition itemDef;
    itemDef.node.object = QStringLiteral("order_items");
    TableObject mysqlFk;
    mysqlFk.kind = TableObjectKind::ForeignKey;
    mysqlFk.name = QStringLiteral("fk_item_tenant_user");
    mysqlFk.columns = {QStringLiteral("tenant_id"), QStringLiteral("user`ref")};
    mysqlFk.referenceDatabase = QStringLiteral("shop`db");
    mysqlFk.referenceTable = QStringLiteral("users`v2");
    mysqlFk.referenceColumns = {QStringLiteral("tenant_id"), QStringLiteral("user`id")};
    itemDef.objects.append(mysqlFk);

    const auto mysqlJumps = findOutgoingFkJumps(
        itemDef, QStringLiteral("user`ref"), QStringLiteral("O'Reilly\\dev"), DatabaseKind::MySQL);
    QCOMPARE(mysqlJumps.size(), 1);
    QCOMPARE(mysqlJumps[0].targetColumn, QStringLiteral("user`id"));
    QCOMPARE(mysqlJumps[0].filterSql,
             QStringLiteral("SELECT * FROM `shop``db`.`users``v2` WHERE `user``id` = 'O''Reilly\\\\dev'"));

    // 3. SQLite with double-quote escaping & NULL value
    TableDefinition childSqlite;
    childSqlite.node.object = QStringLiteral("notes");
    TableObject sqliteFk;
    sqliteFk.kind = TableObjectKind::ForeignKey;
    sqliteFk.name = QStringLiteral("fk_notes_author");
    sqliteFk.columns = {QStringLiteral("author\"id")};
    sqliteFk.referenceTable = QStringLiteral("au\"thors");
    sqliteFk.referenceColumns = {QStringLiteral("pk\"id")};
    childSqlite.objects.append(sqliteFk);

    const auto sqliteNullJumps = findOutgoingFkJumps(
        childSqlite, QStringLiteral("author\"id"), QVariant(), DatabaseKind::SQLite);
    QCOMPARE(sqliteNullJumps.size(), 1);
    QCOMPARE(sqliteNullJumps[0].filterSql,
             QStringLiteral("SELECT * FROM \"au\"\"thors\" WHERE \"pk\"\"id\" IS NULL"));
}

void I18nFkTest::incomingFkReferencesReverseLookup() {
    const TableDefinition users = makeUsersTable();
    const TableDefinition orders = makeOrdersTable();

    TableDefinition auditLogs;
    auditLogs.node.schema = QStringLiteral("audit");
    auditLogs.node.object = QStringLiteral("audit_logs");
    TableObject auditFk;
    auditFk.kind = TableObjectKind::ForeignKey;
    auditFk.name = QStringLiteral("fk_audit_actor");
    auditFk.columns = {QStringLiteral("actor_id")};
    auditFk.referenceSchema = QStringLiteral("public");
    auditFk.referenceTable = QStringLiteral("users");
    // Omit referenceColumns to test PK fallback resolution against users.id
    auditLogs.objects.append(auditFk);

    TableDefinition unrelated;
    unrelated.node.object = QStringLiteral("products");

    const QVector<TableDefinition> allTables = {users, orders, auditLogs, unrelated};

    // Explicit columnName match
    const auto pgRefs = findIncomingFkReferences(
        allTables, QStringLiteral("users"), QStringLiteral("ID"), 42, DatabaseKind::PostgreSQL);
    QCOMPARE(pgRefs.size(), 2);
    QVERIFY(!pgRefs[0].isOutgoing);
    QCOMPARE(pgRefs[0].constraintName, QStringLiteral("fk_orders_user"));
    QCOMPARE(pgRefs[0].sourceTable, QStringLiteral("users"));
    QCOMPARE(pgRefs[0].sourceColumn, QStringLiteral("id"));
    QCOMPARE(pgRefs[0].targetSchema, QStringLiteral("sales"));
    QCOMPARE(pgRefs[0].targetTable, QStringLiteral("orders"));
    QCOMPARE(pgRefs[0].targetColumn, QStringLiteral("user_id"));
    QCOMPARE(pgRefs[0].filterSql, QStringLiteral("\"user_id\" = 42"));

    QVERIFY(!pgRefs[1].isOutgoing);
    QCOMPARE(pgRefs[1].targetSchema, QStringLiteral("audit"));
    QCOMPARE(pgRefs[1].targetTable, QStringLiteral("audit_logs"));
    QCOMPARE(pgRefs[1].targetColumn, QStringLiteral("actor_id"));
    QCOMPARE(pgRefs[1].filterSql, QStringLiteral("\"actor_id\" = 42"));

    // Empty columnName resolves via target table PK
    const auto pkRefs = findIncomingFkReferences(
        allTables, QStringLiteral("public.users"), QString(), 99, DatabaseKind::PostgreSQL);
    QCOMPARE(pkRefs.size(), 2);
    QCOMPARE(pkRefs[0].filterSql, QStringLiteral("\"user_id\" = 99"));
    QCOMPARE(pkRefs[1].filterSql, QStringLiteral("\"actor_id\" = 99"));

    // Non-PK non-referenced column returns empty
    QVERIFY(findIncomingFkReferences(
                allTables, QStringLiteral("users"), QStringLiteral("email"),
                QStringLiteral("a@b.com"), DatabaseKind::PostgreSQL)
                .isEmpty());

    // MySQL escaping in reverse lookup predicate
    TableDefinition mysqlUsers = makeUsersTable();
    mysqlUsers.node.schema.clear();
    mysqlUsers.node.database = QStringLiteral("shop");
    mysqlUsers.columns[0].name = QStringLiteral("code");

    TableDefinition mysqlOrders;
    mysqlOrders.node.database = QStringLiteral("shop");
    mysqlOrders.node.object = QStringLiteral("orders");
    TableObject mysqlFk;
    mysqlFk.kind = TableObjectKind::ForeignKey;
    mysqlFk.name = QStringLiteral("fk_orders_code");
    mysqlFk.columns = {QStringLiteral("user`code")};
    mysqlFk.referenceTable = QStringLiteral("users");
    mysqlFk.referenceColumns = {QStringLiteral("code")};
    mysqlOrders.objects.append(mysqlFk);

    const auto mysqlRefs = findIncomingFkReferences(
        {mysqlUsers, mysqlOrders}, QStringLiteral("users"), QStringLiteral("code"),
        QStringLiteral("a'b\\c"), DatabaseKind::MySQL);
    QCOMPARE(mysqlRefs.size(), 1);
    QCOMPARE(mysqlRefs[0].targetSchema, QStringLiteral("shop"));
    QCOMPARE(mysqlRefs[0].filterSql, QStringLiteral("`user``code` = 'a''b\\\\c'"));
}

void I18nFkTest::allEightLanguagesAndModules() {
    const auto langs = supportedUiLanguages();
    QCOMPARE(langs.size(), 8);
    QVERIFY(langs.contains(UiLanguage::ZhCn));
    QVERIFY(langs.contains(UiLanguage::ZhTw));
    QVERIFY(langs.contains(UiLanguage::EnUs));
    QVERIFY(langs.contains(UiLanguage::FrFr));
    QVERIFY(langs.contains(UiLanguage::DeDe));
    QVERIFY(langs.contains(UiLanguage::JaJp));
    QVERIFY(langs.contains(UiLanguage::KoKr));
    QVERIFY(langs.contains(UiLanguage::EsEs));

    QCOMPARE(uiLanguageFromKey(QStringLiteral("zh-Hant")), UiLanguage::ZhTw);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("ja")), UiLanguage::JaJp);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("ko_KR")), UiLanguage::KoKr);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("fr")), UiLanguage::FrFr);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("de-DE")), UiLanguage::DeDe);
    QCOMPARE(uiLanguageFromKey(QStringLiteral("es")), UiLanguage::EsEs);

    const QStringList modules = availableTranslationModules();
    QCOMPARE(modules,
             QStringList({"common",
                          "menu",
                          "connection",
                          "query",
                          "preferences",
                          "table_design",
                          "migration",
                          "ai_assistant",
                          "tools",
                          "core_common",
                          "core_migration",
                          "core_query",
                          "core_tools"}));

    // Built-in core keys work across all 8 locales without returning empty strings
    for (const auto lang : langs) {
        QVERIFY(!uiLanguageLabel(lang).isEmpty());
        QVERIFY(!trModuleText(QStringLiteral("menu"), QStringLiteral("界面主题"), lang).isEmpty());
        QVERIFY(!trModuleText(QStringLiteral("menu"), QStringLiteral("界面语言"), lang).isEmpty());
    }
    QCOMPARE(trText(QStringLiteral("界面主题"), UiLanguage::EnUs), QStringLiteral("UI Theme"));
    QCOMPARE(trText(QStringLiteral("界面主题"), UiLanguage::ZhTw), QStringLiteral("介面主題"));

    // Untranslated / empty string values must safely fall back to zh_CN
    QCOMPARE(trText(QStringLiteral("一个尚未翻译的自定义中文键值"), UiLanguage::JaJp),
             QStringLiteral("一个尚未翻译的自定义中文键值"));

    // Dynamic .arg() template translation pattern
    QString argErr;
    QVERIFY(loadCustomTranslationsForLanguage(
        UiLanguage::EnUs,
        QByteArrayLiteral(R"({"locale":"en_US","module":"common","entries":{"已导出 %1 行数据到 %2":"Exported %1 rows to %2"}})"),
        QStringLiteral("common"),
        &argErr));
    QCOMPARE(trText(QStringLiteral("已导出 %1 行数据到 %2"), UiLanguage::EnUs).arg(42).arg(QStringLiteral("out.csv")),
             QStringLiteral("Exported 42 rows to out.csv"));
    resetCustomTranslations(UiLanguage::EnUs);

    // Modular JSON export validates locale/module/entries structure
    const QByteArray modularJson = exportTranslationJson(UiLanguage::EnUs, QStringLiteral("menu"));
    const QJsonDocument doc = QJsonDocument::fromJson(modularJson);
    QVERIFY(doc.isObject());
    QCOMPARE(doc.object().value(QStringLiteral("locale")).toString(), QStringLiteral("en_US"));
    QCOMPARE(doc.object().value(QStringLiteral("module")).toString(), QStringLiteral("menu"));
    QVERIFY(doc.object().value(QStringLiteral("entries")).toObject().size() >= 10);
}

void I18nFkTest::externalDirectoryDropInAndCoverage() {
    resetCustomTranslations();
    const auto cleanup = qScopeGuard([] {
        resetCustomTranslations();
        setExternalTranslationsDirectory(QString());
    });

    const auto enMenuCov = translationCoverage(UiLanguage::EnUs, QStringLiteral("menu"));
    QVERIFY(enMenuCov.totalKeys >= 900);
    QVERIFY(enMenuCov.translatedKeys >= 50);
    QCOMPARE(enMenuCov.translatedKeys + enMenuCov.missingKeys.size(), enMenuCov.totalKeys);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString frDir = QDir(tempDir.path()).filePath(QStringLiteral("fr_FR"));
    QVERIFY(QDir().mkpath(frDir));

    QFile packFile(QDir(frDir).filePath(QStringLiteral("menu.json")));
    QVERIFY(packFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const QJsonObject pack{
        {QStringLiteral("locale"), QStringLiteral("fr_FR")},
        {QStringLiteral("module"), QStringLiteral("menu")},
        {QStringLiteral("version"), 1},
        {QStringLiteral("entries"), QJsonObject{
            {QStringLiteral("外部测试菜单"), QStringLiteral("Menu Test Externe")}
        }}
    };
    packFile.write(QJsonDocument(pack).toJson());
    packFile.close();

    setExternalTranslationsDirectory(tempDir.path());
    QCOMPARE(externalTranslationsDirectory(), tempDir.path());
    QString err;
    const int loaded = loadExternalTranslationsFromDirectory(tempDir.path(), &err);
    QCOMPARE(err, QString());
    QCOMPARE(loaded, 1);
    QCOMPARE(trModuleText(QStringLiteral("menu"), QStringLiteral("外部测试菜单"), UiLanguage::FrFr),
             QStringLiteral("Menu Test Externe"));

    // Empty override in modular load does not overwrite with empty text
    const QByteArray emptyOverride = QByteArrayLiteral(
        R"json({"locale":"de_DE","module":"common","entries":{"导出":"","导入":"Importieren (Custom)"}})json");
    QVERIFY(loadCustomTranslationsForLanguage(UiLanguage::DeDe, emptyOverride, QStringLiteral("common"), &err));
    QCOMPARE(trText(QStringLiteral("导入"), UiLanguage::DeDe), QStringLiteral("Importieren (Custom)"));
    QVERIFY(!trText(QStringLiteral("导出"), UiLanguage::DeDe).isEmpty());
}

void I18nFkTest::compositeTranslationCoversStructuredUiStrings() {
    QCOMPARE(trText(QStringLiteral("编辑数据库 · QuesailDemo"), UiLanguage::EnUs),
             QStringLiteral("Edit Database · QuesailDemo"));
    QCOMPARE(trText(QStringLiteral("QuesailDemo · 属性"), UiLanguage::EnUs),
             QStringLiteral("QuesailDemo · Properties"));
    QCOMPARE(trText(QStringLiteral("无法读取候选项，可以直接输入：选项过多，请直接输入名称"), UiLanguage::EnUs),
             QStringLiteral("Unable to read options; you can enter directly: Too many options; please enter the name directly"));
    QCOMPARE(trText(QStringLiteral("读取选项失败，可手动填写。\n选项过多，请直接输入名称"), UiLanguage::EnUs),
             QStringLiteral("Failed to read options. You can enter them manually.\nToo many options; please enter the name directly"));
    QCOMPARE(trText(QStringLiteral("级联删除数据库"), UiLanguage::EnUs),
             QStringLiteral("Cascade Delete Database"));
    // User-authored Chinese names/values must remain unchanged.
    QCOMPARE(trText(QStringLiteral("我的生产库"), UiLanguage::EnUs),
             QStringLiteral("我的生产库"));

    // Mixed pre-translated prefix + Chinese strategy value (e.g. migration summary).
    const QString mixedColon = trText(QStringLiteral("Object Strategy: 覆盖重建"), UiLanguage::EnUs);
    QVERIFY(mixedColon.startsWith(QStringLiteral("Object Strategy: ")));
    QVERIFY(!containsCjk(mixedColon));

    // Action verb "添加" + catalog noun fallback.
    QVERIFY(!containsCjk(trText(QStringLiteral("添加字段"), UiLanguage::EnUs)));
    QVERIFY(!containsCjk(trText(QStringLiteral("删除字段"), UiLanguage::EnUs)));
    QVERIFY(!containsCjk(trText(QStringLiteral("索引视图"), UiLanguage::EnUs)));

    // Migration label helpers follow active UI language.
    setCurrentUiLanguage(UiLanguage::EnUs);
    const auto restoreLang = qScopeGuard([] { setCurrentUiLanguage(UiLanguage::ZhCn); });
    QVERIFY(!containsCjk(migrationStageLabel(MigrationStage::TablesAndPrimaryKeys)));
    QVERIFY(!containsCjk(migrationStageShortLabel(MigrationStage::ForeignKeysAndIndexes)));
    QVERIFY(!containsCjk(migrationObjectKindLabel(MigrationObjectKind::TableData)));
    QVERIFY(!containsCjk(ddlConversionStatusLabel(DdlConversionStatus::AutoSuccess)));
    QVERIFY(!containsCjk(identifierCasePolicyLabel(IdentifierCasePolicy::Preserve)));
    QVERIFY(!containsCjk(migrationAiAutonomyModeLabel(MigrationAiAutonomyMode::GuardedAutoHeal)));
    setCurrentUiLanguage(UiLanguage::ZhCn);
    QCOMPARE(migrationObjectKindLabel(MigrationObjectKind::TableData), QStringLiteral("表数据"));
    QCOMPARE(identifierCasePolicyLabel(IdentifierCasePolicy::Preserve), QStringLiteral("保持源大小写"));

    // Additional UI strings from 0.59.97 fixes.
    QVERIFY(!containsCjk(trText(
        QStringLiteral("每批语句上限  普通查询页 %1 条，AI 自动执行和常规 SQL 审核 %2 条 / %3 字节，MCP 只读查询 %4 条，SQL 文件每个 %5 条。"),
        UiLanguage::EnUs)));
    QCOMPARE(trText(QStringLiteral("表类型 (TVP)"), UiLanguage::EnUs), QStringLiteral("Table Type (TVP)"));
    QCOMPARE(trText(QStringLiteral("用户自定义类型"), UiLanguage::EnUs), QStringLiteral("User-Defined Type"));
    QCOMPARE(trText(QStringLiteral("管理指标"), UiLanguage::EnUs), QStringLiteral("Management Metrics"));
    QCOMPARE(trText(QStringLiteral("连接默认数据库"), UiLanguage::EnUs), QStringLiteral("Connection Default Database"));
    QCOMPARE(trText(QStringLiteral("输入数据库名称"), UiLanguage::EnUs), QStringLiteral("Enter database name"));
    QCOMPARE(trText(QStringLiteral("打开连接"), UiLanguage::EnUs), QStringLiteral("Open Connection"));
    QCOMPARE(trText(QStringLiteral("检查更新"), UiLanguage::EnUs), QStringLiteral("Check for Updates"));
    QCOMPARE(trText(QStringLiteral("当前"), UiLanguage::EnUs), QStringLiteral("Current"));

    // 0.59.98 i18n coverage: Close Connection confirmation, diagnostic metadata labels, and SQL template comments.
    const QString closeBodyEn = trText(
        QStringLiteral("关闭此连接的所有会话？未提交的 SQL 事务会回滚，查询文本和本地编辑草稿会保留。"),
        UiLanguage::EnUs);
    QVERIFY(!containsCjk(closeBodyEn));
    QCOMPARE(trText(QStringLiteral("元数据有效"), UiLanguage::EnUs), QStringLiteral("Metadata Valid"));
    QVERIFY(!containsCjk(trText(QStringLiteral("执行失败："), UiLanguage::EnUs)));

    setCurrentUiLanguage(UiLanguage::EnUs);
    ConnectionProfile sqlSrv;
    sqlSrv.driver = DatabaseKind::SQLServer;
    CatalogNode trigNode;
    trigNode.schema = QStringLiteral("sales");
    trigNode.object = QStringLiteral("new_trigger");
    trigNode.key = QStringLiteral("table_name");
    const QString trigEn = triggerTemplate(sqlSrv, trigNode);
    QVERIFY(trigEn.contains(QStringLiteral("SET NOCOUNT ON;")));
    QVERIFY(!containsCjk(trigEn));
    setCurrentUiLanguage(UiLanguage::ZhCn);
    QVERIFY(containsCjk(triggerTemplate(sqlSrv, trigNode)));

    // Remaining UI strings: DDL trigger toggle, cascade drop, object inspector, data pane, catalog SQL source.
    QCOMPARE(trText(QStringLiteral("启用DDL 触发器"), UiLanguage::EnUs), QStringLiteral("Enable DDL Trigger"));
    QCOMPARE(trText(QStringLiteral("禁用DDL 触发器"), UiLanguage::EnUs), QStringLiteral("Disable DDL Trigger"));
    QCOMPARE(trText(QStringLiteral("级联删除"), UiLanguage::EnUs), QStringLiteral("Cascade Delete"));
    QCOMPARE(trText(QStringLiteral("级联删除Schema"), UiLanguage::EnUs), QStringLiteral("Cascade Delete Schema"));
    QCOMPARE(trText(QStringLiteral("级联删除表"), UiLanguage::EnUs), QStringLiteral("Cascade Delete Table"));
    QVERIFY(!containsCjk(trText(QStringLiteral("选择对象查看定义"), UiLanguage::EnUs)));
    QVERIFY(!containsCjk(trText(QStringLiteral("根据目录中的表结构生成"), UiLanguage::EnUs)));
    QVERIFY(!containsCjk(trText(QStringLiteral("筛选字段"), UiLanguage::EnUs)));
    QVERIFY(!containsCjk(trText(QStringLiteral("按主键排序"), UiLanguage::EnUs)));
    QCOMPARE(trText(QStringLiteral("对象"), UiLanguage::EnUs), QStringLiteral("Object"));
    QCOMPARE(trText(QStringLiteral("数据"), UiLanguage::EnUs), QStringLiteral("Data"));
}

void I18nFkTest::onDemandPackLoadingAndEviction() {
    evictInactiveUiLanguages(UiLanguage::ZhCn);
    QCOMPARE(loadedBuiltinUiLanguageCount(), 0);
    QVERIFY(isUiLanguagePreloaded(UiLanguage::ZhCn));
    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::ZhCn), QStringLiteral("文件"));
    QCOMPARE(loadedBuiltinUiLanguageCount(), 0);

    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::EnUs), QStringLiteral("File"));
    QVERIFY(isUiLanguagePreloaded(UiLanguage::EnUs));
    QVERIFY(!isUiLanguagePreloaded(UiLanguage::JaJp));
    QCOMPARE(loadedBuiltinUiLanguageCount(), 1);

    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::JaJp), QStringLiteral("ファイル"));
    QVERIFY(isUiLanguagePreloaded(UiLanguage::JaJp));
    QCOMPARE(loadedBuiltinUiLanguageCount(), 2);

    evictInactiveUiLanguages(UiLanguage::JaJp);
    QVERIFY(!isUiLanguagePreloaded(UiLanguage::EnUs));
    QVERIFY(isUiLanguagePreloaded(UiLanguage::JaJp));
    QCOMPARE(loadedBuiltinUiLanguageCount(), 1);

    evictInactiveUiLanguages(UiLanguage::ZhCn);
    QCOMPARE(loadedBuiltinUiLanguageCount(), 0);
}

void I18nFkTest::preloadAndAsyncWarmupCachesAllLanguages() {
    preloadUiLanguage(UiLanguage::EnUs);
    QVERIFY(isUiLanguagePreloaded(UiLanguage::ZhCn));
    QVERIFY(isUiLanguagePreloaded(UiLanguage::EnUs));

    warmupUiLanguagesAsync();
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        for (const UiLanguage lang : supportedUiLanguages()) {
            if (!isUiLanguagePreloaded(lang))
                return false;
        }
        return true;
    }(), 5000);

    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::EnUs), QStringLiteral("File"));
    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::JaJp), QStringLiteral("ファイル"));
    QCOMPARE(trText(QStringLiteral("文件"), UiLanguage::FrFr), QStringLiteral("Fichier"));
}

void I18nFkTest::queryAnalysisTextEnglishAndObjectList() {
    const auto previous = currentUiLanguage();
    const auto restore = qScopeGuard([&] { setCurrentUiLanguage(previous); });
    setCurrentUiLanguage(UiLanguage::EnUs);

    QueryOutcome outcome;
    outcome.attemptedStatements = 1;
    outcome.analysis.totalStatements = 1;
    outcome.analysis.elapsedMs = 1;

    SqlStatementAnalysis stmt;
    stmt.index = 0;
    stmt.kind = QStringLiteral("SELECT");
    stmt.state = SqlAnalysisState::Parsed;
    stmt.queries = 1;
    stmt.expressions = 1;
    stmt.objects = {QStringLiteral("test.test"), QStringLiteral("sales.orders")};
    outcome.analysis.statements << stmt;

    const QString text = queryAnalysisText(outcome);
    QVERIFY(!text.isEmpty());
    QVERIFY(!containsCjk(text));
    QVERIFY(!text.contains(QChar(0x3001))); // no Chinese enumeration comma "、"
    QVERIFY(text.contains(QStringLiteral("1 statement / subquery node(s)")));
    QVERIFY(text.contains(QStringLiteral("1 expression(s)")));
    QVERIFY(text.contains(QStringLiteral("test.test, sales.orders")));
}

void I18nFkTest::versionedWindowTitleTranslations() {
    QCOMPARE(trText(QStringLiteral("Quesail v%1 — 数据库工作台"), UiLanguage::ZhCn).arg(QStringLiteral("0.60.22")),
             QStringLiteral("Quesail v0.60.22 — 数据库工作台"));
    QCOMPARE(trText(QStringLiteral("Quesail v%1 — 数据库工作台"), UiLanguage::EnUs).arg(QStringLiteral("0.60.22")),
             QStringLiteral("Quesail v0.60.22 — Database Workbench"));
    QCOMPARE(trText(QStringLiteral("Quesail v%1 — 数据库工作台（新实例）"), UiLanguage::ZhCn).arg(QStringLiteral("0.60.22")),
             QStringLiteral("Quesail v0.60.22 — 数据库工作台（新实例）"));
    QCOMPARE(trText(QStringLiteral("Quesail v%1 — 数据库工作台（新实例）"), UiLanguage::EnUs).arg(QStringLiteral("0.60.22")),
             QStringLiteral("Quesail v0.60.22 — Database Workbench (New Instance)"));
}

void I18nFkTest::damengTriggerCatalogSkipsInvalidTriggerTypeColumn() {
    struct MockDamengDb final : Database {
        bool failAllSource = false;
        QStringList seenSql;

        QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
            seenSql << sql;
            if (sql.contains(QLatin1String("TRIGGER_TYPE"), Qt::CaseInsensitive) ||
                sql.contains(QLatin1String("TRIGGERING_EVENT"), Qt::CaseInsensitive)) {
                throw std::runtime_error("第1 行附近出现错误:\n无效的列名[TRIGGER_TYPE]");
            }
            QueryResult r;
            if (sql.contains(QLatin1String("all_objects"), Qt::CaseInsensitive)) {
                r.columns = {"TRIGGER_NAME", "TABLE_NAME", "OWNER", "FLAG", "STATUS"};
                r.rows.push_back({"TRG_ORDERS_AUDIT", "ORDERS", "SYSDBA", "O", "VALID"});
                return r;
            }
            if (sql.contains(QLatin1String("SYS.ALL_SOURCE"), Qt::CaseInsensitive)) {
                if (failAllSource)
                    throw std::runtime_error("没有权限读取 SYS.ALL_SOURCE");
                r.columns = {"NAME", "LINE", "TEXT"};
                r.rows.push_back({"TRG_ORDERS_AUDIT", 1, "-- audit comment"});
                r.rows.push_back({"TRG_ORDERS_AUDIT", 2,
                                  "CREATE OR REPLACE TRIGGER TRG_ORDERS_AUDIT BEFORE INSERT ON ORDERS FOR EACH ROW"});
                return r;
            }
            if (sql.contains(QLatin1String("SYS.ALL_TRIGGERS"), Qt::CaseInsensitive)) {
                if (failAllSource)
                    throw std::runtime_error("没有权限读取 TRIGGER_BODY");
                r.columns = {"TRIGGER_NAME", "TRIGGER_BODY"};
                return r;
            }
            return r;
        }
        QStringList tables() override { return {}; }
        QString serverVersion() override { return QStringLiteral("DM8"); }
    };

    ConnectionProfile profile;
    profile.driver = DatabaseKind::Dameng;
    profile.user = QStringLiteral("SYSDBA");

    CatalogNode folder;
    folder.kind = QStringLiteral("triggers");
    folder.schema = QStringLiteral("SYSDBA");

    MockDamengDb okDb;
    const auto resOk = loadTriggerCatalog(okDb, profile, folder, cancellation());
    QVERIFY(resOk.error.isEmpty());
    QCOMPARE(resOk.nodes.size(), 1);
    QCOMPARE(resOk.nodes[0].name, QStringLiteral("TRG_ORDERS_AUDIT"));
    QCOMPARE(resOk.nodes[0].tableProperties.value(QStringLiteral("triggerAction")).toString(),
             QStringLiteral("BEFORE INSERT"));
    QVERIFY(resOk.nodes[0].comment.isEmpty());
    for (const QString &q : okDb.seenSql) {
        QVERIFY(!q.contains(QLatin1String("TRIGGER_TYPE"), Qt::CaseInsensitive));
        QVERIFY(!q.contains(QLatin1String("TRIGGERING_EVENT"), Qt::CaseInsensitive));
        QVERIFY(!q.contains(QLatin1String("SYS.ALL_TRIGGERS"), Qt::CaseInsensitive));
    }

    MockDamengDb deniedDb;
    deniedDb.failAllSource = true;
    const auto resDenied = loadTriggerCatalog(deniedDb, profile, folder, cancellation());
    QVERIFY(resDenied.error.isEmpty());
    QCOMPARE(resDenied.nodes.size(), 1);
    QCOMPARE(resDenied.nodes[0].name, QStringLiteral("TRG_ORDERS_AUDIT"));

    const QString fallbackSql = buildDamengTriggerDictionaryFallbackSql(QStringLiteral("SYSDBA"), QStringLiteral("TRG1"));
    QVERIFY(fallbackSql.contains(QLatin1String("ALL_TRIGGERS")));
    QVERIFY(fallbackSql.contains(QLatin1String("TRIGGER_BODY")));
    QVERIFY(!fallbackSql.contains(QLatin1String("TRIGGER_TYPE")));
    QVERIFY(!fallbackSql.contains(QLatin1String("TRIGGERING_EVENT")));
    QVERIFY(!fallbackSql.contains(QLatin1String("WHEN_CLAUSE")));
}

void I18nFkTest::damengTriggerDefinitionPreservesLeadingCommentsWithoutDuplicateCreate() {
    const QString banner = QStringLiteral(
        "-- -------------------------------------------------------------\n"
        "-- 16. 触发器\n"
        "-- -------------------------------------------------------------\n");
    const QString body = QStringLiteral(
        "CREATE OR REPLACE TRIGGER trg_test_salary_log\n"
        "AFTER UPDATE OF salary ON t_test_emp\n"
        "FOR EACH ROW\n"
        "WHEN (NEW.salary <> OLD.salary)\n"
        "BEGIN\n"
        "    INSERT INTO t_test_salary_log(log_id, emp_id, old_salary, new_salary, change_time)\n"
        "    VALUES (seq_test_salary_log.NEXTVAL, :OLD.emp_id, :OLD.salary, :NEW.salary, SYSDATE);\n"
        "END;");
    const QString fullDdl = banner + body;

    QVERIFY(sqlStartsWithKeyword(fullDdl, QLatin1String("CREATE")));
    QVERIFY(!sqlStartsWithKeyword(QStringLiteral("CREATE_FOO x"), QLatin1String("CREATE")));
    QVERIFY(!sqlStartsWithKeyword(QStringLiteral("/* unclosed"), QLatin1String("CREATE")));
    QCOMPARE(ensureCreateDdlPrefix(fullDdl), fullDdl);
    QCOMPARE(ensureCreateDdlPrefix(QStringLiteral("/* c1 */\n-- c2\nTRIGGER t1 BEGIN NULL; END;")),
             QStringLiteral("/* c1 */\n-- c2\nCREATE OR REPLACE TRIGGER t1 BEGIN NULL; END;"));
    QCOMPARE(ensureCreateDdlPrefix(QStringLiteral("TRIGGER t1 BEGIN NULL; END;")),
             QStringLiteral("CREATE OR REPLACE TRIGGER t1 BEGIN NULL; END;"));
    QCOMPARE(ensureCreateDdlPrefix(QStringLiteral("   -- only comment\n")),
             QStringLiteral("-- only comment"));
    QCOMPARE(ensureCreateDdlPrefix(QStringLiteral("   \n")), QString());

    struct MockDamengTriggerDefDb final : Database {
        QString ddl;
        bool useSourceRows = false;
        QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
            QueryResult r;
            if (sql.contains(QLatin1String("DBMS_METADATA.GET_DDL"), Qt::CaseInsensitive)) {
                r.columns = {"DDL"};
                r.rows.push_back({ddl});
                return r;
            }
            if (sql.contains(QLatin1String("SYS.ALL_SOURCE"), Qt::CaseInsensitive)) {
                r.columns = {"TEXT"};
                for (const QString &line : ddl.split(QLatin1Char('\n')))
                    r.rows.push_back({line});
                return r;
            }
            if (sql.contains(QLatin1String("all_triggers"), Qt::CaseInsensitive)) {
                r.columns = {"TABLE_NAME", "TABLE_OWNER", "STATUS", "T", "E"};
                r.rows.push_back({"t_test_emp", "testaaa", "ENABLED", "", ""});
                return r;
            }
            return r;
        }
        QStringList tables() override { return {}; }
        QString serverVersion() override { return QStringLiteral("DM8"); }
    };

    for (const bool readOnly : {false, true}) {
        MockDamengTriggerDefDb db;
        db.ddl = fullDdl;
        db.useSourceRows = readOnly;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dameng;
        profile.readOnly = readOnly;
        profile.user = QStringLiteral("testaaa");

        CatalogNode node;
        node.kind = QStringLiteral("trigger");
        node.schema = QStringLiteral("testaaa");
        node.name = node.object = QStringLiteral("trg_test_salary_log");

        const auto def = readTriggerDefinition(db, profile, node, cancellation());
        QVERIFY(def.sql.startsWith(QStringLiteral("-- ---")));
        QVERIFY(!def.sql.startsWith(QStringLiteral("CREATE OR REPLACE --"), Qt::CaseInsensitive));
        QCOMPARE(def.sql.count(QStringLiteral("CREATE OR REPLACE"), Qt::CaseInsensitive), 1);

        quesail::sql::compiler::LanguageOptions opts;
        opts.extension = quesail::sql::compiler::SqlExtension::Dameng;
        const auto outline = quesail::sql::compiler::outlineSql(
            quesail::sql::compiler::Dialect::Oracle, def.sql.toStdString(), opts);
        QVERIFY(!outline.partial);
        QCOMPARE(outline.roots.size(), std::size_t{1});
        const QString rootLabel = QString::fromStdString(outline.roots.front().label);
        QVERIFY2(rootLabel.contains(QStringLiteral("TRIGGER"), Qt::CaseInsensitive) &&
                     rootLabel.contains(QStringLiteral("trg_test_salary_log"), Qt::CaseInsensitive),
                 qPrintable(rootLabel));
    }
}

#endif

QTEST_GUILESS_MAIN(I18nFkTest)
#include "i18n_fk_test.moc"
