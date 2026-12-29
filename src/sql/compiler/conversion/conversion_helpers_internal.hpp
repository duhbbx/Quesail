#pragma once
#include "doris_policy.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/oracle_null_functions.hpp"
#include "quesail/sql/compiler/dameng_temporal.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "quesail/sql/compiler/mysql_temporal.hpp"
#include "quesail/sql/compiler/qualified_interval.hpp"
#include "bounded_output.hpp"
#include "polardb_postgres.hpp"
#include "calendar_fields.hpp"
#include "quesail/sql/compiler/null_comparison.hpp"
#include "conversion_internal.hpp"
#include "conversion_canonical.hpp"
#include "quesail/sql/compiler/conversion_matrix.hpp"
#include <unordered_set>
#include "quesail/sql/client_line.hpp"
#include "quesail/sql/sqlserver_control.hpp"
#include "../../oracle_script.hpp"
#include "../../source_prefix.hpp"
#include "firebird_temporal.hpp"
#include "firebird_numeric.hpp"
#include "mysql_json_functions.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/firebird_terminator.hpp"
#include "mysql_online_ddl.hpp"
#include "mysql_replication.hpp"
#include "oracle_grouping.hpp"
#include "oracle_partition.hpp"
#include "postgres_namespace.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "parser.hpp"
#include "sql_literal.hpp"
#include "sqlserver_syntax.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "quesail/sql/compiler/oracle_calendar.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <set>
#include <ostream>
#include <type_traits>


namespace quesail::sql::compiler {
namespace conversion_detail {

inline bool mysqlFamily(Dialect d) {
  return isMySqlDialect(d);
}
inline bool sameFamily(Dialect a, Dialect b) {
  return a == b || (mysqlFamily(a) && mysqlFamily(b));
}
inline void issue(std::vector<Diagnostic> &out, SourceRange where,
           const std::string &message) {
  out.push_back({DiagnosticCode::UnsupportedSyntax, where, message});
}
inline std::string joinNames(const std::vector<std::string> &parts, std::string_view separator = ".") {
  std::string text;
  for (const auto &part : parts) {
    if (!text.empty()) text.append(separator);
    text += part;
  }
  return text;
}
inline std::string typeSpelling(const BasicTypeSpec<std::vector<std::string>> &type) {
  auto spelling=joinNames(type.name);
  if (!type.arguments.empty()) {
    spelling += '(';
    for (std::size_t i=0;i<type.arguments.size();++i) {
      if (i) spelling += ", ";
      spelling += type.arguments[i].value;
    }
    spelling += ')';
  }
  return spelling;
}
struct ConversionChanges {
  ConversionResult *result=nullptr;
  std::size_t statement=0, start=0, end=0;
  const ModelProgram *model = nullptr;
  void operator()(ConversionChangeKind kind, SourceRange origin,
                  std::string before, std::string after) const {
    if (!result || before == after ||
        (kind == ConversionChangeKind::Type && asciiUpper(before) == asciiUpper(after))) return;
    if (result->changes.size() >= 2048) {
      result->changesTruncated = true;
      return;
    }
    auto number = statement;
    if (model && model->roots.size() > 1) {
      const auto owner = std::upper_bound(model->roots.begin() + 1, model->roots.end(), origin.begin,
          [&](std::size_t at, QueryId rootId) { return rootId && rootId <= model->queries.size() && at < model->queries[rootId - 1].origin.begin; });
      number += static_cast<std::size_t>(owner - (model->roots.begin() + 1));
    }
    origin.begin = std::min(start+origin.begin, end);
    origin.end = std::min(start+origin.end, end);
    result->changes.push_back({kind, number, origin, std::move(before), std::move(after)});
  }
};

enum MySqlModeHazard : unsigned {
  MySqlQuotedIdentifier = 1u << 0,
  MySqlStringEscape = 1u << 1,
  MySqlConcatOperator = 1u << 2,
  MySqlFunctionSpace = 1u << 3,
  MySqlNotPrecedence = 1u << 4,
  MySqlLexicalHazards = (1u << 5) - 1
};
inline unsigned mySqlLexicalModes(const LanguageOptions &options) {
  return (options.mysqlAnsiQuotes ? MySqlQuotedIdentifier : 0u) |
      (options.mysqlNoBackslashEscapes ? MySqlStringEscape : 0u) |
      (options.mysqlPipesAsConcat ? MySqlConcatOperator : 0u) |
      (options.mysqlIgnoreSpace ? MySqlFunctionSpace : 0u);
}
inline unsigned mySqlLexicalModes(std::string_view text) {
  unsigned flags = 0;
  do {
    constexpr std::string_view spacing = " \t\r\n";
    const auto separator = text.find(',');
    const auto field = text.substr(0, separator);
    const auto start = field.find_first_not_of(spacing);
    const auto mode = start == std::string_view::npos ? std::string{} :
        asciiUpper(std::string(field.substr(start, field.find_last_not_of(spacing) - start + 1)));
    if (mode == "ANSI_QUOTES") flags |= MySqlQuotedIdentifier;
    else if (mode == "PIPES_AS_CONCAT") flags |= MySqlConcatOperator;
    else if (mode == "NO_BACKSLASH_ESCAPES") flags |= MySqlStringEscape;
    else if (mode == "IGNORE_SPACE") flags |= MySqlFunctionSpace;
    else if (mode == "HIGH_NOT_PRECEDENCE") flags |= MySqlNotPrecedence;
    else if (mode == "ANSI" || mode == "DB2" || mode == "MAXDB" || mode == "MSSQL" ||
             mode == "ORACLE" || mode == "POSTGRESQL")
      flags |= MySqlQuotedIdentifier | MySqlConcatOperator | MySqlFunctionSpace;
    if (separator == std::string_view::npos) break;
    text.remove_prefix(separator + 1);
  } while (!text.empty());
  return flags;
}
struct ScriptLexicalHazards {
  unsigned mySql = 0;
  bool postgresEscapes = false;

