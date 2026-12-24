// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/firebird_embedded.hpp"

#include "collector.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QLibrary>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTime>
#include <QtEndian>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace quesail {
namespace {

using FbStatus = std::intptr_t;
using FbStatusArray = FbStatus[20];
using FbDbHandle = std::uint32_t;
using FbTrHandle = std::uint32_t;
using FbStmtHandle = std::uint32_t;
using FbBlobHandle = std::uint32_t;
using FbQuad = struct {
    std::int32_t high;
    std::uint32_t low;
};

struct FbSqlVar {
    short sqltype;
    short sqlscale;
    short sqlsubtype;
    short sqllen;
    char* sqldata;
    short* sqlind;
    short sqlname_length;
    char sqlname[32];
    short relname_length;
    char relname[32];
    short ownname_length;
    char ownname[32];
    short aliasname_length;
    char aliasname[32];
};

struct FbSqlDa {
    short version;
    char sqldaid[8];
    std::int32_t sqldabc;
    short sqln;
    short sqld;
    FbSqlVar sqlvar[1];
};

constexpr short kSqlDaVersion1 = 1;
constexpr short kSqlDialectV6 = 3;
constexpr unsigned short kDsqlDrop = 2;
constexpr unsigned short kDsqlClose = 1;

constexpr char kDpbVersion1 = 1;
constexpr char kDpbPageSize = 4;
constexpr char kDpbUserName = 28;
constexpr char kDpbLcCtype = 48;
constexpr char kDpbOverwrite = 54;
constexpr char kDpbSqlDialect = 63;
constexpr char kDpbSetDbCharset = 68;
constexpr char kDpbConfig = 87;

constexpr char kTpbVersion3 = 3;
constexpr char kTpbWrite = 9;
constexpr char kTpbRead = 8;
constexpr char kTpbReadCommitted = 15;
constexpr char kTpbRecVersion = 17;
constexpr char kTpbConsistency = 1;
constexpr char kTpbConcurrency = 2;
constexpr char kTpbWait = 6;
constexpr char kTpbLockTimeout = 21;

constexpr int kSqlText = 452;
constexpr int kSqlVarying = 448;
constexpr int kSqlShort = 500;
constexpr int kSqlLong = 496;
constexpr int kSqlFloat = 482;
constexpr int kSqlDouble = 480;
constexpr int kSqlTimestamp = 510;
constexpr int kSqlBlob = 520;
constexpr int kSqlInt64 = 580;
constexpr int kSqlTypeTime = 560;
constexpr int kSqlTypeDate = 570;
constexpr int kSqlBoolean = 32764;
constexpr int kSqlNull = 32766;

constexpr FbStatus kSegStrEof = 335544367L;
constexpr FbStatus kSegment = 335544366L;
constexpr char kInfoSqlRecords = 23;
constexpr char kInfoSqlExplainPlan = 26;
constexpr char kInfoEnd = 1;
constexpr char kInfoReqInsertCount = 1;
constexpr char kInfoReqUpdateCount = 2;
constexpr char kInfoReqDeleteCount = 3;
constexpr int kFbCancelRaise = 3;

using FnAttachDatabase = FbStatus (*)(FbStatus*, short, const char*, FbDbHandle*, short, const char*);
using FnCreateDatabase = FbStatus (*)(FbStatus*, short, const char*, FbDbHandle*, short, const char*, short);
using FnDetachDatabase = FbStatus (*)(FbStatus*, FbDbHandle*);
using FnDropDatabase = FbStatus (*)(FbStatus*, FbDbHandle*);
using FnStartTransaction = FbStatus (*)(FbStatus*, FbTrHandle*, short, ...);
using FnCommitTransaction = FbStatus (*)(FbStatus*, FbTrHandle*);
using FnRollbackTransaction = FbStatus (*)(FbStatus*, FbTrHandle*);
using FnAllocStatement = FbStatus (*)(FbStatus*, FbDbHandle*, FbStmtHandle*);
using FnFreeStatement = FbStatus (*)(FbStatus*, FbStmtHandle*, unsigned short);
using FnPrepare = FbStatus (*)(FbStatus*, FbTrHandle*, FbStmtHandle*, unsigned short, const char*, unsigned short, FbSqlDa*);
using FnDescribe = FbStatus (*)(FbStatus*, FbStmtHandle*, unsigned short, FbSqlDa*);
using FnDescribeBind = FbStatus (*)(FbStatus*, FbStmtHandle*, unsigned short, FbSqlDa*);
using FnExecute = FbStatus (*)(FbStatus*, FbTrHandle*, FbStmtHandle*, unsigned short, FbSqlDa*);
using FnFetch = FbStatus (*)(FbStatus*, FbStmtHandle*, unsigned short, FbSqlDa*);
using FnSqlInfo = FbStatus (*)(FbStatus*, FbStmtHandle*, short, const char*, short, char*);
using FnOpenBlob2 = FbStatus (*)(FbStatus*, FbDbHandle*, FbTrHandle*, FbBlobHandle*, FbQuad*, short, const char*);
using FnCreateBlob2 = FbStatus (*)(FbStatus*, FbDbHandle*, FbTrHandle*, FbBlobHandle*, FbQuad*, short, const char*);
using FnGetSegment = FbStatus (*)(FbStatus*, FbBlobHandle*, unsigned short*, unsigned short, char*);
using FnPutSegment = FbStatus (*)(FbStatus*, FbBlobHandle*, unsigned short, const char*);
using FnCloseBlob = FbStatus (*)(FbStatus*, FbBlobHandle*);
using FnInterpret = std::intptr_t (*)(char*, unsigned int, const FbStatus**);
using FnPortableInteger = std::int64_t (*)(const unsigned char*, short);
using FnCancelOperation = FbStatus (*)(FbStatus*, FbDbHandle*, unsigned short);

struct FirebirdApi {
    std::shared_ptr<QLibrary> lib;
    QString rootDir;
    QString libraryPath;

