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
    {"arrayFirstOrNull", ClickHouseArrayResult::Element},
    {"arrayFirstIndex", ClickHouseArrayResult::Index},
    {"arrayLast", ClickHouseArrayResult::Element},
    {"arrayLastOrNull", ClickHouseArrayResult::Element},
    {"arrayLastIndex", ClickHouseArrayResult::Index},
    {"arrayMax", ClickHouseArrayResult::Element},
    {"arrayMin", ClickHouseArrayResult::Element},
    {"arraySum", ClickHouseArrayResult::Element},
    {"arrayAvg", ClickHouseArrayResult::Element},
    {"arrayCount", ClickHouseArrayResult::Index},
    {"arraySort", ClickHouseArrayResult::Mapped},
    {"arrayReverseSort", ClickHouseArrayResult::Mapped},
    {"arraySplit", ClickHouseArrayResult::Filtered},
    {"arrayReverseSplit", ClickHouseArrayResult::Filtered},
    {"arrayFill", ClickHouseArrayResult::Mapped},
    {"arrayReverseFill", ClickHouseArrayResult::Mapped},
    {"arrayCumSum", ClickHouseArrayResult::Mapped},
    {"arrayReduce", ClickHouseArrayResult::Element},
    {"arrayZip", ClickHouseArrayResult::Mapped},
};

inline const ClickHouseArrayFunction *clickHouseArrayFunction(std::string_view name) {
  for (const auto &function : clickHouseArrayFunctions)
    if (name == function.name) return &function;
  return nullptr;
}
} // namespace quesail::sql::compiler
