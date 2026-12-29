// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_vim_mode.hpp"

#include "editor.hpp"
#include "quesail/keymap_presets.hpp"

#include <QApplication>
#include <QEvent>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QKeySequence>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTextCursor>

namespace quesail::ui {
namespace {

constexpr const char *kVimControllerName = "quesailEditorVimController";

bool isWordChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

int findWordForward(const QString &text, int pos) {
    const int n = int(text.size());
    int i = qBound(0, pos, n);
    if (i >= n)
        return n;
    if (isWordChar(text.at(i))) {
        while (i < n && isWordChar(text.at(i)))
            ++i;
    } else if (!text.at(i).isSpace()) {
        while (i < n && !isWordChar(text.at(i)) && !text.at(i).isSpace())
            ++i;
    }
    while (i < n && text.at(i).isSpace())
        ++i;
    return i;
}

int findWordBackward(const QString &text, int pos) {
    const int n = int(text.size());
    int i = qBound(0, pos, n);
    if (i <= 0)
        return 0;
    --i;
    while (i > 0 && text.at(i).isSpace())
        --i;
    if (isWordChar(text.at(i))) {
        while (i > 0 && isWordChar(text.at(i - 1)))
            --i;
    } else if (!text.at(i).isSpace()) {
        while (i > 0 && !isWordChar(text.at(i - 1)) && !text.at(i - 1).isSpace())
            --i;
    }
    return i;
}

int findWordEnd(const QString &text, int pos) {
    const int n = int(text.size());
    if (n == 0)
        return 0;
    int i = qBound(0, pos, n - 1);
    if (i + 1 < n)
        ++i;
    while (i < n && text.at(i).isSpace())
        ++i;
    if (i >= n)
        return n - 1;
    if (isWordChar(text.at(i))) {
        while (i + 1 < n && isWordChar(text.at(i + 1)))
            ++i;
    } else {
        while (i + 1 < n && !isWordChar(text.at(i + 1)) && !text.at(i + 1).isSpace())
            ++i;
    }
    return i;
}

QString sequenceFromKeyEvent(QKeyEvent *event) {
    const Qt::KeyboardModifiers mods = event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
    const int key = event->key();
    if (key == 0 || key == Qt::Key_unknown || key == Qt::Key_Shift ||
        key == Qt::Key_Control || key == Qt::Key_Alt || key == Qt::Key_Meta) {
        return {};
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QKeySequence(QKeyCombination(mods, Qt::Key(key))).toString(QKeySequence::PortableText);
#else
    return QKeySequence(int(mods) | key).toString(QKeySequence::PortableText);
#endif
}

int lineFirstNonBlankPos(const QTextBlock &block) {
    if (!block.isValid())
        return 0;
    const QString text = block.text();
    int col = 0;
    while (col < int(text.size()) && text.at(col).isSpace())
        ++col;
    return block.position() + col;
}

int blockLastContentPos(const QTextBlock &block, bool allowLineEnd) {
    if (!block.isValid())
        return 0;
    const int len = qMax(0, block.length() - 1);
    if (allowLineEnd || len == 0)
        return block.position() + len;
    return block.position() + len - 1;
}

} // namespace

EditorVimController::EditorVimController(QPlainTextEdit *editor, bool enabled, QObject *parent)
    : QObject(parent ? parent : editor), editor_(editor) {
    setObjectName(QString::fromLatin1(kVimControllerName));
    if (editor_) {
        savedCursorWidth_ = qMax(1, editor_->cursorWidth());
        editor_->installEventFilter(this);
    }
    setEnabled(enabled);
}

EditorVimController::~EditorVimController() = default;

EditorVimController *EditorVimController::find(QPlainTextEdit *editor) {
    if (!editor)
        return nullptr;
    return editor->findChild<EditorVimController *>(QString::fromLatin1(kVimControllerName),
                                                      Qt::FindDirectChildrenOnly);
}

EditorVimController *EditorVimController::attachOrUpdate(QPlainTextEdit *editor, bool enabled) {
    if (!editor)
        return nullptr;
    auto *controller = find(editor);
    if (!controller) {
        if (!enabled)
            return nullptr;
        controller = new EditorVimController(editor, true, editor);
        return controller;
    }
    controller->setEnabled(enabled);
    return controller;
}

void EditorVimController::applyVimModeToAllEditors(bool enabled) {
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget *top : topLevels) {
        if (!top)
            continue;
        const auto editors = top->findChildren<SqlEditor *>();
        for (SqlEditor *ed : editors)
            attachOrUpdate(ed, enabled);
    }
}

void EditorVimController::setEnabled(bool enabled) {
    if (enabled_ == enabled && editor_ && editor_->property("vimModeActive").toBool() == enabled)
        return;
    enabled_ = enabled;
    resetPending();
    mode_ = enabled_ ? Mode::Normal : Mode::Insert;
    if (editor_)
        editor_->setProperty("vimModeActive", enabled_);
    updateCursorAppearance();
    emitModeLabel();
}

void EditorVimController::setMode(Mode mode) {
    if (mode_ == mode)
        return;
    mode_ = mode;
    updateCursorAppearance();
    emitModeLabel();
}

QString EditorVimController::modeLabel() const {
    if (!enabled_)
        return {};
    switch (mode_) {
    case Mode::Normal:
        return count_ > 0 ? QStringLiteral("NORMAL (%1)").arg(count_) : QStringLiteral("NORMAL");
    case Mode::Insert:
        return QStringLiteral("INSERT");
    case Mode::Visual:
        return QStringLiteral("VISUAL");
    case Mode::VisualLine:
        return QStringLiteral("V-LINE");
    case Mode::PendingReplace:
        return QStringLiteral("REPLACE");
    case Mode::PendingOperator:
        return QStringLiteral("NORMAL (%1%2)")
            .arg(count_ > 0 ? QString::number(count_) : QString(),
                 pendingOp_.isNull() ? QString() : QString(pendingOp_));
    }
    return QStringLiteral("NORMAL");
}

void EditorVimController::resetPending() {
    pendingOp_ = QChar();
    count_ = 0;
}

void EditorVimController::emitModeLabel() {
    emit modeChanged(modeLabel());
}

void EditorVimController::updateCursorAppearance() {
    if (!editor_)
        return;
    if (!enabled_ || mode_ == Mode::Insert) {
        editor_->setCursorWidth(savedCursorWidth_);
        return;
    }
    const QFontMetrics fm(editor_->font());
    const int charWidth = qBound(6, fm.horizontalAdvance(QLatin1Char('M')), 18);
    editor_->setCursorWidth(charWidth);
}

bool EditorVimController::eventFilter(QObject *watched, QEvent *event) {
    if (!enabled_ || watched != editor_ || !event || event->type() != QEvent::KeyPress)
        return QObject::eventFilter(watched, event);
    if (editor_->isReadOnly())
        return QObject::eventFilter(watched, event);
    auto *keyEvent = static_cast<QKeyEvent *>(event);
    if (handleKeyPress(keyEvent)) {
        keyEvent->accept();
        return true;
    }
    return QObject::eventFilter(watched, event);
}

bool EditorVimController::handleKeyPress(QKeyEvent *event) {
    if (!editor_)
        return false;

    const int key = event->key();
    const Qt::KeyboardModifiers mods = event->modifiers();
    const bool hasCtrlOrMeta = mods.testFlag(Qt::ControlModifier) || mods.testFlag(Qt::MetaModifier);
    const bool hasAlt = mods.testFlag(Qt::AltModifier);

    // Escape always returns to Normal mode.
    if (key == Qt::Key_Escape) {
        QTextCursor cursor = editor_->textCursor();
        const Mode prev = mode_;
        resetPending();
        if (prev == Mode::Insert) {
            if (cursor.positionInBlock() > 0)
                cursor.movePosition(QTextCursor::Left);
            editor_->setTextCursor(cursor);
        } else if (prev == Mode::Visual || prev == Mode::VisualLine) {
            cursor.setPosition(cursor.position());
            editor_->setTextCursor(cursor);
        }
        mode_ = Mode::Normal;
        updateCursorAppearance();
        emitModeLabel();
        return true;
    }

    // In Insert mode, let normal typing/shortcuts through.
    if (mode_ == Mode::Insert)
        return false;

    // Redo with Ctrl+R in Normal mode.
    if (mode_ == Mode::Normal && mods.testFlag(Qt::ControlModifier) && !hasAlt && key == Qt::Key_R) {
        resetPending();
        editor_->redo();
        emitModeLabel();
        return true;
    }

    // Allow global Ctrl/Cmd/Alt/Function shortcuts through cleanly.
    if (hasCtrlOrMeta || hasAlt || (key >= Qt::Key_F1 && key <= Qt::Key_F35)) {
        const QString seq = sequenceFromKeyEvent(event);
        if (shouldAllowGlobalShortcutInMode(seq, mode_ == Mode::Normal, false))
            return false;
    }

    if (mode_ == Mode::PendingReplace)
        return handlePendingReplace(event);
    if (mode_ == Mode::PendingOperator)
        return handlePendingOperator(event);
    if (isVisualMode())
        return handleVisualKey(event);
    return handleNormalKey(event);
}

bool EditorVimController::handlePendingReplace(QKeyEvent *event) {
    const QString text = event->text();
    resetPending();
    mode_ = Mode::Normal;
    if (text.size() == 1) {
        const QChar ch = text.at(0);
        if (!ch.isNull() && ch != QLatin1Char('\r') && ch != QLatin1Char('\n')) {
            QTextCursor cursor = editor_->textCursor();
            const QTextBlock block = cursor.block();
            if (block.isValid() && cursor.position() < block.position() + block.length() - 1) {
                cursor.beginEditBlock();
                cursor.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor);
                cursor.insertText(text);
                cursor.movePosition(QTextCursor::Left);
                cursor.endEditBlock();
                editor_->setTextCursor(cursor);
            }
        }
    }
    updateCursorAppearance();
    emitModeLabel();
    return true;
}

