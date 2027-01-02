// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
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
    static constexpr std::array<std::string_view, 40> kAllowedFunctions{{"abs","avg","char_length","coalesce","concat","count","current_date","current_timestamp","date","date_add","date_format","date_part","date_sub","date_trunc","datediff","day","dense_rank","greatest","lag","lead","least","left","length","lower","max","min","month","now","nullif","rank","right","round","row_number","stddev","substring","sum","trim","upper","variance","year"}};
    static_assert(quesail::sql::compiler::isSortedWords(kAllowedFunctions));
    return quesail::sql::compiler::containsSortedWord(kAllowedFunctions, asciiLower(expr.name.back())) != 0;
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
    static constexpr std::array<std::string_view, 22> kAllowedTypes{{"bigint","bool","boolean","char","character varying","date","decimal","double precision","float","int","integer","interval","numeric","real","signed","smallint","text","time","timestamp","timestamptz","unsigned","varchar"}};
    static_assert(quesail::sql::compiler::isSortedWords(kAllowedTypes));
    return quesail::sql::compiler::containsSortedWord(kAllowedTypes, value) != 0;
  }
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
  for (const auto &node : batch.model.nodes) {
    if (node.syntax.kind != ProceduralKind::Sql ||
        node.syntax.expression.begin >= node.syntax.expression.end) {
      continue;
    }
    ranges.push_back(node.syntax.expression);
  }
  return ranges;
}

bool allQueryTableNamesMatch(
    const ModelProgram &model,
    const std::function<bool(const std::vector<std::string> &)> &predicate) {
  for (const auto &query : model.queries) {
    for (const auto &source : query.tables) {
      if (!predicate(source.name)) return false;
    }
    for (const auto &target : query.deleteTargets) {
      if (!predicate(target)) return false;
    }
    if (query.target && !predicate(query.target->name)) return false;
  }
  return true;
}

bool sequenceOptionsAreNumericLiterals(const ModelStatement &stmt,
                                       const ModelDdl &ddl) {
  for (const auto &[option, value] : ddl.sequenceOptions) {
    (void)option;
    if (!value) continue;
    if (value >= stmt.expressions.size()) return false;
    const auto &expression = stmt.expressions[value];
    const bool signedNumber =
        expression.kind == ModelExprKind::Unary &&
        (expression.value == "+" || expression.value == "-") &&
        expression.operands.size() == 1 &&
        expression.operands.front() < stmt.expressions.size() &&
        stmt.expressions[expression.operands.front()].kind ==
            ModelExprKind::Number;
    if (expression.kind != ModelExprKind::Number && !signedNumber) return false;
  }
  return true;
}

const ModelStatement *findNestedModelQuery(const ModelProgram &model, QueryId id) {
  if (!id || id > model.queries.size()) return nullptr;
  return &model.queries[id - 1];
}

RoutineSummary inspectRoutineSummary(const RoutineCompilation &routine) {
  RoutineSummary summary;
  const auto &d = routine.model.decl;
  summary.name = d.name;
  summary.mySqlTriggerTarget = d.mySqlTriggerTarget;
  summary.mySqlEventRenameTo = d.mySqlEventRenameTo;
  summary.damengTriggerRelation = d.damengTriggerRelation;
  summary.isAnonymousBlock = d.anonymousBlock;
  summary.isAlterAction = (d.action == RoutineDefinitionAction::Alter);
  summary.hasDefiner = d.hasDefiner;
  summary.isSecurityDefiner = d.isSecurityDefiner;
  summary.isServerScopedSqlServerTrigger = d.isServerScopedSqlServerTrigger;
  summary.isEdbSpl = d.edbSpl;
  summary.isFirebirdModule = d.isFirebirdModule;
  summary.isDamengTrigger = d.damengTrigger;
  summary.isFunction = d.function;
  summary.isSqlServerSchemaBound = d.isSqlServerSchemaBound;
  summary.isMySqlEvent = d.isMySqlEvent;
  summary.isPlPgSqlBody = d.isPlPgSqlBody;
  summary.hasFirebirdOutputs = d.hasFirebirdOutputs;
  summary.isFirebirdRelationTrigger = d.isFirebirdRelationTrigger;
  summary.hasMultipleCursors = (routine.model.cursors.size() > 1);
  summary.hasSqlServerTriggerEvents = d.hasSqlServerTriggerEvents;
  summary.sqlServerTriggerSubjectTable = d.sqlServerTriggerSubjectTable;
  return summary;
}

