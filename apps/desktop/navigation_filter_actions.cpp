// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_filter_actions.hpp"

#include "components.hpp"
#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "object_filter_dialog.hpp"
#include "quesail/catalog_filter.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/types.hpp"

#include <QMenu>
#include <QPersistentModelIndex>
#include <QTreeWidgetItem>
#include <algorithm>

namespace {

const quesail::ConnectionProfile *findProfile(const QVector<quesail::ConnectionProfile> &profiles,
                                              const QString &profileId) {
    for (int i = 0; i < int(profiles.size()); ++i) {
        if (profiles.at(i).id == profileId)
            return &profiles.at(i);
    }
    return nullptr;
}

QStringList collectFolderCandidateNames(QTreeWidgetItem *folderItem, const QString &folderKind) {
    QStringList names;
    if (!folderItem)
        return names;
    const QString expectedParent = folderKind;
    auto collect = [&](auto &&self, QTreeWidgetItem *parent) -> void {
        for (int i = 0; i < parent->childCount(); ++i) {
            QTreeWidgetItem *child = parent->child(i);
            const auto data = child->data(0, CatalogRole);
            if (!data.isValid())
                continue;
            const auto node = data.value<quesail::CatalogNode>();
            if (node.kind == QLatin1String("tableGroup") || node.kind == QLatin1String("favoriteTables")) {
                self(self, child);
                continue;
            }
            if (quesail::parentFolderKindForObjectKind(node.kind) == expectedParent && !node.name.isEmpty())
                names.append(node.name);
        }
    };
    collect(collect, folderItem);
    names.removeDuplicates();
    return names;
}

QString scopeDisplayTitle(const quesail::ConnectionProfile &profile,
                          const quesail::CatalogFilterScope &scope) {
    QStringList parts;
    parts.append(profile.name.isEmpty() ? profile.id : profile.name);
    if (!scope.database.isEmpty())
        parts.append(scope.database);
    if (!scope.schema.isEmpty() && scope.schema != scope.database)
        parts.append(scope.schema);
    if (scope.isConnectionLevel())
        parts.append(quesail::trText(QStringLiteral("连接默认")));
    return parts.join(QStringLiteral(" / "));
}

} // namespace

struct NavigationFilterAccess {
    static bool persistAndRefresh(NavigationPane &pane,
                                  QJsonObject updatedSettings,
                                  const QString &profileId,
                                  QTreeWidgetItem *reloadTarget,
                                  const QString &statusMsg) {
        if (!pane.saveTableSettings_(updatedSettings)) {
            emit pane.errorOccurred(quesail::trText(QStringLiteral("保存对象过滤器失败")),
                                    quesail::trText(QStringLiteral("无法写入本地配置文件。")));
            return false;
        }
        pane.tableSettings_ = std::move(updatedSettings);
        pane.invalidatePrefetchedCounts(profileId);
        if (reloadTarget && reloadTarget->data(0, LoadedRole).toBool()) {
            reloadTarget->setExpanded(true);
            pane.expandCatalog(reloadTarget, true);
        }
        pane.updateTreePresentation();
        if (!statusMsg.isEmpty())
            emit pane.statusChanged(statusMsg);
        return true;
    }

    static void openDialog(NavigationPane &pane,
                           const quesail::ConnectionProfile &profile,
                           const quesail::CatalogFilterScope &initialScope,
                           QTreeWidgetItem *folderItem,
                           bool allowConnectionDefaultToggle) {
        const quesail::CatalogObjectFilter exact =
            quesail::loadExactCatalogObjectFilter(pane.tableSettings_, initialScope);
        quesail::CatalogFilterScope connScope = initialScope;
        connScope.database.clear();
        connScope.schema.clear();
        const bool usingConnDefault = exact.isEmpty() && !initialScope.isConnectionLevel();
        const quesail::CatalogObjectFilter seed =
            exact.isEmpty()
                ? quesail::loadExactCatalogObjectFilter(pane.tableSettings_, connScope)
                : exact;
        const QStringList candidates = collectFolderCandidateNames(folderItem, initialScope.folderKind);

        ObjectFilterDialog dlg(profile.driver,
                               scopeDisplayTitle(profile, initialScope),
                               initialScope.folderKind,
                               seed,
                               candidates,
                               allowConnectionDefaultToggle,
                               usingConnDefault,
                               &pane);
        if (dlg.exec() != QDialog::Accepted)
            return;

        quesail::CatalogFilterScope saveScope = initialScope;
        if (allowConnectionDefaultToggle && dlg.applyToConnectionDefault()) {
            saveScope.database.clear();
            saveScope.schema.clear();
        }
        QJsonObject updated = pane.tableSettings_;
        quesail::saveCatalogObjectFilter(updated, saveScope, dlg.filter());
        QTreeWidgetItem *reloadTarget = folderItem;
        if (saveScope.isConnectionLevel() && !initialScope.isConnectionLevel()) {
            if (auto *conn = pane.connectionItem(profile.id))
                reloadTarget = conn;
        }
        const QString msg = dlg.filter().isEmpty()
                                ? quesail::trText(QStringLiteral("已清除对象过滤器"))
                                : quesail::trText(QStringLiteral("已应用对象过滤器：%1")).arg(dlg.filter().summaryText());
        persistAndRefresh(pane, std::move(updated), profile.id, reloadTarget, msg);
    }
};

