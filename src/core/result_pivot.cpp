// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/result_pivot.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <QMap>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

bool isNumericColumn(const QueryResult &source, int col) {
    if (col < 0 || col >= int(source.columns.size()))
        return false;
    const QString type = col < int(source.columnTypes.size()) ? source.columnTypes.at(col).toUpper() : QString();
    if (type.contains(QLatin1String("INT")) || type.contains(QLatin1String("DEC")) ||
        type.contains(QLatin1String("NUM")) || type.contains(QLatin1String("FLOAT")) ||
        type.contains(QLatin1String("DOUBLE")) || type.contains(QLatin1String("REAL")) ||
        type.contains(QLatin1String("MONEY")) || type.contains(QLatin1String("BIGINT"))) {
        return true;
    }
    int sample = 0;
    int numeric = 0;
    for (int r = 0; r < int(source.rows.size()) && r < 40; ++r) {
        const auto &row = source.rows.at(r);
        if (col >= int(row.size()))
            continue;
        const QVariant &v = row.at(col);
        if (!v.isValid() || v.isNull())
            continue;
        ++sample;
        bool ok = false;
        v.toString().trimmed().toDouble(&ok);
        if (ok)
            ++numeric;
    }
    return sample > 0 && numeric * 10 >= sample * 8;
}

bool toDoubleStrict(const QVariant &v, double &out) {
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return false;
    bool ok = false;
    const double d = v.toString().trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(d))
        return false;
    out = d;
    return true;
}

QString cellKeyString(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QStringLiteral("(NULL)");
    return v.toString();
}

struct AggBucket {
    qint64 count = 0;
    qint64 numericCount = 0;
    double sum = 0.0;
    bool hasMinMax = false;
    double minVal = 0.0;
    double maxVal = 0.0;
    QString minText;
    QString maxText;
    bool allNumericMinMax = true;
    QSet<QString> distinct;

    void add(const QVariant &v, PivotAggregation agg) {
        ++count;
        if (agg == PivotAggregation::CountDistinct) {
            distinct.insert(cellKeyString(v));
            return;
        }
        double d = 0.0;
        if (toDoubleStrict(v, d)) {
            ++numericCount;
            sum += d;
            if (!hasMinMax) {
                hasMinMax = true;
                minVal = maxVal = d;
            } else {
                minVal = std::min(minVal, d);
                maxVal = std::max(maxVal, d);
            }
        } else if (v.isValid() && !v.isNull()) {
            const QString s = v.toString();
            allNumericMinMax = false;
            if (!hasMinMax) {
                hasMinMax = true;
                minText = maxText = s;
            } else {
                if (s < minText) minText = s;
                if (s > maxText) maxText = s;
            }
        }
    }

    QVariant finalize(PivotAggregation agg) const {
        switch (agg) {
        case PivotAggregation::Count:
            return count;
        case PivotAggregation::CountDistinct:
            return qint64(distinct.size());
        case PivotAggregation::Sum:
            return numericCount > 0 ? QVariant(sum) : QVariant();
        case PivotAggregation::Avg:
            return numericCount > 0 ? QVariant(sum / double(numericCount)) : QVariant();
        case PivotAggregation::Min:
            if (!hasMinMax) return QVariant();
            return allNumericMinMax ? QVariant(minVal) : QVariant(minText);
        case PivotAggregation::Max:
            if (!hasMinMax) return QVariant();
            return allNumericMinMax ? QVariant(maxVal) : QVariant(maxText);
        }
        return QVariant();
    }

    double sortMetric(PivotAggregation agg) const {
        const QVariant v = finalize(agg);
        double d = 0.0;
        return toDoubleStrict(v, d) ? d : -std::numeric_limits<double>::infinity();
    }
};

QString sqlAggExpr(PivotAggregation agg, const QString &valueColName) {
    const QString col = valueColName.isEmpty() ? QStringLiteral("*") : valueColName;
    switch (agg) {
    case PivotAggregation::Count:
        return QStringLiteral("COUNT(%1)").arg(col);
    case PivotAggregation::CountDistinct:
        return QStringLiteral("COUNT(DISTINCT %1)").arg(col);
    case PivotAggregation::Sum:
        return QStringLiteral("SUM(%1)").arg(col);
    case PivotAggregation::Avg:
        return QStringLiteral("AVG(%1)").arg(col);
    case PivotAggregation::Min:
        return QStringLiteral("MIN(%1)").arg(col);
    case PivotAggregation::Max:
        return QStringLiteral("MAX(%1)").arg(col);
    }
    return QStringLiteral("COUNT(*)");
}

