#include "frontends_mysql.hpp"
#include "../stack_budget.hpp"
#include <charconv>
#include <unordered_set>
#include <utility>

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

bool ClickHouseParser::scalarWithAhead() const {
  if (!nameToken()) return true;
  if (at("AS", 1) && at("(", 2)) return false;
  if (!at("(", 1)) return true;
  // Preserve named CTE column lists, but parse f(x) AS alias as a call.
  auto part = std::size_t{2};
  while (cursor_ + part < tokens_.size()) {
    const auto kind = tokens_[cursor_ + part].kind;
    if (kind != TokenKind::Identifier && kind != TokenKind::Word) break;
    ++part;
    if (!at(",", part)) break;
    ++part;
  }
  return !(at(")", part) && at("AS", part + 1) && at("(", part + 2));
}

std::optional<Statement> ClickHouseParser::dialectStatement() {
  if (!at("SET") || at("TRANSACTION", 1)) return MySQLParser::dialectStatement();
  Statement statement;
  statement.kind = StatementKind::ClickHouseSet;
  statement.clickHouseSettings = settingsClause(true);
  return statement;
}

void ClickHouseParser::dialectInsertSourcePrefix(Statement &statement) {
  // INSERT settings belong to the write, independently of a SELECT's own tail.
  const bool hasSettings = at("SETTINGS");
  if (hasSettings) {
    if (!statement.modifiers.empty() ||
        (statement.target && statement.target->alias))
      fail("ClickHouse SETTINGS requires a plain INSERT target");
    statement.clickHouseSettings = settingsClause(false);
  }
  if (completionNameAhead()) {
    nameCompletionProbe_->clickHouseSourceSlot = true;
    nameCompletionProbe_->keywords = {"VALUES", "SELECT", "WITH"};
    if (!hasSettings) nameCompletionProbe_->keywords.push_back("SETTINGS");
  }
  if (hasSettings && !at("VALUES") && !at("SELECT") && !at("WITH") && !(at("(") && queryAhead()))
    fail("expected VALUES or a query after ClickHouse INSERT SETTINGS");
}

