// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "types.hpp"
#include <QJsonArray>
namespace quesail {
// Invoked only by the database worker / explicit discovery command, never the GUI thread.
bool useSessionCredentialsOnly(ConnectionProfile&);
bool tryPrepareSilentCredentials(ConnectionProfile& profile, const QString& storePath = {});
ConnectionProfile resolveCredentials(const ConnectionProfile&);
QJsonArray localDockerContainers();
bool verifyMasterPasswordRotation(bool oldPasswordVerified,
                                  const QString& newPassword,
                                  const QString& confirmPassword,
                                  QString* errorOut = nullptr);
QString selectPlatformSecretBackend(const QString& platformName, bool hasLibSecretDbus);
bool resolveSharedServerPassfilePolicy(bool isSharedServer,
                                      bool isServerOwner,
                                      bool allowOwnerPassfile);
}
