#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <string_view>

namespace quesail::sql::compiler {

// Only inspect a block comment opener identified by the dialect lexer.
// Identical bytes inside literals or nested comments are not separate hints.
inline bool polarDbHintAt(const Compilation &c, std::size_t offset) {
  return c.dialect == Dialect::PostgreSQL && c.options.extension == SqlExtension::PolarDbPostgres &&
         c.source.text().compare(offset, 3, "/*+") == 0;
}

inline constexpr std::string_view polarSkipPartitionValidationParameter =
    "polar_enable_skip_partition_constraint_check";

} // namespace quesail::sql::compiler
