// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_bracket_pairs.hpp"

#include "editor.hpp"
#include "editor_indent_guides.hpp"
#include "quesail/ui_theme.hpp"

#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QRect>
#include <QRectF>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace {

int clampBracketIndentStep(int indentWidth) {
    return qBound(1, indentWidth, 8);
}

bool isOpenBracket(QChar ch) {
    return ch == QLatin1Char('(') || ch == QLatin1Char('[') || ch == QLatin1Char('{');
}

bool isCloseBracket(QChar ch) {
    return ch == QLatin1Char(')') || ch == QLatin1Char(']') || ch == QLatin1Char('}');
}

QChar matchingOpenBracket(QChar closeCh) {
    if (closeCh == QLatin1Char(')')) return QLatin1Char('(');
    if (closeCh == QLatin1Char(']')) return QLatin1Char('[');
    if (closeCh == QLatin1Char('}')) return QLatin1Char('{');
    return QChar();
}

bool isWhitespaceBeforeColumn(const QString &text, int column) {
    const int limit = qMin(column, int(text.size()));
    for (int i = 0; i < limit; ++i) {
        const QChar ch = text.at(i);
        if (ch != QLatin1Char(' ') && ch != QLatin1Char('\t') && ch != QLatin1Char('\r'))
            return false;
    }
    return true;
}

void matchBracketStack(BracketAnalysis &analysis) {
    std::vector<int> stack;
    stack.reserve(32);
    for (int i = 0; i < int(analysis.tokens.size()); ++i) {
        BracketToken &tok = analysis.tokens[i];
        if (tok.isOpen) {
            tok.depth = int(stack.size());
            stack.push_back(i);
            continue;
        }
        const QChar want = matchingOpenBracket(tok.ch);
        int found = -1;
        for (int s = int(stack.size()) - 1; s >= 0; --s) {
            if (analysis.tokens[stack[std::size_t(s)]].ch == want) {
                found = s;
                break;
            }
        }
        if (found < 0) {
            tok.matched = false;
            tok.depth = 0;
            continue;
        }
        const int openIdx = stack[std::size_t(found)];
        stack.resize(std::size_t(found));
        BracketToken &openTok = analysis.tokens[openIdx];
        const int depth = found;
        const int pairIdx = int(analysis.pairs.size());

        openTok.matched = true;
        openTok.depth = depth;
        openTok.partnerIndex = i;
        openTok.pairIndex = pairIdx;

        tok.matched = true;
        tok.depth = depth;
        tok.partnerIndex = openIdx;
        tok.pairIndex = pairIdx;

        BracketPair pair;
        pair.openIndex = openIdx;
        pair.closeIndex = i;
        pair.openPos = openTok.pos;
        pair.closePos = tok.pos;
        pair.openLine = openTok.line;
        pair.closeLine = tok.line;
        pair.openColumn = openTok.column;
        pair.closeColumn = tok.column;
        pair.openLineIndent = openTok.lineIndent;
        pair.closeLineIndent = tok.lineIndent;
        pair.depth = depth;
        analysis.pairs.append(pair);
    }

    // Collect multiline pairs sorted by openPos for fast guide & enclosing lookups.
    for (int i = 0; i < int(analysis.pairs.size()); ++i) {
        if (analysis.pairs[i].closeLine > analysis.pairs[i].openLine)
            analysis.multilinePairIndices.append(i);
    }
    std::sort(analysis.multilinePairIndices.begin(), analysis.multilinePairIndices.end(),
              [&analysis](int a, int b) {
                  return analysis.pairs[a].openPos < analysis.pairs[b].openPos;
              });
}

