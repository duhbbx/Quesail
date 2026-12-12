#include "quesail/sql_editor_helpers.hpp"

#include <QByteArray>
#include <QVector>

namespace quesail {
namespace {

struct MappedToken {
    sql::TokenKind kind;
    int start16 = 0;
    int end16 = 0;
    QString raw;
    QString upper;
};

QVector<int> buildUtf8ToUtf16Map(const QByteArray &utf8) {
    QVector<int> map(utf8.size() + 1, 0);
    int utf16Pos = 0;
    for (int i = 0; i < utf8.size(); ++i) {
        map[i] = utf16Pos;
        const unsigned char c = static_cast<unsigned char>(utf8.at(i));
        if ((c & 0xC0) != 0x80) {
            utf16Pos += (c & 0xF8) == 0xF0 ? 2 : 1;
        }
    }
    map[utf8.size()] = utf16Pos;
    return map;
}

QString unquoteIdentifier(QString text) {
    text = text.trimmed();
    if (text.size() >= 2) {
        const QChar first = text.front();
        const QChar last = text.back();
        if ((first == QLatin1Char('"') && last == QLatin1Char('"')) ||
            (first == QLatin1Char('`') && last == QLatin1Char('`')) ||
            (first == QLatin1Char('[') && last == QLatin1Char(']'))) {
            return text.mid(1, text.size() - 2);
        }
    }
    return text;
}

struct StatementSlice {
    QVector<MappedToken> tokens;
};

QVector<MappedToken> lexSignificantStatement(const QString &sql, int cursorOffset, sql::Dialect dialect) {
    if (sql.isEmpty() || sql.size() > 65536 || cursorOffset < 0 || cursorOffset > sql.size())
        return {};
    const QByteArray utf8 = sql.toUtf8();
    const QVector<int> utf8To16 = buildUtf8ToUtf16Map(utf8);
    const auto lexed = sql::lex(std::string_view(utf8.constData(), size_t(utf8.size())), dialect);

    QVector<MappedToken> all;
    all.reserve(int(lexed.tokens.size()));
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        if (tok.begin >= tok.end || int(tok.end) >= utf8To16.size())
            continue;
        const int s16 = utf8To16.at(int(tok.begin));
        const int e16 = utf8To16.at(int(tok.end));
        if (e16 <= s16 || e16 > sql.size())
            continue;
        const QString raw = sql.mid(s16, e16 - s16);
        all.push_back({tok.kind, s16, e16, raw, raw.toUpper()});
    }

    int stmtStart = 0;
    int stmtEnd = all.size();
    int depth = 0;
    for (int i = 0; i < all.size(); ++i) {
        if (all[i].kind == sql::TokenKind::Symbol) {
            if (all[i].raw == QLatin1String("("))
                ++depth;
            else if (all[i].raw == QLatin1String(")") && depth > 0)
                --depth;
            else if (all[i].raw == QLatin1String(";") && depth == 0) {
                if (cursorOffset <= all[i].end16) {
                    stmtEnd = i;
                    break;
                }
                stmtStart = i + 1;
            }
        }
    }
    if (stmtStart >= stmtEnd)
        return {};
    return all.mid(stmtStart, stmtEnd - stmtStart);
}

struct TupleSlot {
    int start16 = 0;
    int end16 = 0;
    int hitStart16 = 0;
    int hitEnd16 = 0;
    QString label;
};

int parseParenTuple(const QVector<MappedToken> &tokens, int openIndex, QVector<TupleSlot> &slotsOut) {
    slotsOut.clear();
    if (openIndex < 0 || openIndex >= tokens.size() || tokens[openIndex].raw != QLatin1String("("))
        return -1;
    int depth = 1;
    int i = openIndex + 1;
    int itemFirstTok = i;
    int hitStart = tokens[openIndex].end16;
    while (i < tokens.size() && depth > 0) {
        const auto &tok = tokens[i];
        const bool isOpen = tok.kind == sql::TokenKind::Symbol && tok.raw == QLatin1String("(");
        const bool isClose = tok.kind == sql::TokenKind::Symbol && tok.raw == QLatin1String(")");
        const bool isComma = tok.kind == sql::TokenKind::Symbol && tok.raw == QLatin1String(",");
        if (isOpen) {
            ++depth;
        } else if (isClose) {
            --depth;
            if (depth == 0) {
                if (itemFirstTok < i) {
                    TupleSlot slot;
                    slot.start16 = tokens[itemFirstTok].start16;
                    slot.end16 = tokens[i - 1].end16;
                    slot.hitStart16 = hitStart;
                    slot.hitEnd16 = tok.start16;
                    slot.label = unquoteIdentifier(tokens[itemFirstTok].raw);
                    slotsOut.push_back(slot);
                }
                return i;
            }
        } else if (isComma && depth == 1) {
            if (itemFirstTok < i) {
                TupleSlot slot;
                slot.start16 = tokens[itemFirstTok].start16;
                slot.end16 = tokens[i - 1].end16;
                slot.hitStart16 = hitStart;
                slot.hitEnd16 = tok.start16;
                slot.label = unquoteIdentifier(tokens[itemFirstTok].raw);
                slotsOut.push_back(slot);
            }
            itemFirstTok = i + 1;
            hitStart = tok.end16;
        }
        ++i;
    }
    return -1;
}

int findHitSlot(const QVector<TupleSlot> &slotsList, int cursorOffset) {
    for (int i = 0; i < slotsList.size(); ++i) {
        if (cursorOffset >= slotsList[i].hitStart16 && cursorOffset <= slotsList[i].hitEnd16)
            return i;
    }
    return -1;
}

bool isIdentToken(const MappedToken &tok) {
    return tok.kind == sql::TokenKind::Word || tok.kind == sql::TokenKind::Identifier;
}

} // namespace

