// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "conversion_internal.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <set>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {

std::string asciiLower(std::string_view text) {
  std::string out(text);
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::optional<long long> parseIntegerLiteral(std::string_view value) {
  long long result = 0;
  const auto parsed =
      std::from_chars(value.data(), value.data() + value.size(), result);
  if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
    return result;
  }
  return std::nullopt;
}

bool isPermittedAgentExpression(const ModelExpression &expr,
                                bool allowPgCatalogQualifier) {
  using Kind = ModelExprKind;
  switch (expr.kind) {
  case Kind::Name:
  case Kind::Number:
  case Kind::String:
  case Kind::Null:
  case Kind::Boolean:
  case Kind::Star:
  case Kind::Unary:
  case Kind::Binary:
  case Kind::Between:
  case Kind::In:
  case Kind::IsNull:
  case Kind::Case:
  case Kind::Window:
  case Kind::AggregateFilter:
  case Kind::Interval:
  case Kind::Extract:
  case Kind::TruthTest:
  case Kind::LikeEscape:
    return !expr.query;
  case Kind::Call: {
    const auto nodeSize = expr.name.size();
    const bool backQuoted = !expr.nameQuoted.empty() && expr.nameQuoted.back();
    if (nodeSize == 0 || nodeSize > 2 ||
        (nodeSize == 2 &&
         (!allowPgCatalogQualifier || asciiLower(expr.name.front()) != "pg_catalog")) ||
        backQuoted) {
      return false;
    }
    static const std::unordered_set<std::string> kAllowedFunctions = {
        "count",      "sum",       "avg",        "min",        "max",
        "date",       "date_trunc","date_part",  "current_date",
        "current_timestamp",       "now",        "abs",        "lower",
        "upper",      "length",    "char_length","coalesce",   "concat",
        "round",      "nullif",    "greatest",   "least",      "substring",
        "left",       "right",     "row_number", "rank",       "dense_rank",
        "lag",        "lead",      "trim",       "day",        "month",
        "year",       "date_format","date_add",  "date_sub",   "datediff",
        "stddev",     "variance"};
    return kAllowedFunctions.count(asciiLower(expr.name.back())) != 0;
  }
  case Kind::Cast:
  case Kind::TypedLiteral: {
    if (!expr.castType || expr.castType->name.empty() ||
        expr.castType->name.size() > 2 || expr.castType->arrayDimensions ||
        expr.castType->structured) {
      return false;
    }
    const auto &type = expr.castType->name;
    if (type.size() == 2 && type.front() != "pg_catalog") {
      return false;
    }
    const auto value = asciiLower(type.back());
    static const std::unordered_set<std::string> kAllowedTypes = {
        "date",       "timestamp", "timestamptz","time",       "numeric",
        "decimal",    "int",       "integer",    "smallint",   "bigint",
        "float",      "real",      "double precision",         "text",
        "varchar",    "character varying",       "char",       "signed",
        "unsigned",   "boolean",   "bool",       "interval"};
    return kAllowedTypes.count(value) != 0;
  }
  default:
    return false;
  }
}

std::optional<bool> evalConstantTruthImpl(const ASTContext &ast,
                                          ExprId id,
                                          bool allowNumericTruth,
                                          bool allowBooleanLiteral,
                                          int depth = 0) {
  if (!id || depth >= 32) return std::nullopt;
  const auto &e = ast.expression(id);
  using E = ExprKind;
  if (e.kind == E::Boolean && allowBooleanLiteral) return e.value == "TRUE";
  if (e.kind == E::Number && allowNumericTruth) {
    if (const auto value = parseIntegerLiteral(e.value)) return *value != 0;
  }
  if (e.kind == E::Unary && e.value == "NOT" && e.operands.size() == 1) {
    if (const auto a = evalConstantTruthImpl(ast, e.operands.front(),
                                             allowNumericTruth,
                                             allowBooleanLiteral, depth + 1)) {
      return !*a;
    }
  }
  if (e.kind != E::Binary || e.operands.size() != 2) return std::nullopt;
  if (e.value == "AND" || e.value == "OR") {
    const auto a = evalConstantTruthImpl(ast, e.operands[0], allowNumericTruth,
                                         allowBooleanLiteral, depth + 1);
    const auto b = evalConstantTruthImpl(ast, e.operands[1], allowNumericTruth,
                                         allowBooleanLiteral, depth + 1);
    const bool absorbing = (e.value == "OR");
    if (a == absorbing || b == absorbing) return absorbing;
    if (a && b) return !absorbing;
    return std::nullopt;
  }
  const auto &left = ast.expression(e.operands[0]);
  const auto &right = ast.expression(e.operands[1]);
  if (left.kind != E::Number || right.kind != E::Number) return std::nullopt;
  const auto a = parseIntegerLiteral(left.value);
  const auto b = parseIntegerLiteral(right.value);
  if (!a || !b) return std::nullopt;
  if (e.value == "=") return *a == *b;
  if (e.value == "!=" || e.value == "<>") return *a != *b;
  if (e.value == "<") return *a < *b;
  if (e.value == "<=") return *a <= *b;
  if (e.value == ">") return *a > *b;
  if (e.value == ">=") return *a >= *b;
  return std::nullopt;
}

