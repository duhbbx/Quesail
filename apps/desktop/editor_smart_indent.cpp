// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_smart_indent.hpp"

#include <QKeyEvent>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

namespace quesail::ui {
namespace {

constexpr int kMaxLookbackLines = 32;

int clampIndentWidth(int indentWidth) {
    return qBound(1, indentWidth, 8);
}

QString leadingWhitespace(const QString &line) {
    int i = 0;
    while (i < line.size()) {
        const QChar ch = line.at(i);
        if (ch != QLatin1Char(' ') && ch != QLatin1Char('\t'))
            break;
        ++i;
    }
    return line.left(i);
}

int leadingWhitespaceDisplayWidth(const QString &ws, int indentWidth) {
    const int step = clampIndentWidth(indentWidth);
    int w = 0;
    for (int i = 0; i < ws.size(); ++i)
        w += (ws.at(i) == QLatin1Char('\t')) ? step : 1;
    return w;
}

QString indentStepFor(const QString &baseIndent, int indentWidth) {
    if (baseIndent.startsWith(QLatin1Char('\t')))
        return QStringLiteral("\t");
    return QString(clampIndentWidth(indentWidth), QLatin1Char(' '));
}

QString dedentOnce(const QString &indent, int indentWidth) {
    if (indent.isEmpty())
        return {};
    if (indent.endsWith(QLatin1Char('\t')))
        return indent.left(indent.size() - 1);
    const int step = clampIndentWidth(indentWidth);
    int remove = 0;
    while (remove < step && remove < indent.size() &&
           indent.at(indent.size() - 1 - remove) == QLatin1Char(' ')) {
        ++remove;
    }
    return indent.left(indent.size() - remove);
}

bool isWordChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$');
}

QString stripCommentsAndStrings(const QString &line, bool isJsonMode) {
    QString out;
    out.reserve(line.size());
    const int n = line.size();
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inBlockComment = false;

    for (int i = 0; i < n; ++i) {
        const QChar c = line.at(i);
        const QChar next = (i + 1 < n) ? line.at(i + 1) : QChar();

        if (inBlockComment) {
            if (c == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
                out.append(QLatin1Char(' '));
            }
            continue;
        }
        if (inSingle) {
            if (c == QLatin1Char('\\') && i + 1 < n) {
                ++i;
                continue;
            }
            if (c == QLatin1Char('\'') && next == QLatin1Char('\'')) {
                ++i;
                continue;
            }
            if (c == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (inDouble) {
            if (c == QLatin1Char('\\') && i + 1 < n) {
                ++i;
                continue;
            }
            if (!isJsonMode && c == QLatin1Char('"') && next == QLatin1Char('"')) {
                ++i;
                continue;
            }
            if (c == QLatin1Char('"'))
                inDouble = false;
            continue;
        }
        if (inBacktick) {
            if (c == QLatin1Char('`') && next == QLatin1Char('`')) {
                ++i;
                continue;
            }
            if (c == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }

        if (!isJsonMode && c == QLatin1Char('-') && next == QLatin1Char('-'))
            break;
        if (isJsonMode && c == QLatin1Char('/') && next == QLatin1Char('/'))
            break;
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
            continue;
        }
        if (!isJsonMode && c == QLatin1Char('\'')) {
            inSingle = true;
            out.append(QStringLiteral(" __LIT__ "));
            continue;
        }
        if (c == QLatin1Char('"')) {
            inDouble = true;
            out.append(QStringLiteral(" __LIT__ "));
            continue;
        }
        if (!isJsonMode && c == QLatin1Char('`')) {
            inBacktick = true;
            out.append(QStringLiteral(" __LIT__ "));
            continue;
        }
        out.append(c);
    }
    return out;
}

QStringList extractUpperWords(const QString &stripped) {
    QStringList words;
    int i = 0;
    const int n = stripped.size();
    while (i < n) {
        while (i < n && !isWordChar(stripped.at(i)))
            ++i;
        const int start = i;
        while (i < n && isWordChar(stripped.at(i)))
            ++i;
        if (i > start)
            words.push_back(stripped.mid(start, i - start).toUpper());
    }
    return words;
}

bool isOpenBracket(QChar ch) {
    return ch == QLatin1Char('(') || ch == QLatin1Char('{') || ch == QLatin1Char('[');
}

bool isCloseBracket(QChar ch) {
    return ch == QLatin1Char(')') || ch == QLatin1Char('}') || ch == QLatin1Char(']');
}

QChar matchingOpenFor(QChar closeCh) {
    if (closeCh == QLatin1Char(')')) return QLatin1Char('(');
    if (closeCh == QLatin1Char('}')) return QLatin1Char('{');
    if (closeCh == QLatin1Char(']')) return QLatin1Char('[');
    return QChar();
}

QChar matchingCloseFor(QChar openCh) {
    if (openCh == QLatin1Char('(')) return QLatin1Char(')');
    if (openCh == QLatin1Char('{')) return QLatin1Char('}');
    if (openCh == QLatin1Char('[')) return QLatin1Char(']');
    return QChar();
}

int netBracketBalance(const QString &stripped) {
    int bal = 0;
    for (int i = 0; i < stripped.size(); ++i) {
        if (isOpenBracket(stripped.at(i))) ++bal;
        else if (isCloseBracket(stripped.at(i))) --bal;
    }
    return bal;
}

bool isBlockOpenerKeyword(const QString &word) {
    return word == QLatin1String("BEGIN") ||
           word == QLatin1String("DECLARE") ||
           word == QLatin1String("THEN") ||
           word == QLatin1String("LOOP") ||
           word == QLatin1String("ELSE") ||
           word == QLatin1String("ELSIF") ||
           word == QLatin1String("ELSEIF") ||
           word == QLatin1String("CASE") ||
           word == QLatin1String("EXCEPTION") ||
           word == QLatin1String("DO");
}

bool isBlockOutdentKeyword(const QString &upperWord) {
    return upperWord == QLatin1String("END") ||
           upperWord == QLatin1String("ELSE") ||
           upperWord == QLatin1String("ELSIF") ||
           upperWord == QLatin1String("ELSEIF") ||
           upperWord == QLatin1String("EXCEPTION");
}

bool isStandaloneSqlClause(const QString &trimmedUpper) {
    return trimmedUpper == QLatin1String("SELECT") ||
           trimmedUpper == QLatin1String("FROM") ||
           trimmedUpper == QLatin1String("WHERE") ||
           trimmedUpper == QLatin1String("HAVING") ||
           trimmedUpper == QLatin1String("SET") ||
           trimmedUpper == QLatin1String("VALUES") ||
           trimmedUpper == QLatin1String("RETURNING") ||
           trimmedUpper == QLatin1String("WITH") ||
           trimmedUpper == QLatin1String("ON") ||
           trimmedUpper == QLatin1String("USING") ||
           trimmedUpper == QLatin1String("GROUP BY") ||
           trimmedUpper == QLatin1String("ORDER BY") ||
           trimmedUpper == QLatin1String("PARTITION BY") ||
           trimmedUpper == QLatin1String("CONNECT BY") ||
           trimmedUpper == QLatin1String("START WITH") ||
           trimmedUpper == QLatin1String("INSERT INTO") ||
           trimmedUpper == QLatin1String("DELETE FROM") ||
           trimmedUpper == QLatin1String("SELECT DISTINCT") ||
           trimmedUpper == QLatin1String("WITH RECURSIVE");
}

bool isHeaderStartKeyword(const QString &word) {
    return word == QLatin1String("CREATE") ||
           word == QLatin1String("ALTER") ||
           word == QLatin1String("PACKAGE") ||
           word == QLatin1String("PROCEDURE") ||
           word == QLatin1String("FUNCTION") ||
           word == QLatin1String("TRIGGER") ||
           word == QLatin1String("VIEW") ||
           word == QLatin1String("WITH") ||
           word == QLatin1String("CURSOR");
}

bool lineOpensProceduralBlockForStop(const QString &stripped, const QStringList &words) {
    if (words.isEmpty())
        return false;
    const QString trimmed = stripped.trimmed();
    if (trimmed.endsWith(QLatin1String("$$")) && !trimmed.toUpper().endsWith(QLatin1String("END $$")))
        return true;
    const QString &last = words.last();
    if (isBlockOpenerKeyword(last))
        return true;
    if ((last == QLatin1String("AS") || last == QLatin1String("IS")) &&
        (words.size() >= 2 || isHeaderStartKeyword(words.first()))) {
        return true;
    }
    return false;
}

bool lineIncreasesSqlIndent(const QString &stripped) {
    const QString trimmed = stripped.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QStringList words = extractUpperWords(trimmed);
    if (words.isEmpty())
        return false;

    // Standalone clause keyword line (e.g. "SELECT", "GROUP BY").
    if (isStandaloneSqlClause(words.join(QLatin1Char(' '))) && trimmed.size() <= 32) {
        // Ensure no trailing punctuation/operators other than words/spaces.
        bool onlyWordsAndSpaces = true;
        for (int i = 0; i < trimmed.size(); ++i) {
            const QChar ch = trimmed.at(i);
            if (!isWordChar(ch) && !ch.isSpace()) {
                onlyWordsAndSpaces = false;
                break;
            }
        }
        if (onlyWordsAndSpaces)
            return true;
    }

    const QString &last = words.last();
    const QString prev = (words.size() >= 2) ? words.at(words.size() - 2) : QString();

    if (trimmed.endsWith(QLatin1String("$$"))) {
        if (prev == QLatin1String("END"))
            return false;
        return prev == QLatin1String("AS") || prev == QLatin1String("DO") || trimmed.size() > 2;
    }

    if (isBlockOpenerKeyword(last)) {
        // Avoid indenting single-line "BEGIN TRANSACTION;" (handled earlier if ';') or "END CASE".
        if (last == QLatin1String("CASE") && prev == QLatin1String("END"))
            return false;
        if (last == QLatin1String("LOOP") && prev == QLatin1String("END"))
            return false;
        return true;
    }

    if (last == QLatin1String("AS") || last == QLatin1String("IS")) {
        if (words.first() == QLatin1String("SELECT") && !isHeaderStartKeyword(words.first()))
            return false;
        if (isHeaderStartKeyword(words.first()))
            return true;
        if (words.size() >= 2 && words.first() != QLatin1String("SELECT") &&
            words.first() != QLatin1String("CAST")) {
            return true;
        }
    }

    return false;
}

std::optional<QString> findMatchingOpenBracketIndent(const QString &currentStripped,
                                                     const QStringList &precedingLines,
                                                     QChar closeCh,
                                                     bool isJsonMode) {
    QChar targetOpen = matchingOpenFor(closeCh);
    int needed = 0;
    if (!closeCh.isNull() && !currentStripped.isEmpty()) {
        // Specific closer trigger: we need 1 unmatched targetOpen before cursor.
        needed = 1;
        for (int i = currentStripped.size() - 1; i >= 0; --i) {
            const QChar ch = currentStripped.at(i);
            if (ch == closeCh) ++needed;
            else if (ch == targetOpen) {
                --needed;
                if (needed == 0)
                    return std::nullopt;
            }
        }
    } else if (!closeCh.isNull()) {
        needed = 1;
    } else {
        // Generic netOpen < 0 on current line.
        int bal = 0;
        for (int i = currentStripped.size() - 1; i >= 0; --i) {
            const QChar ch = currentStripped.at(i);
            if (isCloseBracket(ch)) ++bal;
            else if (isOpenBracket(ch)) --bal;
        }
        needed = bal;
        if (needed <= 0)
            return std::nullopt;
    }

    for (int row = precedingLines.size() - 1; row >= 0; --row) {
        const QString &line = precedingLines.at(row);
        const QString stripped = stripCommentsAndStrings(line, isJsonMode);
        for (int i = stripped.size() - 1; i >= 0; --i) {
            const QChar ch = stripped.at(i);
            if (!targetOpen.isNull()) {
                if (ch == closeCh) ++needed;
                else if (ch == targetOpen) {
                    --needed;
                    if (needed == 0)
                        return leadingWhitespace(line);
                }
            } else {
                if (isCloseBracket(ch)) ++needed;
                else if (isOpenBracket(ch)) {
                    --needed;
                    if (needed == 0)
                        return leadingWhitespace(line);
                }
            }
        }
    }
    return std::nullopt;
}

std::optional<QString> findMatchingBlockIndent(const QString &upperKeyword,
                                               const QStringList &precedingLines,
                                               bool isJsonMode) {
    if (isJsonMode)
        return std::nullopt;

    if (upperKeyword == QLatin1String("ELSE") ||
        upperKeyword == QLatin1String("ELSIF") ||
        upperKeyword == QLatin1String("ELSEIF")) {
        int depth = 0;
        for (int row = precedingLines.size() - 1; row >= 0; --row) {
            const QString &line = precedingLines.at(row);
            const QString stripped = stripCommentsAndStrings(line, false);
            const QStringList words = extractUpperWords(stripped);
            if (words.isEmpty())
                continue;
            const QString &first = words.first();
            const QString second = (words.size() >= 2) ? words.at(1) : QString();
            if (first == QLatin1String("END") &&
                (second == QLatin1String("IF") || second == QLatin1String("CASE"))) {
                ++depth;
                continue;
            }
            if (first == QLatin1String("IF") || first == QLatin1String("CASE") ||
                (words.last() == QLatin1String("CASE") && first != QLatin1String("END"))) {
                if (depth == 0)
                    return leadingWhitespace(line);
                --depth;
                continue;
            }
            if (depth == 0 && first == QLatin1String("BEGIN"))
                return std::nullopt;
        }
        return std::nullopt;
    }

    if (upperKeyword == QLatin1String("EXCEPTION")) {
        int depth = 0;
        for (int row = precedingLines.size() - 1; row >= 0; --row) {
            const QString &line = precedingLines.at(row);
            const QString stripped = stripCommentsAndStrings(line, false);
            const QStringList words = extractUpperWords(stripped);
            if (words.isEmpty())
                continue;
            const QString &first = words.first();
            const QString second = (words.size() >= 2) ? words.at(1) : QString();
            if (first == QLatin1String("END") &&
                second != QLatin1String("IF") &&
                second != QLatin1String("LOOP") &&
                second != QLatin1String("CASE") &&
                second != QLatin1String("WHILE") &&
                second != QLatin1String("REPEAT") &&
                second != QLatin1String("FOR")) {
                ++depth;
                continue;
            }
            if (first == QLatin1String("BEGIN") &&
                second != QLatin1String("TRANSACTION") &&
                second != QLatin1String("WORK")) {
                if (depth == 0)
                    return leadingWhitespace(line);
                --depth;
            }
        }
        return std::nullopt;
    }

    if (upperKeyword == QLatin1String("END")) {
        int depth = 0;
        for (int row = precedingLines.size() - 1; row >= 0; --row) {
            const QString &line = precedingLines.at(row);
            const QString stripped = stripCommentsAndStrings(line, false);
            const QStringList words = extractUpperWords(stripped);
            if (words.isEmpty())
                continue;
            const QString &first = words.first();
            const QString second = (words.size() >= 2) ? words.at(1) : QString();
            const QString &last = words.last();
            if (first == QLatin1String("END")) {
                ++depth;
                continue;
            }
            const bool opensIf = (first == QLatin1String("IF") && words.contains(QLatin1String("THEN")));
            const bool opensLoop = (last == QLatin1String("LOOP") || first == QLatin1String("LOOP"));
            const bool opensCase = (first == QLatin1String("CASE") ||
                                    (last == QLatin1String("CASE") && first != QLatin1String("END")));
            const bool opensBegin = (first == QLatin1String("BEGIN") &&
                                     second != QLatin1String("TRANSACTION") &&
                                     second != QLatin1String("WORK"));
            const bool opensPackage = ((first == QLatin1String("CREATE") || first == QLatin1String("PACKAGE")) &&
                                       words.contains(QLatin1String("PACKAGE")) &&
                                       (last == QLatin1String("AS") || last == QLatin1String("IS")));
            if (opensIf || opensLoop || opensCase || opensBegin || opensPackage) {
                if (depth == 0)
                    return leadingWhitespace(line);
                --depth;
            }
        }
        return std::nullopt;
    }

    return std::nullopt;
}

QString statementStartIndent(const QString &currentBaseIndent,
                             const QStringList &precedingLines,
                             bool isJsonMode) {
    QString candidate = currentBaseIndent;
    bool foundAny = false;
    for (int row = precedingLines.size() - 1; row >= 0; --row) {
        const QString &line = precedingLines.at(row);
        const QString stripped = stripCommentsAndStrings(line, isJsonMode);
        const QString trimmed = stripped.trimmed();
        if (trimmed.isEmpty()) {
            if (foundAny)
                break;
            continue;
        }
        if (trimmed.endsWith(QLatin1Char(';')))
            break;
        const QStringList words = extractUpperWords(trimmed);
        if (lineOpensProceduralBlockForStop(stripped, words))
            break;
        foundAny = true;
        candidate = leadingWhitespace(line);
    }
    if (foundAny && candidate.size() < currentBaseIndent.size())
        return candidate;
    return currentBaseIndent;
}

QStringList collectPrecedingLines(const QTextBlock &block) {
    QStringList lines;
    QTextBlock prev = block.previous();
    while (prev.isValid() && lines.size() < kMaxLookbackLines) {
        lines.push_front(prev.text());
        prev = prev.previous();
    }
    return lines;
}

void replaceLeadingWhitespaceOfBlock(QTextCursor &cursor, const QString &newIndent) {
    const QTextBlock block = cursor.block();
    const QString text = block.text();
    const int oldLen = leadingWhitespace(text).size();
    const int relPos = cursor.positionInBlock();
    const int delta = newIndent.size() - oldLen;
    QTextCursor edit(block);
    edit.setPosition(block.position());
    edit.setPosition(block.position() + oldLen, QTextCursor::KeepAnchor);
    edit.insertText(newIndent);
    const int newRel = qMax(newIndent.size(), relPos + delta);
    cursor.setPosition(qMin(block.position() + newRel, block.position() + block.length() - 1));
}

} // namespace

SmartEnterPlan computeSmartEnterPlan(const QString &textBeforeCursor,
                                     const QString &textAfterCursor,
                                     const QStringList &precedingLines,
                                     int indentWidth,
                                     bool isJsonMode,
                                     bool isCommandDb) {
    const QString baseIndent = leadingWhitespace(textBeforeCursor);
    if (isCommandDb && !isJsonMode)
        return {QLatin1String("\n") + baseIndent, 0, 0};

    const QString step = indentStepFor(baseIndent, indentWidth);
    const QString strippedBefore = stripCommentsAndStrings(textBeforeCursor, isJsonMode);
    const QString effectiveBefore = strippedBefore.trimmed();
    const QString trimmedAfter = textAfterCursor.trimmed();

    // Bracket-pair expansion: (|), {|}, [|] -> 3 lines with cursor on indented middle line.
    if (!effectiveBefore.isEmpty() && !trimmedAfter.isEmpty()) {
        const QChar lastBefore = effectiveBefore.at(effectiveBefore.size() - 1);
        const QChar expectedClose = matchingCloseFor(lastBefore);
        if (!expectedClose.isNull() && trimmedAfter.at(0) == expectedClose) {
            int trimAfter = 0;
            while (trimAfter < textAfterCursor.size()) {
                const QChar ch = textAfterCursor.at(trimAfter);
                if (ch != QLatin1Char(' ') && ch != QLatin1Char('\t'))
                    break;
                ++trimAfter;
            }
            const QString insertText = QLatin1String("\n") + baseIndent + step + QLatin1String("\n") + baseIndent;
            return {insertText, 1 + int(baseIndent.size()), trimAfter};
        }
    }

    QString nextIndent = baseIndent;
    const int netOpen = netBracketBalance(effectiveBefore);
    if (netOpen > 0) {
        nextIndent = baseIndent + step;
    } else if (netOpen < 0) {
        const auto matched = findMatchingOpenBracketIndent(effectiveBefore, precedingLines, QChar(), isJsonMode);
        nextIndent = matched ? *matched : dedentOnce(baseIndent, indentWidth);
    } else if (!isJsonMode) {
        if (effectiveBefore.endsWith(QLatin1Char(';'))) {
            nextIndent = statementStartIndent(baseIndent, precedingLines, false);
        } else if (lineIncreasesSqlIndent(effectiveBefore)) {
            nextIndent = baseIndent + step;
        }
    }

    return {QLatin1String("\n") + nextIndent, 0, 0};
}

std::optional<QString> computeSmartOutdentTarget(const QString &textBeforeCursor,
                                                 const QString &triggerToken,
                                                 const QStringList &precedingLines,
                                                 int indentWidth,
                                                 bool isJsonMode,
                                                 bool isCommandDb) {
    if (isCommandDb && !isJsonMode)
        return std::nullopt;

    const QString baseIndent = leadingWhitespace(textBeforeCursor);
    if (baseIndent.isEmpty())
        return std::nullopt;

    const int baseWidth = leadingWhitespaceDisplayWidth(baseIndent, indentWidth);
    const QString trimmed = textBeforeCursor.trimmed();

    if (triggerToken.size() == 1 && isCloseBracket(triggerToken.at(0))) {
        if (!trimmed.isEmpty())
            return std::nullopt;
        const auto matched = findMatchingOpenBracketIndent(QString(), precedingLines, triggerToken.at(0), isJsonMode);
        const QString target = matched ? *matched : dedentOnce(baseIndent, indentWidth);
        return (leadingWhitespaceDisplayWidth(target, indentWidth) < baseWidth)
                   ? std::optional<QString>(target)
                   : std::nullopt;
    }

    if (isJsonMode)
        return std::nullopt;

    const QString upper = trimmed.toUpper();
    QString keyword;
    if (triggerToken == QLatin1String(";")) {
        if (upper != QLatin1String("END"))
            return std::nullopt;
        keyword = QStringLiteral("END");
    } else if (isBlockOutdentKeyword(upper)) {
        keyword = upper;
    } else {
        return std::nullopt;
    }

    const auto matched = findMatchingBlockIndent(keyword, precedingLines, false);
    if (!matched)
        return std::nullopt;
    return (leadingWhitespaceDisplayWidth(*matched, indentWidth) < baseWidth)
               ? matched
               : std::nullopt;
}

void applySmartEnterToCursor(QTextCursor &cursor,
                             int indentWidth,
                             bool isJsonMode,
                             bool isCommandDb) {
    if (cursor.hasSelection()) {
        cursor.removeSelectedText();
    }
    const QTextBlock block = cursor.block();
    const QString blockText = block.text();
    const int relPos = cursor.positionInBlock();
    QString textBefore = blockText.left(relPos);
    const QString textAfter = blockText.mid(relPos);
    const QStringList precedingLines = collectPrecedingLines(block);

    // If pressing Enter right after a block-closing/pivoting keyword (e.g. END, ELSE, EXCEPTION),
    // align the current line with its matching opener before computing the next line indent.
    if (!isJsonMode && !isCommandDb) {
        const QString trimmedUpper = textBefore.trimmed().toUpper();
        if (isBlockOutdentKeyword(trimmedUpper)) {
            if (const auto target = computeSmartOutdentTarget(
                    textBefore, trimmedUpper, precedingLines, indentWidth, false, false)) {
                replaceLeadingWhitespaceOfBlock(cursor, *target);
                textBefore = *target + textBefore.mid(leadingWhitespace(textBefore).size());
            }
        }
    }

    const SmartEnterPlan plan = computeSmartEnterPlan(
        textBefore, textAfter, precedingLines, indentWidth, isJsonMode, isCommandDb);
    if (plan.trimLeadingSpacesAfter > 0) {
        const int pos = cursor.position();
        cursor.setPosition(pos + plan.trimLeadingSpacesAfter, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
    }
    cursor.insertText(plan.insertText);
    if (plan.cursorBackOffset > 0) {
        cursor.setPosition(cursor.position() - plan.cursorBackOffset);
    }
}

bool handleSmartIndentKey(QPlainTextEdit &editor,
                          QKeyEvent *event,
                          int indentWidth,
                          bool isJsonMode,
                          bool isCommandDb) {
    if (!event || editor.isReadOnly())
        return false;
    const Qt::KeyboardModifiers mods = event->modifiers();
    if (mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
        return false;

    const int key = event->key();
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        QTextCursor tc = editor.textCursor();
        tc.beginEditBlock();
        applySmartEnterToCursor(tc, indentWidth, isJsonMode, isCommandDb);
        tc.endEditBlock();
        editor.setTextCursor(tc);
        editor.ensureCursorVisible();
        event->accept();
        return true;
    }

    QTextCursor tc = editor.textCursor();
    if (tc.hasSelection())
        return false;

    const QString text = event->text();
    const QTextBlock block = tc.block();
    const QString textBefore = block.text().left(tc.positionInBlock());
    if (leadingWhitespace(textBefore).isEmpty())
        return false;

    // Case B: Closing bracket on a whitespace-only indented line.
    if (text.size() == 1 && isCloseBracket(text.at(0))) {
        const QChar typed = text.at(0);
        const int pos = tc.position();
        QTextDocument *doc = editor.document();
        // Let auto-close skip over an already-present identical closer at cursor.
        if (doc && pos < doc->characterCount() - 1 && doc->characterAt(pos) == typed)
            return false;
        const QStringList preceding = collectPrecedingLines(block);
        if (const auto target = computeSmartOutdentTarget(
                textBefore, text, preceding, indentWidth, isJsonMode, isCommandDb)) {
            tc.beginEditBlock();
            replaceLeadingWhitespaceOfBlock(tc, *target);
            tc.insertText(text);
            tc.endEditBlock();
            editor.setTextCursor(tc);
            event->accept();
            return true;
        }
        return false;
    }

    if (isJsonMode || isCommandDb)
        return false;

    // Case C: ';' immediately after indented END.
    if (text == QLatin1String(";")) {
        const QStringList preceding = collectPrecedingLines(block);
        if (const auto target = computeSmartOutdentTarget(
                textBefore, text, preceding, indentWidth, false, false)) {
            tc.beginEditBlock();
            replaceLeadingWhitespaceOfBlock(tc, *target);
            tc.insertText(text);
            tc.endEditBlock();
            editor.setTextCursor(tc);
            event->accept();
            return true;
        }
        return false;
    }

    // Case D: Space after indented END/ELSE/ELSIF/ELSEIF/EXCEPTION — outdent in place,
    // returning false so uppercase-on-space and normal space insertion still proceed.
    if (key == Qt::Key_Space && text == QLatin1String(" ")) {
        const QString upper = textBefore.trimmed().toUpper();
        if (isBlockOutdentKeyword(upper)) {
            const QStringList preceding = collectPrecedingLines(block);
            if (const auto target = computeSmartOutdentTarget(
                    textBefore, upper, preceding, indentWidth, false, false)) {
                tc.beginEditBlock();
                replaceLeadingWhitespaceOfBlock(tc, *target);
                tc.endEditBlock();
                editor.setTextCursor(tc);
            }
        }
        return false;
    }

    return false;
}

} // namespace quesail::ui
