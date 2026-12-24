// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <memory>

namespace quesail {

struct FirebirdEmbeddedProbeResult {
    bool available = false;
    QString libraryPath;
    QString rootDir;
    bool hasEnginePlugin = false;
    QString detail;
};

FirebirdEmbeddedProbeResult probeFirebirdEmbeddedRuntime(const QString& customRootOrLib = {});
QString validateFirebirdConnectionOptions(const ConnectionProfile& profile);
QByteArray buildFirebirdEmbeddedDpb(const QString& user,
                                    const QString& charset = QStringLiteral("UTF8"),
                                    int pageSize = 0,
                                    bool forCreate = false);
void createFirebirdEmbeddedDatabaseFile(const QString& absPath,
                                        const QString& user,
                                        const QString& charset,
                                        int pageSize,
                                        const QString& customRoot,
                                        const Cancellation& cancel);
void dropFirebirdEmbeddedDatabaseFile(const QString& absPath,
                                      const QString& user,
                                      const QString& customRoot,
                                      const Cancellation& cancel);
std::unique_ptr<Database> connectFirebirdEmbedded(const ConnectionProfile& profile);

} // namespace quesail