  void observe(const ModelStatement &statement, const LanguageOptions &options) {
    if (const auto &targets = statement.ext().mysqlSetTargets) {
      for (std::size_t i = 0; i < targets->size(); ++i) {
        const auto &target = targets->at(i);
        if (target.kind == MySqlSetTargetKind::UserVariable || target.name.size() != 1 ||
            asciiUpper(target.name.front()) != "SQL_MODE" ||
            (target.scope != MySqlSetScope::Implicit && target.scope != MySqlSetScope::Session)) continue;
        const auto value = statement.arguments.at(i);
        const auto *expression = value ? &statement.expressions.at(value) : nullptr;
        mySql |= expression && expression->kind == ExprKind::String
            ? mySqlLexicalModes(expression->value) ^ mySqlLexicalModes(options) : MySqlLexicalHazards;
      }
    }
    if (const auto &setting = statement.ext().postgresRuntimeSetting) {
      if (setting->action == PgSettingAction::Show || (options.postgresMajor && options.postgresAtLeast(19))) return;
      if (setting->system) {
        // A reload can activate pending configuration from outside this script.
        postgresEscapes |= setting->system->reload.has_value();
        return;
      }
      if (setting->form == PgSettingForm::All) {
        postgresEscapes = true;
        return;
      }
      if (setting->parameter.size() != 1 || setting->parameter.front() != "standard_conforming_strings") return;
      const auto enabled = setting->values.size() == 1 ? asciiUpper(setting->values.front().value) : std::string{};
      postgresEscapes |= enabled != "ON" && enabled != "TRUE" && enabled != "YES" && enabled != "1";
    }
  }

