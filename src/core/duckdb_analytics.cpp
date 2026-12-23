// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/duckdb_analytics.hpp"

#include "quesail/database.hpp"
#include "quesail/duckdb_schema_export.hpp"
#include "quesail/i18n.hpp"
#include "quesail/table_design.hpp"

#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxOutputRows = 500;
constexpr int kMaxCellBytes = 64 * 1024;
constexpr qint64 kMaxResultBytes = 8 * 1024 * 1024;

QString quoteIdent(QString ident) {
    return QLatin1Char('"') + ident.replace(QLatin1Char('"'), QStringLiteral("\"\"")) +
           QLatin1Char('"');
}

QString quoteLit(QString value) {
    return QLatin1Char('\'') + value.replace(QLatin1Char('\''), QStringLiteral("''")) +
           QLatin1Char('\'');
}

QString escapeSqlLiteralBody(QString value) {
    return value.replace(QLatin1Char('\''), QStringLiteral("''"));
}

bool hasForbiddenLineOrNull(const QString &value) {
    return value.contains(QChar(0)) || value.contains(QLatin1Char('\r')) ||
           value.contains(QLatin1Char('\n'));
}

QString qualifiedTable(const QString &schema, const QString &table) {
    const QString s = schema.trimmed();
    const QString t = table.trimmed();
    if (t.isEmpty() || hasForbiddenLineOrNull(t)) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("请选择有效的表名。")).toStdString());
    }
    if (hasForbiddenLineOrNull(s)) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("Schema 名称无效。")).toStdString());
    }
    return s.isEmpty() ? quoteIdent(t) : (quoteIdent(s) + QLatin1Char('.') + quoteIdent(t));
}

QString validateLakehouseTarget(const QString &pathOrUri, const QString &label) {
    const QString target = pathOrUri.trimmed();
    if (target.isEmpty()) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("%1路径或 URI 不能为空。")).arg(label).toStdString());
    }
    for (int i = 0; i < int(target.size()); ++i) {
        if (target.at(i).unicode() < 32) {
            throw std::invalid_argument(
                quesail::trText(QStringLiteral("%1路径包含无效控制字符。"))
                    .arg(label)
                    .toStdString());
        }
    }
    const QString slashed = QString(target).replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (slashed.split(QLatin1Char('/'), Qt::SkipEmptyParts).contains(QStringLiteral(".."))) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("%1路径禁止包含 '..' 目录穿越片段。"))
                .arg(label)
                .toStdString());
    }
    return target;
}

void ensureDuckDbProfile(const ConnectionProfile &profile) {
    if (profile.driver != DatabaseKind::DuckDb) {
        throw std::runtime_error(
            quesail::trText(QStringLiteral("当前连接不是 DuckDB 数据库。")).toStdString());
    }
}

QueryResult runChecked(Database &db, const QString &sql, const Cancellation &cancel,
                       const QueryLimits &limits = QueryLimits{kMaxOutputRows, kMaxResultBytes,
                                                               kMaxCellBytes}) {
    if (cancel && cancel->load()) {
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
    }
    const QueryResult res = db.execute(sql, limits, cancel);
    if (res.cancelled || (cancel && cancel->load())) {
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
    }
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    return res;
}

void runBestEffortExtensionSql(Database &db, const QStringList &stmts, const Cancellation &cancel) {
    const QueryLimits limits{8, 65536, 4096};
    for (int i = 0; i < int(stmts.size()); ++i) {
        if (cancel && cancel->load()) {
            throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
        }
        const QueryResult res = db.execute(stmts.at(i), limits, cancel);
        if (res.cancelled || (cancel && cancel->load())) {
            throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
        }
    }
}

QString formatRowsTable(const QueryResult &res) {
    if (res.rows.isEmpty())
        return quesail::trText(QStringLiteral("（无）"));
    QStringList lines;
    if (!res.columns.isEmpty())
        lines << res.columns.join(QStringLiteral(" | "));
    for (int r = 0; r < int(res.rows.size()); ++r) {
        const auto &row = res.rows.at(r);
        QStringList cells;
        cells.reserve(int(row.size()));
        for (int c = 0; c < int(row.size()); ++c)
            cells << row.at(c).toString();
        lines << cells.join(QStringLiteral(" | "));
    }
    if (res.truncated || res.cellTruncated)
        lines << quesail::trText(QStringLiteral("...（结果已截断）"));
    return lines.join(QLatin1Char('\n'));
}

} // namespace