bool EditorVimController::handlePendingOperator(QKeyEvent *event) {
    const QString text = event->text();
    if (text.isEmpty())
        return true;
    const QChar ch = text.at(0);

    // Numeric count between operator and motion (e.g., d2w).
    if (ch.isDigit() && !(ch == QLatin1Char('0') && count_ == 0)) {
        const int digit = ch.digitValue();
        if (count_ < 1000)
            count_ = count_ * 10 + digit;
        emitModeLabel();
        return true;
    }

    const QChar op = pendingOp_;
    const int n = effectiveCount();
    resetPending();

    if (op == QLatin1Char('g')) {
        mode_ = Mode::Normal;
        if (ch == QLatin1Char('g')) {
            QTextCursor cursor = editor_->textCursor();
            cursor.movePosition(QTextCursor::Start);
            if (n > 1)
                cursor.movePosition(QTextCursor::Down, QTextCursor::MoveAnchor, n - 1);
            editor_->setTextCursor(cursor);
        }
        updateCursorAppearance();
        emitModeLabel();
        return true;
    }

    if (op == QLatin1Char('d')) {
        if (ch == QLatin1Char('d')) {
            deleteCurrentLines(n, false);
        } else if (ch == QLatin1Char('w')) {
            QTextCursor cursor = editor_->textCursor();
            const QString docText = editor_->toPlainText();
            int endPos = cursor.position();
            for (int i = 0; i < n; ++i)
                endPos = findWordForward(docText, endPos);
            cursor.setPosition(endPos, QTextCursor::KeepAnchor);
            yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            yankIsLinewise_ = false;
            cursor.removeSelectedText();
            editor_->setTextCursor(cursor);
        } else if (ch == QLatin1Char('$')) {
            QTextCursor cursor = editor_->textCursor();
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            yankIsLinewise_ = false;
            cursor.removeSelectedText();
            editor_->setTextCursor(cursor);
        } else if (ch == QLatin1Char('0')) {
            QTextCursor cursor = editor_->textCursor();
            cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
            yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            yankIsLinewise_ = false;
            cursor.removeSelectedText();
            editor_->setTextCursor(cursor);
        }
        mode_ = Mode::Normal;
        updateCursorAppearance();
        emitModeLabel();
        return true;
    }

    if (op == QLatin1Char('y')) {
        if (ch == QLatin1Char('y')) {
            yankCurrentLines(n);
        } else if (ch == QLatin1Char('w')) {
            QTextCursor cursor = editor_->textCursor();
            const QString docText = editor_->toPlainText();
            int endPos = cursor.position();
            for (int i = 0; i < n; ++i)
                endPos = findWordForward(docText, endPos);
            cursor.setPosition(endPos, QTextCursor::KeepAnchor);
            yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            yankIsLinewise_ = false;
        } else if (ch == QLatin1Char('$')) {
            QTextCursor cursor = editor_->textCursor();
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            yankIsLinewise_ = false;
        }
        mode_ = Mode::Normal;
        updateCursorAppearance();
        emitModeLabel();
        return true;
    }

    if (op == QLatin1Char('c')) {
        if (ch == QLatin1Char('c')) {
            deleteCurrentLines(n, true);
            mode_ = Mode::Insert;
        } else if (ch == QLatin1Char('w')) {
            QTextCursor cursor = editor_->textCursor();
            const QString docText = editor_->toPlainText();
            int endPos = cursor.position();
            for (int i = 0; i < n; ++i)
                endPos = findWordForward(docText, endPos);
            cursor.setPosition(endPos, QTextCursor::KeepAnchor);
            yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            yankIsLinewise_ = false;
            cursor.removeSelectedText();
            editor_->setTextCursor(cursor);
            mode_ = Mode::Insert;
        } else if (ch == QLatin1Char('$')) {
            QTextCursor cursor = editor_->textCursor();
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            yankIsLinewise_ = false;
            cursor.removeSelectedText();
            editor_->setTextCursor(cursor);
            mode_ = Mode::Insert;
        } else {
            mode_ = Mode::Normal;
        }
        updateCursorAppearance();
        emitModeLabel();
        return true;
    }

    mode_ = Mode::Normal;
    updateCursorAppearance();
    emitModeLabel();
    return true;
}

