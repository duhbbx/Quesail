// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QJsonObject>

namespace quesail {

struct ZooKeeperAcl {
    QString scheme, identity;
    int permissions = 0;
};

struct ZooKeeperCommand {
    QString operation, path, mode;
    QByteArray data;
    QVector<ZooKeeperAcl> acl;
    int version = 0;
    std::optional<qint64> creationZxid;
    bool writes = false;
    bool nullData = false;
};

bool isZooKeeperMutation(const QString& operation);
bool validZooKeeperPath(const QString& path);
ZooKeeperCommand parseZooKeeperCommand(const ConnectionProfile&, const QString& script);

QString rewriteZooKeeperConnectStringForTunnel(const QString& rawConnectString,
                                             const QString& localTunnelHost,
                                             int localTunnelPort);
struct ZooKeeperConnectionTuning {
    int connectTimeoutMs = 5000;
    int sessionTimeoutMs = 15000;
    bool lazyLoadChildren = true;
    int maxInitialChildren = 500;
};
ZooKeeperConnectionTuning normalizeZooKeeperConnectionTuning(int connectTimeoutMs,
                                                             int sessionTimeoutMs,
                                                             bool lazyLoadChildren = true);

}
