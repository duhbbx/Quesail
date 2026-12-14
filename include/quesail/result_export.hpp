#pragma once
#include "background_tasks.hpp"
#include <QJsonValue>
#include <QSet>
namespace quesail {
struct TableDefinition;
struct TableInsertProjection {
    QueryResult result;
    bool identityInsert = false;
};
TableInsertProjection projectTableInsert(const QueryResult&, const TableDefinition&, DatabaseKind);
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
QByteArray exportInsertRows(const QueryResult&, DatabaseKind, const QString& schema, const QString& tableName,
                            const Cancellation&, bool postgresIdentity = false, const QString& database = {},
                            const ExportOptions& options = {});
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
TableExportOrder orderTablesForSqlExport(const QVector<TableDefinition>& tables);
TableExportOrder selectTablesForExport(const QVector<TableDefinition>& tables,
                                         const QStringList& rootTableNames,
                                         bool includeReferencedParents = true,
                                         bool includeDependentChildren = false);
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
}
