// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

// Umbrella header preserved for compatibility; new code should include only
// the focused headers it needs:
//   - quesail/database_scope.hpp
//   - quesail/database_search.hpp
//   - quesail/database_dictionary.hpp
//   - quesail/database_export_tools.hpp
#include "background_tasks.hpp"
#include "database_dictionary.hpp"
#include "database_export_tools.hpp"
#include "database_scope.hpp"
#include "database_search.hpp"
#include "namespace_design.hpp"

namespace quesail {

struct DatabaseProperties {
    QString charset, collation, owner;
    int userVersion = 0;
    NamespaceOptions options;
};

DatabaseProperties loadDatabaseProperties(const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString alterDatabaseSql(const ConnectionProfile&, const CatalogNode&, const DatabaseProperties&);
void applyDatabaseProperties(const ConnectionProfile&, const CatalogNode&, const DatabaseProperties&, const Cancellation&);

} // namespace quesail
