#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

// ORDER OF denotes the actual sort of a row source, not a scalar column.
// The order belongs to the immediate subselect, not an arbitrary inner FROM.
// An opaque view's definition may not be available in the local catalog.
enum class Db2OrderSource { Ordered, Unspecified, MissingOrder, Ineligible, Unknown };

inline Db2OrderSource db2OrderSource(const ModelProgram &program, const ModelTable &source,
                                     SqlExtension platform, bool inWindow) {
  if (source.pseudo || source.workingTableOf || source.sourceFunctionColumnAliases)
    return Db2OrderSource::Ineligible;
  if (inWindow && platform == SqlExtension::Db2ForZos &&
      (source.cteMaterialization == CteMaterialization::Materialized ||
       (source.definition && source.definition->kind == ObjectKind::MaterializedView)))
    return Db2OrderSource::Ineligible;
  if (!source.query) {
    if (isDb2ForI(platform)) return Db2OrderSource::Ineligible;
    if (!source.definition || source.definition->kind == ObjectKind::View)
      return Db2OrderSource::Unknown;
    return Db2OrderSource::MissingOrder;
  }
  const auto &nested = program.at(source.query - 1);
  if (!nested.orderBy.empty()) return Db2OrderSource::Ordered;
  // Db2 for i permits an unordered nested table at the result level.
  // The same designator is invalid in a window ORDER BY.
  if (isDb2ForI(platform) && !inWindow) return Db2OrderSource::Unspecified;
  return Db2OrderSource::MissingOrder;
}

} // namespace quesail::sql::compiler
