// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"

#include "components.hpp"
#include "inline_find_bar.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QCoreApplication>
#include <QHideEvent>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <algorithm>

namespace {

constexpr int maxDocumentBytes = 4 * 1024 * 1024;
constexpr int maxReplacements = 100000;
constexpr int maxCachedMatches = 2000;

bool wordCharacter(QChar c) {
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('$') ||
           c.category() == QChar::Mark_NonSpacing || c.category() == QChar::Mark_SpacingCombining;
}

bool wordBoundary(const QString &text, int position, int length) {
    return (position == 0 || !wordCharacter(text.at(position - 1))) &&
           (position + length == text.size() || !wordCharacter(text.at(position + length)));
}

int locatePlain(const QString &text, const QString &needle, int from, int limitEnd,
                bool backward, Qt::CaseSensitivity cs, bool wholeWord) {
    if (needle.isEmpty() || from < 0)
        return -1;
    const int maxStart = qMin(text.size() - needle.size(), limitEnd - int(needle.size()));
    if (maxStart < 0)
        return -1;
    int at = backward ? text.lastIndexOf(needle, qMin(from, maxStart), cs)
                      : text.indexOf(needle, from, cs);
    while (at >= 0 && at <= maxStart && wholeWord && !wordBoundary(text, at, int(needle.size()))) {
        if (backward) {
            if (at == 0)
                return -1;
            at = text.lastIndexOf(needle, at - 1, cs);
        } else {
            at = text.indexOf(needle, at + 1, cs);
        }
    }
    return (at >= 0 && at <= maxStart) ? at : -1;
}

int locateInBlocks(const QTextDocument &document, const QString &needle, int from,
                   bool backward, Qt::CaseSensitivity cs, bool wholeWord) {
    if (from < 0 || needle.isEmpty())
        return -1;
    auto block = document.findBlock(from);
    if (!block.isValid() && backward)
        block = document.lastBlock();
    for (; block.isValid(); block = backward ? block.previous() : block.next()) {
        const auto text = block.text();
        const int start = backward ? qMin(from - block.position(), int(text.size()))
                                   : qMax(0, from - block.position());
        const int at = locatePlain(text, needle, start, int(text.size()), backward, cs, wholeWord);
        if (at >= 0)
            return block.position() + at;
    }
    return -1;
}

QRegularExpression buildRegex(const QString &pattern, bool caseSensitive, bool wholeWord, QString *errorOut) {
    QString expr = pattern;
    if (wholeWord)
        expr = QStringLiteral("\\b(?:%1)\\b").arg(pattern);
    QRegularExpression::PatternOptions opts = QRegularExpression::MultilineOption;
    if (!caseSensitive)
        opts |= QRegularExpression::CaseInsensitiveOption;
    QRegularExpression rx(expr, opts);
    if (!rx.isValid() && errorOut)
        *errorOut = rx.errorString();
    return rx;
}

QString expandRegexReplacement(const QString &tmpl, const QRegularExpressionMatch &m) {
    QString out;
    out.reserve(tmpl.size() + 16);
    for (int i = 0; i < tmpl.size(); ++i) {
        const QChar ch = tmpl.at(i);
        if ((ch == QLatin1Char('\\') || ch == QLatin1Char('$')) && i + 1 < tmpl.size()) {
            const QChar next = tmpl.at(i + 1);
            if (next.isDigit()) {
                const int group = next.digitValue();
                if (group <= m.lastCapturedIndex())
                    out += m.captured(group);
                ++i;
                continue;
            }
            if (ch == QLatin1Char('\\') && next == QLatin1Char('\\')) {
                out += QLatin1Char('\\');
                ++i;
                continue;
            }
            if (ch == QLatin1Char('\\') && next == QLatin1Char('n')) {
                out += QLatin1Char('\n');
                ++i;
                continue;
            }
            if (ch == QLatin1Char('\\') && next == QLatin1Char('t')) {
                out += QLatin1Char('\t');
                ++i;
                continue;
            }
        }
        out += ch;
    }
    return out;
}

bool collectMatchesInRange(const QString &text, int rangeStart, int rangeEnd,
                           const QString &needle, bool caseSensitive, bool wholeWord, bool useRegex,
                           QVector<QPair<int, int>> &out, bool &capped, QString *errorOut) {
    out.clear();
    capped = false;
    if (needle.isEmpty() || rangeEnd <= rangeStart)
        return true;
    const int safeStart = qBound(0, rangeStart, int(text.size()));
    const int safeEnd = qBound(safeStart, rangeEnd, int(text.size()));
    if (useRegex) {
        const QRegularExpression rx = buildRegex(needle, caseSensitive, wholeWord, errorOut);
        if (!rx.isValid())
            return false;
        const QString slice = text.mid(safeStart, safeEnd - safeStart);
        auto it = rx.globalMatch(slice);
        while (it.hasNext()) {
            const auto m = it.next();
            if (m.capturedLength() == 0)
                continue;
            if (out.size() >= maxCachedMatches) {
                capped = true;
                break;
            }
            out.append({safeStart + int(m.capturedStart()), safeStart + int(m.capturedEnd())});
        }
        return true;
    }
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    int pos = safeStart;
    while (pos < safeEnd) {
        const int at = locatePlain(text, needle, pos, safeEnd, false, cs, wholeWord);
        if (at < 0)
            break;
        if (out.size() >= maxCachedMatches) {
            capped = true;
            break;
        }
        out.append({at, at + int(needle.size())});
        pos = at + qMax(1, int(needle.size()));
    }
    return true;
}

int skipLeadingCommentOffset(const QTextDocument *doc, int start, int end) {
    if (!doc)
        return start;
    QTextBlock block = doc->findBlock(start);
    bool inBlockComment = false;
    while (block.isValid() && block.position() < end) {
        const int blkStart = qMax(start, block.position());
        const int blkEnd = qMin(end, block.position() + block.length() - 1);
        if (blkEnd > blkStart) {
            const QString seg = block.text().mid(blkStart - block.position(), blkEnd - blkStart);
            int i = 0;
            while (i < seg.size()) {
                while (i < seg.size() && seg.at(i).isSpace())
                    ++i;
                if (i >= seg.size())
                    break;
                if (inBlockComment) {
                    const int close = seg.indexOf(QStringLiteral("*/"), i);
                    if (close < 0) {
                        i = int(seg.size());
                        break;
                    }
                    inBlockComment = false;
                    i = close + 2;
                    continue;
                }
                if (seg.mid(i, 2) == QStringLiteral("--")) {
                    i = int(seg.size());
                    break;
                }
                if (seg.mid(i, 2) == QStringLiteral("/*")) {
                    inBlockComment = true;
                    i += 2;
                    continue;
                }
                return blkStart + i;
            }
        }
        block = block.next();
    }
    return start;
}

} // namespace

