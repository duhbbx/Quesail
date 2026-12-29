// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QString>
#include <QStringList>
#include <optional>

class QWidget;

struct GitCloneRequest {
    QString remoteUrl;
    QString targetDirectory;
};

struct GitNewBranchRequest {
    QString branchName;
    QString startPoint;
    bool checkout = true;
};

struct GitStashRequest {
    QString message;
    bool includeUntracked = true;
};

std::optional<GitCloneRequest> promptGitCloneDialog(QWidget *parent);
std::optional<GitNewBranchRequest> promptGitNewBranchDialog(QWidget *parent, const QString &currentBranch);
std::optional<GitStashRequest> promptGitStashDialog(QWidget *parent);

/// Checks staged SQL files for syntax errors before committing.
QStringList checkStagedSqlSyntaxIssues(const QString &repoRoot,
                                       const QStringList &stagedPaths,
                                       quesail::DatabaseKind fallbackDialect = quesail::DatabaseKind::PostgreSQL);