QString escapeCsvField(const QString &raw) {
    if (raw.contains(QLatin1Char(',')) || raw.contains(QLatin1Char('"')) ||
        raw.contains(QLatin1Char('\n')) || raw.contains(QLatin1Char('\r'))) {
        QString copy = raw;
        copy.replace(QLatin1Char('"'), QLatin1String("\"\""));
        return QLatin1Char('"') + copy + QLatin1Char('"');
    }
    return raw;
}

QString escapeMarkdownField(QString raw) {
    raw.replace(QLatin1Char('|'), QLatin1String("\\|"));
    raw.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return raw;
}

QString formatDisplayValue(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QString();
    if (v.userType() == QMetaType::Double || v.userType() == QMetaType::Float) {
        const double d = v.toDouble();
        if (std::floor(d) == d && std::fabs(d) < 1e15)
            return QString::number(qint64(d));
        return QString::number(d, 'f', 2);
    }
    return v.toString();
}

QString buildEquivalentSql(const QueryResult &source,
                           const PivotSpec &spec,
                           const QStringList &pivotValues,
                           const QString &tableName) {
    const QString tbl = tableName.trimmed().isEmpty() ? QStringLiteral("result_set") : tableName.trimmed();
    QStringList groupCols;
    for (int col : spec.rowColumns) {
        if (col >= 0 && col < int(source.columns.size()))
            groupCols.append(source.columns.at(col));
    }
    const QString valCol = (spec.valueColumn >= 0 && spec.valueColumn < int(source.columns.size()))
        ? source.columns.at(spec.valueColumn)
        : QString();

    QStringList selectParts = groupCols;
    if (spec.pivotColumn >= 0 && spec.pivotColumn < int(source.columns.size()) && !pivotValues.isEmpty()) {
        const QString pivCol = source.columns.at(spec.pivotColumn);
        for (const QString &pv : pivotValues) {
            QString escaped = pv;
            escaped.replace(QLatin1Char('\''), QLatin1String("''"));
            const QString expr = sqlAggExpr(
                spec.agg,
                QStringLiteral("CASE WHEN %1 = '%2' THEN %3 END")
                    .arg(pivCol, escaped, valCol.isEmpty() ? QStringLiteral("1") : valCol));
            selectParts.append(QStringLiteral("%1 AS \"%2\"").arg(expr, pv));
        }
    } else {
        selectParts.append(QStringLiteral("%1 AS value").arg(sqlAggExpr(spec.agg, valCol)));
    }

    QString sql = QStringLiteral("SELECT\n    %1\nFROM %2")
                      .arg(selectParts.join(QStringLiteral(",\n    ")), tbl);
    if (!groupCols.isEmpty())
        sql += QStringLiteral("\nGROUP BY %1").arg(groupCols.join(QStringLiteral(", ")));
    if (spec.sortByValueDesc && spec.pivotColumn < 0)
        sql += QStringLiteral("\nORDER BY value DESC");
    sql += QLatin1Char(';');
    return sql;
}

} // namespace

QString pivotAggregationLabel(PivotAggregation agg) {
    switch (agg) {
    case PivotAggregation::Count: return quesail::trText(QStringLiteral("计数 (COUNT)"));
    case PivotAggregation::CountDistinct: return quesail::trText(QStringLiteral("去重计数 (COUNT DISTINCT)"));
    case PivotAggregation::Sum: return quesail::trText(QStringLiteral("求和 (SUM)"));
    case PivotAggregation::Avg: return quesail::trText(QStringLiteral("平均值 (AVG)"));
    case PivotAggregation::Min: return quesail::trText(QStringLiteral("最小值 (MIN)"));
    case PivotAggregation::Max: return quesail::trText(QStringLiteral("最大值 (MAX)"));
    }
    return QStringLiteral("COUNT");
}

