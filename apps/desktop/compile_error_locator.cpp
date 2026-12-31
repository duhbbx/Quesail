// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "compile_error_locator.hpp"

#include "editor.hpp"
#include "quesail/i18n.hpp"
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
#include <algorithm>
#include <cmath>
#include <cstdlib>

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

    void setCustomLinks(const QHash<int, QPair<int, int>> &blockLocations,
                        std::function<void(int blockNumber, int line, int column)> callback) {
        customMode_ = true;
        customBlockLocations_ = blockLocations;
        customCallback_ = std::move(callback);
        refresh();
    }

    void clearCustomLinks() {
        if (!customMode_)
            return;
        customMode_ = false;
        customBlockLocations_.clear();
        customCallback_ = {};
        refresh();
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

        const auto &c = activeThemeSpec().colors;
        QTextCharFormat linkFmt;
        linkFmt.setForeground(QColor(c.accent));
        linkFmt.setFontUnderline(true);

        if (customMode_) {
            blockLocations_ = customBlockLocations_;
            if (blockLocations_.isEmpty()) {
                if (editor_->viewport())
                    editor_->viewport()->setCursor(Qt::IBeamCursor);
                return;
            }
            for (auto it = blockLocations_.cbegin(); it != blockLocations_.cend(); ++it) {
                const QTextBlock block = doc->findBlockByNumber(it.key());
                if (!block.isValid() || block.length() <= 1)
                    continue;
                QTextCursor cursor(block);
                cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                cursor.mergeCharFormat(linkFmt);
            }
            return;
        }

        const QVector<CompileErrorLocation> locs = parseCompileErrorLocations(editor_->toPlainText());
        if (locs.isEmpty()) {
            if (editor_->viewport())
                editor_->viewport()->setCursor(Qt::IBeamCursor);
            return;
        }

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
            const bool hit = blockHitAtPos(compileMousePos(mouse)) >= 0;
            editor_->viewport()->setCursor(hit ? Qt::PointingHandCursor : Qt::IBeamCursor);
        } else if (event->type() == QEvent::MouseButtonRelease) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton && !editor_->textCursor().hasSelection()) {
                const int blockNum = blockHitAtPos(compileMousePos(mouse));
                if (blockNum >= 0) {
                    const auto loc = blockLocations_.value(blockNum);
                    if (customMode_ && customCallback_) {
                        customCallback_(blockNum, loc.first, loc.second);
                        return true;
                    }
                    if (!customMode_ && loc.first > 0 && callback_) {
                        callback_(loc.first, loc.second);
                        return true;
                    }
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    int blockHitAtPos(const QPoint &pos) const {
        if (!editor_)
            return -1;
        const QTextCursor cursor = editor_->cursorForPosition(pos);
        const QTextBlock block = cursor.block();
        if (!block.isValid())
            return -1;
        if (!blockLocations_.contains(block.blockNumber()))
            return -1;
        const QRect cr = editor_->cursorRect(cursor);
        if (pos.y() < cr.top() - 4 || pos.y() > cr.bottom() + 4)
            return -1;
        return block.blockNumber();
    }

    QPointer<QPlainTextEdit> editor_;
    std::function<void(int line, int column)> callback_;
    std::function<void(int blockNumber, int line, int column)> customCallback_;
    QHash<int, QPair<int, int>> blockLocations_;
    QHash<int, QPair<int, int>> customBlockLocations_;
    bool customMode_ = false;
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

QString normalizeLineEndings(const QString &text) {
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return normalized;
}

bool isIdentChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') ||
           ch == QLatin1Char('$') || ch == QLatin1Char('#');
}

bool isNoiseErrorToken(const QString &token) {
    static const QSet<QString> kNoise{
        QStringLiteral("SQL"), QStringLiteral("PL/SQL"), QStringLiteral("PLPGSQL"),
        QStringLiteral("ERROR"), QStringLiteral("WARNING"), QStringLiteral("LINE"),
        QStringLiteral("COLUMN"), QStringLiteral("POSITION"), QStringLiteral("UNKNOWN"),
        QStringLiteral("INVALID"), QStringLiteral("NULL"), QStringLiteral("EOF"),
        QStringLiteral("FUNCTION"), QStringLiteral("PROCEDURE"), QStringLiteral("TRIGGER"),
        QStringLiteral("VIEW"), QStringLiteral("PACKAGE"), QStringLiteral("BODY"),
        QStringLiteral("STATEMENT"), QStringLiteral("COMPILATION"), QStringLiteral("SYNTAX")
    };
    return kNoise.contains(token.toUpper());
}

void appendTokenCandidate(QStringList &out, QSet<QString> &seenLower, const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return;
    const auto addOne = [&](const QString &t) {
        if (t.isEmpty() || isNoiseErrorToken(t))
            return;
        const QString lower = t.toLower();
        if (seenLower.contains(lower))
            return;
        seenLower.insert(lower);
        out.push_back(t);
    };
    addOne(trimmed);
    const int dot = trimmed.lastIndexOf(QLatin1Char('.'));
    if (dot > 0 && dot + 1 < int(trimmed.size())) {
        const QString tail = trimmed.mid(dot + 1).trimmed();
        static const QRegularExpression identRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$#]*$"));
        if (identRe.match(tail).hasMatch())
            addOne(tail);
    }
}

QString scopeErrorTextForLine(const QString &errorText, int rawLine, int rawColumn) {
    const QString normalized = normalizeLineEndings(errorText);
    if (rawLine <= 0 || normalized.isEmpty())
        return normalized;
    const QVector<CompileErrorLocation> locs = parseCompileErrorLocations(normalized);
    if (locs.isEmpty())
        return normalized;
    int matchIdx = -1;
    for (int i = 0; i < int(locs.size()); ++i) {
        if (locs.at(i).line != rawLine)
            continue;
        if (rawColumn > 0 && locs.at(i).column == rawColumn) {
            matchIdx = i;
            break;
        }
        if (matchIdx < 0)
            matchIdx = i;
    }
    if (matchIdx < 0 || locs.at(matchIdx).blockIndex < 0)
        return normalized;
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    int start = locs.at(matchIdx).blockIndex;
    int end = qMin(int(lines.size()), start + 4);
    if (matchIdx + 1 < int(locs.size()) && locs.at(matchIdx + 1).blockIndex > start)
        end = qMin(end, locs.at(matchIdx + 1).blockIndex);
    // Include an immediately preceding header/ERROR line when it does not belong
    // to an earlier location (e.g. "ERROR: column \"x\" ...\nCONTEXT: PL/pgSQL ... line 4").
    const int prevLocEnd = (matchIdx > 0) ? (locs.at(matchIdx - 1).blockIndex + 1) : 0;
    if (start > prevLocEnd && lines.at(start).trimmed().startsWith(QStringLiteral("CONTEXT:"), Qt::CaseInsensitive))
        start = qMax(prevLocEnd, start - 1);
    QStringList slice;
    for (int i = start; i < end; ++i)
        slice.push_back(lines.at(i));
    return slice.join(QLatin1Char('\n'));
}

struct TokenAnchorMatch {
    int line = 0;       // 1-based
    int column = 0;     // 1-based
    int length = 0;
    int tokenIndex = 0;
    int distance = 0;
    QString token;
};

int minDistanceToCandidates(int line, const QVector<int> &candidates) {
    if (candidates.isEmpty())
        return 0;
    int best = std::abs(line - candidates.first());
    for (int i = 1; i < int(candidates.size()); ++i)
        best = qMin(best, std::abs(line - candidates.at(i)));
    return best;
}

TokenAnchorMatch findTokenAnchorInRange(const QStringList &lines,
                                        const QStringList &tokens,
                                        const QVector<int> &candidateLines,
                                        int rangeMinLine,
                                        int rangeMaxLine) {
    TokenAnchorMatch best;
    if (lines.isEmpty() || tokens.isEmpty())
        return best;

    const int maxLineIdx = int(lines.size());
    const int minLine = qBound(1, rangeMinLine, maxLineIdx);
    const int maxLine = qBound(minLine, rangeMaxLine, maxLineIdx);
    const int primaryCandidate = candidateLines.isEmpty() ? 0 : candidateLines.first();

    QVector<QString> tokensLower;
    tokensLower.reserve(tokens.size());
    for (const QString &t : tokens)
        tokensLower.push_back(t.toLower());

    bool inBlockComment = false;
    for (int lineIdx = 0; lineIdx < maxLine; ++lineIdx) {
        const QString &line = lines.at(lineIdx);
        const int lineNum = lineIdx + 1;
        const bool checkThisLine = (lineNum >= minLine && lineNum <= maxLine);
        const int len = int(line.size());
        bool inSingleQuote = false;

        int i = 0;
        while (i < len) {
            const QChar ch = line.at(i);
            const QChar next = (i + 1 < len) ? line.at(i + 1) : QChar();

            if (inBlockComment) {
                if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                    inBlockComment = false;
                    i += 2;
                } else {
                    ++i;
                }
                continue;
            }
            if (inSingleQuote) {
                if (ch == QLatin1Char('\'')) {
                    if (next == QLatin1Char('\'')) {
                        i += 2;
                        continue;
                    }
                    inSingleQuote = false;
                }
                ++i;
                continue;
            }
            if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
                break; // single-line comment
            }
            if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
                inBlockComment = true;
                i += 2;
                continue;
            }
            if (ch == QLatin1Char('\'')) {
                inSingleQuote = true;
                ++i;
                continue;
            }

            if (!checkThisLine) {
                ++i;
                continue;
            }

            const bool prevIsIdent = (i > 0) && isIdentChar(line.at(i - 1));
            if (!prevIsIdent && (ch.isLetter() || ch == QLatin1Char('_'))) {
                const QString remainingLower = line.mid(i).toLower();
                for (int ti = 0; ti < int(tokens.size()); ++ti) {
                    const QString &tokLower = tokensLower.at(ti);
                    const int tokLen = int(tokLower.size());
                    if (tokLen <= 0 || i + tokLen > len)
                        continue;
                    if (!remainingLower.startsWith(tokLower))
                        continue;
                    const bool afterIsIdent = (i + tokLen < len) && isIdentChar(line.at(i + tokLen));
                    if (afterIsIdent)
                        continue;

                    TokenAnchorMatch cand;
                    cand.line = lineNum;
                    cand.column = i + 1;
                    cand.length = tokLen;
                    cand.tokenIndex = ti;
                    cand.distance = minDistanceToCandidates(lineNum, candidateLines);
                    cand.token = line.mid(i, tokLen);

                    bool better = (best.line == 0);
                    if (!better) {
                        if (candidateLines.isEmpty()) {
                            if (cand.tokenIndex != best.tokenIndex)
                                better = cand.tokenIndex < best.tokenIndex;
                            else if (cand.line != best.line)
                                better = cand.line < best.line;
                            else
                                better = cand.column < best.column;
                        } else {
                            if (cand.distance != best.distance) {
                                better = cand.distance < best.distance;
                            } else if (cand.tokenIndex != best.tokenIndex) {
                                better = cand.tokenIndex < best.tokenIndex;
                            } else {
                                const bool candAtOrAfter = cand.line >= primaryCandidate;
                                const bool bestAtOrAfter = best.line >= primaryCandidate;
                                if (candAtOrAfter != bestAtOrAfter)
                                    better = candAtOrAfter;
                                else if (cand.line != best.line)
                                    better = cand.line < best.line;
                                else
                                    better = cand.column < best.column;
                            }
                        }
                    }
                    if (better)
                        best = cand;
                    break;
                }
            }
            ++i;
        }
    }
    return best;
}

