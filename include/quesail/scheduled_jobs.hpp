// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"

namespace quesail {

enum class ScheduledJobAction { List, Read, Save, Enable, Disable, Remove, Initialize };

struct ScheduledJob {
    QString key, name, owner, database, state, nextRun;
    QString body, schedule, startAt, endAt, comment;
    QString program, programSchema, revision, stepName, scheduleName;
    bool enabled = false, preserve = true, editable = true;
    int intervalDays = 1, stepId = 0, scheduleId = 0;
    int maxInvocations = -1;
    bool once = false;
};

struct ScheduledJobRequest {
    ScheduledJobAction action = ScheduledJobAction::List;
    ScheduledJob selected;
    ScheduledJob draft;
};

struct ScheduledJobResult {
    QVector<ScheduledJob> jobs;
    QString error, initSql;
    bool truncated = false, cancelled = false, uninitialized = false;
};

bool supportsPgCron(DatabaseKind);
bool supportsScheduledJobs(DatabaseKind);
bool supportsScheduledJobToggle(DatabaseKind);
bool supportsScheduledJobInit(DatabaseKind);
bool usesOracleScheduler(DatabaseKind);
QString scheduledJobsName(DatabaseKind);
QString scheduledJobSql(DatabaseKind, const ScheduledJobRequest &);
ScheduledJobResult runScheduledJobRequest(Database &, const ConnectionProfile &,
                                          const ScheduledJobRequest &, const Cancellation &);

QString buildOracleSchedulerRunLogSql(const QString &owner,
                                      const QString &jobName = {},
                                      bool useAllViews = true);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::ScheduledJobResult)
