// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/metadata_cache.hpp"
#include "postgres_catalog_names.hpp"
#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>
#include <QVariantList>
#include <algorithm>

namespace quesail::metadata_detail {

inline void applyJdbcColumnNullability(MetadataColumn &field, DatabaseKind driver,
                                       const QString &objectKind, const QString &isNullable,
                                       const QVariant &nullableCode) {
  const bool isBaseTable = objectKind == QLatin1String("table");
  const auto upper = isNullable.trimmed().toUpper();
  ColumnNullability state = ColumnNullability::Unknown;
  if (upper == QLatin1String("NO"))
    state = ColumnNullability::NotNull;
  else if (upper == QLatin1String("YES"))
    state = ColumnNullability::Nullable;
  else if (nullableCode.isValid() && !nullableCode.isNull()) {
    bool ok = false;
    const int code = nullableCode.toInt(&ok);
    if (ok) {
      // JDBC DatabaseMetaData: columnNoNulls = 0, columnNullable = 1
      if (code == 0) state = ColumnNullability::NotNull;
      else if (code == 1) state = ColumnNullability::Nullable;
    }
  }
  if (state != ColumnNullability::Unknown) {
    field.nullability = state;
    if (driver == DatabaseKind::Derby && isBaseTable)
      field.nonNullKnown = (state == ColumnNullability::NotNull && upper == QLatin1String("NO"));
  }
}

inline void populateJdbcViewDefinitions(Database &db, DatabaseKind driver,
                                        bool scopedPostgres, const PostgresCatalogNames &names,
                                        const QString &scope,
                                        const QHash<QPair<QString, QString>, int> &relations,
                                        MetadataSnapshot &out, const Cancellation &cancel) {
  if (cancel && cancel->load()) return;
  const bool hasView = std::any_of(out.objects.cbegin(), out.objects.cend(), [](const MetadataObject &o) {
    return o.kind == QLatin1String("view") || o.kind == QLatin1String("materializedView");
  });
  if (!hasView) return;

  const auto applyRows = [&](const QString &sql, const QVector<QVariant> &params) -> bool {
    try {
      QueryLimits limits;
      limits.maxRows = 5000;
      limits.maxBytes = 2 * 1024 * 1024;
      limits.maxCellBytes = 64 * 1024;
      const auto res = db.executeBound(sql, params, limits, cancel);
      if (res.cancelled || (cancel && cancel->load())) return false;
      if (!res.error.isEmpty()) return false;
      bool any = false;
      for (const auto &row : res.rows) {
        if (row.size() < 3) continue;
        const auto schema = row.value(0).toString();
        const auto name = row.value(1).toString();
        const auto def = row.value(2).toString();
        if (name.isEmpty() || def.trimmed().isEmpty()) continue;
        int idx = relations.value({schema, name}, -1);
        if (idx < 0 && schema.isEmpty()) {
          for (int i = 0; i < int(out.objects.size()); ++i) {
            const auto &obj = out.objects[i];
            if ((obj.kind == QLatin1String("view") || obj.kind == QLatin1String("materializedView")) &&
                obj.name.compare(name, Qt::CaseInsensitive) == 0) {
              idx = i;
              break;
            }
          }
        }
        if (idx >= 0 && out.objects[idx].definition.isEmpty() && def.toUtf8().size() < limits.maxCellBytes) {
          out.objects[idx].definition = def;
          any = true;
        }
      }
      if (any) {
        const bool complete = !res.truncated && !res.cellTruncated;
        out.definitionsComplete = out.definitionsRead ? (out.definitionsComplete && complete) : complete;
        out.definitionsRead = true;
      }
      return any;
    } catch (const std::exception &) {
      return false;
    }
  };

  const QVector<QVariant> bind = scope.isEmpty() ? QVector<QVariant>{} : QVector<QVariant>{scope};
  if (scopedPostgres) {
    const QString sql =
        "SELECT n.nspname,c.relname,pg_get_viewdef(c.oid,true) FROM " + names.object("class") + " c "
        "JOIN " + names.object("namespace") + " n ON n.oid=c.relnamespace WHERE c.relkind IN('v','m')" +
        QString(scope.isEmpty() ? "" : " AND n.nspname=?") + " ORDER BY n.nspname,c.relname";
    if (applyRows(sql, bind)) return;
  }
  if (driver == DatabaseKind::Db2) {
    const QString sql =
        "SELECT VIEWSCHEMA,VIEWNAME,TEXT FROM SYSCAT.VIEWS" +
        QString(scope.isEmpty() ? "" : " WHERE VIEWSCHEMA=?") + " ORDER BY VIEWSCHEMA,VIEWNAME";
    if (applyRows(sql, bind)) return;
  }
  const QString infoSql =
      "SELECT TABLE_SCHEMA,TABLE_NAME,VIEW_DEFINITION FROM INFORMATION_SCHEMA.VIEWS" +
      QString(scope.isEmpty() ? "" : " WHERE TABLE_SCHEMA=?") + " ORDER BY TABLE_SCHEMA,TABLE_NAME";
  if (applyRows(infoSql, bind)) return;
  if (driver == DatabaseKind::H2 || driver == DatabaseKind::HsqlDb) {
    applyRows("SELECT TABLE_SCHEMA,TABLE_NAME,VIEW_DEFINITION FROM INFORMATION_SCHEMA.VIEWS", {});
    return;
  }
  const QString allViewsSql =
      "SELECT OWNER,VIEW_NAME,TEXT FROM ALL_VIEWS" +
      QString(scope.isEmpty() ? "" : " WHERE OWNER=?") + " ORDER BY OWNER,VIEW_NAME";
  if (applyRows(allViewsSql, bind)) return;
  const QString sysViewsSql =
      "SELECT SCHEMA_NAME(v.schema_id),v.name,m.definition FROM SYS.VIEWS v "
      "JOIN SYS.SQL_MODULES m ON m.object_id=v.object_id" +
      QString(scope.isEmpty() ? "" : " WHERE SCHEMA_NAME(v.schema_id)=?") + " ORDER BY 1,2";
  applyRows(sysViewsSql, bind);
}

} // namespace quesail::metadata_detail
