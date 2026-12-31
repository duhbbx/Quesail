// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/driver_isolation.hpp"

#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <memory>

namespace quesail {

struct DriverHostPingInfo {
    bool ok = false;
    qint64 pid = 0;
    int abiVersion = 0;
    QStringList loadedPlugins;
    QStringList availablePlugins;
    QString error;
};

// Locates the quesail-driver-host executable via QUESAIL_DRIVER_HOST_EXECUTABLE
// or standard paths relative to QCoreApplication::applicationDirPath().
QString findDriverHostExecutable();

class OutOfProcessDriverHost final : public NativeDriverIsolationHost {
public:
    explicit OutOfProcessDriverHost(QString hostExecutablePath = {},
                                      QSet<DatabaseKind> supportedKinds = {});

    QString hostId() const override;
    bool supports(DatabaseKind kind) const override;
    bool isOutOfProcess() const override;

    QString hostExecutablePath() const;
    void setPluginSearchDirectories(const QStringList &dirs);
    void setExtraEnvironment(const QMap<QString, QString> &env);
    void setRequestTimeoutMs(int timeoutMs);

    DriverHostPingInfo ping(int timeoutMs = 5000) const;

    std::unique_ptr<Database> openSession(
        const ConnectionProfile &profile,
        const std::function<std::unique_ptr<Database>()> &inProcessFactory) override;

private:
    QString hostExecutablePath_;
    QSet<DatabaseKind> supportedKinds_;
    QStringList pluginSearchDirs_;
    QMap<QString, QString> extraEnv_;
    int requestTimeoutMs_ = 30000;
};

} // namespace quesail