void EditorVimController::selectCurrentVisualLine(int anchorPos, int activePos) {
    if (!editor_)
        return;
    QTextCursor cAnchor = editor_->textCursor();
    cAnchor.setPosition(anchorPos);
    QTextCursor cActive = editor_->textCursor();
    cActive.setPosition(activePos);
    const int startBlockPos = qMin(cAnchor.block().position(), cActive.block().position());
    QTextBlock endBlock = (cActive.block().position() >= cAnchor.block().position())
                              ? cActive.block()
                              : cAnchor.block();
    int endPos = endBlock.position() + qMax(0, endBlock.length() - 1);
    if (endBlock.next().isValid())
        endPos = endBlock.next().position();
    QTextCursor sel = editor_->textCursor();
    sel.setPosition(startBlockPos);
    sel.setPosition(endPos, QTextCursor::KeepAnchor);
    editor_->setTextCursor(sel);
}

bool EditorVimController::handleVisualKey(QKeyEvent *event) {
    const QString text = event->text();
    if (text.isEmpty()) {
        const int key = event->key();
        if (key == Qt::Key_Left)
            return applyMotion(QLatin1Char('h'), effectiveCount(), true);
        if (key == Qt::Key_Down)
            return applyMotion(QLatin1Char('j'), effectiveCount(), true);
        if (key == Qt::Key_Up)
            return applyMotion(QLatin1Char('k'), effectiveCount(), true);
        if (key == Qt::Key_Right)
            return applyMotion(QLatin1Char('l'), effectiveCount(), true);
        return false;
    }

    const QChar ch = text.at(0);
    if (ch.isDigit() && !(ch == QLatin1Char('0') && count_ == 0)) {
        if (count_ < 1000)
            count_ = count_ * 10 + ch.digitValue();
        emitModeLabel();
        return true;
    }

    if (ch == QLatin1Char('v') && mode_ == Mode::Visual) {
        QTextCursor c = editor_->textCursor();
        c.setPosition(c.position());
        editor_->setTextCursor(c);
        resetPending();
        setMode(Mode::Normal);
        return true;
    }
    if (ch == QLatin1Char('V') && mode_ == Mode::VisualLine) {
        QTextCursor c = editor_->textCursor();
        c.setPosition(c.position());
        editor_->setTextCursor(c);
        resetPending();
        setMode(Mode::Normal);
        return true;
    }
    if (ch == QLatin1Char('v')) {
        setMode(Mode::Visual);
        return true;
    }
    if (ch == QLatin1Char('V')) {
        setMode(Mode::VisualLine);
        selectCurrentVisualLine(visualAnchorPos_, editor_->textCursor().position());
        return true;
    }
    if (ch == QLatin1Char('d') || ch == QLatin1Char('x')) {
        deleteSelection(true);
        resetPending();
        setMode(Mode::Normal);
        return true;
    }
    if (ch == QLatin1Char('y')) {
        yankSelection();
        resetPending();
        setMode(Mode::Normal);
        return true;
    }
    if (ch == QLatin1Char('c')) {
        deleteSelection(true);
        resetPending();
        setMode(Mode::Insert);
        return true;
    }
    if (ch == QLatin1Char('g')) {
        // Support gg inside visual mode without switching out to Normal.
        QTextCursor cursor = editor_->textCursor();
        cursor.setPosition(0, QTextCursor::KeepAnchor);
        if (mode_ == Mode::VisualLine)
            selectCurrentVisualLine(visualAnchorPos_, 0);
        else
            editor_->setTextCursor(cursor);
        resetPending();
        emitModeLabel();
        return true;
    }

    const int n = effectiveCount();
    resetPending();
    if (applyMotion(ch, n, true)) {
        if (mode_ == Mode::VisualLine)
            selectCurrentVisualLine(visualAnchorPos_, editor_->textCursor().position());
        emitModeLabel();
        return true;
    }
    return true;
}