void SqlEditor::centerRangeInViewport(int start, int end, bool skipLeadingComments) {
    auto *doc = document();
    const int maxPos = qMax(0, doc->characterCount() - 1);
    const int s = qBound(0, start, maxPos);
    const int e = qBound(s, end, maxPos);
    const int focusStart = skipLeadingComments ? skipLeadingCommentOffset(doc, s, e) : s;
    const QTextBlock startBlock = doc->findBlock(focusStart);
    const QTextBlock endBlock = doc->findBlock(qMax(focusStart, e > focusStart ? e - 1 : focusStart));
    int focusPos = focusStart;
    if (startBlock.isValid() && endBlock.isValid() && endBlock.blockNumber() > startBlock.blockNumber()) {
        const qreal blockH = blockBoundingRect(startBlock).height();
        const int lineH = qMax(1, blockH > 0.0 ? int(blockH + 0.5) : fontMetrics().lineSpacing());
        const int visibleLines = qMax(1, viewport()->height() / lineH);
        const int spanLines = endBlock.blockNumber() - startBlock.blockNumber() + 1;
        if (spanLines <= visibleLines) {
            const int midNum = (startBlock.blockNumber() + endBlock.blockNumber()) / 2;
            const QTextBlock midBlock = doc->findBlockByNumber(midNum);
            if (midBlock.isValid())
                focusPos = midBlock.position();
        } else {
            const int focusNum = qMin(endBlock.blockNumber(),
                                      startBlock.blockNumber() + qMax(0, (visibleLines / 2) - 2));
            const QTextBlock topBlock = doc->findBlockByNumber(focusNum);
            if (topBlock.isValid())
                focusPos = topBlock.position();
        }
    }
    QTextCursor focusCursor(doc);
    focusCursor.setPosition(focusPos);
    setTextCursor(focusCursor);
    centerCursor();
    QTextCursor startCursor(doc);
    startCursor.setPosition(focusStart);
    const int startTop = cursorRect(startCursor).top();
    if (startTop < 0)
        verticalScrollBar()->setValue(qMax(0, verticalScrollBar()->value() - 1));
    const int centeredScroll = verticalScrollBar()->value();

    QTextCursor selCursor(doc);
    selCursor.setPosition(e);
    selCursor.setPosition(s, QTextCursor::KeepAnchor);
    setTextCursor(selCursor);
    verticalScrollBar()->setValue(centeredScroll);
}

