// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_catalog_cache.hpp"

#include "components.hpp"
#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "object_tree.hpp"
#include "search_highlights.hpp"
#include "quesail/catalog_fast_sql.hpp"
#include "quesail/catalog_filter.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"

#include <QBoxLayout>
#include <QDateTime>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QPersistentModelIndex>
#include <QPoint>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSet>
#include <QTimer>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <algorithm>
#include <optional>

namespace {

constexpr qint64 kLightweightCacheTtlMs = 10LL * 60LL * 1000LL;
constexpr int kChunkThreshold = 1000;
constexpr int kChunkSize = 400;
constexpr int kServerPrefixSearchLimit = 200;
constexpr const char *kHolderName = "_quesailCatalogCacheHolder";
constexpr const char *kPrefixButtonName = "navServerPrefixSearchBtn";

struct CatalogCacheHolder final : public QObject {
    QString cachePath;
    std::optional<quesail::CatalogTreeCache> cache;
    quesail::ui::Button *prefixSearchBtn = nullptr;
    QString pendingPrefixRequest;
    QString pendingPrefixProfileId;
    quesail::CatalogNode pendingPrefixFolder;
    QString pendingPrefixTerm;
    QString targetPrefixProfileId;
    quesail::CatalogNode targetPrefixFolder;
    QString targetPrefixTerm;
    quint64 prefixSeq = 0;

    explicit CatalogCacheHolder(QObject *parent) : QObject(parent) {
        setObjectName(QString::fromLatin1(kHolderName));
    }

    ~CatalogCacheHolder() override {
        if (cache)
            cache->flush();
    }