void scanJsonBrackets(const QString &text, int step, BracketAnalysis &analysis) {
    const int n = int(text.size());
    bool inString = false;
    bool escaped = false;
    int line = 0;
    int col = 0;
    int lineIndent = 0;
    bool inLeadingIndent = true;

    for (int i = 0; i < n; ++i) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\n')) {
            ++line;
            col = 0;
            lineIndent = 0;
            inLeadingIndent = true;
            escaped = false;
            continue;
        }
        if (inLeadingIndent) {
            if (ch == QLatin1Char(' ')) {
                ++lineIndent;
            } else if (ch == QLatin1Char('\t')) {
                lineIndent += step - (lineIndent % step);
            } else if (ch != QLatin1Char('\r')) {
                inLeadingIndent = false;
            }
        }
        if (inString) {
            if (escaped) escaped = false;
            else if (ch == QLatin1Char('\\')) escaped = true;
            else if (ch == QLatin1Char('"')) inString = false;
            ++col;
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inString = true;
            ++col;
            continue;
        }
        const bool open = (ch == QLatin1Char('{') || ch == QLatin1Char('['));
        const bool close = (ch == QLatin1Char('}') || ch == QLatin1Char(']'));
        if (open || close) {
            BracketToken tok;
            tok.pos = i;
            tok.line = line;
            tok.column = col;
            tok.lineIndent = lineIndent;
            tok.ch = ch;
            tok.isOpen = open;
            analysis.tokens.append(tok);
        }
        ++col;
    }
}

void scanSqlBrackets(const QString &text,
                     quesail::sql::Dialect dialect,
                     int step,
                     BracketAnalysis &analysis) {
    const QByteArray bytes = text.toUtf8();
    const std::size_t totalBytes = std::size_t(bytes.size());
    const std::string_view utf8(bytes.constData(), totalBytes);
    const quesail::sql::LexResult lexed = quesail::sql::lex(utf8, dialect);

    std::size_t cursorByte = 0;
    int cursorUtf16 = 0;
    int line = 0;
    int col = 0;
    int lineIndent = 0;
    bool inLeadingIndent = true;

    auto advanceTo = [&](std::size_t targetByte) {
        if (targetByte > totalBytes)
            targetByte = totalBytes;
        while (cursorByte < targetByte) {
            const unsigned char b = static_cast<unsigned char>(bytes.at(int(cursorByte)));
            ++cursorByte;
            if ((b & 0xc0) == 0x80)
                continue;
            const int u16Step = (b >= 0xf0) ? 2 : 1;
            cursorUtf16 += u16Step;
            if (b == '\n') {
                ++line;
                col = 0;
                lineIndent = 0;
                inLeadingIndent = true;
                continue;
            }
            if (inLeadingIndent) {
                if (b == ' ') {
                    ++lineIndent;
                } else if (b == '\t') {
                    lineIndent += step - (lineIndent % step);
                } else if (b != '\r') {
                    inLeadingIndent = false;
                }
            }
            col += u16Step;
        }
    };

    for (const quesail::sql::Token &sqlTok : lexed.tokens) {
        if (sqlTok.kind != quesail::sql::TokenKind::Symbol)
            continue;
        for (std::size_t bpos = sqlTok.begin; bpos < sqlTok.end && bpos < totalBytes; ++bpos) {
            const char raw = bytes.at(int(bpos));
            const QChar ch = QLatin1Char(raw);
            const bool open = isOpenBracket(ch);
            const bool close = isCloseBracket(ch);
            if (!open && !close)
                continue;
            advanceTo(bpos);
            BracketToken tok;
            tok.pos = cursorUtf16;
            tok.line = line;
            tok.column = col;
            tok.lineIndent = lineIndent;
            tok.ch = ch;
            tok.isOpen = open;
            analysis.tokens.append(tok);
        }
    }
}

} // namespace

BracketAnalysis analyzeEditorBrackets(const QString &text,
                                      bool isJson,
                                      quesail::sql::Dialect dialect,
                                      int indentWidth) {
    BracketAnalysis analysis;
    analysis.isJson = isJson;
    analysis.dialectValue = int(dialect);
    analysis.indentWidth = clampBracketIndentStep(indentWidth);
    analysis.textLength = int(text.size());

    if (text.isEmpty() || int(text.size()) > kMaxBracketScanChars) {
        analysis.skipped = int(text.size()) > kMaxBracketScanChars;
        return analysis;
    }

    if (isJson) {
        scanJsonBrackets(text, analysis.indentWidth, analysis);
    } else {
        scanSqlBrackets(text, dialect, analysis.indentWidth, analysis);
    }
    matchBracketStack(analysis);
    return analysis;
}

