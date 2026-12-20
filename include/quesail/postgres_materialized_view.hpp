// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "source_design.hpp"

namespace quesail {
SourceDefinition readPostgresMaterializedView(Database&, const ConnectionProfile&, const CatalogNode&,
                                              const Cancellation&);
QString postgresMaterializedViewScript(const SourceDefinition&);
SourceDesignResult replacePostgresMaterializedView(Database&, const ConnectionProfile&, const SourceDefinition&,
                                                   const CatalogNode&, const QString&, const Cancellation&);
QString buildPostgresMaterializedViewIndexesSql(const QString& schema, const QString& matViewName);
QString buildPostgresRefreshMaterializedViewSql(const QString& schema,
                                                const QString& viewName,
                                                bool concurrently = false,
                                                bool withData = true);
}