bool EditorVimController::handleNormalKey(QKeyEvent *event) {
    const int key = event->key();
    const QString text = event->text();

    // Arrow keys work as h/j/k/l in Normal mode.
    if (text.isEmpty()) {
        const int n = effectiveCount();
        if (key == Qt::Key_Left) {
            resetPending();
            applyMotion(QLatin1Char('h'), n, false);
            emitModeLabel();
            return true;
        }
        if (key == Qt::Key_Down) {
            resetPending();
            applyMotion(QLatin1Char('j'), n, false);
            emitModeLabel();
            return true;
        }
        if (key == Qt::Key_Up) {
            resetPending();
            applyMotion(QLatin1Char('k'), n, false);
            emitModeLabel();
            return true;
        }
        if (key == Qt::Key_Right) {
            resetPending();
            applyMotion(QLatin1Char('l'), n, false);
            emitModeLabel();
            return true;
        }
        return false;
    }

    const QChar ch = text.at(0);
    if (ch.isDigit() && !(ch == QLatin1Char('0') && count_ == 0)) {
        if (count_ < 1000)
            count_ = count_ * 10 + ch.digitValue();
        emitModeLabel();
        return true;
    }

    // Operators waiting for motion / doubled key.
    if (ch == QLatin1Char('d') || ch == QLatin1Char('y') || ch == QLatin1Char('c') || ch == QLatin1Char('g')) {
        pendingOp_ = ch;
        setMode(Mode::PendingOperator);
        return true;
    }

    const int n = effectiveCount();

    if (ch == QLatin1Char('i')) {
        resetPending();
        setMode(Mode::Insert);
        return true;
    }
    if (ch == QLatin1Char('a')) {
        resetPending();
        QTextCursor cursor = editor_->textCursor();
        if (cursor.position() < blockLastContentPos(cursor.block(), true))
            cursor.movePosition(QTextCursor::Right);
        editor_->setTextCursor(cursor);
        setMode(Mode::Insert);
        return true;
    }
    if (ch == QLatin1Char('I')) {
        resetPending();
        QTextCursor cursor = editor_->textCursor();
        cursor.setPosition(lineFirstNonBlankPos(cursor.block()));
        editor_->setTextCursor(cursor);
        setMode(Mode::Insert);
        return true;
    }
    if (ch == QLatin1Char('A')) {
        resetPending();
        QTextCursor cursor = editor_->textCursor();
        cursor.movePosition(QTextCursor::EndOfBlock);
        editor_->setTextCursor(cursor);
        setMode(Mode::Insert);
        return true;
    }
    if (ch == QLatin1Char('o')) {
        resetPending();
        QTextCursor cursor = editor_->textCursor();
        cursor.beginEditBlock();
        cursor.movePosition(QTextCursor::EndOfBlock);
        cursor.insertBlock();
        cursor.endEditBlock();
        editor_->setTextCursor(cursor);
        setMode(Mode::Insert);
        return true;
    }
    if (ch == QLatin1Char('O')) {
        resetPending();
        QTextCursor cursor = editor_->textCursor();
        cursor.beginEditBlock();
        cursor.movePosition(QTextCursor::StartOfBlock);
        cursor.insertBlock();
        cursor.movePosition(QTextCursor::Up);
        cursor.endEditBlock();
        editor_->setTextCursor(cursor);
        setMode(Mode::Insert);
        return true;
    }
    if (ch == QLatin1Char('x')) {
        resetPending();
        QTextCursor cursor = editor_->textCursor();
        const int maxEnd = cursor.block().position() + qMax(0, cursor.block().length() - 1);
        const int delCount = qMin(n, qMax(0, maxEnd - cursor.position()));
        if (delCount > 0) {
            cursor.setPosition(cursor.position() + delCount, QTextCursor::KeepAnchor);
            yankBuffer_ = cursor.selectedText();
            yankIsLinewise_ = false;
            cursor.removeSelectedText();
            editor_->setTextCursor(cursor);
        }
        emitModeLabel();
        return true;
    }
    if (ch == QLatin1Char('r')) {
        resetPending();
        setMode(Mode::PendingReplace);
        return true;
    }
    if (ch == QLatin1Char('p')) {
        resetPending();
        pasteText(true);
        emitModeLabel();
        return true;
    }
    if (ch == QLatin1Char('P')) {
        resetPending();
        pasteText(false);
        emitModeLabel();
        return true;
    }
    if (ch == QLatin1Char('u')) {
        resetPending();
        for (int i = 0; i < n; ++i)
            editor_->undo();
        emitModeLabel();
        return true;
    }
    if (ch == QLatin1Char('v')) {
        resetPending();
        visualAnchorPos_ = editor_->textCursor().position();
        setMode(Mode::Visual);
        return true;
    }
    if (ch == QLatin1Char('V')) {
        resetPending();
        visualAnchorPos_ = editor_->textCursor().position();
        setMode(Mode::VisualLine);
        selectCurrentVisualLine(visualAnchorPos_, visualAnchorPos_);
        return true;
    }
    if (ch == QLatin1Char('/')) {
        resetPending();
        emitModeLabel();
        emit searchRequested();
        return true;
    }

    resetPending();
    if (ch == QLatin1Char('G')) {
        QTextCursor cursor = editor_->textCursor();
        if (n > 1) {
            cursor.movePosition(QTextCursor::Start);
            cursor.movePosition(QTextCursor::Down, QTextCursor::MoveAnchor, n - 1);
        } else {
            cursor.movePosition(QTextCursor::End);
            cursor.movePosition(QTextCursor::StartOfBlock);
        }
        editor_->setTextCursor(cursor);
        emitModeLabel();
        return true;
    }

    applyMotion(ch, n, false);
    emitModeLabel();
    return true;
}