int findBracketTokenAtCaret(const BracketAnalysis &analysis, int cursorPos) {
    if (analysis.tokens.isEmpty() || cursorPos < 0)
        return -1;
    const auto it = std::lower_bound(
        analysis.tokens.cbegin(), analysis.tokens.cend(), cursorPos,
        [](const BracketToken &tok, int pos) { return tok.pos < pos; });
    int atIdx = -1;
    int beforeIdx = -1;
    if (it != analysis.tokens.cend() && it->pos == cursorPos)
        atIdx = int(it - analysis.tokens.cbegin());
    if (it != analysis.tokens.cbegin()) {
        const auto prev = std::prev(it);
        if (prev->pos == cursorPos - 1)
            beforeIdx = int(prev - analysis.tokens.cbegin());
    }
    if (beforeIdx >= 0 && !analysis.tokens[beforeIdx].isOpen)
        return beforeIdx;
    if (atIdx >= 0 && analysis.tokens[atIdx].isOpen)
        return atIdx;
    if (atIdx >= 0)
        return atIdx;
    if (beforeIdx >= 0)
        return beforeIdx;
    return -1;
}

int findActiveEnclosingBracketPair(const BracketAnalysis &analysis, int cursorPos) {
    if (analysis.multilinePairIndices.isEmpty() || cursorPos < 0)
        return -1;
    const int caretIdx = findBracketTokenAtCaret(analysis, cursorPos);
    if (caretIdx >= 0) {
        const BracketToken &tok = analysis.tokens[caretIdx];
        if (tok.matched && tok.pairIndex >= 0 && tok.pairIndex < int(analysis.pairs.size())) {
            const BracketPair &pair = analysis.pairs[tok.pairIndex];
            if (pair.closeLine > pair.openLine)
                return tok.pairIndex;
        }
    }

    int bestPair = -1;
    int bestSpan = 0;
    for (const int pairIdx : analysis.multilinePairIndices) {
        const BracketPair &pair = analysis.pairs[pairIdx];
        if (pair.openPos >= cursorPos)
            break;
        if (cursorPos <= pair.closePos) {
            const int span = pair.closePos - pair.openPos;
            if (bestPair < 0 || span < bestSpan) {
                bestPair = pairIdx;
                bestSpan = span;
            }
        }
    }
    return bestPair;
}

QColor rainbowBracketColor(int depth, const quesail::ThemeSpec &spec) {
    const auto &ed = spec.editor;
    const QString palette[6] = {
        ed.functionName,
        ed.number,
        ed.identifierSchema,
        ed.stringLiteral,
        ed.variableName,
        ed.identifierAlias
    };
    const int idx = ((depth % 6) + 6) % 6;
    QColor color(palette[idx]);
    if (!color.isValid())
        color = QColor(ed.operatorSymbol);
    return color;
}

void collectDirtyRainbowLines(const BracketAnalysis &prev,
                              const BracketAnalysis &next,
                              QVector<int> &dirtyLines) {
    struct SigEntry {
        int col = 0;
        int depth = 0;
        bool matched = false;
        bool operator==(const SigEntry &o) const {
            return col == o.col && depth == o.depth && matched == o.matched;
        }
    };
    auto buildMap = [](const BracketAnalysis &a) {
        std::unordered_map<int, std::vector<SigEntry>> m;
        for (const BracketToken &tok : a.tokens) {
            m[tok.line].push_back({tok.column, tok.depth, tok.matched});
        }
        return m;
    };
    const auto oldMap = buildMap(prev);
    const auto newMap = buildMap(next);
    std::vector<int> changed;
    for (const auto &[line, oldVec] : oldMap) {
        const auto it = newMap.find(line);
        if (it == newMap.end() || it->second != oldVec)
            changed.push_back(line);
    }
    for (const auto &[line, newVec] : newMap) {
        if (oldMap.find(line) == oldMap.end())
            changed.push_back(line);
    }
    std::sort(changed.begin(), changed.end());
    for (int ln : changed)
        dirtyLines.append(ln);
}

