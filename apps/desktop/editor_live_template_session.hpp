// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql_live_templates.hpp"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QVector>
#include <functional>

class QModelIndex;
class QPlainTextEdit;
struct EditorCompletionResult;

namespace quesail::ui {

/**
 * Installs AutoReplace (Space/Tab), Live Template (Tab), and Postfix expansion
 * with multi-tab-stop navigation, live mirrored edits, two-step undo for Space
 * triggers, and completion-popup fusion onto any QPlainTextEdit / SqlEditor.
 */
class SqlLiveTemplateController final : public QObject {
    Q_OBJECT

public:
    struct EditorContext {
        quesail::DatabaseKind dialect = quesail::DatabaseKind::PostgreSQL;
        QString database;
        QString schema;
        QString user;
    };

    static SqlLiveTemplateController *install(
        QPlainTextEdit *editor,
        std::function<quesail::DatabaseKind()> dialectProvider);
    static SqlLiveTemplateController *install(
        QPlainTextEdit *editor,
        std::function<EditorContext()> contextProvider);
    static SqlLiveTemplateController *forEditor(const QPlainTextEdit *editor);

    bool tryExpandAtCursor(bool viaSpace = false);
    bool advanceTabStop(bool forward = true);
    void endSession(bool jumpToEnd = false);

    void augmentCompletions(EditorCompletionResult &result);
    bool tryAcceptCompletion(const QModelIndex &index);

    bool isSessionActive() const { return active_; }
    int activeGroupIndex() const { return activeGroupIdx_; }
    int groupCount() const { return int(groups_.size()); }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    SqlLiveTemplateController(QPlainTextEdit *editor,
                              std::function<EditorContext()> contextProvider);
    quesail::LiveTemplateContext buildExpansionContext() const;
    bool applyExpansion(const quesail::TemplateExpansionResult &res, bool twoStepSpaceUndo);
    void selectActiveGroup();
    void onContentsChange(int position, int charsRemoved, int charsAdded);
    void updateHighlights();
    bool completionPopupVisible() const;

    struct LiveSpan {
        int start = 0;
        int length = 0;
    };
    struct LiveGroup {
        int index = 0;
        QVector<LiveSpan> spans;
    };

    QPointer<QPlainTextEdit> editor_;
    std::function<EditorContext()> contextProvider_;
    QHash<QString, quesail::SqlLiveTemplate> pendingCompletionTemplates_;
    QVector<LiveGroup> groups_;
    int activeGroupIdx_ = -1;
    int endOffset_ = 0;
    bool active_ = false;
    bool mutating_ = false;
};

} // namespace quesail::ui
