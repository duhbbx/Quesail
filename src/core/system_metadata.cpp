// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "system_metadata.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QPair>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxSystemObjects = 20000;
constexpr int kMaxSystemColumns = 60000;
constexpr qint64 kSystemQueryByteBudget = 8 * 1024 * 1024;
constexpr qint64 kSystemTotalByteBudget = 16 * 1024 * 1024;
constexpr int kSystemTimeBudgetMs = 12000;

bool eqIgnoreCase(const QString &a, QLatin1String b) {
  return a.compare(b, Qt::CaseInsensitive) == 0;
}

QString sqlLiteral(QString value, DatabaseKind driver) {
  value.replace(QLatin1Char('\''), QStringLiteral("''"));
  if (usesNativePostgres(driver)) value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
  const QString prefix = usesNativePostgres(driver) ? QStringLiteral("E'")
                         : driver == DatabaseKind::SQLServer ? QStringLiteral("N'")
                                                             : QStringLiteral("'");
  return prefix + value + QLatin1Char('\'');
}

QString canonicalSystemSchema(DatabaseKind driver, const QString &schema) {
  if (driver == DatabaseKind::Dameng || usesOracleSql(driver))
    return QStringLiteral("SYS");
  if (driver == DatabaseKind::SQLServer) {
    if (eqIgnoreCase(schema, QLatin1String("sys"))) return QStringLiteral("sys");
    if (eqIgnoreCase(schema, QLatin1String("INFORMATION_SCHEMA")))
      return QStringLiteral("INFORMATION_SCHEMA");
  }
  if (driver == DatabaseKind::Db2)
    return schema.trimmed().toUpper();
  if (usesPostgresCompatibleSql(driver))
    return schema.trimmed().toLower();
  return schema.trimmed();
}

QString relationKindFromSqlServerType(const QString &type) {
  const auto t = type.trimmed().toUpper();
  if (t == QLatin1String("V")) return QStringLiteral("view");
  return QStringLiteral("table");
}

QString relationKindFromDb2Type(const QString &type) {
  const auto t = type.trimmed().toUpper();
  if (t == QLatin1String("V")) return QStringLiteral("view");
  if (t == QLatin1String("S")) return QStringLiteral("materializedView");
  return QStringLiteral("table");
}

QString relationKindFromOracleType(const QString &type) {
  const auto t = type.trimmed().toUpper();
  if (t == QLatin1String("VIEW")) return QStringLiteral("view");
  if (t == QLatin1String("MATERIALIZED VIEW")) return QStringLiteral("materializedView");
  return QStringLiteral("table");
}

QString relationKindFromPostgresRelkind(const QString &relkind) {
  const auto t = relkind.trimmed().toLower();
  if (t == QLatin1String("v")) return QStringLiteral("view");
  if (t == QLatin1String("m")) return QStringLiteral("materializedView");
  return QStringLiteral("table");
}

bool isDamengOrOracleCommonDictName(const QString &upper) {
  static const QSet<QString> kCommonNames = {
      QStringLiteral("DUAL"),
      QStringLiteral("DICT"),
      QStringLiteral("DICTIONARY"),
      QStringLiteral("GLOBAL_NAME"),
      QStringLiteral("SESSION_PRIVS"),
      QStringLiteral("SESSION_ROLES"),
      QStringLiteral("ROLE_SYS_PRIVS"),
      QStringLiteral("ROLE_TAB_PRIVS"),
      QStringLiteral("ROLE_ROLE_PRIVS"),
      QStringLiteral("NLS_SESSION_PARAMETERS"),
      QStringLiteral("NLS_DATABASE_PARAMETERS"),
      QStringLiteral("NLS_INSTANCE_PARAMETERS"),
      QStringLiteral("DATABASE_PROPERTIES"),
      QStringLiteral("TABLE_PRIVILEGES"),
  };
  return kCommonNames.contains(upper);
}

