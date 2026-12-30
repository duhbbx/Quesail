// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/metadata_cache.hpp"
#include <QHash>
#include <QString>
#include <QVariant>
#include <QVector>

namespace quesail::metadata_detail {

inline QString yashanTablesSql(const QString &scope) {
  return "SELECT o.owner,o.object_name,CASE WHEN o.object_type='MATERIALIZED VIEW' THEN 'materializedView' "
         "ELSE LOWER(o.object_type) END,TO_CHAR(o.object_id),cm.comments FROM SYS.ALL_OBJECTS o "
         "LEFT JOIN SYS.ALL_TAB_COMMENTS cm ON cm.owner=o.owner AND cm.table_name=o.object_name "
         "WHERE o.object_type IN('TABLE','VIEW','MATERIALIZED VIEW') AND o.subobject_name IS NULL" + scope +
         " AND (o.object_type<>'TABLE' OR NOT EXISTS (SELECT 1 FROM SYS.ALL_MVIEWS m "
         "WHERE m.owner=o.owner AND m.mview_name=o.object_name)) ORDER BY o.owner,o.object_name";
}

inline QString yashanColumnsSql(const QString &scope) {
  return "SELECT o.owner,o.table_name,o.column_id,o.column_name,o.data_type,"
         "CASE WHEN o.nullable='N' THEN 1 ELSE 0 END,0,cc.comments FROM SYS.ALL_TAB_COLUMNS o "
         "LEFT JOIN SYS.ALL_COL_COMMENTS cc ON cc.owner=o.owner AND cc.table_name=o.table_name "
         "AND cc.column_name=o.column_name WHERE 1=1" + scope +
         " ORDER BY o.owner,o.table_name,o.column_id";
}

inline QString oracleTablesSql(const QString &sch, bool oceanBase) {
  if (oceanBase)
    return "SELECT o.owner,o.object_name,CASE WHEN o.object_type='MATERIALIZED VIEW' THEN 'materializedView' "
           "ELSE LOWER(o.object_type) END,TO_CHAR(o.object_id),cm.comments FROM sys.all_objects o "
           "LEFT JOIN sys.all_tab_comments cm ON cm.owner=o.owner AND cm.table_name=o.object_name "
           "WHERE o.owner=" + sch + " AND o.object_type IN('TABLE','VIEW','MATERIALIZED VIEW') AND o.subobject_name IS NULL "
           "AND (o.object_type<>'TABLE' OR NOT EXISTS (SELECT 1 FROM sys.all_objects m WHERE "
           "m.owner=o.owner AND m.object_name=o.object_name AND m.object_type='MATERIALIZED VIEW')) ORDER BY o.object_name";
  return "SELECT o.owner,o.object_name,LOWER(o.object_type),TO_CHAR(o.object_id),cm.comments FROM all_objects o "
         "LEFT JOIN all_tab_comments cm ON cm.owner=o.owner AND cm.table_name=o.object_name "
         "WHERE o.owner=" + sch + " AND o.object_type IN('TABLE','VIEW') ORDER BY o.object_name";
}

inline QString oracleColumnsSql(const QString &sch, bool oceanBase, bool oracle12Plus) {
  if (oracle12Plus)
    return "SELECT c.owner,c.table_name,ROW_NUMBER() OVER(PARTITION BY c.owner,c.table_name "
           "ORDER BY c.column_id NULLS LAST,c.internal_column_id),c.column_name,c.data_type,"
           "CASE WHEN c.nullable='N' AND c.virtual_column='NO' THEN 1 ELSE 0 END,"
           "CASE WHEN c.hidden_column='YES' THEN 1 ELSE 0 END,cc.comments,"
           "CASE WHEN c.nullable='N' THEN 1 ELSE 0 END "
           "FROM all_tab_cols c LEFT JOIN all_col_comments cc ON cc.owner=c.owner "
           "AND cc.table_name=c.table_name AND cc.column_name=c.column_name "
           "WHERE c.user_generated='YES' AND c.owner=" + sch + " ORDER BY c.table_name,3";
  const QString colTable = oceanBase ? QStringLiteral("sys.all_tab_columns") : QStringLiteral("all_tab_columns");
  const QString cmtTable = oceanBase ? QStringLiteral("sys.all_col_comments") : QStringLiteral("all_col_comments");
  return "SELECT c.owner,c.table_name,c.column_id,c.column_name,c.data_type,"
         "CASE WHEN c.nullable='N' THEN 1 ELSE 0 END,0,cc.comments,"
         "CASE WHEN c.nullable='N' THEN 1 ELSE 0 END FROM " + colTable + " c "
         "LEFT JOIN " + cmtTable + " cc ON cc.owner=c.owner AND cc.table_name=c.table_name "
         "AND cc.column_name=c.column_name WHERE c.owner=" + sch +
         " ORDER BY c.table_name,c.column_id";
}

inline QString sqlServerTablesSql() {
  return "SELECT s.name,o.name,CASE WHEN o.type='V' THEN 'view' ELSE 'table' END,"
         "CONVERT(varchar(20),o.object_id),CONVERT(nvarchar(2000),ep.value) "
         "FROM sys.objects o JOIN sys.schemas s ON s.schema_id=o.schema_id "
         "LEFT JOIN sys.extended_properties ep ON ep.class=1 AND ep.major_id=o.object_id "
         "AND ep.minor_id=0 AND ep.name=N'MS_Description' "
         "WHERE o.type IN('U','V') AND o.is_ms_shipped=0 ORDER BY s.name,o.name";
}

inline QString sqlServerColumnsSql() {
  return "SELECT s.name,o.name,c.column_id,c.name,CASE WHEN x.name IS NOT NULL AND xs.name IS NOT NULL "
         "THEN N'xml('+CASE WHEN c.is_xml_document=1 THEN N'DOCUMENT ' ELSE N'CONTENT ' END"
         "+QUOTENAME(xs.name)+N'.'+QUOTENAME(x.name)+N')' ELSE TYPE_NAME(c.user_type_id) END,"
         "CASE WHEN c.is_nullable=0 AND c.is_computed=0 THEN 1 ELSE 0 END,"
         "CASE cc.is_persisted WHEN 1 THEN 'stored' WHEN 0 THEN 'virtual' END,"
         "CONVERT(nvarchar(2000),ep.value),CASE WHEN c.is_nullable=0 THEN 1 ELSE 0 END "
         "FROM sys.columns c JOIN sys.objects o ON o.object_id=c.object_id "
         "JOIN sys.schemas s ON s.schema_id=o.schema_id "
         "LEFT JOIN sys.computed_columns cc ON cc.object_id=c.object_id AND cc.column_id=c.column_id "
         "LEFT JOIN sys.xml_schema_collections x ON x.xml_collection_id=c.xml_collection_id "
         "LEFT JOIN sys.schemas xs ON xs.schema_id=x.schema_id "
         "LEFT JOIN sys.extended_properties ep ON ep.class=1 AND ep.major_id=c.object_id "
         "AND ep.minor_id=c.column_id AND ep.name=N'MS_Description' "
         "WHERE o.type IN('U','V') AND o.is_ms_shipped=0 ORDER BY s.name,o.name,c.column_id";
}

inline QString damengTablesSql(const QString &scope) {
  return "SELECT DISTINCT o.owner,o.object_name,"
         "CASE WHEN o.object_type='VIEW' AND BITAND(s.info1,512)>0 THEN 'materializedView' ELSE LOWER(o.object_type) END,"
         "o.object_name,cm.comments FROM all_objects o LEFT JOIN sys.vsysobjects s ON s.id=o.object_id "
         "LEFT JOIN all_tab_comments cm ON cm.owner=o.owner AND cm.table_name=o.object_name "
         "WHERE o.object_type IN('TABLE','VIEW') AND SUBSTR(o.object_name,1,6) NOT IN ('MTAB$_','MLOG$_')" +
         scope + " ORDER BY o.owner,o.object_name";
}

inline QString damengColumnsSql(const QString &scope) {
  return "SELECT c.owner,c.table_name,c.column_id,c.column_name,c.data_type,"
         "CASE WHEN c.nullable='N' THEN 1 ELSE 0 END,0,cc.comments FROM all_tab_columns c "
         "LEFT JOIN all_col_comments cc ON cc.owner=c.owner AND cc.table_name=c.table_name "
         "AND cc.column_name=c.column_name WHERE 1=1" + scope +
         " ORDER BY c.owner,c.table_name,c.column_id";
}

inline int metadataTableCommentIndex(DatabaseKind driver) {
  if (isMySqlFamily(driver)) return 3;
  if (usesNativePostgres(driver)) return 8;
  return 4; // Dameng, Oracle, OceanBase Oracle, SQL Server, YashanDB
}

inline void applyCollectedColumnNullability(MetadataColumn &column, DatabaseKind driver,
                                            const QString &objectKind, const QVector<QVariant> &row) {
  const bool isBaseTable = objectKind == QLatin1String("table");
  const bool baseNotNull = row.size() > 5 && row[5].toInt() == 1 && isBaseTable;
  column.nonNullKnown = baseNotNull;
  if (row.size() > 8 && (usesNativePostgres(driver) || usesOracleSql(driver) || driver == DatabaseKind::SQLServer)) {
    const int rawNotNull = row[8].toInt();
    if (rawNotNull == 0 || rawNotNull == 1)
      column.nullability = rawNotNull == 1 ? ColumnNullability::NotNull : ColumnNullability::Nullable;
  } else if (row.size() > 5 && !row[5].isNull()) {
    column.nullability = row[5].toInt() == 1 ? ColumnNullability::NotNull : ColumnNullability::Nullable;
  }
}

} // namespace quesail::metadata_detail
