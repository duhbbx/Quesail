// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sql_file_batch_internal.hpp"
#include "quesail/i18n.hpp"

#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTextCodec>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace quesail {
namespace {

constexpr int kMaxSingleStatementBytes = maxSqlTaskFileBytes;

bool asciiEqIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

bool isWordChar(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_' || c == '$';
}

QByteArray codecNameFor(ScriptEncoding encoding) {
    if (encoding == ScriptEncoding::Utf16LE) return "UTF-16LE";
    if (encoding == ScriptEncoding::Utf16BE) return "UTF-16BE";
    if (encoding == ScriptEncoding::Gb18030) return "GB18030";
    return "UTF-8";
}

int detectBomHeader(const QByteArray& bytes, ScriptEncoding* encoding) {
    if (bytes.startsWith(QByteArray("\xef\xbb\xbf", 3))) {
        *encoding = ScriptEncoding::Utf8Bom;
        return 3;
    }
    if (bytes.startsWith(QByteArray("\xff\xfe", 2))) {
        *encoding = ScriptEncoding::Utf16LE;
        return 2;
    }
    if (bytes.startsWith(QByteArray("\xfe\xff", 2))) {
        *encoding = ScriptEncoding::Utf16BE;
        return 2;
    }
    return 0;
}

class StreamingTextReader {
public:
    StreamingTextReader(const QString& path, qint64 maxBytes, int chunkBytes, std::optional<ScriptEncoding> requested)
        : file_(path), chunkBytes_(qBound(64, chunkBytes, 16 * 1024 * 1024)), requested_(requested) {
        if (!QFileInfo(path).isFile())
            throw std::runtime_error("SQL 路径不是普通文件");
        if (!file_.open(QIODevice::ReadOnly))
            throw std::runtime_error(quesail::trText(QStringLiteral("无法读取 SQL 文件：%1")).arg(file_.errorString()).toStdString());
        fileSize_ = file_.size();
        if (fileSize_ > maxBytes)
            throw std::runtime_error("SQL 文件超过流式执行大小上限");
        maxBytes_ = maxBytes;
    }

    qint64 fileSize() const { return fileSize_; }
    qint64 rawBytesRead() const { return rawBytesRead_; }
    bool atEof() const { return eof_; }

