// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_storage.hpp"
#include <QByteArray>
#include <QDateTime>
#include <QMap>
#include <QString>
#include <QUrl>
#include <QVector>

namespace quesail {

// Azure Blob Storage REST API (SharedKey HMAC-SHA256 + SAS token support)
struct SignedAzureRequest {
    QUrl url;
    QMap<QByteArray, QByteArray> headers;
};

SignedAzureRequest signAzureBlobRequest(const ObjectStorageProfile &profile,
                                        const QByteArray &method,
                                        const QString &container,
                                        const QString &blobName,
                                        const QMap<QString, QString> &queryParams = {},
                                        const QByteArray &payload = {},
                                        const QByteArray &contentType = {},
                                        const QDateTime &utcTimestamp = {});

QVector<ObjectStorageBucket> parseAzureContainersXml(const QByteArray &xml);
QVector<ObjectStorageEntry> parseAzureBlobsXml(const QByteArray &xml, const QString &prefix = {});

// Apache WebHDFS REST API
QUrl buildWebHdfsUrl(const ObjectStorageProfile &profile,
                     const QString &path,
                     const QString &operation,
                     const QMap<QString, QString> &extraParams = {});
QVector<ObjectStorageEntry> parseWebHdfsListStatusJson(const QByteArray &json, const QString &parentPath);

// FTP / FTPS (RFC 959 / 4217)
struct FtpListEntry {
    QString name;
    bool isDirectory = false;
    qint64 sizeBytes = 0;
    QDateTime lastModified;
};

QVector<FtpListEntry> parseFtpMlsdOutput(const QByteArray &data);
QVector<FtpListEntry> parseFtpListOutput(const QByteArray &data);
bool testFtpConnection(const ObjectStorageProfile &profile,
                       QString *bannerOut = nullptr,
                       QString *errorOut = nullptr,
                       int timeoutMs = 8000);
QVector<ObjectStorageEntry> listFtpDirectory(const ObjectStorageProfile &profile,
                                             const QString &path,
                                             QString *errorOut = nullptr,
                                             int maxEntries = 1000,
                                             int timeoutMs = 10000);
bool makeFtpDirectory(const ObjectStorageProfile &profile,
                      const QString &path,
                      QString *errorOut = nullptr,
                      int timeoutMs = 8000);
bool deleteFtpEntry(const ObjectStorageProfile &profile,
                    const QString &path,
                    bool isDirectory,
                    QString *errorOut = nullptr,
                    int timeoutMs = 8000);

} // namespace quesail
