#include "quesail/worker_protocol.hpp"

#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/health_inspection.hpp"
#include "quesail/server_tools.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql_policy_guard.hpp"
#include "quesail/table_design.hpp"
#include "quesail/version.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

namespace quesail {
namespace {

constexpr int kMaxQueryRowsLimit = 100000;
constexpr qint64 kMaxQueryBytesLimit = 16 * 1024 * 1024;
constexpr int kMaxQueryCellBytesLimit = 1024 * 1024;
constexpr int kMaxScriptStatements = 200;
constexpr int kMaxSchemaNamespaces = 50;
constexpr int kMaxSchemaTables = 200;
constexpr int kMaxSlowSqlLimit = 500;
constexpr int kMaxConcurrentClients = 128;

QJsonObject makeRpcErrorObject(const QJsonValue &id,
                               int code,
                               const QString &message,
                               const QJsonValue &data = QJsonValue()) {
    QJsonObject errObj{
        {QStringLiteral("code"), code},
        {QStringLiteral("message"), message},
    };
    if (!data.isUndefined() && !data.isNull())
        errObj.insert(QStringLiteral("data"), data);
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id.isUndefined() ? QJsonValue::Null : id},
        {QStringLiteral("error"), errObj},
    };
}

QJsonObject makeRpcSuccessObject(const QJsonValue &id, const QJsonValue &result) {
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id.isUndefined() ? QJsonValue::Null : id},
        {QStringLiteral("result"), result},
    };
}

bool isValidRpcId(const QJsonValue &id) {
    if (id.isString())
        return !id.toString().isEmpty();
    if (id.isDouble())
        return std::isfinite(id.toDouble());
    return false;
}

QJsonValue cellToJson(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue::Null;
    switch (value.userType()) {
    case QMetaType::Bool:
        return QJsonValue(value.toBool());
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
        return QJsonValue(static_cast<qint64>(value.toLongLong()));
    case QMetaType::ULongLong: {
        const qulonglong raw = value.toULongLong();
        if (raw <= static_cast<qulonglong>(std::numeric_limits<qint64>::max()))
            return QJsonValue(static_cast<qint64>(raw));
        return QJsonValue(value.toString());
    }
    case QMetaType::Double:
    case QMetaType::Float: {
        const double number = value.toDouble();
        return std::isfinite(number) ? QJsonValue(number) : QJsonValue(value.toString());
    }
    case QMetaType::QByteArray:
        return QJsonValue(QString::fromLatin1(value.toByteArray().toBase64()));
    default:
        return QJsonValue::fromVariant(value);
    }
}

bool isReadOnlySqlStatement(const QString &sql, sql::Dialect dialect) {
    const QByteArray bytes = sql.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())), dialect);
    if (!lexed.diagnostics.empty())
        return false;

    static const QSet<QString> readHeads{
        QStringLiteral("SELECT"),   QStringLiteral("WITH"),   QStringLiteral("SHOW"),
        QStringLiteral("DESCRIBE"), QStringLiteral("DESC"),   QStringLiteral("EXPLAIN"),
        QStringLiteral("VALUES"),   QStringLiteral("TABLE"),
    };
    static const QSet<QString> forbiddenKeywords{
        QStringLiteral("INSERT"),   QStringLiteral("UPDATE"),   QStringLiteral("DELETE"),
        QStringLiteral("MERGE"),    QStringLiteral("UPSERT"),   QStringLiteral("REPLACE"),
        QStringLiteral("CREATE"),   QStringLiteral("ALTER"),    QStringLiteral("DROP"),
        QStringLiteral("TRUNCATE"), QStringLiteral("RENAME"),   QStringLiteral("GRANT"),
        QStringLiteral("REVOKE"),   QStringLiteral("CALL"),     QStringLiteral("EXEC"),
        QStringLiteral("EXECUTE"),  QStringLiteral("COPY"),     QStringLiteral("ATTACH"),
        QStringLiteral("DETACH"),   QStringLiteral("VACUUM"),   QStringLiteral("LOAD"),
        QStringLiteral("IMPORT"),   QStringLiteral("RESET"),    QStringLiteral("PURGE"),
        QStringLiteral("DISCARD"),  QStringLiteral("INTO"),     QStringLiteral("OUTFILE"),
        QStringLiteral("DUMPFILE"),
    };

    QString firstWord;
    bool hasEquals = false;
    for (const auto &token : lexed.tokens) {
        if (token.kind == sql::TokenKind::Comment)
            continue;
        const QString text = QString::fromUtf8(bytes.constData() + token.begin,
                                               static_cast<int>(token.end - token.begin));
        if (token.kind == sql::TokenKind::Symbol && text.contains(QLatin1Char('='))) {
            hasEquals = true;
            continue;
        }
        if (token.kind != sql::TokenKind::Word)
            continue;
        const QString upper = text.toUpper();
        if (firstWord.isEmpty())
            firstWord = upper;
        if (forbiddenKeywords.contains(upper))
            return false;
    }

    if (firstWord.isEmpty())
        return false;
    if (firstWord == QLatin1String("PRAGMA"))
        return !hasEquals;
    return readHeads.contains(firstWord);
}

QString inspectionCategoryKey(InspectionCategory category) {
    switch (category) {
    case InspectionCategory::Configuration:
        return QStringLiteral("configuration");
    case InspectionCategory::Performance:
        return QStringLiteral("performance");
    case InspectionCategory::LocksAndSessions:
        return QStringLiteral("locks_and_sessions");
    case InspectionCategory::StorageAndBloat:
        return QStringLiteral("storage_and_bloat");
    case InspectionCategory::SecurityCompliance:
        return QStringLiteral("security_compliance");
    }
    return QStringLiteral("configuration");
}

QString inspectionSeverityKey(InspectionSeverity severity) {
    switch (severity) {
    case InspectionSeverity::Pass:
        return QStringLiteral("pass");
    case InspectionSeverity::Info:
        return QStringLiteral("info");
    case InspectionSeverity::Warning:
        return QStringLiteral("warning");
    case InspectionSeverity::Critical:
        return QStringLiteral("critical");
    }
    return QStringLiteral("info");
}

QJsonObject serializeBlockingNode(const DbBlockingNode &node) {
    QJsonArray children;
    for (const auto &child : node.children)
        children.append(serializeBlockingNode(child));
    return QJsonObject{
        {QStringLiteral("sessionId"), node.sessionId},
        {QStringLiteral("waitResource"), node.waitResource},
        {QStringLiteral("waitType"), node.waitType},
        {QStringLiteral("waitMs"), static_cast<qint64>(node.waitMs)},
        {QStringLiteral("sqlText"), node.sqlText},
        {QStringLiteral("cycleDetected"), node.cycleDetected},
        {QStringLiteral("children"), children},
    };
}

bool isFastLaneMethod(const QString &method) {
    return method == QLatin1String("worker.ping") ||
           method == QLatin1String("worker.schema") ||
           method == QLatin1String("worker.policy_check") ||
           method == QLatin1String("worker.rollback_plan") ||
           method == QLatin1String("worker.format_sql") ||
           method == QLatin1String("worker.server_ops_parse") ||
           method == QLatin1String("worker.cancel");
}

bool isQueryLaneMethod(const QString &method) {
    return method == QLatin1String("worker.query") ||
           method == QLatin1String("worker.health_inspect") ||
           method == QLatin1String("worker.slow_sql") ||
           method == QLatin1String("worker.db_monitor") ||
           method == QLatin1String("worker.kill_session");
}

QByteArray computeProfileFingerprint(const ConnectionProfile &profile) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto addStr = [&hash](const QString &s) {
        const QByteArray utf8 = s.toUtf8();
        const quint32 len = static_cast<quint32>(utf8.size());
        hash.addData(QByteArray::fromRawData(reinterpret_cast<const char *>(&len), sizeof(len)));
        hash.addData(utf8);
    };
    addStr(databaseKindKey(profile.driver));
    addStr(profile.host);
    addStr(QString::number(profile.port));
    addStr(profile.database);
    addStr(profile.user);
    addStr(profile.password);
    addStr(profile.tls ? QStringLiteral("1") : QStringLiteral("0"));
    addStr(QString::number(static_cast<int>(profile.ssl.verification)));
    addStr(profile.readOnly ? QStringLiteral("1") : QStringLiteral("0"));
    addStr(QJsonDocument(connectionOptionsJson(profile)).toJson(QJsonDocument::Compact));
    return hash.result();
}

struct SessionPoolKey {
    QString tenantUserId;
    QString connectionId;
    QString database;
    bool readOnly = false;

    bool operator==(const SessionPoolKey &other) const {
        return tenantUserId == other.tenantUserId &&
               connectionId == other.connectionId &&
               database == other.database &&
               readOnly == other.readOnly;
    }
};

struct PooledSessionEntry {
    SessionPoolKey key;
    QByteArray fingerprint;
    std::unique_ptr<Database> db;
    qint64 lastUsedMs = 0;
    bool inUse = false;
};

class DatabaseSessionPool {
public:
    DatabaseSessionPool(int maxConnections, qint64 idleTimeoutMs)
        : maxConnections_(std::max(1, maxConnections)),
          idleTimeoutMs_(std::max<qint64>(1000, idleTimeoutMs)) {}

