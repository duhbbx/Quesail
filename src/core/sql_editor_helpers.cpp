#include "quesail/sql_editor_helpers.hpp"
#include "quesail/sql/sqlserver_control.hpp"

#include <QByteArray>
#include <QSet>
#include <QVector>
#include <algorithm>

namespace quesail {
namespace {

struct MappedToken {
    sql::TokenKind kind;
    int start16 = 0;
    int end16 = 0;
    QString raw;
    QString upper;
    bool oracleRemote = false;
};

void markOracleRemoteNames(QVector<MappedToken> &tokens);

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
        if (first == QLatin1Char('"') && last == QLatin1Char('"')) {
            return text.mid(1, text.size() - 2).replace(QLatin1String("\"\""), QLatin1String("\""));
        }
        if (first == QLatin1Char('`') && last == QLatin1Char('`')) {
            return text.mid(1, text.size() - 2).replace(QLatin1String("``"), QLatin1String("`"));
        }
        if (first == QLatin1Char('[') && last == QLatin1Char(']')) {
            return text.mid(1, text.size() - 2).replace(QLatin1String("]]"), QLatin1String("]"));
        }
    }
    return text;
}

QVector<MappedToken> lexAllTokens(const QString &sql, sql::Dialect dialect, int maxChars) {
    if (sql.isEmpty() || sql.size() > maxChars)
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
    if (dialect == sql::Dialect::Oracle && sql.contains(QLatin1Char('@')))
        markOracleRemoteNames(all);
    return all;
}

bool isWord(const MappedToken &tok, const char *kw) {
    return tok.kind == sql::TokenKind::Word && tok.upper == QLatin1String(kw);
}

bool isSymbol(const MappedToken &tok, const char *sym) {
    return tok.kind == sql::TokenKind::Symbol && tok.raw == QLatin1String(sym);
}

bool isWordIn(const MappedToken &tok, std::initializer_list<const char *> words) {
    if (tok.kind != sql::TokenKind::Word)
        return false;
    for (const char *w : words) {
        if (tok.upper == QLatin1String(w))
            return true;
    }
    return false;
}

bool isSelectProjectionTerminator(const MappedToken &tok) {
    return isWordIn(tok, {"FROM", "WHERE", "GROUP", "HAVING", "ORDER", "LIMIT", "OFFSET", "FETCH",
                          "UNION", "INTERSECT", "EXCEPT", "MINUS", "INTO", "FOR", "WINDOW",
                          "QUALIFY", "PREWHERE"});
}

bool isBatchSeparator(const QString &text, const MappedToken &token) {
    if (!isWord(token, "GO"))
        return false;
    int first = token.start16;
    while (first && (text[first - 1] == ' ' || text[first - 1] == '\t'))
        --first;
    if (first && text[first - 1] != '\n' && text[first - 1] != '\r')
        return false;
    int end = token.end16;
    while (end < text.size() && text[end] != '\n' && text[end] != '\r')
        ++end;
    const auto line = text.mid(token.start16, end - token.start16).toUtf8();
    return sql::detail::sqlServerGoLine({line.constData(), size_t(line.size())});
}