bool EditorVimController::applyMotion(QChar motion, int count, bool keepAnchor) {
    if (!editor_)
        return false;
    QTextCursor cursor = editor_->textCursor();
    const QTextCursor::MoveMode moveMode = keepAnchor ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor;
    const QString docText = editor_->toPlainText();

    if (motion == QLatin1Char('h')) {
        for (int i = 0; i < count; ++i) {
            if (cursor.positionInBlock() > 0)
                cursor.movePosition(QTextCursor::Left, moveMode);
        }
    } else if (motion == QLatin1Char('l')) {
        for (int i = 0; i < count; ++i) {
            const int limit = blockLastContentPos(cursor.block(), keepAnchor);
            if (cursor.position() < limit)
                cursor.movePosition(QTextCursor::Right, moveMode);
        }
    } else if (motion == QLatin1Char('j')) {
        cursor.movePosition(QTextCursor::Down, moveMode, count);
    } else if (motion == QLatin1Char('k')) {
        cursor.movePosition(QTextCursor::Up, moveMode, count);
    } else if (motion == QLatin1Char('w')) {
        int pos = cursor.position();
        for (int i = 0; i < count; ++i)
            pos = findWordForward(docText, pos);
        cursor.setPosition(pos, moveMode);
    } else if (motion == QLatin1Char('b')) {
        int pos = cursor.position();
        for (int i = 0; i < count; ++i)
            pos = findWordBackward(docText, pos);
        cursor.setPosition(pos, moveMode);
    } else if (motion == QLatin1Char('e')) {
        int pos = cursor.position();
        for (int i = 0; i < count; ++i)
            pos = findWordEnd(docText, pos);
        cursor.setPosition(pos, moveMode);
    } else if (motion == QLatin1Char('0')) {
        cursor.movePosition(QTextCursor::StartOfBlock, moveMode);
    } else if (motion == QLatin1Char('^')) {
        cursor.setPosition(lineFirstNonBlankPos(cursor.block()), moveMode);
    } else if (motion == QLatin1Char('$')) {
        cursor.setPosition(blockLastContentPos(cursor.block(), keepAnchor), moveMode);
    } else if (motion == QLatin1Char('G')) {
        if (count > 1) {
            QTextCursor dest(editor_->document());
            dest.movePosition(QTextCursor::Down, QTextCursor::MoveAnchor, count - 1);
            cursor.setPosition(dest.position(), moveMode);
        } else {
            cursor.movePosition(QTextCursor::End, moveMode);
        }
    } else {
        return false;
    }

    editor_->setTextCursor(cursor);
    return true;
}

