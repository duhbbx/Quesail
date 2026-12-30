// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

constexpr int kDgraphDefaultPort = 8080;
constexpr qint64 kDgraphMaxReplyBytes = 8 * 1024 * 1024;
constexpr int kDgraphDefaultTimeoutMs = 15000;
constexpr int kDgraphMaxItems = 2000;
constexpr int kDgraphMaxColumns = 64;

struct DgraphHealthResult {
    bool ok = false;
    QString status;
    QString version;
    QString instance;
    QString address;
    QStringList groups;
    qint64 uptimeSeconds = 0;
    QString summary;
    QString rawJson;
    QString error;
    int statusCode = 0;
};

struct DgraphSchemaPredicate {
    QString predicate;
    QString type;
    bool index = false;
    QStringList tokenizer;
    bool list = false;
    bool count = false;
    bool upsert = false;
    bool lang = false;
    bool reverse = false;
};

struct DgraphClusterEntry {
    QString role;
    QString groupId;
    QString id;
    QString address;
    QString detail;
};

struct DgraphStateResult {
    bool ok = false;
    QVector<DgraphClusterEntry> entries;
    int zeroCount = 0;
    int alphaCount = 0;
    int groupCount = 0;
    int tabletCount = 0;
    QString rawJson;
    QString error;
    int statusCode = 0;
    bool truncated = false;
};

struct DgraphQueryResult {
    bool ok = false;
    QStringList columns;
    QVector<QStringList> rows;
    QString rawJson;
    QString error;
    int statusCode = 0;
    bool truncated = false;
    qint64 elapsedMs = 0;
};

/**
 * Builds the normalized HTTP/HTTPS base URL for a Dgraph Alpha/Zero endpoint.
 * Preserves an explicit scheme/port/base-path in profile.host without double-prefixing.
 */
QString buildDgraphBaseUrl(const ConnectionProfile &profile);

/**
 * Redacts in-memory auth token/password occurrences from error or diagnostic messages.
 */
QString redactDgraphSecrets(const QString &text, const ConnectionProfile &profile);

/**
 * Pretty-prints a JSON object/array string; returns trimmed input if invalid JSON.
 */
QString formatDgraphPrettyJson(const QString &rawJson);

// Pure JSON parsers (bounded to kDgraphMaxItems / kDgraphMaxColumns).
DgraphHealthResult parseDgraphHealthJson(const QByteArray &json);
DgraphStateResult parseDgraphStateJson(const QByteArray &json);
QVector<DgraphSchemaPredicate> parseDgraphSchemaJson(const QByteArray &json,
                                                     QString *errorOut = nullptr,
                                                     bool *truncatedOut = nullptr);
DgraphQueryResult parseDgraphQueryJson(const QByteArray &json);

// Runtime HTTP operations (worker-thread safe; 8 MB response cap; 15s default timeout;
// X-Dgraph-AuthToken / Bearer auth from profile.password in memory only).
DgraphHealthResult testDgraphConnection(const ConnectionProfile &profile,
                                        int timeoutMs = kDgraphDefaultTimeoutMs);
DgraphStateResult fetchDgraphState(const ConnectionProfile &profile,
                                   int timeoutMs = kDgraphDefaultTimeoutMs);
DgraphQueryResult executeDgraphQuery(const ConnectionProfile &profile,
                                     const QString &dql,
                                     int timeoutMs = kDgraphDefaultTimeoutMs);
QVector<DgraphSchemaPredicate> fetchDgraphSchema(const ConnectionProfile &profile,
                                                 QString *errorOut = nullptr,
                                                 bool *truncatedOut = nullptr,
                                                 int timeoutMs = kDgraphDefaultTimeoutMs);

} // namespace quesail