bool isDamengSysTableName(const QString &upper) {
  static const QSet<QString> kDamengNames = {
      QStringLiteral("SYSOBJECTS"),
      QStringLiteral("SYSCOLUMNS"),
      QStringLiteral("SYSINDEXES"),
      QStringLiteral("SYSTABLES"),
      QStringLiteral("SYSVIEWS"),
      QStringLiteral("SYSCONS"),
      QStringLiteral("SYSSTATS"),
      QStringLiteral("SYSUSERS"),
      QStringLiteral("SYSSCHEMAS"),
      QStringLiteral("SYSGRANTS"),
      QStringLiteral("SYSROLEGRANTS"),
      QStringLiteral("SYSSYSPRIVS"),
      QStringLiteral("SYSTABPRIVS"),
      QStringLiteral("SYSCOLPRIVS"),
      QStringLiteral("SYSSYNONYMS"),
      QStringLiteral("SYSSEQUENCES"),
      QStringLiteral("SYSTRIGGERS"),
      QStringLiteral("SYSPROCEDURES"),
      QStringLiteral("SYSFUNCTIONS"),
      QStringLiteral("SYSPACKAGES"),
      QStringLiteral("SYSTEXTS"),
      QStringLiteral("SYSSEGMENTS"),
      QStringLiteral("SYSTABLESPACES"),
      QStringLiteral("SYSDATAFILES"),
  };
  return kDamengNames.contains(upper);
}

int ensureObject(MetadataSnapshot &out, QHash<QString, int> &byName,
                 const QString &schema, const QString &name, const QString &kind) {
  const auto existing = byName.constFind(name);
  if (existing != byName.cend()) return existing.value();
  if (out.objects.size() >= kMaxSystemObjects || name.isEmpty()) return -1;
  MetadataObject obj;
  obj.kind = kind;
  obj.database = out.database;
  obj.schema = schema;
  obj.name = name;
  obj.key = metadataObjectFingerprint(obj.kind, obj.schema, obj.name);
  const int index = int(out.objects.size());
  out.objects.push_back(std::move(obj));
  byName.insert(name, index);
  return index;
}

void attachColumn(MetadataObject &obj, const QString &name, const QString &type, int ordinal) {
  if (name.isEmpty()) return;
  MetadataColumn col;
  col.name = name;
  col.type = type;
  col.ordinal = ordinal > 0 ? ordinal : int(obj.columns.size()) + 1;
  obj.columns.push_back(std::move(col));
}

} // namespace

QVector<SystemMetadataScope> systemMetadataScopesForDriver(DatabaseKind driver) {
  QVector<SystemMetadataScope> scopes;
  if (isMySqlFamily(driver)) {
    scopes.push_back({QStringLiteral("information_schema"), {}, true, false});
    scopes.push_back({QStringLiteral("performance_schema"), {}, false, false});
    scopes.push_back({QStringLiteral("sys"), {}, false, false});
    scopes.push_back({QStringLiteral("mysql"), {}, false, false});
    return scopes;
  }
  if (driver == DatabaseKind::Dameng) {
    scopes.push_back({{}, QStringLiteral("SYS"), true, true});
    return scopes;
  }
  if (usesOracleSql(driver)) {
    scopes.push_back({{}, QStringLiteral("SYS"), false, true});
    return scopes;
  }
  if (driver == DatabaseKind::SQLServer) {
    scopes.push_back({{}, QStringLiteral("sys"), true, false});
    scopes.push_back({{}, QStringLiteral("INFORMATION_SCHEMA"), false, false});
    return scopes;
  }
  if (driver == DatabaseKind::Db2) {
    scopes.push_back({{}, QStringLiteral("SYSCAT"), false, false});
    scopes.push_back({{}, QStringLiteral("SYSIBM"), false, false});
    scopes.push_back({{}, QStringLiteral("SYSIBMADM"), false, false});
    return scopes;
  }
  if (usesPostgresCompatibleSql(driver)) {
    scopes.push_back({{}, QStringLiteral("pg_catalog"), false, false});
    scopes.push_back({{}, QStringLiteral("information_schema"), false, false});
    if (driver == DatabaseKind::CockroachDb)
      scopes.push_back({{}, QStringLiteral("crdb_internal"), false, false});
    return scopes;
  }
  return scopes;
}

bool isSystemSchemaForDriver(DatabaseKind driver, const QString &schema) {
  if (schema.trimmed().isEmpty()) return false;
  const auto scopes = systemMetadataScopesForDriver(driver);
  for (const auto &scope : scopes) {
    if (!scope.schema.isEmpty() &&
        scope.schema.compare(schema.trimmed(), Qt::CaseInsensitive) == 0)
      return true;
  }
  return false;
}

