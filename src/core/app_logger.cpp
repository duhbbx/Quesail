#include "quesail/app_logger.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QTextStream>
#include <QThread>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <typeinfo>

#if defined(Q_OS_UNIX)
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#if defined(Q_OS_MACOS) || (defined(Q_OS_LINUX) && defined(__GLIBC__))
#include <execinfo.h>
#define QUESAIL_HAS_EXECINFO 1
#else
#define QUESAIL_HAS_EXECINFO 0
#endif
#elif defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace quesail {
namespace {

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

#if defined(Q_OS_UNIX)
constexpr int kCrashPathBufSize = 1024;
constexpr int kCrashHeaderBufSize = 256;
char gCrashReportPath[kCrashPathBufSize] = {};
char gCrashVersionBuf[kCrashHeaderBufSize] = {};
bool gCrashHandlersInstalled = false;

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
    int pos = sizeof(buf);
    bool neg = value < 0;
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

void posixCrashHandler(int sig) {
    if (gCrashReportPath[0] != '\0') {
        const int fd = ::open(gCrashReportPath, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) {
            writeCStrFd(fd, "\n=== Quesail Crash Report ===\nVersion: ");
            writeCStrFd(fd, gCrashVersionBuf[0] != '\0' ? gCrashVersionBuf : "unknown");
            writeCStrFd(fd, "\nSignal: ");
            writeIntFd(fd, sig);
            writeCStrFd(fd, "\n");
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
#elif defined(Q_OS_WIN)
wchar_t gWinCrashReportPath[1024] = {};
char gWinCrashVersionBuf[256] = {};
LPTOP_LEVEL_EXCEPTION_FILTER gPrevWinFilter = nullptr;

LONG WINAPI winUnhandledExceptionFilter(EXCEPTION_POINTERS *info) {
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
            if (n > 0) {
                DWORD written = 0;
                ::WriteFile(h, msg, static_cast<DWORD>(n), &written, nullptr);
            }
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

QString currentThreadSummary() {
    if (QThread *thr = QThread::currentThread()) {
        const QString name = thr->objectName().trimmed();
        if (!name.isEmpty())
            return name;
        return QStringLiteral("0x%1").arg(reinterpret_cast<quintptr>(thr), 0, 16);
    }
    return QStringLiteral("unknown");
}

void appendCrashReportText(const QString &block, bool includeBacktrace) {
    QString crashDir;
    {
        QMutexLocker lock(&crashMutex());
        crashDir = crashDirectoryStorage();
    }
    if (crashDir.isEmpty())
        return;
    const QString crashFile = QDir(crashDir).filePath(QStringLiteral("crash-report.log"));
    QFile file(crashFile);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        enforceOwnerOnlyFile(crashFile);
        const QByteArray bytes = block.toUtf8();
        file.write(bytes);
        file.flush();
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

void appendLogLineLocked(LoggerState &state, LogLevel level, const QString &category, const QString &redactedMessage) {
    if (!state.configured || state.logFilePath.isEmpty())
        return;
    rotateLogsLocked(state);
    QFile file(state.logFilePath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        enforceOwnerOnlyFile(state.logFilePath);
        QTextStream out(&file);
        out << QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)
            << " [" << logLevelKey(level) << "]";
        if (!category.isEmpty())
            out << " [" << category << "]";
        out << " " << redactedMessage << '\n';
        out.flush();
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
    {
        QMutexLocker lock(&loggerMutex());
        appendLogLineLocked(loggerState(), msgLevel, category, sanitized);
    }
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

    // 2. URI embedded password: scheme://user:password@host
    static const QRegularExpression uriPwdRe(
        QStringLiteral("([a-zA-Z][a-zA-Z0-9+.-]*://[^:\\s/@]+:)([^@\\s]+)(@)"));
    out.replace(uriPwdRe, QStringLiteral("\\1[redacted]\\3"));

    // 3. Key=value or key:value credential tokens
    static const QRegularExpression kvSecretRe(
        QStringLiteral("(?i)\\b(oracle\\.jdbc\\.newPassword|newPassword|oldPassword|oldpwd|password|passwd|pwd|secret|secret_id|vaultauthsecret|vault_token|x-vault-token|api_key|apikey|token|private_key|access_key|secret_key)(\\s*[:=]\\s*)(['\"]?)[^'\"\\s;,}]+\\3"));
    out.replace(kvSecretRe, QStringLiteral("\\1\\2[redacted]"));

    // 4. Bearer / Basic auth headers
    static const QRegularExpression bearerRe(
        QStringLiteral("(?i)\\b(Bearer|Basic)\\s+[A-Za-z0-9._~+/=-]{6,}"));
    out.replace(bearerRe, QStringLiteral("\\1 [redacted]"));

    // 5. HashiCorp Vault tokens (hvs./hvb./hvr. and legacy s. prefixes)
    static const QRegularExpression vaultTokenRe(
        QStringLiteral("\\b(?:(?:hvs|hvb|hvr)\\.[A-Za-z0-9._-]{12,}|s\\.[A-Za-z0-9]{20,})\\b"));
    out.replace(vaultTokenRe, QStringLiteral("[redacted]"));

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

    QMutexLocker lock(&loggerMutex());
    auto &state = loggerState();
    state.logDir = dir.absolutePath();
    state.logFilePath = filePath;
    state.maxBytes = qMax<qint64>(256, maxBytes);
    state.maxBackups = qMax(1, maxBackups);
    if (!state.configured) {
        state.previousHandler = qInstallMessageHandler(appQtMessageHandler);
        state.configured = true;
    }
    return true;
}

void shutdownAppLogger() {
    QMutexLocker lock(&loggerMutex());
    auto &state = loggerState();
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
    {
        QMutexLocker lock(&loggerMutex());
        appendLogLineLocked(loggerState(), level, category, sanitized);
    }
    std::fprintf(stderr, "[%s] [%s] %s\n",
                 qPrintable(logLevelKey(level)),
                 qPrintable(category),
                 qPrintable(sanitized));
}

bool installCrashHandler(const QString &logDir, const QString &appVersion) {
    if (logDir.trimmed().isEmpty())
        return false;
    QDir dir(logDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
        return false;
    enforceOwnerOnlyDir(dir.absolutePath());

    const QString crashFile = dir.filePath(QStringLiteral("crash-report.log"));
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
    const int verLen = qMin(static_cast<int>(verBytes.size()), kCrashHeaderBufSize - 1);
    std::memset(gCrashVersionBuf, 0, sizeof(gCrashVersionBuf));
    if (verLen > 0)
        std::memcpy(gCrashVersionBuf, verBytes.constData(), static_cast<std::size_t>(verLen));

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
    if (wpath.size() >= std::size(gWinCrashReportPath))
        return false;
    std::memset(gWinCrashReportPath, 0, sizeof(gWinCrashReportPath));
    std::memcpy(gWinCrashReportPath, wpath.data(), wpath.size() * sizeof(wchar_t));

    const QByteArray verBytes = appVersion.toUtf8();
    const int verLen = qMin(static_cast<int>(verBytes.size()), static_cast<int>(sizeof(gWinCrashVersionBuf)) - 1);
    std::memset(gWinCrashVersionBuf, 0, sizeof(gWinCrashVersionBuf));
    if (verLen > 0)
        std::memcpy(gWinCrashVersionBuf, verBytes.constData(), static_cast<std::size_t>(verLen));

    gPrevWinFilter = ::SetUnhandledExceptionFilter(winUnhandledExceptionFilter);
    return true;
#else
    Q_UNUSED(appVersion);
    return false;
#endif
}

QString crashReportDirectory() {
    QMutexLocker lock(&crashMutex());
    return crashDirectoryStorage();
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