    quesail::CatalogTreeCache &ensureCache(const QString &metadataPath) {
        if (!cache || cachePath != metadataPath) {
            if (cache)
                cache->flush();
            cachePath = metadataPath;
            cache.emplace(metadataPath);
        }
        return *cache;
    }
};

CatalogCacheHolder &ensureHolder(const NavigationPane &pane) {
    auto *const mutablePane = const_cast<NavigationPane *>(&pane);
    if (auto *existing = dynamic_cast<CatalogCacheHolder *>(
            mutablePane->findChild<QObject *>(QString::fromLatin1(kHolderName),
                                              Qt::FindDirectChildrenOnly))) {
        return *existing;
    }
    return *new CatalogCacheHolder(mutablePane);
}

const quesail::ConnectionProfile *findProfileById(const QVector<quesail::ConnectionProfile> &profiles,
                                                  const QString &profileId) {
    for (int i = 0; i < int(profiles.size()); ++i) {
        if (profiles.at(i).id == profileId)
            return &profiles.at(i);
    }
    return nullptr;
}

QString filterSignatureForNode(const QVector<quesail::ConnectionProfile> &profiles,
                               const QJsonObject &tableSettings,
                               const QString &profileId,
                               const quesail::CatalogNode &node) {
    const auto *profile = findProfileById(profiles, profileId);
    if (!profile)
        return {};
    const quesail::CatalogObjectFilter filter =
        quesail::resolveCatalogObjectFilter(tableSettings, profileId, node, profile->driver);
    if (!filter.isActive())
        return {};
    return QString::fromUtf8(QJsonDocument(filter.toJson()).toJson(QJsonDocument::Compact));
}

QString formatScopeLabel(const quesail::ConnectionProfile *profile,
                         const quesail::CatalogNode &node) {
    QStringList parts;
    if (profile && !profile->name.isEmpty())
        parts.append(profile->name);
    if (!node.database.isEmpty())
        parts.append(node.database);
    if (!node.schema.isEmpty() && node.schema != node.database)
        parts.append(node.schema);
    return parts.join(QStringLiteral(" / "));
}

void removeTrailingLoadMoreNodes(QTreeWidgetItem *parent) {
    if (!parent)
        return;
    for (int i = parent->childCount() - 1; i >= 0; --i) {
        QTreeWidgetItem *child = parent->child(i);
        if (!child)
            continue;
        const auto n = child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (n.kind == QLatin1String("loadMore"))
            delete child;
    }
}

QString trailingLoadMoreCursor(const QTreeWidgetItem *parent) {
    if (!parent)
        return {};
    for (int i = parent->childCount() - 1; i >= 0; --i) {
        const QTreeWidgetItem *child = parent->child(i);
        if (!child)
            continue;
        const auto n = child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (n.kind == QLatin1String("loadMore"))
            return n.key;
    }
    return {};
}

void appendLoadMoreNode(NavigationPane &pane,
                        QTreeWidgetItem *parent,
                        const QString &profileId,
                        const quesail::CatalogNode &parentNode,
                        const QString &nextCursor,
                        const std::function<QTreeWidgetItem *(QTreeWidgetItem *, const QString &, const quesail::CatalogNode &, int)> &addItem) {
    Q_UNUSED(pane);
    if (!parent || nextCursor.isEmpty())
        return;
    const int shown = NavigationCatalogCacheAccess::countVisibleObjectChildren(parent);
    quesail::CatalogNode more;
    more.kind = QStringLiteral("loadMore");
    more.database = parentNode.database;
    more.schema = parentNode.schema;
    more.object = parentNode.object;
    more.key = nextCursor;
    more.expandable = false;
    more.name = quesail::trText(QStringLiteral("加载更多对象（当前已显示 %1 个，点击续拉）")).arg(shown);
    addItem(parent, profileId, more, parent->childCount());
}

void collectFolderNodesRecursive(const QTreeWidgetItem *parent,
                                 QVector<quesail::CatalogNode> &out,
                                 bool includeGroups) {
    if (!parent)
        return;
    for (int i = 0; i < parent->childCount(); ++i) {
        const QTreeWidgetItem *child = parent->child(i);
        if (!child)
            continue;
        const auto data = child->data(0, CatalogRole);
        if (!data.isValid())
            continue;
        const auto node = data.value<quesail::CatalogNode>();
        if (node.kind == QLatin1String("loadMore") ||
            node.kind == QLatin1String("note") ||
            node.kind == QLatin1String("favoriteTables")) {
            continue;
        }
        if (node.kind == QLatin1String("tableGroup")) {
            if (includeGroups)
                collectFolderNodesRecursive(child, out, true);
            continue;
        }
        out.append(node);
    }
}

QVector<quesail::CatalogNode> collectExistingFolderNodes(const QTreeWidgetItem *parent) {
    QVector<quesail::CatalogNode> out;
    collectFolderNodesRecursive(parent, out, false);
    return out;
}

bool sameCatalogNode(const quesail::CatalogNode &a, const quesail::CatalogNode &b) {
    return a.kind == b.kind &&
           a.name == b.name &&
           a.key == b.key &&
           a.detail == b.detail &&
           a.comment == b.comment &&
           a.expandable == b.expandable &&
           a.tableProperties == b.tableProperties;
}

bool folderNodesUnchanged(const QTreeWidgetItem *parent,
                          const QVector<quesail::CatalogNode> &incoming,
                          bool truncated,
                          const QString &nextCursor) {
    if (!parent)
        return false;
    if (parent->data(0, CatalogTruncatedRole).toBool() != truncated)
        return false;
    if (trailingLoadMoreCursor(parent) != (truncated ? nextCursor : QString{}))
        return false;
    QVector<quesail::CatalogNode> existing;
    collectFolderNodesRecursive(parent, existing, true);
    if (int(existing.size()) != int(incoming.size()))
        return false;
    for (int i = 0; i < int(incoming.size()); ++i) {
        if (!sameCatalogNode(existing.at(i), incoming.at(i)))
            return false;
    }
    return true;
}

QString formatRelativeAge(qint64 updatedMs) {
    if (updatedMs <= 0)
        return {};
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 ageSec = qMax<qint64>(0, (nowMs - updatedMs) / 1000);
    if (ageSec < 60)
        return quesail::trText(QStringLiteral("刚刚"));
    const qint64 ageMin = ageSec / 60;
    if (ageMin < 60)
        return quesail::trText(QStringLiteral("%1 分钟前")).arg(ageMin);
    const qint64 ageHours = ageMin / 60;
    return quesail::trText(QStringLiteral("%1 小时前")).arg(ageHours);
}

QTreeWidgetItem *findChildFolderItem(QTreeWidgetItem *parent, const QString &kind) {
    if (!parent)
        return nullptr;
    for (int i = 0; i < parent->childCount(); ++i) {
        QTreeWidgetItem *child = parent->child(i);
        if (!child)
            continue;
        const auto n = child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (n.kind == kind)
            return child;
    }
    return nullptr;
}

QString stripDegradedTooltipSuffix(const QString &tip) {
    const QString marker = QStringLiteral("\n[");
    const int idx = tip.indexOf(marker);
    if (idx < 0)
        return tip;
    return tip.left(idx);
}

quesail::CatalogNode resolveFolderForPrefixSearch(const NavigationPane &pane,
                                                  const quesail::ConnectionProfile *profile,
                                                  QTreeWidgetItem *item,
                                                  const QString &profileId,
                                                  QTreeWidgetItem **outFolderItem) {
    if (outFolderItem)
        *outFolderItem = nullptr;
    if (!profile || !item)
        return {};
    for (QTreeWidgetItem *cursor = item; cursor; cursor = cursor->parent()) {
        const auto data = cursor->data(0, CatalogRole);
        if (!data.isValid())
            continue;
        const auto node = data.value<quesail::CatalogNode>();
        if (quesail::supportsFastCatalogPrefixPushdown(profile->driver, node.kind)) {
            const bool truncated = cursor->data(0, CatalogTruncatedRole).toBool();
            const bool degraded = NavigationCatalogCacheAccess::effectiveCatalogTier(pane, profileId, node) !=
                                  quesail::CatalogAdaptiveTier::Standard;
            if (truncated || degraded) {
                if (outFolderItem)
                    *outFolderItem = cursor;
                return node;
            }
        }
        if (node.kind == QLatin1String("database") || node.kind == QLatin1String("schema")) {
            const QStringList candidates = {QStringLiteral("tables"), QStringLiteral("views")};
            for (const QString &folderKind : candidates) {
                if (!quesail::supportsFastCatalogPrefixPushdown(profile->driver, folderKind))
                    continue;
                QTreeWidgetItem *folderItem = findChildFolderItem(cursor, folderKind);
                quesail::CatalogNode probe = folderItem
                    ? folderItem->data(0, CatalogRole).value<quesail::CatalogNode>()
                    : quesail::CatalogNode{};
                if (probe.kind.isEmpty()) {
                    probe.kind = folderKind;
                    probe.database = node.database.isEmpty() && node.kind == QLatin1String("database")
                        ? node.name : node.database;
                    probe.schema = node.schema.isEmpty() && node.kind == QLatin1String("schema")
                        ? node.name : node.schema;
                }
                const bool truncated = folderItem && folderItem->data(0, CatalogTruncatedRole).toBool();
                const bool degraded = NavigationCatalogCacheAccess::effectiveCatalogTier(pane, profileId, probe) !=
                                      quesail::CatalogAdaptiveTier::Standard;
                if (truncated || degraded) {
                    if (outFolderItem)
                        *outFolderItem = folderItem ? folderItem : cursor;
                    return probe;
                }
            }
        }
    }
    return {};
}

QTreeWidgetItem *findTreeFolder(QTreeWidgetItem *connItem, const quesail::CatalogNode &target) {
    if (!connItem)
        return nullptr;
    QTreeWidgetItemIterator it(connItem);
    while (*it) {
        QTreeWidgetItem *cur = *it;
        const auto data = cur->data(0, CatalogRole);
        if (data.isValid()) {
            const auto node = data.value<quesail::CatalogNode>();
            if (node.kind == target.kind &&
                node.database == target.database &&
                node.schema == target.schema &&
                node.object == target.object) {
                return cur;
            }
        }
        ++it;
    }
    return nullptr;
}

QTreeWidgetItem *findObjectInFolder(QTreeWidgetItem *folder, const quesail::CatalogNode &target) {
    if (!folder)
        return nullptr;
    for (int i = 0; i < folder->childCount(); ++i) {
        QTreeWidgetItem *child = folder->child(i);
        if (!child)
            continue;
        const auto n = child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (n.kind == QLatin1String("tableGroup")) {
            if (auto *nested = findObjectInFolder(child, target))
                return nested;
            continue;
        }
        if (n.kind == target.kind && n.name == target.name && n.key == target.key)
            return child;
    }
    return nullptr;
}

int insertRowBeforeTailMarkers(QTreeWidgetItem *folder) {
    if (!folder)
        return 0;
    int row = folder->childCount();
    while (row > 0) {
        const QTreeWidgetItem *tail = folder->child(row - 1);
        if (!tail)
            break;
        const auto data = tail->data(0, CatalogRole);
        if (!data.isValid()) {
            --row;
            continue;
        }
        const auto n = data.value<quesail::CatalogNode>();
        if (n.kind == QLatin1String("loadMore") || n.kind == QLatin1String("note"))
            --row;
        else
            break;
    }
    return row;
}

} // namespace

