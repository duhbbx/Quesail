#pragma once

#include "quesail/sql.hpp"
#include "quesail/sql/compiler/dialect.hpp"
#include <functional>

namespace quesail::sql::detail {
// Shared single source of truth mapping public lexical Dialect to compiler DialectProfile.
compiler::DialectProfile toCompilerProfile(Dialect dialect) noexcept;

// UTF-8 offsets for physical lines starting outside quoted tokens and comments.
// Returning true consumes a client command without lexing its free-form text.
using ClientLineHandler = std::function<bool(std::size_t begin, std::size_t end)>;
void visitScriptLines(std::string_view, Dialect, const ClientLineHandler &);
}