PivotSpec recommendPivotSpec(const QueryResult &source) {
    PivotSpec spec;
    const int colCount = int(source.columns.size());
    if (colCount == 0)
        return spec;

    QVector<int> dimCols;
    QVector<int> numCols;
    for (int c = 0; c < colCount; ++c) {
        if (isNumericColumn(source, c))
            numCols.append(c);
        else
            dimCols.append(c);
    }
    if (!dimCols.isEmpty())
        spec.rowColumns.append(dimCols.first());
    else
        spec.rowColumns.append(0);

    if (!numCols.isEmpty()) {
        // Prefer non-id numeric column as value metric
        int picked = numCols.first();
        for (int nc : numCols) {
            const QString lower = source.columns.at(nc).toLower();
            if (lower != QLatin1String("id") && !lower.endsWith(QLatin1String("_id"))) {
                picked = nc;
                break;
            }
        }
        spec.valueColumn = picked;
        spec.agg = PivotAggregation::Sum;
    } else {
        spec.valueColumn = 0;
        spec.agg = PivotAggregation::Count;
    }
    return spec;
}

PivotResult computeResultPivot(const QueryResult &source,
                               const PivotSpec &spec,
                               const QString &tableName) {
    PivotResult out;
    out.sourceRowCount = int(source.rows.size());
    if (source.columns.isEmpty())
        return out;

    QVector<int> validRowCols;
    for (int col : spec.rowColumns) {
        if (col >= 0 && col < int(source.columns.size()) && !validRowCols.contains(col))
            validRowCols.append(col);
    }
    if (validRowCols.isEmpty())
        validRowCols.append(0);

    const bool hasPivot = (spec.pivotColumn >= 0 && spec.pivotColumn < int(source.columns.size()));
    const int valCol = (spec.valueColumn >= 0 && spec.valueColumn < int(source.columns.size()))
        ? spec.valueColumn
        : -1;

    // Collect distinct pivot column values (capped)
    QStringList pivotVals;
    QSet<QString> pivotSeen;
    if (hasPivot) {
        for (const auto &row : source.rows) {
            const QVariant v = spec.pivotColumn < int(row.size()) ? row.at(spec.pivotColumn) : QVariant();
            const QString key = cellKeyString(v);
            if (!pivotSeen.contains(key)) {
                if (int(pivotVals.size()) >= qMax(1, spec.maxPivotColumns)) {
                    out.pivotColumnsTruncated = true;
                    continue;
                }
                pivotSeen.insert(key);
                pivotVals.append(key);
            }
        }
        std::sort(pivotVals.begin(), pivotVals.end());
    }

    // Group rows
    struct GroupRow {
        QStringList keys;
        QHash<QString, AggBucket> pivotBuckets;
        AggBucket totalBucket;
    };
    QHash<QString, int> groupIdx;
    QVector<GroupRow> groups;
    QHash<QString, AggBucket> colTotals;
    AggBucket grandTotal;

    const QChar sep(0x1F);
    for (const auto &row : source.rows) {
        QStringList keys;
        keys.reserve(validRowCols.size());
        for (int rc : validRowCols)
            keys.append(rc < int(row.size()) ? cellKeyString(row.at(rc)) : QStringLiteral("(NULL)"));
        const QString gKey = keys.join(sep);
        int idx = groupIdx.value(gKey, -1);
        if (idx < 0) {
            idx = int(groups.size());
            groupIdx.insert(gKey, idx);
            groups.append(GroupRow{keys, {}, {}});
        }
        const QVariant val = (valCol >= 0 && valCol < int(row.size())) ? row.at(valCol) : QVariant(1);
        groups[idx].totalBucket.add(val, spec.agg);
        grandTotal.add(val, spec.agg);
        if (hasPivot) {
            const QVariant pv = spec.pivotColumn < int(row.size()) ? row.at(spec.pivotColumn) : QVariant();
            const QString pk = cellKeyString(pv);
            if (pivotSeen.contains(pk)) {
                groups[idx].pivotBuckets[pk].add(val, spec.agg);
                colTotals[pk].add(val, spec.agg);
            }
        }
    }

    if (spec.sortByValueDesc) {
        std::sort(groups.begin(), groups.end(), [&](const GroupRow &a, const GroupRow &b) {
            return a.totalBucket.sortMetric(spec.agg) > b.totalBucket.sortMetric(spec.agg);
        });
    } else {
        std::sort(groups.begin(), groups.end(), [](const GroupRow &a, const GroupRow &b) {
            return a.keys < b.keys;
        });
    }

    // Build output columns
    for (int rc : validRowCols) {
        out.table.columns.append(source.columns.at(rc));
        out.table.columnTypes.append(rc < int(source.columnTypes.size()) ? source.columnTypes.at(rc) : QStringLiteral("TEXT"));
    }
    if (hasPivot) {
        for (const QString &pv : pivotVals) {
            out.table.columns.append(pv);
            out.table.columnTypes.append(QStringLiteral("DOUBLE"));
        }
        if (spec.showRowTotals) {
            out.table.columns.append(quesail::trText(QStringLiteral("合计")));
            out.table.columnTypes.append(QStringLiteral("DOUBLE"));
        }
    } else {
        const QString valTitle = valCol >= 0
            ? source.columns.at(valCol)
            : quesail::trText(QStringLiteral("计数"));
        out.table.columns.append(valTitle);
        out.table.columnTypes.append(QStringLiteral("DOUBLE"));
    }

    // Populate output rows
    out.table.rows.reserve(groups.size() + (spec.showColumnTotals ? 1 : 0));
    for (const GroupRow &g : groups) {
        QVector<QVariant> r;
        r.reserve(out.table.columns.size());
        for (const QString &k : g.keys)
            r.append(k);
        if (hasPivot) {
            for (const QString &pv : pivotVals) {
                const auto it = g.pivotBuckets.constFind(pv);
                r.append(it != g.pivotBuckets.constEnd() ? it->finalize(spec.agg) : QVariant());
            }
            if (spec.showRowTotals)
                r.append(g.totalBucket.finalize(spec.agg));
        } else {
            r.append(g.totalBucket.finalize(spec.agg));
        }
        out.table.rows.append(std::move(r));
    }

    if (spec.showColumnTotals && !groups.isEmpty()) {
        QVector<QVariant> tot;
        tot.reserve(out.table.columns.size());
        for (int i = 0; i < int(validRowCols.size()); ++i)
            tot.append(i == 0 ? QVariant(quesail::trText(QStringLiteral("总计"))) : QVariant());
        if (hasPivot) {
            for (const QString &pv : pivotVals) {
                const auto it = colTotals.constFind(pv);
                tot.append(it != colTotals.constEnd() ? it->finalize(spec.agg) : QVariant());
            }
            if (spec.showRowTotals)
                tot.append(grandTotal.finalize(spec.agg));
        } else {
            tot.append(grandTotal.finalize(spec.agg));
        }
        out.table.rows.append(std::move(tot));
    }

    out.groupCount = int(groups.size());
    out.equivalentSql = buildEquivalentSql(source, spec, pivotVals, tableName);
    out.summary = quesail::trText(QStringLiteral("源数据 %1 行 · 聚合 %2 组"))
                      .arg(out.sourceRowCount)
                      .arg(out.groupCount);
    if (out.pivotColumnsTruncated)
        out.summary += QStringLiteral(" · ") + quesail::trText(QStringLiteral("透视列已截断至 %1 列")).arg(spec.maxPivotColumns);
    return out;
}

