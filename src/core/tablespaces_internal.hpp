// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/tablespaces.hpp"

namespace quesail::detail {

bool isExtendedTablespaceFamily(TablespaceFamily family);
CatalogResult loadExtendedTablespaces(Database &db, const ConnectionProfile &profile, const Cancellation &cancel);
QVector<TablespaceAction> extendedTablespaceActions(const ConnectionProfile &profile, const CatalogNode &node);
CatalogObjectDetails readExtendedTablespaceDetails(Database &db, const ConnectionProfile &profile,
                                                   const CatalogNode &node, const Cancellation &cancel);
QString extendedTablespaceSql(const ConnectionProfile &profile, const CatalogNode &node,
                              const TablespaceRequest &request);
CatalogObjectChangeResult applyExtendedTablespace(const ConnectionProfile &profile, const CatalogNode &node,
                                                  const TablespaceRequest &request, const Cancellation &cancel);

} // namespace quesail::detail
