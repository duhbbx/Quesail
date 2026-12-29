#pragma once

#include "parser.hpp"
#include "doris_signature.hpp"

#include <charconv>
#include <set>

namespace quesail::sql::compiler::detail {

// View and CTE descriptors are needed during binding, before the full
// inference pass. Preview the same collection rules without emitting
// speculative errors or marking any expression as finally typed.
SqlType dorisProjectionType(Compilation &, const ModelStatement &, ExprId);
enum class DorisTypePass { Preview, Analyze };

inline SqlType dorisLookup(Compilation &c, const ModelStatement &q, const ModelExpression &e,
                           const std::vector<SqlType> &operands, bool structOnly,
                           DorisTypePass pass = DorisTypePass::Analyze) {
  if (operands.size() != 2 || e.operands.size() != 2) return {};
  const auto &base = operands.front();
  const auto &index = operands.back();
  const auto &key = q.expressions.at(e.operands[1]);
  const auto badKey = [&](const char *message) {
    if (pass == DorisTypePass::Analyze) c.report(DiagnosticCode::InvalidQueryShape, key.origin, message);
    return SqlType{};
  };
  const auto badBase = [&] {
    if (pass == DorisTypePass::Analyze) c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[0]).origin,
             e.kind == ExprKind::Subscript && e.value == "." ? "点号字段访问需要 STRUCT 列" :
             structOnly ? "STRUCT_ELEMENT 需要 STRUCT 参数" : "Doris 下标需要 ARRAY、MAP、STRUCT 或 VARIANT");
    return SqlType{};
  };
  const auto nullable = [](SqlType t) {
    t.nullability = Nullability::Nullable;
    return t;
  };
  if (!base.arrayDimensions && !base.structured) {
    // Live metadata can contain an opaque VARIANT or an unexpanded
    // declaration. Do not turn an absent field list into a missing key.
    if (!structOnly && base.opaqueName.size() == 1 && asciiUpper(base.opaqueName.front()) == "VARIANT")
      return nullable(base);
    if (!base.opaqueName.empty() || !base.flavor.empty() || base.family == TypeFamily::Unknown) return {};
    if (base.family == TypeFamily::Null) return nullable(base);
    return badBase();
  }
  if (structOnly && (base.arrayDimensions || base.structured->kind != StructuredTypeKind::Row))
    return badBase();
  if (index.arrayDimensions || index.structured)
    return badKey("Doris 集合下标需要标量值");
  if (base.arrayDimensions) {
    // Negative indices count from the end. Zero and out-of-range
    // reads produce NULL rather than an invalid-access diagnostic.
    auto item = base;
    --item.arrayDimensions;
    return nullable(std::move(item));
  }
  const auto &shape = *base.structured;
  if (shape.kind == StructuredTypeKind::Map)
    return shape.fields.size() == 2 ? nullable(shape.fields.back()) : SqlType{};
  if (shape.kind != StructuredTypeKind::Row || shape.fields.empty()) return {};
  if (key.kind == ExprKind::String) {
    if (shape.names.size() != shape.fields.size()) return {};
    const auto name = asciiUpper(key.value);
    bool anonymous = false;
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i < shape.names.size(); ++i) {
      if ((i & 255u) == 0) checkStop(c);
      if (shape.names[i].empty()) anonymous = true;
      else if (asciiUpper(shape.names[i]) == name) {
        if (found) {
          if (pass == DorisTypePass::Analyze) c.report(DiagnosticCode::AmbiguousColumn, key.origin, "STRUCT 中有多个同名字段");
          return {};
        }
        found = i;
      }
    }
    if (found) return nullable(shape.fields[*found]);
    if (anonymous) return {};
    return badKey("STRUCT 中没有此名称的字段");
  }
  const auto *ordinal = &key;
  if (key.kind == ExprKind::Unary && key.operands.size() == 1 && (key.value == "-" || key.value == "+")) {
    ordinal = &q.expressions.at(key.operands.front());
    if (key.value == "-" && ordinal->kind == ExprKind::Number)
      return badKey("STRUCT 字段位置从 1 开始");
  }
  if (ordinal->kind == ExprKind::Number) {
    std::uint64_t position = 0;
    const auto end = ordinal->value.data() + ordinal->value.size();
    const auto parsed = std::from_chars(ordinal->value.data(), end, position);
    if (parsed.ec != std::errc{} || parsed.ptr != end || position == 0 || position > shape.fields.size())
      return badKey("STRUCT 下标应为 1 到字段总数之间的整数");
    return nullable(shape.fields[static_cast<std::size_t>(position - 1)]);
  }
  if (key.binding) return badKey("STRUCT 字段名或位置必须是常量");
  // A bound parameter or constant expression may become known later.
  return {};
}

// Check each argument before merging domains. In the preview pass CTEs
// can repeatedly reuse the same shape before the type pool charges it.
// Bound the total expanded field count as well as the path depth.
inline bool dorisFitsCollection(const SqlType &type, std::size_t remaining, std::size_t &fieldBudget) {
  if (type.arrayDimensions < 0 || static_cast<std::size_t>(type.arrayDimensions) > remaining)
    return false;
  if (!type.structured) return true;
  remaining -= static_cast<std::size_t>(type.arrayDimensions);
  if (!remaining || type.structured->fields.size() > fieldBudget) return false;
  fieldBudget -= type.structured->fields.size();
  for (const auto &field : type.structured->fields)
    if (!dorisFitsCollection(field, remaining - 1, fieldBudget)) return false;
  return true;
}

