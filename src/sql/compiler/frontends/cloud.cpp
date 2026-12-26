#include "frontends.hpp"
#include "../dialect_ast_parser.hpp"
#include "quesail/sql/compiler/literal_facts.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <unordered_set>

namespace quesail::sql::compiler {

namespace {
constexpr std::array redshiftSuperOptions{
    std::pair{"ENABLE_CASE_SENSITIVE_SUPER_ATTRIBUTE", RedshiftSuperOption::CaseSensitiveAttributes},
    std::pair{"ENABLE_CASE_SENSITIVE_IDENTIFIER", RedshiftSuperOption::CaseSensitiveIdentifiers},
    std::pair{"NAVIGATE_SUPER_NULL_ON_ERROR", RedshiftSuperOption::NullOnNavigationError},
    std::pair{"CAST_SUPER_NULL_ON_ERROR", RedshiftSuperOption::NullOnCastError},
    std::pair{"PARSE_SUPER_NULL_ON_ERROR", RedshiftSuperOption::NullOnParseError}};
}

bool &RedshiftSuperSettings::value(RedshiftSuperOption option) {
  switch (option) {
  case RedshiftSuperOption::CaseSensitiveAttributes: return caseSensitiveAttributes;
  case RedshiftSuperOption::CaseSensitiveIdentifiers: return caseSensitiveIdentifiers;
  case RedshiftSuperOption::NullOnNavigationError: return nullOnNavigationError;
  case RedshiftSuperOption::NullOnCastError: return nullOnCastError;
  case RedshiftSuperOption::NullOnParseError: return nullOnParseError;
  }
  throw std::logic_error("unknown Redshift SUPER option");
}

bool RedshiftParser::sessionStatementAhead() const {
  if (!at("SET") && !at("RESET") && !at("SHOW")) return false;
  if (at("RESET") && at("ALL", 1)) return true;
  const auto offset = at("SET") && (at("SESSION", 1) || at("LOCAL", 1)) ? 2u : 1u;
  if (nameCompletionProbe_ && cursor_ + offset < tokens_.size() &&
      tokens_[cursor_ + offset].range.begin == nameCompletionProbe_->offset) return true;
  return std::any_of(redshiftSuperOptions.begin(), redshiftSuperOptions.end(), [&](const auto &entry) {
    return at(entry.first, offset);
  });
}

Statement RedshiftParser::sessionStatement() {
  const bool set = at("SET");
  const auto offset = set && (at("SESSION", 1) || at("LOCAL", 1)) ? 2u : 1u;
  if (nameCompletionProbe_ && cursor_ + offset < tokens_.size()) {
    const auto &parameter = tokens_[cursor_ + offset];
    if (parameter.range.begin == nameCompletionProbe_->offset)
      for (const auto &entry : redshiftSuperOptions) nameCompletionProbe_->keywords.emplace_back(entry.first);
  }
  auto result = PostgreSQLParser::sessionStatement();
  const auto &original = result.postgresRuntimeSetting;
  if (!original || original->parameter.size() != 1 || original->action == PgSettingAction::Show) return result;
  const auto name = asciiUpper(original->parameter.front());
  const auto option = std::find_if(redshiftSuperOptions.begin(), redshiftSuperOptions.end(),
                                  [&](const auto &entry) { return entry.first == name; });
  if (option == redshiftSuperOptions.end()) return result;
  std::optional<bool> value;
  bool valid = original->action == PgSettingAction::Reset;
  if (original->values.size() == 1) {
    const auto &written = original->values.front();
    const auto word = asciiUpper(written.value);
    if (written.kind == PgSettingValueKind::Default) valid = true;
    else if (written.kind == PgSettingValueKind::Text || written.kind == PgSettingValueKind::Number) {
      if (word == "TRUE" || word == "ON" || word == "YES" || word == "1") value = true;
      else if (word == "FALSE" || word == "OFF" || word == "NO" || word == "0") value = false;
      valid = value.has_value();
    }
  }
  if (!valid) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, original->parameterOrigin,
                                       "Redshift SUPER configuration expects a Boolean or DEFAULT"});
    return result;
  }
  auto setting = std::make_shared<PgRuntimeSetting>(*original);
  setting->redshiftAssignment = PgRuntimeSetting::RedshiftAssignment{option->second, value};
  result.postgresRuntimeSetting = std::move(setting);
  return result;
}

Parser::DmlGrammar RedshiftParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  grammar.conflict = false;
  grammar.returning = false;
  return grammar;
}

ExprId RedshiftParser::specializedValue() {
  if (at("APPROXIMATE") && cursor_ + 2 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Word && at("(", 2)) {
    take();
    return expression(100);
  }
  return PostgreSQLParser::specializedValue();
}

ExprId RedshiftParser::postfix(ExprId base) {
  for (;;) {
    const auto begin = astExpr(base).origin.begin;
    if (eat("::")) {
      base = castType(base, begin);
    } else if (eat("[")) {
      const auto index = expression();
      requireScalar(index);
      expect("]");
      base = node(ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {base, index});
    } else if (eat(".")) {
      auto field = namePart(true);
      const auto name = field.text;
      const auto key = node(ExprKind::String, field.range, name, {field}, {});
      base = node(ExprKind::Subscript, {begin, field.range.end}, ".", {}, {base, key});
    } else {
      return base;
    }
  }
}

void validateRedshiftSuperCall(Compilation &c, const ModelStatement &query, const ModelExpression &call,
                               std::string_view function, const std::vector<SqlType> &types) {
  if (call.distinct)
    c.report(DiagnosticCode::InvalidQueryShape, call.origin,
             std::string(function) + " does not accept DISTINCT");
  for (std::size_t i = 0; i < types.size(); ++i) {
    checkStop(c);
    const auto &argument = query.expressions.at(call.operands.at(i));
    const auto &type = types[i];
    const auto family = type.family;
    if (argument.kind == ExprKind::Star) {
      c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
               std::string(function) + " does not accept a wildcard");
      continue;
    }
    if (family == TypeFamily::Unknown || family == TypeFamily::Null) continue;
    if (function == "ARRAY") {
      if (family == TypeFamily::Date || family == TypeFamily::Time || family == TypeFamily::Timestamp)
        c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                 "Redshift ARRAY elements cannot have date or time types");
    } else if (function == "JSON_PARSE" || function == "CAN_JSON_PARSE") {
      const bool text = family == TypeFamily::String || family == TypeFamily::Character ||
                        family == TypeFamily::VarCharacter;
      const bool binary = family == TypeFamily::Bytes || family == TypeFamily::Binary ||
                          family == TypeFamily::VarBinary;
      if (type.arrayDimensions || (!text && !binary))
        c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                 std::string(function) + " expects VARCHAR or VARBYTE input");
    }
  }
}

bool RedshiftParser::dialectRowSourceAhead() const {
  if ((at("UNNEST") && at("(", 1)) || at("UNPIVOT")) return true;
  const auto first = at("(") ? 1u : 0u;
  auto last = first;
  while (last - first < 6 && at(".", last + 1)) last += 2;
  return (at("[", last + 1) && (last > first || !first)) || (last > first && first && at(")", last + 1));
}

void RedshiftParser::superSourceAlias(ModelTable &table, BasicRedshiftSuperSource<NamePart> &source, bool requiresAs) {
  if (requiresAs) expect("AS");
  else eat("AS");
  source.valueName = namePart(); setTableAlias(table, context_.dialect, *source.valueName);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"AT"};
  if (eat("AT")) source.keyName = namePart();
}

ModelTable RedshiftParser::dialectRowSource() {
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::RedshiftSuperSourceClause, current().range.begin);
  ModelTable table;
  auto row = std::make_shared<ModelRedshiftSuperSource>();
  auto &source = row->syntax;
  table.sourceRange.begin = source.origin.begin = current().range.begin;
  if (eat("UNNEST")) {
    expect("("); if (at("*")) fail("Redshift UNNEST requires a SUPER expression, not a wildcard");
    source.input = expression(); requireScalar(source.input); expect(")");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH OFFSET", "AS"};
    if (eat("WITH")) { expect("OFFSET"); source.withOffset = true; }
    eat("AS"); setTableAlias(table, context_.dialect, namePart()); expect("(");
    { const auto v = namePart(); source.valueName = canonicalIdentifier(context_.dialect, v.text, v.quoted); }
    if (eat(",")) {
      if (!source.withOffset) fail("Redshift UNNEST needs WITH OFFSET to name its position column");
      const auto k = namePart(); source.keyName = canonicalIdentifier(context_.dialect, k.text, k.quoted);
    }
    expect(")");
  } else {
    const bool unpivot = eat("UNPIVOT"); BasicRedshiftSuperSource<NamePart> raw;
    raw.kind = unpivot ? RedshiftSuperSourceKind::ObjectUnpivot : RedshiftSuperSourceKind::ArrayPath;
    raw.input = expression(); requireScalar(raw.input); superSourceAlias(table, raw, unpivot);
    source.kind = raw.kind; source.input = raw.input;
    if (raw.valueName) source.valueName = canonicalIdentifier(context_.dialect, raw.valueName->text, raw.valueName->quoted);
    if (raw.keyName) source.keyName = canonicalIdentifier(context_.dialect, raw.keyName->text, raw.keyName->quoted);
  }
  table.sourceRange.end = source.origin.end = previous().range.end;
  table.redshiftSuperSource = std::move(row);
  return table;
}

