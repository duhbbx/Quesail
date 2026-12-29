#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

inline constexpr std::pair<DorisColumnRole, const char *> dorisColumnRoles[] = {
    {DorisColumnRole::Key, "KEY"}, {DorisColumnRole::Sum, "SUM"}, {DorisColumnRole::Min, "MIN"},
    {DorisColumnRole::Max, "MAX"}, {DorisColumnRole::Replace, "REPLACE"},
    {DorisColumnRole::ReplaceIfNotNull, "REPLACE_IF_NOT_NULL"},
    {DorisColumnRole::HllUnion, "HLL_UNION"}, {DorisColumnRole::BitmapUnion, "BITMAP_UNION"}};
constexpr const char *dorisColumnRoleName(DorisColumnRole role) {
  for (const auto &entry : dorisColumnRoles)
    if (entry.first == role) return entry.second;
  return "";
}

// Keep completion and semantic diagnostics in sync, without rejecting
// numeric aliases that this frontend has not resolved yet.
inline const char *dorisColumnRoleError(DorisColumnRole role, std::string_view type, bool structured) {
  // ARRAY is normalized to its scalar element plus rank. Check the
  // collection before looking at the leaf (e.g. SUM on ARRAY<INT>).
  if (structured && role != DorisColumnRole::Replace && role != DorisColumnRole::ReplaceIfNotNull)
    return "Doris 集合字段不能用作键，聚合方式仅支持 REPLACE 或 REPLACE_IF_NOT_NULL";
  if (role == DorisColumnRole::HllUnion && type != "HLL")
    return "Doris HLL_UNION needs an HLL value column";
  if (role == DorisColumnRole::BitmapUnion && type != "BITMAP")
    return "Doris BITMAP_UNION needs a BITMAP value column";
  if (role == DorisColumnRole::Sum &&
      (type == "VARCHAR" || type == "CHAR" || type == "STRING" || type == "DATE" || type == "DATEV2" ||
       type == "DATETIME" || type == "DATETIMEV2" || type == "HLL" || type == "BITMAP" ||
       type == "JSON" || type == "JSONB" || type == "VARIANT" || structured))
    return "Doris SUM needs a numeric value column";
  return nullptr;
}

} // namespace quesail::sql::compiler