namespace {

QTreeWidgetItem *owningFolderItem(QTreeWidgetItem *objectItem, const QString &expectedFolderKind) {
    QTreeWidgetItem *p = objectItem ? objectItem->parent() : nullptr;
    while (p) {
        const auto data = p->data(0, CatalogRole);
        if (data.isValid()) {
            const auto node = data.value<quesail::CatalogNode>();
            if (node.kind == expectedFolderKind ||
                (expectedFolderKind == QLatin1String("databases") && node.kind == QLatin1String("connection")) ||
                (expectedFolderKind == QLatin1String("schemas") &&
                 (node.kind == QLatin1String("connection") || node.kind == QLatin1String("database")))) {
                return p;
            }
        }
        p = p->parent();
    }
    return nullptr;
}

} // namespace

void attachNavigationCatalogFilter(const NavigationPane &pane,
                                   const QString &profileId,
                                   quesail::CatalogNode &node) {
    const auto *profile = findProfile(pane.profiles_, profileId);
    if (!profile)
        return;
    const quesail::CatalogObjectFilter filter =
        quesail::resolveCatalogObjectFilter(pane.tableSettings_, profileId, node, profile->driver);
    quesail::attachCatalogFilterToNode(node, filter);
}

void appendNavigationObjectFilterMenu(NavigationPane &pane,
                                      QMenu &menu,
                                      QTreeWidgetItem *item) {
    if (!item || pane.dialogOpen())
        return;
    const QString profileId = item->data(0, ProfileRole).toString();
    const auto *profile = findProfile(pane.profiles_, profileId);
    if (!profile)
        return;
    const auto nodeData = item->data(0, CatalogRole);
    if (!nodeData.isValid())
        return;
    const auto node = nodeData.value<quesail::CatalogNode>();
    const QPersistentModelIndex itemIdx = pane.indexFor(item);
    const bool enabled = !pane.service_.busy();

    if (node.kind == QLatin1String("connection")) {
        if (!menu.isEmpty())
            menu.addSeparator();
        QMenu *sub = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Filter,
                                              quesail::trText(QStringLiteral("对象过滤器")));
        sub->setObjectName(QStringLiteral("contextObjectFilterMenu"));
        const QString rootKind = quesail::usesSchemaAtConnection(profile->driver)
                                     ? QStringLiteral("schemas")
                                     : QStringLiteral("databases");
        const QVector<QPair<QString, QString>> entries = {
            {QStringLiteral("tables"), quesail::trText(QStringLiteral("配置表过滤器"))},
            {QStringLiteral("views"), quesail::trText(QStringLiteral("配置视图过滤器"))},
            {rootKind, rootKind == QLatin1String("schemas")
                           ? quesail::trText(QStringLiteral("配置模式过滤器"))
                           : quesail::trText(QStringLiteral("配置数据库过滤器"))}
        };
        for (const auto &entry : entries) {
            auto *act = sub->addAction(entry.second, &pane, [&pane, profileId, entry, itemIdx] {
                const auto *p = findProfile(pane.profiles_, profileId);
                if (!p) return;
                quesail::CatalogFilterScope scope;
                scope.profileId = profileId;
                scope.folderKind = entry.first;
                NavigationFilterAccess::openDialog(pane, *p, scope, pane.itemFor(itemIdx), false);
            });
            act->setEnabled(enabled);
        }
        if (quesail::hasAnyConnectionCatalogFilters(pane.tableSettings_, profileId)) {
            sub->addSeparator();
            auto *clearAll = sub->addAction(
                quesail::trText(QStringLiteral("清除此连接全部过滤器")), &pane, [&pane, profileId, itemIdx] {
                    QJsonObject updated = pane.tableSettings_;
                    quesail::clearAllConnectionCatalogFilters(updated, profileId);
                    NavigationFilterAccess::persistAndRefresh(pane, std::move(updated), profileId, pane.itemFor(itemIdx),
                                            quesail::trText(QStringLiteral("已清除此连接全部对象过滤器")));
                });
            clearAll->setEnabled(enabled);
        }
        return;
    }

    if (quesail::isFilterableCatalogFolderKind(node.kind)) {
        if (!menu.isEmpty())
            menu.addSeparator();
        QMenu *sub = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Filter,
                                              quesail::trText(QStringLiteral("过滤器")));
        sub->setObjectName(QStringLiteral("contextFolderFilterMenu"));
        quesail::CatalogFilterScope scope;
        scope.profileId = profileId;
        scope.database = node.database;
        scope.schema = node.schema;
        scope.folderKind = node.kind;
        const quesail::CatalogObjectFilter exact =
            quesail::loadExactCatalogObjectFilter(pane.tableSettings_, scope);

        auto *cfg = sub->addAction(quesail::trText(QStringLiteral("配置过滤器")), &pane,
                                   [&pane, profileId, scope, itemIdx] {
                                       const auto *p = findProfile(pane.profiles_, profileId);
                                       if (!p) return;
                                       NavigationFilterAccess::openDialog(pane, *p, scope, pane.itemFor(itemIdx), true);
                                   });
        cfg->setObjectName(QStringLiteral("contextConfigureObjectFilter"));
        cfg->setEnabled(enabled);

        if (!exact.isEmpty()) {
            auto *toggle = sub->addAction(
                exact.enabled ? quesail::trText(QStringLiteral("停用过滤器"))
                              : quesail::trText(QStringLiteral("启用过滤器")),
                &pane, [&pane, profileId, scope, exact, itemIdx] {
                    quesail::CatalogObjectFilter next = exact;
                    next.enabled = !exact.enabled;
                    QJsonObject updated = pane.tableSettings_;
                    quesail::saveCatalogObjectFilter(updated, scope, next);
                    NavigationFilterAccess::persistAndRefresh(
                        pane, std::move(updated), profileId, pane.itemFor(itemIdx),
                        next.enabled ? quesail::trText(QStringLiteral("已启用过滤器"))
                                     : quesail::trText(QStringLiteral("已停用过滤器")));
                });
            toggle->setEnabled(enabled);

            auto *clr = sub->addAction(quesail::trText(QStringLiteral("清除过滤器")), &pane,
                                       [&pane, profileId, scope, itemIdx] {
                                           QJsonObject updated = pane.tableSettings_;
                                           quesail::clearCatalogObjectFilter(updated, scope);
                                           NavigationFilterAccess::persistAndRefresh(
                                               pane, std::move(updated), profileId, pane.itemFor(itemIdx),
                                               quesail::trText(QStringLiteral("已清除过滤器")));
                                       });
            clr->setEnabled(enabled);
        }
        return;
    }

    const QString folderKind = quesail::parentFolderKindForObjectKind(node.kind);
    if (!folderKind.isEmpty() && !node.name.isEmpty()) {
        QTreeWidgetItem *folderItem = owningFolderItem(item, folderKind);
        if (!folderItem)
            return;
        const auto folderNode = folderItem->data(0, CatalogRole).value<quesail::CatalogNode>();
        quesail::CatalogFilterScope scope;
        scope.profileId = profileId;
        scope.database = (folderKind == QLatin1String("databases")) ? QString{} : folderNode.database;
        scope.schema = (folderKind == QLatin1String("databases") || folderKind == QLatin1String("schemas"))
                           ? QString{}
                           : folderNode.schema;
        scope.folderKind = folderKind;
        const QPersistentModelIndex folderIdx = pane.indexFor(folderItem);

        if (!menu.isEmpty())
            menu.addSeparator();
        QMenu *sub = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Filter,
                                              quesail::trText(QStringLiteral("过滤器")));
        sub->setObjectName(QStringLiteral("contextObjectQuickFilterMenu"));

        const QString objectName = node.name;
        auto *hideOne = sub->addAction(
            quesail::trText(QStringLiteral("在导航树中隐藏此对象")), &pane,
            [&pane, profileId, scope, objectName, folderIdx] {
                QJsonObject updated = pane.tableSettings_;
                quesail::CatalogObjectFilter filter =
                    quesail::loadExactCatalogObjectFilter(updated, scope);
                filter.enabled = true;
                if (!filter.excludePatterns.contains(objectName))
                    filter.excludePatterns.append(objectName);
                quesail::saveCatalogObjectFilter(updated, scope, filter);
                NavigationFilterAccess::persistAndRefresh(
                    pane, std::move(updated), profileId, pane.itemFor(folderIdx),
                    quesail::trText(QStringLiteral("已隐藏对象 %1")).arg(objectName));
            });
        hideOne->setObjectName(QStringLiteral("contextHideObjectInTree"));
        hideOne->setEnabled(enabled);

        const QString prefixPattern = quesail::suggestPrefixPatternForObject(objectName);
        if (!prefixPattern.isEmpty() && prefixPattern != objectName) {
            auto *hidePrefix = sub->addAction(
                quesail::trText(QStringLiteral("隐藏同前缀对象（%1）")).arg(prefixPattern), &pane,
                [&pane, profileId, scope, prefixPattern, folderIdx] {
                    QJsonObject updated = pane.tableSettings_;
                    quesail::CatalogObjectFilter filter =
                        quesail::loadExactCatalogObjectFilter(updated, scope);
                    filter.enabled = true;
                    if (!filter.excludePatterns.contains(prefixPattern))
                        filter.excludePatterns.append(prefixPattern);
                    quesail::saveCatalogObjectFilter(updated, scope, filter);
                    NavigationFilterAccess::persistAndRefresh(
                        pane, std::move(updated), profileId, pane.itemFor(folderIdx),
                        quesail::trText(QStringLiteral("已添加排除规则 %1")).arg(prefixPattern));
                });
            hidePrefix->setEnabled(enabled);
        }

        sub->addSeparator();
        auto *cfgFolder = sub->addAction(
            quesail::trText(QStringLiteral("配置所属目录过滤器")), &pane,
            [&pane, profileId, scope, folderIdx] {
                const auto *p = findProfile(pane.profiles_, profileId);
                if (!p) return;
                NavigationFilterAccess::openDialog(pane, *p, scope, pane.itemFor(folderIdx), true);
            });
        cfgFolder->setEnabled(enabled);
    }
}

