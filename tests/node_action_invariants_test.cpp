// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/node_actions.hpp"
#include "quesail/database_types.hpp"
#include <QSet>
#include <QStringList>
#include <QtTest>

class NodeActionInvariantsTest final : public QObject {
    Q_OBJECT
private slots:
    void exhaustiveDriverNodeActionPolicyInvariants() {
        using namespace quesail;
        const QStringList kinds{
            QStringLiteral("connection"), QStringLiteral("group"),
            QStringLiteral("database"), QStringLiteral("schema"),
            QStringLiteral("tables"), QStringLiteral("tableGroup"), QStringLiteral("table"),
            QStringLiteral("views"), QStringLiteral("view"),
            QStringLiteral("materializedViews"), QStringLiteral("materializedView"),
            QStringLiteral("columns"), QStringLiteral("column"),
            QStringLiteral("indexes"), QStringLiteral("index"),
            QStringLiteral("constraints"), QStringLiteral("constraint"),
            QStringLiteral("primaryKeys"), QStringLiteral("primaryKey"),
            QStringLiteral("foreignKeys"), QStringLiteral("foreignKey"),
            QStringLiteral("checks"), QStringLiteral("check"),
            QStringLiteral("triggers"), QStringLiteral("trigger"),
            QStringLiteral("functions"), QStringLiteral("function"),
            QStringLiteral("procedures"), QStringLiteral("procedure"),
            QStringLiteral("packages"), QStringLiteral("package"), QStringLiteral("packageBody"),
            QStringLiteral("sequences"), QStringLiteral("sequence"),
            QStringLiteral("partitions"), QStringLiteral("partition"),
            QStringLiteral("events"), QStringLiteral("event"),
            QStringLiteral("types"), QStringLiteral("type"),
            QStringLiteral("domains"), QStringLiteral("domain"),
            QStringLiteral("tablespaces"), QStringLiteral("tablespace"),
            QStringLiteral("redisDatabase"), QStringLiteral("redisKeys"), QStringLiteral("redisKey"),
            QStringLiteral("mongoCollections"), QStringLiteral("mongoCollection")};

        static const QSet<int> kConnectionOnly{
            int(NodeAction::NewConnection), int(NodeAction::ViewConnection),
            int(NodeAction::DuplicateConnection), int(NodeAction::NewGroup),
            int(NodeAction::ServerAccounts), int(NodeAction::ServerDashboard),
            int(NodeAction::Connect),
            int(NodeAction::Disconnect), int(NodeAction::DisconnectAll),
            int(NodeAction::EditConnection), int(NodeAction::ToggleAutoConnect), int(NodeAction::RenameConnection),
            int(NodeAction::MoveConnection), int(NodeAction::DeleteConnection),
            int(NodeAction::ImportConnections), int(NodeAction::ExportConnection),
            int(NodeAction::FlushRedisAllDatabases), int(NodeAction::OpenQueryLibrary)};

        static const QSet<QString> kNoNewQueryKinds{
            QStringLiteral("constraint"), QStringLiteral("primaryKey"),
            QStringLiteral("foreignKey"), QStringLiteral("check"),
            QStringLiteral("column"), QStringLiteral("index"),
            QStringLiteral("trigger"), QStringLiteral("partition"),
            QStringLiteral("sequence")};

        QStringList rawReport;
        QStringList sanitizedReport;
        for (const auto &entry : driverRegistry()) {
            for (bool opened : {false, true}) {
                for (const auto &kind : kinds) {
                    const auto rawByKind = rawNodeActions(kind, opened, entry.id);
                    for (const auto v : findNodeActionPolicyViolations(rawByKind, kind, entry.id)) {
                        rawReport << QStringLiteral("raw(kind) %1 | %2 | opened=%3 | %4")
                                         .arg(entry.name, kind, opened ? QStringLiteral("1") : QStringLiteral("0"),
                                              nodeActionName(v));
                    }

                    CatalogNode node;
                    node.kind = kind;
                    node.database = QStringLiteral("app_db");
                    node.schema = QStringLiteral("public");
                    node.object = node.name = QStringLiteral("sample_obj");
                    const auto rawByNode = rawNodeActions(node, opened, entry.id);
                    for (const auto v : findNodeActionPolicyViolations(rawByNode, kind, entry.id)) {
                        rawReport << QStringLiteral("raw(node) %1 | %2 | opened=%3 | %4")
                                         .arg(entry.name, kind, opened ? QStringLiteral("1") : QStringLiteral("0"),
                                              nodeActionName(v));
                    }

                    const auto clean = nodeActions(node, opened, entry.id);
                    if (!clean.isEmpty() && clean.first() == NodeAction::Separator)
                        sanitizedReport << QStringLiteral("leading sep: %1 | %2").arg(entry.name, kind);
                    if (!clean.isEmpty() && clean.last() == NodeAction::Separator)
                        sanitizedReport << QStringLiteral("trailing sep: %1 | %2").arg(entry.name, kind);
                    QSet<int> seen;
                    for (int i = 0; i < clean.size(); ++i) {
                        const auto action = clean.at(i);
                        if (action == NodeAction::Separator) {
                            if (i > 0 && clean.at(i - 1) == NodeAction::Separator)
                                sanitizedReport << QStringLiteral("double sep: %1 | %2").arg(entry.name, kind);
                            continue;
                        }
                        if (seen.contains(int(action)))
                            sanitizedReport << QStringLiteral("dup %1: %2 | %3").arg(nodeActionName(action), entry.name, kind);
                        seen.insert(int(action));
                        const bool allowedOnGroup = kind == QLatin1String("group") &&
                            (action == NodeAction::NewConnection || action == NodeAction::NewGroup);
                        if (kind != QLatin1String("connection") && !allowedOnGroup && kConnectionOnly.contains(int(action)))
                            sanitizedReport << QStringLiteral("conn leak %1: %2 | %3").arg(nodeActionName(action), entry.name, kind);
                        if (kNoNewQueryKinds.contains(kind) && action == NodeAction::NewQuery)
                            sanitizedReport << QStringLiteral("NewQuery leak: %1 | %2").arg(entry.name, kind);
                    }
                }
            }
        }
        rawReport.removeDuplicates();
        sanitizedReport.removeDuplicates();
        if (!rawReport.isEmpty()) {
            QSet<QString> uniquePairs;
            for (const auto &line : rawReport) {
                const auto parts = line.split(QLatin1String(" | "));
                if (parts.size() >= 4) {
                    const auto drv = parts.at(0).mid(parts.at(0).indexOf(QLatin1Char(' ')) + 1);
                    uniquePairs.insert(parts.at(1) + QLatin1String(" | ") + parts.at(3) + QLatin1String(" (e.g. ") + drv + QLatin1Char(')'));
                }
            }
            QHash<QString, QStringList> grouped;
            for (const auto &line : rawReport) {
                const auto parts = line.split(QLatin1String(" | "));
                if (parts.size() >= 4) {
                    const auto drv = parts.at(0).mid(parts.at(0).indexOf(QLatin1Char(' ')) + 1);
                    const auto key = parts.at(1) + QLatin1String(" | ") + parts.at(3);
                    if (!grouped[key].contains(drv)) grouped[key] << drv;
                }
            }
            QStringList keys = grouped.keys();
            keys.sort();
            for (const auto &key : keys) {
                const auto &drvs = grouped[key];
                qWarning().noquote() << QStringLiteral("VIOLATION %1 | %2 drivers | %3").arg(key).arg(drvs.size()).arg(drvs.mid(0, 5).join(QStringLiteral(", ")));
            }
        }
        QVERIFY2(sanitizedReport.isEmpty(), qPrintable(sanitizedReport.join(QLatin1Char('\n'))));
        QVERIFY2(rawReport.isEmpty(), qPrintable(QStringLiteral("%1 raw policy violation(s):\n%2")
                                                     .arg(rawReport.size())
                                                     .arg(rawReport.join(QLatin1Char('\n')))));
    }

