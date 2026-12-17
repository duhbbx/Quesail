#include <duckdb.h>
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {
struct Instance {
    duckdb_database handle = nullptr;
    duckdb_connection conn = nullptr;
    ~Instance() {
        if (conn) duckdb_disconnect(&conn);
        if (handle) duckdb_close(&handle);
    }
};

void writeReply(const QJsonObject &obj) {
    const QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    std::cout.write(line.constData(), std::streamsize(line.size()));
    std::cout.put('\n');
    std::cout.flush();
}

QJsonObject errorReply(const QString &message) {
    return QJsonObject{{QStringLiteral("error"), message}};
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

QString scalarTypeName(duckdb_logical_type ltype, duckdb_type kind) {
    switch (kind) {
    case DUCKDB_TYPE_BOOLEAN: return QStringLiteral("BOOLEAN");
    case DUCKDB_TYPE_TINYINT: return QStringLiteral("TINYINT");
    case DUCKDB_TYPE_SMALLINT: return QStringLiteral("SMALLINT");
    case DUCKDB_TYPE_INTEGER: return QStringLiteral("INTEGER");
    case DUCKDB_TYPE_BIGINT: return QStringLiteral("BIGINT");
    case DUCKDB_TYPE_UTINYINT: return QStringLiteral("UTINYINT");
    case DUCKDB_TYPE_USMALLINT: return QStringLiteral("USMALLINT");
    case DUCKDB_TYPE_UINTEGER: return QStringLiteral("UINTEGER");
    case DUCKDB_TYPE_UBIGINT: return QStringLiteral("UBIGINT");
    case DUCKDB_TYPE_HUGEINT: return QStringLiteral("HUGEINT");
    case DUCKDB_TYPE_UHUGEINT: return QStringLiteral("UHUGEINT");
    case DUCKDB_TYPE_FLOAT: return QStringLiteral("FLOAT");
    case DUCKDB_TYPE_DOUBLE: return QStringLiteral("DOUBLE");
    case DUCKDB_TYPE_DATE: return QStringLiteral("DATE");
    case DUCKDB_TYPE_TIME: return QStringLiteral("TIME");
    case DUCKDB_TYPE_TIME_TZ: return QStringLiteral("TIME WITH TIME ZONE");
    case DUCKDB_TYPE_TIMESTAMP: return QStringLiteral("TIMESTAMP");
    case DUCKDB_TYPE_TIMESTAMP_TZ: return QStringLiteral("TIMESTAMP WITH TIME ZONE");
    case DUCKDB_TYPE_TIMESTAMP_S: return QStringLiteral("TIMESTAMP_S");
    case DUCKDB_TYPE_TIMESTAMP_MS: return QStringLiteral("TIMESTAMP_MS");
    case DUCKDB_TYPE_TIMESTAMP_NS: return QStringLiteral("TIMESTAMP_NS");
    case DUCKDB_TYPE_INTERVAL: return QStringLiteral("INTERVAL");
    case DUCKDB_TYPE_VARCHAR: return QStringLiteral("VARCHAR");
    case DUCKDB_TYPE_BLOB: return QStringLiteral("BLOB");
    case DUCKDB_TYPE_DECIMAL:
        return QStringLiteral("DECIMAL(%1,%2)")
            .arg(duckdb_decimal_width(ltype))
            .arg(duckdb_decimal_scale(ltype));
    default: return QStringLiteral("VARCHAR");
    }
}

template <typename T>
T vectorValue(const void *data, idx_t row) {
    T v{};
    std::memcpy(&v, static_cast<const char *>(data) + sizeof(T) * row, sizeof(T));
    return v;
}

duckdb_value makeScalar(duckdb_logical_type ltype, duckdb_type kind, const void *data, idx_t row) {
    switch (kind) {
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
        auto lower = [](int64_t v) { return duckdb_hugeint{uint64_t(v), v < 0 ? -1 : 0}; };
        duckdb_hugeint v{};
        switch (duckdb_decimal_internal_type(ltype)) {
        case DUCKDB_TYPE_SMALLINT: v = lower(vectorValue<int16_t>(data, row)); break;
        case DUCKDB_TYPE_INTEGER: v = lower(vectorValue<int32_t>(data, row)); break;
        case DUCKDB_TYPE_BIGINT: v = lower(vectorValue<int64_t>(data, row)); break;
        case DUCKDB_TYPE_HUGEINT: v = vectorValue<duckdb_hugeint>(data, row); break;
        default: return nullptr;
        }
        return duckdb_create_decimal({duckdb_decimal_width(ltype), duckdb_decimal_scale(ltype), v});
    }
    default: return nullptr;
    }
}

QJsonValue encodeDuckCell(duckdb_logical_type ltype, duckdb_type kind, duckdb_vector vector, idx_t row,
                          int maxCell, bool &cellTruncated, int &cellBytesOut) {
    const auto *validity = duckdb_vector_get_validity(vector);
    if (validity && !duckdb_validity_row_is_valid(const_cast<uint64_t *>(validity), row)) {
        cellBytesOut = 0;
        return QJsonValue::Null;
    }
    const auto *data = duckdb_vector_get_data(vector);
    if (kind == DUCKDB_TYPE_VARCHAR || kind == DUCKDB_TYPE_BLOB) {
        auto s = vectorValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const int take = int(qMin<uint32_t>(rawLen, uint32_t(maxCell)));
        cellTruncated |= rawLen > uint32_t(maxCell);
        const char *bytes = duckdb_string_t_data(&s);
        cellBytesOut = take;
        if (kind == DUCKDB_TYPE_BLOB)
            return QJsonObject{{QStringLiteral("bytes"), QString::fromLatin1(QByteArray(bytes, take).toBase64())}};
        return QString::fromUtf8(bytes, take);
    }
    if (kind == DUCKDB_TYPE_BOOLEAN) {
        cellBytesOut = 1;
        return vectorValue<bool>(data, row);
    }
    if (kind == DUCKDB_TYPE_BIGINT) {
        cellBytesOut = 8;
        return QJsonObject{{QStringLiteral("integer"), QString::number(vectorValue<int64_t>(data, row))}};
    }
    if (kind == DUCKDB_TYPE_UBIGINT) {
        cellBytesOut = 8;
        return QJsonObject{{QStringLiteral("uinteger"), QString::number(vectorValue<uint64_t>(data, row))}};
    }
    duckdb_value val = makeScalar(ltype, kind, data, row);
    if (!val) {
        cellBytesOut = 16;
        return QStringLiteral("请转换为 VARCHAR 查看此类型");
    }
    char *text = duckdb_value_to_string(val);
    duckdb_destroy_value(&val);
    if (!text) {
        cellBytesOut = 0;
        return QString{};
    }
    const size_t rawLen = std::strlen(text);
    const int take = int(qMin(rawLen, size_t(maxCell)));
    cellTruncated |= rawLen > size_t(maxCell);
    const QString out = QString::fromUtf8(text, take);
    duckdb_free(text);
    cellBytesOut = take * 2;
    return out;
}
} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    Instance instance;
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty())
            continue;
        const auto doc = QJsonDocument::fromJson(QByteArray(line.data(), int(line.size())));
        if (!doc.isObject()) {
            writeReply(errorReply(QStringLiteral("无效的 JSON 请求")));
            continue;
        }
        const auto req = doc.object();
        const auto op = req.value(QStringLiteral("operation")).toString();
        if (op == QStringLiteral("open")) {
            if (instance.handle) {
                writeReply(errorReply(QStringLiteral("DuckDB 会话已打开")));
                continue;
            }
            const auto dbPath = req.value(QStringLiteral("database")).toString();
            const bool readOnly = req.value(QStringLiteral("readOnly")).toBool();
            duckdb_config cfg = nullptr;
            if (duckdb_create_config(&cfg) != DuckDBSuccess) {
                writeReply(errorReply(QStringLiteral("无法创建 DuckDB 配置")));
                continue;
            }
            const bool cfgOk = duckdb_set_config(cfg, "access_mode", readOnly ? "READ_ONLY" : "READ_WRITE") == DuckDBSuccess &&
                               duckdb_set_config(cfg, "autoinstall_known_extensions", "false") == DuckDBSuccess &&
                               duckdb_set_config(cfg, "autoload_known_extensions", "false") == DuckDBSuccess;
            if (!cfgOk) {
                duckdb_destroy_config(&cfg);
                writeReply(errorReply(QStringLiteral("无法应用 DuckDB 配置")));
                continue;
            }
            char *err = nullptr;
            const auto rc = duckdb_open_ext(QFile::encodeName(dbPath).constData(), &instance.handle, cfg, &err);
            duckdb_destroy_config(&cfg);
            if (rc != DuckDBSuccess) {
                const QString msg = err ? QString::fromUtf8(err) : QStringLiteral("无法打开 DuckDB 数据库");
                duckdb_free(err);
                writeReply(errorReply(msg));
                continue;
            }
            duckdb_free(err);
            if (duckdb_connect(instance.handle, &instance.conn) != DuckDBSuccess) {
                writeReply(errorReply(QStringLiteral("无法创建 DuckDB 会话")));
                continue;
            }
            writeReply(QJsonObject{{QStringLiteral("version"), QString::fromUtf8(duckdb_library_version())}});
        } else if (op == QStringLiteral("query")) {
            if (!instance.conn) {
                writeReply(errorReply(QStringLiteral("DuckDB 会话尚未打开")));
                continue;
            }
            const auto sql = req.value(QStringLiteral("query")).toString().toUtf8();
            const auto params = req.value(QStringLiteral("params")).toArray();
            const int maxRows = qBound(1, req.value(QStringLiteral("maxRows")).toInt(1000), 100000);
            const int maxCell = qBound(1, req.value(QStringLiteral("maxCell")).toInt(65536), 1048576);
            const qint64 maxBytes = qBound(qint64(1024), qint64(req.value(QStringLiteral("maxBytes")).toDouble(16 * 1024 * 1024)), qint64(20 * 1024 * 1024));

            Prepared prepared;
            if (duckdb_prepare(instance.conn, sql.constData(), &prepared.value) != DuckDBSuccess) {
                writeReply(errorReply(QString::fromUtf8(duckdb_prepare_error(prepared.value))));
                continue;
            }
            if (duckdb_nparams(prepared.value) != idx_t(params.size())) {
                writeReply(errorReply(QStringLiteral("DuckDB 参数数量不匹配")));
                continue;
            }
            bool bindOk = true;
            for (int i = 0; i < params.size(); ++i) {
                const auto v = params.at(i);
                const idx_t idx = idx_t(i + 1);
                duckdb_state s = DuckDBError;
                if (v.isNull() || v.isUndefined()) s = duckdb_bind_null(prepared.value, idx);
                else if (v.isBool()) s = duckdb_bind_boolean(prepared.value, idx, v.toBool());
                else if (v.isDouble()) s = duckdb_bind_double(prepared.value, idx, v.toDouble());
                else if (v.isObject() && v.toObject().contains(QStringLiteral("integer"))) {
                    s = duckdb_bind_int64(prepared.value, idx, v.toObject().value(QStringLiteral("integer")).toString().toLongLong());
                } else if (v.isObject() && v.toObject().contains(QStringLiteral("bytes"))) {
                    const QByteArray b = QByteArray::fromBase64(v.toObject().value(QStringLiteral("bytes")).toString().toLatin1());
                    s = duckdb_bind_blob(prepared.value, idx, b.constData(), idx_t(b.size()));
                } else {
                    const QByteArray b = v.toString().toUtf8();
                    s = duckdb_bind_varchar_length(prepared.value, idx, b.constData(), idx_t(b.size()));
                }
                if (s != DuckDBSuccess) {
                    bindOk = false;
                    break;
                }
            }
            if (!bindOk) {
                writeReply(errorReply(QStringLiteral("无法绑定 DuckDB 参数")));
                continue;
            }
            Result result;
            if (duckdb_execute_prepared_streaming(prepared.value, &result.value) != DuckDBSuccess) {
                writeReply(errorReply(QString::fromUtf8(duckdb_result_error(&result.value))));
                continue;
            }
            QJsonObject reply;
            reply.insert(QStringLiteral("affectedRows"), qint64(duckdb_rows_changed(&result.value)));
            if (duckdb_result_return_type(result.value) != DUCKDB_RESULT_TYPE_QUERY_RESULT) {
                writeReply(reply);
                continue;
            }
            const idx_t ncols = duckdb_column_count(&result.value);
            if (ncols > 4096) {
                writeReply(errorReply(QStringLiteral("DuckDB 结果列数超出上限")));
                continue;
            }
            QJsonArray cols, types;
            std::vector<duckdb_logical_type> ltypes;
            std::vector<duckdb_type> kinds;
            ltypes.reserve(ncols);
            kinds.reserve(ncols);
            for (idx_t c = 0; c < ncols; ++c) {
                cols.append(QString::fromUtf8(duckdb_column_name(&result.value, c)));
                auto lt = duckdb_column_logical_type(&result.value, c);
                auto k = duckdb_column_type(&result.value, c);
                ltypes.push_back(lt);
                kinds.push_back(k);
                types.append(scalarTypeName(lt, k));
            }
            QJsonArray rows;
            bool truncated = false;
            bool cellTruncated = false;
            qint64 cachedBytes = 0;
            while (!truncated) {
                Chunk chunk{duckdb_fetch_chunk(result.value)};
                if (!chunk.value)
                    break;
                const idx_t count = duckdb_data_chunk_get_size(chunk.value);
                for (idx_t r = 0; r < count; ++r) {
                    if (rows.size() >= maxRows) {
                        truncated = true;
                        break;
                    }
                    QJsonArray row;
                    qint64 rowBytes = 64 + qint64(ncols) * 48;
                    for (idx_t c = 0; c < ncols; ++c) {
                        int cb = 0;
                        row.append(encodeDuckCell(ltypes[c], kinds[c], duckdb_data_chunk_get_vector(chunk.value, c), r,
                                                  maxCell, cellTruncated, cb));
                        rowBytes += cb;
                    }
                    if (cachedBytes + rowBytes > maxBytes) {
                        truncated = true;
                        break;
                    }
                    cachedBytes += rowBytes;
                    rows.append(row);
                }
            }
            for (auto lt : ltypes)
                duckdb_destroy_logical_type(&lt);
            reply.insert(QStringLiteral("columns"), cols);
            reply.insert(QStringLiteral("types"), types);
            reply.insert(QStringLiteral("rows"), rows);
            reply.insert(QStringLiteral("truncated"), truncated);
            reply.insert(QStringLiteral("cellTruncated"), cellTruncated);
            writeReply(reply);
        } else {
            writeReply(errorReply(QStringLiteral("未知的 DuckDB Worker 操作")));
        }
    }
    return 0;
}
