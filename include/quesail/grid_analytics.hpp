// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "database_types.hpp"
#include <QHash>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVector>
#include <optional>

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

struct ColumnProfileSummary {
    QString columnName;
    qint64 totalRows = 0;
    qint64 nonNullCount = 0;
    qint64 nullCount = 0;
    double fillRatePercent = 0.0;
    double nullRatePercent = 0.0;
    qint64 distinctCount = 0;
    double cardinalityPercent = 0.0;
    qint64 numericCount = 0;
    double sum = 0.0;
    double average = 0.0;
    double median = 0.0;
    bool hasNumeric = false;
    QString minText;
    QString maxText;
    QVector<ValueFrequencyEntry> topValues;
    bool truncated = false;
};

ColumnProfileSummary computeColumnProfile(const QueryResult &result,
                                          int columnIndex,
                                          int topLimit = 5,
                                          int maxRows = 100000);

struct BlobDecompressionResult {
    bool decompressed = false;
    QString algorithm;
    QByteArray data;
    bool truncated = false;
    QString error;
};

BlobDecompressionResult decompressBlobPayload(const QByteArray &raw, int maxOutputBytes = 1048576);
QString decodeBase64IfPrintableUtf8(const QByteArray &raw, bool *decodedOut = nullptr);

struct MultiResultSummary {
    int totalFrames = 0;
    int tabularFrames = 0;
    int errorFrames = 0;
    qint64 totalReturnedRows = 0;
    qint64 totalAffectedRows = 0;
    QVector<int> tabularIndices;
};
MultiResultSummary summarizeMultiResultBatch(const QVector<QueryResult> &frames);
QString formatMultiResultTabTitle(int index, const QueryResult &result, int maxLabelChars = 48);
int compareGridSortValues(const QVariant &lhs,
                          const QVariant &rhs,
                          const QString &columnTypeHint = {},
                          bool nullsLast = true);
QString formatDmlExecutionMessage(const QString &statementVerb, const QueryResult &result);

struct TimestampPreview {
    bool valid = false;
    QString unitLabel;
    QString utcIso;
    QString localIso;
};
TimestampPreview formatUnixTimestampPreview(const QVariant &value);
QString formatEpochMillisUtc(qint64 epochMs);

struct WktGeometryCheck {
    bool safe = true;
    int maxDepth = 0;
    int coordinatePairs = 0;
    QString error;
};
WktGeometryCheck inspectWktGeometryComplexity(const QString &wkt,
                                              int maxAllowedDepth = 16,
                                              int maxAllowedPoints = 50000);
QString detectBlobImageMimeType(const QByteArray &bytes);
QStringList splitAndWrapServerNoticeLines(const QString &noticeText,
                                          int maxLineWidth = 1000,
                                          int maxLines = 500);

enum class RawGuidByteOrder { StandardBigEndian, DotNetMixedEndian };
std::optional<QString> formatRaw16AsGuid(const QByteArray &bytes,
                                           RawGuidByteOrder order = RawGuidByteOrder::StandardBigEndian,
                                           bool uppercase = false);
QStringList deduplicateResultColumnNames(const QStringList &rawColumns);
QString formatBoundedSpatialCellPreview(const QString &wktOrHex, int maxPreviewChars = 160);
QString formatInlineJsonPreview(const QString &rawJson,
                                int maxOutputBytes = 65536,
                                bool *truncated = nullptr);
std::optional<QStringList> parseSerializedArrayPreview(const QString &rawText, int maxItems = 200);
QString formatExactGridIntegerOrDecimal(const QVariant &value);
bool shouldOpenResultGridTab(const QueryResult &result, bool openForDmlOnly = false);
bool shouldAutoShowServerOutputPanel(const QStringList &notices, bool hasQueryError);
bool isBcEraTemporalString(const QString &text);
QString formatTemporalCellDisplay(const QVariant &value, bool verbatimServerText = true);

struct SpatiaLiteGeometryInfo {
    bool valid = false;
    int srid = 0;
    QString geometryType;
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    QString wktPreview;
    QString error;
};
SpatiaLiteGeometryInfo decodeSpatiaLiteBlobGeometry(const QByteArray &blob);

struct DecodedBase64Image {
    bool valid = false;
    QString mimeType;
    QByteArray imageBytes;
    bool hadDataUriPrefix = false;
    QString error;
};
DecodedBase64Image decodeBase64ImageCell(const QString &cellText,
                                         int maxDecodedBytes = 4 * 1024 * 1024);

QString buildXmlColumnReadProjection(DatabaseKind kind,
                                     const QString &columnName,
                                     const QString &columnType);
QString formatBoundedXmlPreview(const QString &rawXml,
                                int maxOutputBytes = 65536,
                                bool *truncated = nullptr);
QStringList extractUrlsFromStructuredCell(const QString &cellText, int maxUrls = 32);

struct NonPrintableUnicodeReport {
    bool hasHiddenChars = false;
    int controlCharCount = 0;
    int zeroWidthCharCount = 0;
    QString visualizedText;
};

NonPrintableUnicodeReport visualizeNonPrintableUnicode(const QString &text,
                                                      int maxChars = 65536);

QString buildPostGisSpatialReadProjection(const QString &columnName,
                                          const QString &columnType,
                                          bool includeSrid = true);

bool looksLikeMarkdownCell(const QString &text);

struct ParsedDateTimeComponents {
    bool valid = false;
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int millisecond = 0;
    QString timezoneOffset;
};

ParsedDateTimeComponents parseDateTimeForPicker(const QString &rawValue);
QString formatByteaForSafeClipboardCopy(const QByteArray &rawBytes,
                                        bool postgresHexFormat = true,
                                        int maxBytes = 1024 * 1024);

struct FetchBatchBudget {
    int recommendedRowsPerFetch = 1000;
    bool reducedForWideRow = false;
};

FetchBatchBudget computeSafeFetchBatchBudget(int avgRowEstimatedBytes,
                                             qint64 maxMemoryBudgetBytes = 32 * 1024 * 1024,
                                             int requestedRows = 1000);

struct RowColorizationRule {
    QString ruleId;
    int priority = 100;
    QString columnName;
    QString matchValue;
    QString semanticToken;
};

QString resolveWinningRowColorToken(const QVector<RowColorizationRule> &rules,
                                    const QHash<QString, QString> &rowValues);

struct DistinctFilterValuesPage {
    QStringList values;
    bool truncated = false;
    int totalScanned = 0;
};

DistinctFilterValuesPage collectBoundedDistinctColumnValues(
    const QStringList &columnValues,
    const QString &searchFilter = {},
    int maxDistinct = 500);

QString sanitizeNumericGroupingSeparators(const QString &formattedNumber);

struct BoundedJsonCellPreview {
    QString previewText;
    bool truncated = false;
    int fullByteLength = 0;
};

BoundedJsonCellPreview formatBoundedJsonCellPreview(const QString &rawJson,
                                                    int maxPreviewChars = 4096);

QString formatNumericCellWithSeparators(const QString &rawNumericText,
                                        QChar decimalPoint = QLatin1Char('.'),
                                        QChar thousandSeparator = QLatin1Char(','));
QString formatTimestampPreservingPrecision(const QString &rawIsoTimestamp,
                                           int fractionalDigits = 6);
QString formatUtcOffsetLabel(int offsetSeconds);
QString formatUtf8JsonValueForInspector(const QByteArray &rawBytes,
                                        int maxPrettyBytes = 65536);
bool isTextCellSafelyEditableWithoutTruncation(qint64 byteLength,
                                               qint64 maxEditableBytes = 4 * 1024 * 1024);
QString formatLazyBlobGridPlaceholder(qint64 byteLength, const QString &mimeHint = {});
enum class GridNullClassification { SqlNull = 0, EmptyString, LiteralNullText, NonEmptyValue };
GridNullClassification classifyGridCellNullState(const QVariant &value);
QString formatQueryManagerMetric(double value,
                                 int decimals = 0,
                                 QChar groupSep = QLatin1Char(','));
QString formatArrayCellWithLengthBadge(const QStringList &elements, int maxPreviewChars = 120);
QString formatExactNumericGridValue(const QVariant &cellValue);
int compareAdaptiveOrderValues(const QVariant &left,
                               const QVariant &right,
                               const QString &columnType);
QString formatConsistentGeometryPreview(const QVariant &rawGeometry,
                                        const QString &fallbackWkt = {});
QString formatWideBitColumnValue(const QByteArray &rawBytes, int bitWidth);
QString previewSerializedValueText(const QByteArray &rawBytes);
QString buildPostGisTransformToWgs84Expr(const QString &columnName, int sourceSrid);
struct DuplicateGroupSummary {
    QString groupKey;
    int count = 0;
    QVector<int> rowIndices;
};
QVector<DuplicateGroupSummary> findDuplicateGroupsInGrid(
    const QVector<QVariantList> &rows,
    const QVector<int> &groupColumnIndices);
QVector<int> findEmptyOrNullColumnIndices(const QVector<QVariantList> &rows,
                                          int columnCount,
                                          bool treatEmptyStringAsNoData = true);
bool isRightAlignedNumericColumnType(const QString &columnTypeName);
qint64 computeResultRowDisplayNumber(qint64 zeroBasedRowIndex, qint64 pageOffset = 0);
QString formatLocalizedDecimalNumber(double value, int decimals, const QString &localeCode);

} // namespace quesail
