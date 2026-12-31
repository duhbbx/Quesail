// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/chart_model.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>

namespace quesail {
namespace {

constexpr int kMaxAllowedCategories = 10000;
constexpr int kMaxSeriesCount = 12;
constexpr qint64 kMaxPresetFileBytes = 4 * 1024 * 1024;

bool isNullCell(const QVariant &cell) {
    return !cell.isValid() || cell.isNull();
}

QString cellLabel(const QVariant &cell) {
    if (isNullCell(cell))
        return QStringLiteral("NULL");
    if (cell.userType() == QMetaType::QByteArray)
        return QStringLiteral("[BLOB]");
    return cell.toString();
}

std::optional<double> toFiniteDouble(const QVariant &cell) {
    if (isNullCell(cell))
        return std::nullopt;
    switch (cell.userType()) {
    case QMetaType::Bool:
        return cell.toBool() ? 1.0 : 0.0;
    case QMetaType::SChar:
    case QMetaType::Char:
    case QMetaType::Short:
    case QMetaType::Int:
    case QMetaType::Long:
    case QMetaType::LongLong:
    case QMetaType::UChar:
    case QMetaType::UShort:
    case QMetaType::UInt:
    case QMetaType::ULong:
    case QMetaType::ULongLong:
    case QMetaType::Float:
    case QMetaType::Double: {
        const double value = cell.toDouble();
        return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
    }
    case QMetaType::QString: {
        const QString trimmed = cell.toString().trimmed();
        if (trimmed.isEmpty())
            return std::nullopt;
        bool ok = false;
        const double value = trimmed.toDouble(&ok);
        return (ok && std::isfinite(value)) ? std::optional<double>(value) : std::nullopt;
    }
    default:
        return std::nullopt;
    }
}

QString groupThousands(const QString &intPart) {
    QString grouped;
    const int len = int(intPart.size());
    grouped.reserve(len + len / 3);
    for (int i = 0; i < len; ++i) {
        if (i > 0 && (len - i) % 3 == 0)
            grouped.append(QLatin1Char(','));
        grouped.append(intPart.at(i));
    }
    return grouped;
}

QString trimDecimals(double absVal, int maxDecimals) {
    QString text = QString::number(absVal, 'f', maxDecimals);
    while (text.contains(QLatin1Char('.')) && text.endsWith(QLatin1Char('0')))
        text.chop(1);
    if (text.endsWith(QLatin1Char('.')))
        text.chop(1);
    return text;
}

struct GroupAccumulator {
    QString label;
    double xValue = 0;
    bool numericX = false;
    int count = 0;
    double sum = 0;
    double minVal = std::numeric_limits<double>::infinity();
    double maxVal = -std::numeric_limits<double>::infinity();
};

double finalizeAccumulator(const GroupAccumulator &acc, ChartAggregation agg) {
    switch (agg) {
    case ChartAggregation::Sum: return acc.sum;
    case ChartAggregation::Count: return static_cast<double>(acc.count);
    case ChartAggregation::Avg: return acc.count > 0 ? acc.sum / static_cast<double>(acc.count) : 0.0;
    case ChartAggregation::Min: return acc.count > 0 ? acc.minVal : 0.0;
    case ChartAggregation::Max: return acc.count > 0 ? acc.maxVal : 0.0;
    case ChartAggregation::Raw: return acc.sum;
    }
    return 0.0;
}

void updateStats(ChartSeriesData &data) {
    data.minY = 0.0;
    data.maxY = 0.0;
    data.totalY = 0.0;
    data.avgY = 0.0;
    if (!data.points.isEmpty()) {
        data.minY = data.points.first().yValue;
        data.maxY = data.points.first().yValue;
        for (const auto &pt : data.points) {
            data.minY = std::min(data.minY, pt.yValue);
            data.maxY = std::max(data.maxY, pt.yValue);
            data.totalY += pt.yValue;
        }
        data.avgY = data.totalY / static_cast<double>(data.points.size());
    }
    if (!data.series.isEmpty()) {
        bool initPrimary = false;
        bool initSecondary = false;
        for (const auto &s : data.series) {
            for (double v : s.values) {
                if (!std::isfinite(v))
                    continue;
                if (s.secondaryAxis) {
                    if (!initSecondary) {
                        data.minY2 = v;
                        data.maxY2 = v;
                        initSecondary = true;
                    } else {
                        data.minY2 = std::min(data.minY2, v);
                        data.maxY2 = std::max(data.maxY2, v);
                    }
                } else {
                    if (!initPrimary) {
                        data.minY = v;
                        data.maxY = v;
                        initPrimary = true;
                    } else {
                        data.minY = std::min(data.minY, v);
                        data.maxY = std::max(data.maxY, v);
                    }
                }
            }
        }
    }
}

bool looksDateOrTimeColumn(const QueryResult &result, int col) {
    if (col < 0 || col >= int(result.columns.size()))
        return false;
    const QString declared = result.columnTypes.value(col).toUpper();
    if (declared.contains(QLatin1String("DATE")) || declared.contains(QLatin1String("TIME")) ||
        declared.contains(QLatin1String("YEAR"))) {
        return true;
    }
    const QString name = result.columns.at(col).toLower();
    if (name.contains(QLatin1String("date")) || name.contains(QLatin1String("time")) ||
        name.contains(QLatin1String("month")) || name.contains(QLatin1String("day")) ||
        name.contains(QLatin1String("year")) || name.contains(QStringLiteral("日期")) ||
        name.contains(QStringLiteral("时间")) || name.contains(QStringLiteral("月")) ||
        name.contains(QStringLiteral("年"))) {
        return true;
    }
    static const QRegularExpression dateLike(
        QStringLiteral("^\\d{4}[-/](0[1-9]|1[0-2])([-/](0[1-9]|[12]\\d|3[01]))?"));
    int checked = 0;
    int hits = 0;
    for (int r = 0; r < int(result.rows.size()) && checked < 16; ++r) {
        const auto &row = result.rows.at(r);
        if (col >= int(row.size()))
            continue;
        const QVariant cell = row.at(col);
        if (isNullCell(cell))
            continue;
        ++checked;
        if (dateLike.match(cell.toString().trimmed()).hasMatch())
            ++hits;
    }
    return checked >= 2 && hits * 4 >= checked * 3;
}

bool looksNumericCol(const QueryResult &result, int col) {
    if (col < 0 || col >= int(result.columns.size()))
        return false;
    const QString declared = result.columnTypes.value(col).toUpper();
    if (!declared.isEmpty()) {
        if (declared.contains(QLatin1String("INT")) || declared.contains(QLatin1String("NUM")) ||
            declared.contains(QLatin1String("DEC")) || declared.contains(QLatin1String("FLOAT")) ||
            declared.contains(QLatin1String("DOUBLE")) || declared.contains(QLatin1String("REAL")) ||
            declared.contains(QLatin1String("SERIAL"))) {
            return true;
        }
        if (declared.contains(QLatin1String("CHAR")) || declared.contains(QLatin1String("TEXT")) ||
            declared.contains(QLatin1String("DATE")) || declared.contains(QLatin1String("TIME")) ||
            declared.contains(QLatin1String("BOOL"))) {
            return false;
        }
    }
    int checked = 0;
    int hits = 0;
    for (int r = 0; r < int(result.rows.size()) && checked < 24; ++r) {
        const auto &row = result.rows.at(r);
        if (col >= int(row.size()))
            continue;
        const QVariant cell = row.at(col);
        if (isNullCell(cell))
            continue;
        ++checked;
        if (toFiniteDouble(cell).has_value())
            ++hits;
    }
    return checked > 0 && hits == checked;
}

QString chartKindKey(ChartKind chartKind) {
    switch (chartKind) {
    case ChartKind::Bar: return QStringLiteral("bar");
    case ChartKind::Line: return QStringLiteral("line");
    case ChartKind::Area: return QStringLiteral("area");
    case ChartKind::Pie: return QStringLiteral("pie");
    case ChartKind::Scatter: return QStringLiteral("scatter");
    case ChartKind::HorizontalBar: return QStringLiteral("hbar");
    case ChartKind::StackedBar: return QStringLiteral("stacked_bar");
    case ChartKind::Donut: return QStringLiteral("donut");
    case ChartKind::Combo: return QStringLiteral("combo");
    case ChartKind::Kpi: return QStringLiteral("kpi");
    }
    return QStringLiteral("bar");
}

ChartKind parseChartKindKey(const QJsonValue &val) {
    if (val.isString()) {
        const QString k = val.toString().trimmed().toLower();
        if (k == QLatin1String("line")) return ChartKind::Line;
        if (k == QLatin1String("area")) return ChartKind::Area;
        if (k == QLatin1String("pie")) return ChartKind::Pie;
        if (k == QLatin1String("scatter")) return ChartKind::Scatter;
        if (k == QLatin1String("hbar") || k == QLatin1String("horizontal_bar") ||
            k == QLatin1String("horizontalbar"))
            return ChartKind::HorizontalBar;
        if (k == QLatin1String("stacked_bar") || k == QLatin1String("stackedbar"))
            return ChartKind::StackedBar;
        if (k == QLatin1String("donut")) return ChartKind::Donut;
        if (k == QLatin1String("combo")) return ChartKind::Combo;
        if (k == QLatin1String("kpi")) return ChartKind::Kpi;
        return ChartKind::Bar;
    }
    const int idx = val.toInt(0);
    if (idx >= static_cast<int>(ChartKind::Bar) && idx <= static_cast<int>(ChartKind::Kpi))
        return static_cast<ChartKind>(idx);
    return ChartKind::Bar;
}

QString aggKey(ChartAggregation agg) {
    switch (agg) {
    case ChartAggregation::Raw: return QStringLiteral("raw");
    case ChartAggregation::Sum: return QStringLiteral("sum");
    case ChartAggregation::Count: return QStringLiteral("count");
    case ChartAggregation::Avg: return QStringLiteral("avg");
    case ChartAggregation::Min: return QStringLiteral("min");
    case ChartAggregation::Max: return QStringLiteral("max");
    }
    return QStringLiteral("sum");
}

ChartAggregation parseAggKey(const QJsonValue &val) {
    const QString k = val.toString().trimmed().toLower();
    if (k == QLatin1String("raw")) return ChartAggregation::Raw;
    if (k == QLatin1String("count")) return ChartAggregation::Count;
    if (k == QLatin1String("avg")) return ChartAggregation::Avg;
    if (k == QLatin1String("min")) return ChartAggregation::Min;
    if (k == QLatin1String("max")) return ChartAggregation::Max;
    return ChartAggregation::Sum;
}

QString sortKey(ChartSortOrder order) {
    switch (order) {
    case ChartSortOrder::Original: return QStringLiteral("original");
    case ChartSortOrder::Descending: return QStringLiteral("desc");
    case ChartSortOrder::Ascending: return QStringLiteral("asc");
    }
    return QStringLiteral("original");
}

ChartSortOrder parseSortKey(const QJsonValue &val) {
    const QString k = val.toString().trimmed().toLower();
    if (k == QLatin1String("desc") || k == QLatin1String("descending")) return ChartSortOrder::Descending;
    if (k == QLatin1String("asc") || k == QLatin1String("ascending")) return ChartSortOrder::Ascending;
    return ChartSortOrder::Original;
}

QString numFmtKey(ChartNumberFormat fmt) {
    switch (fmt) {
    case ChartNumberFormat::AutoCompact: return QStringLiteral("auto");
    case ChartNumberFormat::CompactZh: return QStringLiteral("zh");
    case ChartNumberFormat::CompactEn: return QStringLiteral("en");
    case ChartNumberFormat::Exact: return QStringLiteral("exact");
    case ChartNumberFormat::Percent: return QStringLiteral("percent");
    }
    return QStringLiteral("auto");
}

ChartNumberFormat parseNumFmtKey(const QJsonValue &val) {
    const QString k = val.toString().trimmed().toLower();
    if (k == QLatin1String("zh") || k == QLatin1String("compact_zh")) return ChartNumberFormat::CompactZh;
    if (k == QLatin1String("en") || k == QLatin1String("compact_en")) return ChartNumberFormat::CompactEn;
    if (k == QLatin1String("exact")) return ChartNumberFormat::Exact;
    if (k == QLatin1String("percent")) return ChartNumberFormat::Percent;
    return ChartNumberFormat::AutoCompact;
}

} // namespace

QString formatChartNumber(double value, ChartNumberFormat fmt, bool preferZh) {
    if (!std::isfinite(value))
        return QStringLiteral("0");
    if (fmt == ChartNumberFormat::Percent) {
        return trimDecimals(value, 2) + QLatin1Char('%');
    }
    if (fmt == ChartNumberFormat::Exact)
        return formatChartExact(value, ChartNumberFormat::Exact);

    const bool useZh = (fmt == ChartNumberFormat::CompactZh) ||
                       (fmt == ChartNumberFormat::AutoCompact && preferZh);
    const double absVal = std::abs(value);
    const QString sign = value < 0.0 ? QStringLiteral("-") : QString();
    if (absVal == 0.0)
        return QStringLiteral("0");

    if (useZh) {
        if (absVal >= 1e12)
            return QStringLiteral("%1%2").arg(sign + trimDecimals(absVal / 1e12, 2),
                                              QString::fromUtf8("\xE4\xB8\x87\xE4\xBA\xBF"));
        if (absVal >= 1e8)
            return QStringLiteral("%1%2").arg(sign + trimDecimals(absVal / 1e8, 2),
                                              QString::fromUtf8("\xE4\xBA\xBF"));
        if (absVal >= 1e4)
            return QStringLiteral("%1%2").arg(sign + trimDecimals(absVal / 1e4, 1),
                                              QString::fromUtf8("\xE4\xB8\x87"));
    } else {
        if (absVal >= 1e12)
            return sign + trimDecimals(absVal / 1e12, 1) + QLatin1Char('T');
        if (absVal >= 1e9)
            return sign + trimDecimals(absVal / 1e9, 1) + QLatin1Char('B');
        if (absVal >= 1e6)
            return sign + trimDecimals(absVal / 1e6, 1) + QLatin1Char('M');
        if (absVal >= 1e4)
            return sign + trimDecimals(absVal / 1e3, 1) + QLatin1Char('K');
    }

    if (std::abs(absVal - std::round(absVal)) < 1e-9 && absVal < 1e12)
        return sign + QString::number(static_cast<qlonglong>(std::llround(absVal)));
    return sign + trimDecimals(absVal, 2);
}

QString formatChartExact(double value, ChartNumberFormat fmt) {
    if (!std::isfinite(value))
        return QStringLiteral("0");
    if (fmt == ChartNumberFormat::Percent)
        return trimDecimals(value, 2) + QLatin1Char('%');

    const bool negative = value < 0.0;
    const double absVal = std::abs(value);
    QString intPart;
    QString fracPart;
    if (std::abs(absVal - std::round(absVal)) < 1e-9 && absVal < 1e14) {
        intPart = QString::number(static_cast<qlonglong>(std::llround(absVal)));
    } else {
        const QString raw = trimDecimals(absVal, 4);
        const int dot = raw.indexOf(QLatin1Char('.'));
        if (dot >= 0) {
            intPart = raw.left(dot);
            fracPart = raw.mid(dot);
        } else {
            intPart = raw;
        }
    }
    QString grouped = groupThousands(intPart);
    if (negative && (grouped != QLatin1String("0") || !fracPart.isEmpty()))
        grouped.prepend(QLatin1Char('-'));
    return grouped + fracPart;
}

ChartSeriesData buildChartSeries(const QueryResult &result, const ChartSpec &spec) {
    ChartSeriesData data;
    const int colCount = int(result.columns.size());
    const int limit = std::clamp(spec.maxCategories > 0 ? spec.maxCategories : 25, 1, kMaxAllowedCategories);

    if (spec.xColumn < 0 || spec.xColumn >= colCount) {
        data.title = spec.title;
        return data;
    }

    const bool validY = spec.yColumn >= 0 && spec.yColumn < colCount;
    if (!validY && spec.aggregation != ChartAggregation::Count) {
        data.title = spec.title;
        data.xLabel = result.columns.at(spec.xColumn);
        return data;
    }

    data.xLabel = result.columns.at(spec.xColumn);
    if (spec.aggregation == ChartAggregation::Count) {
        data.yLabel = validY ? trText(QStringLiteral("%1 (计数)")).arg(result.columns.at(spec.yColumn))
                             : QStringLiteral("计数");
    } else {
        data.yLabel = result.columns.at(spec.yColumn);
    }

    const bool useSeries = spec.seriesColumn >= 0 && spec.seriesColumn < colCount &&
                           spec.seriesColumn != spec.xColumn &&
                           spec.aggregation != ChartAggregation::Raw &&
                           spec.kind != ChartKind::Pie && spec.kind != ChartKind::Donut &&
                           spec.kind != ChartKind::Kpi && spec.kind != ChartKind::Combo;

    const bool useSecondary = spec.kind == ChartKind::Combo &&
                              spec.y2Column >= 0 && spec.y2Column < colCount &&
                              spec.y2Column != spec.xColumn && spec.y2Column != spec.yColumn;
    if (useSecondary) {
        data.y2Label = result.columns.at(spec.y2Column);
        data.hasSecondaryAxis = true;
    }

    data.title = spec.title.isEmpty()
                     ? QStringLiteral("%1 × %2").arg(data.xLabel, data.yLabel)
                     : spec.title;

    if (spec.aggregation == ChartAggregation::Raw && !useSeries) {
        QVector<ChartPoint> rawPts;
        QVector<double> rawY2;
        rawPts.reserve(std::min<int>(int(result.rows.size()), limit));
        for (const auto &row : result.rows) {
            if (spec.yColumn >= int(row.size()))
                continue;
            const auto yVal = toFiniteDouble(row.at(spec.yColumn));
            if (!yVal.has_value())
                continue;
            if (spec.sortOrder == ChartSortOrder::Original && int(rawPts.size()) >= limit) {
                data.truncated = true;
                break;
            }
            if (int(rawPts.size()) >= kMaxAllowedCategories) {
                data.truncated = true;
                break;
            }
            const QVariant xCell = spec.xColumn < int(row.size()) ? row.at(spec.xColumn) : QVariant();
            const auto xVal = toFiniteDouble(xCell);
            ChartPoint pt;
            pt.label = cellLabel(xCell);
            pt.numericX = xVal.has_value();
            pt.xValue = xVal.value_or(static_cast<double>(rawPts.size()));
            pt.yValue = *yVal;
            rawPts.push_back(std::move(pt));
            if (useSecondary) {
                const auto y2Val = spec.y2Column < int(row.size()) ? toFiniteDouble(row.at(spec.y2Column)) : std::nullopt;
                rawY2.push_back(y2Val.value_or(0.0));
            }
        }

        QVector<int> order(int(rawPts.size()));
        std::iota(order.begin(), order.end(), 0);
        if (spec.sortOrder == ChartSortOrder::Descending) {
            std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
                return rawPts.at(a).yValue > rawPts.at(b).yValue;
            });
        } else if (spec.sortOrder == ChartSortOrder::Ascending) {
            std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
                return rawPts.at(a).yValue < rawPts.at(b).yValue;
            });
        }

        if (int(order.size()) > limit) {
            data.truncated = true;
            double otherSum = 0.0;
            double otherY2 = 0.0;
            int folded = 0;
            if (spec.groupOther) {
                for (int i = limit; i < int(order.size()); ++i) {
                    otherSum += rawPts.at(order.at(i)).yValue;
                    if (useSecondary)
                        otherY2 += rawY2.at(order.at(i));
                    ++folded;
                }
            }
            order.resize(limit);
            for (int idx : order) {
                data.points.push_back(rawPts.at(idx));
                data.categories.push_back(rawPts.at(idx).label);
            }
            if (useSecondary) {
                ChartSeries s1;
                s1.name = data.yLabel;
                ChartSeries s2;
                s2.name = data.y2Label;
                s2.secondaryAxis = true;
                for (int idx : order) {
                    s1.values.push_back(rawPts.at(idx).yValue);
                    s2.values.push_back(rawY2.at(idx));
                }
                if (spec.groupOther && folded > 0) {
                    ChartPoint opt;
                    opt.label = trText(QStringLiteral("其他"));
                    opt.yValue = otherSum;
                    data.points.push_back(opt);
                    data.categories.push_back(opt.label);
                    s1.values.push_back(otherSum);
                    s2.values.push_back(otherY2);
                    data.otherCount = folded;
                }
                data.series.push_back(std::move(s1));
                data.series.push_back(std::move(s2));
            } else if (spec.groupOther && folded > 0) {
                ChartPoint opt;
                opt.label = trText(QStringLiteral("其他"));
                opt.yValue = otherSum;
                data.points.push_back(opt);
                data.categories.push_back(opt.label);
                data.otherCount = folded;
            }
        } else {
            for (int idx : order) {
                data.points.push_back(rawPts.at(idx));
                data.categories.push_back(rawPts.at(idx).label);
            }
            if (useSecondary) {
                ChartSeries s1;
                s1.name = data.yLabel;
                ChartSeries s2;
                s2.name = data.y2Label;
                s2.secondaryAxis = true;
                for (int idx : order) {
                    s1.values.push_back(rawPts.at(idx).yValue);
                    s2.values.push_back(rawY2.at(idx));
                }
                data.series.push_back(std::move(s1));
                data.series.push_back(std::move(s2));
            }
        }

        updateStats(data);
        return data;
    }

    // Aggregated mode (single series, dual-axis Combo, or multi-series pivot)
    QHash<QString, int> catIndex;
    QVector<GroupAccumulator> catAcc;
    QVector<GroupAccumulator> y2Acc;
    QHash<QString, int> seriesIndex;
    QStringList seriesNames;
    QHash<quint64, GroupAccumulator> matrixAcc; // (catIdx << 32) | seriesIdx

    const bool deferLimit = (spec.sortOrder != ChartSortOrder::Original) || spec.groupOther;

    for (const auto &row : result.rows) {
        const QVariant xCell = spec.xColumn < int(row.size()) ? row.at(spec.xColumn) : QVariant();
        const QString xLbl = cellLabel(xCell);

        double sampleValue = 0.0;
        bool includeSample = false;
        if (spec.aggregation == ChartAggregation::Count) {
            if (!validY || (spec.yColumn < int(row.size()) && !isNullCell(row.at(spec.yColumn))))
                includeSample = true;
        } else if (spec.yColumn < int(row.size())) {
            if (const auto yVal = toFiniteDouble(row.at(spec.yColumn))) {
                sampleValue = *yVal;
                includeSample = true;
            }
        }
        if (!includeSample && !useSecondary)
            continue;

        int ci = catIndex.value(xLbl, -1);
        if (ci < 0) {
            const int cap = deferLimit ? kMaxAllowedCategories : limit;
            if (int(catAcc.size()) >= cap) {
                data.truncated = true;
                continue;
            }
            ci = int(catAcc.size());
            catIndex.insert(xLbl, ci);
            GroupAccumulator acc;
            acc.label = xLbl;
            if (const auto xVal = toFiniteDouble(xCell)) {
                acc.xValue = *xVal;
                acc.numericX = true;
            } else {
                acc.xValue = static_cast<double>(ci);
                acc.numericX = false;
            }
            catAcc.push_back(acc);
            if (useSecondary)
                y2Acc.push_back(GroupAccumulator{});
        }

        if (includeSample) {
            auto &acc = catAcc[ci];
            ++acc.count;
            acc.sum += sampleValue;
            acc.minVal = std::min(acc.minVal, sampleValue);
            acc.maxVal = std::max(acc.maxVal, sampleValue);
        }

        if (useSecondary && spec.y2Column < int(row.size())) {
            if (const auto y2Val = toFiniteDouble(row.at(spec.y2Column))) {
                auto &acc2 = y2Acc[ci];
                ++acc2.count;
                acc2.sum += *y2Val;
                acc2.minVal = std::min(acc2.minVal, *y2Val);
                acc2.maxVal = std::max(acc2.maxVal, *y2Val);
            }
        }

        if (useSeries && includeSample && spec.seriesColumn < int(row.size())) {
            const QString sName = cellLabel(row.at(spec.seriesColumn));
            int si = seriesIndex.value(sName, -1);
            if (si < 0) {
                if (int(seriesNames.size()) >= kMaxSeriesCount)
                    continue;
                si = int(seriesNames.size());
                seriesIndex.insert(sName, si);
                seriesNames.push_back(sName);
            }
            const quint64 key = (static_cast<quint64>(static_cast<quint32>(ci)) << 32) |
                                static_cast<quint32>(si);
            auto &mAcc = matrixAcc[key];
            ++mAcc.count;
            mAcc.sum += sampleValue;
            mAcc.minVal = std::min(mAcc.minVal, sampleValue);
            mAcc.maxVal = std::max(mAcc.maxVal, sampleValue);
        }
    }

    QVector<int> order;
    order.reserve(int(catAcc.size()));
    for (int i = 0; i < int(catAcc.size()); ++i) {
        if (spec.aggregation == ChartAggregation::Count || catAcc.at(i).count > 0)
            order.push_back(i);
    }

    if (spec.sortOrder == ChartSortOrder::Descending) {
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return finalizeAccumulator(catAcc.at(a), spec.aggregation) >
                   finalizeAccumulator(catAcc.at(b), spec.aggregation);
        });
    } else if (spec.sortOrder == ChartSortOrder::Ascending) {
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return finalizeAccumulator(catAcc.at(a), spec.aggregation) <
                   finalizeAccumulator(catAcc.at(b), spec.aggregation);
        });
    }

    QVector<int> foldedIndices;
    if (int(order.size()) > limit) {
        data.truncated = true;
        if (spec.groupOther) {
            for (int i = limit; i < int(order.size()); ++i)
                foldedIndices.push_back(order.at(i));
        }
        order.resize(limit);
    }

    data.points.reserve(int(order.size()) + (foldedIndices.isEmpty() ? 0 : 1));
    for (int idx : order) {
        const auto &acc = catAcc.at(idx);
        ChartPoint pt;
        pt.label = acc.label;
        pt.xValue = acc.xValue;
        pt.numericX = acc.numericX;
        pt.yValue = finalizeAccumulator(acc, spec.aggregation);
        data.points.push_back(std::move(pt));
        data.categories.push_back(acc.label);
    }

    double otherPrimary = 0.0;
    double otherSecondary = 0.0;
    if (!foldedIndices.isEmpty()) {
        for (int idx : foldedIndices) {
            otherPrimary += finalizeAccumulator(catAcc.at(idx), spec.aggregation);
            if (useSecondary)
                otherSecondary += finalizeAccumulator(y2Acc.at(idx), spec.aggregation);
        }
        ChartPoint opt;
        opt.label = trText(QStringLiteral("其他"));
        opt.yValue = otherPrimary;
        data.points.push_back(opt);
        data.categories.push_back(opt.label);
        data.otherCount = int(foldedIndices.size());
    }

    if (useSeries && !seriesNames.isEmpty()) {
        for (int si = 0; si < int(seriesNames.size()); ++si) {
            ChartSeries s;
            s.name = seriesNames.at(si);
            s.values.reserve(int(data.categories.size()));
            for (int ci : order) {
                const quint64 key = (static_cast<quint64>(static_cast<quint32>(ci)) << 32) |
                                    static_cast<quint32>(si);
                const auto it = matrixAcc.constFind(key);
                s.values.push_back(it == matrixAcc.cend() ? 0.0
                                                          : finalizeAccumulator(*it, spec.aggregation));
            }
            if (!foldedIndices.isEmpty()) {
                double sOther = 0.0;
                for (int ci : foldedIndices) {
                    const quint64 key = (static_cast<quint64>(static_cast<quint32>(ci)) << 32) |
                                        static_cast<quint32>(si);
                    const auto it = matrixAcc.constFind(key);
                    if (it != matrixAcc.cend())
                        sOther += finalizeAccumulator(*it, spec.aggregation);
                }
                s.values.push_back(sOther);
            }
            data.series.push_back(std::move(s));
        }
    } else if (useSecondary) {
        ChartSeries s1;
        s1.name = data.yLabel;
        ChartSeries s2;
        s2.name = data.y2Label;
        s2.secondaryAxis = true;
        for (int ci : order) {
            s1.values.push_back(finalizeAccumulator(catAcc.at(ci), spec.aggregation));
            s2.values.push_back(finalizeAccumulator(y2Acc.at(ci), spec.aggregation));
        }
        if (!foldedIndices.isEmpty()) {
            s1.values.push_back(otherPrimary);
            s2.values.push_back(otherSecondary);
        }
        data.series.push_back(std::move(s1));
        data.series.push_back(std::move(s2));
    }

    updateStats(data);
    return data;
}