QColor blendBracketColor(const QColor &a, const QColor &b, qreal t) {
    const qreal k = qBound(0.0, t, 1.0);
    return QColor::fromRgbF(
        a.redF() * (1.0 - k) + b.redF() * k,
        a.greenF() * (1.0 - k) + b.greenF() * k,
        a.blueF() * (1.0 - k) + b.blueF() * k);
}

const BracketAnalysis &ensureEditorBracketAnalysis(const SqlEditor &editor) {
    const QTextDocument *doc = editor.document();
    const int rev = doc ? doc->revision() : -1;
    const bool isJson = editor.isJsonContext();
    const quesail::sql::Dialect dialect = editor.bracketLexicalDialect();
    const int indentWidth = clampBracketIndentStep(editor.indentWidth_);

    const int docLen = doc ? qMax(0, doc->characterCount() - 1) : 0;
    if (!editor.bracketCache_ ||
        editor.bracketCache_->revision != rev ||
        editor.bracketCache_->textLength != docLen ||
        editor.bracketCache_->isJson != isJson ||
        editor.bracketCache_->dialectValue != int(dialect) ||
        editor.bracketCache_->indentWidth != indentWidth) {
        BracketAnalysis fresh = analyzeEditorBrackets(
            editor.textSnapshot(), isJson, dialect, indentWidth);
        fresh.revision = rev;
        if (editor.bracketCache_ && !editor.bracketCache_->skipped && !fresh.skipped &&
            editor.bracketCache_->isJson == fresh.isJson) {
            collectDirtyRainbowLines(*editor.bracketCache_, fresh, fresh.dirtyRainbowLines);
        }
        editor.bracketCache_ = std::make_unique<BracketAnalysis>(std::move(fresh));
    }
    return *editor.bracketCache_;
}

void applyEditorRainbowBracketFormats(const SqlEditor &editor,
                                      int blockNumber,
                                      const std::function<void(int, const QTextCharFormat &)> &applyFormat) {
    if (!editor.rainbowBracketsEnabled_ || editor.largeDocument_ || !editor.document() ||
        blockNumber < 0 || !applyFormat) {
        return;
    }
    const BracketAnalysis &analysis = ensureEditorBracketAnalysis(editor);
    if (analysis.skipped)
        return;
    if (!analysis.dirtyRainbowLines.isEmpty())
        analysis.dirtyRainbowLines.removeAll(blockNumber);
    if (analysis.tokens.isEmpty())
        return;
    const auto lo = std::lower_bound(
        analysis.tokens.cbegin(), analysis.tokens.cend(), blockNumber,
        [](const BracketToken &tok, int line) { return tok.line < line; });
    if (lo == analysis.tokens.cend() || lo->line != blockNumber)
        return;
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto &ed = spec.editor;
    const QColor errorFg(ed.errorText);
    const QColor errorBg(ed.errorBg);
    for (auto it = lo; it != analysis.tokens.cend() && it->line == blockNumber; ++it) {
        QTextCharFormat fmt;
        if (it->matched) {
            fmt.setForeground(rainbowBracketColor(it->depth, spec));
        } else {
            fmt.setForeground(errorFg);
            fmt.setBackground(errorBg);
        }
        applyFormat(it->column, fmt);
    }
}

void syncEditorRainbowBracketHighlights(SqlEditor &editor) {
    if (editor.rehighlightingRainbow_ || editor.largeDocument_ ||
        !editor.rainbowBracketsEnabled_ || !editor.document() || !editor.highlighter_) {
        return;
    }
    const BracketAnalysis &analysis = ensureEditorBracketAnalysis(editor);
    if (analysis.skipped || analysis.dirtyRainbowLines.isEmpty())
        return;
    const QVector<int> lines = analysis.dirtyRainbowLines;
    analysis.dirtyRainbowLines.clear();
    editor.rehighlightingRainbow_ = true;
    QTextDocument *doc = editor.document();
    for (int ln : lines) {
        const QTextBlock block = doc->findBlockByNumber(ln);
        if (block.isValid())
            editor.rehighlightSyntaxBlock(block);
    }
    editor.rehighlightingRainbow_ = false;
}