bool isSystemMetadataScope(DatabaseKind driver, const QString &database, const QString &schema) {
  if (isSystemSchemaForDriver(driver, schema)) return true;
  if (isMySqlFamily(driver)) {
    return eqIgnoreCase(database, QLatin1String("information_schema")) ||
           eqIgnoreCase(database, QLatin1String("performance_schema")) ||
           eqIgnoreCase(database, QLatin1String("sys")) ||
           eqIgnoreCase(database, QLatin1String("mysql"));
  }
  if (driver == DatabaseKind::SQLServer) {
    return eqIgnoreCase(database, QLatin1String("master")) ||
           eqIgnoreCase(database, QLatin1String("msdb")) ||
           eqIgnoreCase(database, QLatin1String("model")) ||
           eqIgnoreCase(database, QLatin1String("tempdb"));
  }
  return false;
}

bool isUnqualifiedSystemRelationName(DatabaseKind driver, const QString &name) {
  if (driver != DatabaseKind::Dameng && !usesOracleSql(driver)) return false;
  if (name.isEmpty()) return false;
  const auto upper = name.toUpper();
  if (upper.startsWith(QLatin1String("V$")) || upper.startsWith(QLatin1String("GV$")) ||
      upper.startsWith(QLatin1String("VSYS")) || upper.startsWith(QLatin1String("USER_")) ||
      upper.startsWith(QLatin1String("ALL_")) || upper.startsWith(QLatin1String("DBA_")) ||
      upper.startsWith(QLatin1String("CDB_")))
    return true;
  if (isDamengOrOracleCommonDictName(upper)) return true;
  if (driver == DatabaseKind::Dameng && isDamengSysTableName(upper)) return true;
  return false;
}

bool supportsRelatedMetadata(DatabaseKind driver) {
  return isMySqlFamily(driver) || driver == DatabaseKind::Dameng ||
         usesOracleSql(driver) || driver == DatabaseKind::SQLServer ||
         driver == DatabaseKind::Db2 || usesPostgresCompatibleSql(driver) ||
         driver == DatabaseKind::Informix || driver == DatabaseKind::GBase8s;
}

QString effectiveCompletionSchema(const MetadataSnapshot &snapshot) {
  if (!snapshot.schema.isEmpty()) return snapshot.schema;
  if (usesPostgresCompatibleSql(snapshot.driver)) {
    for (const auto &entry : snapshot.searchPath) {
      if (!entry.isEmpty() &&
          entry.compare(QLatin1String("pg_catalog"), Qt::CaseInsensitive) != 0 &&
          !entry.startsWith(QLatin1String("pg_temp"), Qt::CaseInsensitive))
        return entry;
    }
    return snapshot.searchPath.value(0);
  }
  switch (snapshot.driver) {
  case DatabaseKind::Oracle:
  case DatabaseKind::OceanBaseOracle:
  case DatabaseKind::Dameng:
  case DatabaseKind::SQLServer:
  case DatabaseKind::Db2:
  case DatabaseKind::YashanDb:
  case DatabaseKind::SapHana:
    return snapshot.searchPath.value(0);
  default:
    return {};
  }
}

bool metadataSnapshotCoversSchema(const MetadataSnapshot &snapshot, const QString &schema) {
  if (schema.isEmpty()) return false;
  if (snapshot.schema.compare(schema, Qt::CaseInsensitive) == 0) return true;
  if (!snapshot.schema.isEmpty())
    return false;
  for (const auto &entry : snapshot.searchPath)
    if (entry.compare(schema, Qt::CaseInsensitive) == 0) return true;
  for (const auto &obj : snapshot.objects)
    if ((obj.kind == QLatin1String("table") || obj.kind == QLatin1String("view") ||
         obj.kind == QLatin1String("materializedView") || obj.kind == QLatin1String("foreignTable") ||
         obj.kind == QLatin1String("synonym")) &&
        obj.schema.compare(schema, Qt::CaseInsensitive) == 0)
      return true;
  return false;
}

