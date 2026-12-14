#pragma once
#include "background_tasks.hpp"
#include "catalog.hpp"
#include <optional>

namespace quesail {
struct PostgresLogicalExportOptions {
    bool includeSequences = true;
    bool includeViews = true;
    bool includeFunctions = true;
};
QStringList pgwireDumpArguments(DatabaseKind, const CatalogNode& scope, bool withData);
QString buildPostgresSequenceDdl(const QString& schema, const QString& name,
                                 qint64 startValue, qint64 incrementBy,
                                 std::optional<qint64> minValue, std::optional<qint64> maxValue,
                                 qint64 cacheSize, bool cycle);
QString exportPostgresSchemaObjectsSql(Database& db, const QString& schema,
                                       const PostgresLogicalExportOptions& options,
                                       const Cancellation& cancel);
QString exportPgwireSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                        const TaskContext&, bool withData);
QString exportTimescaleSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                            const TaskContext&, bool withData);
QString sanitizePgDumpForOpenGauss(const QString& pgDumpSql, QStringList* notes = nullptr);
bool isTdsqlPgServerVersion(const QString& serverVersion);
QString pgwirePrimaryKeyColumnsQuerySql(const QString& schema,
                                         const QString& table,
                                         bool pg10Compatible = true);
struct DumpBinaryCheck {
    bool executable = false;
    QString resolvedPath;
    QString error;
};
DumpBinaryCheck validateDumpExecutablePath(const QString& binaryPath);
QString buildPostgresCopyFromStdinSql(const QString& schema,
                                    const QString& tableName,
                                    const QStringList& mappedColumns,
                                    bool csvFormat = true,
                                    bool header = false,
                                    QChar delimiter = QLatin1Char(','));
struct PostgresCopyJsonPlan {
    bool supported = false;
    QString sql;
    QString error;
};
PostgresCopyJsonPlan buildPostgresCopyToJsonSql(const QString& schema,
                                                const QString& tableName,
                                                int pgMajorVersion = 19,
                                                bool forceArray = false,
                                                const QStringList& columns = {});

QStringList buildPgDumpSelectedTableArgs(const QStringList& qualifiedTables,
                                         const QStringList& excludedTables = {});

struct SeparateDumpFileEntry {
    QString tableName;
    QString filePath;
};

QVector<SeparateDumpFileEntry> planSeparateTableDumpFiles(const QString& outputDir,
                                                          const QStringList& tableNames,
                                                          const QString& extension = QStringLiteral("sql"));
}