void RedshiftParser::implicitRowSource(ModelTable &table, const std::unordered_set<std::string> &aliases) {
  if (table.redshiftSuperSource || table.name.size() < 2 || table.alias.empty() ||
      !aliases.count(asciiUpper(table.name.front()))) return;
  auto source = std::make_shared<ModelRedshiftSuperSource>();
  source->syntax.kind = RedshiftSuperSourceKind::ArrayPath;
  source->syntax.valueName = table.alias;
  QualifiedName path; path.reserve(table.name.size());
  for (std::size_t i = 0; i < table.name.size(); ++i) path.push_back({table.name[i], i == 0 && table.nameFrontQuoted, table.sourceNameOrigin});
  source->syntax.input = node(ExprKind::Name, table.sourceNameOrigin, {}, std::move(path), {});
  table.name.clear();
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"AT"};
  if (eat("AT")) { const auto k = namePart(); source->syntax.keyName = canonicalIdentifier(context_.dialect, k.text, k.quoted); }
  table.sourceRange.end = previous().range.end;
  source->syntax.origin = table.sourceRange;
  table.redshiftSuperSource = std::move(source);
}

void RedshiftParser::selectBeforeQuantifier(SelectStatement &query) {
  if (!eat("TOP")) return;
  CstSpanGuard limGuard(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
  if (current().kind != TokenKind::Number || current().value.find_first_not_of('0') == std::string::npos)
    fail("Redshift TOP requires a positive integer");
  query.limit.count = Parser::limitValue();
  query.limit.syntax = LimitSyntax::Top;
}

void RedshiftParser::queryTail(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && at("LIMIT"))
    fail("Redshift TOP cannot share a SELECT with LIMIT", DiagnosticCode::InvalidQueryShape);
  if (at("LIMIT")) limitOffset(query, false, true);
  else if (at("FETCH")) offsetFetch(query, false);
  else if (eat("OFFSET")) {
    query.limit.offset = Parser::limitValue();
    if (query.limit.syntax == LimitSyntax::None) query.limit.syntax = LimitSyntax::LimitOffset;
  }
}

bool RedshiftParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("DISTSTYLE") || at("DISTKEY") || at("SORTKEY") || at("COMPOUND") ||
        at("INTERLEAVED") || at("BACKUP") || at("ENCODE"))) return false;
  const auto begin = current().range.begin;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, begin);
  // Options are parsed once and the resulting syntax payload is immutable.
  auto layout = ddl.redshiftLayout ? std::make_shared<BasicRedshiftLayout<std::string>>(*ddl.redshiftLayout)
                                  : std::make_shared<BasicRedshiftLayout<std::string>>();
  if (!ddl.redshiftLayout) layout->origin.begin = begin;
  if (eat("DISTSTYLE")) {
    if (layout->distribution) fail("duplicate Redshift DISTSTYLE clause");
    if (eat("AUTO")) layout->distribution = RedshiftDistribution::Auto;
    else if (eat("EVEN")) layout->distribution = RedshiftDistribution::Even;
    else if (eat("KEY")) layout->distribution = RedshiftDistribution::Key;
    else {
      expect("ALL");
      layout->distribution = RedshiftDistribution::All;
    }
  } else if (eat("DISTKEY")) {
    if (layout->distributionKey) fail("duplicate Redshift DISTKEY clause");
    expect("(");
    layout->distributionKey = canon(namePart());
    expect(")");
  } else if (eat("BACKUP")) {
    if (layout->backup) fail("duplicate Redshift BACKUP clause");
    layout->backup = eat("YES");
    if (!*layout->backup) expect("NO");
  } else if (eat("ENCODE")) {
    if (layout->automaticEncoding) fail("duplicate Redshift ENCODE AUTO clause");
    expect("AUTO");
    layout->automaticEncoding = true;
  } else {
    if (layout->sortStyle) fail("duplicate Redshift SORTKEY clause");
    const bool compound = eat("COMPOUND");
    const bool interleaved = !compound && eat("INTERLEAVED");
    expect("SORTKEY");
    if (!compound && !interleaved && eat("AUTO")) layout->sortStyle = RedshiftSortStyle::Auto;
    else {
      layout->sortStyle = interleaved ? RedshiftSortStyle::Interleaved : RedshiftSortStyle::Compound;
      std::vector<NamePart> sortKeys;
      columnList(sortKeys);
      layout->sortKeys = canon(sortKeys);
    }
  }
  layout->origin.end = previous().range.end;
  ddl.redshiftLayout = std::move(layout);
  return true;
}

void RedshiftParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl) return;
  if (statement.ddl->unlogged)
    fail("Redshift does not support UNLOGGED tables", DiagnosticCode::UnsupportedSyntax);
}

