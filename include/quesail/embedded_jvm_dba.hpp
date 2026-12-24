// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Diagnostic Result Structures (H2 / H2Legacy / HSQLDB / Derby)
// ---------------------------------------------------------------------------

struct EmbeddedJvmDbaSettingEntry {
    QString name;
    QString value;
};

struct EmbeddedJvmDbaSessionEntry {
    QString sessionId;
    QString userName;
    QString startedAt;
    QString currentSql;
    QString state;
    QString clientInfo;
};

struct EmbeddedJvmDbaLockEntry {
    QString sessionId;
    QString tableOrResource;
    QString lockType;
    QString lockMode;
    QString state;
    QString transactionId;
};

struct EmbeddedJvmDbaTransactionEntry {
    QString xid;
    QString globalXid;
    QString userName;
    QString type;
    QString status;
    QString firstInstant;
    QString sqlText;
};

// ---------------------------------------------------------------------------
// Engine Metadata & Validation Helpers
// ---------------------------------------------------------------------------

bool EmbeddedJvmDbaIsSupported(DatabaseKind kind);
QString EmbeddedJvmDbaEngineKey(DatabaseKind kind);
QString EmbeddedJvmDbaEngineDisplayName(DatabaseKind kind);
QString EmbeddedJvmDbaDefaultJdbcUrl(const ConnectionProfile &profile);
QString EmbeddedJvmDbaQuoteIdentifier(const QString &identifier, const QString &label = {});
QString EmbeddedJvmDbaQuoteLiteral(const QString &value, const QString &label = {});
QString EmbeddedJvmDbaRedactSecrets(const QString &text);

// ---------------------------------------------------------------------------
// 1. Storage Engine Settings & Compaction
// ---------------------------------------------------------------------------

QString EmbeddedJvmDbaBuildSettingsSql(DatabaseKind kind, int limit = 200);
QVector<EmbeddedJvmDbaSettingEntry> EmbeddedJvmDbaParseSettings(const QueryResult &result);

// Supported actions:
// - H2 / H2Legacy: "shutdown_compact", "shutdown_defrag", "checkpoint_sync", "checkpoint"
// - HSQLDB:        "checkpoint_defrag", "checkpoint", "shutdown_compact"
// - Derby:         "compress_table", "inplace_compress", "checkpoint"
QString EmbeddedJvmDbaBuildCompactSql(DatabaseKind kind,
                                      const QString &action,
                                      const QString &schema = {},
                                      const QString &table = {},
                                      bool purge = true);

// ---------------------------------------------------------------------------
// 2. Sessions, Locks & Transactions Diagnostics
// ---------------------------------------------------------------------------

QString EmbeddedJvmDbaBuildSessionsSql(DatabaseKind kind, int limit = 200);
QVector<EmbeddedJvmDbaSessionEntry> EmbeddedJvmDbaParseSessions(DatabaseKind kind,
                                                                const QueryResult &result);

QString EmbeddedJvmDbaBuildLocksSql(DatabaseKind kind, int limit = 200);
QVector<EmbeddedJvmDbaLockEntry> EmbeddedJvmDbaParseLocks(DatabaseKind kind,
                                                          const QueryResult &result);

QString EmbeddedJvmDbaBuildTransactionsSql(DatabaseKind kind, int limit = 200);
QVector<EmbeddedJvmDbaTransactionEntry> EmbeddedJvmDbaParseTransactions(DatabaseKind kind,
                                                                        const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Online Backup & Script Import/Export
// ---------------------------------------------------------------------------

QString EmbeddedJvmDbaBuildBackupSql(DatabaseKind kind,
                                     const QString &targetPath,
                                     bool blocking = true);

QString EmbeddedJvmDbaBuildExportScriptSql(DatabaseKind kind,
                                           const QString &targetPath,
                                           bool includeData = true,
                                           bool compressionGzip = false,
                                           const QString &schema = {},
                                           const QString &table = {});

QString EmbeddedJvmDbaBuildRunScriptSql(DatabaseKind kind,
                                        const QString &sourcePath,
                                        bool compressionGzip = false);

// ---------------------------------------------------------------------------
// 4. Index Statistics, Trace Levels & Redacted JDBC CLI Templates
// ---------------------------------------------------------------------------

QString EmbeddedJvmDbaBuildAnalyzeSql(DatabaseKind kind,
                                      const QString &schema = {},
                                      const QString &table = {},
                                      int sampleSize = 0);

// Supported targets:
// - H2 / H2Legacy: "file", "system_out" (level 0..4)
// - HSQLDB:        "event", "sql" (level 0..4 / 0..3)
// - Derby:         "log_statement", "deadlock_trace", "infolog_append" (level 0..1)
QString EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind kind,
                                         const QString &target,
                                         int level);

QString EmbeddedJvmDbaBuildCliCommand(const ConnectionProfile &profile,
                                      const QString &toolName = {},
                                      const QString &scriptPath = {});

// ---------------------------------------------------------------------------
// 5. Bounded Live Execution Helper
// ---------------------------------------------------------------------------

QueryResult EmbeddedJvmDbaExecuteSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