const char *routineKindLabel(const RoutineCompilation &routine,
                             bool sqlServerControl,
                             bool isPostgresDialect) {
  if (sqlServerControl) return "T-SQL BATCH";
  const auto &d = routine.model.decl;
  if (routine.model.oraclePackageBody) return "PACKAGE BODY";
  if (d.anonymousBlock) {
    if (d.isFirebirdModule) return "EXECUTE BLOCK";
    return isPostgresDialect ? "DO" : "PL/SQL BLOCK";
  }
  if (d.isTrigger) return "TRIGGER";
  if (d.isMySqlEvent) return "EVENT";
  return d.function ? "FUNCTION" : "PROCEDURE";
}

std::optional<FirebirdInputParameterInfo> findFirebirdExecuteBlockInput(
    const RoutineCompilation &block,
    std::size_t markerBegin,
    Dialect parserDialect) {
  if (!block.model.decl.isFirebirdModule) return std::nullopt;
  const auto &ranges = block.model.firebirdModule->inputMarkers;
  const auto found = std::lower_bound(
      ranges.begin(), ranges.end(), markerBegin,
      [](const auto &range, std::size_t offset) { return range.begin < offset; });
  const std::size_t ordinal = static_cast<std::size_t>(found - ranges.begin());
  if (found == ranges.end() || found->begin != markerBegin ||
      ordinal >= block.model.decl.parameters.size()) {
    return std::nullopt;
  }
  const auto &input = block.model.symbols[block.model.decl.parameters[ordinal]];
  const auto type = resolveDeclaredType(input.type, parserDialect, TypeUse::Signature).type;
  return FirebirdInputParameterInfo{input.name, type};
}

std::vector<RoutineParameterSummary> extractRoutineParameters(
    const RoutineCompilation &parsed) {
  std::vector<RoutineParameterSummary> result;
  const auto &params = parsed.model.decl.parameters;
  result.reserve(params.size());
  for (const auto id : params) {
    const auto &symbol = parsed.model.symbols.at(id);
    result.push_back(
        {symbol.name, symbol.initializer.end > symbol.initializer.begin});
  }
  return result;
}

std::size_t extractRoutineScriptEnd(const RoutineCompilation &rc) {
  return rc.model.decl.scriptEnd;
}

std::vector<RoutineEmbeddedSqlNode> extractRoutineEmbeddedSqlNodes(
    const RoutineCompilation &rc) {
  std::vector<RoutineEmbeddedSqlNode> out;
  for (const auto &node : rc.model.nodes) {
    const auto &syntax = node.syntax;
    if ((syntax.kind != ProceduralKind::Sql &&
         syntax.kind != ProceduralKind::QueryForSource &&
         syntax.kind != ProceduralKind::ReturnQuery) ||
        syntax.expression.end <= syntax.expression.begin) {
      continue;
    }
    RoutineEmbeddedSqlNode entry;
    entry.expression = syntax.expression;
    if (syntax.selectInto) {
      entry.intoRange = syntax.selectInto->origin;
    } else if (syntax.firebirdReturningInto) {
      entry.intoRange = syntax.firebirdReturningInto->origin;
    }
    out.push_back(entry);
  }
  return out;
}

bool routineHasSymbols(const RoutineCompilation &rc) {
  return !rc.model.symbols.empty();
}