QString defaultMetadataSchemaForDriver(DatabaseKind driver) {
  if (usesPostgresCompatibleSql(driver) || driver == DatabaseKind::Redshift ||
      driver == DatabaseKind::Materialize || driver == DatabaseKind::RisingWave)
    return QStringLiteral("public");
  if (driver == DatabaseKind::SQLServer)
    return QStringLiteral("dbo");
  if (driver == DatabaseKind::SQLite || driver == DatabaseKind::DuckDb)
    return QStringLiteral("main");
  if (isH2Family(driver) || driver == DatabaseKind::HsqlDb ||
      driver == DatabaseKind::Snowflake || driver == DatabaseKind::Ignite2 ||
      driver == DatabaseKind::Ignite3)
    return QStringLiteral("PUBLIC");
  return {};
}

std::optional<MetadataSnapshot> collectSystemMetadata(Database &db,
                                                      const ConnectionProfile &p,
                                                      const QString &schema,
                                                      const Cancellation &cancel) {
  if (!isSystemSchemaForDriver(p.driver, schema)) return std::nullopt;
  const QString canonSchema = canonicalSystemSchema(p.driver, schema);
  MetadataSnapshot out;
  out.profileId = p.id;
  out.identity = metadataIdentity(p);
  out.database = p.database;
  out.schema = canonSchema;
  out.key = metadataKey(p, p.database, schema);
  out.driver = p.driver;
  out.serverVersion = db.serverVersion();
  out.searchPath = QStringList{canonSchema};

  QElapsedTimer elapsed;
  elapsed.start();
  qint64 totalBytes = 0;
  auto query = [&](const QString &sql, int maxRows) -> QueryResult {
    if ((cancel && cancel->load()) || elapsed.elapsed() > kSystemTimeBudgetMs)
      throw std::runtime_error("system metadata refresh cancelled or exceeded time budget");
    QueryLimits limit;
    limit.maxRows = maxRows;
    limit.maxBytes = kSystemQueryByteBudget;
    limit.maxCellBytes = 4096;
    auto r = db.execute(sql, limit, cancel);
    if (r.cancelled || !r.error.isEmpty())
      throw std::runtime_error(r.error.isEmpty() ? "system metadata refresh cancelled"
                                                 : r.error.toStdString());
    totalBytes += r.cachedBytes;
    if (totalBytes > kSystemTotalByteBudget)
      throw std::runtime_error("system metadata collection byte budget exceeded");
    return r;
  };

  QHash<QString, int> byName;
  bool tablesComplete = false;
  bool columnsComplete = false;

  if (p.driver == DatabaseKind::Dameng) {
    out.caseSensitive = true;
    const auto tables = query(
        QStringLiteral("SELECT object_name, object_type FROM all_objects "
                       "WHERE owner='SYS' AND object_type IN('TABLE','VIEW','MATERIALIZED VIEW') "
                       "ORDER BY object_name"),
        6000);
    tablesComplete = !tables.truncated && !tables.cellTruncated;
    for (const auto &row : tables.rows) {
      const auto name = row.value(0).toString().trimmed();
      const auto kind = relationKindFromOracleType(row.value(1).toString());
      ensureObject(out, byName, canonSchema, name, kind);
    }
    const auto columns = query(
        QStringLiteral("SELECT table_name, column_id, column_name, data_type "
                       "FROM all_tab_columns WHERE owner='SYS' "
                       "ORDER BY table_name, column_id"),
        kMaxSystemColumns);
    columnsComplete = !columns.truncated && !columns.cellTruncated;
    int colCount = 0;
    for (const auto &row : columns.rows) {
      if (colCount >= kMaxSystemColumns) break;
      const auto tableName = row.value(0).toString().trimmed();
      const int idx = ensureObject(out, byName, canonSchema, tableName, QStringLiteral("view"));
      if (idx < 0) continue;
      attachColumn(out.objects[idx], row.value(2).toString().trimmed(),
                   row.value(3).toString().trimmed(), row.value(1).toInt());
      ++colCount;
    }
    if ((!cancel || !cancel->load()) && elapsed.elapsed() < kSystemTimeBudgetMs - 1000) {
      try {
        const auto dyn = query(QStringLiteral("SELECT name FROM v$dynamic_tables ORDER BY name"), 2000);
        for (const auto &row : dyn.rows) {
          const auto name = row.value(0).toString().trimmed();
          if (!name.isEmpty())
            ensureObject(out, byName, canonSchema, name, QStringLiteral("view"));
        }
      } catch (const std::exception &) {
        // Optional supplementary dynamic table listing; keep collected objects.
      }
    }
  } else if (usesOracleSql(p.driver)) {
    out.caseSensitive = true;
    const QString source = p.driver == DatabaseKind::OceanBaseOracle
                               ? QStringLiteral("sys.all_tab_columns")
                               : QStringLiteral("all_tab_columns");
    const QString filter = QStringLiteral(
        "owner='SYS' AND ("
        "table_name LIKE 'DBA\\_%' ESCAPE '\\' OR "
        "table_name LIKE 'ALL\\_%' ESCAPE '\\' OR "
        "table_name LIKE 'USER\\_%' ESCAPE '\\' OR "
        "table_name LIKE 'CDB\\_%' ESCAPE '\\' OR "
        "table_name LIKE 'V\\_$%' ESCAPE '\\' OR "
        "table_name LIKE 'GV\\_$%' ESCAPE '\\' OR "
        "table_name IN ('DUAL','DICT','DICTIONARY','GLOBAL_NAME','SESSION_PRIVS',"
        "'SESSION_ROLES','ROLE_SYS_PRIVS','ROLE_TAB_PRIVS','ROLE_ROLE_PRIVS',"
        "'NLS_SESSION_PARAMETERS','NLS_DATABASE_PARAMETERS','NLS_INSTANCE_PARAMETERS',"
        "'DATABASE_PROPERTIES','TABLE_PRIVILEGES'))");
    const auto columns = query(
        QStringLiteral("SELECT table_name, column_id, column_name, data_type FROM %1 "
                       "WHERE %2 ORDER BY table_name, column_id")
            .arg(source, filter),
        kMaxSystemColumns);
    tablesComplete = !columns.truncated && !columns.cellTruncated;
    columnsComplete = tablesComplete;
    QList<QPair<int, QString>> dynamicAliases;
    int colCount = 0;
    for (const auto &row : columns.rows) {
      if (colCount >= kMaxSystemColumns) break;
      const auto tableName = row.value(0).toString().trimmed();
      const bool hadObj = byName.contains(tableName);
      const int idx = ensureObject(out, byName, canonSchema, tableName, QStringLiteral("view"));
      if (idx < 0) continue;
      if (!hadObj) {
        if (tableName.startsWith(QLatin1String("V_$")))
          dynamicAliases.push_back({idx, QStringLiteral("V$") + tableName.mid(3)});
        else if (tableName.startsWith(QLatin1String("GV_$")))
          dynamicAliases.push_back({idx, QStringLiteral("GV$") + tableName.mid(4)});
      }
      attachColumn(out.objects[idx], row.value(2).toString().trimmed(),
                   row.value(3).toString().trimmed(), row.value(1).toInt());
      ++colCount;
    }
    for (const auto &pair : dynamicAliases) {
      if (out.objects.size() >= kMaxSystemObjects) break;
      if (byName.contains(pair.second)) continue;
      MetadataObject alias = out.objects[pair.first];
      alias.name = pair.second;
      alias.key = metadataObjectFingerprint(alias.kind, alias.schema, alias.name);
      byName.insert(alias.name, int(out.objects.size()));
      out.objects.push_back(std::move(alias));
    }
  } else if (p.driver == DatabaseKind::SQLServer) {
    out.caseSensitive = false;
    const QString schLit = sqlLiteral(canonSchema, p.driver);
    const auto tables = query(
        QStringLiteral("SELECT o.name, o.type FROM sys.all_objects o "
                       "JOIN sys.schemas s ON s.schema_id = o.schema_id "
                       "WHERE s.name = %1 AND o.type IN ('V','S','U','IF','TF') "
                       "ORDER BY o.name")
            .arg(schLit),
        4000);
    tablesComplete = !tables.truncated && !tables.cellTruncated;
    for (const auto &row : tables.rows) {
      ensureObject(out, byName, canonSchema, row.value(0).toString(),
                   relationKindFromSqlServerType(row.value(1).toString()));
    }
    const auto columns = query(
        QStringLiteral("SELECT o.name, c.column_id, c.name, TYPE_NAME(c.user_type_id) "
                       "FROM sys.all_columns c "
                       "JOIN sys.all_objects o ON o.object_id = c.object_id "
                       "JOIN sys.schemas s ON s.schema_id = o.schema_id "
                       "WHERE s.name = %1 AND o.type IN ('V','S','U','IF','TF') "
                       "ORDER BY o.name, c.column_id")
            .arg(schLit),
        50000);
    columnsComplete = !columns.truncated && !columns.cellTruncated;
    for (const auto &row : columns.rows) {
      const int idx = byName.value(row.value(0).toString(), -1);
      if (idx < 0) continue;
      attachColumn(out.objects[idx], row.value(2).toString(),
                   row.value(3).toString(), row.value(1).toInt());
    }
  } else if (p.driver == DatabaseKind::Db2) {
    out.caseSensitive = true;
    const QString schLit = sqlLiteral(canonSchema, p.driver);
    const auto tables = query(
        QStringLiteral("SELECT TABNAME, TYPE FROM SYSCAT.TABLES "
                       "WHERE TABSCHEMA = %1 AND TYPE IN ('T','V','S') "
                       "ORDER BY TABNAME")
            .arg(schLit),
        4000);
    tablesComplete = !tables.truncated && !tables.cellTruncated;
    for (const auto &row : tables.rows) {
      ensureObject(out, byName, canonSchema, row.value(0).toString().trimmed(),
                   relationKindFromDb2Type(row.value(1).toString()));
    }
    const auto columns = query(
        QStringLiteral("SELECT TABNAME, COLNO, COLNAME, TYPENAME FROM SYSCAT.COLUMNS "
                       "WHERE TABSCHEMA = %1 ORDER BY TABNAME, COLNO")
            .arg(schLit),
        50000);
    columnsComplete = !columns.truncated && !columns.cellTruncated;
    for (const auto &row : columns.rows) {
      const int idx = byName.value(row.value(0).toString().trimmed(), -1);
      if (idx < 0) continue;
      attachColumn(out.objects[idx], row.value(2).toString().trimmed(),
                   row.value(3).toString().trimmed(), row.value(1).toInt() + 1);
    }
  } else if (usesPostgresCompatibleSql(p.driver)) {
    out.caseSensitive = true;
    const QString schLit = sqlLiteral(canonSchema, p.driver);
    const auto tables = query(
        QStringLiteral("SELECT c.relname, c.relkind::text FROM pg_catalog.pg_class c "
                       "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                       "WHERE n.nspname = %1 AND c.relkind IN ('r','p','v','m','f') "
                       "ORDER BY c.relname")
            .arg(schLit),
        4000);
    tablesComplete = !tables.truncated && !tables.cellTruncated;
    for (const auto &row : tables.rows) {
      ensureObject(out, byName, canonSchema, row.value(0).toString(),
                   relationKindFromPostgresRelkind(row.value(1).toString()));
    }
    const auto columns = query(
        QStringLiteral("SELECT c.relname, a.attnum, a.attname, "
                       "pg_catalog.format_type(a.atttypid, a.atttypmod) "
                       "FROM pg_catalog.pg_attribute a "
                       "JOIN pg_catalog.pg_class c ON c.oid = a.attrelid "
                       "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                       "WHERE n.nspname = %1 AND a.attnum > 0 AND NOT a.attisdropped "
                       "AND c.relkind IN ('r','p','v','m','f') "
                       "ORDER BY c.relname, a.attnum")
            .arg(schLit),
        50000);
    columnsComplete = !columns.truncated && !columns.cellTruncated;
    for (const auto &row : columns.rows) {
      const int idx = byName.value(row.value(0).toString(), -1);
      if (idx < 0) continue;
      attachColumn(out.objects[idx], row.value(2).toString(),
                   row.value(3).toString(), row.value(1).toInt());
    }
  } else {
    return std::nullopt;
  }

  out.tablesComplete = tablesComplete;
  out.columnsComplete = columnsComplete;
  prepareMetadataTypeFacts(out, cancel);
  if (cancel && cancel->load()) throw std::runtime_error("system metadata refresh cancelled");
  out.refreshedMs = QDateTime::currentMSecsSinceEpoch();
  out.verified = true;
  return out;
}

} // namespace quesail