bool isPreviewablePredicateImpl(const ASTContext &ast,
                                ExprId id,
                                int &budget,
                                int depth = 0) {
  if (!id || depth >= 48 || --budget < 0) return false;
  const auto &e = ast.expression(id);
  if (e.query) return false;
  using E = ExprKind;
  switch (e.kind) {
  case E::Name:
  case E::Boolean:
  case E::Null:
  case E::Number:
  case E::String:
  case E::Parameter:
  case E::TypedLiteral:
  case E::Between:
  case E::In:
  case E::IsNull:
  case E::TruthTest:
  case E::Unary:
  case E::Binary:
  case E::LikeEscape:
    return std::all_of(e.operands.begin(), e.operands.end(), [&](ExprId child) {
      return isPreviewablePredicateImpl(ast, child, budget, depth + 1);
    });
  default:
    return false;
  }
}

} // namespace

bool validateAgentSelectExpressions(const Compilation &program,
                                    bool allowPgCatalogQualifier) {
  std::size_t exprCount = 0;
  for (const auto &query : program.model.queries) {
    for (std::size_t id = 1; id < query.expressions.size(); ++id) {
      if (++exprCount > 1200) return false;
      if (!isPermittedAgentExpression(query.expressions[id], allowPgCatalogQualifier)) {
        return false;
      }
    }
  }
  return true;
}

std::optional<std::vector<AgentSelectTableRef>> extractAgentSelectTables(
    const Compilation &program, std::string_view defaultSchema) {
  if (program.model.roots.empty()) return std::nullopt;
  const auto &statement = program.model.at(program.model.roots.front() - 1);
  std::vector<AgentSelectTableRef> tables;
  tables.reserve(statement.tables.size());
  for (const auto &source : statement.tables) {
    if (source.name.empty() || source.name.size() > 2 || source.query ||
        source.postgresTableFunction ||
        source.inheritance != TableInheritance::Default ||
        !source.indexHints.empty() || source.sampling) {
      return std::nullopt;
    }
    const std::string schema =
        source.name.size() == 2 ? source.name.front()
                                : std::string(defaultSchema);
    const std::string table = source.name.back();
    const SourceRange range = source.sourceNameOrigin;
    if (schema.empty() || table.empty() || range.begin >= range.end) {
      return std::nullopt;
    }
    tables.push_back({schema, table, range});
  }
  return tables;
}

std::optional<bool> evaluateConstantWhereTruth(const Compilation &parsed,
                                               const SelectStatement &stmt,
                                               bool allowNumericTruth,
                                               bool allowBooleanLiteral) {
  if (!stmt.where) return std::nullopt;
  return evalConstantTruthImpl(parsed.ast, stmt.where, allowNumericTruth,
                               allowBooleanLiteral);
}

bool isPreviewableWherePredicate(const Compilation &parsed,
                                 const SelectStatement &stmt,
                                 int maxBudget) {
  if (!stmt.where) return true;
  int budget = maxBudget;
  return isPreviewablePredicateImpl(parsed.ast, stmt.where, budget);
}

std::optional<long long> extractLimitCountLiteral(const Compilation &parsed,
                                                  const SelectStatement &stmt) {
  if (!stmt.limit.count) return std::nullopt;
  const auto &limit = parsed.ast.expression(stmt.limit.count);
  if (limit.kind != ExprKind::Number) return std::nullopt;
  return parseIntegerLiteral(limit.value);
}

std::optional<SourceRange> extractWhereRange(const Compilation &parsed,
                                             const SelectStatement &stmt) {
  if (!stmt.where) return std::nullopt;
  return parsed.ast.expression(stmt.where).range;
}

std::optional<ExecuteImmediateLiteral> extractExecuteImmediateLiteral(
    const Compilation &owner, const SelectStatement &outer) {
  if (!outer.prepared ||
      outer.prepared->action != PreparedAction::ExecuteImmediate) {
    return std::nullopt;
  }
  const auto &literal = owner.ast.expression(outer.prepared->source);
  return ExecuteImmediateLiteral{literal.value, literal.range};
}

