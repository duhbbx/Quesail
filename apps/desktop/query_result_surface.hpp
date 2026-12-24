// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "query_surface_spec.hpp"
#include "quesail/table_design.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <functional>

class QueryResultPage;
class QTreeWidget;

namespace quesail {

enum class WorkspaceTabKind;

QString queryResultViewModeSettingKey(DatabaseKind driver);
QString savedQueryResultViewMode(const QuerySurfaceSpec &spec, DatabaseKind driver);

void populateQueryJsonTree(QTreeWidget *tree, const QString &jsonText);

void refreshQueryJsonResultView(QueryResultPage *page,
                                DatabaseKind driver,
                                const QString &lastError,
                                bool executing);

void applyQueryResultViewMode(
    QueryResultPage *page,
    const QString &mode,
    const QuerySurfaceSpec &spec,
    DatabaseKind driver,
    WorkspaceTabKind tabKind,
    const QueryResult &rawResult,
    const QString &lastError,
    bool executing,
    const std::function<void(QueryResultPage *)> &syncTransposed,
    const std::function<void(QueryResultPage *)> &updateColumnActions);

void updateQueryResultViewControls(
    QueryResultPage *page,
    const QuerySurfaceSpec &spec,
    DatabaseKind driver,
    WorkspaceTabKind tabKind,
    const QueryResult &rawResult,
    const QString &lastError,
    bool executing,
    const std::function<void()> &updateFooter,
    const std::function<void(QueryResultPage *)> &syncTransposed,
    const std::function<void(QueryResultPage *)> &updateColumnActions);

QString detectQueryResultSurfaceNotice(DatabaseKind driver, const QueryResult &result);
bool shouldPreferChartTab(const QuerySurfaceSpec &spec, const QueryResult &result);

} // namespace quesail
