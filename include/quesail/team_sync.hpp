#pragma once

#include "types.hpp"

#include <QByteArray>
#include <QMetaType>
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

TeamWorkspaceBundle mergeTeamBundles(const TeamWorkspaceBundle &local,
                                     const TeamWorkspaceBundle &remote,
                                     TeamMergeStrategy strategy);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::TeamConnectionSpec)
Q_DECLARE_METATYPE(quesail::TeamSnippetSpec)
Q_DECLARE_METATYPE(quesail::TeamWorkspaceBundle)
Q_DECLARE_METATYPE(quesail::TeamMergeStrategy)
Q_DECLARE_METATYPE(quesail::TeamDiffKind)
Q_DECLARE_METATYPE(quesail::TeamDiffItem)
