#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

std::string_view mysqlAlterAlgorithmName(MySqlAlterAlgorithm);
std::string_view mysqlAlterLockName(MySqlAlterLock);
std::optional<Diagnostic> mysqlAlterDirectiveError(Dialect, const LanguageOptions &,
    const std::vector<MySqlAlterDirective> &);
bool mysqlPlacementSupported(DialectProfile, AlterKind, MySqlColumnPosition);
bool mysqlColumnShapeAction(AlterKind);
std::optional<Diagnostic> applyMySqlColumnChanges(TableDefinition &, const ModelDdl &, DialectProfile);
std::optional<Diagnostic> tiDbIndexAlgorithmError(const ModelDdl &);

} // namespace quesail::sql::compiler