    FnAttachDatabase attach_database = nullptr;
    FnCreateDatabase create_database = nullptr;
    FnDetachDatabase detach_database = nullptr;
    FnDropDatabase drop_database = nullptr;
    FnStartTransaction start_transaction = nullptr;
    FnCommitTransaction commit_transaction = nullptr;
    FnRollbackTransaction rollback_transaction = nullptr;
    FnAllocStatement dsql_allocate_statement = nullptr;
    FnFreeStatement dsql_free_statement = nullptr;
    FnPrepare dsql_prepare = nullptr;
    FnDescribe dsql_describe = nullptr;
    FnDescribeBind dsql_describe_bind = nullptr;
    FnExecute dsql_execute = nullptr;
    FnFetch dsql_fetch = nullptr;
    FnSqlInfo dsql_sql_info = nullptr;
    FnOpenBlob2 open_blob2 = nullptr;
    FnCreateBlob2 create_blob2 = nullptr;
    FnGetSegment get_segment = nullptr;
    FnPutSegment put_segment = nullptr;
    FnCloseBlob close_blob = nullptr;
    FnInterpret interpret = nullptr;
    FnPortableInteger portable_integer = nullptr;
    FnCancelOperation cancel_operation = nullptr;

    template <typename T>
    bool resolve(T& fn, const char* name) {
        fn = reinterpret_cast<T>(lib->resolve(name));
        return fn != nullptr;
    }
};

void appendDpbString(QByteArray& dpb, char tag, const QByteArray& bytes) {
    if (bytes.size() > 255 || bytes.contains('\0')) {
        native::fail(quesail::trText(QStringLiteral("Firebird 连接选项无效或过长")));
    }
    dpb.append(tag);
    dpb.append(char(bytes.size()));
    dpb.append(bytes);
}

void appendDpbByte(QByteArray& dpb, char tag, unsigned char value) {
    dpb.append(tag);
    dpb.append(char(1));
    dpb.append(char(value));
}

void appendDpbInt32(QByteArray& dpb, char tag, std::uint32_t value) {
    dpb.append(tag);
    dpb.append(char(4));
    char raw[4]{};
    qToLittleEndian(value, raw);
    dpb.append(raw, 4);
}

QStringList libraryCandidateRelPaths() {
#if defined(Q_OS_MACOS)
    return QStringList{QStringLiteral("lib/libfbclient.dylib"), QStringLiteral("libfbclient.dylib")};
#elif defined(Q_OS_WIN)
    return QStringList{QStringLiteral("fbclient.dll"), QStringLiteral("bin/fbclient.dll")};
#else
    return QStringList{
        QStringLiteral("lib/libfbclient.so"),
        QStringLiteral("lib/libfbclient.so.2"),
        QStringLiteral("libfbclient.so"),
        QStringLiteral("libfbclient.so.2"),
    };
#endif
}

QStringList enginePluginCandidateRelPaths() {
#if defined(Q_OS_MACOS)
    return QStringList{
        QStringLiteral("plugins/libEngine13.dylib"),
        QStringLiteral("plugins/libEngine12.dylib"),
    };
#elif defined(Q_OS_WIN)
    return QStringList{
        QStringLiteral("plugins/engine13.dll"),
        QStringLiteral("plugins/engine12.dll"),
        QStringLiteral("engine13.dll"),
        QStringLiteral("engine12.dll"),
    };
#else
    return QStringList{
        QStringLiteral("plugins/libEngine13.so"),
        QStringLiteral("plugins/libEngine12.so"),
    };
#endif
}

bool hasEnginePluginInRoot(const QString& rootDir) {
    const QDir dir(rootDir);
    if (!dir.exists())
        return false;
    for (const QString& rel : enginePluginCandidateRelPaths()) {
        if (QFileInfo(dir.filePath(rel)).isFile())
            return true;
    }
    return false;
}

FirebirdEmbeddedProbeResult probeCandidateRoot(const QString& rawCandidate) {
    FirebirdEmbeddedProbeResult res;
    const QString cleaned = rawCandidate.trimmed();
    if (cleaned.isEmpty())
        return res;
    const QFileInfo fi(cleaned);
    if (!fi.exists())
        return res;

    if (fi.isFile()) {
        res.libraryPath = fi.absoluteFilePath();
        const QDir parent = fi.dir();
        const QDir grand = QFileInfo(parent.absolutePath()).dir();
        if (hasEnginePluginInRoot(parent.absolutePath())) {
            res.rootDir = parent.absolutePath();
            res.hasEnginePlugin = true;
        } else if (hasEnginePluginInRoot(grand.absolutePath())) {
            res.rootDir = grand.absolutePath();
            res.hasEnginePlugin = true;
        } else {
            res.rootDir = parent.absolutePath();
            res.hasEnginePlugin = false;
        }
    } else if (fi.isDir()) {
        res.rootDir = fi.absoluteFilePath();
        const QDir dir(res.rootDir);
        for (const QString& rel : libraryCandidateRelPaths()) {
            const QString path = dir.filePath(rel);
            if (QFileInfo(path).isFile()) {
                res.libraryPath = path;
                break;
            }
        }
        res.hasEnginePlugin = hasEnginePluginInRoot(res.rootDir);
    }

    if (!res.libraryPath.isEmpty() && res.hasEnginePlugin) {
        res.available = true;
        res.detail = quesail::trText(QStringLiteral("Firebird Embedded 运行时已就绪（%1）")).arg(res.rootDir);
    } else if (!res.libraryPath.isEmpty() && !res.hasEnginePlugin) {
        res.detail = quesail::trText(QStringLiteral("已找到 libfbclient，但缺少 Embedded 引擎插件（plugins/libEngine13）：%1")).arg(res.rootDir);
    }
    return res;
}

QString formatFbError(const FirebirdApi& api, const FbStatus* status) {
    QStringList lines;
    const FbStatus* cursor = status;
    char buf[1024]{};
    if (api.interpret) {
        while (api.interpret(buf, static_cast<unsigned int>(sizeof(buf)), &cursor) > 0) {
            lines << QString::fromUtf8(buf);
        }
    }
    return lines.isEmpty() ? quesail::trText(QStringLiteral("Firebird Embedded 操作失败"))
                           : lines.join(QLatin1Char('\n'));
}

void fbCheck(const FirebirdApi& api, FbStatus code, const FbStatus* status) {
    if (code != 0)
        native::fail(formatFbError(api, status));
}

std::mutex& fbLoaderMutex() {
    static std::mutex mu;
    return mu;
}

template <typename Fn>
auto withFirebirdRuntimeCwd(const QString& rootDir, Fn&& fn) {
#if defined(Q_OS_MACOS)
    // Firebird 5 on macOS calls dlopen("lib/libicuuc.<ver>.dylib") relative to CWD on first init.
    std::lock_guard<std::mutex> lock(fbLoaderMutex());
    const QString prevDir = QDir::currentPath();
    const bool switched = !rootDir.isEmpty() && QDir::setCurrent(rootDir);
    const auto restore = qScopeGuard([&] {
        if (switched && !prevDir.isEmpty())
            QDir::setCurrent(prevDir);
    });
    return fn();
#else
    Q_UNUSED(rootDir);
    return fn();
#endif
}

FirebirdApi loadFirebirdApi(const QString& customRootOrLib) {
    const auto probe = probeFirebirdEmbeddedRuntime(customRootOrLib);
    if (!probe.available)
        native::fail(probe.detail);

    std::lock_guard<std::mutex> lock(fbLoaderMutex());
    static std::shared_ptr<QLibrary> cachedLib;
    static QString cachedPath;
    static QString cachedRoot;

    if (!probe.rootDir.isEmpty()) {
        const QByteArray rootUtf8 = probe.rootDir.toUtf8();
        qputenv("FIREBIRD", rootUtf8);
        qputenv("FIREBIRD_MSG", rootUtf8);
    }
    const QString lockDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation) +
                            QStringLiteral("/quesail-firebird-lock");
    QDir().mkpath(lockDir);
    qputenv("FIREBIRD_LOCK", lockDir.toUtf8());

