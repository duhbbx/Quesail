// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "background_tasks.hpp"
#include "quesail/safe_result.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QVariantList>
#include <QVector>
namespace quesail {
struct TableDefinition;
struct TableInsertProjection {
    QueryResult result;
    bool identityInsert = false;
};
TableInsertProjection projectTableInsert(const QueryResult&, const TableDefinition&, DatabaseKind);
SafeResult<TableInsertProjection> tryProjectTableInsert(const QueryResult&, const TableDefinition&, DatabaseKind) noexcept;
enum class ResultExportFormat { Csv, Json, Sql, Xlsx, Markdown, Html, Ndjson };
enum class XlsxHeaderMode { NameOnly, NameAndComment, TwoRowNameAndComment };
struct ExportOptions {
    bool minimalIdentifierQuoting = false;
    XlsxHeaderMode xlsxHeaderMode = XlsxHeaderMode::NameOnly;
    QStringList columnComments;
    QString csvNullText;
    bool escapeSpreadsheetFormulas = false;
};
DatabaseKind cachedSqlDialect(DatabaseKind connectionKind, const QueryResult&);
bool isBitColumnType(const QString& columnType);
QString formatBitCellValue(const QVariant& value, const QString& columnType = {});
QByteArray exportResult(const QueryResult&, ResultExportFormat, DatabaseKind,
                        const QString& tableName = {}, const ExportOptions& options = {});
SafeResult<QByteArray> tryExportResult(const QueryResult&, ResultExportFormat, DatabaseKind,
                                       const QString& tableName = {}, const ExportOptions& options = {}) noexcept;
QByteArray exportInsertRows(const QueryResult&, DatabaseKind, const QString& schema, const QString& tableName,
                            const Cancellation&, bool postgresIdentity = false, const QString& database = {},
                            const ExportOptions& options = {});
SafeResult<QByteArray> tryExportInsertRows(const QueryResult&, DatabaseKind, const QString& schema,
                                           const QString& tableName, const Cancellation&,
                                           bool postgresIdentity = false, const QString& database = {},
                                           const ExportOptions& options = {}) noexcept;
TaskResult exportResultFile(const QString& path, const QueryResult&, ResultExportFormat,
                            DatabaseKind, const QString& tableName, const TaskContext&,
                            const QString& schema = {}, bool identityInsert = false, const QString& database = {},
                            const ExportOptions& options = {});
struct NamedQueryResult {
    QString sheetName;
    QueryResult result;
    ExportOptions options;
};
QString sanitizeXlsxSheetName(const QString& rawName, QSet<QString>& usedLowerNames);
void exportMultiTableXlsxFile(const QString& path, const QVector<NamedQueryResult>& tables,
                              const TaskContext& context);
QByteArray readBoundedClobChunks(
    quint64 totalChars, int maxBytes, bool *truncated,
    const std::function<QByteArray(quint64 charOffset, quint64 charCount)> &readChunk);
QString formatDataDictionaryMarkdown(const QVector<TableDefinition>& tables, const QString& title = {});
QString formatDataDictionaryHtml(const QVector<TableDefinition>& tables, const QString& title = {});
QString formatBatchObjectsDdl(const QVector<QPair<QString, QString>>& namedDdls,
                              bool includeHeaderComments = true);
QString formatExactDecimalText(const QString& rawNumeric);
struct TableExportOrder {
    QVector<int> orderedIndices;   // Parents before children (for CREATE / INSERT)
    QVector<int> dropOrderIndices; // Children before parents (for DROP / TRUNCATE)
    bool hasCycles = false;
    QStringList cycleTables;
};
bool isCaseSensitiveTableIdentifierDriver(DatabaseKind kind);
TableExportOrder orderTablesForSqlExport(const QVector<TableDefinition>& tables, bool caseSensitive = false);
TableExportOrder selectTablesForExport(const QVector<TableDefinition>& tables,
                                         const QStringList& rootTableNames,
                                         bool includeReferencedParents = true,
                                         bool includeDependentChildren = false,
                                         bool caseSensitive = false);
QString escapeSpreadsheetFormulaCell(const QString& cellText);
QString dialectDumpStartTransactionSql(DatabaseKind kind);
QString dialectDropTableIfExistsSql(DatabaseKind kind, const QString& qualifiedTableName);
struct ExportCompletionCheck {
    bool ok = false;
    bool shouldDeletePartialFile = false;
    QString error;
};
ExportCompletionCheck evaluateExportCompletion(bool queryTimedOut,
                                               const QString& queryError,
                                               qint64 bytesWritten,
                                               bool expectNonEmptyHeader = true);
QString formatSelectionAsMarkdownTable(const QStringList& columnHeaders,
                                       const QVector<QStringList>& rows,
                                       bool includeHeaders = true);
QJsonValue exportJsonCellValue(const QVariant& cell,
                               const QString& columnType = {},
                               bool unwrapJsonStrings = true);
QByteArray encodeExportText(const QString& text,
                            const QString& encodingName,
                            bool includeBom = false);
enum class CellTransformKind { None, Trim, Upper, Lower, MaskEmail, Prefix, Suffix, Replace };
struct CellTransformRule {
    CellTransformKind kind = CellTransformKind::None;
    QString arg1;
    QString arg2;
};
QString applyExportCellTransform(const QString& rawValue, const CellTransformRule& rule);
QString buildSqlInsertRowSkippingNulls(DatabaseKind kind,
                                         const QString& qualifiedTable,
                                         const QStringList& columns,
                                         const QVector<QVariant>& row,
                                         bool omitNullColumns = true);
QString formatExcelSafeTsvCell(const QString& cellText, bool escapeFormulas = false);
QString sanitizeXmlElementName(const QString& rawName);
QStringList sanitizeUniqueXmlElementNames(const QStringList& rawNames,
                                          bool asciiOnly = false);
QString escapeXmlTextContent(const QString& rawText);
QString exportQueryResultAsXml(const QueryResult& result,
                               const QString& rootTag = QStringLiteral("rows"),
                               const QString& rowTag = QStringLiteral("row"));
QJsonValue serializeCellToJsonValue(const QVariant& value,
                                    DatabaseKind kind = DatabaseKind::Unknown,
                                    const QString& columnType = {},
                                    bool wrapExportTypes = false);
enum class CsvQuotingPolicy {
    Minimal,
    StringsOnly,
    AllNonNull,
    All
};
QString formatCsvFieldWithPolicy(const QString& text,
                                 bool isNumeric,
                                 bool isNull,
                                 QChar delimiter = QLatin1Char(','),
                                 CsvQuotingPolicy policy = CsvQuotingPolicy::Minimal,
                                 const QString& nullText = {},
                                 bool escapeFormulas = false);

QStringList resolveExportColumnHeaders(const QStringList& rawColumnNames,
                                       const QStringList& columnAliases);
QString formatCsvTimestampForExcel(const QString& rawTimestamp,
                                   bool stripFractionalSeconds = true);
QString formatLocalizedCsvDecimal(const QString& rawDecimal,
                                  QChar decimalSeparator = QLatin1Char(','));

QString stripMysqlDefinerClauses(const QString& sqlDump);
QStringList filterSafeMysqlDumpExtraFlags(const QStringList& rawFlags,
                                          QStringList* rejectedFlags = nullptr);

QStringList appendMysqlDumpCompressionFlag(const QStringList& baseArgs,
                                           bool enableCompression);
enum class ExportHeaderFormat { NameOnly = 0, DescriptionOnly, NameAndDescription };
QStringList formatExportColumnHeadersWithDescriptions(const QStringList& columnNames,
                                                      const QStringList& columnDescriptions,
                                                      ExportHeaderFormat format = ExportHeaderFormat::NameOnly);
QString formatGridSelectionAsCsvSafely(const QStringList& headers,
                                        const QVector<QStringList>& rows,
                                        const QVector<int>& selectedRows,
                                        const QVector<int>& selectedCols,
                                        bool includeHeaders = false,
                                        QChar delimiter = QLatin1Char(','));
QString formatExportTemporalCellThreadSafe(int year,
                                           int month,
                                           int day,
                                           int hour = -1,
                                           int minute = -1,
                                           int second = -1,
                                           bool* valid = nullptr);

QString buildExportRowLimitClause(DatabaseKind kind, qint64 maxRows);
QString formatPostgresJsonbSqlLiteral(const QVariant& value);
enum class CsvArrayExportStyle { CurlyBraces = 0, SquareBrackets, BareCsv };
QString formatArrayValueForCsvExport(const QString& rawArrayLiteral,
                                     CsvArrayExportStyle style = CsvArrayExportStyle::CurlyBraces);
bool shouldCommitExportStagingFile(bool exportSucceeded,
                                   qint64 bytesWritten,
                                   bool allowEmptyResult = true);

QStringList preferredMysqlFamilyDumpBinaries(DatabaseKind kind);
QString formatBinaryCellForJsonExport(const QByteArray& bytes, bool base64Encoding = true);
QString formatTimestampPreservingFractionalSeconds(const QString& rawTimestamp,
                                                   int maxFractionDigits = 6);
QString expandExportFilenameTemplate(const QString& templateStr,
                                     const QString& table,
                                     const QString& schema = {},
                                     const QString& database = {},
                                     const QString& dateStamp = {});
int recommendedMultiRowInsertBatchSize(DatabaseKind kind, int columnCount);

QString escapeSqlStringLiteralForDialect(DatabaseKind kind, const QString& rawText);
QStringList buildMysqlDumpOptionalFlags(bool includeRoutines,
                                        bool includeTriggers,
                                        bool includeEvents,
                                        bool quietProgress);
QString preserveExportPatternExtension(const QString& previousPattern,
                                       const QString& newBasePattern);
QString formatCsvCellPreservingXmlAndCommas(const QString& cellText,
                                            QChar delimiter = QLatin1Char(','));
struct XlsxDecimalCellValue {
    QString text;
    bool storeAsTextToPreservePrecision = false;
};
XlsxDecimalCellValue formatExactDecimalCellForXlsx(const QString& rawDecimalText);

QString quotePostgresColumnWithEmbeddedDoubleQuotes(const QString& columnName);
QString escapeSnowflakeSqlStringLiteral(const QString& rawText);
QString formatSqlInsertValueOrNull(DatabaseKind kind, const QVariant& value);
QStringList orderPostgresSchemaDdlObjects(const QStringList& schemas,
                                          const QStringList& typesAndEnums,
                                          const QStringList& sequences,
                                          const QStringList& tables,
                                          const QStringList& constraintsAndIndexes,
                                          const QStringList& views,
                                          const QStringList& routinesAndTriggers);
QString sanitizeCsvOutputLineEndings(const QString& csvText, bool useCrlf = true);
QString resolveSqlInsertExportTableName(const QString& explicitTableName,
                                        const QString& sourceQuerySql,
                                        const QString& fallbackName = QStringLiteral("exported_rows"));
QString buildPostgresDatabaseExportHeaderSql(const QString& databaseName,
                                             bool includeCreateDatabase,
                                             const QString& encoding = QStringLiteral("UTF8"));
QString wrapExportDefaultFunctionExpression(DatabaseKind kind, const QString& defaultExpr);
QStringList supportedExportCodePages();
QString normalizeExportCodePageName(const QString& rawName);
struct DatabaseOverviewRow {
    QString name;
    qint64 tableCount = 0;
    qint64 estimatedBytes = 0;
    QString defaultCharset;
};
QString exportDatabaseOverviewReport(const QString& serverLabel,
                                     const QVector<DatabaseOverviewRow>& rows,
                                     const QString& format = QStringLiteral("markdown"));
struct SavedExportPreset {
    QString name;
    QString format;
    QString outputDirectory;
    QString encoding = QStringLiteral("UTF-8");
    bool includeHeaders = true;
    bool includeCreateDatabase = false;
    bool singleFilePerDatabase = false;
};
QJsonObject serializeSavedExportPreset(const SavedExportPreset& preset);
SavedExportPreset parseSavedExportPreset(const QJsonObject& obj);
QString buildConsolidatedDatabaseSqlExport(const QString& databaseName,
                                           const QStringList& ddlStatements,
                                           const QStringList& insertStatements,
                                           bool wrapInTransaction = true);
QString formatHtmlExportCellText(const QString& rawText, bool useNbspForBlank = false);
enum class CsvLineBreakPolicy { Preserve = 0, ReplaceWithSpace, EscapeBackslash };
QString formatCsvCellWithLineBreakPolicy(const QString& rawCell,
                                         CsvLineBreakPolicy policy,
                                         const QString& delimiter = QStringLiteral(","));
QString formatQueryResultForClipboard(const QStringList& columns,
                                      const QVector<QStringList>& rows,
                                      const QString& format = QStringLiteral("tsv"));
QString buildPrintableDataDictionaryHtml(const QString& databaseName,
                                         const QVector<QPair<QString, QStringList>>& tableColumns);
QJsonObject exportRowsAsGeoJsonFeatureCollection(const QStringList& columns,
                                                 const QVector<QStringList>& rows,
                                                 int geometryColumnIndex);
QJsonArray exportRowsAsJsonArray(const QStringList& columns,
                                 const QVector<QStringList>& rows);
QString formatColumnAsSqlInList(const QStringList& values, bool quoteAsString = true);
struct CopyAsParameters {
    QString delimiter = QStringLiteral("\t");
    QChar quoteChar = QLatin1Char('"');
    QString nullLiteral = QStringLiteral("NULL");
    QString rowSeparator = QStringLiteral("\n");
    bool includeHeaders = true;
};
QString formatRowsWithCopyAsParameters(const QStringList& columns,
                                       const QVector<QStringList>& rows,
                                       const CopyAsParameters& params);
QString buildSafeOverwriteStagingPath(const QString& targetFilePath);
struct SingleTableSqlExportOptions {
    bool includeStructure = true;
    bool includeData = true;
    bool includePrimaryKey = true;
    bool includeDropTable = false;
};
QString buildSingleTableSqlExport(DatabaseKind kind,
                                  const QString& createTableDdl,
                                  const QString& tableName,
                                  const QStringList& columns,
                                  const QVector<QVariantList>& rows,
                                  const SingleTableSqlExportOptions& options);
bool shouldPrefixSpreadsheetFormulaGuard(const QString& cellText);
QString escapeMySqlCopyAsSqlLiteral(const QString& rawValue);
bool verifyNonEmptyCsvExportPayload(const QString& csvPayload,
                                    int expectedHeaderColumns,
                                    int expectedDataRows);
QString formatCopiedColumnNames(const QStringList& columnNames,
                                const QString& separator = QStringLiteral(", "),
                                bool quoteIdentifiers = false);
QString formatRowsWithCustomRowDelimiter(const QVector<QStringList>& rows,
                                        const QString& columnDelimiter,
                                        const QString& rowDelimiter);
}
