// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace quesail {

/**
 * Supported read-only local embedded KV storage formats.
 */
enum class LocalKvFormat {
    Unknown,
    BoltDb,
    LevelDb,
    RocksDb
};

/**
 * Returns a stable human-readable format label (e.g. "BoltDB", "LevelDB", "RocksDB").
 */
QString localKvFormatName(LocalKvFormat format);

/**
 * Summary metadata returned when inspecting a local KV store file or directory.
 */
struct LocalKvStoreInfo {
    bool ok = false;
    LocalKvFormat format = LocalKvFormat::Unknown;
    QString path;
    qint64 sizeBytes = 0;
    int pageSize = 0;
    quint64 txId = 0;
    int tableFileCount = 0;
    int walFileCount = 0;
    qint64 estimatedKeyCount = 0;
    QStringList warnings;
    QString error;
};

/**
 * Bucket (BoltDB / bbolt) or column family (RocksDB / LevelDB) descriptor.
 */
struct LocalKvBucketInfo {
    QString name;
    QString parentPath;
    QString fullPath;
    quint64 rootPage = 0;
    bool isInline = false;
    qint64 estimatedKeys = -1;
};

/**
 * Single decoded key/value record returned by a bounded scan.
 */
struct LocalKvEntry {
    QByteArray key;
    QByteArray value;
    QString keyText;
    QString valuePreview;
    bool keyIsBinary = false;
    bool valueIsBinary = false;
    bool truncated = false;
    quint64 sequence = 0;
    QString source;
};

/**
 * Options controlling a bounded, read-only local KV key/value scan.
 */
struct LocalKvScanOptions {
    QString bucketPath;
    QByteArray prefix;
    QByteArray startAfterKey;
    int limit = 200;
    int maxValueBytes = 256 * 1024;
    bool includeBinaryPreview = true;
};

/**
 * Result of a bounded local KV scan with cursor-based pagination support.
 */
struct LocalKvScanResult {
    bool ok = false;
    QVector<LocalKvEntry> entries;
    bool hasMore = false;
    QByteArray nextCursor;
    QStringList warnings;
    QString error;
};

/**
 * Detects whether `path` is a BoltDB file or a LevelDB / RocksDB data directory.
 */
LocalKvFormat detectLocalKvFormat(const QString &path);

/**
 * Inspects metadata of a local KV store in strict read-only mode.
 */
LocalKvStoreInfo inspectLocalKvStore(const QString &path);

/**
 * Lists buckets (recursively for BoltDB) or column families (for LevelDB / RocksDB).
 */
QVector<LocalKvBucketInfo> listLocalKvBuckets(const QString &path,
                                              QString *errorOut = nullptr,
                                              QStringList *warningsOut = nullptr);

/**
 * Scans key/value entries in sorted byte order with prefix filtering, cursor pagination,
 * and strict value size bounds. Always read-only and safe on corrupt/truncated inputs.
 */
LocalKvScanResult scanLocalKvEntries(const QString &path,
                                     const LocalKvScanOptions &options);

} // namespace quesail