    if (!cachedLib || cachedPath != probe.libraryPath) {
#if defined(Q_OS_MACOS)
        // Pre-load Firebird bundled support libraries so relocated @loader_path deps resolve cleanly.
        static QVector<std::shared_ptr<QLibrary>> depLibs;
        static QString depRoot;
        if (!probe.rootDir.isEmpty() && depRoot != probe.rootDir) {
            depLibs.clear();
            depRoot = probe.rootDir;
            const QStringList deps = {
                QStringLiteral("lib/libtommath.dylib"),
                QStringLiteral("lib/libtomcrypt.dylib"),
            };
            for (const QString& rel : deps) {
                const QString depPath = QDir(probe.rootDir).filePath(rel);
                if (QFileInfo(depPath).isFile()) {
                    auto depLib = std::make_shared<QLibrary>(depPath);
                    depLib->setLoadHints(QLibrary::ExportExternalSymbolsHint);
                    if (depLib->load())
                        depLibs.push_back(std::move(depLib));
                }
            }
        }
#endif
        auto lib = std::make_shared<QLibrary>(probe.libraryPath);
        // Needed so plugins/libEngine13 resolves fbclient symbols on macOS/Linux (FirebirdSQL/firebird#7827).
        lib->setLoadHints(QLibrary::ExportExternalSymbolsHint);
        if (!lib->load()) {
            native::fail(quesail::trText(QStringLiteral("无法加载 Firebird Embedded 运行时（%1）：%2"))
                             .arg(probe.libraryPath, lib->errorString()));
        }
        cachedLib = std::move(lib);
        cachedPath = probe.libraryPath;
        cachedRoot = probe.rootDir;
    }

    FirebirdApi api;
    api.lib = cachedLib;
    api.libraryPath = cachedPath;
    api.rootDir = cachedRoot;

    const bool ok =
        api.resolve(api.attach_database, "isc_attach_database") &&
        api.resolve(api.create_database, "isc_create_database") &&
        api.resolve(api.detach_database, "isc_detach_database") &&
        api.resolve(api.drop_database, "isc_drop_database") &&
        api.resolve(api.start_transaction, "isc_start_transaction") &&
        api.resolve(api.commit_transaction, "isc_commit_transaction") &&
        api.resolve(api.rollback_transaction, "isc_rollback_transaction") &&
        api.resolve(api.dsql_allocate_statement, "isc_dsql_allocate_statement") &&
        api.resolve(api.dsql_free_statement, "isc_dsql_free_statement") &&
        api.resolve(api.dsql_prepare, "isc_dsql_prepare") &&
        api.resolve(api.dsql_describe, "isc_dsql_describe") &&
        api.resolve(api.dsql_describe_bind, "isc_dsql_describe_bind") &&
        api.resolve(api.dsql_execute, "isc_dsql_execute") &&
        api.resolve(api.dsql_fetch, "isc_dsql_fetch") &&
        api.resolve(api.dsql_sql_info, "isc_dsql_sql_info") &&
        api.resolve(api.open_blob2, "isc_open_blob2") &&
        api.resolve(api.create_blob2, "isc_create_blob2") &&
        api.resolve(api.get_segment, "isc_get_segment") &&
        api.resolve(api.put_segment, "isc_put_segment") &&
        api.resolve(api.close_blob, "isc_close_blob") &&
        api.resolve(api.interpret, "fb_interpret") &&
        api.resolve(api.portable_integer, "isc_portable_integer") &&
        api.resolve(api.cancel_operation, "fb_cancel_operation");
    if (!ok) {
        native::fail(quesail::trText(QStringLiteral("Firebird Embedded 动态库缺少必需符号：%1"))
                         .arg(probe.libraryPath));
    }
    return api;
}

std::size_t sqlDaByteSize(short n) {
    return sizeof(FbSqlDa) + static_cast<std::size_t>(std::max<int>(0, int(n) - 1)) * sizeof(FbSqlVar);
}

struct SqlDaBuffer {
    QByteArray raw;
    std::vector<QByteArray> data;
    std::vector<short> indicators;

    explicit SqlDaBuffer(short count) {
        raw.resize(int(sqlDaByteSize(count)));
        raw.fill('\0');
        auto* p = ptr();
        p->version = kSqlDaVersion1;
        p->sqln = count;
    }

    FbSqlDa* ptr() { return reinterpret_cast<FbSqlDa*>(raw.data()); }

    void allocateOutputs() {
        auto* p = ptr();
        const int count = p->sqld;
        data.resize(std::size_t(count));
        indicators.assign(std::size_t(count), 0);
        for (int i = 0; i < count; ++i) {
            auto& v = p->sqlvar[i];
            const int baseType = v.sqltype & ~1;
            const int size = (baseType == kSqlVarying) ? (int(v.sqllen) + 2) : std::max<int>(8, int(v.sqllen));
            data[std::size_t(i)].resize(size);
            data[std::size_t(i)].fill('\0');
            v.sqldata = data[std::size_t(i)].data();
            v.sqlind = &indicators[std::size_t(i)];
        }
    }
};

