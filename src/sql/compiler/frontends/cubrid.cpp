#include "frontends_mysql.hpp"
#include "frontends_other.hpp"
#include "frontends_postgres.hpp"

#include <algorithm>
#include <array>
#include <iterator>

namespace quesail::sql::compiler {
namespace {

std::optional<StructuredTypeKind> collectionKind(std::string_view keyword) {
  if (keyword == "SET" || keyword == "SET_OF") return StructuredTypeKind::CubridSet;
  if (keyword == "MULTISET" || keyword == "MULTISET_OF") return StructuredTypeKind::CubridMultiset;
  if (keyword == "LIST" || keyword == "SEQUENCE" || keyword == "SEQUENCE_OF") return StructuredTypeKind::CubridSequence;
  return {};
}

using Option = SequenceOptionKind;

struct SerialOption {
  std::string_view keyword;
  Option option, group;
  bool value = true;
};
constexpr SerialOption serialOptionSpecs[]{
    {"START", Option::Start, Option::Start},
    {"INCREMENT", Option::Increment, Option::Increment},
    {"MINVALUE", Option::Minimum, Option::Minimum},
    {"NOMINVALUE", Option::NoMinimum, Option::Minimum, false},
    {"MAXVALUE", Option::Maximum, Option::Maximum},
    {"NOMAXVALUE", Option::NoMaximum, Option::Maximum, false},
    {"CYCLE", Option::Cycle, Option::Cycle, false},
    {"NOCYCLE", Option::NoCycle, Option::Cycle, false},
    {"CACHE", Option::Cache, Option::Cache},
    {"NOCACHE", Option::NoCache, Option::Cache, false}};
} // namespace

void CubridParser::validateDialectStatement(const ModelStatement &statement) {
  if (!statement.ddl) return;
  const auto &ddl = *statement.ddl;
  if (ddl.object == ObjectKind::Sequence && !ddl.cubridSerial)
    fail("CUBRID uses SERIAL for sequence objects", DiagnosticCode::UnsupportedSyntax);
  if (statement.kind != StatementKind::Create) return;
  const auto validate = [&](const std::string &text, SourceRange range, std::string_view disallowed) {
    if (text.find_first_of(disallowed) == std::string_view::npos) return;
    context_.report(DiagnosticCode::InvalidQueryShape, range,
                    "CUBRID identifier contains punctuation unavailable in this declaration");
    throw ParseFailure{};
  };
  for (const auto &part : ddl.name) validate(part, ddl.nameOrigin, ".[]");
  for (const auto &column : ddl.definitions) validate(column.name, column.origin, "[]");
}

std::optional<ModelStatement> CubridParser::dialectStatement() {
  if (!(at("CREATE") || at("ALTER") || at("DROP")) || !at("SERIAL", 1)) return {};
  ModelStatement result;
  const auto start = current().range.begin;
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectAdminDdlStatement, start);
  result.kind = eat("CREATE") ? StatementKind::Create : eat("ALTER") ? StatementKind::Alter : StatementKind::Drop;
  if (result.kind == StatementKind::Drop) expect("DROP");
  expect("SERIAL");
  auto &ddl = result.ddl.emplace();
  ddl.object = ObjectKind::Sequence;
  if (result.kind == StatementKind::Drop && eat("IF")) {
    expect("EXISTS");
    ddl.ifExists = true;
  }
  setDdlName(ddl, context_.dialect, referencedName(NameCompletionKind::Sequence));
  if (ddl.name.size() > 2) fail("CUBRID SERIAL accepts at most one schema qualifier");
  if (result.kind != StatementKind::Drop) serialOptions(ddl, result.kind == StatementKind::Alter);
  ddl.cubridSerial = SourceRange{start, previous().range.end};
  return result;
}

void CubridParser::serialOptions(ModelDdl &ddl, bool alter) {
  const auto cstBegin = current().range.begin;
  if (alter && eat("OWNER")) {
    expect("TO");
    ddl.cubridSerialOwner = canon(namePart());
  }
  std::array<bool, 6> seen{};
  while (!ddl.cubridSerialOwner) {
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      for (const auto &option : serialOptionSpecs)
        if (!seen[static_cast<std::size_t>(option.group)])
          choices.emplace_back(option.option == Option::Start ? "START WITH" :
              option.option == Option::Increment ? "INCREMENT BY" : std::string(option.keyword));
      choices.emplace_back("COMMENT");
      if (alter && ddl.sequenceOptions.empty()) choices.emplace_back("OWNER TO");
    }
    const auto option = std::find_if(std::begin(serialOptionSpecs),
        std::end(serialOptionSpecs), [&](const auto &entry) { return at(entry.keyword); });
    if (option == std::end(serialOptionSpecs)) break;
    take();
    auto &used = seen[static_cast<std::size_t>(option->group)];
    if (used) fail("duplicate CUBRID SERIAL option");
    used = true;
    if (option->option == Option::Start) expect("WITH");
    if (option->option == Option::Increment) expect("BY");
    ddl.sequenceOptions.push_back({option->option,
        option->value ? sequenceIntegerLiteral(option->option != Option::Cache) : 0});
  }
  if (eat("COMMENT")) {
    if (current().kind != TokenKind::String) fail("CUBRID SERIAL COMMENT requires a string");
    ddl.commentValue = primary();
  }
  if (cstRecorder_ && previous().range.end > cstBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {cstBegin, previous().range.end});
}

