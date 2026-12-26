#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
struct ModelStatement;
std::shared_ptr<const ModelPgPublication> lowerPgPublication(Compilation &, const ModelPgPublication &,
    const NameResolutionContext &, const CatalogSnapshot *,
    const std::function<QueryId(const ModelStatement &)> &bindPredicate);
}
