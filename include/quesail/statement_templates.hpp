// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "table_design.hpp"
namespace quesail {
enum class StatementTemplate { Select,Insert,Update,Delete };
struct StatementTemplateOptions {
    bool quoteIdentifiers = true;
    bool includeDatabaseName = false;
};
// Produces an editable draft; it never runs SQL. Unfilled predicates match no rows.
QString statementTemplate(const ConnectionProfile&,const TableDefinition&,StatementTemplate,
                          const StatementTemplateOptions &options = {});
}
