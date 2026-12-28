// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "database_types.hpp"
#include "namespace_design.hpp"
#include "types.hpp"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class NamespaceRenameStrategy {
    Unsupported = 0,
    NativeDdl,
    LocalFileRename,
    MysqlFastMove,
    SqlServerSchemaTransfer,
    CloneVerifyDrop
};

struct NamespaceQualifierRewrite {
    QString objectKind;
    QString objectName;
    int replacements = 0;
    QString beforeSql;
    QString afterSql;
};

struct NamespaceRenamePreflight {
    bool canProceed = false;
    bool blocked = false;
    bool targetExists = false;
    bool isProtected = false;
    bool isReadOnly = false;
    bool isDefaultUserSchema = false;
    int activeSessions = 0;
    int tableCount = 0;
    int viewCount = 0;
    int routineCount = 0;
    int triggerCount = 0;
    int eventCount = 0;
    int crossDbFkCount = 0;
    QStringList warnings;
    QStringList blockers;
    QStringList schemaBoundObjects;
    QStringList previewSqls;
    QStringList grantSqls;
    QStringList revokeSqls;
    QStringList crossDbFkRepairSqls;
    QStringList postRenameHints;
    QVector<NamespaceQualifierRewrite> rewrites;
    QString error;
};

struct NamespaceRenameRequest {
    ConnectionProfile profile;
    NamespaceKind kind = NamespaceKind::Database;
    QString oldName;
    QString newName;
    NamespaceRenameStrategy strategy = NamespaceRenameStrategy::Unsupported;
    bool terminateSessions = false;
    bool rewriteReferences = true;
    bool stripDefiner = true;
    bool migrateGrants = true;
    bool dropOldAfterVerify = false;
    bool updateProfileReference = true;
    int lockWaitTimeoutSeconds = 15;
    // Runtime-only (never serialized): optional target user settings for Oracle/Dameng S4 schema clone.
    QString targetUserPassword;
    QString targetDefaultTablespace;
};

struct NamespaceRenameSqlPreview {
    bool supported = false;
    QStringList statements;
    QStringList rollbackHints;
    QString warning;
    QString error;
};

struct NamespaceRenameStepResult {
    QString stage;
    QString objectName;
    bool succeeded = false;
    bool warning = false;
    qint64 rowsVerified = 0;
    QString message;
    QString sql;
};

struct NamespaceRenameReport {
    bool succeeded = false;
    bool partial = false;
    bool cancelled = false;
    bool oldNamespaceDropped = false;
    NamespaceRenameStrategy strategyUsed = NamespaceRenameStrategy::Unsupported;
    QString oldName;
    QString newName;
    QString updatedProfileDatabase;
    int tablesVerified = 0;
    int objectsMigrated = 0;
    int referencesRewritten = 0;
    int grantsApplied = 0;
    int failedSteps = 0;
    qint64 elapsedMs = 0;
    QVector<NamespaceRenameStepResult> steps;
    QStringList rollbackSqls;
    QString failedSqlExport;
    QString summary;
};

bool isProtectedNamespaceForRename(DatabaseKind kind,
                                   NamespaceKind nsKind,
                                   const QString &name);

QVector<NamespaceRenameStrategy> supportedNamespaceRenameStrategies(
    DatabaseKind kind,
    NamespaceKind nsKind);

QString namespaceRenameStrategyLabel(NamespaceRenameStrategy strategy);
QString namespaceRenameStrategyDescription(NamespaceRenameStrategy strategy);

NamespaceRenameSqlPreview buildNativeNamespaceRenameSql(
    DatabaseKind kind,
    NamespaceKind nsKind,
    const QString &oldName,
    const QString &newName,
    bool terminateSessions = false);

QString rewriteNamespaceQualifierInSql(const QString &sql,
                                       DatabaseKind kind,
                                       const QString &oldNamespace,
                                       const QString &newNamespace,
                                       int *replacementCountOut = nullptr);

QString rewriteSqlServerCreateToAlter(const QString &ddl);

QString formatNamespaceRewriteDiff(const NamespaceQualifierRewrite &rw);

QString buildMysqlRevokeFromGrant(const QString &grantSql);

QString buildNamespaceRenameChangePlanSql(const NamespaceRenameRequest &request,
                                          const NamespaceRenamePreflight &preflight);

NamespaceRenamePreflight inspectNamespaceRenamePreflight(
    const NamespaceRenameRequest &request,
    const Cancellation &cancel);

NamespaceRenameReport executeNamespaceRename(
    const NamespaceRenameRequest &request,
    const TaskContext &task);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::NamespaceRenameStrategy)
Q_DECLARE_METATYPE(quesail::NamespaceRenamePreflight)
Q_DECLARE_METATYPE(quesail::NamespaceRenameReport)