std::optional<ClickHouseSelectTail> clickHouseSelectTail(std::string_view sql) {
  // A source edit only needs syntax. Do not bind objects or reprint the SQL.
  LanguageOptions language;
  language.extension = SqlExtension::ClickHouse;
  language.limits.statements = 1;
  language.limits.nesting = 32;
  if (sql.empty() || sql.size() > language.limits.sourceBytes) return {};
  auto c = std::make_unique<Compilation>(Dialect::MySQL, std::string(sql), language, "<clickhouse-tail>");
  c->names.dialect = c->dialect;
  bool parsedOk = false;
  try {
    lex(*c);
    if (!c->diagnostics.empty()) return {};
    auto parser = createParser(*c);
    parser->parse();
    parsedOk = c->diagnostics.empty() && parser->analysisDiagnostics().empty() &&
               c->statements.size() == 1;
  } catch (const CompilationAborted &) {
    return {};
  }
  if (parsedOk) {
    const auto &query = c->statements.front();
    if (query.kind != StatementKind::Select || query.setOperation || query.valuesQuery ||
        query.mySqlQueryGroup || query.mysqlSelectInto || !query.rowLocks.empty()) return {};
    ClickHouseSelectTail result;
    result.limited = query.limit.syntax != LimitSyntax::None || query.limitBy.has_value();
    auto boundary = sql.size();
    const auto recordSettings = [&](const ClickHouseSettings &settings) {
      result.settingsEnd = settings.origin.end;
      for (const auto &entry : settings.entries)
        if (asciiUpper(entry.name) == "JOIN_USE_NULLS") result.joinUseNulls = true;
    };
    if (query.clickHouseOutput) {
      boundary = query.clickHouseOutput->origin.begin;
      if (query.clickHouseOutput->settings) recordSettings(*query.clickHouseOutput->settings);
    }
    if (query.clickHouseSettings) {
      boundary = query.clickHouseSettings->origin.begin;
      recordSettings(*query.clickHouseSettings);
    }
    for (const auto &token : c->tokens) {
      if (token.range.begin >= boundary || token.kind == TokenKind::End) break;
      if (token.kind == TokenKind::Comment) continue;
      if (token.kind == TokenKind::Symbol && token.value == ";") break;
      if (!result.bodyEnd) {
        if (token.kind != TokenKind::Word) return {};
        const auto head = asciiUpper(token.value);
        if (head != "SELECT" && head != "WITH") return {};
      }
      result.bodyEnd = token.range.end;
    }
    if (!result.bodyEnd || result.bodyEnd > boundary || boundary > sql.size()) return {};
    if (result.settingsEnd && (*result.settingsEnd <= result.bodyEnd || *result.settingsEnd > sql.size())) return {};
    return result;
  }

  // Fallback lexical scan on c->tokens when ClickHouseParser rejects unquoted
  // identifiers (e.g. system/some) or unmodeled ClickHouse clauses.
  const auto &tokens = c->tokens;
  const auto nextNonComment = [&](std::size_t idx) -> std::size_t {
    while (idx < tokens.size() && tokens[idx].kind == TokenKind::Comment) ++idx;
    return idx;
  };
  ClickHouseSelectTail result;
  int parenDepth = 0;
  bool seenFirst = false;
  bool seenSelect = false;
  bool seenSemi = false;
  bool inSettings = false;
  std::optional<std::size_t> settingsStart;
  std::optional<std::size_t> formatStart;
  std::optional<std::size_t> semiPos;

  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &tok = tokens[i];
    if (tok.kind == TokenKind::End) break;
    if (tok.kind == TokenKind::Comment) continue;
    if (seenSemi) return {};
    if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      ++parenDepth;
      continue;
    }
    if (tok.kind == TokenKind::Symbol && tok.value == ")") {
      if (parenDepth == 0) return {};
      --parenDepth;
      continue;
    }
    if (parenDepth != 0) continue;
    if (tok.kind == TokenKind::Symbol && tok.value == ";") {
      seenSemi = true;
      semiPos = tok.range.begin;
      inSettings = false;
      continue;
    }
    if (!seenFirst) {
      seenFirst = true;
      if (tok.kind != TokenKind::Word) return {};
      const auto head = asciiUpper(tok.value);
      if (head != "SELECT" && head != "WITH") return {};
      if (head == "SELECT") seenSelect = true;
      continue;
    }
    if (tok.kind == TokenKind::Word) {
      const auto upper = asciiUpper(tok.value);
      if (!seenSelect && (upper == "INSERT" || upper == "UPDATE" || upper == "DELETE")) return {};
      if (upper == "SELECT") seenSelect = true;
      if (upper == "UNION" || upper == "INTERSECT" || upper == "EXCEPT" || upper == "INTO") return {};
      if (upper == "FOR") {
        const auto nextIdx = nextNonComment(i + 1);
        if (nextIdx < tokens.size() && tokens[nextIdx].kind == TokenKind::Word) {
          const auto nextUpper = asciiUpper(tokens[nextIdx].value);
          if (nextUpper == "UPDATE" || nextUpper == "SHARE") return {};
        }
      }
      if (upper == "LIMIT" && !inSettings && !formatStart) result.limited = true;
      if (upper == "SETTINGS") {
        if (!settingsStart) settingsStart = tok.range.begin;
        inSettings = true;
        result.settingsEnd = tok.range.end;
        continue;
      }
      if (upper == "FORMAT") {
        const auto nextIdx = nextNonComment(i + 1);
        if (nextIdx < tokens.size()) {
          const auto &nextTok = tokens[nextIdx];
          const auto nextUpper = nextTok.kind == TokenKind::Word ? asciiUpper(nextTok.value) : std::string{};
          if ((nextTok.kind == TokenKind::Word || nextTok.kind == TokenKind::Identifier) &&
              nextUpper != "SETTINGS" && nextUpper != "FORMAT") {
            if (!formatStart) formatStart = tok.range.begin;
            inSettings = false;
            continue;
          }
        }
      }
    }
    if (inSettings) {
      result.settingsEnd = tok.range.end;
      if ((tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier) &&
          asciiUpper(tok.value) == "JOIN_USE_NULLS") {
        result.joinUseNulls = true;
      }
    }
  }
  if (parenDepth != 0 || !seenSelect) return {};
  auto boundary = sql.size();
  if (settingsStart && *settingsStart < boundary) boundary = *settingsStart;
  if (formatStart && *formatStart < boundary) boundary = *formatStart;
  if (semiPos && *semiPos < boundary) boundary = *semiPos;

  for (const auto &tok : tokens) {
    if (tok.range.begin >= boundary || tok.kind == TokenKind::End) break;
    if (tok.kind == TokenKind::Comment) continue;
    if (tok.kind == TokenKind::Symbol && tok.value == ";") break;
    result.bodyEnd = tok.range.end;
  }
  if (!result.bodyEnd || result.bodyEnd > boundary || boundary > sql.size()) return {};
  if (result.settingsEnd && (*result.settingsEnd <= result.bodyEnd || *result.settingsEnd > sql.size())) return {};
  return result;
}

