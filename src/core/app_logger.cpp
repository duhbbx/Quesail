#include "quesail/app_logger.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QSysInfo>
#include <QTextStream>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <typeinfo>

#if defined(Q_OS_UNIX)
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#if defined(Q_OS_MACOS)
#include <mach-o/dyld.h>
#endif
#if defined(Q_OS_MACOS) || (defined(Q_OS_LINUX) && defined(__GLIBC__))
#include <execinfo.h>
#define QUESAIL_HAS_EXECINFO 1
#else
#define QUESAIL_HAS_EXECINFO 0
#endif
#elif defined(Q_OS_WIN)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace quesail {
namespace {

constexpr std::size_t kMaxPendingLogEntries = 4096;
constexpr std::size_t kFlushBatchBytes = 16 * 1024;
constexpr int kFlushIntervalMs = 200;
constexpr int kMaxCrashReportsKept = 20;

constexpr int kCrashBreadcrumbSlots = 32;
constexpr int kCrashBreadcrumbBytes = 160;
constexpr int kCrashPathBufSize = 1024;
constexpr int kCrashMetaBufSize = 256;

struct PendingLogEntry {
    LogLevel level = LogLevel::Info;
    QByteArray line;
};

QMutex &loggerMutex() {
    static QMutex mutex;
    return mutex;
}

std::atomic<int> &atomicLevel() {
    static std::atomic<int> level(static_cast<int>(LogLevel::Info));
    return level;
}

struct LoggerState {
    bool configured = false;
    QString logDir;
    QString logFilePath;
    qint64 maxBytes = 5 * 1024 * 1024;
    int maxBackups = 5;
    QtMessageHandler previousHandler = nullptr;
    QSet<QString> secrets;

    std::mutex queueMutex;
    std::condition_variable queueCv;
    std::condition_variable flushCv;
    std::deque<PendingLogEntry> queue;
    std::size_t queuedBytes = 0;
    bool stopping = false;
    std::uint64_t submittedSeq = 0;
    std::uint64_t flushedSeq = 0;
    std::thread writerThread;
};

LoggerState &loggerState() {
    static LoggerState state;
    return state;
}

QMutex &crashMutex() {
    static QMutex mutex;
    return mutex;
}

QString &crashDirectoryStorage() {
    static QString dir;
    return dir;
}

QString &crashVersionStorage() {
    static QString ver;
    return ver;
}

std::atomic_flag gTerminateInProgress = ATOMIC_FLAG_INIT;
std::terminate_handler gPrevTerminateHandler = nullptr;
bool gTerminateInstalled = false;

char gCrashBreadcrumbs[kCrashBreadcrumbSlots][kCrashBreadcrumbBytes] = {};
std::atomic<std::uint64_t> gCrashBreadcrumbSeq{0};
std::atomic_flag gCrashBreadcrumbWriteLock = ATOMIC_FLAG_INIT;

void (*gGracefulSignalCallback)(int) = nullptr;

#if defined(Q_OS_UNIX)
char gCrashReportPath[kCrashPathBufSize] = {};
char gCrashVersionBuf[kCrashMetaBufSize] = {};
char gCrashBuildMetaBuf[kCrashPathBufSize] = {};
bool gCrashHandlersInstalled = false;
bool gGracefulSignalsInstalled = false;

void writeAllFd(int fd, const char *data, std::size_t len) {
    while (len > 0) {
        const ssize_t written = ::write(fd, data, len);
        if (written <= 0)
            break;
        data += written;
        len -= static_cast<std::size_t>(written);
    }
}

void writeCStrFd(int fd, const char *str) {
    if (!str)
        return;
    writeAllFd(fd, str, std::strlen(str));
}

void writeIntFd(int fd, int value) {
    char buf[32];
    int pos = int(sizeof(buf));
    const bool neg = value < 0;
    unsigned int u = neg ? static_cast<unsigned int>(-static_cast<long long>(value))
                         : static_cast<unsigned int>(value);
    do {
        buf[--pos] = static_cast<char>('0' + (u % 10));
        u /= 10;
    } while (u > 0 && pos > 0);
    if (neg && pos > 0)
        buf[--pos] = '-';
    writeAllFd(fd, buf + pos, sizeof(buf) - static_cast<std::size_t>(pos));
}

void writeBreadcrumbsFd(int fd) {
    const std::uint64_t total = gCrashBreadcrumbSeq.load(std::memory_order_acquire);
    if (total == 0)
        return;
    writeCStrFd(fd, "Breadcrumbs (oldest to newest):\n");
    const std::uint64_t start = total > std::uint64_t(kCrashBreadcrumbSlots)
        ? total - std::uint64_t(kCrashBreadcrumbSlots)
        : 0;
    for (std::uint64_t i = start; i < total; ++i) {
        const char *slot = gCrashBreadcrumbs[i % std::uint64_t(kCrashBreadcrumbSlots)];
        if (slot[0] != '\0') {
            writeCStrFd(fd, "  ");
            writeAllFd(fd, slot, strnlen(slot, kCrashBreadcrumbBytes - 1));
            writeCStrFd(fd, "\n");
        }
    }
}

void posixCrashHandler(int sig) {
    if (gCrashReportPath[0] != '\0') {
        const int fd = ::open(gCrashReportPath, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) {
            writeCStrFd(fd, "\n=== Quesail Crash Report ===\nVersion: ");
            writeCStrFd(fd, gCrashVersionBuf[0] != '\0' ? gCrashVersionBuf : "unknown");
            writeCStrFd(fd, "\nSignal: ");
            writeIntFd(fd, sig);
            writeCStrFd(fd, "\n");
            if (gCrashBuildMetaBuf[0] != '\0')
                writeCStrFd(fd, gCrashBuildMetaBuf);
            writeBreadcrumbsFd(fd);
#if QUESAIL_HAS_EXECINFO
            void *frames[64];
            const int count = ::backtrace(frames, 64);
            if (count > 0) {
                writeCStrFd(fd, "Backtrace:\n");
                ::backtrace_symbols_fd(frames, count, fd);
            }
#endif
            ::close(fd);
        }
    }
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, nullptr);
    std::raise(sig);
}

