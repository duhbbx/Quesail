// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct RoutineCompilation;
struct ProceduralSymbol;
struct RoutineDefinition;

// --- ModelExpression semantic predicates (keeps consumers off ExprKind) ---

inline bool isModelNameExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Name;
}

inline bool isModelStarExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Star;
}

inline bool isModelCallExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Call;
}

inline bool isModelWindowExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Window;
}

inline bool isModelCastLikeExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Cast || expr.kind == ExprKind::Convert;
}

inline bool isModelConvertExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Convert;
}

inline bool isModelCaseExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Case;
}

inline bool isModelSubqueryExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Subquery;
}

inline bool isModelParameterExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Parameter;
}

inline bool isModelTypeAnnotationExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::TypeAnnotation;
}

inline bool isModelBinaryExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Binary;
}

inline bool isModelBetweenOrInExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Between || expr.kind == ExprKind::In;
}

inline bool isModelNumberExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Number;
}

inline bool isModelNullExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Null;
}

inline bool isModelInExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::In;
}

inline bool isModelIsNullExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::IsNull;
}

inline bool isModelStringExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::String;
}

inline bool isModelBooleanExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Boolean;
}

inline bool isModelUnaryExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Unary;
}

inline bool isModelSubscriptExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Subscript;
}

inline bool isModelSimpleScalarOpOrLiteralExpr(const ModelExpression &expr) noexcept {
  switch (expr.kind) {
  case ExprKind::Number:
  case ExprKind::String:
  case ExprKind::Null:
  case ExprKind::TypedLiteral:
  case ExprKind::Binary:
  case ExprKind::Unary:
  case ExprKind::Cast:
  case ExprKind::TypeAnnotation:
  case ExprKind::Case:
  case ExprKind::IsNull:
  case ExprKind::Between:
  case ExprKind::In:
    return true;
  default:
    return false;
  }
}

inline bool isModelMySqlBooleanScalarExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Boolean ||
         expr.kind == ExprKind::TruthTest ||
         expr.kind == ExprKind::LikeEscape;
}

inline bool isModelVariableExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Variable;
}

inline bool isModelClickHouseTupleElementExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::ClickHouseTupleElement;
}

inline bool isModelDb2OrderOfExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Db2OrderOf;
}

inline bool isModelPostgresCompositeFieldExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::PostgresCompositeField;
}

inline bool isModelTrinoRowFieldExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::TrinoRowField;
}

inline bool isModelOracleRecordFieldExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::OracleRecordField;
}

inline bool isModelRowExpr(const ModelExpression &expr) noexcept {
  return expr.kind == ExprKind::Row;
}

inline bool isModelGeneralBatchReadExpr(const ModelExpression &expr) noexcept {
  switch (expr.kind) {
  case ExprKind::Name:
  case ExprKind::Number:
  case ExprKind::String:
  case ExprKind::Null:
  case ExprKind::Boolean:
  case ExprKind::BinaryLiteral:
  case ExprKind::Star:
  case ExprKind::Unary:
  case ExprKind::Binary:
  case ExprKind::Between:
  case ExprKind::In:
  case ExprKind::IsNull:
  case ExprKind::Case:
  case ExprKind::Subquery:
  case ExprKind::Exists:
  case ExprKind::Row:
  case ExprKind::Quantified:
  case ExprKind::TruthTest:
  case ExprKind::LikeEscape:
    return true;
  default:
    return false;
  }
}

inline bool isModelLiteralOrConstantExpr(const ModelExpression &expr) noexcept {
  switch (expr.kind) {
  case ExprKind::Number:
  case ExprKind::String:
  case ExprKind::Null:
  case ExprKind::Boolean:
  case ExprKind::Parameter:
  case ExprKind::BinaryLiteral:
  case ExprKind::TypedLiteral:
  case ExprKind::Default:
  case ExprKind::Interval:
    return true;
  default:
    return false;
  }
}

// --- Compilation / AST inspection façade (hides ASTContext/ExprId/ExprKind) ---

struct AgentSelectTableRef {
  std::string schema;
  std::string table;
  SourceRange range{};
};

bool validateAgentSelectExpressions(const Compilation &program,
                                    bool allowPgCatalogQualifier);

std::optional<std::vector<AgentSelectTableRef>> extractAgentSelectTables(
    const Compilation &program, std::string_view defaultSchema);

std::optional<bool> evaluateConstantWhereTruth(const Compilation &parsed,
                                               const SelectStatement &stmt,
                                               bool allowNumericTruth,
                                               bool allowBooleanLiteral);

bool isPreviewableWherePredicate(const Compilation &parsed,
                                 const SelectStatement &stmt,
                                 int maxBudget = 1024);