void ClickHouseParser::queryTail(SelectStatement &query) {
  pagination(query);
  if (at("SETTINGS")) {
    if (query.clickHouseSettings) fail("duplicate ClickHouse SETTINGS clause");
    query.clickHouseSettings = settingsClause(false);
  } else Parser::lockingRead(query);
}

void ClickHouseParser::queryOutputTail(Statement &query) {
  // FORMAT operates on the final result, never on an embedded SELECT. The
  // outer output settings remain separate from a SELECT's own settings.
  if (query.clickHouseSettings && completionNameAhead()) {
    nameCompletionProbe_->clickHouseSourceSlot = true;
    nameCompletionProbe_->keywords = {"FORMAT"};
  }
  if (!eat("FORMAT")) return;
  auto output = std::make_shared<ClickHouseOutput>();
  output->origin.begin = previous().range.begin;
  if (completionNameAhead()) nameCompletionProbe_->clickHouseFormatName = true;
  if (at("FORMAT") || at("SETTINGS")) fail("expected a ClickHouse output format name");
  const auto format = namePart();
  output->format = context_.ast.identifier(format.identifier);
  output->formatRange = format.range;
  if (completionNameAhead()) {
    nameCompletionProbe_->clickHouseSourceSlot = true;
    nameCompletionProbe_->keywords = {"SETTINGS"};
  }
  if (at("SETTINGS")) output->settings = settingsClause(false);
  output->origin.end = previous().range.end;
  query.clickHouseOutput = std::move(output);
}

std::string ClickHouseParser::settingName(SourceRange &origin) {
  origin.begin = current().range.begin;
  std::string name;
  do {
    syntaxNode();
    const auto part = namePart(true);
    if (!name.empty()) name += '.';
    name += context_.ast.identifier(part.identifier);
    origin.end = part.range.end;
  } while (eat("."));
  return name;
}

NamePart ClickHouseParser::substitutionName() {
  if (completionNameAhead()) nameCompletionProbe_->clickHouseSubstitutionName = true;
  if (current().kind != TokenKind::Word) fail("expected a ClickHouse substitution name");
  const auto name = namePart(true);
  if (nameCompletionProbe_ && name.range.begin < nameCompletionProbe_->offset &&
      nameCompletionProbe_->clickHouseSubstitutions.size() < 256)
    nameCompletionProbe_->clickHouseSubstitutions[context_.ast.identifier(name.identifier)] = name.range;
  return name;
}