RoutineVisibleScopeResult extractRoutineVisibleSymbolsAt(
    const RoutineCompilation &rc,
    std::size_t cursorByte,
    std::string_view sentinelName) {
  RoutineVisibleScopeResult result;
  if (rc.model.scopes.empty() && rc.model.symbols.empty()) return result;
  result.insideRoutine = true;

  ProceduralScopeId activeScope = 0;
  for (const auto &s : rc.model.scopes) {
    if (s.id && s.origin.begin <= cursorByte &&
        (s.origin.end <= s.origin.begin || s.origin.end >= cursorByte) &&
        (!activeScope ||
         s.origin.begin >= rc.model.scopes[activeScope].origin.begin)) {
      activeScope = s.id;
    }
  }
  std::set<ProceduralScopeId> ancestorScopes;
  for (auto sid = activeScope; sid; sid = rc.model.scopes[sid].parent) {
    ancestorScopes.insert(sid);
  }
  for (const auto &sym : rc.model.symbols) {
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
  for (const auto &cur : rc.model.cursors) {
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
       scope = routine.model.scopes[scope].parent) {
    bool shadowed = false;
    for (auto id : routine.model.scopes[scope].symbols) {
      if (onStep) onStep();
      const auto &symbol = routine.model.symbols[id];
      if (symbol.name == ownerName && isSymbolVisible(symbol, cursorByte)) {
        visible = isRefcursor(symbol);
        shadowed = true;
        break;
      }
    }
    if (shadowed) break;
    for (auto id : routine.model.scopes[scope].cursors) {
      if (onStep) onStep();
      const auto &cur = routine.model.cursors[id];
      if (cur.name == ownerName && cur.origin.end <= replacementBegin) {
        visible = true;
        break;
      }
    }
  }
  return visible;
}

void applyMySqlRoutineScopeForCompletion(const RoutineCompilation &routine,
                                         NameResolutionContext &names) {
  applyMySqlRoutineScope(routine.model, names);
}

bool isRoutineLocalSymbolWritable(const RoutineCompilation &routine,
                                  std::uint32_t localSymbol,
                                  DialectProfile profile) {
  if (localSymbol >= routine.model.symbols.size()) return false;
  return routineSymbolWritable(profile, routine.model.symbols[localSymbol]);
}

bool isOffsetInsideMySqlEventSchedule(const RoutineCompilation &routine,
                                      std::size_t offset) {
  if (!routine.model.decl.isMySqlEvent) return false;
  return std::any_of(routine.model.nodes.begin(), routine.model.nodes.end(),
                     [offset](const auto &node) {
                       return node.syntax.kind == ProceduralKind::EventScheduleExpression &&
                              node.syntax.expression.begin <= offset &&
                              offset < node.syntax.expression.end;
                     });
}

std::vector<RoutineDefinition> collectOracleLocalCallableSignatures(
    const RoutineCompilation &routine,
    std::uint32_t startScope,
    std::size_t cursorByte,
    const std::function<void()> &onStep) {
  std::vector<RoutineDefinition> out;
  forEachOracleLocalCallable(
      routine.model, startScope, cursorByte,
      [&](auto kind, auto id, bool unqualified) {
        if (onStep) onStep();
        auto signature = kind == OracleLocalCallable::Subprogram
                             ? oracleLocalSignature(routine.model, routine.model.oracleSubprograms[id])
                             : kind == OracleLocalCallable::RecordConstructor
                                   ? oracleRecordSignature(routine.model, id)
                                   : oracleCollectionSignature(routine.model, id);
        signature.proceduralUnqualified = unqualified;
        out.push_back(std::move(signature));
      });
  return out;
}

MysqlDebugRoutinePlan extractMysqlDebugRoutinePlan(
    const RoutineCompilation &compiled,
    std::string_view source) {
  const auto &m = compiled.model;
  const auto &d = m.decl;
  const auto &ast = compiled.model;
  MysqlDebugRoutinePlan plan;
  plan.isTriggerOrEvent = d.isTrigger || d.isMySqlEvent;
  plan.isFunction = d.function;
  plan.resultTypeOrigin = d.resultType.origin;
  plan.parameterOrigins.reserve(d.parameters.size());
  for (const auto id : d.parameters) {
    plan.parameterOrigins.push_back(m.symbols.at(id).origin);
  }
  if (m.rootBody >= m.nodes.size()) return plan;
  const auto &root = m.nodes.at(m.rootBody).syntax;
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
        const auto &symbol = m.symbols.at(id);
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
    const auto &node = m.nodes.at(id).syntax;
    switch (node.kind) {
    case ProceduralKind::Block:
    case ProceduralKind::Declare:
    case ProceduralKind::CursorDeclare:
    case ProceduralKind::MySqlCondition:
    case ProceduralKind::CaseWhen:
      break;
    case ProceduralKind::MySqlHandler:
      for (const auto child : node.children) {
        if (m.nodes.at(child).syntax.kind == ProceduralKind::Block) {
          self(self, child, false);
        }
      }
      return;
    case ProceduralKind::If:
      if (!branch) emitPoint(PointKind::Normal, node, true);
      break;
    case ProceduralKind::Case:
    case ProceduralKind::While:
    case ProceduralKind::Repeat:
    case ProceduralKind::Loop:
    case ProceduralKind::Assign:
    case ProceduralKind::CursorOpen:
    case ProceduralKind::CursorFetch:
    case ProceduralKind::CursorClose:
    case ProceduralKind::Exit:
    case ProceduralKind::Continue:
    case ProceduralKind::MySqlSignal:
      emitPoint(PointKind::Normal, node, true);
      break;
    case ProceduralKind::MySqlSessionAssignment: {
      if (node.origin.begin < node.origin.end && node.origin.end <= source.size()) {
        std::string lower(source.substr(node.origin.begin, node.origin.end - node.origin.begin));
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (lower.find("@nd_dbg_") != std::string::npos) {
          emitPoint(PointKind::RejectSessionVarSet, node, false);
          return;
        }
      }
      emitPoint(PointKind::Normal, node, true);
      return;
    }
    case ProceduralKind::MySqlSetAssignments: {
      bool usesInternalDebugVar = false;
      bool hasSessionVar = false;
      for (const auto child : node.children) {
        const auto kind = m.nodes.at(child).syntax.kind;
        if (kind == ProceduralKind::MySqlSessionAssignment) {
          hasSessionVar = true;
        } else if (kind != ProceduralKind::Assign) {
          emitPoint(PointKind::RejectSessionVarSet, node, false);
          return;
        }
      }
      if (hasSessionVar && node.origin.begin < node.origin.end && node.origin.end <= source.size()) {
        std::string lower(source.substr(node.origin.begin, node.origin.end - node.origin.begin));
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (lower.find("@nd_dbg_") != std::string::npos) {
          usesInternalDebugVar = true;
        }
      }
      if (usesInternalDebugVar) {
        emitPoint(PointKind::RejectSessionVarSet, node, false);
        return;
      }
      emitPoint(PointKind::Normal, node, true);
      return;
    }
    case ProceduralKind::Return:
      if (!d.function || node.expression.end <= node.expression.begin) {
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
      const auto &alt = m.nodes.at(child).syntax;
      self(self, child,
           node.kind == ProceduralKind::If && alt.kind == ProceduralKind::If &&
               startsWithElseIf(alt.origin));
    }
  };

  visit(visit, m.rootBody, false);
  return plan;
}

RoutineBodyCacheInfo inspectRoutineBodyCacheInfo(const RoutineCompilation &compiled) {
  RoutineBodyCacheInfo info;
  if (compiled.model.rootBody == 0 || compiled.model.nodes.empty()) return info;
  info.hasBody = true;
  if (!compiled.model.oraclePackageBody || compiled.model.oraclePackageBody->declarations.empty()) {
    return info;
  }
  const auto &decls = compiled.model.oraclePackageBody->declarations;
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
  const auto &m = routine.model;
  const auto &d = m.decl;
  h.originEnd = m.origin.end;
  h.scriptEnd = d.scriptEnd;
  h.isSqlBody = d.isSqlBody;
  h.hasOraclePackageBody = m.oraclePackageBody.has_value();
  h.hasSqlServerTrigger = d.hasSqlServerTrigger;
  h.hasSqlServerTableVariable = std::any_of(
      m.symbols.begin(), m.symbols.end(),
      [](const auto &symbol) { return symbol.sqlServerTableVariable; });
  h.isFunction = d.function;
  h.hasOutOrInOutParam = std::any_of(
      d.parameters.begin(), d.parameters.end(), [&](ProceduralSymbolId pid) {
        const auto mode = m.symbols.at(pid).mode;
        return mode == ParameterMode::Out || mode == ParameterMode::InOut;
      });
  h.hasCursors = !m.cursors.empty();
  h.isCreateOrReplace = d.action == RoutineDefinitionAction::CreateOrReplace;
  h.damengEncryption = d.hasDamengEncryption;
  h.damengCalculate = d.hasDamengCalculate;
  h.origin = m.origin;
  h.nameParts = d.name;
  return h;
}

RoutineConversionDiff inspectRoutineConversionDiff(const RoutineCompilation &fromRc,
                                                   const RoutineCompilation &toRc) {
  RoutineConversionDiff diff;
  const auto &fm = fromRc.model;
  const auto &tm = toRc.model;
  const auto &fd = fm.decl;
  const auto &td = tm.decl;
  diff.fromOrigin = fm.origin;
  diff.fromName = fd.name;
  diff.toName = td.name;
  diff.bothFunctions = fd.function && td.function;
  if (diff.bothFunctions) {
    diff.fromResultOrigin = fd.resultType.origin;
    diff.fromResultType = inspectTypeSpelling(fd.resultType);
    diff.toResultType = inspectTypeSpelling(td.resultType);
  }
  const std::size_t n = std::min(fd.parameters.size(), td.parameters.size());
  diff.paramTypes.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    const auto &input = fm.symbols.at(fd.parameters[i]);
    const auto &output = tm.symbols.at(td.parameters[i]);
    diff.paramTypes.push_back({input.type.origin,
                               inspectTypeSpelling(input.type),
                               inspectTypeSpelling(output.type)});
  }
  return diff;
}

