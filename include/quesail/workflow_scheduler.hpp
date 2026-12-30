// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct WorkflowDefinition {
    QString id;
    QString name;
    bool paused = false;
    QString schedule;
    QString owners;
    QString description;
    QString scopeCode;
};

struct WorkflowRun {
    QString runId;
    QString workflowId;
    QString state;
    QString startTime;
    QString endTime;
    QString triggerType;
};

struct WorkflowTaskInstance {
    QString taskId;
    QString state;
    int tryNumber = 1;
    double durationSec = 0.0;
    QString hostName;
    QString startTime;
};

struct WorkflowOpResult {
    bool ok = false;
    QString message;
    QString error;
};

/**
 * Builds the normalized HTTP/HTTPS base URL for Airflow, DolphinScheduler, Temporal, or XXL-JOB.
 * Preserves an explicit scheme/port/base-path in profile.host without double-prefixing.
 */
QString buildWorkflowBaseUrl(const ConnectionProfile &profile);

// Apache Airflow REST API v1 pure parsers.
QVector<WorkflowDefinition> parseAirflowDagsJson(const QByteArray &json,
                                                 QString *errorOut = nullptr);
QVector<WorkflowRun> parseAirflowRunsJson(const QByteArray &json,
                                          QString *errorOut = nullptr);
QVector<WorkflowTaskInstance> parseAirflowTasksJson(const QByteArray &json,
                                                    QString *errorOut = nullptr);
QString parseAirflowLogResponse(const QByteArray &body,
                                QString *errorOut = nullptr);

// Apache DolphinScheduler OpenAPI pure parsers.
QStringList parseDolphinProjectsJson(const QByteArray &json,
                                     QString *errorOut = nullptr);
QVector<WorkflowDefinition> parseDolphinDefinitionsJson(const QByteArray &json,
                                                        QString *errorOut = nullptr);
QVector<WorkflowRun> parseDolphinInstancesJson(const QByteArray &json,
                                               QString *errorOut = nullptr);
QVector<WorkflowTaskInstance> parseDolphinTaskInstancesJson(const QByteArray &json,
                                                            QString *errorOut = nullptr);
QString parseDolphinLogJson(const QByteArray &json,
                            QString *errorOut = nullptr);

// Temporal HTTP API pure parsers.
QStringList parseTemporalNamespacesJson(const QByteArray &json,
                                        QString *errorOut = nullptr);
QVector<WorkflowRun> parseTemporalWorkflowsJson(const QByteArray &json,
                                                QString *errorOut = nullptr);
QVector<WorkflowTaskInstance> parseTemporalHistoryJson(const QByteArray &json,
                                                       QString *errorOut = nullptr);

// XXL-JOB Admin API pure parsers.
QStringList parseXxlJobGroupsJson(const QByteArray &json,
                                  QString *errorOut = nullptr);
QVector<WorkflowDefinition> parseXxlJobInfosJson(const QByteArray &json,
                                                 QString *errorOut = nullptr);
QVector<WorkflowRun> parseXxlJobLogsJson(const QByteArray &json,
                                         QString *errorOut = nullptr);
QString parseXxlJobLogDetailJson(const QByteArray &json,
                                 QString *errorOut = nullptr);

// Unified runtime operations (bounded 8 MB response, 15 s default timeout).
bool testWorkflowSchedulerConnection(const ConnectionProfile &profile,
                                     QString *infoOut = nullptr,
                                     QString *errorOut = nullptr,
                                     int timeoutMs = 6000);
QStringList listWorkflowScopes(const ConnectionProfile &profile,
                               QString *errorOut = nullptr);
QVector<WorkflowDefinition> listWorkflowDefinitions(const ConnectionProfile &profile,
                                                    const QString &scope = {},
                                                    QString *errorOut = nullptr);
QVector<WorkflowRun> listWorkflowRuns(const ConnectionProfile &profile,
                                      const QString &workflowId,
                                      const QString &scope = {},
                                      QString *errorOut = nullptr);
QVector<WorkflowTaskInstance> listWorkflowTasks(const ConnectionProfile &profile,
                                                const QString &workflowId,
                                                const QString &runId,
                                                const QString &scope = {},
                                                QString *errorOut = nullptr);
QString fetchWorkflowTaskLog(const ConnectionProfile &profile,
                             const QString &workflowId,
                             const QString &runId,
                             const QString &taskId,
                             int tryNumber = 1,
                             const QString &scope = {},
                             QString *errorOut = nullptr);
WorkflowOpResult triggerWorkflowRun(const ConnectionProfile &profile,
                                    const QString &workflowId,
                                    const QString &scope = {});
WorkflowOpResult setWorkflowPaused(const ConnectionProfile &profile,
                                   const QString &workflowId,
                                   bool paused,
                                   const QString &scope = {});

} // namespace quesail
