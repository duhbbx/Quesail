// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_locate.hpp"

#include "components.hpp"
#include "connection_controller.hpp"
#include "data_pane.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "quesail/credentials.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/i18n.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/query_service.hpp"

#include <QAction>
#include <QHash>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPair>
#include <QSplitter>
#include <QTreeWidgetItem>

#include <algorithm>

namespace quesail::ui {

QVector<quesail::CatalogNode> buildNavigationLocatePath(const quesail::ConnectionProfile &profile,
                                                        const quesail::CachedObjectName &match,
                                                        const QJsonObject &tableSettings) {
    if (match.kind == QLatin1String("connection"))
        return {};
    using quesail::DatabaseKind;
    const auto driver = profile.driver;
    const bool sparkCatalog = quesail::usesSparkObjectDialect(driver) &&
        (driver == DatabaseKind::SparkSql || !match.database.isEmpty());
    const bool schemaAtRoot = driver != DatabaseKind::Kylin && !sparkCatalog &&
        (quesail::usesSchemaAtConnection(driver) || quesail::isManualJdbc(driver) ||
         driver == DatabaseKind::DuckDb || driver == DatabaseKind::IvorySql) &&
        !quesail::hasGaussDatabaseNode(driver) &&
        driver != DatabaseKind::Snowflake && driver != DatabaseKind::DatabricksSql;
    const bool hasDatabase = !schemaAtRoot && driver != DatabaseKind::Access;
    const bool hasSchema = schemaAtRoot || driver == DatabaseKind::KwDb || driver == DatabaseKind::Kylin ||
        sparkCatalog || quesail::usesNativePostgres(driver) || quesail::isTrinoFamily(driver) ||
        driver == DatabaseKind::SQLServer || quesail::hasGaussDatabaseNode(driver) ||
        usesPostgresDatabaseCatalogJdbc(driver) ||
        driver == DatabaseKind::Snowflake || driver == DatabaseKind::DatabricksSql;
    quesail::CatalogNode scope;
    if (sparkCatalog && driver == DatabaseKind::Kyuubi)
        scope.tableProperties[QStringLiteral("kyuubiSparkCatalog")] = true;
    if (driver == DatabaseKind::SQLite) {
        scope.database = scope.schema = QStringLiteral("main");
    } else if (driver == DatabaseKind::DuckDb) {
        scope.database = profile.database;
    } else if (hasDatabase) {
        scope.database = (match.kind == QLatin1String("database") || match.kind == QLatin1String("redisDatabase"))
            ? match.name : match.database;
        if (scope.database.isEmpty())
            scope.database = profile.database;
    }
    if (hasSchema)
        scope.schema = match.kind == QLatin1String("schema") ? match.name : match.schema;
    QVector<quesail::CatalogNode> path;
    auto add = [&](const QString &kind, const QString &name, bool folder) {
        auto node = scope;
        node.kind = kind;
        node.name = name;
        node.expandable = folder;
        path.push_back(std::move(node));
    };
    if (hasDatabase && !scope.database.isEmpty())
        add(quesail::isRedisFamily(driver) ? QStringLiteral("redisDatabase") : QStringLiteral("database"),
            scope.database, true);
    if (match.kind == QLatin1String("database") || match.kind == QLatin1String("redisDatabase"))
        return path;
    if (hasSchema && (!scope.schema.isEmpty() || quesail::isSpanner(driver)))
        add(QStringLiteral("schema"), scope.schema.isEmpty() ? QStringLiteral("默认 Schema") : scope.schema, true);
    if (match.kind == QLatin1String("schema"))
        return path;
    if (match.kind == QLatin1String("querySnippet") || match.kind == QLatin1String("queryLibraryFile")) {
        add(quesail::isMySqlFamily(driver) ? QStringLiteral("querySnippets") : QStringLiteral("queryLibrary"),
            QStringLiteral("查询库"), true);
        add(match.kind, match.name, false);
        path.last().database = match.database;
        path.last().schema = match.schema;
        path.last().key = match.fingerprint;
        return path;
    }

    static const QHash<QString, QPair<QString, QString>> folders{
        {QStringLiteral("table"), {QStringLiteral("tables"), QStringLiteral("表")}},
        {QStringLiteral("view"), {QStringLiteral("views"), QStringLiteral("视图")}},
        {QStringLiteral("materializedView"), {QStringLiteral("materializedViews"), QStringLiteral("物化视图")}},
        {QStringLiteral("function"), {QStringLiteral("functions"), QStringLiteral("函数")}},
        {QStringLiteral("procedure"), {QStringLiteral("procedures"), QStringLiteral("存储过程")}},
        {QStringLiteral("index"), {QStringLiteral("indexes"), QStringLiteral("索引")}},
        {QStringLiteral("trigger"), {QStringLiteral("triggers"), QStringLiteral("触发器")}},
        {QStringLiteral("package"), {QStringLiteral("packages"), QStringLiteral("包")}},
        {QStringLiteral("sequence"), {QStringLiteral("sequences"), QStringLiteral("序列")}},
        {QStringLiteral("column"), {QStringLiteral("columns"), QStringLiteral("字段")}},
        {QStringLiteral("event"), {QStringLiteral("events"), QStringLiteral("事件")}},
        {QStringLiteral("type"), {QStringLiteral("types"), QStringLiteral("类型")}},
        {QStringLiteral("synonym"), {QStringLiteral("synonyms"), QStringLiteral("同义词")}},
        {QStringLiteral("statistic"), {QStringLiteral("statistics"), QStringLiteral("统计信息")}},
    };
    auto addFolder = [&](const QString &kind) {
        const auto folder = folders.constFind(kind);
        if (folder != folders.cend())
            add(folder->first, folder->second, true);
    };
    auto addTableGroup = [&](const QString &kind, const QString &name) {
        if (kind != QLatin1String("table"))
            return;
        const auto settings = tableSettings.value(NavigationPane::tableSettingsKey(profile.id, scope)).toObject();
        const auto group = settings[QStringLiteral("members")].toObject().value(name).toString();
        if (!group.isEmpty() && settings[QStringLiteral("groups")].toArray().contains(group))
            add(QStringLiteral("tableGroup"), group, true);
    };
    if (!match.parent.isEmpty()) {
        const auto parentKind = match.parentKind.isEmpty() ? QStringLiteral("table") : match.parentKind;
        addFolder(parentKind);
        addTableGroup(parentKind, match.parent);
        add(parentKind, match.parent, false);
    }
    addFolder(match.kind);
    addTableGroup(match.kind, match.name);
    add(driver == DatabaseKind::SQLite && match.kind == QLatin1String("function")
            ? QStringLiteral("builtin") : match.kind,
        match.name, match.kind == QLatin1String("package"));
    path.last().key = match.fingerprint;
    return path;
}

QTreeWidgetItem *matchNavigationPathChild(QTreeWidgetItem *parent,
                                          const quesail::CatalogNode &target) {
    if (!parent)
        return nullptr;
    QTreeWidgetItem *fpCandidate = nullptr;
    bool fpAmbiguous = false;
    QTreeWidgetItem *ciCandidate = nullptr;
    bool ciAmbiguous = false;
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *child = parent->child(i);
        const auto data = child->data(0, CatalogRole);
        if (!data.isValid() || child->isHidden())
            continue;
        const auto node = data.value<quesail::CatalogNode>();
        if (node.kind != target.kind)
            continue;
        if (node.kind == QLatin1String("database") || node.kind == QLatin1String("redisDatabase")) {
            if (node.database == target.database)
                return child;
            if (node.database.compare(target.database, Qt::CaseInsensitive) == 0) {
                ciAmbiguous |= ciCandidate != nullptr;
                ciCandidate = child;
            }
            continue;
        }
        if (target.expandable && target.kind != QLatin1String("tableGroup") &&
            target.kind != QLatin1String("schema") && target.kind != QLatin1String("package")) {
            return child;
        }
        const bool exactName = node.name == target.name ||
            (quesail::isRoutineObject(node.kind) && node.object == target.name);
        if (exactName) {
            if (target.key.isEmpty())
                return child;
            auto identity = node.key;
            auto kind = node.kind;
            if (kind == QLatin1String("builtin")) {
                kind = QStringLiteral("function");
                identity = node.name + QLatin1Char(':') +
                    (node.tableProperties.contains(QStringLiteral("argumentCount"))
                         ? node.tableProperties.value(QStringLiteral("argumentCount")).toString()
                         : node.detail.mid(QStringLiteral("args=").size()).section(QStringLiteral(" · "), 0, 0));
            }
            if (!identity.isEmpty() &&
                quesail::metadataObjectFingerprint(kind, node.schema, identity) == target.key)
                return child;
            fpAmbiguous |= fpCandidate != nullptr;
            fpCandidate = child;
            continue;
        }
        const bool ciName = node.name.compare(target.name, Qt::CaseInsensitive) == 0 ||
            (quesail::isRoutineObject(node.kind) && node.object.compare(target.name, Qt::CaseInsensitive) == 0);
        if (ciName) {
            ciAmbiguous |= ciCandidate != nullptr;
            ciCandidate = child;
        }
    }
    if (fpCandidate)
        return fpAmbiguous ? nullptr : fpCandidate;
    return ciAmbiguous ? nullptr : ciCandidate;
}