ChartRecommendation recommendChartSpec(const QueryResult &result) {
    ChartRecommendation rec;
    const int cols = int(result.columns.size());
    const int rows = int(result.rows.size());
    if (cols == 0 || rows == 0) {
        rec.reason = trText(QStringLiteral("暂无数据"));
        return rec;
    }

    QVector<int> numericCols;
    QVector<int> dateCols;
    QVector<int> catCols;
    for (int c = 0; c < cols; ++c) {
        if (looksDateOrTimeColumn(result, c))
            dateCols.push_back(c);
        else if (looksNumericCol(result, c))
            numericCols.push_back(c);
        else
            catCols.push_back(c);
    }

    auto distinctInfo = [&](int col) {
        QSet<QString> seen;
        int totalLen = 0;
        int sampled = 0;
        for (int r = 0; r < rows && sampled < 200; ++r) {
            const auto &row = result.rows.at(r);
            if (col >= int(row.size()))
                continue;
            const QString s = cellLabel(row.at(col));
            seen.insert(s);
            totalLen += int(s.size());
            ++sampled;
        }
        return std::pair<int, double>{int(seen.size()), sampled > 0 ? double(totalLen) / sampled : 0.0};
    };

    rec.spec.numberFormat = ChartNumberFormat::AutoCompact;
    rec.spec.showDataLabels = true;
    rec.spec.showGrid = true;

    if (rows == 1 && !numericCols.isEmpty()) {
        rec.spec.kind = ChartKind::Kpi;
        rec.spec.xColumn = !catCols.isEmpty() ? catCols.first() : 0;
        rec.spec.yColumn = numericCols.first();
        rec.spec.aggregation = ChartAggregation::Raw;
        rec.reason = trText(QStringLiteral("单行数值，推荐 KPI 指标卡"));
        return rec;
    }

    if (!dateCols.isEmpty() && !numericCols.isEmpty()) {
        rec.spec.xColumn = dateCols.first();
        rec.spec.yColumn = numericCols.first();
        rec.spec.aggregation = ChartAggregation::Sum;
        rec.spec.sortOrder = ChartSortOrder::Original;
        if (numericCols.size() >= 2) {
            rec.spec.kind = ChartKind::Combo;
            rec.spec.y2Column = numericCols.at(1);
            rec.spec.smoothLine = true;
            rec.reason = trText(QStringLiteral("时间维度 + 双指标，推荐组合图"));
        } else {
            rec.spec.kind = ChartKind::Area;
            rec.spec.smoothLine = true;
            rec.reason = trText(QStringLiteral("时间序列趋势，推荐平滑面积图"));
        }
        return rec;
    }

    if (!catCols.isEmpty() && !numericCols.isEmpty()) {
        const int xCol = catCols.first();
        rec.spec.xColumn = xCol;
        rec.spec.yColumn = numericCols.first();
        rec.spec.aggregation = ChartAggregation::Sum;
        const auto [card, avgLen] = distinctInfo(xCol);

        // Secondary low-cardinality dimension -> StackedBar
        if (catCols.size() >= 2) {
            const int sCol = catCols.at(1);
            const auto [sCard, _] = distinctInfo(sCol);
            if (sCard >= 2 && sCard <= 6 && card >= 2 && card <= 20) {
                rec.spec.kind = ChartKind::StackedBar;
                rec.spec.seriesColumn = sCol;
                rec.spec.sortOrder = ChartSortOrder::Descending;
                rec.reason = trText(QStringLiteral("双分类维度，推荐堆叠柱状图"));
                return rec;
            }
        }

        if (card <= 6) {
            bool allNonNeg = true;
            for (const auto &row : result.rows) {
                if (rec.spec.yColumn < int(row.size())) {
                    if (const auto v = toFiniteDouble(row.at(rec.spec.yColumn)); v && *v < 0.0) {
                        allNonNeg = false;
                        break;
                    }
                }
            }
            if (allNonNeg) {
                rec.spec.kind = ChartKind::Donut;
                rec.spec.sortOrder = ChartSortOrder::Descending;
                rec.reason = trText(QStringLiteral("低基数占比分布，推荐环形图"));
                return rec;
            }
        }

        if (avgLen >= 9.0 || card > 10) {
            rec.spec.kind = ChartKind::HorizontalBar;
            rec.spec.sortOrder = ChartSortOrder::Descending;
            rec.spec.groupOther = card > 15;
            rec.reason = trText(QStringLiteral("分类较多或标签较长，推荐横向条形图"));
            return rec;
        }

        rec.spec.kind = ChartKind::Bar;
        rec.spec.sortOrder = ChartSortOrder::Descending;
        rec.reason = trText(QStringLiteral("分类对比，推荐降序柱状图"));
        return rec;
    }

    if (numericCols.size() >= 2) {
        rec.spec.kind = ChartKind::Scatter;
        rec.spec.xColumn = numericCols.at(0);
        rec.spec.yColumn = numericCols.at(1);
        rec.spec.aggregation = ChartAggregation::Raw;
        rec.reason = trText(QStringLiteral("双数值相关性，推荐散点图"));
        return rec;
    }

    rec.spec.kind = ChartKind::HorizontalBar;
    rec.spec.xColumn = 0;
    rec.spec.yColumn = 0;
    rec.spec.aggregation = ChartAggregation::Count;
    rec.spec.sortOrder = ChartSortOrder::Descending;
    rec.reason = trText(QStringLiteral("默认频次分布，推荐横向条形图"));
    return rec;
}

