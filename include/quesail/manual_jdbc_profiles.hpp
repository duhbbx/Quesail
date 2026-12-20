// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/database_types.hpp"
#include <QByteArray>
#include <QStringList>
#include <QUrl>

namespace quesail {
struct ConnectionProfile;
struct ManualJdbcProfile {
    DatabaseKind kind;
    const char *key;
    const char *name;
    const char *driverClass;
    const char *exampleUrl;
    int port;
};
const QVector<ManualJdbcProfile> &manualJdbcProfiles();
const ManualJdbcProfile *manualJdbcProfile(DatabaseKind kind);
void validateManualJdbc(const ConnectionProfile &profile);
QUrl mogDbJdbcAddress(const ConnectionProfile &profile);
QStringList parseJdbcDriverServiceManifest(const QByteArray &serviceFileBytes);
}
