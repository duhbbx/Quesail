// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class FirebirdMaintenanceMode {
    BringOnline = 1,
    ShutdownForce = 2,
    ForcedWrites = 3,
    AccessMode = 4
};

struct FirebirdEventRecord {
    QString name;
    int count = 0;
    qint64 timeMs = 0;
};

QString firebirdBackupToFile(const ConnectionProfile &profile,
                             const QString &outputFbkPath,
                             int backupOptions = 0,
                             const Cancellation &cancel = cancellation());

QString firebirdRestoreFromFile(const ConnectionProfile &profile,
                                const QString &inputFbkPath,
                                const QString &targetDatabasePath,
                                bool replaceExisting = false,
                                int pageSize = 0,
                                const Cancellation &cancel = cancellation());

QString firebirdSweepDatabase(const ConnectionProfile &profile,
                              const Cancellation &cancel = cancellation());

QString firebirdValidateDatabase(const ConnectionProfile &profile,
                                 bool checkOnly = true,
                                 const Cancellation &cancel = cancellation());

QString firebirdDatabaseStatistics(const ConnectionProfile &profile,
                                   int options = 0,
                                   const Cancellation &cancel = cancellation());

QString firebirdCreateDatabase(const ConnectionProfile &profile,
                               const QString &targetDatabasePath,
                               const QString &defaultCharset = QStringLiteral("UTF8"),
                               int pageSize = 8192,
                               const Cancellation &cancel = cancellation());

QString firebirdSetDatabaseMode(const ConnectionProfile &profile,
                                FirebirdMaintenanceMode mode,
                                bool value = true,
                                const Cancellation &cancel = cancellation());

QVector<FirebirdEventRecord> firebirdListenEvents(const ConnectionProfile &profile,
                                                  const QStringList &eventNames,
                                                  int maxEvents = 50,
                                                  int timeoutMs = 5000,
                                                  const Cancellation &cancel = cancellation());

QString firebirdCaptureTrace(const ConnectionProfile &profile,
                             const QString &configOverride = {},
                             int timeoutMs = 3000,
                             const Cancellation &cancel = cancellation());

} // namespace quesail