    // Reads and normalizes the next UTF-8 chunk. Returns false at clean EOF.
    bool readNextChunk(QByteArray* utf8Out) {
        if (eof_) return false;
        const int want = initialized_ ? chunkBytes_ : qMax(chunkBytes_, 4);
        QByteArray raw = file_.read(want);
        if (file_.error() != QFileDevice::NoError)
            throw std::runtime_error(file_.errorString().toStdString());
        rawBytesRead_ += raw.size();
        if (rawBytesRead_ > maxBytes_)
            throw std::runtime_error("SQL 文件超过流式执行大小上限");

        int offset = 0;
        if (!initialized_) {
            initialized_ = true;
            ScriptEncoding detected = ScriptEncoding::Utf8;
            offset = detectBomHeader(raw, &detected);
            encoding_ = offset > 0 ? detected : requested_.value_or(ScriptEncoding::Utf8);
            codec_ = QTextCodec::codecForName(codecNameFor(encoding_));
            if (!codec_)
                throw std::runtime_error("当前构建不支持所选 SQL 文件编码");
        }
        const bool isEnd = file_.atEnd();
        QString text;
        if (raw.size() > offset) {
            text = codec_->toUnicode(raw.constData() + offset, raw.size() - offset, &state_);
            if (state_.invalidChars || text.contains(QChar::Null)) {
                throw std::runtime_error(requested_
                    ? "SQL 文件内容与所选编码不符"
                    : "文件不是有效 UTF-8 / 带 BOM 的 UTF-16 SQL 文本，请先转换编码");
            }
            for (int i = 0; i < text.size(); ++i) {
                const QChar ch = text.at(i);
                if (pendingHighSurrogate_) {
                    if (!ch.isLowSurrogate())
                        throw std::runtime_error("UTF-16 文本包含不完整的字符，请先修复编码");
                    pendingHighSurrogate_ = false;
                    continue;
                }
                if (ch.isHighSurrogate()) {
                    if (i + 1 < text.size()) {
                        if (!text.at(++i).isLowSurrogate())
                            throw std::runtime_error("UTF-16 文本包含不完整的字符，请先修复编码");
                    } else if (isEnd) {
                        throw std::runtime_error("UTF-16 文本包含不完整的字符，请先修复编码");
                    } else {
                        pendingHighSurrogate_ = true;
                    }
                } else if (ch.isLowSurrogate()) {
                    throw std::runtime_error("UTF-16 文本包含不完整的字符，请先修复编码");
                }
            }
        }
        if (isEnd) {
            if (state_.remainingChars || pendingHighSurrogate_)
                throw std::runtime_error(requested_
                    ? "SQL 文件内容与所选编码不符"
                    : "文件不是有效 UTF-8 / 带 BOM 的 UTF-16 SQL 文本，请先转换编码");
            eof_ = true;
        }
        if (pendingCr_) {
            text.prepend(QLatin1Char('\r'));
            pendingCr_ = false;
        }
        if (!eof_ && text.endsWith(QLatin1Char('\r'))) {
            text.chop(1);
            pendingCr_ = true;
        }
        text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
        *utf8Out = text.toUtf8();
        return !utf8Out->isEmpty() || !eof_;
    }

private:
    QFile file_;
    qint64 fileSize_ = 0;
    qint64 maxBytes_ = maxSqlTaskStreamFileBytes;
    qint64 rawBytesRead_ = 0;
    int chunkBytes_ = 2 * 1024 * 1024;
    std::optional<ScriptEncoding> requested_;
    bool initialized_ = false;
    bool eof_ = false;
    bool pendingCr_ = false;
    bool pendingHighSurrogate_ = false;
    ScriptEncoding encoding_ = ScriptEncoding::Utf8;
    QTextCodec* codec_ = nullptr;
    QTextCodec::ConverterState state_{QTextCodec::IgnoreHeader};
};

char oracleAltQuoteClose(char open) {
    if (open == '[') return ']';
    if (open == '(') return ')';
    if (open == '{') return '}';
    if (open == '<') return '>';
    return open;
}

bool isPlSqlStarter(const std::vector<std::string>& headWords) {
    if (headWords.empty()) return false;
    if (asciiEqIgnoreCase(headWords[0], "DECLARE") || asciiEqIgnoreCase(headWords[0], "BEGIN"))
        return true;
    if (!asciiEqIgnoreCase(headWords[0], "CREATE"))
        return false;
    std::size_t i = 1;
    if (i + 1 < headWords.size() && asciiEqIgnoreCase(headWords[i], "OR") && asciiEqIgnoreCase(headWords[i + 1], "REPLACE"))
        i += 2;
    while (i < headWords.size() &&
           (asciiEqIgnoreCase(headWords[i], "EDITIONABLE") ||
            asciiEqIgnoreCase(headWords[i], "NONEDITIONABLE") ||
            asciiEqIgnoreCase(headWords[i], "FORCE") ||
            asciiEqIgnoreCase(headWords[i], "NOFORCE")))
        ++i;
    if (i >= headWords.size()) return false;
    return asciiEqIgnoreCase(headWords[i], "PROCEDURE") ||
           asciiEqIgnoreCase(headWords[i], "FUNCTION") ||
           asciiEqIgnoreCase(headWords[i], "TRIGGER") ||
           asciiEqIgnoreCase(headWords[i], "PACKAGE") ||
           asciiEqIgnoreCase(headWords[i], "TYPE");
}

bool isStandaloneLineToken(std::string_view src, std::size_t lineBegin, std::size_t lineEnd, std::string_view token) {
    while (lineBegin < lineEnd && (src[lineBegin] == ' ' || src[lineBegin] == '\t')) ++lineBegin;
    while (lineEnd > lineBegin && (src[lineEnd - 1] == ' ' || src[lineEnd - 1] == '\t')) --lineEnd;
    return asciiEqIgnoreCase(src.substr(lineBegin, lineEnd - lineBegin), token);
}

// Finds the largest safe cut offset ending cleanly at a statement boundary.
// Updates mysqlDelimiter so multi-chunk MySQL DELIMITER scripts stay consistent.
std::size_t findSafeStatementCutOffset(std::string_view src, sql::Dialect dialect, std::string& mysqlDelimiter) {
    const std::size_t n = src.size();
    const bool isOracle = (dialect == sql::Dialect::Oracle);
    const bool isMySql = (dialect == sql::Dialect::MySQL);
    const bool isSqlServer = (dialect == sql::Dialect::SQLServer);
    const bool isPg = sql::isPostgresLexicalDialect(dialect);

    bool inSingle = false, inDouble = false, inBacktick = false, inBracket = false;
    bool inLineComment = false, inBlockComment = false;
    std::string dollarTag;
    char altClose = 0;

    int parenDepth = 0;
    int beginEndDepth = 0;
    int caseDepth = 0;
    bool inPlSql = false;
    bool atLineStart = true;
    bool pendingBegin = false;
    bool prevWordWasEnd = false;
    std::size_t lineBegin = 0;
    std::size_t lastSafeCut = 0;
    std::vector<std::string> headWords;
    std::string delim = mysqlDelimiter.empty() ? std::string(";") : mysqlDelimiter;
    std::string delimAtSafeCut = delim;

    auto resetStmt = [&](std::size_t cutPos) {
        lastSafeCut = cutPos;
        delimAtSafeCut = delim;
        headWords.clear();
        inPlSql = false;
        pendingBegin = false;
        prevWordWasEnd = false;
    };

    for (std::size_t i = 0; i < n; ++i) {
        const char ch = src[i];
        const char next = (i + 1 < n) ? src[i + 1] : '\0';

        if (inLineComment) {
            if (ch == '\n') {
                inLineComment = false;
                atLineStart = true;
                lineBegin = i + 1;
            }
            continue;
        }
        if (inBlockComment) {
            if (ch == '*' && next == '/') {
                inBlockComment = false;
                ++i;
            } else if (ch == '\n') {
                atLineStart = true;
                lineBegin = i + 1;
            }
            continue;
        }
        if (!dollarTag.empty()) {
            if (ch == '$' && i + dollarTag.size() <= n && src.substr(i, dollarTag.size()) == dollarTag) {
                i += dollarTag.size() - 1;
                dollarTag.clear();
            } else if (ch == '\n') {
                atLineStart = true;
                lineBegin = i + 1;
            }
            continue;
        }
        if (altClose != 0) {
            if (ch == altClose && next == '\'') {
                altClose = 0;
                ++i;
            } else if (ch == '\n') {
                atLineStart = true;
                lineBegin = i + 1;
            }
            continue;
        }
        if (inSingle) {
            if (isMySql && ch == '\\' && i + 1 < n) {
                ++i;
            } else if (ch == '\'') {
                if (next == '\'') ++i;
                else inSingle = false;
            } else if (ch == '\n') {
                atLineStart = true;
                lineBegin = i + 1;
            }
            continue;
        }
        if (inDouble) {
            if (isMySql && ch == '\\' && i + 1 < n) {
                ++i;
            } else if (ch == '"') {
                if (next == '"') ++i;
                else inDouble = false;
            } else if (ch == '\n') {
                atLineStart = true;
                lineBegin = i + 1;
            }
            continue;
        }
        if (inBacktick) {
            if (ch == '`') inBacktick = false;
            else if (ch == '\n') { atLineStart = true; lineBegin = i + 1; }
            continue;
        }
        if (inBracket) {
            if (ch == ']') inBracket = false;
            else if (ch == '\n') { atLineStart = true; lineBegin = i + 1; }
            continue;
        }

        // Line-based directives (DELIMITER, /, GO)
        if (atLineStart && (isOracle || isSqlServer || isMySql)) {
            const std::size_t nlPos = src.find('\n', i);
            if (nlPos != std::string_view::npos) {
                if (isOracle && inPlSql && isStandaloneLineToken(src, i, nlPos, "/")) {
                    i = nlPos;
                    lineBegin = i + 1;
                    atLineStart = true;
                    resetStmt(nlPos + 1);
                    continue;
                }
                if (isSqlServer && beginEndDepth == 0 && parenDepth == 0 &&
                    isStandaloneLineToken(src, i, nlPos, "GO")) {
                    i = nlPos;
                    lineBegin = i + 1;
                    atLineStart = true;
                    resetStmt(nlPos + 1);
                    continue;
                }
                if (isMySql && headWords.empty()) {
                    std::size_t p = i;
                    while (p < nlPos && (src[p] == ' ' || src[p] == '\t')) ++p;
                    if (nlPos - p >= 10 && asciiEqIgnoreCase(src.substr(p, 9), "DELIMITER") &&
                        (src[p + 9] == ' ' || src[p + 9] == '\t')) {
                        p += 10;
                        while (p < nlPos && (src[p] == ' ' || src[p] == '\t')) ++p;
                        std::size_t end = p;
                        while (end < nlPos && src[end] != ' ' && src[end] != '\t') ++end;
                        if (end > p) {
                            delim = std::string(src.substr(p, end - p));
                            i = nlPos;
                            lineBegin = i + 1;
                            atLineStart = true;
                            resetStmt(nlPos + 1);
                            continue;
                        }
                    }
                }
            }
        }

        if (ch == '\n') {
            atLineStart = true;
            lineBegin = i + 1;
            continue;
        }
        if (ch == ' ' || ch == '\t') continue;
        atLineStart = false;

        // Comments
        if (ch == '-' && next == '-') {
            inLineComment = true;
            ++i;
            continue;
        }
        if (isMySql && ch == '#') {
            inLineComment = true;
            continue;
        }
        if (ch == '/' && next == '*') {
            inBlockComment = true;
            ++i;
            continue;
        }

        // Oracle alternative quote q'[...]'
        if (isOracle && (ch == 'q' || ch == 'Q') && next == '\'' && i + 2 < n &&
            (headWords.empty() || !isWordChar(src[i - 1]))) {
            altClose = oracleAltQuoteClose(src[i + 2]);
            i += 2;
            continue;
        }

        // PostgreSQL dollar-quote $tag$
        if (isPg && ch == '$') {
            std::size_t j = i + 1;
            while (j < n && (std::isalnum(static_cast<unsigned char>(src[j])) || src[j] == '_')) ++j;
            if (j < n && src[j] == '$') {
                dollarTag = std::string(src.substr(i, j - i + 1));
                i = j;
                continue;
            }
        }

        // Quotes
        if (ch == '\'') { inSingle = true; pendingBegin = false; prevWordWasEnd = false; continue; }
        if (ch == '"') { inDouble = true; pendingBegin = false; prevWordWasEnd = false; continue; }
        if ((isMySql || dialect == sql::Dialect::ClickHouse) && ch == '`') {
            inBacktick = true; pendingBegin = false; prevWordWasEnd = false; continue;
        }
        if (isSqlServer && ch == '[') {
            inBracket = true; pendingBegin = false; prevWordWasEnd = false; continue;
        }

        // Custom MySQL delimiter
        if (isMySql && delim != ";" && i + delim.size() <= n && src.substr(i, delim.size()) == delim) {
            i += delim.size() - 1;
            resetStmt(i + 1);
            continue;
        }

        // Parentheses
        if (ch == '(') { ++parenDepth; pendingBegin = false; prevWordWasEnd = false; continue; }
        if (ch == ')') { if (parenDepth > 0) --parenDepth; pendingBegin = false; prevWordWasEnd = false; continue; }

        // Words
        if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_') {
            std::size_t j = i + 1;
            while (j < n && isWordChar(src[j])) ++j;
            const std::string_view w = src.substr(i, j - i);
            i = j - 1;

            if (pendingBegin) {
                pendingBegin = false;
                if (!asciiEqIgnoreCase(w, "TRANSACTION") && !asciiEqIgnoreCase(w, "TRAN") &&
                    !asciiEqIgnoreCase(w, "WORK") && !asciiEqIgnoreCase(w, "DEFERRED") &&
                    !asciiEqIgnoreCase(w, "IMMEDIATE") && !asciiEqIgnoreCase(w, "EXCLUSIVE") &&
                    !asciiEqIgnoreCase(w, "TRY") && !asciiEqIgnoreCase(w, "CATCH")) {
                    ++beginEndDepth;
                }
            }
            if (prevWordWasEnd) {
                prevWordWasEnd = false;
                if (asciiEqIgnoreCase(w, "IF") || asciiEqIgnoreCase(w, "LOOP") || asciiEqIgnoreCase(w, "WHILE")) {
                    // END IF / END LOOP / END WHILE do not close BEGIN.
                    continue;
                }
            }
            if (headWords.size() < 6 && parenDepth == 0 && beginEndDepth == 0) {
                headWords.emplace_back(w);
                if (isOracle && !inPlSql && isPlSqlStarter(headWords))
                    inPlSql = true;
            }
            if (asciiEqIgnoreCase(w, "CASE")) {
                ++caseDepth;
            } else if (asciiEqIgnoreCase(w, "BEGIN")) {
                if (!isOracle) pendingBegin = true;
            } else if (asciiEqIgnoreCase(w, "END")) {
                if (caseDepth > 0) {
                    --caseDepth;
                } else if (!isOracle && beginEndDepth > 0) {
                    --beginEndDepth;
                    prevWordWasEnd = true;
                }
            }
            continue;
        }

        // Semicolon
        if (ch == ';') {
            pendingBegin = false;
            prevWordWasEnd = false;
            if (!isOracle && delim == ";" && parenDepth == 0 && beginEndDepth == 0) {
                resetStmt(i + 1);
            } else if (isOracle && !inPlSql && parenDepth == 0) {
                resetStmt(i + 1);
            }
            continue;
        }
        pendingBegin = false;
        prevWordWasEnd = false;
    }

