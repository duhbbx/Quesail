// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "worker_protocol_internal.hpp"
#include "quesail/compare_hooks.hpp"
#include <cmath>

namespace quesail {

namespace {

QVariant jsonValueToVariantCell(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return QVariant();
    if (val.isBool())
        return QVariant(val.toBool());
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (std::isfinite(d) && std::trunc(d) == d &&
            d >= static_cast<double>(std::numeric_limits<qint64>::min() / 2) &&
            d <= static_cast<double>(std::numeric_limits<qint64>::max() / 2)) {
            return QVariant(static_cast<qint64>(d));
        }
        return QVariant(d);
    }
    return QVariant(val.toString());
}

QString scrubTwoWorkerSecrets(QString msg, const QString &secret1, const QString &secret2) {
    msg = scrubWorkerSecret(std::move(msg), secret1);
    return scrubWorkerSecret(std::move(msg), secret2);
}

QString joinFormattedSqlStatements(const QStringList &rawStatements) {
    return formatSqlStatementsAndPreview(rawStatements).second;
}

QString schemaDiffKindKey(SchemaDiffKind kind) {
    if (kind == SchemaDiffKind::OnlyInSource) return QStringLiteral("only_source");
    if (kind == SchemaDiffKind::OnlyInTarget) return QStringLiteral("only_target");
    if (kind == SchemaDiffKind::Modified) return QStringLiteral("modified");
    return QStringLiteral("identical");
}

QString dataDiffKindKey(DataRowDiffKind kind) {
    if (kind == DataRowDiffKind::OnlyInSource) return QStringLiteral("only_source");
    if (kind == DataRowDiffKind::OnlyInTarget) return QStringLiteral("only_target");
    if (kind == DataRowDiffKind::Different) return QStringLiteral("modified");
    return QStringLiteral("identical");
}

QJsonArray serializeTableColumnsForCompare(const std::optional<TableDefinition> &tableOpt) {
    QJsonArray cols;
    if (!tableOpt)
        return cols;
    for (const auto &col : tableOpt->columns) {
        cols.append(QJsonObject{
            {QStringLiteral("name"), col.name},
            {QStringLiteral("type"), col.type},
            {QStringLiteral("nullable"), col.nullable},
            {QStringLiteral("primaryKey"), col.primaryKey > 0},
            {QStringLiteral("primaryKeyOrder"), col.primaryKey},
            {QStringLiteral("autoIncrement"), col.autoIncrement},
            {QStringLiteral("defaultValue"), col.defaultExpression},
            {QStringLiteral("comment"), col.comment},
        });
    }
    return cols;
}


} // namespace