QString chartPresetSignature(const QueryResult &result) {
    QStringList parts;
    parts.reserve(int(result.columns.size()));
    for (const QString &col : result.columns)
        parts.push_back(col.trimmed().toLower());
    return parts.join(QLatin1Char('|'));
}

bool loadChartPresets(const QString &filePath, QVector<ChartPreset> &out, QString *error) {
    out.clear();
    if (error)
        error->clear();
    if (filePath.trimmed().isEmpty())
        return true;

    const QFileInfo info(filePath);
    if (info.isSymLink()) {
        if (error)
            *error = QStringLiteral("拒绝读取符号链接预设文件");
        return false;
    }
    if (!info.exists())
        return true;

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    if (file.size() > kMaxPresetFileBytes) {
        if (error)
            *error = QStringLiteral("图表预设文件超过 4 MiB 上限");
        return false;
    }

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError) {
        if (error)
            *error = parseErr.errorString();
        return false;
    }

    const QJsonArray arr = doc.isArray() ? doc.array()
                                         : doc.object().value(QStringLiteral("presets")).toArray();
    for (const auto &v : arr) {
        const QJsonObject obj = v.toObject();
        ChartPreset p;
        p.id = obj.value(QStringLiteral("id")).toString();
        p.name = obj.value(QStringLiteral("name")).toString();
        p.signature = obj.value(QStringLiteral("signature")).toString();
        const QJsonObject sObj = obj.value(QStringLiteral("spec")).toObject();
        p.spec.kind = parseChartKindKey(sObj.value(QStringLiteral("kind")));
        p.spec.aggregation = parseAggKey(sObj.value(QStringLiteral("aggregation")));
        p.spec.xColumn = sObj.value(QStringLiteral("xColumn")).toInt(0);
        p.spec.yColumn = sObj.value(QStringLiteral("yColumn")).toInt(1);
        p.spec.seriesColumn = sObj.value(QStringLiteral("seriesColumn")).toInt(-1);
        p.spec.y2Column = sObj.value(QStringLiteral("y2Column")).toInt(-1);
        p.spec.maxCategories = std::clamp(sObj.value(QStringLiteral("maxCategories")).toInt(25), 1, kMaxAllowedCategories);
        p.spec.title = sObj.value(QStringLiteral("title")).toString();
        p.spec.sortOrder = parseSortKey(sObj.value(QStringLiteral("sortOrder")));
        p.spec.groupOther = sObj.value(QStringLiteral("groupOther")).toBool(false);
        p.spec.numberFormat = parseNumFmtKey(sObj.value(QStringLiteral("numberFormat")));
        p.spec.showDataLabels = sObj.value(QStringLiteral("showDataLabels")).toBool(true);
        p.spec.showGrid = sObj.value(QStringLiteral("showGrid")).toBool(true);
        p.spec.smoothLine = sObj.value(QStringLiteral("smoothLine")).toBool(false);
        out.push_back(std::move(p));
    }
    return true;
}