RoutineScriptScanHints inspectRoutineScriptScanHints(const RoutineCompilation &routine) {
  RoutineScriptScanHints h;
  const auto &m = routine.model;
  const auto &d = m.decl;
  const auto &ast = routine.model;
  h.originEnd = m.origin.end;
  h.scriptEnd = d.scriptEnd;
  h.isAnonymousBlock = d.anonymousBlock;
  h.hasName = !d.name.empty();
  h.hasOraclePackageBody = m.oraclePackageBody.has_value();
  if (const auto &gauss = ast.gaussProcedure; gauss && m.origin.end) {
    h.gaussProcedureBoundaries.push_back(gauss->introducer);
    if (gauss->separator) h.gaussProcedureBoundaries.push_back(*gauss->separator);
  }
  auto addMacro = [&](const std::optional<OracleSqlMacro> &macro) {
    if (macro) h.oracleSqlMacroAttributes.push_back(macro->origin);
  };
  addMacro(ast.oracleSqlMacro);
  if (const auto &package = m.oraclePackageBody) {
    for (const auto &declaration : package->declarations) {
      if (const auto *member = std::get_if<OraclePackageMember>(&declaration))
        addMacro(member->oracleSqlMacro);
    }
  }
  for (const auto &node : m.nodes) {
    if (node.syntax.oracleForall && !node.syntax.children.empty()) {
      const auto &body = m.nodes.at(node.syntax.children.front()).syntax;
      h.oracleForallHeaders.push_back({node.syntax.origin.begin, body.origin.begin});
    }
  }
  return h;
}

} // namespace quesail::sql::compiler