ExprId ClickHouseParser::collectionExpression(ExprKind kind) {
  const auto function = take();
  const bool tupleAccess = kind == ExprKind::ClickHouseTupleElement;
  const bool arrayAccess = kind == ExprKind::Subscript || kind == ExprKind::ClickHouseArrayElementOrNull;
  const bool mapProjection = kind == ExprKind::ClickHouseMapProjection;
  const bool fromArrays = kind == ExprKind::ClickHouseMapFromArrays;
  context_.identifierRanges.push_back(function.range);
  expect("(");
  std::vector<ExprId> arguments;
  if (!at(")")) {
    do {
      if (arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("ClickHouse collection argument limit exceeded", DiagnosticCode::ResourceLimit);
      if (mapProjection && !arguments.empty()) fail("mapKeys and mapValues require exactly one map");
      if ((arrayAccess || fromArrays) && arguments.size() == 2)
        fail("expected exactly two arguments for this ClickHouse collection function");
      if (tupleAccess && arguments.size() == 3)
        fail("tupleElement accepts two or three arguments");
      arguments.push_back(expression());
      requireScalar(arguments.back());
    } while (eat(","));
  }
  if (kind == ExprKind::ClickHouseMap && arguments.size() % 2 != 0)
    fail("map requires alternating keys and values");
  if (fromArrays && arguments.size() != 2) fail("mapFromArrays requires keys and values");
  if (mapProjection && arguments.empty()) fail("mapKeys and mapValues require a map");
  if (arrayAccess && arguments.size() < 2) fail("expected a collection and a key or index");
  if (tupleAccess && arguments.size() < 2) fail("tupleElement requires a tuple and an index or field name");
  expect(")");
  // The bracket operator is an alias of arrayElement and uses exactly
  // the same index and map-key rules, including negative indexes.
  const auto spelling = kind == ExprKind::Subscript
      ? std::string(1, static_cast<char>(SubscriptKind::Index)) : function.value;
  return node({kind, {function.range.begin, previous().range.end}, spelling, {}, std::move(arguments)});
}

ExprId ClickHouseParser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (at("[") || at(".")) {
    if (++depth >= context_.options.limits.nesting)
      fail("ClickHouse access path is too deep", DiagnosticCode::ResourceLimit);
    requireScalar(base);
    const auto begin = context_.ast.expression(base).range.begin;
    if (eat("[")) {
      const auto index = expression();
      requireScalar(index);
      expect("]");
      base = node({ExprKind::Subscript, {begin, previous().range.end},
                   std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, index}});
      continue;
    }

    // Unqualified/qualified names still go through normal relation binding.
    // Only an ordinal or a dot on a completed expression reaches this hook.
    expect(".");
    ExprId key = 0;
    const auto keyBegin = current().range.begin;
    const bool negative = eat("-");
    if (current().kind == TokenKind::Number) {
      if (current().value.find_first_not_of("0123456789") != std::string::npos)
        fail("expected an integer tuple position");
      const auto token = take();
      key = node({ExprKind::Number, token.range, token.value, {}, {}});
      if (negative) key = node({ExprKind::Unary, {keyBegin, token.range.end}, "-", {}, {key}});
    } else {
      if (negative || (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier))
        fail("expected a tuple field name or integer position");
      const auto field = namePart(true);
      key = node({ExprKind::String, field.range, context_.ast.identifier(field.identifier), {}, {}});
    }
    base = node({ExprKind::ClickHouseTupleElement, {begin, previous().range.end}, ".", {}, {base, key}});
  }
  return base;
}

ExprId ClickHouseParser::specializedValue() {
  if (current().kind == TokenKind::Word && at("(", 1)) {
    if (current().value == "map") return collectionExpression(ExprKind::ClickHouseMap);
    if (current().value == "tuple") return collectionExpression(ExprKind::Row);
    if (current().value == "tupleElement") return collectionExpression(ExprKind::ClickHouseTupleElement);
    if (current().value == "array") return collectionExpression(ExprKind::ArrayConstructor);
    if (current().value == "mapFromArrays" || current().value == "MAP_FROM_ARRAYS")
      return collectionExpression(ExprKind::ClickHouseMapFromArrays);
    if (current().value == "mapKeys" || current().value == "mapValues")
      return collectionExpression(ExprKind::ClickHouseMapProjection);
    if (current().value == "arrayElementOrNull") return collectionExpression(ExprKind::ClickHouseArrayElementOrNull);
    if (current().value == "arrayElement") return collectionExpression(ExprKind::Subscript);
  }
  return at("{") ? substitutionExpression(ClickHouseTypeSlot::Regular) : 0;
}

