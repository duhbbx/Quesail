#include "quesail/sql/compiler/dialect_registry.hpp"
#include <algorithm>
#include <cctype>

namespace quesail::sql::compiler {
namespace {

std::string normalizeRegistryKey(std::string_view name) {
  std::string out(name);
  for (char &ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

bool isTimeSeriesDialect(Dialect dialect) noexcept {
  return dialect == Dialect::QuestDb || dialect == Dialect::InfluxDb3 ||
         dialect == Dialect::CnosDb || dialect == Dialect::Tdengine ||
         dialect == Dialect::IoTDbTable || dialect == Dialect::IoTDbTree;
}

IdentifierQuoteStyle resolveQuoteStyle(DialectProfile profile) noexcept {
  if (isMySqlDialect(profile.dialect)) return IdentifierQuoteStyle::Backtick;
  if (profile.dialect == Dialect::SQLServer || profile.dialect == Dialect::Access ||
      profile.dialect == Dialect::SqlAnywhere) {
    return IdentifierQuoteStyle::Bracket;
  }
  if (profile.dialect == Dialect::GoogleSql || profile.dialect == Dialect::SparkSql) {
    return IdentifierQuoteStyle::Backtick;
  }
  return IdentifierQuoteStyle::DoubleQuote;
}

std::string_view resolveDefaultSchema(DialectFamily family, DialectProfile profile) noexcept {
  switch (family) {
  case DialectFamily::Postgres:
    return "public";
  case DialectFamily::SqlServer:
    return "dbo";
  case DialectFamily::Sqlite:
    return "main";
  case DialectFamily::MySql:
    return "";
  case DialectFamily::Oracle:
    return "";
  default:
    if (profile.dialect == Dialect::Snowflake || profile.dialect == Dialect::H2) return "PUBLIC";
    if (profile.dialect == Dialect::Drill) return "dfs";
    return "";
  }
}

} // namespace

DialectFamily dialectFamily(Dialect dialect) noexcept {
  if (dialect == Dialect::PostgreSQL) return DialectFamily::Postgres;
  if (isMySqlDialect(dialect)) return DialectFamily::MySql;
  if (dialect == Dialect::Oracle) return DialectFamily::Oracle;
  if (dialect == Dialect::SQLServer) return DialectFamily::SqlServer;
  if (dialect == Dialect::SQLite) return DialectFamily::Sqlite;
  if (dialect == Dialect::Db2) return DialectFamily::Db2;
  if (dialect == Dialect::Firebird) return DialectFamily::Firebird;
  if (isWarehouseSql(dialect)) return DialectFamily::Warehouse;
  if (isLakehouseSql(dialect)) return DialectFamily::Lakehouse;
  if (isMppSql(dialect)) return DialectFamily::Mpp;
  if (isTimeSeriesDialect(dialect)) return DialectFamily::TimeSeries;
  if (isEmbeddedJavaSql(dialect)) return DialectFamily::EmbeddedJava;
  if (isInterSystemsSql(dialect)) return DialectFamily::InterSystems;
  return DialectFamily::Other;
}

DialectFamily dialectFamily(DialectProfile profile) noexcept {
  return dialectFamily(profile.dialect);
}

bool isDialectFamily(DialectProfile profile, DialectFamily family) noexcept {
  return dialectFamily(profile) == family;
}

bool isDialectFamily(Dialect dialect, DialectFamily family) noexcept {
  return dialectFamily(dialect) == family;
}

DialectDescriptor dialectDescriptor(DialectProfile profile) {
  DialectDescriptor desc;
  desc.profile = profile;
  desc.canonicalName = dialectProfileName(profile);
  desc.family = dialectFamily(profile);
  desc.quoteStyle = resolveQuoteStyle(profile);
  desc.defaultSchema = resolveDefaultSchema(desc.family, profile);
  desc.supportsQualify = quesail::sql::compiler::supportsQualify(profile.dialect, profile.extension);
  desc.supportsReturning = desc.family == DialectFamily::Postgres ||
                           desc.family == DialectFamily::Sqlite ||
                           desc.family == DialectFamily::Oracle ||
                           desc.family == DialectFamily::Firebird ||
                           profile.dialect == Dialect::MariaDB;
  desc.supportsOnConflict = desc.family == DialectFamily::Postgres ||
                            desc.family == DialectFamily::Sqlite;
  desc.supportsOnDuplicateKey = desc.family == DialectFamily::MySql;
  desc.caseInsensitiveIdentifiers = quesail::sql::compiler::caseInsensitiveIdentifiers(profile.dialect);
  desc.usesCoreSqlGrammar = quesail::sql::compiler::usesCoreSqlGrammar(profile.extension);
  desc.analysisOnly = quesail::sql::compiler::analysisOnlyProfile(profile);
  return desc;
}

DialectDescriptor dialectDescriptor(Dialect dialect) {
  return dialectDescriptor(DialectProfile{dialect, SqlExtension::None});
}

DialectRegistry &DialectRegistry::instance() {
  static DialectRegistry registry;
  return registry;
}

DialectDescriptor DialectRegistry::describe(DialectProfile profile) const {
  return dialectDescriptor(profile);
}

DialectDescriptor DialectRegistry::describe(Dialect dialect) const {
  return dialectDescriptor(dialect);
}

void DialectRegistry::registerExtensionDescriptor(std::string name, DialectDescriptor descriptor) {
  std::lock_guard<std::mutex> lock(mutex_);
  customDescriptors_[normalizeRegistryKey(name)] = descriptor;
}

std::optional<DialectDescriptor> DialectRegistry::findExtensionDescriptor(std::string_view name) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = customDescriptors_.find(normalizeRegistryKey(name));
  if (it == customDescriptors_.end()) return std::nullopt;
  return it->second;
}

void DialectRegistry::registerExtPayloadDumper(std::string_view key, ExtDumper dumper) {
  std::lock_guard<std::mutex> lock(mutex_);
  extDumpers_[std::string(key)] = std::move(dumper);
}

bool DialectRegistry::dumpRegisteredExtSlot(const DialectExtSlot &slot, std::ostream &out) const {
  if (slot.empty()) return false;
  ExtDumper dumper;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = extDumpers_.find(std::string(slot.key()));
    if (it == extDumpers_.end()) return false;
    dumper = it->second;
  }
  if (!dumper) return false;
  dumper(slot, out);
  return true;
}

} // namespace quesail::sql::compiler