void appendEditorBracketPairSelections(const SqlEditor &editor,
                                       QList<QTextEdit::ExtraSelection> &selections) {
    if (editor.largeDocument_ || !editor.document())
        return;
    const BracketAnalysis &analysis = ensureEditorBracketAnalysis(editor);
    if (analysis.skipped || analysis.tokens.isEmpty())
        return;

    // Matching bracket highlight stays active whenever the caret touches a bracket.
    if (editor.textCursor().hasSelection())
        return;
    const int maxDocPos = qMax(0, editor.document()->characterCount() - 1);
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto &ed = spec.editor;
    const QColor errorFg(ed.errorText);
    const QColor errorBg(ed.errorBg);
    const int caretIdx = findBracketTokenAtCaret(analysis, editor.textCursor().position());
    if (caretIdx < 0)
        return;
    const BracketToken &tok = analysis.tokens[caretIdx];
    if (tok.matched && tok.partnerIndex >= 0 && tok.partnerIndex < int(analysis.tokens.size())) {
        const QColor pairBg(ed.pairBg);
        const QColor pairFg = editor.rainbowBracketsEnabled_
            ? rainbowBracketColor(tok.depth, spec)
            : QColor(ed.foreground);
        const int p0 = tok.pos;
        const int p1 = analysis.tokens[tok.partnerIndex].pos;
        if (qAbs(p0 - p1) == 1) {
            const int lo = qMin(p0, p1);
            const int hi = qMax(p0, p1) + 1;
            if (lo >= 0 && hi <= maxDocPos) {
                QTextEdit::ExtraSelection match;
                match.cursor = QTextCursor(editor.document());
                match.cursor.setPosition(lo);
                match.cursor.setPosition(hi, QTextCursor::KeepAnchor);
                match.format.setBackground(pairBg);
                match.format.setForeground(pairFg);
                match.format.setFontWeight(QFont::Bold);
                selections << match;
            }
        } else {
            const int positions[2] = {p0, p1};
            for (int idx = 0; idx < 2; ++idx) {
                const int pos = positions[idx];
                if (pos < 0 || pos >= maxDocPos)
                    continue;
                QTextEdit::ExtraSelection match;
                match.cursor = QTextCursor(editor.document());
                match.cursor.setPosition(pos);
                match.cursor.setPosition(pos + 1, QTextCursor::KeepAnchor);
                match.format.setBackground(pairBg);
                match.format.setForeground(pairFg);
                match.format.setFontWeight(QFont::Bold);
                selections << match;
            }
        }
    } else if (tok.pos >= 0 && tok.pos < maxDocPos) {
        QTextEdit::ExtraSelection unmatched;
        unmatched.cursor = QTextCursor(editor.document());
        unmatched.cursor.setPosition(tok.pos);
        unmatched.cursor.setPosition(tok.pos + 1, QTextCursor::KeepAnchor);
        unmatched.format.setBackground(errorBg);
        unmatched.format.setForeground(errorFg);
        unmatched.format.setFontWeight(QFont::Bold);
        selections << unmatched;
    }
}