QString buildDuckDbSummarizeSql(const QString &schema, const QString &tableOrQuery,
                                bool isRawQuery) {
    if (isRawQuery) {
        QString query = tableOrQuery.trimmed();
        if (query.contains(QChar(0))) {
            throw std::invalid_argument(
                quesail::trText(QStringLiteral("查询语句包含无效字符。")).toStdString());
        }
        while (query.endsWith(QLatin1Char(';'))) {
            query.chop(1);
            query = query.trimmed();
        }
        if (query.isEmpty()) {
            throw std::invalid_argument(
                quesail::trText(QStringLiteral("请输入需要执行 SUMMARIZE 的查询语句。"))
                    .toStdString());
        }
        return QStringLiteral("SUMMARIZE (%1);").arg(query);
    }
    return QStringLiteral("SUMMARIZE %1;").arg(qualifiedTable(schema, tableOrQuery));
}

QString buildDuckDbStorageInfoSql(const QString &schema, const QString &table) {
    const QString s = schema.trimmed();
    const QString t = table.trimmed();
    if (t.isEmpty() || hasForbiddenLineOrNull(t)) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("请选择有效的表名。")).toStdString());
    }
    if (hasForbiddenLineOrNull(s)) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("Schema 名称无效。")).toStdString());
    }
    const QString target = s.isEmpty() ? t : (s + QLatin1Char('.') + t);
    return QStringLiteral(
               "SELECT column_name, compression, COUNT(*) AS segments, "
               "SUM(count) AS total_values, MIN(min) AS min_val, MAX(max) AS max_val "
               "FROM pragma_storage_info('%1') "
               "GROUP BY column_name, compression "
               "ORDER BY column_name, segments DESC;")
        .arg(escapeSqlLiteralBody(target));
}

QString buildDuckDbDeltaQuerySql(const QString &deltaPathOrUri, int limit) {
    const QString target = validateLakehouseTarget(deltaPathOrUri, QStringLiteral("Delta"));
    const int cappedLimit = qBound(1, limit, 100000);
    return QStringLiteral("SELECT * FROM delta_scan('%1') LIMIT %2;")
        .arg(escapeSqlLiteralBody(target))
        .arg(cappedLimit);
}

QString buildDuckDbIcebergTimeTravelSql(const QString &icebergPathOrUri, qint64 snapshotId,
                                        int limit) {
    const QString target = validateLakehouseTarget(icebergPathOrUri, QStringLiteral("Iceberg"));
    if (snapshotId <= 0) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("Iceberg 快照 ID 必须大于 0。")).toStdString());
    }
    const int cappedLimit = qBound(1, limit, 100000);
    return QStringLiteral("SELECT * FROM iceberg_scan('%1', version => '%2') LIMIT %3;")
        .arg(escapeSqlLiteralBody(target))
        .arg(snapshotId)
        .arg(cappedLimit);
}

QString buildDuckDbSpatialPreviewSql(const QString &schema, const QString &table,
                                     const QVector<QPair<QString, QString>> &columnsAndTypes,
                                     int limit) {
    const QString qTable = qualifiedTable(schema, table);
    const int cappedLimit = qBound(1, limit, 100000);
    QStringList projections;
    projections.reserve(int(columnsAndTypes.size()));
    for (int i = 0; i < int(columnsAndTypes.size()); ++i) {
        const QString col = columnsAndTypes.at(i).first.trimmed();
        const QString colType = columnsAndTypes.at(i).second;
        if (col.isEmpty() || hasForbiddenLineOrNull(col)) {
            throw std::invalid_argument(
                quesail::trText(QStringLiteral("列名无效。")).toStdString());
        }
        if (isDuckDbSpatialGeometryType(colType)) {
            const QString expr = buildDuckDbGeometryWktAliasedProjectionExpr(col, colType);
            projections << (expr.isEmpty() ? quoteIdent(col) : expr);
        } else {
            projections << quoteIdent(col);
        }
    }
    const QString selectList =
        projections.isEmpty() ? QStringLiteral("*") : projections.join(QStringLiteral(", "));
    return QStringLiteral("SELECT %1 FROM %2 LIMIT %3;")
        .arg(selectList, qTable)
        .arg(cappedLimit);
}

