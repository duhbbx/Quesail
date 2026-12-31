// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/rpc_contract_adapters.hpp"

#include "quesail/agent_access.hpp"
#include "quesail/capability_catalog.hpp"
#include "quesail/database_types.hpp"

#include <QJsonArray>
#include <QStringList>

namespace quesail::rpc {

namespace {

constexpr int kMaxImpactNamesInRpc = 64;

QString storageBreakdownKindKey(StorageBreakdownKind kind) {
    if (kind == StorageBreakdownKind::Database)
        return QStringLiteral("database");
    if (kind == StorageBreakdownKind::Schema)
        return QStringLiteral("schema");
    if (kind == StorageBreakdownKind::Tablespace)
        return QStringLiteral("tablespace");
    if (kind == StorageBreakdownKind::Log)
        return QStringLiteral("log");
    if (kind == StorageBreakdownKind::Memory)
        return QStringLiteral("memory");
    return QStringLiteral("table");
}

StorageBreakdownKind storageBreakdownKindFromKey(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower == QLatin1String("database"))
        return StorageBreakdownKind::Database;
    if (lower == QLatin1String("schema"))
        return StorageBreakdownKind::Schema;
    if (lower == QLatin1String("tablespace"))
        return StorageBreakdownKind::Tablespace;
    if (lower == QLatin1String("log"))
        return StorageBreakdownKind::Log;
    if (lower == QLatin1String("memory"))
        return StorageBreakdownKind::Memory;
    return StorageBreakdownKind::Table;
}

DatabaseKind parseDriverKeyNormalized(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower.isEmpty())
        return DatabaseKind::Unknown;
    const DatabaseKind direct = databaseKindFromKey(lower);
    if (direct != DatabaseKind::Unknown)
        return direct;
    if (lower == QLatin1String("postgres") || lower == QLatin1String("postgresql") ||
        lower == QLatin1String("pg")) {
        return DatabaseKind::PostgreSQL;
    }
    return DatabaseKind::Unknown;
}

AgentPermission parseAgentPermissionKey(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower == QLatin1String("full_access") || lower == QLatin1String("fullaccess") ||
        lower == QLatin1String("full")) {
        return AgentPermission::FullAccess;
    }
    if (lower == QLatin1String("data_write") || lower == QLatin1String("datawrite") ||
        lower == QLatin1String("safe_write") || lower == QLatin1String("safewrite")) {
        return AgentPermission::DataWrite;
    }
    if (lower == QLatin1String("schema"))
        return AgentPermission::Schema;
    if (lower == QLatin1String("disabled"))
        return AgentPermission::Disabled;
    return AgentPermission::ReadOnly;
}

QString diagSeverityKey(ChangePlanDiagSeverity severity) {
    if (severity == ChangePlanDiagSeverity::Error)
        return QStringLiteral("error");
    if (severity == ChangePlanDiagSeverity::Warning)
        return QStringLiteral("warning");
    return QStringLiteral("info");
}

QString sensitivityKey(GovernanceSensitivity level) {
    if (level == GovernanceSensitivity::Critical)
        return QStringLiteral("critical");
    if (level == GovernanceSensitivity::High)
        return QStringLiteral("high");
    if (level == GovernanceSensitivity::Medium)
        return QStringLiteral("medium");
    if (level == GovernanceSensitivity::Low)
        return QStringLiteral("low");
    return QStringLiteral("none");
}

QVector<StorageUsageItemDto> convertItemListToDto(const QVector<StorageUsageItem> &items) {
    QVector<StorageUsageItemDto> out;
    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        out.append(toRpcDto(items.at(i)));
    }
    return out;
}

QVector<StorageUsageItem> convertItemListFromDto(const QVector<StorageUsageItemDto> &items) {
    QVector<StorageUsageItem> out;
    out.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        out.append(fromRpcDto(items.at(i)));
    }
    return out;
}

} // namespace

StorageUsageItemDto toRpcDto(const StorageUsageItem &item) {
    StorageUsageItemDto dto;
    dto.kind = storageBreakdownKindKey(item.kind);
    dto.database = item.database;
    dto.schema = item.schema;
    dto.name = item.name;
    dto.dataBytes = item.dataBytes;
    dto.indexBytes = item.indexBytes;
    dto.totalBytes = item.totalBytes;
    dto.freeBytes = item.freeBytes;
    dto.limitBytes = item.limitBytes;
    dto.estimatedRows = item.estimatedRows;
    dto.usagePercent = item.usagePercent;
    dto.detail = item.detail;
    return dto;
}