TokenAnchorMatch findTokenAnchorInLines(const QStringList &lines,
                                        const QStringList &tokens,
                                        const QVector<int> &candidateLines,
                                        int radius) {
    if (lines.isEmpty() || tokens.isEmpty())
        return {};
    if (candidateLines.isEmpty())
        return findTokenAnchorInRange(lines, tokens, candidateLines, 1, int(lines.size()));
    TokenAnchorMatch best;
    const int primaryCandidate = candidateLines.first();
    for (int candLine : candidateLines) {
        const TokenAnchorMatch m = findTokenAnchorInRange(
            lines, tokens, candidateLines, candLine - radius, candLine + radius);
        if (m.line <= 0)
            continue;
        bool better = (best.line == 0);
        if (!better) {
            if (m.distance != best.distance) {
                better = m.distance < best.distance;
            } else if (m.tokenIndex != best.tokenIndex) {
                better = m.tokenIndex < best.tokenIndex;
            } else {
                const bool mAtOrAfter = m.line >= primaryCandidate;
                const bool bestAtOrAfter = best.line >= primaryCandidate;
                if (mAtOrAfter != bestAtOrAfter)
                    better = mAtOrAfter;
                else if (m.line != best.line)
                    better = m.line < best.line;
                else
                    better = m.column < best.column;
            }
        }
        if (better)
            best = m;
    }
    return best;
}