    (void)lineBegin;
    mysqlDelimiter = delimAtSafeCut;
    return lastSafeCut;
}

enum class WorkKind : quint8 { DmlBatch, SingleStatement, FatalError, EndOfStream };

struct PreparedWorkItem {
    WorkKind kind = WorkKind::EndOfStream;
    std::vector<SqlFilePendingDml> batch;
    QVector<PreparedInsertBatchGroup> preparedGroups;
    bool hasPreparedGroups = false;
    QVector<SqlFileCoalescedChunk> coalescedChunks;
    bool hasCoalescedChunks = false;
    bool endOfDmlRun = false;
    SqlFilePendingDml single;
    bool compound = false;
    std::string error;
};

class DoubleBufferQueue {
public:
    explicit DoubleBufferQueue(int capacity) : capacity_(qBound(1, capacity, 8)) {}

    bool push(PreparedWorkItem item) {
        std::unique_lock<std::mutex> lock(mutex_);
        notFull_.wait(lock, [&] { return aborted_ || closed_ || int(items_.size()) < capacity_; });
        if (aborted_ || closed_) return false;
        items_.push_back(std::move(item));
        lock.unlock();
        notEmpty_.notify_one();
        return true;
    }

    bool pop(PreparedWorkItem* out) {
        std::unique_lock<std::mutex> lock(mutex_);
        notEmpty_.wait(lock, [&] { return aborted_ || closed_ || !items_.empty(); });
        if (items_.empty()) return false;
        *out = std::move(items_.front());
        items_.pop_front();
        lock.unlock();
        notFull_.notify_one();
        return true;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        notEmpty_.notify_all();
        notFull_.notify_all();
    }

