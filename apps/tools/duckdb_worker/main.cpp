// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <duckdb.h>
#include "json_mini.hpp"
#include "duckdb_value_format_std.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef QUESAIL_WORKER_VERSION
#ifdef QUESAIL_WORKER_VERSION_RAW
#define QUESAIL_WORKER_STR_IMPL(x) #x
#define QUESAIL_WORKER_STR(x) QUESAIL_WORKER_STR_IMPL(x)
#define QUESAIL_WORKER_VERSION QUESAIL_WORKER_STR(QUESAIL_WORKER_VERSION_RAW)
#else
#define QUESAIL_WORKER_VERSION "dev"
#endif
#endif

namespace {

using Json = quesail::json_mini::Value;
constexpr int kProtocolVersion = 2;

Json capabilitiesJson() {
    Json arr = Json::array();
    arr.arrVal.push_back(Json::string("soft_cancel"));
    arr.arrVal.push_back(Json::string("progress"));
    arr.arrVal.push_back(Json::string("motherduck"));
    arr.arrVal.push_back(Json::string("encryption"));
    arr.arrVal.push_back(Json::string("bootstrap_sql"));
    return arr;
}

Json workerInfoObject() {
    Json info = Json::object();
    info.set("worker", Json::string("duckdb"));
    info.set("package", Json::string("duckdb-worker"));
    info.set("protocolVersion", Json::integer(kProtocolVersion));
    info.set("workerVersion", Json::string(QUESAIL_WORKER_VERSION));
    info.set("engineVersion", Json::string(duckdb_library_version()));
    info.set("capabilities", capabilitiesJson());
    return info;
}

struct Instance {
    duckdb_database handle = nullptr;
    duckdb_connection conn = nullptr;
    ~Instance() {
        if (conn) duckdb_disconnect(&conn);
        if (handle) duckdb_close(&handle);
    }
};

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

std::mutex g_replyMutex;

void writeReply(const Json &obj) {
    const std::string line = quesail::json_mini::stringify(obj);
    std::lock_guard<std::mutex> lock(g_replyMutex);
    std::cout.write(line.data(), static_cast<std::streamsize>(line.size()));
    std::cout.put('\n');
    std::cout.flush();
}

Json errorReply(const std::string &message) {
    Json obj = Json::object();
    obj.set("error", Json::string(message));
    return obj;
}

std::string toLowerAscii(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string toUpperAscii(std::string s) {
    for (char &c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool startsWith(const std::string &s, const std::string &prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool hasCtrl(const std::string &s) {
    for (char c : s) {
        if (c == '\0' || c == '\r' || c == '\n') return true;
    }
    return false;
}

std::string quoteSqlLit(const std::string &v) {
    std::string out;
    out.reserve(v.size() + 2);
    out.push_back('\'');
    for (char c : v) {
        if (c == '\'') out += "''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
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

Json encodeDuckCell(duckdb_logical_type ltype, duckdb_type kind, duckdb_vector vector, idx_t row,
                    size_t maxCell, bool &cellTruncated, size_t &cellBytesOut) {
    const auto *validity = duckdb_vector_get_validity(vector);
    if (validity && !duckdb_validity_row_is_valid(const_cast<uint64_t *>(validity), row)) {
        cellBytesOut = 0;
        return Json::null();
    }
    const auto *data = duckdb_vector_get_data(vector);
    if (kind == DUCKDB_TYPE_VARCHAR || kind == DUCKDB_TYPE_BLOB) {
        auto s = vectorValue<duckdb_string_t>(data, row);
        const uint32_t rawLen = duckdb_string_t_length(s);
        const size_t take = std::min<size_t>(rawLen, maxCell);
        if (rawLen > take) cellTruncated = true;
        const char *bytes = duckdb_string_t_data(&s);
        cellBytesOut = take;
        if (kind == DUCKDB_TYPE_BLOB) {
            Json obj = Json::object();
            obj.set("bytes", Json::string(quesail::json_mini::base64Encode(
                reinterpret_cast<const unsigned char *>(bytes), take)));
            return obj;
        }
        return Json::string(std::string(bytes, take));
    }
    if (kind == DUCKDB_TYPE_BOOLEAN) {
        cellBytesOut = 1;
        return Json::boolean(vectorValue<bool>(data, row));
    }
    if (kind == DUCKDB_TYPE_BIGINT) {
        cellBytesOut = 8;
        Json obj = Json::object();
        obj.set("integer", Json::string(std::to_string(vectorValue<int64_t>(data, row))));
        return obj;
    }
    if (kind == DUCKDB_TYPE_UBIGINT) {
        cellBytesOut = 8;
        Json obj = Json::object();
        obj.set("uinteger", Json::string(std::to_string(vectorValue<uint64_t>(data, row))));
        return obj;
    }
    duckdb_value val = makeScalar(ltype, kind, data, row);
    if (!val) {
        const std::string formatted = quesail::duckdb_fmt_std::formatComplexCell(
            ltype, vector, row, maxCell, cellTruncated);
        cellBytesOut = formatted.size() * 2;
        return Json::string(formatted);
    }
    char *text = duckdb_get_varchar(val);
    duckdb_destroy_value(&val);
    if (!text) {
        cellBytesOut = 0;
        return Json::string({});
    }
    const size_t rawLen = std::strlen(text);
    const size_t take = std::min<size_t>(rawLen, maxCell);
    if (rawLen > take) cellTruncated = true;
    std::string out(text, take);
    duckdb_free(text);
    cellBytesOut = take * 2;
    return Json::string(std::move(out));
}

Json runQueryRequest(duckdb_connection conn, const Json &req, const std::atomic<bool> &cancelled) {
    const std::string sql = req.getString("query");
    const auto &params = req.getArray("params");
    const int maxRows = int(std::max<int64_t>(1, std::min<int64_t>(req.getInt64("maxRows", 1000), 100000)));
    const size_t maxCell = size_t(std::max<int64_t>(1, std::min<int64_t>(req.getInt64("maxCell", 65536), 1048576)));
    const int64_t maxBytes = std::max<int64_t>(
        1024, std::min<int64_t>(int64_t(req.getDouble("maxBytes", 16 * 1024 * 1024)), 20 * 1024 * 1024));

    std::mutex progMu;
    std::condition_variable progCv;
    bool progDone = false;
    std::thread progThread([conn, &cancelled, &progMu, &progCv, &progDone] {
        double lastPct = -2.0;
        uint64_t lastRows = 0;
        std::unique_lock<std::mutex> lock(progMu);
        while (!progDone && !cancelled.load()) {
            progCv.wait_for(lock, std::chrono::milliseconds(150));
            if (progDone || cancelled.load()) break;
            const duckdb_query_progress_type prog = duckdb_query_progress(conn);
            const bool changed = (std::fabs(prog.percentage - lastPct) >= 0.1) || (prog.rows_processed != lastRows);
            if (changed && (prog.percentage >= 0.0 || prog.rows_processed > 0)) {
                lastPct = prog.percentage;
                lastRows = prog.rows_processed;
                lock.unlock();
                Json p = Json::object();
                p.set("type", Json::string("progress"));
                p.set("percentage", Json::number(prog.percentage));
                p.set("rowsProcessed", Json::string(std::to_string(static_cast<unsigned long long>(prog.rows_processed))));
                p.set("totalRows", Json::string(std::to_string(static_cast<unsigned long long>(prog.total_rows_to_process))));
                writeReply(p);
                lock.lock();
            }
        }
    });
    struct ProgGuard {
        std::mutex &mu;
        std::condition_variable &cv;
        bool &done;
        std::thread &th;
        ~ProgGuard() {
            { std::lock_guard<std::mutex> lk(mu); done = true; }
            cv.notify_one();
            if (th.joinable()) th.join();
        }
    } progGuard{progMu, progCv, progDone, progThread};

    auto skipLeadingCommentsAndSpace = [](const std::string &s) -> size_t {
        size_t i = 0;
        const size_t n = s.size();
        while (i < n) {
            const unsigned char ch = static_cast<unsigned char>(s[i]);
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                ++i;
            } else if (i + 1 < n && s[i] == '-' && s[i + 1] == '-') {
                i += 2;
                while (i < n && s[i] != '\n') ++i;
            } else if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
                i += 2;
                while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) ++i;
                i = (i + 1 < n) ? i + 2 : n;
            } else {
                break;
            }
        }
        return i;
    };
    const size_t codePos = skipLeadingCommentsAndSpace(sql);
    const std::string upperPrefix = toUpperAscii(sql.substr(codePos, 24));
    size_t wordEnd = 0;
    while (wordEnd < upperPrefix.size() &&
           ((upperPrefix[wordEnd] >= 'A' && upperPrefix[wordEnd] <= 'Z') || upperPrefix[wordEnd] == '_')) {
        ++wordEnd;
    }
    const std::string firstWord = upperPrefix.substr(0, wordEnd);
    const bool isTxControl = (firstWord == "BEGIN" || firstWord == "START" || firstWord == "COMMIT" ||
                              firstWord == "ROLLBACK" || firstWord == "ABORT" || firstWord == "END");
    const bool multiStmtDirect = params.empty() &&
        (isTxControl || startsWith(upperPrefix, "COPY FROM DATABASE") || startsWith(upperPrefix, "IMPORT DATABASE"));
    Result result;
    auto cancelledObj = [] {
        Json r = Json::object();
        r.set("cancelled", Json::boolean(true));
        return r;
    };
    if (multiStmtDirect) {
        if (duckdb_query(conn, sql.c_str(), &result.value) != DuckDBSuccess) {
            if (cancelled.load()) return cancelledObj();
            const char *e = duckdb_result_error(&result.value);
            return errorReply(e ? std::string(e) : std::string("DuckDB 查询失败"));
        }
    } else {
        Prepared prepared;
        if (duckdb_prepare(conn, sql.c_str(), &prepared.value) != DuckDBSuccess) {
            if (cancelled.load()) return cancelledObj();
            const char *e = duckdb_prepare_error(prepared.value);
            return errorReply(e ? std::string(e) : std::string("DuckDB 预处理失败"));
        }
        if (duckdb_nparams(prepared.value) != idx_t(params.size()))
            return errorReply("DuckDB 参数数量不匹配");
        bool bindOk = true;
        for (size_t i = 0; i < params.size(); ++i) {
            const auto &v = params[i];
            const idx_t idx = idx_t(i + 1);
            duckdb_state s = DuckDBError;
            if (v.isNull()) s = duckdb_bind_null(prepared.value, idx);
            else if (v.isBool()) s = duckdb_bind_boolean(prepared.value, idx, v.boolVal);
            else if (v.isNumber()) s = duckdb_bind_double(prepared.value, idx, v.numVal);
            else if (v.isObject() && v.has("integer")) {
                s = duckdb_bind_int64(prepared.value, idx, std::stoll(v.getString("integer", "0")));
            } else if (v.isObject() && v.has("bytes")) {
                const std::string b = quesail::json_mini::base64Decode(v.getString("bytes"));
                s = duckdb_bind_blob(prepared.value, idx, b.data(), idx_t(b.size()));
            } else {
                const std::string b = v.toString();
                s = duckdb_bind_varchar_length(prepared.value, idx, b.data(), idx_t(b.size()));
            }
            if (s != DuckDBSuccess) { bindOk = false; break; }
        }
        if (!bindOk) return errorReply("无法绑定 DuckDB 参数");
        if (duckdb_execute_prepared_streaming(prepared.value, &result.value) != DuckDBSuccess) {
            if (cancelled.load()) return cancelledObj();
            const char *e = duckdb_result_error(&result.value);
            return errorReply(e ? std::string(e) : std::string("DuckDB 执行失败"));
        }
    }
    if (cancelled.load()) return cancelledObj();

    Json reply = Json::object();
    reply.set("affectedRows", Json::integer(int64_t(duckdb_rows_changed(&result.value))));
    if (duckdb_result_return_type(result.value) != DUCKDB_RESULT_TYPE_QUERY_RESULT)
        return reply;
    const idx_t ncols = duckdb_column_count(&result.value);
    if (ncols > 4096) return errorReply("DuckDB 结果列数超出上限");

    Json cols = Json::array();
    Json types = Json::array();
    std::vector<duckdb_logical_type> ltypes;
    std::vector<duckdb_type> kinds;
    ltypes.reserve(ncols);
    kinds.reserve(ncols);
    for (idx_t c = 0; c < ncols; ++c) {
        const char *cname = duckdb_column_name(&result.value, c);
        cols.arrVal.push_back(Json::string(cname ? cname : ""));
        auto lt = duckdb_column_logical_type(&result.value, c);
        auto k = duckdb_column_type(&result.value, c);
        ltypes.push_back(lt);
        kinds.push_back(k);
        types.arrVal.push_back(Json::string(quesail::duckdb_fmt_std::formatLogicalTypeName(lt)));
    }
    Json rows = Json::array();
    bool truncated = false;
    bool cellTruncated = false;
    int64_t cachedBytes = 0;
    while (!truncated && !cancelled.load()) {
        Chunk chunk{duckdb_fetch_chunk(result.value)};
        if (!chunk.value) break;
        const idx_t count = duckdb_data_chunk_get_size(chunk.value);
        for (idx_t r = 0; r < count && !cancelled.load(); ++r) {
            if (int(rows.arrVal.size()) >= maxRows) { truncated = true; break; }
            Json row = Json::array();
            row.arrVal.reserve(ncols);
            int64_t rowBytes = 64 + int64_t(ncols) * 48;
            for (idx_t c = 0; c < ncols; ++c) {
                size_t cb = 0;
                row.arrVal.push_back(encodeDuckCell(
                    ltypes[c], kinds[c], duckdb_data_chunk_get_vector(chunk.value, c), r,
                    maxCell, cellTruncated, cb));
                rowBytes += int64_t(cb);
            }
            if (cachedBytes + rowBytes > maxBytes) { truncated = true; break; }
            cachedBytes += rowBytes;
            rows.arrVal.push_back(std::move(row));
        }
    }
    for (auto lt : ltypes) duckdb_destroy_logical_type(&lt);
    if (cancelled.load()) return cancelledObj();
    reply.set("columns", std::move(cols));
    reply.set("types", std::move(types));
    reply.set("rows", std::move(rows));
    reply.set("truncated", Json::boolean(truncated));
    reply.set("cellTruncated", Json::boolean(cellTruncated));
    return reply;
}

} // namespace

int main(int argc, char *argv[]) {
    if (argc > 1 && std::strcmp(argv[1], "--info") == 0) {
        writeReply(workerInfoObject());
        return 0;
    }

    Instance instance;
    std::atomic<bool> queryRunning{false};
    std::atomic<bool> queryCancelled{false};
    std::thread queryThread;
    auto joinQuery = [&] {
        if (queryThread.joinable()) queryThread.join();
    };

    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        Json req;
        if (!quesail::json_mini::parse(line, req) || !req.isObject()) {
            writeReply(errorReply("无效的 JSON 请求"));
            continue;
        }
        const std::string op = req.getString("operation");
        if (op == "cancel") {
            if (queryRunning.load() && instance.conn) {
                queryCancelled.store(true);
                duckdb_interrupt(instance.conn);
            }
            continue;
        }
        if (op == "open") {
            joinQuery();
            if (instance.handle) {
                writeReply(errorReply("DuckDB 会话已打开"));
                continue;
            }
            const std::string dbPath = req.getString("database");
            const std::string trimmedDb = quesail::duckdb_fmt_std::trimAscii(dbPath);
            const std::string lowerDb = toLowerAscii(trimmedDb);
            const bool isMd = req.getBool("motherDuck", false) ||
                              startsWith(lowerDb, "md:") ||
                              startsWith(lowerDb, "motherduck:") ||
                              lowerDb.find("motherduck.com") != std::string::npos;
            const bool isMemory = !isMd && trimmedDb == ":memory:";
            const bool isEncrypted = req.getBool("encrypted", false);
            const bool readOnly = !isMemory && req.getBool("readOnly", false);
            const bool autoInstallExt = isMd || req.getBool("autoInstallExtensions", false);
            const bool autoLoadExt = isMd || req.getBool("autoLoadExtensions", true);
            const bool allowUnsignedExt = req.getBool("allowUnsignedExtensions", false);
            const bool preserveOrder = req.getBool("preserveInsertionOrder", true);
            const std::string memoryLimit = quesail::duckdb_fmt_std::trimAscii(req.getString("memoryLimit"));
            const int64_t threads = req.getInt64("threads", 0);
            const std::string tempDir = quesail::duckdb_fmt_std::trimAscii(req.getString("tempDirectory"));
            const std::string motherDuckToken = req.getString("motherDuckToken");
            const std::string encryptionKey = req.getString("encryptionKey");

            if (isEncrypted && isMd) {
                writeReply(errorReply("MotherDuck 云端连接不支持本地文件加密"));
                continue;
            }
            if (isEncrypted && isMemory) {
                writeReply(errorReply("内存数据库不支持文件加密"));
                continue;
            }
            if (isEncrypted && encryptionKey.empty()) {
                writeReply(errorReply("请输入 DuckDB 加密密钥"));
                continue;
            }
            if (isEncrypted && (trimmedDb.empty() || hasCtrl(trimmedDb) || hasCtrl(encryptionKey))) {
                writeReply(errorReply("DuckDB 加密文件路径或密钥无效"));
                continue;
            }

            duckdb_config cfg = nullptr;
            if (duckdb_create_config(&cfg) != DuckDBSuccess) {
                writeReply(errorReply("无法创建 DuckDB 配置"));
                continue;
            }
            bool cfgOk = duckdb_set_config(cfg, "access_mode", (!isEncrypted && readOnly) ? "READ_ONLY" : "READ_WRITE") == DuckDBSuccess &&
                         duckdb_set_config(cfg, "autoinstall_known_extensions", autoInstallExt ? "true" : "false") == DuckDBSuccess &&
                         duckdb_set_config(cfg, "autoload_known_extensions", autoLoadExt ? "true" : "false") == DuckDBSuccess &&
                         duckdb_set_config(cfg, "allow_unsigned_extensions", allowUnsignedExt ? "true" : "false") == DuckDBSuccess;
            if (cfgOk && isMd && !motherDuckToken.empty())
                cfgOk = duckdb_set_config(cfg, "motherduck_token", motherDuckToken.c_str()) == DuckDBSuccess;
            if (cfgOk && !preserveOrder)
                cfgOk = duckdb_set_config(cfg, "preserve_insertion_order", "false") == DuckDBSuccess;
            if (cfgOk && !memoryLimit.empty())
                cfgOk = duckdb_set_config(cfg, "memory_limit", memoryLimit.c_str()) == DuckDBSuccess;
            if (cfgOk && threads > 0)
                cfgOk = duckdb_set_config(cfg, "threads", std::to_string(threads).c_str()) == DuckDBSuccess;
            if (cfgOk && !tempDir.empty())
                cfgOk = duckdb_set_config(cfg, "temp_directory", tempDir.c_str()) == DuckDBSuccess;
            if (!cfgOk) {
                duckdb_destroy_config(&cfg);
                writeReply(errorReply("无法应用 DuckDB 配置"));
                continue;
            }
            std::string openTarget = dbPath;
            if (isMd) {
                if (trimmedDb.empty()) openTarget = "md:";
                else if (startsWith(lowerDb, "md:")) openTarget = "md:" + trimmedDb.substr(3);
                else if (startsWith(lowerDb, "motherduck:")) openTarget = "md:" + trimmedDb.substr(11);
                else openTarget = "md:" + trimmedDb;
            }
            const char *openCStr = (isMemory || isEncrypted) ? ":memory:" : (isMd ? openTarget.c_str() : dbPath.c_str());
            char *err = nullptr;
            const auto rc = duckdb_open_ext(openCStr, &instance.handle, cfg, &err);
            duckdb_destroy_config(&cfg);
            if (rc != DuckDBSuccess) {
                const std::string msg = err ? std::string(err) : std::string("无法打开 DuckDB 数据库");
                duckdb_free(err);
                writeReply(errorReply(msg));
                continue;
            }
            duckdb_free(err);
            if (duckdb_connect(instance.handle, &instance.conn) != DuckDBSuccess) {
                duckdb_close(&instance.handle);
                writeReply(errorReply("无法创建 DuckDB 会话"));
                continue;
            }
            if (isEncrypted) {
                std::string attachOpts = "ENCRYPTION_KEY " + quoteSqlLit(encryptionKey);
                if (readOnly) attachOpts += ", READ_ONLY";
                const std::string attachSql = "ATTACH " + quoteSqlLit(trimmedDb) + " AS \"main_enc\" (" + attachOpts + "); USE \"main_enc\";";
                duckdb_result res{};
                if (duckdb_query(instance.conn, attachSql.c_str(), &res) != DuckDBSuccess) {
                    const char *e = duckdb_result_error(&res);
                    const std::string msg = e ? std::string(e) : std::string("无法打开加密 DuckDB 数据库");
                    duckdb_destroy_result(&res);
                    duckdb_disconnect(&instance.conn);
                    duckdb_close(&instance.handle);
                    writeReply(errorReply(msg));
                    continue;
                }
                duckdb_destroy_result(&res);
            }
            const auto &bootstrap = req.getArray("bootstrapSql");
            std::string bootstrapErr;
            for (const auto &stmtVal : bootstrap) {
                const std::string sqlUtf8 = stmtVal.toString();
                duckdb_result res{};
                if (duckdb_query(instance.conn, sqlUtf8.c_str(), &res) != DuckDBSuccess) {
                    const char *e = duckdb_result_error(&res);
                    const std::string msg = e ? std::string(e) : std::string("DuckDB 初始化语句失败");
                    duckdb_destroy_result(&res);
                    if (!quesail::duckdb_fmt_std::containsCaseInsensitive(msg, "already attached")) {
                        bootstrapErr = msg;
                        break;
                    }
                } else {
                    duckdb_destroy_result(&res);
                }
            }
            if (!bootstrapErr.empty()) {
                writeReply(errorReply(bootstrapErr));
                continue;
            }
            Json reply = workerInfoObject();
            reply.set("version", Json::string(duckdb_library_version()));
            writeReply(reply);
        } else if (op == "query") {
            if (!instance.conn) {
                writeReply(errorReply("DuckDB 会话尚未打开"));
                continue;
            }
            if (queryRunning.load()) {
                writeReply(errorReply("DuckDB 正在执行上一条查询"));
                continue;
            }
            joinQuery();
            queryCancelled.store(false);
            queryRunning.store(true);
            duckdb_connection conn = instance.conn;
            queryThread = std::thread([conn, req, &queryCancelled, &queryRunning] {
                Json reply;
                try {
                    reply = runQueryRequest(conn, req, queryCancelled);
                } catch (const std::exception &e) {
                    if (queryCancelled.load()) {
                        reply = Json::object();
                        reply.set("cancelled", Json::boolean(true));
                    } else {
                        reply = errorReply(e.what());
                    }
                }
                queryRunning.store(false);
                writeReply(reply);
            });
        } else {
            writeReply(errorReply("未知的 DuckDB Worker 操作"));
        }
    }
    if (queryRunning.load() && instance.conn) {
        queryCancelled.store(true);
        duckdb_interrupt(instance.conn);
    }
    joinQuery();
    return 0;
}