bool NavigationCatalogCacheAccess::isCacheableFolderKind(const QString &kind) {
    static const QSet<QString> kKinds{
        QStringLiteral("tables"),
        QStringLiteral("views"),
        QStringLiteral("materializedViews"),
        QStringLiteral("functions"),
        QStringLiteral("procedures"),
        QStringLiteral("sequences"),
        QStringLiteral("triggers")
    };
    return kKinds.contains(kind);
}

quesail::CatalogAdaptiveTier NavigationCatalogCacheAccess::effectiveCatalogTier(
    const NavigationPane &pane,
    const QString &profileId,
    const quesail::CatalogNode &node) {
    const auto *profile = findProfileById(pane.profiles_, profileId);
    const quesail::CatalogLoadMode mode = profile
        ? profile->advanced.catalogLoadMode
        : quesail::CatalogLoadMode::Auto;
    if (mode == quesail::CatalogLoadMode::Standard)
        return quesail::CatalogAdaptiveTier::Standard;
    if (mode == quesail::CatalogLoadMode::Large)
        return quesail::CatalogAdaptiveTier::Large;
    auto &cache = ensureHolder(pane).ensureCache(pane.metadataPath_);
    const quesail::CatalogScopePerf perf =
        cache.loadPerf(profileId, quesail::catalogPerfScopeKey(node));
    return quesail::evaluateCatalogAdaptiveTier(mode, perf);
}

void NavigationCatalogCacheAccess::applyAdaptiveCatalogProperties(
    const NavigationPane &pane,
    const QString &profileId,
    QTreeWidgetItem *item,
    quesail::CatalogNode &node) {
    if (item && item->data(0, CatalogForceStandardOnceRole).toBool()) {
        item->setData(0, CatalogForceStandardOnceRole, false);
        node.tableProperties.insert(QStringLiteral("catalogLightweight"), false);
        node.tableProperties.insert(QStringLiteral("catalogIncludeTableStats"), true);
        return;
    }
    const auto tier = effectiveCatalogTier(pane, profileId, node);
    const bool lightweight = (tier != quesail::CatalogAdaptiveTier::Standard);
    node.tableProperties.insert(QStringLiteral("catalogLightweight"), lightweight);
    node.tableProperties.insert(QStringLiteral("catalogIncludeTableStats"), !lightweight);
}

void NavigationCatalogCacheAccess::preemptCatalogCountPrefetch(NavigationPane &pane) {
    if (pane.countPrefetch_) {
        if (pane.countPrefetch_->stop)
            pane.countPrefetch_->stop->store(true);
        pane.countPrefetch_.reset();
    }
}

bool NavigationCatalogCacheAccess::prefetchCountsAllowedForItem(
    const NavigationPane &pane,
    const QTreeWidgetItem *parent) {
    if (!parent)
        return false;
    const QString profileId = parent->data(0, ProfileRole).toString();
    const auto node = parent->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (isCacheableFolderKind(node.kind))
        return effectiveCatalogTier(pane, profileId, node) == quesail::CatalogAdaptiveTier::Standard;
    for (int i = 0; i < parent->childCount(); ++i) {
        const auto *child = parent->child(i);
        if (!child)
            continue;
        const auto childNode = child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (isCacheableFolderKind(childNode.kind) &&
            effectiveCatalogTier(pane, profileId, childNode) != quesail::CatalogAdaptiveTier::Standard) {
            return false;
        }
    }
    const QStringList probes = {QStringLiteral("tables"), QStringLiteral("views")};
    for (const QString &kind : probes) {
        quesail::CatalogNode probe = node;
        probe.kind = kind;
        if (effectiveCatalogTier(pane, profileId, probe) != quesail::CatalogAdaptiveTier::Standard)
            return false;
    }
    return true;
}

int NavigationCatalogCacheAccess::countVisibleObjectChildren(const QTreeWidgetItem *parent) {
    if (!parent)
        return 0;
    int count = 0;
    for (int i = 0; i < parent->childCount(); ++i) {
        const auto *child = parent->child(i);
        if (!child)
            continue;
        const auto data = child->data(0, CatalogRole);
        if (!data.isValid())
            continue;
        const auto n = data.value<quesail::CatalogNode>();
        if (n.kind == QLatin1String("loadMore") || n.kind == QLatin1String("note"))
            continue;
        if (n.kind == QLatin1String("tableGroup")) {
            count += countVisibleObjectChildren(child);
            continue;
        }
        if (n.kind == QLatin1String("favoriteTables"))
            continue;
        ++count;
    }
    return count;
}