QString decodeScaledInt64(std::int64_t val, int scale) {
    if (scale >= 0)
        return QString::number(val);
    const bool neg = val < 0;
    const unsigned long long mag = neg ? (0ULL - static_cast<unsigned long long>(val))
                                       : static_cast<unsigned long long>(val);
    QString digits = QString::number(mag);
    const int frac = -scale;
    while (int(digits.size()) <= frac)
        digits.prepend(QLatin1Char('0'));
    digits.insert(int(digits.size()) - frac, QLatin1Char('.'));
    if (neg)
        digits.prepend(QLatin1Char('-'));
    return digits;
}

QDate decodeFbDate(std::int32_t encodedDate) {
    // Firebird epoch: Modified Julian Day offset 2400001.
    return QDate::fromJulianDay(qint64(encodedDate) + 2400001LL);
}

QTime decodeFbTime(std::uint32_t encodedTime) {
    // Firebird encodes time as 1/10000 second ticks since midnight.
    const qint64 ms = qint64(encodedTime / 10u);
    return QTime::fromMSecsSinceStartOfDay(int(ms));
}

QString fbColumnTypeName(const FbSqlVar& v) {
    const int baseType = v.sqltype & ~1;
    switch (baseType) {
    case kSqlText: return QStringLiteral("CHAR");
    case kSqlVarying: return QStringLiteral("VARCHAR");
    case kSqlShort: return v.sqlscale < 0 ? QStringLiteral("NUMERIC") : QStringLiteral("SMALLINT");
    case kSqlLong: return v.sqlscale < 0 ? QStringLiteral("NUMERIC") : QStringLiteral("INTEGER");
    case kSqlInt64: return v.sqlscale < 0 ? QStringLiteral("DECIMAL") : QStringLiteral("BIGINT");
    case kSqlFloat: return QStringLiteral("FLOAT");
    case kSqlDouble: return QStringLiteral("DOUBLE PRECISION");
    case kSqlTypeDate: return QStringLiteral("DATE");
    case kSqlTypeTime: return QStringLiteral("TIME");
    case kSqlTimestamp: return QStringLiteral("TIMESTAMP");
    case kSqlBlob: return v.sqlsubtype == 1 ? QStringLiteral("BLOB TEXT") : QStringLiteral("BLOB");
    case kSqlBoolean: return QStringLiteral("BOOLEAN");
    default: return QStringLiteral("VALUE");
    }
}

class FirebirdEmbeddedDatabase final : public Database {
    FirebirdApi api_;
    FbDbHandle database_ = 0;
    FbTrHandle transaction_ = 0;
    bool readOnly_ = false;
    bool snapshotReads_ = false;
    bool autoCommit_ = true;
    bool usable_ = true;
    int readTimeoutSec_ = 0;
    QString version_;

    void beginTx() {
        if (transaction_)
            return;
        QByteArray tpb;
        tpb.append(kTpbVersion3);
        tpb.append(readOnly_ ? kTpbRead : kTpbWrite);
        if (snapshotReads_) {
            tpb.append(kTpbConsistency);
        } else if (readOnly_) {
            tpb.append(kTpbConcurrency);
        } else {
            tpb.append(kTpbReadCommitted);
            tpb.append(kTpbRecVersion);
        }
        tpb.append(kTpbWait);
        if (readTimeoutSec_ > 0) {
            tpb.append(kTpbLockTimeout);
            tpb.append(char(4));
            char raw[4]{};
            qToLittleEndian(std::uint32_t(readTimeoutSec_), raw);
            tpb.append(raw, 4);
        }
        FbStatusArray status{};
        const FbStatus rc = api_.start_transaction(status, &transaction_, 1, &database_,
                                                   static_cast<unsigned short>(tpb.size()), tpb.constData());
        fbCheck(api_, rc, status);
    }

    void finishTx(bool commit) {
        if (!transaction_)
            return;
        FbStatusArray status{};
        const FbStatus rc = commit ? api_.commit_transaction(status, &transaction_)
                                   : api_.rollback_transaction(status, &transaction_);
        if (rc != 0) {
            if (commit) {
                FbStatusArray ignored{};
                api_.rollback_transaction(ignored, &transaction_);
            }
            transaction_ = 0;
            fbCheck(api_, rc, status);
        }
        transaction_ = 0;
    }

    qint64 readAffectedRows(FbStmtHandle stmt) const {
        FbStatusArray status{};
        const char item = kInfoSqlRecords;
        unsigned char reply[64]{};
        if (api_.dsql_sql_info(status, &stmt, 1, &item, sizeof(reply), reinterpret_cast<char*>(reply)) != 0 ||
            reply[0] != kInfoSqlRecords) {
            return 0;
        }
        const auto end = 3 + api_.portable_integer(reply + 1, 2);
        if (end > int(sizeof(reply)))
            return 0;
        qint64 rows = 0;
        for (std::int64_t off = 3; off + 3 <= end && reply[off] != kInfoEnd;) {
            const auto code = reply[off];
            const auto sz = api_.portable_integer(reply + off + 1, 2);
            off += 3;
            if (sz < 1 || sz > 8 || off + sz > end)
                return 0;
            if (code == kInfoReqInsertCount || code == kInfoReqUpdateCount || code == kInfoReqDeleteCount)
                rows += api_.portable_integer(reply + off, short(sz));
            off += sz;
        }
        return rows;
    }

    QVariant readBlob(const FbQuad& id, bool isText, int maxCellBytes, QueryResult& out, const Cancellation& cancel) {
        FbStatusArray status{};
        FbBlobHandle handle = 0;
        FbQuad key = id;
        fbCheck(api_, api_.open_blob2(status, &database_, &transaction_, &handle, &key, 0, nullptr), status);
        const auto close = qScopeGuard([&] {
            FbStatusArray ignored{};
            api_.close_blob(ignored, &handle);
        });
        QByteArray bytes;
        char buffer[8192];
        while (!cancel->load() && int(bytes.size()) <= maxCellBytes) {
            unsigned short size = 0;
            const auto limit = static_cast<unsigned short>(qMin<int>(int(sizeof(buffer)), maxCellBytes + 1 - int(bytes.size())));
            const auto code = api_.get_segment(status, &handle, &size, limit, buffer);
            if (code == kSegStrEof)
                break;
            if (code != 0 && code != kSegment)
                fbCheck(api_, code, status);
            bytes.append(buffer, size);
        }
        if (int(bytes.size()) > maxCellBytes) {
            bytes.truncate(maxCellBytes);
            out.cellTruncated = true;
        }
        return isText ? QVariant(QString::fromUtf8(bytes)) : QVariant(bytes);
    }

