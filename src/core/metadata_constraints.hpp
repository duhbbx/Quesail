// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/metadata_cache.hpp"
#include <QMap>
#include <QPair>
#include <QString>
#include <functional>

namespace quesail::metadata_detail {

using MetadataQueryFn = std::function<QueryResult(const QString &, int)>;

void collectTablePrimaryKeys(MetadataSnapshot &out,
                             const ConnectionProfile &p,
                             const QString &databaseLiteral,
                             const QString &schemaLiteral,
                             const QMap<QPair<QString, QString>, int> &relations,
                             const MetadataQueryFn &query,
                             const Cancellation &cancel,
                             qint64 &totalBytes);

void collectTableForeignKeys(MetadataSnapshot &out,
                             const ConnectionProfile &p,
                             const QString &schema,
                             const QString &databaseLiteral,
                             const QString &schemaLiteral,
                             bool includeSystemObjects,
                             const QMap<QPair<QString, QString>, int> &relations,
                             const MetadataQueryFn &query,
                             const Cancellation &cancel,
                             qint64 &totalBytes);

} // namespace quesail::metadata_detail
