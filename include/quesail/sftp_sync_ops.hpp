// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class SftpSyncDirection {
    LocalToRemote = 0,
    RemoteToLocal = 1,
    Bidirectional = 2
};

enum class SftpSyncAction {
    Skip = 0,
    Upload = 1,
    Download = 2,
    DeleteRemote = 3,
    DeleteLocal = 4
};

struct SftpSyncFileEntry {
    QString relativePath;
    qint64 size = 0;
    qint64 modifiedEpochSec = 0;
    bool directory = false;
};

struct SftpSyncItem {
    QString relativePath;
    SftpSyncAction action = SftpSyncAction::Skip;
    qint64 localSize = -1;
    qint64 remoteSize = -1;
    qint64 localModified = 0;
    qint64 remoteModified = 0;
    bool directory = false;
    QString reason;
};

QVector<SftpSyncItem> computeSftpSyncDiff(
    const QVector<SftpSyncFileEntry> &localEntries,
    const QVector<SftpSyncFileEntry> &remoteEntries,
    SftpSyncDirection direction,
    bool mirrorDelete = false,
    const QStringList &excludeGlobs = {},
    qint64 mtimeToleranceSec = 2,
    bool addOnly = false);

QString sftpSyncActionLabel(SftpSyncAction action);

struct SftpChmodSpec {
    bool ownerRead = false;
    bool ownerWrite = false;
    bool ownerExec = false;
    bool groupRead = false;
    bool groupWrite = false;
    bool groupExec = false;
    bool otherRead = false;
    bool otherWrite = false;
    bool otherExec = false;
    bool recursive = false;
    QString owner;
    QString group;
};

QString computeOctalMode(const SftpChmodSpec &spec);
int computeOctalModeInt(const SftpChmodSpec &spec);
SftpChmodSpec buildOctalModeFromInt(int mode);
QString shellSingleQuote(const QString &arg);
QStringList buildChmodChownCommands(const QStringList &paths, const SftpChmodSpec &spec);

enum class SftpPreviewKind {
    Text = 0,
    Json = 1,
    Markdown = 2,
    Image = 3,
    Binary = 4
};

SftpPreviewKind detectSftpPreviewKind(const QString &fileName, const QByteArray &data);
QString formatSftpHexDump(const QByteArray &data, int maxBytes = 64 * 1024, bool *truncated = nullptr);

struct DiskMountUsage {
    QString mountPoint;
    double usedGb = 0.0;
    double totalGb = 0.0;
    double availGb = 0.0;
    double usedPct = 0.0;
};

struct ServerTelemetrySnapshot {
    bool valid = false;
    double cpuPercent = 0.0;
    double memUsedMb = 0.0;
    double memTotalMb = 0.0;
    double diskUsedGb = 0.0;
    double diskTotalGb = 0.0;
    double diskReadBytesPerSec = 0.0;
    double diskWriteBytesPerSec = 0.0;
    double diskIops = 0.0;
    double load1 = 0.0;
    double load5 = 0.0;
    double rxBytesPerSec = 0.0;
    double txBytesPerSec = 0.0;
    quint64 rawCpuTotal = 0;
    quint64 rawCpuIdle = 0;
    quint64 rawRxBytes = 0;
    quint64 rawTxBytes = 0;
    quint64 rawDiskReads = 0;
    quint64 rawDiskWrites = 0;
    quint64 rawDiskReadSectors = 0;
    quint64 rawDiskWriteSectors = 0;
    QVector<DiskMountUsage> diskMounts;
    qint64 timestampMs = 0;
};

QString linuxTelemetryProbeCommand();
ServerTelemetrySnapshot parseLinuxTelemetryOutput(
    const QString &output,
    const ServerTelemetrySnapshot *previous = nullptr,
    double elapsedSec = 0.0);

struct SshSnippetEntry {
    QString id;
    QString title;
    QString group;
    QString command;
    QString description;
};

class SshSnippetStore final {
public:
    static constexpr const char *kStoreKey = "ssh-command-snippets";
    explicit SshSnippetStore(QString storePath);

    QVector<SshSnippetEntry> load() const;
    bool save(const QVector<SshSnippetEntry> &entries, QString *error = nullptr) const;
    QVector<SshSnippetEntry> upsert(const SshSnippetEntry &entry, QString *error = nullptr) const;
    QVector<SshSnippetEntry> remove(const QString &id, QString *error = nullptr) const;

private:
    QString storePath_;
};

struct SftpBookmarkEntry {
    QString profileId;
    QString remotePath;
    QString label;
};

class SftpBookmarkStore final {
public:
    static constexpr const char *kStoreKey = "sftp-path-bookmarks";
    explicit SftpBookmarkStore(QString storePath);

    QVector<SftpBookmarkEntry> load(const QString &profileId = {}) const;
    bool saveAll(const QVector<SftpBookmarkEntry> &entries, QString *error = nullptr) const;
    QVector<SftpBookmarkEntry> addBookmark(const SftpBookmarkEntry &entry, QString *error = nullptr) const;
    QVector<SftpBookmarkEntry> removeBookmark(const QString &profileId,
                                              const QString &remotePath,
                                              QString *error = nullptr) const;

private:
    QString storePath_;
};

} // namespace quesail
