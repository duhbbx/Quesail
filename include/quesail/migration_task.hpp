// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "migration_assessment.hpp"
#include "migration_engine.hpp"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class MigrationTaskStatus {
    Pending,
    Profiling,
    PreChecking,
    Running,
    Paused,
    Completed,
    CompletedWithErrors,
    Confirmed,
    Archived
};

enum class MigrationTaskStepId {
    S1_SourcePortrait,
    S2_TargetPortrait,
    S3_PreCheck,
    S4_ObjectDefinitions,
    S5_DataMigration,
    S6_PostConstraints,
    S7_PostVerify,
    S8_SummaryReport
};

struct MigrationStepState {
    MigrationTaskStepId step = MigrationTaskStepId::S1_SourcePortrait;
    QString id;   // "S1".."S8"
    QString name; // display title
    bool skippable = true;
    QString status; // "pending" / "running" / "completed" / "failed" / "skipped" / "paused"
    int completed = 0;
    int total = 0;
    int failed = 0;
    qint64 elapsedMs = 0;
};

struct MigrationTaskLogEntry {
    QString timestamp;
    QString stepId;   // "S1".."S8"
    QString level;    // "INFO" / "WARN" / "ERROR"
    QString objectName;
    QString message;
};

struct MigrationTaskRecord {
    QString taskId;
    QString title;
    QString sourceProfileId;
    QString targetProfileId;
    QString sourceDatabase;
    QString targetDatabase;
    QString sourceName;
    QString targetName;
    QStringList sourceSchemas;
    QString targetSchema;
    DatabaseKind sourceDriver = DatabaseKind::Unknown;
    DatabaseKind targetDriver = DatabaseKind::Unknown;
    MigrationTaskStatus status = MigrationTaskStatus::Pending;
    QString createdAt;
    QString updatedAt;
    QString archivedAt;
    QVector<MigrationStepState> steps;
    SourceDatabasePortrait sourcePortrait;
    TargetDatabasePortrait targetPortrait;
    QVector<PreCheckItem> preChecks;
    ColumnLengthPolicy lengthPolicy;
    MigrationExecutionOptions options;
    MigrationTaskReport report;
    QVector<MigrationTaskLogEntry> logs;
};

QString migrationTaskStatusKey(MigrationTaskStatus status);
QString migrationTaskStatusLabel(MigrationTaskStatus status);
MigrationTaskStatus migrationTaskStatusFromKey(const QString &key);
QString migrationTaskStepKey(MigrationTaskStepId step);
QVector<MigrationStepState> defaultMigrationTaskSteps();

/** Filters task log entries by step ("ALL" or "S1".."S8"), severity level ("ALL" or "INFO"/"WARN"/"ERROR"), and object substring. */
QVector<MigrationTaskLogEntry> filterMigrationLogs(const QVector<MigrationTaskLogEntry> &logs,
                                                   const QString &stepFilter = {},
                                                   const QString &levelFilter = {},
                                                   const QString &objectFilter = {});

/** Checks whether a migration task title is non-empty and unique (case-insensitive) within taskDir. */
bool isMigrationTaskTitleAvailable(const QString &taskDir, const QString &title, const QString &excludeTaskId = {});
QString generateUniqueMigrationTaskTitle(const QString &taskDir, const QString &baseTitle = QStringLiteral("迁移任务"));

/** Credential-free migration task persistence under <taskDir>/<taskId>.json using atomic QSaveFile. */
bool saveMigrationTask(const QString &taskDir, const MigrationTaskRecord &record, QString *errorOut = nullptr);
bool loadMigrationTask(const QString &taskDir, const QString &taskId, MigrationTaskRecord &out);
QVector<MigrationTaskRecord> listMigrationTasks(const QString &taskDir);
bool archiveMigrationTask(const QString &taskDir, const QString &taskId, QString *errorOut = nullptr);
bool deleteMigrationTask(const QString &taskDir, const QString &taskId);

/** Builds a safe, credential-free webhook notification JSON payload for complete/failure/pause events. */
QJsonObject buildMigrationNotificationPayload(const MigrationTaskRecord &task, const QString &eventName);

/** Sends a bounded-timeout webhook HTTP POST notification; returns true on HTTP 2xx. */
bool sendMigrationWebhookNotification(const QString &webhookUrl, const QJsonObject &payload,
                                      QString *errorOut = nullptr);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::MigrationTaskStatus)
Q_DECLARE_METATYPE(quesail::MigrationTaskStepId)
Q_DECLARE_METATYPE(quesail::MigrationStepState)
Q_DECLARE_METATYPE(quesail::MigrationTaskLogEntry)
Q_DECLARE_METATYPE(quesail::MigrationTaskRecord)