void EditorVimController::deleteSelection(bool yank) {
    if (!editor_)
        return;
    QTextCursor cursor = editor_->textCursor();
    if (!cursor.hasSelection())
        return;
    if (yank) {
        yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
        yankIsLinewise_ = (mode_ == Mode::VisualLine);
    }
    cursor.removeSelectedText();
    editor_->setTextCursor(cursor);
}

void EditorVimController::yankSelection() {
    if (!editor_)
        return;
    QTextCursor cursor = editor_->textCursor();
    if (!cursor.hasSelection())
        return;
    yankBuffer_ = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    yankIsLinewise_ = (mode_ == Mode::VisualLine);
    cursor.setPosition(cursor.selectionStart());
    editor_->setTextCursor(cursor);
}

void EditorVimController::deleteCurrentLines(int count, bool enterInsert) {
    if (!editor_)
        return;
    QTextCursor cursor = editor_->textCursor();
    QTextBlock startBlock = cursor.block();
    if (!startBlock.isValid())
        return;
    QTextBlock endBlock = startBlock;
    for (int i = 1; i < count && endBlock.next().isValid(); ++i)
        endBlock = endBlock.next();

    const int startPos = startBlock.position();
    int endPos = endBlock.position() + qMax(0, endBlock.length() - 1);
    QString captured;
    for (QTextBlock b = startBlock; b.isValid(); b = b.next()) {
        captured += b.text();
        captured += QLatin1Char('\n');
        if (b == endBlock)
            break;
    }
    yankBuffer_ = captured;
    yankIsLinewise_ = true;

    cursor.beginEditBlock();
    if (enterInsert) {
        cursor.setPosition(startPos);
        cursor.setPosition(endPos, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
    } else if (endBlock.next().isValid()) {
        cursor.setPosition(startPos);
        cursor.setPosition(endBlock.next().position(), QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
    } else if (startBlock.previous().isValid()) {
        const QTextBlock prev = startBlock.previous();
        cursor.setPosition(prev.position() + qMax(0, prev.length() - 1));
        cursor.setPosition(endPos, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
        cursor.movePosition(QTextCursor::StartOfBlock);
    } else {
        cursor.setPosition(startPos);
        cursor.setPosition(endPos, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
    }
    cursor.endEditBlock();
    editor_->setTextCursor(cursor);
}

void EditorVimController::yankCurrentLines(int count) {
    if (!editor_)
        return;
    QTextBlock b = editor_->textCursor().block();
    QString captured;
    for (int i = 0; i < count && b.isValid(); ++i, b = b.next()) {
        captured += b.text();
        captured += QLatin1Char('\n');
    }
    yankBuffer_ = captured;
    yankIsLinewise_ = true;
}

void EditorVimController::pasteText(bool afterCursor) {
    if (!editor_ || yankBuffer_.isEmpty())
        return;
    QTextCursor cursor = editor_->textCursor();
    cursor.beginEditBlock();
    if (yankIsLinewise_) {
        QString payload = yankBuffer_;
        if (payload.endsWith(QLatin1Char('\n')))
            payload.chop(1);
        if (afterCursor) {
            cursor.movePosition(QTextCursor::EndOfBlock);
            cursor.insertBlock();
            const int startOfInserted = cursor.position();
            cursor.insertText(payload);
            cursor.setPosition(startOfInserted);
        } else {
            cursor.movePosition(QTextCursor::StartOfBlock);
            const int startOfInserted = cursor.position();
            cursor.insertText(payload);
            cursor.insertBlock();
            cursor.setPosition(startOfInserted);
        }
    } else {
        if (afterCursor && cursor.position() < blockLastContentPos(cursor.block(), true))
            cursor.movePosition(QTextCursor::Right);
        cursor.insertText(yankBuffer_);
    }
    cursor.endEditBlock();
    editor_->setTextCursor(cursor);
}

} // namespace quesail::ui
