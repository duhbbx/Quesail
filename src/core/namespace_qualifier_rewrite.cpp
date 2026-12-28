// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "namespace_rename_internal.hpp"

#include "quesail/sql.hpp"

#include <QSet>
#include <algorithm>
#include <string>

namespace quesail::ns_rename_internal {

namespace {

bool isIdentChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '$';
}

bool matchNamespaceName(const QString &candidate,
                        const QString &oldNamespace,
                        bool caseSensitive) {
    return candidate.compare(oldNamespace, caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive) == 0;
}

struct QuoteStyle {
    QChar open;
    QChar close;
};

QString unquoteToken(const QString &text, QuoteStyle *styleOut) {
    if (text.size() >= 2) {
        const QChar first = text.front();
        const QChar last = text.back();
        if (first == QLatin1Char('`') && last == QLatin1Char('`')) {
            if (styleOut)
                *styleOut = QuoteStyle{QLatin1Char('`'), QLatin1Char('`')};
            return text.mid(1, int(text.size()) - 2).replace(QStringLiteral("``"), QStringLiteral("`"));
        }
        if (first == QLatin1Char('"') && last == QLatin1Char('"')) {
            if (styleOut)
                *styleOut = QuoteStyle{QLatin1Char('"'), QLatin1Char('"')};
            return text.mid(1, int(text.size()) - 2).replace(QStringLiteral("\"\""), QStringLiteral("\""));
        }
        if (first == QLatin1Char('[') && last == QLatin1Char(']')) {
            if (styleOut)
                *styleOut = QuoteStyle{QLatin1Char('['), QLatin1Char(']')};
            return text.mid(1, int(text.size()) - 2).replace(QStringLiteral("]]"), QStringLiteral("]"));
        }
    }
    if (styleOut)
        *styleOut = QuoteStyle{QChar(), QChar()};
    return text;
}

QString formatWithStyle(const QString &name, QuoteStyle style) {
    if (style.open == QLatin1Char('`')) {
        QString esc = name;
        esc.replace(QStringLiteral("`"), QStringLiteral("``"));
        return QLatin1Char('`') + esc + QLatin1Char('`');
    }
    if (style.open == QLatin1Char('"')) {
        QString esc = name;
        esc.replace(QStringLiteral("\""), QStringLiteral("\"\""));
        return QLatin1Char('"') + esc + QLatin1Char('"');
    }
    if (style.open == QLatin1Char('[')) {
        QString esc = name;
        esc.replace(QStringLiteral("]"), QStringLiteral("]]"));
        return QLatin1Char('[') + esc + QLatin1Char(']');
    }
    return name;
}

bool isSqlIdentifierOrWord(sql::TokenKind kind) {
    return kind == sql::TokenKind::Word || kind == sql::TokenKind::Identifier;
}

int nextSignificantToken(const std::vector<sql::Token> &tokens, int startIdx) {
    const int n = static_cast<int>(tokens.size());
    for (int i = startIdx; i < n; ++i) {
        if (tokens[static_cast<std::size_t>(i)].kind != sql::TokenKind::Comment)
            return i;
    }
    return -1;
}

int prevSignificantToken(const std::vector<sql::Token> &tokens, int startIdx) {
    for (int i = startIdx; i >= 0; --i) {
        if (tokens[static_cast<std::size_t>(i)].kind != sql::TokenKind::Comment)
            return i;
    }
    return -1;
}

QString tokenSlice(const std::string &utf8, const sql::Token &tok) {
    return QString::fromUtf8(utf8.data() + tok.begin, static_cast<int>(tok.end - tok.begin));
}

bool isClauseStopKeyword(const QString &upper) {
    static const QSet<QString> kStops{
        QStringLiteral("ON"), QStringLiteral("WHERE"), QStringLiteral("JOIN"),
        QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("INNER"),
        QStringLiteral("OUTER"), QStringLiteral("FULL"), QStringLiteral("CROSS"),
        QStringLiteral("NATURAL"), QStringLiteral("SET"), QStringLiteral("GROUP"),
        QStringLiteral("ORDER"), QStringLiteral("HAVING"), QStringLiteral("LIMIT"),
        QStringLiteral("OFFSET"), QStringLiteral("FETCH"), QStringLiteral("UNION"),
        QStringLiteral("INTERSECT"), QStringLiteral("EXCEPT"), QStringLiteral("USING"),
        QStringLiteral("VALUES"), QStringLiteral("AS"), QStringLiteral("AND"),
        QStringLiteral("OR"), QStringLiteral("INTO"), QStringLiteral("SELECT"),
        QStringLiteral("FROM"), QStringLiteral("WHEN"), QStringLiteral("THEN"),
        QStringLiteral("ELSE"), QStringLiteral("END"), QStringLiteral("FOR"),
        QStringLiteral("WINDOW"), QStringLiteral("RETURNING")
    };
    return kStops.contains(upper);
}

bool isTableQualifierContextKeyword(const QString &upper) {
    static const QSet<QString> kKeywords{
        QStringLiteral("FROM"), QStringLiteral("JOIN"), QStringLiteral("INTO"),
        QStringLiteral("UPDATE"), QStringLiteral("TABLE"), QStringLiteral("VIEW"),
        QStringLiteral("TRIGGER"), QStringLiteral("PROCEDURE"), QStringLiteral("PROC"),
        QStringLiteral("FUNCTION"), QStringLiteral("EVENT"), QStringLiteral("ON"),
        QStringLiteral("REFERENCES"), QStringLiteral("SCHEMA"), QStringLiteral("DATABASE"),
        QStringLiteral("EXISTS"), QStringLiteral("DESCRIBE"), QStringLiteral("TRUNCATE"),
        QStringLiteral("RENAME"), QStringLiteral("ALTER"), QStringLiteral("DROP"),
        QStringLiteral("CREATE"), QStringLiteral("REPLACE")
    };
    return kKeywords.contains(upper);
}

// Collects table aliases declared in FROM / JOIN clauses so that a column qualifier like
// `SELECT old_db.id FROM users AS old_db` is NOT mistakenly rewritten.
bool statementDefinesConflictingAlias(const std::string &utf8,
                                      const std::vector<sql::Token> &tokens,
                                      const QString &oldNamespace,
                                      bool caseSensitive) {
    const int n = static_cast<int>(tokens.size());
    bool inFromList = false;
    for (int i = 0; i < n; ++i) {
        const auto &tok = tokens[static_cast<std::size_t>(i)];
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        if (tok.kind == sql::TokenKind::Symbol) {
            const QString sym = tokenSlice(utf8, tok);
            if (sym == QLatin1String(";") || sym == QLatin1String(")"))
                inFromList = false;
            continue;
        }
        if (tok.kind != sql::TokenKind::Word)
            continue;
        const QString upper = tokenSlice(utf8, tok).toUpper();
        if (upper == QLatin1String("FROM") || upper == QLatin1String("JOIN")) {
            inFromList = (upper == QLatin1String("FROM"));
            // Advance past table reference: [catalog.][schema.]table
            int t = nextSignificantToken(tokens, i + 1);
            if (t < 0 || !isSqlIdentifierOrWord(tokens[static_cast<std::size_t>(t)].kind))
                continue;
            while (true) {
                const int d = nextSignificantToken(tokens, t + 1);
                if (d >= 0 && tokens[static_cast<std::size_t>(d)].kind == sql::TokenKind::Symbol &&
                    tokenSlice(utf8, tokens[static_cast<std::size_t>(d)]) == QLatin1String(".")) {
                    const int rhs = nextSignificantToken(tokens, d + 1);
                    if (rhs >= 0 && isSqlIdentifierOrWord(tokens[static_cast<std::size_t>(rhs)].kind)) {
                        t = rhs;
                        continue;
                    }
                }
                break;
            }
            int maybeAs = nextSignificantToken(tokens, t + 1);
            if (maybeAs < 0)
                continue;
            const auto &tNext = tokens[static_cast<std::size_t>(maybeAs)];
            if (tNext.kind == sql::TokenKind::Word &&
                tokenSlice(utf8, tNext).toUpper() == QLatin1String("AS")) {
                const int aliasIdx = nextSignificantToken(tokens, maybeAs + 1);
                if (aliasIdx >= 0 && isSqlIdentifierOrWord(tokens[static_cast<std::size_t>(aliasIdx)].kind)) {
                    const QString alias = unquoteToken(tokenSlice(utf8, tokens[static_cast<std::size_t>(aliasIdx)]), nullptr);
                    if (matchNamespaceName(alias, oldNamespace, caseSensitive))
                        return true;
                }
            } else if (isSqlIdentifierOrWord(tNext.kind)) {
                const QString rawNext = tokenSlice(utf8, tNext);
                if (!isClauseStopKeyword(rawNext.toUpper())) {
                    const QString alias = unquoteToken(rawNext, nullptr);
                    if (matchNamespaceName(alias, oldNamespace, caseSensitive))
                        return true;
                }
            }
        } else if (inFromList && upper == QLatin1String("WHERE")) {
            inFromList = false;
        }
    }
    return false;
}

bool isObjectQualifierPosition(const std::string &utf8,
                               const std::vector<sql::Token> &tokens,
                               int tokIdx) {
    const int prevIdx = prevSignificantToken(tokens, tokIdx - 1);
    if (prevIdx < 0)
        return false;
    const auto &tPrev = tokens[static_cast<std::size_t>(prevIdx)];
    if (tPrev.kind == sql::TokenKind::Word) {
        return isTableQualifierContextKeyword(tokenSlice(utf8, tPrev).toUpper());
    }
    if (tPrev.kind == sql::TokenKind::Symbol) {
        const QString sym = tokenSlice(utf8, tPrev);
        if (sym == QLatin1String(".") || sym == QLatin1String(","))
            return true;
    }
    return false;
}

bool extractDollarQuotedBody(const QString &rawLiteral,
                             QString *delimOut,
                             QString *bodyOut) {
    if (rawLiteral.size() < 4 || rawLiteral.front() != QLatin1Char('$'))
        return false;
    const int secondDollar = rawLiteral.indexOf(QLatin1Char('$'), 1);
    if (secondDollar < 1)
        return false;
    const QString delim = rawLiteral.left(secondDollar + 1);
    for (int i = 1; i < secondDollar; ++i) {
        const QChar ch = rawLiteral.at(i);
        const bool ok = (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) ||
                        (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) ||
                        (ch >= QLatin1Char('0') && ch <= QLatin1Char('9') && i > 1) ||
                        ch == QLatin1Char('_');
        if (!ok)
            return false;
    }
    if (!rawLiteral.endsWith(delim) || rawLiteral.size() < delim.size() * 2)
        return false;
    if (delimOut)
        *delimOut = delim;
    if (bodyOut)
        *bodyOut = rawLiteral.mid(int(delim.size()), int(rawLiteral.size()) - int(delim.size()) * 2);
    return true;
}

// Rewrites PG nextval('old.seq'::regclass) / nextval('"old"."seq"') style literals.
bool rewriteRegclassLiteral(const QString &rawLiteral,
                            const QString &oldNamespace,
                            const QString &newNamespace,
                            bool caseSensitive,
                            QString *outLiteral) {
    if (rawLiteral.size() < 3 || rawLiteral.front() != QLatin1Char('\'') || rawLiteral.back() != QLatin1Char('\''))
        return false;
    const QString inner = rawLiteral.mid(1, int(rawLiteral.size()) - 2);
    const QString trimmed = inner.trimmed();
    if (trimmed.isEmpty())
        return false;

    const std::string innerUtf8 = inner.toStdString();
    const auto lexed = sql::lex(innerUtf8, sql::Dialect::PostgreSQL);
    int first = nextSignificantToken(lexed.tokens, 0);
    if (first < 0)
        return false;
    int dot = nextSignificantToken(lexed.tokens, first + 1);
    if (dot < 0)
        return false;
    int second = nextSignificantToken(lexed.tokens, dot + 1);
    if (second < 0)
        return false;
    if (nextSignificantToken(lexed.tokens, second + 1) >= 0)
        return false;

    const auto &tFirst = lexed.tokens[static_cast<std::size_t>(first)];
    const auto &tDot = lexed.tokens[static_cast<std::size_t>(dot)];
    const auto &tSecond = lexed.tokens[static_cast<std::size_t>(second)];
    if (!isSqlIdentifierOrWord(tFirst.kind) ||
        tDot.kind != sql::TokenKind::Symbol ||
        tokenSlice(innerUtf8, tDot) != QLatin1String(".") ||
        !isSqlIdentifierOrWord(tSecond.kind)) {
        return false;
    }

    QuoteStyle style;
    const QString schemaName = unquoteToken(tokenSlice(innerUtf8, tFirst), &style);
    if (!matchNamespaceName(schemaName, oldNamespace, caseSensitive))
        return false;

    const QString replacement = formatWithStyle(newNamespace, style);
    const QByteArray replUtf8 = replacement.toUtf8();
    std::string rebuilt;
    rebuilt.reserve(innerUtf8.size() + static_cast<std::size_t>(replUtf8.size()) + 4);
    rebuilt.append(innerUtf8.data(), tFirst.begin);
    rebuilt.append(replUtf8.constData(), static_cast<std::size_t>(replUtf8.size()));
    rebuilt.append(innerUtf8.data() + tFirst.end, innerUtf8.size() - tFirst.end);
    if (outLiteral)
        *outLiteral = QLatin1Char('\'') + QString::fromUtf8(rebuilt.data(), static_cast<int>(rebuilt.size())) + QLatin1Char('\'');
    return true;
}

} // namespace

} // namespace quesail::ns_rename_internal

