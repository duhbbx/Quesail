// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

/**
 * Enforcement action for an enterprise SQL policy rule.
 */
enum class SqlPolicyAction { Allow, Warn, RequireRollbackPlan, Block };

/**
 * Single configurable SQL policy rule with per-environment enforcement levels.
 */
struct SqlPolicyRule {
    QString id;
    QString title;
    bool enabled = true;
    SqlPolicyAction productionAction = SqlPolicyAction::Block;
    SqlPolicyAction stagingAction = SqlPolicyAction::RequireRollbackPlan;
    SqlPolicyAction devAction = SqlPolicyAction::Warn;
};

/**
 * Named collection of enterprise SQL policy rules and batch limits.
 */
struct SqlPolicyRuleSet {
    QString name;
    int maxWriteStatementsPerRun = 50;
    QVector<SqlPolicyRule> rules;
};

/**
 * Policy violation detected on a specific statement in a SQL script.
 */
struct SqlPolicyViolation {
    int statementIndex = 0;
    int line = 1;
    QString ruleId;
    QString statementPreview;
    QString reason;
    SqlPolicyAction action = SqlPolicyAction::Allow;
};

/**
 * Aggregate evaluation result across all statements in a SQL script.
 */
struct SqlPolicyEvaluation {
    bool allowed = true;
    bool requiresRollbackPlan = false;
    SqlPolicyAction effectiveAction = SqlPolicyAction::Allow;
    QVector<SqlPolicyViolation> violations;
    QString summary;
};

/**
 * Generated pre-change backup, dry-run preview, and rollback SQL plan.
 */
struct PreChangeRollbackPlan {
    bool supported = false;
    bool reversible = false;
    QString operation;
    QString targetTable;
    QString snapshotBackupSql;
    QString affectedPreviewSql;
    QString rollbackSql;
    QStringList warnings;
};

QString sqlPolicyActionKey(SqlPolicyAction action);
QString sqlPolicyActionLabel(SqlPolicyAction action);
SqlPolicyAction sqlPolicyActionFromKey(const QString &key, bool *ok = nullptr);

SqlPolicyRuleSet defaultEnterpriseSqlPolicyRuleSet();
QJsonObject serializeSqlPolicyRuleSet(const SqlPolicyRuleSet &ruleSet);
SqlPolicyRuleSet parseSqlPolicyRuleSet(const QJsonObject &obj, QString *error = nullptr);
bool loadSqlPolicyRuleSetFile(const QString &path, SqlPolicyRuleSet &out, QString *error = nullptr);
bool saveSqlPolicyRuleSetFile(const QString &path, const SqlPolicyRuleSet &rules, QString *error = nullptr);

SqlPolicyEvaluation evaluateSqlPolicy(DatabaseKind kind,
                                      ConnectionEnvironment env,
                                      const QString &sql,
                                      const SqlPolicyRuleSet &ruleSet);

PreChangeRollbackPlan buildPreChangeRollbackPlan(DatabaseKind kind,
                                                 const QString &schema,
                                                 const QString &sql);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::SqlPolicyAction)
Q_DECLARE_METATYPE(quesail::SqlPolicyEvaluation)
Q_DECLARE_METATYPE(quesail::PreChangeRollbackPlan)
