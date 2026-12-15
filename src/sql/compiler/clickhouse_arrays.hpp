#pragma once
#include <string_view>

namespace quesail::sql::compiler {
enum class ClickHouseArrayResult { Mapped, Filtered, Predicate, Element, Index };
struct ClickHouseArrayFunction {
  const char *name;
  ClickHouseArrayResult result;
};

// These functions accept an arrow lambda in argument one. Keep recognition
// local to the call site so an arrow never changes ordinary MySQL expressions.
inline constexpr ClickHouseArrayFunction clickHouseArrayFunctions[] = {
    {"arrayMap", ClickHouseArrayResult::Mapped},
    {"arrayFilter", ClickHouseArrayResult::Filtered},
    {"arrayExists", ClickHouseArrayResult::Predicate},
    {"arrayAll", ClickHouseArrayResult::Predicate},
    {"arrayFirst", ClickHouseArrayResult::Element},
    {"arrayFirstIndex", ClickHouseArrayResult::Index},
    {"arrayLast", ClickHouseArrayResult::Element},
    {"arrayLastIndex", ClickHouseArrayResult::Index},
};

inline const ClickHouseArrayFunction *clickHouseArrayFunction(std::string_view name) {
  for (const auto &function : clickHouseArrayFunctions)
    if (name == function.name) return &function;
  return nullptr;
}
} // namespace quesail::sql::compiler