    ~DatabaseSessionPool() {
        clear();
    }

    class Lease {
    public:
        Lease() = default;
        Lease(DatabaseSessionPool *pool, std::shared_ptr<PooledSessionEntry> entry)
            : pool_(pool), entry_(std::move(entry)) {}
        explicit Lease(std::unique_ptr<Database> transient)
            : transient_(std::move(transient)) {}

        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Lease(Lease &&other) noexcept
            : pool_(other.pool_),
              entry_(std::move(other.entry_)),
              transient_(std::move(other.transient_)),
              invalidated_(other.invalidated_) {
            other.pool_ = nullptr;
        }
        Lease &operator=(Lease &&other) noexcept {
            if (this != &other) {
                release();
                pool_ = other.pool_;
                entry_ = std::move(other.entry_);
                transient_ = std::move(other.transient_);
                invalidated_ = other.invalidated_;
                other.pool_ = nullptr;
            }
            return *this;
        }

        ~Lease() {
            release();
        }

        Database *get() const {
            if (transient_)
                return transient_.get();
            return entry_ ? entry_->db.get() : nullptr;
        }

        Database *operator->() const { return get(); }
        Database &operator*() const { return *get(); }

        void invalidate() { invalidated_ = true; }

        void release() {
            if (transient_) {
                transient_.reset();
                return;
            }
            if (pool_ && entry_) {
                pool_->releaseEntry(entry_, invalidated_);
                entry_.reset();
                pool_ = nullptr;
            }
        }

    private:
        DatabaseSessionPool *pool_ = nullptr;
        std::shared_ptr<PooledSessionEntry> entry_;
        std::unique_ptr<Database> transient_;
        bool invalidated_ = false;
    };

    Lease acquire(const SessionPoolKey &key,
                  const ConnectionProfile &profile,
                  bool ticketExec) {
        if (ticketExec) {
            return Lease(connectDatabase(profile));
        }

        const QByteArray fingerprint = computeProfileFingerprint(profile);
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

        std::vector<std::shared_ptr<PooledSessionEntry>> evicted;
        std::shared_ptr<PooledSessionEntry> candidate;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            evictExpiredLocked(nowMs, idleTimeoutMs_, evicted);

            for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                const auto &entry = *it;
                if (!entry->inUse && entry->key == key) {
                    if (entry->fingerprint == fingerprint && entry->db && entry->db->healthy()) {
                        entry->inUse = true;
                        entry->lastUsedMs = nowMs;
                        candidate = entry;
                        break;
                    }
                    evicted.push_back(entry);
                    entries_.erase(it);
                    break;
                }
            }
        }
        evicted.clear();

        if (candidate)
            return Lease(this, std::move(candidate));

        // Connect outside the pool mutex so slow network handshakes do not stall other tenants.
        auto db = connectDatabase(profile);

        std::vector<std::shared_ptr<PooledSessionEntry>> displaced;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
                return Lease(std::move(db));

            if (static_cast<int>(entries_.size()) >= maxConnections_) {
                int oldestIdx = -1;
                qint64 oldestMs = std::numeric_limits<qint64>::max();
                for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
                    if (!entries_[static_cast<std::size_t>(i)]->inUse &&
                        entries_[static_cast<std::size_t>(i)]->lastUsedMs < oldestMs) {
                        oldestMs = entries_[static_cast<std::size_t>(i)]->lastUsedMs;
                        oldestIdx = i;
                    }
                }
                if (oldestIdx >= 0) {
                    displaced.push_back(entries_[static_cast<std::size_t>(oldestIdx)]);
                    entries_.erase(entries_.begin() + oldestIdx);
                } else {
                    // All pool slots are actively in use; fall back to a short-lived lease.
                    return Lease(std::move(db));
                }
            }

            auto entry = std::make_shared<PooledSessionEntry>();
            entry->key = key;
            entry->fingerprint = fingerprint;
            entry->db = std::move(db);
            entry->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
            entry->inUse = true;
            entries_.push_back(entry);
            return Lease(this, std::move(entry));
        }
    }

    int count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int>(entries_.size());
    }

    int evictIdle(qint64 overrideMaxIdleMs = -1) {
        const qint64 maxIdle = overrideMaxIdleMs >= 0 ? overrideMaxIdleMs : idleTimeoutMs_;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        std::vector<std::shared_ptr<PooledSessionEntry>> evicted;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            evictExpiredLocked(nowMs, maxIdle, evicted);
        }
        const int removed = static_cast<int>(evicted.size());
        evicted.clear();
        return removed;
    }

    void clear() {
        std::vector<std::shared_ptr<PooledSessionEntry>> all;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            all.swap(entries_);
        }
        all.clear();
    }

private:
    void releaseEntry(const std::shared_ptr<PooledSessionEntry> &entry, bool invalidated) {
        std::shared_ptr<PooledSessionEntry> toDestroy;
        const bool keep = !invalidated && entry->db && entry->db->healthy();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || !keep) {
                for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                    if (*it == entry) {
                        toDestroy = *it;
                        entries_.erase(it);
                        break;
                    }
                }
                entry->inUse = false;
            } else {
                entry->inUse = false;
                entry->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
            }
        }
        toDestroy.reset();
    }

    void evictExpiredLocked(qint64 nowMs,
                            qint64 maxIdleMs,
                            std::vector<std::shared_ptr<PooledSessionEntry>> &evictedOut) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            const auto &entry = *it;
            if (!entry->inUse && (nowMs - entry->lastUsedMs) >= maxIdleMs) {
                evictedOut.push_back(entry);
                it = entries_.erase(it);
            } else {
                ++it;
            }
        }
    }

    int maxConnections_ = 64;
    qint64 idleTimeoutMs_ = 300000;
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<PooledSessionEntry>> entries_;
    bool stopping_ = false;
};

class LanePool {
public:
    LanePool(int threadCount, int maxQueueDepth)
        : maxQueueDepth_(std::max(1, maxQueueDepth)) {
        const int count = std::max(1, threadCount);
        workers_.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i)
            workers_.emplace_back([this] { workerLoop(); });
    }

    ~LanePool() {
        stop();
    }

    bool tryEnqueue(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || static_cast<int>(queue_.size()) >= maxQueueDepth_)
                return false;
            queue_.push_back(std::move(task));
        }
        cv_.notify_one();
        return true;
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
                return;
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto &t : workers_) {
            if (t.joinable())
                t.join();
        }
        workers_.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
    }

private:
    void workerLoop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty())
                    return;
                task = std::move(queue_.front());
                queue_.pop_front();
            }
            if (task)
                task();
        }
    }

    int maxQueueDepth_ = 64;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;
};

struct ClientConnectionState {
    QByteArray buffer;
    bool failed = false;
    std::mutex cancelMutex;
    QVector<Cancellation> activeCancellations;

    void addCancellation(const Cancellation &token) {
        if (!token)
            return;
        std::lock_guard<std::mutex> lock(cancelMutex);
        activeCancellations.append(token);
    }

    void removeCancellation(const Cancellation &token) {
        std::lock_guard<std::mutex> lock(cancelMutex);
        for (int i = activeCancellations.size() - 1; i >= 0; --i) {
            if (activeCancellations.at(i) == token)
                activeCancellations.removeAt(i);
        }
    }

    void cancelAll() {
        std::lock_guard<std::mutex> lock(cancelMutex);
        for (const auto &token : std::as_const(activeCancellations)) {
            if (token)
                token->store(true);
        }
    }
};

} // namespace

QByteArray encodeWorkerRpcFrame(const QByteArray &jsonPayload, QString *error) {
    if (error)
        error->clear();
    if (jsonPayload.size() < static_cast<qsizetype>(kMinWorkerRpcFrameBytes) ||
        jsonPayload.size() > static_cast<qsizetype>(kMaxWorkerRpcFrameBytes)) {
        if (error)
            *error = QStringLiteral("frame payload size %1 out of bounds [2, %2]")
                         .arg(jsonPayload.size())
                         .arg(kMaxWorkerRpcFrameBytes);
        return {};
    }
    QByteArray frame;
    frame.resize(4 + jsonPayload.size());
    qToBigEndian<quint32>(static_cast<quint32>(jsonPayload.size()),
                          reinterpret_cast<uchar *>(frame.data()));
    std::memcpy(frame.data() + 4, jsonPayload.constData(), static_cast<std::size_t>(jsonPayload.size()));
    return frame;
}

WorkerFrameDecodeStatus tryDecodeWorkerRpcFrame(QByteArray &buffer,
                                                QByteArray &payloadOut,
                                                QString *error) {
    if (error)
        error->clear();
    payloadOut.clear();

    if (buffer.size() < 4)
        return WorkerFrameDecodeStatus::Incomplete;

    const quint32 len = qFromBigEndian<quint32>(
        reinterpret_cast<const uchar *>(buffer.constData()));
    if (len < kMinWorkerRpcFrameBytes || len > kMaxWorkerRpcFrameBytes) {
        if (error)
            *error = QStringLiteral("invalid RPC frame length: %1").arg(len);
        return WorkerFrameDecodeStatus::Invalid;
    }

    const qsizetype totalBytes = 4 + static_cast<qsizetype>(len);
    if (buffer.size() < totalBytes)
        return WorkerFrameDecodeStatus::Incomplete;

    payloadOut = buffer.mid(4, static_cast<int>(len));
    buffer.remove(0, static_cast<int>(totalBytes));
    return WorkerFrameDecodeStatus::Ok;
}

