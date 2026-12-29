// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql_script_includes.hpp"
#include "quesail/sql/compiler/dialect.hpp"

#include <QString>
#include <functional>

class QMenu;
class QWidget;
class SqlEditor;

namespace quesail::ui {

QString formatScriptIncludeReference(const QString &targetAbsPath,
                                     const QString &repoRoot,
                                     const QString &currentScriptPath);

void appendScriptIncludeContextMenuActions(SqlEditor *editor, QMenu &menu, int position);

void showExpandedScriptPreviewDialog(QWidget *parent,
                                     const QString &sql,
                                     const quesail::EditorScriptIncludeOptions &options,
                                     quesail::sql::compiler::Dialect highlightDialect,
                                     const std::function<QString(const QString &)> &snippetExpander,
                                     const std::function<void(const QString &)> &openFileCallback,
                                     const std::function<void(const QString &)> &openInNewTabCallback);

} // namespace quesail::ui