    void abort() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            aborted_ = true;
            closed_ = true;
            items_.clear();
        }
        notEmpty_.notify_all();
        notFull_.notify_all();
    }

    bool aborted() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return aborted_;
    }

private:
    int capacity_;
    mutable std::mutex mutex_;
    std::condition_variable notEmpty_;
    std::condition_variable notFull_;
    std::deque<PreparedWorkItem> items_;
    bool aborted_ = false;
    bool closed_ = false;
};

} // namespace

bool canStreamSqlFileExecution(const ConnectionProfile& profile, const SqlFileTask& request) {
    return !request.expandIncludes && !request.expandReferences && profile.driver != DatabaseKind::BigQuery;
}

SqlFileBatchRunSummary executeSqlFileStreamedDoubleBuffered(
    const std::function<Database&()>& ensureDb,
    const ConnectionProfile& profile,
    const QString& filePath,
    sql::Dialect dialect,
    const QueryLimits& resultLimits,
    bool inOuterTransaction,
    bool continueOnError,
    const SqlFileStreamOptions& options,
    const Cancellation& cancel,
    const SqlFileStatementFailureCallback& onFailure,
    const SqlFileStatementProgressCallback& onProgress) {
    DoubleBufferQueue queue(options.queueCapacity);
    const bool wantPrepared = prefersPreparedBatchInsert(profile.driver);
    const bool wantCoalesce = supportsMultiRowValuesInsert(profile.driver);
    const int stmtLimit = std::clamp(options.statementLimit, 1, maxSqlFileStatements);

    std::thread producer([&] {
        const auto closeGuard = qScopeGuard([&] { queue.close(); });
        try {
            StreamingTextReader reader(filePath, options.maxFileBytes, options.chunkBytes, options.encoding);
            QByteArray buffer;
            buffer.reserve(qMin(options.chunkBytes * 2, kMaxSingleStatementBytes));
            std::string mysqlDelimiter = ";";
            int baseLine = 1;
            int totalEmitted = 0;
            qint64 consumedUtf8Bytes = 0;
            qint64 totalUtf8Estimate = qMax<qint64>(1, reader.fileSize());

            std::vector<SqlFilePendingDml> pending;
            pending.reserve(kSqlFileMaxBatchCount);
            std::size_t pendingBytes = 0;

            const auto pushBatch = [&](bool endOfDmlRun) -> bool {
                if (pending.empty()) {
                    if (endOfDmlRun) {
                        PreparedWorkItem item;
                        item.kind = WorkKind::DmlBatch;
                        item.endOfDmlRun = true;
                        return queue.push(std::move(item));
                    }
                    return true;
                }
                PreparedWorkItem item;
                item.kind = WorkKind::DmlBatch;
                item.endOfDmlRun = endOfDmlRun;
                if (pending.size() >= 2 && (wantPrepared || wantCoalesce)) {
                    QStringList batchSqls;
                    batchSqls.reserve(int(pending.size()));
                    for (const auto& p : pending) batchSqls.append(p.sql);
                    if (wantPrepared) {
                        item.preparedGroups = buildPreparedInsertBatches(
                            batchSqls, dialect, kSqlFileMaxBatchCount, int(kSqlFileMaxBatchBytes));
                        item.hasPreparedGroups = true;
                    }
                    if (wantCoalesce) {
                        item.coalescedChunks = coalesceSingleRowInsertsWithRanges(
                            batchSqls, dialect, kSqlFileCoalesceMaxRows, kSqlFileCoalesceMaxBytes);
                        item.hasCoalescedChunks = true;
                    }
                }
                item.batch = std::move(pending);
                pending.clear();
                pending.reserve(kSqlFileMaxBatchCount);
                pendingBytes = 0;
                return queue.push(std::move(item));
            };

            auto processSlice = [&](const QByteArray& rawSlice, qint64 sliceFileOffset) -> bool {
                const int rawNewlines = rawSlice.count('\n');
                QByteArray sliceUtf8 = rawSlice;
                if (options.stripSqlPlusDirectives) {
                    sliceUtf8 = stripOracleSqlPlusDirectives(
                        QString::fromUtf8(rawSlice), nullptr, dialect).toUtf8();
                }
                const std::string_view src(sliceUtf8.constData(), std::size_t(sliceUtf8.size()));
                const int remaining = stmtLimit - totalEmitted;
                if (remaining <= 0 && !src.empty()) {
                    const auto checkSpans = sql::splitStatements(src, dialect, {kMaxSingleStatementBytes, 1});
                    if (!checkSpans.empty())
                        throw std::runtime_error("SQL 语句数量超过上限");
                    baseLine += rawNewlines;
                    return true;
                }
                const auto spans = sql::splitStatements(
                    src, dialect, {kMaxSingleStatementBytes, std::size_t(qMax(1, remaining))});
                int line = baseLine;
                std::size_t prev = 0;
                for (const auto& span : spans) {
                    if ((cancel && cancel->load()) || queue.aborted()) return false;
                    const auto stmtSrc = sql::statementSource(src, span, dialect);
                    validateSqlFileStatement(stmtSrc, sql::statementLexicalDialect(dialect, span), inOuterTransaction);
                    line += int(std::count(src.data() + prev, src.data() + span.begin, '\n'));
                    prev = span.begin;
                    const auto leading = stmtSrc.find_first_not_of(" \t\r\n");
                    const int stmtLine = line + int(std::count(stmtSrc.begin(), stmtSrc.begin() + qMin(leading, stmtSrc.size()), '\n'));
                    const QString statement = QString::fromUtf8(stmtSrc.data(), int(stmtSrc.size()));
                    const std::size_t approxOffset = std::size_t(qMax<qint64>(0, sliceFileOffset + qint64(span.begin)));
                    ++totalEmitted;
                    if (!span.compound && isBatchableSqlFileDml(stmtSrc, dialect)) {
                        pending.push_back(SqlFilePendingDml{statement, stmtLine, line, approxOffset});
                        pendingBytes += stmtSrc.size();
                        if (int(pending.size()) >= kSqlFileMaxBatchCount || pendingBytes >= kSqlFileMaxBatchBytes) {
                            if (!pushBatch(false)) return false;
                        }
                    } else {
                        if (!pending.empty() && !pushBatch(true)) return false;
                        PreparedWorkItem item;
                        item.kind = WorkKind::SingleStatement;
                        item.single = SqlFilePendingDml{statement, stmtLine, line, approxOffset};
                        item.compound = span.compound;
                        if (!queue.push(std::move(item))) return false;
                    }
                }
                baseLine += rawNewlines;
                return true;
            };

            while ((!cancel || !cancel->load()) && !queue.aborted()) {
                QByteArray chunk;
                const bool gotMore = reader.readNextChunk(&chunk);
                if (!chunk.isEmpty())
                    buffer.append(chunk);
                totalUtf8Estimate = qMax(totalUtf8Estimate, reader.rawBytesRead());
                if (buffer.isEmpty()) {
                    if (!gotMore) break;
                    continue;
                }
                const bool isEof = reader.atEof();
                std::size_t cutPos = 0;
                if (isEof) {
                    cutPos = std::size_t(buffer.size());
                } else {
                    const std::string_view view(buffer.constData(), std::size_t(buffer.size()));
                    cutPos = findSafeStatementCutOffset(view, dialect, mysqlDelimiter);
                    if (cutPos == 0) {
                        if (buffer.size() > kMaxSingleStatementBytes)
                            throw std::runtime_error("单条 SQL 语句或复合块超过 16 MiB 流式上限");
                        if (!gotMore) cutPos = std::size_t(buffer.size());
                        else continue;
                    }
                }
                const QByteArray slice = buffer.left(int(cutPos));
                buffer.remove(0, int(cutPos));
                if (!processSlice(slice, consumedUtf8Bytes))
                    return;
                consumedUtf8Bytes += slice.size();
                if (isEof && buffer.isEmpty())
                    break;
            }
            if ((cancel && cancel->load()) || queue.aborted())
                return;
            if (!pending.empty() && !pushBatch(true))
                return;
            PreparedWorkItem eos;
            eos.kind = WorkKind::EndOfStream;
            queue.push(std::move(eos));
        } catch (const std::exception& err) {
            PreparedWorkItem failItem;
            failItem.kind = WorkKind::FatalError;
            failItem.error = err.what();
            queue.push(std::move(failItem));
        }
    });

    const auto joinGuard = qScopeGuard([&] {
        queue.abort();
        if (producer.joinable())
            producer.join();
    });

    std::unique_ptr<SqlFileBatchExecutor> executor;
    auto ensureExecutor = [&]() -> SqlFileBatchExecutor& {
        if (!executor) {
            Database& db = ensureDb();
            executor = std::make_unique<SqlFileBatchExecutor>(
                db, profile, dialect, resultLimits, inOuterTransaction,
                continueOnError, 0, cancel, onFailure, onProgress);
        }
        return *executor;
    };

    PreparedWorkItem item;
    while (queue.pop(&item)) {
        if (cancel && cancel->load()) {
            queue.abort();
            break;
        }
        if (item.kind == WorkKind::FatalError) {
            queue.abort();
            throw std::runtime_error(item.error);
        }
        if (item.kind == WorkKind::EndOfStream) {
            break;
        }
        auto& exec = ensureExecutor();
        if (item.kind == WorkKind::DmlBatch) {
            exec.executeDmlBatch(
                item.batch,
                item.hasPreparedGroups ? &item.preparedGroups : nullptr,
                item.hasCoalescedChunks ? &item.coalescedChunks : nullptr,
                item.endOfDmlRun);
        } else if (item.kind == WorkKind::SingleStatement) {
            exec.executeNonDmlStatement(item.single, item.compound);
        }
        if (exec.stopped()) {
            queue.abort();
            break;
        }
    }

    SqlFileBatchRunSummary out;
    if (executor) {
        executor->finish();
        out = executor->summary();
    }
    if (cancel && cancel->load())
        out.cancelled = true;
    return out;
}

} // namespace quesail