namespace {

std::optional<bool> evalModelConstantTruthImpl(const ModelStatement &stmt,
                                               ExprId id,
                                               bool allowNumericTruth,
                                               bool allowBooleanLiteral,
                                               int depth = 0) {
  if (!id || id >= stmt.expressions.size() || depth >= 32) return std::nullopt;
  const auto &e = stmt.expressions[id];
  using E = ModelExprKind;
  if (e.kind == E::Boolean && allowBooleanLiteral) return e.value == "TRUE" || e.value == "true";
  if (e.kind == E::Number && allowNumericTruth) {
    if (const auto value = parseIntegerLiteral(e.value)) return *value != 0;
  }
  if (e.kind == E::Unary && e.value == "NOT" && e.operands.size() == 1) {
    if (const auto a = evalModelConstantTruthImpl(stmt, e.operands.front(),
                                                  allowNumericTruth,
                                                  allowBooleanLiteral, depth + 1)) {
      return !*a;
    }
  }
  if (e.kind != E::Binary || e.operands.size() != 2) return std::nullopt;
  const auto lId = e.operands[0], rId = e.operands[1];
  if (lId >= stmt.expressions.size() || rId >= stmt.expressions.size()) return std::nullopt;
  if (e.value == "AND" || e.value == "OR") {
    const auto a = evalModelConstantTruthImpl(stmt, lId, allowNumericTruth, allowBooleanLiteral, depth + 1);
    const auto b = evalModelConstantTruthImpl(stmt, rId, allowNumericTruth, allowBooleanLiteral, depth + 1);
    if (e.value == "AND") {
      if (a == false || b == false) return false;
      if (a == true && b == true) return true;
      return std::nullopt;
    }
    if (a == true || b == true) return true;
    if (a == false && b == false) return false;
    return std::nullopt;
  }
  const auto &left = stmt.expressions[lId];
  const auto &right = stmt.expressions[rId];
  if (left.kind != E::Number || right.kind != E::Number) return std::nullopt;
  const auto a = parseIntegerLiteral(left.value);
  const auto b = parseIntegerLiteral(right.value);
  if (!a || !b) return std::nullopt;
  if (e.value == "=") return *a == *b;
  if (e.value == "!=" || e.value == "<>") return *a != *b;
  if (e.value == "<") return *a < *b;
  if (e.value == "<=") return *a <= *b;
  if (e.value == ">") return *a > *b;
  if (e.value == ">=") return *a >= *b;
  return std::nullopt;
}

bool isModelPreviewablePredicateImpl(const ModelStatement &stmt,
                                     ExprId id,
                                     int &budget,
                                     int depth = 0) {
  if (!id || id >= stmt.expressions.size() || depth >= 48 || --budget < 0) return false;
  const auto &e = stmt.expressions[id];
  if (e.query) return false;
  using E = ModelExprKind;
  switch (e.kind) {
  case E::Name:
  case E::Boolean:
  case E::Null:
  case E::Number:
  case E::String:
  case E::Parameter:
  case E::TypedLiteral:
  case E::Between:
  case E::In:
  case E::IsNull:
  case E::TruthTest:
  case E::Unary:
  case E::Binary:
  case E::LikeEscape:
    return std::all_of(e.operands.begin(), e.operands.end(), [&](ExprId child) {
      return isModelPreviewablePredicateImpl(stmt, child, budget, depth + 1);
    });
  default:
    return false;
  }
}

} // namespace

std::optional<bool> evaluateConstantWhereTruth(const ModelStatement &stmt,
                                               bool allowNumericTruth,
                                               bool allowBooleanLiteral) {
  if (!stmt.where) return std::nullopt;
  return evalModelConstantTruthImpl(stmt, stmt.where, allowNumericTruth, allowBooleanLiteral);
}

bool isPreviewableWherePredicate(const ModelStatement &stmt, int maxBudget) {
  if (!stmt.where) return true;
  int budget = maxBudget;
  return isModelPreviewablePredicateImpl(stmt, stmt.where, budget);
}

std::optional<long long> extractLimitCountLiteral(const ModelStatement &stmt) {
  if (!stmt.limit || stmt.limit >= stmt.expressions.size()) return std::nullopt;
  const auto &limit = stmt.expressions[stmt.limit];
  if (limit.kind != ModelExprKind::Number) return std::nullopt;
  return parseIntegerLiteral(limit.value);
}

std::optional<SourceRange> extractWhereRange(const ModelStatement &stmt) {
  if (!stmt.where || stmt.where >= stmt.expressions.size()) return std::nullopt;
  return stmt.expressions[stmt.where].origin;
}

std::optional<ExecuteImmediateLiteral> extractExecuteImmediateLiteral(
    const ModelStatement &outer) {
  if (!outer.prepared ||
      outer.prepared->action != PreparedAction::ExecuteImmediate ||
      !outer.prepared->source ||
      outer.prepared->source >= outer.expressions.size()) {
    return std::nullopt;
  }
  const auto &literal = outer.expressions[outer.prepared->source];
  return ExecuteImmediateLiteral{literal.value, literal.origin};
}

std::vector<SourceRange> extractSqlServerBatchSqlRanges(
    const RoutineCompilation &batch) {
  std::vector<SourceRange> ranges;
  for (const auto &node : batch.ast.nodes) {
    if (node.kind != ProceduralKind::Sql ||
        node.expression.begin >= node.expression.end) {
      continue;
    }
    ranges.push_back(node.expression);
  }
  return ranges;
}

std::vector<std::string> canonicalQualifiedParts(const Compilation &parsed,
                                                 const QualifiedName &name) {
  std::vector<std::string> parts;
  parts.reserve(name.size());
  for (const auto &part : name) {
    parts.push_back(canonicalIdentifier(
        parsed.dialect, parsed.ast.identifier(part.identifier), part.quoted));
  }
  return parts;
}

