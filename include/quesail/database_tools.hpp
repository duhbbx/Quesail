#pragma once
#include "namespace_design.hpp"
#include "background_tasks.hpp"
#include "table_design.hpp"
#include <QFlags>
#include <functional>

namespace quesail {
enum class DatabaseSearchScope { Data = 1, ObjectNames = 2, ObjectDefinitions = 4, Comments = 8, All = 15 };
Q_DECLARE_FLAGS(DatabaseSearchScopes, DatabaseSearchScope)
Q_DECLARE_OPERATORS_FOR_FLAGS(DatabaseSearchScopes)
enum class DatabaseSearchMode { Contains, StartsWith, Exact, WholeWord, Regex };
struct DatabaseSearchRequest {
    QString schema, text;
    DatabaseSearchScopes scope = DatabaseSearchScope::All;
    DatabaseSearchMode mode = DatabaseSearchMode::Contains;
    QStringList objectKinds;
    bool inferDocumentFields = true;
    bool excludeSystemObjects = true;
    bool separateFields = false;
    bool refreshVectorCatalog = false;
    bool caseSensitive = false;
};
using SearchHighlightRanges = QVector<QPair<int, int>>;
struct DatabaseSearchSnippet {
    QString text;
    SearchHighlightRanges highlights;
};
struct DatabaseSearchHit {
    CatalogNode node;
    qint64 matches = 0;
    QString previewSql;
    QString definition;
    QString matchedIn, excerpt;
    QString objectFingerprint{};
    SearchHighlightRanges nameHighlights{};
    DatabaseSearchSnippet matchPreview{};
};
using DatabaseSearchHitSink = std::function<void(const DatabaseSearchHit&)>;
struct DatabaseSearchResult {
    QVector<DatabaseSearchHit> hits;
    QStringList warnings;
    int scanned = 0, skipped = 0, cachedScopes = 0, refreshedScopes = 0;
};
struct DatabaseProperties {
    QString charset, collation, owner;
    int userVersion = 0;
    NamespaceOptions options;
};
struct DatabaseDictionaryTable {
    QString name, comment;
    QVector<TableColumn> columns;
    QString kind, object;
    QVector<TableObject> objects;
};
struct DatabaseDictionarySection {
    int firstTable = 0;
    QString title, description;
};
struct DatabaseDictionary {
    QString scope;
    QVector<DatabaseDictionaryTable> tables;
    QVector<DatabaseDictionarySection> sections;
    QString serverVersion;
};
using DatabaseProgress = std::function<void(int, int)>;

bool supportsDatabaseEdit(DatabaseKind);
bool supportsDatabaseSqlDump(DatabaseKind, bool schema, bool withData = false);
QString exportDerbySchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportIgnite3Schema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportIgnite2Schema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportHsqlSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportTrinoSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
ConnectionProfile scopeDatabase(ConnectionProfile, const CatalogNode&);
DatabaseProperties loadDatabaseProperties(const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString alterDatabaseSql(const ConnectionProfile&, const CatalogNode&, const DatabaseProperties&);
void applyDatabaseProperties(const ConnectionProfile&, const CatalogNode&, const DatabaseProperties&, const Cancellation&);
QString databaseSearchRegexError(const QString& pattern, bool caseSensitive = false);
bool databaseSearchKindHasCode(const QString& kind);
DatabaseSearchResult searchDatabase(const ConnectionProfile&, const DatabaseSearchRequest&,
                                    const Cancellation&, const DatabaseProgress& = {});
DatabaseSearchResult searchDatabaseObjects(const ConnectionProfile&, const QString& database,
                                           const DatabaseSearchRequest&, const QString& cachePath,
                                           bool canRefresh, const Cancellation&, const DatabaseSearchHitSink& = {});
DatabaseDictionary loadDatabaseDictionary(const ConnectionProfile&, const QString& schema, const Cancellation&);
QString databaseDictionaryHtml(const DatabaseDictionary&, const Cancellation&);
QString diagnoseDatabaseDumpError(DatabaseKind kind, const QString& rawStderr);
QStringList sanitizeMysqlDumpArguments(DatabaseKind kind, const QStringList& args);
QStringList buildMySqlBatchedColumnsIntrospectionSql(const QString& schema,
                                                     const QStringList& tableNames,
                                                     int batchSize = 200);
struct RowCountEstimateQuery {
    QString sql;
    bool approximate = false;
};
RowCountEstimateQuery buildFastRowCountQuerySql(DatabaseKind kind, const CatalogNode& table);
QString diagnoseCliSharedLibraryError(const QString& stderrText);
QString buildTableLastModifiedQuerySql(DatabaseKind kind, const CatalogNode& table);
enum class TableQuickQueryKind {
    SelectTopRows,
    CountRows
};
QString buildTableQuickQuerySql(DatabaseKind kind,
                                const QString& selectedObject,
                                TableQuickQueryKind queryKind = TableQuickQueryKind::SelectTopRows,
                                int rowLimit = 100);
QString buildOracleColumnMetadataSearchSql(const QString& columnPattern,
                                           const QString& ownerSchema = {},
                                           bool caseSensitive = false,
                                           int maxRows = 500);
struct BatchDropDatabasesPlan {
    QStringList dropStatements;
    QStringList skippedSystemDatabases;
};
BatchDropDatabasesPlan buildBatchDropDatabasesSql(DatabaseKind kind,
                                                  const QStringList& databaseNames,
                                                  bool ifExists = true);
QString buildPostgresPartitionedTableStatsSql(const QString& schema, const QString& tableName);
QString buildPostgresDatabaseSizesSql(bool includeTemplates = false);
QString buildPostgresSchemaSizesSql(bool excludeSystemSchemas = true);
QString assembleChunkedObjectSource(const QStringList& chunks,
                                    int maxTotalBytes = 8 * 1024 * 1024,
                                    bool* truncated = nullptr);
struct FormattedTableStats {
    QString compactText;
    QString exactTooltip;
};
FormattedTableStats formatTableStatsCell(qint64 rowCount,
                                         qint64 dataBytes,
                                         qint64 indexBytes = -1);
QString buildOracleDbLinksCatalogSql(const QString& ownerSchema,
                                     bool includePublicLinks = false);
QString buildQuickObjectDdlPreviewSql(DatabaseKind kind,
                                      const QString& schema,
                                      const QString& objectName,
                                      const QString& objectKind = QStringLiteral("table"));

enum class MysqlDumpConsistencyMode {
    Auto = 0,
    SingleTransaction,
    LockTables,
    None
};

QStringList buildMysqlDumpTransactionFlags(MysqlDumpConsistencyMode mode,
                                           const QString& dominantTableEngine = {},
                                           bool flushLogs = false,
                                           int gtidPurgedMode = 0);

QString buildPgCronListJobsSql(bool includeRecentRuns = true);
QString buildPgCronScheduleJobSql(const QString& jobName,
                                  const QString& cronSchedule,
                                  const QString& commandSql,
                                  const QString& databaseName = {});
QString buildPgCronUnscheduleSql(const QString& jobNameOrId, bool byJobId = false);
QStringList buildDuckDbExtensionSql(const QString& extensionName,
                                    bool installIfMissing = true,
                                    const QString& repository = {});

QStringList buildMultiDatabaseBackupFlags(DatabaseKind kind,
                                          const QStringList& databases,
                                          bool allDatabases = false);

struct RestoreProgressSnapshot {
    double percent = 0.0;
    qint64 processedBytes = 0;
    qint64 totalBytes = 0;
    qint64 executedStatements = 0;
    qint64 etaSeconds = -1;
    QString formattedSummary;
};

RestoreProgressSnapshot computeRestoreProgressSnapshot(qint64 processedBytes,
                                                       qint64 totalBytes,
                                                       qint64 executedStatements,
                                                       qint64 elapsedMs);

struct SqliteExtensionValidationSpec {
    bool valid = false;
    QString normalizedPath;
    QString entryPoint;
    QString error;
};

SqliteExtensionValidationSpec validateSqliteExtensionSpec(const QString& extensionPath,
                                                            const QString& entryPoint = {});

QStringList buildSqlCipherSessionPragmaPlan(int kdfIter = 256000,
                                            int cipherPageSize = 4096,
                                            int cipherCompatibility = 4);

QString buildTdengineAllTablesCatalogSql(const QString& databaseName);

QString buildMysqlCollationsForCharsetSql(const QString& charsetName,
                                          bool mysql8OrNewer = true);
QString buildMysqlDuplicateDatabasePlanSql(const QString& sourceDb,
                                           const QString& targetDb,
                                           const QStringList& tableNames,
                                           bool copyData = true);

QString formatSqlServerIdentityClause(qint64 seed = 1, qint64 increment = 1);
QString buildSqlServerAllSchemasMetadataSql(const QString& columnNameFilter = {});
QString buildSqlServerBackupDatabaseSql(const QString& databaseName,
                                        const QString& backupDiskPath,
                                        bool differential = false,
                                        bool compression = true,
                                        bool copyOnly = true);
QString buildAzureSqlDatabasesCatalogSql(bool includeOffline = false);
QString buildViewColumnsCatalogSql(DatabaseKind kind,
                                   const QString& schema,
                                   const QString& viewName);
QString stripTrailingSemicolonsForOracleRpc(const QString& sql);

QString escapeLikePatternForDialect(DatabaseKind kind, const QString& rawLiteral);
bool isProxySqlAdminEndpoint(DatabaseKind kind,
                             int port,
                             const QString& serverVersionHint = {});
QString buildProxySqlAdminTablesCatalogSql(const QString& schema = QStringLiteral("main"));

int defaultPortForOceanBaseMode(DatabaseKind kind, bool viaObProxy = false);
int adaptOceanBasePortOnModeSwitch(int currentPort,
                                   DatabaseKind oldKind,
                                   DatabaseKind newKind,
                                   bool viaObProxy = false);
QString wrapSqlServerExecProcWithNocount(const QString& execSql);
QStringList postgresFallbackMaintenanceDatabases(const QString& configuredDatabase,
                                               const QString& username);
enum class SqlServerDatabaseState {
    Online = 0,
    Offline,
    Restoring,
    Recovering,
    Suspect,
    Emergency,
    Unknown
};
SqlServerDatabaseState classifySqlServerDatabaseState(const QString& stateDesc);
bool isSqlServerDatabaseBrowsable(SqlServerDatabaseState state);
bool isZeroDatePlaceholder(const QString& rawDateText);

bool canSwitchDatabaseInCurrentSession(DatabaseKind kind,
                                       bool inActiveTransaction,
                                       QString* reason = nullptr);
QStringList buildPostgresForceDropDatabaseSql(const QString& databaseName,
                                              int pgMajorVersion = 15);
QString resolveDatabaseNameOnReconnect(const QString& lastActiveDatabase,
                                       const QString& configuredDefaultDatabase);
QString buildPostgresDatabasesCatalogSql(bool showAllDatabases,
                                         bool showTemplates = false);
QString resolveColumnKeyBadgeRole(bool isPrimaryKey,
                                  bool isForeignKey,
                                  bool isUnique);

bool isProxySqlHostgroupLockError(const QString& serverError);
QString buildPostgresSafePreviewCastExpr(const QString& quotedColumn,
                                         const QString& columnType,
                                         int maxChars = 4000);
QStringList kingbaseFallbackDefaultDatabases(const QString& configuredDb);
QString buildStarRocksDropViewOrMViewSql(const QString& database,
                                         const QString& name,
                                         bool isMaterializedView);
bool starRocksTableSupportsRowUpdate(const QString& tableModel);
QString quoteDamengObjectPreservingCase(const QString& schema,
                                        const QString& tableName);
QString appendSqlServerTableHint(const QString& tableRefSql,
                                 const QString& hint = QStringLiteral("NOLOCK"));
bool canApplyClickHouseSessionSetting(bool readOnlySession,
                                      const QString& settingName);

bool postgresColumnTypeNeedsTextCastForLeft(const QString& columnType);
QString diagnoseMysqlCachingSha2PasswordError(const QString& serverError);
bool isPgDumpVersionCompatible(int toolMajorVersion, int serverMajorVersion);
int parsePgToolMajorVersion(const QString& versionOutput);
QString resolveRestoreTargetDatabase(const QString& selectedDatabase,
                                     const QString& profileDefaultDatabase,
                                     const QStringList& availableDatabases);
QStringList filterExportScopeDatabases(const QStringList& allDatabases,
                                       const QString& activeDatabase,
                                       bool exportAllDatabases = false);
QStringList normalizeBackupFileExtensions(const QStringList& rawExtensions);
bool validateLocalDumpOutputPath(const QString& localFilePath,
                                 QString* errorOut = nullptr);
struct BackupPreflightReport {
    bool ready = false;
    bool createdMissingDirectory = false;
    QStringList warnings;
    QString error;
    QString readableCommandSummary;
};
BackupPreflightReport validateAndPrepareBackupTarget(DatabaseKind kind,
                                                     const QString& outputFilePath,
                                                     const QString& binaryPath,
                                                     bool ensureParentDir = true);
bool isBackupProcessPotentiallyStuck(qint64 idleSecondsWithoutOutput,
                                     qint64 stallThresholdSeconds = 180);
QStringList buildOptimizedMySqlDumpArgs(const QString& database,
                                        const QStringList& tables = {},
                                        bool singleTransaction = true,
                                        bool quick = true,
                                        bool skipColumnStatistics = true,
                                        bool extendedInsert = true);
bool didDamengNativeExportSucceed(int exitCode,
                                  const QString& stdoutText,
                                  const QString& stderrText);
bool shouldSkipSlowResultMetadataLookup(DatabaseKind kind,
                                        int columnCount,
                                        bool fastExecuteMode = true);
QString buildVitessSafeTablesCatalogSql(const QString& keyspace);
QString formatAccurateTableSizeAndRows(qint64 exactRowCount,
                                       qint64 estimatedRowCount,
                                       qint64 dataBytes);
QString diagnoseMySqlRestoreExitCode(int exitCode, const QString& stderrText);
bool validateCrossDialectBackupOptions(DatabaseKind kind,
                                       const QString& format,
                                       bool includeSchema,
                                       bool includeData,
                                       QString* errorOut = nullptr);
struct CrossDbExportBatchPlan {
    int batchSize = 1000;
    int totalBatches = 0;
    bool useExplicitCheckpoint = true;
};
CrossDbExportBatchPlan planChunkedCrossDbExportBatches(qint64 totalRows, int requestedBatchSize = 1000);

struct ErrorObjectReference {
    QString schema;
    QString object;
    QString kindHint;
    bool valid() const { return !object.trimmed().isEmpty(); }
    QString displayName() const { return schema.isEmpty() ? object : (schema + QLatin1Char('.') + object); }
};
ErrorObjectReference extractErrorObjectReference(const QString& errorMessage);
}
