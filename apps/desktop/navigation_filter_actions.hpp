// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>

class NavigationPane;
class QMenu;
class QTreeWidgetItem;

namespace quesail {
struct CatalogNode;
struct CatalogResult;
} // namespace quesail

void attachNavigationCatalogFilter(const NavigationPane &pane,
                                   const QString &profileId,
                                   quesail::CatalogNode &node);

void appendNavigationObjectFilterMenu(NavigationPane &pane,
                                      QMenu &menu,
                                      QTreeWidgetItem *item);

void applyNavigationFilterAnnotations(const NavigationPane &pane,
                                      QTreeWidgetItem *item,
                                      QString &countText,
                                      QString &comment);

void appendNavigationFilteredEmptyNote(const NavigationPane &pane,
                                       QTreeWidgetItem *item,
                                       const quesail::CatalogResult &result);
