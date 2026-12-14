#pragma once

#include "background_tasks.hpp"
#include "script_document.hpp"
#include "sql.hpp"

namespace quesail {

inline constexpr int maxSqlTaskFileBytes = 16 * 1024 * 1024;
inline constexpr int maxSqlTaskFiles = 32;
inline constexpr int defaultSqlFileStatements = 100000;
inline constexpr int maxSqlFileStatements = 1000000;

struct SqlFileTask {
    QStringList files;
    QString schema;
    std::optional<ScriptEncoding> encoding;
    bool transaction = false;
    bool continueOnError = false;
    bool disableForeignKeys = false;
    bool expandIncludes = false;
    std::function<QString(const QString&)> expandReferences;
    int statementLimit = defaultSqlFileStatements;
};

// Offline preflight for one execution span. Throws before the task connects
// if it finds unsupported client commands or conflicting transaction control.
void validateSqlFileStatement(std::string_view statement, sql::Dialect dialect, bool transaction);

struct FailedSqlStatement {
    QString file;
    int line = 0;
    QString sql;
    QString error;
};

QString formatFailedSqlExport(const QVector<FailedSqlStatement>& failures,
                              const QString& startedAt = {},
                              const QString& finishedAt = {});
QString stripOracleSqlPlusDirectives(const QString& script, QStringList* promptMessages = nullptr,
                                      sql::Dialect dialect = sql::Dialect::Oracle);

inline bool supportsSqlFileTasks(DatabaseKind kind) {
    return kind != DatabaseKind::Unknown && !isNonDatabaseConnection(kind) && !isCommandDatabase(kind) && !isCqlFamily(kind) && !usesRemoteSqliteDialect(kind);
}
struct SqlFileIncludeOptions {
    int maxDepth = 16;
    int maxIncludedFiles = 64;
    qint64 maxTotalBytes = 16 * 1024 * 1024;
    sql::Dialect dialect = sql::Dialect::Oracle;
    bool sqlPlusDirectives = false;
};

struct SqlFileExpansionResult {
    QString sql;
    QStringList includedFiles;
    QStringList warnings;
};

SqlFileExpansionResult expandSqlFileIncludes(const QString& rootFilePath,
                                             std::optional<ScriptEncoding> encoding = std::nullopt,
                                             const SqlFileIncludeOptions& options = {});
bool supportsSqlFileTransaction(const ConnectionProfile&);
bool supportsSqlFileForeignKeys(const ConnectionProfile&);
TaskResult executeSqlFileTask(const ConnectionProfile&, const SqlFileTask&, const TaskContext&);

}
