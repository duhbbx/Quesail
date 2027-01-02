// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <QMap>
#include "cancellation.hpp"
#include "cloud_auth.hpp"
#include "estimated_plan.hpp"
#include "database_types.hpp"
#include "connection_options.hpp"
#include "sql_analysis.hpp"
#include "sql.hpp"
#include "query_trace.hpp"
#include <QMetaType>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <atomic>
#include <memory>
#include <optional>
#include <tuple>

namespace quesail {
enum class ConnectionEnvironment { Unspecified, Development, Testing, Staging, Production };

inline QString connectionEnvironmentKey(ConnectionEnvironment env) {
    switch (env) {
    case ConnectionEnvironment::Development: return QStringLiteral("dev");
    case ConnectionEnvironment::Testing: return QStringLiteral("test");
    case ConnectionEnvironment::Staging: return QStringLiteral("staging");
    case ConnectionEnvironment::Production: return QStringLiteral("prod");
    case ConnectionEnvironment::Unspecified: break;
    }
    return {};
}

inline QString connectionEnvironmentLabel(ConnectionEnvironment env) {
    switch (env) {
    case ConnectionEnvironment::Development: return QStringLiteral("开发");
    case ConnectionEnvironment::Testing: return QStringLiteral("测试");
    case ConnectionEnvironment::Staging: return QStringLiteral("预发");
    case ConnectionEnvironment::Production: return QStringLiteral("生产");
    case ConnectionEnvironment::Unspecified: break;
    }
    return QStringLiteral("未指定");
}

inline ConnectionEnvironment connectionEnvironmentFromKey(const QString &key) {
    const auto lower = key.trimmed().toLower();
    if (lower == QLatin1String("dev") || lower == QLatin1String("development"))
        return ConnectionEnvironment::Development;
    if (lower == QLatin1String("test") || lower == QLatin1String("testing"))
        return ConnectionEnvironment::Testing;
    if (lower == QLatin1String("staging") || lower == QLatin1String("pre"))
        return ConnectionEnvironment::Staging;
    if (lower == QLatin1String("prod") || lower == QLatin1String("production"))
        return ConnectionEnvironment::Production;
    return ConnectionEnvironment::Unspecified;
}

struct ConnectionProfile {
    QString groupId,notes;
    ConnectionEnvironment environment = ConnectionEnvironment::Unspecified;
    AdvancedConnectionOptions advanced;
    SslConnectionOptions ssl;
    SshConnectionOptions ssh;
    QVector<SshConnectionOptions> sshJumps; // Resolved runtime credentials in jump order.
    HttpConnectionOptions http;
    ConnectionProxyOptions proxy;
    OracleConnectionOptions oracle;
    SqliteConnectionOptions sqlite;
    DuckDbConnectionOptions duckdb;
    RedisConnectionOptions redis;
    ObjectStorageConnectionOptions objectStorage;
    CommConnectionOptions comm;
    KubernetesConnectionOptions kubernetes;
    LdapConnectionOptions ldap;
    CloudAuthSpec cloudAuth;
    SecretReference secretReference;
    int interSystemsAtelierPort = 0;
    bool interSystemsAtelierTls = true;
    QString jdbcDriverJar, jdbcDriverClass, jdbcConnectionUrl, sqlDialectOverride, cacheJava, bigQueryLocation, bigQueryMaxBilled;
    QString mongoAuthDatabase, databendWarehouse, kafkaSasl, cnosTenant, tdWsLibrary, hiveHttpPath, hivePrincipal, hiveJava, hiveKrb5Config, cassandraConsistency, cassandraContactPoints, cassandraLocalDc, cassandraSecureBundle, firebirdEmbeddedRoot;
    bool h2File = false, firebirdEmbedded = false, iotdbTable = false;
    QString credentialStorePath; // Runtime workspace binding; never serialized.
    QString sparkJdbcSchema; // Non-null when database is a runtime Spark catalog.
    bool secretsLoaded=false;
    bool savePassword=false;
    // Runtime transport endpoint. Never serialized or entered in the settings form.
    enum class ConnectionScope { Global = 0, Project = 1 };
    struct ConnectionProject {
        QString id, name, description, badgeColorKey, linkedRepoPath;
        bool showGlobalConnections = true;
        bool defaultReadOnly = false;
        bool lockScopeTransfer = false;
        bool highlightWindowAccent = false;
        qint64 createdMs = 0, lastOpenedMs = 0;
        bool operator==(const ConnectionProject &o) const {
            return std::tie(id, name, description, badgeColorKey, linkedRepoPath,
                            showGlobalConnections, defaultReadOnly, lockScopeTransfer,
                            highlightWindowAccent, createdMs, lastOpenedMs) ==
                   std::tie(o.id, o.name, o.description, o.badgeColorKey, o.linkedRepoPath,
                            o.showGlobalConnections, o.defaultReadOnly, o.lockScopeTransfer,
                            o.highlightWindowAccent, o.createdMs, o.lastOpenedMs);
        }
        bool operator!=(const ConnectionProject &o) const { return !(*this == o); }
    };
    ConnectionScope scope = ConnectionScope::Global;
    QString projectId;
    bool firebirdSnapshotReads = false; // Per-operation isolation for read-only SQL export.
    QString transportHost;
    int transportPort=0;
    QString id, name, host = "localhost", database, user, password;
    DatabaseKind driver = DatabaseKind::SQLite;
    DatabaseVersion version = DatabaseVersion::Auto, detectedVersion = DatabaseVersion::Unknown;
    QString serverVersion;
    CredentialSource credentialSource = CredentialSource::Prompt;
    QString credentialContainer, credentialVariable;
    int port = 5432;
    bool readOnly = false;
    bool tls = true;
    bool operator==(const ConnectionProfile& p)const {
        return std::tie(environment,advanced,ssl,ssh,http,proxy,oracle,sqlite,duckdb,redis,objectStorage,comm,kubernetes,ldap,cloudAuth,secretReference,interSystemsAtelierPort,interSystemsAtelierTls,jdbcDriverJar,jdbcDriverClass,jdbcConnectionUrl,sqlDialectOverride,cacheJava,bigQueryLocation,bigQueryMaxBilled,mongoAuthDatabase,databendWarehouse,kafkaSasl,cnosTenant,tdWsLibrary,hiveHttpPath,hivePrincipal,hiveJava,hiveKrb5Config,cassandraConsistency,cassandraContactPoints,cassandraLocalDc,cassandraSecureBundle,firebirdEmbeddedRoot,sparkJdbcSchema,h2File,firebirdEmbedded,iotdbTable,savePassword,notes,groupId,scope,projectId,id,name,host,database,user,password,driver,version,detectedVersion,serverVersion,credentialSource,credentialContainer,credentialVariable,port,readOnly,tls,firebirdSnapshotReads)==std::tie(p.environment,p.advanced,p.ssl,p.ssh,p.http,p.proxy,p.oracle,p.sqlite,p.duckdb,p.redis,p.objectStorage,p.comm,p.kubernetes,p.ldap,p.cloudAuth,p.secretReference,p.interSystemsAtelierPort,p.interSystemsAtelierTls,p.jdbcDriverJar,p.jdbcDriverClass,p.jdbcConnectionUrl,p.sqlDialectOverride,p.cacheJava,p.bigQueryLocation,p.bigQueryMaxBilled,p.mongoAuthDatabase,p.databendWarehouse,p.kafkaSasl,p.cnosTenant,p.tdWsLibrary,p.hiveHttpPath,p.hivePrincipal,p.hiveJava,p.hiveKrb5Config,p.cassandraConsistency,p.cassandraContactPoints,p.cassandraLocalDc,p.cassandraSecureBundle,p.firebirdEmbeddedRoot,p.sparkJdbcSchema,p.h2File,p.firebirdEmbedded,p.iotdbTable,p.savePassword,p.notes,p.groupId,p.scope,p.projectId,p.id,p.name,p.host,p.database,p.user,p.password,p.driver,p.version,p.detectedVersion,p.serverVersion,p.credentialSource,p.credentialContainer,p.credentialVariable,p.port,p.readOnly,p.tls,p.firebirdSnapshotReads);
    }
    bool operator!=(const ConnectionProfile& p)const{return !(*this==p);}
};
using ConnectionScope = ConnectionProfile::ConnectionScope;
using ConnectionProject = ConnectionProfile::ConnectionProject;
struct ConnectionGroup { QString id, name, projectId; };
struct WorkspaceProfiles {
    QVector<ConnectionProfile> connections;
    QVector<ConnectionGroup> groups;
    QVector<ConnectionProject> projects;
    QString activeProjectId;
    bool hasProjectMetadata = false;
};
enum class TransactionState { Idle, Active, Failed, Unknown, Unavailable };
enum class TransactionAction { None, Begin, Commit, Rollback };
struct BoundQueryMarker {
    int begin, end, valueIndex; // Relative UTF-8 offsets in original SQL.
};
struct BoundQueryStatement {
    int index = 0;
    QString original, sql;
    QVector<QVariant> values;
    QVector<BoundQueryMarker> markers;
};
struct RedisScanRequest {
    QByteArray cursor = "0";
    QByteArray pattern;
    enum class Scope { Key, Value, KeyOrValue };
    Scope scope = Scope::Key;
    QByteArray valueContains, type;
    bool persistentOnly = false;
    bool includeMetadata = false;
};
struct RedisValuePage {
    QByteArray cursor;
    QByteArray minimumScore, maximumScore;
    bool descending = false;
    bool streamGroups = false;
    QByteArray memberContains;
    int stringPreviewBytes = 0;
};
enum class RedisOperation {
    Snapshot, Edit, Expire, Remove, Restore, Info, Topology, Analyze, Monitor,
    SlowLog, PubSubOpen, PubSubSubscribe, PubSubRead, PubSubPublish, Create, RemoveMember,
    FlushDatabase, FlushInstance, DatabaseProperties
};
enum class RedisEditKind {
    String, HashField, ListItem, SetMember, SortedMember, StreamEntry,
    TairString, TairHashField, TairZsetMember, TairDoc, TairGisField,
    TairBloomItem, TairRoaringBit, TairCpcItem
};
struct RedisKeySnapshot {
    QByteArray key, dump;
    qint64 expiresAtMs = -1;
};
struct RedisOperationRequest {
    RedisOperation operation = RedisOperation::Info;
    RedisEditKind editKind = RedisEditKind::String;
    QVector<QByteArray> keys;
    QVector<RedisKeySnapshot> entries;
    QByteArray field, value, score, pattern;
    qint64 number = 0;
    qint64 fieldTtlSeconds = 0;
    qint64 version = -1;
};
struct QueryExecutionOptions {
    QString sessionId;
    bool autoCommit=true,explain=false,analyzeOnly=false;
    TransactionAction transaction=TransactionAction::None;
    QString schema;
    std::optional<QByteArray> redisKey;
    RedisValuePage redisValuePage;
    std::optional<RedisScanRequest> redisScan;
    std::optional<RedisOperationRequest> redisOperation;
    QVector<BoundQueryStatement> bindings;
    bool traceStatements = false;
    bool trackSessionDatabase = false;
    bool confirmedRedisFlush = false;
    bool trackResultSource = false;
    bool deferResultSource = false;
    quint64 executionId = 0;
    bool allowExplicitColumnResultEditing = true;
    int statementLimit = sql::defaultQueryStatements;
    bool atomicScript = false;
    bool continueOnError = false;
    QString cassandraConsistency;
    QByteArray pageCursor;
    std::optional<SqlTraceContextConfig> traceContext;
};
struct QueryLimits {
    static constexpr int kMinRows = 1;
    static constexpr int kMaxRows = 100000;
    static constexpr qint64 kMinBytes = 128;
    static constexpr qint64 kMaxJdbcBytes = 48 * 1024 * 1024;
    static constexpr qint64 kMaxMetadataBytes = 64 * 1024 * 1024;
    static constexpr int kMinCellBytes = 1;
    static constexpr int kMaxCellBytes = 1024 * 1024;