DuckDbOpResult summarizeDuckDbTarget(const ConnectionProfile &profile, const QString &schema,
                                     const QString &tableOrQuery, bool isRawQuery,
                                     const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString sql = buildDuckDbSummarizeSql(schema, tableOrQuery, isRawQuery);
        auto db = connectDatabase(profile);
        const QueryResult res = runChecked(*db, sql, cancel);
        result.ok = true;
        result.summary = formatRowsTable(res);
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult inspectDuckDbTableStorage(const ConnectionProfile &profile, const QString &schema,
                                         const QString &table, const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString sql = buildDuckDbStorageInfoSql(schema, table);
        auto db = connectDatabase(profile);
        const QueryResult res = runChecked(*db, sql, cancel);
        result.ok = true;
        result.summary = formatRowsTable(res);
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult queryDuckDbLakehouse(const ConnectionProfile &profile,
                                    DuckDbLakehouseFormat format, const QString &pathOrUri,
                                    DuckDbIcebergQueryKind icebergKind, qint64 snapshotId,
                                    int limit, const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        QString querySql;
        if (format == DuckDbLakehouseFormat::Iceberg) {
            if (snapshotId > 0) {
                querySql = buildDuckDbIcebergTimeTravelSql(pathOrUri, snapshotId, limit);
            } else {
                QString err;
                querySql = buildDuckDbIcebergQuerySql(pathOrUri, icebergKind, limit, &err);
                if (querySql.isEmpty())
                    throw std::invalid_argument(err.toStdString());
            }
        } else {
            querySql = buildDuckDbDeltaQuerySql(pathOrUri, limit);
        }

        auto db = connectDatabase(profile);
        if (format == DuckDbLakehouseFormat::Iceberg) {
            const QueryResult loadOnly =
                db->execute(QStringLiteral("LOAD iceberg;"), QueryLimits{8, 65536, 4096}, cancel);
            if (loadOnly.cancelled || (cancel && cancel->load())) {
                throw std::runtime_error(
                    quesail::trText(QStringLiteral("操作已停止。")).toStdString());
            }
            if (!loadOnly.error.isEmpty())
                runBestEffortExtensionSql(*db, buildDuckDbIcebergSetupSql(false), cancel);
        } else {
            const QueryResult loadOnly =
                db->execute(QStringLiteral("LOAD delta;"), QueryLimits{8, 65536, 4096}, cancel);
            if (loadOnly.cancelled || (cancel && cancel->load())) {
                throw std::runtime_error(
                    quesail::trText(QStringLiteral("操作已停止。")).toStdString());
            }
            if (!loadOnly.error.isEmpty()) {
                runBestEffortExtensionSql(
                    *db,
                    QStringList{QStringLiteral("INSTALL delta;"), QStringLiteral("LOAD delta;")},
                    cancel);
            }
        }

        const QueryResult res = runChecked(*db, querySql, cancel);
        result.ok = true;
        result.summary = formatRowsTable(res);
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DuckDbOpResult previewDuckDbSpatialTable(const ConnectionProfile &profile, const QString &schema,
                                         const QString &table, int limit,
                                         const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        (void)qualifiedTable(schema, table);
        const QString s = schema.trimmed();
        const QString t = table.trimmed();

        auto db = connectDatabase(profile);
        const QString schemaFilter =
            s.isEmpty() ? QStringLiteral("current_schema()") : quoteLit(s);
        const QString colsSql =
            QStringLiteral(
                "SELECT column_name, data_type FROM duckdb_columns() "
                "WHERE database_name = current_database() AND schema_name = %1 "
                "AND table_name = %2 ORDER BY column_index;")
                .arg(schemaFilter, quoteLit(t));

        const QueryResult colsRes = runChecked(*db, colsSql, cancel);
        QVector<QPair<QString, QString>> columnsAndTypes;
        columnsAndTypes.reserve(int(colsRes.rows.size()));
        bool hasSpatial = false;
        for (int r = 0; r < int(colsRes.rows.size()); ++r) {
            const auto &row = colsRes.rows.at(r);
            if (int(row.size()) < 2)
                continue;
            const QString colName = row.at(0).toString();
            const QString colType = row.at(1).toString();
            if (isDuckDbSpatialGeometryType(colType))
                hasSpatial = true;
            columnsAndTypes.append(qMakePair(colName, colType));
        }

        if (hasSpatial) {
            runBestEffortExtensionSql(*db, QStringList{QStringLiteral("LOAD spatial;")}, cancel);
        }

        const QString previewSql =
            buildDuckDbSpatialPreviewSql(schema, table, columnsAndTypes, limit);
        const QueryResult res = runChecked(*db, previewSql, cancel);
        result.ok = true;
        result.summary = formatRowsTable(res);
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

bool isSupportedDuckDbDropFile(const QString &filePath) {
    const QString suffix = QFileInfo(filePath.trimmed()).suffix().toLower();
    return suffix == QLatin1String("parquet") || suffix == QLatin1String("pq") ||
           suffix == QLatin1String("csv") || suffix == QLatin1String("tsv") ||
           suffix == QLatin1String("json") || suffix == QLatin1String("jsonl") ||
           suffix == QLatin1String("ndjson");
}

QString suggestDuckDbObjectNameFromFile(const QString &filePath) {
    QString base = QFileInfo(filePath.trimmed()).completeBaseName().trimmed().toLower();
    base.replace(QRegularExpression(QStringLiteral("[^a-z0-9_]+")), QStringLiteral("_"));
    base.remove(QRegularExpression(QStringLiteral("^_+|_+$")));
    if (base.isEmpty())
        base = QStringLiteral("imported_data");
    if (base.at(0).isDigit())
        base.prepend(QStringLiteral("t_"));
    return base;
}

QString buildDuckDbExternalViewSql(const QString &schema, const QString &viewName,
                                   const QString &filePath, bool replace) {
    const QString target = filePath.trimmed();
    if (target.isEmpty() || hasForbiddenLineOrNull(target)) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("数据文件路径无效。")).toStdString());
    }
    const QString suffix = QFileInfo(target).suffix().toLower();
    QString readerExpr;
    const QString lit = quoteLit(target);
    if (suffix == QLatin1String("parquet") || suffix == QLatin1String("pq")) {
        readerExpr = QStringLiteral("read_parquet(%1)").arg(lit);
    } else if (suffix == QLatin1String("csv") || suffix == QLatin1String("tsv")) {
        readerExpr = QStringLiteral("read_csv_auto(%1)").arg(lit);
    } else if (suffix == QLatin1String("json") || suffix == QLatin1String("jsonl") ||
               suffix == QLatin1String("ndjson")) {
        readerExpr = QStringLiteral("read_json_auto(%1)").arg(lit);
    } else {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("不支持的数据文件格式：%1")).arg(suffix).toStdString());
    }
    return QStringLiteral("CREATE %1VIEW %2 AS SELECT * FROM %3;")
        .arg(replace ? QStringLiteral("OR REPLACE ") : QString(),
             qualifiedTable(schema, viewName),
             readerExpr);
}

