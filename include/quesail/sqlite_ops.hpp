// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/local_store.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class QIODevice;

namespace quesail {

struct SqlitePragmaConfig {
    QString journalMode;
    QString synchronous;
    QString tempStore;
    QString autoVacuum;
    QString encoding;
    QString sqliteVersion;
    bool foreignKeys = true;
    int busyTimeoutMs = 5000;
    int cacheSize = -2000;
    int userVersion = 0;
    int applicationId = 0;
    int pageSize = 4096;
    qint64 pageCount = 0;
    qint64 freelistCount = 0;
};

enum class SqliteMaintenanceOp {
    Vacuum,
    Reindex,
    Analyze,
    Optimize,
    IntegrityCheck,
    QuickCheck,
    ForeignKeyCheck,
    WalCheckpointPassive,
    WalCheckpointFull,
    WalCheckpointRestart,
    WalCheckpointTruncate,
    IncrementalVacuum,
    InvalidObjectsCheck
};

struct SqliteInvalidObject {
    QString kind;
    QString schema;
    QString name;
    QString targetTable;
    QString error;
};

struct SqliteStorageEntry {
    QString name;
    qint64 pages = 0;
    qint64 bytes = 0;
    qint64 unusedBytes = 0;
};

struct SqliteStorageReport {
    bool usedDbstat = false;
    qint64 totalBytes = 0;
    qint64 freelistBytes = 0;
    QVector<SqliteStorageEntry> entries;
    QString note;
};

QString exportSqliteDatabaseSql(
    const ConnectionProfile &profile,
    const QString &schema,
    bool withData,
    QIODevice &out,
    const Cancellation &cancel,
    const std::function<void(int, int, const QString &)> &progress = {});

QString sqliteVacuumInto(const ConnectionProfile &profile,
                         const QString &destinationPath,
                         const Cancellation &cancel);

SqlitePragmaConfig readSqlitePragmaConfig(const ConnectionProfile &profile,
                                          const Cancellation &cancel);

QString applySqlitePragmaConfig(const ConnectionProfile &profile,
                                const SqlitePragmaConfig &desired,
                                const Cancellation &cancel);

QString runSqliteMaintenanceOp(const ConnectionProfile &profile,
                               SqliteMaintenanceOp op,
                               const Cancellation &cancel);

QStringList readSqliteCompileOptions(const ConnectionProfile &profile,
                                     const Cancellation &cancel);

SqliteStorageReport readSqliteStorageStats(const ConnectionProfile &profile,
                                           const Cancellation &cancel);

QVector<SqliteAttachedDatabase> listSqliteAttachedDatabases(const ConnectionProfile &profile,
                                                            const Cancellation &cancel);

QString runSqliteFts5Command(const ConnectionProfile &profile,
                             const QString &schema,
                             const QString &tableName,
                             const QString &command,
                             const Cancellation &cancel);

QString sqliteRekeyDatabase(const ConnectionProfile &profile,
                            const QString &newPassphrase,
                            const Cancellation &cancel);

struct SqliteSequenceEntry {
    QString tableName;
    qint64 seq = 0;
};

QVector<SqliteSequenceEntry> readSqliteSequences(const ConnectionProfile &profile,
                                                 const QString &schema,
                                                 const Cancellation &cancel);

QString resetSqliteSequence(const ConnectionProfile &profile,
                            const QString &schema,
                            const QString &tableName,
                            qint64 nextValue,
                            const Cancellation &cancel);

QString explainSqliteBytecode(const ConnectionProfile &profile,
                              const QString &sql,
                              const Cancellation &cancel);

QString sqliteCipherProbeLibrary(const QString &customPath = {});

QVector<SqliteInvalidObject> listSqliteInvalidObjects(const ConnectionProfile &profile,
                                                      const QString &schema,
                                                      const Cancellation &cancel);

} // namespace quesail
