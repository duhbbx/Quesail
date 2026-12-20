// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "agent_access.hpp"

namespace quesail {
QString agentDesktopServerName(const QString &workspace);
QJsonArray agentDesktopTools();
QJsonArray agentConnectionTools();
AgentPermission agentConnectionToolPermission(const QString &name);
bool validAgentConnectionArguments(const QString &name, const QJsonObject &arguments);
AgentToolResult requestAgentDesktop(const QString &workspace, const QString &name, QJsonObject arguments,
                                    const Cancellation &cancel = {});
}