void posixGracefulSignalHandler(int sig) {
    if (gGracefulSignalCallback)
        gGracefulSignalCallback(sig);
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, nullptr);
    std::raise(sig);
}
#elif defined(Q_OS_WIN)
wchar_t gWinCrashReportPath[kCrashPathBufSize] = {};
wchar_t gWinMiniDumpPath[kCrashPathBufSize] = {};
char gWinCrashVersionBuf[kCrashMetaBufSize] = {};
char gWinBuildMetaBuf[kCrashPathBufSize] = {};
LPTOP_LEVEL_EXCEPTION_FILTER gPrevWinFilter = nullptr;

struct QuesailMiniDumpExceptionInfo {
    DWORD ThreadId;
    PEXCEPTION_POINTERS ExceptionPointers;
    BOOL ClientPointers;
};

using MiniDumpWriteDumpFn = BOOL(WINAPI *)(HANDLE hProcess,
                                           DWORD ProcessId,
                                           HANDLE hFile,
                                           int DumpType,
                                           QuesailMiniDumpExceptionInfo *ExceptionParam,
                                           void *UserStreamParam,
                                           void *CallbackParam);

void writeWinBreadcrumbs(HANDLE h) {
    const std::uint64_t total = gCrashBreadcrumbSeq.load(std::memory_order_acquire);
    if (total == 0)
        return;
    const char hdr[] = "Breadcrumbs (oldest to newest):\r\n";
    DWORD written = 0;
    ::WriteFile(h, hdr, DWORD(sizeof(hdr) - 1), &written, nullptr);
    const std::uint64_t start = total > std::uint64_t(kCrashBreadcrumbSlots)
        ? total - std::uint64_t(kCrashBreadcrumbSlots)
        : 0;
    for (std::uint64_t i = start; i < total; ++i) {
        const char *slot = gCrashBreadcrumbs[i % std::uint64_t(kCrashBreadcrumbSlots)];
        if (slot[0] != '\0') {
            ::WriteFile(h, "  ", 2, &written, nullptr);
            ::WriteFile(h, slot, DWORD(strnlen(slot, kCrashBreadcrumbBytes - 1)), &written, nullptr);
            ::WriteFile(h, "\r\n", 2, &written, nullptr);
        }
    }
}