    FbQuad writeBlob(const QByteArray& bytes, bool isText) {
        FbStatusArray status{};
        FbBlobHandle handle = 0;
        FbQuad id{};
        const char bpb[]{1, 7, 1, char(isText ? 1 : 0)};
        fbCheck(api_, api_.create_blob2(status, &database_, &transaction_, &handle, &id,
                                        short(sizeof(bpb)), bpb), status);
        const auto close = qScopeGuard([&] {
            FbStatusArray ignored{};
            api_.close_blob(ignored, &handle);
        });
        int pos = 0;
        while (pos < int(bytes.size())) {
            const auto chunk = static_cast<unsigned short>(qMin<int>(32768, int(bytes.size()) - pos));
            fbCheck(api_, api_.put_segment(status, &handle, chunk, bytes.constData() + pos), status);
            pos += chunk;
        }
        return id;
    }

    QVariant decodeValue(const FbSqlVar& v, QueryLimits limits, QueryResult& out, const Cancellation& cancel) {
        if ((v.sqltype & 1) && v.sqlind && *v.sqlind < 0)
            return {};
        const int baseType = v.sqltype & ~1;
        switch (baseType) {
        case kSqlText: {
            const QByteArray raw(v.sqldata, v.sqllen);
            const int take = qMin<int>(int(raw.size()), limits.maxCellBytes);
            if (take < int(raw.size())) out.cellTruncated = true;
            return QString::fromUtf8(raw.constData(), take).trimmed();
        }
        case kSqlVarying: {
            const std::uint16_t len = qFromLittleEndian<std::uint16_t>(v.sqldata);
            const int safeLen = qMin<int>(int(len), int(v.sqllen));
            const int take = qMin<int>(safeLen, limits.maxCellBytes);
            if (take < safeLen) out.cellTruncated = true;
            return QString::fromUtf8(v.sqldata + 2, take);
        }
        case kSqlShort: {
            const short val = *reinterpret_cast<const short*>(v.sqldata);
            return decodeScaledInt64(val, v.sqlscale);
        }
        case kSqlLong: {
            const std::int32_t val = *reinterpret_cast<const std::int32_t*>(v.sqldata);
            return decodeScaledInt64(val, v.sqlscale);
        }
        case kSqlInt64: {
            const std::int64_t val = *reinterpret_cast<const std::int64_t*>(v.sqldata);
            return decodeScaledInt64(val, v.sqlscale);
        }
        case kSqlFloat:
            return QString::number(*reinterpret_cast<const float*>(v.sqldata), 'g', 9);
        case kSqlDouble:
            return QString::number(*reinterpret_cast<const double*>(v.sqldata), 'g', 17);
        case kSqlBoolean:
            return (*reinterpret_cast<const unsigned char*>(v.sqldata)) ? QStringLiteral("true") : QStringLiteral("false");
        case kSqlTypeDate: {
            const auto d = *reinterpret_cast<const std::int32_t*>(v.sqldata);
            return decodeFbDate(d).toString(Qt::ISODate);
        }
        case kSqlTypeTime: {
            const auto t = *reinterpret_cast<const std::uint32_t*>(v.sqldata);
            return decodeFbTime(t).toString(QStringLiteral("HH:mm:ss.zzz"));
        }
        case kSqlTimestamp: {
            const auto* parts = reinterpret_cast<const std::int32_t*>(v.sqldata);
            const QDate d = decodeFbDate(parts[0]);
            const QTime t = decodeFbTime(static_cast<std::uint32_t>(parts[1]));
            return QDateTime(d, t).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
        }
        case kSqlBlob: {
            FbQuad quad{};
            std::memcpy(&quad, v.sqldata, sizeof(FbQuad));
            return readBlob(quad, v.sqlsubtype == 1, limits.maxCellBytes, out, cancel);
        }
        case kSqlNull:
            return {};
        default:
            return QByteArray(v.sqldata, qMin<int>(int(v.sqllen), limits.maxCellBytes));
        }
    }

public:
    explicit FirebirdEmbeddedDatabase(const ConnectionProfile& profile)
        : api_(loadFirebirdApi(profile.firebirdEmbeddedRoot)),
          readOnly_(profile.readOnly),
          snapshotReads_(profile.readOnly && profile.firebirdSnapshotReads),
          readTimeoutSec_(profile.advanced.readTimeout) {
        const QString absPath = QFileInfo(profile.database).absoluteFilePath();
        const QByteArray address = absPath.toUtf8();
        QByteArray dpb = buildFirebirdEmbeddedDpb(profile.user, QStringLiteral("UTF8"), 0, false);
        auto clearDpb = qScopeGuard([&] { dpb.fill('\0'); });

        FbStatusArray status{};
        const FbStatus rc = withFirebirdRuntimeCwd(api_.rootDir, [&] {
            return api_.attach_database(status, short(address.size()), address.constData(),
                                        &database_, short(dpb.size()), dpb.constData());
        });
        fbCheck(api_, rc, status);
        try {
            const auto r = execute(
                QStringLiteral("SELECT RDB$GET_CONTEXT('SYSTEM', 'ENGINE_VERSION') FROM RDB$DATABASE"),
                QueryLimits{4, 4096, 1024}, cancellation());
            if (!r.error.isEmpty())
                native::fail(r.error);
            version_ = r.rows.value(0).value(0).toString();
        } catch (...) {
            FbStatusArray ignored{};
            api_.detach_database(ignored, &database_);
            database_ = 0;
            throw;
        }
    }

    ~FirebirdEmbeddedDatabase() override {
        FbStatusArray ignored{};
        if (transaction_) {
            api_.rollback_transaction(ignored, &transaction_);
            transaction_ = 0;
        }
        if (database_) {
            api_.detach_database(ignored, &database_);
            database_ = 0;
        }
    }

    QString serverVersion() override { return version_; }
    bool healthy() const override { return usable_; }
    TransactionState transactionState() const override {
        return transaction_ ? TransactionState::Active : TransactionState::Idle;
    }
    void setAutoCommit(bool enabled) override { autoCommit_ = enabled; }
    QStringList tables() override { return {}; }

    QueryResult transaction(TransactionAction action, const Cancellation& cancel) override {
        QueryResult out;
        if (cancel->load()) {
            out.cancelled = true;
            return out;
        }
        if (action == TransactionAction::Begin) {
            if (transaction_)
                out.error = quesail::trText(QStringLiteral("Firebird 事务已开启"));
            else
                beginTx();
        } else if (transaction_) {
            finishTx(action == TransactionAction::Commit);
        }
        return out;
    }

