#include "quesail/fk_navigation.hpp"
#include "quesail/i18n.hpp"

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
}

#endif

QTEST_GUILESS_MAIN(I18nFkTest)
#include "i18n_fk_test.moc"
