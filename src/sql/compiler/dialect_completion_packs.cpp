#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <mutex>
#include <unordered_map>

namespace quesail::sql::compiler {
namespace {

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