void NavigationCatalogCacheAccess::renderCatalogNodesChunked(
    NavigationPane &pane,
    QTreeWidgetItem *parent,
    const QVector<quesail::CatalogNode> &nodes,
    bool append,
    bool truncated,
    const QString &nextCursor) {
    if (!parent || !pane.tree_)
        return;
    const QString profileId = parent->data(0, ProfileRole).toString();
    const auto parentNode = parent->data(0, CatalogRole).value<quesail::CatalogNode>();
    const int nextGen = parent->data(0, ChunkGenRole).toInt() + 1;
    parent->setData(0, ChunkGenRole, nextGen);

    auto addItemFn = [&pane](QTreeWidgetItem *p, const QString &pid,
                             const quesail::CatalogNode &n, int row) {
        return pane.addCatalogItem(p, pid, n, row);
    };

    if (append) {
        removeTrailingLoadMoreNodes(parent);
    } else {
        qDeleteAll(parent->takeChildren());
    }

    const int total = int(nodes.size());
    if (total < kChunkThreshold) {
        const bool prevUpdates = pane.tree_->updatesEnabled();
        if (total >= 32 && prevUpdates)
            pane.tree_->setUpdatesEnabled(false);
        const auto restoreUpdates = qScopeGuard([&pane, prevUpdates] {
            if (prevUpdates && pane.tree_)
                pane.tree_->setUpdatesEnabled(true);
        });
        for (int i = 0; i < total; ++i)
            addItemFn(parent, profileId, nodes.at(i), parent->childCount());
        if (truncated && !nextCursor.isEmpty())
            appendLoadMoreNode(pane, parent, profileId, parentNode, nextCursor, addItemFn);
        return;
    }

    const int firstBatch = qMin(kChunkSize, total);
    {
        const bool prevUpdates = pane.tree_->updatesEnabled();
        if (prevUpdates)
            pane.tree_->setUpdatesEnabled(false);
        const auto restoreUpdates = qScopeGuard([&pane, prevUpdates] {
            if (prevUpdates && pane.tree_)
                pane.tree_->setUpdatesEnabled(true);
        });
        for (int i = 0; i < firstBatch; ++i)
            addItemFn(parent, profileId, nodes.at(i), parent->childCount());
    }

    if (firstBatch >= total) {
        if (truncated && !nextCursor.isEmpty())
            appendLoadMoreNode(pane, parent, profileId, parentNode, nextCursor, addItemFn);
        return;
    }

    const QPersistentModelIndex parentIdx(pane.tree_->indexFromItem(parent));
    auto insertNextChunk = std::make_shared<std::function<void(int)>>();
    *insertNextChunk = [&pane, parentIdx, nextGen, profileId, parentNode, nodes,
                        truncated, nextCursor, insertNextChunk](int offset) {
        if (!pane.tree_ || !parentIdx.isValid())
            return;
        QTreeWidgetItem *p = pane.tree_->itemFromIndex(parentIdx);
        if (!p || p->data(0, ChunkGenRole).toInt() != nextGen)
            return;
        const int end = qMin(offset + kChunkSize, int(nodes.size()));
        auto addFn = [&pane](QTreeWidgetItem *target, const QString &pid,
                             const quesail::CatalogNode &n, int row) {
            return pane.addCatalogItem(target, pid, n, row);
        };
        {
            const bool prevUpdates = pane.tree_->updatesEnabled();
            if (prevUpdates)
                pane.tree_->setUpdatesEnabled(false);
            const auto restoreUpdates = qScopeGuard([&pane, prevUpdates] {
                if (prevUpdates && pane.tree_)
                    pane.tree_->setUpdatesEnabled(true);
            });
            for (int i = offset; i < end; ++i)
                addFn(p, profileId, nodes.at(i), p->childCount());
        }
        if (end < int(nodes.size())) {
            QTimer::singleShot(0, &pane, [insertNextChunk, end] { (*insertNextChunk)(end); });
        } else {
            if (truncated && !nextCursor.isEmpty())
                appendLoadMoreNode(pane, p, profileId, parentNode, nextCursor, addFn);
            pane.updateTreePresentation(p);
        }
    };
    QTimer::singleShot(0, &pane, [insertNextChunk, firstBatch] { (*insertNextChunk)(firstBatch); });
}

bool NavigationCatalogCacheAccess::tryServeCachedCatalogFolder(
    NavigationPane &pane,
    QTreeWidgetItem *item,
    bool *shouldRevalidate) {
    if (shouldRevalidate)
        *shouldRevalidate = true;
    if (!item || !pane.tree_)
        return false;
    const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (!isCacheableFolderKind(node.kind))
        return false;
    const QString profileId = item->data(0, ProfileRole).toString();
    auto &cache = ensureHolder(pane).ensureCache(pane.metadataPath_);
    const QString scopeKey = quesail::catalogTreeScopeKey(
        node, filterSignatureForNode(pane.profiles_, pane.tableSettings_, profileId, node));
    const auto cached = cache.loadFolder(profileId, scopeKey);
    if (!cached || cached->nodes.isEmpty())
        return false;

    const auto tier = effectiveCatalogTier(pane, profileId, node);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 ageMs = qMax<qint64>(0, nowMs - cached->updatedMs);

    if (node.kind == QLatin1String("tables") && int(cached->nodes.size()) < kChunkThreshold) {
        pane.renderTableFolder(item, cached->nodes, cached->truncated);
        if (cached->truncated && !cached->nextCursor.isEmpty())
            renderCatalogNodesChunked(pane, item, {}, true, cached->truncated, cached->nextCursor);
    } else {
        renderCatalogNodesChunked(pane, item, cached->nodes, false, cached->truncated, cached->nextCursor);
    }
    item->setData(0, LoadedRole, true);
    item->setData(0, CatalogTruncatedRole, cached->truncated);
    item->setData(0, CatalogCacheUpdatedMsRole, cached->updatedMs);
    item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicatorWhenChildless);

    bool revalidate = true;
    if (tier == quesail::CatalogAdaptiveTier::Large) {
        revalidate = false;
        emit pane.statusChanged(
            quesail::trText(QStringLiteral("已从本地缓存秒开 %1 个对象（大库缓存模式，Ctrl+R 刷新）"))
                .arg(int(cached->nodes.size())));
    } else if (tier == quesail::CatalogAdaptiveTier::Lightweight && ageMs < kLightweightCacheTtlMs) {
        revalidate = false;
        emit pane.statusChanged(
            quesail::trText(QStringLiteral("已从本地缓存秒开 %1 个对象（轻量模式，Ctrl+R 刷新）"))
                .arg(int(cached->nodes.size())));
    }
    item->setData(0, CatalogSwrPendingRole, revalidate);
    if (shouldRevalidate)
        *shouldRevalidate = revalidate;
    pane.updateTreePresentation(item);
    return true;
}

