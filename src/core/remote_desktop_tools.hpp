// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QStringList>

namespace quesail {

struct RemoteDesktopSession {
    QString host;
    int port = 3389;
    QString username;
    QString domain;
    int width = 0;
    int height = 0;
    bool fullScreen = false;
};

bool probeVncServer(const QString &host, int port, QString *bannerOut = nullptr, QString *errorOut = nullptr, int timeoutMs = 4000);
bool probeRdpServer(const QString &host, int port, QString *protocolInfoOut = nullptr, QString *errorOut = nullptr, int timeoutMs = 4000);
// Generates a standards-compliant .rdp file WITHOUT persisting passwords.
QString buildRdpFileContent(const RemoteDesktopSession &session);
QString buildRemoteDesktopLaunchCommand(bool isRdp, const RemoteDesktopSession &session, const QString &rdpFilePath = {});

} // namespace quesail
