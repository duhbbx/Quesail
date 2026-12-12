#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
void validateSqlServerSwitchTables(Compilation &, const ModelStatement &, SourceRange, const CatalogSnapshot *);
void validateSqlServerSwitchPartitions(Compilation &);
} // namespace quesail::sql::compiler
