// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/table_crud_templates.hpp"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>
#include <cstdint>

class QPlainTextEdit;
class QWidget;

namespace quesail::ui {

/**
 * Adds multi-occurrence selection, highlight overlays, and single-undo batch
 * identifier rename to any QPlainTextEdit without changing Editor headers.
 */
class EditorMultiEditController : public QObject {
    Q_OBJECT

public:
    explicit EditorMultiEditController(QPlainTextEdit *editor, QObject *parent = nullptr);
    ~EditorMultiEditController() override;

    QPlainTextEdit *editor() const { return editor_.data(); }
    QString currentTargetWord() const { return targetWord_; }
    QVector<SqlWordOccurrence> currentOccurrences() const { return occurrences_; }
    int highlightCount() const { return int(occurrences_.size()); }

    /**
     * Selects the identifier under the cursor (if nothing is selected) or jumps
     * to the next occurrence (wrapping around), highlighting all matches.
     */
    bool selectNextOccurrence(bool caseSensitive = false);

    /**
     * Clears any active occurrence highlight overlays managed by this controller.
     */
    void clearHighlights();

    /**
     * Replaces all whole-word occurrences of the active/cursor word with `newName`
     * inside a single QTextCursor undo/redo edit block. Returns replacement count.
     */
    int renameAllOccurrences(const QString &newName, bool caseSensitive = false);

    /**
     * Opens a themed modal dialog showing the active word, match count, replacement
     * input, and case-sensitivity toggle, executing renameAllOccurrences on accept.
     */
    bool openRenameAllDialog(QWidget *parent = nullptr);

    /**
     * Re-applies highlight overlays using the currently active theme tokens.
     */
    void refreshHighlights();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QString resolveActiveWord(bool *hadSelection = nullptr) const;
    void applyHighlights(const QVector<SqlWordOccurrence> &matches, int activeIndex = -1);

    QPointer<QPlainTextEdit> editor_;
    QString targetWord_;
    QVector<SqlWordOccurrence> occurrences_;
    bool caseSensitive_ = false;
    bool internalEdit_ = false;
    bool hasAppliedSelections_ = false;
    std::uint64_t appliedThemeGen_ = 0;
};

} // namespace quesail::ui
