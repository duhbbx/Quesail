// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/app_lock.hpp"

#include "quesail/local_store.hpp"
#include "secret_crypto.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <cerrno>
#include <cmath>
#include <csignal>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <sys/types.h>
#include <unistd.h>
#endif

namespace quesail {
namespace {

constexpr auto kLockStateKey = "app-lock-state-v1";
constexpr auto kPbkdf2Prefix = "pbkdf2_sha256:600000:";

QByteArray deriveLegacyAppLockDigest(const QByteArray &saltBytes, const QString &passcode) {
    const QByteArray utf8 = passcode.toUtf8();
    QByteArray current = saltBytes + QByteArrayLiteral(":") + utf8;
    for (int iter = 0; iter < 10000; ++iter) {
        current = QCryptographicHash::hash(current + QByteArrayLiteral(":") + utf8,
                                           QCryptographicHash::Sha256);
    }
    return current;
}

QByteArray derivePbkdf2Digest32(const QByteArray &saltBytes, const QString &passcode) {
    const QByteArray derived = secret_crypto::archiveKey(passcode.toUtf8(), saltBytes);
    return derived.left(32);
}

} // namespace

AppLockPolicyConfig configureMasterPasscode(const QString &passcode,
                                            const AppLockPolicyConfig &base) {
    AppLockPolicyConfig cfg = base;
    cfg.idleMinutes = qBound(1, base.idleMinutes, 1440);
    if (!base.enabled || passcode.trimmed().isEmpty()) {
        cfg.enabled = false;
        cfg.lockOnColdStart = false;
        cfg.passcodeSaltHex.clear();
        cfg.passcodeHashHex.clear();
        return cfg;
    }

    const QByteArray salt = secret_crypto::randomBytes(32);
    const QByteArray digest = derivePbkdf2Digest32(salt, passcode);
    cfg.enabled = true;
    cfg.passcodeSaltHex = QString::fromLatin1(salt.toHex());
    cfg.passcodeHashHex = QLatin1String(kPbkdf2Prefix) + QString::fromLatin1(digest.toHex());
    return cfg;
}

bool verifyMasterPasscode(const AppLockPolicyConfig &config,
                          const QString &candidatePasscode) {
    if (config.passcodeSaltHex.isEmpty() || config.passcodeHashHex.isEmpty())
        return false;
    const QByteArray salt = QByteArray::fromHex(config.passcodeSaltHex.toLatin1());
    if (salt.isEmpty())
        return false;

    const QString prefix = QLatin1String(kPbkdf2Prefix);
    if (config.passcodeHashHex.startsWith(prefix)) {
        const QByteArray expected =
            QByteArray::fromHex(config.passcodeHashHex.mid(int(prefix.size())).toLatin1());
        if (expected.size() != 32)
            return false;
        const QByteArray actual = derivePbkdf2Digest32(salt, candidatePasscode);
        return secret_crypto::equalTags(actual, expected);
    }

    // Legacy 10,000-round SHA-256 hex digest compatibility.
    const QByteArray expected = QByteArray::fromHex(config.passcodeHashHex.toLatin1());
    if (expected.size() != 32)
        return false;
    const QByteArray actual = deriveLegacyAppLockDigest(salt, candidatePasscode);
    return secret_crypto::equalTags(actual, expected);
}

bool shouldTriggerAppIdleLock(const AppLockPolicyConfig &config,
                              qint64 idleSeconds,
                              bool isLockedAlready) {
    if (!config.enabled || isLockedAlready || config.passcodeHashHex.isEmpty())
        return false;
    const qint64 thresholdSeconds = qint64(qBound(1, config.idleMinutes, 1440)) * 60;
    return idleSeconds >= thresholdSeconds;
}

int AppLockThrottle::remainingWaitSeconds(qint64 nowEpochMs) const {
    if (lockedUntilEpochMs_ <= nowEpochMs)
        return 0;
    const qint64 remainingMs = lockedUntilEpochMs_ - nowEpochMs;
    return int((remainingMs + 999) / 1000);
}

int AppLockThrottle::recordFailure(qint64 nowEpochMs) {
    ++consecutiveFailures_;
    int cooldownSeconds = 0;
    if (consecutiveFailures_ == 5)
        cooldownSeconds = 5;
    else if (consecutiveFailures_ == 6)
        cooldownSeconds = 15;
    else if (consecutiveFailures_ == 7)
        cooldownSeconds = 30;
    else if (consecutiveFailures_ >= 8)
        cooldownSeconds = 60;
    if (cooldownSeconds > 0)
        lockedUntilEpochMs_ = nowEpochMs + qint64(cooldownSeconds) * 1000;
    return cooldownSeconds;
}

void AppLockThrottle::recordSuccess() {
    consecutiveFailures_ = 0;
    lockedUntilEpochMs_ = 0;
}

void writeWorkspaceAppLockState(const QString &workspace, const WorkspaceAppLockState &state) {
    if (workspace.trimmed().isEmpty())
        return;
    const QString iso = state.lockedAtIso.isEmpty()
                            ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                            : state.lockedAtIso;
    QJsonObject obj{
        {QStringLiteral("locked"), state.locked},
        {QStringLiteral("pauseMcp"), state.pauseMcp},
        {QStringLiteral("lockOnColdStart"), state.lockOnColdStart},
        {QStringLiteral("ownerPid"), state.ownerPid},
        {QStringLiteral("reason"), state.reason},
        {QStringLiteral("lockedAtUtc"), iso}
    };
    LocalStore(workspace).putDocument(QLatin1String(kLockStateKey),
                                      QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

void clearWorkspaceAppLockState(const QString &workspace) {
    if (workspace.trimmed().isEmpty() || !QFileInfo(workspace).isFile())
        return;
    QJsonObject obj{
        {QStringLiteral("locked"), false}
    };
    LocalStore(workspace).putDocument(QLatin1String(kLockStateKey),
                                      QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

WorkspaceAppLockState readWorkspaceAppLockState(const QString &workspace) {
    WorkspaceAppLockState state;
    if (workspace.trimmed().isEmpty() || !QFileInfo(workspace).isFile())
        return state;
    const auto bytes = LocalStore(workspace).document(QLatin1String(kLockStateKey));
    if (!bytes || bytes->isEmpty())
        return state;
    const QJsonDocument doc = QJsonDocument::fromJson(*bytes);
    if (!doc.isObject())
        return state;
    const QJsonObject obj = doc.object();
    state.locked = obj.value(QStringLiteral("locked")).toBool(false);
    state.pauseMcp = obj.value(QStringLiteral("pauseMcp")).toBool(true);
    state.lockOnColdStart = obj.value(QStringLiteral("lockOnColdStart")).toBool(false);
    state.ownerPid = qint64(obj.value(QStringLiteral("ownerPid")).toDouble(0));
    state.reason = obj.value(QStringLiteral("reason")).toString();
    state.lockedAtIso = obj.value(QStringLiteral("lockedAtUtc")).toString();
    return state;
}

bool isWorkspaceProcessAlive(qint64 pid) {
    if (pid <= 0)
        return false;
#ifdef Q_OS_WIN
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!handle)
        return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD exitCode = 0;
    const bool ok = GetExitCodeProcess(handle, &exitCode) != 0;
    CloseHandle(handle);
    return ok && exitCode == STILL_ACTIVE;
#else
    if (::kill(static_cast<pid_t>(pid), 0) == 0)
        return true;
    return errno == EPERM;
#endif
}

bool isWorkspaceAppLockedForAgent(const QString &workspace) {
    try {
        const WorkspaceAppLockState state = readWorkspaceAppLockState(workspace);
        if (!state.locked || !state.pauseMcp)
            return false;
        if (state.ownerPid > 0 && !isWorkspaceProcessAlive(state.ownerPid))
            return state.lockOnColdStart;
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

} // namespace quesail