ExprId ClickHouseParser::substitutionExpression(ClickHouseTypeSlot slot) {
  const auto begin = current().range.begin;
  expect("{");
  const auto name = substitutionName();
  expect(":");
  const auto first = cursor_;
  auto type = settingParameterType(0, slot);
  if (type.text == "Identifier")
    fail("a ClickHouse Identifier parameter needs dynamic name resolution", DiagnosticCode::UnsupportedSyntax);
  // A ClickHouse substitution is a server-side value, not a positional '?'
  // bind. Preserve its case and type without retaining interleaved comments.
  auto substitution = std::make_shared<ClickHouseSubstitution>();
  substitution->name = context_.ast.identifier(name.identifier);
  substitution->nameRange = name.range;
  substitution->type = std::move(type);
  std::string spelling = "{" + substitution->name + ":";
  for (auto i = first; i < cursor_; ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    // Whitespace and comments can separate a named Tuple field from its
    // type. Removing the separator would turn "key String" into "keyString".
    if (i > first && tokens_[i].kind == TokenKind::Word &&
        (tokens_[i - 1].kind == TokenKind::Word || tokens_[i - 1].kind == TokenKind::Identifier))
      spelling += ' ';
    spelling += context_.source.slice(tokens_[i].range);
  }
  expect("}");
  spelling += '}';
  Expr parameter{ExprKind::Parameter, {begin, previous().range.end}, std::move(spelling), {}, {}};
  parameter.clickHouseSubstitution = std::move(substitution);
  return node(std::move(parameter));
}

ExprId ClickHouseParser::limitValue() {
  return at("{") ? substitutionExpression(ClickHouseTypeSlot::RowLimit) : Parser::defaultLimitValue();
}

