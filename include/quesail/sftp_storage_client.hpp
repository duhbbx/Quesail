// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

struct SftpStorageSpec {
    QString host;
    int port = 22;
    QString username;
    QString password; // Session-only; never persisted, logged, or passed on CLI argv.
    QString privateKeyPath;
    QString rootPath;
    int timeoutMs = 15000;
};

struct SftpStorageEntry {
    QString name;
    QString fullPath;
    bool isDirectory = false;
    qint64 sizeBytes = 0;
    QString permissions;
    QString owner;
    QString modifiedText;
};

struct SftpStorageOpResult {
    bool ok = false;
    QString message;
    QString error;
    qint64 bytesTransferred = 0;
};

// Pure helpers & parsers
SftpStorageSpec sftpStorageSpecFromProfile(const ConnectionProfile &profile);
QString sanitizeSftpRemotePath(const QString &path);
SftpStorageEntry parseSftpLongListingLine(const QString &line, const QString &parentPath);

// Runtime operations (call off GUI thread)
bool testSftpStorageConnection(const SftpStorageSpec &spec,
                               QString *bannerOut = nullptr,
                               QString *errorOut = nullptr,
                               int timeoutMs = 6000);
QVector<SftpStorageEntry> listSftpStorageDirectory(const SftpStorageSpec &spec,
                                                   const QString &path,
                                                   QString *errorOut = nullptr,
                                                   int timeoutMs = 15000);
SftpStorageOpResult downloadSftpStorageFile(const SftpStorageSpec &spec,
                                            const QString &remotePath,
                                            const QString &localPath,
                                            int timeoutMs = 60000);
SftpStorageOpResult uploadSftpStorageFile(const SftpStorageSpec &spec,
                                          const QString &localPath,
                                          const QString &remotePath,
                                          int timeoutMs = 60000);
SftpStorageOpResult mkdirSftpStorage(const SftpStorageSpec &spec,
                                     const QString &remotePath,
                                     int timeoutMs = 15000);
SftpStorageOpResult renameSftpStorageEntry(const SftpStorageSpec &spec,
                                           const QString &srcPath,
                                           const QString &dstPath,
                                           int timeoutMs = 15000);
SftpStorageOpResult deleteSftpStorageEntry(const SftpStorageSpec &spec,
                                           const QString &remotePath,
                                           bool isDirectory,
                                           int timeoutMs = 15000);

} // namespace quesail