  std::optional<SourceRange> firstSensitiveToken(const std::vector<Token> &tokens, std::size_t start,
                                                std::size_t end, std::string_view sql, bool routine) const {
    if (!mySql && !postgresEscapes) return {};
    for (std::size_t i = start; i < tokens.size() && tokens[i].range.begin < end; ++i) {
      const auto &token = tokens[i];
      const auto raw = sql.substr(token.range.begin, token.range.end - token.range.begin);
      if (raw.empty()) continue;
      if (postgresEscapes && token.kind == TokenKind::String && (raw.front() == '\'' || routine) &&
          raw.find('\\') != std::string_view::npos) return token.range;
      if ((mySql & MySqlQuotedIdentifier) && (token.kind == TokenKind::Identifier || token.kind == TokenKind::String) &&
          raw.front() == '"') return token.range;
      if ((mySql & MySqlStringEscape) && token.kind == TokenKind::String && raw.find('\\') != std::string_view::npos)
        return token.range;
      if ((mySql & MySqlConcatOperator) && token.kind == TokenKind::Symbol && raw == "||") return token.range;
      if ((mySql & MySqlNotPrecedence) && token.kind == TokenKind::Word && asciiUpper(token.value) == "NOT") return token.range;
      if ((mySql & MySqlFunctionSpace) && token.kind == TokenKind::Word && i + 1 < tokens.size() &&
          tokens[i + 1].kind == TokenKind::Symbol && tokens[i + 1].value == "(" && token.range.end < tokens[i + 1].range.begin)
        return token.range;
    }
    return {};
  }
};


struct WideCountIR {
  ExprId operand;
  bool allRows;
  bool distinct;
};

inline bool exactIntegerCast(const ModelProgram &program, const ModelStatement &q, const ModelExpression &e,
                             const SqlType &from, const SqlType &to) {
  if (from.family != TypeFamily::Integer || to.family != TypeFamily::Integer || !from.bits || from.bits != to.bits ||
      !from.unsignedInteger || from.unsignedInteger != to.unsignedInteger || from.arrayDimensions || to.arrayDimensions ||
      from.sqliteAffinity || to.sqliteAffinity || e.operands.size() != 1)
    return false;
  const auto &input = q.expressions.at(e.operands[0]);
  if (input.kind == ExprKind::Null) return true;
  const auto bits = *to.bits;
  if (bits < 1 || bits > 64) return false;
  if (auto value = exactSignedIntegerLiteral(q, e.operands[0], true)) {
    if (*to.unsignedInteger) return *value >= 0 && (bits >= 63 || std::uint64_t(*value) < (std::uint64_t{1} << bits));
    if (bits == 64) return true;
    const auto range = std::int64_t{1} << (bits - 1);
    return *value >= -range && *value < range;
  }
  const auto &type = program.types.get(input.sqlType);
  if (type.family != TypeFamily::Integer || !type.bits || !type.unsignedInteger || type.arrayDimensions || type.sqliteAffinity)
    return false;
  if (*to.unsignedInteger) return *type.unsignedInteger && *type.bits <= bits;
  return *type.unsignedInteger ? *type.bits < bits : *type.bits <= bits;
}

bool statementSeparator(const Token &token);
std::size_t scriptStatementEnd(DialectProfile profile, const std::vector<Token> &tokens,
                               std::size_t first, std::size_t sourceSize,
                               std::optional<std::size_t> nextBatch,
                               bool postgresPackages = false);
void shift(std::vector<Diagnostic> &diagnostics, std::size_t offset);
std::string mysqlClientDefinition(std::string sql);
std::string firebirdClientDefinition(std::string sql);

bool portableIntegerValues(const ModelStatement &query);
bool resolveIntegerSeries(ModelProgram &model, ModelStatement &query, ModelTable &table,
                          const LanguageOptions &targetLanguage,
                          std::set<QueryId> &portableSeriesBodies,
                          std::vector<Diagnostic> &errors, const ConversionChanges &change);
bool portableCountOperand(const ModelStatement &query, const SqlType &type,
                          const ModelExpression &value);
bool portableCountPredicate(const ModelProgram &program, const ModelStatement &query, ExprId root);
const char *windowTransferRefusal(const ModelProgram &program, const ModelStatement &q,
                                  const ModelExpression &window, Dialect target);
bool hasTotalWindowOrder(const ModelStatement &q, const ModelExpression &window);
void reverseWindowFrame(ModelExpression &window);
bool nativeNullSafePredicate(Dialect dialect);
std::vector<bool> predicateSites(const ModelStatement &q);
bool exactNullSafeOperand(const ModelProgram &model, const ModelStatement &q, ExprId operand,
                          Dialect target, bool standardComparison);
bool postgresNullIfToMySql(const ModelProgram &model, const ModelStatement &q,
                           const ModelExpression &call);
bool mysqlResultScalePortable(const ModelProgram &model, const ModelStatement &q,
                              const std::vector<ExprId> &results);
bool lowerQualifiedInterval(DialectProfile profile, ModelExpression &expression,
                            const ConversionChanges &change);
std::vector<bool> oracleNullTransfers(const ModelProgram &model, const ModelStatement &q);
bool oracleConditionPortable(const ModelProgram &model, const ModelStatement &q, ExprId id);
void lowerMySqlConditionals(const ModelProgram &model, ModelStatement &q,
                            std::size_t nodeLimit, std::vector<Diagnostic> &errors,
                            const ConversionChanges &change);
bool sqlServerIntegerFallback(const ModelProgram &model, const ModelStatement &q,
                              const ModelExpression &call);
void transferExtremum(const ModelProgram &model, const ModelStatement &q, ModelExpression &call,
                      DialectProfile target, bool shadowed, std::vector<ModelExpression> &appended,
                      std::size_t limit, std::vector<Diagnostic> &errors, const ConversionChanges &change);
void lowerSqlServerChoice(const ModelProgram &model, const ModelStatement &q, ModelExpression &call,
                          std::vector<ModelExpression> &appended, std::size_t nodeLimit,
                          std::vector<Diagnostic> &errors, const ConversionChanges &change);
void lowerNullFunction(const ModelStatement &q, ModelExpression &call, bool oracleNumber,
                       std::vector<ModelExpression> &appended, std::size_t nodeLimit,
                       std::vector<Diagnostic> &errors, const ConversionChanges &change);
bool sqlServerNullSensitive(const ModelStatement &q, const ModelExpression &e, Dialect source);
bool lowerSqlServerNullEquality(const ModelProgram &model, const ModelStatement &q,
                                ModelExpression &expression, Dialect target);
bool lowerLegacySqlServerComparison(const ModelStatement &q, ModelExpression &expression,
                                    std::vector<ModelExpression> &appended, std::size_t nodeLimit);
LanguageOptions conversionTargetLanguage(const ConversionOptions &options);
std::optional<WideCountIR> lowerWideCount(const ModelProgram &program,
                                          const ModelStatement &query,
                                          const ModelExpression &call);
bool renderWideCount(const WideCountIR &count, DialectProfile target, const ModelStatement &query,
                     ModelExpression &result, std::vector<ModelExpression> &appended,
                     std::size_t nodeLimit, bool windowed);
std::string canonicalTargetCastType(DialectProfile target, std::string_view rawType);
std::string canonicalTargetFunction(DialectProfile target, std::string_view rawFn);
std::string_view canonicalExceptKeyword(DialectProfile target);

struct TrinoUnnestExpressions {
  std::vector<ModelExpression> &appended;
  std::size_t nodeLimit;
  std::set<ExprId> arrayCasts;
  std::set<ExprId> binaryLiterals;
};
const char *postgresScalarArrayElement(const SqlType &type);

struct LowerQueryExpressionsContext {
  ModelProgram &model;
  ModelStatement &q;
  Dialect source;
  Dialect target;
  const ConversionOptions &options;
  std::vector<Diagnostic> &errors;
  const ConversionChanges &change;
  const LanguageOptions &targetLanguage;
  bool family;
  bool nativeOracle;
  bool nativeTsql;
  bool nativeMySql;
  bool nativePgCalendar;
  bool dmSource;
  bool legacySqlServer;
  bool firebirdPrecisionEpochChange;
  bool convertLiteralNulls;
  bool wideOffsets;
  std::size_t targetNodeLimit;
  bool countFilterTarget;
  bool postgresOracleWindow;
  bool postgresComparisonMayBeShadowed;
  bool needsStandardSqlServerNulls;
  std::optional<std::vector<bool>> &predicateContext;
  const std::set<ExprId> &windowBases;
  const std::set<ExprId> &transferredWindowCalls;
  const std::set<ExprId> &transferredWindows;
  const std::unordered_set<ExprId> &matrixRewrittenIds;
  const std::set<std::string> &portableCalls;
  std::vector<ModelExpression> &appended;
  const std::set<ExprId> &consumedConstructors;
  TrinoUnnestExpressions &portableUnnest;
  std::function<void(const ModelStatement &, std::vector<WindowOrdering> &, SourceRange)> preserveNullOrderingFn;
  std::function<void(WindowSpec &, SourceRange)> preserveExclusionFn;
  std::function<bool(const ModelExpression &)> transferableTemporal;
  std::function<bool(const ModelExpression &)> transferableNull;
  std::function<bool(const ModelExpression &)> decodeToCase;
  std::function<void(std::vector<std::string> &, SourceRange)> mappedName;
  std::function<void(ModelProgram &, ModelStatement &, ModelExpression &, Dialect, Dialect, std::vector<Diagnostic> &)> convertCastFn;
};
void rewriteQueryExpressions(LowerQueryExpressionsContext &ctx);

struct CstPatchOutcome {
  std::string sql;
  bool losslessPatched = false;
};
CstPatchOutcome applyCstLosslessPatch(
    Dialect source, Dialect target,
    const LanguageOptions &sourceLanguage,
    const LanguageOptions &targetLanguage,
    std::string_view rawSourceSlice,
    const std::string &canonicalSql,
    const ModelProgram &convertedProgram,
    const CatalogSnapshot *verifyCatalog,
    NameResolutionContext verifyNames);

} // namespace conversion_detail

bool lowerTarget(ModelProgram &model, Dialect target,
                 const ConversionOptions &options,
                 std::vector<Diagnostic> &errors,
                 const conversion_detail::ConversionChanges &change,
                 std::vector<FidelityEntry> *fidelityEntries = nullptr);
} // namespace quesail::sql::compiler
