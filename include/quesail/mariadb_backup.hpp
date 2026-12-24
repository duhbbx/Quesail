// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "database.hpp"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class MariaDbBackupMode {
    FullBackup,
    IncrementalBackup,
    Prepare,
    CopyBack
};

struct MariaDbBackupSpec {
    MariaDbBackupMode mode = MariaDbBackupMode::FullBackup;
    QString targetDir;
    QString incrementalBaseDir;
    QString host;
    int port = 0;
    QString user;
    QString defaultsFile;
    int parallelThreads = 4;
    bool streamMbstream = false;
    bool compressGzip = false;
    int throttleIops = 0;
    QString extraFlags;
};

QString buildMariaDbBackupCommand(const MariaDbBackupSpec &spec);

struct MariaDbGaleraConflictReport {
    bool isGalera = false;
    QString clusterStatus;
    QString localStateComment;
    bool wsrepReady = false;
    int clusterSize = 0;
    qint64 localCertFailures = 0;
    qint64 localBfAborts = 0;
    double flowControlPaused = 0.0;
    qint64 flowControlSent = 0;
    qint64 flowControlRecv = 0;
    QString flowControlStatus;
    QString donorNode;
    QString incomingAddresses;
    QStringList diagnostics;
};

MariaDbGaleraConflictReport parseMariaDbGaleraConflictReport(const QHash<QString, QString> &statusVars);

struct MariaDbInnoDbDeadlockTxn {
    int txnIndex = 0;
    QString threadId;
    QString hostUser;
    QString queryText;
    QString waitingLock;
    QString holdingLock;
};

struct MariaDbInnoDbDeadlockReport {
    bool found = false;
    QString timestamp;
    int victimIndex = 0;
    QString summary;
    QVector<MariaDbInnoDbDeadlockTxn> transactions;
};

MariaDbInnoDbDeadlockReport parseMariaDbInnoDbDeadlock(const QString &engineStatusText);

MariaDbGaleraConflictReport inspectMariaDbGaleraDiagnostics(const ConnectionProfile &profile,
                                                            const Cancellation &cancel);
MariaDbInnoDbDeadlockReport inspectMariaDbLatestDeadlock(const ConnectionProfile &profile,
                                                         const Cancellation &cancel);

} // namespace quesail
