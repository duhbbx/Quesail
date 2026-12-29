// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <functional>

class QTabWidget;
class WorkspacePane;

namespace quesail::ui {

bool tryOpenExtendedClientPane(const quesail::ConnectionProfile &profile,
                               QTabWidget *tabs,
                               const std::function<int(WorkspacePane *, const QString &)> &addTab);

} // namespace quesail::ui
