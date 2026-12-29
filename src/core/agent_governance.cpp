// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "agent_governance.hpp"

#include "quesail/agent_management.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/database.hpp"
#include "quesail/er_model.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/referential_subset.hpp"
#include "quesail/storage_waste_advisor.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>

namespace quesail {
namespace {

constexpr int maxScopeChars = 256;
constexpr int maxPreviewSqlBytes = 256 * 1024;

AgentToolResult govFail(const QString &code, const QString &message) {
    return {{}, code, message};
}

QJsonObject strProp(const QString &description, int maxLen) {
    return {
        {QStringLiteral("type"), QStringLiteral("string")},
        {QStringLiteral("description"), description},
        {QStringLiteral("maxLength"), maxLen}
    };
}

QJsonObject intProp(const QString &description, int minVal, int maxVal, int defaultVal) {
    return {
        {QStringLiteral("type"), QStringLiteral("integer")},
        {QStringLiteral("description"), description},
        {QStringLiteral("minimum"), minVal},
        {QStringLiteral("maximum"), maxVal},
        {QStringLiteral("default"), defaultVal}
    };
}

QJsonObject boolProp(const QString &description, bool defaultVal) {
    return {
        {QStringLiteral("type"), QStringLiteral("boolean")},
        {QStringLiteral("description"), description},
        {QStringLiteral("default"), defaultVal}
    };
}

QJsonObject defineTool(const QString &name,
                       const QString &description,
                       const QJsonObject &properties,
                       const QJsonArray &required,
                       bool readOnly) {
    return {
        {QStringLiteral("name"), name},
        {QStringLiteral("description"), description},
        {QStringLiteral("annotations"), QJsonObject{
            {QStringLiteral("readOnlyHint"), readOnly},
            {QStringLiteral("destructiveHint"), false},
            {QStringLiteral("openWorldHint"), true}
        }},
        {QStringLiteral("inputSchema"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"), properties},
            {QStringLiteral("required"), required},
            {QStringLiteral("additionalProperties"), false}
        }}
    };
}

bool validStr(const QJsonValue &value, int maxLen, bool optional = false) {
    if (optional && value.isUndefined())
        return true;
    return value.isString() &&
           value.toString().size() <= maxLen &&
           (optional || !value.toString().trimmed().isEmpty()) &&
           !value.toString().contains(QChar::Null);
}

bool validInt(const QJsonValue &value, int minVal, int maxVal) {
    if (value.isUndefined())
        return true;
    return value.isDouble() &&
           value.toInt(minVal - 1) >= minVal &&
           value.toInt(minVal - 1) <= maxVal &&
           value.toInt() == value.toDouble();
}

bool isProtectedWorkspaceDbPath(const QString &candidatePath, const QString &workspace) {
    if (candidatePath.trimmed().isEmpty() || workspace.trimmed().isEmpty())
        return false;
    const QFileInfo cand(candidatePath);
    const QFileInfo ws(workspace);
    const QString candAbs = cand.exists() ? cand.canonicalFilePath() : QDir::cleanPath(cand.absoluteFilePath());
    const QString wsAbs = ws.exists() ? ws.canonicalFilePath() : QDir::cleanPath(ws.absoluteFilePath());
    if (!candAbs.isEmpty() && candAbs == wsAbs)
        return true;
    const QString prevName = previousProductName().toLower() + QStringLiteral(".sqlite");
    const QString wsDir = ws.exists() ? ws.canonicalPath() : ws.absolutePath();
    const QString candDir = cand.exists() ? cand.canonicalPath() : cand.absolutePath();
    return !wsDir.isEmpty() && candDir == wsDir && cand.fileName().compare(prevName, Qt::CaseInsensitive) == 0;
}

bool checkAllowedKeys(const QJsonObject &args, const QStringList &allowed) {
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        if (!allowed.contains(it.key()))
            return false;
    }
    return true;
}

QJsonObject complianceReportToJson(const ComplianceScanReport &report, const QString &batchSql) {
    QJsonArray findingsArr;
    for (int i = 0; i < int(report.findings.size()); ++i) {
        const auto &f = report.findings.at(i);
        findingsArr.append(QJsonObject{
            {QStringLiteral("schema"), f.schema},
            {QStringLiteral("table"), f.table},
            {QStringLiteral("column"), f.column},
            {QStringLiteral("kind"), complianceFindingKindKey(f.kind)},
            {QStringLiteral("kindLabel"), complianceFindingKindLabel(f.kind)},
            {QStringLiteral("risk"), complianceRiskLevelKey(f.risk)},
            {QStringLiteral("riskLabel"), complianceRiskLevelLabel(f.risk)},
            {QStringLiteral("matchedRows"), qint64(f.matchedRows)},
            {QStringLiteral("sampledRows"), qint64(f.sampledRows)},
            {QStringLiteral("hitRate"), f.hitRate},
            {QStringLiteral("maskedSamples"), QJsonArray::fromStringList(f.maskedSamples)},
            {QStringLiteral("remediationSql"), f.remediationSql}
        });
    }
    QJsonObject out{
        {QStringLiteral("connectionLabel"), report.connectionLabel},
        {QStringLiteral("database"), report.database},
        {QStringLiteral("schema"), report.schema},
        {QStringLiteral("generatedAtIso"), report.generatedAtIso},
        {QStringLiteral("tablesScanned"), report.tablesScanned},
        {QStringLiteral("columnsScanned"), report.columnsScanned},
        {QStringLiteral("rowsSampled"), qint64(report.rowsSampled)},
        {QStringLiteral("counts"), QJsonObject{
            {QStringLiteral("critical"), report.criticalCount},
            {QStringLiteral("high"), report.highCount},
            {QStringLiteral("medium"), report.mediumCount},
            {QStringLiteral("low"), report.lowCount}
        }},
        {QStringLiteral("findings"), findingsArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(report.warnings)}
    };
    if (!batchSql.isEmpty())
        out.insert(QStringLiteral("batchRemediationSql"), batchSql);
    return out;
}

QJsonObject storageReportToJsonObj(const StorageWasteReport &report, const QString &sqlScript) {
    QJsonArray findingsArr;
    for (int i = 0; i < int(report.findings.size()); ++i) {
        const auto &f = report.findings.at(i);
        findingsArr.append(QJsonObject{
            {QStringLiteral("category"), storageWasteCategoryKey(f.category)},
            {QStringLiteral("categoryLabel"), storageWasteCategoryLabel(f.category)},
            {QStringLiteral("severity"), storageWasteSeverityKey(f.severity)},
            {QStringLiteral("severityLabel"), storageWasteSeverityLabel(f.severity)},
            {QStringLiteral("schema"), f.schema},
            {QStringLiteral("table"), f.table},
            {QStringLiteral("objectName"), f.objectName},
            {QStringLiteral("estimatedReclaimBytes"), qint64(f.estimatedReclaimBytes)},
            {QStringLiteral("estimatedReclaimFormatted"), formatStorageBytes(f.estimatedReclaimBytes)},
            {QStringLiteral("metricSummary"), f.metricSummary},
            {QStringLiteral("detail"), f.detail},
            {QStringLiteral("remediationSql"), f.remediationSql},
            {QStringLiteral("lowLockNote"), f.lowLockNote}
        });
    }
    QJsonObject out{
        {QStringLiteral("engineName"), report.engineName},
        {QStringLiteral("connectionLabel"), report.connectionLabel},
        {QStringLiteral("generatedAtIso"), report.generatedAtIso},
        {QStringLiteral("totalReclaimableBytes"), qint64(report.totalReclaimableBytes)},
        {QStringLiteral("totalReclaimableFormatted"), formatStorageBytes(report.totalReclaimableBytes)},
        {QStringLiteral("counts"), QJsonObject{
            {QStringLiteral("unusedIndexes"), report.unusedIndexCount},
            {QStringLiteral("redundantIndexes"), report.redundantIndexCount},
            {QStringLiteral("bloat"), report.bloatCount},
            {QStringLiteral("oversizedColumns"), report.oversizedColumnCount},
            {QStringLiteral("coldPartitions"), report.coldPartitionCount}
        }},
        {QStringLiteral("findings"), findingsArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(report.warnings)}
    };
    if (!sqlScript.isEmpty())
        out.insert(QStringLiteral("remediationSql"), sqlScript);
    return out;
}

QJsonObject subsetPlanToJsonObj(const SubsetPlan &plan) {
    QJsonArray entriesArr;
    for (int i = 0; i < int(plan.orderedEntries.size()); ++i) {
        const auto &e = plan.orderedEntries.at(i);
        entriesArr.append(QJsonObject{
            {QStringLiteral("schema"), e.schema},
            {QStringLiteral("table"), e.table},
            {QStringLiteral("direction"), subsetDirectionLabel(e.direction)},
            {QStringLiteral("hopDepth"), e.hopDepth},
            {QStringLiteral("estimatedOrder"), e.estimatedOrder},
            {QStringLiteral("parentRefs"), QJsonArray::fromStringList(e.parentRefs)},
            {QStringLiteral("childRefs"), QJsonArray::fromStringList(e.childRefs)},
            {QStringLiteral("enabled"), e.enabled}
        });
    }
    QJsonArray masksArr;
    for (int i = 0; i < int(plan.autoDetectedMasks.size()); ++i) {
        const auto &m = plan.autoDetectedMasks.at(i);
        masksArr.append(QJsonObject{
            {QStringLiteral("schema"), m.schema},
            {QStringLiteral("table"), m.table},
            {QStringLiteral("column"), m.column},
            {QStringLiteral("strategy"), subsetMaskStrategyKey(m.strategy)}
        });
    }
    return {
        {QStringLiteral("orderedTables"), entriesArr},
        {QStringLiteral("cyclicTables"), QJsonArray::fromStringList(plan.cyclicTables)},
        {QStringLiteral("autoDetectedMasks"), masksArr},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(plan.warnings)}
    };
}