void SqlEditor::repositionFindBar() {
    if (!findBar_ || !findBar_->isVisible())
        return;
    const int sbWidth = (verticalScrollBar() && verticalScrollBar()->isVisible())
                            ? verticalScrollBar()->width()
                            : 0;
    findBar_->repositionIn(this, sbWidth + 12, 8);
}

bool SqlEditor::closeFindBar() {
    if (!findBar_ || !findBar_->isVisible())
        return false;
    findBar_->closeBar();
    return true;
}

void SqlEditor::refreshFindMatches(bool jumpToNearest) {
    if (!findBar_ || !findBar_->isVisible())
        return;
    const QString needle = findBar_->query();
    findMatches_.clear();
    findMatchesCapped_ = false;
    activeFindMatch_ = -1;
    if (needle.isEmpty()) {
        findBar_->setMatchSummary(0, 0);
        scheduleEditorSelections();
        return;
    }
    if (largeDocument()) {
        if (findBar_->useRegex()) {
            QString rxErr;
            if (!buildRegex(needle, findBar_->caseSensitive(), findBar_->wholeWord(), &rxErr).isValid()) {
                findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("正则语法无效")), true);
                scheduleEditorSelections();
                return;
            }
        }
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("大文件模式")));
        scheduleEditorSelections();
        return;
    }
    const QString text = toPlainText();
    const int rangeStart = (findBar_->inSelection() && findSelectionBounds_.first >= 0)
                               ? qBound(0, findSelectionBounds_.first, int(text.size()))
                               : 0;
    const int rangeEnd = (findBar_->inSelection() && findSelectionBounds_.second > rangeStart)
                             ? qBound(rangeStart, findSelectionBounds_.second, int(text.size()))
                             : int(text.size());
    QString err;
    if (!collectMatchesInRange(text, rangeStart, rangeEnd, needle, findBar_->caseSensitive(),
                               findBar_->wholeWord(), findBar_->useRegex(),
                               findMatches_, findMatchesCapped_, &err)) {
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("正则语法无效")), true);
        scheduleEditorSelections();
        return;
    }
    if (findMatches_.isEmpty()) {
        findBar_->setMatchSummary(0, 0);
        scheduleEditorSelections();
        return;
    }
    const int anchor = textCursor().selectionStart();
    int idx = 0;
    for (int i = 0; i < findMatches_.size(); ++i) {
        if (findMatches_[i].first >= anchor) {
            idx = i;
            break;
        }
    }
    activeFindMatch_ = idx;
    if (jumpToNearest) {
        const auto m = findMatches_[idx];
        centerRangeInViewport(m.first, m.second, false);
    }
    findBar_->setMatchSummary(activeFindMatch_ + 1, int(findMatches_.size()), findMatchesCapped_);
    scheduleEditorSelections();
}

