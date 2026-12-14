#include "quesail/chart_model.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace quesail {
namespace {

constexpr int kMaxAllowedCategories = 10000;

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
        if (!std::isfinite(value))
            return std::nullopt;
        return value;
    }
    case QMetaType::QString: {
        const QString trimmed = cell.toString().trimmed();
        if (trimmed.isEmpty())
            return std::nullopt;
        bool ok = false;
        const double value = trimmed.toDouble(&ok);
        if (!ok || !std::isfinite(value))
            return std::nullopt;
        return value;
    }
    default:
        return std::nullopt;
    }
}

struct GroupAccumulator {
    QString label;
    double xValue = 0;
    bool numericX = false;
    bool hasNumericX = false;
    int count = 0;
    double sum = 0;
    double minVal = std::numeric_limits<double>::infinity();
    double maxVal = -std::numeric_limits<double>::infinity();
};

QString formatAxisNumber(double value) {
    if (!std::isfinite(value))
        return QStringLiteral("0");
    const double absVal = std::abs(value);
    if (absVal == 0.0)
        return QStringLiteral("0");
    if (absVal >= 1e9)
        return QString::number(value / 1e9, 'f', 1) + QLatin1Char('B');
    if (absVal >= 1e6)
        return QString::number(value / 1e6, 'f', 1) + QLatin1Char('M');
    if (absVal >= 1e4)
        return QString::number(value / 1e3, 'f', 1) + QLatin1Char('K');
    if (std::abs(value - std::round(value)) < 1e-9 && absVal < 1e12)
        return QString::number(static_cast<qlonglong>(std::llround(value)));
    QString text = QString::number(value, 'f', 2);
    while (text.contains(QLatin1Char('.')) && text.endsWith(QLatin1Char('0')))
        text.chop(1);
    if (text.endsWith(QLatin1Char('.')))
        text.chop(1);
    return text;
}

QString elideText(const QString &text, int maxChars) {
    if (maxChars <= 1 || text.size() <= maxChars)
        return text;
    return text.left(maxChars - 1) + QString::fromUtf8("…");
}

struct AxisBounds {
    double minVal = 0;
    double maxVal = 1;
    int ticks = 5;
};

AxisBounds computeYBounds(const ChartSeriesData &data, ChartKind kind) {
    if (data.points.isEmpty())
        return {0.0, 1.0, 5};
    double lo = data.minY;
    double hi = data.maxY;
    if (kind == ChartKind::Bar || kind == ChartKind::Area) {
        if (lo > 0.0)
            lo = 0.0;
        if (hi < 0.0)
            hi = 0.0;
    }
    if (lo == hi) {
        const double pad = lo == 0.0 ? 1.0 : std::abs(lo) * 0.2;
        lo -= (kind == ChartKind::Bar || kind == ChartKind::Area) && lo > 0.0 ? 0.0 : pad;
        hi += pad;
    } else {
        const double span = hi - lo;
        if (kind == ChartKind::Line || kind == ChartKind::Scatter) {
            lo -= span * 0.08;
            hi += span * 0.08;
        } else {
            if (hi > 0.0)
                hi += span * 0.08;
            if (lo < 0.0)
                lo -= span * 0.08;
        }
    }
    return {lo, hi, 5};
}

const QVector<QString> &chartPalette() {
    static const QVector<QString> colors = {
        QStringLiteral("#295f9b"), QStringLiteral("#2b908f"), QStringLiteral("#d97706"),
        QStringLiteral("#7c3aed"), QStringLiteral("#dc2626"), QStringLiteral("#059669"),
        QStringLiteral("#0284c7"), QStringLiteral("#db2777"), QStringLiteral("#4f46e5"),
        QStringLiteral("#65a30d")
    };
    return colors;
}

