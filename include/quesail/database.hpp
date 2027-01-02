// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "driver_packages.hpp"
#include "types.hpp"
#include <functional>
#include <stdexcept>

namespace quesail {
struct CatalogNode;
struct CatalogResult;
struct NamespaceResult;
enum class DriverTraitId : quint16;
enum class OracleInputKind { Number, Blob, Clob, NationalClob };
struct OracleInput {
    OracleInputKind kind;
    QByteArray bytes;
};
enum class JdbcMetadata : quint8 {
    Schemas, Tables, Columns, PrimaryKeys, Functions, Procedures,
    CurrentSchema = 6, ExportedKeys = 7, CurrentCatalog = 8, FunctionColumns = 9, ProcedureColumns = 10,
    SpannerDatabaseDdl = 11, ImportedKeys = 12, Indexes = 13,
    AccessTables = 14, AccessQueries = 15, AccessProperties = 16, PhoenixTablePermissions = 17, TransactionSupport = 18,
    GenericCapabilities = 19, GenericSchemas = 20, GenericRelations = 21, GenericColumns = 22,
    GenericPrimaryKeys = 23, GenericIndexes = 24, GenericForeignKeys = 25,
    GenericFunctions = 26, GenericProcedures = 27, GenericFunctionColumns = 28, GenericProcedureColumns = 29,
    TransactionalDdl = 30
};
enum class IrisSourceAction : quint8 { ReadMethod, SaveMethod, CompileMethod, ReadTrigger, SaveTrigger, CompileTrigger, ReadQuery, SaveQuery, CompileQuery, ExportDdl, ValidateIndexes, TuneCacheTable };
struct IrisSourceRequest {
    IrisSourceAction action=IrisSourceAction::ReadMethod;
    QString className,memberName,expectedBody,body;
};
struct JdbcTypedParameter {
    int type = 0; // java.sql.Types
    QVariant value;
};
struct JdbcCallParameter {
    QString name, typeName;
    int type = 0; // java.sql.Types
    bool input = false, output = false;
    QVariant value;
};

enum class JdbcDebugAction : quint8 { Inspect, Start, Refresh, Continue, StepInto, StepOver, StepOut, Stop };
struct JdbcDebugRequest {
    JdbcDebugAction action = JdbcDebugAction::Inspect;
    QString invocation;
    qint64 objectId = 0;
    int subprogramId = 0, version = 0;
    QVector<int> lines;
};
struct JdbcDebugState {
    bool active = false;
    qint64 objectId = 0;
    int subprogramId = 0, line = 0;
    QVector<QVector<QVariant>> frames, variables;
};

struct CqlTraceResult;

struct CqlPage {
    QueryResult result;
    QByteArray nextState;
};

struct BatchExecutionResult {
    int succeeded = 0;
    int failedIndex = -1; // 0-based index of first failing statement (-1 if none)
    QString error;
    bool cancelled = false;
    bool supported = true; // false => caller falls back to per-statement execute()
};

class Database {
public:
    using Progress = std::function<void(double percentage, qint64 rowsProcessed, qint64 totalRows)>;
protected:
    using Preview = std::function<void(const QueryResult &)>;
    Preview preview_;
    Progress progress_;
    bool definitionMode_=false;
public:
    void setProgress(Progress cb) { progress_ = std::move(cb); }
    struct ProgressGuard {
        Database &db;
        explicit ProgressGuard(Database &d, Progress cb) : db(d) { db.setProgress(std::move(cb)); }
        ~ProgressGuard() { db.setProgress({}); }
        ProgressGuard(const ProgressGuard &) = delete;
        ProgressGuard &operator=(const ProgressGuard &) = delete;
    };
    virtual ~Database() = default;
    virtual QueryResult execute(const QString&, QueryLimits, const Cancellation&) = 0;
    virtual BatchExecutionResult executeBatch(const QStringList& statements, const Cancellation& token) {
        Q_UNUSED(statements);
        Q_UNUSED(token);
        BatchExecutionResult r;
        r.supported = false;
        return r;
    }
    virtual BatchExecutionResult executePreparedBatch(
        const QString& sql,
        const QVector<QVector<QVariant>>& paramRows,
        const Cancellation& token = {}) {
        Q_UNUSED(sql);
        Q_UNUSED(paramRows);
        Q_UNUSED(token);
        BatchExecutionResult r;
        r.supported = false;
        return r;
    }
    virtual QueryResult executeAgentRead(const QString&, QueryLimits, const Cancellation&,
                                         const QVector<QVariant>& = {}) {
        throw std::runtime_error("This driver has no restricted read-only SQL executor.");
    }
    virtual QueryResult executeBound(const QString&,const QVector<QVariant>&,QueryLimits,const Cancellation&) {
        throw std::runtime_error("此驱动尚未实现参数绑定");
    }
    virtual QueryResult executeJdbcPage(const QString&, const QVector<QVariant>&, int, QueryLimits,
                                        const Cancellation&) {
        throw std::runtime_error("此驱动没有通用 JDBC 分页接口");
    }
    virtual QueryResult executeJdbcWithWarnings(const QString&, const QVector<QVariant>&, QueryLimits,
                                                const Cancellation&) {
        throw std::runtime_error("此驱动没有通用 JDBC 会话跟踪接口");
    }
    virtual QueryResult executeJdbcCall(const QString&, const QVector<JdbcCallParameter>&, QueryLimits,
                                        const Cancellation&, bool collectWarnings = false) {
        Q_UNUSED(collectWarnings);
        throw std::runtime_error("此驱动没有 JDBC 例程调用接口");
    }
    virtual JdbcDebugState jdbcDebug(const JdbcDebugRequest&, const Cancellation&) {
        throw std::runtime_error("此驱动没有 JDBC 调试接口");
    }
    virtual QueryResult readPreparedPlan(const QString&, QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动未提供预编译执行计划");
    }
    QueryResult executeWithPreview(const QString &, const QVector<QVariant> *, QueryLimits,
                                   const Cancellation &, Preview);
    // Schema editors may submit one compound CREATE TRIGGER to the native driver.
    QueryResult executeDefinition(const QString&,QueryLimits,const Cancellation&,
                                  const QVector<QVariant>& values = {});
    virtual TransactionState transactionState()const{return TransactionState::Unknown;}
    virtual bool healthy()const{return true;}
    virtual void setAutoCommit(bool){}
    virtual void setJdbcSerializable(const Cancellation&) {
        throw std::runtime_error("此驱动不支持 JDBC 可串行化事务。");
    }
    virtual void setQuerySchema(const QString&,const Cancellation&) {
        throw std::runtime_error("此驱动不支持客户端 Schema 切换");
    }
    virtual QueryResult transaction(TransactionAction,const Cancellation&);
    virtual CatalogResult nativeCatalog(const CatalogNode&,const Cancellation&);
    virtual CqlPage readCqlPage(const QString&, const QVector<QVariant>&, const QByteArray&,
                                QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动不提供 CQL 分页");
    }
    virtual void setCqlConsistency(const QString&, const Cancellation&) {}
    virtual CqlTraceResult executeCqlTraced(const QString&, const QVector<QVariant>&,
                                            QueryLimits, const Cancellation&);
    virtual QueryResult jdbcMetadata(JdbcMetadata, const QString&, const QString&, QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 JDBC 元数据");
    }
    virtual NamespaceResult dropDb2Schema(const QString&, const Cancellation&);
    virtual QString readDb2SchemaDdl(const QString&, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 Db2 结构导出");
    }
    virtual QString readDb2TableDdl(const QString&, const QString&, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 Db2 表结构导出");
    }
    virtual QueryResult irisSource(const IrisSourceRequest&,const Cancellation&) {
        throw std::runtime_error("此驱动未提供 IRIS 源码访问");
    }
    virtual QueryResult redisKeys(QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 Redis 键列表");
    }
    virtual QueryResult redisScan(const RedisScanRequest&, QueryLimits, const Cancellation&) {
        throw std::runtime_error("此驱动未提供 Redis 游标扫描");
    }
    virtual QueryResult redisOperation(const RedisOperationRequest&, QueryLimits, const Cancellation&,
                                       const std::function<void(const QueryResult&)> & = {}) {
        throw std::runtime_error("此驱动不支持 Redis 工作台操作");
    }
    virtual QueryResult redisPreview(const QByteArray&, QueryLimits, const Cancellation&, const RedisValuePage& = {}) {
        throw std::runtime_error("此驱动未提供 Redis 键预览");
    }
    virtual void *queryTrait(DriverTraitId) { return nullptr; }
    bool hasTrait(DriverTraitId id) { return queryTrait(id) != nullptr; }
    template <typename TraitT>
    TraitT *asTrait() {
        return static_cast<TraitT *>(queryTrait(TraitT::kTraitId));
    }
    virtual QStringList tables() = 0;
    virtual QString serverVersion() = 0;