    QueryResult readPreparedPlan(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        native::validate(sql, sql::Dialect::Firebird);
        native::Collector collector(limits);
        auto& result = collector.result;
        if (cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const bool isolated = !transaction_;
        try {
            if (isolated)
                beginTx();
            FbStatusArray status{};
            FbStmtHandle stmt = 0;
            fbCheck(api_, api_.dsql_allocate_statement(status, &database_, &stmt), status);
            const auto drop = qScopeGuard([&] {
                FbStatusArray ignored{};
                api_.dsql_free_statement(ignored, &stmt, kDsqlDrop);
            });
            const QByteArray text = sql.toUtf8();
            if (text.size() > 65535)
                native::fail(quesail::trText(QStringLiteral("Firebird 单条 SQL 超过 64 KiB")));
            fbCheck(api_, api_.dsql_prepare(status, &transaction_, &stmt,
                                            static_cast<unsigned short>(text.size()),
                                            text.constData(), kSqlDialectV6, nullptr), status);
            const char items[]{kInfoSqlExplainPlan, kInfoEnd};
            const int cap = qBound(8, limits.maxCellBytes + 4, 32767);
            QByteArray buffer(cap, '\0');
            fbCheck(api_, api_.dsql_sql_info(status, &stmt, short(sizeof(items)), items,
                                             short(buffer.size()), buffer.data()), status);
            if (buffer.size() >= 3 && buffer.at(0) == kInfoSqlExplainPlan) {
                const int len = int(api_.portable_integer(reinterpret_cast<const unsigned char*>(buffer.constData() + 1), 2));
                result.columns = QStringList{QStringLiteral("PLAN")};
                result.rows.push_back({QString::fromUtf8(buffer.constData() + 3, qMin(len, int(buffer.size()) - 3)).trimmed()});
            }
            if (isolated)
                finishTx(false);
        } catch (const std::exception& ex) {
            if (isolated) {
                try { finishTx(false); } catch (...) {}
            }
            result.error = QString::fromUtf8(ex.what());
        }
        return result;
    }

    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }

    QueryResult executeBound(const QString& sql, const QVector<QVariant>& params,
                             QueryLimits limits, const Cancellation& cancel) override {
        native::validate(sql, sql::Dialect::Firebird, definitionMode_);
        native::Collector collector(limits);
        auto& result = collector.result;
        if (cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const bool ownTx = !transaction_;
        bool committed = false;
        try {
            if (ownTx)
                beginTx();
            FbStatusArray status{};
            FbStmtHandle stmt = 0;
            fbCheck(api_, api_.dsql_allocate_statement(status, &database_, &stmt), status);
            const auto dropStmt = qScopeGuard([&] {
                FbStatusArray ignored{};
                api_.dsql_free_statement(ignored, &stmt, kDsqlDrop);
            });

            const QByteArray text = sql.toUtf8();
            if (text.size() > 65535)
                native::fail(quesail::trText(QStringLiteral("Firebird 单条 SQL 超过 64 KiB")));

            SqlDaBuffer outDesc(64);
            fbCheck(api_, api_.dsql_prepare(status, &transaction_, &stmt,
                                            static_cast<unsigned short>(text.size()),
                                            text.constData(), kSqlDialectV6, outDesc.ptr()), status);
            if (outDesc.ptr()->sqld > outDesc.ptr()->sqln) {
                const short needed = outDesc.ptr()->sqld;
                outDesc = SqlDaBuffer(needed);
                fbCheck(api_, api_.dsql_describe(status, &stmt, kSqlDaVersion1, outDesc.ptr()), status);
            }

            // Bind parameters when present.
            SqlDaBuffer inDesc(short(std::max<int>(1, int(params.size()))));
            std::vector<QByteArray> paramBuffers;
            std::vector<short> paramInds;
            FbSqlDa* inPtr = nullptr;
            if (!params.isEmpty()) {
                fbCheck(api_, api_.dsql_describe_bind(status, &stmt, kSqlDaVersion1, inDesc.ptr()), status);
                if (inDesc.ptr()->sqld > inDesc.ptr()->sqln) {
                    const short needed = inDesc.ptr()->sqld;
                    inDesc = SqlDaBuffer(needed);
                    fbCheck(api_, api_.dsql_describe_bind(status, &stmt, kSqlDaVersion1, inDesc.ptr()), status);
                }
                if (inDesc.ptr()->sqld != int(params.size()))
                    native::fail(quesail::trText(QStringLiteral("Firebird 绑定参数数量不匹配")));
                paramBuffers.resize(std::size_t(params.size()));
                paramInds.assign(std::size_t(params.size()), 0);
                for (int i = 0; i < int(params.size()); ++i) {
                    auto& v = inDesc.ptr()->sqlvar[i];
                    const auto& qv = params.at(i);
                    v.sqlind = &paramInds[std::size_t(i)];
                    if (!qv.isValid() || qv.isNull()) {
                        v.sqltype |= 1;
                        paramInds[std::size_t(i)] = -1;
                        v.sqldata = nullptr;
                        continue;
                    }
                    const int baseType = v.sqltype & ~1;
                    if (baseType == kSqlBlob) {
                        const bool isText = (v.sqlsubtype == 1);
                        const QByteArray bytes = (qv.userType() == QMetaType::QByteArray)
                            ? qv.toByteArray()
                            : qv.toString().toUtf8();
                        FbQuad qid = writeBlob(bytes, isText);
                        paramBuffers[std::size_t(i)] = QByteArray(reinterpret_cast<const char*>(&qid), sizeof(FbQuad));
                        v.sqldata = paramBuffers[std::size_t(i)].data();
                    } else if (baseType == kSqlInt64 && v.sqlscale == 0) {
                        const std::int64_t val = qv.toLongLong();
                        paramBuffers[std::size_t(i)] = QByteArray(reinterpret_cast<const char*>(&val), sizeof(val));
                        v.sqldata = paramBuffers[std::size_t(i)].data();
                    } else if (baseType == kSqlLong && v.sqlscale == 0) {
                        const std::int32_t val = qv.toInt();
                        paramBuffers[std::size_t(i)] = QByteArray(reinterpret_cast<const char*>(&val), sizeof(val));
                        v.sqldata = paramBuffers[std::size_t(i)].data();
                    } else if (baseType == kSqlShort && v.sqlscale == 0) {
                        const short val = short(qv.toInt());
                        paramBuffers[std::size_t(i)] = QByteArray(reinterpret_cast<const char*>(&val), sizeof(val));
                        v.sqldata = paramBuffers[std::size_t(i)].data();
                    } else if (baseType == kSqlDouble) {
                        const double val = qv.toDouble();
                        paramBuffers[std::size_t(i)] = QByteArray(reinterpret_cast<const char*>(&val), sizeof(val));
                        v.sqldata = paramBuffers[std::size_t(i)].data();
                    } else {
                        const QByteArray utf8 = qv.toString().toUtf8();
                        const int maxLen = std::max<int>(int(utf8.size()), 1);
                        paramBuffers[std::size_t(i)].resize(maxLen + 2);
                        const auto copyLen = static_cast<std::uint16_t>(qMin<int>(int(utf8.size()), 65535));
                        qToLittleEndian(copyLen, paramBuffers[std::size_t(i)].data());
                        if (copyLen > 0)
                            std::memcpy(paramBuffers[std::size_t(i)].data() + 2, utf8.constData(), copyLen);
                        v.sqltype = short(kSqlVarying | (v.sqltype & 1));
                        v.sqllen = short(copyLen);
                        v.sqldata = paramBuffers[std::size_t(i)].data();
                    }
                }
                inPtr = inDesc.ptr();
            }

            if (outDesc.ptr()->sqld == 0) {
                fbCheck(api_, api_.dsql_execute(status, &transaction_, &stmt, kSqlDaVersion1, inPtr), status);
                result.affectedRows = readAffectedRows(stmt);
            } else {
                outDesc.allocateOutputs();
                for (int i = 0; i < outDesc.ptr()->sqld; ++i) {
                    const auto& v = outDesc.ptr()->sqlvar[i];
                    const QString colName = v.aliasname_length > 0
                        ? QString::fromUtf8(v.aliasname, v.aliasname_length)
                        : QString::fromUtf8(v.sqlname, v.sqlname_length);
                    result.columns << colName;
                    result.columnTypes << fbColumnTypeName(v);
                }
                fbCheck(api_, api_.dsql_execute(status, &transaction_, &stmt, kSqlDaVersion1, inPtr), status);
                const auto closeCursor = qScopeGuard([&] {
                    FbStatusArray ignored{};
                    api_.dsql_free_statement(ignored, &stmt, kDsqlClose);
                });
                for (;;) {
                    if (cancel->load()) {
                        result.cancelled = true;
                        break;
                    }
                    const FbStatus rc = api_.dsql_fetch(status, &stmt, kSqlDaVersion1, outDesc.ptr());
                    if (rc == 100L)
                        break;
                    fbCheck(api_, rc, status);
                    QVector<QVariant> row;
                    row.reserve(outDesc.ptr()->sqld);
                    for (int i = 0; i < outDesc.ptr()->sqld; ++i)
                        row.push_back(decodeValue(outDesc.ptr()->sqlvar[i], limits, result, cancel));
                    if (!collector.add(std::move(row)))
                        break;
                }
            }

            if (ownTx && autoCommit_) {
                finishTx(!readOnly_ && !result.cancelled);
                committed = true;
            }
        } catch (const std::exception& ex) {
            if (ownTx && !committed) {
                try { finishTx(false); } catch (...) {}
            }
            if (cancel->load())
                result.cancelled = true;
            else
                result.error = QString::fromUtf8(ex.what());
        }
        return result;
    }
};

} // namespace

