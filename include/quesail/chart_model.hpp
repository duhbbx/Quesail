// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class ChartKind {
    Bar,
    Line,
    Area,
    Pie,
    Scatter,
    HorizontalBar,
    StackedBar,
    Donut,
    Combo,
    Kpi
};

enum class ChartAggregation { Raw, Sum, Count, Avg, Min, Max };

enum class ChartSortOrder { Original, Descending, Ascending };

enum class ChartNumberFormat { AutoCompact, CompactZh, CompactEn, Exact, Percent };

struct ChartPoint {
    QString label;
    double xValue = 0; // used for Scatter or numeric axis
    double yValue = 0;
    bool numericX = false;
};

struct ChartSeries {
    QString name;
    QVector<double> values;
    bool secondaryAxis = false;
};

struct ChartSpec {
    ChartKind kind = ChartKind::Bar;
    ChartAggregation aggregation = ChartAggregation::Sum;
    int xColumn = 0;
    int yColumn = 1;
    int seriesColumn = -1;
    int y2Column = -1;
    int maxCategories = 25;
    QString title;
    ChartSortOrder sortOrder = ChartSortOrder::Original;
    bool groupOther = false;
    ChartNumberFormat numberFormat = ChartNumberFormat::AutoCompact;
    bool showDataLabels = true;
    bool showGrid = true;
    bool smoothLine = false;
};

struct ChartSeriesData {
    QString title, xLabel, yLabel, y2Label;
    QVector<ChartPoint> points;
    QStringList categories;
    QVector<ChartSeries> series;
    double minY = 0, maxY = 0;
    double totalY = 0, avgY = 0;
    double minY2 = 0, maxY2 = 0;
    bool hasSecondaryAxis = false;
    int otherCount = 0;
    bool truncated = false;
};

struct ChartRenderTheme {
    QString bgSurface = QStringLiteral("#ffffff");
    QString bgSubtle = QStringLiteral("#f1f5f9");
    QString border = QStringLiteral("#cbd5e1");
    QString grid = QStringLiteral("#e2e8f0");
    QString textPrimary = QStringLiteral("#0f172a");
    QString textSecondary = QStringLiteral("#475569");
    QString textMuted = QStringLiteral("#64748b");
    QString accent = QStringLiteral("#2563eb");
    QString success = QStringLiteral("#059669");
    QString danger = QStringLiteral("#dc2626");
    QStringList seriesPalette;
};

struct ChartRecommendation {
    ChartSpec spec;
    QString reason;
};

struct ChartPreset {
    QString id;
    QString name;
    QString signature;
    ChartSpec spec;
};

// Formats numeric chart axis/label values without scientific notation.
QString formatChartNumber(double value, ChartNumberFormat fmt = ChartNumberFormat::AutoCompact,
                          bool preferZh = true);

// Formats exact numeric values with thousands separators and trimmed decimals.
QString formatChartExact(double value, ChartNumberFormat fmt = ChartNumberFormat::Exact);

// Aggregates/extracts chart series points from a bounded QueryResult.
ChartSeriesData buildChartSeries(const QueryResult &result, const ChartSpec &spec);

// Inspects column types, cardinality, and sample values to recommend an optimal ChartSpec.
ChartRecommendation recommendChartSpec(const QueryResult &result);

// Produces a stable signature for matching saved chart presets against query results.
QString chartPresetSignature(const QueryResult &result);

bool loadChartPresets(const QString &filePath, QVector<ChartPreset> &out, QString *error = nullptr);
bool saveChartPresets(const QString &filePath, const QVector<ChartPreset> &presets, QString *error = nullptr);

// Renders a standalone UTF-8 SVG document for the given chart series and specification.
QByteArray renderChartSvg(const ChartSeriesData &data, const ChartSpec &spec,
                          int width = 900, int height = 500,
                          const ChartRenderTheme *theme = nullptr);

int computePieChartLabelLeftMarginPx(const QStringList &labels,
                                     int avgCharWidthPx = 7,
                                     int minMarginPx = 24,
                                     int maxMarginPx = 220);
QVector<double> computeChartXAxisTickPositions(int pointCount,
                                               double plotLeft,
                                               double plotWidth);

} // namespace quesail
