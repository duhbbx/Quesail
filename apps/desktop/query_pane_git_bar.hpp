// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QString>
#include <functional>

class QueryPane;

struct QueryPaneGitCallbacks {
    std::function<void(const QString &repoRoot)> openGitWorkspace;
    std::function<void(const QString &sqlText, const QString &title)> openRevisionInQuery;
    std::function<void(const QString &repoRoot)> repoStateChanged;
};

void attachQueryPaneGitBar(QueryPane *pane, const QueryPaneGitCallbacks &callbacks);
void refreshQueryPaneGitBar(QueryPane *pane);
