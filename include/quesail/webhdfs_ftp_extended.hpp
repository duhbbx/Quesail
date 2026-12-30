// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_storage.hpp"

#include <QByteArray>
#include <QString>
#include <QVector>

namespace quesail {

// Shared remote filesystem operation result
struct RemoteFsOpResult {
    bool ok = false;
    QString message;
    QString error;
    qint64 bytesTransferred = 0;
};

// ---- WebHDFS extended metadata & operations ----
struct WebHdfsFileStatus {
    QString pathSuffix;
    QString fullPath;
    bool isDirectory = false;
    qint64 length = 0;
    QString permission;
    QString owner;
    QString group;
    int replication = 0;
    qint64 blockSize = 0;
    qint64 modificationTimeMs = 0;
};

QVector<WebHdfsFileStatus> parseWebHdfsDetailedStatusJson(const QByteArray &json,
                                                          const QString &parentPath);
QVector<WebHdfsFileStatus> listWebHdfsDirectory(const ObjectStorageProfile &profile,
                                                const QString &path,
                                                QString *errorOut = nullptr,
                                                int timeoutMs = 15000);
RemoteFsOpResult webHdfsDownload(const ObjectStorageProfile &profile,
                                 const QString &remotePath,
                                 const QString &localPath,
                                 qint64 maxBytes = 128LL * 1024 * 1024,
                                 int timeoutMs = 60000);
RemoteFsOpResult webHdfsUpload(const ObjectStorageProfile &profile,
                               const QString &localPath,
                               const QString &remotePath,
                               bool overwrite = true,
                               int timeoutMs = 60000);
RemoteFsOpResult webHdfsMkdirs(const ObjectStorageProfile &profile,
                               const QString &remotePath,
                               int timeoutMs = 15000);
RemoteFsOpResult webHdfsRename(const ObjectStorageProfile &profile,
                               const QString &srcPath,
                               const QString &dstPath,
                               int timeoutMs = 15000);
RemoteFsOpResult webHdfsDelete(const ObjectStorageProfile &profile,
                               const QString &remotePath,
                               bool recursive = true,
                               int timeoutMs = 15000);
RemoteFsOpResult webHdfsSetPermission(const ObjectStorageProfile &profile,
                                      const QString &remotePath,
                                      const QString &octalPerm,
                                      int timeoutMs = 15000);

// ---- FTP / FTPS extended transfer operations ----
struct FtpTransferOptions {
    bool explicitTls = false;
    bool passiveMode = true;
    bool ignoreSslErrors = false;
    int timeoutMs = 15000;
};

int parseEpsvPort(const QString &response);
RemoteFsOpResult ftpDownloadFile(const ObjectStorageProfile &profile,
                                 const QString &remotePath,
                                 const QString &localPath,
                                 const FtpTransferOptions &opts = {},
                                 qint64 maxBytes = 128LL * 1024 * 1024);
RemoteFsOpResult ftpUploadFile(const ObjectStorageProfile &profile,
                               const QString &localPath,
                               const QString &remotePath,
                               const FtpTransferOptions &opts = {});
RemoteFsOpResult ftpRenameEntry(const ObjectStorageProfile &profile,
                                const QString &srcPath,
                                const QString &dstPath,
                                const FtpTransferOptions &opts = {});

} // namespace quesail