    void openGaussConstraintAndIndexMenusExcludeNewQuery() {
        using namespace quesail;
        for (const auto drv : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                               DatabaseKind::MogDb, DatabaseKind::Vastbase,
                               DatabaseKind::Firebird, DatabaseKind::DuckDb,
                               DatabaseKind::ClickHouse}) {
            CatalogNode constraint;
            constraint.kind = QStringLiteral("constraint");
            constraint.database = QStringLiteral("opengauss");
            constraint.schema = QStringLiteral("public");
            constraint.object = constraint.name = QStringLiteral("ds_pkey");
            const auto constraintMenu = nodeActions(constraint, true, drv);
            QVERIFY2(!constraintMenu.contains(NodeAction::NewQuery), qPrintable(databaseKindKey(drv)));
            QVERIFY2(constraintMenu.contains(NodeAction::CopyName), qPrintable(databaseKindKey(drv)));

            CatalogNode index;
            index.kind = QStringLiteral("index");
            index.database = QStringLiteral("opengauss");
            index.schema = QStringLiteral("public");
            index.object = index.name = QStringLiteral("ds_idx");
            const auto indexMenu = nodeActions(index, true, drv);
            QVERIFY2(!indexMenu.contains(NodeAction::NewQuery), qPrintable(databaseKindKey(drv)));
            QVERIFY2(indexMenu.contains(NodeAction::CopyName), qPrintable(databaseKindKey(drv)));
        }
    }

    void openGaussTableMenuMatchesFullRdbmsSet() {
        using namespace quesail;
        using A = NodeAction;
        const auto tableMenu = nodeActions(QStringLiteral("table"), true, DatabaseKind::OpenGauss);
        for (const A expected : {A::Preview, A::FastOpen, A::AlterTable, A::NewTable, A::DropTable,
                                 A::DropCascade, A::DeleteRows, A::CopyTable, A::TablePermissions,
                                 A::ImportTable, A::ExportTable, A::GenerateTableData, A::Dictionary,
                                 A::DumpTable, A::GenerateSql, A::MaintainTable, A::TableModel,
                                 A::TableBI, A::ManageTableGroup, A::ToggleFavoriteTable,
                                 A::RenameTable, A::Definition, A::ObjectProperties,
                                 A::Refresh, A::CopyName}) {
            QVERIFY2(tableMenu.contains(expected),
                     qPrintable(QStringLiteral("OpenGauss table menu missing action %1").arg(int(expected))));
        }

        const auto folderMenu = nodeActions(QStringLiteral("tables"), true, DatabaseKind::OpenGauss);
        for (const A expected : {A::NewTable, A::ImportTable, A::ExportTable, A::DumpDatabaseSql,
                                 A::GenerateTableData, A::Dictionary, A::TableModel,
                                 A::ManageTableGroup, A::PasteTable, A::Refresh}) {
            QVERIFY2(folderMenu.contains(expected),
                     qPrintable(QStringLiteral("OpenGauss tables menu missing action %1").arg(int(expected))));
        }
    }

    void sanitizerRemovesOutOfScopeDuplicatesAndEdgeSeparators() {
        using namespace quesail;
        using A = NodeAction;
        const QVector<A> messy{
            A::Separator, A::Connect, A::NewQuery, A::Definition, A::Separator, A::Separator,
            A::Definition, A::CopyName, A::DropTable, A::Separator};
        const auto cleaned = sanitizeNodeActions(messy, QStringLiteral("constraint"));
        const QVector<A> expected{A::Definition, A::Separator, A::CopyName};
        QCOMPARE(cleaned, expected);
    }

    void exhaustiveSqlNavigationCapabilitiesInvariants() {
        using namespace quesail;
        using A = NodeAction;

        const QVector<A> universalTableActions{
            A::Preview, A::FastOpen, A::TableViews, A::NewQuery, A::Definition,
            A::ManageTableGroup, A::ToggleFavoriteTable, A::CopyTableReference,
            A::Refresh, A::CopyName};

        QStringList failures;
        int sqlCount = 0;
        for (const auto &entry : driverRegistry()) {
            const auto drv = entry.id;
            if (!isSqlTabularNavigationDriver(drv))
                continue;
            ++sqlCount;
            const auto caps = sqlNavigationCapabilities(drv);
            if (!caps.isSqlTabular) {
                failures << QStringLiteral("%1: isSqlTabular=false").arg(entry.name);
                continue;
            }

            CatalogNode tableNode;
            tableNode.kind = QStringLiteral("table");
            tableNode.database = QStringLiteral("app_db");
            tableNode.schema = QStringLiteral("app_schema");
            tableNode.object = tableNode.name = QStringLiteral("orders");
            if (drv == DatabaseKind::CnosDb)
                tableNode.detail = QStringLiteral("TSKV");
            else if (drv == DatabaseKind::IoTDb)
                tableNode.tableProperties.insert(QStringLiteral("iotdbTable"), true);
            else if (drv == DatabaseKind::Tdengine)
                tableNode.tableProperties.insert(QStringLiteral("tdengineTableKind"), QStringLiteral("NORMAL_TABLE"));
            else if (drv == DatabaseKind::BigQuery)
                tableNode.detail = QStringLiteral("TABLE");
            else if (drv == DatabaseKind::Access) {
                tableNode.key = QStringLiteral("orders");
                tableNode.tableProperties.insert(QStringLiteral("accessLinked"), false);
            } else if (drv == DatabaseKind::ManticoreSearch) {
                tableNode.database.clear();
                tableNode.schema.clear();
                tableNode.tableProperties.insert(QStringLiteral("manticoreType"), QStringLiteral("rt"));
            }

            const auto tableMenu = nodeActions(tableNode, true, drv);
            for (const A expected : universalTableActions) {
                if (!tableMenu.contains(expected))
                    failures << QStringLiteral("%1 | table missing universal %2").arg(entry.name, nodeActionName(expected));
            }
            if (tableMenu.count(A::Separator) < 2)
                failures << QStringLiteral("%1 | table has <2 separators (%2)").arg(entry.name).arg(tableMenu.count(A::Separator));

            const auto checkExact = [&](const QString &scope, const QVector<A> &menu, A action, bool expected) {
                if (menu.contains(action) != expected) {
                    failures << QStringLiteral("%1 | %2 action %3 expected=%4 got=%5")
                                    .arg(entry.name, scope, nodeActionName(action),
                                         expected ? QStringLiteral("1") : QStringLiteral("0"),
                                         menu.contains(action) ? QStringLiteral("1") : QStringLiteral("0"));
                }
            };

            checkExact(QStringLiteral("table"), tableMenu, A::AlterTable, caps.canAlterTable);
            checkExact(QStringLiteral("table"), tableMenu, A::NewTable, caps.canCreateTable);
            checkExact(QStringLiteral("table"), tableMenu, A::RenameTable, caps.canRenameTable);
            checkExact(QStringLiteral("table"), tableMenu, A::DropTable, caps.canDropTable);
            checkExact(QStringLiteral("table"), tableMenu, A::DropCascade, caps.canDropCascade);
            checkExact(QStringLiteral("table"), tableMenu, A::CopyTable, caps.canCopyTable);
            checkExact(QStringLiteral("table"), tableMenu, A::ImportTable, caps.canImportTable);
            checkExact(QStringLiteral("table"), tableMenu, A::ExportTable, caps.canExportTable);
            checkExact(QStringLiteral("table"), tableMenu, A::DumpTable, caps.canDumpTable);
            const bool expectGenSql = caps.canGenerateSql ||
                                      supportsCatalogDdl(drv, tableNode, CatalogDdl::Create) ||
                                      supportsCatalogDdl(drv, tableNode, CatalogDdl::Drop);
            checkExact(QStringLiteral("table"), tableMenu, A::GenerateSql, expectGenSql);
            checkExact(QStringLiteral("table"), tableMenu, A::GenerateTableData, caps.canGenerateData);
            checkExact(QStringLiteral("table"), tableMenu, A::Dictionary, caps.canDictionary);
            checkExact(QStringLiteral("table"), tableMenu, A::MaintainTable, caps.canMaintainTable);
            checkExact(QStringLiteral("table"), tableMenu, A::TablePermissions, caps.canTablePermissions);
            checkExact(QStringLiteral("table"), tableMenu, A::TableModel, caps.canTableModel);
            checkExact(QStringLiteral("table"), tableMenu, A::TableBI, caps.canTableBI);
            checkExact(QStringLiteral("table"), tableMenu, A::PasteTable, caps.canPasteTable);
            checkExact(QStringLiteral("table"), tableMenu, A::ShareTable, caps.canShareTable);
            checkExact(QStringLiteral("table"), tableMenu, A::ObjectProperties, caps.canObjectProperties);

            CatalogNode tablesFolder;
            tablesFolder.kind = QStringLiteral("tables");
            tablesFolder.database = QStringLiteral("app_db");
            tablesFolder.schema = QStringLiteral("app_schema");
            tablesFolder.name = QStringLiteral("Tables");
            const auto folderMenu = nodeActions(tablesFolder, true, drv);
            for (const A expected : {A::ManageTableGroup, A::Refresh}) {
                if (!folderMenu.contains(expected))
                    failures << QStringLiteral("%1 | tables missing %2").arg(entry.name, nodeActionName(expected));
            }
            checkExact(QStringLiteral("tables"), folderMenu, A::NewTable, caps.canCreateTable);
            checkExact(QStringLiteral("tables"), folderMenu, A::ExportTable, caps.canExportTable);
            checkExact(QStringLiteral("tables"), folderMenu, A::Dictionary, caps.canDictionary);
            checkExact(QStringLiteral("tables"), folderMenu, A::TableModel, caps.canTableModel);
            checkExact(QStringLiteral("tables"), folderMenu, A::PasteTable, caps.canPasteTable);

            CatalogNode nsNode;
            nsNode.kind = QStringLiteral("schema");
            nsNode.database = QStringLiteral("app_db");
            nsNode.schema = nsNode.name = QStringLiteral("app_schema");
            const auto nsMenu = nodeActions(nsNode, true, drv);
            for (const A expected : {A::DbaTools, A::DatabaseDictionary, A::TableModel, A::Refresh, A::CopyName}) {
                if (!nsMenu.contains(expected))
                    failures << QStringLiteral("%1 | schema missing %2").arg(entry.name, nodeActionName(expected));
            }
            const auto connCaps = sqlConnectionCapabilities(drv);
            const auto connMenu = nodeActions(QStringLiteral("connection"), true, drv);
            for (const A expected : {A::ViewConnection, A::EditConnection, A::ToggleAutoConnect, A::NewQuery, A::DbaTools,
                                     A::Disconnect, A::Refresh}) {
                if (!connMenu.contains(expected))
                    failures << QStringLiteral("%1 | connection missing %2").arg(entry.name, nodeActionName(expected));
            }
            checkExact(QStringLiteral("connection"), connMenu, A::NewDatabase, connCaps.canNewDatabase);
            checkExact(QStringLiteral("connection"), connMenu, A::NewSchema, connCaps.canNewSchema);
            checkExact(QStringLiteral("connection"), connMenu, A::SearchDatabase, connCaps.canSearchDatabase);
            checkExact(QStringLiteral("connection"), connMenu, A::ServerAccounts, connCaps.canServerAccounts);
            checkExact(QStringLiteral("connection"), connMenu, A::ServerDashboard, connCaps.canServerDashboard);
            checkExact(QStringLiteral("connection"), connMenu, A::BatchCompileInvalid, connCaps.canBatchCompile);

            for (const QString &nsKind : {QStringLiteral("database"), QStringLiteral("schema")}) {
                CatalogNode scopeNode;
                scopeNode.kind = nsKind;
                scopeNode.database = QStringLiteral("app_db");
                scopeNode.schema = (nsKind == QLatin1String("schema")) ? QStringLiteral("app_schema") : QString{};
                scopeNode.name = (nsKind == QLatin1String("schema")) ? QStringLiteral("app_schema") : QStringLiteral("app_db");
                if (drv == DatabaseKind::IoTDb)
                    scopeNode.tableProperties.insert(QStringLiteral("iotdbTable"), true);
                const auto nsCaps = sqlNamespaceCapabilities(drv, nsKind);
                const auto menu = nodeActions(scopeNode, true, drv);
                if (menu.count(A::Separator) < 2)
                    failures << QStringLiteral("%1 | %2 has <2 separators (%3)").arg(entry.name, nsKind).arg(menu.count(A::Separator));
                checkExact(nsKind, menu, A::NewDatabase, nsCaps.canNewDatabase);
                checkExact(nsKind, menu, A::NewSchema, nsCaps.canNewSchema);
                checkExact(nsKind, menu, A::DropNamespace, nsCaps.canDropNamespace);
                checkExact(nsKind, menu, A::DropCascade, nsCaps.canDropCascade);
                checkExact(nsKind, menu, A::NewTable, nsCaps.canNewTable);
                checkExact(nsKind, menu, A::DumpDatabaseSql, nsCaps.canDumpDatabaseSql);
                checkExact(nsKind, menu, A::DbaTools, nsCaps.canDbaTools);
                checkExact(nsKind, menu, A::DatabaseDictionary, nsCaps.canDatabaseDictionary);
                checkExact(nsKind, menu, A::TableModel, nsCaps.canTableModel);
                checkExact(nsKind, menu, A::SearchDatabase, nsCaps.canSearchDatabase);
            }

            // View & views folder
            const auto viewCaps = sqlViewCapabilities(drv, QStringLiteral("view"));
            CatalogNode viewNode;
            viewNode.kind = QStringLiteral("view");
            viewNode.database = QStringLiteral("app_db");
            viewNode.schema = QStringLiteral("app_schema");
            viewNode.object = viewNode.name = viewNode.key = QStringLiteral("v_orders");
            const auto viewMenu = nodeActions(viewNode, true, drv);
            for (const A expected : {A::Preview, A::NewQuery, A::Definition, A::Refresh, A::CopyName}) {
                if (!viewMenu.contains(expected))
                    failures << QStringLiteral("%1 | view missing %2").arg(entry.name, nodeActionName(expected));
            }
            if (viewMenu.count(A::Separator) < 1)
                failures << QStringLiteral("%1 | view has <1 separator").arg(entry.name);
            checkExact(QStringLiteral("view"), viewMenu, A::EditSource,
                       isCqlFamily(drv) ? false : viewCaps.canEdit);
            checkExact(QStringLiteral("view"), viewMenu, A::DropSource, viewCaps.canDrop);
            checkExact(QStringLiteral("view"), viewMenu, A::DropCascade,
                       isCqlFamily(drv) ? false : viewCaps.canDropCascade);
            checkExact(QStringLiteral("view"), viewMenu, A::RenameObject,
                       (isCqlFamily(drv) || !supportsObjectRename(drv, viewNode)) ? false : viewCaps.canRename);
            checkExact(QStringLiteral("view"), viewMenu, A::CompileObject,
                       isCqlFamily(drv) ? false : viewCaps.canCompile);
            checkExact(QStringLiteral("view"), viewMenu, A::GenerateSql,
                       viewCaps.canGenerateSql || supportsCatalogDdl(drv, viewNode, CatalogDdl::Create) ||
                       supportsCatalogDdl(drv, viewNode, CatalogDdl::Drop));
            checkExact(QStringLiteral("view"), viewMenu, A::ObjectProperties, viewCaps.canObjectProperties);

            const auto viewsFolderMenu = nodeActions(QStringLiteral("views"), true, drv);
            for (const A expected : {A::Refresh, A::CopyName}) {
                if (!viewsFolderMenu.contains(expected))
                    failures << QStringLiteral("%1 | views missing %2").arg(entry.name, nodeActionName(expected));
            }
            if (!isCqlFamily(drv))
                checkExact(QStringLiteral("views"), viewsFolderMenu, A::NewSource, viewCaps.canCreate);

            // Materialized view (for engines declaring MV support)
            if (supportsSourceDesign(drv, QStringLiteral("materializedView")) ||
                supportsMaterializedViewRefresh(drv)) {
                CatalogNode mvNode;
                mvNode.kind = QStringLiteral("materializedView");
                mvNode.database = QStringLiteral("app_db");
                mvNode.schema = QStringLiteral("app_schema");
                mvNode.object = mvNode.name = QStringLiteral("mv_orders");
                const auto mvMenu = nodeActions(mvNode, true, drv);
                for (const A expected : {A::Preview, A::NewQuery, A::Definition, A::Refresh, A::CopyName}) {
                    if (!mvMenu.contains(expected))
                        failures << QStringLiteral("%1 | materializedView missing %2").arg(entry.name, nodeActionName(expected));
                }
                checkExact(QStringLiteral("materializedView"), mvMenu, A::RefreshMaterializedView,
                           drv != DatabaseKind::ClickHouse && supportsMaterializedViewRefresh(drv));
            }

            // Table children invariants
            for (const QString &childKind : {QStringLiteral("columns"), QStringLiteral("column"),
                                             QStringLiteral("indexes"), QStringLiteral("index"),
                                             QStringLiteral("primaryKey"), QStringLiteral("foreignKeys"),
                                             QStringLiteral("foreignKey"), QStringLiteral("checks"),
                                             QStringLiteral("check"), QStringLiteral("constraints"),
                                             QStringLiteral("constraint")}) {
                CatalogNode cNode;
                cNode.kind = childKind;
                cNode.database = QStringLiteral("app_db");
                cNode.schema = QStringLiteral("app_schema");
                cNode.object = QStringLiteral("orders");
                cNode.name = QStringLiteral("c_item");
                const auto cCaps = sqlTableChildCapabilities(drv, childKind);
                const auto cMenu = nodeActions(cNode, true, drv);
                if (cMenu.contains(A::NewQuery))
                    failures << QStringLiteral("%1 | %2 leaked NewQuery").arg(entry.name, childKind);
                if (drv == DatabaseKind::Tdengine && (childKind == QLatin1String("indexes") || childKind == QLatin1String("index")))
                    continue;
                if (isCqlFamily(drv) && (childKind == QLatin1String("indexes") || childKind == QLatin1String("index")))
                    continue;
                if (drv == DatabaseKind::Snowflake && childKind == QLatin1String("indexes"))
                    continue;
                const bool isFolder = childKind.endsWith(QLatin1Char('s'));
                if (!isFolder) {
                    checkExact(childKind, cMenu, A::EditTableChild, cCaps.canEdit);
                    checkExact(childKind, cMenu, A::DeleteTableChild, cCaps.canDelete);
                    checkExact(childKind, cMenu, A::EnableTableChild, cCaps.canToggleState);
                    checkExact(childKind, cMenu, A::DisableTableChild, cCaps.canToggleState);
                    checkExact(childKind, cMenu, A::RefreshIndexStatistics, cCaps.canRefreshIndexStats);
                    checkExact(childKind, cMenu, A::ObjectProperties, cCaps.canObjectProperties);
                } else {
                    checkExact(childKind, cMenu, A::NewTableChild, cCaps.canCreate);
                }
            }
        }
        QVERIFY2(sqlCount > 50, qPrintable(QStringLiteral("Expected >50 SQL tabular drivers, got %1").arg(sqlCount)));
        QVERIFY2(failures.isEmpty(), qPrintable(QStringLiteral("%1 SQL navigation invariant failure(s):\n%2")
                                                    .arg(failures.size())
                                                    .arg(failures.join(QLatin1Char('\n')))));
    }

    void previouslyStarvedEnginesHaveUnifiedFullMenus() {
        using namespace quesail;
        using A = NodeAction;
        const QVector<DatabaseKind> engines{
            DatabaseKind::OpenGauss, DatabaseKind::Firebird, DatabaseKind::DuckDb,
            DatabaseKind::ClickHouse, DatabaseKind::SunDb, DatabaseKind::Oscar,
            DatabaseKind::XuguDb, DatabaseKind::Redshift, DatabaseKind::Informix,
            DatabaseKind::GBase8s, DatabaseKind::Athena, DatabaseKind::Snowflake,
            DatabaseKind::BigQuery, DatabaseKind::Spanner, DatabaseKind::SapHana,
            DatabaseKind::Trino, DatabaseKind::Doris, DatabaseKind::StarRocks,
            DatabaseKind::Databend, DatabaseKind::Db2, DatabaseKind::H2,
            DatabaseKind::Derby, DatabaseKind::HsqlDb, DatabaseKind::KwDb,
            DatabaseKind::CnosDb, DatabaseKind::IoTDb, DatabaseKind::Tdengine,
            DatabaseKind::CustomJdbc, DatabaseKind::Cassandra, DatabaseKind::SQLite,
            DatabaseKind::MySQL, DatabaseKind::PostgreSQL, DatabaseKind::Oracle,
            DatabaseKind::Dameng, DatabaseKind::SQLServer};
        for (const auto drv : engines) {
            CatalogNode table;
            table.kind = QStringLiteral("table");
            table.database = QStringLiteral("app_db");
            table.schema = QStringLiteral("app_schema");
            table.object = table.name = QStringLiteral("orders");
            if (drv == DatabaseKind::CnosDb) table.detail = QStringLiteral("TSKV");
            if (drv == DatabaseKind::IoTDb) table.tableProperties.insert(QStringLiteral("iotdbTable"), true);
            if (drv == DatabaseKind::Tdengine) table.tableProperties.insert(QStringLiteral("tdengineTableKind"), QStringLiteral("NORMAL_TABLE"));
            if (drv == DatabaseKind::BigQuery) table.detail = QStringLiteral("TABLE");

            const auto menu = nodeActions(table, true, drv);
            for (const A expected : {A::Preview, A::FastOpen, A::TableViews, A::NewQuery,
                                     A::Definition, A::ManageTableGroup, A::ToggleFavoriteTable,
                                     A::CopyTableReference, A::Refresh, A::CopyName}) {
                QVERIFY2(menu.contains(expected),
                         qPrintable(QStringLiteral("%1 missing %2").arg(databaseKindKey(drv), nodeActionName(expected))));
            }
            if (drv != DatabaseKind::CustomJdbc && drv != DatabaseKind::Athena)
                QVERIFY2(menu.contains(A::AlterTable) || drv == DatabaseKind::Cassandra,
                         qPrintable(QStringLiteral("%1 missing AlterTable").arg(databaseKindKey(drv))));
        }
    }

    void noNamespaceOpenCloseActionsAcrossAllDrivers() {
        using namespace quesail;
        using A = NodeAction;
        QVector<DatabaseKind> drivers{DatabaseKind::Unknown};
        for (const auto &entry : driverRegistry())
            drivers.append(entry.id);
        for (const auto drv : drivers) {
            for (const QString kind : {QStringLiteral("database"), QStringLiteral("schema")}) {
                for (bool opened : {false, true}) {
                    const auto actions = nodeActions(kind, opened, drv);
                    QVERIFY2(!actions.contains(A::OpenDatabase),
                             qPrintable(QStringLiteral("%1 %2 opened=%3 still exposes OpenDatabase")
                                            .arg(databaseKindKey(drv), kind).arg(int(opened))));
                    QVERIFY2(!actions.contains(A::CloseDatabase),
                             qPrintable(QStringLiteral("%1 %2 opened=%3 still exposes CloseDatabase")
                                            .arg(databaseKindKey(drv), kind).arg(int(opened))));
                }
            }
        }
    }
};

QTEST_MAIN(NodeActionInvariantsTest)
#include "node_action_invariants_test.moc"