QString stripCreateOrReplacePrefix(const QString &line) {
    static const QRegularExpression prefixRe(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?"),
        QRegularExpression::CaseInsensitiveOption);
    QString out = line;
    out.remove(prefixRe);
    return out.trimmed().simplified();
}

int computeTriggerHeaderLines(const QString &fullDdl, const QString &editorText) {
    if (fullDdl.isEmpty() || editorText.isEmpty())
        return 0;
    int pos = fullDdl.indexOf(editorText);
    if (pos < 0) {
        const QStringList bodyLines = editorText.split(QLatin1Char('\n'));
        for (const QString &bl : bodyLines) {
            const QString t = bl.trimmed();
            if (!t.isEmpty()) {
                pos = fullDdl.indexOf(t);
                break;
            }
        }
    }
    if (pos <= 0)
        return 0;
    return fullDdl.left(pos).count(QLatin1Char('\n'));
}

QStringList extractCompileErrorTokens(const QString &errorText) {
    QStringList out;
    if (errorText.isEmpty())
        return out;
    QSet<QString> seenLower;

    static const QRegularExpression bracketRe(
        QStringLiteral("\\[([A-Za-z_][A-Za-z0-9_$#.]*)\\]"));
    static const QRegularExpression doubleQuoteRe(
        QStringLiteral("\"([A-Za-z_][A-Za-z0-9_$#.]*)\""));
    static const QRegularExpression singleQuoteRe(
        QStringLiteral("'([A-Za-z_][A-Za-z0-9_$#.]*)'"));
    static const QRegularExpression backtickRe(
        QStringLiteral("`([A-Za-z_][A-Za-z0-9_$#.]*)`"));

    const QRegularExpression *patterns[] = {&bracketRe, &doubleQuoteRe, &singleQuoteRe, &backtickRe};
    for (const QRegularExpression *re : patterns) {
        QRegularExpressionMatchIterator it = re->globalMatch(errorText);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            appendTokenCandidate(out, seenLower, m.captured(1));
        }
    }
    return out;
}