void SqlEditor::appendFindHighlightSelections(int maxDocPos,
                                              QList<QTextEdit::ExtraSelection> &selections) const {
    if (!findBar_ || !findBar_->isVisible() || findMatches_.isEmpty())
        return;
    const auto spec = quesail::activeThemeSpec();
    QColor allBg(spec.colors.accent);
    allBg.setAlpha(spec.isDark ? 60 : 42);
    QColor activeBg(spec.colors.warning);
    activeBg.setAlpha(spec.isDark ? 120 : 96);
    for (int i = 0; i < findMatches_.size(); ++i) {
        const auto &m = findMatches_[i];
        if (m.first < 0 || m.second <= m.first || m.second > maxDocPos)
            continue;
        QTextEdit::ExtraSelection sel;
        sel.cursor = QTextCursor(document());
        sel.cursor.setPosition(m.first);
        sel.cursor.setPosition(m.second, QTextCursor::KeepAnchor);
        sel.format.setBackground(i == activeFindMatch_ ? activeBg : allBg);
        selections << sel;
    }
}

void SqlEditor::showFind(bool replace) {
    if (!findBar_) {
        findBar_ = new quesail::ui::InlineFindBar(!isReadOnly(), this);
        findBar_->setObjectName(QStringLiteral("sqlFindBar"));
        connect(findBar_, &quesail::ui::InlineFindBar::searchChanged, this, [this] {
            refreshFindMatches(true);
        });
        connect(findBar_, &quesail::ui::InlineFindBar::nextRequested, this, [this] {
            findNext(false);
        });
        connect(findBar_, &quesail::ui::InlineFindBar::previousRequested, this, [this] {
            findNext(true);
        });
        connect(findBar_, &quesail::ui::InlineFindBar::replaceOneRequested, this, [this] {
            replaceCurrent();
        });
        connect(findBar_, &quesail::ui::InlineFindBar::replaceAllRequested, this, [this] {
            replaceAll();
        });
        connect(findBar_, &quesail::ui::InlineFindBar::selectionScopeToggled, this, [this](bool enabled) {
            if (enabled) {
                const auto cur = textCursor();
                if (cur.hasSelection())
                    findSelectionBounds_ = {cur.selectionStart(), cur.selectionEnd()};
                else
                    findSelectionBounds_ = {-1, -1};
            } else {
                findSelectionBounds_ = {-1, -1};
            }
            refreshFindMatches(true);
        });
        connect(findBar_, &quesail::ui::InlineFindBar::closed, this, [this] {
            findMatches_.clear();
            findMatchesCapped_ = false;
            activeFindMatch_ = -1;
            findSelectionBounds_ = {-1, -1};
            scheduleEditorSelections();
            setFocus();
        });
        connect(document(), &QTextDocument::contentsChanged, this, [this] {
            if (findBar_ && findBar_->isVisible())
                refreshFindMatches(false);
        });
    }
    findBar_->setReplaceAllowed(!isReadOnly());
    const auto cursor = textCursor();
    QString initialQuery;
    if (cursor.hasSelection()) {
        const QString selected = cursor.selectionEnd() - cursor.selectionStart() <= 4096
                                     ? cursor.selectedText()
                                     : QString{};
        if (!selected.isEmpty() && !selected.contains(QChar::ParagraphSeparator) &&
            !selected.contains(QChar::LineSeparator)) {
            if (!findBar_->inSelection())
                initialQuery = selected;
        } else if (findBar_->inSelection()) {
            findSelectionBounds_ = {cursor.selectionStart(), cursor.selectionEnd()};
        }
    }
    findBar_->open(replace && !isReadOnly(), initialQuery);
    repositionFindBar();
    refreshFindMatches(false);
}