void openAndLocateObjectInNavigation(MainWindow *window,
                                     const QString &profileId,
                                     const quesail::CachedObjectName &target) {
    if (!window || !window->navigation_ || profileId.isEmpty() || target.name.trimmed().isEmpty())
        return;

    if (window->navigation_->isHidden()) {
        if (auto *act = window->findChild<QAction *>(QStringLiteral("menuConnectionResources"))) {
            if (act->isCheckable() && !act->isChecked())
                act->setChecked(true);
            else
                window->navigation_->setVisible(true);
        } else {
            window->navigation_->setVisible(true);
        }
    }

    auto *connItem = window->navigation_->connectionItem(profileId);
    const auto it = std::find_if(window->profiles_.cbegin(), window->profiles_.cend(),
                                 [&](const auto &p) { return p.id == profileId; });
    if (it == window->profiles_.cend() || !connItem) {
        if (window->status_)
            window->status_->setText(quesail::trText(QStringLiteral("找不到目标对象所属的连接")));
        return;
    }

    const bool connected = window->service_.isConnected(profileId) || connItem->data(0, LoadedRole).toBool();
    if (!connected) {
        quesail::ConnectionProfile copy = *it;
        const bool canSilent = quesail::isFileDatabase(copy.driver) ||
            copy.credentialSource == quesail::CredentialSource::Passwordless ||
            quesail::usesExternalDatabaseAuth(copy) ||
            (window->connectionController_ && window->connectionController_->prepareSilentCredentials(copy));
        if (!canSilent) {
            window->navigation_->selectItem(connItem, true);
            window->navigation_->focusTree();
            if (window->status_) {
                window->status_->setText(
                    quesail::trText(QStringLiteral("连接 %1 需要输入密码，请先连接后再定位对象")).arg(copy.name));
            }
            return;
        }
    }

    window->navigation_->locateObject(profileId, target);
}