std::optional<Statement> RedshiftParser::dialectStatement() {
  if (!nameCompletionProbe_ && (at("SELECT") || at("WITH"))) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("(", i) && at("+", i + 1) && cursor_ + i + 2 < tokens_.size() && at(")", i + 2)) ||
          (at("EXCLUDE", i) && at("(", i + 1)) ||
          (at(")", i) && at("AT", i + 1) && cursor_ + i + 2 < tokens_.size() &&
           !at("TIME", i + 2) &&
           (tokens_[cursor_ + i + 2].kind == TokenKind::Word ||
            tokens_[cursor_ + i + 2].kind == TokenKind::Identifier)))
        return DialectAstParser::parseSession(*this);
    }
  }
  if (at("SHOW") && !sessionStatementAhead())
    return DialectAstParser::parseSession(*this);
  if (at("SET") && !sessionStatementAhead())
    return DialectAstParser::parseSession(*this);
  if (at("USE"))
    return DialectAstParser::parseSession(*this);
  if (at("GRANT") || at("REVOKE"))
    return DialectAstParser::parseGrantRevoke(*this);
  if (at("UNLOAD"))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("COPY")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("IAM_ROLE", i) || at("CREDENTIALS", i) || at("MANIFEST", i) ||
          at("FORMAT", i) || at("GZIP", i) || at("PARQUET", i) || at("CSV", i) ||
          at("JSON", i) || at("DELIMITER", i) || at("REGION", i))
        return DialectAstParser::parseDataTransfer(*this);
    }
  }
  if (at("VACUUM") || at("ANALYZE") || at("ANALYSE") ||
      (at("REFRESH") && at("MATERIALIZED", 1) && at("VIEW", 2)))
    return DialectAstParser::parseMaintenance(*this);
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (create || alter || drop) {
    std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("EXTERNAL", off) && (at("SCHEMA", off + 1) || at("TABLE", off + 1))) ||
        at("DATASHARE", off) || at("LIBRARY", off) || at("MODEL", off) ||
        at("GROUP", off) || at("USER", off) || at("ROLE", off) ||
        at("PROCEDURE", off) || at("FUNCTION", off))
      return DialectAstParser::parseAdminDdl(*this);
    if (create && at("VIEW", off)) {
      for (std::size_t i = off + 1; cursor_ + i + 3 < tokens_.size() && !at(";", i); ++i) {
        if (at("WITH", i) && at("NO", i + 1) && at("SCHEMA", i + 2) && at("BINDING", i + 3))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (create && at("MATERIALIZED", off) && at("VIEW", off + 1)) {
      for (std::size_t i = off + 2; cursor_ + i + 1 < tokens_.size() && !at(";", i) && !at("AS", i); ++i) {
        if (at("AUTO", i) && at("REFRESH", i + 1))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (create) {
      std::size_t tOff = off;
      while (at("LOCAL", tOff) || at("TEMP", tOff) || at("TEMPORARY", tOff)) ++tOff;
      if (at("TABLE", tOff)) {
        for (std::size_t i = tOff + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
          if ((at("(", i) || at(",", i)) && at("LIKE", i + 1))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
    if (alter && at("TABLE", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if ((at("ALTER", i) && (at("DISTKEY", i + 1) || at("DISTSTYLE", i + 1) || at("SORTKEY", i + 1) ||
                                (at("COMPOUND", i + 1) && at("SORTKEY", i + 2)))) ||
            (at("SET", i) && ((at("FILE", i + 1) && at("FORMAT", i + 2)) || at("LOCATION", i + 1) || (at("TABLE", i + 1) && at("PROPERTIES", i + 2)))) ||
            (at("APPEND", i) && at("FROM", i + 1)) ||
            at("ENCODE", i))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (create && at("TABLE", off)) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if ((at("ENCODE", i) && !at("AUTO", i + 1)) ||
            (at("IDENTITY", i) && at("(", i + 1)) ||
            (at("DISTSTYLE", i) && at("AUTO", i + 1)) ||
            (at("DISTKEY", i) && at("(", i + 1) && cursor_ + i + 2 < tokens_.size() && tokens_[cursor_ + i + 2].kind == TokenKind::Number) ||
            (at("GENERATED", i) && at("BY", i + 1) && at("DEFAULT", i + 2)))
          return DialectAstParser::parseAdminDdl(*this);
    }
  }
  return PostgreSQLParser::dialectStatement();
}

std::optional<Statement> GoogleSqlParser::dialectStatement() {
  if (context_.options.extension != SqlExtension::BigQuery) return {};
  if (at("BEGIN") && at("TRANSACTION", 1) && cursor_ + 2 < tokens_.size() && !at(";", 2))
    return DialectAstParser::parseSession(*this);
  if (at("BEGIN") && !at("TRANSACTION", 1) && !at("WORK", 1))
    return DialectAstParser::parseRoutineBlock(*this, false);
  if (at("DECLARE") || at("SET") || at("ASSERT") || at("CALL") || at("RAISE") || at("SHOW"))
    return DialectAstParser::parseSession(*this);
  if (at("EXECUTE") && at("IMMEDIATE", 1))
    return DialectAstParser::parseDynamicExec(*this);
  if (at("TRUNCATE")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("WHERE", i)) return DialectAstParser::parseMaintenance(*this);
  }
  if ((at("EXPORT") || at("LOAD")) && at("DATA", 1))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("GRANT") || at("REVOKE"))
    return DialectAstParser::parseGrantRevoke(*this);
  if (at("INSERT") && !at("INTO", 1))
    return DialectAstParser::parseExtendedInsert(*this);
  if (at("INSERT") && at("INTO", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i) && at("SELECT", i + 1)) return DialectAstParser::parseExtendedInsert(*this);
      if (at("VALUES", i) || at("SELECT", i)) break;
    }
  }
  if (at("MERGE")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
      if (at("INSERT", i) && at("ROW", i + 1)) return DialectAstParser::parseExtendedInsert(*this);
  }
  if (at("WITH") || at("SELECT")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("|", i) && at(">", i + 1)) ||
          (at("(", i) && at("FROM", i + 1) && !(i > 0 && (at("TRIM", i - 1) || at("EXTRACT", i - 1)))))
        return DialectAstParser::parseSession(*this);
    }
  }
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (!create && !alter && !drop) return {};
  std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
  while (create && (at("TEMP", off) || at("TEMPORARY", off))) ++off;
  if (create && at("PROCEDURE", off)) {
    for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("BEGIN", i)) return DialectAstParser::parseRoutineBlock(*this, false);
    return DialectAstParser::parseAdminDdl(*this);
  }
  if (create && (at("TABLE", off) || (at("TEMP", off) && at("TABLE", off + 1)) || (at("TEMPORARY", off) && at("TABLE", off + 1)))) {
    for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if ((at("OPTIONS", i) && at("(", i + 1)) || (at("NOT", i) && at("ENFORCED", i + 1)) ||
          (at("PARTITION", i) && at("BY", i + 1)) || (at("CLUSTER", i) && at("BY", i + 1)) ||
          (at("DEFAULT", i) && at("COLLATE", i + 1)) ||
          (at("LIKE", i) && (i == 0 || !at("(", i - 1))) ||
          (at(",", i) && at(")", i + 1)) ||
          at("CLONE", i) || at("COPY", i))
        return DialectAstParser::parseAdminDdl(*this);
  }
  if (create && at("VIEW", off)) {
    for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
      if (at("OPTIONS", i) && at("(", i + 1))
        return DialectAstParser::parseAdminDdl(*this);
  }
  if (alter && at("TABLE", off)) {
    for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if ((at("SET", i) && (at("OPTIONS", i + 1) || (at("DEFAULT", i + 1) && at("COLLATE", i + 2)))) ||
          (at("OPTIONS", i) && at("(", i + 1)) ||
          (at("IF", i) && (at("EXISTS", i + 1) || (at("NOT", i + 1) && at("EXISTS", i + 2)))) ||
          (at("NOT", i) && at("ENFORCED", i + 1)) ||
          (at("RENAME", i) && at("TO", i + 1)))
        return DialectAstParser::parseAdminDdl(*this);
  }
  if (alter && (at("VIEW", off) || (at("MATERIALIZED", off) && at("VIEW", off + 1))))
    return DialectAstParser::parseAdminDdl(*this);
  if (create && at("MATERIALIZED", off) && at("VIEW", off + 1)) {
    for (std::size_t i = off + 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if ((at("OPTIONS", i) && at("(", i + 1)) || (at("REPLICA", i) && at("OF", i + 1)) ||
          (at("PARTITION", i) && at("BY", i + 1)) || (at("CLUSTER", i) && at("BY", i + 1)))
        return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("PROCEDURE", off) || at("FUNCTION", off) ||
      ((at("TABLE", off) || at("AGGREGATE", off)) && at("FUNCTION", off + 1)) ||
      ((at("SEARCH", off) || at("VECTOR", off)) && at("INDEX", off + 1)) ||
      at("INDEX", off) || at("MODEL", off) || at("SCHEMA", off) ||
      ((at("SNAPSHOT", off) || at("EXTERNAL", off)) && at("TABLE", off + 1)) ||
      (at("ROW", off) && at("ACCESS", off + 1) && at("POLICY", off + 2)) ||
      (drop && at("ALL", off) && at("ROW", off + 1)) ||
      at("CONNECTION", off) ||
      at("CAPACITY", off) || at("RESERVATION", off) || at("ASSIGNMENT", off) ||
      at("BI_CAPACITY", off) || at("ORGANIZATION", off) || at("PROJECT", off))
    return DialectAstParser::parseAdminDdl(*this);
  return {};
}

ExprId GoogleSqlParser::specializedValue() {
  if (context_.options.extension == SqlExtension::BigQuery) {
    if (at("SAFE_CAST") && at("(", 1)) {
      const auto begin = take().range.begin;
      CstSpanGuard castGuard(*this, cst::SyntaxKind::CastExpression, begin);
      expect("(");
      const auto val = expression();
      expect("AS");
      auto t = typeSpec();
      if (eat("FORMAT")) {
        if (eat("(")) { if (current().kind == TokenKind::String) take(); expect(")"); }
        else if (current().kind == TokenKind::String) take();
        if (eat("AT")) { expect("TIME"); expect("ZONE"); (void)expression(); }
      }
      expect(")");
      auto cast = makeExpr(ExprKind::Cast, {begin, previous().range.end}, {}, typeNameAsQualified(t), {val});
      cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(t));
      return node(std::move(cast));
    }
    if ((at("DATE_DIFF") || at("DATETIME_DIFF") || at("TIMESTAMP_DIFF") || at("TIME_DIFF") ||
         at("DATE_TRUNC") || at("DATETIME_TRUNC") || at("TIMESTAMP_TRUNC") || at("TIME_TRUNC")) &&
        at("(", 1)) {
      const bool isDiff = at("DATE_DIFF") || at("DATETIME_DIFF") || at("TIMESTAMP_DIFF") || at("TIME_DIFF");
      const std::size_t partIdx = isDiff ? 2u : 1u;
      const auto tok = take();
      expect("(");
      std::vector<ExprId> args;
      for (std::size_t idx = 0; !at(")") && current().kind != TokenKind::End; ++idx) {
        if (idx == partIdx && current().kind == TokenKind::Word) {
          const auto partTok = take();
          std::string part = asciiUpper(partTok.value);
          if (part == "WEEK" && eat("(")) {
            if (current().kind == TokenKind::Word) part += "(" + asciiUpper(take().value) + ")";
            expect(")");
          }
          args.push_back(node(ExprKind::String, {partTok.range.begin, previous().range.end}, std::move(part), {}, {}));
        } else {
          args.push_back(expression());
        }
        if (!eat(",")) break;
      }
      expect(")");
      return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                   {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
    }
    if ((at("DIV") || at("MOD") || at("TIME")) && at("(", 1)) {
      const auto tok = take();
      expect("(");
      std::vector<ExprId> args;
      if (!at(")")) do { args.push_back(expression()); } while (eat(","));
      expect(")");
      return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                   {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
    }
  }
  if (context_.options.extension == SqlExtension::BigQuery && at("WITH") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<std::pair<std::string, ExprId>> locals;
    std::vector<ExprId> args;
    while (!at(")") && current().kind != TokenKind::End) {
      if (current().kind == TokenKind::Word && at("AS", 1)) {
        const auto name = asciiUpper(take().value);
        take();
        const auto val = expression();
        locals.emplace_back(name, val);
        args.push_back(val);
      } else if (current().kind == TokenKind::Word && at(")", 1)) {
        const auto key = asciiUpper(current().value);
        auto it = std::find_if(locals.rbegin(), locals.rend(), [&](const auto &kv) { return kv.first == key; });
        if (it != locals.rend()) { take(); args.push_back(it->second); }
        else args.push_back(expression());
      } else {
        args.push_back(expression());
      }
      if (!eat(",")) break;
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"WITH", false, tok.range}}, std::move(args));
  }
  return WarehouseSqlParser::specializedValue();
}

