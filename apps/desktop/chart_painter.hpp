// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/chart_model.hpp"

#include <QColor>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QVector>

class QPainter;

namespace quesail::ui {

struct ChartThemeColors {
    bool isDark = false;
    QColor bgSurface;
    QColor bgSubtle;
    QColor bgHover;
    QColor border;
    QColor grid;
    QColor textPrimary;
    QColor textSecondary;
    QColor textMuted;
    QColor accent;
    QColor success;
    QColor warning;
    QColor danger;
    QColor tooltipBg;
    QColor tooltipBorder;
    QColor shadow;
    QVector<QColor> seriesPalette;
};

struct ChartTooltipRow {
    QColor color;
    QString name;
    QString valueText;
    QString extraText;
};

struct ChartHitTarget {
    int pointIndex = -1;
    QString category;
    bool isRect = false;
    bool isPie = false;
    QRectF rect;
    QPointF center;
    double radius = 0.0;
    double innerRadius = 0.0;
    double startAngleDeg = 0.0; // clockwise from 12 o'clock [0, 360)
    double spanAngleDeg = 0.0;
    QPointF anchorPos;
    QString tooltipTitle;
    QVector<ChartTooltipRow> tooltipRows;
};

struct ChartLegendHit {
    int seriesIndex = -1;
    QRectF rect;
};

struct ChartPaintState {
    int hoveredIndex = -1;
    QPointF hoverPos;
    QSet<int> hiddenSeries;
    QVector<ChartHitTarget> hitTargets;
    QVector<ChartLegendHit> legendHits;
};

ChartThemeColors buildActiveChartTheme();
ChartRenderTheme toCoreChartRenderTheme(const ChartThemeColors &theme);

void paintRichChart(QPainter &painter,
                    const QRectF &bounds,
                    const ChartSeriesData &data,
                    const ChartSpec &spec,
                    const ChartThemeColors &theme,
                    ChartPaintState *state = nullptr);

} // namespace quesail::ui
