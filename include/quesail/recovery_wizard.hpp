// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

/**
 * Supported database point-in-time and flashback recovery workflows.
 */
enum class RecoveryMode {
    OracleFlashbackTable,
    OracleFlashbackQuery,
    OracleRecycleBin,
    MysqlBinlogPitr,
    PostgresWalPitr
};

/**
 * Parameters for generating a dialect-specific recovery runbook and SQL script.
 */
struct RecoveryPlanRequest {
    DatabaseKind driver = DatabaseKind::Oracle;
    RecoveryMode mode = RecoveryMode::OracleFlashbackTable;
    QString schema;
    QString tableName;
    QString timestampIso;
    QString stopTimestampIso;
    QString scn;
    QString binlogFiles;
};

/**
 * Generated recovery runbook with preflight checks, preview queries, recovery script, and verification SQL.
 */
struct RecoveryPlan {
    bool supported = false;
    QString title;
    QString preflightSql;
    QString previewSql;
    QString recoveryScript;
    QString verificationSql;
    QStringList warnings;
    QString error;
};

QVector<RecoveryMode> supportedRecoveryModes(DatabaseKind kind);
QString recoveryModeLabel(RecoveryMode mode);
RecoveryPlan buildRecoveryPlan(const RecoveryPlanRequest &req);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::RecoveryMode)
Q_DECLARE_METATYPE(quesail::RecoveryPlan)
