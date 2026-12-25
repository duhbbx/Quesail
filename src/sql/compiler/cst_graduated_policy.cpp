// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_graduated_policy.hpp"
#include "cst_model_lowering_internal.hpp"
#include "quesail/sql/compiler/dialect_keyword_table.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <vector>

namespace quesail::sql::compiler {
namespace {

using cst_model_detail::TokenSlice;
using cst_model_detail::eqUpper;
using cst_model_detail::isIdentToken;

bool eqAsciiUpper(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const char ca = (a[i] >= 'a' && a[i] <= 'z') ? static_cast<char>(a[i] - 32) : a[i];
    if (ca != b[i]) return false;
  }
  return true;
}

void collectGreenTokens(const cst::GreenNode &node, std::vector<const cst::GreenToken *> &out) {
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const cst::GreenToken>>(ch);
      if (tk && tk->tokenKind != TokenKind::Comment && tk->tokenKind != TokenKind::End) {
        out.push_back(tk.get());
      }
    } else if (const auto &nd = std::get<std::shared_ptr<const cst::GreenNode>>(ch)) {
      collectGreenTokens(*nd, out);
    }
  }
}

} // namespace

bool isStrictCstGraduated(Dialect dialect, const LanguageOptions &options) noexcept {
  const std::string_view name = dialectSpecFor(dialect).canonicalName;
  if (name == "iotdb-tree" || name == "cassandra" || name == "couchbase" ||
      name == "cubrid" || name == "derby" || name == "exasol" ||
      name == "informix" || name == "ksqldb" || name == "pinot" ||
      name == "sap-hana" || name == "ydb") {
    return false;
  }
  if (name == "h2" && options.extension != SqlExtension::None) return false;
  if (options.extension == SqlExtension::Db2ForI ||
      options.extension == SqlExtension::Db2ForISystem ||
      options.extension == SqlExtension::BigQuery ||
      options.extension == SqlExtension::Spanner ||
      options.extension == SqlExtension::Dolt ||
      options.extension == SqlExtension::Doltgres ||
      options.extension == SqlExtension::EdbAdvancedServer ||
      options.extension == SqlExtension::GBase8s ||
      options.extension == SqlExtension::Vitess ||
      options.extension == SqlExtension::Yellowbrick) {
    return false;
  }
  return true;
}

