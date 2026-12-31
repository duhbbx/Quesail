// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/git_workspace.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/query_snippets.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>
#include <QVector>
#include <functional>

class MetadataController;
class QStyledItemDelegate;
class QTreeWidget;
class QTreeWidgetItem;
class QWidget;

namespace quesail::desktop {

namespace script_repo_roles {
constexpr int kRoleAbsPath = Qt::UserRole;
constexpr int kRoleRelPath = Qt::UserRole + 1;
constexpr int kRoleIsDir = Qt::UserRole + 2;
constexpr int kRoleStatus = Qt::UserRole + 3;
constexpr int kRoleStaged = Qt::UserRole + 4;
constexpr int kRoleUnstaged = Qt::UserRole + 5;
constexpr int kRoleLineCount = Qt::UserRole + 6;
constexpr int kRoleIsVirtualDir = Qt::UserRole + 7;
constexpr int kRoleVirtualProfileId = Qt::UserRole + 8;
constexpr int kRoleVirtualDatabase = Qt::UserRole + 9;
constexpr int kRoleVirtualSchema = Qt::UserRole + 10;
constexpr int kRoleVirtualGroupId = Qt::UserRole + 11;
constexpr int kRoleLazyPlaceholder = Qt::UserRole + 12;
} // namespace script_repo_roles

struct QueryLibraryRepoEntryMeta {
    QString relativePath; // normalized relative to "<dataDir>/queries/", e.g. "files/a.sql" or "<sha256>/a.sql"
    QString displayName;  // file name (e.g. "test.sql")
    QString profileId;
    QString connectionName;
    quesail::DatabaseKind driver = quesail::DatabaseKind::PostgreSQL;
    bool bound = false;
    QString database;
    QString schema;
    QVector<QPair<QString, QString>> groupChain; // root->leaf {groupId, groupName}
};

struct QueryLibraryMetadataInput {
    QVector<quesail::ConnectionProfile> profiles;
    quesail::QuerySnippetLibrary snippetLibrary;
    QVector<quesail::QueryLibraryScope> cachedMetadataScopes;
};

using QueryLibraryTreeResolver = std::function<QHash<QString, QueryLibraryRepoEntryMeta>()>;
using QueryLibraryInputProvider = std::function<QueryLibraryMetadataInput()>;

bool isQueryLibraryRepoPath(const QString &dataDirectory, const QString &repoRoot);

QueryLibraryMetadataInput captureQueryLibraryMetadataInput(
    const QVector<quesail::ConnectionProfile> &profiles,
    const quesail::QuerySnippetLibrary &snippetLibrary,
    const MetadataController *metadata);

QHash<QString, QueryLibraryRepoEntryMeta> resolveQueryLibraryRepoMetadataFromInput(
    const QString &dataDirectory,
    const QueryLibraryMetadataInput &input);

QHash<QString, QueryLibraryRepoEntryMeta> resolveQueryLibraryRepoMetadata(
    const QString &dataDirectory,
    const QVector<quesail::ConnectionProfile> &profiles,
    const quesail::QuerySnippetLibrary &snippetLibrary,
    const MetadataController *metadata);

QHash<QString, QVector<int>> indexRepoEntriesByParentDir(
    const QVector<quesail::GitRepoTreeEntry> &entries,
    const QString &filterMode);

int buildFilesystemRepoTree(QTreeWidget *tree,
                            const QString &repoRoot,
                            const QVector<quesail::GitRepoTreeEntry> &entries,
                            const QHash<QString, QVector<int>> &childrenByDir,
                            const QString &searchQuery,
                            const QString &filterMode,
                            bool preserveExpanded,
                            const QSet<QString> &expandedDirs);

bool populateLazyRepoDirChildren(QTreeWidgetItem *dirItem,
                                 const QString &repoRoot,
                                 const QVector<quesail::GitRepoTreeEntry> &entries,
                                 const QHash<QString, QVector<int>> &childrenByDir,
                                 const QString &filterMode);

int buildQueryLibraryRepoTree(QTreeWidget *tree,
                              const QString &repoRoot,
                              const QVector<quesail::GitRepoTreeEntry> &entries,
                              const QHash<QString, QueryLibraryRepoEntryMeta> &metaByRel,
                              const QString &searchQuery,
                              const QString &filterMode,
                              bool preserveExpanded,
                              const QSet<QString> &expandedDirs);

void updateQueryLibraryIndexOnRename(const QString &dataDirectory,
                                     const QString &repoRoot,
                                     const QString &oldAbsPath,
                                     const QString &newAbsPath);

bool createScopedQueryLibraryFile(QWidget *parent,
                                  const QString &dataDirectory,
                                  const QString &profileId,
                                  const QString &database,
                                  const QString &schema,
                                  const QString &groupId,
                                  QString *outAbsPath,
                                  QString *outRelPath);

void patchScriptRepoTreeGitStatus(QTreeWidget *tree,
                                    const QHash<QString, quesail::GitFileStatus> &statusByPath,
                                    const QSet<QString> &dirtyDirs);

QStyledItemDelegate *createScriptRepoItemDelegate(QObject *parent = nullptr);

} // namespace quesail::desktop
