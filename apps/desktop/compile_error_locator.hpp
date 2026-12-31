// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"

#include <QHash>
#include <QPair>
#include <QStringList>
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

struct BatchCompileSummaryEntry {
    quesail::CatalogNode node;
    QString displayName;
    QString errorText;
};

struct BatchCompileSummaryBlockTarget {
    int entryIndex = -1;
    int line = 0;
    int column = 0;
};

struct BatchCompileSummaryDoc {
    QString text;
    QHash<int, BatchCompileSummaryBlockTarget> blockTargets;
};

struct CompileErrorCalibrationContext {
    quesail::DatabaseKind driver = quesail::DatabaseKind::Unknown;
    QString objectKind;       // "procedure", "function", "view", "materializedView", "trigger", "package", "packageBody"
    QString fullDdlText;      // full DDL (trigger composeFullDdl if in body mode, else editorText)
    QString editorText;       // text currently shown in SqlEditor
    QString serverDebugSql;   // optional baseline.debugSql (e.g., ALL_SOURCE) for header line delta detection
    bool triggerBodyMode = false;
    QString errorText;        // single or multi-line diagnostic/error text
};

struct CalibratedCompileLocation {
    int line = 0;             // 1-based line in editorText (or fullDdlText if requiresFullDdlMode)
    int column = 0;           // 1-based column (0 if unspecified)
    int highlightLength = 0;  // > 0 when anchored to a matched error symbol token
    bool requiresFullDdlMode = false;
    QString matchedToken;
};

QVector<CompileErrorLocation> parseCompileErrorLocations(const QString &text);
QStringList extractCompileErrorTokens(const QString &errorText);
bool isPostgresPlPgSqlBodyRelativeError(const QString &errorText);
CalibratedCompileLocation calibrateCompileErrorLocation(
    int rawLine, int rawColumn, const CompileErrorCalibrationContext &ctx);

BatchCompileSummaryDoc buildBatchCompileSummaryDocument(
    int attempted, int succeeded, int failed, bool cancelled,
    const QVector<BatchCompileSummaryEntry> &failedEntries);

bool jumpSourcePaneToLocation(SourcePane *pane, int line, int column = 0,
                              const QString &errorContext = {});
void scheduleSourcePaneLocationJump(SourcePane *pane, int line, int column = 0,
                                    const QString &errorContext = {});
void applyPendingSourcePaneJump(SourcePane *pane);

QVector<DatabaseErrorJumpTarget> buildCompileErrorJumpTargets(
    const QString &errorText,
    std::function<void(int line, int column)> openAtLocation);

void installClickableCompileErrorLinks(
    QPlainTextEdit *editor,
    std::function<void(int line, int column)> onLocationClicked);

void setCustomCompileErrorBlockLinks(
    QPlainTextEdit *editor,
    const QHash<int, QPair<int, int>> &blockLocations,
    std::function<void(int blockNumber, int line, int column)> onBlockClicked);

void clearCustomCompileErrorBlockLinks(QPlainTextEdit *editor);

void refreshClickableCompileErrorLinks(QPlainTextEdit *editor);

} // namespace quesail::ui
