// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/metadata_cache.hpp"
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class ViewTraceStatus : quint8 {
  None = 0,
  Direct = 1,
  Expression = 2,
  Unresolved = 3
};

struct TracedSourceColumn {
  QString database;
  QString schema;
  QString table;
  QString column;
  QString objectKind; // "table", "view", "materializedView"
  QString type;
  QString comment;
  ColumnNullability nullability = ColumnNullability::Unknown;
  bool isPrimaryKey = false;
};

struct ViewColumnTraceResult {
  ViewTraceStatus status = ViewTraceStatus::None;
  QStringList hopChain;
  QString expressionSql;
  QVector<TracedSourceColumn> sources;
  TracedSourceColumn directBase;
  QString truncatedReason;
};

ViewColumnTraceResult traceViewColumn(
    const MetadataSnapshotPtr &primary,
    const QVector<MetadataSnapshotPtr> &related,
    const QString &database,
    const QString &schema,
    const QString &viewName,
    const QString &columnName);

void clearViewColumnTraceCache();

} // namespace quesail