bool allQueryTableNamesMatch(
    const Compilation &parsed,
    const std::function<bool(const QualifiedName &)> &predicate) {
  const auto check = [&predicate](const SelectStatement &query) {
    for (const auto &source : query.tables) {
      if (!predicate(source.name)) return false;
    }
    for (const auto &target : query.deleteTargets) {
      if (!predicate(target)) return false;
    }
    return !query.target || predicate(query.target->name);
  };
  for (const auto &statement : parsed.statements) {
    if (!check(statement)) return false;
  }
  for (std::size_t id = 1; id <= parsed.ast.queryCount(); ++id) {
    if (!check(parsed.ast.query(QueryId(id)))) return false;
  }
  return true;
}

bool sequenceOptionsAreNumericLiterals(const Compilation &parsed,
                                       const DdlSyntax &ddl) {
  for (const auto &[option, value] : ddl.sequenceOptions) {
    (void)option;
    if (!value) continue;
    const auto &expression = parsed.ast.expression(value);
    const bool signedNumber =
        expression.kind == ExprKind::Unary &&
        (expression.value == "+" || expression.value == "-") &&
        expression.operands.size() == 1 &&
        parsed.ast.expression(expression.operands.front()).kind ==
            ExprKind::Number;
    if (expression.kind != ExprKind::Number && !signedNumber) return false;
  }
  return true;
}

const SelectStatement *findNestedQuery(const Compilation &parsed, QueryId id) {
  if (!id || id > parsed.ast.queryCount()) return nullptr;
  return &parsed.ast.query(id);
}

RoutineSummary inspectRoutineSummary(const RoutineCompilation &routine) {
  RoutineSummary summary;
  summary.name = routine.ast.name;
  if (routine.ast.mySqlTrigger) {
    summary.mySqlTriggerTarget = routine.ast.mySqlTrigger->header.target;
  }
  if (routine.ast.mysqlEvent) {
    summary.mySqlEventRenameTo = routine.ast.mysqlEvent->renameTo;
  }
  if (routine.ast.damengTrigger) {
    summary.damengTriggerRelation = routine.ast.damengTrigger->relation;
  }
  summary.isAnonymousBlock = routine.ast.anonymousBlock;
  summary.isAlterAction = (routine.ast.action == RoutineDefinitionAction::Alter);
  summary.hasDefiner = routine.ast.definer.has_value();
  summary.isSecurityDefiner = routine.ast.securityDefiner;
  summary.isServerScopedSqlServerTrigger =
      (routine.ast.sqlServerTrigger &&
       routine.ast.sqlServerTrigger->scope == SqlServerTriggerScope::Server);
  summary.isEdbSpl = routine.ast.edbSpl;
  summary.isFirebirdModule = routine.ast.firebirdModule.has_value();
  summary.isDamengTrigger = routine.ast.damengTrigger.has_value();
  summary.isFunction = routine.ast.function;
  summary.isSqlServerSchemaBound = routine.ast.sqlServerSchemaBinding.has_value();
  summary.isMySqlEvent = routine.ast.mysqlEvent.has_value();
  summary.isPlPgSqlBody = (routine.ast.postgresBody == PostgresRoutineBody::PlPgSql);
  summary.hasFirebirdOutputs =
      (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty());
  summary.isFirebirdRelationTrigger =
      (routine.ast.firebirdModule && routine.ast.firebirdModule->trigger &&
       !routine.ast.firebirdModule->trigger->databaseEvent);
  summary.hasMultipleCursors = (routine.ast.cursors.size() > 1);
  if (routine.ast.sqlServerTrigger) {
    summary.hasSqlServerTriggerEvents = !routine.ast.sqlServerTrigger->events.empty();
    summary.sqlServerTriggerSubjectTable = routine.ast.sqlServerTrigger->subjectTable;
  }
  return summary;
}

const char *routineKindLabel(const RoutineCompilation &routine,
                             bool sqlServerControl,
                             bool isPostgresDialect) {
  if (sqlServerControl) return "T-SQL BATCH";
  if (routine.ast.oraclePackageBody) return "PACKAGE BODY";
  if (routine.ast.anonymousBlock) {
    if (routine.ast.firebirdModule) return "EXECUTE BLOCK";
    return isPostgresDialect ? "DO" : "PL/SQL BLOCK";
  }
  if (routine.ast.mySqlTrigger || routine.ast.sqlServerTrigger) return "TRIGGER";
  if (routine.ast.mysqlEvent) return "EVENT";
  return routine.ast.function ? "FUNCTION" : "PROCEDURE";
}

std::optional<FirebirdInputParameterInfo> findFirebirdExecuteBlockInput(
    const RoutineCompilation &block,
    std::size_t markerBegin,
    Dialect parserDialect) {
  if (!block.ast.firebirdModule) return std::nullopt;
  const auto &ranges = block.ast.firebirdModule->inputMarkers;
  const auto found = std::lower_bound(
      ranges.begin(), ranges.end(), markerBegin,
      [](const auto &range, std::size_t offset) { return range.begin < offset; });
  const std::size_t ordinal = static_cast<std::size_t>(found - ranges.begin());
  if (found == ranges.end() || found->begin != markerBegin ||
      ordinal >= block.ast.parameters.size()) {
    return std::nullopt;
  }
  const auto &input = block.ast.symbols[block.ast.parameters[ordinal]];
  const auto type = resolveDeclaredType(input.type, parserDialect, TypeUse::Signature).type;
  return FirebirdInputParameterInfo{input.name, type};
}