Parser::DmlGrammar SnowflakeParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.updateFrom = true;
  grammar.deleteUsing = true;
  return grammar;
}

bool validateSnowflakeSnapshotExpression(Compilation &c, ModelStatement &query,
                                         const SnowflakeTimeTravel &snapshot) {
  std::vector<ExprId> pending{snapshot.value};
  while (!pending.empty()) {
    checkStop(c);
    auto &expression = query.expressions.at(pending.back());
    pending.pop_back();
    if (expression.query || expression.kind == ExprKind::Name || expression.kind == ExprKind::Star ||
        expression.kind == ExprKind::Subquery || expression.kind == ExprKind::Exists ||
        expression.kind == ExprKind::Window || expression.kind == ExprKind::AggregateFilter) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "Snowflake Time Travel references must be independent of table rows");
      return false;
    }
    if (expression.kind == ExprKind::Call && expression.name.size() == 1 && !expression.operands.empty() &&
        (expression.name.front() == "DATEADD" || expression.name.front() == "TIMEADD" ||
         expression.name.front() == "TIMESTAMPADD")) {
      auto &unit = query.expressions.at(expression.operands.front());
      if (unit.kind == ExprKind::Name && unit.name.size() == 1 && (unit.nameQuoted.empty() || !unit.nameQuoted.front())) {
        // The date part is an identifier in the function grammar, not a relation column.
        unit.kind = ExprKind::String;
        unit.value = std::move(unit.name.front());
        unit.name.clear();
        unit.nameQuoted.clear();
      }
    }
    pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
  }
  const auto &value = query.expressions.at(snapshot.value);
  using Kind = SnowflakeSnapshotKind;
  const auto integer = exactSignedIntegerLiteral(query, snapshot.value, false);
  const bool invalid = value.kind == ExprKind::Null ||
      (snapshot.kind == Kind::Offset && integer && *integer > 0) ||
      (snapshot.kind == Kind::Statement && value.kind == ExprKind::String && value.value.empty()) ||
      ((snapshot.kind == Kind::VersionTag || snapshot.kind == Kind::VersionReference) &&
       (value.kind != ExprKind::String || value.value.empty())) ||
      (snapshot.kind == Kind::Version && (!integer || *integer <= 0));
  if (!invalid) return true;
  c.report(DiagnosticCode::InvalidQueryShape, value.origin, "invalid Snowflake Time Travel reference value");
  return false;
}

void validateSnowflakeSnapshotTypes(Compilation &c) {
  using Kind = SnowflakeSnapshotKind;
  const auto validate = [&](const ModelStatement &query, const SnowflakeTimeTravel &snapshot) {
    checkStop(c);
    const auto &value = query.expressions.at(snapshot.value);
    const auto &type = c.model.types.get(value.sqlType);
    if (type.family == TypeFamily::Unknown || type.family == TypeFamily::Null) return;
    const bool text = type.family == TypeFamily::String || type.family == TypeFamily::Character ||
                      type.family == TypeFamily::VarCharacter;
    const bool number = type.family == TypeFamily::Integer || type.family == TypeFamily::Numeric ||
                        type.family == TypeFamily::Decimal || type.family == TypeFamily::Floating;
    const bool compatible = !type.arrayDimensions && !type.structured &&
        (snapshot.kind == Kind::Timestamp ? text || type.family == TypeFamily::Timestamp || type.family == TypeFamily::Date :
         snapshot.kind == Kind::Offset || snapshot.kind == Kind::Version ? number : text);
    if (!compatible)
      c.report(DiagnosticCode::InvalidQueryShape, value.origin,
               "Snowflake Time Travel reference has an incompatible type");
  };
  for (const auto &query : c.model.queries) {
    for (const auto &table : query.tables)
      if (table.snowflakeTimeTravel) validate(query, *table.snowflakeTimeTravel);
    if (query.ddl && query.ddl->snowflakeClone && query.ddl->snowflakeClone->snapshot)
      validate(query, *query.ddl->snowflakeClone->snapshot);
  }
}

bool SnowflakeParser::historicalReadAhead() const {
  if (!(at("AT") || at("BEFORE")) || !at("(", 1)) return false;
  if (nameCompletionProbe_ && cursor_ + 2 < tokens_.size() &&
      tokens_[cursor_ + 2].range.begin == nameCompletionProbe_->offset) return true;
  if (at("=>", 3)) return true;
  return at("TIMESTAMP", 2) || at("OFFSET", 2) || at("STATEMENT", 2) ||
         at("STREAM", 2) || at("VERSION", 2) || at("VERSION_TAG", 2) || at("VERSION_REF", 2);
}

SnowflakeTimeTravel SnowflakeParser::timeTravel(bool clone) {
  SnowflakeTimeTravel point;
  point.origin.begin = current().range.begin;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::SnowflakeTimeTravelClause, point.origin.begin);
  point.before = eat("BEFORE");
  if (!point.before) expect("AT");
  expect("(");
  if (completionNameAhead()) {
    auto &keywords = nameCompletionProbe_->keywords;
    keywords = {"TIMESTAMP", "OFFSET", "STATEMENT"};
    if (!point.before && !clone)
      keywords.insert(keywords.end(), {"VERSION_TAG", "VERSION_REF", "VERSION"});
  }
  if (eat("TIMESTAMP")) point.kind = SnowflakeSnapshotKind::Timestamp;
  else if (eat("OFFSET")) point.kind = SnowflakeSnapshotKind::Offset;
  else if (eat("STATEMENT")) point.kind = SnowflakeSnapshotKind::Statement;
  else if (!point.before && !clone && eat("VERSION_TAG")) point.kind = SnowflakeSnapshotKind::VersionTag;
  else if (!point.before && !clone && eat("VERSION_REF")) point.kind = SnowflakeSnapshotKind::VersionReference;
  else if (!point.before && !clone && eat("VERSION")) point.kind = SnowflakeSnapshotKind::Version;
  else if (at("STREAM")) fail("Snowflake STREAM offsets require CREATE STREAM or CHANGES");
  else fail("expected a Snowflake Time Travel reference supported in this statement");
  expect("=>");
  point.value = expression();
  requireScalar(point.value);
  expect(")");
  point.origin.end = previous().range.end;
  return point;
}

void SnowflakeParser::tableRevision(ModelTable &table, bool rowSource) {
  if (at("CHANGES") && at("(", 1)) {
    CstSpanGuard clauseGuard(*this, cst::SyntaxKind::SnowflakeTimeTravelClause, current().range.begin);
    take();
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
    while ((at("AT") || at("BEFORE") || at("END")) && at("(", 1)) {
      take();
      expect("(");
      depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
    }
    return;
  }
  if (rowSource && !table.name.empty() && completionNameAhead())
    nameCompletionProbe_->expressionKeywords = {"AT", "BEFORE"};
  if (!Parser::historicalReadAhead()) return;
  if (!rowSource || table.name.empty()) fail("Snowflake Time Travel requires a named read relation");
  table.snowflakeTimeTravel = timeTravel(false);
}