void NavigationCatalogCacheAccess::applyCatalogFolderNodes(
    NavigationPane &pane,
    QTreeWidgetItem *item,
    const quesail::CatalogNode &loadedNode,
    const quesail::CatalogResult &result) {
    if (!item)
        return;
    const bool wasSwr = item->data(0, CatalogSwrPendingRole).toBool();
    item->setData(0, CatalogSwrPendingRole, false);
    item->setData(0, CatalogCacheUpdatedMsRole, qint64(0));

    if (wasSwr && !result.appendedPage && isCacheableFolderKind(loadedNode.kind)) {
        if (folderNodesUnchanged(item, result.nodes, result.truncated, result.nextCursor)) {
            recordAndCacheCatalogResult(pane, item, result);
            return;
        }
        const int prevScroll = (pane.tree_ && pane.tree_->verticalScrollBar())
            ? pane.tree_->verticalScrollBar()->value() : 0;
        removeTrailingLoadMoreNodes(item);
        if (loadedNode.kind == QLatin1String("tables")) {
            pane.renderTableFolder(item, result.nodes, result.truncated);
            if (result.truncated && !result.nextCursor.isEmpty())
                renderCatalogNodesChunked(pane, item, {}, true, true, result.nextCursor);
        } else if (int(result.nodes.size()) < kChunkThreshold) {
            pane.reconcileCatalogChildren(item, result.nodes, result.truncated);
            if (result.truncated && !result.nextCursor.isEmpty())
                renderCatalogNodesChunked(pane, item, {}, true, true, result.nextCursor);
        } else {
            renderCatalogNodesChunked(pane, item, result.nodes, false, result.truncated, result.nextCursor);
        }
        if (pane.tree_ && pane.tree_->verticalScrollBar())
            pane.tree_->verticalScrollBar()->setValue(prevScroll);
        recordAndCacheCatalogResult(pane, item, result);
        return;
    }

    if (loadedNode.kind == QLatin1String("tables") && !result.appendedPage) {
        pane.renderTableFolder(item, result.nodes, result.truncated);
        if (result.truncated && !result.nextCursor.isEmpty())
            renderCatalogNodesChunked(pane, item, {}, true, true, result.nextCursor);
    } else if (isCacheableFolderKind(loadedNode.kind)) {
        renderCatalogNodesChunked(pane, item, result.nodes, result.appendedPage,
                                  result.truncated, result.nextCursor);
    } else {
        pane.reconcileCatalogChildren(item, result.nodes, result.truncated);
    }
    recordAndCacheCatalogResult(pane, item, result);
}

void NavigationCatalogCacheAccess::recordAndCacheCatalogResult(
    NavigationPane &pane,
    QTreeWidgetItem *item,
    const quesail::CatalogResult &result) {
    if (!item || result.fromCache || result.cancelled || !result.error.isEmpty())
        return;
    const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (!isCacheableFolderKind(node.kind))
        return;
    const QString profileId = item->data(0, ProfileRole).toString();
    const auto *profile = findProfileById(pane.profiles_, profileId);
    const quesail::CatalogLoadMode mode = profile
        ? profile->advanced.catalogLoadMode
        : quesail::CatalogLoadMode::Auto;

    auto &cache = ensureHolder(pane).ensureCache(pane.metadataPath_);
    const QString perfKey = quesail::catalogPerfScopeKey(node);
    quesail::CatalogScopePerf perf = cache.loadPerf(profileId, perfKey);
    const auto prevTier = quesail::evaluateCatalogAdaptiveTier(mode, perf);

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    quesail::CachedCatalogFolder folder;
    if (result.appendedPage) {
        folder.nodes = collectExistingFolderNodes(item);
        for (int i = 0; i < int(result.nodes.size()); ++i)
            folder.nodes.append(result.nodes.at(i));
    } else {
        folder.nodes = result.nodes;
    }
    folder.truncated = result.truncated;
    folder.nextCursor = result.nextCursor;
    folder.elapsedMs = result.elapsedMs;
    folder.updatedMs = nowMs;

    const QString scopeKey = quesail::catalogTreeScopeKey(
        node, filterSignatureForNode(pane.profiles_, pane.tableSettings_, profileId, node));
    cache.saveFolderAsync(profileId, scopeKey, folder);

    quesail::updateCatalogScopePerf(perf, result.elapsedMs, int(folder.nodes.size()), result.truncated, nowMs);
    cache.savePerfAsync(profileId, perfKey, perf);

    const auto nextTier = quesail::evaluateCatalogAdaptiveTier(mode, perf);
    if (mode == quesail::CatalogLoadMode::Auto) {
        const QString scopeLabel = formatScopeLabel(profile, node);
        if (nextTier > prevTier) {
            emit pane.statusChanged(
                quesail::trText(QStringLiteral("检测到“%1”响应较慢（%2 ms / %3 个对象），已自动启用轻量加载与缓存"))
                    .arg(scopeLabel)
                    .arg(result.elapsedMs)
                    .arg(int(folder.nodes.size())));
        } else if (nextTier == quesail::CatalogAdaptiveTier::Standard &&
                   prevTier != quesail::CatalogAdaptiveTier::Standard) {
            emit pane.statusChanged(
                quesail::trText(QStringLiteral("“%1”响应已恢复正常，已自动切回标准模式"))
                    .arg(scopeLabel));
        }
    }
}