std::vector<RoutineParameterSummary> extractRoutineParameters(
    const RoutineCompilation &parsed) {
  std::vector<RoutineParameterSummary> result;
  result.reserve(parsed.ast.parameters.size());
  for (const auto id : parsed.ast.parameters) {
    const auto &symbol = parsed.ast.symbols.at(id);
    result.push_back(
        {symbol.name, symbol.initializer.end > symbol.initializer.begin});
  }
  return result;
}

std::size_t extractRoutineScriptEnd(const RoutineCompilation &rc) {
  return rc.ast.scriptEnd();
}

std::vector<RoutineEmbeddedSqlNode> extractRoutineEmbeddedSqlNodes(
    const RoutineCompilation &rc) {
  std::vector<RoutineEmbeddedSqlNode> out;
  for (const auto &node : rc.ast.nodes) {
    if ((node.kind != ProceduralKind::Sql &&
         node.kind != ProceduralKind::QueryForSource &&
         node.kind != ProceduralKind::ReturnQuery) ||
        node.expression.end <= node.expression.begin) {
      continue;
    }
    RoutineEmbeddedSqlNode entry;
    entry.expression = node.expression;
    if (node.selectInto) {
      entry.intoRange = node.selectInto->origin;
    } else if (node.firebirdReturningInto) {
      entry.intoRange = node.firebirdReturningInto->origin;
    }
    out.push_back(entry);
  }
  return out;
}

bool routineHasSymbols(const RoutineCompilation &rc) {
  return !rc.ast.symbols.empty();
}

RoutineVisibleScopeResult extractRoutineVisibleSymbolsAt(
    const RoutineCompilation &rc,
    std::size_t cursorByte,
    std::string_view sentinelName) {
  RoutineVisibleScopeResult result;
  if (rc.ast.scopes.empty() && rc.ast.symbols.empty()) return result;
  result.insideRoutine = true;

  ProceduralScopeId activeScope = 0;
  for (const auto &s : rc.ast.scopes) {
    if (s.id && s.origin.begin <= cursorByte &&
        (s.origin.end <= s.origin.begin || s.origin.end >= cursorByte) &&
        (!activeScope ||
         s.origin.begin >= rc.ast.scopes[activeScope].origin.begin)) {
      activeScope = s.id;
    }
  }
  std::set<ProceduralScopeId> ancestorScopes;
  for (auto sid = activeScope; sid; sid = rc.ast.scopes[sid].parent) {
    ancestorScopes.insert(sid);
  }
  for (const auto &sym : rc.ast.symbols) {
    if (sym.name.empty() || sym.name == sentinelName) continue;
    if (activeScope ? !ancestorScopes.count(sym.scope)
                    : sym.kind == SymbolKind::ExceptionStatus) {
      continue;
    }
    if (sym.origin.begin > cursorByte &&
        sym.kind != SymbolKind::Parameter &&
        sym.kind != SymbolKind::OutputParameter &&
        sym.kind != SymbolKind::Implicit) {
      continue;
    }
    RoutineVisibleSymbol entry;
    entry.name = sym.name;
    entry.origin = sym.origin;
    entry.typeSpec = sym.type;
    entry.isParameter = (sym.kind == SymbolKind::Parameter ||
                         sym.kind == SymbolKind::OutputParameter ||
                         sym.kind == SymbolKind::CursorParameter);
    entry.isImplicit = (sym.kind == SymbolKind::Implicit);
    entry.isCursor = sym.typeCursor;
    result.symbols.push_back(std::move(entry));
  }
  for (const auto &cur : rc.ast.cursors) {
    if (cur.name.empty() || cur.origin.begin > cursorByte) continue;
    RoutineVisibleSymbol entry;
    entry.name = cur.name;
    entry.origin = cur.origin;
    entry.isCursor = true;
    entry.isCursorDecl = true;
    result.symbols.push_back(std::move(entry));
  }
  return result;
}

std::string canonicalAstNamePart(const Compilation &comp, const NamePart &part) {
  return canonicalIdentifier(comp.dialect, comp.ast.identifier(part.identifier),
                             part.quoted);
}

RecoveredProjectionInfo inspectRecoveredProjection(const Compilation &comp,
                                                   const SelectStatement &sel,
                                                   std::size_t projIndex) {
  RecoveredProjectionInfo info;
  if (projIndex >= sel.projections.size()) return info;
  const auto &proj = sel.projections[projIndex];
  if (proj.alias) {
    info.canonicalName = canonicalAstNamePart(comp, *proj.alias);
  } else if (proj.expression > 0 && proj.expression <= comp.ast.size()) {
    const auto &ex = comp.ast.expression(proj.expression);
    if (ex.kind == ExprKind::Name && !ex.name.empty()) {
      info.canonicalName = canonicalAstNamePart(comp, ex.name.back());
    }
  }
  if (proj.expression > 0 && proj.expression <= comp.ast.size()) {
    info.declarationRange = comp.ast.expression(proj.expression).range;
  }
  return info;
}

