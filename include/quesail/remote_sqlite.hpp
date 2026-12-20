// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"
#include <QHash>
#include <QJsonValue>

namespace quesail {
struct SqliteHttpRequest {
    QByteArray path, body;
};

bool isSqliteHttpInfoCommand(const QString&);
bool validateSqliteHttpStatement(const QString&, qsizetype parameterCount, bool readOnly, bool definition);

QString buildRqliteEndpointUrl(const ConnectionProfile &profile, const QByteArray &path);
SqliteHttpRequest rqliteSqlRequest(const QString&, const QVector<QVariant>&, bool readOnly, int seconds,
                                   bool definition = false);
QueryResult decodeRqliteResult(const QByteArray&, QueryLimits, const Cancellation&);

SqliteHttpRequest tursoSqlRequest(const QString&, const QVector<QVariant>&, bool readOnly, bool definition = false);
QueryResult decodeTursoResult(const QByteArray&, QueryLimits, const Cancellation&);
QByteArray cloudflareD1DatabasePath(const QString&);
SqliteHttpRequest cloudflareD1SqlRequest(const QString& database, const QString&, const QVector<QVariant>&,
                                        bool readOnly, bool definition = false);
QueryResult decodeCloudflareD1Result(const QByteArray&, QueryLimits, const Cancellation&);

QString buildLibSqlUserTablesCatalogSql();
enum class SqliteEncryptionCipherFamily {
    None = 0,
    SqlCipherV4,
    SqlCipherV3,
    LegacyRc4,
    SeeAes
};
SqliteEncryptionCipherFamily classifySqliteEncryptionCipherFamily(const QString& cipherHint);
QStringList resolveCloudflareD1ColumnOrder(const QJsonObject& firstRowObject,
                                          const QStringList& declaredColumns);
qint64 decodeLibSqlIntegerValue(const QJsonValue& jsonVal, bool* ok = nullptr);
struct ParsedLibSqlFileUri {
    bool valid = false;
    QString filePath;
    QHash<QString, QString> queryParams;
    QString error;
};
ParsedLibSqlFileUri parseLibSqlFileUri(const QString& uri);
struct SqlitePathValidation {
    bool valid = false;
    bool exists = false;
    bool createEmptyAllowed = false;
    QString normalizedPath;
    QString error;
};
SqlitePathValidation validateSqliteDatabasePath(const QString& rawPath, bool createIfMissing);
bool didSqliteFileGetRecreated(qint64 prevSize,
                               qint64 prevMtimeMs,
                               qint64 currSize,
                               qint64 currMtimeMs,
                               bool existedBefore,
                               bool existsNow);
QStringList buildSqliteCipherInitPragmas(const QString& cipherProfile,
                                         int kdfIter = 0,
                                         int pageSize = 0);
}
