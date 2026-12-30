// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <functional>

class QWidget;

namespace quesail::ui {

void attachQueryPaneClusterBar(QWidget *pane, std::function<void()> onReconnect);
void syncQueryPaneClusterBar(QWidget *pane,
                             const ConnectionProfile *profile,
                             const QString &outcomeError = {});
bool isQueryPaneClusterAlertVisible(const QWidget *pane);

} // namespace quesail::ui