bool isPostgresPlPgSqlBodyRelativeError(const QString &errorText) {
    if (errorText.isEmpty())
        return false;
    static const QRegularExpression plpgsqlRe(
        QStringLiteral("PL/pgSQL"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bodyLineRe(
        QStringLiteral("\\bline\\s+\\d+\\b"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression ddlLineColonRe(
        QStringLiteral("\\bLINE\\s+\\d+\\s*:"));
    return plpgsqlRe.match(errorText).hasMatch() &&
           bodyLineRe.match(errorText).hasMatch() &&
           !ddlLineColonRe.match(errorText).hasMatch();
}

CalibratedCompileLocation calibrateCompileErrorLocation(
    int rawLine, int rawColumn, const CompileErrorCalibrationContext &ctx) {
    CalibratedCompileLocation out;
    const QString editorNorm = normalizeLineEndings(ctx.editorText);
    const QString fullNorm = ctx.fullDdlText.isEmpty()
        ? editorNorm
        : normalizeLineEndings(ctx.fullDdlText);
    const QStringList editorLines = editorNorm.isEmpty()
        ? QStringList{}
        : editorNorm.split(QLatin1Char('\n'));
    const QStringList fullLines = fullNorm.isEmpty()
        ? QStringList{}
        : fullNorm.split(QLatin1Char('\n'));
    if (editorLines.isEmpty() && fullLines.isEmpty())
        return out;

    const QString scopedErr = scopeErrorTextForLine(ctx.errorText, rawLine, rawColumn);
    const QStringList tokens = extractCompileErrorTokens(scopedErr);
    constexpr int kSearchRadius = 8;

    // Case A: no line number reported by server -> token-only whole-document fallback
    if (rawLine <= 0) {
        if (tokens.isEmpty())
            return out;
        if (!editorLines.isEmpty()) {
            const TokenAnchorMatch m = findTokenAnchorInLines(editorLines, tokens, {}, kSearchRadius);
            if (m.line > 0) {
                out.line = m.line;
                out.column = m.column;
                out.highlightLength = m.length;
                out.matchedToken = m.token;
                return out;
            }
        }
        if (ctx.triggerBodyMode && !fullLines.isEmpty()) {
            const TokenAnchorMatch m = findTokenAnchorInLines(fullLines, tokens, {}, kSearchRadius);
            if (m.line > 0) {
                out.line = m.line;
                out.column = m.column;
                out.highlightLength = m.length;
                out.requiresFullDdlMode = true;
                out.matchedToken = m.token;
                return out;
            }
        }
        return out;
    }

    // Case B: structural offset + token anchor
    int adjustedFullLine = rawLine;
    if (isPostgresPlPgSqlBodyRelativeError(scopedErr)) {
        static const QRegularExpression dollarTagRe(QStringLiteral("\\$[A-Za-z0-9_]*\\$"));
        const int scanLimit = qMin(40, int(fullLines.size()));
        for (int i = 0; i < scanLimit; ++i) {
            const QRegularExpressionMatch dm = dollarTagRe.match(fullLines.at(i));
            if (dm.hasMatch()) {
                const QString afterTag = fullLines.at(i).mid(dm.capturedEnd()).trimmed();
                // PG counts body line 1 as the line after `AS $tag$` when nothing follows on that line,
                // or the same line when code starts immediately after `$tag$`.
                adjustedFullLine = afterTag.isEmpty() ? (i + 1 + rawLine) : (i + rawLine);
                break;
            }
        }
    } else if (!ctx.serverDebugSql.trimmed().isEmpty()) {
        const QStringList debugLines = normalizeLineEndings(ctx.serverDebugSql).split(QLatin1Char('\n'));
        int debugIdx = -1;
        QString debugSig;
        for (int i = 0; i < int(debugLines.size()); ++i) {
            const QString sig = stripCreateOrReplacePrefix(debugLines.at(i));
            if (!sig.isEmpty()) {
                debugIdx = i;
                debugSig = sig;
                break;
            }
        }
        if (debugIdx >= 0 && !debugSig.isEmpty()) {
            const int scanLimit = qMin(16, int(fullLines.size()));
            for (int i = 0; i < scanLimit; ++i) {
                const QString fullSig = stripCreateOrReplacePrefix(fullLines.at(i));
                if (!fullSig.isEmpty() && fullSig.startsWith(debugSig, Qt::CaseInsensitive)) {
                    const int delta = i - debugIdx;
                    if (std::abs(delta) <= 15)
                        adjustedFullLine += delta;
                    break;
                }
            }
        }
    } else {
        int leadingBlanks = 0;
        while (leadingBlanks < int(fullLines.size()) && fullLines.at(leadingBlanks).trimmed().isEmpty())
            ++leadingBlanks;
        const bool oracleOrDmFamily =
            quesail::usesOracleSql(ctx.driver) ||
            ctx.driver == quesail::DatabaseKind::Dameng ||
            ctx.driver == quesail::DatabaseKind::YashanDb ||
            ctx.driver == quesail::DatabaseKind::Kingbase;
        if (leadingBlanks > 0 && oracleOrDmFamily)
            adjustedFullLine += leadingBlanks;
    }

    QVector<int> fullCandidates{qMax(1, adjustedFullLine)};
    if (ctx.objectKind == QLatin1String("view") || ctx.objectKind == QLatin1String("materializedView")) {
        static const QRegularExpression viewAsRe(
            QStringLiteral("\\bAS\\b(?:\\s*$|\\s+(SELECT|WITH)\\b)"),
            QRegularExpression::CaseInsensitiveOption);
        const int scanLimit = qMin(16, int(fullLines.size()));
        for (int i = 0; i < scanLimit; ++i) {
            const QRegularExpressionMatch m = viewAsRe.match(fullLines.at(i));
            if (!m.hasMatch())
                continue;
            const bool bodyOnSameLine = !m.captured(1).isEmpty();
            const int viewBodyLine = bodyOnSameLine ? (rawLine + i) : (rawLine + i + 1);
            if (viewBodyLine > 0 && viewBodyLine <= int(fullLines.size()) &&
                !fullCandidates.contains(viewBodyLine)) {
                fullCandidates.push_back(viewBodyLine);
            }
            break;
        }
    }

    if (ctx.triggerBodyMode && !fullLines.isEmpty() && !editorLines.isEmpty()) {
        const int headerLines = computeTriggerHeaderLines(fullNorm, editorNorm);
        if (adjustedFullLine <= headerLines && headerLines > 0) {
            const TokenAnchorMatch m = findTokenAnchorInLines(fullLines, tokens, fullCandidates, kSearchRadius);
            if (m.line > 0) {
                out.line = m.line;
                out.column = m.column;
                out.highlightLength = m.length;
                out.requiresFullDdlMode = true;
                out.matchedToken = m.token;
                return out;
            }
            out.line = qBound(1, adjustedFullLine, int(fullLines.size()));
            out.column = qMax(0, rawColumn);
            out.requiresFullDdlMode = true;
            return out;
        }

        QVector<int> editorCandidates;
        editorCandidates.reserve(fullCandidates.size());
        for (int c : fullCandidates) {
            const int ec = qMax(1, c - headerLines);
            if (!editorCandidates.contains(ec))
                editorCandidates.push_back(ec);
        }
        const TokenAnchorMatch m = findTokenAnchorInLines(editorLines, tokens, editorCandidates, kSearchRadius);
        if (m.line > 0) {
            out.line = m.line;
            out.column = m.column;
            out.highlightLength = m.length;
            out.matchedToken = m.token;
            return out;
        }
        if (!tokens.isEmpty() && headerLines > 0) {
            const TokenAnchorMatch hm = findTokenAnchorInRange(fullLines, tokens, fullCandidates, 1, headerLines);
            if (hm.line > 0) {
                out.line = hm.line;
                out.column = hm.column;
                out.highlightLength = hm.length;
                out.requiresFullDdlMode = true;
                out.matchedToken = hm.token;
                return out;
            }
        }
        out.line = qBound(1, adjustedFullLine - headerLines, int(editorLines.size()));
        out.column = qMax(0, rawColumn);
        return out;
    }

    const QStringList &targetLines = editorLines.isEmpty() ? fullLines : editorLines;
    const TokenAnchorMatch m = findTokenAnchorInLines(targetLines, tokens, fullCandidates, kSearchRadius);
    if (m.line > 0) {
        out.line = m.line;
        out.column = m.column;
        out.highlightLength = m.length;
        out.matchedToken = m.token;
        return out;
    }
    out.line = qBound(1, adjustedFullLine, int(targetLines.size()));
    out.column = qMax(0, rawColumn);
    return out;
}

QString formatCompactCompileErrorLine(const QString &errorText, int maxLogicalSegments) {
    const QString normalized = normalizeLineEndings(errorText);
    if (normalized.trimmed().isEmpty())
        return {};
    const QStringList rawLines = normalized.split(QLatin1Char('\n'));
    QStringList nonEmpty;
    nonEmpty.reserve(rawLines.size());
    for (const QString &raw : rawLines) {
        const QString t = raw.trimmed();
        if (!t.isEmpty())
            nonEmpty.push_back(t);
    }
    if (nonEmpty.isEmpty())
        return {};
    QStringList segments;
    for (int i = 0; i < int(nonEmpty.size()); ++i) {
        QString seg = nonEmpty.at(i);
        while ((seg.endsWith(QLatin1Char(':')) || seg.endsWith(QChar(0xFF1A))) &&
               i + 1 < int(nonEmpty.size())) {
            const QString &next = nonEmpty.at(i + 1);
            if (next.startsWith(QLatin1Char('[')) || next.startsWith(QChar(0x00D7)))
                break;
            seg += QLatin1Char(' ') + next;
            ++i;
        }
        segments.push_back(seg);
        if (maxLogicalSegments > 0 && int(segments.size()) >= maxLogicalSegments)
            break;
    }
    return segments.join(QStringLiteral(" ; "));
}

PackageCompileErrorTarget inferPackageCompileErrorTarget(
    const QString &nodeKind, const QString &errorContext) {
    if (!errorContext.trimmed().isEmpty()) {
        // Use Unicode escapes so regexes are not extracted as i18n literals.
        // \x{5305}\x{5934} = 包头, \x{5305}\x{4f53} = 包体
        static const QRegularExpression bodyRe(
            QStringLiteral("(?:\\bPACKAGE\\s+BODY\\b|\\x{5305}\\x{4f53})"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression specTagRe(
            QStringLiteral("(?:\\[\\s*\\x{5305}\\x{5934}\\s*\\]|\\x{5305}\\x{5934})"),
            QRegularExpression::CaseInsensitiveOption);
        const bool hasBody = bodyRe.match(errorContext).hasMatch();
        const bool hasSpec = specTagRe.match(errorContext).hasMatch();
        if (hasBody && !hasSpec)
            return PackageCompileErrorTarget::Body;
        if (hasSpec && !hasBody)
            return PackageCompileErrorTarget::Spec;
        if (hasSpec && hasBody)
            return PackageCompileErrorTarget::Auto;
    }
    if (nodeKind == QLatin1String("packageBody"))
        return PackageCompileErrorTarget::Body;
    if (nodeKind == QLatin1String("packageSpec"))
        return PackageCompileErrorTarget::Spec;
    return PackageCompileErrorTarget::Auto;
}

static int countEditorLines(const QString &text) {
    const QString norm = normalizeLineEndings(text);
    if (norm.isEmpty())
        return 0;
    return int(norm.count(QLatin1Char('\n'))) + 1;
}

PackageCompileErrorTarget choosePackageSplitErrorTarget(
    const QString &nodeKind, int rawLine, int rawColumn,
    const QString &errorContext,
    const CompileErrorCalibrationContext &specCtx,
    const CompileErrorCalibrationContext &bodyCtx,
    bool bodyExists) {
    if (!bodyExists)
        return PackageCompileErrorTarget::Spec;
    const auto hint = inferPackageCompileErrorTarget(nodeKind, errorContext);
    if (hint == PackageCompileErrorTarget::Spec || hint == PackageCompileErrorTarget::Body)
        return hint;

    const auto specLoc = calibrateCompileErrorLocation(rawLine, rawColumn, specCtx);
    const auto bodyLoc = calibrateCompileErrorLocation(rawLine, rawColumn, bodyCtx);
    const bool specMatched = !specLoc.matchedToken.isEmpty();
    const bool bodyMatched = !bodyLoc.matchedToken.isEmpty();
    if (bodyMatched && !specMatched)
        return PackageCompileErrorTarget::Body;
    if (specMatched && !bodyMatched)
        return PackageCompileErrorTarget::Spec;

    const int specLines = countEditorLines(specCtx.editorText);
    const int bodyLines = countEditorLines(bodyCtx.editorText);
    if (specMatched && bodyMatched) {
        if (rawLine > 0) {
            const int specDist = std::abs(specLoc.line - rawLine);
            const int bodyDist = std::abs(bodyLoc.line - rawLine);
            if (bodyDist < specDist)
                return PackageCompileErrorTarget::Body;
            if (specDist < bodyDist)
                return PackageCompileErrorTarget::Spec;
        }
        return (rawLine > specLines && bodyLines >= rawLine)
            ? PackageCompileErrorTarget::Body
            : PackageCompileErrorTarget::Spec;
    }

    if (rawLine > 0) {
        if (rawLine > specLines && rawLine <= bodyLines)
            return PackageCompileErrorTarget::Body;
        if (rawLine <= specLines && rawLine > bodyLines)
            return PackageCompileErrorTarget::Spec;
    }
    if (!bodyCtx.editorText.trimmed().isEmpty() && rawLine > specLines)
        return PackageCompileErrorTarget::Body;
    return PackageCompileErrorTarget::Spec;
}

static CompileErrorCalibrationContext buildCalibrationContext(const SourcePane *pane,
                                                              const QString &errorContext) {
    CompileErrorCalibrationContext ctx;
    if (!pane || !pane->editor)
        return ctx;
    ctx.driver = pane->profile.driver;
    ctx.objectKind = pane->node.kind;
    ctx.editorText = pane->editor->toPlainText();
    ctx.fullDdlText = ctx.editorText;
    ctx.serverDebugSql = pane->baseline.debugSql;
    ctx.errorText = errorContext;
    return ctx;
}

static void dispatchPendingPackageSplitJump(PackageSplitPane *split, SourcePane *fallbackPane) {
    if (!split || !split->spec || !split->body)
        return;
    const int line = split->property("pendingSplitJumpLine").toInt();
    const QString errorContext = split->property("pendingSplitJumpContext").toString();
    if (line <= 0 && errorContext.trimmed().isEmpty())
        return;
    const bool specReady = split->spec->loaded;
    const bool bodyReady = split->body->loaded || (!split->body->loading && !split->body->baseline.exists);
    if (!specReady || !bodyReady)
        return;
    const QString nodeKind = split->property("pendingSplitJumpKind").toString();
    const int col = split->property("pendingSplitJumpColumn").toInt();
    split->setProperty("pendingSplitJumpKind", QVariant{});
    split->setProperty("pendingSplitJumpLine", QVariant{});
    split->setProperty("pendingSplitJumpColumn", QVariant{});
    split->setProperty("pendingSplitJumpContext", QVariant{});

    const auto specCtx = buildCalibrationContext(split->spec, errorContext);
    const auto bodyCtx = buildCalibrationContext(split->body, errorContext);
    const auto target = choosePackageSplitErrorTarget(
        nodeKind, line, col, errorContext, specCtx, bodyCtx, split->body->baseline.exists);
    SourcePane *winner = (target == PackageCompileErrorTarget::Body) ? split->body : split->spec;
    if (!winner)
        winner = fallbackPane;
    if (!winner)
        return;
    split->selectEditor(winner);
    QPointer<SourcePane> guard(winner);
    QTimer::singleShot(0, winner, [guard, line, col, errorContext] {
        if (guard)
            jumpSourcePaneToLocation(guard.data(), line, col, errorContext);
    });
}

void schedulePackageSplitLocationJump(PackageSplitPane *split, const QString &nodeKind,
                                      int line, int column, const QString &errorContext) {
    if (!split || !split->spec || !split->body)
        return;
    if (line <= 0 && errorContext.trimmed().isEmpty())
        return;
    const auto hint = inferPackageCompileErrorTarget(nodeKind, errorContext);
    if (hint == PackageCompileErrorTarget::Spec) {
        split->selectEditor(split->spec);
        scheduleSourcePaneLocationJump(split->spec, line, column, errorContext);
        return;
    }
    if (hint == PackageCompileErrorTarget::Body) {
        split->selectEditor(split->body);
        scheduleSourcePaneLocationJump(split->body, line, column, errorContext);
        return;
    }
    split->setProperty("pendingSplitJumpKind", nodeKind);
    split->setProperty("pendingSplitJumpLine", line);
    split->setProperty("pendingSplitJumpColumn", qMax(0, column));
    split->setProperty("pendingSplitJumpContext", errorContext);
    dispatchPendingPackageSplitJump(split, split->spec);
}

void applyPendingPackageSplitJump(SourcePane *loadedPane) {
    if (!loadedPane)
        return;
    if (auto *split = dynamic_cast<PackageSplitPane *>(sourceWorkspace(loadedPane)))
        dispatchPendingPackageSplitJump(split, loadedPane);
}

bool jumpSourcePaneToLocation(SourcePane *pane, int line, int column, const QString &errorContext) {
    if (!pane || (line <= 0 && errorContext.trimmed().isEmpty()))
        return false;
    return pane->jumpToSourceLocation(line, column, errorContext);
}

void scheduleSourcePaneLocationJump(SourcePane *pane, int line, int column, const QString &errorContext) {
    if (!pane || (line <= 0 && errorContext.trimmed().isEmpty()))
        return;
    if (pane->loaded) {
        jumpSourcePaneToLocation(pane, line, column, errorContext);
        return;
    }
    pane->setProperty("pendingCompileJumpLine", line);
    pane->setProperty("pendingCompileJumpColumn", qMax(0, column));
    pane->setProperty("pendingCompileJumpContext", errorContext);
}

void applyPendingSourcePaneJump(SourcePane *pane) {
    if (!pane)
        return;
    applyPendingPackageSplitJump(pane);
    const int line = pane->property("pendingCompileJumpLine").toInt();
    const QString errorContext = pane->property("pendingCompileJumpContext").toString();
    if (line <= 0 && errorContext.trimmed().isEmpty())
        return;
    const int col = pane->property("pendingCompileJumpColumn").toInt();
    pane->setProperty("pendingCompileJumpLine", QVariant{});
    pane->setProperty("pendingCompileJumpColumn", QVariant{});
    pane->setProperty("pendingCompileJumpContext", QVariant{});
    QPointer<SourcePane> guard(pane);
    QTimer::singleShot(0, pane, [guard, line, col, errorContext] {
        if (guard)
            jumpSourcePaneToLocation(guard.data(), line, col, errorContext);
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

BatchCompileSummaryDoc buildBatchCompileSummaryDocument(
    int attempted, int succeeded, int failed, bool cancelled,
    const QVector<BatchCompileSummaryEntry> &failedEntries) {
    BatchCompileSummaryDoc doc;
    QStringList outLines;
    outLines << trText(QStringLiteral("批量编译结果：尝试 %1 个，成功 %2 个，失败 %3 个"))
                    .arg(attempted).arg(succeeded).arg(failed);
    if (cancelled)
        outLines << trText(QStringLiteral("（操作已手动停止）"));

    for (int i = 0; i < int(failedEntries.size()); ++i) {
        const auto &entry = failedEntries.at(i);
        const QString normalized = normalizeLineEndings(entry.errorText);
        const QVector<CompileErrorLocation> locs = parseCompileErrorLocations(normalized);
        const int fallbackLine = locs.isEmpty() ? 0 : locs.first().line;
        const int fallbackCol = locs.isEmpty() ? 0 : locs.first().column;
        const QString compact = formatCompactCompileErrorLine(normalized);
        const int blockNum = int(outLines.size());
        if (!compact.isEmpty())
            outLines << QStringLiteral("\u00D7 %1: %2").arg(entry.displayName, compact);
        else
            outLines << QStringLiteral("\u00D7 %1").arg(entry.displayName);
        doc.blockTargets.insert(blockNum, BatchCompileSummaryBlockTarget{i, fallbackLine, fallbackCol});
    }
    doc.text = outLines.join(QLatin1Char('\n'));
    return doc;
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

void setCustomCompileErrorBlockLinks(
    QPlainTextEdit *editor,
    const QHash<int, QPair<int, int>> &blockLocations,
    std::function<void(int blockNumber, int line, int column)> onBlockClicked) {
    if (!editor)
        return;
    auto *filter = findLinkFilter(editor);
    if (!filter) {
        filter = new CompileErrorLinkFilter(editor, {});
        filter->setObjectName(QStringLiteral("compileErrorLinkFilter"));
    }
    filter->setCustomLinks(blockLocations, std::move(onBlockClicked));
}

void clearCustomCompileErrorBlockLinks(QPlainTextEdit *editor) {
    if (auto *filter = findLinkFilter(editor))
        filter->clearCustomLinks();
}

void refreshClickableCompileErrorLinks(QPlainTextEdit *editor) {
    if (auto *filter = findLinkFilter(editor))
        filter->refresh();
}

} // namespace quesail::ui