bool isGraduatedDialectEligible(Dialect dialect,
                                const cst::GreenNode &green,
                                const CatalogSnapshot *catalog,
                                const LanguageOptions &options) {
  const std::string_view canon = dialectSpecFor(dialect).canonicalName;
  const bool isMySql = (canon == "mysql" || canon == "mariadb" ||
                        canon == "tidb" || canon == "oceanbase");
  const bool isMariaDb = (canon == "mariadb");
  const bool isTiDb = (canon == "tidb");
  const bool isOceanBase = (canon == "oceanbase");
  const bool isSqlServer = (canon == "sqlserver");
  const bool isOracle = (canon == "oracle");
  const bool isSnowflake = (canon == "snowflake");
  const bool isH2 = (canon == "h2");
  const bool isDb2 = (canon == "db2");
  const bool isFirebird = (canon == "firebird");
  const bool isDameng = (options.extension == SqlExtension::Dameng);
  const bool isClickHouse = (options.extension == SqlExtension::ClickHouse);
  const bool isCockroachDb = (options.extension == SqlExtension::CockroachDb);
  const bool isDuckDb = (options.extension == SqlExtension::DuckDb);
  const bool isDoris = (options.extension == SqlExtension::Doris);
  const bool isSparkSql = (canon == "sparksql");
  const bool isStarRocks = (options.extension == SqlExtension::StarRocks);
  const bool requiresFromClause = (isOracle || isDb2 || isFirebird || isDameng);
  std::vector<const cst::GreenToken *> toks;
  toks.reserve(64);
  collectGreenTokens(green, toks);
  if (toks.empty()) return false;
  const std::string_view head = toks.front()->text;
  if (toks.front()->tokenKind != TokenKind::Word) return false;
  const bool isSelect = eqAsciiUpper(head, "SELECT");
  if (!(isSelect ||
        eqAsciiUpper(head, "INSERT") || eqAsciiUpper(head, "UPDATE") ||
        eqAsciiUpper(head, "DELETE"))) {
    return false;
  }
  if (requiresFromClause && eqAsciiUpper(head, "INSERT") && toks.size() > 1 &&
      !eqAsciiUpper(toks[1]->text, "INTO")) {
    return false;
  }
  if (isClickHouse || isCockroachDb || isDameng || isFirebird || isDuckDb ||
      isSparkSql || isStarRocks || isDoris || isDb2) {
    int pDepth = 0;
    for (std::size_t k = 0; k < toks.size(); ++k) {
      const std::string_view tx = toks[k]->text;
      if (tx == "(") ++pDepth;
      else if (tx == ")" && pDepth > 0) --pDepth;
      if (isDb2 && (eqAsciiUpper(tx, "UR") || eqAsciiUpper(tx, "CS") ||
                    eqAsciiUpper(tx, "RS") || eqAsciiUpper(tx, "RR") ||
                    eqAsciiUpper(tx, "WITH") || eqAsciiUpper(tx, "FETCH") ||
                    eqAsciiUpper(tx, "OPTIMIZE") || eqAsciiUpper(tx, "SYSIBM"))) return false;
      if (isClickHouse && (eqAsciiUpper(tx, "FILL") || eqAsciiUpper(tx, "INTERPOLATE") ||
                           eqAsciiUpper(tx, "PREWHERE") || eqAsciiUpper(tx, "FINAL") ||
                           eqAsciiUpper(tx, "FORMAT") || eqAsciiUpper(tx, "SETTINGS") ||
                           eqAsciiUpper(tx, "INF") || eqAsciiUpper(tx, "NAN") ||
                           (pDepth > 0 && eqAsciiUpper(tx, "AS")))) return false;
      if (isCockroachDb && (eqAsciiUpper(tx, "SYSTEM") || (pDepth > 0 && tx == "*"))) return false;
      if (isDameng && (eqAsciiUpper(tx, "DATEADD") || eqAsciiUpper(tx, "BIGDATEDIFF") ||
                       eqAsciiUpper(tx, "DATEDIFF") || eqAsciiUpper(tx, "DATEPART") ||
                       eqAsciiUpper(tx, "TIMESTAMPADD") || eqAsciiUpper(tx, "TIMESTAMPDIFF"))) return false;
      if (isFirebird && (eqAsciiUpper(tx, "RDB$ERROR") || eqAsciiUpper(tx, "FIRST") ||
                         eqAsciiUpper(tx, "SKIP") || eqAsciiUpper(tx, "OCTET_LENGTH") ||
                         toks[k]->tokenKind == TokenKind::BinaryLiteral ||
                         (toks[k]->tokenKind == TokenKind::String &&
                          (tx.find("/*") != std::string_view::npos ||
                           tx.find("--") != std::string_view::npos ||
                           tx.find('\n') != std::string_view::npos ||
                           tx.find('\r') != std::string_view::npos)) ||
                         (toks[k]->tokenKind == TokenKind::String && tx.size() >= 2 &&
                          (tx[0] == 'X' || tx[0] == 'x') && tx[1] == '\'') ||
                         (toks[k]->tokenKind == TokenKind::Word &&
                          (eqAsciiUpper(tx, "X") || (!tx.empty() && tx[0] == '_')) &&
                          k + 1 < toks.size() && toks[k + 1]->tokenKind == TokenKind::String))) return false;
      if (isDuckDb && (tx == ":" || tx == "!" || eqAsciiUpper(tx, "EXCLUDE") ||
                       eqAsciiUpper(tx, "REPLACE") || eqAsciiUpper(tx, "RENAME") ||
                       eqAsciiUpper(tx, "COLUMNS"))) return false;
      if (isDuckDb && k >= 4 && toks[k - 1]->text == "." && toks[k - 3]->text == ".") return false;
      if (isDoris && (eqAsciiUpper(tx, "TRY_CAST") || (pDepth > 0 && tx == "*"))) return false;
      if (isStarRocks && eqAsciiUpper(tx, "EXCLUDE")) return false;
      if (isSparkSql && (eqAsciiUpper(tx, "SORT") || eqAsciiUpper(tx, "CLUSTER") ||
                         eqAsciiUpper(tx, "DISTRIBUTE") || eqAsciiUpper(tx, "MAP") ||
                         eqAsciiUpper(tx, "STRUCT") ||
                         (toks[k]->tokenKind == TokenKind::Number &&
                          tx.find_first_of("yYsSlLbBdDfF") != std::string_view::npos) ||
                         (k > 0 && toks[k - 1]->text == "." && !tx.empty() &&
                          tx[0] >= '0' && tx[0] <= '9'))) return false;
    }
  }
  int parenDepth = 0;
  bool inFrom = false;
  bool sawFrom = false;
  bool inOn = false;
  bool sawCommaInFrom = false;
  bool inLimit = false;
  bool inWhereOrOrder = false;
  bool inOrderBy = false;
  bool pendingJoinCond = false;
  bool sawJoinModifierNoCond = false;
  bool sawCmpInGroup = false;
  bool pendingBetweenAnd = false;
  bool sawGroupBy = false;
  bool inGroupBy = false;
  int parenCmpCount[16] = {};
  for (std::size_t i = 0; i < toks.size(); ++i) {
    const auto *t = toks[i];
    const std::string_view tx = t->text;
    // Preserve exact PG/MySQL quoting & identifier rules via legacy frontend.
    if (t->tokenKind == TokenKind::Identifier || (!tx.empty() && (tx.front() == '"' || (isMySql && tx.front() == '`')))) {
      return false;
    }
    if ((tx == ")" && i + 1 < toks.size() && toks[i + 1]->text == ".") ||
        (eqAsciiUpper(tx, "ROW") && i + 1 < toks.size() && toks[i + 1]->text == "(")) {
      return false;
    }
    if ((isMySql || isFirebird) && t->tokenKind == TokenKind::String && i + 1 < toks.size() &&
        toks[i + 1]->tokenKind == TokenKind::String) {
      return false;
    }
    if (isMySql && t->tokenKind == TokenKind::Symbol &&
        (tx == "@" || tx == ":" || tx == "^" || tx == "&" || tx == "|" || tx == "\\" || tx == "!")) {
      return false;
    }
    if (isMySql && t->tokenKind == TokenKind::Word &&
        (eqAsciiUpper(tx, "STRAIGHT_JOIN") || eqAsciiUpper(tx, "SQL_CALC_FOUND_ROWS") ||
         eqAsciiUpper(tx, "SQL_SMALL_RESULT") || eqAsciiUpper(tx, "SQL_BIG_RESULT") ||
         eqAsciiUpper(tx, "SQL_BUFFER_RESULT") || eqAsciiUpper(tx, "SQL_NO_CACHE") ||
         eqAsciiUpper(tx, "SQL_CACHE") || eqAsciiUpper(tx, "HIGH_PRIORITY") ||
         eqAsciiUpper(tx, "LOW_PRIORITY") || eqAsciiUpper(tx, "DELAYED") ||
         eqAsciiUpper(tx, "QUICK") || eqAsciiUpper(tx, "IGNORE") ||
         eqAsciiUpper(tx, "REPLACE") || eqAsciiUpper(tx, "DUPLICATE") ||
         eqAsciiUpper(tx, "DIV") || eqAsciiUpper(tx, "MOD") || eqAsciiUpper(tx, "XOR") ||
         eqAsciiUpper(tx, "REGEXP") || eqAsciiUpper(tx, "RLIKE") ||
         eqAsciiUpper(tx, "SOUNDS") || eqAsciiUpper(tx, "MATCH") ||
         eqAsciiUpper(tx, "AGAINST") || eqAsciiUpper(tx, "LOCK") ||
         eqAsciiUpper(tx, "SHARE") || eqAsciiUpper(tx, "USE") ||
         eqAsciiUpper(tx, "FORCE") || eqAsciiUpper(tx, "INDEX") ||
         eqAsciiUpper(tx, "KEY") || eqAsciiUpper(tx, "PARTITION") ||
         eqAsciiUpper(tx, "DUAL") || eqAsciiUpper(tx, "OUTFILE") ||
         eqAsciiUpper(tx, "DUMPFILE") || eqAsciiUpper(tx, "PROCEDURE") ||
         eqAsciiUpper(tx, "ROLLUP") || eqAsciiUpper(tx, "GROUP_CONCAT") ||
         eqAsciiUpper(tx, "SEPARATOR") || eqAsciiUpper(tx, "CONVERT") ||
         eqAsciiUpper(tx, "CHARSET") || eqAsciiUpper(tx, "CHARACTER") ||
         eqAsciiUpper(tx, "MEMBER") || eqAsciiUpper(tx, "QUALIFY") ||
         eqAsciiUpper(tx, "WITH") || eqAsciiUpper(tx, "SUBSTR") ||
         eqAsciiUpper(tx, "TRIM") || eqAsciiUpper(tx, "CAST") ||
         eqAsciiUpper(tx, "JSON_TABLE") ||
         eqAsciiUpper(tx, "BIT_AND") || eqAsciiUpper(tx, "BIT_OR") ||
         eqAsciiUpper(tx, "BIT_XOR") || eqAsciiUpper(tx, "STD") ||
         eqAsciiUpper(tx, "STDDEV") || eqAsciiUpper(tx, "STDDEV_POP") ||
         eqAsciiUpper(tx, "STDDEV_SAMP") || eqAsciiUpper(tx, "VAR_POP") ||
         eqAsciiUpper(tx, "VAR_SAMP") || eqAsciiUpper(tx, "VARIANCE") ||
         eqAsciiUpper(tx, "JSON_ARRAYAGG") || eqAsciiUpper(tx, "JSON_OBJECTAGG") ||
         eqAsciiUpper(tx, "CURTIME") || eqAsciiUpper(tx, "CURRENT_TIME") ||
         eqAsciiUpper(tx, "NOW") || eqAsciiUpper(tx, "SYSDATE") ||
         eqAsciiUpper(tx, "LOCALTIME") || eqAsciiUpper(tx, "LOCALTIMESTAMP") ||
         eqAsciiUpper(tx, "CURRENT_TIMESTAMP") || eqAsciiUpper(tx, "CURDATE") ||
         eqAsciiUpper(tx, "CURRENT_DATE") || eqAsciiUpper(tx, "TIMESTAMPDIFF") ||
         eqAsciiUpper(tx, "TIMESTAMPADD") || eqAsciiUpper(tx, "DATE_ADD") ||
         eqAsciiUpper(tx, "DATE_SUB") || eqAsciiUpper(tx, "ADDDATE") ||
         eqAsciiUpper(tx, "SUBDATE") || eqAsciiUpper(tx, "DATEDIFF") ||
         eqAsciiUpper(tx, "ADDTIME") || eqAsciiUpper(tx, "SUBTIME") ||
         eqAsciiUpper(tx, "TIMEDIFF") || eqAsciiUpper(tx, "IF") ||
         eqAsciiUpper(tx, "IFNULL") || eqAsciiUpper(tx, "FULL"))) {
      return false;
    }
    if (isMariaDb && t->tokenKind == TokenKind::Word &&
        (eqAsciiUpper(tx, "MINUS") || eqAsciiUpper(tx, "SEQUENCE") ||
         eqAsciiUpper(tx, "NEXTVAL") || eqAsciiUpper(tx, "LASTVAL") ||
         eqAsciiUpper(tx, "PREVIOUS") || eqAsciiUpper(tx, "SYSTEM_TIME") ||
         eqAsciiUpper(tx, "VERSIONING") || eqAsciiUpper(tx, "CONNECT") ||
         eqAsciiUpper(tx, "PRIOR") || eqAsciiUpper(tx, "START") ||
         eqAsciiUpper(tx, "ROWNUM") || eqAsciiUpper(tx, "DECODE") ||
         eqAsciiUpper(tx, "NVL") || eqAsciiUpper(tx, "ORACLE") ||
         eqAsciiUpper(tx, "HISTORY") || eqAsciiUpper(tx, "PERIOD") ||
         eqAsciiUpper(tx, "SETVAL"))) {
      return false;
    }
    if (isTiDb && t->tokenKind == TokenKind::Word &&
        (eqAsciiUpper(tx, "TIDB") || eqAsciiUpper(tx, "PLACEMENT") ||
         eqAsciiUpper(tx, "FLASHBACK") || eqAsciiUpper(tx, "TIFLASH") ||
         eqAsciiUpper(tx, "TIKV") || eqAsciiUpper(tx, "AUTO_RANDOM") ||
         eqAsciiUpper(tx, "SHARD_ROW_ID_BITS") || eqAsciiUpper(tx, "CLUSTERED") ||
         eqAsciiUpper(tx, "NONCLUSTERED") || eqAsciiUpper(tx, "STALENESS") ||
         eqAsciiUpper(tx, "SNAPSHOT") || eqAsciiUpper(tx, "SEQUENCE") ||
         eqAsciiUpper(tx, "NEXTVAL") || eqAsciiUpper(tx, "LASTVAL") ||
         eqAsciiUpper(tx, "SETVAL") || eqAsciiUpper(tx, "PREVIOUS") ||
         eqAsciiUpper(tx, "MINUS") || eqAsciiUpper(tx, "INTERSECT") ||
         eqAsciiUpper(tx, "EXCEPT") || eqAsciiUpper(tx, "CONNECT") ||
         eqAsciiUpper(tx, "PRIOR") || eqAsciiUpper(tx, "START") ||
         eqAsciiUpper(tx, "ROWNUM") ||
         (eqAsciiUpper(tx, "AS") && i + 1 < toks.size() &&
          eqAsciiUpper(toks[i + 1]->text, "OF")))) {
      return false;
    }
    if (isOceanBase && t->tokenKind == TokenKind::Word &&
        (eqAsciiUpper(tx, "SEQUENCE") || eqAsciiUpper(tx, "NEXTVAL") ||
         eqAsciiUpper(tx, "CURRVAL") || eqAsciiUpper(tx, "CONNECT") ||
         eqAsciiUpper(tx, "CONNECT_BY_ROOT") || eqAsciiUpper(tx, "PRIOR") ||
         eqAsciiUpper(tx, "START") || eqAsciiUpper(tx, "LEVEL") ||
         eqAsciiUpper(tx, "ROWNUM") || eqAsciiUpper(tx, "ROWID") ||
         eqAsciiUpper(tx, "MINUS") || eqAsciiUpper(tx, "DECODE") ||
         eqAsciiUpper(tx, "NVL") || eqAsciiUpper(tx, "NVL2") ||
         eqAsciiUpper(tx, "DUAL") || eqAsciiUpper(tx, "FLASHBACK") ||
         eqAsciiUpper(tx, "VERSIONS") || eqAsciiUpper(tx, "SCN") ||
         eqAsciiUpper(tx, "PIVOT") || eqAsciiUpper(tx, "UNPIVOT") ||
         eqAsciiUpper(tx, "SAMPLE") || eqAsciiUpper(tx, "PARTITION") ||
         eqAsciiUpper(tx, "SUBPARTITION") || eqAsciiUpper(tx, "PARALLEL") ||
         eqAsciiUpper(tx, "OUTLINE") || eqAsciiUpper(tx, "TENANT") ||
         eqAsciiUpper(tx, "RESOURCE") || eqAsciiUpper(tx, "UNIT"))) {
      return false;
    }
    if (isSqlServer) {
      if (t->tokenKind == TokenKind::String &&
          ((!inFrom && !inWhereOrOrder && parenDepth == 0) ||
           (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::String))) {
        return false;
      }
      if (t->tokenKind == TokenKind::Word && eqAsciiUpper(tx, "N") &&
          i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::String) {
        return false;
      }
      if (t->tokenKind == TokenKind::Symbol &&
          (tx == "@" || tx == ":" || tx == "^" || tx == "&" || tx == "|" ||
           tx == "~" || tx == "\\" || tx == "!" || tx == "[" || tx == "]" ||
           (!inFrom && !inWhereOrOrder && parenDepth == 0 && tx == "=") ||
           (tx == "." && ((inFrom && !inOn && parenDepth == 0) ||
                          (i + 2 < toks.size() && toks[i + 2]->text == "."))))) {
        return false;
      }
      if (t->tokenKind == TokenKind::Word &&
          (eqAsciiUpper(tx, "LIMIT") || eqAsciiUpper(tx, "TOP") ||
           eqAsciiUpper(tx, "OUTPUT") || eqAsciiUpper(tx, "INTO") ||
           eqAsciiUpper(tx, "OPTION") || eqAsciiUpper(tx, "APPLY") ||
           eqAsciiUpper(tx, "PIVOT") || eqAsciiUpper(tx, "UNPIVOT") ||
           eqAsciiUpper(tx, "WITH") || eqAsciiUpper(tx, "HOLDLOCK") ||
           eqAsciiUpper(tx, "NOLOCK") || eqAsciiUpper(tx, "UPDLOCK") ||
           eqAsciiUpper(tx, "ROWLOCK") || eqAsciiUpper(tx, "TABLOCK") ||
           eqAsciiUpper(tx, "TABLOCKX") || eqAsciiUpper(tx, "READUNCOMMITTED") ||
           eqAsciiUpper(tx, "READCOMMITTED") || eqAsciiUpper(tx, "REPEATABLEREAD") ||
           eqAsciiUpper(tx, "SERIALIZABLE") || eqAsciiUpper(tx, "XLOCK") ||
           eqAsciiUpper(tx, "READPAST") || eqAsciiUpper(tx, "GO") ||
           eqAsciiUpper(tx, "IDENTITY") || eqAsciiUpper(tx, "CONVERT") ||
           eqAsciiUpper(tx, "TRY_CAST") || eqAsciiUpper(tx, "TRY_CONVERT") ||
           eqAsciiUpper(tx, "TRY_PARSE") || eqAsciiUpper(tx, "PARSE") ||
           eqAsciiUpper(tx, "IIF") || eqAsciiUpper(tx, "CHOOSE") ||
           eqAsciiUpper(tx, "ISNULL") || eqAsciiUpper(tx, "DATEADD") ||
           eqAsciiUpper(tx, "DATEDIFF") || eqAsciiUpper(tx, "DATEDIFF_BIG") ||
           eqAsciiUpper(tx, "DATEPART") || eqAsciiUpper(tx, "DATENAME") ||
           eqAsciiUpper(tx, "DATETRUNC") || eqAsciiUpper(tx, "GETDATE") ||
           eqAsciiUpper(tx, "GETUTCDATE") || eqAsciiUpper(tx, "SYSDATETIME") ||
           eqAsciiUpper(tx, "SYSUTCDATETIME") || eqAsciiUpper(tx, "SYSDATETIMEOFFSET") ||
           eqAsciiUpper(tx, "EOMONTH") || eqAsciiUpper(tx, "SWITCHOFFSET") ||
           eqAsciiUpper(tx, "TODATETIMEOFFSET") || eqAsciiUpper(tx, "LEN") ||
           eqAsciiUpper(tx, "CHARINDEX") || eqAsciiUpper(tx, "PATINDEX") ||
           eqAsciiUpper(tx, "STUFF") || eqAsciiUpper(tx, "STRING_AGG") ||
           eqAsciiUpper(tx, "STRING_SPLIT") || eqAsciiUpper(tx, "FORMAT") ||
           eqAsciiUpper(tx, "OPENJSON") || eqAsciiUpper(tx, "OPENXML") ||
           eqAsciiUpper(tx, "OPENROWSET") || eqAsciiUpper(tx, "OPENQUERY") ||
           eqAsciiUpper(tx, "OPENDATASOURCE") || eqAsciiUpper(tx, "FOR") ||
           eqAsciiUpper(tx, "EXEC") || eqAsciiUpper(tx, "EXECUTE") ||
           eqAsciiUpper(tx, "DECLARE") || eqAsciiUpper(tx, "PRINT") ||
           eqAsciiUpper(tx, "USE") || eqAsciiUpper(tx, "MERGE") ||
           eqAsciiUpper(tx, "WAITFOR") || eqAsciiUpper(tx, "RAISERROR") ||
           eqAsciiUpper(tx, "THROW") || eqAsciiUpper(tx, "BULK") ||
           eqAsciiUpper(tx, "CONTAINS") || eqAsciiUpper(tx, "FREETEXT") ||
           eqAsciiUpper(tx, "CONTAINSTABLE") || eqAsciiUpper(tx, "FREETEXTTABLE") ||
           eqAsciiUpper(tx, "SEMANTICKEYPHRASETABLE") || eqAsciiUpper(tx, "PERCENT") ||
           eqAsciiUpper(tx, "TIES") || eqAsciiUpper(tx, "BROWSE") ||
           eqAsciiUpper(tx, "FAST") || eqAsciiUpper(tx, "HASH") ||
           eqAsciiUpper(tx, "LOOP") || eqAsciiUpper(tx, "RECOMPILE") ||
           eqAsciiUpper(tx, "MAXDOP") || eqAsciiUpper(tx, "MAXRECURSION") ||
           eqAsciiUpper(tx, "COMPUTE") || eqAsciiUpper(tx, "CUBE") ||
           eqAsciiUpper(tx, "ROLLUP") || eqAsciiUpper(tx, "GROUPING") ||
           eqAsciiUpper(tx, "TEXTSIZE") || eqAsciiUpper(tx, "IDENTITYCOL") ||
           eqAsciiUpper(tx, "ROWGUIDCOL") || eqAsciiUpper(tx, "SYSTEM_USER") ||
           eqAsciiUpper(tx, "USER") || eqAsciiUpper(tx, "SCHEMA_NAME") ||
           eqAsciiUpper(tx, "OBJECT_ID") || eqAsciiUpper(tx, "DB_NAME") ||
           eqAsciiUpper(tx, "SCOPE_IDENTITY") || eqAsciiUpper(tx, "NEWID") ||
           eqAsciiUpper(tx, "NEWSEQUENTIALID") || eqAsciiUpper(tx, "JSON_MODIFY") ||
           eqAsciiUpper(tx, "JSON_PATH_EXISTS") || eqAsciiUpper(tx, "ISJSON") ||
           eqAsciiUpper(tx, "ZONE") || eqAsciiUpper(tx, "FILLFACTOR") ||
           eqAsciiUpper(tx, "BACKUP") || eqAsciiUpper(tx, "PUBLIC") ||
           eqAsciiUpper(tx, "EXTERNAL") || eqAsciiUpper(tx, "DOUBLE") ||
           eqAsciiUpper(tx, "VARYING") || eqAsciiUpper(tx, "NATIONAL") ||
           eqAsciiUpper(tx, "ROWCOUNT") || eqAsciiUpper(tx, "TRIGGER") ||
           eqAsciiUpper(tx, "JSON_ARRAYAGG") || eqAsciiUpper(tx, "JSON_OBJECTAGG"))) {
        return false;
      }
    }
    if (isOracle) {
      if (t->tokenKind == TokenKind::Word &&
          (eqAsciiUpper(tx, "Q") || eqAsciiUpper(tx, "N") || eqAsciiUpper(tx, "U")) &&
          i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::String) {
        return false;
      }
      if (t->tokenKind == TokenKind::Symbol &&
          (tx == "@" || tx == ":" || tx == "!" || tx == "^" || tx == "~" ||
           tx == "||" ||
           (tx == "(" && i + 2 < toks.size() && toks[i + 1]->text == "+" &&
            toks[i + 2]->text == ")") ||
           (tx == "." && ((inFrom && !inOn && parenDepth == 0) ||
                          (i + 2 < toks.size() && toks[i + 2]->text == "."))))) {
        return false;
      }
      if (inFrom && !inOn && parenDepth == 0 && t->tokenKind == TokenKind::Word &&
          eqAsciiUpper(tx, "AS")) {
        return false;
      }
      if (t->tokenKind == TokenKind::Word &&
          (eqAsciiUpper(tx, "LIMIT") || eqAsciiUpper(tx, "DUAL") ||
           eqAsciiUpper(tx, "ROWNUM") || eqAsciiUpper(tx, "ROWID") ||
           eqAsciiUpper(tx, "LEVEL") || eqAsciiUpper(tx, "CONNECT") ||
           eqAsciiUpper(tx, "PRIOR") || eqAsciiUpper(tx, "START") ||
           eqAsciiUpper(tx, "MINUS") || eqAsciiUpper(tx, "NVL") ||
           eqAsciiUpper(tx, "NVL2") || eqAsciiUpper(tx, "DECODE") ||
           eqAsciiUpper(tx, "SYSDATE") || eqAsciiUpper(tx, "SYSTIMESTAMP") ||
           eqAsciiUpper(tx, "SESSIONTIMEZONE") || eqAsciiUpper(tx, "DBTIMEZONE") ||
           eqAsciiUpper(tx, "USER") || eqAsciiUpper(tx, "UID") ||
           eqAsciiUpper(tx, "TO_CHAR") || eqAsciiUpper(tx, "TO_DATE") ||
           eqAsciiUpper(tx, "TO_NUMBER") || eqAsciiUpper(tx, "TO_TIMESTAMP") ||
           eqAsciiUpper(tx, "PARTITION") || eqAsciiUpper(tx, "SUBPARTITION") ||
           eqAsciiUpper(tx, "FLASHBACK") || eqAsciiUpper(tx, "VERSIONS") ||
           eqAsciiUpper(tx, "SCN") || eqAsciiUpper(tx, "PIVOT") ||
           eqAsciiUpper(tx, "UNPIVOT") || eqAsciiUpper(tx, "MODEL") ||
           eqAsciiUpper(tx, "MATCH_RECOGNIZE") || eqAsciiUpper(tx, "APPLY") ||
           eqAsciiUpper(tx, "MERGE") || eqAsciiUpper(tx, "LOG") ||
           eqAsciiUpper(tx, "ERRORS") || eqAsciiUpper(tx, "WAIT") ||
           eqAsciiUpper(tx, "NOWAIT") || eqAsciiUpper(tx, "SKIP") ||
           eqAsciiUpper(tx, "LOCKED") || eqAsciiUpper(tx, "UNIQUE") ||
           eqAsciiUpper(tx, "LISTAGG") || eqAsciiUpper(tx, "WITHIN") ||
           eqAsciiUpper(tx, "KEEP") || eqAsciiUpper(tx, "DENSE_RANK") ||
           eqAsciiUpper(tx, "XMLTABLE") || eqAsciiUpper(tx, "MULTISET") ||
           eqAsciiUpper(tx, "THE") || eqAsciiUpper(tx, "SAMPLE") ||
           eqAsciiUpper(tx, "SEED") || eqAsciiUpper(tx, "SIBLINGS") ||
           eqAsciiUpper(tx, "SEQUENCE") || eqAsciiUpper(tx, "NEXTVAL") ||
           eqAsciiUpper(tx, "CURRVAL") || eqAsciiUpper(tx, "BULK") ||
           eqAsciiUpper(tx, "COLLECT") || eqAsciiUpper(tx, "ROWTYPE") ||
           eqAsciiUpper(tx, "TYPE") || eqAsciiUpper(tx, "ERROR") ||
           eqAsciiUpper(tx, "ACCESS") || eqAsciiUpper(tx, "ADD") ||
           eqAsciiUpper(tx, "ALTER") || eqAsciiUpper(tx, "AUDIT") ||
           eqAsciiUpper(tx, "CHECK") || eqAsciiUpper(tx, "CLUSTER") ||
           eqAsciiUpper(tx, "COLUMN") || eqAsciiUpper(tx, "COMMENT") ||
           eqAsciiUpper(tx, "COMPRESS") || eqAsciiUpper(tx, "CREATE") ||
           eqAsciiUpper(tx, "DECIMAL") || eqAsciiUpper(tx, "DROP") ||
           eqAsciiUpper(tx, "EXCLUSIVE") || eqAsciiUpper(tx, "FILE") ||
           eqAsciiUpper(tx, "FLOAT") || eqAsciiUpper(tx, "GRANT") ||
           eqAsciiUpper(tx, "IDENTIFIED") || eqAsciiUpper(tx, "IMMEDIATE") ||
           eqAsciiUpper(tx, "INCREMENT") || eqAsciiUpper(tx, "INDEX") ||
           eqAsciiUpper(tx, "INITIAL") || eqAsciiUpper(tx, "INTEGER") ||
           eqAsciiUpper(tx, "LOCK") || eqAsciiUpper(tx, "LONG") ||
           eqAsciiUpper(tx, "MAXEXTENTS") || eqAsciiUpper(tx, "MODE") ||
           eqAsciiUpper(tx, "MODIFY") || eqAsciiUpper(tx, "NOAUDIT") ||
           eqAsciiUpper(tx, "NOCOMPRESS") || eqAsciiUpper(tx, "NUMBER") ||
           eqAsciiUpper(tx, "OFFLINE") || eqAsciiUpper(tx, "ONLINE") ||
           eqAsciiUpper(tx, "OPTION") || eqAsciiUpper(tx, "PCTFREE") ||
           eqAsciiUpper(tx, "PRIVILEGES") || eqAsciiUpper(tx, "PUBLIC") ||
           eqAsciiUpper(tx, "RAW") || eqAsciiUpper(tx, "RENAME") ||
           eqAsciiUpper(tx, "RESOURCE") || eqAsciiUpper(tx, "REVOKE") ||
           eqAsciiUpper(tx, "ROW") || eqAsciiUpper(tx, "ROWLABEL") ||
           eqAsciiUpper(tx, "SESSION") || eqAsciiUpper(tx, "SHARE") ||
           eqAsciiUpper(tx, "SIZE") || eqAsciiUpper(tx, "SMALLINT") ||
           eqAsciiUpper(tx, "SUCCESSFUL") || eqAsciiUpper(tx, "SYNONYM") ||
           eqAsciiUpper(tx, "TRIGGER") || eqAsciiUpper(tx, "VALIDATE") ||
           eqAsciiUpper(tx, "VARCHAR") || eqAsciiUpper(tx, "VARCHAR2") ||
           eqAsciiUpper(tx, "VIEW") || eqAsciiUpper(tx, "WHENEVER"))) {
        return false;
      }
    }
    if (isSnowflake) {
      if (t->tokenKind == TokenKind::Symbol &&
          (tx == ":" || tx == "::" || tx == "@" || tx == "$" || tx == "!" ||
           tx == "^" || tx == "~" || tx == "||" || tx == "[" || tx == "]" ||
           tx == "=>" ||
           (tx == "." && ((inFrom && !inOn && parenDepth == 0) ||
                          (i + 2 < toks.size() && toks[i + 2]->text == "."))))) {
        return false;
      }
      if (t->tokenKind == TokenKind::Word &&
          (eqAsciiUpper(tx, "QUALIFY") || eqAsciiUpper(tx, "FLATTEN") ||
           eqAsciiUpper(tx, "LATERAL") || eqAsciiUpper(tx, "PIVOT") ||
           eqAsciiUpper(tx, "UNPIVOT") || eqAsciiUpper(tx, "SAMPLE") ||
           eqAsciiUpper(tx, "TABLESAMPLE") || eqAsciiUpper(tx, "AT") ||
           eqAsciiUpper(tx, "BEFORE") || eqAsciiUpper(tx, "CHANGES") ||
           eqAsciiUpper(tx, "MATCH_RECOGNIZE") || eqAsciiUpper(tx, "CONNECT") ||
           eqAsciiUpper(tx, "PRIOR") || eqAsciiUpper(tx, "START") ||
           eqAsciiUpper(tx, "LEVEL") || eqAsciiUpper(tx, "EXCLUDE") ||
           eqAsciiUpper(tx, "RENAME") || eqAsciiUpper(tx, "REPLACE") ||
           eqAsciiUpper(tx, "ILIKE") || eqAsciiUpper(tx, "RLIKE") ||
           eqAsciiUpper(tx, "REGEXP") || eqAsciiUpper(tx, "IFF") ||
           eqAsciiUpper(tx, "NVL") || eqAsciiUpper(tx, "NVL2") ||
           eqAsciiUpper(tx, "DECODE") || eqAsciiUpper(tx, "TRY_CAST") ||
           eqAsciiUpper(tx, "TRY_TO_NUMBER") || eqAsciiUpper(tx, "TO_VARCHAR") ||
           eqAsciiUpper(tx, "TO_NUMBER") || eqAsciiUpper(tx, "TO_DATE") ||
           eqAsciiUpper(tx, "TO_TIMESTAMP") || eqAsciiUpper(tx, "PARSE_JSON") ||
           eqAsciiUpper(tx, "OBJECT_CONSTRUCT") || eqAsciiUpper(tx, "ARRAY_CONSTRUCT") ||
           eqAsciiUpper(tx, "GET") || eqAsciiUpper(tx, "GET_PATH") ||
           eqAsciiUpper(tx, "LISTAGG") || eqAsciiUpper(tx, "WITHIN") ||
           eqAsciiUpper(tx, "TOP") || eqAsciiUpper(tx, "MINUS") ||
           eqAsciiUpper(tx, "CLONE") || eqAsciiUpper(tx, "STAGE") ||
           eqAsciiUpper(tx, "COPY") || eqAsciiUpper(tx, "PUT") ||
           eqAsciiUpper(tx, "REMOVE") || eqAsciiUpper(tx, "MERGE") ||
           eqAsciiUpper(tx, "USING") || eqAsciiUpper(tx, "NATURAL") ||
           eqAsciiUpper(tx, "WITH") || eqAsciiUpper(tx, "DUAL") ||
           eqAsciiUpper(tx, "CURRENT_DATE") || eqAsciiUpper(tx, "CURRENT_TIMESTAMP") ||
           eqAsciiUpper(tx, "SYSDATE") || eqAsciiUpper(tx, "DATEADD") ||
           eqAsciiUpper(tx, "DATEDIFF") || eqAsciiUpper(tx, "DATE_TRUNC") ||
           eqAsciiUpper(tx, "DATE_PART") || eqAsciiUpper(tx, "ZEROIFNULL") ||
           eqAsciiUpper(tx, "IFNULL") || eqAsciiUpper(tx, "EQUAL_NULL") ||
           eqAsciiUpper(tx, "DIV0") || eqAsciiUpper(tx, "HASH") ||
           eqAsciiUpper(tx, "SEQ1") || eqAsciiUpper(tx, "SEQ2") ||
           eqAsciiUpper(tx, "SEQ4") || eqAsciiUpper(tx, "SEQ8") ||
           eqAsciiUpper(tx, "GENERATOR") || eqAsciiUpper(tx, "VALUES") ||
           eqAsciiUpper(tx, "TYPE") || eqAsciiUpper(tx, "OBJECT") ||
           eqAsciiUpper(tx, "VARIANT") || eqAsciiUpper(tx, "ARRAY"))) {
        return false;
      }
    }
    if (isH2) {
      if (t->tokenKind == TokenKind::Symbol &&
          (tx == "@" || tx == ":" || tx == "!" || tx == "^" || tx == "~" ||
           tx == "||" || tx == "[" || tx == "]" ||
           (tx == "." && ((inFrom && !inOn && parenDepth == 0) ||
                          (i + 2 < toks.size() && toks[i + 2]->text == "."))))) {
        return false;
      }
      if (t->tokenKind == TokenKind::Word &&
          (eqAsciiUpper(tx, "TOP") || eqAsciiUpper(tx, "MINUS") ||
           eqAsciiUpper(tx, "DUAL") || eqAsciiUpper(tx, "ROWNUM") ||
           eqAsciiUpper(tx, "MERGE") || eqAsciiUpper(tx, "KEY") ||
           eqAsciiUpper(tx, "USING") || eqAsciiUpper(tx, "NATURAL") ||
           eqAsciiUpper(tx, "WITH") || eqAsciiUpper(tx, "SEQUENCE") ||
           eqAsciiUpper(tx, "NEXTVAL") || eqAsciiUpper(tx, "CURRVAL") ||
           eqAsciiUpper(tx, "IDENTITY") || eqAsciiUpper(tx, "SYSTEM_RANGE") ||
           eqAsciiUpper(tx, "TABLE") || eqAsciiUpper(tx, "JSON_OBJECT") ||
           eqAsciiUpper(tx, "JSON_ARRAY") || eqAsciiUpper(tx, "ARRAY_AGG") ||
           eqAsciiUpper(tx, "LISTAGG") || eqAsciiUpper(tx, "GROUP_CONCAT") ||
           eqAsciiUpper(tx, "WITHIN") || eqAsciiUpper(tx, "DECODE") ||
           eqAsciiUpper(tx, "NVL") || eqAsciiUpper(tx, "NVL2") ||
           eqAsciiUpper(tx, "IFNULL") || eqAsciiUpper(tx, "REGEXP") ||
           eqAsciiUpper(tx, "SYSDATE") || eqAsciiUpper(tx, "CURRENT_DATE") ||
           eqAsciiUpper(tx, "CURRENT_TIMESTAMP") || eqAsciiUpper(tx, "FORMATDATETIME") ||
           eqAsciiUpper(tx, "PARSEDATETIME") || eqAsciiUpper(tx, "DATEADD") ||
           eqAsciiUpper(tx, "DATEDIFF") || eqAsciiUpper(tx, "CSVREAD") ||
           eqAsciiUpper(tx, "CSVWRITE") || eqAsciiUpper(tx, "LINK_SCHEMA") ||
           eqAsciiUpper(tx, "EXPLAIN") || eqAsciiUpper(tx, "CALL") ||
           eqAsciiUpper(tx, "SCRIPT") || eqAsciiUpper(tx, "RUNSCRIPT") ||
           eqAsciiUpper(tx, "VALUES") || eqAsciiUpper(tx, "FETCH") ||
           eqAsciiUpper(tx, "OFFSET") || eqAsciiUpper(tx, "PERCENT") ||
           eqAsciiUpper(tx, "TIES") || eqAsciiUpper(tx, "ONLY") ||
           eqAsciiUpper(tx, "INTERSECT") || eqAsciiUpper(tx, "EXCEPT") ||
           eqAsciiUpper(tx, "FOR") || eqAsciiUpper(tx, "QUALIFY") ||
           eqAsciiUpper(tx, "WINDOW") || eqAsciiUpper(tx, "OVER") ||
           eqAsciiUpper(tx, "FILTER") || eqAsciiUpper(tx, "DISTINCTROW"))) {
        return false;
      }
    }
    if (t->tokenKind == TokenKind::Symbol) {
      if (tx.size() >= 2 && tx != "<=" && tx != ">=" && tx != "<>" && tx != "!=") {
        return false;
      }
      if (isMySql && tx == "." && ((inFrom && !inOn && parenDepth == 0) || (i + 2 < toks.size() && toks[i + 2]->text == "."))) return false;
      if (tx == "~" || tx == "[" || (tx == "." && (i + 1 >= toks.size() ||
          (toks[i + 1]->tokenKind != TokenKind::Word &&
           toks[i + 1]->tokenKind != TokenKind::Identifier &&
           toks[i + 1]->text != "*") ||
          (toks[i + 1]->tokenKind == TokenKind::Word &&
           (eqAsciiUpper(toks[i + 1]->text, "SELECT") ||
            eqAsciiUpper(toks[i + 1]->text, "FROM")))))) {
        return false;
      }
      if (tx == "*" && (inWhereOrOrder ||
          (i > 0 && toks[i - 1]->text == ".") ||
          (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Symbol &&
           (toks[i + 1]->text == "+" || toks[i + 1]->text == "-" ||
            toks[i + 1]->text == "*" || toks[i + 1]->text == "/")) ||
          (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
           eqAsciiUpper(toks[i + 1]->text, "AS")))) {
        return false;
      }
      if (inFrom && parenDepth == 0 && tx == ",") {
        sawCommaInFrom = true;
      }
      if (inFrom && parenDepth == 0 && tx == "-") return false;
      if (inOrderBy && parenDepth == 0 && tx == "-") return false;
      if (tx == "(") {
        if ((isMySql || isSqlServer || isOracle || isSnowflake || isH2) && inFrom && parenDepth == 0) return false;
        if (!inFrom && i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i + 1]->text, "SELECT")) {
          return false;
        }
        if (catalog && i > 0 && toks[i - 1]->tokenKind == TokenKind::Word &&
            !(eqAsciiUpper(toks[i - 1]->text, "FROM") ||
              eqAsciiUpper(toks[i - 1]->text, "JOIN") ||
              eqAsciiUpper(toks[i - 1]->text, "ON") ||
              eqAsciiUpper(toks[i - 1]->text, "AND") ||
              eqAsciiUpper(toks[i - 1]->text, "OR") ||
              eqAsciiUpper(toks[i - 1]->text, "IN") ||
              eqAsciiUpper(toks[i - 1]->text, "EXISTS") ||
              eqAsciiUpper(toks[i - 1]->text, "NOT") ||
              eqAsciiUpper(toks[i - 1]->text, "WHEN") ||
              eqAsciiUpper(toks[i - 1]->text, "THEN") ||
              eqAsciiUpper(toks[i - 1]->text, "ELSE") ||
              eqAsciiUpper(toks[i - 1]->text, "CASE") ||
              eqAsciiUpper(toks[i - 1]->text, "COUNT") ||
              eqAsciiUpper(toks[i - 1]->text, "SUM") ||
              eqAsciiUpper(toks[i - 1]->text, "AVG") ||
              eqAsciiUpper(toks[i - 1]->text, "MIN") ||
              eqAsciiUpper(toks[i - 1]->text, "MAX"))) {
          return false;
        }
        // Function call or column-alias list inside FROM/JOIN or CTE header (e.g., orders x(k), WITH s(a) AS ...)
        if (parenDepth == 0 && i > 0 && eqAsciiUpper(head, "WITH") &&
            toks[i - 1]->tokenKind == TokenKind::Word &&
            !eqAsciiUpper(toks[i - 1]->text, "AS")) {
          return false;
        }
        if (inFrom && parenDepth == 0 && i > 0 &&
            (toks[i - 1]->text == ")" ||
             (toks[i - 1]->tokenKind == TokenKind::Word &&
              !eqAsciiUpper(toks[i - 1]->text, "FROM") &&
              !eqAsciiUpper(toks[i - 1]->text, "JOIN") &&
              !eqAsciiUpper(toks[i - 1]->text, "ON") &&
              !eqAsciiUpper(toks[i - 1]->text, "AND") &&
              !eqAsciiUpper(toks[i - 1]->text, "OR") &&
              !eqAsciiUpper(toks[i - 1]->text, "IN") &&
              !eqAsciiUpper(toks[i - 1]->text, "EXISTS") &&
              !eqAsciiUpper(toks[i - 1]->text, "NOT") &&
              !eqAsciiUpper(toks[i - 1]->text, "WHEN") &&
              !eqAsciiUpper(toks[i - 1]->text, "THEN") &&
              !eqAsciiUpper(toks[i - 1]->text, "ELSE") &&
              !eqAsciiUpper(toks[i - 1]->text, "CASE")))) {
          return false;
        }
        if (parenDepth < 15) parenCmpCount[++parenDepth] = 0;
        else return false;
        continue;
      }
      if (tx == ")") {
        if (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::String) {
          return false;
        }
        if (parenDepth > 0) --parenDepth;
        continue;
      }
      if (tx == ";" && parenDepth == 0 && pendingJoinCond) return false;
      if (inLimit && parenDepth == 0 && tx == ",") return false;
      if (tx == "=" || tx == "<>" || tx == "!=" || tx == "<" || tx == ">" || tx == "<=" || tx == ">=") {
        if (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i + 1]->text, "NOT")) {
          return false;
        }
        if (parenDepth == 0 && sawCmpInGroup) return false;
        if (parenDepth == 0) sawCmpInGroup = true;
        else if (parenCmpCount[parenDepth] > 0) return false;
        else parenCmpCount[parenDepth] = 1;
      }
      continue;
    }
    if ((inOrderBy || inGroupBy) && parenDepth == 0 && t->tokenKind == TokenKind::Number) return false;
    if (t->tokenKind != TokenKind::Word) continue;
    if (inLimit && parenDepth == 0 &&
        !(eqAsciiUpper(tx, "LIMIT") || eqAsciiUpper(tx, "NULL") ||
          eqAsciiUpper(tx, "ALL") || eqAsciiUpper(tx, "OFFSET") ||
          eqAsciiUpper(tx, "ORDER") || eqAsciiUpper(tx, "ASC") ||
          eqAsciiUpper(tx, "DESC") || eqAsciiUpper(tx, "AND") ||
          eqAsciiUpper(tx, "OR") || eqAsciiUpper(tx, "SELECT"))) {
      return false;
    }
    {
      const bool isSafeIs =
          eqAsciiUpper(tx, "IS") &&
          ((i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i + 1]->text, "NULL")) ||
           (i + 2 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i + 1]->text, "NOT") &&
            toks[i + 2]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i + 2]->text, "NULL")));
      const bool isSafeNull =
          eqAsciiUpper(tx, "NULL") &&
          ((i > 0 && toks[i - 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i - 1]->text, "IS")) ||
           (i >= 2 && toks[i - 2]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i - 2]->text, "IS") &&
            toks[i - 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i - 1]->text, "NOT")));
      const bool isSafeBetween =
          eqAsciiUpper(tx, "BETWEEN") &&
          !(i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            (eqAsciiUpper(toks[i + 1]->text, "SYMMETRIC") ||
             eqAsciiUpper(toks[i + 1]->text, "ASYMMETRIC")));
      const bool isSafeLike =
          eqAsciiUpper(tx, "LIKE") &&
          !(i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            (eqAsciiUpper(toks[i + 1]->text, "ALL") ||
             eqAsciiUpper(toks[i + 1]->text, "ANY") ||
             eqAsciiUpper(toks[i + 1]->text, "SOME")));
      const bool isSafeIn =
          eqAsciiUpper(tx, "IN") &&
          i + 2 < toks.size() && toks[i + 1]->text == "(" && toks[i + 2]->text != ")" &&
          !(toks[i + 2]->tokenKind == TokenKind::Word &&
            (eqAsciiUpper(toks[i + 2]->text, "SELECT") ||
             eqAsciiUpper(toks[i + 2]->text, "WITH") ||
             eqAsciiUpper(toks[i + 2]->text, "TABLE") ||
             eqAsciiUpper(toks[i + 2]->text, "VALUES")));
      const bool isSafeDistinct =
          eqAsciiUpper(tx, "DISTINCT") && parenDepth == 0 && i > 0 &&
          eqAsciiUpper(toks[i - 1]->text, "SELECT") &&
          !(i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i + 1]->text, "ON"));
      const bool isSafeGroup =
          isSelect && parenDepth == 0 && eqAsciiUpper(tx, "GROUP") &&
          i + 2 < toks.size() &&
          toks[i + 1]->tokenKind == TokenKind::Word && eqAsciiUpper(toks[i + 1]->text, "BY") &&
          toks[i + 2]->text != "(" && toks[i + 2]->tokenKind != TokenKind::Number &&
          !(toks[i + 2]->tokenKind == TokenKind::Word &&
            (eqAsciiUpper(toks[i + 2]->text, "ALL") ||
             eqAsciiUpper(toks[i + 2]->text, "ROLLUP") ||
             eqAsciiUpper(toks[i + 2]->text, "CUBE") ||
             eqAsciiUpper(toks[i + 2]->text, "GROUPING") ||
             eqAsciiUpper(toks[i + 2]->text, "DISTINCT")));
      const bool isSafeHaving =
          isSelect && parenDepth == 0 && eqAsciiUpper(tx, "HAVING") && sawGroupBy;
      const auto kwTier = classifyDialectKeyword(dialect, tx);
      if (kwTier == KeywordTier::Reserved || kwTier == KeywordTier::TypeFuncNameKeyword) {
        if (!(eqAsciiUpper(tx, "SELECT") || eqAsciiUpper(tx, "FROM") || eqAsciiUpper(tx, "WHERE") ||
              eqAsciiUpper(tx, "ORDER") || eqAsciiUpper(tx, "LIMIT") || eqAsciiUpper(tx, "AS") ||
              eqAsciiUpper(tx, "AND") || eqAsciiUpper(tx, "OR") || eqAsciiUpper(tx, "NOT") ||
              eqAsciiUpper(tx, "JOIN") || eqAsciiUpper(tx, "ON") || eqAsciiUpper(tx, "LEFT") ||
              eqAsciiUpper(tx, "RIGHT") || eqAsciiUpper(tx, "INNER") || eqAsciiUpper(tx, "OUTER") ||
              eqAsciiUpper(tx, "FULL") || eqAsciiUpper(tx, "CROSS") || eqAsciiUpper(tx, "CASE") ||
              eqAsciiUpper(tx, "WHEN") || eqAsciiUpper(tx, "THEN") || eqAsciiUpper(tx, "ELSE") ||
              eqAsciiUpper(tx, "END") || eqAsciiUpper(tx, "ASC") || eqAsciiUpper(tx, "DESC") ||
              eqAsciiUpper(tx, "NULLS") || eqAsciiUpper(tx, "FIRST") || eqAsciiUpper(tx, "LAST") ||
              isSafeDistinct || eqAsciiUpper(tx, "ALL") || eqAsciiUpper(tx, "WITH") ||
              isSafeIs || isSafeNull || isSafeBetween || isSafeLike || isSafeIn ||
              isSafeGroup || isSafeHaving ||
              (eqAsciiUpper(tx, "BY") && i > 0 &&
               (eqAsciiUpper(toks[i - 1]->text, "ORDER") ||
                eqAsciiUpper(toks[i - 1]->text, "GROUP"))))) {
          return false;
        }
      }
      if ((eqAsciiUpper(tx, "IS") && !isSafeIs) ||
          (eqAsciiUpper(tx, "NULL") && !isSafeNull) ||
          (eqAsciiUpper(tx, "BETWEEN") && !isSafeBetween) ||
          (eqAsciiUpper(tx, "LIKE") && !isSafeLike) ||
          (eqAsciiUpper(tx, "IN") && !isSafeIn) ||
          (eqAsciiUpper(tx, "DISTINCT") && !isSafeDistinct) ||
          (eqAsciiUpper(tx, "GROUP") && !isSafeGroup) ||
          (eqAsciiUpper(tx, "HAVING") && !isSafeHaving)) {
        return false;
      }
      // PG typed literal syntax: type_name 'literal' (including quoted or qualified type names).
      if (!eqAsciiUpper(tx, "LIKE") && i + 1 < toks.size() &&
          toks[i + 1]->tokenKind == TokenKind::String) {
        return false;
      }
      if (isSafeNull && i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Symbol) {
        const std::string_view nt = toks[i + 1]->text;
        if (nt == "+" || nt == "-" || nt == "*" || nt == "/" || nt == "%") return false;
      }
      if (isSafeIn) {
        int d = 0;
        std::size_t j = i + 1;
        while (j < toks.size()) {
          if (toks[j]->text == "(") ++d;
          else if (toks[j]->text == ")" && --d == 0) break;
          ++j;
        }
        if (j + 1 < toks.size()) {
          const auto *after = toks[j + 1];
          if (after->tokenKind == TokenKind::Symbol &&
              (after->text == "+" || after->text == "-" || after->text == "*" ||
               after->text == "/" || after->text == "%")) {
            return false;
          }
          if (after->tokenKind == TokenKind::Word &&
              (eqAsciiUpper(after->text, "BETWEEN") || eqAsciiUpper(after->text, "IN") ||
               eqAsciiUpper(after->text, "LIKE"))) {
            return false;
          }
        }
      }
      if (isSafeLike && i + 2 < toks.size() && toks[i + 2]->tokenKind == TokenKind::Symbol) {
        const std::string_view nt = toks[i + 2]->text;
        if (nt == "+" || nt == "-" || nt == "*" || nt == "/" || nt == "%") return false;
      }
      if (eqAsciiUpper(tx, "LIMIT") && i + 1 < toks.size() &&
          toks[i + 1]->tokenKind == TokenKind::Word &&
          !eqAsciiUpper(toks[i + 1]->text, "NULL") &&
          !eqAsciiUpper(toks[i + 1]->text, "ALL")) {
        return false;
      }
    }
    if (parenDepth == 0) {
      if (eqAsciiUpper(tx, "CROSS") || eqAsciiUpper(tx, "NATURAL")) {
        sawJoinModifierNoCond = true;
      } else if (eqAsciiUpper(tx, "JOIN")) {
        if (pendingJoinCond || sawCommaInFrom) return false;
        inFrom = true;
        inOn = false;
        inLimit = false;
        inWhereOrOrder = false;
        inOrderBy = false;
        sawCmpInGroup = false;
        pendingJoinCond = !sawJoinModifierNoCond;
        sawJoinModifierNoCond = false;
      } else if (eqAsciiUpper(tx, "ON") || eqAsciiUpper(tx, "USING")) {
        pendingJoinCond = false;
        inOn = true;
      } else if (eqAsciiUpper(tx, "FROM")) {
        inFrom = true;
        sawFrom = true;
        inOn = false;
        sawCommaInFrom = false;
        inLimit = false;
        inWhereOrOrder = false;
        inOrderBy = false;
        sawCmpInGroup = false;
        sawJoinModifierNoCond = false;
      } else if (eqAsciiUpper(tx, "WHERE") || eqAsciiUpper(tx, "ORDER")) {
        if (pendingJoinCond) return false;
        inFrom = false;
        sawCommaInFrom = false;
        inLimit = false;
        inGroupBy = false;
        inWhereOrOrder = true;
        inOrderBy = eqAsciiUpper(tx, "ORDER");
        sawCmpInGroup = false;
      } else if (eqAsciiUpper(tx, "GROUP")) {
        if (pendingJoinCond) return false;
        inFrom = false;
        sawCommaInFrom = false;
        inLimit = false;
        inWhereOrOrder = false;
        inOrderBy = false;
        sawCmpInGroup = false;
        sawGroupBy = true;
        inGroupBy = true;
      } else if (eqAsciiUpper(tx, "HAVING")) {
        if (pendingJoinCond) return false;
        inFrom = false;
        sawCommaInFrom = false;
        inLimit = false;
        inGroupBy = false;
        inWhereOrOrder = true;
        inOrderBy = false;
        sawCmpInGroup = false;
      } else if (eqAsciiUpper(tx, "UNION")) {
        if (pendingJoinCond || (requiresFromClause && !sawFrom)) return false;
        inFrom = false;
        sawFrom = false;
        inOn = false;
        sawCommaInFrom = false;
        inLimit = false;
        inGroupBy = false;
        sawGroupBy = false;
        inWhereOrOrder = false;
        inOrderBy = false;
        sawCmpInGroup = false;
        pendingBetweenAnd = false;
      } else if (eqAsciiUpper(tx, "SELECT") || eqAsciiUpper(tx, "SET") ||
                 eqAsciiUpper(tx, "VALUES")) {
        if (pendingJoinCond) return false;
        inFrom = false;
        sawCommaInFrom = false;
        inLimit = false;
        inGroupBy = false;
        inWhereOrOrder = false;
        inOrderBy = false;
        sawCmpInGroup = false;
      } else if (eqAsciiUpper(tx, "LIMIT")) {
        if (pendingJoinCond) return false;
        inFrom = false;
        sawCommaInFrom = false;
        inGroupBy = false;
        inLimit = true;
        inWhereOrOrder = false;
        inOrderBy = false;
      } else if (eqAsciiUpper(tx, "AND") && pendingBetweenAnd) {
        pendingBetweenAnd = false;
      } else if (eqAsciiUpper(tx, "AND") || eqAsciiUpper(tx, "OR") || eqAsciiUpper(tx, "WHEN") ||
                 eqAsciiUpper(tx, "THEN") || eqAsciiUpper(tx, "ELSE")) {
        sawCmpInGroup = false;
      }
    } else if (eqAsciiUpper(tx, "AND") || eqAsciiUpper(tx, "OR") || eqAsciiUpper(tx, "WHEN") ||
               eqAsciiUpper(tx, "THEN") || eqAsciiUpper(tx, "ELSE")) {
      parenCmpCount[parenDepth] = 0;
    }
    if (eqAsciiUpper(tx, "LIKE") || eqAsciiUpper(tx, "ILIKE") ||
        eqAsciiUpper(tx, "BETWEEN") || eqAsciiUpper(tx, "IN") || eqAsciiUpper(tx, "IS")) {
      if (parenDepth == 0 && sawCmpInGroup) return false;
      if (parenDepth == 0) {
        sawCmpInGroup = true;
        if (eqAsciiUpper(tx, "BETWEEN")) pendingBetweenAnd = true;
      } else if (parenCmpCount[parenDepth] > 0) return false;
      else parenCmpCount[parenDepth] = 1;
    }
    if (eqAsciiUpper(tx, "RECURSIVE") || eqAsciiUpper(tx, "UNION") ||
        eqAsciiUpper(tx, "TABLE") ||
        eqAsciiUpper(tx, "INTERSECT") || eqAsciiUpper(tx, "EXCEPT") ||
        eqAsciiUpper(tx, "OVER") || eqAsciiUpper(tx, "FILTER") ||
        eqAsciiUpper(tx, "WINDOW") || eqAsciiUpper(tx, "USING") ||
        eqAsciiUpper(tx, "NATURAL") || eqAsciiUpper(tx, "LATERAL") ||
        eqAsciiUpper(tx, "ONLY") || eqAsciiUpper(tx, "FETCH") ||
        eqAsciiUpper(tx, "OFFSET") || eqAsciiUpper(tx, "FOR") ||
        eqAsciiUpper(tx, "AT") || eqAsciiUpper(tx, "COLLATE") ||
        eqAsciiUpper(tx, "SIMILAR") || eqAsciiUpper(tx, "ESCAPE") ||
        eqAsciiUpper(tx, "NULLIF") || eqAsciiUpper(tx, "GREATEST") ||
        eqAsciiUpper(tx, "LEAST") || eqAsciiUpper(tx, "DATE_PART") ||
        eqAsciiUpper(tx, "DATE_TRUNC") || eqAsciiUpper(tx, "DATE_BIN") ||
        eqAsciiUpper(tx, "OVERRIDING") || eqAsciiUpper(tx, "CONFLICT") ||
        eqAsciiUpper(tx, "RETURNING") || eqAsciiUpper(tx, "ARRAY") ||
        eqAsciiUpper(tx, "UNKNOWN") || eqAsciiUpper(tx, "ROWS") ||
        eqAsciiUpper(tx, "ORDINALITY") || eqAsciiUpper(tx, "CURRENT") ||
        eqAsciiUpper(tx, "DEFAULT") || eqAsciiUpper(tx, "VALUES") ||
        eqAsciiUpper(tx, "INTO") || eqAsciiUpper(tx, "VARIADIC") ||
        eqAsciiUpper(tx, "TABLESAMPLE") || eqAsciiUpper(tx, "UNNEST") ||
        eqAsciiUpper(tx, "JSON_TABLE") || eqAsciiUpper(tx, "JSON_OBJECT") ||
        eqAsciiUpper(tx, "JSON_ARRAY") || eqAsciiUpper(tx, "JSON_VALUE") ||
        eqAsciiUpper(tx, "JSON_QUERY") || eqAsciiUpper(tx, "JSON_EXISTS") ||
        eqAsciiUpper(tx, "CAST") || eqAsciiUpper(tx, "EXTRACT") ||
        eqAsciiUpper(tx, "DAY") ||
        eqAsciiUpper(tx, "COLLATION") || eqAsciiUpper(tx, "SESSION_USER") ||
        eqAsciiUpper(tx, "CURRENT_USER") || eqAsciiUpper(tx, "CURRENT_DATE") ||
        eqAsciiUpper(tx, "CURRENT_TIME") || eqAsciiUpper(tx, "CURRENT_TIMESTAMP") ||
        eqAsciiUpper(tx, "LOCALTIME") || eqAsciiUpper(tx, "LOCALTIMESTAMP") ||
        eqAsciiUpper(tx, "XMLPARSE") || eqAsciiUpper(tx, "XMLSERIALIZE") ||
        eqAsciiUpper(tx, "XMLELEMENT") || eqAsciiUpper(tx, "XMLFOREST") ||
        eqAsciiUpper(tx, "XMLPI") || eqAsciiUpper(tx, "XMLROOT") ||
        eqAsciiUpper(tx, "XMLCONCAT") || eqAsciiUpper(tx, "XML") ||
        eqAsciiUpper(tx, "TRUE") || eqAsciiUpper(tx, "FALSE") ||
        eqAsciiUpper(tx, "ILIKE") || eqAsciiUpper(tx, "EXISTS") ||
        eqAsciiUpper(tx, "SUBSTRING") || eqAsciiUpper(tx, "POSITION") ||
        eqAsciiUpper(tx, "TRIM") || eqAsciiUpper(tx, "OVERLAY") ||
        eqAsciiUpper(tx, "COALESCE") || eqAsciiUpper(tx, "TREAT")) {
      return false;
    }
    if (eqAsciiUpper(tx, "LIMIT") && i + 1 < toks.size() &&
        toks[i + 1]->tokenKind == TokenKind::Word &&
        eqAsciiUpper(toks[i + 1]->text, "ALL")) {
      return false;
    }
    if ((eqAsciiUpper(tx, "DATE") || eqAsciiUpper(tx, "TIME") ||
         eqAsciiUpper(tx, "TIMESTAMP") || eqAsciiUpper(tx, "INTERVAL")) &&
        i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::String) {
      return false;
    }
    if (eqAsciiUpper(tx, "COUNT") || eqAsciiUpper(tx, "SUM") ||
        eqAsciiUpper(tx, "AVG") || eqAsciiUpper(tx, "MIN") ||
        eqAsciiUpper(tx, "MAX")) {
      if (i + 1 < toks.size() && toks[i + 1]->text == "(") {
        if (i + 3 >= toks.size() || toks[i + 2]->text == ")" ||
            toks[i + 2]->text == "*" ||
            (toks[i + 2]->tokenKind == TokenKind::Word &&
             (eqAsciiUpper(toks[i + 2]->text, "DISTINCT") ||
              eqAsciiUpper(toks[i + 2]->text, "ALL")))) {
          return false;
        }
        // Only allow simple single-argument aggregate calls agg(col) / agg(t.col).
        std::size_t k = i + 2;
        if (toks[k]->tokenKind != TokenKind::Word) return false;
        ++k;
        if (k < toks.size() && toks[k]->text == "." && k + 1 < toks.size() &&
            toks[k + 1]->tokenKind == TokenKind::Word) {
          k += 2;
        }
        if (k >= toks.size() || toks[k]->text != ")") return false;
      }
    }
    if (eqAsciiUpper(tx, "NORMALIZE") || eqAsciiUpper(tx, "OVERLAPS") ||
        eqAsciiUpper(tx, "NFC") || eqAsciiUpper(tx, "NFD") ||
        eqAsciiUpper(tx, "NFKC") || eqAsciiUpper(tx, "NFKD") ||
        eqAsciiUpper(tx, "MATERIALIZED") || eqAsciiUpper(tx, "NULLS") ||
        eqAsciiUpper(tx, "ANALYSE") || eqAsciiUpper(tx, "AUTHORIZATION") ||
        eqAsciiUpper(tx, "BINARY") || eqAsciiUpper(tx, "TIMESTAMP") ||
        eqAsciiUpper(tx, "TIMESTAMPTZ") || eqAsciiUpper(tx, "TIMETZ") ||
        eqAsciiUpper(tx, "INTERVAL") || eqAsciiUpper(tx, "ASOF") ||
        eqAsciiUpper(tx, "DECODE")) {
      return false;
    }
  }
  if (pendingJoinCond) return false;
  if (requiresFromClause && isSelect && !sawFrom) return false;
  return true;
}

