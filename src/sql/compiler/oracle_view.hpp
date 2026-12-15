#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
void retainOracleViewBindingDiagnostics(Compilation &, ModelDdl &, std::size_t first);
void validateOracleViewKeys(Compilation &, const DdlSyntax &, const ModelDdl &, const NameResolutionContext &,
                            const CatalogSnapshot *, const TableDefinition *existing = nullptr);
void rememberOracleViewConstraints(TableDefinition &, const ModelDdl &);
std::optional<Diagnostic> alterOracleViewConstraints(TableDefinition &, const ModelOracleView &);
void validateOracleViewSource(Compilation &, const ModelDdl &, const ModelStatement &);
void validateOracleViewWrite(Compilation &, const ModelStatement &);
}
