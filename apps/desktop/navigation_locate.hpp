// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QString>
#include <QVector>

class MainWindow;
class QTreeWidgetItem;

namespace quesail::ui {

QVector<quesail::CatalogNode> buildNavigationLocatePath(const quesail::ConnectionProfile &profile,
                                                        const quesail::CachedObjectName &match,
                                                        const QJsonObject &tableSettings);

QTreeWidgetItem *matchNavigationPathChild(QTreeWidgetItem *parent,
                                          const quesail::CatalogNode &target);

void openAndLocateObjectInNavigation(MainWindow *window,
                                     const QString &profileId,
                                     const quesail::CachedObjectName &target);

} // namespace quesail::ui
