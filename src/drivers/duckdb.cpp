#include "quesail/database.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/local_file_analytics.hpp"
#include "collector.hpp"
#include "cancel_watch.hpp"
#include <duckdb.h>
#include "duckdb_value_format.hpp"
#include "../core/duckdb_connection_options.hpp"
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <thread>
#include <cstring>
#include <utility>
#include <vector>

namespace quesail {
namespace {
struct Instance {
    duckdb_database handle = nullptr;
    ~Instance() { duckdb_close(&handle); }
};
std::shared_ptr<Instance> openInstance(const ConnectionProfile& profile) {
    static std::mutex mutex;
    static QHash<QString, std::weak_ptr<Instance>> instances;
    const auto &opt = profile.duckdb;
    const QString trimmedDb = profile.database.trimmed();
    const bool isMd = opt.motherDuck || isMotherDuckConnectionTarget(trimmedDb) ||
                      trimmedDb.startsWith(QLatin1String("motherduck:"), Qt::CaseInsensitive);
    const bool isMemory = opt.inMemory || trimmedDb == QLatin1String(":memory:");
    const bool isEncrypted = opt.encrypted;
    if (isMemory && isMd) native::fail("内存数据库不能同时启用 MotherDuck 云端模式");
    if (isEncrypted && isMd) native::fail("MotherDuck 云端连接不支持本地文件加密");
    if (isEncrypted && isMemory) native::fail("内存数据库不支持文件加密");
    if (isEncrypted && profile.password.isEmpty()) native::fail("请输入 DuckDB 加密密钥");
    const auto path = (isMemory || isMd) ? QString{} : QFileInfo(profile.database).canonicalFilePath();
    if (!isMemory && !isMd && path.isEmpty()) native::fail("请选择已存在的 DuckDB 文件");
    const QString openTarget = isMd ? effectiveDuckDbTarget(profile)
                                    : ((isMemory || isEncrypted) ? QStringLiteral(":memory:") : path);
    const bool cacheable = !isMemory && !isMd && !isEncrypted;
    QString key;
    if (cacheable) {
        std::lock_guard lock(mutex);
        key = path + QChar(0x1f) + (profile.readOnly ? "ro" : "rw");
        if (auto active = instances.value(key).lock()) return active;
        for (auto it = instances.begin(); it != instances.end();)
            if (it.value().expired()) it = instances.erase(it); else ++it;
    }
    auto instance = std::make_shared<Instance>();
    duckdb_config config = nullptr;
    if (duckdb_create_config(&config) != DuckDBSuccess) native::fail("无法创建 DuckDB 配置");
    bool cfgOk = duckdb_set_config(config, "access_mode", (!isMemory && !isEncrypted && profile.readOnly) ? "READ_ONLY" : "READ_WRITE") == DuckDBSuccess &&
                 duckdb_set_config(config, "autoinstall_known_extensions", (isMd || opt.autoInstallExtensions) ? "true" : "false") == DuckDBSuccess &&
                 duckdb_set_config(config, "autoload_known_extensions", (isMd || opt.autoLoadExtensions) ? "true" : "false") == DuckDBSuccess &&
                 duckdb_set_config(config, "allow_unsigned_extensions", opt.allowUnsignedExtensions ? "true" : "false") == DuckDBSuccess;
    if (cfgOk && isMd && !profile.password.isEmpty()) {
        const QByteArray token = profile.password.toUtf8();
        cfgOk = duckdb_set_config(config, "motherduck_token", token.constData()) == DuckDBSuccess;
    }
    if (cfgOk && !opt.preserveInsertionOrder)
        cfgOk = duckdb_set_config(config, "preserve_insertion_order", "false") == DuckDBSuccess;
    if (cfgOk && !opt.memoryLimit.trimmed().isEmpty()) {
        const QByteArray ml = opt.memoryLimit.trimmed().toUtf8();
        cfgOk = duckdb_set_config(config, "memory_limit", ml.constData()) == DuckDBSuccess;
    }
    if (cfgOk && opt.threads > 0) {
        const QByteArray th = QByteArray::number(opt.threads);
        cfgOk = duckdb_set_config(config, "threads", th.constData()) == DuckDBSuccess;
    }
    if (cfgOk && !opt.tempDirectory.trimmed().isEmpty()) {
        const QByteArray td = QFile::encodeName(opt.tempDirectory.trimmed());
        cfgOk = duckdb_set_config(config, "temp_directory", td.constData()) == DuckDBSuccess;
    }
    if (!cfgOk) {
        duckdb_destroy_config(&config);
        native::fail("无法应用 DuckDB 文件及扩展配置");
    }
    char* error = nullptr;
    const QByteArray openBytes = isMd ? openTarget.toUtf8()
                                      : ((isMemory || isEncrypted) ? QByteArrayLiteral(":memory:")
                                                                   : QFile::encodeName(openTarget));
    auto opened = duckdb_open_ext(openBytes.constData(), &instance->handle, config, &error);
    duckdb_destroy_config(&config);
    if (opened != DuckDBSuccess) {
        const auto message = error ? QString::fromUtf8(error) : QString("无法打开 DuckDB 数据库");
        duckdb_free(error);
        native::fail(message);
    }
    duckdb_free(error);
    if (cacheable) {
        std::lock_guard lock(mutex);
        instances.insert(key, instance);
    }
    return instance;
}
struct Result {
    duckdb_result value{};
    ~Result() { duckdb_destroy_result(&value); }
};
struct Prepared {
    duckdb_prepared_statement value = nullptr;
    ~Prepared() { duckdb_destroy_prepare(&value); }
};

struct Chunk {
    duckdb_data_chunk value = nullptr;
    ~Chunk() { if (value) duckdb_destroy_data_chunk(&value); }
};
struct Column {
    duckdb_logical_type type;
    duckdb_type kind;
    Column(duckdb_result &result, idx_t index)
        : type(duckdb_column_logical_type(&result, index)), kind(duckdb_column_type(&result, index)) {}
    QString scalarTypeName() const {
        return duckdb_fmt::formatDuckDbLogicalTypeName(type);
    }
    ~Column() { duckdb_destroy_logical_type(&type); }
    Column(const Column &) = delete;
    Column(Column &&other) noexcept : type(std::exchange(other.type, nullptr)), kind(other.kind) {}
};

template<typename T> T vectorValue(const void *data, idx_t row) {
    T value;
    std::memcpy(&value, static_cast<const char *>(data) + sizeof(T) * row, sizeof(T));
    return value;
}

duckdb_value scalar(const Column &column, const void *data, idx_t row) {
    switch (column.kind) {
    case DUCKDB_TYPE_BOOLEAN: return duckdb_create_bool(vectorValue<bool>(data, row));
    case DUCKDB_TYPE_TINYINT: return duckdb_create_int8(vectorValue<int8_t>(data, row));
    case DUCKDB_TYPE_SMALLINT: return duckdb_create_int16(vectorValue<int16_t>(data, row));
    case DUCKDB_TYPE_INTEGER: return duckdb_create_int32(vectorValue<int32_t>(data, row));
    case DUCKDB_TYPE_BIGINT: return duckdb_create_int64(vectorValue<int64_t>(data, row));
    case DUCKDB_TYPE_UTINYINT: return duckdb_create_uint8(vectorValue<uint8_t>(data, row));
    case DUCKDB_TYPE_USMALLINT: return duckdb_create_uint16(vectorValue<uint16_t>(data, row));
    case DUCKDB_TYPE_UINTEGER: return duckdb_create_uint32(vectorValue<uint32_t>(data, row));
    case DUCKDB_TYPE_UBIGINT: return duckdb_create_uint64(vectorValue<uint64_t>(data, row));
    case DUCKDB_TYPE_HUGEINT: return duckdb_create_hugeint(vectorValue<duckdb_hugeint>(data, row));
    case DUCKDB_TYPE_UHUGEINT: return duckdb_create_uhugeint(vectorValue<duckdb_uhugeint>(data, row));
    case DUCKDB_TYPE_FLOAT: return duckdb_create_float(vectorValue<float>(data, row));
    case DUCKDB_TYPE_DOUBLE: return duckdb_create_double(vectorValue<double>(data, row));
    case DUCKDB_TYPE_DATE: return duckdb_create_date(vectorValue<duckdb_date>(data, row));
    case DUCKDB_TYPE_TIME: return duckdb_create_time(vectorValue<duckdb_time>(data, row));
    case DUCKDB_TYPE_TIME_TZ: return duckdb_create_time_tz_value(vectorValue<duckdb_time_tz>(data, row));
    case DUCKDB_TYPE_TIMESTAMP: return duckdb_create_timestamp(vectorValue<duckdb_timestamp>(data, row));
    case DUCKDB_TYPE_TIMESTAMP_TZ: return duckdb_create_timestamp_tz(vectorValue<duckdb_timestamp>(data, row));
    case DUCKDB_TYPE_TIMESTAMP_S: return duckdb_create_timestamp_s(vectorValue<duckdb_timestamp_s>(data, row));
    case DUCKDB_TYPE_TIMESTAMP_MS: return duckdb_create_timestamp_ms(vectorValue<duckdb_timestamp_ms>(data, row));
    case DUCKDB_TYPE_TIMESTAMP_NS: return duckdb_create_timestamp_ns(vectorValue<duckdb_timestamp_ns>(data, row));
    case DUCKDB_TYPE_INTERVAL: return duckdb_create_interval(vectorValue<duckdb_interval>(data, row));
    case DUCKDB_TYPE_DECIMAL: {
        auto lower = [](int64_t value) { return duckdb_hugeint{uint64_t(value), value < 0 ? -1 : 0}; };
        duckdb_hugeint value;
        switch (duckdb_decimal_internal_type(column.type)) {
        case DUCKDB_TYPE_SMALLINT: value = lower(vectorValue<int16_t>(data, row)); break;
        case DUCKDB_TYPE_INTEGER: value = lower(vectorValue<int32_t>(data, row)); break;
        case DUCKDB_TYPE_BIGINT: value = lower(vectorValue<int64_t>(data, row)); break;
        case DUCKDB_TYPE_HUGEINT: value = vectorValue<duckdb_hugeint>(data, row); break;
        default: return nullptr;
        }
        return duckdb_create_decimal({duckdb_decimal_width(column.type), duckdb_decimal_scale(column.type), value});
    }
    default: return nullptr;
    }
}

QVariant cell(const Column &column, duckdb_vector vector, idx_t row, native::Collector &collector) {
    const auto *validity = duckdb_vector_get_validity(vector);
    if (validity && !duckdb_validity_row_is_valid(const_cast<uint64_t *>(validity), row)) return {};
    const auto *data = duckdb_vector_get_data(vector);
    const auto length = [&](auto size) {
        collector.result.cellTruncated |= size > decltype(size)(collector.limits.maxCellBytes);
        return int(qMin(size, decltype(size)(collector.limits.maxCellBytes)));
    };
    if (column.kind == DUCKDB_TYPE_VARCHAR || column.kind == DUCKDB_TYPE_BLOB) {
        auto value = vectorValue<duckdb_string_t>(data, row);
        const auto size = length(duckdb_string_t_length(value));
        const auto *bytes = duckdb_string_t_data(&value);
        return column.kind == DUCKDB_TYPE_BLOB ? QVariant(QByteArray(bytes, size)) : QVariant(QString::fromUtf8(bytes, size));
    }
    auto value = scalar(column, data, row);
    if (!value)
        return duckdb_fmt::formatDuckDbComplexCell(column.type, vector, row, collector.limits.maxCellBytes, collector.result.cellTruncated);
    auto *text = duckdb_get_varchar(value);
    duckdb_destroy_value(&value);
    const auto result = text ? QString::fromUtf8(text, length(std::strlen(text))) : QString{};
    duckdb_free(text);
    return result;
}

class DuckDatabase final : public Database, private IBulkIngest {
    std::shared_ptr<Instance> instance_;
    duckdb_connection connection_ = nullptr;
    bool active_ = false;

public:
    void *queryTrait(DriverTraitId id) override {
        return id == DriverTraitId::BulkIngest ? static_cast<IBulkIngest *>(this) : nullptr;
    }
    BulkIngestFormat preferredBulkIngestFormat() const override {
        return BulkIngestFormat::TypedRows;
    }
    BulkIngestResult ingestRowBatches(const BulkIngestRequest &req,
                                      const BulkRowProducer &producer,
                                      const Cancellation &cancel) override {
        BulkIngestResult result;
        result.engineLabel = QStringLiteral("DuckDB Appender");
        if (!connection_ || req.table.trimmed().isEmpty() || !producer ||
            (req.tableColumnCount > 0 && int(req.columns.size()) != req.tableColumnCount)) {
            result.supported = false;
            return result;
        }
        const QByteArray schemaUtf8 = req.schema.trimmed().toUtf8();
        const QByteArray tableUtf8 = req.table.trimmed().toUtf8();
        duckdb_appender appender = nullptr;
        if (duckdb_appender_create(connection_,
                                   schemaUtf8.isEmpty() ? nullptr : schemaUtf8.constData(),
                                   tableUtf8.constData(),
                                   &appender) != DuckDBSuccess || !appender) {
            if (appender) duckdb_appender_destroy(&appender);
            result.supported = false;
            return result;
        }
        struct AppenderGuard {
            duckdb_appender a = nullptr;
            ~AppenderGuard() { if (a) duckdb_appender_destroy(&a); }
        } guard{appender};
        const int colCount = int(req.columns.size());
        result.supported = true;
        QVector<QVector<QVariant>> batch;
        batch.reserve(4096);
        while (true) {
            if (cancel && cancel->load()) {
                result.cancelled = true;
                return result;
            }
            batch.clear();
            if (!producer(batch, 4096) || batch.isEmpty())
                break;
            for (int r = 0; r < int(batch.size()); ++r) {
                if (cancel && cancel->load()) {
                    result.cancelled = true;
                    return result;
                }
                const auto &row = batch.at(r);
                if (colCount > 0 && int(row.size()) != colCount) {
                    result.error = QStringLiteral("DuckDB Appender 列数与目标表不一致。");
                    return result;
                }
                for (int c = 0; c < int(row.size()); ++c) {
                    const QVariant &v = row.at(c);
                    duckdb_state st = DuckDBSuccess;
                    if (!v.isValid() || v.isNull()) {
                        st = duckdb_append_null(appender);
                    } else {
                        const int t = v.userType();
                        if (t == QMetaType::Bool) {
                            st = duckdb_append_bool(appender, v.toBool());
                        } else if (t == QMetaType::QByteArray) {
                            const QByteArray b = v.toByteArray();
                            st = duckdb_append_blob(appender, b.constData(), idx_t(b.size()));
                        } else if (t == QMetaType::Double || t == QMetaType::Float) {
                            st = duckdb_append_double(appender, v.toDouble());
                        } else if (t == QMetaType::Int || t == QMetaType::UInt ||
                                   t == QMetaType::LongLong ||
                                   (t == QMetaType::ULongLong && v.toULongLong() <= quint64(std::numeric_limits<int64_t>::max()))) {
                            st = duckdb_append_int64(appender, v.toLongLong());
                        } else {
                            const QByteArray utf8 = v.toString().toUtf8();
                            st = duckdb_append_varchar_length(appender, utf8.constData(), idx_t(utf8.size()));
                        }
                    }
                    if (st != DuckDBSuccess) {
                        const char *err = duckdb_appender_error(appender);
                        result.error = err ? QString::fromUtf8(err) : QStringLiteral("DuckDB Appender 写入字段失败。");
                        return result;
                    }
                }
                if (duckdb_appender_end_row(appender) != DuckDBSuccess) {
                    const char *err = duckdb_appender_error(appender);
                    result.error = err ? QString::fromUtf8(err) : QStringLiteral("DuckDB Appender 提交行失败。");
                    return result;
                }
                ++result.rowsInserted;
            }
            if (duckdb_appender_flush(appender) != DuckDBSuccess) {
                const char *err = duckdb_appender_error(appender);
                result.error = err ? QString::fromUtf8(err) : QStringLiteral("DuckDB Appender 刷盘失败。");
                return result;
            }
        }
        if (duckdb_appender_close(appender) != DuckDBSuccess) {
            const char *err = duckdb_appender_error(appender);
            result.error = err ? QString::fromUtf8(err) : QStringLiteral("DuckDB Appender 关闭失败。");
        }
        return result;
    }
    explicit DuckDatabase(const ConnectionProfile& profile) : instance_(openInstance(profile)) {
        if (duckdb_connect(instance_->handle, &connection_) != DuckDBSuccess) native::fail("无法创建 DuckDB 会话");
        if (profile.duckdb.encrypted) {
            const QString absPath = QFileInfo(profile.database).canonicalFilePath();
            const QString attachSql = buildDuckDbEncryptedAttachSql(absPath, profile.password, profile.readOnly);
            if (attachSql.isEmpty()) {
                duckdb_disconnect(&connection_);
                native::fail("DuckDB 加密文件路径或密钥无效");
            }
            const QByteArray sqlUtf8 = attachSql.toUtf8();
            duckdb_result res{};
            if (duckdb_query(connection_, sqlUtf8.constData(), &res) != DuckDBSuccess) {
                const char *err = duckdb_result_error(&res);
                const QString msg = err ? QString::fromUtf8(err) : QStringLiteral("无法打开加密 DuckDB 数据库");
                duckdb_destroy_result(&res);
                duckdb_disconnect(&connection_);
                native::fail(msg);
            }
            duckdb_destroy_result(&res);
        }
        const QStringList bootstrap = buildDuckDbSessionBootstrapSql(profile);
        for (int i = 0; i < int(bootstrap.size()); ++i) {
            const QByteArray sqlUtf8 = bootstrap.at(i).toUtf8();
            duckdb_result res{};
            if (duckdb_query(connection_, sqlUtf8.constData(), &res) != DuckDBSuccess) {
                const char *err = duckdb_result_error(&res);
                const QString msg = err ? QString::fromUtf8(err) : QStringLiteral("DuckDB 初始化语句失败");
                duckdb_destroy_result(&res);
                if (!msg.contains(QLatin1String("already attached"), Qt::CaseInsensitive)) {
                    duckdb_disconnect(&connection_);
                    native::fail(msg);
                }
            } else {
                duckdb_destroy_result(&res);
            }
        }
    }
    ~DuckDatabase() override { duckdb_disconnect(&connection_); }
    QString serverVersion() override { return QString::fromUtf8(duckdb_library_version()); }
    TransactionState transactionState() const override { return active_ ? TransactionState::Active : TransactionState::Idle; }
    QStringList tables() override { return {}; }
    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }
    QueryResult executeBound(const QString& text, const QVector<QVariant>& args, QueryLimits limits,
                             const Cancellation& cancel) override {
        native::validate(text, sql::Dialect::PostgreSQL);
        native::Collector collector(limits);
        auto& out = collector.result;
        if (cancel->load()) { out.cancelled = true; return out; }
        std::mutex watchMu;
        std::condition_variable watchCv;
        bool watchDone = false;
        const Progress progressCb = progress_;
        std::thread watchThread([this, cancel, &watchMu, &watchCv, &watchDone, progressCb] {
            double lastPct = -2.0;
            uint64_t lastRows = 0;
            auto lastPoll = std::chrono::steady_clock::now();
            bool interrupted = false;
            std::unique_lock<std::mutex> lock(watchMu);
            while (!watchDone) {
                if (!interrupted && cancel->load()) {
                    interrupted = true;
                    lock.unlock();
                    duckdb_interrupt(connection_);
                    lock.lock();
                    continue;
                }
                if (progressCb && !interrupted) {
                    const auto now = std::chrono::steady_clock::now();
                    if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPoll).count() >= 150) {
                        lastPoll = now;
                        const duckdb_query_progress_type prog = duckdb_query_progress(connection_);
                        const bool changed = (std::fabs(prog.percentage - lastPct) >= 0.1) || (prog.rows_processed != lastRows);
                        if (changed && (prog.percentage >= 0.0 || prog.rows_processed > 0)) {
                            lastPct = prog.percentage;
                            lastRows = prog.rows_processed;
                            lock.unlock();
                            progressCb(prog.percentage, qint64(prog.rows_processed), qint64(prog.total_rows_to_process));
                            lock.lock();
                        }
                    }
                }
                watchCv.wait_for(lock, std::chrono::milliseconds(20));
            }
        });
        struct WatchGuard {
            std::mutex &mu;
            std::condition_variable &cv;
            bool &done;
            std::thread &th;
            ~WatchGuard() {
                {
                    std::lock_guard<std::mutex> lk(mu);
                    done = true;
                }
                cv.notify_one();
                if (th.joinable()) th.join();
            }
        } watchGuard{watchMu, watchCv, watchDone, watchThread};
        const auto bytes = text.toUtf8();
        const std::string_view sqlView(bytes.constData(), std::size_t(bytes.size()));
        QString command;
        const auto lexed = sql::lex(sqlView, sql::Dialect::PostgreSQL);
        for (const auto &tok : lexed.tokens) {
            if (tok.kind == sql::TokenKind::Comment) continue;
            if (tok.kind == sql::TokenKind::Word) {
                command = QString::fromUtf8(bytes.constData() + tok.begin, int(tok.end - tok.begin)).toUpper();
            }
            break;
        }
        const bool isTxBegin = (command == QLatin1String("BEGIN") || command == QLatin1String("START"));
        const bool isTxEnd = (command == QLatin1String("COMMIT") || command == QLatin1String("ROLLBACK") ||
                              command == QLatin1String("ABORT") || command == QLatin1String("END"));
        const QString upperPrefix = text.trimmed().left(24).toUpper();
        const bool multiStmtDirect = args.isEmpty() &&
            (isTxBegin || isTxEnd ||
             upperPrefix.startsWith(QLatin1String("COPY FROM DATABASE")) ||
             upperPrefix.startsWith(QLatin1String("IMPORT DATABASE")));
        Result result;
        if (multiStmtDirect) {
            if (duckdb_query(connection_, bytes.constData(), &result.value) != DuckDBSuccess) {
                out.error = QString::fromUtf8(duckdb_result_error(&result.value));
                out.cancelled = cancel->load();
                return out;
            }
        } else {
            Prepared prepared;
            if (duckdb_prepare(connection_, bytes.constData(), &prepared.value) != DuckDBSuccess) {
                out.error = QString::fromUtf8(duckdb_prepare_error(prepared.value));
                out.cancelled = cancel->load();
                return out;
            }
            if (duckdb_nparams(prepared.value) != idx_t(args.size())) { out.error = "DuckDB 参数数量不匹配"; return out; }
            for (int i = 0; i < args.size(); ++i) {
                const auto& value = args.at(i);
                const auto index = idx_t(i + 1);
                duckdb_state bound;
                if (!value.isValid() || value.isNull()) bound = duckdb_bind_null(prepared.value, index);
                else if (value.userType() == QMetaType::QByteArray) {
                    const auto data = value.toByteArray();
                    bound = duckdb_bind_blob(prepared.value, index, data.constData(), data.size());
                } else if (value.userType() == QMetaType::Bool) {
                    bound = duckdb_bind_boolean(prepared.value, index, value.toBool());
                } else if (value.userType() == QMetaType::Int || value.userType() == QMetaType::LongLong) {
                    bound = duckdb_bind_int64(prepared.value, index, value.toLongLong());
                } else if (value.userType() == QMetaType::Double) {
                    bound = duckdb_bind_double(prepared.value, index, value.toDouble());
                } else {
                    const auto data = value.toString().toUtf8();
                    bound = duckdb_bind_varchar_length(prepared.value, index, data.constData(), data.size());
                }
                if (bound != DuckDBSuccess) { out.error = "无法绑定 DuckDB 参数"; return out; }
            }
            if (duckdb_execute_prepared_streaming(prepared.value, &result.value) != DuckDBSuccess) {
                out.error = QString::fromUtf8(duckdb_result_error(&result.value));
                out.cancelled = cancel->load();
                return out;
            }
        }
        if (isTxBegin) active_ = true;
        else if (isTxEnd) active_ = false;
        out.affectedRows = duckdb_rows_changed(&result.value);
        const auto columns = duckdb_column_count(&result.value);
        if (columns > 4096) { out.error = "DuckDB 结果列数超出上限"; return out; }
        for (idx_t c = 0; c < columns; ++c) out.columns << QString::fromUtf8(duckdb_column_name(&result.value, c));
        if (duckdb_result_return_type(result.value) != DUCKDB_RESULT_TYPE_QUERY_RESULT) {
            out.columns.clear();
            return out;
        }
        std::vector<Column> metadata;
        metadata.reserve(columns);
        for (idx_t c = 0; c < columns; ++c) {
            const auto& column=metadata.emplace_back(result.value,c);
            out.columnTypes<<column.scalarTypeName();
        }
        while (!cancel->load() && !out.truncated) {
            Chunk chunk{duckdb_fetch_chunk(result.value)};
            if (!chunk.value) break;
            const auto count = duckdb_data_chunk_get_size(chunk.value);
            for (idx_t r = 0; r < count && !cancel->load(); ++r) {
                if (out.rows.size() >= limits.maxRows) { out.truncated = true; break; }
                QVector<QVariant> row;
                row.reserve(int(columns));
                for (idx_t c = 0; c < columns; ++c)
                    row << cell(metadata[c], duckdb_data_chunk_get_vector(chunk.value, c), r, collector);
                if (!collector.add(std::move(row))) break;
                if (preview_) preview_(out);
            }
        }
        if (const auto *error = duckdb_result_error(&result.value); error && !cancel->load()) out.error = QString::fromUtf8(error);
        out.cancelled = cancel->load();
        return out;
    }
};
}
QString duckDbClientVersion() { return QString::fromUtf8(duckdb_library_version()); }

