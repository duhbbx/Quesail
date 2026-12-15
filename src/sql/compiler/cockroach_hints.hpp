#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include <array>
#include <bitset>

namespace quesail::sql::compiler {

inline constexpr std::array<std::string_view, 10> cockroachHintNames{{
    "FORCE_INDEX", "ASC", "DESC", "NO_INDEX_JOIN", "NO_ZIGZAG_JOIN", "NO_FULL_SCAN",
    "AVOID_FULL_SCAN", "IGNORE_FOREIGN_KEYS", "FORCE_INVERTED_INDEX", "FORCE_ZIGZAG"}};
static_assert(cockroachHintNames.size() == static_cast<std::size_t>(CockroachHintKind::ForceZigzag) + 1);

inline std::string_view cockroachHintName(CockroachHintKind kind) {
  const auto index = static_cast<std::size_t>(kind);
  return index < cockroachHintNames.size() ? cockroachHintNames[index] : std::string_view{};
}

inline std::optional<CockroachHintKind> cockroachHintKind(std::string_view upper) {
  for (std::size_t i = 0; i < cockroachHintNames.size(); ++i)
    if (upper == cockroachHintNames[i]) return static_cast<CockroachHintKind>(i);
  return {};
}

// Incremental state is shared by the completion probe and validation. Do not
// require FORCE_INDEX to precede ASC/DESC: either order is valid in braces.
class CockroachHintState {
  using H = CockroachHintKind;
  std::bitset<cockroachHintNames.size()> seen_;
  bool bareZigzag_ = false;

public:
  bool has(H kind) const { return seen_.test(static_cast<std::size_t>(kind)); }
  bool permits(H kind, bool withIndex) const {
    if (cockroachHintName(kind).empty()) return false;
    if (kind != H::ForceZigzag && has(kind)) return false;
    if (kind != H::ForceZigzag && withIndex != (kind == H::ForceIndex)) return false;
    switch (kind) {
    case H::Asc:
    case H::Desc:
      return !has(H::Asc) && !has(H::Desc) && !has(H::NoIndexJoin) &&
          !has(H::ForceInvertedIndex) && !has(H::ForceZigzag);
    case H::ForceIndex:
      return !has(H::NoIndexJoin) && !has(H::ForceInvertedIndex) && !has(H::ForceZigzag);
    case H::NoIndexJoin:
      return !has(H::ForceIndex) && !has(H::Asc) && !has(H::Desc) && !has(H::ForceZigzag);
    case H::NoZigzagJoin:
      return !has(H::ForceZigzag);
    case H::ForceZigzag:
      return !has(H::NoIndexJoin) && !has(H::ForceIndex) && !has(H::Asc) && !has(H::Desc) &&
          !has(H::NoZigzagJoin) && (!has(H::ForceZigzag) || (withIndex && !bareZigzag_));
    case H::ForceInvertedIndex:
      return !has(H::ForceIndex) && !has(H::Asc) && !has(H::Desc);
    default: return true;
    }
  }
  bool accept(H kind, bool withIndex) {
    if (!permits(kind, withIndex)) return false;
    seen_.set(static_cast<std::size_t>(kind));
    if (kind == H::ForceZigzag) bareZigzag_ = !withIndex;
    return true;
  }
  bool complete() const { return (!has(H::Asc) && !has(H::Desc)) || has(H::ForceIndex); }
};

} // namespace quesail::sql::compiler