    bool isMetadataFeatureDisabled(quint8 bit) const noexcept {
        return bit < 64 && ((metadataDisabledMask_.load(std::memory_order_relaxed) & (quint64{1} << bit)) != 0);
    }
    void disableMetadataFeature(quint8 bit) const noexcept {
        if (bit < 64)
            metadataDisabledMask_.fetch_or(quint64{1} << bit, std::memory_order_relaxed);
    }
    void resetMetadataFeatureOverrides() const noexcept {
        metadataDisabledMask_.store(0, std::memory_order_relaxed);
    }

private:
    mutable std::atomic<quint64> metadataDisabledMask_{0};
};
struct DriverInfo {
    DatabaseKind id;
    QString name, provider, status;
    bool ready;
    int defaultPort;
    DriverTier tier = DriverTier::BuiltinNative;
    DriverComponentKind componentKind = DriverComponentKind::None;
};
bool isMySqlExpiredPasswordError(unsigned int errorCode, const QString &message);
QString mysqlChangeExpiredPasswordSql(const QString &newPassword);
QString normalizePostgresClientEncoding(const QString &charset);
QByteArray encodeClientText(const QString &charset, const QString &text);
QString decodeClientText(const QString &charset, const QByteArray &bytes);
quint32 effectiveOracleCallTimeoutMs(int readTimeoutSeconds);
bool isMdnsLocalHostname(const QString &hostname);
QStringList cachedHostAddressLookup(const QString &hostname, int ttlMs = 30000);
void invalidateCachedHostAddress(const QString &hostname = {});
void seedCachedHostAddressForTest(const QString &hostname, const QStringList &addresses, int ttlMs = 30000);
bool isTransientDisconnectError(const QString &errorMessage);
int computeReconnectBackoffMs(int attempt, int baseMs = 500, int maxMs = 15000);
QString normalizeIndentedInListSql(const QString &sql);
QString normalizeIanaTimeZone(const QString &timeZone);
bool isUnknownDatabaseError(const QString &errorMessage, QString *missingDatabaseOut = nullptr);
struct DuckDbVersionMismatchHint {
    bool detected = false;
    QString fileStorageVersion;
    QString supportedVersion;
    QString remediation;
};
DuckDbVersionMismatchHint diagnoseDuckDbVersionMismatch(const QString &errorMessage);
bool isPostgresScramAuthError(const QString &errorMessage);
bool parseMysqlOkPacketTolerant(const QByteArray &payload,
                                quint64 *affectedRows = nullptr,
                                quint64 *lastInsertId = nullptr,
                                QString *infoOut = nullptr);
bool isMacOsLocalNetworkBlockedError(const QString &errorMessage);
bool isTlsCertificateTrustError(const QString &errorMessage);
bool isOracleUncleanShutdownError(const QString &errorMessage);
QString buildClientEncodingInitSql(DatabaseKind kind, const QString &encoding);
bool requiresSessionReconnectBeforeRetry(const QString &errorMessage);
bool isReadOnlyDemotionError(const QString &errorMessage);
QString normalizeAzureSqlLoginUser(const QString &host, const QString &username);
bool isAzureSqlServerNameMismatchError(const QString &errorMessage);
bool isExternalBrowserSsoUnavailableError(const QString &errorMessage);
bool isPostQuantumTlsUnsupportedError(const QString &errorMessage);
QString decodeLegacySingleByteText(const QByteArray &bytes, const QString &charsetName);
QVector<DriverInfo> driverRegistry();
QVector<DatabaseKind> availableDrivers();
bool hasNativeDriverCompiled(DatabaseKind kind);
std::unique_ptr<Database> connectDatabase(const ConnectionProfile&);
}
Q_DECLARE_METATYPE(quesail::OracleInput)
Q_DECLARE_METATYPE(quesail::JdbcTypedParameter)
