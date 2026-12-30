// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/database_types.hpp"

#include <QSet>
#include <QString>
#include <QStringList>

namespace quesail {

enum class SqliteJournalMode {
    Delete = 0,
    Wal = 1,
};

struct LocalDatabaseCreateOptions {
    DatabaseKind driver = DatabaseKind::SQLite;
    QString targetPath;
    bool overwriteExisting = false;
    SqliteJournalMode sqliteJournalMode = SqliteJournalMode::Delete;
    int sqlitePageSize = 4096;
    bool sqliteForeignKeys = true;
    bool sqliteEncrypt = false;
    int sqlCipherCompatibility = 4; // 4 or 3
    int sqlCipherKdfIter = 0;       // 0 = SQLCipher default
    int sqlCipherPageSize = 0;      // 0 = SQLCipher default
    QString sqlCipherLibraryPath;
    QString user = QStringLiteral("sa");
    QString password;
    QString jdbcDriverJar;
    QString h2CompatibilityMode; // "", "LEGACY", "MySQL", "PostgreSQL", "Oracle"
    QString accessFormatVersion = QStringLiteral("V2010"); // "V2010", "V2007", "V2003", "V2000"
    QString firebirdCharset = QStringLiteral("UTF8");
    int firebirdPageSize = 8192;
    QString firebirdEmbeddedRoot;
    QStringList duckDbImportFiles;
    int connectTimeoutSeconds = 10;
};

struct LocalDatabaseCreateResult {
    bool ok = false;
    QString normalizedPath;
    QString message;
    QString connectionUrl;
    QString driverClass;
    QStringList importedTables;
};

bool supportsLocalDatabaseCreation(DatabaseKind kind, bool h2FileMode = false);
QString normalizeLocalDatabasePath(DatabaseKind kind, const QString& rawPath);
QString normalizeLocalDatabasePathForOptions(const LocalDatabaseCreateOptions& options);
QString suggestedConnectionNameForLocalPath(DatabaseKind kind, const QString& path);
QString sanitizeImportTableName(const QString& filePath, const QSet<QString>& usedLowerNames);
QString buildDuckDbFileImportSql(const QString& filePath, const QString& tableName);
ConnectionProfile buildCreatedLocalConnectionProfile(const LocalDatabaseCreateOptions& options,
                                                     const LocalDatabaseCreateResult& result,
                                                     const QString& connectionName,
                                                     const QString& groupId = {});
LocalDatabaseCreateResult preflightLocalDatabaseCreate(const LocalDatabaseCreateOptions& options);
LocalDatabaseCreateResult createLocalDatabase(const LocalDatabaseCreateOptions& options,
                                              const Cancellation& cancel = cancellation());

} // namespace quesail
