// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QtGlobal>

namespace quesail {

/**
 * Persisted configuration controlling master password protection, auto-lock triggers,
 * biometric/system unlock availability, and MCP/AI pause behavior while locked.
 */
struct AppLockPolicyConfig {
    bool enabled = false;
    bool lockOnColdStart = false;
    bool biometricEnabled = true;
    bool lockOnSystemSleep = true;
    bool lockOnScreenLock = true;
    bool pauseMcp = true;
    int idleMinutes = 15;
    QString passcodeSaltHex;
    QString passcodeHashHex;
};

/**
 * Cross-process workspace lock state persisted in LocalStore under "app-lock-state-v1".
 */
struct WorkspaceAppLockState {
    bool locked = false;
    bool pauseMcp = true;
    bool lockOnColdStart = false;
    qint64 ownerPid = 0;
    QString reason;
    QString lockedAtIso;
};

/**
 * Derives a PBKDF2-HMAC-SHA256 (600,000 rounds) master password verifier from `passcode`.
 * If `!base.enabled` or `passcode` is blank after trimming, returns a disabled config with
 * empty salt/hash.
 */
AppLockPolicyConfig configureMasterPasscode(const QString &passcode,
                                            const AppLockPolicyConfig &base);

/**
 * Verifies `candidatePasscode` against `config` using constant-time comparison.
 * Supports both versioned `pbkdf2_sha256:600000:<hex>` hashes and legacy 10,000-round
 * SHA-256 hex digests.
 */
bool verifyMasterPasscode(const AppLockPolicyConfig &config,
                          const QString &candidatePasscode);

/**
 * Returns true if the idle timer has crossed `config.idleMinutes` and auto-lock should fire.
 */
bool shouldTriggerAppIdleLock(const AppLockPolicyConfig &config,
                              qint64 idleSeconds,
                              bool isLockedAlready);

/**
 * In-memory exponential backoff limiter protecting master password verification against
 * rapid brute-force attempts (failures 1..4: 0s, 5: 5s, 6: 15s, 7: 30s, 8+: 60s).
 */
class AppLockThrottle {
public:
    int remainingWaitSeconds(qint64 nowEpochMs) const;
    int recordFailure(qint64 nowEpochMs);
    void recordSuccess();
    int failureCount() const { return consecutiveFailures_; }

private:
    int consecutiveFailures_ = 0;
    qint64 lockedUntilEpochMs_ = 0;
};

void writeWorkspaceAppLockState(const QString &workspace, const WorkspaceAppLockState &state);
void clearWorkspaceAppLockState(const QString &workspace);
WorkspaceAppLockState readWorkspaceAppLockState(const QString &workspace);

bool isWorkspaceProcessAlive(qint64 pid);
bool isWorkspaceAppLockedForAgent(const QString &workspace);

} // namespace quesail