    int maxRows = 1000;
    qint64 maxBytes = 16 * 1024 * 1024;
    int maxCellBytes = 64 * 1024;
    bool rejectInvalidTextEncoding = false;
    bool collectServerOutput = false;

    constexpr bool isValid() const noexcept {
        return maxRows >= kMinRows && maxRows <= kMaxRows &&
               maxBytes >= kMinBytes &&
               maxCellBytes >= kMinCellBytes && maxCellBytes <= kMaxCellBytes;
    }

    constexpr QueryLimits clamped() const noexcept {
        QueryLimits out = *this;
        out.maxRows = out.maxRows < kMinRows ? kMinRows : (out.maxRows > kMaxRows ? kMaxRows : out.maxRows);
        out.maxBytes = out.maxBytes < kMinBytes ? kMinBytes : out.maxBytes;
        out.maxCellBytes = out.maxCellBytes < kMinCellBytes
                               ? kMinCellBytes
                               : (out.maxCellBytes > kMaxCellBytes ? kMaxCellBytes : out.maxCellBytes);
        return out;
    }

    static constexpr QueryLimits forMetadata(int rows = 10000,
                                             qint64 bytes = kMaxMetadataBytes,
                                             int cellBytes = kMaxCellBytes) noexcept {
        QueryLimits lim;
        lim.maxRows = rows;
        lim.maxBytes = bytes;
        lim.maxCellBytes = cellBytes;
        return lim.clamped();
    }

