#include "quesail/session_sentinel.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>

#if defined(Q_OS_UNIX)
#include <cerrno>
#include <csignal>
#elif defined(Q_OS_WIN)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace quesail {
namespace {

QMutex &sentinelMutex() {
    static QMutex mutex;
    return mutex;
}

bool isProcessAlive(qint64 pid) {
    if (pid <= 0)
        return false;
#if defined(Q_OS_UNIX)
    const int rc = ::kill(static_cast<pid_t>(pid), 0);
    return rc == 0 || errno == EPERM;
#elif defined(Q_OS_WIN)
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h)
        return false;
    DWORD exitCode = 0;
    const BOOL ok = ::GetExitCodeProcess(h, &exitCode);
    ::CloseHandle(h);
    return ok && exitCode == STILL_ACTIVE;
#else
    return false;
#endif
}

QJsonObject readJsonObjectFile(const QString &path) {
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return {};
    const QJsonDocument doc = QJsonDocument::fromJson(file.read(64 * 1024));
    return doc.isObject() ? doc.object() : QJsonObject();
}

bool writeJsonObjectFile(const QString &path, const QJsonObject &obj) {
    const QFileInfo info(path);
    QDir().mkpath(info.absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !file.commit())
        return false;
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

QString logsDirectoryFor(const QString &dataDir) {
    return QDir(dataDir).filePath(QStringLiteral("logs"));
}

} // namespace

QString previousExitKindKey(PreviousExitKind exitKind) {
    switch (exitKind) {
    case PreviousExitKind::Clean:
        return QStringLiteral("clean");
    case PreviousExitKind::NativeCrash:
        return QStringLiteral("native_crash");
    case PreviousExitKind::SuspectedHangForceQuit:
        return QStringLiteral("suspected_hang_force_quit");
    case PreviousExitKind::SuspectedOomOrKill:
        return QStringLiteral("suspected_oom_or_kill");
    }
    return QStringLiteral("clean");
}

QString previousExitKindDisplayName(PreviousExitKind exitKind) {
    switch (exitKind) {
    case PreviousExitKind::Clean:
        return quesail::trText(QStringLiteral("正常退出"));
    case PreviousExitKind::NativeCrash:
        return quesail::trText(QStringLiteral("原生崩溃"));
    case PreviousExitKind::SuspectedHangForceQuit:
        return quesail::trText(QStringLiteral("疑似卡死强退"));
    case PreviousExitKind::SuspectedOomOrKill:
        return quesail::trText(QStringLiteral("疑似内存溢出或被系统强杀"));
    }
    return quesail::trText(QStringLiteral("未知退出"));
}

QString sessionSentinelPath(const QString &dataDir) {
    return QDir(logsDirectoryFor(dataDir)).filePath(QStringLiteral("session-sentinel.json"));
}

