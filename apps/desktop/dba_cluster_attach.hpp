// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QVector>
#include <functional>

class QDialog;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QWidget;

namespace quesail::ui {

class CategoryList;

void attachClusterPagesToDbaDialog(
    CategoryList *sidebar,
    QStackedWidget *pages,
    const ConnectionProfile &profile,
    std::function<void(const QString &)> logCallback,
    std::function<void(const QString &role, const QString &badgeKind)> onRoleBadge = {},
    QVector<QWidget *> *themeAwarePagesOut = nullptr);

void attachClusterTabsToTabWidget(
    QTabWidget *tabs,
    const ConnectionProfile &profile,
    std::function<void(const QString &)> logCallback);

void refreshAttachedClusterPagesTheme(const QVector<QWidget *> &pages);

bool selectDbaDialogPageByObjectName(QDialog *dialog, const QString &pageObjectName);

void autoFitTableColumns(QTableWidget *table, int minColWidth = 56, int maxColWidth = 360);

} // namespace quesail::ui