bool isOracleCursorAttributeOwnerVisible(
    const RoutineCompilation &routine,
    std::uint32_t startScope,
    std::string_view ownerName,
    std::size_t cursorByte,
    std::size_t replacementBegin,
    const std::function<void()> &onStep,
    const std::function<bool(const ProceduralSymbol &, std::size_t)> &isSymbolVisible,
    const std::function<bool(const ProceduralSymbol &)> &isRefcursor) {
  bool visible = (ownerName == "SQL");
  for (auto scope = startScope; scope && !visible;
       scope = routine.ast.scopes[scope].parent) {
    bool shadowed = false;
    for (auto id : routine.ast.scopes[scope].symbols) {
      if (onStep) onStep();
      const auto &symbol = routine.ast.symbols[id];
      if (symbol.name == ownerName && isSymbolVisible(symbol, cursorByte)) {
        visible = isRefcursor(symbol);
        shadowed = true;
        break;
      }
    }
    if (shadowed) break;
    for (auto id : routine.ast.scopes[scope].cursors) {
      if (onStep) onStep();
      const auto &cur = routine.ast.cursors[id];
      if (cur.name == ownerName && cur.origin.end <= replacementBegin) {
        visible = true;
        break;
      }
    }
  }
  return visible;
}

const SelectStatement *findInnermostAstQueryAt(
    const Compilation &compiled,
    std::size_t at,
    const SelectStatement *initialBest,
    const std::function<void()> &onStep) {
  const auto spanSize = [](const SelectStatement &q) {
    return q.range.end >= q.range.begin ? q.range.end - q.range.begin
                                        : std::size_t(-1);
  };
  const SelectStatement *target = initialBest;
  for (QueryId id = 1; id <= compiled.ast.queryCount(); ++id) {
    if (onStep) onStep();
    const auto &q = compiled.ast.query(id);
    if (q.range.begin <= at && at <= q.range.end &&
        (!q.tables.empty() || !q.ctes.empty())) {
      if (!target || spanSize(q) < spanSize(*target)) target = &q;
    }
  }
  return target;
}

std::vector<AstCteProjectionInfo> extractAstCteProjections(
    const Compilation &compiled,
    QueryId cteQueryId,
    std::vector<std::vector<std::string>> &outSourceTables) {
  std::vector<AstCteProjectionInfo> out;
  outSourceTables.clear();
  if (!cteQueryId || cteQueryId > compiled.ast.queryCount()) return out;
  const auto &cteQuery = compiled.ast.query(cteQueryId);
  for (const auto &src : cteQuery.tables) {
    std::vector<std::string> parts;
    parts.reserve(src.name.size());
    for (const auto &part : src.name) {
      parts.push_back(canonicalAstNamePart(compiled, part));
    }
    if (!parts.empty()) outSourceTables.push_back(std::move(parts));
  }
  for (const auto &proj : cteQuery.projections) {
    if (proj.alias) {
      out.push_back({false, canonicalAstNamePart(compiled, *proj.alias)});
      continue;
    }
    if (!proj.expression || proj.expression > compiled.ast.size()) continue;
    const auto &expr = compiled.ast.expression(proj.expression);
    if (expr.kind == ExprKind::Name && !expr.name.empty()) {
      out.push_back({false, canonicalAstNamePart(compiled, expr.name.back())});
    } else if (expr.kind == ExprKind::Star) {
      out.push_back({true, {}});
    }
  }
  return out;
}

std::optional<SourceRange> extractAstRelationConditionRange(
    const Compilation &compiled, const Relation &rel) {
  if (!rel.condition || rel.condition > compiled.ast.size()) return std::nullopt;
  return compiled.ast.expression(rel.condition).range;
}

void applyMySqlRoutineScopeForCompletion(const RoutineCompilation &routine,
                                         NameResolutionContext &names) {
  applyMySqlRoutineScope(routine.ast, names);
}

bool isRoutineLocalSymbolWritable(const RoutineCompilation &routine,
                                  std::uint32_t localSymbol,
                                  DialectProfile profile) {
  if (localSymbol >= routine.ast.symbols.size()) return false;
  return routineSymbolWritable(profile, routine.ast.symbols[localSymbol]);
}

bool isOffsetInsideMySqlEventSchedule(const RoutineCompilation &routine,
                                      std::size_t offset) {
  if (!routine.ast.mysqlEvent) return false;
  return std::any_of(routine.ast.nodes.begin(), routine.ast.nodes.end(),
                     [offset](const auto &node) {
                       return node.kind == ProceduralKind::EventScheduleExpression &&
                              node.expression.begin <= offset &&
                              offset < node.expression.end;
                     });
}

