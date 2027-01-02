// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "types.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QMetaType>
#include <QNetworkRequest>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct TeamConnectionSpec {
    QString id;
    QString name;
    QString group;
    DatabaseKind driver = DatabaseKind::PostgreSQL;
    QString host;
    int port = 0;
    QString database;
    QString schema;
    QString username;
    ConnectionEnvironment environment = ConnectionEnvironment::Unspecified;
    bool readOnly = false;
    QString sshHost;
    int sshPort = 22;
    QString sshUser;
    ConnectionScope scope = ConnectionScope::Global;
    QString projectName;

    bool operator==(const TeamConnectionSpec &other) const;
    bool operator!=(const TeamConnectionSpec &other) const { return !(*this == other); }
};

struct TeamSnippetSpec {
    QString id;
    QString name;
    QString dialectKey;
    QString sql;
    QString category;

    bool operator==(const TeamSnippetSpec &other) const;
    bool operator!=(const TeamSnippetSpec &other) const { return !(*this == other); }
};

struct TeamWorkspaceBundle {
    int formatVersion = 1;
    QString workspaceName;
    QString projectName;
    QString exportedAtIso;
    QVector<TeamConnectionSpec> connections;
    QVector<TeamSnippetSpec> snippets;
    QStringList maskedColumnPatterns;

    bool operator==(const TeamWorkspaceBundle &other) const;
    bool operator!=(const TeamWorkspaceBundle &other) const { return !(*this == other); }
};

enum class TeamMergeStrategy { KeepLocal, UseRemote, KeepBoth };

enum class TeamDiffKind { OnlyLocal, OnlyRemote, Modified, Identical };

struct TeamDiffItem {
    QString category;
    QString key;
    QString label;
    TeamDiffKind kind = TeamDiffKind::Identical;
    QString localSummary;
    QString remoteSummary;
};

TeamConnectionSpec toTeamConnectionSpec(const ConnectionProfile &profile);
ConnectionProfile toLocalConnectionProfile(const TeamConnectionSpec &spec);

bool verifyBundleContainsNoSecrets(const QByteArray &jsonBytes, QString *violationReason = nullptr);

QByteArray exportTeamBundleJson(const TeamWorkspaceBundle &bundle);
TeamWorkspaceBundle importTeamBundleJson(const QByteArray &jsonBytes, QString *error = nullptr);

QVector<TeamDiffItem> diffTeamBundles(const TeamWorkspaceBundle &local, const TeamWorkspaceBundle &remote);
QString formatTeamDiffSummaryMarkdown(const QVector<TeamDiffItem> &diffs);

TeamWorkspaceBundle mergeTeamBundles(const TeamWorkspaceBundle &local,
                                     const TeamWorkspaceBundle &remote,
                                     TeamMergeStrategy strategy);

struct TeamProjectImportResult {
    QVector<ConnectionProfile> profiles;
    QVector<ConnectionProject> projects;
    int addedConnections = 0;
    int createdProjects = 0;
};

QVector<TeamConnectionSpec> buildTeamConnectionSpecsWithProjects(
    const QVector<ConnectionProfile> &profiles,
    const QVector<ConnectionProject> &projects,
    const QString &filterProjectId = {},
    bool globalOnly = false);
void serializeTeamConnectionScopeFields(const TeamConnectionSpec &spec, QJsonObject &obj);
void deserializeTeamConnectionScopeFields(const QJsonObject &obj, TeamConnectionSpec &spec);
TeamProjectImportResult applyTeamSyncImportWithProjectTarget(
    const QVector<ConnectionProfile> &existingProfiles,
    const QVector<ConnectionProject> &existingProjects,
    const TeamWorkspaceBundle &mergedBundle,
    const QString &targetMode,
    const QString &targetProjectId = {});

enum class TeamSyncBackend { LocalFile, WebDav, S3Compatible };

struct TeamSyncRemoteConfig {
    TeamSyncBackend backend = TeamSyncBackend::WebDav;
    QString endpointUrl;
    QString bucket;
    QString objectKey;
    QString region = QStringLiteral("us-east-1");
    QString username;
    bool verifyTls = true;
};

struct TeamSyncCredentials {
    QString passwordOrAccessKey;
    QString secretAccessKey;
    QString sessionToken;
    TeamSyncCredentials() = default;
    TeamSyncCredentials(const TeamSyncCredentials &) = default;
    TeamSyncCredentials &operator=(const TeamSyncCredentials &) = default;
    TeamSyncCredentials(TeamSyncCredentials &&) noexcept = default;
    TeamSyncCredentials &operator=(TeamSyncCredentials &&) noexcept = default;
    ~TeamSyncCredentials();
    void scrub() noexcept;
};

struct TeamSyncRemoteResult {
    bool ok = false;
    int httpStatus = 0;
    QByteArray payload;
    QString error;
};

bool validateTeamSyncRemoteConfig(const TeamSyncRemoteConfig &cfg, QString *error = nullptr);

QNetworkRequest buildWebDavSyncRequest(const TeamSyncRemoteConfig &cfg,
                                       const TeamSyncCredentials &creds,
                                       QString *error = nullptr);

QNetworkRequest buildS3SyncRequest(const TeamSyncRemoteConfig &cfg,
                                   const TeamSyncCredentials &creds,
                                   const QByteArray &method,
                                   const QByteArray &payloadHashHex,
                                   const QDateTime &utcNow,
                                   QString *error = nullptr);

TeamSyncRemoteResult pushTeamBundleRemote(const TeamSyncRemoteConfig &cfg,
                                          const TeamSyncCredentials &creds,
                                          const TeamWorkspaceBundle &bundle,
                                          const Cancellation &cancel = cancellation(),
                                          int timeoutMs = 15000);

TeamSyncRemoteResult pullTeamBundleRemote(const TeamSyncRemoteConfig &cfg,
                                          const TeamSyncCredentials &creds,
                                          const Cancellation &cancel = cancellation(),
                                          int timeoutMs = 15000);

struct BackupRetentionPolicy {
    int maxKeepCount = 14;
    int maxAgeDays = 30;
};
QString buildRemoteBackupObjectKey(const QString &prefix,
                                   const QString &connectionName,
                                   const QString &databaseName,
                                   const QString &extension = QStringLiteral("sql.gz"),
                                   const QDateTime &utcTimestamp = QDateTime::currentDateTimeUtc());
QStringList selectExpiredBackupKeys(const QVector<QPair<QString, qint64>> &keyAndUtcMs,
                                    const BackupRetentionPolicy &policy,
                                    qint64 nowUtcMs);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::TeamConnectionSpec)
Q_DECLARE_METATYPE(quesail::TeamSnippetSpec)
Q_DECLARE_METATYPE(quesail::TeamWorkspaceBundle)
Q_DECLARE_METATYPE(quesail::TeamMergeStrategy)
Q_DECLARE_METATYPE(quesail::TeamDiffKind)
Q_DECLARE_METATYPE(quesail::TeamDiffItem)
Q_DECLARE_METATYPE(quesail::TeamSyncBackend)
Q_DECLARE_METATYPE(quesail::TeamSyncRemoteConfig)
Q_DECLARE_METATYPE(quesail::TeamSyncRemoteResult)