StorageUsageItem fromRpcDto(const StorageUsageItemDto &dto) {
    StorageUsageItem item;
    item.kind = storageBreakdownKindFromKey(dto.kind);
    item.database = dto.database;
    item.schema = dto.schema;
    item.name = dto.name;
    item.dataBytes = dto.dataBytes;
    item.indexBytes = dto.indexBytes;
    item.totalBytes = dto.totalBytes;
    item.freeBytes = dto.freeBytes;
    item.limitBytes = dto.limitBytes;
    item.estimatedRows = dto.estimatedRows;
    item.usagePercent = dto.usagePercent;
    item.detail = dto.detail;
    return item;
}

DatabaseStorageSnapshotResponse toRpcDto(const DatabaseStorageSnapshot &snapshot) {
    DatabaseStorageSnapshotResponse out;
    out.profileId = snapshot.profileId;
    out.profileName = snapshot.profileName;
    out.driver = databaseKindKey(snapshot.driver);
    out.databaseScope = snapshot.databaseScope;
    out.schemaScope = snapshot.schemaScope;
    out.summaryOnly = snapshot.summaryOnly;
    out.capturedAtMs = snapshot.capturedAtMs;
    out.totalBytes = snapshot.totalBytes;
    out.dataBytes = snapshot.dataBytes;
    out.indexBytes = snapshot.indexBytes;
    out.freeBytes = snapshot.freeBytes;
    out.logBytes = snapshot.logBytes;
    out.maxLimitBytes = snapshot.maxLimitBytes;
    out.maxUsagePercent = snapshot.maxUsagePercent;
    out.maxUsageLabel = snapshot.maxUsageLabel;
    out.memoryUsedBytes = snapshot.memoryUsedBytes;
    out.memoryLimitBytes = snapshot.memoryLimitBytes;
    out.memoryUsagePercent = snapshot.memoryUsagePercent;
    out.memoryLabel = snapshot.memoryLabel;
    out.previousCapturedAtMs = snapshot.previousCapturedAtMs;
    out.deltaBytes = snapshot.deltaBytes;
    out.deltaPercent = snapshot.deltaPercent;
    out.databases = convertItemListToDto(snapshot.databases);
    out.tables = convertItemListToDto(snapshot.tables);
    out.tablespaces = convertItemListToDto(snapshot.tablespaces);
    out.logs = convertItemListToDto(snapshot.logs);
    out.memoryItems = convertItemListToDto(snapshot.memoryItems);
    out.warnings = snapshot.warnings;
    out.error = snapshot.error;
    out.cancelled = snapshot.cancelled;
    out.partial = snapshot.partial;
    return out;
}

DatabaseStorageSnapshot fromRpcDto(const DatabaseStorageSnapshotResponse &dto) {
    DatabaseStorageSnapshot out;
    out.profileId = dto.profileId;
    out.profileName = dto.profileName;
    out.driver = parseDriverKeyNormalized(dto.driver);
    out.databaseScope = dto.databaseScope;
    out.schemaScope = dto.schemaScope;
    out.summaryOnly = dto.summaryOnly;
    out.capturedAtMs = dto.capturedAtMs;
    out.totalBytes = dto.totalBytes;
    out.dataBytes = dto.dataBytes;
    out.indexBytes = dto.indexBytes;
    out.freeBytes = dto.freeBytes;
    out.logBytes = dto.logBytes;
    out.maxLimitBytes = dto.maxLimitBytes;
    out.maxUsagePercent = dto.maxUsagePercent;
    out.maxUsageLabel = dto.maxUsageLabel;
    out.memoryUsedBytes = dto.memoryUsedBytes;
    out.memoryLimitBytes = dto.memoryLimitBytes;
    out.memoryUsagePercent = dto.memoryUsagePercent;
    out.memoryLabel = dto.memoryLabel;
    out.previousCapturedAtMs = dto.previousCapturedAtMs;
    out.deltaBytes = dto.deltaBytes;
    out.deltaPercent = dto.deltaPercent;
    out.databases = convertItemListFromDto(dto.databases);
    out.tables = convertItemListFromDto(dto.tables);
    out.tablespaces = convertItemListFromDto(dto.tablespaces);
    out.logs = convertItemListFromDto(dto.logs);
    out.memoryItems = convertItemListFromDto(dto.memoryItems);
    out.warnings = dto.warnings;
    out.error = dto.error;
    out.cancelled = dto.cancelled;
    out.partial = dto.partial;
    return out;
}