std::vector<RoutineDefinition> collectOracleLocalCallableSignatures(
    const RoutineCompilation &routine,
    std::uint32_t startScope,
    std::size_t cursorByte,
    const std::function<void()> &onStep) {
  std::vector<RoutineDefinition> out;
  forEachOracleLocalCallable(
      routine.ast, startScope, cursorByte,
      [&](auto kind, auto id, bool unqualified) {
        if (onStep) onStep();
        auto signature = kind == OracleLocalCallable::Subprogram
                             ? oracleLocalSignature(routine.ast, routine.ast.oracleSubprograms[id])
                             : kind == OracleLocalCallable::RecordConstructor
                                   ? oracleRecordSignature(routine.ast, id)
                                   : oracleCollectionSignature(routine.ast, id);
        signature.proceduralUnqualified = unqualified;
        out.push_back(std::move(signature));
      });
  return out;
}

MysqlDebugRoutinePlan extractMysqlDebugRoutinePlan(
    const RoutineCompilation &compiled,
    std::string_view source) {
  const auto &ast = compiled.ast;
  MysqlDebugRoutinePlan plan;
  plan.isTriggerOrEvent = ast.mySqlTrigger.has_value() || ast.mysqlEvent.has_value();
  plan.isFunction = ast.function;
  plan.resultTypeOrigin = ast.result.origin;
  plan.parameterOrigins.reserve(ast.parameters.size());
  for (const auto id : ast.parameters) {
    plan.parameterOrigins.push_back(ast.symbols.at(id).origin);
  }
  if (ast.body >= ast.nodes.size()) return plan;
  const auto &root = ast.nodes.at(ast.body);
  plan.rootBodyOrigin = root.origin;
  plan.rootScopeHasLabel = !ast.scopes.at(root.scope).label.empty();

  auto startsWithElseIf = [&](SourceRange range) {
    if (range.begin >= range.end || range.end > source.size()) return false;
    const auto slice = source.substr(range.begin, range.end - range.begin);
    if (slice.size() < 6) return false;
    const char *kw = "ELSEIF";
    for (std::size_t i = 0; i < 6; ++i) {
      if (static_cast<char>(std::toupper(static_cast<unsigned char>(slice[i]))) != kw[i]) {
        return false;
      }
    }
    return true;
  };

  auto collectVisibleVars = [&](ProceduralScopeId startScope, std::size_t originBegin) {
    std::vector<MysqlDebugCapturedVar> vars;
    for (auto scope = startScope; scope; scope = ast.scopes.at(scope).parent) {
      for (const auto id : ast.scopes.at(scope).symbols) {
        const auto &symbol = ast.symbols.at(id);
        const bool parameter = (symbol.kind == SymbolKind::Parameter ||
                                symbol.kind == SymbolKind::OutputParameter);
        if ((!parameter && symbol.kind != SymbolKind::Variable) ||
            symbol.origin.begin > originBegin) {
          continue;
        }
        vars.push_back({symbol.name, symbol.type.origin, parameter});
      }
    }
    return vars;
  };

  using PointKind = MysqlDebugStatementPoint::Kind;
  auto emitPoint = [&](PointKind kind, const ProceduralAstNode &node, bool withVars) {
    MysqlDebugStatementPoint pt;
    pt.kind = kind;
    pt.origin = node.origin;
    pt.expression = node.expression;
    if (withVars) pt.visibleVars = collectVisibleVars(node.scope, node.origin.begin);
    plan.statements.push_back(std::move(pt));
  };

  auto visit = [&](auto &self, std::uint32_t id, bool branch) -> void {
    const auto &node = ast.nodes.at(id);
    switch (node.kind) {
    case ProceduralKind::Block:
    case ProceduralKind::Declare:
    case ProceduralKind::CaseWhen:
      break;
    case ProceduralKind::If:
      if (!branch) emitPoint(PointKind::Normal, node, true);
      break;
    case ProceduralKind::Case:
    case ProceduralKind::While:
    case ProceduralKind::Repeat:
    case ProceduralKind::Loop:
    case ProceduralKind::Assign:
    case ProceduralKind::Exit:
    case ProceduralKind::Continue:
    case ProceduralKind::MySqlSignal:
      emitPoint(PointKind::Normal, node, true);
      break;
    case ProceduralKind::MySqlSetAssignments:
      if (std::any_of(node.children.begin(), node.children.end(), [&](auto child) {
            return ast.nodes.at(child).kind != ProceduralKind::Assign;
          })) {
        emitPoint(PointKind::RejectSessionVarSet, node, false);
        return;
      }
      emitPoint(PointKind::Normal, node, true);
      return;
    case ProceduralKind::Return:
      if (!ast.function || node.expression.end <= node.expression.begin) {
        emitPoint(PointKind::RejectInvalidReturn, node, false);
        return;
      }
      emitPoint(PointKind::Return, node, true);
      return;
    case ProceduralKind::Sql:
      emitPoint(PointKind::Sql, node, true);
      break;
    default:
      emitPoint(PointKind::RejectUnsupportedStmt, node, false);
      return;
    }
    for (const auto child : node.children) {
      if (node.kind != ProceduralKind::MySqlSignal) self(self, child, false);
    }
    for (const auto child : node.otherwise) {
      const auto &alt = ast.nodes.at(child);
      self(self, child,
           node.kind == ProceduralKind::If && alt.kind == ProceduralKind::If &&
               startsWithElseIf(alt.origin));
    }
  };

  visit(visit, ast.body, false);
  return plan;
}