QByteArray encodeWorkerRpcSuccessFrame(const QJsonValue &id, const QJsonValue &result) {
    const QByteArray json = QJsonDocument(makeRpcSuccessObject(id, result)).toJson(QJsonDocument::Compact);
    return encodeWorkerRpcFrame(json);
}

QByteArray encodeWorkerRpcErrorFrame(const QJsonValue &id,
                                     int code,
                                     const QString &message,
                                     const QJsonValue &data) {
    const QByteArray json = QJsonDocument(makeRpcErrorObject(id, code, message, data)).toJson(QJsonDocument::Compact);
    return encodeWorkerRpcFrame(json);
}

DatabaseKind parseWorkerDriverKind(const QString &driverKey) {
    const QString key = driverKey.trimmed().toLower();
    if (key.isEmpty())
        return DatabaseKind::Unknown;

    const DatabaseKind direct = databaseKindFromKey(key);
    if (direct != DatabaseKind::Unknown)
        return direct;

    if (key == QLatin1String("postgresql") || key == QLatin1String("pg"))
        return DatabaseKind::PostgreSQL;
    if (key == QLatin1String("sqlite3"))
        return DatabaseKind::SQLite;
    if (key == QLatin1String("mssql") || key == QLatin1String("sql_server"))
        return DatabaseKind::SQLServer;
    if (key == QLatin1String("mongo"))
        return DatabaseKind::MongoDb;
    if (key == QLatin1String("oceanbase_oracle"))
        return DatabaseKind::OceanBaseOracle;
    if (key == QLatin1String("polardb_mysql"))
        return DatabaseKind::PolarDbMySql;
    if (key == QLatin1String("polardb_postgres"))
        return DatabaseKind::PolarDbPostgres;
    return DatabaseKind::Unknown;
}

bool parseWorkerConnectionProfile(const QJsonObject &obj,
                                  const QString &databaseOverride,
                                  ConnectionProfile &profileOut,
                                  QString *error) {
    if (error)
        error->clear();

    const QString driverStr = obj.value(QStringLiteral("driver")).toString();
    const DatabaseKind kind = parseWorkerDriverKind(driverStr);
    if (kind == DatabaseKind::Unknown) {
        if (error)
            *error = QStringLiteral("unsupported or missing profile driver");
        return false;
    }

    ConnectionProfile profile;
    profile.id = obj.value(QStringLiteral("connectionId")).toString().trimmed();
    if (profile.id.isEmpty())
        profile.id = obj.value(QStringLiteral("id")).toString().trimmed();
    profile.name = obj.value(QStringLiteral("name")).toString().trimmed();
    profile.driver = kind;
    profile.host = obj.value(QStringLiteral("host")).toString().trimmed();
    profile.port = obj.value(QStringLiteral("port")).toInt(0);
    profile.database = obj.value(QStringLiteral("database")).toString();
    profile.user = obj.value(QStringLiteral("user")).toString();
    profile.password = obj.value(QStringLiteral("password")).toString();
    profile.savePassword = false;
    profile.secretsLoaded = true;
    profile.credentialSource = profile.password.isEmpty()
        ? CredentialSource::Passwordless
        : CredentialSource::Prompt;
    profile.environment = connectionEnvironmentFromKey(obj.value(QStringLiteral("environment")).toString());
    profile.readOnly = obj.value(QStringLiteral("readOnly")).toBool(kind == DatabaseKind::Access);
    profile.tls = obj.value(QStringLiteral("tlsEnabled")).toBool(
        obj.value(QStringLiteral("tls")).toBool(false));

    const QString sslMode = obj.value(QStringLiteral("sslMode")).toString().trimmed().toLower();
    if (sslMode == QLatin1String("disable")) {
        profile.tls = false;
    } else if (sslMode == QLatin1String("require")) {
        profile.tls = true;
        profile.ssl.verification = SslVerification::Encryption;
    } else if (sslMode == QLatin1String("verify-ca")) {
        profile.tls = true;
        profile.ssl.verification = SslVerification::CertificateAuthority;
    } else if (sslMode == QLatin1String("verify-full")) {
        profile.tls = true;
        profile.ssl.verification = SslVerification::Identity;
    } else if (sslMode == QLatin1String("prefer")) {
        profile.ssl.verification = SslVerification::Encryption;
    }

    if (obj.value(QStringLiteral("options")).isObject()) {
        readConnectionOptions(profile, obj.value(QStringLiteral("options")).toObject());
    }

    const QString dbOverride = databaseOverride.trimmed();
    if (!dbOverride.isEmpty()) {
        if (isFileDatabase(profile.driver)) {
            const QString fileName = QFileInfo(profile.database).fileName();
            if (dbOverride != QLatin1String("main") &&
                dbOverride != profile.database &&
                dbOverride != fileName) {
                if (error)
                    *error = QStringLiteral("cannot override file database path");
                return false;
            }
        } else {
            profile.database = dbOverride;
        }
    }

    profileOut = std::move(profile);
    return true;
}

QString scrubWorkerSecret(const QString &text, const QString &password) {
    if (text.isEmpty() || password.size() < 3)
        return text;
    QString sanitized = text;
    sanitized.replace(password, QStringLiteral("[REDACTED]"));
    return sanitized;
}

struct WorkerRpcServer::Impl {
    WorkerRpcServer *owner = nullptr;
    WorkerServerConfig config;
    QLocalServer *localServer = nullptr;
    QTimer *evictionTimer = nullptr;
    std::unique_ptr<LanePool> fastPool;
    std::unique_ptr<LanePool> queryPool;
    std::unique_ptr<DatabaseSessionPool> sessionPool;

    QSet<QLocalSocket *> openSockets;
    std::mutex cancelMapMutex;
    QHash<QString, Cancellation> activeRequests;
    bool stopping = false;

    void onNewConnection();
    void handleReadyRead(QLocalSocket *socket, const std::shared_ptr<ClientConnectionState> &client);
    void dispatchEnvelope(QLocalSocket *socket,
                          const std::shared_ptr<ClientConnectionState> &client,
                          const QByteArray &payload);
    void sendFrameOnSocketThread(const QPointer<QLocalSocket> &socketPtr,
                                 const std::shared_ptr<ClientConnectionState> &client,
                                 const QByteArray &frame,
                                 bool closeAfter = false);

    QString registerCancellation(const QString &requestId, const Cancellation &cancel);
    void unregisterCancellation(const QString &requestId, const Cancellation &cancel);
    bool triggerCancel(const QString &requestId);

    QJsonObject executeMethod(const QString &method,
                              const QJsonValue &id,
                              const QJsonObject &params,
                              const Cancellation &cancel);