QString pivotTableToMarkdown(const QueryResult &table) {
    if (table.columns.isEmpty())
        return {};
    QStringList lines;
    QStringList headers;
    QStringList sep;
    for (const auto &c : table.columns) {
        headers.append(escapeMarkdownField(c));
        sep.append(QStringLiteral("---"));
    }
    lines.append(QStringLiteral("| ") + headers.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
    lines.append(QStringLiteral("| ") + sep.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
    for (const auto &row : table.rows) {
        QStringList cells;
        for (int c = 0; c < int(table.columns.size()); ++c) {
            const QVariant v = c < int(row.size()) ? row.at(c) : QVariant();
            cells.append(escapeMarkdownField(formatDisplayValue(v)));
        }
        lines.append(QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
    }
    return lines.join(QLatin1Char('\n'));
}

QString pivotTableToCsv(const QueryResult &table) {
    if (table.columns.isEmpty())
        return {};
    QStringList lines;
    QStringList headers;
    for (const auto &c : table.columns)
        headers.append(escapeCsvField(c));
    lines.append(headers.join(QLatin1Char(',')));
    for (const auto &row : table.rows) {
        QStringList cells;
        for (int c = 0; c < int(table.columns.size()); ++c) {
            const QVariant v = c < int(row.size()) ? row.at(c) : QVariant();
            cells.append(escapeCsvField(formatDisplayValue(v)));
        }
        lines.append(cells.join(QLatin1Char(',')));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail
