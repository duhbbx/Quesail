// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "chart_painter.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QFont>
#include <QFontMetrics>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

namespace quesail::ui {
namespace {

constexpr double kPi = 3.14159265358979323846;

bool preferZhUnits() {
    const auto lang = quesail::currentUiLanguage();
    return lang == quesail::UiLanguage::ZhCn || lang == quesail::UiLanguage::ZhTw;
}

QString fmtVal(double v, ChartNumberFormat fmt) {
    return quesail::formatChartNumber(v, fmt, preferZhUnits());
}

QString fmtExact(double v, ChartNumberFormat fmt) {
    return quesail::formatChartExact(v, fmt);
}

QColor withAlpha(const QColor &c, int alpha) {
    QColor out = c;
    out.setAlpha(std::clamp(alpha, 0, 255));
    return out;
}

QColor harmonizeSeriesColor(const QColor &base, bool isDark, double hueShift, double satFloor, double lightTarget) {
    float h = 0.0f, s = 0.0f, l = 0.0f, a = 1.0f;
    base.getHslF(&h, &s, &l, &a);
    if (h < 0.0f)
        h = 0.58f;
    double nh = std::fmod(double(h) + hueShift + 1.0, 1.0);
    double ns = std::clamp(std::max(double(s), satFloor), 0.42, isDark ? 0.78 : 0.74);
    double nl = isDark ? std::clamp(lightTarget + 0.14, 0.56, 0.72)
                       : std::clamp(lightTarget, 0.36, 0.52);
    return QColor::fromHslF(float(nh), float(ns), float(nl), 1.0f);
}

struct AxisBounds {
    double minVal = 0.0;
    double maxVal = 1.0;
    int ticks = 5;
};

AxisBounds computeAxisBounds(double lo, double hi, bool anchorZero, double headroom = 0.14) {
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

QPainterPath buildSmoothPath(const QVector<QPointF> &pts, bool smooth) {
    QPainterPath path;
    if (pts.isEmpty())
        return path;
    path.moveTo(pts.first());
    const int n = int(pts.size());
    if (!smooth || n < 3) {
        for (int i = 1; i < n; ++i)
            path.lineTo(pts.at(i));
        return path;
    }
    for (int i = 0; i < n - 1; ++i) {
        const QPointF p0 = pts.at(std::max(0, i - 1));
        const QPointF p1 = pts.at(i);
        const QPointF p2 = pts.at(i + 1);
        const QPointF p3 = pts.at(std::min(n - 1, i + 2));
        const QPointF c1(p1.x() + (p2.x() - p0.x()) / 6.0,
                         p1.y() + (p2.y() - p0.y()) / 6.0);
        const QPointF c2(p2.x() - (p3.x() - p1.x()) / 6.0,
                         p2.y() - (p3.y() - p1.y()) / 6.0);
        path.cubicTo(c1, c2, p2);
    }
    return path;
}

void drawTooltipCard(QPainter &painter, const QRectF &bounds,
                     const ChartHitTarget &target, const ChartThemeColors &theme) {
    if (target.tooltipTitle.isEmpty() && target.tooltipRows.isEmpty())
        return;

    painter.save();
    QFont titleFont = adjustedFont(painter.font(), -0.5, 9.5);
    titleFont.setWeight(QFont::DemiBold);
    QFont rowFont = adjustedFont(painter.font(), -1.0, 9.0);
    QFont valFont = rowFont;
    valFont.setWeight(QFont::DemiBold);

    const QFontMetrics titleFm(titleFont);
    const QFontMetrics rowFm(rowFont);
    const QFontMetrics valFm(valFont);

    const double padX = 12.0;
    const double padY = 9.0;
    double contentW = titleFm.horizontalAdvance(target.tooltipTitle);
    double contentH = target.tooltipTitle.isEmpty() ? 0.0 : titleFm.height() + 5.0;

    for (const auto &r : target.tooltipRows) {
        const double w = 14.0 + rowFm.horizontalAdvance(r.name) + 18.0 +
                         valFm.horizontalAdvance(r.valueText) +
                         (r.extraText.isEmpty() ? 0.0 : 8.0 + rowFm.horizontalAdvance(r.extraText));
        contentW = std::max(contentW, w);
        contentH += std::max(rowFm.height(), 16) + 3.0;
    }

    const double cardW = std::min(std::max(140.0, contentW + padX * 2.0), std::max(160.0, bounds.width() - 24.0));
    const double cardH = contentH + padY * 2.0 - 2.0;

    double tx = target.anchorPos.x() + 14.0;
    double ty = target.anchorPos.y() - cardH * 0.5;
    if (tx + cardW > bounds.right() - 8.0)
        tx = target.anchorPos.x() - cardW - 14.0;
    tx = std::clamp(tx, bounds.left() + 8.0, std::max(bounds.left() + 8.0, bounds.right() - cardW - 8.0));
    ty = std::clamp(ty, bounds.top() + 8.0, std::max(bounds.top() + 8.0, bounds.bottom() - cardH - 8.0));

    const QRectF cardRect(tx, ty, cardW, cardH);

    // Soft layered drop shadow derived from theme shadow token
    painter.setPen(Qt::NoPen);
    painter.setBrush(withAlpha(theme.shadow, theme.isDark ? 90 : 28));
    painter.drawRoundedRect(cardRect.translated(0.0, 4.0).adjusted(-1.0, 0.0, 1.0, 1.0), 9.0, 9.0);
    painter.setBrush(withAlpha(theme.shadow, theme.isDark ? 55 : 16));
    painter.drawRoundedRect(cardRect.translated(0.0, 1.5), 8.0, 8.0);

    painter.setPen(QPen(theme.tooltipBorder, 1.0));
    painter.setBrush(theme.tooltipBg);
    painter.drawRoundedRect(cardRect, 8.0, 8.0);

    double cy = cardRect.top() + padY;
    if (!target.tooltipTitle.isEmpty()) {
        painter.setFont(titleFont);
        painter.setPen(theme.textPrimary);
        const QString elided = titleFm.elidedText(target.tooltipTitle, Qt::ElideRight, int(cardW - padX * 2.0));
        painter.drawText(QRectF(cardRect.left() + padX, cy, cardW - padX * 2.0, titleFm.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, elided);
        cy += titleFm.height() + 5.0;
    }

    const int rowH = std::max(rowFm.height(), 16);
    for (const auto &r : target.tooltipRows) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(r.color);
        painter.drawEllipse(QPointF(cardRect.left() + padX + 4.0, cy + rowH * 0.5), 3.8, 3.8);

        painter.setFont(rowFont);
        painter.setPen(theme.textSecondary);
        const double rightArea = valFm.horizontalAdvance(r.valueText) +
                                 (r.extraText.isEmpty() ? 0.0 : 8.0 + rowFm.horizontalAdvance(r.extraText));
        const double nameW = std::max(24.0, cardW - padX * 2.0 - 14.0 - rightArea - 8.0);
        const QString nameElided = rowFm.elidedText(r.name, Qt::ElideRight, int(nameW));
        painter.drawText(QRectF(cardRect.left() + padX + 13.0, cy, nameW, rowH),
                         Qt::AlignLeft | Qt::AlignVCenter, nameElided);

        double rx = cardRect.right() - padX;
        if (!r.extraText.isEmpty()) {
            const double ew = rowFm.horizontalAdvance(r.extraText);
            painter.setPen(theme.textMuted);
            painter.drawText(QRectF(rx - ew, cy, ew, rowH), Qt::AlignRight | Qt::AlignVCenter, r.extraText);
            rx -= ew + 8.0;
        }
        const double vw = valFm.horizontalAdvance(r.valueText);
        painter.setFont(valFont);
        painter.setPen(theme.textPrimary);
        painter.drawText(QRectF(rx - vw, cy, vw, rowH), Qt::AlignRight | Qt::AlignVCenter, r.valueText);
        cy += rowH + 3.0;
    }
    painter.restore();
}

void drawHeaderAndLegend(QPainter &painter, const QRectF &bounds,
                         const ChartSeriesData &data, const ChartSpec &spec,
                         const ChartThemeColors &theme, const QStringList &legendNames,
                         const QVector<QColor> &legendColors,
                         ChartPaintState *state, double &outTopOffset) {
    QFont titleFont = adjustedFont(painter.font(), 1.5, 10.5);
    titleFont.setWeight(QFont::DemiBold);
    QFont metaFont = adjustedFont(painter.font(), -1.2, 8.8);

    const QString titleText = data.title.isEmpty() ? spec.title : data.title;
    const double padX = 20.0;
    double y = bounds.top() + 12.0;

    if (!titleText.isEmpty()) {
        painter.setFont(titleFont);
        painter.setPen(theme.textPrimary);
        const double badgeReserve = data.truncated ? 150.0 : 12.0;
        const QRectF titleRect(bounds.left() + padX, y,
                               std::max(80.0, bounds.width() - padX * 2.0 - badgeReserve), 22.0);
        const QString elided = painter.fontMetrics().elidedText(titleText, Qt::ElideRight, int(titleRect.width()));
        painter.drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, elided);
    }

    if (data.truncated) {
        painter.setFont(metaFont);
        const QString note = data.otherCount > 0
                                 ? quesail::trText(QStringLiteral("Top-N · 其余 %1 项已合并")).arg(data.otherCount)
                                 : quesail::trText(QStringLiteral("已按 Top-N 截断"));
        const int pillW = painter.fontMetrics().horizontalAdvance(note) + 16;
        const QRectF pillRect(bounds.right() - padX - pillW, y + 1.0, pillW, 20.0);
        painter.setPen(QPen(theme.border, 1.0));
        painter.setBrush(theme.bgSubtle);
        painter.drawRoundedRect(pillRect, 10.0, 10.0);
        painter.setPen(theme.textMuted);
        painter.drawText(pillRect, Qt::AlignCenter, note);
    }

    y += titleText.isEmpty() ? 0.0 : 24.0;

    if (!legendNames.isEmpty() && bounds.width() >= 220.0) {
        painter.setFont(metaFont);
        const QFontMetrics fm(metaFont);
        double lx = bounds.left() + padX;
        const double maxRight = bounds.right() - padX;
        for (int i = 0; i < int(legendNames.size()); ++i) {
            const bool hidden = state && state->hiddenSeries.contains(i);
            const QString label = fm.elidedText(legendNames.at(i), Qt::ElideRight, 130);
            const double itemW = 16.0 + fm.horizontalAdvance(label) + 12.0;
            if (lx + itemW > maxRight && lx > bounds.left() + padX)
                break;

            const QRectF hitRect(lx - 2.0, y, itemW - 4.0, 18.0);
            const QColor dot = legendColors.at(i % int(legendColors.size()));
            painter.setPen(Qt::NoPen);
            painter.setBrush(hidden ? withAlpha(theme.textMuted, 110) : dot);
            painter.drawRoundedRect(QRectF(lx, y + 4.0, 10.0, 10.0), 3.0, 3.0);

            QFont drawFont = metaFont;
            if (hidden)
                drawFont.setStrikeOut(true);
            painter.setFont(drawFont);
            painter.setPen(hidden ? theme.textMuted : theme.textSecondary);
            painter.drawText(QRectF(lx + 15.0, y, itemW - 18.0, 18.0),
                             Qt::AlignLeft | Qt::AlignVCenter, label);

            if (state)
                state->legendHits.push_back({i, hitRect});
            lx += itemW;
        }
        y += 22.0;
    }

    outTopOffset = y + 6.0;
}

} // namespace

ChartThemeColors buildActiveChartTheme() {
    const auto &spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;

    ChartThemeColors t;
    t.isDark = spec.isDark;
    t.bgSurface = QColor(c.bgSurface);
    t.bgSubtle = QColor(c.bgSubtle);
    t.bgHover = QColor(c.bgHover);
    t.border = QColor(c.border);
    t.grid = withAlpha(QColor(c.border), spec.isDark ? 115 : 150);
    t.textPrimary = QColor(c.textPrimary);
    t.textSecondary = QColor(c.textSecondary);
    t.textMuted = QColor(c.textMuted);
    t.accent = QColor(c.accent);
    t.success = QColor(c.success);
    t.warning = QColor(c.warning);
    t.danger = QColor(c.danger);
    t.tooltipBg = QColor(c.menuPopupBg.isEmpty() ? c.bgSurface : c.menuPopupBg);
    t.tooltipBorder = QColor(c.border);
    t.shadow = QColor(c.textPrimary);

    // Build an 8-color perceptual palette strictly from active theme tokens.
    const QColor tealSeed = QColor(e.stringLiteral);
    const QColor purpleSeed = QColor(e.keyword);
    t.seriesPalette = {
        harmonizeSeriesColor(t.accent, t.isDark, 0.0, 0.58, 0.48),
        harmonizeSeriesColor(tealSeed, t.isDark, 0.08, 0.52, 0.41),
        harmonizeSeriesColor(t.warning, t.isDark, 0.0, 0.62, 0.47),
        harmonizeSeriesColor(purpleSeed, t.isDark, 0.04, 0.52, 0.50),
        harmonizeSeriesColor(t.danger, t.isDark, 0.0, 0.58, 0.50),
        harmonizeSeriesColor(t.success, t.isDark, 0.0, 0.54, 0.40),
        harmonizeSeriesColor(t.accent, t.isDark, -0.09, 0.55, 0.45),
        harmonizeSeriesColor(t.warning, t.isDark, 0.17, 0.48, 0.42),
    };
    return t;
}

ChartRenderTheme toCoreChartRenderTheme(const ChartThemeColors &theme) {
    ChartRenderTheme out;
    out.bgSurface = theme.bgSurface.name();
    out.bgSubtle = theme.bgSubtle.name();
    out.border = theme.border.name();
    out.grid = theme.grid.name();
    out.textPrimary = theme.textPrimary.name();
    out.textSecondary = theme.textSecondary.name();
    out.textMuted = theme.textMuted.name();
    out.accent = theme.accent.name();
    out.success = theme.success.name();
    out.danger = theme.danger.name();
    for (const auto &c : theme.seriesPalette)
        out.seriesPalette.push_back(c.name());
    return out;
}

void paintRichChart(QPainter &painter,
                    const QRectF &bounds,
                    const ChartSeriesData &data,
                    const ChartSpec &spec,
                    const ChartThemeColors &theme,
                    ChartPaintState *state) {
    if (state) {
        state->hitTargets.clear();
        state->legendHits.clear();
    }

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.fillRect(bounds, theme.bgSurface);

    if (data.points.isEmpty()) {
        QFont emptyFont = adjustedFont(painter.font(), 0.5, 10.0);
        painter.setFont(emptyFont);
        painter.setPen(theme.textMuted);
        painter.drawText(bounds, Qt::AlignCenter,
                         quesail::trText(QStringLiteral("暂无可绘制数据，请调整列映射或聚合方式")));
        painter.restore();
        return;
    }

    QFont axisFont = adjustedFont(painter.font(), -1.0, 9.0);
    const auto &pal = theme.seriesPalette;
    const int hovered = state ? state->hoveredIndex : -1;

    // ─── KPI HERO CARD ──────────────────────────────────────────────
    if (spec.kind == ChartKind::Kpi) {
        const double pad = 22.0;
        const double heroVal = data.points.last().yValue;
        const QString metricTitle = !spec.title.isEmpty() ? spec.title
                                  : (!data.yLabel.isEmpty() ? data.yLabel : data.title);

        QFont labelFont = adjustedFont(painter.font(), 0.0, 10.0);
        labelFont.setWeight(QFont::DemiBold);
        painter.setFont(labelFont);
        painter.setPen(theme.textSecondary);
        const QString titleElided = painter.fontMetrics().elidedText(metricTitle, Qt::ElideRight,
                                                                     int(bounds.width() - pad * 2.0 - 96.0));
        painter.drawText(QRectF(bounds.left() + pad, bounds.top() + 18.0, bounds.width() - pad * 2.0 - 96.0, 22.0),
                         Qt::AlignLeft | Qt::AlignVCenter, titleElided);

        // Trend pill vs previous point
        if (int(data.points.size()) >= 2) {
            const double prev = data.points.at(int(data.points.size()) - 2).yValue;
            if (std::abs(prev) > 1e-9) {
                const double pct = ((heroVal - prev) / std::abs(prev)) * 100.0;
                const bool up = pct >= 0.0;
                const QColor tone = up ? theme.success : theme.danger;
                const QString deltaTxt = QStringLiteral("%1 %2%")
                                             .arg(up ? QString::fromUtf8("▲") : QString::fromUtf8("▼"))
                                             .arg(QString::number(std::abs(pct), 'f', 1));
                QFont pillFont = adjustedFont(painter.font(), -1.0, 9.0);
                pillFont.setWeight(QFont::DemiBold);
                painter.setFont(pillFont);
                const int pw = painter.fontMetrics().horizontalAdvance(deltaTxt) + 18;
                const QRectF pillRect(bounds.right() - pad - pw, bounds.top() + 18.0, pw, 22.0);
                painter.setPen(Qt::NoPen);
                painter.setBrush(withAlpha(tone, theme.isDark ? 48 : 28));
                painter.drawRoundedRect(pillRect, 11.0, 11.0);
                painter.setPen(tone);
                painter.drawText(pillRect, Qt::AlignCenter, deltaTxt);
            }
        }

        // Hero value
        const double heroPx = std::clamp(bounds.height() * 0.21, 24.0, 44.0);
        QFont heroFont = painter.font();
        heroFont.setPixelSize(int(heroPx));
        heroFont.setWeight(QFont::Bold);
        painter.setFont(heroFont);
        painter.setPen(theme.textPrimary);
        const QString heroText = fmtVal(heroVal, spec.numberFormat);
        const double heroTop = bounds.top() + 44.0;
        painter.drawText(QRectF(bounds.left() + pad, heroTop, bounds.width() - pad * 2.0, heroPx + 8.0),
                         Qt::AlignLeft | Qt::AlignVCenter, heroText);

        painter.setFont(axisFont);
        painter.setPen(theme.textMuted);
        painter.drawText(QRectF(bounds.left() + pad, heroTop + heroPx + 6.0, bounds.width() - pad * 2.0, 18.0),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         QStringLiteral("%1 · %2").arg(data.points.last().label, fmtExact(heroVal, spec.numberFormat)));

        // Sparkline
        const int n = int(data.points.size());
        const double statsH = bounds.height() >= 190.0 ? 34.0 : 0.0;
        const double spTop = heroTop + heroPx + 30.0;
        const double spBottom = bounds.bottom() - statsH - 12.0;
        if (n >= 2 && spBottom - spTop >= 20.0) {
            const double ySpan = std::max(1e-9, data.maxY - data.minY);
            QVector<QPointF> coords;
            coords.reserve(n);
            for (int i = 0; i < n; ++i) {
                const double px = bounds.left() + pad + (double(i) / double(n - 1)) * (bounds.width() - pad * 2.0);
                const double py = spBottom - ((data.points.at(i).yValue - data.minY) / ySpan) * (spBottom - spTop);
                coords.push_back(QPointF(px, py));
            }
            const QPainterPath linePath = buildSmoothPath(coords, true);
            QPainterPath areaPath = linePath;
            areaPath.lineTo(coords.last().x(), spBottom);
            areaPath.lineTo(coords.first().x(), spBottom);
            areaPath.closeSubpath();

            QLinearGradient grad(0.0, spTop, 0.0, spBottom);
            grad.setColorAt(0.0, withAlpha(theme.accent, theme.isDark ? 95 : 58));
            grad.setColorAt(1.0, withAlpha(theme.accent, 4));
            painter.setPen(Qt::NoPen);
            painter.setBrush(grad);
            painter.drawPath(areaPath);

            painter.setPen(QPen(theme.accent, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(linePath);

            painter.setPen(QPen(theme.bgSurface, 2.0));
            painter.setBrush(theme.accent);
            painter.drawEllipse(coords.last(), 4.5, 4.5);
        }

        // 4-stat micro bar
        if (statsH > 0.0 && bounds.width() >= 220.0) {
            const double barY = bounds.bottom() - statsH;
            painter.setPen(QPen(theme.border, 1.0));
            painter.drawLine(QPointF(bounds.left() + pad, barY), QPointF(bounds.right() - pad, barY));
            struct StatItem { QString label; double value; };
            const QVector<StatItem> stats = {
                {quesail::trText(QStringLiteral("总计")), data.totalY},
                {quesail::trText(QStringLiteral("均值")), data.avgY},
                {quesail::trText(QStringLiteral("最大")), data.maxY},
                {quesail::trText(QStringLiteral("最小")), data.minY},
            };
            const double cellW = (bounds.width() - pad * 2.0) / 4.0;
            for (int i = 0; i < 4; ++i) {
                const double sx = bounds.left() + pad + i * cellW;
                painter.setFont(adjustedFont(painter.font(), -1.5, 8.2));
                painter.setPen(theme.textMuted);
                painter.drawText(QRectF(sx, barY + 4.0, cellW - 4.0, 12.0),
                                 Qt::AlignLeft | Qt::AlignVCenter, stats.at(i).label);
                painter.setFont(adjustedFont(painter.font(), -0.8, 9.2));
                painter.setPen(theme.textPrimary);
                painter.drawText(QRectF(sx, barY + 16.0, cellW - 4.0, 15.0),
                                 Qt::AlignLeft | Qt::AlignVCenter, fmtVal(stats.at(i).value, spec.numberFormat));
            }
        }
        painter.restore();
        return;
    }

    // ─── PIE & DONUT ────────────────────────────────────────────────
    if (spec.kind == ChartKind::Pie || spec.kind == ChartKind::Donut) {
        double topY = 0.0;
        drawHeaderAndLegend(painter, bounds, data, spec, theme, {}, {}, state, topY);

        double total = 0.0;
        for (int i = 0; i < int(data.points.size()); ++i) {
            if (state && state->hiddenSeries.contains(i))
                continue;
            total += std::max(0.0, data.points.at(i).yValue);
        }
        if (total <= 0.0) {
            painter.setFont(axisFont);
            painter.setPen(theme.textMuted);
            painter.drawText(bounds, Qt::AlignCenter, quesail::trText(QStringLiteral("饼图需要正数值")));
            painter.restore();
            return;
        }

        const double legendW = std::clamp(bounds.width() * 0.36, 150.0, 265.0);
        const QRectF pieArea(bounds.left() + 18.0, topY,
                             std::max(80.0, bounds.width() - legendW - 36.0),
                             std::max(80.0, bounds.bottom() - topY - 18.0));
        const double radius = std::max(28.0, std::min(pieArea.width(), pieArea.height()) * 0.43);
        const double innerR = spec.kind == ChartKind::Donut ? radius * 0.58 : 0.0;
        const QPointF center = pieArea.center();
        const QRectF circleRect(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0);

        double curDeg = 0.0;
        int qtAngle = 90 * 16;
        for (int i = 0; i < int(data.points.size()); ++i) {
            if (state && state->hiddenSeries.contains(i))
                continue;
            const auto &pt = data.points.at(i);
            const double val = std::max(0.0, pt.yValue);
            if (val <= 0.0)
                continue;
            const double frac = val / total;
            const double sweep = frac * 360.0;
            const int qtSpan = -static_cast<int>(std::round(sweep * 16.0));
            const QColor col = pal.at(i % int(pal.size()));

            QRectF sliceRect = circleRect;
            const double midRad = (curDeg + sweep * 0.5 - 90.0) * kPi / 180.0;
            if (i == hovered)
                sliceRect.translate(std::cos(midRad) * 7.0, std::sin(midRad) * 7.0);

            painter.setPen(QPen(theme.bgSurface, 2.0));
            painter.setBrush(i == hovered ? col.lighter(theme.isDark ? 114 : 108) : col);
            painter.drawPie(sliceRect, qtAngle, qtSpan);

            if (state) {
                ChartHitTarget hit;
                hit.pointIndex = i;
                hit.category = pt.label;
                hit.isPie = true;
                hit.center = center;
                hit.radius = radius + 8.0;
                hit.innerRadius = innerR;
                hit.startAngleDeg = curDeg;
                hit.spanAngleDeg = sweep;
                hit.anchorPos = QPointF(center.x() + std::cos(midRad) * radius * 0.72,
                                        center.y() + std::sin(midRad) * radius * 0.72);
                hit.tooltipTitle = pt.label;
                hit.tooltipRows.push_back({
                    col, data.yLabel, fmtExact(val, spec.numberFormat),
                    QStringLiteral("%1%").arg(QString::number(frac * 100.0, 'f', 1))
                });
                state->hitTargets.push_back(std::move(hit));
            }
            curDeg += sweep;
            qtAngle += qtSpan;
        }

        if (innerR > 0.0) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(theme.bgSurface);
            painter.drawEllipse(center, innerR, innerR);

            painter.setFont(adjustedFont(painter.font(), -1.2, 8.8));
            painter.setPen(theme.textMuted);
            painter.drawText(QRectF(center.x() - innerR, center.y() - 20.0, innerR * 2.0, 16.0),
                             Qt::AlignCenter, quesail::trText(QStringLiteral("总计")));
            QFont totalFont = adjustedFont(painter.font(), 3.0, 12.0);
            totalFont.setWeight(QFont::Bold);
            painter.setFont(totalFont);
            painter.setPen(theme.textPrimary);
            painter.drawText(QRectF(center.x() - innerR + 4.0, center.y() - 4.0, innerR * 2.0 - 8.0, 26.0),
                             Qt::AlignCenter, fmtVal(total, spec.numberFormat));
        }

        // Right interactive legend
        painter.setFont(axisFont);
        const double lx = bounds.right() - legendW - 10.0;
        double ly = topY + 6.0;
        const int maxItems = std::min<int>(int(data.points.size()),
                                           std::max(1, int((bounds.bottom() - topY - 16.0) / 24.0)));
        for (int i = 0; i < maxItems; ++i) {
            const auto &pt = data.points.at(i);
            const bool hidden = state && state->hiddenSeries.contains(i);
            const double pct = hidden ? 0.0 : (std::max(0.0, pt.yValue) * 100.0 / total);
            const QColor col = pal.at(i % int(pal.size()));
            const QRectF rowRect(lx - 4.0, ly - 1.0, legendW, 21.0);
            if (i == hovered) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(theme.bgHover);
                painter.drawRoundedRect(rowRect, 5.0, 5.0);
            }
            painter.setPen(Qt::NoPen);
            painter.setBrush(hidden ? withAlpha(theme.textMuted, 90) : col);
            painter.drawRoundedRect(QRectF(lx, ly + 4.0, 10.0, 10.0), 3.0, 3.0);

            const QString rightTxt = hidden ? QStringLiteral("—")
                                            : QStringLiteral("%1 (%2%)").arg(fmtVal(pt.yValue, spec.numberFormat),
                                                                             QString::number(pct, 'f', 1));
            const double rw = painter.fontMetrics().horizontalAdvance(rightTxt) + 8.0;
            QFont lf = axisFont;
            if (hidden) lf.setStrikeOut(true);
            painter.setFont(lf);
            painter.setPen(hidden ? theme.textMuted : (i == hovered ? theme.textPrimary : theme.textSecondary));
            const QString nameElided = painter.fontMetrics().elidedText(pt.label, Qt::ElideRight,
                                                                        std::max(24, int(legendW - 22.0 - rw)));
            painter.drawText(QRectF(lx + 15.0, ly, std::max(24.0, legendW - 22.0 - rw), 19.0),
                             Qt::AlignLeft | Qt::AlignVCenter, nameElided);
            painter.setFont(axisFont);
            painter.setPen(theme.textMuted);
            painter.drawText(QRectF(lx + legendW - rw, ly, rw - 2.0, 19.0),
                             Qt::AlignRight | Qt::AlignVCenter, rightTxt);
            if (state)
                state->legendHits.push_back({i, rowRect});
            ly += 24.0;
        }

        if (state && hovered >= 0) {
            for (const auto &ht : state->hitTargets) {
                if (ht.pointIndex == hovered) {
                    drawTooltipCard(painter, bounds, ht, theme);
                    break;
                }
            }
        }
        painter.restore();
        return;
    }

    // ─── HORIZONTAL BAR ─────────────────────────────────────────────
    if (spec.kind == ChartKind::HorizontalBar) {
        double topY = 0.0;
        drawHeaderAndLegend(painter, bounds, data, spec, theme, {data.yLabel}, {pal.first()}, state, topY);
        painter.setFont(axisFont);
        const QFontMetrics fm(axisFont);

        int maxLblW = 60;
        int maxValW = 54;
        for (const auto &pt : data.points) {
            maxLblW = std::max(maxLblW, fm.horizontalAdvance(pt.label));
            maxValW = std::max(maxValW, fm.horizontalAdvance(fmtVal(pt.yValue, spec.numberFormat)));
        }
        const double padLeft = std::clamp(double(maxLblW) + 28.0, 88.0, std::max(120.0, bounds.width() * 0.34));
        const double padRight = std::clamp(double(maxValW) + 28.0, 62.0, 130.0);
        const double padBottom = 30.0;
        const QRectF plot(bounds.left() + padLeft, topY + 2.0,
                          std::max(60.0, bounds.width() - padLeft - padRight),
                          std::max(50.0, bounds.bottom() - topY - padBottom - 2.0));

        const AxisBounds xRange = computeAxisBounds(data.minY, data.maxY, true, 0.08);
        const double xSpan = std::max(1e-9, xRange.maxVal - xRange.minVal);
        const auto xToPx = [&](double v) { return plot.left() + ((v - xRange.minVal) / xSpan) * plot.width(); };
        const double zeroX = std::clamp(xToPx(0.0), plot.left(), plot.right());

        for (int t = 0; t <= xRange.ticks; ++t) {
            const double frac = double(t) / xRange.ticks;
            const double px = plot.left() + frac * plot.width();
            if (spec.showGrid || t == 0) {
                QPen gp(t == 0 ? theme.border : theme.grid, 1.0);
                if (t > 0) gp.setStyle(Qt::DashLine);
                painter.setPen(gp);
                painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()));
            }
            const QString tickStr = fmtVal(xRange.minVal + frac * xSpan, spec.numberFormat);
            const double tw = fm.horizontalAdvance(tickStr) + 8.0;
            const double lx = std::clamp(px - tw * 0.5, bounds.left() + 4.0, bounds.right() - tw - 4.0);
            painter.setPen(theme.textMuted);
            painter.drawText(QRectF(lx, plot.bottom() + 4.0, tw, 18.0), Qt::AlignCenter, tickStr);
        }

        const int n = int(data.points.size());
        const double slotH = plot.height() / std::max(1, n);
        const double barH = std::max(4.0, std::min(28.0, slotH * 0.62));
        for (int i = 0; i < n; ++i) {
            const auto &pt = data.points.at(i);
            const double cy = plot.top() + (i + 0.5) * slotH;
            const double px = xToPx(pt.yValue);
            const QRectF rowBand(bounds.left() + 6.0, plot.top() + i * slotH, bounds.width() - 12.0, slotH);

            if (i == hovered) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(withAlpha(theme.accent, theme.isDark ? 32 : 18));
                painter.drawRoundedRect(rowBand.adjusted(0.0, 1.0, 0.0, -1.0), 4.0, 4.0);
            }

            // Subtle track behind bar
            painter.setPen(Qt::NoPen);
            painter.setBrush(withAlpha(theme.bgSubtle, theme.isDark ? 160 : 210));
            painter.drawRoundedRect(QRectF(plot.left(), cy - barH * 0.5, plot.width(), barH), 3.5, 3.5);

            const QColor baseCol = pt.yValue < 0.0 ? theme.danger : pal.first();
            const QRectF barRect(std::min(zeroX, px), cy - barH * 0.5,
                                 std::max(2.0, std::abs(px - zeroX)), barH);
            QLinearGradient g(barRect.left(), 0.0, barRect.right(), 0.0);
            g.setColorAt(0.0, withAlpha(baseCol, i == hovered ? 255 : 220));
            g.setColorAt(1.0, i == hovered ? baseCol.lighter(115) : baseCol);
            painter.setBrush(g);
            painter.drawRoundedRect(barRect, 3.5, 3.5);

            painter.setPen(i == hovered ? theme.textPrimary : theme.textSecondary);
            const QString lblElided = fm.elidedText(pt.label, Qt::ElideRight, int(padLeft - 22.0));
            painter.drawText(QRectF(bounds.left() + 10.0, cy - slotH * 0.5, padLeft - 20.0, slotH),
                             Qt::AlignRight | Qt::AlignVCenter, lblElided);

            if (spec.showDataLabels) {
                const QString valStr = fmtVal(pt.yValue, spec.numberFormat);
                painter.setPen(i == hovered ? theme.textPrimary : theme.textSecondary);
                painter.drawText(QRectF(plot.right() + 10.0, cy - slotH * 0.5, padRight - 18.0, slotH),
                                 Qt::AlignLeft | Qt::AlignVCenter, valStr);
            }

            if (state) {
                ChartHitTarget hit;
                hit.pointIndex = i;
                hit.category = pt.label;
                hit.isRect = true;
                hit.rect = rowBand;
                hit.anchorPos = QPointF(std::max(zeroX, px), cy);
                hit.tooltipTitle = pt.label;
                hit.tooltipRows.push_back({baseCol, data.yLabel, fmtExact(pt.yValue, spec.numberFormat), {}});
                state->hitTargets.push_back(std::move(hit));
            }
        }

        if (state && hovered >= 0) {
            for (const auto &ht : state->hitTargets) {
                if (ht.pointIndex == hovered) {
                    drawTooltipCard(painter, bounds, ht, theme);
                    break;
                }
            }
        }
        painter.restore();
        return;
    }

    // ─── VERTICAL CARTESIAN CHARTS (Bar, StackedBar, Line, Area, Scatter, Combo) ──
    const bool hasMultiSeries = !data.series.isEmpty() &&
                                (spec.kind == ChartKind::StackedBar || spec.kind == ChartKind::Bar ||
                                 spec.kind == ChartKind::Line || spec.kind == ChartKind::Area ||
                                 spec.kind == ChartKind::Combo);
    QStringList legendNames;
    QVector<QColor> legendColors;
    if (hasMultiSeries) {
        for (int i = 0; i < int(data.series.size()); ++i) {
            legendNames.push_back(data.series.at(i).name);
            legendColors.push_back(pal.at(i % int(pal.size())));
        }
    } else if (!data.yLabel.isEmpty()) {
        legendNames.push_back(data.yLabel);
        legendColors.push_back(pal.first());
    }

    double topY = 0.0;
    drawHeaderAndLegend(painter, bounds, data, spec, theme, legendNames, legendColors, state, topY);

    painter.setFont(axisFont);
    const QFontMetrics fm(axisFont);
    const int n = int(data.points.size());

    double lo = data.minY;
    double hi = data.maxY;
    if (hasMultiSeries && spec.kind == ChartKind::StackedBar) {
        lo = 0.0;
        hi = 0.0;
        for (int i = 0; i < n; ++i) {
            double posSum = 0.0;
            double negSum = 0.0;
            for (int si = 0; si < int(data.series.size()); ++si) {
                if (state && state->hiddenSeries.contains(si)) continue;
                const auto &s = data.series.at(si);
                if (s.secondaryAxis) continue;
                const double v = i < int(s.values.size()) ? s.values.at(i) : 0.0;
                if (v >= 0.0) posSum += v;
                else negSum += v;
            }
            hi = std::max(hi, posSum);
            lo = std::min(lo, negSum);
        }
    } else if (hasMultiSeries && spec.kind != ChartKind::Combo) {
        bool init = false;
        for (int si = 0; si < int(data.series.size()); ++si) {
            if (state && state->hiddenSeries.contains(si)) continue;
            const auto &s = data.series.at(si);
            for (double v : s.values) {
                if (!init) { lo = hi = v; init = true; }
                else { lo = std::min(lo, v); hi = std::max(hi, v); }
            }
        }
    }

    const bool anchorZero = (spec.kind == ChartKind::Bar || spec.kind == ChartKind::StackedBar ||
                             spec.kind == ChartKind::Area || spec.kind == ChartKind::Combo);
    const AxisBounds yRange = computeAxisBounds(lo, hi, anchorZero, 0.14);
    const double ySpan = std::max(1e-9, yRange.maxVal - yRange.minVal);

    int maxYTickW = 48;
    for (int t = 0; t <= yRange.ticks; ++t) {
        const double v = yRange.minVal + (double(t) / yRange.ticks) * ySpan;
        maxYTickW = std::max(maxYTickW, fm.horizontalAdvance(fmtVal(v, spec.numberFormat)) + 14);
    }

    const bool showY2 = (spec.kind == ChartKind::Combo && data.hasSecondaryAxis && int(data.series.size()) >= 2);
    const AxisBounds y2Range = showY2 ? computeAxisBounds(data.minY2, data.maxY2, false, 0.14) : AxisBounds{};
    const double y2Span = std::max(1e-9, y2Range.maxVal - y2Range.minVal);
    int maxY2TickW = 24;
    if (showY2) {
        for (int t = 0; t <= y2Range.ticks; ++t) {
            const double v = y2Range.minVal + (double(t) / y2Range.ticks) * y2Span;
            maxY2TickW = std::max(maxY2TickW, fm.horizontalAdvance(fmtVal(v, spec.numberFormat)) + 16);
        }
    }

    const double padLeft = std::clamp(double(maxYTickW) + 12.0, 56.0, std::max(110.0, std::min(180.0, bounds.width() * 0.35)));
    const double padRight = showY2 ? std::clamp(double(maxY2TickW) + 12.0, 56.0, 110.0) : 32.0;
    const double padBottom = data.xLabel.isEmpty() ? 32.0 : 48.0;
    const QRectF plot(bounds.left() + padLeft, topY + 2.0,
                      std::max(60.0, bounds.width() - padLeft - padRight),
                      std::max(50.0, bounds.bottom() - topY - padBottom - 2.0));

    const auto yToPx = [&](double y) { return plot.bottom() - ((y - yRange.minVal) / ySpan) * plot.height(); };
    const auto y2ToPx = [&](double y) { return plot.bottom() - ((y - y2Range.minVal) / y2Span) * plot.height(); };

    // Grid & Y axes
    for (int t = 0; t <= yRange.ticks; ++t) {
        const double frac = double(t) / yRange.ticks;
        const double py = plot.bottom() - frac * plot.height();
        if (spec.showGrid || t == 0) {
            QPen gp(t == 0 ? theme.border : theme.grid, 1.0);
            if (t > 0) gp.setStyle(Qt::DashLine);
            painter.setPen(gp);
            painter.drawLine(QPointF(plot.left(), py), QPointF(plot.right(), py));
        }
        painter.setPen(theme.textMuted);
        painter.drawText(QRectF(bounds.left() + 4.0, py - 9.0, padLeft - 12.0, 18.0),
                         Qt::AlignRight | Qt::AlignVCenter,
                         fmtVal(yRange.minVal + frac * ySpan, spec.numberFormat));
        if (showY2) {
            painter.setPen(pal.at(1 % int(pal.size())));
            painter.drawText(QRectF(plot.right() + 8.0, py - 9.0, padRight - 12.0, 18.0),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             fmtVal(y2Range.minVal + frac * y2Span, spec.numberFormat));
        }
    }

    painter.setPen(QPen(theme.border, 1.1));
    painter.drawLine(plot.topLeft(), plot.bottomLeft());
    painter.drawLine(plot.bottomLeft(), plot.bottomRight());

    const double slotW = plot.width() / std::max(1, n);
    const int labelStep = std::max(1, int(std::ceil(double(n) / std::max(1.0, plot.width() / 76.0))));
    const double baseY = std::clamp(yToPx(0.0), plot.top(), plot.bottom());

    auto drawXLabel = [&](int idx, double cx, double maxW) {
        if (idx % labelStep != 0)
            return;
        painter.setPen(idx == hovered ? theme.textPrimary : theme.textSecondary);
        const double labelW = std::max(46.0, maxW);
        const double minX = bounds.left() + 4.0;
        const double maxX = std::max(minX, bounds.right() - labelW - 4.0);
        const double lx = std::clamp(cx - labelW * 0.5, minX, maxX);
        const QString elided = fm.elidedText(data.points.at(idx).label, Qt::ElideRight, int(labelW));
        painter.drawText(QRectF(lx, plot.bottom() + 5.0, labelW, 18.0), Qt::AlignHCenter | Qt::AlignTop, elided);
    };

    if (spec.kind == ChartKind::StackedBar && hasMultiSeries) {
        const double barW = std::max(6.0, std::min(56.0, slotW * 0.62));
        for (int i = 0; i < n; ++i) {
            const double cx = plot.left() + (i + 0.5) * slotW;
            if (i == hovered) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(withAlpha(theme.accent, theme.isDark ? 30 : 16));
                painter.drawRect(QRectF(plot.left() + i * slotW, plot.top(), slotW, plot.height()));
            }
            double posAcc = 0.0;
            QVector<ChartTooltipRow> tipRows;
            for (int si = 0; si < int(data.series.size()); ++si) {
                if (state && state->hiddenSeries.contains(si)) continue;
                const auto &s = data.series.at(si);
                const double v = i < int(s.values.size()) ? std::max(0.0, s.values.at(i)) : 0.0;
                if (v <= 0.0) continue;
                const double y0 = yToPx(posAcc);
                posAcc += v;
                const double y1 = yToPx(posAcc);
                const QColor col = pal.at(si % int(pal.size()));
                painter.setPen(QPen(theme.bgSurface, 1.0));
                painter.setBrush(i == hovered ? col.lighter(112) : col);
                painter.drawRoundedRect(QRectF(cx - barW * 0.5, y1, barW, std::max(1.0, y0 - y1)), 2.0, 2.0);
                tipRows.push_back({col, s.name, fmtExact(v, spec.numberFormat), {}});
            }
            if (spec.showDataLabels && slotW >= 44.0 && n <= 20) {
                const double topStackY = yToPx(posAcc);
                if (topStackY - 16.0 >= plot.top() - 4.0) {
                    painter.setPen(theme.textSecondary);
                    painter.drawText(QRectF(cx - slotW * 0.5, topStackY - 17.0, slotW, 15.0),
                                     Qt::AlignCenter, fmtVal(posAcc, spec.numberFormat));
                }
            }
            drawXLabel(i, cx, slotW * labelStep - 4.0);
            if (state) {
                ChartHitTarget hit;
                hit.pointIndex = i;
                hit.category = data.points.at(i).label;
                hit.isRect = true;
                hit.rect = QRectF(plot.left() + i * slotW, plot.top(), slotW, plot.height());
                hit.anchorPos = QPointF(cx, yToPx(posAcc));
                hit.tooltipTitle = data.points.at(i).label;
                hit.tooltipRows = std::move(tipRows);
                state->hitTargets.push_back(std::move(hit));
            }
        }
    } else if (spec.kind == ChartKind::Bar || spec.kind == ChartKind::Combo) {
        const int barSeriesCount = (spec.kind == ChartKind::Bar && hasMultiSeries) ? int(data.series.size()) : 1;
        const double groupW = std::max(6.0, std::min(62.0, slotW * 0.66));
        const double barW = std::max(3.0, (groupW - (barSeriesCount - 1) * 3.0) / std::max(1, barSeriesCount));

        for (int i = 0; i < n; ++i) {
            const double cx = plot.left() + (i + 0.5) * slotW;
            if (i == hovered) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(withAlpha(theme.accent, theme.isDark ? 30 : 16));
                painter.drawRect(QRectF(plot.left() + i * slotW, plot.top(), slotW, plot.height()));
            }
            QVector<ChartTooltipRow> tipRows;
            double bestAnchorY = baseY;
            for (int si = 0; si < barSeriesCount; ++si) {
                if (state && state->hiddenSeries.contains(si)) continue;
                const double val = (hasMultiSeries && si < int(data.series.size()) && i < int(data.series.at(si).values.size()))
                                       ? data.series.at(si).values.at(i)
                                       : data.points.at(i).yValue;
                const QString sName = hasMultiSeries ? data.series.at(si).name : data.yLabel;
                const QColor col = pal.at(si % int(pal.size()));
                const double py = yToPx(val);
                const double bx = cx - groupW * 0.5 + si * (barW + 3.0);
                const QRectF barRect(bx, std::min(baseY, py), barW, std::max(2.0, std::abs(baseY - py)));
                QLinearGradient grad(0.0, barRect.top(), 0.0, barRect.bottom());
                grad.setColorAt(0.0, i == hovered ? col.lighter(115) : col);
                grad.setColorAt(1.0, withAlpha(col, theme.isDark ? 210 : 195));
                painter.setPen(Qt::NoPen);
                painter.setBrush(grad);
                painter.drawRoundedRect(barRect, 3.0, 3.0);

                if (spec.showDataLabels && barSeriesCount == 1 && slotW >= 42.0 && n <= 25) {
                    const QString lbl = fmtVal(val, spec.numberFormat);
                    if (fm.horizontalAdvance(lbl) <= slotW - 4.0) {
                        const double ly = val >= 0.0 ? barRect.top() - 17.0 : barRect.bottom() + 2.0;
                        if (ly >= plot.top() - 4.0 && ly + 15.0 <= plot.bottom() + 2.0) {
                            painter.setPen(i == hovered ? theme.textPrimary : theme.textSecondary);
                            painter.drawText(QRectF(cx - slotW * 0.5 + 2.0, ly, slotW - 4.0, 15.0),
                                             Qt::AlignCenter, lbl);
                        }
                    }
                }
                bestAnchorY = std::min(bestAnchorY, py);
                tipRows.push_back({col, sName, fmtExact(val, spec.numberFormat), {}});
            }
            if (showY2 && !(state && state->hiddenSeries.contains(1))) {
                const auto &s2 = data.series.at(1);
                const double v2 = i < int(s2.values.size()) ? s2.values.at(i) : 0.0;
                tipRows.push_back({pal.at(1 % int(pal.size())), s2.name, fmtExact(v2, spec.numberFormat), {}});
            }
            drawXLabel(i, cx, slotW * labelStep - 4.0);
            if (state) {
                ChartHitTarget hit;
                hit.pointIndex = i;
                hit.category = data.points.at(i).label;
                hit.isRect = true;
                hit.rect = QRectF(plot.left() + i * slotW, plot.top(), slotW, plot.height());
                hit.anchorPos = QPointF(cx, bestAnchorY);
                hit.tooltipTitle = data.points.at(i).label;
                hit.tooltipRows = std::move(tipRows);
                state->hitTargets.push_back(std::move(hit));
            }
        }

        if (showY2 && !(state && state->hiddenSeries.contains(1))) {
            const auto &s2 = data.series.at(1);
            const QColor col2 = pal.at(1 % int(pal.size()));
            QVector<QPointF> linePts;
            for (int i = 0; i < n; ++i) {
                const double cx = plot.left() + (i + 0.5) * slotW;
                const double v2 = i < int(s2.values.size()) ? s2.values.at(i) : 0.0;
                linePts.push_back(QPointF(cx, y2ToPx(v2)));
            }
            painter.setPen(QPen(col2, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(buildSmoothPath(linePts, spec.smoothLine));
            for (int i = 0; i < n; ++i) {
                painter.setPen(QPen(col2, i == hovered ? 2.4 : 1.8));
                painter.setBrush(i == hovered ? col2 : theme.bgSurface);
                painter.drawEllipse(linePts.at(i), i == hovered ? 5.2 : 3.6, i == hovered ? 5.2 : 3.6);
            }
        }
    } else if (spec.kind == ChartKind::Scatter) {
        bool allNum = true;
        for (const auto &pt : data.points) {
            if (!pt.numericX) { allNum = false; break; }
        }
        double minX = 0.0, maxX = std::max(1, n - 1);
        if (allNum) {
            minX = maxX = data.points.first().xValue;
            for (const auto &pt : data.points) {
                minX = std::min(minX, pt.xValue);
                maxX = std::max(maxX, pt.xValue);
            }
            if (minX == maxX) { minX -= 1.0; maxX += 1.0; }
        }
        const double xSpan = std::max(1e-9, maxX - minX);
        const QColor col = pal.first();
        for (int i = 0; i < n; ++i) {
            const auto &pt = data.points.at(i);
            const double xv = allNum ? pt.xValue : double(i);
            const double px = plot.left() + ((xv - minX) / xSpan) * plot.width();
            const double py = yToPx(pt.yValue);
            painter.setPen(QPen(theme.bgSurface, i == hovered ? 2.2 : 1.4));
            painter.setBrush(withAlpha(col, i == hovered ? 255 : 210));
            painter.drawEllipse(QPointF(px, py), i == hovered ? 7.5 : 5.2, i == hovered ? 7.5 : 5.2);
            if (state) {
                ChartHitTarget hit;
                hit.pointIndex = i;
                hit.category = pt.label;
                hit.center = QPointF(px, py);
                hit.radius = 12.0;
                hit.anchorPos = QPointF(px, py);
                hit.tooltipTitle = pt.label;
                hit.tooltipRows.push_back({col, data.yLabel, fmtExact(pt.yValue, spec.numberFormat), {}});
                state->hitTargets.push_back(std::move(hit));
            }
        }
        for (int t = 0; t <= 5; ++t) {
            const double frac = double(t) / 5.0;
            const double px = plot.left() + frac * plot.width();
            const QString lbl = allNum ? fmtVal(minX + frac * xSpan, spec.numberFormat)
                                       : data.points.at(std::clamp(int(std::round(frac * (n - 1))), 0, n - 1)).label;
            const double lx = std::clamp(px - 36.0, bounds.left() + 4.0, std::max(bounds.left() + 4.0, bounds.right() - 76.0));
            painter.setPen(theme.textSecondary);
            painter.drawText(QRectF(lx, plot.bottom() + 5.0, 72.0, 18.0), Qt::AlignHCenter | Qt::AlignTop,
                             fm.elidedText(lbl, Qt::ElideRight, 72));
        }
    } else {
        // Line & Area (single or multi-series)
        const int sCount = hasMultiSeries ? int(data.series.size()) : 1;
        QVector<QVector<QPointF>> allCoords(sCount);
        for (int si = 0; si < sCount; ++si) {
            if (state && state->hiddenSeries.contains(si)) continue;
            auto &coords = allCoords[si];
            coords.reserve(n);
            for (int i = 0; i < n; ++i) {
                const double px = n == 1 ? plot.center().x()
                                         : plot.left() + (double(i) / double(n - 1)) * plot.width();
                const double v = (hasMultiSeries && i < int(data.series.at(si).values.size()))
                                     ? data.series.at(si).values.at(i)
                                     : data.points.at(i).yValue;
                coords.push_back(QPointF(px, yToPx(v)));
            }
            const QColor col = pal.at(si % int(pal.size()));
            const QPainterPath linePath = buildSmoothPath(coords, spec.smoothLine);

            if (spec.kind == ChartKind::Area && n >= 2) {
                QPainterPath areaPath = linePath;
                areaPath.lineTo(coords.last().x(), baseY);
                areaPath.lineTo(coords.first().x(), baseY);
                areaPath.closeSubpath();
                QLinearGradient grad(0.0, plot.top(), 0.0, baseY);
                grad.setColorAt(0.0, withAlpha(col, theme.isDark ? 88 : 58));
                grad.setColorAt(1.0, withAlpha(col, 6));
                painter.setPen(Qt::NoPen);
                painter.setBrush(grad);
                painter.drawPath(areaPath);
            }
            if (n >= 2) {
                painter.setPen(QPen(col, 2.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.setBrush(Qt::NoBrush);
                painter.drawPath(linePath);
            }
        }

        // Hover crosshair guide line
        if (hovered >= 0 && hovered < n) {
            const double hx = n == 1 ? plot.center().x()
                                     : plot.left() + (double(hovered) / double(n - 1)) * plot.width();
            QPen guide(withAlpha(theme.textMuted, 130), 1.0, Qt::DashLine);
            painter.setPen(guide);
            painter.drawLine(QPointF(hx, plot.top()), QPointF(hx, plot.bottom()));
        }

        for (int i = 0; i < n; ++i) {
            const double px = n == 1 ? plot.center().x()
                                     : plot.left() + (double(i) / double(n - 1)) * plot.width();
            QVector<ChartTooltipRow> tipRows;
            double anchorY = plot.center().y();
            for (int si = 0; si < sCount; ++si) {
                if (state && state->hiddenSeries.contains(si)) continue;
                const QPointF ptPos = allCoords.at(si).at(i);
                const QColor col = pal.at(si % int(pal.size()));
                const double val = (hasMultiSeries && i < int(data.series.at(si).values.size()))
                                       ? data.series.at(si).values.at(i)
                                       : data.points.at(i).yValue;
                const QString sName = hasMultiSeries ? data.series.at(si).name : data.yLabel;
                painter.setPen(QPen(col, i == hovered ? 2.4 : 1.8));
                painter.setBrush(i == hovered ? col : theme.bgSurface);
                painter.drawEllipse(ptPos, i == hovered ? 5.2 : 3.5, i == hovered ? 5.2 : 3.5);
                if (si == 0 || tipRows.isEmpty())
                    anchorY = ptPos.y();
                tipRows.push_back({col, sName, fmtExact(val, spec.numberFormat), {}});
            }
            drawXLabel(i, px, 72.0);
            if (state) {
                ChartHitTarget hit;
                hit.pointIndex = i;
                hit.category = data.points.at(i).label;
                hit.isRect = true;
                const double half = n == 1 ? plot.width() * 0.5 : (plot.width() / double(n - 1)) * 0.5;
                hit.rect = QRectF(px - half, plot.top(), half * 2.0, plot.height());
                hit.anchorPos = QPointF(px, anchorY);
                hit.tooltipTitle = data.points.at(i).label;
                hit.tooltipRows = std::move(tipRows);
                state->hitTargets.push_back(std::move(hit));
            }
        }
    }

    if (!data.xLabel.isEmpty()) {
        painter.setPen(theme.textMuted);
        painter.drawText(QRectF(plot.left(), bounds.bottom() - 20.0, plot.width(), 16.0),
                         Qt::AlignCenter, fm.elidedText(data.xLabel, Qt::ElideRight, int(plot.width() * 0.7)));
    }

    if (state && hovered >= 0) {
        for (const auto &ht : state->hitTargets) {
            if (ht.pointIndex == hovered) {
                drawTooltipCard(painter, bounds, ht, theme);
                break;
            }
        }
    }

    painter.restore();
}

} // namespace quesail::ui