QJsonObject WorkerRpcServer::Impl::handleTableData(const QJsonValue &id,
                                                   const QJsonObject &params,
                                                   const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    if (table.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    DataPageRequest req;
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed();
    req.node.kind = kind.isEmpty() ? QStringLiteral("table") : kind;
    req.node.name = table;
    req.node.object = table;
    req.node.schema = schema;
    req.node.database = profile.database;

    req.pageSize = 100;
    if (params.contains(QStringLiteral("pageSize")) && !params.value(QStringLiteral("pageSize")).isNull()) {
        const int ps = params.value(QStringLiteral("pageSize")).toInt(-1);
        if (ps <= 0) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("invalid pageSize"));
        }
        req.pageSize = std::clamp(ps, 1, 500);
    }

    req.offset = 0;
    if (params.contains(QStringLiteral("offset")) && !params.value(QStringLiteral("offset")).isNull()) {
        const qint64 off = static_cast<qint64>(params.value(QStringLiteral("offset")).toDouble(-1.0));
        if (off < 0 || off > 1000000000) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("invalid offset"));
        }
        req.offset = off;
    }

    req.filterExpression = params.value(QStringLiteral("filterExpression")).toString().trimmed();
    req.matchAny = params.value(QStringLiteral("matchAny")).toBool(false);

    if (params.contains(QStringLiteral("filters")) && !params.value(QStringLiteral("filters")).isNull()) {
        if (!params.value(QStringLiteral("filters")).isArray()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("filters must be an array"));
        }
        const QJsonArray arr = params.value(QStringLiteral("filters")).toArray();
        if (arr.size() > maxDataFilterTerms) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("too many filter terms"));
        }
        for (const auto &v : arr) {
            if (!v.isObject()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("filter term must be an object"));
            }
            const QJsonObject fo = v.toObject();
            const QString col = fo.value(QStringLiteral("column")).toString().trimmed();
            if (col.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("filter term missing column"));
            }
            const QString opRaw = fo.contains(QStringLiteral("operation"))
                ? fo.value(QStringLiteral("operation")).toString()
                : fo.value(QStringLiteral("op")).toString();
            DataFilter op = DataFilter::Equal;
            if (!parseDataFilterOp(opRaw, op)) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("unsupported filter operation: %1").arg(opRaw));
            }
            req.filters.append(DataFilterTerm{col, op, fo.value(QStringLiteral("value")).toVariant()});
        }
    }

    if (params.contains(QStringLiteral("order")) && !params.value(QStringLiteral("order")).isNull()) {
        if (!params.value(QStringLiteral("order")).isArray()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("order must be an array"));
        }
        const QJsonArray arr = params.value(QStringLiteral("order")).toArray();
        if (arr.size() > maxDataSortTerms) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("too many sort terms"));
        }
        for (const auto &v : arr) {
            if (!v.isObject()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("sort term must be an object"));
            }
            const QJsonObject so = v.toObject();
            const QString col = so.value(QStringLiteral("column")).toString().trimmed();
            if (col.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("sort term missing column"));
            }
            bool descending = so.value(QStringLiteral("descending")).toBool(
                so.value(QStringLiteral("desc")).toBool(false));
            if (so.contains(QStringLiteral("direction"))) {
                descending = so.value(QStringLiteral("direction")).toString().trimmed().compare(
                    QStringLiteral("desc"), Qt::CaseInsensitive) == 0;
            }
            req.order.append(DataSortTerm{col, descending});
        }
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QElapsedTimer timer;
    timer.start();

    DataPageResult res;
    try {
        res = readDataPage(profile, req, cancel);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (res.cancelled || res.result.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QString pageErr = !res.error.isEmpty() ? res.error : res.result.error;
    if (!pageErr.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(pageErr, profile.password));
    }

    QStringList alignedTypes;
    QJsonArray jsonRows;
    serializeQueryRowsAndTypes(res.result, alignedTypes, jsonRows);

    QStringList pkNames;
    const QVector<int> pkIndices = primaryKeyColumns(res.schema);
    pkNames.reserve(pkIndices.size());
    for (int idx : pkIndices) {
        if (idx >= 0 && idx < res.schema.columns.size())
            pkNames.append(res.schema.columns.at(idx).name);
    }

    QJsonObject protectedCols;
    QJsonArray autoIncCols;
    for (const auto &col : res.schema.columns) {
        if (!col.protectedReason.isEmpty() || !col.generatedExpression.isEmpty()) {
            const QString reason = !col.protectedReason.isEmpty()
                                       ? col.protectedReason
                                       : QStringLiteral("生成字段由数据库自动计算");
            protectedCols.insert(col.name, reason);
        }
        if (col.autoIncrement) {
            autoIncCols.append(col.name);
        }
    }

    QJsonArray versionsJson;
    for (const auto &v : res.versions) {
        versionsJson.append(v);
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("columns"), QJsonArray::fromStringList(res.result.columns)},
            {QStringLiteral("columnTypes"), QJsonArray::fromStringList(alignedTypes)},
            {QStringLiteral("rows"), jsonRows},
            {QStringLiteral("hasMore"), res.hasMore},
            {QStringLiteral("editable"), res.editable},
            {QStringLiteral("readOnlyReason"), res.readOnlyReason},
            {QStringLiteral("primaryKeyColumns"), QJsonArray::fromStringList(pkNames)},
            {QStringLiteral("protectedColumns"), protectedCols},
            {QStringLiteral("autoIncrementColumns"), autoIncCols},
            {QStringLiteral("versions"), versionsJson},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(timer.elapsed())},
            {QStringLiteral("truncated"), res.result.truncated},
            {QStringLiteral("cellTruncated"), res.result.cellTruncated},
            {QStringLiteral("error"), QString()},
        });
}