InsertColumnValueMatch findInsertColumnValuePair(const QString &sql, int cursorOffset, sql::Dialect dialect) {
    const QVector<MappedToken> tokens = lexSignificantStatement(sql, cursorOffset, dialect);
    if (tokens.isEmpty())
        return {};

    for (int idx = 0; idx < tokens.size(); ++idx) {
        if (tokens[idx].kind != sql::TokenKind::Word || tokens[idx].upper != QLatin1String("INSERT"))
            continue;

        int colOpen = -1;
        int depth = 0;
        for (int j = idx + 1; j < tokens.size(); ++j) {
            if (tokens[j].kind == sql::TokenKind::Symbol) {
                if (tokens[j].raw == QLatin1String("(") && depth == 0) {
                    colOpen = j;
                    break;
                }
                if (tokens[j].raw == QLatin1String("("))
                    ++depth;
                else if (tokens[j].raw == QLatin1String(")") && depth > 0)
                    --depth;
            } else if (depth == 0 && tokens[j].kind == sql::TokenKind::Word &&
                       (tokens[j].upper == QLatin1String("VALUES") ||
                        tokens[j].upper == QLatin1String("VALUE") ||
                        tokens[j].upper == QLatin1String("SELECT"))) {
                break;
            }
        }
        if (colOpen < 0)
            continue;

        QVector<TupleSlot> columns;
        const int colClose = parseParenTuple(tokens, colOpen, columns);
        if (colClose < 0 || columns.isEmpty())
            continue;

        const int valuesKw = colClose + 1;
        if (valuesKw >= tokens.size() || tokens[valuesKw].kind != sql::TokenKind::Word ||
            (tokens[valuesKw].upper != QLatin1String("VALUES") &&
             tokens[valuesKw].upper != QLatin1String("VALUE"))) {
            continue;
        }

        QVector<QVector<TupleSlot>> tuples;
        int pos = valuesKw + 1;
        while (pos < tokens.size()) {
            if (tokens[pos].kind != sql::TokenKind::Symbol || tokens[pos].raw != QLatin1String("("))
                break;
            QVector<TupleSlot> row;
            const int rowClose = parseParenTuple(tokens, pos, row);
            if (rowClose < 0)
                break;
            tuples.push_back(std::move(row));
            pos = rowClose + 1;
            if (pos < tokens.size() && tokens[pos].kind == sql::TokenKind::Symbol &&
                tokens[pos].raw == QLatin1String(",")) {
                ++pos;
            } else {
                break;
            }
        }
        if (tuples.isEmpty())
            continue;

        if (const int colHit = findHitSlot(columns, cursorOffset); colHit >= 0) {
            const QVector<TupleSlot> &row0 = tuples.first();
            if (colHit < row0.size()) {
                InsertColumnValueMatch match;
                match.valid = true;
                match.columnIndex = colHit;
                match.columnCount = columns.size();
                match.columnName = columns[colHit].label;
                match.colStart = columns[colHit].start16;
                match.colLength = columns[colHit].end16 - columns[colHit].start16;
                match.valStart = row0[colHit].start16;
                match.valLength = row0[colHit].end16 - row0[colHit].start16;
                return match;
            }
        }

        for (const QVector<TupleSlot> &row : tuples) {
            if (const int valHit = findHitSlot(row, cursorOffset); valHit >= 0) {
                if (valHit < columns.size()) {
                    InsertColumnValueMatch match;
                    match.valid = true;
                    match.columnIndex = valHit;
                    match.columnCount = columns.size();
                    match.columnName = columns[valHit].label;
                    match.colStart = columns[valHit].start16;
                    match.colLength = columns[valHit].end16 - columns[valHit].start16;
                    match.valStart = row[valHit].start16;
                    match.valLength = row[valHit].end16 - row[valHit].start16;
                    return match;
                }
            }
        }
    }
    return {};
}

ObjectIdentifierAtCursor findObjectIdentifierAtCursor(const QString &sql, int cursorOffset, sql::Dialect dialect) {
    const QVector<MappedToken> tokens = lexSignificantStatement(sql, cursorOffset, dialect);
    for (int i = 0; i < tokens.size(); ++i) {
        if (!isIdentToken(tokens[i]))
            continue;
        if (cursorOffset < tokens[i].start16 || cursorOffset > tokens[i].end16)
            continue;

        ObjectIdentifierAtCursor out;
        out.valid = true;
        if (i >= 2 && tokens[i - 1].kind == sql::TokenKind::Symbol &&
            tokens[i - 1].raw == QLatin1String(".") && isIdentToken(tokens[i - 2])) {
            out.schema = unquoteIdentifier(tokens[i - 2].raw);
            out.object = unquoteIdentifier(tokens[i].raw);
            out.start = tokens[i - 2].start16;
            out.length = tokens[i].end16 - tokens[i - 2].start16;
            return out;
        }
        if (i + 2 < tokens.size() && tokens[i + 1].kind == sql::TokenKind::Symbol &&
            tokens[i + 1].raw == QLatin1String(".") && isIdentToken(tokens[i + 2])) {
            out.schema = unquoteIdentifier(tokens[i].raw);
            out.object = unquoteIdentifier(tokens[i + 2].raw);
            out.start = tokens[i].start16;
            out.length = tokens[i + 2].end16 - tokens[i].start16;
            return out;
        }
        out.object = unquoteIdentifier(tokens[i].raw);
        out.start = tokens[i].start16;
        out.length = tokens[i].end16 - tokens[i].start16;
        return out;
    }
    return {};
}

} // namespace quesail