void SnowflakeParser::tableRevisionAfterAlias(ModelTable &table, bool) {
  bool matched = false;
  while ((at("PIVOT") && at("(", 1)) ||
         (at("UNPIVOT") && (at("(", 1) ||
                            ((at("INCLUDE", 1) || at("EXCLUDE", 1)) && at("NULLS", 2) && at("(", 3))))) {
    matched = true;
    take();
    if ((at("INCLUDE") || at("EXCLUDE")) && at("NULLS", 1)) { take(); take(); }
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
    if (!at("PIVOT") && !at("UNPIVOT") && !atSelectClauseBoundary() && !atJoinBoundary()) {
      if (auto nextAlias = alias(true)) setTableAlias(table, context_.dialect, *nextAlias);
    }
    if (eat("(")) {
      do { (void)namePart(true); } while (eat(","));
      expect(")");
    }
  }
  if (matched) return;
  if (!table.alias.empty() && previous().kind != TokenKind::Identifier && at("(")) {
    const auto a = asciiUpper(table.alias);
    if (a == "AT" || a == "BEFORE" || a == "END") {
      take();
      int d = 1;
      while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); }
      table.sourceRange.end = previous().range.end;
      return;
    }
  }
  if (!Parser::historicalReadAhead()) return;
  if (table.snowflakeTimeTravel) fail("a Snowflake relation has only one Time Travel clause");
  if (table.query) fail("Snowflake Time Travel cannot be applied to a derived query");
  fail("Snowflake Time Travel must precede the relation alias");
}

bool SnowflakeParser::alterDialectDdl(Statement &s, ModelDdl &d) {
  if (d.object != ObjectKind::Table) return false;
  auto wordAt = [&](std::size_t i) -> std::string {
    return (cursor_ + i < tokens_.size()) ? asciiUpper(tokens_[cursor_ + i].value) : std::string{};
  };
  const auto w0 = wordAt(0), w1 = wordAt(1), w2 = wordAt(2);
  bool multiDropCol = false;
  if (w0 == "DROP" && (w1 == "COLUMN" || w1 == "COLUMNS")) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at(",", i)) { multiDropCol = true; break; }
  }
  bool multiAddCol = false;
  if (w0 == "ADD" && w1 != "CONSTRAINT" && w1 != "PRIMARY" && w1 != "UNIQUE" && w1 != "FOREIGN") {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if ((at("TAG", i) && at("(", i + 1)) ||
          (at("IF", i) && at("NOT", i + 1) && at("EXISTS", i + 2)) ||
          at(",", i)) {
        multiAddCol = true;
        break;
      }
    }
  }
  const bool handled =
      multiDropCol || multiAddCol ||
      ((w0 == "ADD" || w0 == "DROP" || w0 == "SET" || w0 == "UNSET") &&
       ((w1 == "ROW" && w2 == "ACCESS") || (w1 == "MASKING" && w2 == "POLICY") ||
        w1 == "TAG" || w1 == "COMMENT" || (w1 == "SEARCH" && w2 == "OPTIMIZATION") ||
        (w1 == "CLUSTER" && w2 == "BY") || w1 == "CHANGE_TRACKING" ||
        w1 == "STAGE_COPY_OPTIONS" || w1 == "STAGE_FILE_FORMAT" ||
        w1 == "DEFAULT_DDL_COLLATION" || w1 == "DATA_RETENTION_TIME_IN_DAYS"));
  if (!handled) return false;
  DialectAstParser::parseAlterDialectDdl(*this, s, d);
  return true;
}

bool SnowflakeParser::createDialectDdl(Statement &, ModelDdl &ddl) {
  if (!at("CLONE") || (ddl.object != ObjectKind::Table && ddl.object != ObjectKind::Schema &&
                       ddl.object != ObjectKind::Database)) return false;
  if (ddl.orReplace && ddl.ifNotExists) fail("Snowflake CREATE CLONE cannot combine OR REPLACE and IF NOT EXISTS");
  if (ddl.unlogged || ddl.unique || (ddl.temporary && ddl.object != ObjectKind::Table))
    fail("invalid prefix for Snowflake CREATE CLONE");
  auto clone = std::make_shared<BasicSnowflakeClone<std::vector<std::string>>>();
  clone->origin.begin = take().range.begin;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::DialectClause, clone->origin.begin);
  const auto nameKind = ddl.object == ObjectKind::Table ? NameCompletionKind::Table :
      ddl.object == ObjectKind::Schema ? NameCompletionKind::Schema : NameCompletionKind::Database;
  const auto sourceName = referencedName(nameKind);
  clone->source = canon(sourceName);
  if (!sourceName.empty()) clone->sourceOrigin = {sourceName.front().range.begin, sourceName.back().range.end};
  const std::size_t parts = ddl.object == ObjectKind::Table ? 3 : ddl.object == ObjectKind::Schema ? 2 : 1;
  if (clone->source.size() > parts || ddl.name.size() > parts)
    fail("Snowflake clone name has too many qualifiers");
  if (Parser::historicalReadAhead()) {
    if (ddl.temporary) fail("Snowflake historical clones require a nontemporary table");
    clone->snapshot = timeTravel(true);
  }
  if (completionNameAhead()) {
    if (!clone->snapshot) nameCompletionProbe_->keywords = {"AT", "BEFORE"};
    if (ddl.object == ObjectKind::Table)
      nameCompletionProbe_->keywords.push_back("COPY");
    else
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), {"IGNORE", "INCLUDE INTERNAL STAGES"});
  }
  if (at("IGNORE") && at("TABLES", 1)) {
    if (ddl.object == ObjectKind::Table) fail("Snowflake table clones do not accept retention filters");
    take();
    take();
    expect("WITH");
    expect("INSUFFICIENT");
    expect("DATA");
    expect("RETENTION");
    clone->ignoreRetention = true;
  }
  if (eat("IGNORE")) {
    if (ddl.object == ObjectKind::Table) fail("Snowflake table clones do not accept hybrid-table filters");
    expect("HYBRID");
    expect("TABLES");
    clone->ignoreHybridTables = true;
  }
  if (eat("INCLUDE")) {
    if (ddl.object == ObjectKind::Table) fail("Snowflake table clones do not include internal stages");
    expect("INTERNAL");
    expect("STAGES");
    clone->includeInternalStages = true;
  }
  bool copyList = false;
  while (eat("COPY")) {
    if (ddl.object != ObjectKind::Table) fail("Snowflake clone COPY options require a table");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"GRANTS", "TAGS"};
    if (eat("GRANTS")) {
      clone->copyGrants = true;
    } else if (eat("TAGS")) {
      clone->copyTags = true;
    } else {
      if (copyList) fail("duplicate Snowflake clone COPY list");
      expect("=");
      expect("(");
      copyList = true;
      do {
        if (eat("GRANTS")) clone->copyGrants = true;
        else if (at("TAGS") || at("COMMENTS")) {
          if (!ddl.orReplace) fail("Snowflake clone COPY list TAGS and COMMENTS require OR REPLACE");
          if (eat("TAGS")) clone->copyTags = true;
          else { take(); clone->copyComments = true; }
        } else fail("expected COMMENTS, TAGS or GRANTS in Snowflake clone COPY list");
      } while (eat(","));
      expect(")");
    }
  }
  clone->origin.end = previous().range.end;
  ddl.snowflakeClone = std::move(clone);
  return true;
}

void SnowflakeParser::selectPrefix(SelectStatement &query) {
  if (!at("TOP")) return;
  if (at("(", 1) || at(":", 1) || at(".", 1) || at(",", 1) || at("FROM", 1) || at("AS", 1) ||
      at(";", 1) || at(")", 1) || cursor_ + 1 >= tokens_.size() || tokens_[cursor_ + 1].kind == TokenKind::End)
    return;
  take();
  if (current().kind != TokenKind::Number) fail("Snowflake TOP requires a nonnegative integer");
  query.limit.count = Parser::limitValue();
  query.limit.syntax = LimitSyntax::Top;
}

