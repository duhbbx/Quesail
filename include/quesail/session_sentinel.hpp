// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QtGlobal>

namespace quesail {

enum class PreviousExitKind {
    Clean = 0,
    NativeCrash = 1,
    SuspectedHangForceQuit = 2,
    SuspectedOomOrKill = 3,
};

struct SessionSentinelInfo {
    bool hadPreviousUncleanExit = false;
    PreviousExitKind exitKind = PreviousExitKind::Clean;
    qint64 previousPid = 0;
    QString previousVersion;
    QString previousStartUtc;
    QString previousLastHeartbeatUtc;
    qint64 previousLastRssBytes = 0;
    QString previousLastActivity;
    QString crashReportPath;
    int consecutiveQuickCrashes = 0;
    bool safeModeRecommended = false;
};

QString previousExitKindKey(PreviousExitKind kind);
QString previousExitKindDisplayName(PreviousExitKind kind);
QString sessionSentinelPath(const QString &dataDir);

SessionSentinelInfo inspectAndBeginSessionSentinel(const QString &dataDir,
                                                   const QString &appVersion,
                                                   qint64 currentPid);
void updateSessionSentinelHeartbeat(const QString &dataDir,
                                    qint64 rssBytes,
                                    const QString &lastActivity);
void markSessionSentinelHealthyUptime(const QString &dataDir);
void markSessionSentinelCleanExit(const QString &dataDir,
                                  qint64 shutdownElapsedMs = 0,
                                  const QString &summary = {});

} // namespace quesail