void paintEditorBracketPairMatch(const SqlEditor &editor, const QRect &clipRect) {
    if (editor.largeDocument_ || !editor.document() || !editor.viewport() ||
        clipRect.isEmpty() || editor.textCursor().hasSelection()) {
        return;
    }
    const BracketAnalysis &analysis = ensureEditorBracketAnalysis(editor);
    if (analysis.skipped || analysis.tokens.isEmpty())
        return;
    const int caretIdx = findBracketTokenAtCaret(analysis, editor.textCursor().position());
    if (caretIdx < 0)
        return;
    const BracketToken &tok = analysis.tokens[caretIdx];
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    QPainter painter(editor.viewport());
    painter.setClipRect(clipRect);
    painter.setRenderHint(QPainter::Antialiasing, true);

    auto charRect = [&](int docPos) -> QRectF {
        const QTextDocument *doc = editor.document();
        if (!doc || docPos < 0)
            return {};
        const QTextBlock block = doc->findBlock(docPos);
        if (!block.isValid() || !block.isVisible())
            return {};
        const QTextLayout *layout = block.layout();
        if (!layout || layout->lineCount() <= 0)
            return {};
        const int col = docPos - block.position();
        const QTextLine line = layout->lineForTextPosition(col);
        if (!line.isValid())
            return {};
        const QPointF offset = editor.contentOffset();
        const QRectF bounds = editor.blockBoundingGeometry(block).translated(offset);
        const qreal docMargin = doc->documentMargin();
        const qreal x0 = bounds.left() + docMargin + line.cursorToX(col);
        const qreal x1 = bounds.left() + docMargin + line.cursorToX(col + 1);
        const qreal lo = std::floor(qMin(x0, x1));
        const qreal hi = std::ceil(qMax(x0, x1));
        const qreal top = std::floor(bounds.top() + line.y());
        const qreal bottom = std::ceil(bounds.top() + line.y() + line.height());
        return QRectF(lo, top, qMax(6.0, hi - lo), qMax(10.0, bottom - top));
    };

    auto drawBox = [&](int docPos, const QColor &fill, const QColor &border) {
        QRectF r = charRect(docPos);
        if (!r.isValid())
            return;
        r = r.adjusted(0.5, 1.0, -0.5, -1.0);
        if (!r.intersects(QRectF(clipRect).adjusted(-2.0, -2.0, 2.0, 2.0)))
            return;
        painter.setBrush(fill);
        painter.setPen(QPen(border, 1.0));
        painter.drawRoundedRect(r, 2.0, 2.0);
    };

    if (tok.matched && tok.partnerIndex >= 0 && tok.partnerIndex < int(analysis.tokens.size())) {
        const QColor accent(c.accent);
        const QColor pairFg = editor.rainbowBracketsEnabled_
            ? rainbowBracketColor(tok.depth, spec)
            : QColor(ed.foreground);
        QColor fill = accent;
        fill.setAlpha(spec.isDark ? 68 : 44);
        QColor border = blendBracketColor(pairFg, accent, 0.5);
        border.setAlpha(spec.isDark ? 215 : 195);
        drawBox(tok.pos, fill, border);
        drawBox(analysis.tokens[tok.partnerIndex].pos, fill, border);
    } else {
        QColor fill(c.danger);
        fill.setAlpha(spec.isDark ? 60 : 40);
        QColor border(c.danger);
        border.setAlpha(215);
        drawBox(tok.pos, fill, border);
    }
}

