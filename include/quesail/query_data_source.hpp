// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "database.hpp"

namespace quesail {
struct CatalogNode;
// Resolve a simple SELECT against the same session that ran it.
std::optional<QueryDataSource> queryDataSource(Database&, const ConnectionProfile&, const QString&,
                                               const Cancellation&, const QueryResult* snapshot = nullptr,
                                               bool allowExplicitColumns = true);
bool supportsCachedQueryEditing(DatabaseKind);
QString queryEditTableIdentity(Database&, const CatalogNode&, const Cancellation&,
                                 DatabaseKind = DatabaseKind::Oracle,
                                 QString* diagnostic = nullptr);
}