VerifyChangePlanResponse toRpcDto(const ChangePlan &plan) {
    VerifyChangePlanResponse out;
    out.sql = plan.sql;
    out.driver = databaseKindKey(plan.driver);
    out.statementCount = static_cast<qint32>(plan.statementCount);
    out.compilerPassed = plan.compilerPassed;
    out.semanticPassed = plan.semanticPassed;
    out.policyAllowed = plan.policyAllowed;
    out.requiresApproval = plan.requiresApproval;
    out.riskTier = capabilityRiskTierKey(plan.riskTier);
    out.verdict = changePlanVerdictKey(plan.verdict);
    out.policyReason = plan.policyReason;
    out.errorCount = static_cast<qint32>(plan.errorCount());
    out.warningCount = static_cast<qint32>(plan.warningCount());

    out.diagnostics.reserve(int(plan.diagnostics.size()));
    for (int i = 0; i < int(plan.diagnostics.size()); ++i) {
        const auto &src = plan.diagnostics.at(i);
        ChangePlanDiagnosticDto d;
        d.stage = src.stage;
        d.severity = diagSeverityKey(src.severity);
        d.statementIndex = static_cast<qint32>(src.statementIndex);
        d.byteOffset = static_cast<qint32>(src.byteOffset);
        d.message = src.message;
        out.diagnostics.append(d);
    }

    out.targetObjects = plan.targetObjects;

    out.impact.totalAffected = static_cast<qint32>(plan.impact.totalAffected());
    out.impact.foreignKeyCount = static_cast<qint32>(plan.impact.foreignKeyCount);
    out.impact.viewCount = static_cast<qint32>(plan.impact.viewCount);
    out.impact.routineCount = static_cast<qint32>(plan.impact.routineCount);
    out.impact.scriptCount = static_cast<qint32>(plan.impact.scriptCount);
    out.impact.truncated = plan.impact.truncated;

    const int affectedSize = int(plan.impact.affected.size());
    const int limit = affectedSize < kMaxImpactNamesInRpc ? affectedSize : kMaxImpactNamesInRpc;
    for (int i = 0; i < limit; ++i) {
        const auto &entry = plan.impact.affected.at(i);
        const QString name = entry.entity.name.trimmed().isEmpty()
                                 ? entry.label.trimmed()
                                 : entry.entity.name.trimmed();
        if (!name.isEmpty() && !out.impact.affectedNames.contains(name))
            out.impact.affectedNames.append(name);
    }

    out.touchesSensitiveData = plan.touchesSensitiveData;
    out.highestPiiRisk = sensitivityKey(plan.highestPiiRisk);
    out.maxTouchedTableBytes = plan.maxTouchedTableBytes;
    out.maxTouchedTableRows = plan.maxTouchedTableRows;
    out.largeTableLockRisk = plan.largeTableLockRisk;
    out.rollbackReversible = plan.rollbackReversible;
    out.rollbackSql = plan.rollbackSql;
    out.rollbackNote = plan.rollbackNote;
    return out;
}

ChangePlanRequest toDomainChangePlanRequest(const VerifyChangePlanRequest &req,
                                            const SemanticGraph *graph) {
    ChangePlanRequest out;
    out.profileId = req.profileId;
    const DatabaseKind parsedDriver = parseDriverKeyNormalized(req.driver);
    out.driver = parsedDriver == DatabaseKind::Unknown ? DatabaseKind::PostgreSQL : parsedDriver;
    out.database = req.database;
    out.schema = req.schema;
    out.sql = req.sql;
    out.permission = parseAgentPermissionKey(req.permission);
    out.isProduction = req.isProduction;
    out.requireWriteConfirmation = req.requireWriteConfirmation;
    out.semanticGraph = graph;
    return out;
}

VerifyChangePlanResponse executeVerifyChangePlanRpc(const VerifyChangePlanRequest &req,
                                                    const SemanticGraph *graph) {
    const ChangePlanRequest domainReq = toDomainChangePlanRequest(req, graph);
    const ChangePlan plan = verifyChangePlan(domainReq);
    return toRpcDto(plan);
}

QJsonObject dispatchVerifyChangePlanJsonRpc(const QJsonObject &params,
                                            const SemanticGraph *graph) {
    const VerifyChangePlanRequest req = VerifyChangePlanRequest::fromJson(params);
    return executeVerifyChangePlanRpc(req, graph).toJson();
}

