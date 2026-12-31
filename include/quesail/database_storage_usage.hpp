// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

enum class StorageAlertSeverity {
    Normal = 0,
    Warning = 1,
    Critical = 2
};

enum class StorageBreakdownKind {
    Database = 0,
    Schema = 1,
    Table = 2,
    Tablespace = 3,
    Log = 4,
    Memory = 5
};

struct StorageUsageItem {
    StorageBreakdownKind kind = StorageBreakdownKind::Table;
    QString database;
    QString schema;
    QString name;
    qint64 dataBytes = 0;
    qint64 indexBytes = 0;
    qint64 totalBytes = 0;
    qint64 freeBytes = 0;
    qint64 limitBytes = -1; // < 0 means unknown / unlimited
    qint64 estimatedRows = -1;
    double usagePercent = -1.0; // < 0 means unavailable
    QString detail;
};

struct DatabaseStorageSnapshot {
    QString profileId;
    QString profileName;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString databaseScope;
    QString schemaScope;
    bool summaryOnly = false;
    qint64 capturedAtMs = 0;

    qint64 totalBytes = 0;
    qint64 dataBytes = 0;
    qint64 indexBytes = 0;
    qint64 freeBytes = 0;
    qint64 logBytes = 0;
    qint64 maxLimitBytes = -1;
    double maxUsagePercent = -1.0;
    QString maxUsageLabel;

    qint64 memoryUsedBytes = -1;  // < 0 means unavailable
    qint64 memoryLimitBytes = -1; // < 0 means unknown / unlimited
    double memoryUsagePercent = -1.0; // < 0 means unavailable
    QString memoryLabel;

    qint64 previousCapturedAtMs = 0;
    qint64 deltaBytes = 0;
    double deltaPercent = 0.0;

    QVector<StorageUsageItem> databases;
    QVector<StorageUsageItem> tables;
    QVector<StorageUsageItem> tablespaces;
    QVector<StorageUsageItem> logs;
    QVector<StorageUsageItem> memoryItems;

    QStringList warnings;
    QString error;
    bool cancelled = false;
    bool partial = false;
};

struct StorageAlertPolicy {
    bool enabled = true;
    bool autoProbeOnConnect = true;
    bool probeProductionConnections = false;
    int periodicProbeMinutes = 0; // 0 = off, else 30/60/120
    qint64 warnTotalGiB = 100;
    qint64 criticalTotalGiB = 300;
    int warnUsagePercent = 80;
    int criticalUsagePercent = 90;
    int warnMemoryPercent = 80;
    int criticalMemoryPercent = 90;
    qint64 spikeDeltaGiB = 20;
    int spikeDeltaPercent = 30;
    int cooldownHours = 24;
};

struct StorageAlertEvaluation {
    StorageAlertSeverity severity = StorageAlertSeverity::Normal;
    QString headline;
    QString detail;
    QString topItemName;
    qint64 topItemBytes = 0;
    QStringList reasons;
};

struct StoredStorageHistoryEntry {
    QString profileId;
    QString databaseScope;
    qint64 lastCapturedAtMs = 0;
    qint64 lastTotalBytes = 0;
    qint64 lastNotifiedAtMs = 0;
    StorageAlertSeverity lastNotifiedSeverity = StorageAlertSeverity::Normal;
    qint64 lastNotifiedBytes = 0;
    qint64 mutedUntilMs = 0;
};

QJsonObject storageAlertPolicyToJson(const StorageAlertPolicy &policy);
StorageAlertPolicy storageAlertPolicyFromJson(const QJsonObject &obj);

bool supportsDatabaseStorageUsage(DatabaseKind kind);
QString formatUsageBytes(qint64 bytes);

DatabaseStorageSnapshot collectDatabaseStorageUsage(const ConnectionProfile &profile,
                                                    const QString &databaseScope,
                                                    const QString &schemaScope,
                                                    bool summaryOnly,
                                                    const Cancellation &cancel);

QHash<QString, StoredStorageHistoryEntry> loadStorageUsageHistory(const QString &storePath);
QVector<DatabaseStorageSnapshot> loadLatestStorageSnapshots(const QString &storePath);
void recordStorageUsageSnapshot(const QString &storePath, DatabaseStorageSnapshot &snapshot);
void muteStorageAlertForProfile(const QString &storePath,
                                const QString &profileId,
                                qint64 muteUntilMs);
bool isStorageAlertMuted(const QString &storePath,
                         const QString &profileId,
                         StorageAlertSeverity severity,
                         qint64 totalBytes,
                         int cooldownHours,
                         qint64 nowMs);
void markStorageAlertNotified(const QString &storePath,
                              const QString &profileId,
                              StorageAlertSeverity severity,
                              qint64 totalBytes,
                              qint64 nowMs);

StorageAlertEvaluation evaluateStorageAlert(const DatabaseStorageSnapshot &snapshot,
                                            const StorageAlertPolicy &policy);
QString formatStorageReportMarkdown(const DatabaseStorageSnapshot &snapshot,
                                    const StorageAlertEvaluation &evaluation);

} // namespace quesail
