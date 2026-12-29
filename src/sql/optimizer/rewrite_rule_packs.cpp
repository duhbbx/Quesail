// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/smart_advisor.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

std::string lowerAscii(const char *s) {
  std::string out(s ? s : "");
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

RewriteRule makeFunctionRule(std::string id,
                             std::string title,
                             std::vector<std::string> sourceDialects,
                             std::vector<std::string> targetDialects,
                             int priority,
                             FidelityRiskLevel fidelity,
                             std::string pattern,
                             std::string replacement,
                             std::optional<std::size_t> minArgs,
                             std::optional<std::size_t> maxArgs,
                             std::string note) {
  RewriteRule rule;
  rule.id = std::move(id);
  rule.title = std::move(title);
  rule.sourceDialects = std::move(sourceDialects);
  rule.targetDialects = std::move(targetDialects);
  rule.priority = priority;
  rule.enabled = true;
  rule.matchKind = RewriteMatchKind::FunctionCall;
  rule.fidelity = fidelity;
  rule.where.minArgs = minArgs;
  rule.where.maxArgs = maxArgs;
  rule.pattern = std::move(pattern);
  rule.replacement = std::move(replacement);
  rule.note = std::move(note);
  return rule;
}

RewriteRule makeKeywordRule(std::string id,
                            std::string title,
                            std::vector<std::string> sourceDialects,
                            std::vector<std::string> targetDialects,
                            int priority,
                            FidelityRiskLevel fidelity,
                            std::string pattern,
                            std::string replacement,
                            std::string note) {
  RewriteRule rule;
  rule.id = std::move(id);
  rule.title = std::move(title);
  rule.sourceDialects = std::move(sourceDialects);
  rule.targetDialects = std::move(targetDialects);
  rule.priority = priority;
  rule.enabled = true;
  rule.matchKind = RewriteMatchKind::KeywordSequence;
  rule.fidelity = fidelity;
  rule.pattern = std::move(pattern);
  rule.replacement = std::move(replacement);
  rule.note = std::move(note);
  return rule;
}

RewriteRule makeRegexRule(std::string id,
                          std::string title,
                          std::vector<std::string> sourceDialects,
                          std::vector<std::string> targetDialects,
                          int priority,
                          FidelityRiskLevel fidelity,
                          std::string pattern,
                          std::string replacement,
                          std::string note) {
  RewriteRule rule;
  rule.id = std::move(id);
  rule.title = std::move(title);
  rule.sourceDialects = std::move(sourceDialects);
  rule.targetDialects = std::move(targetDialects);
  rule.priority = priority;
  rule.enabled = true;
  rule.matchKind = RewriteMatchKind::Regex;
  rule.fidelity = fidelity;
  rule.pattern = std::move(pattern);
  rule.replacement = std::move(replacement);
  rule.note = std::move(note);
  return rule;
}

bool dialectInList(const std::vector<std::string> &list, const std::string &name) {
  if (list.empty()) return true;
  return std::find(list.begin(), list.end(), name) != list.end();
}

} // namespace

