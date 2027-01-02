// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace quesail {

struct ProcessMemoryInfo {
    qint64 pid = 0;
    qint64 physicalBytes = 0;
    qint64 residentBytes = 0;
    qint64 virtualBytes = 0;
    qint64 heapUsedBytes = 0;
    qint64 heapAllocatedBytes = 0;
    qint64 heapFragmentationBytes = 0;
    qint64 iosurfaceBytes = 0;
    int iosurfaceRegionCount = 0;
    bool valid = false;
};

struct ProcessResourceSample {
    qint64 timestampMs = 0;
    double processCpuPercent = 0.0;
    double mainThreadCpuPercent = 0.0;
    qint64 physicalBytes = 0;
    qint64 residentBytes = 0;
    qint64 heapUsedBytes = 0;
    qint64 iosurfaceBytes = 0;
    int threadCount = 0;
    int openHandleCount = 0;
    qint64 uiLagMs = 0;
    double estimatedFps = 60.0;
};

struct JdbcMemoryPoolInfo {
    QString name;
    bool heap = true;
    qint64 usedBytes = 0;
    qint64 committedBytes = 0;
    qint64 maxBytes = -1;
};

struct JdbcGcInfo {
    QString name;
    qint64 count = 0;
    qint64 timeMs = 0;
};

struct JdbcBridgeMemorySnapshot {
    qint64 pid = 0;
    qint64 uptimeMs = 0;
    qint64 osPhysicalBytes = 0;
    qint64 osResidentBytes = 0;
    qint64 heapUsedBytes = 0;
    qint64 heapCommittedBytes = 0;
    qint64 heapMaxBytes = -1;
    qint64 nonHeapUsedBytes = 0;
    qint64 nonHeapCommittedBytes = 0;
    qint64 nonHeapMaxBytes = -1;
    int activeClients = 0;
    int activeSessions = 0;
    int threadCount = 0;
    bool sharedMode = false;
    bool running = false;
    QString javaVersion;
    QString label;
    QStringList loadedDrivers;
    QVector<JdbcMemoryPoolInfo> pools;
    QVector<JdbcGcInfo> collectors;
};

struct FoldedStackSample {
    QString stack;
    qint64 samples = 0;
};

struct HotFrameEntry {
    QString frame;
    qint64 selfSamples = 0;
    qint64 totalSamples = 0;
};

struct StackProfileResult {
    QVector<FoldedStackSample> stacks;
    QVector<HotFrameEntry> hotFrames;
    qint64 totalSamples = 0;
    int durationSeconds = 0;
    QString rawSummary;
    QString error;
};

ProcessMemoryInfo readProcessMemory(qint64 pid = 0);
void releaseUnusedProcessMemory();

ProcessResourceSample sampleProcessResource(qint64 uiLagMs = 0, double estimatedFps = 60.0);
void recordResourceSample(const ProcessResourceSample &sample);
QVector<ProcessResourceSample> recentResourceSamples(int maxSamples = 300);
void clearResourceSamples();
QString resourceTimelineJson(int maxSamples = 300);

void setJdbcSharedDirectory(const QString &directory);
QString jdbcSharedDirectory();
QVector<JdbcBridgeMemorySnapshot> inspectJdbcBridges();
bool triggerJdbcBridgeGc();

StackProfileResult parseMacOsSampleOutput(const QString &sampleText, int durationSeconds = 0);
StackProfileResult parseLinuxPerfScriptOutput(const QString &perfScriptText, int durationSeconds = 0);
StackProfileResult captureProcessCpuProfile(qint64 pid, int durationSeconds = 5);
QString formatFoldedStacks(const QVector<FoldedStackSample> &stacks);
QString buildFlameGraphHtml(const QVector<FoldedStackSample> &stacks, const QString &title);

} // namespace quesail