std::optional<long long> extractLimitCountLiteral(const Compilation &parsed,
                                                  const SelectStatement &stmt);

std::optional<SourceRange> extractWhereRange(const Compilation &parsed,
                                             const SelectStatement &stmt);

struct ExecuteImmediateLiteral {
  std::string sql;
  SourceRange range{};
};

std::optional<ExecuteImmediateLiteral> extractExecuteImmediateLiteral(
    const Compilation &owner, const SelectStatement &outer);

std::optional<bool> evaluateConstantWhereTruth(const ModelStatement &stmt,
                                               bool allowNumericTruth,
                                               bool allowBooleanLiteral);

bool isPreviewableWherePredicate(const ModelStatement &stmt,
                                 int maxBudget = 1024);

std::optional<long long> extractLimitCountLiteral(const ModelStatement &stmt);

std::optional<SourceRange> extractWhereRange(const ModelStatement &stmt);

std::optional<ExecuteImmediateLiteral> extractExecuteImmediateLiteral(
    const ModelStatement &outer);

std::vector<SourceRange> extractSqlServerBatchSqlRanges(
    const RoutineCompilation &batch);

std::vector<std::string> canonicalQualifiedParts(const Compilation &parsed,
                                                 const QualifiedName &name);

bool allQueryTableNamesMatch(
    const Compilation &parsed,
    const std::function<bool(const QualifiedName &)> &predicate);

bool sequenceOptionsAreNumericLiterals(const Compilation &parsed,
                                       const DdlSyntax &ddl);

const SelectStatement *findNestedQuery(const Compilation &parsed, QueryId id);

struct RoutineSummary {
  std::vector<std::string> name;
  std::vector<std::string> mySqlTriggerTarget;
  std::vector<std::string> mySqlEventRenameTo;
  std::vector<std::string> damengTriggerRelation;
  bool isAnonymousBlock = false;
  bool isAlterAction = false;
  bool hasDefiner = false;
  bool isSecurityDefiner = false;
  bool isServerScopedSqlServerTrigger = false;
  bool isEdbSpl = false;
  bool isFirebirdModule = false;
  bool isDamengTrigger = false;
  bool hasSqlServerTriggerEvents = false;
  bool isFunction = false;
  bool isSqlServerSchemaBound = false;
  bool isMySqlEvent = false;
  bool isPlPgSqlBody = false;
  bool hasFirebirdOutputs = false;
  bool isFirebirdRelationTrigger = false;
  bool hasMultipleCursors = false;
  std::shared_ptr<const TableDefinition> sqlServerTriggerSubjectTable{};
};

RoutineSummary inspectRoutineSummary(const RoutineCompilation &routine);

const char *routineKindLabel(const RoutineCompilation &routine,
                             bool sqlServerControl,
                             bool isPostgresDialect);

struct FirebirdInputParameterInfo {
  std::string name;
  SqlType declaredType{};
};

std::optional<FirebirdInputParameterInfo> findFirebirdExecuteBlockInput(
    const RoutineCompilation &block,
    std::size_t markerBegin,
    Dialect parserDialect);

struct RoutineParameterSummary {
  std::string name;
  bool hasInitializer = false;
};

std::vector<RoutineParameterSummary> extractRoutineParameters(
    const RoutineCompilation &parsed);

std::size_t extractRoutineScriptEnd(const RoutineCompilation &rc);

struct RoutineEmbeddedSqlNode {
  SourceRange expression{};
  std::optional<SourceRange> intoRange;
};

std::vector<RoutineEmbeddedSqlNode> extractRoutineEmbeddedSqlNodes(
    const RoutineCompilation &rc);

bool routineHasSymbols(const RoutineCompilation &rc);

struct RoutineVisibleSymbol {
  std::string name;
  SourceRange origin{};
  BasicTypeSpec<std::vector<std::string>> typeSpec{};
  bool isParameter = false;
  bool isImplicit = false;
  bool isCursor = false;
  bool isCursorDecl = false;
};

struct RoutineVisibleScopeResult {
  bool insideRoutine = false;
  std::vector<RoutineVisibleSymbol> symbols;
};

RoutineVisibleScopeResult extractRoutineVisibleSymbolsAt(
    const RoutineCompilation &rc,
    std::size_t cursorByte,
    std::string_view sentinelName);

std::string canonicalAstNamePart(const Compilation &comp, const NamePart &part);

struct RecoveredProjectionInfo {
  std::string canonicalName;
  SourceRange declarationRange{};
};

RecoveredProjectionInfo inspectRecoveredProjection(const Compilation &comp,
                                                   const SelectStatement &sel,
                                                   std::size_t projIndex);