RoutineBodyCacheInfo inspectRoutineBodyCacheInfo(const RoutineCompilation &compiled) {
  RoutineBodyCacheInfo info;
  if (compiled.ast.body == 0 || compiled.ast.nodes.empty()) return info;
  info.hasBody = true;
  if (!compiled.ast.oraclePackageBody || compiled.ast.oraclePackageBody->declarations.empty()) {
    return info;
  }
  const auto &decls = compiled.ast.oraclePackageBody->declarations;
  for (std::size_t i = 0; i < decls.size(); ++i) {
    if (const auto *m = std::get_if<OraclePackageMember>(&decls[i])) {
      if (m->body != 0) {
        info.oraclePackageMembers.push_back({i, m->origin});
      }
    }
  }
  return info;
}

namespace {

std::string inspectTypeSpelling(const BasicTypeSpec<std::vector<std::string>> &spec) {
  std::string out;
  for (std::size_t i = 0; i < spec.name.size(); ++i) {
    if (i > 0) out += '.';
    out += spec.name[i];
  }
  return out;
}

} // namespace

RoutineConversionHints inspectRoutineConversionHints(const RoutineCompilation &routine) {
  RoutineConversionHints h;
  const auto &ast = routine.ast;
  h.originEnd = ast.origin.end;
  h.scriptEnd = ast.scriptEnd();
  h.isSqlBody = ast.postgresBody != PostgresRoutineBody::PlPgSql;
  h.hasOraclePackageBody = ast.oraclePackageBody.has_value();
  h.hasSqlServerTrigger = ast.sqlServerTrigger.has_value();
  h.hasSqlServerTableVariable = std::any_of(
      ast.symbols.begin(), ast.symbols.end(),
      [](const auto &symbol) { return symbol.sqlServerTableVariable; });
  h.isFunction = ast.function;
  h.hasOutOrInOutParam = std::any_of(
      ast.parameters.begin(), ast.parameters.end(), [&](ProceduralSymbolId pid) {
        const auto m = ast.symbols.at(pid).mode;
        return m == ParameterMode::Out || m == ParameterMode::InOut;
      });
  h.hasCursors = !ast.cursors.empty();
  h.isCreateOrReplace = ast.action == RoutineDefinitionAction::CreateOrReplace;
  h.damengEncryption = ast.damengEncryption.has_value();
  h.damengCalculate = ast.damengCalculate.has_value();
  h.origin = ast.origin;
  h.nameParts = ast.name;
  return h;
}

RoutineConversionDiff inspectRoutineConversionDiff(const RoutineCompilation &fromRc,
                                                   const RoutineCompilation &toRc) {
  RoutineConversionDiff diff;
  const auto &from = fromRc.ast;
  const auto &to = toRc.ast;
  diff.fromOrigin = from.origin;
  diff.fromName = from.name;
  diff.toName = to.name;
  diff.bothFunctions = from.function && to.function;
  if (diff.bothFunctions) {
    diff.fromResultOrigin = from.result.origin;
    diff.fromResultType = inspectTypeSpelling(from.result);
    diff.toResultType = inspectTypeSpelling(to.result);
  }
  const std::size_t n = std::min(from.parameters.size(), to.parameters.size());
  diff.paramTypes.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    const auto &input = from.symbols.at(from.parameters[i]);
    const auto &output = to.symbols.at(to.parameters[i]);
    diff.paramTypes.push_back({input.type.origin,
                               inspectTypeSpelling(input.type),
                               inspectTypeSpelling(output.type)});
  }
  return diff;
}

RoutineScriptScanHints inspectRoutineScriptScanHints(const RoutineCompilation &routine) {
  RoutineScriptScanHints h;
  const auto &ast = routine.ast;
  h.originEnd = ast.origin.end;
  h.scriptEnd = ast.scriptEnd();
  h.isAnonymousBlock = ast.anonymousBlock;
  h.hasName = !ast.name.empty();
  h.hasOraclePackageBody = ast.oraclePackageBody.has_value();
  if (const auto &gauss = ast.gaussProcedure; gauss && ast.origin.end) {
    h.gaussProcedureBoundaries.push_back(gauss->introducer);
    if (gauss->separator) h.gaussProcedureBoundaries.push_back(*gauss->separator);
  }
  auto addMacro = [&](const std::optional<OracleSqlMacro> &macro) {
    if (macro) h.oracleSqlMacroAttributes.push_back(macro->origin);
  };
  addMacro(ast.oracleSqlMacro);
  if (const auto &package = ast.oraclePackageBody) {
    for (const auto &declaration : package->declarations) {
      if (const auto *member = std::get_if<OraclePackageMember>(&declaration))
        addMacro(member->oracleSqlMacro);
    }
  }
  for (const auto &node : ast.nodes) {
    if (node.oracleForall && !node.children.empty()) {
      const auto &body = ast.nodes.at(node.children.front());
      h.oracleForallHeaders.push_back({node.origin.begin, body.origin.begin});
    }
  }
  return h;
}

} // namespace quesail::sql::compiler
