// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

enum class ObjectStorageProvider {
    AmazonS3,
    AliyunOss,
    TencentCos,
    MinIo,
    QiniuKodo,
    CustomS3
};

QString objectStorageProviderName(ObjectStorageProvider provider);
QString objectStorageProviderKey(ObjectStorageProvider provider);
ObjectStorageProvider objectStorageProviderFromKey(const QString &key);
QString objectStorageDefaultEndpointHint(ObjectStorageProvider provider);
QString objectStorageDefaultRegion(ObjectStorageProvider provider);
ObjectStorageProvider objectStorageProviderForKind(DatabaseKind kind);
struct ObjectStorageProfile;
ObjectStorageProfile objectStorageProfileFromConnection(const ConnectionProfile &profile);

struct ObjectStorageProfile {
    QString id;
    QString name;
    ObjectStorageProvider provider = ObjectStorageProvider::MinIo;
    QString endpoint;
    QString region = QStringLiteral("us-east-1");
    QString bucket;
    QString accessKeyId;
    QString secretAccessKey; // Session-only; never written to persistent storage.
    bool pathStyle = true;
    bool useTls = true;
};

QJsonObject objectStorageProfileJson(const ObjectStorageProfile &profile);
ObjectStorageProfile readObjectStorageProfile(const QJsonObject &json);

struct SignedS3Request {
    QUrl url;
    QMap<QByteArray, QByteArray> headers;
};

SignedS3Request signS3Request(const ObjectStorageProfile &profile,
                              const QByteArray &method,
                              const QString &bucket,
                              const QString &objectKey,
                              const QMap<QString, QString> &queryParams = {},
                              const QByteArray &payload = {},
                              const QByteArray &contentType = {},
                              const QDateTime &utcTimestamp = {});

struct ObjectStorageBucket {
    QString name;
    QString createdAt;
};

struct ObjectStorageEntry {
    QString key;
    QString displayName;
    bool folder = false;
    qint64 size = 0;
    QString lastModified;
    QString etag;
};

struct ObjectStorageListResult {
    QVector<ObjectStorageEntry> entries;
    bool truncated = false;
    QString nextContinuationToken;
};

QVector<ObjectStorageBucket> parseS3BucketsXml(const QByteArray &xml);
ObjectStorageListResult parseS3ListObjectsV2Xml(const QByteArray &xml,
                                                const QString &prefix = {});
QString normalizeObjectStoragePrefix(const QString &prefix);
QString parentObjectStoragePrefix(const QString &prefix);

} // namespace quesail