bool isOracleCursorAttributeOwnerVisible(
    const RoutineCompilation &routine,
    std::uint32_t startScope,
    std::string_view ownerName,
    std::size_t cursorByte,
    std::size_t replacementBegin,
    const std::function<void()> &onStep,
    const std::function<bool(const ProceduralSymbol &, std::size_t)> &isSymbolVisible,
    const std::function<bool(const ProceduralSymbol &)> &isRefcursor);

const SelectStatement *findInnermostAstQueryAt(
    const Compilation &compiled,
    std::size_t at,
    const SelectStatement *initialBest,
    const std::function<void()> &onStep = {});

struct AstCteProjectionInfo {
  bool isStar = false;
  std::string canonicalName;
};

std::vector<AstCteProjectionInfo> extractAstCteProjections(
    const Compilation &compiled,
    QueryId cteQueryId,
    std::vector<std::vector<std::string>> &outSourceTables);

std::optional<SourceRange> extractAstRelationConditionRange(
    const Compilation &compiled, const Relation &rel);

void applyMySqlRoutineScopeForCompletion(const RoutineCompilation &routine,
                                         NameResolutionContext &names);

bool isRoutineLocalSymbolWritable(const RoutineCompilation &routine,
                                  std::uint32_t localSymbol,
                                  DialectProfile profile);

bool isOffsetInsideMySqlEventSchedule(const RoutineCompilation &routine,
                                      std::size_t offset);

std::vector<RoutineDefinition> collectOracleLocalCallableSignatures(
    const RoutineCompilation &routine,
    std::uint32_t startScope,
    std::size_t cursorByte,
    const std::function<void()> &onStep = {});

struct MysqlDebugCapturedVar {
  std::string name;
  SourceRange typeOrigin{};
  bool isParameter = false;
};

struct MysqlDebugStatementPoint {
  enum class Kind : std::uint8_t {
    Normal,
    Return,
    Sql,
    RejectSessionVarSet,
    RejectInvalidReturn,
    RejectUnsupportedStmt,
  };
  Kind kind = Kind::Normal;
  SourceRange origin{};
  SourceRange expression{};
  std::vector<MysqlDebugCapturedVar> visibleVars;
};

struct MysqlDebugRoutinePlan {
  bool isTriggerOrEvent = false;
  bool isFunction = false;
  bool rootScopeHasLabel = false;
  SourceRange rootBodyOrigin{};
  SourceRange resultTypeOrigin{};
  std::vector<SourceRange> parameterOrigins;
  std::vector<MysqlDebugStatementPoint> statements;
};

MysqlDebugRoutinePlan extractMysqlDebugRoutinePlan(
    const RoutineCompilation &compiled,
    std::string_view source);

struct RoutinePackageMemberSpan {
  std::size_t declarationIndex = 0;
  SourceRange origin{};
};

struct RoutineBodyCacheInfo {
  bool hasBody = false;
  std::vector<RoutinePackageMemberSpan> oraclePackageMembers;
};

RoutineBodyCacheInfo inspectRoutineBodyCacheInfo(const RoutineCompilation &compiled);

struct RoutineConversionHints {
  std::size_t originEnd = 0;
  std::size_t scriptEnd = 0;
  bool isSqlBody = false;
  bool hasOraclePackageBody = false;
  bool hasSqlServerTrigger = false;
  bool hasSqlServerTableVariable = false;
  bool isFunction = false;
  bool hasOutOrInOutParam = false;
  bool hasCursors = false;
  bool isCreateOrReplace = false;
  bool damengEncryption = false;
  bool damengCalculate = false;
  SourceRange origin{};
  std::vector<std::string> nameParts;
};

RoutineConversionHints inspectRoutineConversionHints(const RoutineCompilation &routine);

struct RoutineParamTypeDiff {
  SourceRange origin{};
  std::string fromType;
  std::string toType;
};

struct RoutineConversionDiff {
  SourceRange fromOrigin{};
  std::vector<std::string> fromName;
  std::vector<std::string> toName;
  bool bothFunctions = false;
  SourceRange fromResultOrigin{};
  std::string fromResultType;
  std::string toResultType;
  std::vector<RoutineParamTypeDiff> paramTypes;
};

RoutineConversionDiff inspectRoutineConversionDiff(const RoutineCompilation &from,
                                                   const RoutineCompilation &to);

struct RoutineScriptScanHints {
  std::size_t originEnd = 0;
  std::size_t scriptEnd = 0;
  bool isAnonymousBlock = false;
  bool hasName = false;
  bool hasOraclePackageBody = false;
  std::vector<SourceRange> gaussProcedureBoundaries;
  std::vector<SourceRange> oracleForallHeaders;
  std::vector<SourceRange> oracleSqlMacroAttributes;
};

RoutineScriptScanHints inspectRoutineScriptScanHints(const RoutineCompilation &routine);

} // namespace quesail::sql::compiler