namespace quesail {

QString rewriteNamespaceQualifierInSql(const QString &sql,
                                       DatabaseKind kind,
                                       const QString &oldNamespace,
                                       const QString &newNamespace,
                                       int *replacementCountOut) {
    if (replacementCountOut)
        *replacementCountOut = 0;
    const QString oldNs = oldNamespace.trimmed();
    const QString newNs = newNamespace.trimmed();
    if (sql.isEmpty() || oldNs.isEmpty() || newNs.isEmpty() || oldNs == newNs)
        return sql;

    const auto dialect = ns_rename_internal::lexicalDialectForRename(kind);
    const bool caseSensitive = ns_rename_internal::isCaseSensitiveIdent(kind);
    const bool isPg = ns_rename_internal::isPgFamily(kind);

    const std::string utf8 = sql.toStdString();
    const auto lexed = sql::lex(utf8, dialect);
    const auto &tokens = lexed.tokens;
    const int count = static_cast<int>(tokens.size());
    const bool hasAliasConflict =
        ns_rename_internal::statementDefinesConflictingAlias(utf8, tokens, oldNs, caseSensitive);

    struct Edit {
        std::size_t begin = 0;
        std::size_t end = 0;
        std::string replacement;
        int hits = 1;
    };
    std::vector<Edit> edits;

    for (int i = 0; i < count; ++i) {
        const auto &tok = tokens[static_cast<std::size_t>(i)];
        if (tok.kind == sql::TokenKind::Comment)
            continue;

        // Pattern 0 & 1: PG dollar-quoted body ($$...$$ / $tag$...$tag$) and regclass literals
        if (isPg && tok.kind == sql::TokenKind::String) {
            const QString rawLit = ns_rename_internal::tokenSlice(utf8, tok);
            QString delim;
            QString body;
            if (ns_rename_internal::extractDollarQuotedBody(rawLit, &delim, &body)) {
                int innerHits = 0;
                const QString rewrittenBody =
                    rewriteNamespaceQualifierInSql(body, kind, oldNs, newNs, &innerHits);
                if (innerHits > 0) {
                    const QByteArray repl = (delim + rewrittenBody + delim).toUtf8();
                    edits.push_back(Edit{tok.begin, tok.end,
                                         std::string(repl.constData(), static_cast<std::size_t>(repl.size())),
                                         innerHits});
                }
                continue;
            }

            const int prevIdx = ns_rename_internal::prevSignificantToken(tokens, i - 1);
            if (prevIdx >= 0) {
                const auto &tPrev = tokens[static_cast<std::size_t>(prevIdx)];
                if (tPrev.kind == sql::TokenKind::Symbol &&
                    ns_rename_internal::tokenSlice(utf8, tPrev) == QLatin1String("(")) {
                    const int fnIdx = ns_rename_internal::prevSignificantToken(tokens, prevIdx - 1);
                    if (fnIdx >= 0) {
                        const auto &tFn = tokens[static_cast<std::size_t>(fnIdx)];
                        const QString fnName = ns_rename_internal::tokenSlice(utf8, tFn).toLower();
                        if (fnName == QLatin1String("nextval") ||
                            fnName == QLatin1String("currval") ||
                            fnName == QLatin1String("setval")) {
                            QString rewritten;
                            if (ns_rename_internal::rewriteRegclassLiteral(
                                    rawLit, oldNs, newNs, caseSensitive, &rewritten)) {
                                const QByteArray repl = rewritten.toUtf8();
                                edits.push_back(Edit{tok.begin, tok.end,
                                                     std::string(repl.constData(), static_cast<std::size_t>(repl.size())), 1});
                                continue;
                            }
                        }
                    }
                }
            }
            // Check explicit ::regclass cast even outside nextval()
            const int next1 = ns_rename_internal::nextSignificantToken(tokens, i + 1);
            if (next1 >= 0) {
                const auto &tN1 = tokens[static_cast<std::size_t>(next1)];
                const QString n1 = ns_rename_internal::tokenSlice(utf8, tN1);
                bool hasRegclassCast = false;
                if (n1 == QLatin1String("::")) {
                    const int castType = ns_rename_internal::nextSignificantToken(tokens, next1 + 1);
                    if (castType >= 0 &&
                        ns_rename_internal::tokenSlice(utf8, tokens[static_cast<std::size_t>(castType)]).compare(
                            QLatin1String("regclass"), Qt::CaseInsensitive) == 0) {
                        hasRegclassCast = true;
                    }
                } else if (n1 == QLatin1String(":")) {
                    const int next2 = ns_rename_internal::nextSignificantToken(tokens, next1 + 1);
                    const int castType = next2 >= 0 ? ns_rename_internal::nextSignificantToken(tokens, next2 + 1) : -1;
                    if (next2 >= 0 && castType >= 0 &&
                        ns_rename_internal::tokenSlice(utf8, tokens[static_cast<std::size_t>(next2)]) == QLatin1String(":") &&
                        ns_rename_internal::tokenSlice(utf8, tokens[static_cast<std::size_t>(castType)]).compare(
                            QLatin1String("regclass"), Qt::CaseInsensitive) == 0) {
                        hasRegclassCast = true;
                    }
                }
                if (hasRegclassCast) {
                    QString rewritten;
                    if (ns_rename_internal::rewriteRegclassLiteral(
                            rawLit, oldNs, newNs, caseSensitive, &rewritten)) {
                        const QByteArray repl = rewritten.toUtf8();
                        edits.push_back(Edit{tok.begin, tok.end,
                                             std::string(repl.constData(), static_cast<std::size_t>(repl.size())), 1});
                    }
                }
            }
            continue;
        }

        // Pattern 2: <oldNamespace>.<ident>
        if (!ns_rename_internal::isSqlIdentifierOrWord(tok.kind))
            continue;

        // Skip if preceded by '.' unless this is a 3-part name catalog.<old>.<table>
        const int prevIdx = ns_rename_internal::prevSignificantToken(tokens, i - 1);
        if (prevIdx >= 0) {
            const auto &tPrev = tokens[static_cast<std::size_t>(prevIdx)];
            if (tPrev.kind == sql::TokenKind::Symbol &&
                ns_rename_internal::tokenSlice(utf8, tPrev) == QLatin1String(".")) {
                const int dotIdx = ns_rename_internal::nextSignificantToken(tokens, i + 1);
                const int objIdx = dotIdx >= 0 ? ns_rename_internal::nextSignificantToken(tokens, dotIdx + 1) : -1;
                const bool isThreePart = dotIdx >= 0 && objIdx >= 0 &&
                    tokens[static_cast<std::size_t>(dotIdx)].kind == sql::TokenKind::Symbol &&
                    ns_rename_internal::tokenSlice(utf8, tokens[static_cast<std::size_t>(dotIdx)]) == QLatin1String(".") &&
                    ns_rename_internal::isSqlIdentifierOrWord(tokens[static_cast<std::size_t>(objIdx)].kind);
                if (!isThreePart)
                    continue;
            }
        }

        const int dotIdx = ns_rename_internal::nextSignificantToken(tokens, i + 1);
        if (dotIdx < 0)
            continue;
        const auto &tDot = tokens[static_cast<std::size_t>(dotIdx)];
        if (tDot.kind != sql::TokenKind::Symbol ||
            ns_rename_internal::tokenSlice(utf8, tDot) != QLatin1String(".")) {
            continue;
        }

        const int rhsIdx = ns_rename_internal::nextSignificantToken(tokens, dotIdx + 1);
        if (rhsIdx < 0)
            continue;
        const auto &tRhs = tokens[static_cast<std::size_t>(rhsIdx)];
        const bool rhsIsStar = tRhs.kind == sql::TokenKind::Symbol &&
                               ns_rename_internal::tokenSlice(utf8, tRhs) == QLatin1String("*");
        if (!ns_rename_internal::isSqlIdentifierOrWord(tRhs.kind) && !rhsIsStar)
            continue;

        const QString rawName = ns_rename_internal::tokenSlice(utf8, tok);
        ns_rename_internal::QuoteStyle style;
        const QString unquoted = ns_rename_internal::unquoteToken(rawName, &style);
        if (!ns_rename_internal::matchNamespaceName(unquoted, oldNs, caseSensitive))
            continue;

        // If statement declares a table alias with the same name as oldNamespace,
        // only rewrite when in a clear object/table qualifier position (e.g. FROM/JOIN/UPDATE).
        if (hasAliasConflict && !ns_rename_internal::isObjectQualifierPosition(utf8, tokens, i))
            continue;

        QString formatted;
        if (style.open.isNull()) {
            const QByteArray newBytes = newNs.toUtf8();
            bool safeUnquoted = !newBytes.isEmpty();
            for (char c : newBytes) {
                if (!ns_rename_internal::isIdentChar(c)) {
                    safeUnquoted = false;
                    break;
                }
            }
            formatted = safeUnquoted ? newNs : ns_rename_internal::quoteIdent(newNs, kind);
        } else {
            formatted = ns_rename_internal::formatWithStyle(newNs, style);
        }

        const QByteArray replUtf8 = formatted.toUtf8();
        edits.push_back(Edit{tok.begin, tok.end,
                             std::string(replUtf8.constData(), static_cast<std::size_t>(replUtf8.size())), 1});
        i = dotIdx;
    }

    if (edits.empty())
        return sql;

    std::string out;
    out.reserve(utf8.size() + edits.size() * 8);
    std::size_t cursor = 0;
    int totalHits = 0;
    for (const auto &edit : edits) {
        if (edit.begin < cursor || edit.end > utf8.size())
            continue;
        out.append(utf8.data() + cursor, edit.begin - cursor);
        out.append(edit.replacement);
        cursor = edit.end;
        totalHits += edit.hits;
    }
    out.append(utf8.data() + cursor, utf8.size() - cursor);

    if (replacementCountOut)
        *replacementCountOut = totalHits;
    return QString::fromUtf8(out.data(), static_cast<int>(out.size()));
}

QString rewriteSqlServerCreateToAlter(const QString &ddl) {
    if (ddl.trimmed().isEmpty())
        return ddl;
    const std::string utf8 = ddl.toStdString();
    const auto lexed = sql::lex(utf8, sql::Dialect::SQLServer);
    const int first = ns_rename_internal::nextSignificantToken(lexed.tokens, 0);
    if (first < 0)
        return ddl;
    const auto &tFirst = lexed.tokens[static_cast<std::size_t>(first)];
    if (tFirst.kind != sql::TokenKind::Word)
        return ddl;
    const QString kw = ns_rename_internal::tokenSlice(utf8, tFirst).toUpper();
    if (kw != QLatin1String("CREATE"))
        return ddl;

    const int next = ns_rename_internal::nextSignificantToken(lexed.tokens, first + 1);
    if (next < 0 || lexed.tokens[static_cast<std::size_t>(next)].kind != sql::TokenKind::Word)
        return ddl;
    const QString nextKw = ns_rename_internal::tokenSlice(utf8, lexed.tokens[static_cast<std::size_t>(next)]).toUpper();
    if (nextKw == QLatin1String("OR")) {
        const int afterOr = ns_rename_internal::nextSignificantToken(lexed.tokens, next + 1);
        if (afterOr >= 0 &&
            ns_rename_internal::tokenSlice(utf8, lexed.tokens[static_cast<std::size_t>(afterOr)]).toUpper() == QLatin1String("ALTER")) {
            return ddl; // Already CREATE OR ALTER
        }
    }

    static const QSet<QString> kAlterable{
        QStringLiteral("VIEW"), QStringLiteral("PROCEDURE"), QStringLiteral("PROC"),
        QStringLiteral("FUNCTION"), QStringLiteral("TRIGGER")
    };
    if (!kAlterable.contains(nextKw))
        return ddl;

    std::string rebuilt;
    rebuilt.reserve(utf8.size() + 12);
    rebuilt.append(utf8.data(), tFirst.begin);
    rebuilt.append("CREATE OR ALTER");
    rebuilt.append(utf8.data() + tFirst.end, utf8.size() - tFirst.end);
    return QString::fromUtf8(rebuilt.data(), static_cast<int>(rebuilt.size()));
}

QString formatNamespaceRewriteDiff(const NamespaceQualifierRewrite &rw) {
    const QString header = trText("-- [%1] %2（重写 %3 处）")
                               .arg(rw.objectKind, rw.objectName)
                               .arg(rw.replacements);
    const QStringList oldLines = rw.beforeSql.split(QLatin1Char('\n'));
    const QStringList newLines = rw.afterSql.split(QLatin1Char('\n'));
    const int maxLines = std::max(int(oldLines.size()), int(newLines.size()));

    QVector<bool> changed(maxLines, false);
    bool anyChanged = false;
    for (int i = 0; i < maxLines; ++i) {
        const QString a = (i < int(oldLines.size())) ? oldLines[i] : QString();
        const QString b = (i < int(newLines.size())) ? newLines[i] : QString();
        if (a != b) {
            changed[i] = true;
            anyChanged = true;
        }
    }
    if (!anyChanged)
        return header + QLatin1Char('\n') + rw.afterSql;

    QStringList out;
    out.push_back(header);
    int lastEmitted = -2;
    for (int i = 0; i < maxLines; ++i) {
        bool inWindow = false;
        const int lo = std::max(0, i - 2);
        const int hi = std::min(maxLines - 1, i + 2);
        for (int j = lo; j <= hi; ++j) {
            if (changed[j]) {
                inWindow = true;
                break;
            }
        }
        if (!inWindow)
            continue;
        if (lastEmitted >= 0 && i > lastEmitted + 1)
            out.push_back(QStringLiteral("  ..."));
        const bool hasOld = (i < int(oldLines.size()));
        const bool hasNew = (i < int(newLines.size()));
        if (changed[i]) {
            if (hasOld)
                out.push_back(QStringLiteral("- ") + oldLines[i]);
            if (hasNew)
                out.push_back(QStringLiteral("+ ") + newLines[i]);
        } else if (hasOld) {
            out.push_back(QStringLiteral("  ") + oldLines[i]);
        }
        lastEmitted = i;
    }
    return out.join(QLatin1Char('\n'));
}

} // namespace quesail