bool SqlEditor::findNext(bool backward) {
    if (!findBar_ || !findBar_->isVisible()) {
        showFind();
        return false;
    }
    const QString needle = findBar_->query();
    if (needle.isEmpty()) {
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("无结果")));
        return false;
    }
    if (largeDocument() && !findBar_->useRegex()) {
        const auto cursor = textCursor();
        const auto cs = findBar_->caseSensitive() ? Qt::CaseSensitive : Qt::CaseInsensitive;
        const bool wholeWord = findBar_->wholeWord();
        int at = locateInBlocks(*document(), needle,
                                backward ? cursor.selectionStart() - 1 : cursor.selectionEnd(),
                                backward, cs, wholeWord);
        if (at < 0)
            at = locateInBlocks(*document(), needle,
                                backward ? document()->characterCount() - 1 : 0,
                                backward, cs, wholeWord);
        if (at < 0) {
            findBar_->setMatchSummary(0, 0);
            return false;
        }
        centerRangeInViewport(at, at + int(needle.size()), false);
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("已定位")));
        return true;
    }
    if (findMatches_.isEmpty())
        refreshFindMatches(false);
    if (findMatches_.isEmpty())
        return false;

    const auto cursor = textCursor();
    const int curStart = cursor.selectionStart();
    const int curEnd = cursor.selectionEnd();
    int nextIdx = -1;
    if (backward) {
        for (int i = int(findMatches_.size()) - 1; i >= 0; --i) {
            if (findMatches_[i].first < curStart) {
                nextIdx = i;
                break;
            }
        }
        if (nextIdx < 0)
            nextIdx = int(findMatches_.size()) - 1;
    } else {
        for (int i = 0; i < findMatches_.size(); ++i) {
            if (findMatches_[i].first >= curEnd) {
                nextIdx = i;
                break;
            }
        }
        if (nextIdx < 0)
            nextIdx = 0;
    }
    activeFindMatch_ = nextIdx;
    const auto m = findMatches_[activeFindMatch_];
    centerRangeInViewport(m.first, m.second, false);
    findBar_->setMatchSummary(activeFindMatch_ + 1, int(findMatches_.size()), findMatchesCapped_);
    scheduleEditorSelections();
    return true;
}

void SqlEditor::replaceCurrent() {
    if (!findBar_ || !findBar_->isVisible()) {
        showFind(true);
        return;
    }
    if (isReadOnly()) {
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("只读模式")), true);
        return;
    }
    const QString needle = findBar_->query();
    if (needle.isEmpty()) {
        findBar_->setMatchSummary(0, 0);
        return;
    }
    auto cursor = textCursor();
    const int begin = cursor.selectionStart();
    const int end = cursor.selectionEnd();
    const QString replacementTmpl = findBar_->replacement();
    QString replacement = replacementTmpl;
    bool matchesCurrent = false;
    if (findBar_->useRegex()) {
        QString err;
        const QRegularExpression rx = buildRegex(needle, findBar_->caseSensitive(), findBar_->wholeWord(), &err);
        if (!rx.isValid()) {
            findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("正则语法无效")), true);
            return;
        }
        const QString sel = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
        const QRegularExpressionMatch m = rx.match(sel);
        if (m.hasMatch() && m.capturedStart() == 0 && m.capturedLength() == sel.size()) {
            matchesCurrent = true;
            replacement = expandRegexReplacement(replacementTmpl, m);
        }
    } else {
        const auto cs = findBar_->caseSensitive() ? Qt::CaseSensitive : Qt::CaseInsensitive;
        const bool boundary = (begin == 0 || !wordCharacter(document()->characterAt(begin - 1))) &&
                              (end == document()->characterCount() - 1 || !wordCharacter(document()->characterAt(end)));
        matchesCurrent = (end - begin == needle.size() &&
                          cursor.selectedText().compare(needle, cs) == 0 &&
                          (!findBar_->wholeWord() || boundary));
    }
    if (!matchesCurrent) {
        findNext();
        return;
    }
    if (!largeDocument()) {
        QString changed = toPlainText();
        changed.replace(begin, end - begin, replacement);
        if (changed.size() > maxDocumentBytes || changed.toUtf8().size() > maxDocumentBytes) {
            findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("替换后超过 4 MiB")), true);
            return;
        }
    }
    const int delta = int(replacement.size()) - (end - begin);
    if (findSelectionBounds_.first >= 0 && findSelectionBounds_.second >= end)
        findSelectionBounds_.second += delta;
    cursor.beginEditBlock();
    cursor.insertText(replacement);
    cursor.endEditBlock();
    setTextCursor(cursor);
    refreshFindMatches(false);
    findNext();
}