int applyDuckDbGeometryColumnProjections(QStringList &select, QVector<TableColumn> &columns) {
    int projected = 0;
    const int limit = qMin(int(select.size()), int(columns.size()));
    for (int ci = 0; ci < limit; ++ci) {
        if (!isDuckDbSpatialGeometryType(columns.at(ci).type))
            continue;
        const QString expr = buildDuckDbGeometryWktAliasedProjectionExpr(columns.at(ci).name, columns.at(ci).type);
        if (expr.isEmpty())
            continue;
        select[ci] = expr;
        if (columns[ci].protectedReason.isEmpty())
            columns[ci].protectedReason = quesail::trText(QStringLiteral("DuckDB 空间几何列已自动以 WKT 只读展示，请通过 SQL 更新。"));
        ++projected;
    }
    return projected;
}

DuckDbOpResult createDuckDbExternalViewFromFile(const ConnectionProfile &profile,
                                                const QString &schema, const QString &viewName,
                                                const QString &filePath, bool replace,
                                                const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString sql = buildDuckDbExternalViewSql(schema, viewName, filePath, replace);
        auto db = connectDatabase(profile);
        runChecked(*db, sql, cancel, QueryLimits{8, 65536, 4096});
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已创建外部视图：%1")).arg(qualifiedTable(schema, viewName));
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

} // namespace quesail