    QJsonObject handlePing(const QJsonValue &id);
    QJsonObject handleQuery(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleSchema(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handlePolicyCheck(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleRollbackPlan(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleFormatSql(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleHealthInspect(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleDbMonitor(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleSlowSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleKillSession(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleServerOpsParse(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleCancel(const QJsonValue &id, const QJsonObject &params);
};

WorkerRpcServer::WorkerRpcServer(WorkerServerConfig config, QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {
    impl_->owner = this;
    if (config.fastWorkers <= 0)
        config.fastWorkers = 8;
    if (config.queryWorkers <= 0)
        config.queryWorkers = 32;
    if (config.poolIdleSeconds <= 0)
        config.poolIdleSeconds = 300;
    if (config.maxPoolConnections <= 0)
        config.maxPoolConnections = 64;
    if (config.maxPendingFastTasks <= 0)
        config.maxPendingFastTasks = std::max(config.fastWorkers * 8, 64);
    if (config.maxPendingQueryTasks <= 0)
        config.maxPendingQueryTasks = std::max(config.queryWorkers * 4, 64);

    impl_->config = std::move(config);
    impl_->localServer = new QLocalServer(this);
    impl_->localServer->setSocketOptions(QLocalServer::UserAccessOption);
    connect(impl_->localServer, &QLocalServer::newConnection, this, [this] {
        impl_->onNewConnection();
    });

    impl_->sessionPool = std::make_unique<DatabaseSessionPool>(
        impl_->config.maxPoolConnections,
        static_cast<qint64>(impl_->config.poolIdleSeconds) * 1000);

    impl_->evictionTimer = new QTimer(this);
    const int intervalMs = qBound(1000, impl_->config.poolIdleSeconds * 500, 60000);
    impl_->evictionTimer->setInterval(intervalMs);
    connect(impl_->evictionTimer, &QTimer::timeout, this, [this] {
        if (impl_->sessionPool)
            impl_->sessionPool->evictIdle();
    });
}

WorkerRpcServer::~WorkerRpcServer() {
    stop();
}

bool WorkerRpcServer::start(QString *error) {
    if (error)
        error->clear();

    if (impl_->localServer->isListening())
        return true;

    const QString sockPath = impl_->config.socketPath.trimmed();
    if (sockPath.isEmpty()) {
        if (error)
            *error = QStringLiteral("socketPath must not be empty");
        return false;
    }

    const QFileInfo fi(sockPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (error)
            *error = QStringLiteral("failed to create socket parent directory");
        return false;
    }

    QLocalServer::removeServer(sockPath);
    if (QFileInfo::exists(sockPath))
        QFile::remove(sockPath);

    {
        std::lock_guard<std::mutex> lock(impl_->cancelMapMutex);
        impl_->stopping = false;
    }

    if (!impl_->fastPool)
        impl_->fastPool = std::make_unique<LanePool>(impl_->config.fastWorkers, impl_->config.maxPendingFastTasks);
    if (!impl_->queryPool)
        impl_->queryPool = std::make_unique<LanePool>(impl_->config.queryWorkers, impl_->config.maxPendingQueryTasks);

    if (!impl_->localServer->listen(sockPath)) {
        if (error)
            *error = impl_->localServer->errorString();
        impl_->fastPool.reset();
        impl_->queryPool.reset();
        return false;
    }

#ifndef Q_OS_WIN
    const QByteArray nativePath = QFile::encodeName(sockPath);
    ::chmod(nativePath.constData(), S_IRUSR | S_IWUSR);
#endif
    QFile::setPermissions(sockPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    impl_->evictionTimer->start();
    return true;
}

void WorkerRpcServer::stop() {
    if (!impl_)
        return;

    if (impl_->evictionTimer)
        impl_->evictionTimer->stop();

    const bool wasListening = impl_->localServer && impl_->localServer->isListening();
    if (wasListening)
        impl_->localServer->close();

    {
        std::lock_guard<std::mutex> lock(impl_->cancelMapMutex);
        impl_->stopping = true;
        for (auto it = impl_->activeRequests.cbegin(); it != impl_->activeRequests.cend(); ++it) {
            if (it.value())
                it.value()->store(true);
        }
        impl_->activeRequests.clear();
    }

    const auto sockets = impl_->openSockets.values();
    for (QLocalSocket *socket : sockets) {
        if (socket) {
            socket->abort();
            socket->deleteLater();
        }
    }
    impl_->openSockets.clear();

    if (impl_->fastPool) {
        impl_->fastPool->stop();
        impl_->fastPool.reset();
    }
    if (impl_->queryPool) {
        impl_->queryPool->stop();
        impl_->queryPool.reset();
    }
    if (impl_->sessionPool)
        impl_->sessionPool->clear();

    if (wasListening && !impl_->config.socketPath.trimmed().isEmpty()) {
        QLocalServer::removeServer(impl_->config.socketPath.trimmed());
    }
}

bool WorkerRpcServer::isListening() const {
    return impl_->localServer && impl_->localServer->isListening();
}

QString WorkerRpcServer::socketPath() const {
    return impl_->config.socketPath;
}

int WorkerRpcServer::pooledConnectionCount() const {
    return impl_->sessionPool ? impl_->sessionPool->count() : 0;
}

int WorkerRpcServer::evictIdleConnections(qint64 maxIdleMs) {
    return impl_->sessionPool ? impl_->sessionPool->evictIdle(maxIdleMs) : 0;
}

QJsonObject WorkerRpcServer::handleRpcRequestForTest(const QJsonObject &request, const Cancellation &cancel) {
    if (request.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0")) {
        return makeRpcErrorObject(QJsonValue::Null,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
                                  QStringLiteral("invalid jsonrpc version"));
    }
    const QJsonValue id = request.value(QStringLiteral("id"));
    const QString method = request.value(QStringLiteral("method")).toString();
    if (!isValidRpcId(id) || method.isEmpty()) {
        return makeRpcErrorObject(isValidRpcId(id) ? id : QJsonValue::Null,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
                                  QStringLiteral("missing or invalid method/id"));
    }
    const QJsonValue paramsVal = request.value(QStringLiteral("params"));
    if (!paramsVal.isUndefined() && !paramsVal.isNull() && !paramsVal.isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("params must be an object"));
    }
    const QJsonObject params = paramsVal.toObject();
    return impl_->executeMethod(method, id, params, cancel ? cancel : cancellation());
}

void WorkerRpcServer::Impl::onNewConnection() {
    while (localServer->hasPendingConnections()) {
        QLocalSocket *socket = localServer->nextPendingConnection();
        if (!socket)
            continue;

        if (openSockets.size() >= kMaxConcurrentClients) {
            const QByteArray busyFrame = encodeWorkerRpcErrorFrame(
                QJsonValue::Null,
                static_cast<int>(WorkerRpcErrorCode::WorkerBusy),
                QStringLiteral("too many concurrent clients"));
            socket->write(busyFrame);
            socket->flush();
            socket->disconnectFromServer();
            socket->deleteLater();
            continue;
        }

        openSockets.insert(socket);
        socket->setReadBufferSize(static_cast<qint64>(kMaxWorkerRpcFrameBytes) + 64 * 1024);
        const auto client = std::make_shared<ClientConnectionState>();

        QObject::connect(socket, &QLocalSocket::disconnected, owner, [this, socket, client] {
            client->cancelAll();
            openSockets.remove(socket);
            socket->deleteLater();
        });
        QObject::connect(socket, &QLocalSocket::readyRead, owner, [this, socket, client] {
            handleReadyRead(socket, client);
        });

        if (socket->bytesAvailable() > 0)
            handleReadyRead(socket, client);
    }
}

void WorkerRpcServer::Impl::handleReadyRead(QLocalSocket *socket,
                                            const std::shared_ptr<ClientConnectionState> &client) {
    if (client->failed) {
        socket->readAll();
        return;
    }

    client->buffer += socket->readAll();
    for (;;) {
        QByteArray payload;
        QString frameError;
        const WorkerFrameDecodeStatus status = tryDecodeWorkerRpcFrame(client->buffer, payload, &frameError);
        if (status == WorkerFrameDecodeStatus::Incomplete)
            break;
        if (status == WorkerFrameDecodeStatus::Invalid) {
            client->failed = true;
            client->buffer.clear();
            const QByteArray errFrame = encodeWorkerRpcErrorFrame(
                QJsonValue::Null,
                static_cast<int>(WorkerRpcErrorCode::ParseError),
                frameError);
            sendFrameOnSocketThread(QPointer<QLocalSocket>(socket), client, errFrame, true);
            return;
        }
        dispatchEnvelope(socket, client, payload);
        if (client->failed)
            return;
    }
}

void WorkerRpcServer::Impl::sendFrameOnSocketThread(const QPointer<QLocalSocket> &socketPtr,
                                                    const std::shared_ptr<ClientConnectionState> &client,
                                                    const QByteArray &frame,
                                                    bool closeAfter) {
    Q_UNUSED(client);
    if (!socketPtr || socketPtr->state() != QLocalSocket::ConnectedState)
        return;
    if (!frame.isEmpty()) {
        socketPtr->write(frame);
        socketPtr->flush();
    }
    if (closeAfter)
        socketPtr->disconnectFromServer();
}

QString WorkerRpcServer::Impl::registerCancellation(const QString &requestId, const Cancellation &cancel) {
    const QString key = requestId.trimmed();
    if (key.isEmpty() || !cancel)
        return {};
    std::lock_guard<std::mutex> lock(cancelMapMutex);
    if (stopping)
        cancel->store(true);
    activeRequests.insert(key, cancel);
    return key;
}

void WorkerRpcServer::Impl::unregisterCancellation(const QString &requestId, const Cancellation &cancel) {
    if (requestId.isEmpty())
        return;
    std::lock_guard<std::mutex> lock(cancelMapMutex);
    const auto it = activeRequests.constFind(requestId);
    if (it != activeRequests.cend() && it.value() == cancel)
        activeRequests.erase(it);
}

bool WorkerRpcServer::Impl::triggerCancel(const QString &requestId) {
    const QString key = requestId.trimmed();
    if (key.isEmpty())
        return false;
    Cancellation token;
    {
        std::lock_guard<std::mutex> lock(cancelMapMutex);
        token = activeRequests.value(key);
    }
    if (!token)
        return false;
    token->store(true);
    return true;
}

void WorkerRpcServer::Impl::dispatchEnvelope(QLocalSocket *socket,
                                             const std::shared_ptr<ClientConnectionState> &client,
                                             const QByteArray &payload) {
    const QPointer<QLocalSocket> socketPtr(socket);
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            QJsonValue::Null,
            static_cast<int>(WorkerRpcErrorCode::ParseError),
            QStringLiteral("malformed JSON-RPC payload"));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }

    const QJsonObject req = doc.object();
    if (req.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0")) {
        const QJsonValue idVal = req.value(QStringLiteral("id"));
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            isValidRpcId(idVal) ? idVal : QJsonValue::Null,
            static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
            QStringLiteral("jsonrpc must be '2.0'"));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }

    const QJsonValue id = req.value(QStringLiteral("id"));
    const QString method = req.value(QStringLiteral("method")).toString();
    if (!isValidRpcId(id) || method.isEmpty()) {
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            isValidRpcId(id) ? id : QJsonValue::Null,
            static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
            QStringLiteral("missing or invalid method/id"));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }

    const QJsonValue paramsVal = req.value(QStringLiteral("params"));
    if (!paramsVal.isUndefined() && !paramsVal.isNull() && !paramsVal.isObject()) {
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            id,
            static_cast<int>(WorkerRpcErrorCode::InvalidParams),
            QStringLiteral("params must be an object"));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }
    const QJsonObject params = paramsVal.toObject();

    LanePool *targetPool = nullptr;
    if (isFastLaneMethod(method))
        targetPool = fastPool.get();
    else if (isQueryLaneMethod(method))
        targetPool = queryPool.get();

    if (!targetPool) {
        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
            id,
            static_cast<int>(WorkerRpcErrorCode::MethodNotFound),
            QStringLiteral("method not found: %1").arg(method));
        sendFrameOnSocketThread(socketPtr, client, errFrame);
        return;
    }

    const Cancellation cancel = cancellation();
    const QString requestKey = (method == QLatin1String("worker.cancel"))
        ? QString()
        : registerCancellation(params.value(QStringLiteral("requestId")).toString(), cancel);
    client->addCancellation(cancel);

    const bool enqueued = targetPool->tryEnqueue([this, socketPtr, client, method, id, params, cancel, requestKey] {
        QJsonObject responseObj;
        try {
            responseObj = executeMethod(method, id, params, cancel);
        } catch (const std::exception &ex) {
            responseObj = makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                QString::fromUtf8(ex.what()));
        }

        unregisterCancellation(requestKey, cancel);
        client->removeCancellation(cancel);

        const QByteArray responseBytes = QJsonDocument(responseObj).toJson(QJsonDocument::Compact);
        QByteArray responseFrame = encodeWorkerRpcFrame(responseBytes);
        if (responseFrame.isEmpty()) {
            responseFrame = encodeWorkerRpcErrorFrame(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                QStringLiteral("response exceeds 16 MiB frame cap"));
        }

        QMetaObject::invokeMethod(
            owner,
            [this, socketPtr, client, responseFrame] {
                sendFrameOnSocketThread(socketPtr, client, responseFrame);
            },
            Qt::QueuedConnection);
    });

    if (!enqueued) {
        unregisterCancellation(requestKey, cancel);
        client->removeCancellation(cancel);
        const QByteArray busyFrame = encodeWorkerRpcErrorFrame(
            id,
            static_cast<int>(WorkerRpcErrorCode::WorkerBusy),
            QStringLiteral("worker lane saturated"));
        sendFrameOnSocketThread(socketPtr, client, busyFrame);
    }
}

QJsonObject WorkerRpcServer::Impl::executeMethod(const QString &method,
                                                 const QJsonValue &id,
                                                 const QJsonObject &params,
                                                 const Cancellation &cancel) {
    if (method == QLatin1String("worker.ping"))
        return handlePing(id);
    if (method == QLatin1String("worker.query"))
        return handleQuery(id, params, cancel);
    if (method == QLatin1String("worker.schema"))
        return handleSchema(id, params, cancel);
    if (method == QLatin1String("worker.policy_check"))
        return handlePolicyCheck(id, params);
    if (method == QLatin1String("worker.rollback_plan"))
        return handleRollbackPlan(id, params);
    if (method == QLatin1String("worker.format_sql"))
        return handleFormatSql(id, params);
    if (method == QLatin1String("worker.health_inspect"))
        return handleHealthInspect(id, params, cancel);
    if (method == QLatin1String("worker.db_monitor"))
        return handleDbMonitor(id, params, cancel);
    if (method == QLatin1String("worker.slow_sql"))
        return handleSlowSql(id, params, cancel);
    if (method == QLatin1String("worker.kill_session"))
        return handleKillSession(id, params, cancel);
    if (method == QLatin1String("worker.server_ops_parse"))
        return handleServerOpsParse(id, params);
    if (method == QLatin1String("worker.cancel"))
        return handleCancel(id, params);

    return makeRpcErrorObject(id,
                              static_cast<int>(WorkerRpcErrorCode::MethodNotFound),
                              QStringLiteral("method not found: %1").arg(method));
}

QJsonObject WorkerRpcServer::Impl::handlePing(const QJsonValue &id) {
    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("status"), QStringLiteral("ok")},
            {QStringLiteral("version"), versionString()},
            {QStringLiteral("fastWorkers"), config.fastWorkers},
            {QStringLiteral("queryWorkers"), config.queryWorkers},
            {QStringLiteral("pooledConnections"), sessionPool ? sessionPool->count() : 0},
        });
}