void navigateFromSqlEditor(MainWindow *window,
                           const QString &profileId,
                           const QString &database,
                           const QString &fallbackSchema,
                           const QString &navSchema,
                           const QString &navObject,
                           bool openDesign,
                           const QString &kind) {
    if (!window || profileId.isEmpty() || navObject.trimmed().isEmpty() || window->service_.operationBusy())
        return;
    const auto p = std::find_if(window->profiles_.cbegin(), window->profiles_.cend(),
                                [&](const auto &cand) { return cand.id == profileId; });
    if (p == window->profiles_.cend())
        return;

    QString normalizedKind = kind;
    if (normalizedKind == QLatin1String("package_function"))
        normalizedKind = QStringLiteral("function");
    else if (normalizedKind == QLatin1String("package_procedure"))
        normalizedKind = QStringLiteral("procedure");
    else if (normalizedKind == QLatin1String("package"))
        normalizedKind = QStringLiteral("packageSpec");

    const bool isView = normalizedKind == QLatin1String("view") || normalizedKind == QLatin1String("materializedView");
    const bool isSourceObj = normalizedKind == QLatin1String("function") ||
        normalizedKind == QLatin1String("procedure") ||
        normalizedKind == QLatin1String("trigger") ||
        normalizedKind == QLatin1String("sequence") ||
        normalizedKind == QLatin1String("packageSpec") ||
        normalizedKind == QLatin1String("packageBody") ||
        normalizedKind == QLatin1String("event");

    quesail::CatalogNode node;
    node.kind = (isView || isSourceObj) ? normalizedKind : QStringLiteral("table");
    node.database = database;
    node.schema = navSchema.isEmpty() ? fallbackSchema : navSchema;
    node.name = node.object = navObject.trimmed();

    if (node.kind == QLatin1String("table")) {
        if (openDesign)
            window->openTableDesigner(profileId, node, true);
        else
            window->createDataPane(*p, node)->requestRefresh();
    } else if (isView) {
        if (openDesign)
            window->openSource(profileId, node, true);
        else
            window->createDataPane(*p, node)->requestRefresh();
    } else if (quesail::supportsSourceDesign(p->driver, node) ||
               ((p->driver == quesail::DatabaseKind::OpenGauss || p->driver == quesail::DatabaseKind::GaussDb) &&
                quesail::isRoutineObject(node.kind))) {
        window->openSource(profileId, node, true);
    } else if (quesail::supportsObjectProperties(p->driver, node.kind)) {
        window->showObjectProperties(profileId, node);
    }
}

} // namespace quesail::ui

