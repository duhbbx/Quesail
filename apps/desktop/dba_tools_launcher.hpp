// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <functional>

class QMenu;
class QWidget;

namespace quesail::ui {

void attachDbaToolsMenuActions(QMenu *menu, const ConnectionProfile &profile, QWidget *parent);
bool attachDbaToolsSubmenu(QMenu *parentMenu, const ConnectionProfile &profile, QWidget *parent);
void openClusterMonitorForProfile(const ConnectionProfile &profile, QWidget *parent);

void attachExtendedDbaNodeActions(
    QMenu *menu,
    const ConnectionProfile &profile,
    const QString &nodeKind,
    const QString &objectName,
    const QString &schemaName,
    QWidget *parent,
    const std::function<void(const QString &title, const QString &sql)> &openInQueryTab);

} // namespace quesail::ui
