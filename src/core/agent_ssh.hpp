#pragma once
#include "quesail/agent_access.hpp"

namespace quesail {
bool isAgentSshTool(const QString &name);
bool isAgentSshWriteTool(const QString &name);
QJsonArray agentSshTools();
AgentToolResult runAgentSshTool(const QString &workspace, const QString &name, const QJsonObject &arguments,
                                const Cancellation &cancel, const ConnectionProfile *runtime, int timeoutSeconds);
} // namespace quesail
