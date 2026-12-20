// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPair>
#include <QVector>

namespace quesail {
struct MetadataObject;
struct PiiMaskingConfig;

enum class AgentPermission { Inherit = -1, Disabled, Schema, ReadOnly, DataWrite, FullAccess };
enum class AgentAccessLimit { None, Unsupported, SchemaOnly, ReadOnlyDriver, ReadOnlyConnection, Production };

struct AgentConnectionAccess {
    AgentPermission selection, requested, effective;
    AgentAccessLimit limit;
};

AgentConnectionAccess agentConnectionAccess(const QJsonObject &policy, const ConnectionProfile &profile);

bool agentIsSshDriver(DatabaseKind kind);
bool agentIsCommandDriver(DatabaseKind kind);
bool agentIsSqlDriver(DatabaseKind kind);
bool agentSupportsDriverReadOnlyFlag(DatabaseKind kind);
bool agentSupportsSchema(const ConnectionProfile &profile);
bool agentSupportsSchemaCatalog(const ConnectionProfile &profile);
bool agentSupportsQuery(const ConnectionProfile &profile);
bool agentSupportsDataWrite(const ConnectionProfile &profile);
bool agentSupportsWriteReview(const ConnectionProfile &profile);
bool agentIsProtectedConnection(const ConnectionProfile &profile, const QString &workspace);
QString agentPermissionKey(AgentPermission permission);
enum class AgentSqlWriteRisk { SafeRead, LowWrite, HighRiskWrite };

struct AgentSqlRiskAssessment {
    AgentSqlWriteRisk level = AgentSqlWriteRisk::SafeRead;
    bool requiresConfirmation = false;
    QString reason;
    QStringList riskyStatements;
};

AgentPermission agentDefaultPermission(const QJsonObject &policy);
void setAgentDefaultPermission(QJsonObject &policy, AgentPermission permission);
bool agentDefaultAllDatabases(const QJsonObject &policy);
void setAgentDefaultAllDatabases(QJsonObject &policy, bool enabled);
bool agentRequireWriteConfirmation(const QJsonObject &policy);
void setAgentRequireWriteConfirmation(QJsonObject &policy, bool enabled);
AgentSqlRiskAssessment assessAgentSqlWriteRisk(DatabaseKind driver, const QString &sql);
AgentPermission agentConnectionPermission(const QJsonObject &policy, const ConnectionProfile &profile);
AgentPermission agentPermission(const QJsonObject &policy, const ConnectionProfile &profile);
AgentPermission agentDatabasePermission(const QJsonObject &policy, const ConnectionProfile &profile, const QString &database);
bool agentAllowsRead(AgentPermission permission);
void setAgentPermission(QJsonObject &policy, const ConnectionProfile &profile, AgentPermission permission);
QString agentProfileIdentity(const ConnectionProfile &profile);
bool agentSupportsRemoteSql(DatabaseKind driver);
bool agentRemoteSqlAllowed(const QJsonObject &policy, const ConnectionProfile &profile);
void setAgentRemoteSql(QJsonObject &policy, const ConnectionProfile &profile, bool enabled);
bool agentWriteReviewAllowed(const QJsonObject &policy, const ConnectionProfile &profile);
AgentPermission agentReviewPermission(const QJsonObject &policy, const ConnectionProfile &profile, const QString &database);
constexpr int agentReviewStatementLimit(AgentPermission permission, int batchLimit) {
    return permission > AgentPermission::ReadOnly ? batchLimit : permission == AgentPermission::ReadOnly ? 1 : 0;
}
void setAgentWriteReview(QJsonObject &policy, const ConnectionProfile &profile, bool enabled);
bool agentSupportsDatabaseScopes(DatabaseKind kind);
bool agentAllowsAllDatabases(const QJsonObject &policy, const ConnectionProfile &profile);
QJsonObject agentDatabaseScopes(const QJsonObject &policy, const ConnectionProfile &profile);
void setAgentDatabaseScopes(QJsonObject &policy, const ConnectionProfile &profile, const QJsonObject &databases);
QJsonObject loadAgentPolicy(const QString &workspace);
void saveAgentPolicy(const QString &workspace, const QJsonObject &policy);

QString defaultWorkspaceDirectory();
QString agentExecutable();
QJsonObject agentClientConfig(const QString &executable, const QString &directory);
QString agentCodexConfig(const QString &executable, const QString &directory);
QJsonObject agentSkillStatus(const QString &directory);
QString installAgentSkill(const QString &directory);

struct AgentToolResult {
    QJsonObject data;
    QString code;
    QString message;
    explicit operator bool() const { return code.isEmpty(); }
    QJsonObject json() const;
};

class Database;
struct AgentReadSession {
    AgentReadSession();
    ~AgentReadSession();
    AgentReadSession(const AgentReadSession &) = delete;
    AgentReadSession &operator=(const AgentReadSession &) = delete;
    QString connection, identity, database, schema;
    std::unique_ptr<Database> handle;
};
QJsonArray agentSessionTools();
struct AgentScope {
    QString connection, database, schema;
};

QJsonArray scopedAgentToolDefinitions(const AgentScope &scope);
AgentToolResult runScopedAgentTool(const QString &workspace, const AgentScope &scope, const QString &name,
                                   QJsonObject arguments, const Cancellation &cancellation = {},
                                   AgentReadSession *session = nullptr,
                                   const ConnectionProfile *runtime = nullptr);
QJsonArray agentToolDefinitions();
bool isAgentDocumentWriteTool(const QString &name);
bool isAgentSshWriteTool(const QString &name);
bool isAgentWriteTool(const QString &name);
AgentToolResult runAgentTool(const QString &workspace, const QString &name, const QJsonObject &args,
                             const Cancellation &cancellation = {}, AgentReadSession *session = nullptr,
                             const ConnectionProfile *runtime = nullptr, const AgentScope *discoveryScope = nullptr);
QJsonObject agentMetadataObject(const MetadataObject &object, bool includeColumns);
QJsonObject agentResultData(const QueryResult &result, const PiiMaskingConfig *masking = nullptr);
bool validateAgentConnectionCredentials(const ConnectionProfile &profile, QString *errorReason = nullptr);
QJsonObject buildMcpQueryStructuredContent(const QueryResult &result,
                                             const QString &nextCursor = {},
                                             int maxPreviewRows = 500);
struct EditorAssistantContext {
    QString activeSql;
    QString selectedSql;
    QString database;
    QString schema;
    QString terminalExcerpt;
    bool truncated = false;
};
EditorAssistantContext buildBoundedEditorAssistantContext(const QString &fullSql,
                                                          const QString &selectedSql,
                                                          const QString &database,
                                                          const QString &schema,
                                                          const QString &terminalOutput = {},
                                                          int maxSqlChars = 16000,
                                                          int maxTerminalChars = 4000);

bool agentProposeActionOnly(const QJsonObject &policy);
void setAgentProposeActionOnly(QJsonObject &policy, bool enabled);
bool agentToolRequiresUserApproval(const QJsonObject &policy,
                                   const QString &toolName,
                                   DatabaseKind driver,
                                   const QString &sql = {});

enum class McpConnectionPermissionLevel { Deny = 0, ReadOnly, ReadWriteWithApproval, Full };
McpConnectionPermissionLevel resolveMcpPermissionForConnection(
    const QHash<QString, McpConnectionPermissionLevel> &perConnectionPolicy,
    const QString &profileId,
    McpConnectionPermissionLevel defaultLevel = McpConnectionPermissionLevel::ReadOnly);
QJsonObject ensureMcpToolDefinitionCompatibility(QJsonObject toolSchema,
                                                 bool readOnlyHint = true);
QJsonObject buildMcpToolStructuredEnvelope(const QString &toolName,
                                           const QJsonValue &payload,
                                           bool truncated = false);
bool isStrictlyReadOnlyMcpQueryToolCall(const QString &sql);
bool validateMcpQueryDatabaseScope(const QString &sql,
                                   const QString &allowedDatabase,
                                   QString *offendingDatabase = nullptr);
bool mcpSilentModeMustStillRequireApproval(bool silentModeEnabled,
                                           bool approvalRequiredForUnsafe,
                                           const QString &sql);
int clampMcpQueryMaxRows(int requestedRows, int defaultRows = 200, int hardMaxRows = 5000);
QString resolveMcpTargetConnectionId(const QString &requestedConnectionRef,
                                     const QVector<QPair<QString, QString>> &idAndNamePairs);
struct McpAuthReadiness {
    bool ready = false;
    QString reason;
};
McpAuthReadiness evaluateMcpConnectionAuthReadiness(DatabaseKind kind,
                                                    CredentialSource credSource,
                                                    bool hasResolvedPassword);
}
