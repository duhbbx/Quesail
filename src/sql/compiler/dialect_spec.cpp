#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace quesail::sql::compiler {
namespace {

std::string upperAsciiLocal(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::string trimAsciiLocal(std::string_view s) {
  std::size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  std::size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return std::string(s.substr(a, b - a));
}

DialectSpec makeSpec(DialectProfile profile) {
  DialectSpec s;
  s.profile = profile;

  const auto isPgCompat = [](SqlExtension ext) {
    return ext == SqlExtension::None || ext == SqlExtension::HighGo ||
           ext == SqlExtension::Vastbase || ext == SqlExtension::PolarDbPostgres ||
           ext == SqlExtension::IvorySql;
  };

  if (profile.dialect == Dialect::PostgreSQL &&
      (isPgCompat(profile.extension) || profile.extension == SqlExtension::OpenGauss)) {
    s.supportsPlanSql = true;
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.pagination = PlanPaginationStyle::LimitOffset;
    s.supportsNullsOrdering = true;
    s.supportsCteMaterializedHint = true;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.requiresDualForTablelessSelect = false;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = true;
    s.supportsReturning = true;
    s.supportsIlike = true;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = true;
    s.supportsQualify = false;
    s.supportsDistinctOn = true;
    s.nullsSortHighByDefault = true;
    s.supportsParallelScan = true;
    s.engineFamily = profile.extension == SqlExtension::OpenGauss ? "opengauss" : "postgresql";
    return s;
  }

  if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::DuckDb) {
    // Keep supportsPlanSql = false so DuckDB does not route to the PG SQL emitter unexpectedly.
    s.supportsPlanSql = false;
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.pagination = PlanPaginationStyle::LimitOffset;
    s.supportsNullsOrdering = true;
    s.supportsCteMaterializedHint = true;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.requiresDualForTablelessSelect = false;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = true;
    s.supportsReturning = true;
    s.supportsIlike = true;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = true;
    s.supportsQualify = true;
    s.supportsDistinctOn = true;
    s.nullsSortHighByDefault = true;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsParallelScan = true;
    s.supportsBitmapOrIndexScan = false;
    s.scanIoMultiplier = 0.25;
    s.hashJoinMultiplier = 0.7;
    s.engineFamily = "duckdb";
    return s;
  }

  if ((profile.dialect == Dialect::MySQL || profile.dialect == Dialect::MariaDB) &&
      profile.extension == SqlExtension::None) {
    s.supportsPlanSql = true;
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PlanPaginationStyle::LimitMaxOffset;
    s.supportsNullsOrdering = false;
    s.supportsCteMaterializedHint = false;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.requiresDualForTablelessSelect = false;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = false;
    s.concatUsesFunction = true;
    s.distinctFromSupported = true;
    s.distinctFromOperator = "<=>";
    s.supportsReturning = (profile.dialect == Dialect::MariaDB);
    s.supportsIlike = false;
    s.supportsFullOuterJoin = false;
    s.supportsLateral = (profile.dialect == Dialect::MySQL);
    s.supportsQualify = false;
    s.supportsDistinctOn = false;
    s.nullsSortHighByDefault = false;
    s.supportsMergeJoin = false;
    s.engineFamily = profile.dialect == Dialect::MariaDB ? "mariadb" : "mysql";
    return s;
  }

  if (profile.dialect == Dialect::MySQL && profile.extension == SqlExtension::ClickHouse) {
    s.supportsPlanSql = true;
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PlanPaginationStyle::LimitOffset;
    s.supportsNullsOrdering = true;
    s.supportsCteMaterializedHint = false;
    s.supportsRecursiveKeyword = false;
    s.supportsAsOnDerivedTable = true;
    s.requiresDualForTablelessSelect = false;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = false;
    s.concatUsesFunction = true;
    s.distinctFromSupported = false;
    s.supportsReturning = false;
    s.supportsIlike = true;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = false;
    s.supportsQualify = true;
    s.supportsDistinctOn = false;
    s.nullsSortHighByDefault = true;
    s.storageLayout = StorageLayout::Columnar;
    s.supportsMergeJoin = false;
    s.supportsParallelScan = true;
    s.supportsBitmapOrIndexScan = false;
    s.scanIoMultiplier = 0.2;
    s.hashJoinMultiplier = 0.75;
    s.engineFamily = "clickhouse";
    return s;
  }

  if (profile.dialect == Dialect::OceanBase && profile.extension == SqlExtension::None) {
    s.supportsPlanSql = true;
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PlanPaginationStyle::LimitMaxOffset;
    s.supportsNullsOrdering = false;
    s.supportsCteMaterializedHint = false;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.requiresDualForTablelessSelect = false;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = false;
    s.concatUsesFunction = true;
    s.distinctFromSupported = true;
    s.distinctFromOperator = "<=>";
    s.supportsReturning = false;
    s.supportsIlike = false;
    s.supportsFullOuterJoin = false;
    s.supportsLateral = true;
    s.supportsQualify = false;
    s.supportsDistinctOn = false;
    s.nullsSortHighByDefault = false;
    s.storageLayout = StorageLayout::HybridHtap;
    s.supportsParallelScan = true;
    s.scanIoMultiplier = 0.9;
    s.engineFamily = "oceanbase-mysql";
    return s;
  }

  if (profile.dialect == Dialect::TiDB && profile.extension == SqlExtension::None) {
    s.supportsPlanSql = true;
    s.quoteStyle = IdentifierQuoteStyle::Backtick;
    s.pagination = PlanPaginationStyle::LimitMaxOffset;
    s.supportsNullsOrdering = false;
    s.supportsCteMaterializedHint = false;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.requiresDualForTablelessSelect = false;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = false;
    s.concatUsesFunction = true;
    s.distinctFromSupported = true;
    s.distinctFromOperator = "<=>";
    s.supportsReturning = false;
    s.supportsIlike = false;
    s.supportsFullOuterJoin = false;
    s.supportsLateral = false;
    s.supportsQualify = false;
    s.supportsDistinctOn = false;
    s.nullsSortHighByDefault = false;
    s.storageLayout = StorageLayout::HybridHtap;
    s.supportsParallelScan = true;
    s.scanIoMultiplier = 0.85;
    s.engineFamily = "tidb";
    return s;
  }

  if (profile.dialect == Dialect::SQLite && profile.extension == SqlExtension::None) {
    s.supportsPlanSql = true;
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.pagination = PlanPaginationStyle::LimitNegOneOffset;
    s.supportsNullsOrdering = true;
    s.supportsCteMaterializedHint = false;
    s.supportsRecursiveKeyword = true;
    s.supportsAsOnDerivedTable = true;
    s.requiresDualForTablelessSelect = false;
    s.supportsBooleanLiterals = true;
    s.supportsNativeValues = true;
    s.supportsReturning = true;
    s.supportsIlike = false;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = false;
    s.supportsQualify = false;
    s.supportsDistinctOn = false;
    s.nullsSortHighByDefault = false;
    s.supportsHashJoin = false;
    s.supportsMergeJoin = false;
    s.supportsPartitionPruning = false;
    s.engineFamily = "sqlite";
    return s;
  }

  if (profile.dialect == Dialect::Oracle &&
      (profile.extension == SqlExtension::None || profile.extension == SqlExtension::Dameng ||
       profile.extension == SqlExtension::OceanBaseOracle)) {
    s.supportsPlanSql = true;
    s.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    s.pagination = PlanPaginationStyle::OffsetFetch;
    s.supportsNullsOrdering = true;
    s.supportsCteMaterializedHint = false;
    s.supportsRecursiveKeyword = false;
    s.supportsAsOnDerivedTable = false;
    s.requiresDualForTablelessSelect = true;
    s.supportsBooleanLiterals = false;
    s.supportsNativeValues = false;
    s.emptyStringIsNull = true;
    s.exceptKeyword = "MINUS";
    s.distinctFromSupported = false;
    s.supportsReturning = true;
    s.supportsIlike = false;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = true;
    s.supportsQualify = false;
    s.supportsDistinctOn = false;
    s.nullsSortHighByDefault = true;
    s.supportsParallelScan = true;
    if (profile.extension == SqlExtension::Dameng) {
      s.engineFamily = "dameng";
    } else if (profile.extension == SqlExtension::OceanBaseOracle) {
      s.storageLayout = StorageLayout::HybridHtap;
      s.scanIoMultiplier = 0.9;
      s.engineFamily = "oceanbase-oracle";
    } else {
      s.engineFamily = "oracle";
    }
    return s;
  }

  if (profile.dialect == Dialect::SQLServer && profile.extension == SqlExtension::None) {
    s.supportsPlanSql = true;
    s.quoteStyle = IdentifierQuoteStyle::Bracket;
    s.pagination = PlanPaginationStyle::TopOrOffsetFetch;
    s.supportsNullsOrdering = false;
    s.supportsCteMaterializedHint = false;
    s.supportsRecursiveKeyword = false;
    s.supportsAsOnDerivedTable = true;
    s.requiresDualForTablelessSelect = false;
    s.supportsBooleanLiterals = false;
    s.supportsNativeValues = true;
    s.concatUsesFunction = true;
    s.distinctFromSupported = false;
    s.supportsReturning = false;
    s.supportsIlike = false;
    s.supportsFullOuterJoin = true;
    s.supportsLateral = false;
    s.supportsQualify = false;
    s.supportsDistinctOn = false;
    s.nullsSortHighByDefault = false;
    s.supportsParallelScan = true;
    s.engineFamily = "sqlserver";
    return s;
  }

  return s;
}

const std::vector<DialectSpec> &specTable() {
  static const std::vector<DialectSpec> specs = {
      makeSpec({Dialect::PostgreSQL, SqlExtension::None}),
      makeSpec({Dialect::PostgreSQL, SqlExtension::HighGo}),
      makeSpec({Dialect::PostgreSQL, SqlExtension::Vastbase}),
      makeSpec({Dialect::PostgreSQL, SqlExtension::PolarDbPostgres}),
      makeSpec({Dialect::PostgreSQL, SqlExtension::IvorySql}),
      makeSpec({Dialect::PostgreSQL, SqlExtension::OpenGauss}),
      makeSpec({Dialect::PostgreSQL, SqlExtension::DuckDb}),
      makeSpec({Dialect::MySQL, SqlExtension::None}),
      makeSpec({Dialect::MariaDB, SqlExtension::None}),
      makeSpec({Dialect::MySQL, SqlExtension::ClickHouse}),
      makeSpec({Dialect::OceanBase, SqlExtension::None}),
      makeSpec({Dialect::TiDB, SqlExtension::None}),
      makeSpec({Dialect::SQLite, SqlExtension::None}),
      makeSpec({Dialect::Oracle, SqlExtension::None}),
      makeSpec({Dialect::Oracle, SqlExtension::Dameng}),
      makeSpec({Dialect::Oracle, SqlExtension::OceanBaseOracle}),
      makeSpec({Dialect::SQLServer, SqlExtension::None}),
  };
  return specs;
}

} // namespace