SessionSentinelInfo inspectAndBeginSessionSentinel(const QString &dataDir,
                                                   const QString &appVersion,
                                                   qint64 currentPid) {
    SessionSentinelInfo result;
    if (dataDir.trimmed().isEmpty())
        return result;

    QMutexLocker lock(&sentinelMutex());
    const QString path = sessionSentinelPath(dataDir);
    const QString logsDir = logsDirectoryFor(dataDir);
    const QJsonObject prev = readJsonObjectFile(path);

    int prevQuickCrashes = 0;
    if (!prev.isEmpty()) {
        const bool cleanExit = prev.value(QStringLiteral("cleanExit")).toBool(true);
        const qint64 prevPid = quesail::jsonInteger(prev.value(QStringLiteral("pid")));
        const bool sameOrAlive = (prevPid > 0 && prevPid != currentPid && isProcessAlive(prevPid));
        prevQuickCrashes = int(quesail::jsonInteger(prev.value(QStringLiteral("consecutiveQuickCrashes"))));

        if (!cleanExit && !sameOrAlive) {
            result.hadPreviousUncleanExit = true;
            result.previousPid = prevPid;
            result.previousVersion = prev.value(QStringLiteral("version")).toString();
            result.previousStartUtc = prev.value(QStringLiteral("startUtc")).toString();
            result.previousLastHeartbeatUtc = prev.value(QStringLiteral("lastHeartbeatUtc")).toString();
            result.previousLastRssBytes = quesail::jsonInteger(prev.value(QStringLiteral("lastRssBytes")));
            result.previousLastActivity = prev.value(QStringLiteral("lastActivity")).toString();

            const QDateTime prevStart = QDateTime::fromString(result.previousStartUtc, Qt::ISODateWithMs).toUTC();
            const QDateTime prevBeat = QDateTime::fromString(result.previousLastHeartbeatUtc, Qt::ISODateWithMs).toUTC();
            const bool healthyUptime = prev.value(QStringLiteral("healthyUptime")).toBool(false);
            const qint64 livedMs = (prevStart.isValid() && prevBeat.isValid())
                ? prevStart.msecsTo(prevBeat)
                : 0;

            if (!healthyUptime || livedMs < 15000)
                result.consecutiveQuickCrashes = prevQuickCrashes + 1;
            else
                result.consecutiveQuickCrashes = 1;
            result.safeModeRecommended = (result.consecutiveQuickCrashes >= 2);

            const auto reports = listCrashReports(logsDir, 10);
            for (const auto &entry : reports) {
                if (!prevStart.isValid() || entry.modifiedUtc >= prevStart.addSecs(-2)) {
                    result.crashReportPath = entry.path;
                    break;
                }
            }
            if (!result.crashReportPath.isEmpty()) {
                result.exitKind = PreviousExitKind::NativeCrash;
            } else if (result.previousLastActivity.contains(QStringLiteral("hang"), Qt::CaseInsensitive) ||
                       result.previousLastActivity.contains(QStringLiteral("stall"), Qt::CaseInsensitive)) {
                result.exitKind = PreviousExitKind::SuspectedHangForceQuit;
            } else {
                result.exitKind = PreviousExitKind::SuspectedOomOrKill;
            }
            prevQuickCrashes = result.consecutiveQuickCrashes;
        } else if (cleanExit) {
            prevQuickCrashes = 0;
        }
    }

    const QString nowUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    QJsonObject next;
    next.insert(QStringLiteral("pid"), double(currentPid));
    next.insert(QStringLiteral("version"), appVersion);
    next.insert(QStringLiteral("startUtc"), nowUtc);
    next.insert(QStringLiteral("lastHeartbeatUtc"), nowUtc);
    next.insert(QStringLiteral("lastRssBytes"), double(0));
    next.insert(QStringLiteral("lastActivity"), QStringLiteral("startup"));
    next.insert(QStringLiteral("cleanExit"), false);
    next.insert(QStringLiteral("healthyUptime"), false);
    next.insert(QStringLiteral("consecutiveQuickCrashes"), prevQuickCrashes);
    if (result.hadPreviousUncleanExit) {
        next.insert(QStringLiteral("previousExitKind"), previousExitKindKey(result.exitKind));
        next.insert(QStringLiteral("previousCrashReport"), result.crashReportPath);
    }
    writeJsonObjectFile(path, next);
    return result;
}

void updateSessionSentinelHeartbeat(const QString &dataDir,
                                    qint64 rssBytes,
                                    const QString &lastActivity) {
    if (dataDir.trimmed().isEmpty())
        return;
    QMutexLocker lock(&sentinelMutex());
    const QString path = sessionSentinelPath(dataDir);
    QJsonObject obj = readJsonObjectFile(path);
    if (obj.isEmpty())
        return;
    obj.insert(QStringLiteral("lastHeartbeatUtc"),
               QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    obj.insert(QStringLiteral("lastRssBytes"), double(qMax<qint64>(0, rssBytes)));
    if (!lastActivity.trimmed().isEmpty())
        obj.insert(QStringLiteral("lastActivity"), redactSecrets(lastActivity).left(128));
    writeJsonObjectFile(path, obj);
}

void markSessionSentinelHealthyUptime(const QString &dataDir) {
    if (dataDir.trimmed().isEmpty())
        return;
    QMutexLocker lock(&sentinelMutex());
    const QString path = sessionSentinelPath(dataDir);
    QJsonObject obj = readJsonObjectFile(path);
    if (obj.isEmpty())
        return;
    obj.insert(QStringLiteral("healthyUptime"), true);
    obj.insert(QStringLiteral("consecutiveQuickCrashes"), 0);
    obj.insert(QStringLiteral("lastHeartbeatUtc"),
               QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    writeJsonObjectFile(path, obj);
}

void markSessionSentinelCleanExit(const QString &dataDir,
                                  qint64 shutdownElapsedMs,
                                  const QString &summary) {
    if (dataDir.trimmed().isEmpty())
        return;
    QMutexLocker lock(&sentinelMutex());
    const QString path = sessionSentinelPath(dataDir);
    QJsonObject obj = readJsonObjectFile(path);
    if (obj.isEmpty())
        return;
    obj.insert(QStringLiteral("cleanExit"), true);
    obj.insert(QStringLiteral("healthyUptime"), true);
    obj.insert(QStringLiteral("consecutiveQuickCrashes"), 0);
    obj.insert(QStringLiteral("exitUtc"),
               QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    obj.insert(QStringLiteral("shutdownElapsedMs"), double(qMax<qint64>(0, shutdownElapsedMs)));
    if (!summary.trimmed().isEmpty())
        obj.insert(QStringLiteral("exitSummary"), redactSecrets(summary).left(256));
    writeJsonObjectFile(path, obj);
}

} // namespace quesail