void writeSvgLine(QXmlStreamWriter &xml, double x1, double y1, double x2, double y2,
                  const QString &stroke, double strokeWidth = 1.0, const QString &dash = {}) {
    xml.writeEmptyElement(QStringLiteral("line"));
    xml.writeAttribute(QStringLiteral("x1"), QString::number(x1, 'f', 2));
    xml.writeAttribute(QStringLiteral("y1"), QString::number(y1, 'f', 2));
    xml.writeAttribute(QStringLiteral("x2"), QString::number(x2, 'f', 2));
    xml.writeAttribute(QStringLiteral("y2"), QString::number(y2, 'f', 2));
    xml.writeAttribute(QStringLiteral("stroke"), stroke);
    xml.writeAttribute(QStringLiteral("stroke-width"), QString::number(strokeWidth, 'f', 2));
    if (!dash.isEmpty())
        xml.writeAttribute(QStringLiteral("stroke-dasharray"), dash);
}

void writeSvgText(QXmlStreamWriter &xml, double x, double y, const QString &text,
                  const QString &fill, int fontSize, const QString &anchor = QStringLiteral("start"),
                  const QString &weight = QStringLiteral("normal")) {
    xml.writeStartElement(QStringLiteral("text"));
    xml.writeAttribute(QStringLiteral("x"), QString::number(x, 'f', 2));
    xml.writeAttribute(QStringLiteral("y"), QString::number(y, 'f', 2));
    xml.writeAttribute(QStringLiteral("fill"), fill);
    xml.writeAttribute(QStringLiteral("font-family"),
                       QStringLiteral("PingFang SC, Segoe UI, Noto Sans CJK SC, sans-serif"));
    xml.writeAttribute(QStringLiteral("font-size"), QString::number(fontSize));
    xml.writeAttribute(QStringLiteral("text-anchor"), anchor);
    if (weight != QLatin1String("normal"))
        xml.writeAttribute(QStringLiteral("font-weight"), weight);
    xml.writeCharacters(text);
    xml.writeEndElement();
}

} // namespace