QJsonObject WorkerRpcServer::Impl::handleQuery(const QJsonValue &id,
                                               const QJsonObject &params,
                                               const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    QueryLimits limits;
    limits.maxRows = 1000;
    limits.maxBytes = 4 * 1024 * 1024;
    limits.maxCellBytes = 65536;
    if (params.contains(QStringLiteral("limits"))) {
        if (!params.value(QStringLiteral("limits")).isObject()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("limits must be an object"));
        }
        const QJsonObject limObj = params.value(QStringLiteral("limits")).toObject();
        if (limObj.contains(QStringLiteral("maxRows"))) {
            const int mr = limObj.value(QStringLiteral("maxRows")).toInt(-1);
            if (mr <= 0) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid limits.maxRows"));
            }
            limits.maxRows = std::clamp(mr, 1, kMaxQueryRowsLimit);
        }
        if (limObj.contains(QStringLiteral("maxBytes"))) {
            const qint64 mb = static_cast<qint64>(limObj.value(QStringLiteral("maxBytes")).toDouble(-1.0));
            if (mb < 128) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid limits.maxBytes"));
            }
            limits.maxBytes = std::clamp<qint64>(mb, 128, kMaxQueryBytesLimit);
        }
        if (limObj.contains(QStringLiteral("maxCellBytes"))) {
            const int mc = limObj.value(QStringLiteral("maxCellBytes")).toInt(-1);
            if (mc <= 0) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid limits.maxCellBytes"));
            }
            limits.maxCellBytes = std::clamp(mc, 64, kMaxQueryCellBytesLimit);
        }
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QVector<QPair<QString, bool>> statements;
    if (!isCommandDatabase(profile.driver)) {
        const auto dialect = connectionScriptDialect(profile);
        const QByteArray sqlBytes = sql.toUtf8();
        const std::string_view source(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
        const auto spans = sql::splitStatements(
            source,
            dialect,
            {static_cast<std::size_t>(kMaxQueryBytesLimit), static_cast<std::size_t>(kMaxScriptStatements)});

        statements.reserve(static_cast<int>(spans.size()));
        for (const auto &span : spans) {
            const auto part = sql::statementSource(source, span, dialect);
            const QString text = QString::fromUtf8(part.data(), static_cast<int>(part.size())).trimmed();
            if (text.isEmpty())
                continue;
            const auto stmtDialect = sql::statementLexicalDialect(dialect, span);
            if (profile.readOnly && !isReadOnlySqlStatement(text, stmtDialect)) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::ReadOnlyViolation),
                                          QStringLiteral("read-only mode rejects non-read SQL statements"));
            }
            statements.append({text, span.compound});
        }
        if (statements.isEmpty()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("empty sql statement"));
        }
    }

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const bool ticketExec = params.value(QStringLiteral("ticketExec")).toBool(false);
    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    QElapsedTimer timer;
    timer.start();

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, ticketExec);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (cancel && cancel->load()) {
        lease.invalidate();
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QueryResult lastResult;
    qint64 totalAffectedRows = 0;

    try {
        if (isCommandDatabase(profile.driver)) {
            lastResult = lease->execute(sql, limits, cancel);
            totalAffectedRows = lastResult.affectedRows;
        } else {
            for (const auto &entry : std::as_const(statements)) {
                if (cancel && cancel->load()) {
                    lease.invalidate();
                    return makeRpcErrorObject(id,
                                              static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                              QStringLiteral("request cancelled"));
                }
                lastResult = entry.second
                    ? lease->executeDefinition(entry.first, limits, cancel)
                    : lease->execute(entry.first, limits, cancel);
                totalAffectedRows += lastResult.affectedRows;
                if (!lastResult.error.isEmpty() || lastResult.cancelled)
                    break;
            }
        }
    } catch (const std::exception &ex) {
        lease.invalidate();
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (lastResult.cancelled || (cancel && cancel->load())) {
        lease.invalidate();
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    if (!lastResult.error.isEmpty()) {
        if (isTransientDisconnectError(lastResult.error) ||
            requiresSessionReconnectBeforeRetry(lastResult.error)) {
            lease.invalidate();
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(lastResult.error, profile.password));
    }

    QStringList alignedTypes = lastResult.columnTypes;
    while (alignedTypes.size() < lastResult.columns.size())
        alignedTypes.append(QString());

    QJsonArray jsonRows;
    for (const auto &row : std::as_const(lastResult.rows)) {
        QJsonArray cells;
        for (const auto &cell : row)
            cells.append(cellToJson(cell));
        jsonRows.append(cells);
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("columns"), QJsonArray::fromStringList(lastResult.columns)},
            {QStringLiteral("columnTypes"), QJsonArray::fromStringList(alignedTypes)},
            {QStringLiteral("rows"), jsonRows},
            {QStringLiteral("affectedRows"), static_cast<qint64>(totalAffectedRows)},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(timer.elapsed())},
            {QStringLiteral("truncated"), lastResult.truncated},
            {QStringLiteral("cellTruncated"), lastResult.cellTruncated},
            {QStringLiteral("error"), QString()},
        });
}