bool saveChartPresets(const QString &filePath, const QVector<ChartPreset> &presets, QString *error) {
    if (error)
        error->clear();
    if (filePath.trimmed().isEmpty())
        return false;

    const QFileInfo info(filePath);
    if (info.isSymLink()) {
        if (error)
            *error = QStringLiteral("拒绝写入符号链接预设文件");
        return false;
    }
    const QString dir = info.absolutePath();
    if (!dir.isEmpty() && !QDir().mkpath(dir)) {
        if (error)
            *error = QStringLiteral("无法创建预设目录");
        return false;
    }

    QJsonArray arr;
    for (const auto &p : presets) {
        QJsonObject sObj{
            {QStringLiteral("kind"), chartKindKey(p.spec.kind)},
            {QStringLiteral("aggregation"), aggKey(p.spec.aggregation)},
            {QStringLiteral("xColumn"), p.spec.xColumn},
            {QStringLiteral("yColumn"), p.spec.yColumn},
            {QStringLiteral("seriesColumn"), p.spec.seriesColumn},
            {QStringLiteral("y2Column"), p.spec.y2Column},
            {QStringLiteral("maxCategories"), p.spec.maxCategories},
            {QStringLiteral("title"), p.spec.title},
            {QStringLiteral("sortOrder"), sortKey(p.spec.sortOrder)},
            {QStringLiteral("groupOther"), p.spec.groupOther},
            {QStringLiteral("numberFormat"), numFmtKey(p.spec.numberFormat)},
            {QStringLiteral("showDataLabels"), p.spec.showDataLabels},
            {QStringLiteral("showGrid"), p.spec.showGrid},
            {QStringLiteral("smoothLine"), p.spec.smoothLine},
        };
        arr.append(QJsonObject{
            {QStringLiteral("id"), p.id},
            {QStringLiteral("name"), p.name},
            {QStringLiteral("signature"), p.signature},
            {QStringLiteral("spec"), sObj},
        });
    }

    const QJsonObject root{
        {QStringLiteral("version"), 1},
        {QStringLiteral("presets"), arr},
    };
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

int computePieChartLabelLeftMarginPx(const QStringList &labels,
                                     int avgCharWidthPx,
                                     int minMarginPx,
                                     int maxMarginPx) {
    const int minM = qMax(8, minMarginPx);
    const int maxM = qMax(minM, maxMarginPx);
    const int charW = qBound(4, avgCharWidthPx, 24);
    int maxLen = 0;
    for (const QString &l : labels)
        maxLen = qMax(maxLen, int(l.trimmed().size()));
    return qBound(minM, 16 + maxLen * charW, maxM);
}

QVector<double> computeChartXAxisTickPositions(int pointCount,
                                               double plotLeft,
                                               double plotWidth) {
    QVector<double> positions;
    if (pointCount <= 0 || plotWidth <= 0.0)
        return positions;
    if (pointCount == 1) {
        positions.append(plotLeft + plotWidth * 0.5);
        return positions;
    }
    if (pointCount == 2) {
        positions.append(plotLeft + plotWidth * 0.25);
        positions.append(plotLeft + plotWidth * 0.75);
        return positions;
    }
    positions.reserve(pointCount);
    const double step = plotWidth / static_cast<double>(pointCount);
    for (int i = 0; i < pointCount; ++i)
        positions.append(plotLeft + (static_cast<double>(i) + 0.5) * step);
    return positions;
}

// Keep preferZhUnitsNow referenced cleanly in this TU for SVG helper parity if needed.
static_assert(kMaxSeriesCount >= 4, "series cap");

} // namespace quesail