QJsonObject WorkerRpcServer::Impl::handleDataCommit(const QJsonValue &id,
                                                    const QJsonObject &params,
                                                    const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    if (table.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name"));
    }
    if (!params.value(QStringLiteral("changes")).isArray()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("changes must be an array"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const bool previewOnly = params.value(QStringLiteral("previewOnly")).toBool(false);
    if (!previewOnly && profile.readOnly) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::ReadOnlyViolation),
                                  QStringLiteral("read-only mode rejects data modifications"));
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QJsonArray changesArr = params.value(QStringLiteral("changes")).toArray();
    if (changesArr.isEmpty()) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("inserted"), 0},
                {QStringLiteral("updated"), 0},
                {QStringLiteral("deleted"), 0},
                {QStringLiteral("rolledBack"), false},
                {QStringLiteral("previewSql"), QString()},
                {QStringLiteral("statements"), QJsonArray{}},
                {QStringLiteral("error"), QString()},
            });
    }
    if (changesArr.size() > 1000) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("changes exceeds maximum of 1000 rows"));
    }

    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed();

    CatalogNode node;
    node.kind = kind.isEmpty() ? QStringLiteral("table") : kind;
    node.name = table;
    node.object = table;
    node.schema = schema;
    node.database = profile.database;

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    TableDefinition tableDef;
    {
        DatabaseSessionPool::Lease lease;
        try {
            lease = sessionPool->acquire(poolKey, profile, false);
            tableDef = readTableDefinition(*lease, profile, node, cancel, false);
        } catch (const std::exception &ex) {
            if (cancel && cancel->load()) {
                lease.invalidate();
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                          QStringLiteral("request cancelled"));
            }
            const QString errMsg = QString::fromUtf8(ex.what());
            if (isTransientDisconnectError(errMsg) ||
                requiresSessionReconnectBeforeRetry(errMsg)) {
                lease.invalidate();
            }
            return makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                scrubWorkerSecret(errMsg, profile.password));
        }
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    if (tableDef.columns.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                                  QStringLiteral("target table not found or has no columns"));
    }

    QVector<DataRowChange> rowChanges;
    rowChanges.reserve(changesArr.size());

    for (const auto &v : changesArr) {
        if (!v.isObject()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("change entry must be an object"));
        }
        const QJsonObject co = v.toObject();
        DataRowChange change;

        if (co.value(QStringLiteral("state")).isDouble()) {
            const int st = co.value(QStringLiteral("state")).toInt(-1);
            if (st == static_cast<int>(DataRowState::Clean)) change.state = DataRowState::Clean;
            else if (st == static_cast<int>(DataRowState::Inserted)) change.state = DataRowState::Inserted;
            else if (st == static_cast<int>(DataRowState::Modified)) change.state = DataRowState::Modified;
            else if (st == static_cast<int>(DataRowState::Deleted)) change.state = DataRowState::Deleted;
            else {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid change state"));
            }
        } else {
            const QString st = co.value(QStringLiteral("state")).toString().trimmed().toLower();
            if (st == QLatin1String("clean")) change.state = DataRowState::Clean;
            else if (st == QLatin1String("inserted") || st == QLatin1String("insert")) change.state = DataRowState::Inserted;
            else if (st == QLatin1String("modified") || st == QLatin1String("updated") || st == QLatin1String("update")) change.state = DataRowState::Modified;
            else if (st == QLatin1String("deleted") || st == QLatin1String("delete")) change.state = DataRowState::Deleted;
            else {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid change state: %1").arg(st));
            }
        }

        if (co.value(QStringLiteral("original")).isArray()) {
            for (const auto &ov : co.value(QStringLiteral("original")).toArray())
                change.original.append(ov.toVariant());
        } else if (co.value(QStringLiteral("original")).isObject()) {
            change.original.resize(tableDef.columns.size());
            const QJsonObject origObj = co.value(QStringLiteral("original")).toObject();
            for (auto it = origObj.constBegin(); it != origObj.constEnd(); ++it) {
                const int idx = resolveTableColumnIndex(tableDef, it.key());
                if (idx >= 0)
                    change.original[idx] = it.value().toVariant();
            }
        }

        const bool valuesWereObject = co.value(QStringLiteral("values")).isObject();
        if (co.value(QStringLiteral("values")).isArray()) {
            for (const auto &vv : co.value(QStringLiteral("values")).toArray())
                change.values.append(vv.toVariant());
        } else if (valuesWereObject) {
            change.values = change.original;
            change.values.resize(tableDef.columns.size());
            const QJsonObject valsObj = co.value(QStringLiteral("values")).toObject();
            for (auto it = valsObj.constBegin(); it != valsObj.constEnd(); ++it) {
                const int idx = resolveTableColumnIndex(tableDef, it.key());
                if (idx >= 0) {
                    const auto &colDef = tableDef.columns.at(idx);
                    const bool isProtectedCol = !colDef.protectedReason.isEmpty() || !colDef.generatedExpression.isEmpty();
                    const QVariant val = it.value().toVariant();
                    if (change.state == DataRowState::Inserted && isProtectedCol && (!val.isValid() || val.isNull())) {
                        continue;
                    }
                    if (change.state == DataRowState::Modified && isProtectedCol && val == change.values.at(idx)) {
                        continue;
                    }
                    change.values[idx] = val;
                    change.touched.insert(idx);
                }
            }
        } else if (change.state == DataRowState::Deleted && !change.original.isEmpty()) {
            change.values = change.original;
        }

        if (change.values.size() < tableDef.columns.size() &&
            (change.state == DataRowState::Inserted || change.state == DataRowState::Deleted)) {
            change.values.resize(tableDef.columns.size());
        }

        if (co.contains(QStringLiteral("touched"))) {
            if (!co.value(QStringLiteral("touched")).isArray()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("touched must be an array"));
            }
            change.touched.clear();
            for (const auto &tv : co.value(QStringLiteral("touched")).toArray()) {
                if (tv.isDouble()) {
                    const int idx = tv.toInt(-1);
                    if (idx < 0 || idx >= tableDef.columns.size()) {
                        return makeRpcErrorObject(id,
                                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                                  QStringLiteral("touched index out of range"));
                    }
                    change.touched.insert(idx);
                } else if (tv.isString()) {
                    const int idx = resolveTableColumnIndex(tableDef, tv.toString());
                    if (idx < 0) {
                        return makeRpcErrorObject(id,
                                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                                  QStringLiteral("unknown touched column: %1").arg(tv.toString()));
                    }
                    change.touched.insert(idx);
                } else {
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                              QStringLiteral("invalid touched entry"));
                }
            }
        } else if (!valuesWereObject) {
            if (change.state == DataRowState::Inserted) {
                for (int i = 0; i < change.values.size() && i < tableDef.columns.size(); ++i) {
                    if (change.values.at(i).isValid() && !change.values.at(i).isNull())
                        change.touched.insert(i);
                }
            } else if (change.state == DataRowState::Modified) {
                const int n = std::min<int>(change.values.size(), change.original.size());
                for (int i = 0; i < n; ++i) {
                    if (change.values.at(i) != change.original.at(i))
                        change.touched.insert(i);
                }
            }
        }

        if (co.value(QStringLiteral("defaulted")).isArray()) {
            for (const auto &dv : co.value(QStringLiteral("defaulted")).toArray()) {
                if (dv.isDouble()) {
                    const int idx = dv.toInt(-1);
                    if (idx >= 0 && idx < tableDef.columns.size())
                        change.defaulted.insert(idx);
                } else if (dv.isString()) {
                    const int idx = resolveTableColumnIndex(tableDef, dv.toString());
                    if (idx >= 0)
                        change.defaulted.insert(idx);
                }
            }
        }

        change.version = co.value(QStringLiteral("version")).toString();
        rowChanges.append(std::move(change));
    }

    QStringList rawStatements;
    try {
        rawStatements = buildDataCommitPreviewStatements(profile, tableDef, rowChanges);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }
    const auto [statements, previewSql] = formatSqlStatementsAndPreview(rawStatements);

    if (previewOnly) {
        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("inserted"), 0},
                {QStringLiteral("updated"), 0},
                {QStringLiteral("deleted"), 0},
                {QStringLiteral("rolledBack"), false},
                {QStringLiteral("previewSql"), previewSql},
                {QStringLiteral("statements"), QJsonArray::fromStringList(statements)},
                {QStringLiteral("error"), QString()},
            });
    }

    const DataCommitResult res = commitDataChanges(profile, tableDef, rowChanges, cancel);
    if (res.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }
    if (!res.error.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(res.error, profile.password));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("inserted"), res.inserted},
            {QStringLiteral("updated"), res.updated},
            {QStringLiteral("deleted"), res.deleted},
            {QStringLiteral("rolledBack"), res.rolledBack},
            {QStringLiteral("previewSql"), previewSql},
            {QStringLiteral("statements"), QJsonArray::fromStringList(statements)},
            {QStringLiteral("error"), QString()},
        });
}


QJsonObject WorkerRpcServer::Impl::handleTableActionSql(const QJsonValue &id,
                                                        const QJsonObject &params,
                                                        const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    if (table.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing table name"));
    }

    const QString action = params.value(QStringLiteral("action")).toString().trimmed().toLower();
    if (action != QLatin1String("rename") &&
        action != QLatin1String("copy_structure") &&
        action != QLatin1String("copy_data") &&
        action != QLatin1String("truncate") &&
        action != QLatin1String("drop") &&
        action != QLatin1String("drop_cascade") &&
        action != QLatin1String("refresh_mv") &&
        action != QLatin1String("call")) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported table action: %1").arg(action));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QString kind = params.value(QStringLiteral("kind")).toString().trimmed();
    if (kind == QLatin1String("materialized_view")) {
        kind = QStringLiteral("materializedView");
    } else if (kind.isEmpty()) {
        kind = QStringLiteral("table");
    }

    CatalogNode node;
    node.kind = kind;
    node.name = table;
    node.database = profile.database;
    node.schema = params.value(QStringLiteral("schema")).toString().trimmed();
    node.object = table;
    node.key = params.value(QStringLiteral("key")).toString().trimmed();

    const QString targetName = params.value(QStringLiteral("targetName")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();

    try {
        QString sql;

        if (action == QLatin1String("call")) {
            const SessionPoolKey poolKey{tenantUserId, profile.id, profile.database, profile.readOnly, QString{}};
            DatabaseSessionPool::Lease lease = sessionPool->acquire(poolKey, profile, false);
            try {
                const SourceDefinition src = readSourceDefinition(*lease, profile, node, cancel);
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                sql = usesOracleSql(profile.driver)
                    ? oracleRoutineCallSql(profile, src, {})
                    : sourceCallSql(profile, src);
            } catch (const std::exception &ex) {
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                const QString errMsg = QString::fromUtf8(ex.what());
                if (isTransientDisconnectError(errMsg) || requiresSessionReconnectBeforeRetry(errMsg)) {
                    lease.invalidate();
                }
                throw;
            }
        } else if (action == QLatin1String("refresh_mv")) {
            sql = catalogObjectChangeSql(profile, node, CatalogObjectChange::RefreshMaterializedView);
        } else if (action == QLatin1String("drop") || action == QLatin1String("drop_cascade")) {
            const bool cascade = (action == QLatin1String("drop_cascade"));
            if (node.kind == QLatin1String("table")) {
                TableTask task;
                task.node = node;
                task.action = TableAction::Drop;
                task.cascade = cascade;
                sql = tableTaskSql(profile, task);
            } else {
                sql = catalogObjectChangeSql(
                    profile,
                    node,
                    cascade ? CatalogObjectChange::DropCascade : CatalogObjectChange::Drop);
                if (sql.trimmed().isEmpty()) {
                    sql = sourceDropSql(profile, node);
                }
            }
        } else if (action == QLatin1String("truncate")) {
            TableTask task;
            task.node = node;
            task.action = TableAction::Truncate;
            sql = tableTaskSql(profile, task);
        } else if (action == QLatin1String("rename")) {
            if (targetName.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("missing targetName for rename"));
            }
            if (node.kind == QLatin1String("table")) {
                TableTask task;
                task.node = node;
                task.action = TableAction::Rename;
                task.targetName = targetName;
                sql = tableTaskSql(profile, task);
            } else {
                sql = catalogObjectChangeSql(profile, node, CatalogObjectChange::Rename, targetName);
            }
        } else if (action == QLatin1String("copy_structure") || action == QLatin1String("copy_data")) {
            if (targetName.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("missing targetName for copy"));
            }
            const bool withData = (action == QLatin1String("copy_data"));
            TableTask validateTask;
            validateTask.node = node;
            validateTask.action = withData ? TableAction::CopyData : TableAction::CopyStructure;
            validateTask.targetName = targetName;
            validateTask.withData = withData;
            (void)tableTaskSql(profile, validateTask);

            CatalogNode destNode = node;
            destNode.name = targetName;
            destNode.object = targetName;
            destNode.key.clear();

            QStringList statements;
            const SessionPoolKey poolKey{tenantUserId, profile.id, profile.database, true, QString{}};
            DatabaseSessionPool::Lease lease = sessionPool->acquire(poolKey, profile, false);
            try {
                const TableDefinition srcDef = readTableDefinition(*lease, profile, node, cancel, true);
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                if (!srcDef.columns.isEmpty()) {
                    TableDefinition dstDef = srcDef;
                    dstDef.exists = false;
                    dstDef.node = destNode;
                    for (auto &obj : dstDef.objects) {
                        obj.originalName.clear();
                        if (!obj.name.isEmpty()) {
                            obj.name = targetName + QLatin1Char('_') + obj.name;
                        }
                    }
                    statements << createTableSql(profile, dstDef);
                    statements << tableObjectCreates(profile, {}, dstDef);

                    if (withData) {
                        QStringList writableCols;
                        for (const auto &col : srcDef.columns) {
                            if (col.protectedReason.isEmpty() && col.generatedExpression.isEmpty()) {
                                writableCols.append(quoteIdentifier(col.name, profile.driver));
                            }
                        }
                        if (!writableCols.isEmpty()) {
                            const QString colList = writableCols.join(QStringLiteral(", "));
                            statements << QStringLiteral("INSERT INTO %1 (%2)\nSELECT %2\nFROM %3")
                                              .arg(tableQualifiedName(profile, destNode),
                                                   colList,
                                                   tableQualifiedName(profile, node));
                        }
                    }
                } else {
                    const QString srcFull = tableQualifiedName(profile, node);
                    const QString dstFull = tableQualifiedName(profile, destNode);
                    if (isMySqlFamily(profile.driver)) {
                        statements << QStringLiteral("CREATE TABLE %1 LIKE %2").arg(dstFull, srcFull);
                        if (withData) {
                            statements << QStringLiteral("INSERT INTO %1 SELECT * FROM %2").arg(dstFull, srcFull);
                        }
                    } else if (profile.driver == DatabaseKind::SQLServer) {
                        statements << (withData
                                           ? QStringLiteral("SELECT * INTO %1 FROM %2").arg(dstFull, srcFull)
                                           : QStringLiteral("SELECT * INTO %1 FROM %2 WHERE 1 = 0").arg(dstFull, srcFull));
                    } else {
                        statements << (withData
                                           ? QStringLiteral("CREATE TABLE %1 AS SELECT * FROM %2").arg(dstFull, srcFull)
                                           : QStringLiteral("CREATE TABLE %1 AS SELECT * FROM %2 WHERE 1 = 0")
                                                 .arg(dstFull, srcFull));
                    }
                }
            } catch (const std::exception &ex) {
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                const QString errMsg = QString::fromUtf8(ex.what());
                if (isTransientDisconnectError(errMsg) || requiresSessionReconnectBeforeRetry(errMsg)) {
                    lease.invalidate();
                }
                throw;
            }
            sql = joinFormattedSqlStatements(statements);
        }

        sql = sql.trimmed();
        if (!sql.isEmpty() && !sql.endsWith(QLatin1Char(';')) && !sql.startsWith(QStringLiteral("--"))) {
            sql += QLatin1Char(';');
        }

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("sql"), sql},
                {QStringLiteral("action"), action},
                {QStringLiteral("table"), table},
                {QStringLiteral("schema"), node.schema},
                {QStringLiteral("database"), profile.database},
            });
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }
}

QJsonObject WorkerRpcServer::Impl::handleSchemaCompare(const QJsonValue &id,
                                                     const QJsonObject &params,
                                                     const Cancellation &cancel) {
    if (!params.value(QStringLiteral("sourceProfile")).isObject() ||
        !params.value(QStringLiteral("targetProfile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sourceProfile or targetProfile object"));
    }

    ConnectionProfile sourceProfile;
    ConnectionProfile targetProfile;
    QString err;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("sourceProfile")).toObject(),
                                      params.value(QStringLiteral("sourceDatabase")).toString(),
                                      sourceProfile,
                                      &err)) {
        return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
    }
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("targetProfile")).toObject(),
                                      params.value(QStringLiteral("targetDatabase")).toString(),
                                      targetProfile,
                                      &err)) {
        return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
    }
    sourceProfile.readOnly = true;
    targetProfile.readOnly = true;

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QString sourceSchema = params.value(QStringLiteral("sourceSchema")).toString().trimmed();
    const QString targetSchema = params.value(QStringLiteral("targetSchema")).toString().trimmed();

    SchemaCompareOptions opts;
    if (params.value(QStringLiteral("options")).isObject()) {
        const QJsonObject oo = params.value(QStringLiteral("options")).toObject();
        opts.ignoreComments = oo.value(QStringLiteral("ignoreComments")).toBool(opts.ignoreComments);
        opts.ignoreTableOptions = oo.value(QStringLiteral("ignoreTableOptions")).toBool(opts.ignoreTableOptions);
        opts.ignoreAutoIncrement = oo.value(QStringLiteral("ignoreAutoIncrement")).toBool(opts.ignoreAutoIncrement);
        opts.caseInsensitiveNames = oo.value(QStringLiteral("caseInsensitiveNames")).toBool(opts.caseInsensitiveNames);
        opts.detectRenames = oo.value(QStringLiteral("detectRenames")).toBool(opts.detectRenames);
        opts.includeTables = oo.value(QStringLiteral("includeTables")).toBool(opts.includeTables);
        opts.includeViews = oo.value(QStringLiteral("includeViews")).toBool(opts.includeViews);
        opts.nameFilter = oo.value(QStringLiteral("nameFilter")).toString().trimmed();
    }

    try {
        const auto hooks = compareRuntimeHooks();
        if (!hooks.compareSchemas || !hooks.generateSchemaSyncSql) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                                      QStringLiteral("compare module not initialized"));
        }
        const SchemaCompareResult res = hooks.compareSchemas(
            sourceProfile, sourceSchema, targetProfile, targetSchema, opts, cancel);
        if (res.cancelled || (cancel && cancel->load())) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }

        QJsonArray diffArr;
        QStringList allNonIdenticalObjects;
        for (const auto &diff : res.diffs) {
            QString itemSyncSql;
            if (diff.kind != SchemaDiffKind::Identical) {
                allNonIdenticalObjects.append(diff.objectName);
                const QStringList stmts = hooks.generateSchemaSyncSql(
                    targetProfile, res, QStringList{diff.objectName}, false);
                itemSyncSql = joinFormattedSqlStatements(stmts);
            }

            QJsonArray propArr;
            for (const auto &prop : diff.properties) {
                propArr.append(QJsonObject{
                    {QStringLiteral("property"), prop.property},
                    {QStringLiteral("sourceValue"), prop.sourceValue},
                    {QStringLiteral("targetValue"), prop.targetValue},
                });
            }

            diffArr.append(QJsonObject{
                {QStringLiteral("objectKind"), diff.objectKind},
                {QStringLiteral("objectName"), diff.objectName},
                {QStringLiteral("sourceSchema"), diff.sourceSchema},
                {QStringLiteral("targetSchema"), diff.targetSchema},
                {QStringLiteral("sourceMatchedName"), diff.sourceMatchedName},
                {QStringLiteral("kind"), schemaDiffKindKey(diff.kind)},
                {QStringLiteral("properties"), propArr},
                {QStringLiteral("sourceColumns"), serializeTableColumnsForCompare(diff.sourceTable)},
                {QStringLiteral("targetColumns"), serializeTableColumnsForCompare(diff.targetTable)},
                {QStringLiteral("syncSql"), itemSyncSql},
            });
        }

        const QString allSyncSql = allNonIdenticalObjects.isEmpty()
            ? QString()
            : joinFormattedSqlStatements(
                  hooks.generateSchemaSyncSql(targetProfile, res, allNonIdenticalObjects, false));

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("sourceSchema"), res.sourceSchema},
                {QStringLiteral("targetSchema"), res.targetSchema},
                {QStringLiteral("identicalCount"), res.identicalCount},
                {QStringLiteral("onlyInSourceCount"), res.onlyInSourceCount},
                {QStringLiteral("onlyInTargetCount"), res.onlyInTargetCount},
                {QStringLiteral("modifiedCount"), res.modifiedCount},
                {QStringLiteral("warnings"), QJsonArray::fromStringList(res.warnings)},
                {QStringLiteral("diffs"), diffArr},
                {QStringLiteral("allSyncSql"), allSyncSql},
            });
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubTwoWorkerSecrets(QString::fromUtf8(ex.what()), sourceProfile.password, targetProfile.password));
    }
}

QJsonObject WorkerRpcServer::Impl::handleDataCompare(const QJsonValue &id,
                                                   const QJsonObject &params,
                                                   const Cancellation &cancel) {
    if (!params.value(QStringLiteral("sourceProfile")).isObject() ||
        !params.value(QStringLiteral("targetProfile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sourceProfile or targetProfile object"));
    }

    const QString sourceTable = params.value(QStringLiteral("sourceTable")).toString().trimmed();
    const QString targetTable = params.value(QStringLiteral("targetTable")).toString().trimmed();
    if (sourceTable.isEmpty() || targetTable.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sourceTable or targetTable"));
    }

    ConnectionProfile sourceProfile;
    ConnectionProfile targetProfile;
    QString err;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("sourceProfile")).toObject(),
                                      params.value(QStringLiteral("sourceDatabase")).toString(),
                                      sourceProfile,
                                      &err)) {
        return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
    }
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("targetProfile")).toObject(),
                                      params.value(QStringLiteral("targetDatabase")).toString(),
                                      targetProfile,
                                      &err)) {
        return makeRpcErrorObject(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), err);
    }
    sourceProfile.readOnly = true;
    targetProfile.readOnly = true;

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    CatalogNode srcNode;
    srcNode.kind = QStringLiteral("table");
    srcNode.database = sourceProfile.database;
    srcNode.schema = params.value(QStringLiteral("sourceSchema")).toString().trimmed();
    srcNode.name = sourceTable;
    srcNode.object = sourceTable;

    CatalogNode tgtNode;
    tgtNode.kind = QStringLiteral("table");
    tgtNode.database = targetProfile.database;
    tgtNode.schema = params.value(QStringLiteral("targetSchema")).toString().trimmed();
    tgtNode.name = targetTable;
    tgtNode.object = targetTable;

    DataCompareOptions opts;
    opts.maxRows = 5000;
    if (params.value(QStringLiteral("options")).isObject()) {
        const QJsonObject oo = params.value(QStringLiteral("options")).toObject();
        for (const auto &kv : oo.value(QStringLiteral("keyColumns")).toArray()) {
            const QString kname = kv.toString().trimmed();
            if (!kname.isEmpty())
                opts.keyColumns.append(kname);
        }
        if (oo.contains(QStringLiteral("maxRows"))) {
            opts.maxRows = std::clamp(oo.value(QStringLiteral("maxRows")).toInt(5000), 1, 50000);
        }
        opts.floatEpsilon = oo.value(QStringLiteral("floatEpsilon")).toDouble(opts.floatEpsilon);
        opts.trimStrings = oo.value(QStringLiteral("trimStrings")).toBool(opts.trimStrings);
        opts.nullEqualsEmpty = oo.value(QStringLiteral("nullEqualsEmpty")).toBool(opts.nullEqualsEmpty);
        opts.caseInsensitiveStrings =
            oo.value(QStringLiteral("caseInsensitiveStrings")).toBool(opts.caseInsensitiveStrings);
    }

    try {
        const auto hooks = compareRuntimeHooks();
        if (!hooks.compareTableData || !hooks.generateDataSyncSql) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                                      QStringLiteral("compare module not initialized"));
        }
        const DataCompareResult res = hooks.compareTableData(
            sourceProfile, srcNode, targetProfile, tgtNode, opts, cancel);
        if (res.cancelled || (cancel && cancel->load())) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }

        constexpr int kMaxSerializedDiffs = 2000;
        const int emitCount = std::min<int>(res.diffs.size(), kMaxSerializedDiffs);
        const bool truncated = res.truncated || (res.diffs.size() > kMaxSerializedDiffs);

        QJsonArray diffArr;
        QVector<int> nonIdenticalIndices;
        for (int i = 0; i < emitCount; ++i) {
            const auto &diff = res.diffs.at(i);
            QString rowSyncSql;
            if (diff.kind != DataRowDiffKind::Identical) {
                nonIdenticalIndices.append(i);
                const QStringList stmts = hooks.generateDataSyncSql(
                    targetProfile, tgtNode, res, QVector<int>{i}, false);
                rowSyncSql = joinFormattedSqlStatements(stmts);
            }

            QJsonArray keyVals;
            for (const auto &v : diff.keyValues)
                keyVals.append(cellToJson(v));
            QJsonArray srcVals;
            for (const auto &v : diff.sourceValues)
                srcVals.append(cellToJson(v));
            QJsonArray tgtVals;
            for (const auto &v : diff.targetValues)
                tgtVals.append(cellToJson(v));
            QJsonArray changedCols;
            for (int colIdx : diff.changedColumns)
                changedCols.append(colIdx);

            diffArr.append(QJsonObject{
                {QStringLiteral("kind"), dataDiffKindKey(diff.kind)},
                {QStringLiteral("keyValues"), keyVals},
                {QStringLiteral("sourceValues"), srcVals},
                {QStringLiteral("targetValues"), tgtVals},
                {QStringLiteral("changedColumns"), changedCols},
                {QStringLiteral("syncSql"), rowSyncSql},
            });
        }

        const QString allSyncSql = nonIdenticalIndices.isEmpty()
            ? QString()
            : joinFormattedSqlStatements(
                  hooks.generateDataSyncSql(targetProfile, tgtNode, res, nonIdenticalIndices, false));

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("columns"), QJsonArray::fromStringList(res.columns)},
                {QStringLiteral("keyColumns"), QJsonArray::fromStringList(res.keyColumns)},
                {QStringLiteral("identicalCount"), res.identicalCount},
                {QStringLiteral("onlyInSourceCount"), res.onlyInSourceCount},
                {QStringLiteral("onlyInTargetCount"), res.onlyInTargetCount},
                {QStringLiteral("differentCount"), res.differentCount},
                {QStringLiteral("truncated"), truncated},
                {QStringLiteral("warnings"), QJsonArray::fromStringList(res.warnings)},
                {QStringLiteral("diffs"), diffArr},
                {QStringLiteral("allSyncSql"), allSyncSql},
            });
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubTwoWorkerSecrets(QString::fromUtf8(ex.what()), sourceProfile.password, targetProfile.password));
    }
}