QJsonObject WorkerRpcServer::Impl::handleSchema(const QJsonValue &id,
                                                const QJsonObject &params,
                                                const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const SessionPoolKey poolKey{
        tenantUserId,
        profile.id,
        profile.database,
        profile.readOnly,
    };

    DatabaseSessionPool::Lease lease;
    try {
        lease = sessionPool->acquire(poolKey, profile, false);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    QStringList databases;
    QStringList schemas;
    QJsonArray tablesJson;

    try {
        CatalogNode root;
        root.kind = QStringLiteral("connection");
        const CatalogResult rootCatalog = loadCatalog(*lease, profile, root, cancel);
        if (rootCatalog.cancelled || (cancel && cancel->load())) {
            lease.invalidate();
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        if (!rootCatalog.error.isEmpty()) {
            return makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                scrubWorkerSecret(rootCatalog.error, profile.password));
        }

        QVector<CatalogNode> databaseNodes;
        QVector<CatalogNode> topSchemaNodes;
        for (const auto &node : rootCatalog.nodes) {
            if (node.kind == QLatin1String("database")) {
                if (!node.name.isEmpty() && !databases.contains(node.name))
                    databases.append(node.name);
                databaseNodes.append(node);
            } else if (node.kind == QLatin1String("schema")) {
                if (!node.name.isEmpty() && !schemas.contains(node.name))
                    schemas.append(node.name);
                topSchemaNodes.append(node);
            }
        }

        const auto appendRelation = [&](const CatalogNode &relNode, const QString &fallbackSchema) {
            if (tablesJson.size() >= kMaxSchemaTables)
                return;

            QJsonArray colsJson;
            QString tableComment = relNode.comment;
            try {
                const TableDefinition def = readTableDefinition(*lease, profile, relNode, cancel, false);
                if (!def.comment.isEmpty())
                    tableComment = def.comment;
                for (const auto &col : def.columns) {
                    colsJson.append(QJsonObject{
                        {QStringLiteral("name"), col.name},
                        {QStringLiteral("type"), col.type},
                        {QStringLiteral("nullable"), col.nullable},
                        {QStringLiteral("primaryKey"), col.primaryKey > 0},
                    });
                }
            } catch (const std::exception &) {
                // Fall back to column catalog folder when full table definition is unavailable.
            }

            if (colsJson.isEmpty()) {
                CatalogNode colsFolder = relNode;
                colsFolder.kind = QStringLiteral("columns");
                const CatalogResult colsCat = loadCatalog(*lease, profile, colsFolder, cancel);
                if (colsCat.error.isEmpty() && !colsCat.cancelled) {
                    for (const auto &colNode : colsCat.nodes) {
                        if (colNode.kind != QLatin1String("column"))
                            continue;
                        colsJson.append(QJsonObject{
                            {QStringLiteral("name"), colNode.name},
                            {QStringLiteral("type"), colNode.detail},
                            {QStringLiteral("nullable"), !colNode.detail.contains(QStringLiteral("NOT NULL"), Qt::CaseInsensitive)},
                            {QStringLiteral("primaryKey"),
                             colNode.tableProperties.value(QStringLiteral("primaryKeyColumn")).toBool() ||
                             colNode.detail.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive)},
                        });
                    }
                }
            }

            const QString effectiveSchema = !relNode.schema.isEmpty() ? relNode.schema : fallbackSchema;
            tablesJson.append(QJsonObject{
                {QStringLiteral("schema"), effectiveSchema},
                {QStringLiteral("name"), relNode.name},
                {QStringLiteral("kind"), relNode.kind},
                {QStringLiteral("comment"), tableComment},
                {QStringLiteral("columns"), colsJson},
            });
        };

        const auto inspectFolderHost = [&](const CatalogNode &hostNode, const QString &fallbackSchema) {
            const CatalogResult hostCat = loadCatalog(*lease, profile, hostNode, cancel);
            if (hostCat.cancelled || !hostCat.error.isEmpty())
                return;
            for (const auto &child : hostCat.nodes) {
                if (tablesJson.size() >= kMaxSchemaTables || (cancel && cancel->load()))
                    break;
                if (child.kind == QLatin1String("tables") || child.kind == QLatin1String("views")) {
                    const CatalogResult items = loadCatalog(*lease, profile, child, cancel);
                    if (items.cancelled || !items.error.isEmpty())
                        continue;
                    for (const auto &rel : items.nodes) {
                        if (tablesJson.size() >= kMaxSchemaTables || (cancel && cancel->load()))
                            break;
                        if (rel.kind == QLatin1String("table") || rel.kind == QLatin1String("view"))
                            appendRelation(rel, fallbackSchema);
                    }
                } else if (child.kind == QLatin1String("table") || child.kind == QLatin1String("view")) {
                    appendRelation(child, fallbackSchema);
                }
            }
        };

        if (!databaseNodes.isEmpty()) {
            CatalogNode targetDb = databaseNodes.first();
            if (!profile.database.isEmpty() && !isFileDatabase(profile.driver)) {
                bool found = false;
                for (const auto &dn : databaseNodes) {
                    if (dn.name == profile.database) {
                        targetDb = dn;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    targetDb = CatalogNode{};
                    targetDb.kind = QStringLiteral("database");
                    targetDb.name = profile.database;
                    targetDb.database = profile.database;
                    databases.prepend(profile.database);
                }
            }

            const CatalogResult dbCat = loadCatalog(*lease, profile, targetDb, cancel);
            if (dbCat.cancelled || (cancel && cancel->load())) {
                lease.invalidate();
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                          QStringLiteral("request cancelled"));
            }

            QVector<CatalogNode> innerSchemas;
            bool hasDirectRelations = false;
            for (const auto &node : dbCat.nodes) {
                if (node.kind == QLatin1String("schema")) {
                    innerSchemas.append(node);
                    if (!node.name.isEmpty() && !schemas.contains(node.name))
                        schemas.append(node.name);
                } else if (node.kind == QLatin1String("tables") || node.kind == QLatin1String("views")) {
                    hasDirectRelations = true;
                }
            }

            if (!innerSchemas.isEmpty()) {
                int visitedSchemas = 0;
                for (const auto &schemaNode : innerSchemas) {
                    if (visitedSchemas >= kMaxSchemaNamespaces || tablesJson.size() >= kMaxSchemaTables)
                        break;
                    if (isSystemCatalogNode(profile.driver, schemaNode))
                        continue;
                    ++visitedSchemas;
                    inspectFolderHost(schemaNode, schemaNode.name);
                }
            } else if (hasDirectRelations) {
                const QString fallbackSchema = !targetDb.schema.isEmpty() ? targetDb.schema : targetDb.name;
                if (!fallbackSchema.isEmpty() && !schemas.contains(fallbackSchema))
                    schemas.append(fallbackSchema);
                inspectFolderHost(targetDb, fallbackSchema);
            }
        } else if (!topSchemaNodes.isEmpty()) {
            int visitedSchemas = 0;
            for (const auto &schemaNode : topSchemaNodes) {
                if (visitedSchemas >= kMaxSchemaNamespaces || tablesJson.size() >= kMaxSchemaTables)
                    break;
                if (isSystemCatalogNode(profile.driver, schemaNode))
                    continue;
                ++visitedSchemas;
                inspectFolderHost(schemaNode, schemaNode.name);
            }
        }
    } catch (const std::exception &ex) {
        lease.invalidate();
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (cancel && cancel->load()) {
        lease.invalidate();
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("databases"), QJsonArray::fromStringList(databases)},
            {QStringLiteral("schemas"), QJsonArray::fromStringList(schemas)},
            {QStringLiteral("tables"), tablesJson},
        });
}