void NavigationCatalogCacheAccess::handleLoadMoreNodeActivated(
    NavigationPane &pane,
    QTreeWidgetItem *loadMoreItem) {
    if (!loadMoreItem)
        return;
    QTreeWidgetItem *parent = loadMoreItem->parent();
    if (!parent)
        return;
    const auto moreNode = loadMoreItem->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (moreNode.key.isEmpty())
        return;
    if (pane.service_.operationBusy() || pane.service_.catalogBusy()) {
        emit pane.statusChanged(quesail::trText(QStringLiteral("正在处理其他请求，请稍后重试")));
        return;
    }
    const QString profileId = parent->data(0, ProfileRole).toString();
    auto pIt = std::find_if(pane.profiles_.begin(), pane.profiles_.end(),
                            [&](const auto &p) { return p.id == profileId; });
    if (pIt == pane.profiles_.end())
        return;
    if (!quesail::isNonDatabaseConnection(pIt->driver) && !pane.prompt_(*pIt))
        return;
    auto reqNode = parent->data(0, CatalogRole).value<quesail::CatalogNode>();
    reqNode.tableProperties.insert(QStringLiteral("catalogObjectLimit"),
                                   pane.effectiveCatalogLimit(profileId, reqNode));
    reqNode.tableProperties.insert(QStringLiteral("catalogCursor"), moreNode.key);
    applyAdaptiveCatalogProperties(pane, profileId, parent, reqNode);
    attachNavigationCatalogFilter(pane, profileId, reqNode);
    preemptCatalogCountPrefetch(pane);
    const QString request = parent->data(0, RequestRole).toString();
    if (pane.service_.catalog(*pIt, reqNode, request, false)) {
        pane.catalogRequest_ = request;
        emit pane.catalogActivityChanged();
        emit pane.statusChanged(quesail::trText(QStringLiteral("正在加载更多数据库对象")));
    }
}

void NavigationCatalogCacheAccess::invalidateCatalogCache(const NavigationPane &pane,
                                                          const QString &profileId,
                                                          const QString &database,
                                                          const QString &schema,
                                                          bool clearPerf) {
    auto &cache = ensureHolder(pane).ensureCache(pane.metadataPath_);
    if (database.isEmpty() && schema.isEmpty() && clearPerf)
        cache.invalidateProfile(profileId);
    else
        cache.invalidateScope(profileId, database, schema, clearPerf);
}

void NavigationCatalogCacheAccess::invalidateCatalogCache(const QString &metadataPath,
                                                          const QString &profileId,
                                                          const QString &database,
                                                          const QString &schema,
                                                          bool clearPerf) {
    quesail::CatalogTreeCache cache(metadataPath);
    if (database.isEmpty() && schema.isEmpty())
        cache.invalidateProfile(profileId);
    else
        cache.invalidateScope(profileId, database, schema, clearPerf);
}

void NavigationCatalogCacheAccess::applyDegradedFolderAnnotation(
    const NavigationPane &pane,
    QTreeWidgetItem *item,
    QString &comment) {
    if (!item)
        return;
    const auto data = item->data(0, CatalogRole);
    if (!data.isValid())
        return;
    const auto node = data.value<quesail::CatalogNode>();
    if (!isCacheableFolderKind(node.kind))
        return;
    const QString profileId = item->data(0, ProfileRole).toString();
    const auto tier = effectiveCatalogTier(pane, profileId, node);
    const QString baseTip = stripDegradedTooltipSuffix(item->toolTip(0));
    if (tier == quesail::CatalogAdaptiveTier::Standard) {
        if (item->toolTip(0) != baseTip)
            item->setToolTip(0, baseTip);
        return;
    }

    const qint64 updatedMs = item->data(0, CatalogCacheUpdatedMsRole).toLongLong();
    const QString age = formatRelativeAge(updatedMs);
    QString badge;
    if (tier == quesail::CatalogAdaptiveTier::Large) {
        badge = age.isEmpty()
            ? quesail::trText(QStringLiteral("大库模式"))
            : quesail::trText(QStringLiteral("大库缓存 · %1")).arg(age);
    } else {
        badge = age.isEmpty()
            ? quesail::trText(QStringLiteral("轻量模式"))
            : quesail::trText(QStringLiteral("轻量缓存 · %1")).arg(age);
    }
    comment = comment.isEmpty() ? badge : (comment + QStringLiteral(" · ") + badge);

    const quesail::CatalogScopePerf perf =
        ensureHolder(pane).ensureCache(pane.metadataPath_)
            .loadPerf(profileId, quesail::catalogPerfScopeKey(node));
    const QString detail = perf.lastElapsedMs > 0
        ? quesail::trText(QStringLiteral("[%1 | 上次耗时 %2 ms，%3 个对象]"))
              .arg(badge)
              .arg(perf.lastElapsedMs)
              .arg(perf.lastNodeCount)
        : quesail::trText(QStringLiteral("[%1]")).arg(badge);
    const QString nextTip = baseTip.isEmpty() ? detail : (baseTip + QLatin1Char('\n') + detail);
    if (item->toolTip(0) != nextTip)
        item->setToolTip(0, nextTip);
}