void SnowflakeParser::pagination(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("Snowflake TOP cannot share a SELECT with LIMIT, OFFSET or FETCH", DiagnosticCode::InvalidQueryShape);
  if (at("LIMIT") && (cursor_ + 1 >= tokens_.size() || at(";", 1) || at(")", 1) ||
                      tokens_[cursor_ + 1].kind == TokenKind::End)) { take(); return; }
  CstSpanGuard limGuard(*this, cst::SyntaxKind::LimitClause, current().range.begin);
  if (!at("OFFSET") && !at("FETCH")) {
    limitOffset(query, false, false);
    return;
  }
  if (eat("OFFSET")) {
    query.limit.offset = Parser::limitValue();
    if (!eat("ROW")) eat("ROWS");
  }
  expect("FETCH");
  if (!eat("FIRST")) eat("NEXT");
  query.limit.count = Parser::limitValue();
  if (!eat("ROW")) eat("ROWS");
  eat("ONLY");
  query.limit.syntax = LimitSyntax::Fetch;
}

bool SnowflakeParser::contextualIdentifier(std::string_view word) const {
  const auto name = asciiUpper(word);
  return name == "KEY" || name == "VALUE" || name == "INDEX" ||
         name == "EXPR" || name == "SCALE" || name == "ROUNDING_MODE" ||
         name == "SEQUENCE" || name == "STAGE" || name == "FORMAT" ||
         name == "LATERAL" || name == "GLOB" || name == "RETURNING" || name == "TOP" ||
         name == "OPERATOR" || name == "ZONE" ||
         name == "INCLUDE" || name == "EXCLUDE" || name == "NULLS" ||
         name == "RENAME" || name == "REPLACE" ||
         name == "USING" || name == "WINDOW" || name == "AT" || name == "END";
}

bool SnowflakeParser::dialectRowSourceAhead() const {
  if (at("@") || (current().kind == TokenKind::String && !current().value.empty() && current().value.front() == '@'))
    return true;
  if ((current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) &&
      at(".", 1) && at(".", 2) && cursor_ + 3 < tokens_.size() &&
      (tokens_[cursor_ + 3].kind == TokenKind::Word || tokens_[cursor_ + 3].kind == TokenKind::Identifier))
    return true;
  if (at("VALUES") && at("(", 1)) return true;
  if ((at("DIRECTORY") || at("IDENTIFIER") || at("UNNEST") || at("SEMANTIC_VIEW")) && at("(", 1)) return true;
  if (at("LATERAL") && cursor_ + 2 < tokens_.size() &&
      (tokens_[cursor_ + 1].kind == TokenKind::Word || tokens_[cursor_ + 1].kind == TokenKind::Identifier) &&
      !at("FLATTEN", 1) && at("(", 2))
    return true;
  if (at("TABLE") && at("(", 1) && cursor_ + 2 < tokens_.size() &&
      (tokens_[cursor_ + 2].kind == TokenKind::String ||
       tokens_[cursor_ + 2].kind == TokenKind::Parameter ||
       at("$", 2) || at(":", 2)))
    return true;
  const auto functionAhead = [&](std::size_t distance) {
    return at("FLATTEN", distance) || at("GENERATOR", distance) || (nameCompletionProbe_ && cursor_ + distance < tokens_.size() &&
        tokens_[cursor_ + distance].range.begin == nameCompletionProbe_->offset);
  };
  if (at("TABLE") && at("(", 1) && cursor_ + 3 < tokens_.size() &&
      (tokens_[cursor_ + 2].kind == TokenKind::Word || tokens_[cursor_ + 2].kind == TokenKind::Identifier) &&
      (at("!", 3) || at("(", 3)))
    return true;
  return (at("TABLE") && at("(", 1) && functionAhead(2)) || (at("LATERAL") && functionAhead(1));
}

