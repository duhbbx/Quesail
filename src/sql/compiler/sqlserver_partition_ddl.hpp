#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
bool sqlServerPartitionSchemeAction(SqlServerPartitionAction);
std::optional<Diagnostic> validateSqlServerPartitionExpression(Compilation &, const ModelStatement &, ExprId);
void validateSqlServerPartitionDdl(Compilation &, const ModelStatement &);
} // namespace quesail::sql::compiler
