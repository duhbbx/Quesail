#pragma once
#include "background_tasks.hpp"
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
}