void paintEditorBracketPairGuides(const SqlEditor &editor, const QRect &clipRect) {
    if (!editor.bracketPairGuidesEnabled_ || editor.largeDocument_ ||
        !editor.document() || !editor.viewport() || clipRect.isEmpty()) {
        return;
    }
    const BracketAnalysis &analysis = ensureEditorBracketAnalysis(editor);
    if (analysis.skipped || analysis.multilinePairIndices.isEmpty())
        return;

    const qreal spaceWidth = QFontMetricsF(editor.font()).horizontalAdvance(QLatin1Char(' '));
    if (spaceWidth <= 0.5)
        return;

    const QTextBlock firstBlock = editor.firstVisibleBlock();
    if (!firstBlock.isValid())
        return;
    const QPointF offset = editor.contentOffset();
    const qreal clipTop = clipRect.top();
    const qreal clipBottom = clipRect.bottom() + 1;
    const qreal clipLeft = clipRect.left() - 1;
    const qreal clipRight = clipRect.right() + 1;

    const int firstVisibleLine = firstBlock.blockNumber();
    int lastVisibleLine = firstVisibleLine;
    for (QTextBlock b = firstBlock; b.isValid(); b = editor.nextVisibleBlock(b)) {
        const QRectF bounds = editor.blockBoundingGeometry(b).translated(offset);
        if (bounds.top() > clipBottom)
            break;
        lastVisibleLine = b.blockNumber();
    }

    const int activePairIdx =
        findActiveEnclosingBracketPair(analysis, editor.textCursor().position());

    QVector<int> toPaint;
    toPaint.reserve(kMaxPaintedBracketGuides);
    bool activeIncluded = false;
    for (const int pairIdx : analysis.multilinePairIndices) {
        const BracketPair &pair = analysis.pairs[pairIdx];
        if (pair.openLine > lastVisibleLine)
            break;
        if (pair.closeLine < firstVisibleLine)
            continue;
        if (pairIdx == activePairIdx) {
            toPaint.append(pairIdx);
            activeIncluded = true;
            continue;
        }
        if (int(toPaint.size()) < kMaxPaintedBracketGuides)
            toPaint.append(pairIdx);
    }
    if (activePairIdx >= 0 && !activeIncluded) {
        const BracketPair &activePair = analysis.pairs[activePairIdx];
        if (activePair.openLine <= lastVisibleLine && activePair.closeLine >= firstVisibleLine)
            toPaint.append(activePairIdx);
    }
    if (toPaint.isEmpty())
        return;

    const QTextDocument *doc = editor.document();
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const int inactiveAlpha = spec.isDark ? 40 : 32;
    const int activeAlpha = spec.isDark ? 140 : 120;
    const qreal fallbackLineHeight = QFontMetricsF(editor.font()).height();

    QPainter painter(editor.viewport());
    painter.setClipRect(clipRect);
    painter.setRenderHint(QPainter::Antialiasing, false);

    auto lineOriginX = [&](const QTextBlock &block) -> qreal {
        const QRectF bounds = editor.blockBoundingGeometry(block).translated(offset);
        const QTextLayout *layout = block.layout();
        return bounds.left() + ((layout && layout->lineCount() > 0)
                                    ? layout->lineAt(0).cursorToX(0)
                                    : 0.0);
    };
    const qreal defaultOriginX = lineOriginX(firstBlock);

    for (const int pairIdx : toPaint) {
        const BracketPair &pair = analysis.pairs[pairIdx];
        const bool isActive = (pairIdx == activePairIdx);
        QColor color = rainbowBracketColor(pair.depth, spec);
        color.setAlpha(isActive ? activeAlpha : inactiveAlpha);

        const int guideCol = qMin(pair.openLineIndent, pair.closeLineIndent);
        qreal originX = defaultOriginX;

        qreal yStart = clipTop;
        const QTextBlock openBlock = doc->findBlockByNumber(pair.openLine);
        if (openBlock.isValid()) {
            originX = lineOriginX(openBlock);
            const QRectF openBounds = editor.blockBoundingGeometry(openBlock).translated(offset);
            const QTextLayout *openLayout = openBlock.layout();
            if (openLayout && openLayout->lineCount() > 0) {
                const QTextLine openLine = openLayout->lineForTextPosition(pair.openColumn);
                yStart = openLine.isValid()
                    ? (openBounds.top() + openLine.y() + openLine.height())
                    : openBounds.bottom();
            } else {
                yStart = openBounds.bottom();
            }
        }

        qreal yEnd = clipBottom;
        bool drawHorizontal = false;
        qreal closeX = 0.0;
        const QTextBlock closeBlock = doc->findBlockByNumber(pair.closeLine);
        if (closeBlock.isValid()) {
            if (!openBlock.isValid())
                originX = lineOriginX(closeBlock);
            const QRectF closeBounds = editor.blockBoundingGeometry(closeBlock).translated(offset);
            const QTextLayout *closeLayout = closeBlock.layout();
            qreal closeTop = closeBounds.top();
            qreal closeHeight = fallbackLineHeight;
            if (closeLayout && closeLayout->lineCount() > 0) {
                const QTextLine closeLine = closeLayout->lineForTextPosition(pair.closeColumn);
                if (closeLine.isValid()) {
                    closeTop = closeBounds.top() + closeLine.y();
                    closeHeight = closeLine.height();
                } else {
                    closeHeight = closeLayout->lineAt(0).height();
                }
            }
            if (isActive && pair.closeColumn > guideCol &&
                isWhitespaceBeforeColumn(closeBlock.text(), pair.closeColumn)) {
                drawHorizontal = true;
                const qreal closeOriginX = lineOriginX(closeBlock);
                if (closeLayout && closeLayout->lineCount() > 0) {
                    const QTextLine closeLine = closeLayout->lineForTextPosition(pair.closeColumn);
                    closeX = std::floor(closeLine.isValid()
                                            ? (closeBounds.left() + closeLine.cursorToX(pair.closeColumn))
                                            : (closeOriginX + pair.closeColumn * spaceWidth));
                } else {
                    closeX = std::floor(closeOriginX + pair.closeColumn * spaceWidth);
                }
                yEnd = std::floor(closeTop + closeHeight * 0.5);
            } else {
                yEnd = closeTop + closeHeight;
            }
        }

        const qreal x = std::floor(originX + guideCol * spaceWidth);
        const qreal clampedStart = qMax(yStart, clipTop);
        const qreal clampedEnd = qMin(yEnd, clipBottom);
        if (clampedEnd > clampedStart && x >= clipLeft && x <= clipRight) {
            painter.fillRect(QRectF(x, clampedStart, 1.0, clampedEnd - clampedStart), color);
        }
        if (drawHorizontal && yEnd >= clipTop && yEnd <= clipBottom && closeX > x) {
            const qreal hLeft = qMax(x, clipLeft);
            const qreal hRight = qMin(closeX, clipRight);
            if (hRight > hLeft)
                painter.fillRect(QRectF(hLeft, yEnd, hRight - hLeft, 1.0), color);
        }
    }
}

