// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QVector>

struct MountedGitRepo {
    QString path;
    QString label;
};

QVector<MountedGitRepo> loadMountedGitRepos(const QString &dataDirectory);
void saveMountedGitRepos(const QString &dataDirectory,
                         const QVector<MountedGitRepo> &repos,
                         const QString &activeRepoPath = {});
QString loadActiveGitRepoPath(const QString &dataDirectory);
void addMountedGitRepo(const QString &dataDirectory,
                       const QString &repoPath,
                       const QString &label = {});
void removeMountedGitRepo(const QString &dataDirectory, const QString &repoPath);
void setActiveGitRepoPath(const QString &dataDirectory, const QString &repoPath);
