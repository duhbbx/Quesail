// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/chart_model.hpp"
#include "quesail/i18n.hpp"

#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>

namespace quesail {
namespace {

constexpr double kPi = 3.14159265358979323846;

QString elideSvgText(const QString &text, int maxChars) {
    if (maxChars <= 1 || int(text.size()) <= maxChars)
        return text;
    return text.left(maxChars - 1) + QString::fromUtf8("…");
}

bool useZhUnits() {
    const auto lang = currentUiLanguage();
    return lang == UiLanguage::ZhCn || lang == UiLanguage::ZhTw;
}

QString fmtSvg(double v, ChartNumberFormat fmt) {
    return formatChartNumber(v, fmt, useZhUnits());
}

const QStringList &defaultSvgPalette() {
    static const QStringList palette{
        QStringLiteral("#2563eb"), QStringLiteral("#0d9488"), QStringLiteral("#d97706"),
        QStringLiteral("#7c3aed"), QStringLiteral("#e11d48"), QStringLiteral("#059669"),
        QStringLiteral("#0284c7"), QStringLiteral("#65a30d")
    };
    return palette;
}

QString seriesColor(const ChartRenderTheme &theme, int idx) {
    const QStringList &pal = theme.seriesPalette.isEmpty() ? defaultSvgPalette() : theme.seriesPalette;
    return pal.at(idx % int(pal.size()));
}

void writeSvgLine(QXmlStreamWriter &xml, double x1, double y1, double x2, double y2,
                  const QString &stroke, double width = 1.0, const QString &dash = {}) {
    xml.writeEmptyElement(QStringLiteral("line"));
    xml.writeAttribute(QStringLiteral("x1"), QString::number(x1, 'f', 2));
    xml.writeAttribute(QStringLiteral("y1"), QString::number(y1, 'f', 2));
    xml.writeAttribute(QStringLiteral("x2"), QString::number(x2, 'f', 2));
    xml.writeAttribute(QStringLiteral("y2"), QString::number(y2, 'f', 2));
    xml.writeAttribute(QStringLiteral("stroke"), stroke);
    xml.writeAttribute(QStringLiteral("stroke-width"), QString::number(width, 'f', 2));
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
                       QStringLiteral("PingFang SC, Inter, Segoe UI, Noto Sans CJK SC, sans-serif"));
    xml.writeAttribute(QStringLiteral("font-size"), QString::number(fontSize));
    xml.writeAttribute(QStringLiteral("text-anchor"), anchor);
    if (weight != QLatin1String("normal"))
        xml.writeAttribute(QStringLiteral("font-weight"), weight);
    xml.writeCharacters(text);
    xml.writeEndElement();
}

void writeSvgRect(QXmlStreamWriter &xml, double x, double y, double w, double h,
                  const QString &fill, double rx = 0.0, const QString &stroke = {},
                  double opacity = 1.0) {
    xml.writeEmptyElement(QStringLiteral("rect"));
    xml.writeAttribute(QStringLiteral("x"), QString::number(x, 'f', 2));
    xml.writeAttribute(QStringLiteral("y"), QString::number(y, 'f', 2));
    xml.writeAttribute(QStringLiteral("width"), QString::number(std::max(0.0, w), 'f', 2));
    xml.writeAttribute(QStringLiteral("height"), QString::number(std::max(0.0, h), 'f', 2));
    xml.writeAttribute(QStringLiteral("fill"), fill);
    if (rx > 0.0)
        xml.writeAttribute(QStringLiteral("rx"), QString::number(rx, 'f', 2));
    if (!stroke.isEmpty())
        xml.writeAttribute(QStringLiteral("stroke"), stroke);
    if (opacity < 1.0)
        xml.writeAttribute(QStringLiteral("fill-opacity"), QString::number(opacity, 'f', 2));
}

struct AxisRange {
    double minVal = 0.0;
    double maxVal = 1.0;
    int ticks = 5;
};

AxisRange computeAxis(double lo, double hi, bool anchorZero, double headroom = 0.14) {
    if (anchorZero) {
        if (lo > 0.0) lo = 0.0;
        if (hi < 0.0) hi = 0.0;
    }
    if (lo == hi) {
        const double pad = lo == 0.0 ? 1.0 : std::abs(lo) * 0.2;
        lo -= (anchorZero && lo > 0.0) ? 0.0 : pad;
        hi += pad;
    } else {
        const double span = hi - lo;
        if (!anchorZero || lo < 0.0) lo -= span * headroom;
        if (!anchorZero || hi > 0.0) hi += span * headroom;
    }
    return {lo, hi, 5};
}

} // namespace