// Doris pairs STRUCT fields by position, independently of their labels.
// Compare known shapes only. String/JSON input can be decoded at execution
// time and missing catalog facts cannot establish a width mismatch.
inline void checkDorisCastShape(Compilation &c, const SqlType &input, const SqlType &target,
                                const BasicTypeSpec<std::vector<std::string>> &syntax) {
  if (!input.structured || !target.structured || !syntax.structured) return;
  std::size_t budget = std::min<std::size_t>(4096, c.options.limits.nodes);
  const auto compare = [&](auto &&self, const SqlType &source, const SqlType &dest,
                           const auto &spec, std::size_t depth) -> bool {
    if (!budget || depth >= dorisCollectionLimit) return false;
    if ((--budget & 127u) == 0) checkStop(c);
    if (source.arrayDimensions != dest.arrayDimensions || !source.structured ||
        !dest.structured || !spec.structured) return false;
    const auto &left = *source.structured;
    const auto &right = *dest.structured;
    if (left.kind != right.kind || left.fields.empty() || right.fields.empty() ||
        right.fields.size() != spec.structured->fields.size()) return false;
    if (left.fields.size() != right.fields.size()) {
      if (right.kind != StructuredTypeKind::Row) return false;
      c.report(DiagnosticCode::InvalidQueryShape, spec.origin,
               "Doris STRUCT 转换要求源类型与目标类型的字段数量一致");
      return true;
    }
    for (std::size_t i = 0; i < left.fields.size() && budget; ++i)
      if (self(self, left.fields[i], right.fields[i], spec.structured->fields[i], depth + 1))
        return true;
    return false;
  };
  compare(compare, input, target, syntax, 0);
}

inline SqlType dorisConstructor(Compilation &c, const ModelStatement &q, const ModelExpression &e,
                                const std::vector<SqlType> &args, std::string_view name,
                                SqlType (*commonType)(const std::vector<SqlType> &),
                                DorisTypePass pass = DorisTypePass::Analyze) {
  if (args.size() != e.operands.size()) return {};
  const bool map = name == "MAP";
  const bool named = name == "NAMED_STRUCT";
  if ((map || named) && args.size() % 2) return {}; // Diagnosed by the signature pass.
  auto fieldBudget = pass == DorisTypePass::Preview ? std::size_t{4096} : std::numeric_limits<std::size_t>::max();
  for (std::size_t i = 0; i < args.size(); ++i) {
    if ((i & 255u) == 0) checkStop(c);
    if (!dorisFitsCollection(args[i], dorisCollectionLimit - 1, fieldBudget)) {
      if (pass == DorisTypePass::Analyze) c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
               "Doris 集合构造超过允许的类型嵌套层数");
      return {};
    }
  }
  SqlType result;
  if (name == "ARRAY") {
    result = commonType(args);
    if (args.empty()) result.family = TypeFamily::Null;
    ++result.arrayDimensions;
  } else if (map) {
    std::vector<SqlType> keys, values;
    keys.reserve(args.size() / 2);
    values.reserve(args.size() / 2);
    for (std::size_t i = 0; i < args.size(); i += 2) {
      if ((i & 255u) == 0) checkStop(c);
      if (args[i].arrayDimensions || args[i].structured) {
        if (pass == DorisTypePass::Analyze) c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
                 "MAP 的键必须是标量");
        return {};
      }
      keys.push_back(args[i]);
      values.push_back(args[i + 1]);
    }
    // The key and value domains are independent. Repeated and NULL
    // keys are legal; deduplication is up to the execution engine.
    auto shape = std::make_shared<StructuredSqlType>();
    shape->kind = StructuredTypeKind::Map;
    shape->fields = {commonType(keys), commonType(values)};
    result.structured = std::move(shape);
  } else {
    if ((!named && name != "STRUCT") || args.empty()) return {};
    auto shape = std::make_shared<StructuredSqlType>();
    shape->kind = StructuredTypeKind::Row;
    std::set<std::string> names;
    for (std::size_t i = 0; i < args.size(); i += named ? 2 : 1) {
      if ((i & 255u) == 0) checkStop(c);
      if (named) {
        const auto &key = q.expressions.at(e.operands[i]);
        if (key.kind == ExprKind::String) {
          if (key.value.empty() || !names.insert(asciiUpper(key.value)).second) {
            if (pass == DorisTypePass::Analyze) c.report(DiagnosticCode::InvalidQueryShape, key.origin, "NAMED_STRUCT 字段名不能为空或重复");
            return {};
          }
          shape->names.push_back(key.value);
        } else if (key.binding || key.kind == ExprKind::Number || key.kind == ExprKind::Null ||
                   args[i].arrayDimensions || args[i].structured) {
          if (pass == DorisTypePass::Analyze) c.report(DiagnosticCode::InvalidQueryShape, key.origin, "NAMED_STRUCT 字段名必须是常量字符串");
          return {};
        } else {
          // Parameterized / unevaluated name: preserve ordinal access without
          // asserting that the complete list of names is available.
          shape->names.emplace_back();
        }
      } else {
        shape->names.push_back("col" + std::to_string(i + 1));
      }
      shape->fields.push_back(args[i + (named ? 1 : 0)]);
      shape->fields.back().nullability = Nullability::Nullable;
    }
    result.structured = std::move(shape);
  }
  result.nullability = Nullability::NotNull;
  return result;
}

} // namespace quesail::sql::compiler::detail