ClickHouseSettings::Value ClickHouseParser::settingParameterType(std::size_t depth, ClickHouseTypeSlot slot) {
  using Kind = ClickHouseSettings::Kind;
  if (depth_ + depth >= context_.options.limits.nesting || depth >= 64 || detail::lowCompilerStack())
    fail("ClickHouse substitution type is too deeply nested", DiagnosticCode::ResourceLimit);
  syntaxNode();
  if (completionNameAhead()) nameCompletionProbe_->clickHouseSettingType = slot;
  if (current().kind != TokenKind::Word || !unreservedNameAhead(0)) fail("expected ClickHouse substitution type");
  ClickHouseSettings::Value type;
  type.kind = Kind::ParameterType;
  const auto part = namePart(true);
  type.text = context_.ast.identifier(part.identifier);
  type.origin = part.range;
  // Keep the case of native types for the formatter. Never parse type arguments
  // as SQL expressions (notably column names or functions from the query).
  const auto &name = type.text;
  const auto number = [&](std::uint64_t minimum, std::uint64_t maximum) {
    syntaxNode();
    if (current().kind != TokenKind::Number ||
        current().value.find_first_not_of("0123456789") != std::string::npos)
      fail("expected non-negative integer in ClickHouse substitution type");
    auto token = take();
    std::uint64_t result = 0;
    const auto converted = std::from_chars(token.value.data(), token.value.data() + token.value.size(), result);
    if (converted.ec != std::errc{} || result < minimum || result > maximum) {
      if (analysisDiagnostics_.empty() || analysisDiagnostics_.size() < context_.options.limits.diagnostics)
        analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, token.range,
                                         "ClickHouse type argument is outside its supported range"});
      result = maximum;
    }
    type.children.push_back({Kind::Number, std::move(token.value), token.range, {}});
    return result;
  };
  const auto zone = [&] {
    syntaxNode();
    if (current().kind != TokenKind::String) fail("expected quoted time zone");
    auto token = take();
    type.children.push_back({Kind::String, std::move(token.value), token.range, {}});
  };
  if (name == "Tuple") {
    expect("(");
    std::unordered_set<std::string> fields;
    if (!at(")")) do {
      if (type.children.size() >= context_.options.limits.columnsPerQuery)
        fail("ClickHouse tuple type limit exceeded", DiagnosticCode::ResourceLimit);
      const bool named = current().kind == TokenKind::Identifier ||
          (current().kind == TokenKind::Word && cursor_ + 1 < tokens_.size() &&
           tokens_[cursor_ + 1].kind == TokenKind::Word);
      if (!type.children.empty() && named != !fields.empty())
        fail("a ClickHouse Tuple type cannot mix named and anonymous fields");
      std::optional<NamePart> label;
      if (named) {
        label = namePart(true);
        if (!fields.insert(context_.ast.identifier(label->identifier)).second)
          fail("duplicate ClickHouse tuple field");
      }
      auto field = settingParameterType(depth + 1);
      if (label) {
        field.fieldName = context_.ast.identifier(label->identifier);
        field.fieldRange = label->range;
      }
      type.children.push_back(std::move(field));
    } while (eat(","));
    expect(")");
  } else if (name == "Nullable" || name == "Array" || name == "LowCardinality" || name == "Map") {
    expect("(");
    auto inner = ClickHouseTypeSlot::Regular;
    if (name == "Map") inner = ClickHouseTypeSlot::MapKey;
    else if (name == "Nullable") inner = ClickHouseTypeSlot::NullableArgument;
    else if (name == "LowCardinality")
      inner = slot == ClickHouseTypeSlot::MapKey ? ClickHouseTypeSlot::DictionaryKey
                                                : ClickHouseTypeSlot::DictionaryValue;
    type.children.push_back(settingParameterType(depth + 1, inner));
    if (name == "Map") {
      const auto &key = type.children.front();
      const bool nullable = key.text == "Nullable" ||
          (key.text == "LowCardinality" && key.children.size() == 1 && key.children.front().text == "Nullable");
      if (nullable && (analysisDiagnostics_.empty() || analysisDiagnostics_.size() < context_.options.limits.diagnostics))
        analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, key.origin,
                                        "ClickHouse Map key types cannot be nullable"});
      expect(",");
      type.children.push_back(settingParameterType(depth + 1));
    }
    expect(")");
  } else if (name == "Decimal" && eat("(")) {
    const auto precision = number(1, clickHouseDecimalPrecision("Decimal512"));
    if (eat(",")) number(0, precision);
    expect(")");
  } else if (const auto precision = clickHouseDecimalPrecision(name)) {
    expect("(");
    number(0, precision);
    expect(")");
  } else if (name == "FixedString") {
    expect("(");
    number(1, UINT64_MAX);
    expect(")");
  } else if (name == "DateTime64" && eat("(")) {
    number(0, 9);
    if (eat(",")) zone();
    expect(")");
  } else if (name == "DateTime" && eat("(")) {
    zone();
    expect(")");
  }
  type.origin.end = previous().range.end;
  return type;
}