QByteArray renderChartSvg(const ChartSeriesData &data, const ChartSpec &spec,
                          int width, int height, const ChartRenderTheme *themePtr) {
    const ChartRenderTheme theme = themePtr ? *themePtr : ChartRenderTheme{};
    const int w = std::max(280, width);
    const int h = std::max(180, height);
    const bool zh = useZhUnits();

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

    writeSvgRect(xml, 0, 0, w, h, theme.bgSurface, 8.0);

    const QString titleText = data.title.isEmpty() ? spec.title : data.title;
    if (!titleText.isEmpty() && spec.kind != ChartKind::Kpi) {
        writeSvgText(xml, 24, 30, elideSvgText(titleText, 64), theme.textPrimary, 15,
                     QStringLiteral("start"), QStringLiteral("600"));
    }
    if (data.truncated && spec.kind != ChartKind::Kpi) {
        writeSvgText(xml, w - 24, 30, trText(QStringLiteral("已按 Top-N 截断")),
                     theme.textMuted, 11, QStringLiteral("end"));
    }

    if (data.points.isEmpty()) {
        writeSvgText(xml, w / 2.0, h / 2.0, trText(QStringLiteral("暂无可视化数据")),
                     theme.textMuted, 14, QStringLiteral("middle"));
        xml.writeEndElement();
        xml.writeEndDocument();
        return buffer;
    }

    // KPI Card
    if (spec.kind == ChartKind::Kpi) {
        const double heroVal = data.points.last().yValue;
        const QString metricName = titleText.isEmpty() ? data.yLabel : titleText;
        writeSvgText(xml, 28, 38, elideSvgText(metricName, 48), theme.textSecondary, 14,
                     QStringLiteral("start"), QStringLiteral("600"));
        writeSvgText(xml, 28, 98, formatChartNumber(heroVal, spec.numberFormat, zh),
                     theme.textPrimary, 42, QStringLiteral("start"), QStringLiteral("700"));
        writeSvgText(xml, 28, 124, formatChartExact(heroVal, spec.numberFormat),
                     theme.textMuted, 12);

        if (int(data.points.size()) >= 2 && std::abs(data.points.at(int(data.points.size()) - 2).yValue) > 1e-9) {
            const double prev = data.points.at(int(data.points.size()) - 2).yValue;
            const double pct = ((heroVal - prev) / std::abs(prev)) * 100.0;
            const bool up = pct >= 0.0;
            const QString deltaText = QStringLiteral("%1 %2%")
                                          .arg(up ? QString::fromUtf8("▲") : QString::fromUtf8("▼"))
                                          .arg(QString::number(std::abs(pct), 'f', 1));
            writeSvgText(xml, w - 28, 38, deltaText, up ? theme.success : theme.danger, 13,
                         QStringLiteral("end"), QStringLiteral("600"));
        }

        // Sparkline
        const int n = int(data.points.size());
        if (n >= 2) {
            const double spTop = std::max(140.0, h * 0.56);
            const double spBottom = h - 22.0;
            const double spW = w - 56.0;
            const double spH = std::max(24.0, spBottom - spTop);
            const double ySpan = std::max(1e-9, data.maxY - data.minY);
            QStringList poly;
            for (int i = 0; i < n; ++i) {
                const double px = 28.0 + (double(i) / double(n - 1)) * spW;
                const double py = spBottom - ((data.points.at(i).yValue - data.minY) / ySpan) * spH;
                poly.push_back(QStringLiteral("%1,%2").arg(QString::number(px, 'f', 2),
                                                           QString::number(py, 'f', 2)));
            }
            QStringList area = poly;
            area.push_back(QStringLiteral("%1,%2").arg(QString::number(28.0 + spW, 'f', 2),
                                                       QString::number(spBottom, 'f', 2)));
            area.push_back(QStringLiteral("%1,%2").arg(QString::number(28.0, 'f', 2),
                                                       QString::number(spBottom, 'f', 2)));
            xml.writeEmptyElement(QStringLiteral("polygon"));
            xml.writeAttribute(QStringLiteral("points"), area.join(QLatin1Char(' ')));
            xml.writeAttribute(QStringLiteral("fill"), theme.accent);
            xml.writeAttribute(QStringLiteral("fill-opacity"), QStringLiteral("0.14"));
            xml.writeEmptyElement(QStringLiteral("polyline"));
            xml.writeAttribute(QStringLiteral("points"), poly.join(QLatin1Char(' ')));
            xml.writeAttribute(QStringLiteral("fill"), QStringLiteral("none"));
            xml.writeAttribute(QStringLiteral("stroke"), theme.accent);
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("2.4"));
        }
        xml.writeEndElement();
        xml.writeEndDocument();
        return buffer;
    }

    // Pie & Donut
    if (spec.kind == ChartKind::Pie || spec.kind == ChartKind::Donut) {
        double total = 0.0;
        for (const auto &pt : data.points)
            total += std::max(0.0, pt.yValue);
        if (total <= 0.0) {
            writeSvgText(xml, w / 2.0, h / 2.0, trText(QStringLiteral("饼图需要正数值")),
                         theme.textMuted, 14, QStringLiteral("middle"));
            xml.writeEndElement();
            xml.writeEndDocument();
            return buffer;
        }
        const double legendW = std::min(270.0, w * 0.38);
        const double plotW = w - legendW - 40.0;
        const double plotH = h - 72.0;
        const double cx = 24.0 + plotW / 2.0;
        const double cy = 50.0 + plotH / 2.0;
        const double radius = std::max(32.0, std::min(plotW, plotH) * 0.42);
        const double innerR = spec.kind == ChartKind::Donut ? radius * 0.58 : 0.0;

        double angle = -kPi / 2.0;
        int nonZero = 0;
        for (const auto &pt : data.points) {
            if (pt.yValue > 0.0) ++nonZero;
        }
        for (int i = 0; i < int(data.points.size()); ++i) {
            const double val = std::max(0.0, data.points.at(i).yValue);
            if (val <= 0.0) continue;
            const QString color = seriesColor(theme, i);
            if (nonZero == 1) {
                xml.writeEmptyElement(QStringLiteral("circle"));
                xml.writeAttribute(QStringLiteral("cx"), QString::number(cx, 'f', 2));
                xml.writeAttribute(QStringLiteral("cy"), QString::number(cy, 'f', 2));
                xml.writeAttribute(QStringLiteral("r"), QString::number(radius, 'f', 2));
                xml.writeAttribute(QStringLiteral("fill"), color);
                break;
            }
            const double sweep = (val / total) * (2.0 * kPi);
            const double endA = angle + sweep;
            const int largeArc = sweep > kPi ? 1 : 0;
            const double x1 = cx + radius * std::cos(angle);
            const double y1 = cy + radius * std::sin(angle);
            const double x2 = cx + radius * std::cos(endA);
            const double y2 = cy + radius * std::sin(endA);
            QString d;
            if (innerR > 0.0) {
                const double ix1 = cx + innerR * std::cos(endA);
                const double iy1 = cy + innerR * std::sin(endA);
                const double ix2 = cx + innerR * std::cos(angle);
                const double iy2 = cy + innerR * std::sin(angle);
                d = QStringLiteral("M %1 %2 A %3 %3 0 %4 1 %5 %6 L %7 %8 A %9 %9 0 %4 0 %10 %11 Z")
                        .arg(QString::number(x1, 'f', 2), QString::number(y1, 'f', 2),
                             QString::number(radius, 'f', 2), QString::number(largeArc),
                             QString::number(x2, 'f', 2), QString::number(y2, 'f', 2),
                             QString::number(ix1, 'f', 2), QString::number(iy1, 'f', 2),
                             QString::number(innerR, 'f', 2),
                             QString::number(ix2, 'f', 2), QString::number(iy2, 'f', 2));
            } else {
                d = QStringLiteral("M %1 %2 L %3 %4 A %5 %5 0 %6 1 %7 %8 Z")
                        .arg(QString::number(cx, 'f', 2), QString::number(cy, 'f', 2),
                             QString::number(x1, 'f', 2), QString::number(y1, 'f', 2),
                             QString::number(radius, 'f', 2), QString::number(largeArc),
                             QString::number(x2, 'f', 2), QString::number(y2, 'f', 2));
            }
            xml.writeEmptyElement(QStringLiteral("path"));
            xml.writeAttribute(QStringLiteral("d"), d);
            xml.writeAttribute(QStringLiteral("fill"), color);
            xml.writeAttribute(QStringLiteral("stroke"), theme.bgSurface);
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.8"));
            angle = endA;
        }
        if (innerR > 0.0) {
            xml.writeEmptyElement(QStringLiteral("circle"));
            xml.writeAttribute(QStringLiteral("cx"), QString::number(cx, 'f', 2));
            xml.writeAttribute(QStringLiteral("cy"), QString::number(cy, 'f', 2));
            xml.writeAttribute(QStringLiteral("r"), QString::number(innerR - 0.5, 'f', 2));
            xml.writeAttribute(QStringLiteral("fill"), theme.bgSurface);
            writeSvgText(xml, cx, cy - 6.0, trText(QStringLiteral("总计")),
                         theme.textMuted, 11, QStringLiteral("middle"));
            writeSvgText(xml, cx, cy + 16.0, fmtSvg(total, spec.numberFormat),
                         theme.textPrimary, 17, QStringLiteral("middle"), QStringLiteral("700"));
        }

        const double lx = w - legendW - 12.0;
        double ly = 64.0;
        const int maxItems = std::min<int>(int(data.points.size()), std::max(1, (h - 86) / 24));
        for (int i = 0; i < maxItems; ++i) {
            const auto &pt = data.points.at(i);
            const double pct = std::max(0.0, pt.yValue) * 100.0 / total;
            writeSvgRect(xml, lx, ly - 9.0, 10.0, 10.0, seriesColor(theme, i), 3.0);
            const QString txt = QStringLiteral("%1 · %2 (%3%)")
                                    .arg(elideSvgText(pt.label, 14),
                                         fmtSvg(pt.yValue, spec.numberFormat),
                                         QString::number(pct, 'f', 1));
            writeSvgText(xml, lx + 16.0, ly, txt, theme.textSecondary, 11);
            ly += 24.0;
        }
        xml.writeEndElement();
        xml.writeEndDocument();
        return buffer;
    }

    // Horizontal Bar
    if (spec.kind == ChartKind::HorizontalBar) {
        int maxLabelChars = 6;
        for (const auto &pt : data.points)
            maxLabelChars = std::max(maxLabelChars, std::min(20, int(pt.label.size())));
        const double padLeft = std::clamp(26.0 + maxLabelChars * 8.5, 92.0, 190.0);
        const double padRight = 84.0;
        const double padTop = 50.0;
        const double padBottom = 34.0;
        const double plotW = std::max(80.0, w - padLeft - padRight);
        const double plotH = std::max(60.0, h - padTop - padBottom);
        const AxisRange xRange = computeAxis(data.minY, data.maxY, true, 0.1);
        const double xSpan = std::max(1e-9, xRange.maxVal - xRange.minVal);
        const auto xToPx = [&](double v) { return padLeft + ((v - xRange.minVal) / xSpan) * plotW; };
        const double zeroX = std::clamp(xToPx(0.0), padLeft, padLeft + plotW);

        if (spec.showGrid) {
            for (int t = 0; t <= xRange.ticks; ++t) {
                const double frac = double(t) / xRange.ticks;
                const double px = padLeft + frac * plotW;
                writeSvgLine(xml, px, padTop, px, padTop + plotH, theme.grid, 1.0,
                             t == 0 ? QString() : QStringLiteral("3,3"));
                writeSvgText(xml, px, padTop + plotH + 18.0,
                             fmtSvg(xRange.minVal + frac * xSpan, spec.numberFormat),
                             theme.textMuted, 10, QStringLiteral("middle"));
            }
        }

        const int n = int(data.points.size());
        const double slotH = plotH / std::max(1, n);
        const double barH = std::max(4.0, std::min(26.0, slotH * 0.62));
        for (int i = 0; i < n; ++i) {
            const auto &pt = data.points.at(i);
            const double cy = padTop + (i + 0.5) * slotH;
            const double px = xToPx(pt.yValue);
            writeSvgRect(xml, padLeft, cy - barH / 2.0, plotW, barH, theme.bgSubtle, 3.0);
            writeSvgRect(xml, std::min(zeroX, px), cy - barH / 2.0, std::max(2.0, std::abs(px - zeroX)),
                         barH, pt.yValue < 0.0 ? theme.danger : seriesColor(theme, 0), 3.0);
            writeSvgText(xml, padLeft - 10.0, cy + 4.0, elideSvgText(pt.label, 18),
                         theme.textSecondary, 11, QStringLiteral("end"));
            if (spec.showDataLabels) {
                writeSvgText(xml, std::max(zeroX, px) + 8.0, cy + 4.0,
                             fmtSvg(pt.yValue, spec.numberFormat), theme.textPrimary, 11);
            }
        }
        xml.writeEndElement();
        xml.writeEndDocument();
        return buffer;
    }

    // Vertical Cartesian charts (Bar, StackedBar, Line, Area, Scatter, Combo)
    const double padLeft = 82.0;
    const double padRight = data.hasSecondaryAxis ? 74.0 : 32.0;
    const double padTop = 58.0;
    const double padBottom = 60.0;
    const double plotW = std::max(80.0, w - padLeft - padRight);
    const double plotH = std::max(60.0, h - padTop - padBottom);
    const double plotRight = padLeft + plotW;
    const double plotBottom = padTop + plotH;

    double maxStack = data.maxY;
    double minStack = data.minY;
    if (spec.kind == ChartKind::StackedBar && !data.series.isEmpty()) {
        maxStack = 0.0;
        minStack = 0.0;
        for (int i = 0; i < int(data.points.size()); ++i) {
            double posSum = 0.0;
            double negSum = 0.0;
            for (const auto &s : data.series) {
                if (s.secondaryAxis) continue;
                const double v = i < int(s.values.size()) ? s.values.at(i) : 0.0;
                if (v >= 0.0) posSum += v;
                else negSum += v;
            }
            maxStack = std::max(maxStack, posSum);
            minStack = std::min(minStack, negSum);
        }
    }

    const bool anchorZero = (spec.kind == ChartKind::Bar || spec.kind == ChartKind::StackedBar ||
                             spec.kind == ChartKind::Area || spec.kind == ChartKind::Combo);
    const AxisRange yRange = computeAxis(minStack, maxStack, anchorZero, 0.14);
    const double ySpan = std::max(1e-9, yRange.maxVal - yRange.minVal);
    const auto yToPx = [&](double y) { return plotBottom - ((y - yRange.minVal) / ySpan) * plotH; };

    for (int t = 0; t <= yRange.ticks; ++t) {
        const double frac = double(t) / yRange.ticks;
        const double py = plotBottom - frac * plotH;
        if (spec.showGrid || t == 0) {
            writeSvgLine(xml, padLeft, py, plotRight, py, t == 0 ? theme.border : theme.grid, 1.0,
                         t == 0 ? QString() : QStringLiteral("3,3"));
        }
        writeSvgText(xml, padLeft - 8.0, py + 4.0,
                     fmtSvg(yRange.minVal + frac * ySpan, spec.numberFormat),
                     theme.textMuted, 11, QStringLiteral("end"));
    }

    const int n = int(data.points.size());
    const double slotW = plotW / std::max(1, n);
    const int labelStep = std::max(1, int(std::ceil(double(n) / 12.0)));

    if (spec.kind == ChartKind::StackedBar && !data.series.isEmpty()) {
        const double barW = std::max(6.0, std::min(52.0, slotW * 0.62));
        for (int i = 0; i < n; ++i) {
            const double cx = padLeft + (i + 0.5) * slotW;
            double posAcc = 0.0;
            for (int si = 0; si < int(data.series.size()); ++si) {
                const auto &s = data.series.at(si);
                const double v = i < int(s.values.size()) ? std::max(0.0, s.values.at(i)) : 0.0;
                if (v <= 0.0) continue;
                const double y0 = yToPx(posAcc);
                posAcc += v;
                const double y1 = yToPx(posAcc);
                writeSvgRect(xml, cx - barW / 2.0, y1, barW, std::max(1.0, y0 - y1),
                             seriesColor(theme, si), 2.0, theme.bgSurface);
            }
            if (i % labelStep == 0) {
                writeSvgText(xml, cx, plotBottom + 18.0, elideSvgText(data.points.at(i).label, 12),
                             theme.textSecondary, 11, QStringLiteral("middle"));
            }
        }
    } else if (spec.kind == ChartKind::Bar || spec.kind == ChartKind::Combo) {
        const double barW = std::max(6.0, std::min(52.0, slotW * 0.6));
        const double baseY = std::clamp(yToPx(0.0), padTop, plotBottom);
        for (int i = 0; i < n; ++i) {
            const auto &pt = data.points.at(i);
            const double cx = padLeft + (i + 0.5) * slotW;
            const double py = yToPx(pt.yValue);
            writeSvgRect(xml, cx - barW / 2.0, std::min(baseY, py), barW,
                         std::max(2.0, std::abs(baseY - py)), seriesColor(theme, 0), 3.0);
            if (spec.showDataLabels && n <= 20 && slotW >= 36.0) {
                const double ly = pt.yValue >= 0.0 ? std::min(baseY, py) - 6.0 : std::max(baseY, py) + 14.0;
                writeSvgText(xml, cx, ly, fmtSvg(pt.yValue, spec.numberFormat),
                             theme.textSecondary, 10, QStringLiteral("middle"));
            }
            if (i % labelStep == 0) {
                writeSvgText(xml, cx, plotBottom + 18.0, elideSvgText(pt.label, 12),
                             theme.textSecondary, 11, QStringLiteral("middle"));
            }
        }
        if (spec.kind == ChartKind::Combo && data.hasSecondaryAxis && data.series.size() >= 2) {
            const auto &s2 = data.series.at(1);
            const AxisRange y2Range = computeAxis(data.minY2, data.maxY2, false, 0.14);
            const double y2Span = std::max(1e-9, y2Range.maxVal - y2Range.minVal);
            QStringList poly;
            for (int i = 0; i < n; ++i) {
                const double cx = padLeft + (i + 0.5) * slotW;
                const double v = i < int(s2.values.size()) ? s2.values.at(i) : 0.0;
                const double py = plotBottom - ((v - y2Range.minVal) / y2Span) * plotH;
                poly.push_back(QStringLiteral("%1,%2").arg(QString::number(cx, 'f', 2),
                                                           QString::number(py, 'f', 2)));
            }
            xml.writeEmptyElement(QStringLiteral("polyline"));
            xml.writeAttribute(QStringLiteral("points"), poly.join(QLatin1Char(' ')));
            xml.writeAttribute(QStringLiteral("fill"), QStringLiteral("none"));
            xml.writeAttribute(QStringLiteral("stroke"), seriesColor(theme, 2));
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("2.4"));
            for (int t = 0; t <= y2Range.ticks; ++t) {
                const double frac = double(t) / y2Range.ticks;
                const double py = plotBottom - frac * plotH;
                writeSvgText(xml, plotRight + 8.0, py + 4.0,
                             fmtSvg(y2Range.minVal + frac * y2Span, spec.numberFormat),
                             seriesColor(theme, 2), 10);
            }
        }
    } else if (spec.kind == ChartKind::Scatter) {
        double minX = 0.0, maxX = std::max(1, n - 1);
        bool allNum = true;
        for (const auto &pt : data.points) {
            if (!pt.numericX) { allNum = false; break; }
        }
        if (allNum) {
            minX = maxX = data.points.first().xValue;
            for (const auto &pt : data.points) {
                minX = std::min(minX, pt.xValue);
                maxX = std::max(maxX, pt.xValue);
            }
            if (minX == maxX) { minX -= 1.0; maxX += 1.0; }
        }
        const double xSpan = std::max(1e-9, maxX - minX);
        for (int i = 0; i < n; ++i) {
            const double xv = allNum ? data.points.at(i).xValue : double(i);
            const double px = padLeft + ((xv - minX) / xSpan) * plotW;
            const double py = yToPx(data.points.at(i).yValue);
            xml.writeEmptyElement(QStringLiteral("circle"));
            xml.writeAttribute(QStringLiteral("cx"), QString::number(px, 'f', 2));
            xml.writeAttribute(QStringLiteral("cy"), QString::number(py, 'f', 2));
            xml.writeAttribute(QStringLiteral("r"), QStringLiteral("5"));
            xml.writeAttribute(QStringLiteral("fill"), seriesColor(theme, 0));
            xml.writeAttribute(QStringLiteral("fill-opacity"), QStringLiteral("0.85"));
            xml.writeAttribute(QStringLiteral("stroke"), theme.bgSurface);
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.5"));
        }
    } else {
        // Line or Area
        QStringList poly;
        QVector<QPair<double, double>> coords;
        for (int i = 0; i < n; ++i) {
            const double px = n == 1 ? padLeft + plotW / 2.0 : padLeft + (double(i) / double(n - 1)) * plotW;
            const double py = yToPx(data.points.at(i).yValue);
            coords.push_back({px, py});
            poly.push_back(QStringLiteral("%1,%2").arg(QString::number(px, 'f', 2),
                                                       QString::number(py, 'f', 2)));
        }
        if (spec.kind == ChartKind::Area && n >= 2) {
            const double baseY = std::clamp(yToPx(0.0), padTop, plotBottom);
            QStringList area = poly;
            area.push_back(QStringLiteral("%1,%2").arg(QString::number(coords.last().first, 'f', 2),
                                                       QString::number(baseY, 'f', 2)));
            area.push_back(QStringLiteral("%1,%2").arg(QString::number(coords.first().first, 'f', 2),
                                                       QString::number(baseY, 'f', 2)));
            xml.writeEmptyElement(QStringLiteral("polygon"));
            xml.writeAttribute(QStringLiteral("points"), area.join(QLatin1Char(' ')));
            xml.writeAttribute(QStringLiteral("fill"), seriesColor(theme, 0));
            xml.writeAttribute(QStringLiteral("fill-opacity"), QStringLiteral("0.18"));
        }
        if (n >= 2) {
            xml.writeEmptyElement(QStringLiteral("polyline"));
            xml.writeAttribute(QStringLiteral("points"), poly.join(QLatin1Char(' ')));
            xml.writeAttribute(QStringLiteral("fill"), QStringLiteral("none"));
            xml.writeAttribute(QStringLiteral("stroke"), seriesColor(theme, 0));
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("2.4"));
        }
        for (int i = 0; i < n; ++i) {
            xml.writeEmptyElement(QStringLiteral("circle"));
            xml.writeAttribute(QStringLiteral("cx"), QString::number(coords.at(i).first, 'f', 2));
            xml.writeAttribute(QStringLiteral("cy"), QString::number(coords.at(i).second, 'f', 2));
            xml.writeAttribute(QStringLiteral("r"), QStringLiteral("3.6"));
            xml.writeAttribute(QStringLiteral("fill"), theme.bgSurface);
            xml.writeAttribute(QStringLiteral("stroke"), seriesColor(theme, 0));
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("2"));
            if (i % labelStep == 0) {
                writeSvgText(xml, coords.at(i).first, plotBottom + 18.0,
                             elideSvgText(data.points.at(i).label, 12),
                             theme.textSecondary, 11, QStringLiteral("middle"));
            }
        }
    }

    if (!data.xLabel.isEmpty()) {
        writeSvgText(xml, padLeft + plotW / 2.0, h - 14.0, elideSvgText(data.xLabel, 36),
                     theme.textMuted, 11, QStringLiteral("middle"), QStringLiteral("600"));
    }

    xml.writeEndElement();
    xml.writeEndDocument();
    return buffer;
}

} // namespace quesail