ModelTable SnowflakeParser::dialectRowSource() {
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::TableSourceNode, current().range.begin);
  ModelTable source;
  auto addColAlias = [&](const NamePart &ca) { source.columnAliases.push_back(canonicalIdentifier(context_.dialect, ca.text, ca.quoted)); source.columnAliasOrigins.push_back(ca.range); };
  auto setAlias = [&]() { if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a); };
  auto consumeStageOptions = [&]() {
    if (at("(") && cursor_ + 2 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Word && at("=>", 2)) {
      take();
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (--depth == 0) break; }
        take();
      }
      expect(")");
    }
  };
  if (current().kind == TokenKind::String && !current().value.empty() && current().value.front() == '@') {
    const auto tok = take();
    setTableName(source, context_.dialect, {{tok.value, true, tok.range}});
    consumeStageOptions();
    setAlias();
    if (!source.alias.empty() && eat("(")) {
      do { addColAlias(namePart(true)); } while (eat(","));
      expect(")");
    }
    source.sourceRange = {tok.range.begin, previous().range.end};
    return source;
  }
  if ((current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) &&
      at(".", 1) && at(".", 2) && cursor_ + 3 < tokens_.size() &&
      (tokens_[cursor_ + 3].kind == TokenKind::Word || tokens_[cursor_ + 3].kind == TokenKind::Identifier)) {
    const auto db = take();
    take(); take();
    const auto tbl = take();
    setTableName(source, context_.dialect, {{db.value, db.kind != TokenKind::Word, db.range}, {tbl.value, tbl.kind != TokenKind::Word, tbl.range}});
    setAlias();
    source.sourceRange = {db.range.begin, previous().range.end};
    return source;
  }
  if (at("@")) {
    const auto begin = take().range.begin;
    std::string label = "@";
    if (eat("%") || eat("~")) label += previous().value;
    auto isSeg = [&](const Token &tok) {
      return tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier ||
             tok.kind == TokenKind::Number || tok.kind == TokenKind::String;
    };
    if (isSeg(current()) && (label.size() == 1 || at(".", 1) || at("/", 1) ||
        (!atSelectClauseBoundary() && !atJoinBoundary() && !at("AS")))) {
      label += take().value;
    }
    while (at(".") || at("/") || at("%") || at("~") || at("=") || at(":") || at("+") || at("@") ||
           (at("-") && current().range.begin == previous().range.end &&
            cursor_ + 1 < tokens_.size() && isSeg(tokens_[cursor_ + 1]))) {
      label += take().value;
      if (isSeg(current()) && current().range.begin == previous().range.end) label += take().value;
    }
    setTableName(source, context_.dialect, {{label, false, {begin, previous().range.end}}});
    consumeStageOptions();
    setAlias();
    if (!source.alias.empty() && eat("(")) {
      do { addColAlias(namePart(true)); } while (eat(","));
      expect(")");
    }
    source.sourceRange = {begin, previous().range.end};
    return source;
  }
  if ((at("DIRECTORY") || at("IDENTIFIER") || at("UNNEST") || at("SEMANTIC_VIEW")) && at("(", 1)) {
    const auto tok = take();
    setTableName(source, context_.dialect, {{asciiUpper(tok.value), false, tok.range}});
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    if (asciiUpper(tok.value) == "UNNEST" && at("WITH") && at("ORDINALITY", 1)) { take(); take(); }
    setAlias();
    if (!source.alias.empty() && eat("(")) {
      do { addColAlias(declaredAlias()); } while (eat(","));
      expect(")");
    }
    source.sourceRange = {tok.range.begin, previous().range.end};
    return source;
  }
  if (at("LATERAL") && cursor_ + 2 < tokens_.size() &&
      (tokens_[cursor_ + 1].kind == TokenKind::Word || tokens_[cursor_ + 1].kind == TokenKind::Identifier) &&
      !at("FLATTEN", 1) && at("(", 2)) {
    source.sourceRange.begin = current().range.begin;
    source.sourceLateralKeyword = eat("LATERAL");
    const auto fn = take();
    setTableName(source, context_.dialect, {{asciiUpper(fn.value), false, fn.range}});
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    setAlias();
    if (!source.alias.empty() && eat("(")) {
      do { addColAlias(declaredAlias()); } while (eat(","));
      expect(")");
    }
    source.sourceRange.end = previous().range.end;
    return source;
  }
  if (at("TABLE") && at("(", 1) && cursor_ + 2 < tokens_.size() &&
      (tokens_[cursor_ + 2].kind == TokenKind::String ||
       tokens_[cursor_ + 2].kind == TokenKind::Parameter ||
       at("$", 2) || at(":", 2))) {
    const auto begin = take().range.begin;
    expect("(");
    std::string label;
    if (current().kind == TokenKind::String) {
      const auto tok = take();
      setTableName(source, context_.dialect, {{tok.value, true, tok.range}});
    } else {
      const auto tokBegin = current().range.begin;
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (--depth == 0) break; }
        label += take().value;
      }
      setTableName(source, context_.dialect, {{label.empty() ? "TABLE" : label, false,
                             {tokBegin, previous().range.end}}});
    }
    expect(")");
    if (eat("TABLESAMPLE") || eat("SAMPLE")) {
      (void)(eat("BERNOULLI") || eat("ROW") || eat("SYSTEM") || eat("BLOCK"));
      if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
    }
    setAlias();
    source.sourceRange = {begin, previous().range.end};
    return source;
  }
  if (at("VALUES") && at("(", 1)) {
    Statement values;
    source.sourceRange.begin = values.range.begin = current().range.begin;
    valueRows(values);
    values.range.end = previous().range.end;
    source.query = storeQuery(std::move(values));
    setAlias();
    if (!source.alias.empty() && eat("(")) {
      do {
        addColAlias(namePart(true));
      } while (eat(","));
      expect(")");
    }
    source.sourceRange.end = previous().range.end;
    return source;
  }
  if (at("TABLE") && at("(", 1) && !at("FLATTEN", 2) &&
      (at("GENERATOR", 2) || at("!", 3) || at("(", 3))) {
    const auto begin = take().range.begin;
    expect("(");
    const auto fn = take();
    std::string label = asciiUpper(fn.value);
    if (eat("!")) {
      const auto mem = take();
      label += "!" + asciiUpper(mem.value);
    }
    setTableName(source, context_.dialect, {{label, false, fn.range}});
    if (eat("(")) {
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (--depth == 0) break; }
        take();
      }
      expect(")");
    }
    expect(")");
    if (eat("TABLESAMPLE") || eat("SAMPLE")) {
      (void)(eat("BERNOULLI") || eat("ROW") || eat("SYSTEM") || eat("BLOCK"));
      if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
    }
    setAlias();
    source.sourceRange = {begin, previous().range.end};
    return source;
  }
  auto flattenRow = std::make_shared<ModelSnowflakeFlatten>(); auto *flatten = &flattenRow->syntax;
  source.sourceRange.begin = flatten->origin.begin = current().range.begin;
  source.sourceLateralKeyword = eat("LATERAL");
  if (!source.sourceLateralKeyword) {
    expect("TABLE");
    expect("(");
  }
  noteReferencedName(NameCompletionKind::RowFunction);
  const auto name = current().range;
  expect("FLATTEN");
  setTableName(source, context_.dialect, {{"FLATTEN", false, name}});
  expect("(");
  while (!at(")")) {
    if (completionNameAhead()) {
      auto &keywords = nameCompletionProbe_->keywords;
      if (!flatten->input) keywords.emplace_back("INPUT");
      if (!flatten->path) keywords.emplace_back("PATH");
      if (!flatten->outer) keywords.emplace_back("OUTER");
      if (!flatten->recursive) keywords.emplace_back("RECURSIVE");
      if (!flatten->mode) keywords.emplace_back("MODE");
    }
    if (!flatten->input && !(current().kind == TokenKind::Word && at("=>", 1))) {
      flatten->input = expression();
      requireScalar(flatten->input);
      if (!eat(",")) break;
      continue;
    }
    if (current().kind != TokenKind::Word) fail("expected a named Snowflake FLATTEN argument");
    const auto option = asciiUpper(take().value);
    expect("=>");
    const auto checkDuplicate = [&](bool present) {
      if (present) fail("duplicate Snowflake FLATTEN argument: " + option);
    };
    if (option == "INPUT" || option == "PATH") {
      auto &argument = option == "INPUT" ? flatten->input : flatten->path;
      checkDuplicate(argument != 0);
      if (option == "INPUT" && at("SELECT")) {
        const auto q = nestedQuery();
        auto sub = makeExpr(ExprKind::Subquery, previous().range, "", {}, {});
        sub.query = q;
        argument = node(std::move(sub));
      } else {
        argument = expression();
        requireScalar(argument);
      }
    } else if (option == "OUTER" || option == "RECURSIVE") {
      auto &setting = option == "OUTER" ? flatten->outer : flatten->recursive;
      checkDuplicate(setting.has_value());
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TRUE", "FALSE"};
      if (eat("TRUE")) setting = true;
      else if (eat("FALSE")) setting = false;
      else fail("Snowflake FLATTEN " + option + " requires TRUE or FALSE");
    } else if (option == "MODE") {
      checkDuplicate(flatten->mode.has_value());
      if (current().kind != TokenKind::String) fail("Snowflake FLATTEN MODE requires a string literal");
      const auto mode = asciiUpper(take().value);
      if (mode == "OBJECT") flatten->mode = SnowflakeFlattenMode::Object;
      else if (mode == "ARRAY") flatten->mode = SnowflakeFlattenMode::Array;
      else if (mode == "BOTH") flatten->mode = SnowflakeFlattenMode::Both;
      else fail("Snowflake FLATTEN MODE must be OBJECT, ARRAY or BOTH", DiagnosticCode::InvalidQueryShape);
    } else {
      fail("unknown Snowflake FLATTEN argument: " + option);
    }
    if (!eat(",")) break;
    if (at(")")) fail("expected a Snowflake FLATTEN argument after the comma");
  }
  if (!flatten->input) fail("Snowflake FLATTEN requires INPUT");
  expect(")");
  if (!source.sourceLateralKeyword) expect(")");
  flatten->origin.end = previous().range.end;
  if (cstRecorder_ && flatten->origin.end > flatten->origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::SnowflakeFlattenClause, flatten->origin);
  setAlias();
  if (!source.alias.empty() && eat("(")) {
    do {
      if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
        fail("table function column alias limit exceeded", DiagnosticCode::ResourceLimit);
      addColAlias(declaredAlias());
    } while (eat(","));
    expect(")");
  }
  source.sourceRange.end = previous().range.end;
  source.snowflakeFlatten = std::move(flattenRow);
  return source;
}

void SnowflakeParser::tableStorePrefix(ModelDdl &d) {
  while (eat("TRANSIENT") || eat("SCOPED") || eat("VOLATILE") ||
         eat("LOCAL") || eat("GLOBAL") || eat("TEMP") || eat("TEMPORARY")) {
    const auto w = asciiUpper(previous().value);
    if (w == "TEMP" || w == "TEMPORARY" || w == "VOLATILE") d.temporary = true;
  }
}

bool SnowflakeParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) {
  auto skipBalancedParen = [&]() {
    if (!eat("(")) return;
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
  };
  if (at("WITH") && (at("TAG", 1) || ((at("MASKING", 1) || at("PROJECTION", 1)) && at("POLICY", 2)))) take();
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  if (eat("TAG")) {
    skipBalancedParen();
    return true;
  }
  if ((at("MASKING") || at("PROJECTION")) && at("POLICY", 1)) {
    take();
    take();
    (void)qualifiedName();
    if (eat("USING")) skipBalancedParen();
    return true;
  }
  if (eat("AUTOINCREMENT") || eat("IDENTITY")) {
    if (at("(")) {
      skipBalancedParen();
    } else {
      while (at("START") || at("INCREMENT")) {
        take();
        eat("=");
        if (at("-") || at("+")) take();
        if (current().kind == TokenKind::Number) take();
      }
    }
    (void)(eat("ORDER") || eat("NOORDER"));
    return true;
  }
  if (eat("COMMENT")) {
    if (current().kind == TokenKind::String) take();
    return true;
  }
  return false;
}

bool SnowflakeParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (!at("(") || type.name.size() != 1 || type.isQuoted(0)) return false;
  const auto name = asciiUpper(type.name.front());
  if (name != "ARRAY" && name != "MAP" && name != "OBJECT" && name != "VECTOR") return false;
  CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("Snowflake structured type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;
  expect("(");
  if (name == "VECTOR") {
    while (current().kind != TokenKind::End && !at(")")) take();
    expect(")");
    type.origin.end = previous().range.end;
    return true;
  }
  if (name == "ARRAY") {
    if (!at(")")) {
      auto elem = typeSpec();
      if (at("NOT") && at("NULL", 1)) { take(); take(); }
      elem.origin.begin = type.origin.begin;
      if (++elem.arrayDimensions > 32)
        fail("Snowflake array type nesting limit exceeded", DiagnosticCode::ResourceLimit);
      expect(")");
      elem.origin.end = previous().range.end;
      type = std::move(elem);
      return true;
    }
    expect(")");
    ++type.arrayDimensions;
    type.origin.end = previous().range.end;
    return true;
  }
  auto complex = std::make_shared<BasicTypeSpec<std::vector<std::string>>::Structured>();
  if (name == "MAP") {
    complex->kind = StructuredTypeKind::Map;
    complex->fields.push_back(typeSpec());
    if (at("NOT") && at("NULL", 1)) { take(); take(); }
    expect(",");
    complex->fields.push_back(typeSpec());
    if (at("NOT") && at("NULL", 1)) { take(); take(); }
  } else {
    complex->kind = StructuredTypeKind::Row;
    if (!at(")")) {
      do {
        if (complex->fields.size() >= context_.options.limits.columnsPerQuery)
          fail("Snowflake OBJECT field count exceeds the limit", DiagnosticCode::ResourceLimit);
        const auto part = namePart(); complex->names.push_back({canonicalIdentifier(context_.dialect, part.text, part.quoted)});
        complex->fields.push_back(typeSpec());
        if (at("NOT") && at("NULL", 1)) { take(); take(); }
      } while (eat(","));
    }
  }
  expect(")");
  if (name == "OBJECT" && (at("ADD") || at("RENAME") || at("IGNORE")) && at("FIELDS", 1)) {
    take();
    take();
  }
  type.origin.end = previous().range.end;
  type.structured = std::move(complex);
  return true;
}