ClickHouseSettings::Value ClickHouseParser::settingValue(bool parameter, std::size_t depth) {
  using Kind = ClickHouseSettings::Kind;
  if (depth_ + depth >= context_.options.limits.nesting || depth >= 64 || detail::lowCompilerStack())
    fail("ClickHouse setting is too deeply nested", DiagnosticCode::ResourceLimit);
  syntaxNode();
  ClickHouseSettings::Value value;
  value.origin.begin = current().range.begin;
  const bool mapCall = !parameter && current().kind == TokenKind::Word &&
                       current().value == "map" && at("(", 1);
  if (current().kind == TokenKind::String) {
    value.text = take().value;
  } else if (at("TRUE") || at("FALSE")) {
    value.kind = Kind::Boolean;
    value.text = take().value;
  } else if (at("NULL")) {
    value.kind = Kind::Null;
    value.text = take().value;
  } else if (at("DEFAULT") && !parameter) {
    value.kind = Kind::Default;
    value.text = take().value;
  } else if (at("+") || at("-") || current().kind == TokenKind::Number) {
    value.kind = Kind::Number;
    if (at("+") || at("-")) value.text = take().value;
    if (current().kind != TokenKind::Number) fail("expected number after sign in ClickHouse setting");
    value.text += take().value;
  } else if (!parameter && at("{") && cursor_ + 1 < tokens_.size() &&
             tokens_[cursor_ + 1].kind == TokenKind::Word) {
    take();
    value.kind = Kind::Substitution;
    value.text = context_.ast.identifier(substitutionName().identifier);
    expect(":");
    value.children.push_back(settingParameterType(depth + 1));
    expect("}");
  } else if (at("{") || mapCall || (parameter && (at("[") || at("(")))) {
    const bool braces = at("{"), array = at("[");
    const char *close = braces ? "}" : array ? "]" : ")";
    value.kind = braces ? Kind::Map : array ? Kind::Array : mapCall ? Kind::MapConstructor : Kind::Tuple;
    if (mapCall) namePart(true);
    take();
    const auto element = [&] {
      if (parameter) {
        value.children.push_back(settingValue(true, depth + 1));
      } else {
        // Settings maps, unlike param_ collections, require string pairs.
        syntaxNode();
        if (current().kind != TokenKind::String) fail("expected quoted string in ClickHouse settings map");
        auto token = take();
        value.children.push_back({Kind::String, std::move(token.value), token.range, {}});
      }
    };
    if (!eat(close)) {
      std::size_t count = 0;
      do {
        if (++count > context_.options.limits.columnsPerQuery)
          fail("ClickHouse setting collection limit exceeded", DiagnosticCode::ResourceLimit);
        element();
        if (braces || mapCall) {
          expect(braces ? ":" : ",");
          element();
        }
      } while (eat(","));
      expect(close);
    }
  } else if (parameter && !depth && (current().kind == TokenKind::Identifier || current().kind == TokenKind::Word)) {
    value.kind = Kind::Identifier;
    value.text = settingName(value.origin);
  } else {
    fail("expected a ClickHouse setting literal, DEFAULT, map or typed parameter");
  }
  value.origin.end = previous().range.end;
  return value;
}

std::shared_ptr<const ClickHouseSettings> ClickHouseParser::settingsClause(bool standalone) {
  auto settings = std::make_shared<ClickHouseSettings>();
  settings->standalone = standalone;
  settings->origin.begin = take().range.begin;
  const bool timeZone = standalone && at("TIME") && at("ZONE", 1);
  do {
    checkStop(context_);
    if (settings->entries.size() >= context_.options.limits.columnsPerQuery)
      fail("ClickHouse SETTINGS entry limit exceeded", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) {
      auto &keys = nameCompletionProbe_->clickHouseSettingKeys.emplace();
      for (const auto &entry : settings->entries) {
        if ((keys.size() & 255u) == 0) checkStop(context_);
        keys.insert(entry.name);
      }
    }
    auto &entry = settings->entries.emplace_back();
    if (timeZone) {
      entry.name = "session_timezone";
      entry.nameRange.begin = take().range.begin;
      entry.nameRange.end = take().range.end;
      eat("=");
    } else {
      entry.name = settingName(entry.nameRange);
      entry.queryParameter = entry.name.compare(0, 6, "param_") == 0;
      if (entry.name == "param_") fail("missing ClickHouse query parameter name after param_");
      expect("=");
    }
    if (completionNameAhead()) {
      if (timeZone) nameCompletionProbe_->clickHouseSourceSlot = true;
      else nameCompletionProbe_->clickHouseSettingValue = entry.name;
    }
    if (timeZone && current().kind != TokenKind::String) fail("expected a quoted ClickHouse time zone");
    auto value = settingValue(entry.queryParameter, 0);
    entry.kind = value.kind;
    entry.value = std::move(value.text);
    entry.valueRange = value.origin;
    entry.children = std::move(value.children);
  } while (!timeZone && eat(","));
  settings->origin.end = previous().range.end;
  return settings;
}

bool ClickHouseParser::customAliasBoundary() const {
  // Preserve an implicit alias in "SELECT x format FROM t".
  return at("SETTINGS") || (at("FORMAT") && unreservedNameAhead(1)) || modifiedJoinAhead();
}

