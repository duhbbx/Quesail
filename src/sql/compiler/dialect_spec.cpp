#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include <algorithm>
#include <cctype>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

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

struct ProfileKey {
  Dialect dialect;
  SqlExtension extension;
  bool operator==(const ProfileKey &o) const noexcept {
    return dialect == o.dialect && extension == o.extension;
  }
};

struct ProfileKeyHash {
  std::size_t operator()(const ProfileKey &k) const noexcept {
    return (static_cast<std::size_t>(k.dialect) * 1315423911u) ^
           static_cast<std::size_t>(k.extension);
  }
};

const std::vector<DialectProfile> &coreProfileCatalog() {
  static const std::vector<DialectProfile> catalog = [] {
    std::vector<DialectProfile> out;
    out.reserve(static_cast<std::size_t>(Dialect::Count) + 16);
    for (int i = 0; i < static_cast<int>(Dialect::Count); ++i) {
      out.push_back(DialectProfile{static_cast<Dialect>(i), SqlExtension::None});
    }
    const DialectProfile extras[] = {
        {Dialect::PostgreSQL, SqlExtension::HighGo},
        {Dialect::PostgreSQL, SqlExtension::Vastbase},
        {Dialect::PostgreSQL, SqlExtension::PolarDbPostgres},
        {Dialect::PostgreSQL, SqlExtension::IvorySql},
        {Dialect::PostgreSQL, SqlExtension::OpenGauss},
        {Dialect::PostgreSQL, SqlExtension::DuckDb},
        {Dialect::PostgreSQL, SqlExtension::CockroachDb},
        {Dialect::PostgreSQL, SqlExtension::YugabyteDb},
        {Dialect::PostgreSQL, SqlExtension::EdbAdvancedServer},
        {Dialect::MySQL, SqlExtension::ClickHouse},
        {Dialect::MySQL, SqlExtension::Doris},
        {Dialect::MySQL, SqlExtension::StarRocks},
        {Dialect::Oracle, SqlExtension::Dameng},
        {Dialect::Oracle, SqlExtension::OceanBaseOracle},
    };
    for (const auto &p : extras) out.push_back(p);
    return out;
  }();
  return catalog;
}

const DialectSpec &builtinSpecCached(DialectProfile profile) {
  static std::mutex cacheMutex;
  static std::unordered_map<ProfileKey, std::unique_ptr<DialectSpec>, ProfileKeyHash> cache = [] {
    std::unordered_map<ProfileKey, std::unique_ptr<DialectSpec>, ProfileKeyHash> init;
    for (const auto &p : coreProfileCatalog()) {
      init.emplace(ProfileKey{p.dialect, p.extension},
                   std::make_unique<DialectSpec>(buildBuiltinDialectSpec(p)));
    }
    return init;
  }();

  const ProfileKey key{profile.dialect, profile.extension};
  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    auto it = cache.find(key);
    if (it != cache.end()) return *it->second;
    auto inserted = cache.emplace(key, std::make_unique<DialectSpec>(buildBuiltinDialectSpec(profile)));
    return *inserted.first->second;
  }
}

} // namespace

std::string DialectSpec::quoteIdentifier(std::string_view ident) const {
  if (auto hooked = DialectRegistry::instance().quoteIdentifierHook(profile, ident)) {
    return *hooked;
  }
  std::string out;
  out.reserve(ident.size() + 4);
  switch (quoteStyle) {
  case IdentifierQuoteStyle::DoubleQuote:
    out.push_back('"');
    for (const char ch : ident) {
      if (ch == '"') out.push_back('"');
      out.push_back(ch);
    }
    out.push_back('"');
    break;
  case IdentifierQuoteStyle::Backtick:
    out.push_back('`');
    for (const char ch : ident) {
      if (ch == '`') out.push_back('`');
      out.push_back(ch);
    }
    out.push_back('`');
    break;
  case IdentifierQuoteStyle::Bracket:
    out.push_back('[');
    for (const char ch : ident) {
      if (ch == ']') out.push_back(']');
      out.push_back(ch);
    }
    out.push_back(']');
    break;
  }
  return out;
}

std::string DialectSpec::mapCastType(std::string_view rawType) const {
  if (auto hooked = DialectRegistry::instance().mapCastTypeHook(profile, rawType)) {
    return *hooked;
  }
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
  if (auto hooked = DialectRegistry::instance().mapScalarFunctionHook(profile, rawFn)) {
    return *hooked;
  }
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
  if (const DialectSpec *pluginSpec = DialectRegistry::instance().findRegisteredSpec(profile)) {
    return *pluginSpec;
  }
  return builtinSpecCached(profile);
}

std::vector<std::string_view> registeredDialectFamilies() {
  std::vector<std::string_view> families;
  for (const auto &p : coreProfileCatalog()) {
    const auto &s = dialectSpecFor(p);
    if (std::find(families.begin(), families.end(), s.engineFamily) == families.end()) {
      families.push_back(s.engineFamily);
    }
  }
  return families;
}

} // namespace quesail::sql::compiler
