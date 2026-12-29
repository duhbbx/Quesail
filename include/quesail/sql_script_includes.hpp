// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "sql.hpp"

#include <QString>
#include <QStringList>
#include <optional>

namespace quesail {

struct ScriptIncludeMatch {
    QString target;
    QString directive;
    int startOffset = -1;
    int endOffset = -1;
    int targetStart = -1;
    int targetEnd = -1;
    bool preferCurrentDir = false;
    bool inlineTemplate = false;
};

struct EditorScriptIncludeOptions {
    QString currentScriptPath;
    QStringList searchRoots;
    sql::Dialect dialect = sql::Dialect::MySQL;
    int maxDepth = 16;
    int maxIncludedFiles = 64;
    qint64 maxTotalBytes = 4 * 1024 * 1024;
    bool emitSourceComments = false;
};

struct EditorScriptExpansionResult {
    QString sql;
    QStringList includedFiles;
};

bool mayHaveEditorScriptIncludes(const QString &sql);

std::optional<ScriptIncludeMatch> parseScriptIncludeAtPosition(const QString &sql, int cursorOffset);

QString resolveEditorScriptIncludePath(const QString &target,
                                       const QString &currentScriptPath,
                                       const QStringList &searchRoots,
                                       bool preferCurrentDir = false);

EditorScriptExpansionResult expandEditorScriptIncludes(const QString &inputSql,
                                                       const EditorScriptIncludeOptions &options = {});

QStringList listAvailableScriptIncludePaths(const QString &currentScriptPath,
                                            const QStringList &searchRoots,
                                            int maxResults = 200);

} // namespace quesail
