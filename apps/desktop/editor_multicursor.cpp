// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "editor_offsets.hpp"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QTextBlock>
#include <QTextDocument>
#include <algorithm>

namespace {

constexpr int kMaxMultiCursors = 200;

QPoint mouseEventViewportPoint(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position().toPoint();
#else
    return event->pos();
#endif
}

Qt::KeyboardModifiers primaryCommandModifier() {
#ifdef Q_OS_MACOS
    return Qt::ControlModifier;
#else
    return Qt::ControlModifier;
#endif
}

} // namespace

bool SqlEditor::isMultiCursorShortcut(const QKeyEvent *event) const {
    if (!event || emacsKeybindings_ || isReadOnly() || largeDocument_)
        return false;
    const auto mods = event->modifiers() &
        (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
    const int key = event->key();
    const auto cmd = primaryCommandModifier();
    if (key == Qt::Key_D && mods == cmd)
        return true;
    if (key == Qt::Key_L && mods == (cmd | Qt::ShiftModifier))
        return true;
    if ((key == Qt::Key_Up || key == Qt::Key_Down) && mods == (cmd | Qt::AltModifier))
        return true;
    return false;
}

bool SqlEditor::handleMultiCursorShortcut(QKeyEvent *event) {
    if (!isMultiCursorShortcut(event))
        return false;
    const auto mods = event->modifiers() &
        (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
    const int key = event->key();
    const auto cmd = primaryCommandModifier();
    if (key == Qt::Key_D && mods == cmd)
        return selectNextOccurrence();
    if (key == Qt::Key_L && mods == (cmd | Qt::ShiftModifier))
        return selectAllOccurrences();
    if (key == Qt::Key_Up && mods == (cmd | Qt::AltModifier))
        return addCursorAbove();
    if (key == Qt::Key_Down && mods == (cmd | Qt::AltModifier))
        return addCursorBelow();
    return false;
}

bool SqlEditor::handleMultiCursorMousePress(const QMouseEvent *event) {
    if (!event || event->button() != Qt::LeftButton)
        return false;
    const auto mods = event->modifiers() &
        (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
    if (mods == Qt::AltModifier && !isReadOnly() && !largeDocument_)
        return toggleCursorAtViewportPos(mouseEventViewportPoint(event));
    if (!multiCursors_.isEmpty() && mods != Qt::AltModifier)
        clearMultiCursors();
    return false;
}

bool SqlEditor::toggleCursorAtViewportPos(const QPoint &viewportPos) {
    if (isReadOnly() || largeDocument_)
        return false;
    const QTextCursor clicked = cursorForPosition(viewportPos);
    if (clicked.isNull())
        return false;
    const int targetPos = clicked.position();

    // If clicking an existing secondary cursor, remove it (toggle off)
    for (int i = 0; i < int(multiCursors_.size()); ++i) {
        if (!multiCursors_.at(i).hasSelection() && multiCursors_.at(i).position() == targetPos) {
            multiCursors_.removeAt(i);
            updateEditorSelections();
            viewport()->update();
            emit multiCursorCountChanged(multiCursorCount());
            return true;
        }
    }

    // If clicking primary cursor and there are secondary cursors, promote first secondary
    if (!textCursor().hasSelection() && textCursor().position() == targetPos) {
        if (!multiCursors_.isEmpty()) {
            setTextCursor(multiCursors_.takeFirst());
            updateEditorSelections();
            viewport()->update();
            emit multiCursorCountChanged(multiCursorCount());
            return true;
        }
        return false;
    }

    if (int(multiCursors_.size()) >= kMaxMultiCursors)
        return false;
    multiCursors_.append(clicked);
    normalizeMultiCursors();
    updateEditorSelections();
    viewport()->update();
    emit multiCursorCountChanged(multiCursorCount());
    return true;
}

bool SqlEditor::selectAllOccurrences() {
    if (isReadOnly() || largeDocument_ || document()->characterCount() > sqlSelectionLimit + 1)
        return false;
    QTextCursor primary = textCursor();
    if (!primary.hasSelection()) {
        QTextCursor word = primary;
        word.select(QTextCursor::WordUnderCursor);
        if (!word.hasSelection() || word.selectedText().trimmed().isEmpty())
            return false;
        primary = word;
        setTextCursor(primary);
    }
    const QString needle = primary.selectedText();
    if (needle.isEmpty())
        return false;

    const int docEnd = qMax(0, document()->characterCount() - 1);
    QVector<QTextCursor> foundAll;
    int pos = 0;
    while (pos >= 0 && pos < docEnd && int(foundAll.size()) < kMaxMultiCursors + 1) {
        QTextCursor m = document()->find(needle, pos, QTextDocument::FindCaseSensitively);
        if (m.isNull() || m.selectionStart() >= docEnd)
            break;
        if (m.selectionStart() != primary.selectionStart() || m.selectionEnd() != primary.selectionEnd())
            foundAll.append(m);
        pos = qMax(pos + 1, m.selectionEnd());
    }
    if (foundAll.isEmpty())
        return false;

    multiCursors_ = std::move(foundAll);
    normalizeMultiCursors();
    updateEditorSelections();
    viewport()->update();
    emit multiCursorCountChanged(multiCursorCount());
    return true;
}

bool SqlEditor::addCursorAbove() {
    if (isReadOnly() || largeDocument_)
        return false;
    const QVector<QTextCursor> current = allCursors();
    QVector<QTextCursor> added;
    for (const QTextCursor &c : current) {
        const QTextBlock block = c.block().previous();
        if (!block.isValid())
            continue;
        const int col = c.positionInBlock();
        QTextCursor next(document());
        next.setPosition(block.position() + qMin(col, qMax(0, block.length() - 1)));
        added.append(next);
    }
    if (added.isEmpty())
        return false;
    for (const QTextCursor &nc : added) {
        if (int(multiCursors_.size()) >= kMaxMultiCursors)
            break;
        multiCursors_.append(nc);
    }
    normalizeMultiCursors();
    updateEditorSelections();
    viewport()->update();
    emit multiCursorCountChanged(multiCursorCount());
    return true;
}

bool SqlEditor::addCursorBelow() {
    if (isReadOnly() || largeDocument_)
        return false;
    const QVector<QTextCursor> current = allCursors();
    QVector<QTextCursor> added;
    for (const QTextCursor &c : current) {
        const QTextBlock block = c.block().next();
        if (!block.isValid())
            continue;
        const int col = c.positionInBlock();
        QTextCursor next(document());
        next.setPosition(block.position() + qMin(col, qMax(0, block.length() - 1)));
        added.append(next);
    }
    if (added.isEmpty())
        return false;
    for (const QTextCursor &nc : added) {
        if (int(multiCursors_.size()) >= kMaxMultiCursors)
            break;
        multiCursors_.append(nc);
    }
    normalizeMultiCursors();
    updateEditorSelections();
    viewport()->update();
    emit multiCursorCountChanged(multiCursorCount());
    return true;
}

bool SqlEditor::wrapMultiCursorSelections(QChar openChar, QChar closeChar) {
    if (isReadOnly() || multiCursors_.isEmpty())
        return false;
    bool anySelection = textCursor().hasSelection();
    if (!anySelection) {
        for (const QTextCursor &mc : multiCursors_) {
            if (mc.hasSelection()) {
                anySelection = true;
                break;
            }
        }
    }
    if (!anySelection)
        return false;

    applyMultiCursorEdit([openChar, closeChar](QTextCursor &c) {
        if (!c.hasSelection()) {
            c.insertText(openChar);
            return;
        }
        const int selStart = c.selectionStart();
        const QString text = c.selectedText();
        c.insertText(QString(openChar) + text + QString(closeChar));
        c.setPosition(selStart + 1);
        c.setPosition(selStart + 1 + int(text.size()), QTextCursor::KeepAnchor);
    });
    return true;
}
