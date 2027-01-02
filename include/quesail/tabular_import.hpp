// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"
#include "quesail/table_design.hpp"
#include "quesail/types.hpp"

#include <QChar>
#include <QJsonObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace quesail {

enum class TabularSourceFormat {
    Auto,
    Csv,
    Tsv,
    Xlsx,
    JsonArray,
    JsonLines
};

enum class TabularJsonNestingMode {
    FlattenUnderscore,
    FlattenDot,
    KeepJsonString
};

enum class TabularConflictMode {
    FailOnConflict,
    IgnoreDuplicates,
    UpsertByPrimaryKey
};

enum class TabularWriteMode {
    Append,
    TruncateAndLoad,
    CreateNewTable
};

struct TabularSourceOptions {
    TabularSourceFormat format = TabularSourceFormat::Auto;
    QString encoding = QStringLiteral("auto");
    QString csvDelimiter = QStringLiteral("auto");
    QChar csvQuote = QLatin1Char('"');
    int headerRow = 1;       // 1-indexed; 0 means no header (auto col_1..col_N)
    int dataStartRow = 2;    // 1-indexed; <= headerRow auto-advances to headerRow + 1
    int sheetIndex = 0;
    QVector<int> sheetIndices;
    QString jsonRootPath;    // e.g. "$.data.items" or "data.items"
    TabularJsonNestingMode jsonNesting = TabularJsonNestingMode::FlattenUnderscore;
    int schemaSampleRows = 500;
};

struct TabularColumnTransform {
    bool trimWhitespace = false;
    bool emptyAsNull = true;
    QStringList nullTokens;
    bool commaDecimal = false;
    QString dateInputFormat; // e.g. "yyyy/MM/dd", "MM/dd/yyyy", "unix_s", "unix_ms", "excel_serial"
    QString defaultValue;
    bool useConstant = false;

    bool hasAnyRule() const {
        return trimWhitespace || !nullTokens.isEmpty() || commaDecimal ||
               !dateInputFormat.trimmed().isEmpty() || !defaultValue.isEmpty() || useConstant;
    }
};

struct TabularColumnMapping {
    int sourceIndex = -1;
    QString sourceName;
    TableColumn targetColumn;
    TabularColumnTransform transform;
};

struct TabularPreviewResult {
    TabularSourceFormat resolvedFormat = TabularSourceFormat::Csv;
    QString detectedEncoding = QStringLiteral("UTF-8");
    QChar detectedDelimiter = QLatin1Char(',');
    QStringList sheets;
    int selectedSheet = 0;
    QStringList headers;
    QVector<QVector<QVariant>> rows;
    int totalRowsEstimate = 0;
    bool truncated = false;
    QString error;
};

struct TabularInferredColumn {
    QString name;
    QString sqlType;
    bool nullable = true;
    bool primaryKey = false;
    int maxLength = 0;
};

struct TabularNewTablePlan {
    bool valid = false;
    QString tableName;
    QVector<TabularInferredColumn> columns;
    QString createTableSql;
    QString error;
};

struct TabularInsertPlan {
    QString prefix;
    QString rowPlaceholder;
    QString suffix;
    bool nativeConflictSupported = true;
    bool supportsMultiRow = false;
    bool usesMerge = false;
    QString notice;
};

struct TabularImportJob {
    ConnectionProfile profile;
    CatalogNode targetNode;
    QStringList sourceFiles;
    TabularSourceOptions source;
    TabularWriteMode writeMode = TabularWriteMode::Append;
    TabularConflictMode conflictMode = TabularConflictMode::FailOnConflict;
    QStringList conflictKeyColumns;
    QVector<TabularColumnMapping> mappings;
    TabularNewTablePlan newTablePlan;
    bool useTransaction = true;
    bool stopOnError = true;
    bool preferBulkFastPath = true;
    int batchSize = 250;
    QString rejectedRowsOutputPath;
};

struct TabularImportProgress {
    qint64 importedRows = 0;
    qint64 failedRows = 0;
    QString currentFile;
    QString statusMessage;
};