void onEditorBracketPairCursorMoved(SqlEditor &editor) {
    if (editor.largeDocument_)
        return;
    const BracketAnalysis &analysis = ensureEditorBracketAnalysis(editor);
    bool dirty = false;

    const int caretIdx = editor.textCursor().hasSelection()
        ? -1
        : findBracketTokenAtCaret(analysis, editor.textCursor().position());
    QPair<int, int> matchedRange{-1, -1};
    if (caretIdx >= 0) {
        const BracketToken &tok = analysis.tokens[caretIdx];
        matchedRange = (tok.matched && tok.partnerIndex >= 0 && tok.partnerIndex < int(analysis.tokens.size()))
            ? QPair<int, int>{tok.pos, analysis.tokens[tok.partnerIndex].pos}
            : QPair<int, int>{tok.pos, -1};
    }
    if (matchedRange != editor.lastMatchedCaretBracket_) {
        editor.lastMatchedCaretBracket_ = matchedRange;
        dirty = true;
    }

    if (editor.bracketPairGuidesEnabled_) {
        const int activePairIdx =
            findActiveEnclosingBracketPair(analysis, editor.textCursor().position());
        const QPair<int, int> activeRange =
            (activePairIdx >= 0 && activePairIdx < int(analysis.pairs.size()))
                ? QPair<int, int>{analysis.pairs[activePairIdx].openPos,
                                  analysis.pairs[activePairIdx].closePos}
                : QPair<int, int>{-1, -1};
        if (activeRange != editor.lastActiveBracketPair_) {
            editor.lastActiveBracketPair_ = activeRange;
            dirty = true;
        }
    }

    if (dirty) {
        if (auto *vp = editor.viewport())
            vp->update();
    }
}

void onEditorBracketPairViewportScrolled(SqlEditor &editor) {
    Q_UNUSED(editor);
}

void SqlEditor::setRainbowBracketsEnabled(bool enabled) {
    if (rainbowBracketsEnabled_ == enabled)
        return;
    rainbowBracketsEnabled_ = enabled;
    lastBracketScrollBlock_ = -1;
    if (bracketCache_)
        bracketCache_->dirtyRainbowLines.clear();
    if (!rehighlightingRainbow_) {
        rehighlightingRainbow_ = true;
        rehighlightSyntax();
        rehighlightingRainbow_ = false;
    }
    scheduleEditorSelections();
}

void SqlEditor::setBracketPairGuidesEnabled(bool enabled) {
    if (bracketPairGuidesEnabled_ == enabled)
        return;
    bracketPairGuidesEnabled_ = enabled;
    lastActiveBracketPair_ = {-1, -1};
    if (auto *vp = viewport())
        vp->update();
}