void SqlEditor::replaceAll() {
    if (!findBar_ || !findBar_->isVisible()) {
        showFind(true);
        return;
    }
    if (isReadOnly()) {
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("只读模式")), true);
        return;
    }
    const QString needle = findBar_->query();
    if (needle.isEmpty()) {
        findBar_->setMatchSummary(0, 0);
        return;
    }
    if (largeDocument()) {
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("大文件禁用全部替换")), true);
        return;
    }
    const QString text = toPlainText();
    if (text.size() > maxDocumentBytes || text.toUtf8().size() > maxDocumentBytes) {
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("超过 4 MiB")), true);
        return;
    }
    const int rangeStart = (findBar_->inSelection() && findSelectionBounds_.first >= 0)
                               ? qBound(0, findSelectionBounds_.first, int(text.size()))
                               : 0;
    const int rangeEnd = (findBar_->inSelection() && findSelectionBounds_.second > rangeStart)
                             ? qBound(rangeStart, findSelectionBounds_.second, int(text.size()))
                             : int(text.size());
    const QString replacementTmpl = findBar_->replacement();
    QString changed;
    changed.reserve(text.size());
    changed += text.left(rangeStart);
    int from = rangeStart;
    int count = 0;
    if (findBar_->useRegex()) {
        QString err;
        const QRegularExpression rx = buildRegex(needle, findBar_->caseSensitive(), findBar_->wholeWord(), &err);
        if (!rx.isValid()) {
            findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("正则语法无效")), true);
            return;
        }
        const QString slice = text.mid(rangeStart, rangeEnd - rangeStart);
        auto it = rx.globalMatch(slice);
        while (it.hasNext()) {
            const auto m = it.next();
            if (m.capturedLength() == 0)
                continue;
            if (++count > maxReplacements) {
                findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("匹配超过 100000 处")), true);
                return;
            }
            const int absStart = rangeStart + int(m.capturedStart());
            const int absEnd = rangeStart + int(m.capturedEnd());
            const QString rep = expandRegexReplacement(replacementTmpl, m);
            if (qint64(changed.size()) + (absStart - from) + rep.size() > maxDocumentBytes) {
                findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("替换后超过 4 MiB")), true);
                return;
            }
            changed += text.mid(from, absStart - from);
            changed += rep;
            from = absEnd;
        }
    } else {
        const auto cs = findBar_->caseSensitive() ? Qt::CaseSensitive : Qt::CaseInsensitive;
        const bool wholeWord = findBar_->wholeWord();
        for (int at = locatePlain(text, needle, from, rangeEnd, false, cs, wholeWord);
             at >= 0;
             at = locatePlain(text, needle, from, rangeEnd, false, cs, wholeWord)) {
            if (++count > maxReplacements) {
                findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("匹配超过 100000 处")), true);
                return;
            }
            if (qint64(changed.size()) + (at - from) + replacementTmpl.size() > maxDocumentBytes) {
                findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("替换后超过 4 MiB")), true);
                return;
            }
            changed += text.mid(from, at - from);
            changed += replacementTmpl;
            from = at + int(needle.size());
        }
    }
    if (count == 0) {
        findBar_->setMatchSummary(0, 0);
        return;
    }
    if (qint64(changed.size()) + (text.size() - from) > maxDocumentBytes) {
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("替换后超过 4 MiB")), true);
        return;
    }
    changed += text.mid(from);
    if (changed.toUtf8().size() > maxDocumentBytes) {
        findBar_->setMatchSummary(0, 0, false, quesail::trText(QStringLiteral("替换后超过 4 MiB")), true);
        return;
    }
    const int oldPosition = textCursor().position();
    auto cursor = textCursor();
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(changed);
    cursor.endEditBlock();
    cursor.setPosition(qMin(oldPosition, int(changed.size())));
    setTextCursor(cursor);
    if (findSelectionBounds_.first >= 0)
        findSelectionBounds_.second = rangeStart + int(changed.size()) - (int(text.size()) - rangeEnd);
    refreshFindMatches(false);
    findBar_->setMatchSummary(0, 0, false, quesail::trText(QString("已替换 %1 处")).arg(count));
}

