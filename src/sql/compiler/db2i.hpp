#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

std::shared_ptr<const ModelDb2iLabel> lowerDb2iLabel(Compilation &, const ModelDb2iLabel &,
    const NameResolutionContext &, const CatalogSnapshot *);
void validateDb2iRecordNumbers(Compilation &);
void validateDb2iNames(Compilation &, const ModelDdl &);

} // namespace quesail::sql::compiler
