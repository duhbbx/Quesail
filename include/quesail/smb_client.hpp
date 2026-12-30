// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

struct SmbConnectionSpec {
    QString host;
    int port = 445;
    QString domain;
    QString share;
    QString username;
    QString password; // Session-only; never persisted, logged, or included in errors.
    QString path;
};

struct SmbShareInfo {
    QString name;
    QString type;
    QString comment;
};

struct SmbEntry {
    QString name;
    QString fullPath;
    bool isDirectory = false;
    qint64 sizeBytes = 0;
    QString attributes;
    QString modifiedText;
};

struct SmbOpResult {
    bool ok = false;
    QString message;
    QString error;
};

// Pure helpers & protocol parsers
SmbConnectionSpec smbConnectionSpecFromProfile(const ConnectionProfile &profile);
SmbConnectionSpec parseSmbUrl(const QString &url);
QString sanitizeSmbPath(const QString &path);
QByteArray buildSmb2NegotiatePacket();
bool validateSmb2NegotiateResponse(const QByteArray &raw);
QVector<SmbShareInfo> parseSmbclientShareList(const QString &output);
QVector<SmbEntry> parseSmbclientDirList(const QString &output, const QString &parentPath);

// Runtime operations (call off GUI thread)
bool testSmbConnection(const SmbConnectionSpec &spec,
                       QString *serverInfoOut = nullptr,
                       QString *errorOut = nullptr,
                       int timeoutMs = 6000);
QVector<SmbShareInfo> listSmbShares(const SmbConnectionSpec &spec,
                                    QString *errorOut = nullptr,
                                    int timeoutMs = 15000);
QVector<SmbEntry> listSmbDirectory(const SmbConnectionSpec &spec,
                                   const QString &path,
                                   QString *errorOut = nullptr,
                                   int timeoutMs = 15000);
SmbOpResult downloadSmbFile(const SmbConnectionSpec &spec,
                            const QString &remotePath,
                            const QString &localPath,
                            int timeoutMs = 60000);
SmbOpResult uploadSmbFile(const SmbConnectionSpec &spec,
                          const QString &localPath,
                          const QString &remotePath,
                          int timeoutMs = 60000);
SmbOpResult mkdirSmb(const SmbConnectionSpec &spec,
                     const QString &remotePath,
                     int timeoutMs = 15000);
SmbOpResult deleteSmbEntry(const SmbConnectionSpec &spec,
                           const QString &remotePath,
                           bool isDirectory,
                           int timeoutMs = 15000);
SmbOpResult renameSmbEntry(const SmbConnectionSpec &spec,
                           const QString &srcPath,
                           const QString &dstPath,
                           int timeoutMs = 15000);

} // namespace quesail