QJsonObject WorkerRpcServer::Impl::handlePolicyCheck(const QJsonValue &id, const QJsonObject &params) {
    const DatabaseKind kind = parseWorkerDriverKind(params.value(QStringLiteral("driver")).toString());
    if (kind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }

    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    const ConnectionEnvironment env = connectionEnvironmentFromKey(
        params.value(QStringLiteral("environment")).toString());

    SqlPolicyRuleSet ruleSet = defaultEnterpriseSqlPolicyRuleSet();
    if (params.contains(QStringLiteral("ruleSet")) && !params.value(QStringLiteral("ruleSet")).isNull()) {
        if (!params.value(QStringLiteral("ruleSet")).isObject()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("ruleSet must be an object"));
        }
        const QJsonObject rsObj = params.value(QStringLiteral("ruleSet")).toObject();
        const QJsonArray rulesArr = rsObj.value(QStringLiteral("rules")).toArray();
        if (rsObj.contains(QStringLiteral("rules")) && !rsObj.value(QStringLiteral("rules")).isArray()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("ruleSet.rules must be an array"));
        }
        if (!rulesArr.isEmpty()) {
            QString parseErr;
            ruleSet = parseSqlPolicyRuleSet(rsObj, &parseErr);
            if (!parseErr.isEmpty()) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          parseErr);
            }
        } else if (rsObj.contains(QStringLiteral("maxWriteStatementsPerRun"))) {
            const int maxWrites = rsObj.value(QStringLiteral("maxWriteStatementsPerRun")).toInt(-1);
            if (maxWrites <= 0 || maxWrites > 10000) {
                return makeRpcErrorObject(id,
                                          static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                          QStringLiteral("invalid maxWriteStatementsPerRun"));
            }
            ruleSet.maxWriteStatementsPerRun = maxWrites;
        }
    }

    const SqlPolicyEvaluation eval = evaluateSqlPolicy(kind, env, sql, ruleSet);

    QJsonArray violationsJson;
    for (const auto &v : eval.violations) {
        violationsJson.append(QJsonObject{
            {QStringLiteral("statementIndex"), v.statementIndex},
            {QStringLiteral("line"), v.line},
            {QStringLiteral("ruleId"), v.ruleId},
            {QStringLiteral("statementPreview"), v.statementPreview},
            {QStringLiteral("reason"), v.reason},
            {QStringLiteral("action"), sqlPolicyActionKey(v.action)},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("allowed"), eval.allowed},
            {QStringLiteral("requiresRollbackPlan"), eval.requiresRollbackPlan},
            {QStringLiteral("effectiveAction"), sqlPolicyActionKey(eval.effectiveAction)},
            {QStringLiteral("summary"), eval.summary},
            {QStringLiteral("violations"), violationsJson},
        });
}

QJsonObject WorkerRpcServer::Impl::handleRollbackPlan(const QJsonValue &id, const QJsonObject &params) {
    const DatabaseKind kind = parseWorkerDriverKind(params.value(QStringLiteral("driver")).toString());
    if (kind == DatabaseKind::Unknown) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }

    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const PreChangeRollbackPlan plan = buildPreChangeRollbackPlan(kind, schema, sql);

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("supported"), plan.supported},
            {QStringLiteral("reversible"), plan.reversible},
            {QStringLiteral("operation"), plan.operation},
            {QStringLiteral("targetTable"), plan.targetTable},
            {QStringLiteral("snapshotBackupSql"), plan.snapshotBackupSql},
            {QStringLiteral("affectedPreviewSql"), plan.affectedPreviewSql},
            {QStringLiteral("rollbackSql"), plan.rollbackSql},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(plan.warnings)},
        });
}

QJsonObject WorkerRpcServer::Impl::handleFormatSql(const QJsonValue &id, const QJsonObject &params) {
    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    DatabaseKind kind = DatabaseKind::SQLite;
    const QString driverStr = params.value(QStringLiteral("driver")).toString().trimmed();
    if (!driverStr.isEmpty()) {
        kind = parseWorkerDriverKind(driverStr);
        if (kind == DatabaseKind::Unknown) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("unsupported driver"));
        }
    }

    const sql::Dialect dialect = scriptDialect(kind);
    const QByteArray utf8 = sql.toUtf8();
    const std::string formatted = sql::format(
        std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
        dialect);

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("formattedSql"), QString::fromUtf8(formatted.data(), static_cast<int>(formatted.size()))},
        });
}

QJsonObject WorkerRpcServer::Impl::handleHealthInspect(const QJsonValue &id,
                                                       const QJsonObject &params,
                                                       const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const HealthInspectionReport report = runDatabaseHealthInspection(profile, cancel);
    if (report.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    if (!report.error.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(report.error, profile.password));
    }

    QJsonArray findingsJson;
    for (const auto &f : report.findings) {
        findingsJson.append(QJsonObject{
            {QStringLiteral("category"), inspectionCategoryKey(f.category)},
            {QStringLiteral("severity"), inspectionSeverityKey(f.severity)},
            {QStringLiteral("title"), f.title},
            {QStringLiteral("detail"), scrubWorkerSecret(f.detail, profile.password)},
            {QStringLiteral("recommendation"), f.recommendation},
            {QStringLiteral("metricValue"), f.metricValue},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("connectionId"), report.connectionId},
            {QStringLiteral("connectionName"), report.connectionName},
            {QStringLiteral("driver"), databaseKindKey(report.driver)},
            {QStringLiteral("capturedAtUtcIso"), report.capturedAtUtcIso},
            {QStringLiteral("score"), report.score},
            {QStringLiteral("summary"), scrubWorkerSecret(report.summary, profile.password)},
            {QStringLiteral("findings"), findingsJson},
        });
}

QJsonObject WorkerRpcServer::Impl::handleDbMonitor(const QJsonValue &id,
                                                   const QJsonObject &params,
                                                   const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    DbMonitorSnapshot snapshot;
    try {
        snapshot = collectDbMonitorSnapshot(profile, cancel);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (snapshot.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QJsonObject metricsJson{
        {QStringLiteral("activeConnections"), static_cast<qint64>(snapshot.metrics.activeConnections)},
        {QStringLiteral("activeQueries"), static_cast<qint64>(snapshot.metrics.activeQueries)},
        {QStringLiteral("qpsEstimate"), snapshot.metrics.qpsEstimate},
        {QStringLiteral("bufferHitRatio"), snapshot.metrics.bufferHitRatio},
        {QStringLiteral("blockedSessions"), static_cast<qint64>(snapshot.metrics.blockedSessions)},
        {QStringLiteral("capturedAtUtcMs"), static_cast<qint64>(snapshot.metrics.capturedAtUtcMs)},
    };

    QJsonArray sessionsJson;
    for (const auto &s : snapshot.sessions) {
        sessionsJson.append(QJsonObject{
            {QStringLiteral("sessionId"), s.sessionId},
            {QStringLiteral("user"), s.user},
            {QStringLiteral("host"), s.host},
            {QStringLiteral("database"), s.database},
            {QStringLiteral("command"), s.command},
            {QStringLiteral("state"), s.state},
            {QStringLiteral("durationMs"), static_cast<qint64>(s.durationMs)},
            {QStringLiteral("waitEvent"), s.waitEvent},
            {QStringLiteral("blockingSessionId"), s.blockingSessionId},
            {QStringLiteral("sqlText"), s.sqlText},
        });
    }

    QJsonArray locksJson;
    for (const auto &l : snapshot.locks) {
        locksJson.append(QJsonObject{
            {QStringLiteral("blockedSessionId"), l.blockedSessionId},
            {QStringLiteral("blockingSessionId"), l.blockingSessionId},
            {QStringLiteral("waitResource"), l.waitResource},
            {QStringLiteral("waitType"), l.waitType},
            {QStringLiteral("waitMs"), static_cast<qint64>(l.waitMs)},
            {QStringLiteral("blockedSql"), l.blockedSql},
            {QStringLiteral("blockingSql"), l.blockingSql},
        });
    }

    QJsonArray treeJson;
    for (const auto &node : snapshot.blockingTree)
        treeJson.append(serializeBlockingNode(node));

    QJsonArray slowJson;
    for (const auto &q : snapshot.slowQueries) {
        slowJson.append(QJsonObject{
            {QStringLiteral("sqlDigest"), q.sqlDigest},
            {QStringLiteral("execCount"), static_cast<qint64>(q.execCount)},
            {QStringLiteral("totalTimeMs"), q.totalTimeMs},
            {QStringLiteral("maxTimeMs"), q.maxTimeMs},
            {QStringLiteral("rowsExamined"), static_cast<qint64>(q.rowsExamined)},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("metrics"), metricsJson},
            {QStringLiteral("sessions"), sessionsJson},
            {QStringLiteral("lockEdges"), locksJson},
            {QStringLiteral("blockingTree"), treeJson},
            {QStringLiteral("slowQueries"), slowJson},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(snapshot.warnings)},
        });
}

QJsonObject WorkerRpcServer::Impl::handleSlowSql(const QJsonValue &id,
                                                 const QJsonObject &params,
                                                 const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    int limit = 50;
    if (params.contains(QStringLiteral("limit"))) {
        limit = params.value(QStringLiteral("limit")).toInt(-1);
        if (limit <= 0) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("invalid limit"));
        }
        limit = std::clamp(limit, 1, kMaxSlowSqlLimit);
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    DbMonitorSnapshot snapshot;
    try {
        snapshot = collectDbMonitorSnapshot(profile, cancel);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (snapshot.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QJsonArray entriesJson;
    const int count = std::min<int>(limit, snapshot.slowQueries.size());
    for (int i = 0; i < count; ++i) {
        const auto &q = snapshot.slowQueries.at(i);
        entriesJson.append(QJsonObject{
            {QStringLiteral("sqlDigest"), q.sqlDigest},
            {QStringLiteral("execCount"), static_cast<qint64>(q.execCount)},
            {QStringLiteral("totalTimeMs"), q.totalTimeMs},
            {QStringLiteral("maxTimeMs"), q.maxTimeMs},
            {QStringLiteral("rowsExamined"), static_cast<qint64>(q.rowsExamined)},
        });
    }

    return makeRpcSuccessObject(id, QJsonObject{{QStringLiteral("entries"), entriesJson}});
}

QJsonObject WorkerRpcServer::Impl::handleKillSession(const QJsonValue &id,
                                                     const QJsonObject &params,
                                                     const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString sessionId = params.value(QStringLiteral("sessionId")).toString().trimmed();
    if (sessionId.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sessionId"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const bool queryOnly = params.value(QStringLiteral("queryOnly")).toBool(true);
    try {
        const QString err = terminateDbSession(profile, sessionId, queryOnly, cancel);
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        if (!err.isEmpty()) {
            return makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                scrubWorkerSecret(err, profile.password));
        }
    } catch (const std::invalid_argument &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::InvalidParams),
            QString::fromUtf8(ex.what()));
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("killed"), true},
            {QStringLiteral("message"), QStringLiteral("session terminated")},
        });
}