void CubridParser::selectBeforeQuantifier(ModelStatement &query) {
  query.distinct = eat("DISTINCTROW") || eat("UNIQUE");
}

bool CubridParser::customAliasBoundary() const { return at("USING") && at("INDEX", 1); }

void CubridParser::selectAfterBody(ModelStatement &query) { indexHints(query); }

void CubridParser::indexHints(ModelStatement &query) {
  if (!eat("USING")) return;
  auto &hints = query.mutExt().cubridIndexHints.emplace();
  hints.origin.begin = previous().range.begin;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::IndexHintClause, hints.origin.begin);
  expect("INDEX");
  if (eat("NONE")) {
    hints.mode = CubridIndexMode::None;
    hints.origin.end = previous().range.end;
    return;
  }
  if (eat("ALL")) {
    expect("EXCEPT");
    hints.mode = CubridIndexMode::AllExcept;
  }
  do {
    if (hints.indexes.size() >= context_.options.limits.columnsPerQuery)
      fail("CUBRID index hint count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    BasicCubridIndexHint<std::vector<std::string>> hint;
    hint.origin.begin = current().range.begin;
    if (at(".", 1) && at("NONE", 2)) {
      hint.name.push_back(canon(namePart()));
      expect(".");
      expect("NONE");
      hint.disposition = CubridIndexDisposition::NoTableIndex;
    } else {
      const auto rawName = qualifiedName();
      if (rawName.size() > 2) fail("CUBRID index hint accepts at most one table qualifier");
      hint.name = canon(rawName);
      if (eat("(")) {
        if (eat("+")) hint.disposition = CubridIndexDisposition::Force;
        else {
          expect("-");
          hint.disposition = CubridIndexDisposition::Ignore;
        }
        expect(")");
      }
    }
    if (eat("KEYLIMIT")) {
      if (hints.mode == CubridIndexMode::AllExcept) fail("CUBRID ALL EXCEPT does not accept KEYLIMIT");
      hint.keyLimit.count = limitExpression();
      hint.keyLimit.syntax = LimitSyntax::LimitOffset;
      // The comma can also start the next index hint.
      if (at(",") && (tokens_[cursor_ + 1].kind == TokenKind::Number ||
                      tokens_[cursor_ + 1].kind == TokenKind::Parameter || at("(", 1))) {
        take();
        hint.keyLimit.offset = hint.keyLimit.count;
        hint.keyLimit.count = limitExpression();
        hint.keyLimit.syntax = LimitSyntax::CommaLimit;
      }
    }
    hint.origin.end = previous().range.end;
    hints.indexes.push_back(std::move(hint));
  } while (eat(","));
  hints.origin.end = previous().range.end;
}

ExprId CubridParser::limitExpression(int precedence, std::size_t nesting) {
  if (depth_ + nesting >= context_.options.limits.nesting)
    fail("CUBRID limit expression nesting exceeds the analysis limit", DiagnosticCode::ResourceLimit);
  const auto begin = current().range.begin;
  ExprId left;
  if (eat("(")) {
    left = limitExpression(0, nesting + 1);
    expect(")");
  } else {
    if (nameToken()) fail("CUBRID SQL limits cannot reference column names", DiagnosticCode::InvalidQueryShape);
    left = Parser::limitValue();
  }
  while (true) {
    const auto next = at("+") || at("-") ? 1 : at("*") || at("/") ? 2 : 0;
    if (!next || next < precedence) break;
    const auto operation = take();
    const auto right = limitExpression(next + 1, nesting + 1);
    left = node(ExprKind::Binary, {begin, previous().range.end}, operation.value, {}, {left, right});
  }
  return left;
}

