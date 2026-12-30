// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "git_workspace_controller.hpp"

#include "git_repo_registry.hpp"
#include "message_dialog.hpp"
#include "quesail/git_diff_engine.hpp"
#include "quesail/git_workspace.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/query_library_index.hpp"
#include "saved_sql_target_store.hpp"
#include "script_repo_query_tree.hpp"

#include <QDir>

ResolvedRepoScriptTarget resolveRepoScriptTarget(const QString &dataDirectory,
                                                   const QString &repoRoot,
                                                   const QString &absolutePath,
                                                   const QString &relativePath,
                                                   const QVector<quesail::ConnectionProfile> &profiles,
                                                   const QString &fallbackProfileId,
                                                   const QString &fallbackDatabase,
                                                   const QString &fallbackSchema) {
    // Tier 1: file-level remembered target
    if (const auto saved = lookupSavedSqlTarget(dataDirectory, absolutePath)) {
        for (const auto &p : profiles) {
            if (p.id == saved->profileId)
                return ResolvedRepoScriptTarget{saved->profileId, saved->database, saved->schema};
        }
    }
    // Tier 1.5: query library index binding
    if (quesail::desktop::isQueryLibraryRepoPath(dataDirectory, repoRoot) && !relativePath.isEmpty()) {
        const auto index = quesail::loadQueryLibraryIndex(quesail::localStorePath(dataDirectory));
        if (const auto *entry = index.findByRelativePath(relativePath); entry && !entry->profileId.isEmpty()) {
            for (const auto &p : profiles) {
                if (p.id == entry->profileId)
                    return ResolvedRepoScriptTarget{entry->profileId, entry->database, entry->schema};
            }
        }
    }
    // Tier 2: .quesail-scripts.json rule matching
    if (!repoRoot.isEmpty() && !relativePath.isEmpty()) {
        const auto cfg = quesail::loadGitRepoScriptConfig(repoRoot);
        if (const auto rule = quesail::matchGitScriptRule(cfg, relativePath)) {
            const auto targetKind = quesail::databaseKindFromKey(rule->dialectKey);
            if (targetKind != quesail::DatabaseKind::Unknown) {
                for (const auto &p : profiles) {
                    if (p.driver == targetKind) {
                        return ResolvedRepoScriptTarget{
                            p.id,
                            rule->database.isEmpty() ? p.database : rule->database,
                            rule->schema
                        };
                    }
                }
            }
        }
    }
    // Tier 3: active connection fallback
    return ResolvedRepoScriptTarget{fallbackProfileId, fallbackDatabase, fallbackSchema};
}

bool initAndMountQueryLibraryGit(QWidget *parent,
                                 const QString &dataDirectory,
                                 QString *mountedRepoRoot) {
    const QString queryRoot = QDir(dataDirectory).filePath(QStringLiteral("queries"));
    if (!QDir().mkpath(queryRoot)) {
        quesail::ui::MessageDialog::warning(parent, quesail::trText(QStringLiteral("初始化失败")),
                                            quesail::trText(QStringLiteral("无法创建查询库目录")));
        return false;
    }
    const QString existing = quesail::findGitRepoRoot(queryRoot);
    if (existing.isEmpty()) {
        const auto res = quesail::initGitRepository(queryRoot, true);
        if (!res.ok) {
            quesail::ui::MessageDialog::warning(parent, quesail::trText(QStringLiteral("初始化失败")), res.error);
            return false;
        }
    }
    const QString root = existing.isEmpty() ? QDir::cleanPath(queryRoot) : existing;
    addMountedGitRepo(dataDirectory, root, quesail::trText(QStringLiteral("查询库")));
    if (mountedRepoRoot)
        *mountedRepoRoot = root;
    return true;
}