void NavigationCatalogCacheAccess::appendNavigationCatalogCacheMenu(
    NavigationPane &pane,
    QMenu &menu,
    QTreeWidgetItem *item) {
    if (!item || pane.dialogOpen() || !pane.tree_)
        return;
    const auto data = item->data(0, CatalogRole);
    if (!data.isValid())
        return;
    const auto node = data.value<quesail::CatalogNode>();
    const bool isFolder = isCacheableFolderKind(node.kind);
    const bool isNamespace = node.kind == QLatin1String("database") || node.kind == QLatin1String("schema");
    if (!isFolder && !isNamespace)
        return;
    const QString profileId = item->data(0, ProfileRole).toString();
    if (profileId.isEmpty())
        return;

    bool isDegraded = false;
    bool hasCached = item->data(0, CatalogCacheUpdatedMsRole).toLongLong() > 0;
    if (isFolder) {
        isDegraded = effectiveCatalogTier(pane, profileId, node) != quesail::CatalogAdaptiveTier::Standard;
        if (!hasCached) {
            const QString scopeKey = quesail::catalogTreeScopeKey(
                node, filterSignatureForNode(pane.profiles_, pane.tableSettings_, profileId, node));
            hasCached = ensureHolder(pane).ensureCache(pane.metadataPath_)
                .loadFolder(profileId, scopeKey).has_value();
        }
    } else {
        const QStringList probes = {QStringLiteral("tables"), QStringLiteral("views")};
        for (const QString &kind : probes) {
            quesail::CatalogNode probe = node;
            probe.kind = kind;
            if (node.kind == QLatin1String("database") && probe.database.isEmpty())
                probe.database = node.name;
            if (node.kind == QLatin1String("schema") && probe.schema.isEmpty())
                probe.schema = node.name;
            if (effectiveCatalogTier(pane, profileId, probe) != quesail::CatalogAdaptiveTier::Standard)
                isDegraded = true;
            if (!hasCached) {
                const QString scopeKey = quesail::catalogTreeScopeKey(
                    probe, filterSignatureForNode(pane.profiles_, pane.tableSettings_, profileId, probe));
                if (ensureHolder(pane).ensureCache(pane.metadataPath_)
                        .loadFolder(profileId, scopeKey).has_value()) {
                    hasCached = true;
                }
            }
        }
    }

    if (!isDegraded && !hasCached)
        return;

    if (!menu.isEmpty())
        menu.addSeparator();
    const QPersistentModelIndex itemIdx(pane.tree_->indexFromItem(item));
    if (isFolder && isDegraded) {
        auto *stdAct = menu.addAction(
            quesail::trText(QStringLiteral("以标准模式刷新")), &pane,
            [&pane, itemIdx] {
                if (!itemIdx.isValid())
                    return;
                QTreeWidgetItem *resolved = pane.tree_->itemFromIndex(itemIdx);
                if (!resolved)
                    return;
                resolved->setData(0, CatalogForceStandardOnceRole, true);
                resolved->setData(0, CatalogCacheUpdatedMsRole, qint64(0));
                resolved->setExpanded(true);
                pane.expandCatalog(resolved, true);
            });
        stdAct->setObjectName(QStringLiteral("contextCatalogRefreshStandard"));
        stdAct->setEnabled(!pane.service_.busy() && !pane.dialogOpen());
    }
    const QString db = node.database.isEmpty() && node.kind == QLatin1String("database")
        ? node.name : node.database;
    const QString sc = node.schema.isEmpty() && node.kind == QLatin1String("schema")
        ? node.name : node.schema;
    auto *resetAct = menu.addAction(
        quesail::trText(QStringLiteral("清除缓存并重置加载档位")), &pane,
        [&pane, itemIdx, profileId, db, sc] {
            invalidateCatalogCache(pane, profileId, db, sc, true);
            if (itemIdx.isValid()) {
                QTreeWidgetItem *resolved = pane.tree_->itemFromIndex(itemIdx);
                if (resolved) {
                    resolved->setData(0, CatalogCacheUpdatedMsRole, qint64(0));
                    for (int i = 0; i < resolved->childCount(); ++i) {
                        if (auto *ch = resolved->child(i))
                            ch->setData(0, CatalogCacheUpdatedMsRole, qint64(0));
                    }
                    pane.updateTreePresentation(resolved);
                }
            }
            emit pane.statusChanged(quesail::trText(QStringLiteral("已清除本地目录缓存并重置加载档位")));
        });
    resetAct->setObjectName(QStringLiteral("contextCatalogClearCacheResetTier"));
    resetAct->setEnabled(!pane.dialogOpen());
}

void NavigationCatalogCacheAccess::updateServerPrefixSearchBar(
    NavigationPane &pane,
    const QString &term,
    int localMatchCount) {
    Q_UNUSED(localMatchCount);
    if (!pane.cachedResults_)
        return;
    auto &holder = ensureHolder(pane);
    if (!holder.prefixSearchBtn) {
        auto *layout = qobject_cast<QBoxLayout *>(pane.cachedResults_->layout());
        if (!layout)
            return;
        auto *btn = new quesail::ui::Button({}, QString::fromLatin1(kPrefixButtonName), pane.cachedResults_);
        btn->setProperty("i18nSkip", true);
        layout->insertWidget(qMin(1, layout->count()), btn);
        btn->hide();
        holder.prefixSearchBtn = btn;
        QObject::connect(btn, &QToolButton::clicked, &pane, [&pane] {
            auto &h = ensureHolder(pane);
            if (h.targetPrefixProfileId.isEmpty() || h.targetPrefixFolder.kind.isEmpty() ||
                h.targetPrefixTerm.isEmpty()) {
                return;
            }
            if (pane.service_.operationBusy() || pane.service_.catalogBusy()) {
                emit pane.statusChanged(quesail::trText(QStringLiteral("正在处理其他请求，请稍后重试")));
                return;
            }
            auto pIt = std::find_if(pane.profiles_.begin(), pane.profiles_.end(),
                                    [&](const auto &p) { return p.id == h.targetPrefixProfileId; });
            if (pIt == pane.profiles_.end())
                return;
            if (!quesail::isNonDatabaseConnection(pIt->driver) && !pane.prompt_(*pIt))
                return;
            quesail::CatalogNode reqNode = h.targetPrefixFolder;
            reqNode.tableProperties.insert(QStringLiteral("catalogPrefixFilter"), h.targetPrefixTerm);
            reqNode.tableProperties.insert(QStringLiteral("catalogObjectLimit"), kServerPrefixSearchLimit);
            reqNode.tableProperties.insert(QStringLiteral("catalogLightweight"), true);
            reqNode.tableProperties.insert(QStringLiteral("catalogIncludeTableStats"), false);
            attachNavigationCatalogFilter(pane, h.targetPrefixProfileId, reqNode);
            preemptCatalogCountPrefetch(pane);
            const QString reqId = QStringLiteral("__navServerPrefixSearch__") +
                                  QString::number(++h.prefixSeq);
            h.pendingPrefixRequest = reqId;
            h.pendingPrefixProfileId = h.targetPrefixProfileId;
            h.pendingPrefixFolder = h.targetPrefixFolder;
            h.pendingPrefixTerm = h.targetPrefixTerm;
            if (pane.service_.catalog(*pIt, reqNode, reqId, false)) {
                pane.catalogRequest_ = reqId;
                emit pane.catalogActivityChanged();
                pane.cachedResultsTitle_->setText(
                    quesail::trText(QStringLiteral("正在服务端按前缀检索“%1”")).arg(h.targetPrefixTerm));
            } else {
                h.pendingPrefixRequest.clear();
            }
        });
    }

    const QString cleanTerm = term.trimmed();
    const auto opts = pane.currentSearchOptions();
    if (cleanTerm.isEmpty() ||
        cleanTerm.size() > 128 ||
        cleanTerm.contains(QLatin1Char('.')) ||
        opts.matchMode == NavigationPane::SearchMatchMode::Regex ||
        opts.matchMode == NavigationPane::SearchMatchMode::Wildcard) {
        holder.targetPrefixProfileId.clear();
        holder.targetPrefixFolder = {};
        holder.targetPrefixTerm.clear();
        holder.prefixSearchBtn->hide();
        return;
    }

    QTreeWidgetItem *cur = pane.tree_ ? pane.tree_->currentItem() : nullptr;
    QString profileId;
    for (QTreeWidgetItem *c = cur; c; c = c->parent()) {
        const QString pid = c->data(0, ProfileRole).toString();
        if (!pid.isEmpty()) {
            profileId = pid;
            break;
        }
    }
    const auto *profile = findProfileById(pane.profiles_, profileId);
    const quesail::CatalogNode target = resolveFolderForPrefixSearch(pane, profile, cur, profileId, nullptr);
    if (!profile || target.kind.isEmpty()) {
        holder.targetPrefixProfileId.clear();
        holder.targetPrefixFolder = {};
        holder.targetPrefixTerm.clear();
        holder.prefixSearchBtn->hide();
        return;
    }

    holder.targetPrefixProfileId = profileId;
    holder.targetPrefixFolder = target;
    holder.targetPrefixTerm = cleanTerm;
    holder.prefixSearchBtn->setText(
        quesail::trText(QStringLiteral("在服务端按前缀检索“%1”")).arg(cleanTerm));
    holder.prefixSearchBtn->setToolTip(
        quesail::trText(QStringLiteral("在 %1 中直接按前缀查询服务端对象")).arg(formatScopeLabel(profile, target)));
    holder.prefixSearchBtn->show();
}

