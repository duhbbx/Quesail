// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/agent_access.hpp"

namespace quesail {

bool isAgentGovernanceTool(const QString &name);
bool isAgentGovernanceWriteTool(const QString &name);
QJsonArray agentGovernanceTools();
AgentToolResult runAgentGovernanceTool(const QString &workspace,
                                       const QString &name,
                                       const QJsonObject &arguments,
                                       const Cancellation &cancel,
                                       const ConnectionProfile *runtime,
                                       int timeoutSeconds);

} // namespace quesail