struct TabularImportResult {
    qint64 importedRows = 0;
    qint64 failedRows = 0;
    QStringList sampleErrors;
    bool cancelled = false;
    QString fatalError;
    QString engineUsed;
    QString rejectedRowsPath;
    QString createdTableName;
};

struct TabularImportTemplate {
    QString name;
    TabularSourceOptions source;
    TabularWriteMode writeMode = TabularWriteMode::Append;
    TabularConflictMode conflictMode = TabularConflictMode::FailOnConflict;
    QStringList conflictKeyColumns;
    QVector<TabularColumnMapping> mappings;
    bool useTransaction = true;
    bool stopOnError = true;
    bool preferBulkFastPath = true;
    int batchSize = 250;

    QJsonObject toJson() const;
    static TabularImportTemplate fromJson(const QJsonObject &obj, QString *error = nullptr);
};

struct TabularSheetImportTarget {
    int sheetIndex = 0;
    QString sheetName;
    QString targetTableName;
    bool createTable = true;
};

using TabularRowCallback = std::function<bool(const QVector<QVariant> &row)>;
using TabularProgressCallback = std::function<void(const TabularImportProgress &progress)>;
using TabularErrorCallback = std::function<void(const QString &line)>;

// Phase 1: Format detection & unified streaming readers
TabularSourceFormat detectTabularSourceFormat(const QString &path,
                                              TabularSourceFormat hint = TabularSourceFormat::Auto);
QString tabularSourceFormatLabel(TabularSourceFormat format);
QString detectTextFileEncoding(const QString &path);
QChar detectTabularCsvDelimiter(const QString &path, const QString &encoding = QStringLiteral("auto"));
QStringList supportedImportEncodings();
QStringList supportedDateInputFormats();

TabularPreviewResult loadTabularPreview(const QString &path,
                                        const TabularSourceOptions &options,
                                        int maxRows = 200,
                                        int maxCols = 256);

bool streamTabularRows(const QString &path,
                       const TabularSourceOptions &options,
                       const QStringList &knownHeaders,
                       const TabularRowCallback &onRow,
                       const Cancellation &cancel = cancellation(),
                       QString *errorOut = nullptr);

// Phase 2: Column transforms & multi-dialect schema inference
QVariant applyColumnTransform(const QVariant &rawValue,
                              const QString &targetColumnType,
                              const TabularColumnTransform &transform);

TabularNewTablePlan inferTabularNewTablePlan(DatabaseKind kind,
                                             const CatalogNode &scopeNode,
                                             const QString &sourcePath,
                                             const QString &customTableName,
                                             const QStringList &headers,
                                             const QVector<QVector<QVariant>> &sampleRows,
                                             const ConnectionProfile &profile = {});

QString rebuildTabularCreateTableSql(DatabaseKind kind,
                                     const CatalogNode &scopeNode,
                                     TabularNewTablePlan &plan,
                                     const ConnectionProfile &profile = {});

// Phase 3: SQL planning & tiered execution engine (IBulkIngest -> Multi-row -> Row fallback + rejected CSV)
TabularInsertPlan buildTabularInsertPlan(DatabaseKind kind,
                                         const QString &qualifiedTable,
                                         const QStringList &targetColumns,
                                         TabularConflictMode conflictMode,
                                         const QStringList &conflictKeyColumns = {});

TabularImportResult executeTabularImport(const TabularImportJob &job,
                                         const Cancellation &cancel = cancellation(),
                                         const TabularProgressCallback &onProgress = {},
                                         const TabularErrorCallback &onError = {});

TabularImportResult executeMultiSheetXlsxImport(const TabularImportJob &baseJob,
                                                const QString &xlsxPath,
                                                const QVector<TabularSheetImportTarget> &targets,
                                                const Cancellation &cancel = cancellation(),
                                                const TabularProgressCallback &onProgress = {},
                                                const TabularErrorCallback &onError = {});

} // namespace quesail