RewriteRulePack builtinOptimizationRewritePack(compiler::Dialect dialect) {
  RewriteRulePack pack;
  pack.name = "quesail-builtin-optimization";
  pack.version = "1.0.0";
  pack.description =
      "Dialect-aware SQL optimization and ANSI normalization rewrite rules.";

  const std::string active = lowerAscii(compiler::dialectName(dialect));
  const std::vector<std::string> selfOnly = {active};
  const std::vector<std::string> mysqlFamily = {"mysql", "mariadb", "oceanbase", "tidb"};
  const std::vector<std::string> ifnullDialects = {"mysql", "mariadb", "oceanbase", "tidb", "sqlite"};
  const std::vector<std::string> offsetDialects = {
      "postgresql", "mysql", "mariadb", "oceanbase", "tidb", "sqlite"};

  auto addRule = [&](RewriteRule rule) {
    if (dialectInList(rule.sourceDialects, active)) {
      pack.rules.push_back(std::move(rule));
    }
  };

  // Standardize vendor-specific null-coalescing helpers to ANSI COALESCE.
  if (dialectInList(ifnullDialects, active)) {
    addRule(makeFunctionRule(
        "opt-ifnull-to-coalesce",
        "IFNULL -> COALESCE",
        selfOnly,
        selfOnly,
        20,
        FidelityRiskLevel::Exact,
        "IFNULL",
        "COALESCE(${args})",
        2,
        2,
        "ANSI COALESCE(a, b) is semantically equivalent to IFNULL(a, b) and improves portability."));
  }

  if (active == "oracle") {
    addRule(makeFunctionRule(
        "opt-nvl-to-coalesce",
        "NVL -> COALESCE",
        {"oracle"},
        {"oracle"},
        20,
        FidelityRiskLevel::Exact,
        "NVL",
        "COALESCE(${args})",
        2,
        2,
        "COALESCE short-circuits evaluation of the second argument and follows ANSI SQL."));

    addRule(makeFunctionRule(
        "opt-nvl2-to-case",
        "NVL2 -> CASE WHEN",
        {"oracle"},
        {"oracle"},
        18,
        FidelityRiskLevel::Exact,
        "NVL2",
        "CASE WHEN $1 IS NOT NULL THEN $2 ELSE $3 END",
        3,
        3,
        "Replaces Oracle-specific NVL2 with ANSI CASE expression for clarity and portability."));
  }

  if (active == "sqlserver") {
    addRule(makeFunctionRule(
        "opt-isnull-to-coalesce",
        "ISNULL -> COALESCE",
        {"sqlserver"},
        {"sqlserver"},
        18,
        FidelityRiskLevel::SemanticDiff,
        "ISNULL",
        "COALESCE(${args})",
        2,
        2,
        "ISNULL truncates/coerces to the first argument type; COALESCE follows SQL type precedence."));
  }

  if (dialectInList(mysqlFamily, active)) {
    addRule(makeFunctionRule(
        "opt-if-to-case",
        "IF(cond, a, b) -> CASE WHEN",
        selfOnly,
        selfOnly,
        14,
        FidelityRiskLevel::SemanticDiff,
        "IF",
        "CASE WHEN $1 THEN $2 ELSE $3 END",
        3,
        3,
        "Converts MySQL 3-argument IF() to ANSI CASE. Verify implicit numeric/string truthiness."));
  }

  // Universal COUNT(1) -> COUNT(*) normalization.
  addRule(makeRegexRule(
      "opt-count-one-to-star",
      "COUNT(1) -> COUNT(*)",
      {},
      {},
      16,
      FidelityRiskLevel::Exact,
      "\\b[Cc][Oo][Uu][Nn][Tt]\\s*\\(\\s*1\\s*\\)",
      "COUNT(*)",
      "COUNT(*) and COUNT(1) count the same rows; COUNT(*) expresses row-count intent directly."));

  // Redundant DISTINCT inside EXISTS subquery.
  addRule(makeRegexRule(
      "opt-exists-drop-distinct",
      "EXISTS (SELECT DISTINCT ...) -> EXISTS (SELECT ...)",
      {},
      {},
      15,
      FidelityRiskLevel::Exact,
      "([Ee][Xx][Ii][Ss][Tt][Ss]\\s*\\(\\s*[Ss][Ee][Ll][Ee][Cc][Tt])\\s+[Dd][Ii][Ss][Tt][Ii][Nn][Cc][Tt]\\b",
      "$1",
      "EXISTS only checks row presence, so DISTINCT inside the subquery adds unnecessary deduplication."));

  // EXISTS (SELECT * FROM ...) -> EXISTS (SELECT 1 FROM ...).
  addRule(makeRegexRule(
      "opt-exists-select-star-to-one",
      "EXISTS (SELECT * ...) -> EXISTS (SELECT 1 ...)",
      {},
      {},
      14,
      FidelityRiskLevel::Exact,
      "([Ee][Xx][Ii][Ss][Tt][Ss]\\s*\\(\\s*[Ss][Ee][Ll][Ee][Cc][Tt]\\s+)\\*(?=\\s)",
      "$11",
      "Projecting a constant 1 clarifies semi-join existence semantics without expanding table columns."));

  // Tautology/contradiction cleanup often left behind by dynamic query builders.
  addRule(makeRegexRule(
      "opt-where-one-eq-one-and",
      "WHERE 1=1 AND ... -> WHERE ...",
      {},
      {},
      13,
      FidelityRiskLevel::Exact,
      "\\b([Ww][Hh][Ee][Rr][Ee])\\s+1\\s*=\\s*1\\s+[Aa][Nn][Dd]\\s+",
      "$1 ",
      "Removes leading tautological 1 = 1 predicate before real filter conditions."));

  addRule(makeRegexRule(
      "opt-and-one-eq-one",
      "AND 1=1 -> (remove)",
      {},
      {},
      12,
      FidelityRiskLevel::Exact,
      "\\s+[Aa][Nn][Dd]\\s+1\\s*=\\s*1(?=\\s|$|;|\\))",
      "",
      "Removes redundant tautological conjunction 1 = 1."));

  addRule(makeRegexRule(
      "opt-or-one-eq-zero",
      "OR 1=0 -> (remove)",
      {},
      {},
      12,
      FidelityRiskLevel::Exact,
      "\\s+[Oo][Rr]\\s+1\\s*=\\s*0(?=\\s|$|;|\\))",
      "",
      "Removes unreachable contradiction branch OR 1 = 0."));

  if (dialectInList(offsetDialects, active)) {
    addRule(makeRegexRule(
        "opt-offset-zero",
        "OFFSET 0 -> (remove)",
        selfOnly,
        selfOnly,
        10,
        FidelityRiskLevel::Exact,
        "\\s+[Oo][Ff][Ff][Ss][Ee][Tt]\\s+0(?=\\s|$|;|\\))",
        "",
        "OFFSET 0 skips zero rows and can be omitted for cleaner pagination SQL."));
  }

  return pack;
}