void tryWriteWindowsMinidump(EXCEPTION_POINTERS *info) {
    if (gWinMiniDumpPath[0] == L'\0')
        return;
    HMODULE dbghelp = ::LoadLibraryW(L"dbghelp.dll");
    if (!dbghelp)
        return;
    auto fn = reinterpret_cast<MiniDumpWriteDumpFn>(
        ::GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    if (!fn) {
        ::FreeLibrary(dbghelp);
        return;
    }
    HANDLE hFile = ::CreateFileW(gWinMiniDumpPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile != INVALID_HANDLE_VALUE) {
        QuesailMiniDumpExceptionInfo exInfo;
        exInfo.ThreadId = ::GetCurrentThreadId();
        exInfo.ExceptionPointers = info;
        exInfo.ClientPointers = FALSE;
        // MiniDumpNormal (0x0) | MiniDumpWithThreadInfo (0x1000)
        constexpr int kDumpType = 0x00001000;
        fn(::GetCurrentProcess(), ::GetCurrentProcessId(), hFile, kDumpType,
           info ? &exInfo : nullptr, nullptr, nullptr);
        ::CloseHandle(hFile);
    }
    ::FreeLibrary(dbghelp);
}

LONG WINAPI winUnhandledExceptionFilter(EXCEPTION_POINTERS *info) {
    tryWriteWindowsMinidump(info);
    if (gWinCrashReportPath[0] != L'\0') {
        HANDLE h = ::CreateFileW(gWinCrashReportPath, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            char msg[512];
            const unsigned long code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0UL;
            const void *addr = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionAddress : nullptr;
            const int n = std::snprintf(msg, sizeof(msg),
                                        "\r\n=== Quesail Crash Report ===\r\nVersion: %s\r\nException: 0x%08lX at %p\r\n",
                                        gWinCrashVersionBuf[0] != '\0' ? gWinCrashVersionBuf : "unknown",
                                        code, addr);
            DWORD written = 0;
            if (n > 0)
                ::WriteFile(h, msg, static_cast<DWORD>(n), &written, nullptr);
            if (gWinBuildMetaBuf[0] != '\0')
                ::WriteFile(h, gWinBuildMetaBuf, static_cast<DWORD>(std::strlen(gWinBuildMetaBuf)), &written, nullptr);
            writeWinBreadcrumbs(h);
            ::CloseHandle(h);
        }
    }
    if (gPrevWinFilter)
        return gPrevWinFilter(info);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void enforceOwnerOnlyDir(const QString &dirPath) {
    QFile::setPermissions(dirPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

void enforceOwnerOnlyFile(const QString &filePath) {
    QFile::setPermissions(filePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void pruneOldCrashReports(const QString &crashDir, int maxKeep) {
    QDir dir(crashDir);
    if (!dir.exists())
        return;
    const QFileInfoList files = dir.entryInfoList(
        QStringList{QStringLiteral("crash-*.log"), QStringLiteral("crash-*.dmp")},
        QDir::Files, QDir::Time);
    for (int i = maxKeep; i < int(files.size()); ++i)
        QFile::remove(files.at(i).absoluteFilePath());
}

QString currentThreadSummary() {
    if (QThread *thr = QThread::currentThread()) {
        const QString name = thr->objectName().trimmed();
        if (!name.isEmpty())
            return name;
        return QStringLiteral("0x%1").arg(reinterpret_cast<quintptr>(thr), 0, 16);
    }
    return QStringLiteral("unknown");
}

QString currentThreadIdHex() {
    return QString::number(reinterpret_cast<quintptr>(QThread::currentThreadId()), 16);
}

QString buildCrashMetaBlock() {
    QString meta = QStringLiteral("OS: %1\nArch: %2\nQt: %3\n")
                       .arg(QSysInfo::prettyProductName(),
                            QSysInfo::currentCpuArchitecture(),
                            QString::fromLatin1(qVersion()));
    const QString binPath = QCoreApplication::instance()
        ? QCoreApplication::applicationFilePath()
        : QString();
    if (!binPath.isEmpty())
        meta += QStringLiteral("Binary: %1\n").arg(binPath);
#if defined(Q_OS_MACOS)
    const intptr_t slide = _dyld_get_image_vmaddr_slide(0);
    meta += QStringLiteral("LoadSlide: 0x%1\n").arg(quintptr(slide), 0, 16);
#endif
    return meta;
}

QString crashReportsSubdir(const QString &logDir) {
    return QDir(logDir).filePath(QStringLiteral("crash-reports"));
}

void appendCrashReportText(const QString &block, bool includeBacktrace) {
    QString crashDir;
    {
        QMutexLocker lock(&crashMutex());
        crashDir = crashDirectoryStorage();
    }
    if (crashDir.isEmpty())
        return;
    const QString reportsDir = crashReportsSubdir(crashDir);
    QDir().mkpath(reportsDir);
    enforceOwnerOnlyDir(reportsDir);
    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const qint64 pid = QCoreApplication::instance() ? QCoreApplication::applicationPid() : 0;
    const QString crashFile = QDir(reportsDir).filePath(
        QStringLiteral("crash-%1-%2.log").arg(stamp).arg(pid));
    QFile file(crashFile);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        enforceOwnerOnlyFile(crashFile);
        const QByteArray bytes = block.toUtf8();
        file.write(bytes);
        file.flush();
        const std::uint64_t total = gCrashBreadcrumbSeq.load(std::memory_order_acquire);
        if (total > 0) {
            file.write("Breadcrumbs (oldest to newest):\n");
            const std::uint64_t start = total > std::uint64_t(kCrashBreadcrumbSlots)
                ? total - std::uint64_t(kCrashBreadcrumbSlots)
                : 0;
            for (std::uint64_t i = start; i < total; ++i) {
                const char *slot = gCrashBreadcrumbs[i % std::uint64_t(kCrashBreadcrumbSlots)];
                if (slot[0] != '\0') {
                    file.write("  ");
                    file.write(slot, qint64(strnlen(slot, kCrashBreadcrumbBytes - 1)));
                    file.write("\n");
                }
            }
            file.flush();
        }
#if defined(Q_OS_UNIX) && QUESAIL_HAS_EXECINFO
        if (includeBacktrace) {
            void *frames[64];
            const int count = ::backtrace(frames, 64);
            if (count > 0) {
                file.write("Backtrace:\n");
                file.flush();
                ::backtrace_symbols_fd(frames, count, file.handle());
            }
        }
#else
        Q_UNUSED(includeBacktrace);
#endif
    }
    pruneOldCrashReports(reportsDir, kMaxCrashReportsKept);
}

void quesailTerminateHandler() {
    if (gTerminateInProgress.test_and_set()) {
        std::abort();
    }
    QString exType = QStringLiteral("none");
    QString whatText = QStringLiteral("std::terminate called without an active C++ exception");
    if (const std::exception_ptr ptr = std::current_exception()) {
        try {
            std::rethrow_exception(ptr);
        } catch (const std::exception &e) {
            exType = QString::fromUtf8(typeid(e).name());
            whatText = QString::fromUtf8(e.what());
        } catch (...) {
            exType = QStringLiteral("unknown_non_std_exception");
            whatText = QStringLiteral("Unhandled non-std C++ exception");
        }
    }
    recordUnhandledExceptionReport(QStringLiteral("std::terminate"), exType, whatText);
    const QString sanitized = redactSecrets(whatText);
    std::fprintf(stderr, "[ERROR] [terminate] %s: %s\n",
                 qPrintable(exType),
                 qPrintable(sanitized));
    std::fflush(stderr);
    if (gPrevTerminateHandler) {
        gPrevTerminateHandler();
    }
    std::abort();
}

void rotateLogsLocked(LoggerState &state) {
    if (state.logFilePath.isEmpty() || state.maxBytes <= 0)
        return;
    QFileInfo info(state.logFilePath);
    if (!info.exists() || info.size() < state.maxBytes)
        return;
    const int keep = qMax(1, state.maxBackups);
    const QString oldest = QStringLiteral("%1.%2").arg(state.logFilePath).arg(keep);
    QFile::remove(oldest);
    for (int i = keep - 1; i >= 1; --i) {
        const QString src = QStringLiteral("%1.%2").arg(state.logFilePath).arg(i);
        const QString dst = QStringLiteral("%1.%2").arg(state.logFilePath).arg(i + 1);
        if (QFile::exists(src))
            QFile::rename(src, dst);
    }
    const QString firstBackup = QStringLiteral("%1.1").arg(state.logFilePath);
    QFile::rename(state.logFilePath, firstBackup);
    if (QFile::exists(firstBackup))
        enforceOwnerOnlyFile(firstBackup);
}

void writeBatchLocked(LoggerState &state, const QByteArray &payload) {
    if (!state.configured || state.logFilePath.isEmpty() || payload.isEmpty())
        return;
    rotateLogsLocked(state);
    QFile file(state.logFilePath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        enforceOwnerOnlyFile(state.logFilePath);
        file.write(payload);
        file.flush();
    }
}

void writerLoop(LoggerState *state) {
    for (;;) {
        QByteArray batch;
        std::uint64_t batchSeq = 0;
        bool shouldExit = false;
        {
            std::unique_lock<std::mutex> lock(state->queueMutex);
            state->queueCv.wait_for(lock, std::chrono::milliseconds(kFlushIntervalMs), [&] {
                return state->stopping || !state->queue.empty();
            });
            if (!state->queue.empty()) {
                batch.reserve(int(qMin<std::size_t>(state->queuedBytes, 256 * 1024)));
                while (!state->queue.empty()) {
                    batch.append(state->queue.front().line);
                    state->queuedBytes -= std::size_t(state->queue.front().line.size());
                    state->queue.pop_front();
                }
                batchSeq = state->submittedSeq;
            }
            shouldExit = state->stopping && state->queue.empty();
        }
        if (!batch.isEmpty()) {
            QMutexLocker fileLock(&loggerMutex());
            writeBatchLocked(*state, batch);
            {
                std::lock_guard<std::mutex> lock(state->queueMutex);
                if (batchSeq > state->flushedSeq)
                    state->flushedSeq = batchSeq;
            }
            state->flushCv.notify_all();
        } else if (shouldExit) {
            state->flushCv.notify_all();
            break;
        }
    }
}

QByteArray formatLogLineBytes(LogLevel level, const QString &category, const QString &redactedMessage) {
    QString line = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)
        + QStringLiteral(" [") + logLevelKey(level) + QStringLiteral("]")
        + QStringLiteral(" [tid=") + currentThreadIdHex() + QStringLiteral("]");
    if (!category.isEmpty())
        line += QStringLiteral(" [") + category + QStringLiteral("]");
    line += QLatin1Char(' ') + redactedMessage + QLatin1Char('\n');
    return line.toUtf8();
}

void enqueueLogLine(LogLevel level, const QString &category, const QString &sanitized, bool syncFlush) {
    auto &state = loggerState();
    const QByteArray bytes = formatLogLineBytes(level, category, sanitized);
    std::uint64_t mySeq = 0;
    bool writerRunning = false;
    {
        std::lock_guard<std::mutex> lock(state.queueMutex);
        writerRunning = state.writerThread.joinable();
        if (!writerRunning) {
            // Fallback synchronous write when logger thread is stopped.
            QMutexLocker fileLock(&loggerMutex());
            writeBatchLocked(state, bytes);
            return;
        }
        if (state.queue.size() >= kMaxPendingLogEntries) {
            state.queuedBytes -= std::size_t(state.queue.front().line.size());
            state.queue.pop_front();
        }
        PendingLogEntry entry;
        entry.level = level;
        entry.line = bytes;
        state.queuedBytes += std::size_t(entry.line.size());
        state.queue.push_back(std::move(entry));
        mySeq = ++state.submittedSeq;
        if (syncFlush || state.queuedBytes >= kFlushBatchBytes)
            state.queueCv.notify_one();
    }
    if (syncFlush && writerRunning) {
        std::unique_lock<std::mutex> lock(state.queueMutex);
        state.flushCv.wait_for(lock, std::chrono::milliseconds(1000), [&] {
            return state.flushedSeq >= mySeq || !state.writerThread.joinable();
        });
    }
}

LogLevel mapQtMsgType(QtMsgType type) {
    switch (type) {
    case QtDebugMsg:
        return LogLevel::Debug;
    case QtInfoMsg:
        return LogLevel::Info;
    case QtWarningMsg:
        return LogLevel::Warn;
    case QtCriticalMsg:
    case QtFatalMsg:
        return LogLevel::Error;
    }
    return LogLevel::Info;
}

void appQtMessageHandler(QtMsgType type, const QMessageLogContext &context, const QString &msg) {
    const LogLevel msgLevel = mapQtMsgType(type);
    const LogLevel active = logLevel();
    if (static_cast<int>(msgLevel) < static_cast<int>(active) && type != QtFatalMsg)
        return;

    const QString sanitized = redactSecrets(msg);
    const QString category = context.category ? QString::fromUtf8(context.category) : QStringLiteral("qt");
    const bool syncFlush = (type == QtFatalMsg || msgLevel == LogLevel::Error);
    enqueueLogLine(msgLevel, category, sanitized, syncFlush);
    std::fprintf(stderr, "[%s] [%s] %s\n",
                 qPrintable(logLevelKey(msgLevel)),
                 qPrintable(category),
                 qPrintable(sanitized));
    if (type == QtFatalMsg)
        std::fflush(stderr);
}

} // namespace

LogLevel parseLogLevel(const QString &value) {
    const QString norm = value.trimmed().toLower();
    if (norm == QLatin1String("debug") || norm == QLatin1String("trace"))
        return LogLevel::Debug;
    if (norm == QLatin1String("warn") || norm == QLatin1String("warning"))
        return LogLevel::Warn;
    if (norm == QLatin1String("error") || norm == QLatin1String("err") || norm == QLatin1String("fatal"))
        return LogLevel::Error;
    return LogLevel::Info;
}

QString logLevelKey(LogLevel level) {
    switch (level) {
    case LogLevel::Debug:
        return QStringLiteral("DEBUG");
    case LogLevel::Info:
        return QStringLiteral("INFO");
    case LogLevel::Warn:
        return QStringLiteral("WARN");
    case LogLevel::Error:
        return QStringLiteral("ERROR");
    }
    return QStringLiteral("INFO");
}

void setLogLevel(LogLevel level) {
    atomicLevel().store(static_cast<int>(level), std::memory_order_relaxed);
}

LogLevel logLevel() {
    return static_cast<LogLevel>(atomicLevel().load(std::memory_order_relaxed));
}

void registerRedactedSecret(const QString &secret) {
    if (secret.isEmpty())
        return;
    QMutexLocker lock(&loggerMutex());
    loggerState().secrets.insert(secret);
}

void clearRedactedSecrets() {
    QMutexLocker lock(&loggerMutex());
    loggerState().secrets.clear();
}

QString redactSecrets(const QString &text, const QStringList &extraSecrets) {
    if (text.isEmpty())
        return text;

    QString out = text;

    // 1. Registered & caller-supplied literal secrets (longest first to avoid partial leftovers).
    QStringList secrets = extraSecrets;
    {
        QMutexLocker lock(&loggerMutex());
        for (const QString &s : std::as_const(loggerState().secrets))
            secrets.append(s);
    }
    std::sort(secrets.begin(), secrets.end(), [](const QString &a, const QString &b) {
        return a.size() > b.size();
    });
    for (const QString &s : secrets) {
        if (!s.isEmpty())
            out.replace(s, QStringLiteral("[redacted]"));
    }

    // 2. PEM private keys
    static const QRegularExpression pemRe(
        QStringLiteral("-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----.*?-----END [A-Z0-9 ]*PRIVATE KEY-----"),
        QRegularExpression::DotMatchesEverythingOption);
    out.replace(pemRe, QStringLiteral("[redacted_private_key]"));

    // 3. URI embedded password: scheme://user:password@host
    static const QRegularExpression uriPwdRe(
        QStringLiteral("([a-zA-Z][a-zA-Z0-9+.-]*://[^:\\s/@]+:)([^@\\s]+)(@)"));
    out.replace(uriPwdRe, QStringLiteral("\\1[redacted]\\3"));

    // 4. Key=value or key:value credential tokens
    static const QRegularExpression kvSecretRe(
        QStringLiteral("(?i)\\b(oracle\\.jdbc\\.newPassword|newPassword|oldPassword|oldpwd|password|passwd|pwd|secret|secret_id|vaultauthsecret|vault_token|x-vault-token|api[_-]?key|token|private[_-]?key|access[_-]?key|secret[_-]?key)(\\s*[:=]\\s*)(['\"]?)[^'\"\\s;,}]+\\3"));
    out.replace(kvSecretRe, QStringLiteral("\\1\\2[redacted]"));

    // 5. Bearer / Basic auth headers
    static const QRegularExpression bearerRe(
        QStringLiteral("(?i)\\b(Bearer|Basic)\\s+[A-Za-z0-9._~+/=-]{6,}"));
    out.replace(bearerRe, QStringLiteral("\\1 [redacted]"));

    // 6. Common API key & HashiCorp Vault tokens
    static const QRegularExpression tokenPrefixRe(
        QStringLiteral("\\b(?:(?:hvs|hvb|hvr)\\.[A-Za-z0-9._-]{12,}|s\\.[A-Za-z0-9]{20,}|sk-[A-Za-z0-9_-]{12,}|gh[pousr]_[A-Za-z0-9]{16,}|AKIA[0-9A-Z]{16})\\b"));
    out.replace(tokenPrefixRe, QStringLiteral("[redacted_token]"));

    return out;
}

bool configureAppLogger(const QString &logDir, qint64 maxBytes, int maxBackups) {
    if (logDir.trimmed().isEmpty())
        return false;

    const QString envLevel = qEnvironmentVariable("QUESAIL_LOG_LEVEL");
    if (!envLevel.isEmpty())
        setLogLevel(parseLogLevel(envLevel));

    QDir dir(logDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
        return false;
    enforceOwnerOnlyDir(dir.absolutePath());

    const QString filePath = dir.filePath(QStringLiteral("quesail.log"));
    {
        QFile touch(filePath);
        if (!touch.exists()) {
            if (!touch.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                return false;
            touch.close();
        }
        enforceOwnerOnlyFile(filePath);
    }

    auto &state = loggerState();
    {
        QMutexLocker lock(&loggerMutex());
        state.logDir = dir.absolutePath();
        state.logFilePath = filePath;
        state.maxBytes = qMax<qint64>(256, maxBytes);
        state.maxBackups = qMax(1, maxBackups);
        if (!state.configured) {
            state.previousHandler = qInstallMessageHandler(appQtMessageHandler);
            state.configured = true;
        }
    }
    {
        std::lock_guard<std::mutex> qlock(state.queueMutex);
        if (!state.writerThread.joinable()) {
            state.stopping = false;
            state.writerThread = std::thread(writerLoop, &state);
        }
    }
    return true;
}

void flushAppLogger() {
    auto &state = loggerState();
    std::uint64_t targetSeq = 0;
    {
        std::lock_guard<std::mutex> lock(state.queueMutex);
        if (!state.writerThread.joinable())
            return;
        targetSeq = state.submittedSeq;
        if (state.flushedSeq >= targetSeq && state.queue.empty())
            return;
        state.queueCv.notify_one();
    }
    std::unique_lock<std::mutex> lock(state.queueMutex);
    state.flushCv.wait_for(lock, std::chrono::milliseconds(1500), [&] {
        return state.flushedSeq >= targetSeq || !state.writerThread.joinable();
    });
}

void shutdownAppLogger() {
    auto &state = loggerState();
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> qlock(state.queueMutex);
        if (state.writerThread.joinable()) {
            state.stopping = true;
            state.queueCv.notify_all();
            toJoin = std::move(state.writerThread);
        }
    }
    if (toJoin.joinable())
        toJoin.join();

    QMutexLocker lock(&loggerMutex());
    if (!state.configured)
        return;
    qInstallMessageHandler(state.previousHandler);
    state.previousHandler = nullptr;
    state.configured = false;
}

QString activeLogFilePath() {
    QMutexLocker lock(&loggerMutex());
    return loggerState().logFilePath;
}

QString readRecentAppLogText(qint64 maxBytes) {
    if (maxBytes <= 0)
        return {};
    flushAppLogger();
    QByteArray combined;
    {
        QMutexLocker lock(&loggerMutex());
        const auto &state = loggerState();
        if (state.logFilePath.isEmpty())
            return {};
        const auto readTail = [](const QString &path, qint64 limit) -> QByteArray {
            if (limit <= 0)
                return {};
            QFile file(path);
            if (!file.exists() || !file.open(QIODevice::ReadOnly))
                return {};
            const qint64 size = file.size();
            if (size <= 0)
                return {};
            if (size > limit)
                file.seek(size - limit);
            return file.read(limit);
        };
        const QByteArray current = readTail(state.logFilePath, maxBytes);
        if (current.size() < maxBytes) {
            const qint64 remaining = maxBytes - current.size();
            const QByteArray prev = readTail(state.logFilePath + QStringLiteral(".1"), remaining);
            if (!prev.isEmpty())
                combined = prev + current;
            else
                combined = current;
        } else {
            combined = current;
        }
    }
    if (combined.isEmpty())
        return {};
    return redactSecrets(QString::fromUtf8(combined));
}

bool clearAppLogFiles() {
    flushAppLogger();
    QMutexLocker lock(&loggerMutex());
    const auto &state = loggerState();
    if (state.logFilePath.isEmpty())
        return false;
    QFile file(state.logFilePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    file.close();
    enforceOwnerOnlyFile(state.logFilePath);
    for (int i = 1; i <= state.maxBackups; ++i) {
        const QString backup = state.logFilePath + QLatin1Char('.') + QString::number(i);
        if (QFile::exists(backup))
            QFile::remove(backup);
    }
    return true;
}

qint64 appLogTotalBytes() {
    flushAppLogger();
    QMutexLocker lock(&loggerMutex());
    const auto &state = loggerState();
    if (state.logFilePath.isEmpty())
        return 0;
    qint64 total = 0;
    const QFileInfo activeInfo(state.logFilePath);
    if (activeInfo.exists())
        total += activeInfo.size();
    for (int i = 1; i <= state.maxBackups; ++i) {
        const QFileInfo backupInfo(state.logFilePath + QLatin1Char('.') + QString::number(i));
        if (backupInfo.exists())
            total += backupInfo.size();
    }
    return total;
}

void logMessage(LogLevel level, const QString &category, const QString &message) {
    if (static_cast<int>(level) < static_cast<int>(logLevel()))
        return;
    const QString sanitized = redactSecrets(message);
    enqueueLogLine(level, category, sanitized, level == LogLevel::Error);
    std::fprintf(stderr, "[%s] [%s] %s\n",
                 qPrintable(logLevelKey(level)),
                 qPrintable(category),
                 qPrintable(sanitized));
}

void recordCrashBreadcrumb(const QString &tag, const QString &detail) {
    const QString timeStr = QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss.zzz"));
    QString line = timeStr + QLatin1Char(' ') + tag.trimmed();
    const QString cleanDetail = redactSecrets(detail).simplified();
    if (!cleanDetail.isEmpty())
        line += QStringLiteral(": ") + cleanDetail;
    const QByteArray bytes = line.toUtf8();
    const int len = qMin(int(bytes.size()), kCrashBreadcrumbBytes - 1);

    while (gCrashBreadcrumbWriteLock.test_and_set(std::memory_order_acquire)) {}
    const std::uint64_t idx = gCrashBreadcrumbSeq.load(std::memory_order_relaxed);
    char *slot = gCrashBreadcrumbs[idx % std::uint64_t(kCrashBreadcrumbSlots)];
    if (len > 0)
        std::memcpy(slot, bytes.constData(), static_cast<std::size_t>(len));
    slot[len] = '\0';
    gCrashBreadcrumbSeq.store(idx + 1, std::memory_order_release);
    gCrashBreadcrumbWriteLock.clear(std::memory_order_release);
}

void clearCrashBreadcrumbs() {
    while (gCrashBreadcrumbWriteLock.test_and_set(std::memory_order_acquire)) {}
    for (int i = 0; i < kCrashBreadcrumbSlots; ++i)
        gCrashBreadcrumbs[i][0] = '\0';
    gCrashBreadcrumbSeq.store(0, std::memory_order_release);
    gCrashBreadcrumbWriteLock.clear(std::memory_order_release);
}

bool installCrashHandler(const QString &logDir, const QString &appVersion) {
    if (logDir.trimmed().isEmpty())
        return false;
    QDir dir(logDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
        return false;
    enforceOwnerOnlyDir(dir.absolutePath());

    const QString reportsDir = crashReportsSubdir(dir.absolutePath());
    QDir().mkpath(reportsDir);
    enforceOwnerOnlyDir(reportsDir);
    pruneOldCrashReports(reportsDir, kMaxCrashReportsKept);

    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const qint64 pid = QCoreApplication::instance() ? QCoreApplication::applicationPid() : 0;
    const QString crashFile = QDir(reportsDir).filePath(
        QStringLiteral("crash-%1-%2.log").arg(stamp).arg(pid));
    const QString dumpFile = QDir(reportsDir).filePath(
        QStringLiteral("crash-%1-%2.dmp").arg(stamp).arg(pid));
    const QByteArray metaBytes = buildCrashMetaBlock().toUtf8();

    QMutexLocker lock(&crashMutex());
    crashDirectoryStorage() = dir.absolutePath();
    crashVersionStorage() = appVersion.trimmed().isEmpty() ? QStringLiteral("unknown") : appVersion;

    if (!gTerminateInstalled) {
        gPrevTerminateHandler = std::set_terminate(quesailTerminateHandler);
        gTerminateInstalled = true;
    }

#if defined(Q_OS_UNIX)
    const QByteArray pathBytes = QFile::encodeName(crashFile);
    if (pathBytes.size() >= kCrashPathBufSize)
        return false;
    std::memset(gCrashReportPath, 0, sizeof(gCrashReportPath));
    std::memcpy(gCrashReportPath, pathBytes.constData(), static_cast<std::size_t>(pathBytes.size()));

    const QByteArray verBytes = appVersion.toUtf8();
    const int verLen = qMin(int(verBytes.size()), kCrashMetaBufSize - 1);
    std::memset(gCrashVersionBuf, 0, sizeof(gCrashVersionBuf));
    if (verLen > 0)
        std::memcpy(gCrashVersionBuf, verBytes.constData(), static_cast<std::size_t>(verLen));

    const int metaLen = qMin(int(metaBytes.size()), kCrashPathBufSize - 1);
    std::memset(gCrashBuildMetaBuf, 0, sizeof(gCrashBuildMetaBuf));
    if (metaLen > 0)
        std::memcpy(gCrashBuildMetaBuf, metaBytes.constData(), static_cast<std::size_t>(metaLen));

    if (!gCrashHandlersInstalled) {
        struct sigaction sa;
        std::memset(&sa, 0, sizeof(sa));
        sa.sa_handler = posixCrashHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESETHAND;
        for (const int sig : {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS})
            sigaction(sig, &sa, nullptr);
        gCrashHandlersInstalled = true;
    }
    return true;
#elif defined(Q_OS_WIN)
    const std::wstring wpath = QDir::toNativeSeparators(crashFile).toStdWString();
    const std::wstring wdump = QDir::toNativeSeparators(dumpFile).toStdWString();
    if (wpath.size() >= std::size(gWinCrashReportPath) || wdump.size() >= std::size(gWinMiniDumpPath))
        return false;
    std::memset(gWinCrashReportPath, 0, sizeof(gWinCrashReportPath));
    std::memcpy(gWinCrashReportPath, wpath.data(), wpath.size() * sizeof(wchar_t));
    std::memset(gWinMiniDumpPath, 0, sizeof(gWinMiniDumpPath));
    std::memcpy(gWinMiniDumpPath, wdump.data(), wdump.size() * sizeof(wchar_t));

    const QByteArray verBytes = appVersion.toUtf8();
    const int verLen = qMin(int(verBytes.size()), int(sizeof(gWinCrashVersionBuf)) - 1);
    std::memset(gWinCrashVersionBuf, 0, sizeof(gWinCrashVersionBuf));
    if (verLen > 0)
        std::memcpy(gWinCrashVersionBuf, verBytes.constData(), static_cast<std::size_t>(verLen));

    const QByteArray metaCrlf = buildCrashMetaBlock().replace(QStringLiteral("\n"), QStringLiteral("\r\n")).toUtf8();
    const int metaLen = qMin(int(metaCrlf.size()), int(sizeof(gWinBuildMetaBuf)) - 1);
    std::memset(gWinBuildMetaBuf, 0, sizeof(gWinBuildMetaBuf));
    if (metaLen > 0)
        std::memcpy(gWinBuildMetaBuf, metaCrlf.constData(), static_cast<std::size_t>(metaLen));

    gPrevWinFilter = ::SetUnhandledExceptionFilter(winUnhandledExceptionFilter);
    return true;
#else
    Q_UNUSED(dumpFile);
    Q_UNUSED(appVersion);
    return false;
#endif
}

bool installGracefulShutdownSignals(void (*onSignal)(int)) {
    gGracefulSignalCallback = onSignal;
#if defined(Q_OS_UNIX)
    if (!gGracefulSignalsInstalled) {
        struct sigaction sa;
        std::memset(&sa, 0, sizeof(sa));
        sa.sa_handler = posixGracefulSignalHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESETHAND;
        sigaction(SIGTERM, &sa, nullptr);
        sigaction(SIGINT, &sa, nullptr);
        gGracefulSignalsInstalled = true;
    }
    return true;
#else
    return false;
#endif
}

QString crashReportDirectory() {
    QMutexLocker lock(&crashMutex());
    const QString base = crashDirectoryStorage();
    return base.isEmpty() ? QString() : crashReportsSubdir(base);
}

QVector<CrashReportEntry> listCrashReports(const QString &logDir, int maxCount) {
    QVector<CrashReportEntry> result;
    if (logDir.trimmed().isEmpty() || maxCount <= 0)
        return result;
    const QStringList candidates{crashReportsSubdir(logDir), logDir};
    QSet<QString> seen;
    for (const QString &dirPath : candidates) {
        QDir dir(dirPath);
        if (!dir.exists())
            continue;
        const QStringList filters = dirPath == logDir
            ? QStringList{QStringLiteral("crash-report.log")}
            : QStringList{QStringLiteral("crash-*.log"), QStringLiteral("crash-*.dmp")};
        const QFileInfoList list = dir.entryInfoList(filters, QDir::Files, QDir::Time);
        for (const QFileInfo &fi : list) {
            const QString abs = fi.absoluteFilePath();
            if (seen.contains(abs))
                continue;
            seen.insert(abs);
            CrashReportEntry entry;
            entry.path = abs;
            entry.fileName = fi.fileName();
            entry.modifiedUtc = fi.lastModified().toUTC();
            entry.sizeBytes = fi.size();
            entry.isMinidump = fi.suffix().compare(QStringLiteral("dmp"), Qt::CaseInsensitive) == 0;
            result.push_back(entry);
        }
    }
    std::sort(result.begin(), result.end(), [](const CrashReportEntry &a, const CrashReportEntry &b) {
        return a.modifiedUtc > b.modifiedUtc;
    });
    if (int(result.size()) > maxCount)
        result.resize(maxCount);
    return result;
}

QString formatCrashExceptionReport(const QString &version,
                                   const QString &source,
                                   const QString &exceptionType,
                                   const QString &whatText,
                                   const QString &threadName) {
    const QString safeVer = version.trimmed().isEmpty() ? QStringLiteral("unknown") : version.trimmed();
    const QString safeSrc = source.trimmed().isEmpty() ? QStringLiteral("unknown") : source.trimmed();
    const QString safeType = exceptionType.trimmed().isEmpty() ? QStringLiteral("unknown") : exceptionType.trimmed();
    const QString safeThread = threadName.trimmed().isEmpty() ? currentThreadSummary() : threadName.trimmed();
    const QString sanitizedWhat = redactSecrets(whatText);
    return QStringLiteral(
               "\n=== Quesail Unhandled C++ Exception ===\n"
               "Version: %1\n"
               "Timestamp: %2\n"
               "Source: %3\n"
               "Thread: %4\n"
               "Exception: %5\n"
               "What: %6\n")
        .arg(safeVer,
             QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs),
             safeSrc,
             safeThread,
             safeType,
             sanitizedWhat);
}

bool recordUnhandledExceptionReport(const QString &source,
                                    const QString &exceptionType,
                                    const QString &whatText) {
    QString crashDir;
    QString version;
    {
        QMutexLocker lock(&crashMutex());
        crashDir = crashDirectoryStorage();
        version = crashVersionStorage();
    }
    if (crashDir.isEmpty())
        return false;
    const QString block = formatCrashExceptionReport(version, source, exceptionType, whatText, currentThreadSummary());
    appendCrashReportText(block, true);
    return true;
}

} // namespace quesail
