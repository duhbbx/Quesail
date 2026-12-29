// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

enum class TextDiffRowKind { Equal, Added, Removed, Modified };

struct TextDiffRow {
    int leftLine = 0;   // 1-based; 0 means blank padding
    int rightLine = 0;  // 1-based; 0 means blank padding
    QString leftText;
    QString rightText;
    TextDiffRowKind kind = TextDiffRowKind::Equal;
};

enum class TextDiffHunkKind { Added, Modified, Deleted };

struct TextDiffHunk {
    int oldStart = 1; // 1-based (0 if pure addition at start)
    int oldCount = 0;
    int newStart = 1; // 1-based (0 if pure deletion at start)
    int newCount = 0;
    QStringList oldLines;
    QStringList newLines;
    TextDiffHunkKind kind = TextDiffHunkKind::Modified;
};

struct GitTextDiffResult {
    QVector<TextDiffRow> rows;
    QVector<TextDiffHunk> hunks;
    int addedLines = 0;
    int removedLines = 0;
};

GitTextDiffResult computeTextLineDiff(const QString &oldText,
                                      const QString &newText,
                                      bool ignoreWhitespace = false);

/// Builds a valid `--unidiff-zero` unified patch for staging/unstaging a single hunk via `git apply --cached`.
QString buildHunkUnifiedPatch(const QString &relativePath, const TextDiffHunk &hunk);

/// Reverts a single hunk inside `currentText`, returning the updated text.
QString revertHunkInText(const QString &currentText, const TextDiffHunk &hunk);

struct GitScriptDialectRule {
    QString pattern;
    QString dialectKey;
    QString database;
    QString schema;
};

struct GitRepoScriptConfig {
    QVector<GitScriptDialectRule> rules;
    QString defaultDialectKey;
};

GitRepoScriptConfig loadGitRepoScriptConfig(const QString &repoRoot);
bool saveGitRepoScriptConfig(const QString &repoRoot,
                             const GitRepoScriptConfig &config,
                             QString *errorOut = nullptr);
std::optional<GitScriptDialectRule> matchGitScriptRule(const GitRepoScriptConfig &config,
                                                       const QString &relativePath);

} // namespace quesail