void applyNavigationFilterAnnotations(const NavigationPane &pane,
                                      QTreeWidgetItem *item,
                                      QString &countText,
                                      QString &comment) {
    Q_UNUSED(countText);
    if (!item)
        return;
    const QString profileId = item->data(0, ProfileRole).toString();
    const auto *profile = findProfile(pane.profiles_, profileId);
    if (!profile)
        return;
    const auto nodeData = item->data(0, CatalogRole);
    if (!nodeData.isValid())
        return;
    const auto node = nodeData.value<quesail::CatalogNode>();
    if (!quesail::isFilterableCatalogFolderKind(node.kind) &&
        node.kind != QLatin1String("connection") &&
        node.kind != QLatin1String("database")) {
        return;
    }

    bool inherited = false;
    const quesail::CatalogObjectFilter filter = quesail::resolveCatalogObjectFilter(
        pane.tableSettings_, profileId, node, profile->driver, &inherited);
    if (!filter.isActive())
        return;

    const int filteredOut = item->data(0, CatalogFilteredOutRole).toInt();
    const QString badge = filteredOut > 0
                              ? quesail::trText(QStringLiteral("已过滤 · 隐藏 %1")).arg(filteredOut)
                              : quesail::trText(QStringLiteral("已过滤"));
    comment = comment.isEmpty() ? badge : (badge + QStringLiteral(" · ") + comment);

    QString tip = filter.tooltipDetails();
    if (inherited)
        tip.append(QLatin1Char('\n') + quesail::trText(QStringLiteral("来源：连接默认规则")));
    item->setToolTip(0, tip);
}

void appendNavigationFilteredEmptyNote(const NavigationPane &,
                                       QTreeWidgetItem *item,
                                       const quesail::CatalogResult &result) {
    if (!item || !result.filterApplied || !result.nodes.isEmpty())
        return;
    const QString noteText = quesail::trText(QStringLiteral("对象已被过滤器全部隐藏（右键调整过滤器）"));
    auto *note = new QTreeWidgetItem({noteText});
    quesail::CatalogNode noteNode;
    noteNode.kind = QStringLiteral("note");
    noteNode.name = noteText;
    note->setData(0, CatalogRole, QVariant::fromValue(noteNode));
    note->setFlags(Qt::ItemIsEnabled);
    item->addChild(note);
}