ExprId SnowflakeParser::postfix(ExprId base) {
  if (astExpr(base).kind == ExprKind::Star) {
    auto skipBalanced = [&]() {
      expect("(");
      int d = 1;
      while (d > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++d;
        else if (at(")")) { if (--d == 0) break; }
        take();
      }
      expect(")");
    };
    bool matched = false;
    while (at("ILIKE") || at("EXCLUDE") || at("RENAME") || at("REPLACE")) {
      matched = true;
      if (eat("ILIKE")) {
        if (current().kind == TokenKind::String || current().kind == TokenKind::Identifier ||
            current().kind == TokenKind::Number) take();
        else break;
      } else if (eat("EXCLUDE")) {
        if (at("(")) skipBalanced();
        else (void)namePart(true);
      } else if (eat("RENAME")) {
        if (at("(")) skipBalanced();
        else { (void)namePart(true); expect("AS"); (void)namePart(true); }
      } else if (eat("REPLACE")) {
        if (at("(")) skipBalanced();
        else break;
      }
    }
    if (matched) {
      ModelExpression updated = astExpr(base);
      updated.origin.end = previous().range.end;
      base = node(std::move(updated));
    }
    return base;
  }
  bool path = false;
  for (;;) {
    const auto begin = astExpr(base).origin.begin;
    if (eat("::")) {
      base = castType(base, begin);
      path = false;
    } else if (at(":") || ((path || astExpr(base).kind == ExprKind::Parameter ||
               (astExpr(base).kind == ExprKind::Call &&
                !astExpr(base).name.empty() &&
                asciiUpper(astExpr(base).name.back()) == "IDENTIFIER")) && at("."))) {
      const auto op = take().value;
      if (op == "." && eat("*")) {
        base = node(ExprKind::Star, {begin, previous().range.end}, "*", {}, {base});
        path = false;
        continue;
      }
      if (current().kind != TokenKind::Identifier && current().kind != TokenKind::Word)
        fail("expected a Snowflake object key");
      auto key = take();
      context_.identifierRanges.push_back(key.range);
      const auto part = node(ExprKind::String, key.range, std::move(key.value), {}, {});
      base = node(ExprKind::Subscript, {begin, key.range.end}, op, {}, {base, part});
      path = true;
    } else if (eat("[")) {
      const auto key = expression();
      requireScalar(key);
      expect("]");
      base = node(ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {base, key});
      path = true;
    } else if (at("(") && astExpr(base).kind == ExprKind::Call &&
               !astExpr(base).name.empty() &&
               asciiUpper(astExpr(base).name.back()) == "IDENTIFIER") {
      expect("(");
      std::vector<ExprId> args;
      if (!at(")")) do { args.push_back(expression()); } while (eat(","));
      expect(")");
      base = node(ExprKind::Call, {begin, previous().range.end}, {},
                   {{"IDENTIFIER_CALL", false, {begin, begin}}}, std::move(args));
      path = false;
    } else if (eat("!")) {
      if (current().kind != TokenKind::Identifier && current().kind != TokenKind::Word)
        fail("expected a Snowflake object member after '!'");
      auto key = take();
      context_.identifierRanges.push_back(key.range);
      if (eat("(")) {
        std::vector<ExprId> args{base};
        if (!at(")")) do {
          if (cursor_ + 1 < tokens_.size() &&
              (tokens_[cursor_].kind == TokenKind::Word || tokens_[cursor_].kind == TokenKind::Identifier) &&
              at("=>", 1)) {
            take(); take();
          }
          args.push_back(expression());
        } while (eat(","));
        expect(")");
        base = node(ExprKind::Call, {begin, previous().range.end}, {},
                     {{asciiUpper(key.value), false, key.range}}, std::move(args));
      } else {
        const auto part = node(ExprKind::String, key.range, std::move(key.value), {}, {});
        base = node(ExprKind::Subscript, {begin, key.range.end}, "!", {}, {base, part});
      }
      path = true;
    } else {
      return base;
    }
  }
}

void validateSnowflakeSemiStructuredCall(Compilation &c, const ModelStatement &query,
                                        const ModelExpression &call, std::string_view function,
                                        const std::vector<SqlType> &types) {
  const auto argument = [&](std::size_t i) -> const ModelExpression & {
    return query.expressions.at(call.operands.at(i));
  };
  const auto error = [&](SourceRange range, std::string reason) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::string(function) + " " + reason);
  };
  const auto text = [](const SqlType &type) {
    return !type.arrayDimensions && (type.family == TypeFamily::String ||
        type.family == TypeFamily::VarCharacter || type.family == TypeFamily::Character);
  };
  const auto integer = [](const SqlType &type) {
    return !type.arrayDimensions && (type.family == TypeFamily::Integer ||
        (type.family == TypeFamily::Decimal && type.scale == 0));
  };
  const auto unresolved = [](const SqlType &type) {
    return type.family == TypeFamily::Null ||
        (type.family == TypeFamily::Unknown && type.opaqueName.empty() && !type.structured);
  };
  const bool objectConstructor = function == "OBJECT_CONSTRUCT" || function == "OBJECT_CONSTRUCT_KEEP_NULL";
  if (call.distinct) error(call.origin, "does not accept DISTINCT");
  bool wildcard = false;
  for (std::size_t i = 0; i < types.size(); ++i) {
    checkStop(c);
    if (argument(i).kind == ExprKind::Star) {
      wildcard = true;
      if (!objectConstructor || types.size() != 1)
        error(argument(i).origin, "does not accept a wildcard here");
    }
  }
  if (objectConstructor && !wildcard) {
    if (types.size() % 2) error(call.origin, "requires key/value pairs");
    for (std::size_t i = 0; i < types.size(); i += 2)
      if (!text(types[i]) && !unresolved(types[i]))
        error(argument(i).origin, "keys must be strings");
  } else if ((function == "PARSE_JSON" || function == "TRY_PARSE_JSON") && types.size() == 2) {
    const auto &mode = argument(1);
    if (mode.kind == ExprKind::String && mode.value != "d" && mode.value != "s")
      error(mode.origin, "duplicate-key mode must be 'd' or 's'");
  } else if ((function == "GET" || function == "GET_IGNORE_CASE" || function == "GET_PATH") &&
             types.size() == 2 && !wildcard) {
    const auto &source = types.front();
    const auto &key = types.back();
    const auto &keyExpression = argument(1);
    const bool semiStructured = source.flavor == "snowflake-semi-structured" && !source.opaqueName.empty();
    const bool knownContainer = semiStructured || source.structured || source.arrayDimensions;
    if (!knownContainer && !unresolved(source)) {
      error(argument(0).origin, "requires a VARIANT, OBJECT or ARRAY value");
      return;
    }
    if (function == "GET_PATH" || function == "GET_IGNORE_CASE") {
      if (!text(key) && !unresolved(key))
        error(keyExpression.origin, "requires a string path or key");
    } else if (semiStructured) {
      const auto &kind = source.opaqueName.front();
      const bool byName = kind != "ARRAY" && text(key);
      const bool byIndex = kind != "OBJECT" && integer(key);
      if (!byName && !byIndex && !unresolved(key))
        error(keyExpression.origin, kind == "ARRAY" ? "requires an integer array index"
            : kind == "OBJECT" ? "requires a string object key" : "requires an integer index or string key");
    }
    if (function != "GET_PATH" && keyExpression.kind == ExprKind::String && keyExpression.value.empty())
      error(keyExpression.origin, "object keys cannot be empty");
  }
}

} // namespace quesail::sql::compiler
