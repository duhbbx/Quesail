// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QByteArray>
#include <QString>
#include <QVector>

namespace quesail {

enum class ChartKind { Bar, Line, Area, Pie, Scatter };
enum class ChartAggregation { Raw, Sum, Count, Avg, Min, Max };

struct ChartPoint {
    QString label;
    double xValue = 0; // used for Scatter or numeric axis
    double yValue = 0;
    bool numericX = false;
};

struct ChartSpec {
    ChartKind kind = ChartKind::Bar;
    ChartAggregation aggregation = ChartAggregation::Sum;
    int xColumn = 0;
    int yColumn = 1;
    int maxCategories = 25;
    QString title;
};

struct ChartSeriesData {
    QString title, xLabel, yLabel;
    QVector<ChartPoint> points;
    double minY = 0, maxY = 0;
    bool truncated = false;
};

// Aggregates/extracts chart series points from a bounded QueryResult.
ChartSeriesData buildChartSeries(const QueryResult &result, const ChartSpec &spec);

// Renders a standalone UTF-8 SVG document for the given chart series and specification.
QByteArray renderChartSvg(const ChartSeriesData &data, const ChartSpec &spec,
                          int width = 900, int height = 500);

int computePieChartLabelLeftMarginPx(const QStringList &labels,
                                     int avgCharWidthPx = 7,
                                     int minMarginPx = 24,
                                     int maxMarginPx = 220);
QVector<double> computeChartXAxisTickPositions(int pointCount,
                                               double plotLeft,
                                               double plotWidth);

} // namespace quesail