RewriteRulePack builtinCrossDialectRewritePack(compiler::Dialect source,
                                               compiler::Dialect target) {
  RewriteRulePack pack;
  pack.name = "quesail-builtin-cross-dialect";
  pack.version = "1.0.0";
  pack.description =
      "Cross-dialect SQL compatibility rules for MySQL, PostgreSQL, Oracle/Dameng, SQL Server, and SQLite.";

  const std::string srcName = lowerAscii(compiler::dialectName(source));
  const std::string dstName = lowerAscii(compiler::dialectName(target));

  // Common dialect groups (note: Dameng uses Dialect::Oracle + SqlExtension::Dameng).
  const std::vector<std::string> mysqlGroup = {"mysql", "mariadb", "oceanbase", "tidb"};
  const std::vector<std::string> ifnullGroup = {"mysql", "mariadb", "oceanbase", "tidb", "sqlite"};
  const std::vector<std::string> allTargetsExceptOracle = {
      "postgresql", "mysql", "mariadb", "oceanbase", "tidb", "sqlserver", "sqlite"};
  const std::vector<std::string> allTargetsExceptSqlServer = {
      "postgresql", "mysql", "mariadb", "oceanbase", "tidb", "oracle", "sqlite"};
  const std::vector<std::string> allTargetsExceptMysql = {
      "postgresql", "oracle", "sqlserver", "sqlite"};
  const std::vector<std::string> limitGroup = {
      "postgresql", "mysql", "mariadb", "oceanbase", "tidb", "sqlite"};

  auto addRule = [&](RewriteRule rule) {
    if (dialectInList(rule.sourceDialects, srcName) &&
        dialectInList(rule.targetDialects, dstName)) {
      pack.rules.push_back(std::move(rule));
    }
  };

  // --- Null-handling functions ---
  addRule(makeFunctionRule(
      "xlat-ifnull-to-coalesce",
      "IFNULL -> COALESCE",
      ifnullGroup,
      {"postgresql", "oracle", "sqlserver"},
      25,
      FidelityRiskLevel::Exact,
      "IFNULL",
      "COALESCE(${args})",
      2,
      2,
      "Replaces MySQL/SQLite IFNULL() with standard COALESCE()."));

  addRule(makeFunctionRule(
      "xlat-nvl-to-coalesce",
      "NVL -> COALESCE",
      {"oracle"},
      allTargetsExceptOracle,
      25,
      FidelityRiskLevel::Exact,
      "NVL",
      "COALESCE(${args})",
      2,
      2,
      "Replaces Oracle/Dameng NVL() with standard COALESCE()."));

  addRule(makeFunctionRule(
      "xlat-nvl2-to-case",
      "NVL2 -> CASE WHEN",
      {"oracle"},
      allTargetsExceptOracle,
      24,
      FidelityRiskLevel::Exact,
      "NVL2",
      "CASE WHEN $1 IS NOT NULL THEN $2 ELSE $3 END",
      3,
      3,
      "Replaces Oracle/Dameng NVL2(e, a, b) with portable CASE WHEN."));

  addRule(makeFunctionRule(
      "xlat-isnull-to-coalesce",
      "ISNULL -> COALESCE",
      {"sqlserver"},
      allTargetsExceptSqlServer,
      25,
      FidelityRiskLevel::SemanticDiff,
      "ISNULL",
      "COALESCE(${args})",
      2,
      2,
      "SQL Server ISNULL coerces result to the first argument type/length; COALESCE uses common type promotion."));

  // --- String length and substring functions ---
  addRule(makeFunctionRule(
      "xlat-len-to-length",
      "LEN -> LENGTH",
      {"sqlserver"},
      allTargetsExceptSqlServer,
      20,
      FidelityRiskLevel::SemanticDiff,
      "LEN",
      "LENGTH(${args})",
      1,
      1,
      "SQL Server LEN() excludes trailing spaces while LENGTH() counts them."));

  addRule(makeFunctionRule(
      "xlat-length-to-len",
      "LENGTH -> LEN",
      {"postgresql", "oracle", "mysql", "mariadb", "oceanbase", "tidb", "sqlite"},
      {"sqlserver"},
      20,
      FidelityRiskLevel::SemanticDiff,
      "LENGTH",
      "LEN(${args})",
      1,
      1,
      "SQL Server LEN() excludes trailing spaces; wrap with DATALENGTH/RTRIM review if trailing spaces matter."));

  addRule(makeFunctionRule(
      "xlat-char-length-to-length",
      "CHAR_LENGTH -> LENGTH",
      {"mysql", "mariadb", "oceanbase", "tidb", "postgresql"},
      {"oracle", "sqlite"},
      20,
      FidelityRiskLevel::Exact,
      "CHAR_LENGTH",
      "LENGTH(${args})",
      1,
      1,
      "Maps CHAR_LENGTH() to LENGTH() in Oracle/Dameng and SQLite."));

  addRule(makeFunctionRule(
      "xlat-char-length-to-len",
      "CHAR_LENGTH -> LEN",
      {"mysql", "mariadb", "oceanbase", "tidb", "postgresql"},
      {"sqlserver"},
      20,
      FidelityRiskLevel::SemanticDiff,
      "CHAR_LENGTH",
      "LEN(${args})",
      1,
      1,
      "SQL Server LEN() ignores trailing spaces."));

  addRule(makeFunctionRule(
      "xlat-substr-to-substring",
      "SUBSTR -> SUBSTRING",
      {"oracle", "sqlite", "mysql", "mariadb", "oceanbase", "tidb", "postgresql"},
      {"sqlserver"},
      20,
      FidelityRiskLevel::SemanticDiff,
      "SUBSTR",
      "SUBSTRING(${args})",
      2,
      3,
      "SQL Server SUBSTRING requires 3 arguments (expr, start, length); review 2-argument calls."));

  addRule(makeFunctionRule(
      "xlat-substring-to-substr",
      "SUBSTRING -> SUBSTR",
      {"sqlserver", "postgresql", "mysql", "mariadb", "oceanbase", "tidb"},
      {"oracle", "sqlite"},
      20,
      FidelityRiskLevel::SemanticDiff,
      "SUBSTRING",
      "SUBSTR(${args})",
      2,
      3,
      "Verifies start index base (1-based) and NULL/empty-string behavior on target dialect."));

  addRule(makeFunctionRule(
      "xlat-instr-to-strpos",
      "INSTR -> STRPOS",
      {"mysql", "oracle", "sqlite"},
      {"postgresql"},
      18,
      FidelityRiskLevel::Exact,
      "INSTR",
      "STRPOS(${args})",
      2,
      2,
      "Maps 2-argument INSTR(str, substr) to PostgreSQL STRPOS(str, substr)."));

  addRule(makeFunctionRule(
      "xlat-charindex-to-strpos",
      "CHARINDEX -> STRPOS",
      {"sqlserver"},
      {"postgresql"},
      18,
      FidelityRiskLevel::SemanticDiff,
      "CHARINDEX",
      "STRPOS($2, $1)",
      2,
      2,
      "Swaps CHARINDEX(substr, str) argument order to PostgreSQL STRPOS(str, substr). Check case sensitivity."));

  // --- Current timestamp / date functions ---
  addRule(makeFunctionRule(
      "xlat-now-to-current-timestamp",
      "NOW() -> CURRENT_TIMESTAMP",
      {"mysql", "mariadb", "oceanbase", "tidb", "postgresql"},
      {"oracle", "sqlserver"},
      18,
      FidelityRiskLevel::Exact,
      "NOW",
      "CURRENT_TIMESTAMP",
      0,
      0,
      "Maps NOW() to ANSI CURRENT_TIMESTAMP."));

  addRule(makeFunctionRule(
      "xlat-now-to-sqlite-current-timestamp",
      "NOW() -> CURRENT_TIMESTAMP",
      {"mysql", "mariadb", "oceanbase", "tidb", "postgresql"},
      {"sqlite"},
      18,
      FidelityRiskLevel::SemanticDiff,
      "NOW",
      "CURRENT_TIMESTAMP",
      0,
      0,
      "SQLite CURRENT_TIMESTAMP returns UTC text formatted as 'YYYY-MM-DD HH:MM:SS'."));

  addRule(makeFunctionRule(
      "xlat-getdate-to-current-timestamp",
      "GETDATE() -> CURRENT_TIMESTAMP",
      {"sqlserver"},
      allTargetsExceptSqlServer,
      18,
      FidelityRiskLevel::Exact,
      "GETDATE",
      "CURRENT_TIMESTAMP",
      0,
      0,
      "Replaces SQL Server GETDATE() with ANSI CURRENT_TIMESTAMP."));

  addRule(makeKeywordRule(
      "xlat-sysdate-to-current-timestamp",
      "SYSDATE -> CURRENT_TIMESTAMP",
      {"oracle"},
      allTargetsExceptOracle,
      18,
      FidelityRiskLevel::SemanticDiff,
      "SYSDATE",
      "CURRENT_TIMESTAMP",
      "Oracle SYSDATE returns server local date/time without time zone; verify session timezone semantics."));

  addRule(makeFunctionRule(
      "xlat-curdate-to-current-date",
      "CURDATE() -> CURRENT_DATE",
      mysqlGroup,
      {"postgresql", "oracle", "sqlserver", "sqlite"},
      18,
      FidelityRiskLevel::Exact,
      "CURDATE",
      "CURRENT_DATE",
      0,
      0,
      "Replaces MySQL CURDATE() with ANSI CURRENT_DATE."));

  // --- Conditional & math helpers ---
  addRule(makeFunctionRule(
      "xlat-if-to-case",
      "IF(cond, a, b) -> CASE WHEN",
      mysqlGroup,
      allTargetsExceptMysql,
      16,
      FidelityRiskLevel::SemanticDiff,
      "IF",
      "CASE WHEN $1 THEN $2 ELSE $3 END",
      3,
      3,
      "Converts MySQL IF() to ANSI CASE WHEN. Verify implicit truthiness conversion."));

  addRule(makeFunctionRule(
      "xlat-ceiling-to-ceil",
      "CEILING -> CEIL",
      {"sqlserver"},
      {"oracle", "sqlite"},
      15,
      FidelityRiskLevel::Exact,
      "CEILING",
      "CEIL(${args})",
      1,
      1,
      "Maps SQL Server CEILING() to Oracle/Dameng or SQLite CEIL()."));

  addRule(makeFunctionRule(
      "xlat-ceil-to-ceiling",
      "CEIL -> CEILING",
      {"oracle", "postgresql", "mysql", "mariadb", "sqlite"},
      {"sqlserver"},
      15,
      FidelityRiskLevel::Exact,
      "CEIL",
      "CEILING(${args})",
      1,
      1,
      "Maps CEIL() to SQL Server CEILING()."));

  // --- Pagination advisory rules (manual review) ---
  addRule(makeRegexRule(
      "xlat-tsql-top-advisory",
      "TOP N -> LIMIT N (advisory)",
      {"sqlserver"},
      limitGroup,
      5,
      FidelityRiskLevel::ManualReview,
      "\\b([Ss][Ee][Ll][Ee][Cc][Tt]\\s+)[Tt][Oo][Pp]\\s+\\(?\\s*(\\d+)\\s*\\)?",
      "$1/* TOP $2 -> append LIMIT $2 */",
      "Move TOP $2 to trailing LIMIT $2 clause after ORDER BY (manual review required)."));

  addRule(makeRegexRule(
      "xlat-limit-to-fetch-first",
      "LIMIT N -> FETCH FIRST N ROWS ONLY",
      limitGroup,
      {"oracle"},
      5,
      FidelityRiskLevel::Exact,
      "\\b[Ll][Ii][Mm][Ii][Tt]\\s+(\\d+)\\b",
      "FETCH FIRST $1 ROWS ONLY",
      "Converts MySQL/PostgreSQL/SQLite LIMIT N to ANSI / Oracle 12c+ / Dameng FETCH FIRST N ROWS ONLY."));

  addRule(makeRegexRule(
      "xlat-limit-to-tsql-fetch-advisory",
      "LIMIT N -> FETCH NEXT N ROWS ONLY (advisory)",
      limitGroup,
      {"sqlserver"},
      5,
      FidelityRiskLevel::ManualReview,
      "\\b[Ll][Ii][Mm][Ii][Tt]\\s+(\\d+)\\b",
      "OFFSET 0 ROWS FETCH NEXT $1 ROWS ONLY",
      "SQL Server OFFSET/FETCH requires an ORDER BY clause; verify ordering before applying."));

  return pack;
}

} // namespace quesail::sql::optimizer