QJsonObject WorkerRpcServer::Impl::handleExportResult(const QJsonValue &id,
                                                      const QJsonObject &params,
                                                      const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString format = params.value(QStringLiteral("format")).toString().trimmed().toLower();
    if (format != QLatin1String("sql") &&
        format != QLatin1String("csv") &&
        format != QLatin1String("json") &&
        format != QLatin1String("markdown") &&
        format != QLatin1String("html") &&
        format != QLatin1String("ndjson") &&
        format != QLatin1String("xlsx")) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported export format: %1").arg(format));
    }

    if (!params.value(QStringLiteral("columns")).isArray() ||
        !params.value(QStringLiteral("rows")).isArray()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing columns or rows array"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const QJsonArray rawCols = params.value(QStringLiteral("columns")).toArray();
    const QJsonArray rawColTypes = params.value(QStringLiteral("columnTypes")).toArray();
    const QJsonArray rawRows = params.value(QStringLiteral("rows")).toArray();
    if (rawCols.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("columns array is empty"));
    }
    if (rawRows.size() > kMaxQueryRowsLimit) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("row count exceeds limit"));
    }

    QueryResult qr;
    for (const auto &cv : rawCols) {
        qr.columns.append(cv.toString());
    }
    for (int i = 0; i < qr.columns.size(); ++i) {
        qr.columnTypes.append(i < rawColTypes.size() ? rawColTypes.at(i).toString() : QString());
    }
    qr.rows.reserve(rawRows.size());
    for (const auto &rv : rawRows) {
        const QJsonArray cells = rv.toArray();
        QVector<QVariant> row;
        row.reserve(qr.columns.size());
        for (int i = 0; i < qr.columns.size(); ++i) {
            row.append(i < cells.size() ? jsonValueToVariantCell(cells.at(i)) : QVariant());
        }
        qr.rows.append(std::move(row));
    }

    const ExportOptions opts = parseWorkerExportOptions(params);
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tableName = params.value(QStringLiteral("tableName")).toString().trimmed();
    const QString targetName = resolveWorkerExportTargetName(params, format);

    try {
        QByteArray outBytes;
        QString mimeType;
        QString encoding = QStringLiteral("utf8");

        if (format == QLatin1String("sql")) {
            const QString targetTable = tableName.isEmpty() ? QStringLiteral("exported_table") : tableName;
            outBytes = exportInsertRows(
                qr,
                profile.driver,
                schema,
                targetTable,
                cancel,
                false,
                profile.database,
                opts);
            mimeType = QStringLiteral("text/sql;charset=utf-8");
        } else {
            ResultExportFormat fmt = ResultExportFormat::Csv;
            if (format == QLatin1String("json")) {
                fmt = ResultExportFormat::Json;
                mimeType = QStringLiteral("application/json;charset=utf-8");
            } else if (format == QLatin1String("markdown")) {
                fmt = ResultExportFormat::Markdown;
                mimeType = QStringLiteral("text/markdown;charset=utf-8");
            } else if (format == QLatin1String("html")) {
                fmt = ResultExportFormat::Html;
                mimeType = QStringLiteral("text/html;charset=utf-8");
            } else if (format == QLatin1String("ndjson")) {
                fmt = ResultExportFormat::Ndjson;
                mimeType = QStringLiteral("application/x-ndjson;charset=utf-8");
            } else if (format == QLatin1String("xlsx")) {
                fmt = ResultExportFormat::Xlsx;
                mimeType = QStringLiteral("application/vnd.openxmlformats-officedocument.spreadsheetml.sheet");
                encoding = QStringLiteral("base64");
            } else {
                fmt = ResultExportFormat::Csv;
                mimeType = QStringLiteral("text/csv;charset=utf-8");
            }
            outBytes = exportResult(qr, fmt, profile.driver, targetName, opts);
        }

        const QString content = (encoding == QLatin1String("base64"))
            ? QString::fromLatin1(outBytes.toBase64())
            : QString::fromUtf8(outBytes);

        return makeRpcSuccessObject(
            id,
            QJsonObject{
                {QStringLiteral("content"), content},
                {QStringLiteral("encoding"), encoding},
                {QStringLiteral("mimeType"), mimeType},
                {QStringLiteral("rowCount"), static_cast<qint64>(qr.rows.size())},
            });
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }
}


} // namespace quesail