QVector<MappedToken> lexSignificantStatement(const QString &sql, int cursorOffset, sql::Dialect dialect,
                                             int *endOffset = nullptr) {
    if (cursorOffset < 0 || cursorOffset > sql.size())
        return {};
    const QVector<MappedToken> all = lexAllTokens(sql, dialect, 262144);
    if (all.isEmpty())
        return {};

    int stmtStart = 0;
    int stmtEnd = all.size();
    int depth = 0;
    for (int i = 0; i < all.size(); ++i) {
        if (isSymbol(all[i], "("))
            ++depth;
        else if (isSymbol(all[i], ")") && depth > 0)
            --depth;
        else if ((!depth && isSymbol(all[i], ";")) ||
                 (dialect == sql::Dialect::SQLServer && isBatchSeparator(sql, all[i]))) {
            if (cursorOffset <= all[i].end16) {
                stmtEnd = i;
                break;
            }
            stmtStart = i + 1;
            depth = 0;
        }
    }
    if (endOffset)
        *endOffset = stmtEnd < all.size() ? all[stmtEnd].start16 : int(sql.size());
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

// Shared by INSERT targets, VALUES rows and SELECT projections. Separators
// delimit hit areas, but only actual expression tokens are highlighted.
enum class InsertList { Columns, Values, Projection };
int parseInsertList(const QVector<MappedToken> &tokens, int first, InsertList kind,
                    int statementEnd, QVector<TupleSlot> &out) {
    const bool projection = kind == InsertList::Projection;
    int hitStart = tokens[first - 1].end16;
    int depth = 0;
    for (int i = first; i <= tokens.size(); ++i) {
        bool end = i == tokens.size();
        if (!end) {
            const auto &tok = tokens[i];
            // A missing closing parenthesis must not pull a later statement into this value.
            if (kind == InsertList::Values && (isSymbol(tok, ";") ||
                (!depth && isWordIn(tok, {"SELECT", "RETURNING", "ON"}))))
                return -1;
            if (isSymbol(tok, "(") || isSymbol(tok, "[")) {
                ++depth;
                continue;
            }
            if (isSymbol(tok, ")") || isSymbol(tok, "]")) {
                if (depth) {
                    --depth;
                    continue;
                }
                end = true;
            } else if (depth) {
                continue;
            } else if (projection && (isSelectProjectionTerminator(tok) ||
                       isWordIn(tok, {"RETURNING", "ON", "SELECT", "INSERT", "OPTION"}))) {
                end = true;
            } else if (!isSymbol(tok, ",")) {
                continue;
            }
        }
        // The current VALUES row often has no closing ')' yet. A target list
        // must be complete before we can identify its source.
        if (!projection && end && (i == tokens.size() ? kind == InsertList::Columns
                                                      : !isSymbol(tokens[i], ")")))
            return -1;
        // A star may expand to multiple columns. Do not guess its width,
        // or the ordinal of any following expression in the same arm.
        if (projection && i > first && isSymbol(tokens[i - 1], "*") &&
            (i == first + 1 || isSymbol(tokens[i - 2], ".")))
            return i;
        const int hitEnd = i < tokens.size() ? tokens[i].start16 : statementEnd;
        const int start = first < i ? tokens[first].start16 : hitEnd;
        const int finish = first < i ? tokens[i - 1].end16 : hitEnd;
        const auto name = kind == InsertList::Columns && first < i
            ? unquoteIdentifier(tokens[first].raw) : QString{};
        // Preserve empty positions while typing, including the trailing comma.
        out.push_back({start, finish, hitStart, hitEnd, name});
        if (end)
            return i;
        first = i + 1;
        hitStart = tokens[i].end16;
    }
    return -1;
}

int afterParentheses(const QVector<MappedToken> &tokens, int pos) {
    int depth = 0;
    for (; pos < tokens.size(); ++pos) {
        if (isSymbol(tokens[pos], "("))
            ++depth;
        else if (isSymbol(tokens[pos], ")") && --depth == 0)
            return pos + 1;
    }
    return -1;
}

int projectionBegin(const QVector<MappedToken> &tokens, int pos, sql::Dialect dialect) {
    const auto take = [&](const char *word) {
        if (pos >= tokens.size() || !isWord(tokens[pos], word))
            return false;
        ++pos;
        return true;
    };
    if (take("DISTINCT")) {
        if (sql::isPostgresLexicalDialect(dialect) && take("ON")) {
            if (pos >= tokens.size() || !isSymbol(tokens[pos], "("))
                return -1;
            return afterParentheses(tokens, pos);
        }
    } else if (!take("ALL") && dialect == sql::Dialect::MySQL) {
        take("DISTINCTROW");
    }
    if (dialect == sql::Dialect::SQLServer && take("TOP")) {
        if (pos >= tokens.size())
            return -1;
        pos = isSymbol(tokens[pos], "(") ? afterParentheses(tokens, pos) : pos + 1;
        if (pos < 0)
            return -1;
        take("PERCENT");
        if (take("WITH") && !take("TIES"))
            return -1;
    }
    return pos;
}

// Ignore nested SELECTs in CTE definitions, scalar subqueries and FROM.
// Only set operators introduce another projection for this INSERT.
int findInsertSelect(const QVector<MappedToken> &tokens, int pos, bool first) {
    bool expectSelect = first;
    if (first && !isWordIn(tokens[pos], {"WITH", "SELECT"}))
        return -1;
    for (; pos < tokens.size(); ++pos) {
        const auto &tok = tokens[pos];
        if (isSymbol(tok, "(")) {
            pos = afterParentheses(tokens, pos);
            if (pos < 0)
                return -1;
            --pos;
        } else if (isWord(tok, "SELECT")) {
            return expectSelect ? pos : -1;
        } else if (isWordIn(tok, {"UNION", "INTERSECT", "EXCEPT", "MINUS"})) {
            expectSelect = true;
        } else if (isSymbol(tok, ")") || isWordIn(tok, {"RETURNING", "INSERT", "UPDATE", "DELETE"})) {
            return -1;
        }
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

// Locate the explicit target list without mistaking a dialect-specific
// modifier (partition list, TOP expression or table hint) for column names.
int insertTargetOpen(const QVector<MappedToken> &tokens, int insert, sql::Dialect dialect) {
    for (int i = insert + 1; i < tokens.size(); ++i) {
        if (isWordIn(tokens[i], {"VALUES", "VALUE", "SELECT", "INSERT", "SET", "OUTPUT"}))
            return -1;
        if (!isSymbol(tokens[i], "("))
            continue;
        const auto &before = tokens[i - 1];
        if (!isWordIn(before, {"WITH", "PARTITION", "TOP"}))
            return i;
        if (!(dialect == sql::Dialect::MySQL && isWord(before, "PARTITION")) &&
            !(dialect == sql::Dialect::SQLServer && (isWord(before, "WITH") ||
              (i == insert + 2 && isWord(before, "TOP")))))
            return -1;
        const int after = afterParentheses(tokens, i);
        if (after < 0)
            return -1;
        i = after - 1;
    }
    return -1;
}

int insertSource(const QVector<MappedToken> &tokens, int pos, sql::Dialect dialect) {
    if (sql::isPostgresLexicalDialect(dialect) && isWord(tokens[pos], "OVERRIDING")) {
        if (pos + 3 >= tokens.size() || !isWordIn(tokens[pos + 1], {"SYSTEM", "USER"}) ||
            !isWord(tokens[pos + 2], "VALUE"))
            return -1;
        return pos + 3;
    }
    if (dialect == sql::Dialect::SQLServer && isWord(tokens[pos], "OUTPUT")) {
        // OUTPUT can have its own INTO target. Neither that target nor
        // calls and subqueries in the output list are source values.
        for (++pos; pos < tokens.size(); ++pos) {
            if (isWordIn(tokens[pos], {"VALUES", "SELECT"}))
                return pos;
            if (isWordIn(tokens[pos], {"INSERT", "UPDATE", "DELETE", "DEFAULT"}))
                return -1;
            if (isSymbol(tokens[pos], "(")) {
                const int after = afterParentheses(tokens, pos);
                if (after < 0)
                    return -1;
                pos = after - 1;
            }
        }
        return -1;
    }
    return pos;
}

bool isIdentToken(const MappedToken &tok) {
    return tok.kind == sql::TokenKind::Word || tok.kind == sql::TokenKind::Identifier;
}

// Mark the whole qualified name, not just the word to the left of @.
// Comments were removed by the lexer. A quoted "a@b" is a single identifier,
// whereas owner.t@host.domain@connection is one remote path. Preserve the
// range even if the user has only typed the first @ so far.
void markOracleRemoteNames(QVector<MappedToken> &tokens) {
    for (int i = 0; i < tokens.size();) {
        if (!isIdentToken(tokens[i])) {
            ++i;
            continue;
        }
        const int first = i++;
        bool remote = false;
        while (i < tokens.size() && (isSymbol(tokens[i], ".") || isSymbol(tokens[i], "@"))) {
            remote |= isSymbol(tokens[i], "@");
            ++i;
            if (i >= tokens.size() || !isIdentToken(tokens[i])) break;
            ++i;
        }
        if (remote)
            for (int j = first; j < i; ++j) tokens[j].oracleRemote = true;
    }
}

} // namespace

InsertColumnValueMatch findInsertColumnValuePair(const QString &sql, int cursorOffset, sql::Dialect dialect) {
    if (cursorOffset < 0 || cursorOffset > sql.size() ||
        !sql.contains(QLatin1String("insert"), Qt::CaseInsensitive))
        return {};

    int statementEnd = 0;
    const auto tokens = lexSignificantStatement(sql, cursorOffset, dialect, &statementEnd);
    for (int idx = 0; idx < tokens.size(); ++idx) {
        if (!isWord(tokens[idx], "INSERT"))
            continue;
        const int open = insertTargetOpen(tokens, idx, dialect);
        if (open < 0)
            continue;

        QVector<TupleSlot> columns;
        const int close = parseInsertList(tokens, open + 1, InsertList::Columns, statementEnd, columns);
        if (close < 0 || close + 1 >= tokens.size())
            continue;

        const int colHit = findHitSlot(columns, cursorOffset);
        int pos = insertSource(tokens, close + 1, dialect);
        if (pos < 0)
            continue;
        const bool values = isWordIn(tokens[pos], {"VALUES", "VALUE"});
        pos = values ? pos + 1 : findInsertSelect(tokens, pos, true);
        while (pos >= 0 && pos < tokens.size()) {
            if (values && dialect == sql::Dialect::MySQL && isWord(tokens[pos], "ROW"))
                ++pos;
            if (values && (pos >= tokens.size() || !isSymbol(tokens[pos], "(")))
                break;
            const int first = values ? pos + 1 : projectionBegin(tokens, pos + 1, dialect);
            if (first < 0)
                break;
            QVector<TupleSlot> row;
            const int end = parseInsertList(tokens, first, values ? InsertList::Values : InsertList::Projection,
                                            statementEnd, row);
            if (end < 0)
                break;
            const int hit = colHit >= 0 ? colHit : findHitSlot(row, cursorOffset);
            if (hit >= 0) {
                if (hit >= row.size() || hit >= columns.size() || columns[hit].label.isEmpty())
                    break;
                const auto &col = columns[hit];
                const auto &val = row[hit];
                return {true, hit, int(columns.size()), col.label, col.start16, col.end16 - col.start16,
                        val.start16, val.end16 - val.start16};
            }
            if (values) {
                if (end + 1 >= tokens.size() || !isSymbol(tokens[end + 1], ","))
                    break;
                pos = end + 2;
            } else {
                pos = findInsertSelect(tokens, end, false);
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

        if (tokens[i].oracleRemote) return {};
        int first = i, last = i;
        if (i >= 2 && isSymbol(tokens[i - 1], ".") && isIdentToken(tokens[i - 2]))
            first -= 2;
        else if (i + 2 < tokens.size() && isSymbol(tokens[i + 1], ".") && isIdentToken(tokens[i + 2]))
            last += 2;

        // With a DB link in the statement, r.id may denote a remote
        // column. Leave alias references to the binder, but allow local
        // sources alongside the remote join before diagnostics arrive.
        if (dialect == sql::Dialect::Oracle &&
            std::any_of(tokens.cbegin(), tokens.cend(), [](const auto &t) { return t.oracleRemote; }) &&
            (first == 0 || !isWordIn(tokens[first - 1], {"FROM", "JOIN", "UPDATE", "INTO", "USING", "TABLE", "VIEW"})))
            return {};
        // Do not interpret a fragment of a longer path as schema.table.
        if ((dialect == sql::Dialect::SapHana || dialect == sql::Dialect::Oracle) &&
            ((first >= 2 && isSymbol(tokens[first - 1], ".") && isIdentToken(tokens[first - 2])) ||
             (last + 2 < tokens.size() && isSymbol(tokens[last + 1], ".") && isIdentToken(tokens[last + 2]))))
            return {};
        ObjectIdentifierAtCursor out;
        out.valid = true;
        if (first != last) {
            out.schema = unquoteIdentifier(tokens[first].raw);
            out.schemaQuoted = tokens[first].kind == sql::TokenKind::Identifier;
        }
        out.object = unquoteIdentifier(tokens[last].raw);
        out.objectQuoted = tokens[last].kind == sql::TokenKind::Identifier;
        out.start = tokens[first].start16;
        out.length = tokens[last].end16 - out.start;
        return out;
    }
    return {};
}

namespace {

int parseQualifiedTable(const QVector<MappedToken> &tokens, int idx, int limit, QString &tableOut) {
    if (idx < 0 || idx >= limit || !isIdentToken(tokens[idx]))
        return idx;
    if (tokens[idx].oracleRemote) {
        tableOut.clear();
        while (idx < limit && tokens[idx].oracleRemote) ++idx;
        return idx;
    }
    if (idx + 2 < limit && isSymbol(tokens[idx + 1], ".") && isIdentToken(tokens[idx + 2])) {
        if (idx + 4 < limit && isSymbol(tokens[idx + 3], ".") && isIdentToken(tokens[idx + 4])) {
            tableOut = unquoteIdentifier(tokens[idx + 2].raw) + QLatin1Char('.') +
                       unquoteIdentifier(tokens[idx + 4].raw);
            return idx + 5;
        }
        tableOut = unquoteIdentifier(tokens[idx].raw) + QLatin1Char('.') +
                   unquoteIdentifier(tokens[idx + 2].raw);
        return idx + 3;
    }
    tableOut = unquoteIdentifier(tokens[idx].raw);
    return idx + 1;
}

void appendUniqueTable(QStringList &tables, QSet<QString> &seen, const QString &name) {
    if (name.isEmpty())
        return;
    const QString key = name.toLower();
    if (seen.contains(key))
        return;
    seen.insert(key);
    tables.push_back(name);
}

QStringList extractFromClauseTables(const QVector<MappedToken> &tokens, int fromIdx, int scopeEnd) {
    QStringList tables;
    QSet<QString> seen;
    int depth = 0;
    bool expectTable = true;

    for (int i = fromIdx + 1; i < scopeEnd; ++i) {
        const auto &tok = tokens[i];
        if (isSymbol(tok, "(")) {
            ++depth;
            if (depth == 1)
                expectTable = false;
            continue;
        }
        if (isSymbol(tok, ")")) {
            if (depth > 0)
                --depth;
            continue;
        }
        if (depth > 0)
            continue;
        if (isSymbol(tok, ",")) {
            expectTable = true;
            continue;
        }
        if (tok.kind == sql::TokenKind::Word) {
            if (isWordIn(tok, {"WHERE", "GROUP", "HAVING", "ORDER", "LIMIT", "OFFSET", "FETCH",
                               "UNION", "INTERSECT", "EXCEPT", "MINUS", "WINDOW", "QUALIFY",
                               "FOR", "INTO", "SET", "VALUES", "CONNECT", "START", "PREWHERE",
                               "SETTINGS"})) {
                break;
            }
            if (isWordIn(tok, {"JOIN", "STRAIGHT_JOIN", "APPLY"})) {
                expectTable = true;
                continue;
            }
            if (isWordIn(tok, {"INNER", "LEFT", "RIGHT", "FULL", "CROSS", "NATURAL", "OUTER"}))
                continue;
            if (expectTable && isWordIn(tok, {"ONLY", "LATERAL"}))
                continue;
        }
        if (expectTable && isIdentToken(tok)) {
            QString tableName;
            const int next = parseQualifiedTable(tokens, i, scopeEnd, tableName);
            appendUniqueTable(tables, seen, tableName);
            i = next - 1;
            expectTable = false;
        }
    }
    return tables;
}

bool isSetListTerminator(const MappedToken &tok) {
    return isWordIn(tok, {"WHERE", "FROM", "RETURNING", "OUTPUT", "ORDER", "LIMIT", "OFFSET"});
}

QStringList extractUpdateTargetTables(const QVector<MappedToken> &tokens, int updateIdx, int setIdx) {
    QStringList tables;
    QSet<QString> seen;
    int depth = 0;
    bool expectTable = true;

    for (int i = updateIdx + 1; i < setIdx; ++i) {
        const auto &tok = tokens[i];
        if (isSymbol(tok, "(")) {
            ++depth;
            if (depth == 1)
                expectTable = false;
            continue;
        }
        if (isSymbol(tok, ")")) {
            if (depth > 0)
                --depth;
            continue;
        }
        if (depth > 0)
            continue;
        if (isSymbol(tok, ",")) {
            expectTable = true;
            continue;
        }
        if (tok.kind == sql::TokenKind::Word) {
            if (isWordIn(tok, {"JOIN", "STRAIGHT_JOIN"})) {
                expectTable = true;
                continue;
            }
            if (isWordIn(tok, {"INNER", "LEFT", "RIGHT", "FULL", "CROSS", "NATURAL", "OUTER"}))
                continue;
            if (expectTable && tables.isEmpty() &&
                isWordIn(tok, {"LOW_PRIORITY", "IGNORE", "OR", "ABORT", "FAIL", "REPLACE",
                               "ROLLBACK", "ONLY", "TOP"})) {
                continue;
            }
        }
        if (expectTable && isIdentToken(tok)) {
            QString tableName;
            const int next = parseQualifiedTable(tokens, i, setIdx, tableName);
            appendUniqueTable(tables, seen, tableName);
            i = next - 1;
            expectTable = false;
        }
    }
    return tables;
}

int findTriggerTokenIndex(const QString &sql, const QVector<MappedToken> &tokens, int cursorOffset) {
    int lastIdx = -1;
    for (int i = 0; i < tokens.size(); ++i) {
        if (tokens[i].start16 < cursorOffset)
            lastIdx = i;
        else
            break;
    }
    if (lastIdx < 0)
        return -1;

    const auto &last = tokens[lastIdx];
    if (last.end16 < cursorOffset) {
        if (cursorOffset > 0 && sql.at(cursorOffset - 1).isSpace())
            return lastIdx;
        return -1;
    }

    // Cursor is inside or at the end of a partial identifier following whitespace.
    if (cursorOffset <= last.end16 && isIdentToken(last) && lastIdx > 0 &&
        !isWordIn(last, {"DISTINCT", "ALL", "FROM", "WHERE", "SET", "JOIN", "INTO", "VALUES"}) &&
        last.start16 > tokens[lastIdx - 1].end16 && sql.at(last.start16 - 1).isSpace()) {
        return lastIdx - 1;
    }
    return -1;
}

} // namespace

ColumnCompletionTarget findSelectOrSetCompletionTargets(const QString &sql, int cursorOffset, sql::Dialect dialect) {
    const QVector<MappedToken> tokens = lexSignificantStatement(sql, cursorOffset, dialect);
    if (tokens.isEmpty())
        return {};

    const int triggerIdx = findTriggerTokenIndex(sql, tokens, cursorOffset);
    if (triggerIdx < 0)
        return {};

    int scopeStart = 0;
    {
        int depth = 0;
        for (int j = triggerIdx; j >= 0; --j) {
            if (isSymbol(tokens[j], ")")) {
                ++depth;
            } else if (isSymbol(tokens[j], "(")) {
                if (depth == 0) {
                    scopeStart = j + 1;
                    break;
                }
                --depth;
            }
        }
    }

    int scopeEnd = tokens.size();
    {
        int depth = 0;
        for (int j = triggerIdx + 1; j < tokens.size(); ++j) {
            if (isSymbol(tokens[j], "(")) {
                ++depth;
            } else if (isSymbol(tokens[j], ")")) {
                if (depth == 0) {
                    scopeEnd = j;
                    break;
                }
                --depth;
            }
        }
    }

    // Collect depth-0 token indices within [scopeStart, scopeEnd).
    QVector<int> topIndices;
    {
        int depth = 0;
        for (int j = scopeStart; j < scopeEnd; ++j) {
            if (isSymbol(tokens[j], "(")) {
                ++depth;
                continue;
            }
            if (isSymbol(tokens[j], ")")) {
                if (depth > 0)
                    --depth;
                continue;
            }
            if (depth == 0)
                topIndices.push_back(j);
        }
    }

    // 1. Check SELECT projection list.
    int selectPos = -1;
    for (int pos = 0; pos < topIndices.size(); ++pos) {
        const int idx = topIndices[pos];
        if (idx > triggerIdx)
            break;
        if (isWord(tokens[idx], "SELECT"))
            selectPos = pos;
    }
    if (selectPos >= 0) {
        bool terminated = false;
        for (int pos = selectPos + 1; pos < topIndices.size() && topIndices[pos] <= triggerIdx; ++pos) {
            if (isSelectProjectionTerminator(tokens[topIndices[pos]])) {
                terminated = true;
                break;
            }
        }
        const int selectIdx = topIndices[selectPos];
        const bool isSelectTrigger =
            triggerIdx == selectIdx ||
            (selectPos + 1 < topIndices.size() && triggerIdx == topIndices[selectPos + 1] &&
             (isWord(tokens[triggerIdx], "DISTINCT") || isWord(tokens[triggerIdx], "ALL"))) ||
            isSymbol(tokens[triggerIdx], ",");

        if (!terminated && isSelectTrigger) {
            int fromIdx = -1;
            for (int pos = selectPos + 1; pos < topIndices.size(); ++pos) {
                const int idx = topIndices[pos];
                if (idx <= triggerIdx)
                    continue;
                if (isWordIn(tokens[idx], {"UNION", "INTERSECT", "EXCEPT", "MINUS"}))
                    break;
                if (isWord(tokens[idx], "FROM")) {
                    fromIdx = idx;
                    break;
                }
            }
            if (fromIdx >= 0) {
                ColumnCompletionTarget target;
                target.active = true;
                target.tables = extractFromClauseTables(tokens, fromIdx, scopeEnd);
                return target;
            }
        }
    }

    // 2. Check UPDATE <tbl> SET ... assignment list.
    int updatePos = -1;
    for (int pos = 0; pos < topIndices.size(); ++pos) {
        const int idx = topIndices[pos];
        if (idx >= triggerIdx)
            break;
        if (isWord(tokens[idx], "UPDATE")) {
            if (pos == 0 || (!isWord(tokens[topIndices[pos - 1]], "ON") &&
                             !isWord(tokens[topIndices[pos - 1]], "FOR"))) {
                updatePos = pos;
            }
        }
    }
    if (updatePos >= 0) {
        int setPos = -1;
        for (int pos = updatePos + 1; pos < topIndices.size() && topIndices[pos] <= triggerIdx; ++pos) {
            const int idx = topIndices[pos];
            if (isWord(tokens[idx], "SET")) {
                setPos = pos;
                break;
            }
            if (isWordIn(tokens[idx], {"SELECT", "FROM", "WHERE"}))
                break;
        }
        if (setPos >= 0) {
            bool terminated = false;
            for (int pos = setPos + 1; pos < topIndices.size() && topIndices[pos] <= triggerIdx; ++pos) {
                if (isSetListTerminator(tokens[topIndices[pos]])) {
                    terminated = true;
                    break;
                }
            }
            const int setIdx = topIndices[setPos];
            const bool isSetTrigger = triggerIdx == setIdx || isSymbol(tokens[triggerIdx], ",");
            if (!terminated && isSetTrigger) {
                ColumnCompletionTarget target;
                target.active = true;
                target.tables = extractUpdateTargetTables(tokens, topIndices[updatePos], setIdx);
                return target;
            }
        }
    }

    return {};
}

QVector<RoutineOutlineMember> extractRoutineOutlineMembers(const QString &sql, sql::Dialect dialect) {
    const QVector<MappedToken> tokens = lexAllTokens(sql, dialect, 2 * 1024 * 1024);
    if (tokens.isEmpty())
        return {};

    QVector<int> lineStarts;
    lineStarts.push_back(0);
    for (int i = 0; i < sql.size(); ++i) {
        if (sql.at(i) == QLatin1Char('\n'))
            lineStarts.push_back(i + 1);
    }
    const auto lineForOffset = [&lineStarts](int offset16) {
        const auto it = std::upper_bound(lineStarts.cbegin(), lineStarts.cend(), offset16);
        return int(it - lineStarts.cbegin());
    };

    QVector<RoutineOutlineMember> members;
    for (int i = 0; i + 1 < tokens.size(); ++i) {
        const auto &tok = tokens[i];
        if (!isWord(tok, "FUNCTION") && !isWord(tok, "PROCEDURE"))
            continue;
        if (i > 0 && isWordIn(tokens[i - 1], {"END", "DROP", "ALTER", "EXECUTE", "ON", "CALL"}))
            continue;

        int nameIdx = i + 1;
        if (nameIdx + 3 < tokens.size() && isWord(tokens[nameIdx], "IF") &&
            isWord(tokens[nameIdx + 1], "NOT") && isWord(tokens[nameIdx + 2], "EXISTS")) {
            nameIdx += 3;
        }
        if (nameIdx >= tokens.size() || !isIdentToken(tokens[nameIdx]))
            continue;
        if (tokens[nameIdx].kind == sql::TokenKind::Word &&
            isWordIn(tokens[nameIdx], {"IS", "AS", "RETURN", "RETURNS", "BEGIN", "END", "FROM",
                                       "WHERE", "INTO", "VALUES", "SELECT", "SET", "IF", "THEN",
                                       "ELSE", "IN", "OUT", "INOUT"})) {
            continue;
        }

        QString memberName;
        parseQualifiedTable(tokens, nameIdx, tokens.size(), memberName);
        if (memberName.isEmpty())
            continue;

        RoutineOutlineMember member;
        member.kind = tok.upper;
        member.name = memberName;
        member.offset = tok.start16;
        member.line = lineForOffset(tok.start16);
        members.push_back(std::move(member));
    }
    return members;
}

namespace {

bool isCommentBorderChar(QChar ch) {
    return ch.isSpace() || ch == QLatin1Char('-') || ch == QLatin1Char('=') ||
           ch == QLatin1Char('*') || ch == QLatin1Char('#') || ch == QLatin1Char('/') ||
           ch == QLatin1Char('~') || ch == QLatin1Char('|') || ch == QChar(0x2500) ||
           ch == QChar(0x2501) || ch == QChar(0x2550) || ch == QChar(0x00B7);
}
QString sanitizeCommentTitle(QString line) {
    line.remove(QLatin1Char('\r'));
    int left = 0, right = line.size();
    while (left < right && isCommentBorderChar(line.at(left))) ++left;
    while (right > left && isCommentBorderChar(line.at(right - 1))) --right;
    return left < right ? line.mid(left, right - left).simplified() : QString{};
}

bool isPureNumericLiteral(const QString &item) {
    if (item.isEmpty())
        return false;
    int i = 0;
    if (item.at(0) == QLatin1Char('-')) {
        if (item.size() == 1)
            return false;
        i = 1;
    }
    bool sawDigit = false;
    bool sawDot = false;
    for (; i < item.size(); ++i) {
        const QChar ch = item.at(i);
        if (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) {
            sawDigit = true;
        } else if (ch == QLatin1Char('.') && !sawDot) {
            sawDot = true;
        } else {
            return false;
        }
    }
    return sawDigit;
}

} // namespace

QString formatDelimitedTextAsInList(const QString &input, bool quoteAllStrings) {
    if (input.isEmpty())
        return {};

    constexpr int kMaxItems = 10000;
    QStringList formatted;
    int start = 0;
    const int n = input.size();
    const auto isDelim = [](QChar ch) {
        return ch == QLatin1Char(',') || ch == QChar(0xFF0C) || ch == QLatin1Char(';') ||
               ch == QLatin1Char('\t') || ch == QLatin1Char('\r') || ch == QLatin1Char('\n');
    };

    while (start <= n && formatted.size() < kMaxItems) {
        int end = start;
        while (end < n && !isDelim(input.at(end)))
            ++end;

        QString item = input.mid(start, end - start).trimmed();
        if (item.size() >= 2) {
            if (item.front() == QLatin1Char('\'') && item.back() == QLatin1Char('\'')) {
                item = item.mid(1, item.size() - 2).replace(QLatin1String("''"), QLatin1String("'"));
            } else if (item.front() == QLatin1Char('"') && item.back() == QLatin1Char('"')) {
                item = item.mid(1, item.size() - 2);
            }
            item = item.trimmed();
        }

        if (!item.isEmpty()) {
            if (!quoteAllStrings && isPureNumericLiteral(item)) {
                formatted.push_back(item);
            } else {
                QString escaped = item;
                escaped.replace(QLatin1Char('\''), QLatin1String("''"));
                formatted.push_back(QLatin1Char('\'') + escaped + QLatin1Char('\''));
            }
        }

        if (end >= n)
            break;
        start = end + 1;
    }

    if (formatted.isEmpty())
        return {};
    return QLatin1Char('(') + formatted.join(QLatin1String(", ")) + QLatin1Char(')');
}

QString extractLeadingSqlCommentTitle(const QString &sql) {
    if (sql.isEmpty())
        return {};

    QString lastTitle;
    const int n = sql.size();
    int i = 0;
    while (i < n) {
        while (i < n && sql.at(i).isSpace())
            ++i;
        if (i >= n)
            break;

        if (i + 1 < n && sql.at(i) == QLatin1Char('-') && sql.at(i + 1) == QLatin1Char('-')) {
            i += 2;
            const int lineStart = i;
            while (i < n && sql.at(i) != QLatin1Char('\n') && sql.at(i) != QLatin1Char('\r'))
                ++i;
            if (QString candidate = sanitizeCommentTitle(sql.mid(lineStart, i - lineStart)); !candidate.isEmpty())
                lastTitle = std::move(candidate);
            continue;
        }

        if (sql.at(i) == QLatin1Char('#')) {
            ++i;
            const int lineStart = i;
            while (i < n && sql.at(i) != QLatin1Char('\n') && sql.at(i) != QLatin1Char('\r'))
                ++i;
            if (QString candidate = sanitizeCommentTitle(sql.mid(lineStart, i - lineStart)); !candidate.isEmpty())
                lastTitle = std::move(candidate);
            continue;
        }

        if (i + 1 < n && sql.at(i) == QLatin1Char('/') && sql.at(i + 1) == QLatin1Char('*')) {
            i += 2;
            const int blockStart = i;
            const int closeIdx = sql.indexOf(QLatin1String("*/"), i);
            const int blockEnd = closeIdx >= 0 ? closeIdx : n;
            const QString blockText = sql.mid(blockStart, blockEnd - blockStart);
            for (const QString &rawLine : blockText.split(QLatin1Char('\n'))) {
                if (QString candidate = sanitizeCommentTitle(rawLine); !candidate.isEmpty()) {
                    lastTitle = std::move(candidate);
                    break;
                }
            }
            i = closeIdx >= 0 ? (closeIdx + 2) : n;
            continue;
        }

        break;
    }

    lastTitle = lastTitle.trimmed();
    if (lastTitle.size() > 32) {
        int len = 32;
        if (len > 0 && lastTitle.at(len - 1).isHighSurrogate())
            --len;
        lastTitle = lastTitle.left(len).trimmed();
    }
    return lastTitle;
}

SqlAliasRenameResult renameSqlAliasInStatement(const QString &sql, int cursorOffset,
                                               const QString &newAlias, sql::Dialect dialect) {
    const QString replacement = newAlias.trimmed();
    if (replacement.isEmpty() || replacement.size() > 128)
        return {};
    const bool quotedNew = (replacement.size() >= 2 &&
        ((replacement.front() == QLatin1Char('"') && replacement.back() == QLatin1Char('"')) ||
         (replacement.front() == QLatin1Char('`') && replacement.back() == QLatin1Char('`')) ||
         (replacement.front() == QLatin1Char('[') && replacement.back() == QLatin1Char(']'))));
    if (quotedNew && dialect == sql::Dialect::Oracle) {
        // The replacement must lex as one delimited identifier, even when
        // the requested name contains a link separator or escaped quote.
        if (replacement.size() <= 2 || replacement.front() != QLatin1Char('"'))
            return {};
        for (int i = 1; i < replacement.size() - 1; ++i) {
            if (replacement.at(i) != QLatin1Char('"')) continue;
            if (++i >= replacement.size() - 1 || replacement.at(i) != QLatin1Char('"'))
                return {};
        }
    }
    if (!quotedNew) {
        const QChar first = replacement.front();
        if (!first.isLetter() && first != QLatin1Char('_'))
            return {};
        for (const QChar ch : replacement) {
            if (!ch.isLetterOrNumber() && ch != QLatin1Char('_') && ch != QLatin1Char('$') &&
                !(dialect == sql::Dialect::Oracle && ch == QLatin1Char('#')))
                return {};
        }
    }

    const QVector<MappedToken> tokens = lexSignificantStatement(sql, cursorOffset, dialect);
    if (tokens.isEmpty())
        return {};

    int hit = -1;
    for (int i = 0; i < tokens.size(); ++i) {
        if (isIdentToken(tokens[i]) && cursorOffset >= tokens[i].start16 &&
            cursorOffset <= tokens[i].end16) {
            hit = i;
            break;
        }
    }
    if (hit < 0)
        return {};

    static const QSet<QString> clauseStops = {
        QStringLiteral("WHERE"),   QStringLiteral("JOIN"),      QStringLiteral("INNER"),
        QStringLiteral("LEFT"),    QStringLiteral("RIGHT"),     QStringLiteral("FULL"),
        QStringLiteral("CROSS"),   QStringLiteral("OUTER"),     QStringLiteral("NATURAL"),
        QStringLiteral("APPLY"),   QStringLiteral("STRAIGHT_JOIN"), QStringLiteral("ON"),
        QStringLiteral("USING"),   QStringLiteral("GROUP"),     QStringLiteral("ORDER"),
        QStringLiteral("HAVING"),  QStringLiteral("LIMIT"),     QStringLiteral("OFFSET"),
        QStringLiteral("FETCH"),   QStringLiteral("UNION"),     QStringLiteral("INTERSECT"),
        QStringLiteral("EXCEPT"),  QStringLiteral("MINUS"),     QStringLiteral("SET"),
        QStringLiteral("VALUES"),  QStringLiteral("INTO"),      QStringLiteral("RETURNING"),
        QStringLiteral("OUTPUT"),  QStringLiteral("WINDOW"),    QStringLiteral("QUALIFY"),
        QStringLiteral("PREWHERE"), QStringLiteral("FOR"),      QStringLiteral("WITH"),
        QStringLiteral("WHEN"),    QStringLiteral("THEN"),      QStringLiteral("ELSE"),
        QStringLiteral("END"),     QStringLiteral("AND"),       QStringLiteral("OR"),
        QStringLiteral("NOT"),     QStringLiteral("AS"),        QStringLiteral("SELECT"),
        QStringLiteral("FROM"),    QStringLiteral("UPDATE"),    QStringLiteral("DELETE"),
        QStringLiteral("INSERT"),  QStringLiteral("DISTINCT"),  QStringLiteral("PARTITION"),
        QStringLiteral("SUBPARTITION")
    };

    const auto clauseBoundary = [&](const MappedToken &tok) {
        return clauseStops.contains(tok.upper) ||
               (dialect == sql::Dialect::Oracle &&
                isWordIn(tok, {"CONNECT", "START", "MODEL", "MATCH_RECOGNIZE"}));
    };
    const auto isAliasIdent = [&](const MappedToken &tok) {
        if (tok.kind == sql::TokenKind::Identifier)
            return true;
        return tok.kind == sql::TokenKind::Word && !clauseBoundary(tok);
    };

    if (!isAliasIdent(tokens[hit]) || tokens[hit].oracleRemote)
        return {};

    const QString targetName = unquoteIdentifier(tokens[hit].raw);
    if (targetName.isEmpty())
        return {};

    const auto oracleName = [](const MappedToken &tok) {
        if (tok.kind == sql::TokenKind::Identifier) return unquoteIdentifier(tok.raw);
        // Match the compiler's ASCII fold, preserving non-ASCII spellings.
        QString name = tok.raw;
        for (int i = 0; i < name.size(); ++i)
            if (name.at(i) >= QLatin1Char('a') && name.at(i) <= QLatin1Char('z'))
                name[i] = name.at(i).toUpper();
        return name;
    };
    const auto oracleTarget = dialect == sql::Dialect::Oracle ? oracleName(tokens[hit]) : QString{};
    const auto matchesTarget = [&](const MappedToken &tok) {
        if (!isIdentToken(tok) || tok.oracleRemote)
            return false;
        if (dialect == sql::Dialect::Oracle) return oracleName(tok) == oracleTarget;
        const QString candidate = unquoteIdentifier(tok.raw);
        return candidate.compare(targetName, Qt::CaseInsensitive) == 0;
    };

    QSet<int> aliasDecls;
    QSet<int> relationNameIdents;

    int depth = 0;
    QHash<int, bool> inFromByDepth;
    QHash<int, bool> expectRelationByDepth;

    const auto isRelationStarter = [&](int idx) {
        const auto &tok = tokens[idx];
        if (tok.kind != sql::TokenKind::Word)
            return false;
        return tok.upper == QLatin1String("FROM") || tok.upper == QLatin1String("JOIN") ||
               tok.upper == QLatin1String("APPLY") || tok.upper == QLatin1String("UPDATE") ||
               tok.upper == QLatin1String("INTO");
    };

    for (int i = 0; i < tokens.size(); ++i) {
        const auto &tok = tokens[i];
        if (tok.kind == sql::TokenKind::Symbol) {
            if (tok.raw == QLatin1String("(")) {
                ++depth;
            } else if (tok.raw == QLatin1String(")") && depth > 0) {
                // A sibling expression must not inherit a previous subquery's FROM.
                inFromByDepth.remove(depth);
                expectRelationByDepth.remove(depth);
                --depth;
                if (expectRelationByDepth.value(depth, false)) {
                    int nextIdx = i + 1;
                    if (nextIdx < tokens.size() && tokens[nextIdx].kind == sql::TokenKind::Word &&
                        tokens[nextIdx].upper == QLatin1String("AS")) {
                        ++nextIdx;
                    }
                    if (nextIdx < tokens.size() && isAliasIdent(tokens[nextIdx])) {
                        aliasDecls.insert(nextIdx);
                        i = nextIdx;
                    }
                    expectRelationByDepth[depth] = false;
                }
            } else if (tok.raw == QLatin1String(",") && inFromByDepth.value(depth, false)) {
                expectRelationByDepth[depth] = true;
            }
            continue;
        }

        if (isRelationStarter(i)) {
            inFromByDepth[depth] = true;
            expectRelationByDepth[depth] = true;
            while (i + 1 < tokens.size() && tokens[i + 1].kind == sql::TokenKind::Word &&
                   (tokens[i + 1].upper == QLatin1String("ONLY") ||
                    tokens[i + 1].upper == QLatin1String("LATERAL") ||
                    tokens[i + 1].upper == QLatin1String("LOW_PRIORITY") ||
                    tokens[i + 1].upper == QLatin1String("IGNORE"))) {
                ++i;
            }
            continue;
        }

        if (tok.kind == sql::TokenKind::Word && clauseBoundary(tok) &&
            tok.upper != QLatin1String("AS") && tok.upper != QLatin1String("PARTITION") &&
            tok.upper != QLatin1String("SUBPARTITION")) {
            inFromByDepth[depth] = false;
            expectRelationByDepth[depth] = false;
            continue;
        }

        if (inFromByDepth.value(depth, false) && expectRelationByDepth.value(depth, false) && isIdentToken(tok)) {
            relationNameIdents.insert(i);
            int j = i + 1;
            while (j + 1 < tokens.size() && tokens[j].raw == QLatin1String(".") && isIdentToken(tokens[j + 1])) {
                relationNameIdents.insert(j + 1);
                j += 2;
            }
            // The alias follows the full remote name. Do not mistake a
            // component of the link's domain for an alias qualifier.
            while (j < tokens.size() && tokens[j].oracleRemote) ++j;
            // Skip optional Oracle PARTITION [FOR] (...) / SUBPARTITION [FOR] (...)
            while (j < tokens.size() && tokens[j].kind == sql::TokenKind::Word &&
                   (tokens[j].upper == QLatin1String("PARTITION") ||
                    tokens[j].upper == QLatin1String("SUBPARTITION"))) {
                ++j;
                if (j < tokens.size() && tokens[j].kind == sql::TokenKind::Word &&
                    tokens[j].upper == QLatin1String("FOR")) {
                    ++j;
                }
                if (j < tokens.size() && tokens[j].raw == QLatin1String("(")) {
                    int pDepth = 1;
                    ++j;
                    while (j < tokens.size() && pDepth > 0) {
                        if (tokens[j].raw == QLatin1String("("))
                            ++pDepth;
                        else if (tokens[j].raw == QLatin1String(")"))
                            --pDepth;
                        ++j;
                    }
                }
            }
            if (j < tokens.size() && tokens[j].kind == sql::TokenKind::Word &&
                tokens[j].upper == QLatin1String("AS")) {
                ++j;
            }
            if (j < tokens.size() && isAliasIdent(tokens[j])) {
                aliasDecls.insert(j);
                i = j;
            } else {
                i = j - 1;
            }
            expectRelationByDepth[depth] = false;
        }
    }

    if (dialect == sql::Dialect::Oracle) {
        // This lexical command cannot distinguish shadowed declarations.
        // Refuse an ambiguous rename rather than rewriting multiple scopes.
        int declarations = 0;
        for (int idx : aliasDecls)
            if (matchesTarget(tokens[idx]) && ++declarations > 1) return {};
    }

    QVector<int> replaceIndices;
    bool hitRecognized = false;
    for (int i = 0; i < tokens.size(); ++i) {
        if (!matchesTarget(tokens[i]))
            continue;
        const bool isDecl = aliasDecls.contains(i);
        const bool isQual = !relationNameIdents.contains(i) &&
                            (i == 0 || tokens[i - 1].raw != QLatin1String(".")) &&
                            (i + 1 < tokens.size() && tokens[i + 1].raw == QLatin1String("."));
        if (isDecl || isQual) {
            replaceIndices.push_back(i);
            if (i == hit)
                hitRecognized = true;
        }
    }

    // Require at least one matching alias declaration (or qualified cursor hit with an alias decl)
    bool hasMatchingDecl = false;
    for (int idx : replaceIndices) {
        if (aliasDecls.contains(idx)) {
            hasMatchingDecl = true;
            break;
        }
    }
    if (!hitRecognized || !hasMatchingDecl || replaceIndices.isEmpty())
        return {};

    QString rewritten = sql;
    std::sort(replaceIndices.begin(), replaceIndices.end());
    for (int k = replaceIndices.size() - 1; k >= 0; --k) {
        const auto &tok = tokens[replaceIndices[k]];
        rewritten.replace(tok.start16, tok.end16 - tok.start16, replacement);
    }

    SqlAliasRenameResult res;
    res.valid = true;
    res.oldAlias = targetName;
    res.rewrittenSql = std::move(rewritten);
    res.replacements = replaceIndices.size();
    return res;
}

std::optional<QualifiedPathPrefix> extractQualifiedCompletionPrefix(
    const QString &sql, int utf16CursorOffset, sql::Dialect dialect) {
    const int clampedCursor = qBound(0, utf16CursorOffset, sql.size());
    const QString beforeCursor = sql.left(clampedCursor);
    const QVector<MappedToken> tokens = lexAllTokens(beforeCursor, dialect, 262144);
    if (tokens.isEmpty())
        return std::nullopt;

    const auto cleanIdent = [](const MappedToken &tok) {
        return unquoteIdentifier(tok.raw);
    };

    QualifiedPathPrefix out;
    int pos = tokens.size() - 1;
    // If cursor is immediately inside a trailing word (no trailing whitespace after it), treat as partial.
    if (tokens[pos].end16 == clampedCursor && isIdentToken(tokens[pos]) &&
        pos >= 1 && tokens[pos - 1].kind == sql::TokenKind::Symbol &&
        tokens[pos - 1].raw == QLatin1String(".")) {
        out.partial = cleanIdent(tokens[pos]);
        out.replacementStart = tokens[pos].start16;
        --pos;
    } else if (tokens[pos].kind == sql::TokenKind::Symbol && tokens[pos].raw == QLatin1String(".")) {
        out.partial.clear();
        out.replacementStart = clampedCursor;
    } else {
        return std::nullopt;
    }

    QStringList reversedQualifiers;
    while (pos >= 1 && tokens[pos].kind == sql::TokenKind::Symbol &&
           tokens[pos].raw == QLatin1String(".") && isIdentToken(tokens[pos - 1])) {
        reversedQualifiers << cleanIdent(tokens[pos - 1]);
        pos -= 2;
        if (reversedQualifiers.size() >= 4)
            break;
    }
    if (reversedQualifiers.isEmpty() || tokens.back().oracleRemote)
        return std::nullopt;
    std::reverse(reversedQualifiers.begin(), reversedQualifiers.end());
    out.qualifiers = std::move(reversedQualifiers);

    if (pos >= 0 && tokens[pos].kind == sql::TokenKind::Word) {
        const QString &kw = tokens[pos].upper;
        out.afterTableKeyword =
            (kw == QLatin1String("FROM") || kw == QLatin1String("JOIN") ||
             kw == QLatin1String("INTO") || kw == QLatin1String("UPDATE") ||
             kw == QLatin1String("TABLE"));
    }
    return out;
}

bool sqlContainsOracleHierarchicalClause(const QString &sql) {
    if (sql.trimmed().isEmpty())
        return false;
    const QByteArray utf8 = sql.toUtf8();
    const auto lexed = sql::lex(std::string_view(utf8.constData(), std::size_t(utf8.size())), sql::Dialect::Oracle);
    QString prevUpper;
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        if (tok.kind != sql::TokenKind::Word) {
            prevUpper.clear();
            continue;
        }
        const QString upper = QString::fromUtf8(utf8.constData() + tok.begin,
                                                qsizetype(tok.end - tok.begin)).toUpper();
        if ((prevUpper == QLatin1String("CONNECT") && upper == QLatin1String("BY")) ||
            (prevUpper == QLatin1String("START") && upper == QLatin1String("WITH"))) {
            return true;
        }
        prevUpper = upper;
    }
    return false;
}

bool shouldBypassOracleRownumWrapper(DatabaseKind kind, const QString &sql) {
    return usesOracleSql(kind) && sqlContainsOracleHierarchicalClause(sql);
}

SnippetExpansion expandSnippetPlaceholders(const QString &rawSnippet) {
    SnippetExpansion out;
    struct RawStop {
        int index = 0;
        int order = 0;
        int start = 0;
        int length = 0;
    };
    QVector<RawStop> rawStops;
    int orderCounter = 0;
    const int n = rawSnippet.size();
    out.text.reserve(n);

    for (int i = 0; i < n;) {
        const QChar ch = rawSnippet.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < n && rawSnippet.at(i + 1) == QLatin1Char('$')) {
            out.text.append(QLatin1Char('$'));
            i += 2;
            // An escaped braced stop must not turn its inner $N into
            // a second, unescaped tab stop.
            if (i + 1 < n && rawSnippet.at(i) == QLatin1Char('{') &&
                rawSnippet.at(i + 1) == QLatin1Char('$')) {
                out.text.append(QStringLiteral("{$"));
                i += 2;
            }
            continue;
        }
        if (ch == QLatin1Char('$') && i + 1 < n) {
            const QChar next = rawSnippet.at(i + 1);
            if (next == QLatin1Char('{')) {
                // Imported braced placeholders may have an extra dollar.
                // Parse it here before the bare $N branch can consume the
                // number and leave the surrounding braces in the SQL.
                const bool innerDollar = i + 2 < n && rawSnippet.at(i + 2) == QLatin1Char('$');
                const int p = i + (innerDollar ? 3 : 2);
                int digitsEnd = p;
                while (digitsEnd < n && rawSnippet.at(digitsEnd).isDigit())
                    ++digitsEnd;
                if (digitsEnd > p && digitsEnd < n &&
                    (rawSnippet.at(digitsEnd) == QLatin1Char('}') || rawSnippet.at(digitsEnd) == QLatin1Char(':'))) {
                    bool ok = false;
                    const int idx = rawSnippet.mid(p, digitsEnd - p).toInt(&ok);
                    if (ok) {
                        QString defText;
                        int closePos = digitsEnd;
                        if (rawSnippet.at(digitsEnd) == QLatin1Char(':')) {
                            int cur = digitsEnd + 1;
                            int braceDepth = 1;
                            while (cur < n && braceDepth > 0) {
                                if (rawSnippet.at(cur) == QLatin1Char('\\') && cur + 1 < n) {
                                    defText.append(rawSnippet.at(cur + 1));
                                    cur += 2;
                                    continue;
                                }
                                if (rawSnippet.at(cur) == QLatin1Char('{'))
                                    ++braceDepth;
                                else if (rawSnippet.at(cur) == QLatin1Char('}')) {
                                    --braceDepth;
                                    if (braceDepth == 0)
                                        break;
                                }
                                defText.append(rawSnippet.at(cur));
                                ++cur;
                            }
                            if (braceDepth == 0) {
                                closePos = cur;
                            } else {
                                // No balancing brace in the remaining input.
                                // Preserve it verbatim instead of rescanning
                                // every nested opener and inventing stops.
                                out.text.append(rawSnippet.mid(i));
                                break;
                            }
                        }
                        const int startPos = static_cast<int>(out.text.size());
                        out.text.append(defText);
                        rawStops.push_back({idx, orderCounter++, startPos, static_cast<int>(defText.size())});
                        i = closePos + 1;
                        continue;
                    }
                }
                if (innerDollar) {
                    // Invalid or overflowing stop numbers stay literal.
                    out.text.append(rawSnippet.mid(i, digitsEnd - i));
                    i = digitsEnd;
                    continue;
                }
            } else if (next.isDigit()) {
                int digitsEnd = i + 1;
                while (digitsEnd < n && rawSnippet.at(digitsEnd).isDigit())
                    ++digitsEnd;
                bool ok = false;
                const int idx = rawSnippet.mid(i + 1, digitsEnd - (i + 1)).toInt(&ok);
                if (ok) {
                    const int startPos = out.text.size();
                    rawStops.push_back({idx, orderCounter++, startPos, 0});
                    i = digitsEnd;
                    continue;
                }
            }
        }
        out.text.append(ch);
        ++i;
    }

    std::sort(rawStops.begin(), rawStops.end(), [](const RawStop &a, const RawStop &b) {
        const bool aZero = (a.index == 0);
        const bool bZero = (b.index == 0);
        if (aZero != bZero)
            return !aZero;
        if (a.index != b.index)
            return a.index < b.index;
        return a.order < b.order;
    });
    out.tabStops.reserve(rawStops.size());
    for (const auto &rs : rawStops)
        out.tabStops.push_back({rs.index, rs.start, rs.length});
    return out;
}

DuplicateLineEdit duplicateEditorLineAtCursor(const QString &text,
                                              int cursorPos,
                                              bool placeCursorOnCopy) {
    DuplicateLineEdit res;
    const int n = text.size();
    const int pos = qBound(0, cursorPos, n);

    int lineStart = pos;
    while (lineStart > 0 && text.at(lineStart - 1) != QLatin1Char('\n'))
        --lineStart;

    int lineEnd = pos;
    while (lineEnd < n && text.at(lineEnd) != QLatin1Char('\n'))
        ++lineEnd;

    const int colOffset = pos - lineStart;
    const QString lineText = text.mid(lineStart, lineEnd - lineStart);
    res.newText = text.left(lineEnd) + QLatin1Char('\n') + lineText + text.mid(lineEnd);
    res.newCursorPos = placeCursorOnCopy ? (lineEnd + 1 + colOffset) : pos;
    return res;
}

QString sanitizeClipboardTextForSqlEditorPaste(const QString &rawClipboardText) {
    QString out;
    out.reserve(rawClipboardText.size());
    const int n = rawClipboardText.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = rawClipboardText.at(i);
        const ushort u = ch.unicode();
        if (ch == QLatin1Char('\r')) {
            if (i + 1 < n && rawClipboardText.at(i + 1) == QLatin1Char('\n'))
                ++i;
            out.append(QLatin1Char('\n'));
        } else if (u == 0x2028 || u == 0x2029) {
            out.append(QLatin1Char('\n'));
        } else if (u == 0x00A0 || u == 0x202F || u == 0x2007) {
            out.append(QLatin1Char(' '));
        } else if (u == 0x200B || u == 0x200C || u == 0x200D ||
                   u == 0x200E || u == 0x200F || u == 0xFEFF) {
            continue;
        } else {
            out.append(ch);
        }
    }
    return out;
}

int findPreviousSqlStatementOffset(const QString &sql, int cursorOffset) {
    if (sql.isEmpty())
        return 0;
    int pos = qBound(0, cursorOffset, sql.size());

    // Skip trailing whitespace/semicolon before cursor when moving backwards
    while (pos > 0 && (sql.at(pos - 1).isSpace() || sql.at(pos - 1) == QLatin1Char(';')))
        --pos;

    int stmtStart = 0;
    bool inSingle = false;
    bool inDouble = false;
    bool inLineComment = false;
    bool inBlockComment = false;
    QVector<int> starts;
    bool currentHasToken = false;
    int pendingStart = -1;

    const int n = sql.size();
    for (int i = 0; i < pos; ++i) {
        const QChar c = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();

        if (inLineComment) {
            if (c == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (c == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            if (c == QLatin1Char('\'') && next == QLatin1Char('\'')) ++i;
            else if (c == QLatin1Char('\'')) inSingle = false;
            continue;
        }
        if (inDouble) {
            if (c == QLatin1Char('"')) inDouble = false;
            continue;
        }

        if (c == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
            continue;
        }
        if (c.isSpace())
            continue;

        if (c == QLatin1Char(';')) {
            if (currentHasToken && pendingStart >= 0)
                starts.append(pendingStart);
            currentHasToken = false;
            pendingStart = -1;
            continue;
        }

        if (!currentHasToken) {
            currentHasToken = true;
            pendingStart = i;
        }
        if (c == QLatin1Char('\'')) inSingle = true;
        else if (c == QLatin1Char('"')) inDouble = true;
    }

    if (currentHasToken && pendingStart >= 0)
        return starts.isEmpty() ? pendingStart : starts.last();

    if (starts.isEmpty())
        return stmtStart;
    if (starts.size() >= 2 && starts.last() >= qMax(0, cursorOffset - 1))
        return starts.at(starts.size() - 2);
    return starts.last();
}

QString suggestFirstLetterTableAlias(const QString &tableName,
                                    const QStringList &usedAliases) {
    QString raw = tableName.trimmed();
    if (raw.contains(QLatin1Char('.')))
        raw = raw.section(QLatin1Char('.'), -1);
    raw.remove(QLatin1Char('"')).remove(QLatin1Char('`'))
       .remove(QLatin1Char('[')).remove(QLatin1Char(']'));
    raw = raw.trimmed();

    QString base;
    const QStringList tokens = raw.split(QLatin1Char('_'), Qt::SkipEmptyParts);
    for (const QString &tok : tokens) {
        if (!tok.isEmpty() && tok.at(0).isLetter())
            base.append(tok.at(0).toLower());
    }
    if (base.isEmpty()) {
        for (const QChar &ch : raw) {
            if (ch.isLetter()) {
                base.append(ch.toLower());
                break;
            }
        }
    }
    if (base.isEmpty())
        base = QStringLiteral("t");

    QSet<QString> usedLower;
    for (const QString &u : usedAliases)
        usedLower.insert(u.trimmed().toLower());

    if (!usedLower.contains(base))
        return base;
    for (int i = 2; i < 1000; ++i) {
        const QString candidate = base + QString::number(i);
        if (!usedLower.contains(candidate))
            return candidate;
    }
    return base;
}

bool sqlTableReferenceAlreadyHasAlias(const QString &tableReferenceClause) {
    const QString trimmed = tableReferenceClause.trimmed();
    if (trimmed.isEmpty())
        return false;
    const auto tokens = lexAllTokens(trimmed, sql::Dialect::PostgreSQL, 65536);
    QVector<QString> upperWords;
    for (const auto &tok : tokens) {
        if (tok.kind == sql::TokenKind::Symbol && tok.raw == QLatin1String(".")) {
            upperWords.append(QStringLiteral("."));
            continue;
        }
        if (tok.kind == sql::TokenKind::Word ||
            tok.kind == sql::TokenKind::Identifier) {
            upperWords.append(tok.upper);
        }
    }
    if (upperWords.isEmpty())
        return false;
    int idx = 0;
    if (upperWords.at(0) == QLatin1String("FROM") ||
        upperWords.at(0) == QLatin1String("JOIN"))
        ++idx;
    if (idx >= upperWords.size())
        return false;
    // Skip schema.table dotted name chain
    ++idx;
    while (idx + 1 < upperWords.size() && upperWords.at(idx) == QLatin1String("."))
        idx += 2;
    if (idx >= upperWords.size())
        return false;
    if (upperWords.at(idx) == QLatin1String("AS"))
        return (idx + 1 < upperWords.size());
    static const QSet<QString> kNonAliasKeywords = {
        QStringLiteral("WHERE"), QStringLiteral("JOIN"), QStringLiteral("INNER"),
        QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("FULL"),
        QStringLiteral("CROSS"), QStringLiteral("ON"), QStringLiteral("USING"),
        QStringLiteral("GROUP"), QStringLiteral("ORDER"), QStringLiteral("HAVING"),
        QStringLiteral("LIMIT"), QStringLiteral("OFFSET"), QStringLiteral("UNION"),
        QStringLiteral("SET"), QStringLiteral("VALUES")
    };
    return !kNonAliasKeywords.contains(upperWords.at(idx));
}

QString wrapPastedTextToColumnWidth(const QString &rawText, int maxLineWidth) {
    if (rawText.isEmpty())
        return {};
    const int width = qBound(1, maxLineWidth, 500);
    QString norm = rawText;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    norm.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList srcLines = norm.split(QLatin1Char('\n'));
    QStringList wrapped;
    for (const QString &line : srcLines) {
        if (line.size() <= width) {
            wrapped.append(line);
            continue;
        }
        int pos = 0;
        while (pos < line.size()) {
            const int remaining = line.size() - pos;
            if (remaining <= width) {
                wrapped.append(line.mid(pos));
                break;
            }
            int splitAt = -1;
            for (int k = pos + width; k > pos; --k) {
                if (line.at(k).isSpace()) {
                    splitAt = k;
                    break;
                }
            }
            if (splitAt > pos) {
                wrapped.append(line.mid(pos, splitAt - pos).trimmed());
                pos = splitAt + 1;
                while (pos < line.size() && line.at(pos) == QLatin1Char(' '))
                    ++pos;
            } else {
                wrapped.append(line.mid(pos, width));
                pos += width;
            }
        }
    }
    return wrapped.join(QLatin1Char('\n'));
}

bool isClickHouseWithFillReadQuery(const QString &sql) {
    const auto tokens = lexAllTokens(sql.trimmed(), sql::Dialect::MySQL, 65536);
    QStringList words;
    for (const auto &tok : tokens) {
        if (tok.kind == sql::TokenKind::Word)
            words.append(tok.upper);
    }
    if (words.isEmpty() || (words.first() != QLatin1String("SELECT") && words.first() != QLatin1String("WITH")))
        return false;
    for (int i = 0; i + 1 < words.size(); ++i) {
        if (words.at(i) == QLatin1String("WITH") && words.at(i + 1) == QLatin1String("FILL"))
            return true;
    }
    return false;
}

QString toggleSqlLineComments(const QString &selectedSql,
                              bool insertSpaceAfterDashes) {
    if (selectedSql.isEmpty())
        return selectedSql;
    const QStringList lines = selectedSql.split(QLatin1Char('\n'));
    bool anyUncommented = false;
    for (const QString &line : lines) {
        const QString tr = line.trimmed();
        if (!tr.isEmpty() && !tr.startsWith(QLatin1String("--"))) {
            anyUncommented = true;
            break;
        }
    }
    const QString prefix = insertSpaceAfterDashes ? QStringLiteral("-- ") : QStringLiteral("--");
    QStringList out;
    out.reserve(lines.size());
    for (const QString &line : lines) {
        if (line.trimmed().isEmpty()) {
            out.append(line);
            continue;
        }
        if (anyUncommented) {
            int indent = 0;
            while (indent < line.size() && (line.at(indent) == QLatin1Char(' ') || line.at(indent) == QLatin1Char('\t')))
                ++indent;
            out.append(line.left(indent) + prefix + line.mid(indent));
        } else {
            int indent = 0;
            while (indent < line.size() && (line.at(indent) == QLatin1Char(' ') || line.at(indent) == QLatin1Char('\t')))
                ++indent;
            QString rest = line.mid(indent);
            if (rest.startsWith(QLatin1String("-- ")))
                rest.remove(0, 3);
            else if (rest.startsWith(QLatin1String("--")))
                rest.remove(0, 2);
            out.append(line.left(indent) + rest);
        }
    }
    return out.join(QLatin1Char('\n'));
}

QString duplicateEditorSelectionOrLine(const QString &text,
                                     int selectionStart,
                                     int selectionEnd,
                                     int *outNewStart,
                                     int *outNewEnd) {
    const int n = text.size();
    const int s = qBound(0, selectionStart, n);
    const int e = qBound(0, selectionEnd, n);
    const int lo = qMin(s, e);
    const int hi = qMax(s, e);
    if (lo < hi) {
        const QString slice = text.mid(lo, hi - lo);
        if (outNewStart) *outNewStart = hi;
        if (outNewEnd) *outNewEnd = hi + slice.size();
        return text.left(hi) + slice + text.mid(hi);
    }
    int lineStart = text.lastIndexOf(QLatin1Char('\n'), (lo > 0 ? lo - 1 : 0));
    if (lo == 0 || text.at(lo - 1) == QLatin1Char('\n'))
        lineStart = lo;
    else
        lineStart = (lineStart < 0) ? 0 : lineStart + 1;
    int lineEnd = text.indexOf(QLatin1Char('\n'), lo);
    if (lineEnd < 0)
        lineEnd = n;
    const QString lineText = text.mid(lineStart, lineEnd - lineStart);
    const QString inserted = QLatin1Char('\n') + lineText;
    if (outNewStart) *outNewStart = lineEnd + 1;
    if (outNewEnd) *outNewEnd = lineEnd + 1 + lineText.size();
    return text.left(lineEnd) + inserted + text.mid(lineEnd);
}

QString trimTrailingSpacesPerLine(const QString &sql) {
    if (sql.isEmpty())
        return sql;
    QStringList lines = sql.split(QLatin1Char('\n'));
    for (QString &line : lines) {
        const bool hadCr = line.endsWith(QLatin1Char('\r'));
        int end = hadCr ? line.size() - 1 : line.size();
        while (end > 0) {
            const QChar ch = line.at(end - 1);
            if (ch == QLatin1Char(' ') || ch == QLatin1Char('\t'))
                --end;
            else
                break;
        }
        line = hadCr ? (line.left(end) + QLatin1Char('\r')) : line.left(end);
    }
    return lines.join(QLatin1Char('\n'));
}

QString sanitizePlainTextForClipboardCopy(const QString &text) {
    QString cleaned = text;
    cleaned.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    cleaned.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    cleaned.replace(QChar(0x00A0), QLatin1Char(' '));
    cleaned.remove(QChar(0x200B));
    cleaned.remove(QChar(0xFEFF));
    return cleaned;
}

QString transformTextForAdvancedPaste(const QString &clipboardText, AdvancedPasteMode mode) {
    const QString normalized = sanitizePlainTextForClipboardCopy(clipboardText);
    const QStringList rawLines = normalized.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QStringList items;
    for (const QString &raw : rawLines) {
        const QString trimmed = raw.trimmed();
        if (!trimmed.isEmpty())
            items << trimmed;
    }
    if (items.isEmpty())
        return {};
    auto quoteSql = [](QString v) {
        v.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral("'%1'").arg(v);
    };
    switch (mode) {
    case AdvancedPasteMode::QuotedCsv: {
        QStringList quoted;
        for (const QString &it : items)
            quoted << quoteSql(it);
        return quoted.join(QStringLiteral(", "));
    }
    case AdvancedPasteMode::SqlInClause: {
        QStringList quoted;
        for (const QString &it : items)
            quoted << quoteSql(it);
        return QStringLiteral("(%1)").arg(quoted.join(QStringLiteral(", ")));
    }
    case AdvancedPasteMode::MultiRowValues: {
        QStringList rows;
        for (const QString &it : items) {
            const QStringList cols = it.split(QLatin1Char('\t'), Qt::KeepEmptyParts);
            QStringList cellSql;
            for (const QString &c : cols)
                cellSql << quoteSql(c.trimmed());
            rows << QStringLiteral("(%1)").arg(cellSql.join(QStringLiteral(", ")));
        }
        return rows.join(QStringLiteral(",\n"));
    }
    }
    return {};
}

QString computeRoutineEditorNextLineIndent(const QString &previousLine, int indentWidth) {
    int baseSpaces = 0;
    for (int i = 0; i < previousLine.size(); ++i) {
        if (previousLine.at(i) == QLatin1Char(' '))
            ++baseSpaces;
        else if (previousLine.at(i) == QLatin1Char('\t'))
            baseSpaces += qBound(1, indentWidth, 8);
        else
            break;
    }
    const QString trimmed = previousLine.trimmed();
    const QString upper = trimmed.toUpper();
    const bool increasesIndent =
        upper.endsWith(QLatin1String("BEGIN")) ||
        upper.endsWith(QLatin1String("THEN")) ||
        upper.endsWith(QLatin1String("LOOP")) ||
        upper.endsWith(QLatin1String("ELSE")) ||
        upper.endsWith(QLatin1String("CASE")) ||
        upper.endsWith(QLatin1String("DECLARE")) ||
        upper.endsWith(QLatin1String("AS $$")) ||
        upper.endsWith(QLatin1String("$$"));
    const int total = increasesIndent ? (baseSpaces + qBound(1, indentWidth, 8)) : baseSpaces;
    return QString(total, QLatin1Char(' '));
}

QString extractSelectedSqlStatementsInclusive(const QString &fullText,
                                              int selectionStart,
                                              int selectionEnd) {
    const int n = fullText.size();
    const int lo = qBound(0, qMin(selectionStart, selectionEnd), n);
    const int hi = qBound(0, qMax(selectionStart, selectionEnd), n);
    if (lo == hi)
        return {};
    return fullText.mid(lo, hi - lo).trimmed();
}

QString normalizeMultilineEditorPaste(const QString &clipboardText) {
    return sanitizePlainTextForClipboardCopy(clipboardText);
}

QString selectSqlWordIncludingTempPrefix(const QString &text,
                                          int cursorOffset,
                                          int *outStart,
                                          int *outEnd) {
    const int n = text.size();
    if (n == 0)
        return {};
    int pos = qBound(0, cursorOffset, n - 1);
    auto isWordChar = [](QChar ch) {
        return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$') || ch == QLatin1Char('#');
    };
    if (!isWordChar(text.at(pos)) && pos > 0 && isWordChar(text.at(pos - 1)))
        --pos;
    if (!isWordChar(text.at(pos)))
        return {};
    int s = pos;
    while (s > 0 && isWordChar(text.at(s - 1)))
        --s;
    int e = pos + 1;
    while (e < n && isWordChar(text.at(e)))
        ++e;
    if (outStart) *outStart = s;
    if (outEnd) *outEnd = e;
    return text.mid(s, e - s);
}

bool validateExternalEditorCommand(const QString &editorCommandPath, QString *errorOut) {
    const QString cmd = editorCommandPath.trimmed();
    if (cmd.isEmpty() || cmd.contains(QChar::Null)) {
        if (errorOut) *errorOut = QStringLiteral("外部编辑器可执行文件路径不能为空。");
        return false;
    }
    return true;
}

QStringList buildSqlOpenDialogFilters(bool includeExtensionlessAllFiles) {
    QStringList filters = {
        QStringLiteral("SQL 脚本 (*.sql *.ddl *.dml)"),
        QStringLiteral("文本脚本 (*.txt)")
    };
    if (includeExtensionlessAllFiles)
        filters << QStringLiteral("所有文件 (*)");
    return filters;
}

} // namespace quesail
