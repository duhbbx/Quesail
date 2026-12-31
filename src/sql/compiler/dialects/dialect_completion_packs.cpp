#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <array>
#include <mutex>
#include <unordered_map>

namespace quesail::sql::compiler {
namespace {

constexpr std::uint64_t tagBit(DialectCompletionTag tag) noexcept {
  return std::uint64_t{1} << static_cast<std::uint8_t>(tag);
}

DialectCompletionTraits buildTraitsFor(DialectProfile profile) noexcept {
  DialectCompletionTraits t;
  const Dialect d = profile.dialect;
  const SqlExtension ext = profile.extension;

  if (isDialectFamily(d, DialectFamily::MySql)) {
    t.tagMask |= tagBit(DialectCompletionTag::AnyMySqlFamily);
    t.supportsBacktickQuotes = true;
    t.supportsAtVariables = true;
    t.supportsRoutineVarDeclarations = true;
  }

  switch (d) {
  case Dialect::MySQL:
    t.tagMask |= tagBit(DialectCompletionTag::MySql);
    t.supportsSpecializedCastTypes = true;
    t.supportsMySqlEventDdl = true;
    t.supportsCallStatement = true;
    break;
  case Dialect::MariaDB:
    t.tagMask |= tagBit(DialectCompletionTag::MariaDb);
    t.supportsMySqlEventDdl = true;
    t.supportsCallStatement = true;
    break;
  case Dialect::TiDB:
    t.tagMask |= tagBit(DialectCompletionTag::TiDb);
    t.supportsMySqlEventDdl = false;
    t.supportsCallStatement = false;
    break;
  case Dialect::OceanBase:
    t.tagMask |= tagBit(DialectCompletionTag::OceanBase);
    t.supportsMySqlEventDdl = true;
    t.supportsCallStatement = true;
    break;
  case Dialect::PostgreSQL:
    t.tagMask |= tagBit(DialectCompletionTag::PostgreSql);
    t.supportsArraySubquery = true;
    t.supportsCallStatement = true;
    t.supportsWindowExclude = true;
    t.supportsWindowNullPlacement = true;
    t.supportsOnTrueJoin = true;
    t.supportsRoutineVarDeclarations = true;
    t.supportsJsonTableWalk = true;
    t.supportsIlike = true;
    break;
  case Dialect::Oracle:
    t.tagMask |= tagBit(DialectCompletionTag::Oracle);
    t.supportsApplyOperator = true;
    t.supportsCallStatement = true;
    t.supportsWindowNullPlacement = true;
    t.supportsOffsetRowsKeyword = true;
    t.supportsRoutineVarDeclarations = true;
    t.supportsRoutinePackageObjects = true;
    t.supportsOracleMacroOperand = true;
    t.supportsJsonTableWalk = true;
    t.supportsHierarchyClauses = true;
    t.supportsDualTable = true;
    break;
  case Dialect::SQLServer:
    t.tagMask |= tagBit(DialectCompletionTag::SqlServer);
    t.supportsBracketQuotes = true;
    t.supportsHashTempTables = true;
    t.supportsAtVariables = true;
    t.supportsBatchGo = true;
    t.supportsApplyOperator = true;
    t.supportsCallStatement = false;
    t.supportsOffsetRowsKeyword = true;
    t.supportsRoutineVarDeclarations = true;
    t.supportsJsonTableWalk = true;
    break;
  case Dialect::SqlAnywhere:
    t.tagMask |= tagBit(DialectCompletionTag::SqlAnywhere);
    t.supportsCallStatement = true;
    break;
  case Dialect::SQLite:
    t.tagMask |= tagBit(DialectCompletionTag::Sqlite);
    t.supportsBracketQuotes = true;
    t.supportsCallStatement = false;
    t.supportsWindowExclude = true;
    t.supportsWindowNullPlacement = true;
    t.supportsJsonTableWalk = true;
    break;
  case Dialect::Db2:
    t.tagMask |= tagBit(DialectCompletionTag::Db2);
    t.supportsCallStatement = true;
    t.supportsWindowNullPlacement = true;
    break;
  case Dialect::Firebird:
    t.tagMask |= tagBit(DialectCompletionTag::Firebird);
    t.supportsCallStatement = true;
    break;
  case Dialect::H2:
    t.tagMask |= tagBit(DialectCompletionTag::H2);
    t.supportsBracketQuotes = true;
    t.supportsBacktickQuotes = true;
    t.supportsCallStatement = true;
    t.supportsIlike = true;
    break;
  case Dialect::HsqlDb:
    t.tagMask |= tagBit(DialectCompletionTag::HsqlDb);
    t.supportsCallStatement = true;
    break;
  case Dialect::Trino:
    t.tagMask |= tagBit(DialectCompletionTag::Trino);
    t.supportsCallStatement = true;
    break;
  case Dialect::Snowflake:
    t.tagMask |= tagBit(DialectCompletionTag::Snowflake);
    t.supportsCallStatement = true;
    break;
  case Dialect::SapHana:
    t.tagMask |= tagBit(DialectCompletionTag::SapHana);
    t.supportsCallStatement = true;
    break;
  case Dialect::Teradata:
    t.tagMask |= tagBit(DialectCompletionTag::Teradata);
    t.supportsCallStatement = true;
    break;
  case Dialect::Exasol:
    t.tagMask |= tagBit(DialectCompletionTag::Exasol);
    t.supportsCallStatement = true;
    break;
  case Dialect::Informix:
    t.tagMask |= tagBit(DialectCompletionTag::Informix);
    t.supportsCallStatement = true;
    break;
  case Dialect::Kylin:
    t.tagMask |= tagBit(DialectCompletionTag::Kylin);
    t.supportsCallStatement = true;
    break;
  case Dialect::Ydb:
    t.tagMask |= tagBit(DialectCompletionTag::Ydb);
    t.supportsBacktickQuotes = true;
    t.supportsSpecialIdentChars = true;
    t.supportsCallStatement = true;
    break;
  case Dialect::Drill:
    t.tagMask |= tagBit(DialectCompletionTag::Drill);
    t.supportsBacktickQuotes = true;
    t.supportsDynamicIdentifierQuotes = true;
    t.supportsCallStatement = true;
    break;
  case Dialect::Cubrid:
    t.tagMask |= tagBit(DialectCompletionTag::Cubrid);
    t.supportsBacktickQuotes = true;
    t.supportsDynamicIdentifierQuotes = true;
    t.supportsCallStatement = true;
    break;
  case Dialect::GoogleSql:
    t.tagMask |= tagBit(DialectCompletionTag::GoogleSql);
    t.supportsBacktickQuotes = true;
    t.supportsCallStatement = true;
    break;
  case Dialect::KsqlDb:
    t.tagMask |= tagBit(DialectCompletionTag::KsqlDb);
    t.supportsSpecialIdentChars = true;
    t.supportsCallStatement = true;
    break;
  case Dialect::CouchbaseSql:
    t.tagMask |= tagBit(DialectCompletionTag::CouchbaseSql);
    t.supportsSpecialIdentChars = true;
    t.supportsCallStatement = true;
    break;
  default:
    t.supportsCallStatement = true;
    break;
  }

  if (ext == SqlExtension::Dameng) {
    t.supportsHierarchyClauses = true;
  }
  if (ext == SqlExtension::ClickHouse) {
    t.supportsBacktickQuotes = true;
  }
  if (isDorisGrammar(ext)) {
    t.supportsSpecializedCastTypes = true;
  }
  if (ext == SqlExtension::EdbAdvancedServer) {
    t.supportsRoutinePackageObjects = true;
  }

  return t;
}

void appendUnique(std::vector<std::string> &dst, std::initializer_list<const char *> items) {
  for (const char *item : items) {
    dst.emplace_back(item);
  }
}

void appendUnique(std::vector<std::string> &dst, const std::vector<std::string> &items) {
  for (const auto &item : items) {
    dst.push_back(item);
  }
}

DialectCompletionPack buildPackFor(DialectProfile profile) {
  DialectCompletionPack pack;
  pack.traits = buildTraitsFor(profile);
  const Dialect d = profile.dialect;
  const SqlExtension ext = profile.extension;
  const bool isMySqlFamily = isDialectFamily(d, DialectFamily::MySql);

  // General expression/clause keywords.
  if (isMySqlFamily || d == Dialect::PostgreSQL || d == Dialect::SQLite || d == Dialect::H2) {
    appendUnique(pack.generalKeywords, {"LIMIT", "OFFSET"});
  }
  if (d == Dialect::PostgreSQL) {
    appendUnique(pack.generalKeywords,
                 {"RETURNING", "ON CONFLICT", "MATERIALIZED VIEW", "LATERAL",
                  "ILIKE", "NOT ILIKE", "IS DISTINCT FROM", "IS NOT DISTINCT FROM",
                  "LANGUAGE plpgsql", "ELSIF"});
  }
  if (ext == SqlExtension::OpenGauss) {
    appendUnique(pack.generalKeywords,
                 {"DUAL", "START WITH", "CONNECT BY", "NOCYCLE", "ORDER SIBLINGS BY",
                  "ROWNUM", "PRIOR", "CONNECT_BY_ROOT", "LEVEL", "CONNECT_BY_ISLEAF",
                  "CONNECT_BY_ISCYCLE", "ENABLE ROW MOVEMENT", "DISABLE ROW MOVEMENT",
                  "INCREMENTAL MATERIALIZED VIEW", "NOT FENCED", "NOT SHIPPABLE"});
  }
  if (d == Dialect::Oracle) {
    appendUnique(pack.generalKeywords,
                 {"DUAL", "CONNECT BY", "START WITH", "ROWNUM", "ROWID",
                  "ELSIF", "EXCEPTION", "LOOP", "AUTHID CURRENT_USER"});
  }
  if (d == Dialect::H2) {
    appendUnique(pack.generalKeywords, {"FETCH FIRST", "ILIKE"});
  }
  if (d == Dialect::SQLServer) {
    appendUnique(pack.generalKeywords,
                 {"TOP", "OUTPUT", "GO", "MERGE", "CROSS APPLY",
                  "OUTER APPLY", "TRY", "CATCH", "EXEC"});
  }
  if (isMySqlFamily) {
    appendUnique(pack.generalKeywords,
                 {"AUTO_INCREMENT", "ENGINE", "DELIMITER", "ELSEIF", "LEAVE",
                  "LOOP", "CALL"});
  }
  if (d == Dialect::PostgreSQL || d == Dialect::Oracle || d == Dialect::SQLServer) {
    appendUnique(pack.generalKeywords, {"GROUPING SETS", "ROLLUP", "CUBE"});
  }
  if (isMySqlFamily) {
    appendUnique(pack.generalKeywords, {"WITH ROLLUP"});
  }

  // CREATE <object> keywords.
  if (ext == SqlExtension::Dameng) {
    appendUnique(pack.createObjectKeywords, {"SPATIAL INDEX", "BITMAP INDEX"});
  }
  if (isMySqlFamily && d != Dialect::TiDB) {
    appendUnique(pack.createObjectKeywords, {"EVENT"});
  }
  if (d != Dialect::SQLite) {
    appendUnique(pack.createObjectKeywords, {"SCHEMA"});
  }
  if (isMySqlFamily || d == Dialect::PostgreSQL || d == Dialect::SQLServer) {
    appendUnique(pack.createObjectKeywords, {"DATABASE"});
  }
  if (d == Dialect::PostgreSQL || d == Dialect::Oracle || d == Dialect::SQLServer) {
    appendUnique(pack.createObjectKeywords, {"SEQUENCE", "TYPE"});
  }
  if (d == Dialect::PostgreSQL || d == Dialect::Oracle) {
    appendUnique(pack.createObjectKeywords, {"MATERIALIZED VIEW"});
  }
  if (d == Dialect::PostgreSQL && usesCoreSqlGrammar(ext)) {
    appendUnique(pack.createObjectKeywords, {"EXTENSION"});
  }
  if (d == Dialect::Oracle || d == Dialect::SQLServer) {
    appendUnique(pack.createObjectKeywords, {"SYNONYM"});
  }
  if (d == Dialect::Oracle) {
    appendUnique(pack.createObjectKeywords, {"PACKAGE"});
  }
  if (d == Dialect::MySQL || d == Dialect::MariaDB) {
    appendUnique(pack.createObjectKeywords, {"ALGORITHM", "DEFINER", "SQL SECURITY"});
  }

  // Data types.
  if (d == Dialect::Oracle) {
    pack.replaceBuiltInTypes = true;
    appendUnique(pack.dataTypes,
                 {"NUMBER", "VARCHAR2", "NVARCHAR2", "CHAR", "DATE",
                  "TIMESTAMP", "CLOB", "BLOB", "PLS_INTEGER", "BOOLEAN"});
  } else {
    if (isMySqlFamily) {
      appendUnique(pack.dataTypes, {"INT", "TEXT", "DATETIME", "JSON", "DOUBLE", "BOOLEAN"});
    }
    if (d == Dialect::PostgreSQL) {
      appendUnique(pack.dataTypes,
                   {"TEXT", "JSONB", "JSON", "BOOLEAN", "UUID", "BYTEA", "TIMESTAMPTZ"});
    }
    if (d == Dialect::PostgreSQL && ext == SqlExtension::CockroachDb) {
      appendUnique(pack.dataTypes,
                   {"STRING", "BYTES", "BLOB", "INT", "INT2", "INT4", "INT8", "INT64", "VECTOR"});
    }
    if (isDorisGrammar(ext)) {
      appendUnique(pack.dataTypes,
                   {"LARGEINT", "TINYINT", "FLOAT", "STRING", "DATEV2",
                    "DATETIMEV2", "DECIMALV3", "HLL", "BITMAP"});
    }
    if (ext == SqlExtension::Redshift) {
      appendUnique(pack.dataTypes, {"SUPER", "VARBYTE", "VARBINARY", "BINARY VARYING"});
    }
    if (d == Dialect::Db2) {
      appendUnique(pack.dataTypes,
                   {"DECFLOAT", "REAL", "DOUBLE", "BOOLEAN", "TIME", "CLOB", "BLOB", "XML"});
    }
    if (d == Dialect::Firebird) {
      appendUnique(pack.dataTypes, {"FLOAT", "DOUBLE PRECISION", "BOOLEAN", "TIME", "BLOB"});
    }
    if (d == Dialect::SQLServer) {
      appendUnique(pack.dataTypes,
                   {"INT", "TINYINT", "FLOAT", "REAL", "NVARCHAR", "NCHAR", "BIT", "TIME",
                    "DATETIME", "DATETIME2", "SMALLDATETIME", "DATETIMEOFFSET", "BINARY",
                    "UNIQUEIDENTIFIER", "VARBINARY", "MONEY", "SMALLMONEY", "HIERARCHYID", "XML"});
    }
  }
  if (ext == SqlExtension::Dameng) {
    appendUnique(pack.dataTypes,
                 {"INTERVAL", "TIME", "DATETIME", "TIME WITH TIME ZONE",
                  "DATETIME WITH TIME ZONE", "TIMESTAMP WITH TIME ZONE",
                  "TIMESTAMP WITH LOCAL TIME ZONE"});
  }

  return pack;
}

struct PackKey {
  Dialect dialect;
  SqlExtension extension;
  bool operator==(const PackKey &o) const noexcept {
    return dialect == o.dialect && extension == o.extension;
  }
};

struct PackKeyHash {
  std::size_t operator()(const PackKey &k) const noexcept {
    return (static_cast<std::size_t>(k.dialect) * 1315423911u) ^
           static_cast<std::size_t>(k.extension);
  }
};

} // namespace

DialectCompletionTraits completionDialectTraits(DialectProfile profile) noexcept {
  return buildTraitsFor(profile);
}

DialectCompletionTraits completionDialectTraits(Dialect dialect) noexcept {
  static const auto kTable = []() {
    std::array<DialectCompletionTraits, static_cast<std::size_t>(Dialect::Count)> table{};
    for (std::size_t i = 0; i < table.size(); ++i) {
      table[i] = buildTraitsFor(DialectProfile{static_cast<Dialect>(i), SqlExtension::None});
    }
    return table;
  }();
  const auto idx = static_cast<std::size_t>(dialect);
  if (idx < kTable.size()) return kTable[idx];
  return DialectCompletionTraits{};
}

bool dialectMatches(DialectProfile profile, DialectCompletionTag tag) noexcept {
  return completionDialectTraits(profile).hasTag(tag);
}

bool dialectMatches(Dialect dialect, DialectCompletionTag tag) noexcept {
  return completionDialectTraits(dialect).hasTag(tag);
}

const DialectCompletionPack &builtinDialectCompletionPack(DialectProfile profile) {
  static std::mutex mutex;
  static std::unordered_map<PackKey, DialectCompletionPack, PackKeyHash> cache;
  const PackKey key{profile.dialect, profile.extension};
  std::lock_guard<std::mutex> lock(mutex);
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;
  auto [inserted, _] = cache.emplace(key, buildPackFor(profile));
  return inserted->second;
}

DialectCompletionPack effectiveDialectCompletionPack(DialectProfile profile) {
  DialectCompletionPack merged = builtinDialectCompletionPack(profile);
  const auto pluginPack = DialectRegistry::instance().findCompletionPack(profile);
  if (!pluginPack) return merged;
  appendUnique(merged.generalKeywords, pluginPack->generalKeywords);
  appendUnique(merged.statementKeywords, pluginPack->statementKeywords);
  appendUnique(merged.createObjectKeywords, pluginPack->createObjectKeywords);
  if (pluginPack->replaceBuiltInTypes) {
    merged.dataTypes = pluginPack->dataTypes;
    merged.replaceBuiltInTypes = true;
  } else {
    appendUnique(merged.dataTypes, pluginPack->dataTypes);
  }
  for (const auto &entry : pluginPack->entries) {
    merged.entries.push_back(entry);
  }
  return merged;
}

} // namespace quesail::sql::compiler