ChartSeriesData buildChartSeries(const QueryResult &result, const ChartSpec &spec) {
    ChartSeriesData data;
    const int colCount = static_cast<int>(result.columns.size());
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
        data.yLabel = validY ? quesail::trText(QStringLiteral("%1 (计数)")).arg(result.columns.at(spec.yColumn))
                             : QStringLiteral("计数");
    } else {
        data.yLabel = result.columns.at(spec.yColumn);
    }
    data.title = spec.title.isEmpty()
                     ? QStringLiteral("%1 × %2").arg(data.xLabel, data.yLabel)
                     : spec.title;

    if (spec.aggregation == ChartAggregation::Raw) {
        data.points.reserve(std::min<int>(static_cast<int>(result.rows.size()), limit));
        for (const auto &row : result.rows) {
            if (spec.yColumn >= row.size())
                continue;
            const auto yVal = toFiniteDouble(row.at(spec.yColumn));
            if (!yVal.has_value())
                continue;
            if (data.points.size() >= limit) {
                data.truncated = true;
                break;
            }
            const QVariant xCell = spec.xColumn < row.size() ? row.at(spec.xColumn) : QVariant();
            const auto xVal = toFiniteDouble(xCell);
            ChartPoint pt;
            pt.label = cellLabel(xCell);
            pt.numericX = xVal.has_value();
            pt.xValue = xVal.value_or(static_cast<double>(data.points.size()));
            pt.yValue = *yVal;
            data.points.push_back(std::move(pt));
        }
    } else {
        QHash<QString, int> indexByLabel;
        QVector<GroupAccumulator> groups;
        for (const auto &row : result.rows) {
            const QVariant xCell = spec.xColumn < row.size() ? row.at(spec.xColumn) : QVariant();
            const QString label = cellLabel(xCell);

            double sampleValue = 0.0;
            bool includeSample = false;
            if (spec.aggregation == ChartAggregation::Count) {
                if (!validY) {
                    includeSample = true;
                } else if (spec.yColumn < row.size() && !isNullCell(row.at(spec.yColumn))) {
                    includeSample = true;
                }
            } else {
                if (spec.yColumn < row.size()) {
                    if (const auto yVal = toFiniteDouble(row.at(spec.yColumn))) {
                        sampleValue = *yVal;
                        includeSample = true;
                    }
                }
                if (!includeSample)
                    continue;
            }

            auto it = indexByLabel.constFind(label);
            int groupIdx = -1;
            if (it == indexByLabel.cend()) {
                if (groups.size() >= limit) {
                    data.truncated = true;
                    continue;
                }
                groupIdx = static_cast<int>(groups.size());
                indexByLabel.insert(label, groupIdx);
                GroupAccumulator acc;
                acc.label = label;
                if (const auto xVal = toFiniteDouble(xCell)) {
                    acc.xValue = *xVal;
                    acc.hasNumericX = true;
                    acc.numericX = true;
                } else {
                    acc.xValue = static_cast<double>(groupIdx);
                    acc.numericX = false;
                }
                groups.push_back(std::move(acc));
            } else {
                groupIdx = *it;
            }

            if (includeSample) {
                auto &acc = groups[groupIdx];
                ++acc.count;
                acc.sum += sampleValue;
                acc.minVal = std::min(acc.minVal, sampleValue);
                acc.maxVal = std::max(acc.maxVal, sampleValue);
            }
        }

        data.points.reserve(groups.size());
        for (const auto &acc : groups) {
            if (spec.aggregation != ChartAggregation::Count && acc.count == 0)
                continue;
            ChartPoint pt;
            pt.label = acc.label;
            pt.xValue = acc.xValue;
            pt.numericX = acc.numericX;
            switch (spec.aggregation) {
            case ChartAggregation::Sum:
                pt.yValue = acc.sum;
                break;
            case ChartAggregation::Count:
                pt.yValue = static_cast<double>(acc.count);
                break;
            case ChartAggregation::Avg:
                pt.yValue = acc.count > 0 ? acc.sum / static_cast<double>(acc.count) : 0.0;
                break;
            case ChartAggregation::Min:
                pt.yValue = acc.count > 0 ? acc.minVal : 0.0;
                break;
            case ChartAggregation::Max:
                pt.yValue = acc.count > 0 ? acc.maxVal : 0.0;
                break;
            case ChartAggregation::Raw:
                break;
            }
            data.points.push_back(std::move(pt));
        }
    }

    if (!data.points.isEmpty()) {
        data.minY = data.points.first().yValue;
        data.maxY = data.points.first().yValue;
        for (const auto &pt : data.points) {
            data.minY = std::min(data.minY, pt.yValue);
            data.maxY = std::max(data.maxY, pt.yValue);
        }
    }
    return data;
}

