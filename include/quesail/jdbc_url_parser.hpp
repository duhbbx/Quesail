// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QPair>
#include <QString>
#include <QVector>
#include <optional>

namespace quesail {

struct ParsedJdbcUrl {
    bool valid = false;
    bool multiHost = false;
    bool hadEmbeddedSecret = false;
    QString error;
    QString protocol;
    DatabaseKind detectedDriver = DatabaseKind::Unknown;
    QString sanitizedUrl;
    QString host;
    int port = 0;
    QString database;
    QString user;
    QString password;
    std::optional<bool> tls;
    std::optional<int> connectTimeoutSec;
    QString charset;
    QString hiveHttpPath;
    QString hivePrincipal;
    QString sqlDialectOverride;
    QString suggestedName;
    QVector<QPair<QString, QString>> extraProperties;
};

// Parses a JDBC URL (including multi-host ZooKeeper HA URLs such as
// jdbc:kyuubi://zk-001:2181,zk-002:2181/iceberg;serviceDiscoveryMode=zooKeeper;...)
// extracting known form fields and stripping embedded credentials into user/password.
ParsedJdbcUrl parseJdbcConnectionUrl(const QString &rawUrl,
                                     DatabaseKind hintKind = DatabaseKind::Unknown);

// Returns true for drivers that accept direct raw JDBC URL connections
// (manual JDBC drivers plus built-in JDBC-backed drivers like Hive/Spark/Trino/Dameng/etc.).
bool supportsDirectJdbcUrlMode(DatabaseKind kind);

// Loose validation for direct JDBC URLs on save: verifies jdbc: prefix, length bounds,
// absence of ASCII control chars and embedded plaintext secrets. Allows multi-host HA
// comma lists and semicolon options verbatim. Returns empty string on success.
QString validateDirectJdbcUrl(const QString &rawUrl);

} // namespace quesail