FirebirdEmbeddedProbeResult probeFirebirdEmbeddedRuntime(const QString& customRootOrLib) {
    QStringList candidates;
    if (!customRootOrLib.trimmed().isEmpty()) {
        const auto res = probeCandidateRoot(customRootOrLib);
        if (res.available)
            return res;
        return {false, res.libraryPath, res.rootDir, res.hasEnginePlugin,
                res.detail.isEmpty()
                    ? quesail::trText(QStringLiteral("指定目录未找到完整的 Firebird Embedded 运行时（需要 libfbclient 与 plugins/libEngine13）：%1"))
                          .arg(customRootOrLib.trimmed())
                    : res.detail};
    }

    for (const char* envKey : {"QUESAIL_FIREBIRD_EMBEDDED_ROOT", "QUESAIL_FIREBIRD_ROOT", "FIREBIRD"}) {
        const QString envVal = qEnvironmentVariable(envKey).trimmed();
        if (!envVal.isEmpty())
            candidates << envVal;
    }

    if (QCoreApplication::instance()) {
        const QDir appDir(QCoreApplication::applicationDirPath());
        candidates << appDir.filePath(QStringLiteral("../Frameworks/firebird"));
        candidates << appDir.filePath(QStringLiteral("firebird"));
    }

    const QString managedDir = driverPackageDirectory(DriverPackage::FirebirdEmbedded);
    if (!managedDir.isEmpty())
        candidates << managedDir;

    const QString pkgRoot = driverPackagesDirectory();
    if (!pkgRoot.isEmpty())
        candidates << QDir(pkgRoot).filePath(QStringLiteral("firebird-embedded"));

#if defined(Q_OS_MACOS)
    candidates << QStringLiteral("/Library/Frameworks/Firebird.framework/Versions/A/Resources")
               << QStringLiteral("/opt/homebrew/opt/firebird")
               << QStringLiteral("/usr/local/opt/firebird");
#elif defined(Q_OS_WIN)
    candidates << QStringLiteral("C:/Program Files/Firebird/Firebird_5_0")
               << QStringLiteral("C:/Program Files/Firebird/Firebird_4_0")
               << QStringLiteral("C:/Program Files/Firebird/Firebird_3_0");
#else
    candidates << QStringLiteral("/usr/lib/firebird")
               << QStringLiteral("/opt/firebird")
               << QStringLiteral("/usr/lib/x86_64-linux-gnu/firebird")
               << QStringLiteral("/usr/lib/aarch64-linux-gnu/firebird");
#endif

    FirebirdEmbeddedProbeResult partial;
    for (const QString& cand : candidates) {
        const auto res = probeCandidateRoot(cand);
        if (res.available)
            return res;
        if (!res.libraryPath.isEmpty() && partial.libraryPath.isEmpty())
            partial = res;
    }
    if (!partial.libraryPath.isEmpty())
        return partial;
    FirebirdEmbeddedProbeResult missing;
    missing.detail = quesail::trText(
        QStringLiteral("未检测到 Firebird Embedded 运行时（需要 libfbclient 与 Engine13 插件）。可点击「一键下载 Firebird 5 Embedded」自动安装，或在下方指定已有安装目录。"));
    return missing;
}

