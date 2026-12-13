#pragma once

#include "catalog.hpp"
#include "database_types.hpp"
#include <QString>
#include <QVariant>
#include <QVector>

namespace quesail {

/**
 * Aggregated descriptive statistics for a bounded grid cell selection.
 */
struct SelectionSummary {
    qint64 totalCells = 0;
    qint64 nonNullCells = 0;
    qint64 distinctValues = 0;
    qint64 numericCount = 0;
    double sum = 0.0;
    double average = 0.0;
    double minValue = 0.0;
    double maxValue = 0.0;
    bool hasNumeric = false;
    bool truncated = false;
    QString formattedStatus;
};

/**
 * Computes selection statistics over at most maxCells values, ignoring nulls
 * in numeric aggregates and bounding tracked distinct values for memory safety.
 */
SelectionSummary computeSelectionSummary(const QVector<QVariant> &values, int maxCells = 100000);

/**
 * Detected semantic/structural kind for a single result grid cell value.
 */
enum class CellContentKind {
    Plain,
    Null,
    Json,
    XmlHtml,
    HexBinary,
    UnixTimestamp,
    GeometryWkt,
    ImageBytes
};

/**
 * Bounded inspection result with human-readable formatting and metadata.
 */
struct CellInspection {
    CellContentKind kind = CellContentKind::Plain;
    QString kindLabel;
    QString formattedText;
    QString summary;
    QString extraMeta;
    bool truncated = false;
};

/**
 * Inspects a cell value and formats a bounded preview suitable for UI display.
 */
CellInspection inspectCellValue(const QVariant &value,
                                const QString &columnTypeHint = {},
                                int maxPreviewBytes = 262144);

/**
 * Quick-filter comparison operator generated from a grid cell.
 */
enum class QuickFilterOp {
    Equals,
    NotEquals,
    Contains,
    IsNull,
    IsNotNull
};

/**
 * Builds a dialect-aware SQL WHERE predicate for a column and cell value.
 */
QString buildQuickFilterSql(const QString &columnName,
                            const QVariant &value,
                            QuickFilterOp op,
                            DatabaseKind dialect,
                            IdentifierQuoting quoting = IdentifierQuoting::Always);

/**
 * Aggregated frequency row for column distribution analysis.
 */
struct ValueFrequencyEntry {
    QString displayValue;
    bool isNull = false;
    qint64 count = 0;
    double percent = 0.0;
};

/**
 * Bounded frequency distribution across values in a grid column.
 */
struct ValueFrequencyResult {
    QVector<ValueFrequencyEntry> entries;
    qint64 totalRows = 0;
    qint64 distinctCount = 0;
    bool truncated = false;
};

enum class ValueFrequencySort {
    CountDesc,
    CountAsc,
    ValueAsc,
    ValueDesc
};

ValueFrequencyResult computeValueFrequencies(const QVector<QVariant> &values,
                                             int maxRows = 100000,
                                             int maxDistinct = 10000);
void sortValueFrequencies(QVector<ValueFrequencyEntry> &entries, ValueFrequencySort sort);

} // namespace quesail