void NavigationPane::locateObject(const QString &profileId, const quesail::CachedObjectName &target) {
    if (profileId.isEmpty() || target.name.trimmed().isEmpty())
        return;
    const auto p = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                [&](const auto &entry) { return entry.id == profileId; });
    if (p == profiles_.cend() || !connectionItem(profileId)) {
        emit statusChanged(quesail::trText(QStringLiteral("找不到目标对象所属的连接")));
        return;
    }

    quesail::CachedObjectName effective = target;
    bool degradedToOwner = false;
    if (effective.kind == QLatin1String("column") && !objectNavigation_.showColumns &&
        !effective.parent.trimmed().isEmpty()) {
        effective.kind = effective.parentKind.trimmed().isEmpty()
            ? QStringLiteral("table") : effective.parentKind.trimmed();
        effective.name = effective.parent.trimmed();
        effective.parent.clear();
        effective.parentKind.clear();
        effective.fingerprint.clear();
        degradedToOwner = true;
    }

    auto path = quesail::ui::buildNavigationLocatePath(*p, effective, tableSettings_);
    if (path.isEmpty()) {
        if (auto *conn = connectionItem(profileId)) {
            selectItem(conn, true);
            focusTree();
        }
        return;
    }

    search_->clear();
    cancelFolderNavigation();
    cachedLocation_ = CachedLocation{profileId, std::move(path), {}, {}};
    advanceCachedLocation();
    focusTree();
    if (degradedToOwner) {
        emit statusChanged(
            quesail::trText(QStringLiteral("已定位到所属对象 %1（导航树未开启字段显示）")).arg(effective.name));
    }
}