QVector<TableDefinition> loadBoundedTables(Database &db,
                                           const ConnectionProfile &profile,
                                           const QString &schemaFilter,
                                           const Cancellation &cancel) {
    er::ImportOptions opts;
    opts.schema = schemaFilter;
    opts.includeViews = false;
    const auto reversed = er::reverse(db, profile, opts, cancel);
    QVector<TableDefinition> tables;
    const int cap = std::min(200, int(reversed.project.entities.size()));
    tables.reserve(cap);
    for (int i = 0; i < int(reversed.project.entities.size()) && int(tables.size()) < cap; ++i) {
        if (!reversed.project.entities.at(i).removed)
            tables.append(reversed.project.entities.at(i).table);
    }
    return tables;
}

} // namespace

bool isAgentGovernanceTool(const QString &name) {
    return name == QLatin1String("quesail_pii_scan") ||
           name == QLatin1String("quesail_storage_audit") ||
           name == QLatin1String("quesail_subset_plan") ||
           name == QLatin1String("quesail_subset_extract");
}

bool isAgentGovernanceWriteTool(const QString &name) {
    return name == QLatin1String("quesail_subset_extract");
}

QJsonArray agentGovernanceTools() {
    const auto connProp = strProp(QStringLiteral("Connection ID returned by quesail_connections"), maxScopeChars);
    const auto dbProp = strProp(QStringLiteral("Optional authorized database name"), maxScopeChars);
    const auto schemaProp = strProp(QStringLiteral("Optional schema filter"), maxScopeChars);
    return QJsonArray{
        defineTool(
            QStringLiteral("quesail_pii_scan"),
            QStringLiteral("Run a bounded, read-only privacy compliance scan for residual PII and secrets. All returned samples are strictly redacted."),
            {
                {QStringLiteral("connection"), connProp},
                {QStringLiteral("database"), dbProp},
                {QStringLiteral("schema"), schemaProp},
                {QStringLiteral("sampleRowsPerTable"), intProp(QStringLiteral("Rows sampled per table"), 1, 500, 50)},
                {QStringLiteral("maxTables"), intProp(QStringLiteral("Maximum tables to scan"), 1, 200, 50)},
                {QStringLiteral("scanPii"), boolProp(QStringLiteral("Detect phone, ID card, bank card, and email"), true)},
                {QStringLiteral("scanSecrets"), boolProp(QStringLiteral("Detect JWT, PEM keys, API keys, and plaintext credentials"), true)},
                {QStringLiteral("customRegex"), strProp(QStringLiteral("Optional custom regex detector"), 512)},
                {QStringLiteral("customRuleLabel"), strProp(QStringLiteral("Optional label for custom regex"), 64)},
                {QStringLiteral("includeRemediationSql"), boolProp(QStringLiteral("Include review-only masking SQL script"), true)}
            },
            {QStringLiteral("connection")},
            true),
        defineTool(
            QStringLiteral("quesail_storage_audit"),
            QStringLiteral("Run a bounded, read-only storage and index waste audit (unused/redundant indexes, bloat, oversized columns, cold partitions) with review-only SQL."),
            {
                {QStringLiteral("connection"), connProp},
                {QStringLiteral("database"), dbProp},
                {QStringLiteral("schema"), schemaProp},
                {QStringLiteral("maxTables"), intProp(QStringLiteral("Maximum tables to sample"), 1, 100, 30)},
                {QStringLiteral("sampleRowsPerTable"), intProp(QStringLiteral("Rows sampled per table"), 1, 2000, 500)},
                {QStringLiteral("coldPartitionDays"), intProp(QStringLiteral("Cold partition age threshold in days"), 1, 3650, 180)},
                {QStringLiteral("includeRemediationSql"), boolProp(QStringLiteral("Include review-only cleanup SQL script"), true)}
            },
            {QStringLiteral("connection")},
            true),
        defineTool(
            QStringLiteral("quesail_subset_plan"),
            QStringLiteral("Compute a referentially intact FK/ER extraction plan and auto-detected masking rules for a seed table without reading business rows."),
            {
                {QStringLiteral("connection"), connProp},
                {QStringLiteral("database"), dbProp},
                {QStringLiteral("seedSchema"), schemaProp},
                {QStringLiteral("seedTable"), strProp(QStringLiteral("Seed table name"), maxScopeChars)},
                {QStringLiteral("maxDepth"), intProp(QStringLiteral("Maximum FK traversal depth"), 0, 16, 4)},
                {QStringLiteral("pullParents"), boolProp(QStringLiteral("Include parent FK tables"), true)},
                {QStringLiteral("pullChildren"), boolProp(QStringLiteral("Include child FK tables"), true)}
            },
            {QStringLiteral("connection"), QStringLiteral("seedTable")},
            true),
        defineTool(
            QStringLiteral("quesail_subset_extract"),
            QStringLiteral("Extract a referentially intact, deterministically masked subset from an authorized SQL connection to a SQLite file, SQL export path, or bounded SQL preview. Never modifies the source database."),
            {
                {QStringLiteral("connection"), connProp},
                {QStringLiteral("database"), dbProp},
                {QStringLiteral("seedSchema"), schemaProp},
                {QStringLiteral("seedTable"), strProp(QStringLiteral("Seed table name"), maxScopeChars)},
                {QStringLiteral("seedWhere"), strProp(QStringLiteral("Optional SQL WHERE predicate for seed table"), 2048)},
                {QStringLiteral("maxSeedRows"), intProp(QStringLiteral("Maximum seed rows"), 1, 10000, 200)},
                {QStringLiteral("maxRowsPerTable"), intProp(QStringLiteral("Maximum rows per table"), 1, 50000, 2000)},
                {QStringLiteral("maxDepth"), intProp(QStringLiteral("Maximum FK traversal depth"), 0, 16, 4)},
                {QStringLiteral("pullParents"), boolProp(QStringLiteral("Include parent FK tables"), true)},
                {QStringLiteral("pullChildren"), boolProp(QStringLiteral("Include child FK tables"), true)},
                {QStringLiteral("deterministicSalt"), strProp(QStringLiteral("Deterministic masking salt"), 256)},
                {QStringLiteral("autoMask"), boolProp(QStringLiteral("Apply auto-detected PII masking rules"), true)},
                {QStringLiteral("targetSqlitePath"), strProp(QStringLiteral("Optional output SQLite file path"), 1024)},
                {QStringLiteral("exportSqlPath"), strProp(QStringLiteral("Optional output SQL script path"), 1024)}
            },
            {QStringLiteral("connection"), QStringLiteral("seedTable")},
            false)
    };
}

