#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <charconv>
#include <string_view>

namespace quesail::sql::compiler::mysql_array_index {

// ARRAY belongs to the index, not the general CAST type grammar. The caller
// supplies the normalized, unquoted type name and optional character set.
template<class Name>
const char *elementError(std::string_view name, const BasicTypeSpec<Name> &type,
                         std::string_view charset, bool explicitInteger) {
  if (type.name.size() != 1 || type.arrayDimensions || type.structured || type.intervalType ||
      !type.modifiers.empty() || type.lengthSemantics || type.anchor != TypeAnchor::None ||
      (explicitInteger && name != "SIGNED" && name != "UNSIGNED"))
    return "多值索引需要单个标量元素类型";
  if (!charset.empty() && (name != "CHAR" || (charset != "binary" && charset != "utf8mb4")))
    return "多值索引的 CHAR 元素仅支持 binary 或 utf8mb4 字符集";
  const auto &args = type.arguments;
  const auto number = [&](std::size_t i, unsigned low, unsigned high) {
    if (i >= args.size() || args[i].kind != TokenKind::Number) return false;
    const auto &s = args[i].value;
    unsigned n = 0;
    const auto end = s.data() + s.size();
    const auto parsed = std::from_chars(s.data(), end, n);
    return parsed.ec == std::errc{} && parsed.ptr == end && n >= low && n <= high;
  };
  if (name == "SIGNED" || name == "UNSIGNED" || name == "DATE")
    return args.empty() ? nullptr : "多值索引的整数和 DATE 类型不接受长度参数";
  if (name == "TIME" || name == "DATETIME")
    return args.empty() || (args.size() == 1 && number(0, 0, 6))
        ? nullptr : "多值索引时间类型的小数秒精度必须在 0 到 6 之间";
  if (name == "CHAR")
    return args.size() == 1 && number(0, 1, 512) ? nullptr : "多值索引的 CHAR 需要明确的长度（1 至 512）";
  if (name == "DECIMAL") {
    if (args.empty()) return nullptr;
    if (args.size() > 2 || !number(0, 1, 65)) return "多值索引的 DECIMAL 精度必须在 1 到 65 之间";
    if (args.size() == 2) {
      unsigned precision = 0;
      const auto &p = args.front().value;
      std::from_chars(p.data(), p.data() + p.size(), precision);
      if (!number(1, 0, precision < 30 ? precision : 30))
        return "多值索引的 DECIMAL 小数位数不能超过精度或 30";
    }
    return nullptr;
  }
  return "多值索引仅支持 SIGNED、UNSIGNED、CHAR(n)、DECIMAL、DATE、TIME 或 DATETIME 元素";
}

// A composite key may put its single expanding part anywhere. Ordering
// and prefix restrictions apply to the whole key, not unrelated indexes.
template<class Keys>
std::optional<Diagnostic> shapeError(const Keys &keys) {
  const MySqlArrayIndexPart *array = nullptr;
  const IndexElement *conflict = nullptr;
  for (const auto &key : keys) {
    if (key.mysqlArray) {
      if (array)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, key.mysqlArray->keyword,
                          "同一索引只能包含一个多值键"};
      array = key.mysqlArray.get();
    }
    if (!conflict && (key.prefixLength || key.descending || key.mysqlExplicitAsc)) conflict = &key;
  }
  if (array && conflict)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, conflict->mysqlKeyRange,
                      "多值索引不支持键前缀长度或显式 ASC、DESC 排序"};
  return {};
}

template<class Ddl>
bool createsArrayIndex(const Ddl &ddl) {
  for (const auto &part : ddl.keys)
    if (part.mysqlArray) return true;
  for (const auto &action : ddl.actions)
    if (action.index && !action.indexCreationSkipped)
      for (const auto &part : action.index->keys)
        if (part.mysqlArray) return true;
  return false;
}

inline std::optional<Diagnostic> algorithmError(const ModelDdl &ddl) {
  if (ddl.mysqlAlterDirectives.empty() || !createsArrayIndex(ddl)) return {};
  // ALTER TABLE can repeat directives. Only the last of each kind
  // governs the operation, just as in mysqlAlterDirectiveError.
  bool algorithmSeen = false, lockSeen = false;
  for (auto it = ddl.mysqlAlterDirectives.rbegin(); it != ddl.mysqlAlterDirectives.rend(); ++it) {
    if (const auto *a = std::get_if<MySqlAlterAlgorithm>(&it->value)) {
      if (!algorithmSeen && *a != MySqlAlterAlgorithm::Default && *a != MySqlAlterAlgorithm::Copy)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, it->origin,
                          "创建多值索引需要 ALGORITHM=COPY 或 DEFAULT"};
      algorithmSeen = true;
    } else {
      if (!lockSeen && std::get<MySqlAlterLock>(it->value) == MySqlAlterLock::None)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, it->origin, "创建多值索引不支持 LOCK=NONE"};
      lockSeen = true;
    }
    if (algorithmSeen && lockSeen) break;
  }
  return {};
}

} // namespace quesail::sql::compiler::mysql_array_index
