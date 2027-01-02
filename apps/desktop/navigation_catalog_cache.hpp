// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/catalog_tree_cache.hpp"
#include <QString>
#include <QVector>

class NavigationPane;
class QMenu;
class QTreeWidgetItem;

struct NavigationCatalogCacheAccess {
    static bool isCacheableFolderKind(const QString &kind);
    static quesail::CatalogAdaptiveTier effectiveCatalogTier(const NavigationPane &pane,
                                                             const QString &profileId,
                                                             const quesail::CatalogNode &node);
    static void applyAdaptiveCatalogProperties(const NavigationPane &pane,
                                                 const QString &profileId,
                                                 QTreeWidgetItem *item,
                                                 quesail::CatalogNode &node);
    static void preemptCatalogCountPrefetch(NavigationPane &pane);
    static bool prefetchCountsAllowedForItem(const NavigationPane &pane,
                                             const QTreeWidgetItem *parent);
    static bool tryServeCachedCatalogFolder(NavigationPane &pane,
                                            QTreeWidgetItem *item,
                                            bool *shouldRevalidate);
    static void applyCatalogFolderNodes(NavigationPane &pane,
                                        QTreeWidgetItem *item,
                                        const quesail::CatalogNode &loadedNode,
                                        const quesail::CatalogResult &result);
    static void recordAndCacheCatalogResult(NavigationPane &pane,
                                            QTreeWidgetItem *item,
                                            const quesail::CatalogResult &result);
    static void renderCatalogNodesChunked(NavigationPane &pane,
                                          QTreeWidgetItem *parent,
                                          const QVector<quesail::CatalogNode> &nodes,
                                          bool append,
                                          bool truncated,
                                          const QString &nextCursor);
    static void handleLoadMoreNodeActivated(NavigationPane &pane,
                                            QTreeWidgetItem *loadMoreItem);
    static void invalidateCatalogCache(const NavigationPane &pane,
                                       const QString &profileId,
                                       const QString &database = {},
                                       const QString &schema = {},
                                       bool clearPerf = false);
    static void invalidateCatalogCache(const QString &metadataPath,
                                       const QString &profileId,
                                       const QString &database = {},
                                       const QString &schema = {},
                                       bool clearPerf = false);
    static void applyDegradedFolderAnnotation(const NavigationPane &pane,
                                              QTreeWidgetItem *item,
                                              QString &comment);
    static void appendNavigationCatalogCacheMenu(NavigationPane &pane,
                                                 QMenu &menu,
                                                 QTreeWidgetItem *item);
    static void updateServerPrefixSearchBar(NavigationPane &pane,
                                            const QString &term,
                                            int localMatchCount);
    static bool handleServerPrefixSearchResult(NavigationPane &pane,
                                               const QString &request,
                                               const quesail::CatalogResult &result);
    static bool activateServerPrefixSearchItem(NavigationPane &pane,
                                               QTreeWidgetItem *hit);
    static void flushCacheForTest(const NavigationPane &pane);
    static int countVisibleObjectChildren(const QTreeWidgetItem *parent);
};
