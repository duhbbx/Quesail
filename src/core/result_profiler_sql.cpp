// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/result_profiler.hpp"

#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <cmath>

namespace quesail {
namespace {

bool isSqlServerLike(DatabaseKind d) {
    return d == DatabaseKind::SQLServer;
}

bool isOracleEmptyEqualsNull(DatabaseKind d) {
    return usesOracleSql(d) || d == DatabaseKind::Dameng || d == DatabaseKind::YashanDb;
}

bool isClickHouseLike(DatabaseKind d) {
    return d == DatabaseKind::ClickHouse;
}

bool isStringTypeSql(const QString &typeName) {
    const QString t = typeName.toLower();
    return t.contains(QLatin1String("char")) || t.contains(QLatin1String("text")) ||
           t.contains(QLatin1String("string")) || t.contains(QLatin1String("clob")) ||
           t.contains(QLatin1String("enum")) || t.contains(QLatin1String("uuid"));
}

bool isNumericTypeSql(const QString &typeName) {
    const QString t = typeName.toLower();
    return t.contains(QLatin1String("int")) || t.contains(QLatin1String("decimal")) ||
           t.contains(QLatin1String("numeric")) || t.contains(QLatin1String("float")) ||
           t.contains(QLatin1String("double")) || t.contains(QLatin1String("real")) ||
           t.contains(QLatin1String("number")) || t.contains(QLatin1String("money")) ||
           t.contains(QLatin1String("serial")) || t.contains(QLatin1String("fixed"));
}

bool isNonComparableSqlType(const QString &typeName) {
    const QString t = typeName.toLower();
    return t.contains(QLatin1String("blob")) || t.contains(QLatin1String("binary")) ||
           t.contains(QLatin1String("bytea")) || t.contains(QLatin1String("json")) ||
           t.contains(QLatin1String("xml")) || t.contains(QLatin1String("clob")) ||
           t.contains(QLatin1String("geom")) || t.contains(QLatin1String("image")) ||
           t.contains(QLatin1String("ntext")) || t.contains(QLatin1String("array")) ||
           t.contains(QLatin1String("map"));
}

QString stripSqlCommentsAndStringsForCheck(const QString &sql) {
    QString out;
    out.reserve(int(sql.size()));
    const int n = int(sql.size());
    int i = 0;
    while (i < n) {
        const QChar ch = sql.at(i);
        if (ch == QLatin1Char('-') && i + 1 < n && sql.at(i + 1) == QLatin1Char('-')) {
            i += 2;
            while (i < n && sql.at(i) != QLatin1Char('\n')) ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (ch == QLatin1Char('#')) {
            ++i;
            while (i < n && sql.at(i) != QLatin1Char('\n')) ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && sql.at(i + 1) == QLatin1Char('*')) {
            const int close = sql.indexOf(QLatin1String("*/"), i + 2);
            i = close >= 0 ? (close + 2) : n;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (ch == QLatin1Char('\'') || ch == QLatin1Char('"') || ch == QLatin1Char('`')) {
            const QChar quote = ch;
            ++i;
            while (i < n) {
                if (sql.at(i) == quote) {
                    if (i + 1 < n && sql.at(i + 1) == quote) { i += 2; continue; }
                    ++i;
                    break;
                }
                if (sql.at(i) == QLatin1Char('\\') && quote != QLatin1Char('"') && i + 1 < n) {
                    i += 2;
                    continue;
                }
                ++i;
            }
            out.append(QStringLiteral(" '' "));
            continue;
        }
        out.append(ch);
        ++i;
    }
    return out;
}

QString formatQualifiedTable(const ServerProfileTarget &target) {
    QStringList parts;
    if (!target.database.isEmpty() && target.driver != DatabaseKind::SQLite &&
        !usesOracleSql(target.driver) && target.driver != DatabaseKind::Dameng) {
        parts.push_back(quoteIdentifier(target.database, target.driver, target.quoting));
    }
    if (!target.schema.isEmpty() && target.schema != target.database) {
        parts.push_back(quoteIdentifier(target.schema, target.driver, target.quoting));
    }
    parts.push_back(quoteIdentifier(target.tableName, target.driver, target.quoting));
    return parts.join(QLatin1Char('.'));
}

QString lengthExpr(DatabaseKind d, const QString &qcol) {
    if (isSqlServerLike(d))
        return QStringLiteral("LEN(%1)").arg(qcol);
    return QStringLiteral("LENGTH(%1)").arg(qcol);
}

QString avgExpr(DatabaseKind d, const QString &qcol) {
    if (isSqlServerLike(d))
        return QStringLiteral("AVG(CAST(%1 AS FLOAT))").arg(qcol);
    if (usesPostgresCompatibleSql(d) || isTrinoFamily(d) || d == DatabaseKind::DuckDb)
        return QStringLiteral("AVG(CAST(%1 AS DOUBLE PRECISION))").arg(qcol);
    return QStringLiteral("AVG(%1)").arg(qcol);
}

qint64 variantToInt64(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 i = v.toLongLong(&ok);
    if (ok) return i;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d)) ? qint64(std::llround(d)) : 0;
}

bool resolveSourceExpression(const ServerProfileTarget &target,
                             QString &fromExpr,
                             bool &isDerived,
                             QString &whereSql,
                             QString &error) {
    if (!target.tableName.trimmed().isEmpty()) {
        fromExpr = formatQualifiedTable(target);
        isDerived = false;
        whereSql = target.whereClause.trimmed();
        return true;
    }
    QString sanitized;
    if (!isSafeReadOnlySelectForProfiling(target.sourceSelectSql, &sanitized)) {
        error = quesail::trText(QStringLiteral("仅支持基于数据表或单条只读 SELECT/WITH 查询执行服务端精确统计"));
        return false;
    }
    fromExpr = QStringLiteral("(%1) %2")
                   .arg(sanitized, usesOracleSql(target.driver) || target.driver == DatabaseKind::Dameng
                                       ? QStringLiteral("__q_prof")
                                       : QStringLiteral("AS __q_prof"));
    isDerived = true;
    whereSql.clear();
    return true;
}

} // namespace

bool supportsServerSideDatasetProfiling(DatabaseKind driver) {
    if (driver == DatabaseKind::Unknown)
        return false;
    if (isNonDatabaseConnection(driver) || isCommandDatabase(driver) ||
        isCqlFamily(driver) || isInterSystems(driver) || driver == DatabaseKind::IoTDb) {
        return false;
    }
    return true;
}

bool isSafeReadOnlySelectForProfiling(const QString &sql, QString *sanitizedOut) {
    QString s = sql.trimmed();
    while (s.endsWith(QLatin1Char(';')))
        s.chop(1);
    s = s.trimmed();
    if (s.isEmpty())
        return false;
    const QString scrubbed = stripSqlCommentsAndStringsForCheck(s).trimmed();
    if (scrubbed.isEmpty() || scrubbed.contains(QLatin1Char(';')))
        return false;
    static const QRegularExpression kLeadingVerb(QStringLiteral("^([A-Za-z]+)"));
    const auto m = kLeadingVerb.match(scrubbed);
    if (!m.hasMatch())
        return false;
    const QString verb = m.captured(1).toUpper();
    if (verb != QLatin1String("SELECT") && verb != QLatin1String("WITH"))
        return false;
    static const QRegularExpression kMutating(
        QStringLiteral("\\b(INSERT|UPDATE|DELETE|DROP|ALTER|TRUNCATE|CREATE|MERGE|GRANT|REVOKE|CALL|EXEC|EXECUTE)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (kMutating.match(scrubbed).hasMatch())
        return false;
    if (sanitizedOut)
        *sanitizedOut = s;
    return true;
}

ServerProfilePlan buildServerProfilePlan(const ServerProfileTarget &target,
                                         int columnsPerBatch) {
    ServerProfilePlan plan;
    if (!supportsServerSideDatasetProfiling(target.driver)) {
        plan.error = quesail::trText(QStringLiteral("当前数据源不支持服务端 SQL 精确统计"));
        return plan;
    }
    if (target.columns.isEmpty()) {
        plan.error = quesail::trText(QStringLiteral("没有可统计的列"));
        return plan;
    }
    QString fromExpr;
    QString whereSql;
    if (!resolveSourceExpression(target, fromExpr, plan.isDerivedSubquery, whereSql, plan.error))
        return plan;
    plan.sourceExpression = fromExpr;

    const int batchSize = qBound(1, columnsPerBatch, 20);
    const bool oracleEmptyNull = isOracleEmptyEqualsNull(target.driver);
    const bool chLike = isClickHouseLike(target.driver);
    const int colCount = int(target.columns.size());

    int batchIdx = 0;
    for (int start = 0; start < colCount; start += batchSize) {
        ServerProfileBatchPlan batch;
        batch.batchIndex = batchIdx++;
        QStringList exprs;
        exprs.push_back(QStringLiteral("COUNT(*) AS __total_rows"));

        const int end = qMin(start + batchSize, colCount);
        for (int c = start; c < end; ++c) {
            const QString qcol = quoteIdentifier(target.columns.at(c), target.driver, target.quoting);
            const QString t = c < int(target.columnTypes.size()) ? target.columnTypes.at(c) : QString();
            const bool isStr = isStringTypeSql(t);
            const bool isNum = isNumericTypeSql(t);
            const bool nonCmp = isNonComparableSqlType(t);
            const bool doEmpty = isStr && !oracleEmptyNull;
            const bool doLen = isStr && !nonCmp && !chLike;
            const bool doZeroNeg = isNum;
            const bool doAvg = isNum;
            const bool doMinMax = !nonCmp;

            batch.columnIndices.push_back(c);
            batch.hasEmptyCheck.push_back(doEmpty);
            batch.hasLengthCheck.push_back(doLen);
            batch.hasNumericZeroNeg.push_back(doZeroNeg);
            batch.hasAvgCheck.push_back(doAvg);
            batch.hasMinMaxCheck.push_back(doMinMax);

            const QString sfx = QString::number(c);
            exprs.push_back(QStringLiteral("COUNT(%1) AS __nn_%2").arg(qcol, sfx));
            exprs.push_back(QStringLiteral("COUNT(DISTINCT %1) AS __dist_%2").arg(qcol, sfx));
            if (doEmpty) {
                exprs.push_back(QStringLiteral("SUM(CASE WHEN %1 = '' THEN 1 ELSE 0 END) AS __emp_%2").arg(qcol, sfx));
            }
            if (doLen) {
                const QString lex = lengthExpr(target.driver, qcol);
                exprs.push_back(QStringLiteral("MIN(%1) AS __minl_%2").arg(lex, sfx));
                exprs.push_back(QStringLiteral("MAX(%1) AS __maxl_%2").arg(lex, sfx));
            }
            if (doZeroNeg) {
                exprs.push_back(QStringLiteral("SUM(CASE WHEN %1 = 0 THEN 1 ELSE 0 END) AS __zero_%2").arg(qcol, sfx));
                exprs.push_back(QStringLiteral("SUM(CASE WHEN %1 < 0 THEN 1 ELSE 0 END) AS __neg_%2").arg(qcol, sfx));
            }
            if (doMinMax) {
                exprs.push_back(QStringLiteral("MIN(%1) AS __min_%2").arg(qcol, sfx));
                exprs.push_back(QStringLiteral("MAX(%1) AS __max_%2").arg(qcol, sfx));
            }
            if (doAvg) {
                exprs.push_back(QStringLiteral("%1 AS __avg_%2").arg(avgExpr(target.driver, qcol), sfx));
            }
        }

        batch.sql = QStringLiteral("SELECT %1 FROM %2%3")
                        .arg(exprs.join(QStringLiteral(", ")),
                             fromExpr,
                             whereSql.isEmpty() ? QString() : (QStringLiteral(" WHERE ") + whereSql));
        plan.batches.push_back(std::move(batch));
    }

    plan.supported = !plan.batches.isEmpty();
    return plan;
}

void mergeServerProfileBatchResult(DatasetProfileReport &report,
                                   const ServerProfileBatchPlan &batch,
                                   const QueryResult &batchResult) {
    if (batchResult.rows.isEmpty())
        return;
    const auto &row = batchResult.rows.first();
    int pos = 0;
    const qint64 totalRows = pos < int(row.size()) ? variantToInt64(row.at(pos++)) : 0;
    report.totalRows = totalRows;
    report.sampledRows = totalRows;
    report.serverExact = true;
    report.truncated = false;
    report.scopeLabel = quesail::trText(QStringLiteral("服务端精确统计 (%1 行)")).arg(totalRows);

    for (int i = 0; i < int(batch.columnIndices.size()); ++i) {
        const int colIdx = batch.columnIndices.at(i);
        if (colIdx < 0 || colIdx >= int(report.columns.size()))
            continue;
        auto &col = report.columns[colIdx];
        col.totalRows = totalRows;
        col.sourceIsServerExact = true;
        col.truncated = false;
        col.distinctApproximate = false;

        if (pos < int(row.size()))
            col.nonNullCount = variantToInt64(row.at(pos++));
        if (pos < int(row.size()))
            col.distinctCount = variantToInt64(row.at(pos++));
        col.nullCount = qMax<qint64>(0, totalRows - col.nonNullCount);
        col.duplicateCount = qMax<qint64>(0, col.nonNullCount - col.distinctCount);
        col.fillRatePercent = totalRows > 0 ? double(col.nonNullCount) * 100.0 / double(totalRows) : 0.0;
        col.nullRatePercent = 100.0 - col.fillRatePercent;
        col.cardinalityPercent = col.nonNullCount > 0 ? double(col.distinctCount) * 100.0 / double(col.nonNullCount) : 0.0;

        if (i < int(batch.hasEmptyCheck.size()) && batch.hasEmptyCheck.at(i) && pos < int(row.size())) {
            col.emptyStringCount = variantToInt64(row.at(pos++));
            col.emptyRatePercent = totalRows > 0 ? double(col.emptyStringCount) * 100.0 / double(totalRows) : 0.0;
        }
        col.validNonEmptyCount = qMax<qint64>(0, col.nonNullCount - col.emptyStringCount - col.whitespaceOnlyCount);

        if (i < int(batch.hasLengthCheck.size()) && batch.hasLengthCheck.at(i) && pos + 1 < int(row.size())) {
            col.hasTextLength = true;
            col.minLength = int(variantToInt64(row.at(pos++)));
            col.maxLength = int(variantToInt64(row.at(pos++)));
        }
        if (i < int(batch.hasNumericZeroNeg.size()) && batch.hasNumericZeroNeg.at(i) && pos + 1 < int(row.size())) {
            col.hasNumericZeroNegStats = true;
            col.zeroCount = variantToInt64(row.at(pos++));
            col.negativeCount = variantToInt64(row.at(pos++));
            col.positiveCount = qMax<qint64>(0, col.nonNullCount - col.zeroCount - col.negativeCount);
        }
        if (i < int(batch.hasMinMaxCheck.size()) && batch.hasMinMaxCheck.at(i) && pos + 1 < int(row.size())) {
            const QVariant minV = row.at(pos++);
            const QVariant maxV = row.at(pos++);
            if (minV.isValid() && !minV.isNull())
                col.minText = minV.toString();
            if (maxV.isValid() && !maxV.isNull())
                col.maxText = maxV.toString();
        }
        if (i < int(batch.hasAvgCheck.size()) && batch.hasAvgCheck.at(i) && pos < int(row.size())) {
            const QVariant avgV = row.at(pos++);
            bool ok = false;
            const double d = avgV.toDouble(&ok);
            if (ok && std::isfinite(d)) {
                col.hasNumeric = true;
                col.mean = d;
            }
        }
    }

    double sumFill = 0.0;
    int highNull = 0;
    for (const auto &c : report.columns) {
        sumFill += c.fillRatePercent;
        if (c.nullRatePercent > 50.0) ++highNull;
    }
    report.highNullColumnCount = highNull;
    if (!report.columns.isEmpty())
        report.avgFillRatePercent = sumFill / double(report.columns.size());
}

QString buildServerColumnTopValuesSql(const ServerProfileTarget &target,
                                      int columnIndex,
                                      int topLimit) {
    if (!supportsServerSideDatasetProfiling(target.driver) ||
        columnIndex < 0 || columnIndex >= int(target.columns.size())) {
        return {};
    }
    QString fromExpr;
    QString whereSql;
    bool isDerived = false;
    QString err;
    if (!resolveSourceExpression(target, fromExpr, isDerived, whereSql, err))
        return {};
    const QString qcol = quoteIdentifier(target.columns.at(columnIndex), target.driver, target.quoting);
    const int limit = qBound(1, topLimit, 100);
    const QString wherePart = whereSql.isEmpty() ? QString() : (QStringLiteral(" WHERE ") + whereSql);
    if (isSqlServerLike(target.driver)) {
        return QStringLiteral("SELECT TOP %1 %2 AS __val, COUNT(*) AS __cnt FROM %3%4 GROUP BY %2 ORDER BY __cnt DESC")
            .arg(limit)
            .arg(qcol, fromExpr, wherePart);
    }
    if (usesOracleSql(target.driver) || target.driver == DatabaseKind::Db2 || target.driver == DatabaseKind::Dameng) {
        return QStringLiteral("SELECT %1 AS __val, COUNT(*) AS __cnt FROM %2%3 GROUP BY %1 ORDER BY __cnt DESC FETCH FIRST %4 ROWS ONLY")
            .arg(qcol, fromExpr, wherePart)
            .arg(limit);
    }
    return QStringLiteral("SELECT %1 AS __val, COUNT(*) AS __cnt FROM %2%3 GROUP BY %1 ORDER BY __cnt DESC LIMIT %4")
        .arg(qcol, fromExpr, wherePart)
        .arg(limit);
}

QVector<ValueFrequencyEntry> parseServerColumnTopValuesResult(const QueryResult &result,
                                                              qint64 totalRows) {
    QVector<ValueFrequencyEntry> entries;
    entries.reserve(int(result.rows.size()));
    qint64 computedTotal = totalRows;
    if (computedTotal <= 0) {
        for (const auto &row : result.rows) {
            if (row.size() >= 2)
                computedTotal += variantToInt64(row.at(1));
        }
    }
    for (const auto &row : result.rows) {
        if (row.size() < 2)
            continue;
        ValueFrequencyEntry e;
        const QVariant &v = row.at(0);
        if (!v.isValid() || v.isNull()) {
            e.isNull = true;
            e.displayValue = QStringLiteral("NULL");
        } else {
            e.isNull = false;
            e.displayValue = v.toString();
        }
        e.count = variantToInt64(row.at(1));
        e.percent = computedTotal > 0 ? double(e.count) * 100.0 / double(computedTotal) : 0.0;
        entries.push_back(e);
    }
    return entries;
}

QString buildColumnAnalysisSql(const ServerProfileTarget &target,
                               const ColumnProfile &col) {
    if (col.columnIndex < 0 || col.columnIndex >= int(target.columns.size()))
        return {};
    QString fromExpr;
    QString whereSql;
    bool isDerived = false;
    QString err;
    if (!resolveSourceExpression(target, fromExpr, isDerived, whereSql, err))
        return {};
    const QString qcol = quoteIdentifier(col.columnName, target.driver, target.quoting);
    const QString wherePart = whereSql.isEmpty() ? QString() : (QStringLiteral(" WHERE ") + whereSql);
    const QString nullWhere = whereSql.isEmpty()
        ? QStringLiteral(" WHERE %1 IS NULL").arg(qcol)
        : QStringLiteral(" WHERE (%1) AND %2 IS NULL").arg(whereSql, qcol);

    QStringList lines;
    lines << QStringLiteral("-- %1: %2").arg(quesail::trText(QStringLiteral("字段统计分析")), col.columnName);
    lines << QStringLiteral("SELECT COUNT(*) AS total_rows, COUNT(%1) AS non_null_rows, COUNT(*) - COUNT(%1) AS null_rows, COUNT(DISTINCT %1) AS distinct_values FROM %2%3;")
                 .arg(qcol, fromExpr, wherePart);
    lines << QString();
    const QString topSql = buildServerColumnTopValuesSql(target, col.columnIndex, 20);
    if (!topSql.isEmpty()) {
        lines << QStringLiteral("-- %1").arg(quesail::trText(QStringLiteral("Top 20 值分布")));
        lines << topSql + QLatin1Char(';');
        lines << QString();
    }
    if (col.nullCount > 0) {
        lines << QStringLiteral("-- %1").arg(quesail::trText(QStringLiteral("空值样本检查")));
        if (isSqlServerLike(target.driver))
            lines << QStringLiteral("SELECT TOP 50 * FROM %1%2;").arg(fromExpr, nullWhere);
        else if (usesOracleSql(target.driver) || target.driver == DatabaseKind::Dameng)
            lines << QStringLiteral("SELECT * FROM %1%2 FETCH FIRST 50 ROWS ONLY;").arg(fromExpr, nullWhere);
        else
            lines << QStringLiteral("SELECT * FROM %1%2 LIMIT 50;").arg(fromExpr, nullWhere);
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail
