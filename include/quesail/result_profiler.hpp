// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "database_types.hpp"
#include "grid_analytics.hpp"
#include "types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class ColumnProfileKind {
    Unknown,
    AllNull,
    Numeric,
    String,
    Temporal,
    Boolean,
    Binary,
    JsonLike,
    Mixed
};

enum class ProfileQualitySeverity {
    Info,
    Warning,
    Critical
};

struct ProfileQualityFlag {
    QString code;
    QString label;
    QString detail;
    ProfileQualitySeverity severity = ProfileQualitySeverity::Info;
};

struct NumericHistogramBin {
    double lower = 0.0;
    double upper = 0.0;
    qint64 count = 0;
    double percent = 0.0;
    bool hasOutliers = false;
    QString label;
};

struct TemporalBucket {
    QString label;
    qint64 count = 0;
    double percent = 0.0;
};

struct SemanticPatternMatch {
    QString patternKey;
    QString label;
    qint64 count = 0;
    double percent = 0.0;
};

struct ColumnProfile {
    int columnIndex = -1;
    QString columnName;
    QString declaredType;
    ColumnProfileKind inferredKind = ColumnProfileKind::Unknown;
    QString inferredKindLabel;

    // Completeness
    qint64 totalRows = 0;
    qint64 nonNullCount = 0;
    qint64 nullCount = 0;
    qint64 emptyStringCount = 0;
    qint64 whitespaceOnlyCount = 0;
    qint64 validNonEmptyCount = 0;
    double fillRatePercent = 0.0;
    double nullRatePercent = 0.0;
    double emptyRatePercent = 0.0;

    // Cardinality
    qint64 distinctCount = 0;
    qint64 uniqueOnceCount = 0;
    qint64 duplicateCount = 0;
    double cardinalityPercent = 0.0;
    bool distinctApproximate = false;
    QString cardinalityTag;

    // Numeric metrics
    bool hasNumeric = false;
    qint64 numericCount = 0;
    qint64 zeroCount = 0;
    qint64 negativeCount = 0;
    qint64 positiveCount = 0;
    qint64 nonFiniteCount = 0;
    double sum = 0.0;
    double mean = 0.0;
    double stdDev = 0.0;
    double minNum = 0.0;
    double p05 = 0.0;
    double q1 = 0.0;
    double median = 0.0;
    double q3 = 0.0;
    double p95 = 0.0;
    double maxNum = 0.0;
    double iqr = 0.0;
    double outlierLowerFence = 0.0;
    double outlierUpperFence = 0.0;
    qint64 lowOutlierCount = 0;
    qint64 highOutlierCount = 0;
    qint64 zScoreOutlierCount = 0;
    QStringList outlierSamples;
    QVector<NumericHistogramBin> histogram;
    bool hasQuantiles = false;
    bool hasNumericZeroNegStats = false;

    // String metrics
    bool hasTextLength = false;
    int minLength = 0;
    int maxLength = 0;
    double avgLength = 0.0;
    qint64 leadingTrailingSpaceCount = 0;
    qint64 invisibleCharCount = 0;
    QVector<SemanticPatternMatch> semanticPatterns;

    // Temporal metrics
    bool hasTemporal = false;
    QString minTemporalText;
    QString maxTemporalText;
    QString temporalSpanText;
    QVector<TemporalBucket> temporalBuckets;

    // Boolean / binary metrics
    qint64 trueCount = 0;
    qint64 falseCount = 0;
    bool hasBinaryLength = false;
    qint64 minByteLength = 0;
    qint64 maxByteLength = 0;
    double avgByteLength = 0.0;

    // General bounds & distribution
    QString minText;
    QString maxText;
    QVector<ValueFrequencyEntry> topValues;
    qint64 otherDistinctCount = 0;
    qint64 otherValueCount = 0;

    // Quality & provenance
    QVector<ProfileQualityFlag> qualityFlags;
    ProfileQualitySeverity maxSeverity = ProfileQualitySeverity::Info;
    bool hasQualityWarning = false;
    bool sourceIsServerExact = false;
    bool truncated = false;
};

struct DatasetProfileOptions {
    int maxRows = 100000;
    int maxDistinctPerColumn = 10000;
    int topLimit = 20;
    int histogramBins = 12;
    bool computeOutliers = true;
    bool detectSemanticPatterns = true;
};

struct DatasetProfileReport {
    QString title;
    qint64 totalRows = 0;
    qint64 sampledRows = 0;
    int columnCount = 0;
    double avgFillRatePercent = 0.0;
    int alertColumnCount = 0;
    int highNullColumnCount = 0;
    int outlierColumnCount = 0;
    qint64 estimatedBytes = 0;
    qint64 elapsedMs = 0;
    bool truncated = false;
    bool cancelled = false;
    bool serverExact = false;
    QString scopeLabel;
    QStringList executedSqls;
    QVector<ColumnProfile> columns;
};

DatasetProfileReport computeDatasetProfile(const QueryResult &result,
                                           const DatasetProfileOptions &options = {},
                                           const Cancellation &cancel = {});

QString columnProfileKindLabel(ColumnProfileKind kind);
QString exportDatasetProfileMarkdown(const DatasetProfileReport &report);
QString exportDatasetProfileCsv(const DatasetProfileReport &report);
QString exportDatasetProfileJson(const DatasetProfileReport &report);
QString buildDatasetProfileAiPrompt(const DatasetProfileReport &report,
                                    const QString &tableOrSqlHint = {});

// Phase 2: Server-side exact profiling SQL generation & batch merging
struct ServerProfileTarget {
    DatabaseKind driver = DatabaseKind::Unknown;
    QString database;
    QString schema;
    QString tableName;
    QString whereClause;
    QString sourceSelectSql;
    QStringList columns;
    QStringList columnTypes;
    IdentifierQuoting quoting = IdentifierQuoting::Always;
};

struct ServerProfileBatchPlan {
    int batchIndex = 0;
    QVector<int> columnIndices;
    QString sql;
    QVector<bool> hasEmptyCheck;
    QVector<bool> hasLengthCheck;
    QVector<bool> hasNumericZeroNeg;
    QVector<bool> hasAvgCheck;
    QVector<bool> hasMinMaxCheck;
};

struct ServerProfilePlan {
    bool supported = false;
    QString error;
    QString sourceExpression;
    bool isDerivedSubquery = false;
    QVector<ServerProfileBatchPlan> batches;
};

bool supportsServerSideDatasetProfiling(DatabaseKind driver);
bool isSafeReadOnlySelectForProfiling(const QString &sql, QString *sanitizedOut = nullptr);
ServerProfilePlan buildServerProfilePlan(const ServerProfileTarget &target,
                                         int columnsPerBatch = 10);
void mergeServerProfileBatchResult(DatasetProfileReport &report,
                                   const ServerProfileBatchPlan &batch,
                                   const QueryResult &batchResult);
QString buildServerColumnTopValuesSql(const ServerProfileTarget &target,
                                      int columnIndex,
                                      int topLimit = 20);
QVector<ValueFrequencyEntry> parseServerColumnTopValuesResult(const QueryResult &result,
                                                              qint64 totalRows);
QString buildColumnAnalysisSql(const ServerProfileTarget &target,
                               const ColumnProfile &col);

// Phase 3: Dataset distribution comparison
enum class ColumnDriftKind {
    Unchanged,
    Drifted,
    Added,
    Removed
};

struct ColumnProfileDrift {
    QString columnName;
    ColumnDriftKind driftKind = ColumnDriftKind::Unchanged;
    bool significantDrift = false;
    double leftFillRate = 0.0;
    double rightFillRate = 0.0;
    double fillRateDelta = 0.0;
    qint64 leftDistinct = 0;
    qint64 rightDistinct = 0;
    double leftCardinality = 0.0;
    double rightCardinality = 0.0;
    double cardinalityDelta = 0.0;
    bool hasNumericMean = false;
    double leftMean = 0.0;
    double rightMean = 0.0;
    double meanDeltaPercent = 0.0;
    QString leftTop1;
    QString rightTop1;
    bool topValueChanged = false;
    QString summary;
};

struct DatasetProfileDiffReport {
    QString leftTitle;
    QString rightTitle;
    qint64 leftRows = 0;
    qint64 rightRows = 0;
    int driftedCount = 0;
    int addedCount = 0;
    int removedCount = 0;
    QVector<ColumnProfileDrift> columns;
};

DatasetProfileDiffReport compareDatasetProfiles(const DatasetProfileReport &left,
                                                const DatasetProfileReport &right);
QString exportDatasetProfileDiffMarkdown(const DatasetProfileDiffReport &diff);

} // namespace quesail