RollbackPlanResponse toRpcDto(const PreChangeRollbackPlan &plan) {
    RollbackPlanResponse out;
    out.supported = plan.supported;
    out.reversible = plan.reversible;
    out.operation = plan.operation;
    out.targetTable = plan.targetTable;
    out.snapshotBackupSql = plan.snapshotBackupSql;
    out.affectedPreviewSql = plan.affectedPreviewSql;
    out.rollbackSql = plan.rollbackSql;
    out.warnings = plan.warnings;
    return out;
}

PolicyCheckResponse toRpcDto(const SqlPolicyEvaluation &eval) {
    PolicyCheckResponse out;
    out.allowed = eval.allowed;
    out.requiresRollbackPlan = eval.requiresRollbackPlan;
    out.effectiveAction = sqlPolicyActionKey(eval.effectiveAction);
    out.summary = eval.summary;
    out.violations.reserve(int(eval.violations.size()));
    for (int i = 0; i < int(eval.violations.size()); ++i) {
        const auto &v = eval.violations.at(i);
        SqlPolicyViolationDto dto;
        dto.statementIndex = static_cast<qint32>(v.statementIndex);
        dto.line = static_cast<qint32>(v.line);
        dto.ruleId = v.ruleId;
        dto.statementPreview = v.statementPreview;
        dto.reason = v.reason;
        dto.action = sqlPolicyActionKey(v.action);
        out.violations.append(dto);
    }
    return out;
}

QJsonObject dispatchRollbackPlanJsonRpc(const QJsonObject &params,
                                        DatabaseKind (*parseDriver)(const QString &),
                                        QString *errorOut) {
    const RollbackPlanRequest req = RollbackPlanRequest::fromJson(params);
    const DatabaseKind kind = parseDriver ? parseDriver(req.driver) : parseDriverKeyNormalized(req.driver);
    if (kind == DatabaseKind::Unknown) {
        if (errorOut) *errorOut = QStringLiteral("unsupported or missing driver");
        return {};
    }
    if (req.sql.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("empty sql statement");
        return {};
    }
    const PreChangeRollbackPlan plan = buildPreChangeRollbackPlan(kind, req.schema.trimmed(), req.sql);
    return toRpcDto(plan).toJson();
}

QJsonObject dispatchPolicyCheckJsonRpc(const QJsonObject &params,
                                       DatabaseKind (*parseDriver)(const QString &),
                                       QString *errorOut) {
    const PolicyCheckRequest req = PolicyCheckRequest::fromJson(params);
    const DatabaseKind kind = parseDriver ? parseDriver(req.driver) : parseDriverKeyNormalized(req.driver);
    if (kind == DatabaseKind::Unknown) {
        if (errorOut) *errorOut = QStringLiteral("unsupported or missing driver");
        return {};
    }
    if (req.sql.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("empty sql statement");
        return {};
    }
    const ConnectionEnvironment env = connectionEnvironmentFromKey(req.environment);
    SqlPolicyRuleSet ruleSet = defaultEnterpriseSqlPolicyRuleSet();
    if (params.contains(QStringLiteral("ruleSet")) && !params.value(QStringLiteral("ruleSet")).isNull()) {
        if (!params.value(QStringLiteral("ruleSet")).isObject()) {
            if (errorOut) *errorOut = QStringLiteral("ruleSet must be an object");
            return {};
        }
        const QJsonObject rsObj = params.value(QStringLiteral("ruleSet")).toObject();
        const QJsonArray rulesArr = rsObj.value(QStringLiteral("rules")).toArray();
        if (rsObj.contains(QStringLiteral("rules")) && !rsObj.value(QStringLiteral("rules")).isArray()) {
            if (errorOut) *errorOut = QStringLiteral("ruleSet.rules must be an array");
            return {};
        }
        if (!rulesArr.isEmpty()) {
            QString parseErr;
            ruleSet = parseSqlPolicyRuleSet(rsObj, &parseErr);
            if (!parseErr.isEmpty()) {
                if (errorOut) *errorOut = parseErr;
                return {};
            }
        } else if (rsObj.contains(QStringLiteral("maxWriteStatementsPerRun"))) {
            const int maxWrites = rsObj.value(QStringLiteral("maxWriteStatementsPerRun")).toInt(-1);
            if (maxWrites <= 0 || maxWrites > 10000) {
                if (errorOut) *errorOut = QStringLiteral("invalid maxWriteStatementsPerRun");
                return {};
            }
            ruleSet.maxWriteStatementsPerRun = maxWrites;
        }
    }
    const SqlPolicyEvaluation eval = evaluateSqlPolicy(kind, env, req.sql, ruleSet);
    return toRpcDto(eval).toJson();
}

} // namespace quesail::rpc
