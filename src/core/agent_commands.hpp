#pragma once
#include "quesail/agent_access.hpp"

namespace quesail {
bool isAgentCommandTool(const QString &name);
bool isAgentCommandWriteTool(const QString &name);
bool isReadOnlyAgentCommand(DatabaseKind kind, const QString &commandText);
bool isHighRiskAgentCommand(DatabaseKind kind, const QString &commandText);
QJsonArray agentCommandTools();
AgentToolResult runAgentCommandTool(const QString &workspace, const QString &name, const QJsonObject &arguments,
                                    const Cancellation &cancel, const ConnectionProfile *runtime, int timeoutSeconds);
} // namespace quesail
