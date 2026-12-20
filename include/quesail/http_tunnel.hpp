// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "database.hpp"
namespace quesail {
std::unique_ptr<Database> connectHttpTunnel(const ConnectionProfile&);
QByteArray httpTunnelScript();
int effectiveHttpTunnelTimeoutMs(const ConnectionProfile&, int defaultSeconds = 300, int maxSeconds = 3600);
struct HttpTunnelModeCheck {
    bool statelessCompatible = true;
    QString warning;
};
HttpTunnelModeCheck evaluateHttpTunnelSessionMode(bool autoCommit, bool hasPersistentTransaction);
}
