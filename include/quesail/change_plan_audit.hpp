// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "change_plan.hpp"

#include <QJsonObject>
#include <QString>
#include <QVector>

namespace quesail {

class LocalStore;

enum class ChangePlanAuditOutcome : quint8 {
    ApprovedAndExecuted = 0,
    ExecutionFailed = 1,
    RolledBack = 2,
    Rejected = 3,
    Blocked = 4,
};

QString changePlanAuditOutcomeKey(ChangePlanAuditOutcome outcome);
ChangePlanAuditOutcome changePlanAuditOutcomeFromKey(const QString &key);

struct ChangePlanAuditEntry {
    QString entryId;
    qint64 timestampMs = 0;
    QString profileId;
    QString database;
    QString schema;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString actor;
    ChangePlanVerdict verdict = ChangePlanVerdict::Blocked;
    CapabilityRiskTier riskTier = CapabilityRiskTier::ReadOnly;
    ChangePlanAuditOutcome outcome = ChangePlanAuditOutcome::ApprovedAndExecuted;
    int repairAttempts = 0;
    QString sql;
    QString rollbackSql;
    QString summary;
    QString prevHash;
    QString entryHash;

    QJsonObject toJson() const;
    static ChangePlanAuditEntry fromJson(const QJsonObject &obj);
};

QString redactChangePlanAuditSql(const QString &sql);
QString computeChangePlanAuditHash(const ChangePlanAuditEntry &entry);
bool verifyChangePlanAuditChain(const QVector<ChangePlanAuditEntry> &entries,
                                int *brokenIndexOut = nullptr);
bool appendChangePlanAuditEntry(LocalStore &store,
                                ChangePlanAuditEntry entry,
                                QString *errorOut = nullptr);
QVector<ChangePlanAuditEntry> loadChangePlanAuditEntries(LocalStore &store,
                                                         const QString &profileIdFilter = {},
                                                         int limit = 200);

} // namespace quesail
