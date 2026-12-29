#include "frontends_mysql.hpp"
#include "../parser/stack_budget.hpp"
#include <charconv>

namespace quesail::sql::compiler {

SqlType lowerClickHouseType(const ClickHouseSettings::Value &node, std::size_t depth,
                            const std::function<void(std::size_t)> &visit) {
  visit(depth);
  const auto &name = node.text;
  const auto &args = node.children;
  const auto number = [&](std::size_t i, std::uint64_t fallback = 0) {
    if (i >= args.size() || args[i].kind != ClickHouseSettings::Kind::Number) return fallback;
    const auto &s = args[i].text;
    std::uint64_t value = 0;
    return std::from_chars(s.data(), s.data() + s.size(), value).ec == std::errc{} ? value : fallback;
  };
  SqlType type;
  type.nullability = Nullability::NotNull;
  if (name == "Nullable" || name == "LowCardinality" || name == "Array") {
    if (args.size() != 1) return {};
    type = lowerClickHouseType(args.front(), depth + 1, visit);
    if (name == "Nullable") type.nullability = Nullability::Nullable;
    else if (name == "Array") {
      ++type.arrayDimensions;
      type.nullability = Nullability::NotNull;
    }
  } else if (name == "Tuple" || name == "Map") {
    auto fields = std::make_shared<StructuredSqlType>();
    fields->kind = name == "Tuple" ? StructuredTypeKind::Row : StructuredTypeKind::Map;
    for (const auto &field : args) {
      if (name == "Tuple") fields->names.push_back(field.fieldName);
      fields->fields.push_back(lowerClickHouseType(field, depth + 1, visit));
    }
    type.structured = std::move(fields);
  } else if (name == "Bool") type.family = TypeFamily::Boolean;
  else if (name == "String" || name == "FixedString") {
    type.family = TypeFamily::String;
    if (name == "FixedString") {
      type.lengthUnit = LengthUnit::Bytes;
      type.length = number(0);
    }
  } else if (name == "Date" || name == "Date32") type.family = TypeFamily::Date;
  else if (name == "DateTime" || name == "DateTime64") {
    type.family = TypeFamily::Timestamp;
    type.precision = name == "DateTime" ? 0 : static_cast<int>(number(0, 3));
    if (!args.empty() && args.back().kind == ClickHouseSettings::Kind::String)
      type.timeZone = TimeZoneKind::With;
  } else if (name == "Float32" || name == "Float64") {
    type.family = TypeFamily::Floating;
    type.bits = name == "Float32" ? 32 : 64;
  } else if (name == "Decimal" || clickHouseDecimalPrecision(name)) {
    type.family = TypeFamily::Decimal;
    type.precision = name == "Decimal" ? static_cast<int>(number(0, 10)) : clickHouseDecimalPrecision(name);
    type.scale = static_cast<int>(number(name == "Decimal" ? 1 : 0));
  } else {
    const bool unsignedInt = name.compare(0, 4, "UInt") == 0;
    if (unsignedInt || name.compare(0, 3, "Int") == 0) {
      const auto width = std::string_view(name).substr(unsignedInt ? 4 : 3);
      if (width == "8" || width == "16" || width == "32" || width == "64" || width == "128" || width == "256") {
        type.family = TypeFamily::Integer;
        type.unsignedInteger = unsignedInt;
        // The shared type table only models widths up to 128 bits.
        if (width == "256") type.opaqueName = {name};
        else type.bits = width == "8" ? 8 : width == "16" ? 16 : width == "32" ? 32 : width == "64" ? 64 : 128;
        return type;
      }
    }
    type.opaqueName = {name};
    type.nullability = Nullability::Unknown;
  }
  return type;
}

// Catalog metadata has its own bounded token stream. Reuse the same native
// grammar and type lowering as {parameter:Type}, without compiling SQL.
std::optional<SqlType> parseClickHouseCatalogType(Compilation &context) {
  auto parser = std::make_unique<ClickHouseParser>(context);
  const auto syntax = parser->settingParameterType(0);
  if (parser->current().kind != TokenKind::End || !parser->analysisDiagnostics().empty()) return {};
  return lowerClickHouseType(syntax, 0, [&](std::size_t depth) {
    if (depth >= context.options.limits.nesting || detail::lowCompilerStack()) throw CompilationAborted{};
    checkStop(context);
  });
}

bool ClickHouseParser::customTableOption(ModelDdl &d) {
  const auto cstBegin = current().range.begin;
  auto skipClauseExpr = [&]() {
    int paren = 0;
    while (current().kind != TokenKind::End) {
      if (at("(")) ++paren;
      else if (at(")")) {
        if (paren == 0) break;
        --paren;
      } else if (paren == 0 && (at(";") || at("ENGINE") || at("PARTITION") || at("PRIMARY") ||
                                at("ORDER") || at("SAMPLE") || at("TTL") || at("SETTINGS") ||
                                at("COMMENT") || at("AS"))) {
        break;
      }
      take();
    }
  };
  if (eat("ENGINE")) {
    eat("=");
    auto engineName = namePart(true);
    d.engine = engineName.text;
    if (eat("(")) {
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
    }
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::StorageClause, {cstBegin, previous().range.end});
    return true;
  }
  if ((at("PARTITION") || at("PRIMARY") || at("ORDER") || at("SAMPLE")) &&
      (at("BY", 1) || (at("PRIMARY") && at("KEY", 1)))) {
    const auto kind = at("PARTITION") ? cst::SyntaxKind::PartitionClause : cst::SyntaxKind::OptionClause;
    take();
    take();
    skipClauseExpr();
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(kind, {cstBegin, previous().range.end});
    return true;
  }
  if (eat("TTL")) {
    skipClauseExpr();
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
    return true;
  }
  if (eat("SETTINGS")) {
    if (at("(")) {
      skipClauseExpr();
    } else {
      do {
        if (current().kind == TokenKind::End || at(";")) break;
        take();
        if (eat("=")) {
          int paren = 0;
          while (current().kind != TokenKind::End) {
            if (at("(")) ++paren;
            else if (at(")")) {
              if (paren == 0) break;
              --paren;
            } else if (paren == 0 && (at(",") || at(";") || at("COMMENT") || at("AS"))) {
              break;
            }
            take();
          }
        }
      } while (eat(","));
    }
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::ClickHouseSettingsClause, {cstBegin, previous().range.end});
    return true;
  }
  return false;
}

bool ClickHouseParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) {
  const auto cstBegin = current().range.begin;
  auto skipExpr = [&]() {
    int paren = 0;
    while (current().kind != TokenKind::End) {
      if (at("(")) ++paren;
      else if (at(")")) {
        if (paren == 0) break;
        --paren;
      } else if (paren == 0 && (at(",") || at(";") || at("COMMENT") || at("CODEC") ||
                                at("TTL") || at("DEFAULT") || at("MATERIALIZED") ||
                                at("ALIAS") || at("EPHEMERAL"))) {
        break;
      }
      take();
    }
  };
  if (eat("MATERIALIZED") || eat("ALIAS") || eat("TTL")) {
    skipExpr();
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
    return true;
  }
  if (eat("EPHEMERAL")) {
    if (!at(",") && !at(")") && !at("COMMENT") && !at("CODEC") && !at("TTL"))
      skipExpr();
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
    return true;
  }
  if (eat("CODEC")) {
    if (eat("(")) {
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
    }
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
    return true;
  }
  if (eat("COMMENT")) {
    if (current().kind == TokenKind::String) take();
    if (cstRecorder_ && previous().range.end > cstBegin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
    return true;
  }
  return false;
}

} // namespace quesail::sql::compiler
