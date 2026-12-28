// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "namespace_rename_internal.hpp"

#include "quesail/sql.hpp"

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

    struct Edit {
        std::size_t begin = 0;
        std::size_t end = 0;
        std::string replacement;
    };
    std::vector<Edit> edits;

    for (int i = 0; i < count; ++i) {
        const auto &tok = tokens[static_cast<std::size_t>(i)];
        if (tok.kind == sql::TokenKind::Comment)
            continue;

        // Pattern 1: PG nextval('old.seq'::regclass) or nextval('"old"."seq"')
        if (isPg && tok.kind == sql::TokenKind::String) {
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
                            const QString rawLit = ns_rename_internal::tokenSlice(utf8, tok);
                            if (ns_rename_internal::rewriteRegclassLiteral(
                                    rawLit, oldNs, newNs, caseSensitive, &rewritten)) {
                                const QByteArray repl = rewritten.toUtf8();
                                edits.push_back(Edit{tok.begin, tok.end,
                                                     std::string(repl.constData(), static_cast<std::size_t>(repl.size()))});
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
                    const QString rawLit = ns_rename_internal::tokenSlice(utf8, tok);
                    if (ns_rename_internal::rewriteRegclassLiteral(
                            rawLit, oldNs, newNs, caseSensitive, &rewritten)) {
                        const QByteArray repl = rewritten.toUtf8();
                        edits.push_back(Edit{tok.begin, tok.end,
                                             std::string(repl.constData(), static_cast<std::size_t>(repl.size()))});
                    }
                }
            }
            continue;
        }

        // Pattern 2: <oldNamespace>.<ident>
        if (!ns_rename_internal::isSqlIdentifierOrWord(tok.kind))
            continue;

        // Skip if preceded by '.' (e.g. catalog.old_schema.tbl or tbl.col where tbl happens to match oldNs)
        const int prevIdx = ns_rename_internal::prevSignificantToken(tokens, i - 1);
        if (prevIdx >= 0) {
            const auto &tPrev = tokens[static_cast<std::size_t>(prevIdx)];
            if (tPrev.kind == sql::TokenKind::Symbol &&
                ns_rename_internal::tokenSlice(utf8, tPrev) == QLatin1String(".")) {
                // Allow catalog.<old>.<table> only when this is PG/SQL Server 3-part name:
                // check if followed by '.' and another ident AND preceded by ident '.'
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

        // Guard against replacing a bare word like "old." that is actually followed by nothing useful
        const QString rawName = ns_rename_internal::tokenSlice(utf8, tok);
        ns_rename_internal::QuoteStyle style;
        const QString unquoted = ns_rename_internal::unquoteToken(rawName, &style);
        if (!ns_rename_internal::matchNamespaceName(unquoted, oldNs, caseSensitive))
            continue;

        // Ensure unquoted replacement is safe (if newNs contains special chars, quote it with dialect default)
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
                             std::string(replUtf8.constData(), static_cast<std::size_t>(replUtf8.size()))});
        // Jump past dot so we don't re-examine it
        i = dotIdx;
    }

    if (edits.empty())
        return sql;

    std::string out;
    out.reserve(utf8.size() + edits.size() * 8);
    std::size_t cursor = 0;
    for (const auto &edit : edits) {
        if (edit.begin < cursor || edit.end > utf8.size())
            continue;
        out.append(utf8.data() + cursor, edit.begin - cursor);
        out.append(edit.replacement);
        cursor = edit.end;
    }
    out.append(utf8.data() + cursor, utf8.size() - cursor);

    if (replacementCountOut)
        *replacementCountOut = static_cast<int>(edits.size());
    return QString::fromUtf8(out.data(), static_cast<int>(out.size()));
}

} // namespace quesail