    static constexpr QueryLimits forDdl(int rows = 1000,
                                        qint64 bytes = kMaxMetadataBytes) noexcept {
        QueryLimits lim;
        lim.maxRows = rows;
        lim.maxBytes = bytes;
        lim.maxCellBytes = kMaxCellBytes;
        return lim.clamped();
    }

    QString validationDetail() const {
        return QStringLiteral("maxRows=%1 (%2..%3), maxBytes=%4 (>=%5), maxCellBytes=%6 (%7..%8)")
            .arg(maxRows)
            .arg(kMinRows)
            .arg(kMaxRows)
            .arg(maxBytes)
            .arg(kMinBytes)
            .arg(maxCellBytes)
            .arg(kMinCellBytes)
            .arg(kMaxCellBytes);
    }
};
enum class CachedRecordKind { None, EtcdKey, EtcdV2Key, ZooKeeperNode, ConsulKey, NacosConfig, NacosHistory };

struct QueryResult {
    QVector<QueryResult> moreResults;
    QStringList columns;
    // Aligned with columns; empty entries mean the driver has no declared type.
    QStringList columnTypes;
    // Reported by the actual JDBC session when a custom driver returns the result.
    QString jdbcProduct;
    QVector<quint32> columnTableOids;
    QMap<QString,QString> postgresOutputSettings;
    QVector<QVector<QVariant>> rows;
    QString error;
    QByteArray redisNextCursor;
    QString redisType;
    std::optional<qint64> redisTtlMs;
    std::optional<int> redisSelectedDatabase;
    QVector<RedisKeySnapshot> redisSnapshots;
    QByteArray redisRawValue;
    QString title;
    QVector<std::optional<QByteArray>> redisMembers;
    std::optional<qint64> redisValueLength, redisKeyCount;
    qint64 affectedRows = 0, elapsedMs = 0, cachedBytes = 0;
    bool truncated = false, cancelled = false, cellTruncated = false;
    bool executionUnknown = false; // Submission succeeded or may have succeeded before transport failed.
    CachedRecordKind cachedRecordKind = CachedRecordKind::None;
    QVariantMap vectorRecordScope;
    QString vectorReadToken;
    int nativeNextPage = 0;
    int statementIndex = -1;
    QByteArray nextPageCursor;
    QString nextPageCursorKind;
    QStringList serverMessages;
    bool serverMessagesTruncated = false;
    QueryStageTimings stageTimings;
    QString traceId, traceparent;
};
struct EditableQuerySnapshot;
struct QueryDataSource {
    QString database, schema, object, filter, sourceSql;
    std::shared_ptr<const EditableQuerySnapshot> editableSnapshot = {};
};
struct QueryOutcome {
    QString profileId,database,sessionId;
    quint64 executionId = 0;
    bool explained=false,analyzedOnly=false,metadataChanged=false,sessionContextChanged=false;
    bool catalogChanged=false; // Successful DDL visible to a separate session.
    QString sessionDatabase; // Actual database after a tracked USE on the query session.
    QVariantMap sessionLanguagePatch; // Live session SQL mode/extension patch for compiler sync.
    TransactionAction transactionAction=TransactionAction::None;
    QVector<QueryResult> results;
    QStringList statements;
    std::optional<QueryDataSource> dataSource;
    QVector<std::optional<QueryDataSource>> resultDataSources;
    QVector<QueryStatementTrace> statementTrace;
    TransactionState transactionState=TransactionState::Idle;
    int executedStatements=0,failedStatement=-1;
    int failedStatements = 0;
    bool sessionClosed=false;
    QString sshHostKey,sshFingerprint;
    bool sshHostKeyMismatch=false;
    int sshHostKeyHop=-1;
    QString serverVersion;
    DatabaseVersion detectedVersion = DatabaseVersion::Unknown;
    QueryResult result;
    QStringList tables;
    SqlExecutionAnalysis analysis;
    EstimatedPlan estimatedPlan;
    int attemptedStatements=0; // Original statements actually handed to a driver.
    bool scriptCommitted = false, scriptRolledBack = false;
    CatalogDatabaseSet committedCatalogDatabases;
    QString traceId, traceparent;
};
}
Q_DECLARE_METATYPE(quesail::QueryResult)
Q_DECLARE_METATYPE(quesail::QueryOutcome)