std::string DialectSpec::quoteIdentifier(std::string_view ident) const {
  std::string out;
  out.reserve(ident.size() + 4);
  switch (quoteStyle) {
  case IdentifierQuoteStyle::DoubleQuote:
    out.push_back('"');
    for (const char ch : ident) {
      if (ch == '"')
        out.push_back('"');
      out.push_back(ch);
    }
    out.push_back('"');
    break;
  case IdentifierQuoteStyle::Backtick:
    out.push_back('`');
    for (const char ch : ident) {
      if (ch == '`')
        out.push_back('`');
      out.push_back(ch);
    }
    out.push_back('`');
    break;
  case IdentifierQuoteStyle::Bracket:
    out.push_back('[');
    for (const char ch : ident) {
      if (ch == ']')
        out.push_back(']');
      out.push_back(ch);
    }
    out.push_back(']');
    break;
  }
  return out;
}

std::string DialectSpec::mapCastType(std::string_view rawType) const {
  const std::string t = upperAsciiLocal(trimAsciiLocal(rawType));
  if (t.empty()) return "VARCHAR";

  std::string base = t;
  std::string args;
  const std::size_t lp = t.find('(');
  if (lp != std::string::npos) {
    base = trimAsciiLocal(std::string_view(t).substr(0, lp));
    args = trimAsciiLocal(std::string_view(t).substr(lp));
  }

  const bool isMySqlLike =
      (engineFamily == "mysql" || engineFamily == "mariadb" ||
       engineFamily == "tidb" || engineFamily == "oceanbase-mysql");
  const bool isOracleLike =
      (engineFamily == "oracle" || engineFamily == "dameng" ||
       engineFamily == "oceanbase-oracle");
  const bool isSqlServer = (engineFamily == "sqlserver");
  const bool isSqlite = (engineFamily == "sqlite");

  const bool isStr =
      (base == "VARCHAR" || base == "NVARCHAR" || base == "TEXT" ||
       base == "VARCHAR2" || base == "NVARCHAR2" || base == "CHAR VARYING" ||
       base == "CLOB");
  const bool isBigInt = (base == "BIGINT" || base == "INT8");
  const bool isInt = (base == "INT" || base == "INTEGER" || base == "INT4" ||
                      base == "SMALLINT" || base == "INT2" || base == "SIGNED");
  const bool isDouble =
      (base == "DOUBLE" || base == "DOUBLE PRECISION" || base == "FLOAT8");
  const bool isBool = (base == "BOOLEAN" || base == "BOOL" || base == "BIT");
  const bool isTs = (base == "TIMESTAMP" || base == "DATETIME" || base == "DATETIME2");

  if (isMySqlLike) {
    if (isStr) return args.empty() ? "CHAR" : ("CHAR" + args);
    if (isBigInt || isInt) return "SIGNED";
    if (isBool) return "UNSIGNED";
    if (isDouble) return "DOUBLE";
    if (isTs) return "DATETIME";
    if (base == "DECIMAL" || base == "NUMERIC") return "DECIMAL" + args;
    return t;
  }
  if (isOracleLike) {
    if (isStr) return args.empty() ? "VARCHAR2(4000)" : ("VARCHAR2" + args);
    if (isBigInt) return "NUMBER(19)";
    if (isInt) return "NUMBER(10)";
    if (isBool) return "NUMBER(1)";
    if (isDouble) return "BINARY_DOUBLE";
    if (isTs) return "TIMESTAMP";
    if (base == "NUMERIC" || base == "DECIMAL") return "NUMBER" + args;
    return t;
  }
  if (isSqlServer) {
    if (base == "TEXT" || base == "CLOB") return "NVARCHAR(MAX)";
    if (base == "VARCHAR" || base == "VARCHAR2" || base == "CHAR VARYING")
      return "VARCHAR" + (args.empty() ? std::string("(MAX)") : args);
    if (base == "NVARCHAR" || base == "NVARCHAR2")
      return "NVARCHAR" + (args.empty() ? std::string("(MAX)") : args);
    if (isBool) return "BIT";
    if (isDouble) return "FLOAT";
    if (isTs) return "DATETIME2";
    return t;
  }
  if (isSqlite) {
    if (isStr) return "TEXT";
    if (isBigInt || isInt || isBool) return "INTEGER";
    if (isDouble || base == "FLOAT" || base == "REAL") return "REAL";
    return t;
  }
  if (base == "VARCHAR2" || base == "NVARCHAR" || base == "NVARCHAR2")
    return args.empty() ? "VARCHAR" : ("VARCHAR" + args);
  if (base == "DOUBLE") return "DOUBLE PRECISION";
  if (base == "DATETIME" || base == "DATETIME2") return "TIMESTAMP";
  if (base == "SIGNED") return "BIGINT";
  if (base == "NUMBER") return args.empty() ? "NUMERIC" : ("NUMERIC" + args);
  return t;
}

