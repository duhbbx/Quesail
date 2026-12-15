#pragma once
#include <cstddef>
#include <optional>
#include <string_view>

namespace quesail::sql::compiler {
// Strict syntax-only prefix parse. No catalog lookup or completion recovery.
std::optional<std::size_t> mysqlRoutineDefinitionEnd(std::string_view source);
}