bool NavigationCatalogCacheAccess::handleServerPrefixSearchResult(
    NavigationPane &pane,
    const QString &request,
    const quesail::CatalogResult &result) {
    auto &holder = ensureHolder(pane);
    if (holder.pendingPrefixRequest.isEmpty() || request != holder.pendingPrefixRequest)
        return false;
    const QString profileId = holder.pendingPrefixProfileId;
    const QString term = holder.pendingPrefixTerm;
    holder.pendingPrefixRequest.clear();
    if (pane.catalogRequest_ == request)
        pane.catalogRequest_.clear();
    emit pane.catalogActivityChanged();

    if (result.cancelled) {
        pane.cachedResultsTitle_->setText(quesail::trText(QStringLiteral("服务端前缀检索已取消")));
        return true;
    }
    if (!result.error.isEmpty()) {
        pane.cachedResultsTitle_->setText(
            quesail::trText(QStringLiteral("服务端前缀检索失败：%1")).arg(result.error));
        return true;
    }

    pane.cachedTree_->clear();
    const auto *profile = findProfileById(pane.profiles_, profileId);
    auto *root = pane.cachedTree_->invisibleRootItem();
    auto *branch = new QTreeWidgetItem(root, {profile ? profile->name : profileId});
    if (auto *conn = pane.connectionItem(profileId)) {
        branch->setIcon(0, conn->icon(0));
        branch->setData(0, DatabaseArtworkRole, true);
    }
    branch->setData(0, ProfileRole, profileId);
    branch->setExpanded(true);

    for (int i = 0; i < int(result.nodes.size()); ++i) {
        const auto &node = result.nodes.at(i);
        auto *leaf = new QTreeWidgetItem(branch, {node.name});
        leaf->setData(0, ProfileRole, profileId);
        leaf->setData(0, CatalogRole, QVariant::fromValue(node));
        leaf->setData(0, ServerSearchResultRole, true);
        if (!term.isEmpty()) {
            const int hl = qMin(int(term.size()), int(node.name.size()));
            if (hl > 0)
                leaf->setData(0, quesail::ui::searchHighlightRole, QVariantList{QPoint(0, hl)});
        }
        auto font = leaf->font(0);
        font.setBold(true);
        leaf->setFont(0, font);
        leaf->setToolTip(0, quesail::trText(QStringLiteral("来自服务端前缀检索，双击定位并打开")));
    }
    if (result.nodes.isEmpty()) {
        pane.cachedResultsTitle_->setText(quesail::trText(QStringLiteral("服务端前缀检索未找到匹配对象")));
    } else {
        pane.cachedResultsTitle_->setText(
            quesail::trText(QStringLiteral("服务端前缀检索 · 命中 %1%2 项"))
                .arg(int(result.nodes.size()))
                .arg(result.truncated ? QStringLiteral("+") : QString{}));
    }
    return true;
}

bool NavigationCatalogCacheAccess::activateServerPrefixSearchItem(
    NavigationPane &pane,
    QTreeWidgetItem *hit) {
    if (!hit || !hit->data(0, ServerSearchResultRole).toBool() || !pane.tree_)
        return false;
    const QString profileId = hit->data(0, ProfileRole).toString();
    const auto node = hit->data(0, CatalogRole).value<quesail::CatalogNode>();
    auto *conn = pane.connectionItem(profileId);
    if (!conn)
        return false;

    const QString folderKind = quesail::parentFolderKindForObjectKind(node.kind);
    quesail::CatalogNode folderTarget;
    folderTarget.kind = folderKind;
    folderTarget.database = node.database;
    folderTarget.schema = node.schema;
    QTreeWidgetItem *folder = findTreeFolder(conn, folderTarget);
    if (!folder)
        return false;

    QTreeWidgetItem *targetItem = findObjectInFolder(folder, node);
    if (!targetItem) {
        const int row = insertRowBeforeTailMarkers(folder);
        targetItem = pane.addCatalogItem(folder, profileId, node, row);
        pane.updateTreePresentation(folder);
    }
    pane.search_->clear();
    folder->setExpanded(true);
    pane.tree_->setCurrentItem(targetItem);
    pane.tree_->scrollToItem(targetItem, QAbstractItemView::PositionAtCenter);
    pane.activate(targetItem);
    return true;
}

void NavigationCatalogCacheAccess::flushCacheForTest(const NavigationPane &pane) {
    ensureHolder(pane).ensureCache(pane.metadataPath_).flush();
}
