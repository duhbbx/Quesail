// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QVector>

struct ResolvedRepoScriptTarget {
    QString profileId;
    QString database;
    QString schema;
};

ResolvedRepoScriptTarget resolveRepoScriptTarget(const QString &dataDirectory,
                                                   const QString &repoRoot,
                                                   const QString &absolutePath,
                                                   const QString &relativePath,
                                                   const QVector<quesail::ConnectionProfile> &profiles,
                                                   const QString &fallbackProfileId,
                                                   const QString &fallbackDatabase,
                                                   const QString &fallbackSchema);

bool initAndMountQueryLibraryGit(QWidget *parent,
                                 const QString &dataDirectory,
                                 QString *mountedRepoRoot = nullptr);