AgentToolResult runAgentGovernanceTool(const QString &workspace,
                                       const QString &name,
                                       const QJsonObject &args,
                                       const Cancellation &externalCancel,
                                       const ConnectionProfile *runtime,
                                       int timeoutSeconds) {
    if (!isAgentGovernanceTool(name))
        return govFail(QStringLiteral("UNKNOWN_TOOL"), QStringLiteral("Unknown governance tool."));

    const bool piiScan = (name == QLatin1String("quesail_pii_scan"));
    const bool storageAudit = (name == QLatin1String("quesail_storage_audit"));
    const bool subsetPlan = (name == QLatin1String("quesail_subset_plan"));
    const bool subsetExtract = (name == QLatin1String("quesail_subset_extract"));

    QStringList allowed{QStringLiteral("connection"), QStringLiteral("database")};
    if (piiScan) {
        allowed << QStringLiteral("schema") << QStringLiteral("sampleRowsPerTable") << QStringLiteral("maxTables")
                << QStringLiteral("scanPii") << QStringLiteral("scanSecrets")
                << QStringLiteral("customRegex") << QStringLiteral("customRuleLabel")
                << QStringLiteral("includeRemediationSql");
    } else if (storageAudit) {
        allowed << QStringLiteral("schema") << QStringLiteral("maxTables") << QStringLiteral("sampleRowsPerTable")
                << QStringLiteral("coldPartitionDays") << QStringLiteral("includeRemediationSql");
    } else if (subsetPlan) {
        allowed << QStringLiteral("seedSchema") << QStringLiteral("seedTable")
                << QStringLiteral("maxDepth") << QStringLiteral("pullParents") << QStringLiteral("pullChildren");
    } else if (subsetExtract) {
        allowed << QStringLiteral("seedSchema") << QStringLiteral("seedTable") << QStringLiteral("seedWhere")
                << QStringLiteral("maxSeedRows") << QStringLiteral("maxRowsPerTable") << QStringLiteral("maxDepth")
                << QStringLiteral("pullParents") << QStringLiteral("pullChildren")
                << QStringLiteral("deterministicSalt") << QStringLiteral("autoMask")
                << QStringLiteral("targetSqlitePath") << QStringLiteral("exportSqlPath");
    }

    if (!checkAllowedKeys(args, allowed) ||
        !validStr(args.value(QStringLiteral("connection")), maxScopeChars) ||
        !validStr(args.value(QStringLiteral("database")), maxScopeChars, true)) {
        return govFail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("Check required arguments and allowed keys."));
    }

    if ((piiScan || storageAudit) && !validStr(args.value(QStringLiteral("schema")), maxScopeChars, true))
        return govFail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("Invalid schema argument."));
    if (piiScan && (!validInt(args.value(QStringLiteral("sampleRowsPerTable")), 1, 500) ||
                    !validInt(args.value(QStringLiteral("maxTables")), 1, 200) ||
                    !validStr(args.value(QStringLiteral("customRegex")), 512, true) ||
                    !validStr(args.value(QStringLiteral("customRuleLabel")), 64, true))) {
        return govFail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("Invalid pii_scan parameter bounds."));
    }
    if (storageAudit && (!validInt(args.value(QStringLiteral("maxTables")), 1, 100) ||
                         !validInt(args.value(QStringLiteral("sampleRowsPerTable")), 1, 2000) ||
                         !validInt(args.value(QStringLiteral("coldPartitionDays")), 1, 3650))) {
        return govFail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("Invalid storage_audit parameter bounds."));
    }
    if ((subsetPlan || subsetExtract) &&
        (!validStr(args.value(QStringLiteral("seedTable")), maxScopeChars) ||
         !validStr(args.value(QStringLiteral("seedSchema")), maxScopeChars, true) ||
         !validInt(args.value(QStringLiteral("maxDepth")), 0, 16))) {
        return govFail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("Invalid subset seed arguments."));
    }
    if (subsetExtract &&
        (!validStr(args.value(QStringLiteral("seedWhere")), 2048, true) ||
         !validInt(args.value(QStringLiteral("maxSeedRows")), 1, 10000) ||
         !validInt(args.value(QStringLiteral("maxRowsPerTable")), 1, 50000) ||
         !validStr(args.value(QStringLiteral("deterministicSalt")), 256, true) ||
         !validStr(args.value(QStringLiteral("targetSqlitePath")), 1024, true) ||
         !validStr(args.value(QStringLiteral("exportSqlPath")), 1024, true))) {
        return govFail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("Invalid subset_extract parameter bounds."));
    }

    QJsonObject policy;
    QVector<ConnectionProfile> profiles;
    try {
        policy = loadAgentPolicy(workspace);
        if (policy.isEmpty())
            return govFail(QStringLiteral("ACCESS_DENIED"), QStringLiteral("Authorize the database connection in Quesail."));
        profiles = ProfileStore(workspace).load();
    } catch (const std::exception &) {
        return govFail(QStringLiteral("POLICY_UNAVAILABLE"), QStringLiteral("Could not load workspace AI access policy."));
    }

    const QString connId = args.value(QStringLiteral("connection")).toString();
    const auto selected = std::find_if(profiles.cbegin(), profiles.cend(), [&connId](const ConnectionProfile &p) {
        return p.id == connId;
    });
    if (selected == profiles.cend() || !agentIsSqlDriver(selected->driver) ||
        agentPermission(policy, *selected) == AgentPermission::Disabled) {
        return govFail(QStringLiteral("ACCESS_DENIED"), QStringLiteral("The workspace did not authorize this SQL connection."));
    }
    if (agentIsProtectedConnection(*selected, workspace))
        return govFail(QStringLiteral("ACCESS_DENIED"), QStringLiteral("Cannot run governance tools against the Quesail workspace database."));

    const QString database = args.value(QStringLiteral("database")).toString(selected->database);
    const AgentPermission effective = agentDatabasePermission(policy, *selected, database);
    if (effective == AgentPermission::Disabled)
        return govFail(QStringLiteral("DATABASE_OUT_OF_SCOPE"), QStringLiteral("Choose a database shared by the connection's MCP permissions."));
    const AgentPermission required = subsetPlan ? AgentPermission::Schema : AgentPermission::ReadOnly;
    if (effective < required)
        return govFail(QStringLiteral("PERMISSION_DENIED"), QStringLiteral("Higher MCP permission is required for this governance tool."));

    const bool runtimeReady = runtime && runtime->id == selected->id &&
        agentProfileIdentity(*runtime) == agentProfileIdentity(*selected);
    if (selected->ssh.enabled && !selected->ssh.jumpIds.isEmpty() && !runtimeReady)
        return govFail(QStringLiteral("SSH_RUNTIME_REQUIRED"), QStringLiteral("Open the jump-host connection in Quesail's desktop Agent first."));
    if (selected->driver != DatabaseKind::SQLite && !runtimeReady &&
        selected->credentialSource != CredentialSource::Passwordless &&
        (selected->credentialSource != CredentialSource::LocalEncrypted || !selected->savePassword)) {
        return govFail(QStringLiteral("CREDENTIALS_REQUIRED"), QStringLiteral("Save connection credentials or configure explicit passwordless access in Quesail."));
    }

    const QString targetSqlitePath = args.value(QStringLiteral("targetSqlitePath")).toString().trimmed();
    if (subsetExtract && !targetSqlitePath.isEmpty() && isProtectedWorkspaceDbPath(targetSqlitePath, workspace))
        return govFail(QStringLiteral("PROTECTED_TARGET"), QStringLiteral("Refusing to write subset output over the Quesail workspace database."));

    auto profile = runtimeReady ? *runtime : *selected;
    if (!database.isEmpty())
        profile.database = database;
    profile.readOnly = true;
    profile.advanced.connectTimeout = qMin(5, timeoutSeconds);
    profile.advanced.readTimeout = timeoutSeconds;
    profile.advanced.writeTimeout = timeoutSeconds;

    const Cancellation cancel = externalCancel ? externalCancel : cancellation();
    try {
        auto db = connectDatabase(profile);
        if (!db)
            return govFail(QStringLiteral("CONNECT_FAILED"), QStringLiteral("Could not connect to database."));

        if (piiScan) {
            ComplianceScanOptions opts;
            opts.sampleRowsPerTable = args.value(QStringLiteral("sampleRowsPerTable")).toInt(50);
            opts.maxTables = args.value(QStringLiteral("maxTables")).toInt(50);
            opts.scanPii = args.value(QStringLiteral("scanPii")).toBool(true);
            opts.scanSecrets = args.value(QStringLiteral("scanSecrets")).toBool(true);
            opts.customRegex = args.value(QStringLiteral("customRegex")).toString();
            opts.customRuleLabel = args.value(QStringLiteral("customRuleLabel")).toString();
            const ComplianceScanReport report = runPiiComplianceScan(
                *db, profile, args.value(QStringLiteral("schema")).toString().trimmed(), opts, cancel);
            if (!report.error.isEmpty())
                return govFail(QStringLiteral("SCAN_FAILED"), report.error.left(600));
            const bool includeSql = args.value(QStringLiteral("includeRemediationSql")).toBool(true);
            const QString batchSql = includeSql ? buildBatchInPlaceMaskingSql(profile.driver, report.findings) : QString();
            return {complianceReportToJson(report, batchSql), {}, {}};
        }

        if (storageAudit) {
            StorageWasteScanOptions opts;
            opts.maxTablesToSample = args.value(QStringLiteral("maxTables")).toInt(30);
            opts.sampleRowsPerTable = args.value(QStringLiteral("sampleRowsPerTable")).toInt(500);
            opts.coldPartitionDays = args.value(QStringLiteral("coldPartitionDays")).toInt(180);
            const StorageWasteReport report = runStorageWasteAnalysis(
                *db, profile, args.value(QStringLiteral("schema")).toString().trimmed(), opts, cancel);
            if (!report.error.isEmpty())
                return govFail(QStringLiteral("AUDIT_FAILED"), report.error.left(600));
            const bool includeSql = args.value(QStringLiteral("includeRemediationSql")).toBool(true);
            const QString sqlScript = includeSql ? renderStorageWasteSql(report) : QString();
            return {storageReportToJsonObj(report, sqlScript), {}, {}};
        }

        if (!er::supportsReverse(profile.driver))
            return govFail(QStringLiteral("UNSUPPORTED_DRIVER"), QStringLiteral("This driver does not support reverse-engineering table schemas."));

        SubsetExtractionConfig cfg;
        cfg.seedTable = args.value(QStringLiteral("seedTable")).toString().trimmed();
        cfg.seedSchema = args.value(QStringLiteral("seedSchema")).toString().trimmed();
        if (cfg.seedSchema.isEmpty() && profile.driver == DatabaseKind::SQLite)
            cfg.seedSchema = QStringLiteral("main");
        cfg.maxDepth = args.value(QStringLiteral("maxDepth")).toInt(4);
        cfg.pullParents = args.value(QStringLiteral("pullParents")).toBool(true);
        cfg.pullChildren = args.value(QStringLiteral("pullChildren")).toBool(true);

        const QVector<TableDefinition> tables = loadBoundedTables(*db, profile, cfg.seedSchema, cancel);

        if (subsetPlan) {
            cfg.maskRules = detectDefaultSubsetMaskRules(tables);
            const SubsetPlan plan = planReferentialSubset(tables, cfg);
            return {subsetPlanToJsonObj(plan), {}, {}};
        }

        cfg.seedWhere = args.value(QStringLiteral("seedWhere")).toString().trimmed();
        cfg.maxSeedRows = args.value(QStringLiteral("maxSeedRows")).toInt(200);
        cfg.maxRowsPerTable = args.value(QStringLiteral("maxRowsPerTable")).toInt(2000);
        cfg.deterministicSalt = args.value(QStringLiteral("deterministicSalt")).toString();
        cfg.targetSqlitePath = targetSqlitePath;
        cfg.exportSqlPath = args.value(QStringLiteral("exportSqlPath")).toString().trimmed();
        if (args.value(QStringLiteral("autoMask")).toBool(true))
            cfg.maskRules = detectDefaultSubsetMaskRules(tables);

        const SubsetExecutionReport report = runReferentialSubset(*db, profile, tables, cfg, cancel);
        if (!report.error.isEmpty())
            return govFail(QStringLiteral("EXTRACT_FAILED"), report.error.left(600));

        QJsonArray statsArr;
        for (int i = 0; i < int(report.tableStats.size()); ++i) {
            const auto &s = report.tableStats.at(i);
            statsArr.append(QJsonObject{
                {QStringLiteral("schema"), s.schema},
                {QStringLiteral("table"), s.table},
                {QStringLiteral("direction"), subsetDirectionLabel(s.direction)},
                {QStringLiteral("extractedRows"), qint64(s.extractedRows)},
                {QStringLiteral("maskedCells"), qint64(s.maskedCells)}
            });
        }
        QJsonObject out{
            {QStringLiteral("totalRowsExtracted"), qint64(report.totalRowsExtracted)},
            {QStringLiteral("maskedCells"), qint64(report.maskedCells)},
            {QStringLiteral("fkCheckPassed"), report.fkCheckPassed},
            {QStringLiteral("fkViolations"), QJsonArray::fromStringList(report.fkViolations)},
            {QStringLiteral("elapsedMs"), qint64(report.elapsedMs)},
            {QStringLiteral("tableStats"), statsArr},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(report.warnings)}
        };
        if (cfg.targetSqlitePath.isEmpty() && cfg.exportSqlPath.isEmpty() && !report.exportedSql.isEmpty()) {
            const QByteArray sqlBytes = report.exportedSql.toUtf8();
            const bool truncated = sqlBytes.size() > maxPreviewSqlBytes;
            out.insert(QStringLiteral("previewSql"), QString::fromUtf8(sqlBytes.left(maxPreviewSqlBytes)));
            out.insert(QStringLiteral("previewSqlTruncated"), truncated);
        }
        return {out, {}, {}};
    } catch (const std::exception &) {
        return govFail(QStringLiteral("DATABASE_ERROR"), QStringLiteral("Test the saved connection, local drivers, and read privileges in Quesail."));
    }
}

} // namespace quesail