void createDuckDbFileNative(const QString& absPath, const QStringList& initSql) {
    duckdb_config config = nullptr;
    if (duckdb_create_config(&config) != DuckDBSuccess)
        native::fail("无法创建 DuckDB 配置");
    const bool cfgOk =
        duckdb_set_config(config, "access_mode", "READ_WRITE") == DuckDBSuccess &&
        duckdb_set_config(config, "autoinstall_known_extensions", "false") == DuckDBSuccess &&
        duckdb_set_config(config, "autoload_known_extensions", "false") == DuckDBSuccess;
    if (!cfgOk) {
        duckdb_destroy_config(&config);
        native::fail("无法应用 DuckDB 文件及扩展配置");
    }
    duckdb_database db = nullptr;
    char* error = nullptr;
    const auto opened = duckdb_open_ext(QFile::encodeName(absPath).constData(), &db, config, &error);
    duckdb_destroy_config(&config);
    if (opened != DuckDBSuccess) {
        const auto message = error ? QString::fromUtf8(error) : QStringLiteral("无法创建 DuckDB 数据库");
        duckdb_free(error);
        native::fail(message);
    }
    duckdb_free(error);
    duckdb_connection conn = nullptr;
    if (duckdb_connect(db, &conn) != DuckDBSuccess) {
        duckdb_close(&db);
        native::fail("无法创建 DuckDB 初始化会话");
    }
    auto runInit = [&](const QByteArray& sqlUtf8, const QString& fallbackMsg) {
        duckdb_result res{};
        const auto qrc = duckdb_query(conn, sqlUtf8.constData(), &res);
        if (qrc != DuckDBSuccess) {
            const char* err = duckdb_result_error(&res);
            const QString msg = err ? QString::fromUtf8(err) : fallbackMsg;
            duckdb_destroy_result(&res);
            duckdb_disconnect(&conn);
            duckdb_close(&db);
            native::fail(msg);
        }
        duckdb_destroy_result(&res);
    };
    for (const QString& stmt : initSql) {
        if (!stmt.trimmed().isEmpty())
            runInit(stmt.toUtf8(), QStringLiteral("DuckDB 导入初始数据失败"));
    }
    runInit(QByteArrayLiteral("CHECKPOINT;"), QStringLiteral("DuckDB 初始化失败"));
    duckdb_disconnect(&conn);
    duckdb_close(&db);
    if (!QFileInfo(absPath).isFile())
        native::fail("未能生成 DuckDB 数据库文件");
}

std::unique_ptr<Database> connectDuckDb(const ConnectionProfile& profile) {
    return std::make_unique<DuckDatabase>(profile);
}
}
