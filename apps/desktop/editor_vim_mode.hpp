// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QChar>
#include <QObject>
#include <QPointer>
#include <QString>

class QKeyEvent;
class QPlainTextEdit;

namespace quesail::ui {

class EditorVimController final : public QObject {
    Q_OBJECT
public:
    enum class Mode {
        Normal,
        Insert,
        Visual,
        VisualLine,
        PendingReplace,
        PendingOperator,
    };

    explicit EditorVimController(QPlainTextEdit *editor, bool enabled = true, QObject *parent = nullptr);
    ~EditorVimController() override;

    bool isEnabled() const { return enabled_; }
    void setEnabled(bool enabled);

    Mode mode() const { return mode_; }
    void setMode(Mode mode);
    QString modeLabel() const;

    QString yankBuffer() const { return yankBuffer_; }
    bool yankIsLinewise() const { return yankIsLinewise_; }
    int pendingCount() const { return count_; }
    QChar pendingOperator() const { return pendingOp_; }

    /// Installs (if missing) or updates the EditorVimController attached to `editor`.
    static EditorVimController *attachOrUpdate(QPlainTextEdit *editor, bool enabled);
    static EditorVimController *find(QPlainTextEdit *editor);
    /// Attaches/updates Vim mode on every open SqlEditor across top-level windows.
    static void applyVimModeToAllEditors(bool enabled);

signals:
    void modeChanged(const QString &label);
    void searchRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    bool handleKeyPress(QKeyEvent *event);
    bool handlePendingReplace(QKeyEvent *event);
    bool handlePendingOperator(QKeyEvent *event);
    bool handleVisualKey(QKeyEvent *event);
    bool handleNormalKey(QKeyEvent *event);
    bool applyMotion(QChar motion, int count, bool keepAnchor);
    void deleteSelection(bool yank);
    void yankSelection();
    void deleteCurrentLines(int count, bool enterInsert);
    void yankCurrentLines(int count);
    void pasteText(bool afterCursor);
    void resetPending();
    void updateCursorAppearance();
    void emitModeLabel();
    int effectiveCount() const { return count_ > 0 ? count_ : 1; }
    bool isVisualMode() const { return mode_ == Mode::Visual || mode_ == Mode::VisualLine; }
    void selectCurrentVisualLine(int startPos, int endPos);

    QPointer<QPlainTextEdit> editor_;
    bool enabled_ = false;
    Mode mode_ = Mode::Normal;
    QChar pendingOp_;
    int count_ = 0;
    QString yankBuffer_;
    bool yankIsLinewise_ = false;
    int visualAnchorPos_ = 0;
    int savedCursorWidth_ = 1;
};

} // namespace quesail::ui