std::string DialectSpec::mapScalarFunction(std::string_view rawFn) const {
  const std::string fn = upperAsciiLocal(rawFn);
  const bool isSqlServer = (engineFamily == "sqlserver");
  const bool isOracleOrSqlite =
      (engineFamily == "oracle" || engineFamily == "dameng" ||
       engineFamily == "oceanbase-oracle" || engineFamily == "sqlite");

  if (fn == "NVL" || fn == "IFNULL" || fn == "ISNULL")
    return "COALESCE";
  if (fn == "CHAR_LENGTH" || fn == "LENGTH" || fn == "LEN") {
    if (isSqlServer) return "LEN";
    if (isOracleOrSqlite) return "LENGTH";
    return "CHAR_LENGTH";
  }
  if (fn == "SUBSTR" || fn == "SUBSTRING")
    return isOracleOrSqlite ? "SUBSTR" : "SUBSTRING";
  if (fn == "CEIL" || fn == "CEILING")
    return isSqlServer ? "CEILING" : "CEIL";
  return fn;
}

const DialectSpec &dialectSpecFor(DialectProfile profile) {
  for (const auto &s : specTable()) {
    if (s.profile.dialect == profile.dialect && s.profile.extension == profile.extension)
      return s;
  }
  static const DialectSpec kFallback{};
  return kFallback;
}

std::vector<std::string_view> registeredDialectFamilies() {
  std::vector<std::string_view> families;
  for (const auto &s : specTable()) {
    if (std::find(families.begin(), families.end(), s.engineFamily) == families.end())
      families.push_back(s.engineFamily);
  }
  return families;
}

} // namespace quesail::sql::compiler