bool hasUnsupportedDirectCstClauseTokens(const cst_model_detail::TokenSlice *tokensData,
                                         std::size_t tokenCount,
                                         bool isSqlite) {
  if (tokenCount == 0 || tokensData[0].kind != TokenKind::Word) return true;
  struct SliceView {
    const TokenSlice *ptr;
    std::size_t n;
    const TokenSlice &operator[](std::size_t i) const noexcept { return ptr[i]; }
    const TokenSlice &front() const noexcept { return ptr[0]; }
    std::size_t size() const noexcept { return n; }
    bool empty() const noexcept { return n == 0; }
    const TokenSlice *begin() const noexcept { return ptr; }
    const TokenSlice *end() const noexcept { return ptr + n; }
  };
  const SliceView tokens{tokensData, tokenCount};
  const std::string_view head = tokens.front().text;
  const bool isSelect = eqUpper(head, "SELECT") || eqUpper(head, "WITH");
  const bool isValues = eqUpper(head, "VALUES");
  const bool isInsert = eqUpper(head, "INSERT");
  const bool isMerge = eqUpper(head, "MERGE");
  const bool isCreate = eqUpper(head, "CREATE");
  const bool isDrop = eqUpper(head, "DROP");
  const bool isTruncate = eqUpper(head, "TRUNCATE");
  const bool isAlter = eqUpper(head, "ALTER");
  bool isCreateView = false;
  bool isCreateTableAs = false;
  if (isCreate) {
    bool sawTable = false;
    for (std::size_t k = 1; k < std::min<std::size_t>(tokens.size(), 10); ++k) {
      if (tokens[k].kind != TokenKind::Word) continue;
      if (eqUpper(tokens[k].text, "VIEW")) {
        isCreateView = true;
        break;
      }
      if (eqUpper(tokens[k].text, "TABLE")) {
        sawTable = true;
        continue;
      }
      if (sawTable && eqUpper(tokens[k].text, "AS") &&
          k + 1 < tokens.size() && tokens[k + 1].kind == TokenKind::Word &&
          (eqUpper(tokens[k + 1].text, "SELECT") || eqUpper(tokens[k + 1].text, "WITH"))) {
        isCreateTableAs = true;
        break;
      }
      if (eqUpper(tokens[k].text, "INDEX") || eqUpper(tokens[k].text, "SCHEMA") ||
          eqUpper(tokens[k].text, "DATABASE")) {
        break;
      }
    }
  }

  int parenDepth = 0;
  bool sawValuesOrSet = false;
  bool sawJoinWord = false;
  bool inSqliteFrom = false;
  bool sawSqliteCommaInFrom = false;
  bool isCreateIndex = false;
  if (isCreate) {
    for (std::size_t k = 1; k < std::min<std::size_t>(tokens.size(), 6); ++k) {
      if (tokens[k].kind == TokenKind::Word && eqUpper(tokens[k].text, "INDEX")) {
        isCreateIndex = true;
        break;
      }
    }
  }
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") {
      ++parenDepth;
      continue;
    }
    if (t.kind == TokenKind::Symbol && t.text == ")") {
      if (parenDepth > 0) --parenDepth;
      continue;
    }
    if (isSqlite && t.kind == TokenKind::Symbol && t.text == "||") {
      return true;
    }
    if (isSqlite && isSelect && parenDepth == 0 && t.kind == TokenKind::Symbol && t.text == ",") {
      if (i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Symbol && tokens[i + 1].text == "(") {
        return true;
      }
      if (inSqliteFrom) {
        if (sawJoinWord) return true;
        sawSqliteCommaInFrom = true;
      }
    }
    if (t.kind != TokenKind::Word) continue;
    const std::string_view w = t.text;
    if (isSqlite && isSelect && eqUpper(w, "VALUES")) {
      return true;
    }
    if (isSqlite && isSelect && parenDepth == 0) {
      if (eqUpper(w, "FROM")) { inSqliteFrom = true; sawSqliteCommaInFrom = false; }
      else if (eqUpper(w, "WHERE") || eqUpper(w, "GROUP") || eqUpper(w, "HAVING") ||
               eqUpper(w, "ORDER") || eqUpper(w, "LIMIT") || eqUpper(w, "UNION") ||
               eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT") || eqUpper(w, "WINDOW")) {
        inSqliteFrom = false;
      } else if (eqUpper(w, "JOIN") && sawSqliteCommaInFrom) {
        return true;
      }
    }
    if (parenDepth == 0 && eqUpper(w, "JOIN")) {
      sawJoinWord = true;
    }
    if (isSqlite && isSelect && parenDepth == 0 && eqUpper(w, "ON") && !sawJoinWord) {
      return true;
    }

    if (eqUpper(w, "FOR") && parenDepth == 0) {
      if (!isSelect) return true;
      bool validLock = false;
      std::size_t k = i + 1;
      if (k < tokens.size() && tokens[k].kind == TokenKind::Word && eqUpper(tokens[k].text, "UPDATE")) {
        validLock = true;
        ++k;
      } else if (k < tokens.size() && tokens[k].kind == TokenKind::Word && eqUpper(tokens[k].text, "SHARE")) {
        validLock = true;
        ++k;
      } else if (k + 2 < tokens.size() && tokens[k].kind == TokenKind::Word &&
                 eqUpper(tokens[k].text, "NO") && eqUpper(tokens[k + 1].text, "KEY") &&
                 eqUpper(tokens[k + 2].text, "UPDATE")) {
        validLock = true;
        k += 3;
      } else if (k + 1 < tokens.size() && tokens[k].kind == TokenKind::Word &&
                 eqUpper(tokens[k].text, "KEY") && eqUpper(tokens[k + 1].text, "SHARE")) {
        validLock = true;
        k += 2;
      }
      if (!validLock) return true;
      if (k < tokens.size() && tokens[k].kind == TokenKind::Word && eqUpper(tokens[k].text, "OF")) {
        ++k;
        bool sawTarget = false;
        while (k < tokens.size()) {
          if (!isIdentToken(tokens[k])) break;
          sawTarget = true;
          ++k;
          if (k + 1 < tokens.size() && tokens[k].kind == TokenKind::Symbol && tokens[k].text == ".") {
            k += 2;
          }
          if (k < tokens.size() && tokens[k].kind == TokenKind::Symbol && tokens[k].text == ",") {
            ++k;
            continue;
          }
          break;
        }
        if (!sawTarget) return true;
      }
      if (k < tokens.size() && tokens[k].kind == TokenKind::Word && eqUpper(tokens[k].text, "WAIT")) {
        return true;
      }
      if (k < tokens.size() && tokens[k].kind == TokenKind::Word) {
        if (eqUpper(tokens[k].text, "NOWAIT")) ++k;
        else if (eqUpper(tokens[k].text, "SKIP") && k + 1 < tokens.size() &&
                 eqUpper(tokens[k + 1].text, "LOCKED")) k += 2;
        else return true;
      }
      // Reject FOR UPDATE/SHARE combined with DISTINCT/GROUP/HAVING/OVER.
      for (const auto &tk : tokens) {
        if (tk.kind == TokenKind::Word &&
            (eqUpper(tk.text, "DISTINCT") || eqUpper(tk.text, "GROUP") ||
             eqUpper(tk.text, "HAVING") || eqUpper(tk.text, "OVER"))) {
          return true;
        }
      }
      continue;
    }
    if (isSqlite && (eqUpper(w, "USING") || eqUpper(w, "INDEXED") ||
                     eqUpper(w, "JSON_EACH") || eqUpper(w, "JSON_TREE") ||
                     eqUpper(w, "ISNULL") || eqUpper(w, "NOTNULL") ||
                     eqUpper(w, "CROSS") || eqUpper(w, "NATURAL") ||
                     eqUpper(w, "ROLLUP") ||
                     eqUpper(w, "CUBE") || eqUpper(w, "GROUPING") ||
                     eqUpper(w, "TRUE") || eqUpper(w, "FALSE") ||
                     eqUpper(w, "ESCAPE") || eqUpper(w, "OVER") ||
                     eqUpper(w, "FILTER") || eqUpper(w, "WINDOW") ||
                     eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") ||
                     eqUpper(w, "EXCEPT"))) {
      return true;
    }
    if (isSqlite && (eqUpper(w, "GROUP") || eqUpper(w, "HAVING"))) {
      return true;
    }
    if (isSqlite && isValues && (eqUpper(w, "ORDER") || eqUpper(w, "LIMIT"))) {
      return true;
    }
    if (isSqlite && isInsert && eqUpper(w, "DEFAULT")) {
      return true;
    }
    if (isSqlite && isTruncate) {
      return true;
    }
    if (isSqlite && isCreate) {
      return true;
    }
    if (isSqlite && eqUpper(w, "NOT") && i + 1 < tokens.size() &&
        tokens[i + 1].kind == TokenKind::Word && eqUpper(tokens[i + 1].text, "NULL") &&
        (i == 0 || tokens[i - 1].kind != TokenKind::Word || !eqUpper(tokens[i - 1].text, "IS"))) {
      return true;
    }
    if (eqUpper(w, "LOCK") ||
        eqUpper(w, "PREWHERE") ||
        eqUpper(w, "TABLESAMPLE") || eqUpper(w, "SAMPLE") || eqUpper(w, "PIVOT") ||
        eqUpper(w, "UNPIVOT") || eqUpper(w, "MATCH_RECOGNIZE") || eqUpper(w, "CONNECT") ||
        eqUpper(w, "PRIOR") || (!isInsert && eqUpper(w, "CONFLICT")) ||
        (!isInsert && eqUpper(w, "DUPLICATE")) ||
        eqUpper(w, "IGNORE") || (!isCreateView && eqUpper(w, "REPLACE")) ||
        eqUpper(w, "OUTFILE") || eqUpper(w, "DUMPFILE") ||
        eqUpper(w, "REGEX") || eqUpper(w, "REGEXP") || eqUpper(w, "RLIKE") ||
        eqUpper(w, "JSON_TABLE") || eqUpper(w, "UNNEST")) {
      return true;
    }
    if (eqUpper(w, "GLOB")) {
      for (std::size_t g = i + 1; g < tokens.size(); ++g) {
        if (tokens[g].kind == TokenKind::Word && eqUpper(tokens[g].text, "ESCAPE")) return true;
        if (tokens[g].kind == TokenKind::Symbol && (tokens[g].text == ";" || tokens[g].text == ")")) break;
      }
    }
    if (isSqlite && isInsert && eqUpper(w, "CONFLICT")) {
      return true;
    }
    if (isInsert && eqUpper(w, "CONFLICT")) {
      for (std::size_t c = i + 1; c < tokens.size(); ++c) {
        if (tokens[c].kind == TokenKind::Word && eqUpper(tokens[c].text, "CONFLICT")) return true;
      }
      bool sawDefOrSel = false;
      for (std::size_t c = 0; c < i; ++c) {
        if (tokens[c].kind == TokenKind::Word &&
            (eqUpper(tokens[c].text, "SELECT") ||
             (eqUpper(tokens[c].text, "DEFAULT") && c + 1 < i &&
              tokens[c + 1].kind == TokenKind::Word && eqUpper(tokens[c + 1].text, "VALUES")))) {
          sawDefOrSel = true;
          break;
        }
      }
      if (sawDefOrSel) return true;
    }
    if (isMerge && (eqUpper(w, "OUTPUT") || eqUpper(w, "SIGNAL") || eqUpper(w, "LOG") ||
                    (eqUpper(w, "BY") && i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
                     (eqUpper(tokens[i + 1].text, "SOURCE") || eqUpper(tokens[i + 1].text, "TARGET"))))) {
      return true;
    }
    if (isCreate && !isCreateView && eqUpper(w, "LIKE")) return true;
    if (!isCreate && !isAlter && (eqUpper(w, "CHECK") || eqUpper(w, "GENERATED") ||
                                  eqUpper(w, "AUTO_INCREMENT") || eqUpper(w, "IDENTITY") ||
                                  eqUpper(w, "REFERENCES") || eqUpper(w, "FOREIGN"))) {
      return true;
    }
    if (isAlter && (eqUpper(w, "GENERATED") || eqUpper(w, "AUTO_INCREMENT") || eqUpper(w, "IDENTITY"))) {
      return true;
    }
    if (isCreate && !isCreateView && !isCreateTableAs && parenDepth == 0 && eqUpper(w, "AS")) return true;
    if (isCreateTableAs && eqUpper(w, "DATA")) return true;
    if (isCreate && !isCreateView && parenDepth == 0 && eqUpper(w, "DEFAULT")) return true;
    if (isSelect && eqUpper(w, "PERCENT")) return true;
    if (isSelect && eqUpper(w, "INTO")) return true;
    if (isInsert && (eqUpper(w, "VALUES") || eqUpper(w, "SET"))) sawValuesOrSet = true;
    if (isInsert && sawValuesOrSet && eqUpper(w, "ON")) {
      const bool okConflict = i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
                              eqUpper(tokens[i + 1].text, "CONFLICT");
      const bool okConstraint = i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
                                eqUpper(tokens[i + 1].text, "CONSTRAINT");
      const bool okDupKey = i + 3 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
                            eqUpper(tokens[i + 1].text, "DUPLICATE") &&
                            tokens[i + 2].kind == TokenKind::Word &&
                            eqUpper(tokens[i + 2].text, "KEY") &&
                            tokens[i + 3].kind == TokenKind::Word &&
                            eqUpper(tokens[i + 3].text, "UPDATE");
      if (!okConflict && !okConstraint && !okDupKey) return true;
    }
    if ((isDrop || isTruncate || (isCreate && !isCreateIndex) || isAlter) &&
        eqUpper(w, "CONCURRENTLY")) {
      return true;
    }
    if ((isDrop || isTruncate || isCreate || isAlter) &&
        (eqUpper(w, "PURGE") || eqUpper(w, "ONLY"))) {
      return true;
    }
    if (isValues && (eqUpper(w, "INTO") || eqUpper(w, "PERCENT") || eqUpper(w, "TIES"))) {
      return true;
    }
  }
  return false;
}

} // namespace quesail::sql::compiler