void CubridParser::limitClause(RowLimit &limit, bool allowOffset) {
  if (!eat("LIMIT")) return;
  CstSpanGuard limGuard(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
  limit.count = limitExpression();
  limit.syntax = LimitSyntax::LimitOffset;
  if (!allowOffset) return;
  if (eat(",")) {
    limit.offset = limit.count;
    limit.count = limitExpression();
    limit.syntax = LimitSyntax::CommaLimit;
  } else if (eat("OFFSET")) {
    limit.offset = limitExpression();
  }
}

void CubridParser::orderFilter(ModelStatement &statement) {
  if (statement.orderBy.empty() || !at("FOR") || at("UPDATE", 1)) return;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
  expect("FOR");
  statement.mutExt().cubridOrderFilter = expression();
  requireScalar(statement.ext().cubridOrderFilter);
}

void CubridParser::queryTail(ModelStatement &query) {
  orderFilter(query);
  RowLimit lim;
  limitClause(lim, true);
  if (lim.syntax != LimitSyntax::None) {
    query.limit = lim.count;
    query.offset = lim.offset;
    query.limitSyntax = lim.syntax;
    query.limitWithTies = lim.withTies;
    query.limitUnit = lim.unit;
    query.rowNumberRange = lim.rowNumberRange;
  }
  Parser::lockingRead(query);
}

void CubridParser::writeStatementTail(ModelStatement &statement) {
  if (statement.kind != StatementKind::Update && statement.kind != StatementKind::Delete) return;
  indexHints(statement);
  if (statement.kind == StatementKind::Update) {
    orderBy(statement);
    orderFilter(statement);
  }
  RowLimit lim;
  limitClause(lim, false);
  if (lim.syntax != LimitSyntax::None) {
    statement.limit = lim.count;
    statement.offset = lim.offset;
    statement.limitSyntax = lim.syntax;
    statement.limitWithTies = lim.withTies;
    statement.limitUnit = lim.unit;
    statement.rowNumberRange = lim.rowNumberRange;
  }
}

void CubridParser::lockingRead(ModelStatement &query) {
  if (!eat("FOR")) return;
  ModelRowLock lock;
  lock.origin.begin = previous().range.begin;
  expect("UPDATE");
  if (eat("OF")) {
    do {
      if (lock.targets.size() >= context_.options.limits.columnsPerQuery)
        fail("CUBRID lock target count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      lock.targets.push_back(canon(referencedName(NameCompletionKind::Relation)));
    } while (eat(","));
  }
  lock.origin.end = previous().range.end;
  query.rowLocks.push_back(std::move(lock));
}

bool CubridParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (!at("(") || type.name.size() != 1 || type.isQuoted(0)) return false;
  const auto kind = collectionKind(asciiUpper(type.name.front()));
  if (!kind) return false;
  collectionType(type, *kind);
  return true;
}

void CubridParser::applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || type.isQuoted(0) || type.structured) return;
  const auto kind = collectionKind(asciiUpper(type.name.front()));
  if (!kind) return;
  collectionType(type, *kind);
  type.origin.end = previous().range.end;
}