QJsonObject WorkerRpcServer::Impl::handleServerOpsParse(const QJsonValue &id, const QJsonObject &params) {
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed().toLower();
    if (kind.isEmpty() || !params.value(QStringLiteral("rawOutput")).isString()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("kind and rawOutput are required"));
    }

    const QString rawOutput = params.value(QStringLiteral("rawOutput")).toString();
    QJsonObject summary;
    QJsonArray items;
    QJsonArray diagnostics;

    const auto appendDiagnostics = [&diagnostics](const QVector<ConfigDiagnostic> &list) {
        for (const auto &d : list) {
            diagnostics.append(QJsonObject{
                {QStringLiteral("line"), d.line},
                {QStringLiteral("severity"), d.severity},
                {QStringLiteral("message"), d.message},
            });
        }
    };

    if (kind == QLatin1String("processes")) {
        const auto rows = parsePsAuxOutput(rawOutput);
        summary.insert(QStringLiteral("count"), rows.size());
        for (const auto &r : rows) {
            items.append(QJsonObject{
                {QStringLiteral("user"), r.user},
                {QStringLiteral("pid"), r.pid},
                {QStringLiteral("cpu"), r.cpu},
                {QStringLiteral("mem"), r.mem},
                {QStringLiteral("stat"), r.stat},
                {QStringLiteral("command"), r.command},
            });
        }
    } else if (kind == QLatin1String("systemd") ||
               kind == QLatin1String("systemd_unit") ||
               kind == QLatin1String("systemd_units")) {
        const bool looksLikeUnitFile =
            kind == QLatin1String("systemd_unit") ||
            (kind != QLatin1String("systemd_units") &&
             (rawOutput.contains(QStringLiteral("[Unit]")) ||
              rawOutput.contains(QStringLiteral("[Service]")) ||
              rawOutput.contains(QStringLiteral("ExecStart="))));
        if (looksLikeUnitFile) {
            const SystemdUnitSummary unit = parseSystemdUnit(rawOutput);
            summary.insert(QStringLiteral("sections"), QJsonArray::fromStringList(unit.sections));
            summary.insert(QStringLiteral("description"), unit.description);
            summary.insert(QStringLiteral("execStart"), unit.execStart);
            summary.insert(QStringLiteral("serviceType"), unit.serviceType);
            appendDiagnostics(unit.diagnostics);
        } else {
            const auto units = parseSystemdUnitsOutput(rawOutput);
            summary.insert(QStringLiteral("count"), units.size());
            for (const auto &u : units) {
                items.append(QJsonObject{
                    {QStringLiteral("unit"), u.unit},
                    {QStringLiteral("load"), u.load},
                    {QStringLiteral("active"), u.active},
                    {QStringLiteral("sub"), u.sub},
                    {QStringLiteral("description"), u.description},
                });
            }
        }
    } else if (kind == QLatin1String("docker")) {
        const auto containers = parseDockerPsOutput(rawOutput);
        summary.insert(QStringLiteral("count"), containers.size());
        for (const auto &c : containers) {
            items.append(QJsonObject{
                {QStringLiteral("id"), c.id},
                {QStringLiteral("name"), c.name},
                {QStringLiteral("image"), c.image},
                {QStringLiteral("status"), c.status},
                {QStringLiteral("ports"), c.ports},
            });
        }
    } else if (kind == QLatin1String("nginx")) {
        const NginxConfigSummary cfg = parseNginxConfig(rawOutput);
        summary.insert(QStringLiteral("servers"), QJsonArray::fromStringList(cfg.servers));
        summary.insert(QStringLiteral("upstreams"), QJsonArray::fromStringList(cfg.upstreams));
        summary.insert(QStringLiteral("listens"), QJsonArray::fromStringList(cfg.listens));
        appendDiagnostics(cfg.diagnostics);
    } else if (kind == QLatin1String("frp")) {
        const FrpConfigSummary cfg = parseFrpConfig(rawOutput);
        summary.insert(QStringLiteral("format"), cfg.format);
        summary.insert(QStringLiteral("serverAddr"), cfg.serverAddr);
        summary.insert(QStringLiteral("bindOrServerPort"), cfg.bindOrServerPort);
        summary.insert(QStringLiteral("proxies"), QJsonArray::fromStringList(cfg.proxies));
        appendDiagnostics(cfg.diagnostics);
    } else if (kind == QLatin1String("dns")) {
        const auto entries = parseDnsInspectOutput(rawOutput);
        summary.insert(QStringLiteral("count"), entries.size());
        for (const auto &e : entries) {
            items.append(QJsonObject{
                {QStringLiteral("source"), e.source},
                {QStringLiteral("directive"), e.directive},
                {QStringLiteral("value"), e.value},
                {QStringLiteral("detail"), e.detail},
            });
        }
    } else if (kind == QLatin1String("firewall")) {
        const FirewallInspectResult fw = parseFirewallInspectOutput(rawOutput);
        summary.insert(QStringLiteral("backend"), fw.backend);
        summary.insert(QStringLiteral("status"), fw.status);
        summary.insert(QStringLiteral("requiresPrivilege"), fw.requiresPrivilege);
        summary.insert(QStringLiteral("privilegeHint"), fw.privilegeHint);
        for (const auto &r : fw.rules) {
            items.append(QJsonObject{
                {QStringLiteral("backend"), r.backend},
                {QStringLiteral("scope"), r.scope},
                {QStringLiteral("target"), r.target},
                {QStringLiteral("action"), r.action},
                {QStringLiteral("source"), r.source},
                {QStringLiteral("detail"), r.detail},
            });
        }
    } else if (kind == QLatin1String("python")) {
        const PythonInspectResult py = parsePythonInspectOutput(rawOutput);
        summary.insert(QStringLiteral("environmentCount"), py.environments.size());
        summary.insert(QStringLiteral("packageCount"), py.packages.size());
        for (const auto &env : py.environments) {
            items.append(QJsonObject{
                {QStringLiteral("itemType"), QStringLiteral("environment")},
                {QStringLiteral("name"), env.name},
                {QStringLiteral("kind"), env.kind},
                {QStringLiteral("version"), env.version},
                {QStringLiteral("path"), env.path},
                {QStringLiteral("active"), env.active},
            });
        }
        for (const auto &pkg : py.packages) {
            items.append(QJsonObject{
                {QStringLiteral("itemType"), QStringLiteral("package")},
                {QStringLiteral("name"), pkg.name},
                {QStringLiteral("version"), pkg.version},
            });
        }
    } else if (kind == QLatin1String("updates")) {
        const SystemUpdatesInspectResult upd = parseSystemUpdatesOutput(rawOutput);
        summary.insert(QStringLiteral("distro"), upd.distro);
        summary.insert(QStringLiteral("manager"), upd.manager);
        summary.insert(QStringLiteral("requiresPrivilege"), upd.requiresPrivilege);
        summary.insert(QStringLiteral("privilegeHint"), upd.privilegeHint);
        for (const auto &u : upd.updates) {
            items.append(QJsonObject{
                {QStringLiteral("package"), u.package},
                {QStringLiteral("currentVersion"), u.currentVersion},
                {QStringLiteral("candidateVersion"), u.candidateVersion},
                {QStringLiteral("source"), u.source},
                {QStringLiteral("manager"), u.manager},
            });
        }
    } else if (kind == QLatin1String("files")) {
        const auto files = parseServerFileSearchOutput(rawOutput);
        summary.insert(QStringLiteral("count"), files.size());
        for (const auto &f : files) {
            items.append(QJsonObject{
                {QStringLiteral("path"), f.path},
                {QStringLiteral("directory"), f.directory},
                {QStringLiteral("fileName"), f.fileName},
            });
        }
    } else {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported server_ops_parse kind: %1").arg(kind));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("kind"), kind},
            {QStringLiteral("summary"), summary},
            {QStringLiteral("items"), items},
            {QStringLiteral("diagnostics"), diagnostics},
        });
}

QJsonObject WorkerRpcServer::Impl::handleCancel(const QJsonValue &id, const QJsonObject &params) {
    const QString requestId = params.value(QStringLiteral("requestId")).toString().trimmed();
    if (requestId.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("requestId is required"));
    }

    const bool cancelled = triggerCancel(requestId);
    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("cancelled"), cancelled},
        });
}

} // namespace quesail