QByteArray renderChartSvg(const ChartSeriesData &data, const ChartSpec &spec,
                          int width, int height) {
    const int w = std::max(240, width);
    const int h = std::max(180, height);

    QByteArray buffer;
    QXmlStreamWriter xml(&buffer);
    xml.setAutoFormatting(true);
    xml.setAutoFormattingIndent(2);
    xml.writeStartDocument();

    xml.writeStartElement(QStringLiteral("svg"));
    xml.writeDefaultNamespace(QStringLiteral("http://www.w3.org/2000/svg"));
    xml.writeAttribute(QStringLiteral("width"), QString::number(w));
    xml.writeAttribute(QStringLiteral("height"), QString::number(h));
    xml.writeAttribute(QStringLiteral("viewBox"), QStringLiteral("0 0 %1 %2").arg(w).arg(h));

    // Background
    xml.writeEmptyElement(QStringLiteral("rect"));
    xml.writeAttribute(QStringLiteral("x"), QStringLiteral("0"));
    xml.writeAttribute(QStringLiteral("y"), QStringLiteral("0"));
    xml.writeAttribute(QStringLiteral("width"), QString::number(w));
    xml.writeAttribute(QStringLiteral("height"), QString::number(h));
    xml.writeAttribute(QStringLiteral("fill"), QStringLiteral("#ffffff"));

    const QString titleText = data.title.isEmpty() ? spec.title : data.title;
    if (!titleText.isEmpty()) {
        writeSvgText(xml, 28, 32, elideText(titleText, 64), QStringLiteral("#1e293b"), 15,
                     QStringLiteral("start"), QStringLiteral("600"));
    }
    if (data.truncated) {
        writeSvgText(xml, w - 24, 32, QStringLiteral("已按上限截断显示"),
                     QStringLiteral("#64748b"), 11, QStringLiteral("end"));
    }

    if (data.points.isEmpty()) {
        writeSvgText(xml, w / 2.0, h / 2.0, QStringLiteral("暂无可视化数据"),
                     QStringLiteral("#64748b"), 14, QStringLiteral("middle"));
        xml.writeEndElement();
        xml.writeEndDocument();
        return buffer;
    }

    const auto &palette = chartPalette();

    if (spec.kind == ChartKind::Pie) {
        double total = 0.0;
        for (const auto &pt : data.points)
            total += std::max(0.0, pt.yValue);

        if (total <= 0.0) {
            writeSvgText(xml, w / 2.0, h / 2.0, QStringLiteral("饼图需要正数值"),
                         QStringLiteral("#64748b"), 14, QStringLiteral("middle"));
            xml.writeEndElement();
            xml.writeEndDocument();
            return buffer;
        }

        const double legendWidth = std::min(260.0, w * 0.36);
        const double plotW = w - legendWidth - 40.0;
        const double plotH = h - 76.0;
        const double cx = 24.0 + plotW / 2.0;
        const double cy = 54.0 + plotH / 2.0;
        const double radius = std::max(30.0, std::min(plotW, plotH) * 0.42);

        constexpr double kPi = 3.14159265358979323846;
        double startAngle = -kPi / 2.0;
        int nonZeroSlices = 0;
        for (const auto &pt : data.points) {
            if (pt.yValue > 0.0)
                ++nonZeroSlices;
        }

        for (int i = 0; i < data.points.size(); ++i) {
            const double val = std::max(0.0, data.points.at(i).yValue);
            if (val <= 0.0)
                continue;
            const QString &color = palette.at(i % palette.size());
            if (nonZeroSlices == 1) {
                xml.writeEmptyElement(QStringLiteral("circle"));
                xml.writeAttribute(QStringLiteral("cx"), QString::number(cx, 'f', 2));
                xml.writeAttribute(QStringLiteral("cy"), QString::number(cy, 'f', 2));
                xml.writeAttribute(QStringLiteral("r"), QString::number(radius, 'f', 2));
                xml.writeAttribute(QStringLiteral("fill"), color);
                xml.writeAttribute(QStringLiteral("stroke"), QStringLiteral("#ffffff"));
                xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("2"));
                break;
            }
            const double sweep = (val / total) * (2.0 * kPi);
            const double endAngle = startAngle + sweep;
            const double x1 = cx + radius * std::cos(startAngle);
            const double y1 = cy + radius * std::sin(startAngle);
            const double x2 = cx + radius * std::cos(endAngle);
            const double y2 = cy + radius * std::sin(endAngle);
            const int largeArc = sweep > kPi ? 1 : 0;

            const QString d = QStringLiteral("M %1 %2 L %3 %4 A %5 %6 0 %7 1 %8 %9 Z")
                                  .arg(QString::number(cx, 'f', 2),
                                       QString::number(cy, 'f', 2),
                                       QString::number(x1, 'f', 2),
                                       QString::number(y1, 'f', 2),
                                       QString::number(radius, 'f', 2),
                                       QString::number(radius, 'f', 2),
                                       QString::number(largeArc),
                                       QString::number(x2, 'f', 2),
                                       QString::number(y2, 'f', 2));
            xml.writeEmptyElement(QStringLiteral("path"));
            xml.writeAttribute(QStringLiteral("d"), d);
            xml.writeAttribute(QStringLiteral("fill"), color);
            xml.writeAttribute(QStringLiteral("stroke"), QStringLiteral("#ffffff"));
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.5"));
            startAngle = endAngle;
        }

        const double lx = w - legendWidth - 12.0;
        double ly = 66.0;
        const int maxLegend = std::min<int>(static_cast<int>(data.points.size()),
                                            std::max(1, static_cast<int>((h - 90) / 22)));
        for (int i = 0; i < maxLegend; ++i) {
            const auto &pt = data.points.at(i);
            const double pct = std::max(0.0, pt.yValue) * 100.0 / total;
            xml.writeEmptyElement(QStringLiteral("rect"));
            xml.writeAttribute(QStringLiteral("x"), QString::number(lx, 'f', 2));
            xml.writeAttribute(QStringLiteral("y"), QString::number(ly - 10.0, 'f', 2));
            xml.writeAttribute(QStringLiteral("width"), QStringLiteral("11"));
            xml.writeAttribute(QStringLiteral("height"), QStringLiteral("11"));
            xml.writeAttribute(QStringLiteral("rx"), QStringLiteral("2"));
            xml.writeAttribute(QStringLiteral("fill"), palette.at(i % palette.size()));
            const QString entry = QStringLiteral("%1 (%2%)")
                                      .arg(elideText(pt.label, 18), QString::number(pct, 'f', 1));
            writeSvgText(xml, lx + 18.0, ly, entry, QStringLiteral("#334155"), 11);
            ly += 22.0;
        }

        xml.writeEndElement();
        xml.writeEndDocument();
        return buffer;
    }

    // Cartesian charts: Bar, Line, Area, Scatter
    const double padLeft = 74.0;
    const double padRight = 32.0;
    const double padTop = 58.0;
    const double padBottom = 64.0;
    const double plotW = std::max(80.0, w - padLeft - padRight);
    const double plotH = std::max(60.0, h - padTop - padBottom);
    const double plotRight = padLeft + plotW;
    const double plotBottom = padTop + plotH;

    const AxisBounds yBounds = computeYBounds(data, spec.kind);
    const double ySpan = std::max(1e-9, yBounds.maxVal - yBounds.minVal);
    const auto yToPixel = [&](double y) {
        return plotBottom - ((y - yBounds.minVal) / ySpan) * plotH;
    };

    for (int t = 0; t <= yBounds.ticks; ++t) {
        const double frac = static_cast<double>(t) / static_cast<double>(yBounds.ticks);
        const double val = yBounds.minVal + frac * ySpan;
        const double py = plotBottom - frac * plotH;
        writeSvgLine(xml, padLeft, py, plotRight, py, QStringLiteral("#e2e8f0"), 1.0,
                     t == 0 ? QString() : QStringLiteral("3,3"));
        writeSvgText(xml, padLeft - 8.0, py + 4.0, formatAxisNumber(val),
                     QStringLiteral("#64748b"), 11, QStringLiteral("end"));
    }

    writeSvgLine(xml, padLeft, padTop, padLeft, plotBottom, QStringLiteral("#cbd5e1"), 1.0);
    writeSvgLine(xml, padLeft, plotBottom, plotRight, plotBottom, QStringLiteral("#cbd5e1"), 1.0);

    const int n = static_cast<int>(data.points.size());
    const QString primaryColor = palette.first();

    if (spec.kind == ChartKind::Bar) {
        const double slotW = plotW / std::max(1, n);
        const double barW = std::max(4.0, std::min(48.0, slotW * 0.62));
        const double baseY = std::clamp(yToPixel(0.0), padTop, plotBottom);
        const int labelStep = std::max(1, static_cast<int>(std::ceil(static_cast<double>(n) / 12.0)));

        for (int i = 0; i < n; ++i) {
            const auto &pt = data.points.at(i);
            const double cx = padLeft + (i + 0.5) * slotW;
            const double py = yToPixel(pt.yValue);
            const double topY = std::min(baseY, py);
            const double barH = std::max(1.0, std::abs(baseY - py));
            xml.writeEmptyElement(QStringLiteral("rect"));
            xml.writeAttribute(QStringLiteral("x"), QString::number(cx - barW / 2.0, 'f', 2));
            xml.writeAttribute(QStringLiteral("y"), QString::number(topY, 'f', 2));
            xml.writeAttribute(QStringLiteral("width"), QString::number(barW, 'f', 2));
            xml.writeAttribute(QStringLiteral("height"), QString::number(barH, 'f', 2));
            xml.writeAttribute(QStringLiteral("rx"), QStringLiteral("2"));
            xml.writeAttribute(QStringLiteral("fill"), primaryColor);

            if (i % labelStep == 0) {
                writeSvgText(xml, cx, plotBottom + 18.0, elideText(pt.label, 12),
                             QStringLiteral("#475569"), 11, QStringLiteral("middle"));
            }
        }
    } else if (spec.kind == ChartKind::Scatter) {
        bool allNumericX = true;
        double minX = 0.0, maxX = std::max(1, n - 1);
        for (const auto &pt : data.points) {
            if (!pt.numericX) {
                allNumericX = false;
                break;
            }
        }
        if (allNumericX && !data.points.isEmpty()) {
            minX = data.points.first().xValue;
            maxX = data.points.first().xValue;
            for (const auto &pt : data.points) {
                minX = std::min(minX, pt.xValue);
                maxX = std::max(maxX, pt.xValue);
            }
            if (minX == maxX) {
                minX -= 1.0;
                maxX += 1.0;
            }
        }
        const double xSpan = std::max(1e-9, maxX - minX);
        for (int i = 0; i < n; ++i) {
            const auto &pt = data.points.at(i);
            const double xv = allNumericX ? pt.xValue : static_cast<double>(i);
            const double px = padLeft + ((xv - minX) / xSpan) * plotW;
            const double py = yToPixel(pt.yValue);
            xml.writeEmptyElement(QStringLiteral("circle"));
            xml.writeAttribute(QStringLiteral("cx"), QString::number(px, 'f', 2));
            xml.writeAttribute(QStringLiteral("cy"), QString::number(py, 'f', 2));
            xml.writeAttribute(QStringLiteral("r"), QStringLiteral("4.5"));
            xml.writeAttribute(QStringLiteral("fill"), primaryColor);
            xml.writeAttribute(QStringLiteral("fill-opacity"), QStringLiteral("0.85"));
            xml.writeAttribute(QStringLiteral("stroke"), QStringLiteral("#ffffff"));
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.2"));
        }
        const int xTicks = 5;
        for (int t = 0; t <= xTicks; ++t) {
            const double frac = static_cast<double>(t) / xTicks;
            const double px = padLeft + frac * plotW;
            if (allNumericX) {
                writeSvgText(xml, px, plotBottom + 18.0, formatAxisNumber(minX + frac * xSpan),
                             QStringLiteral("#475569"), 11, QStringLiteral("middle"));
            } else if (n > 0) {
                const int idx = std::clamp(static_cast<int>(std::round(frac * (n - 1))), 0, n - 1);
                writeSvgText(xml, px, plotBottom + 18.0, elideText(data.points.at(idx).label, 12),
                             QStringLiteral("#475569"), 11, QStringLiteral("middle"));
            }
        }
    } else {
        // Line or Area
        QStringList polyPoints;
        QVector<QPair<double, double>> coords;
        coords.reserve(n);
        for (int i = 0; i < n; ++i) {
            const double px = n == 1 ? padLeft + plotW / 2.0
                                     : padLeft + (static_cast<double>(i) / static_cast<double>(n - 1)) * plotW;
            const double py = yToPixel(data.points.at(i).yValue);
            coords.push_back({px, py});
            polyPoints << QStringLiteral("%1,%2").arg(QString::number(px, 'f', 2),
                                                    QString::number(py, 'f', 2));
        }

        if (spec.kind == ChartKind::Area && n >= 2) {
            const double baseY = std::clamp(yToPixel(0.0), padTop, plotBottom);
            QStringList areaPts = polyPoints;
            areaPts << QStringLiteral("%1,%2").arg(QString::number(coords.last().first, 'f', 2),
                                                   QString::number(baseY, 'f', 2));
            areaPts << QStringLiteral("%1,%2").arg(QString::number(coords.first().first, 'f', 2),
                                                   QString::number(baseY, 'f', 2));
            xml.writeEmptyElement(QStringLiteral("polygon"));
            xml.writeAttribute(QStringLiteral("points"), areaPts.join(QLatin1Char(' ')));
            xml.writeAttribute(QStringLiteral("fill"), primaryColor);
            xml.writeAttribute(QStringLiteral("fill-opacity"), QStringLiteral("0.18"));
        }

        if (n >= 2) {
            xml.writeEmptyElement(QStringLiteral("polyline"));
            xml.writeAttribute(QStringLiteral("fill"), QStringLiteral("none"));
            xml.writeAttribute(QStringLiteral("stroke"), primaryColor);
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("2.2"));
            xml.writeAttribute(QStringLiteral("points"), polyPoints.join(QLatin1Char(' ')));
        }

        const int labelStep = std::max(1, static_cast<int>(std::ceil(static_cast<double>(n) / 10.0)));
        for (int i = 0; i < n; ++i) {
            const double px = coords.at(i).first;
            const double py = coords.at(i).second;
            xml.writeEmptyElement(QStringLiteral("circle"));
            xml.writeAttribute(QStringLiteral("cx"), QString::number(px, 'f', 2));
            xml.writeAttribute(QStringLiteral("cy"), QString::number(py, 'f', 2));
            xml.writeAttribute(QStringLiteral("r"), QStringLiteral("3.5"));
            xml.writeAttribute(QStringLiteral("fill"), QStringLiteral("#ffffff"));
            xml.writeAttribute(QStringLiteral("stroke"), primaryColor);
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("2"));
            if (i % labelStep == 0) {
                writeSvgText(xml, px, plotBottom + 18.0,
                             elideText(data.points.at(i).label, 12),
                             QStringLiteral("#475569"), 11, QStringLiteral("middle"));
            }
        }
    }

    // Axis captions
    if (!data.xLabel.isEmpty()) {
        writeSvgText(xml, padLeft + plotW / 2.0, h - 14.0, elideText(data.xLabel, 36),
                     QStringLiteral("#475569"), 11, QStringLiteral("middle"), QStringLiteral("600"));
    }
    if (!data.yLabel.isEmpty()) {
        writeSvgText(xml, padLeft, 48.0, elideText(data.yLabel, 36),
                     QStringLiteral("#475569"), 11, QStringLiteral("start"), QStringLiteral("600"));
    }

    xml.writeEndElement();
    xml.writeEndDocument();
    return buffer;
}

int computePieChartLabelLeftMarginPx(const QStringList &labels,
                                     int avgCharWidthPx,
                                     int minMarginPx,
                                     int maxMarginPx) {
    const int minM = qMax(8, minMarginPx);
    const int maxM = qMax(minM, maxMarginPx);
    const int charW = qBound(4, avgCharWidthPx, 24);
    int maxLen = 0;
    for (const QString &l : labels) {
        maxLen = qMax(maxLen, l.trimmed().size());
    }
    const int needed = 16 + maxLen * charW;
    return qBound(minM, needed, maxM);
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
    for (int i = 0; i < pointCount; ++i) {
        positions.append(plotLeft + (static_cast<double>(i) + 0.5) * step);
    }
    return positions;
}

} // namespace quesail
