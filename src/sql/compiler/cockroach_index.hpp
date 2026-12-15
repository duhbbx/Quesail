#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include <locale>
#include <sstream>

namespace quesail::sql::compiler {

inline CockroachIndexPrefix cockroachIndexKind(CockroachIndexPrefix prefix, std::string_view method) {
  if (method == "gin" || method == "gist") return CockroachIndexPrefix::Inverted;
  if (method == "cspann" || method == "hnsw") return CockroachIndexPrefix::Vector;
  return prefix;
}

inline CockroachIndexPrefix cockroachIndexKind(const ModelDdl &ddl) {
  const auto prefix = ddl.cockroachIndex ? ddl.cockroachIndex->prefix : CockroachIndexPrefix::Ordinary;
  return ddl.indexMethod.empty() ? prefix : cockroachIndexKind(prefix, ddl.indexMethod.front());
}

// The server requires a floating constant, not a signed expression. Retain
// the original spelling so an emitted probability does not lose precision.
inline bool cockroachVisibilityFraction(std::string_view value) {
  if (value.empty() || value.size() > 128 || value.front() == '-' || value.front() == '+' ||
      value.find_first_of(".eE") == std::string_view::npos ||
      value.find_first_not_of("0123456789.eE+-") != std::string_view::npos) return false;
  std::istringstream stream{std::string(value)};
  stream.imbue(std::locale::classic());
  double fraction = 0;
  return (stream >> fraction) && stream.eof() && fraction >= 0 && fraction <= 1;
}

inline std::string_view cockroachStoredName(CockroachStoredColumns stored) {
  switch (stored) {
  case CockroachStoredColumns::Storing: return "STORING";
  case CockroachStoredColumns::Covering: return "COVERING";
  case CockroachStoredColumns::Include: return "INCLUDE";
  case CockroachStoredColumns::None: return {};
  }
  return {};
}

inline std::string_view cockroachVisibilityName(CockroachVisibility visibility) {
  switch (visibility) {
  case CockroachVisibility::Visible: return "VISIBLE";
  case CockroachVisibility::NotVisible: return "NOT VISIBLE";
  case CockroachVisibility::Invisible: return "INVISIBLE";
  case CockroachVisibility::Fraction: return "VISIBILITY";
  case CockroachVisibility::Default: return {};
  }
  return {};
}

} // namespace quesail::sql::compiler
