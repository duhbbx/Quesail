// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <functional>

class QTabWidget;
class WorkspacePane;

namespace quesail::ui {

bool hasDedicatedExtendedWorkbench(quesail::DatabaseKind driver, bool includeOptionalWorkbenches);
bool extendedWorkbenchRequiresAuth(quesail::DatabaseKind driver);
bool tryOpenExtendedClientPane(const quesail::ConnectionProfile &profile,
                               QTabWidget *tabs,
                               const std::function<int(WorkspacePane *, const QString &)> &addTab,
                               const std::function<void(const quesail::ConnectionProfile &)> &onCreateDraft = {});

} // namespace quesail::ui