QString validateFirebirdConnectionOptions(const ConnectionProfile& profile) {
    if (profile.firebirdEmbedded) {
        if (profile.ssh.enabled)
            return quesail::trText(QStringLiteral("Firebird 本地嵌入式文件不使用 SSH 隧道"));
        if (profile.http.enabled)
            return quesail::trText(QStringLiteral("Firebird 本地嵌入式文件不使用 HTTP 隧道"));
        if (profile.tls)
            return quesail::trText(QStringLiteral("Firebird 本地嵌入式文件不使用 TLS"));
        if (!profile.advanced.socketFile.isEmpty())
            return quesail::trText(QStringLiteral("Firebird 本地嵌入式文件不使用 Socket 文件"));
        const QString dbPath = profile.database.trimmed();
        static const QRegularExpression badChars(QStringLiteral("[\\x00-\\x1f]"));
        if (dbPath.isEmpty() || badChars.match(dbPath).hasMatch())
            return quesail::trText(QStringLiteral("请选择已存在的 Firebird .fdb 或 .gdb 文件"));
        const bool validExt = dbPath.endsWith(QStringLiteral(".fdb"), Qt::CaseInsensitive) ||
                              dbPath.endsWith(QStringLiteral(".gdb"), Qt::CaseInsensitive);
        if (!validExt || !QFileInfo(dbPath).isFile())
            return quesail::trText(QStringLiteral("请选择已存在的 Firebird .fdb 或 .gdb 文件"));
        return {};
    }

    static const QRegularExpression hostName(QStringLiteral("^[A-Za-z0-9._-]+$"));
    if ((!hostName.match(profile.host).hasMatch() && QHostAddress(profile.host).isNull()) ||
        profile.port < 1 || profile.port > 65535) {
        return quesail::trText(QStringLiteral("Firebird 主机或端口无效"));
    }
    if (profile.database.isEmpty() ||
        profile.database.contains(QRegularExpression(QStringLiteral("[\\x00-\\x1f?#]")))) {
        return quesail::trText(QStringLiteral("请填写 Firebird 服务端数据库别名或文件路径"));
    }
    if (profile.user.isEmpty())
        return quesail::trText(QStringLiteral("请填写 Firebird 用户名"));
    if (profile.tls)
        return quesail::trText(QStringLiteral("Firebird 使用原生 WireCrypt 加密"));
    if (!profile.advanced.socketFile.isEmpty())
        return quesail::trText(QStringLiteral("Firebird 使用远程 TCP 连接"));
    return {};
}

QByteArray buildFirebirdEmbeddedDpb(const QString& user,
                                    const QString& charset,
                                    int pageSize,
                                    bool forCreate) {
    QByteArray dpb;
    dpb.append(kDpbVersion1);
    const QString effUser = user.trimmed().isEmpty() ? QStringLiteral("SYSDBA") : user.trimmed();
    appendDpbString(dpb, kDpbUserName, effUser.toUtf8());
    appendDpbString(dpb, kDpbLcCtype, QByteArrayLiteral("UTF8"));
    appendDpbString(dpb, kDpbConfig, QByteArrayLiteral("Providers = Engine13\nWireCrypt = Disabled\n"));
    if (forCreate) {
        const QString effCharset = charset.trimmed().isEmpty() ? QStringLiteral("UTF8") : charset.trimmed();
        appendDpbString(dpb, kDpbSetDbCharset, effCharset.toUtf8());
        appendDpbByte(dpb, kDpbSqlDialect, 3);
        appendDpbByte(dpb, kDpbOverwrite, 0);
        if (pageSize > 0)
            appendDpbInt32(dpb, kDpbPageSize, std::uint32_t(pageSize));
    }
    return dpb;
}

void createFirebirdEmbeddedDatabaseFile(const QString& absPath,
                                        const QString& user,
                                        const QString& charset,
                                        int pageSize,
                                        const QString& customRoot,
                                        const Cancellation& cancel) {
    if (cancel && cancel->load())
        native::fail(quesail::trText(QStringLiteral("操作已停止")));
    const FirebirdApi api = loadFirebirdApi(customRoot);
    const QByteArray address = QFileInfo(absPath).absoluteFilePath().toUtf8();
    QByteArray dpb = buildFirebirdEmbeddedDpb(user, charset, pageSize, true);
    auto clearDpb = qScopeGuard([&] { dpb.fill('\0'); });

    FbStatusArray status{};
    FbDbHandle handle = 0;
    const FbStatus rc = withFirebirdRuntimeCwd(api.rootDir, [&] {
        return api.create_database(status, short(address.size()), address.constData(),
                                   &handle, short(dpb.size()), dpb.constData(), 0);
    });
    fbCheck(api, rc, status);
    FbStatusArray ignored{};
    api.detach_database(ignored, &handle);
}

void dropFirebirdEmbeddedDatabaseFile(const QString& absPath,
                                      const QString& user,
                                      const QString& customRoot,
                                      const Cancellation& cancel) {
    if (cancel && cancel->load())
        native::fail(quesail::trText(QStringLiteral("操作已停止")));
    const FirebirdApi api = loadFirebirdApi(customRoot);
    const QByteArray address = QFileInfo(absPath).absoluteFilePath().toUtf8();
    QByteArray dpb = buildFirebirdEmbeddedDpb(user, QStringLiteral("UTF8"), 0, false);
    auto clearDpb = qScopeGuard([&] { dpb.fill('\0'); });

    FbStatusArray status{};
    FbDbHandle handle = 0;
    const FbStatus rc = withFirebirdRuntimeCwd(api.rootDir, [&] {
        return api.attach_database(status, short(address.size()), address.constData(),
                                   &handle, short(dpb.size()), dpb.constData());
    });
    fbCheck(api, rc, status);
    const auto detach = qScopeGuard([&] {
        if (handle != 0) {
            FbStatusArray ignored{};
            api.detach_database(ignored, &handle);
        }
    });
    if (cancel && cancel->load())
        native::fail(quesail::trText(QStringLiteral("操作已停止")));
    const FbStatus removed = withFirebirdRuntimeCwd(api.rootDir, [&] {
        return api.drop_database(status, &handle);
    });
    fbCheck(api, removed, status);
    handle = 0;
}

std::unique_ptr<Database> connectFirebirdEmbedded(const ConnectionProfile& profile) {
    return std::make_unique<FirebirdEmbeddedDatabase>(profile);
}

} // namespace quesail
