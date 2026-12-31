// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"

#include <QVector>
#include <functional>

class QPlainTextEdit;
class SourcePane;

namespace quesail::ui {

struct CompileErrorLocation {
    int line = 0;        // 1-based line number (> 0)
    int column = 0;      // 1-based column number (0 if unspecified)
    int blockIndex = -1; // 0-based line index inside diagnostic text
    QString summary;
};

QVector<CompileErrorLocation> parseCompileErrorLocations(const QString &text);

bool jumpSourcePaneToLocation(SourcePane *pane, int line, int column = 0);
void scheduleSourcePaneLocationJump(SourcePane *pane, int line, int column = 0);
void applyPendingSourcePaneJump(SourcePane *pane);

QVector<DatabaseErrorJumpTarget> buildCompileErrorJumpTargets(
    const QString &errorText,
    std::function<void(int line, int column)> openAtLocation);

void installClickableCompileErrorLinks(
    QPlainTextEdit *editor,
    std::function<void(int line, int column)> onLocationClicked);

void refreshClickableCompileErrorLinks(QPlainTextEdit *editor);

} // namespace quesail::ui