bool ClickHouseParser::modifiedJoinAhead() const {
  // GLOBAL is also a legal alias. Reserve it only before a join operator.
  const auto offset = at("GLOBAL") ? 1u : 0u;
  if (at("ANY", offset) || at("ALL", offset)) {
    const auto next = offset + 1;
    return at("JOIN", next) || at("INNER", next) || at("LEFT", next) ||
           at("RIGHT", next) || at("FULL", next) || at("CROSS", next);
  }
  return offset && (at("JOIN", offset) || at("INNER", offset) || at("LEFT", offset) ||
                    at("RIGHT", offset) || at("FULL", offset) || at("CROSS", offset));
}

std::optional<JoinKind> ClickHouseParser::dialectJoinOperator(Relation &relation) {
  using Strictness = ClickHouseJoinModifiers::Strictness;
  if (!modifiedJoinAhead() && !at("LEFT") && !at("RIGHT") && !at("FULL") &&
      !at("INNER") && !at("CROSS")) return std::nullopt;
  auto &modifiers = relation.clickHouseJoin.emplace();
  modifiers.origin.begin = current().range.begin;
  modifiers.global = eat("GLOBAL");
  const auto strictness = [&] {
    if (eat("ANY")) return Strictness::Any;
    if (eat("ALL")) return Strictness::All;
    return Strictness::Default;
  };
  modifiers.strictness = strictness();
  auto kind = JoinKind::Inner;
  if (eat("LEFT")) kind = JoinKind::Left;
  else if (eat("RIGHT")) kind = JoinKind::Right;
  else if (eat("FULL")) kind = JoinKind::Full;
  else if (eat("CROSS")) kind = JoinKind::Cross;
  else eat("INNER");
  if (kind == JoinKind::Left || kind == JoinKind::Right || kind == JoinKind::Full)
    eat("OUTER");
  if (modifiers.strictness == Strictness::Default) modifiers.strictness = strictness();
  if (kind == JoinKind::Full && modifiers.strictness == Strictness::Any)
    fail("ClickHouse FULL JOIN does not support ANY");
  if (kind == JoinKind::Cross && modifiers.strictness != Strictness::Default)
    fail("ClickHouse CROSS JOIN does not take a strictness modifier");
  expect("JOIN");
  modifiers.origin.end = previous().range.end;
  if (!modifiers.global && modifiers.strictness == Strictness::Default && kind != JoinKind::Full)
    relation.clickHouseJoin.reset();
  return kind;
}

bool ClickHouseParser::dialectJoinCondition(Relation &relation) {
  if (relation.join == JoinKind::Cross) {
    if (at("ON") || at("USING")) fail("ClickHouse CROSS JOIN does not take ON or USING");
    return true;
  }
  if (at("ON")) return false; // Let the shared parser bind the predicate.
  if (!at("USING")) {
    if (relation.clickHouseJoin) fail("expected ON or USING for ClickHouse join");
    return false;
  }
  if (at("(", 1)) return false;
  take();
  do {
    if (relation.usingColumns.size() >= context_.options.limits.columnsPerQuery)
      fail("ClickHouse join key limit exceeded", DiagnosticCode::ResourceLimit);
    relation.usingColumns.push_back(namePart());
  } while (eat(","));
  return true;
}

bool ClickHouseParser::dialectRowSourceAhead() const {
  return at("MERGE") && at("(", 1);
}

TableSource ClickHouseParser::dialectRowSource() {
  TableSource source;
  source.name.push_back(namePart(true));
  const auto begin = source.name.front().range.begin;
  expect("(");
  const auto text = [&]() {
    if (current().kind != TokenKind::String)
      fail("merge expects a quoted table pattern, optionally preceded by a quoted database name");
    auto token = take();
    return node({ExprKind::String, token.range, std::move(token.value), {}, {}});
  };
  ClickHouseMergeSource merge;
  merge.tablePattern = text();
  if (eat(",")) {
    merge.database = merge.tablePattern;
    merge.tablePattern = text();
  }
  expect(")");
  merge.origin = {begin, previous().range.end};
  source.clickHouseMerge = merge;
  source.alias = alias(true);
  source.range = {begin, previous().range.end};
  return source;
}
} // namespace quesail::sql::compiler