void SqlEditor::hideEvent(QHideEvent *event) {
    dismissCompletion();
    if (findBar_)
        findBar_->hide();
    QPlainTextEdit::hideEvent(event);
}

void SqlEditor::handleEditorActivationEvent(QEvent *event) {
    if (!event)
        return;
    const auto type = event->type();
    if (type == QEvent::WindowDeactivate || type == QEvent::ApplicationDeactivate) {
        windowWasInactive_ = true;
        lastWindowActivate_.invalidate();
        if (editorMouseDown_ && !resettingMousePress_) {
            resettingMousePress_ = true;
            editorMouseDown_ = false;
            suppressActivationDrag_ = false;
            const QPointF localPos = cursorRect().center();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPointF globalPos = viewport()->mapToGlobal(localPos);
            QMouseEvent rel(QEvent::MouseButtonRelease, localPos, globalPos,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
#else
            QMouseEvent rel(QEvent::MouseButtonRelease, localPos,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
#endif
            QCoreApplication::sendEvent(viewport(), &rel);
            resettingMousePress_ = false;
        }
    } else if (type == QEvent::FocusOut) {
        if (editorMouseDown_ && !resettingMousePress_) {
            resettingMousePress_ = true;
            editorMouseDown_ = false;
            suppressActivationDrag_ = false;
            const QPointF localPos = cursorRect().center();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPointF globalPos = viewport()->mapToGlobal(localPos);
            QMouseEvent rel(QEvent::MouseButtonRelease, localPos, globalPos,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
#else
            QMouseEvent rel(QEvent::MouseButtonRelease, localPos,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
#endif
            QCoreApplication::sendEvent(viewport(), &rel);
            resettingMousePress_ = false;
        }
    } else if (type == QEvent::WindowActivate || type == QEvent::ApplicationActivate) {
        lastWindowActivate_.start();
        editorMouseDown_ = false;
    }
}

bool SqlEditor::filterViewportMouseSelection(QEvent *event) {
    if (!event || resettingMousePress_)
        return false;
    const auto type = event->type();
    if (type == QEvent::MouseButtonPress) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::LeftButton) {
            const bool activating =
                windowWasInactive_ &&
                (!lastWindowActivate_.isValid() || lastWindowActivate_.elapsed() < 120);
            windowWasInactive_ = false;
            editorMouseDown_ = true;
            suppressActivationDrag_ = activating &&
                                      !mouse->modifiers().testFlag(Qt::ControlModifier) &&
                                      !mouse->modifiers().testFlag(Qt::ShiftModifier);
        }
    } else if (type == QEvent::MouseButtonDblClick) {
        windowWasInactive_ = false;
        suppressActivationDrag_ = false;
        editorMouseDown_ = true;
    } else if (type == QEvent::MouseMove) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->buttons().testFlag(Qt::LeftButton) &&
            (!editorMouseDown_ || suppressActivationDrag_)) {
            event->accept();
            return true;
        }
    } else if (type == QEvent::MouseButtonRelease) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::LeftButton) {
            editorMouseDown_ = false;
            suppressActivationDrag_ = false;
        }
    }
    return false;
}
