// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "compile_error_locator.hpp"

#include "quesail/ui_theme.hpp"
#include "source_pane.hpp"

#include <QEvent>
#include <QHash>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>

namespace quesail::ui {
namespace {

QPoint compileMousePos(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position().toPoint();
#else
    return event->pos();
#endif
}

class CompileErrorLinkFilter final : public QObject {
public:
    CompileErrorLinkFilter(QPlainTextEdit *editor,
                           std::function<void(int line, int column)> callback)
        : QObject(editor),
          editor_(editor),
          callback_(std::move(callback)) {
        if (editor_ && editor_->viewport()) {
            editor_->viewport()->setMouseTracking(true);
            editor_->viewport()->installEventFilter(this);
        }
    }

    void refresh() {
        blockLocations_.clear();
        if (!editor_ || !editor_->document())
            return;
        editor_->setUpdatesEnabled(false);
        const auto restore = qScopeGuard([this] {
            if (editor_)
                editor_->setUpdatesEnabled(true);
        });

        QTextDocument *doc = editor_->document();
        QTextCursor reset(doc);
        reset.select(QTextCursor::Document);
        reset.setCharFormat(QTextCharFormat{});
        editor_->setCurrentCharFormat(QTextCharFormat{});

        const QVector<CompileErrorLocation> locs = parseCompileErrorLocations(editor_->toPlainText());
        if (locs.isEmpty()) {
            if (editor_->viewport())
                editor_->viewport()->setCursor(Qt::IBeamCursor);
            return;
        }

        const auto &c = activeThemeSpec().colors;
        QTextCharFormat linkFmt;
        linkFmt.setForeground(QColor(c.accent));
        linkFmt.setFontUnderline(true);

        for (const auto &loc : locs) {
            if (loc.blockIndex < 0)
                continue;
            const QTextBlock block = doc->findBlockByNumber(loc.blockIndex);
            if (!block.isValid() || block.length() <= 1)
                continue;
            auto markBlock = [&](const QTextBlock &b) {
                blockLocations_.insert(b.blockNumber(), qMakePair(loc.line, loc.column));
                QTextCursor cursor(b);
                cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                cursor.mergeCharFormat(linkFmt);
            };
            markBlock(block);
            const QString headerTrimmed = block.text().trimmed();
            if (headerTrimmed.endsWith(QLatin1Char(':')) || headerTrimmed.endsWith(QChar(0xFF1A))) {
                const QTextBlock next = block.next();
                if (next.isValid() && !blockLocations_.contains(next.blockNumber())) {
                    const QString nextTrimmed = next.text().trimmed();
                    if (!nextTrimmed.isEmpty() && !nextTrimmed.startsWith(QLatin1Char('[')) &&
                        !nextTrimmed.startsWith(QChar(0x00D7))) {
                        markBlock(next);
                    }
                }
            }
        }
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (!editor_ || watched != editor_->viewport() || blockLocations_.isEmpty())
            return QObject::eventFilter(watched, event);

        if (event->type() == QEvent::MouseMove) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            const bool hit = locationAtPos(compileMousePos(mouse)).first > 0;
            editor_->viewport()->setCursor(hit ? Qt::PointingHandCursor : Qt::IBeamCursor);
        } else if (event->type() == QEvent::MouseButtonRelease) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton && !editor_->textCursor().hasSelection()) {
                const auto loc = locationAtPos(compileMousePos(mouse));
                if (loc.first > 0 && callback_) {
                    callback_(loc.first, loc.second);
                    return true;
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QPair<int, int> locationAtPos(const QPoint &pos) const {
        if (!editor_)
            return {0, 0};
        const QTextCursor cursor = editor_->cursorForPosition(pos);
        const QTextBlock block = cursor.block();
        if (!block.isValid())
            return {0, 0};
        const auto it = blockLocations_.constFind(block.blockNumber());
        if (it == blockLocations_.cend())
            return {0, 0};
        const QRect cr = editor_->cursorRect(cursor);
        if (pos.y() < cr.top() - 4 || pos.y() > cr.bottom() + 4)
            return {0, 0};
        return it.value();
    }

    QPointer<QPlainTextEdit> editor_;
    std::function<void(int line, int column)> callback_;
    QHash<int, QPair<int, int>> blockLocations_;
};

CompileErrorLinkFilter *findLinkFilter(QPlainTextEdit *editor) {
    if (!editor)
        return nullptr;
    return static_cast<CompileErrorLinkFilter *>(
        editor->findChild<QObject *>(QStringLiteral("compileErrorLinkFilter"), Qt::FindDirectChildrenOnly));
}

} // namespace

QVector<CompileErrorLocation> parseCompileErrorLocations(const QString &text) {
    QVector<CompileErrorLocation> out;
    if (text.isEmpty())
        return out;

    static const QRegularExpression zhRe(
        QStringLiteral("\\x{7b2c}\\s*(\\d+)\\s*\\x{884c}(?:[^\\n\\r]{0,16}?\\x{7b2c}\\s*(\\d+)\\s*\\x{5217})?"));
    static const QRegularExpression colonRe(
        QStringLiteral("^\\s*(\\d+):(\\d+)\\b"));
    static const QRegularExpression lineColRe(
        QStringLiteral("\\bLINE/COL\\s+(\\d+)/(\\d+)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression enLineRe(
        QStringLiteral("\\bline\\s+(\\d+)(?:[\\s,]+(?:col(?:umn)?|pos(?:ition)?)\\s+(\\d+))?\\b"),
        QRegularExpression::CaseInsensitiveOption);

    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = normalized.split(QLatin1Char('\n'));

    for (int idx = 0; idx < int(lines.size()); ++idx) {
        const QString &raw = lines.at(idx);
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty())
            continue;

        int line = 0;
        int col = 0;
        QRegularExpressionMatch m;
        if ((m = zhRe.match(raw)).hasMatch()) {
            line = m.captured(1).toInt();
            col = m.captured(2).toInt();
        } else if ((m = colonRe.match(raw)).hasMatch()) {
            line = m.captured(1).toInt();
            col = m.captured(2).toInt();
        } else if ((m = lineColRe.match(raw)).hasMatch()) {
            line = m.captured(1).toInt();
            col = m.captured(2).toInt();
        } else if ((m = enLineRe.match(raw)).hasMatch()) {
            line = m.captured(1).toInt();
            col = m.captured(2).toInt();
        }

        if (line > 0) {
            CompileErrorLocation loc;
            loc.line = line;
            loc.column = qMax(0, col);
            loc.blockIndex = idx;
            loc.summary = trimmed;
            out.push_back(std::move(loc));
        }
    }
    return out;
}

bool jumpSourcePaneToLocation(SourcePane *pane, int line, int column) {
    if (!pane || line <= 0)
        return false;
    return pane->jumpToSourceLocation(line, column);
}

void scheduleSourcePaneLocationJump(SourcePane *pane, int line, int column) {
    if (!pane || line <= 0)
        return;
    if (pane->loaded) {
        jumpSourcePaneToLocation(pane, line, column);
        return;
    }
    pane->setProperty("pendingCompileJumpLine", line);
    pane->setProperty("pendingCompileJumpColumn", qMax(0, column));
}

void applyPendingSourcePaneJump(SourcePane *pane) {
    if (!pane)
        return;
    const int line = pane->property("pendingCompileJumpLine").toInt();
    if (line <= 0)
        return;
    const int col = pane->property("pendingCompileJumpColumn").toInt();
    pane->setProperty("pendingCompileJumpLine", QVariant{});
    pane->setProperty("pendingCompileJumpColumn", QVariant{});
    QPointer<SourcePane> guard(pane);
    QTimer::singleShot(0, pane, [guard, line, col] {
        if (guard)
            jumpSourcePaneToLocation(guard.data(), line, col);
    });
}

QVector<DatabaseErrorJumpTarget> buildCompileErrorJumpTargets(
    const QString &errorText,
    std::function<void(int line, int column)> openAtLocation) {
    QVector<DatabaseErrorJumpTarget> targets;
    if (!openAtLocation)
        return targets;

    const QVector<CompileErrorLocation> locs = parseCompileErrorLocations(errorText);
    QSet<QPair<int, int>> seen;
    for (const auto &loc : locs) {
        const auto key = qMakePair(loc.line, loc.column);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        DatabaseErrorJumpTarget target;
        target.statementNumber = 0;
        target.lineNumber = loc.line;
        target.jump = [openAtLocation, line = loc.line, col = loc.column] {
            openAtLocation(line, col);
        };
        targets.push_back(std::move(target));
    }
    if (targets.isEmpty()) {
        DatabaseErrorJumpTarget fallback;
        fallback.statementNumber = 0;
        fallback.lineNumber = 0;
        fallback.jump = [openAtLocation] { openAtLocation(0, 0); };
        targets.push_back(std::move(fallback));
    }
    return targets;
}

void installClickableCompileErrorLinks(
    QPlainTextEdit *editor,
    std::function<void(int line, int column)> onLocationClicked) {
    if (!editor)
        return;
    if (auto *existing = findLinkFilter(editor)) {
        existing->refresh();
        return;
    }
    auto *filter = new CompileErrorLinkFilter(editor, std::move(onLocationClicked));
    filter->setObjectName(QStringLiteral("compileErrorLinkFilter"));
    filter->refresh();
}

void refreshClickableCompileErrorLinks(QPlainTextEdit *editor) {
    if (auto *filter = findLinkFilter(editor))
        filter->refresh();
}

} // namespace quesail::ui