void CubridParser::collectionType(BasicTypeSpec<std::vector<std::string>> &type, StructuredTypeKind kind) {
  CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("CUBRID collection nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;

  using Type = BasicTypeSpec<std::vector<std::string>>;
  auto domains = std::make_shared<Type::Structured>();
  domains->kind = kind;
  eat("OF");
  // When an element domain follows a chain of prefixes, CUBRID uses the
  // outer collection and the written domain. A final bare collection is itself a domain.
  std::optional<Type> finalCollection;
  while (current().kind == TokenKind::Word) {
    const auto nextKind = collectionKind(asciiUpper(current().value));
    if (!nextKind) break;
    const auto prefix = take();
    eat("OF");
    auto next = std::make_shared<Type::Structured>();
    next->kind = *nextKind;
    finalCollection.emplace();
    pushTypeName(*finalCollection, context_.dialect, prefix.value, false);
    finalCollection->structured = std::move(next);
    finalCollection->origin = {prefix.range.begin, previous().range.end};
  }
  const bool parenthesized = eat("(");
  const bool unparenthesizedDomain = nameToken() && !at("DEFAULT") && !at("COMMENT") && !at("CONSTRAINT") &&
      !at("UNIQUE") && !at("CHECK") && !at("PRIMARY") && !at("REFERENCES") && !at("AUTO_INCREMENT") &&
      !at("GENERATED") && !at("AFTER") && !at("FIRST");
  if ((parenthesized && !at(")")) || (!parenthesized && unparenthesizedDomain)) {
    do {
      if (domains->fields.size() >= context_.options.limits.columnsPerQuery)
        fail("CUBRID collection domain count exceeds the column limit", DiagnosticCode::ResourceLimit);
      auto field = typeSpec();
      if (field.structured && isCubridCollection(field.structured->kind) && !field.structured->fields.empty()) {
        context_.report(DiagnosticCode::InvalidQueryShape, field.origin,
                        "a CUBRID collection element domain cannot declare nested element domains");
        throw ParseFailure{};
      }
      domains->fields.push_back(std::move(field));
    } while (parenthesized && eat(","));
  } else if (!parenthesized && finalCollection) {
    domains->fields.push_back(std::move(*finalCollection));
  }
  if (parenthesized) expect(")");
  type.structured = std::move(domains);
}

ExprId CubridParser::dialectPredicate(ExprId left, int minimum) {
  const bool negated = at("NOT") && at("IN", 1);
  const bool membership = (at("IN") && !at("(", 1)) || (negated && !at("(", 2));
  const auto power = Parser::precedence(membership ? "IN" : "=");
  if (minimum > power) return 0;
  std::string keyword;
  if (membership) {
    if (negated) take();
    expect("IN");
    keyword = negated ? "NOT IN" : "IN";
  } else {
    for (const auto *op : {"SETEQ", "SETNEQ", "SUBSET", "SUBSETEQ", "SUPERSET", "SUPERSETEQ"})
      if (eat(op)) {
        keyword = op;
        break;
      }
    if (keyword.empty()) return 0;
  }
  const auto begin = astExpr(left).origin.begin;
  const auto right = expression(power + 1);
  requireScalar(right);
  if (cstRecorder_ && previous().range.end > begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::CubridCollectionPredicateExpr, {begin, previous().range.end});
  return node(ExprKind::CubridCollectionPredicate, {begin, previous().range.end},
               std::move(keyword), {}, {left, right});
}

ExprId CubridParser::specializedValue() {
  const auto begin = current().range.begin;
  const auto keyword = current().kind == TokenKind::Word ? asciiUpper(current().value) : std::string{};
  const bool named = keyword == "SET" || keyword == "MULTISET" || keyword == "LIST" || keyword == "SEQUENCE";
  if (named && at("OF", 1)) {
    take();
    fail("CUBRID collection constructors use brace literals or parenthesized queries");
  }
  if (at("{") || (named && (at("{", 1) || at("(", 1)))) {
    if (named) take();
    auto result = makeExpr(ExprKind::CubridCollection, {begin, begin}, named ? keyword : std::string{}, {}, {});
    if (eat("(")) {
      if (!queryAhead()) fail("CUBRID collection query constructors require SELECT or VALUES");
      result.query = nestedQuery();
      expect(")");
    } else {
      expect("{");
      if (!at("}"))
        do {
          if (at("}")) fail("expected a collection element after ','");
          const auto element = expression();
          requireScalar(element);
          result.operands.push_back(element);
        } while (eat(","));
      expect("}");
    }
    result.origin.end = previous().range.end;
    if (cstRecorder_ && result.origin.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::CubridCollectionExpr, result.origin);
    return node(std::move(result));
  }
  if (at("ROWNUM") && !at("(", 1) && !at(".", 1)) {
    const auto token = take();
    return node(ExprKind::Call, token.range, "KEYWORD", {{"ROWNUM", false, token.range}}, {});
  }
  const auto member = [&](std::size_t position) -> std::string_view {
    if (cursor_ + position >= tokens_.size()) return {};
    const auto &token = tokens_[cursor_ + position];
    if (token.kind != TokenKind::Word && token.kind != TokenKind::Identifier) return {};
    const auto keyword = asciiUpper(token.value);
    if (keyword == "NEXT_VALUE" || keyword == "NEXTVAL") return "NEXT";
    if (keyword == "CURRENT_VALUE" || keyword == "CURRVAL") return "CURRENT";
    return {};
  };
  const auto function = at("(", 1) && (at("SERIAL_NEXT_VALUE") || at("SERIAL_CURRENT_VALUE"));
  QualifiedName name;
  std::vector<ExprId> args;
  std::string_view operation;
  if (function) {
    operation = at("SERIAL_NEXT_VALUE") ? "NEXT" : "CURRENT";
    take();
    expect("(");
    name = referencedName(NameCompletionKind::Sequence);
    if (operation == "NEXT" && eat(",")) {
      args.push_back(expression());
      requireScalar(args.back());
    }
    expect(")");
  } else if (nameToken() && at(".", 1)) {
    const auto qualified = at(".", 3);
    const std::size_t suffix = qualified ? 4 : 2;
    operation = member(suffix);
    if (operation.empty()) return 0;
    name.push_back(namePart());
    expect(".");
    if (qualified) {
      name.push_back(namePart(true));
      expect(".");
    }
    take(); // The lookahead identified the native member.
  } else {
    return 0;
  }
  if (name.size() > 2) fail("CUBRID SERIAL accepts at most one schema qualifier");
  if (cstRecorder_ && previous().range.end > begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::SequenceValueExpr, {begin, previous().range.end});
  return node(ExprKind::SequenceValue, {begin, previous().range.end}, std::string(operation),
               std::move(name), std::move(args));
}

} // namespace quesail::sql::compiler
