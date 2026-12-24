// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dump_executor.hpp"

#include <QSet>
#include <QVector>

#include <algorithm>
#include <cctype>
#include <string_view>

namespace quesail {
namespace {

struct TokView {
    std::size_t begin = 0;
    std::size_t end = 0;
    sql::TokenKind kind = sql::TokenKind::Symbol;
    QString text;
    QString upper;
};

struct ByteEdit {
    std::size_t begin = 0;
    std::size_t end = 0;
    QByteArray replacement;
};

bool isIdentLike(sql::TokenKind kind) {
    return kind == sql::TokenKind::Word || kind == sql::TokenKind::Identifier;
}

QString unquoteIdentifier(const QString& raw) {
    const QString s = raw.trimmed();
    if (s.size() >= 2) {
        if (s.front() == QLatin1Char('"') && s.back() == QLatin1Char('"')) {
            QString inner = s.mid(1, s.size() - 2);
            inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return inner;
        }
        if (s.front() == QLatin1Char('`') && s.back() == QLatin1Char('`')) {
            QString inner = s.mid(1, s.size() - 2);
            inner.replace(QStringLiteral("``"), QStringLiteral("`"));
            return inner;
        }
        if (s.front() == QLatin1Char('[') && s.back() == QLatin1Char(']')) {
            QString inner = s.mid(1, s.size() - 2);
            inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return inner;
        }
    }
    return s;
}

QString unquoteSingleLiteral(const QString& raw) {
    if (raw.size() >= 2 && raw.front() == QLatin1Char('\'') && raw.back() == QLatin1Char('\'')) {
        QString inner = raw.mid(1, raw.size() - 2);
        inner.replace(QStringLiteral("''"), QStringLiteral("'"));
        return inner;
    }
    return {};
}

QString quoteSingleLiteral(const QString& value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QVector<TokView> collectNonCommentTokens(const QByteArray& bytes, const std::vector<sql::Token>& tokens) {
    QVector<TokView> out;
    out.reserve(int(tokens.size()));
    for (const auto& t : tokens) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        QString text = QString::fromUtf8(bytes.constData() + t.begin, int(t.end - t.begin));
        out.push_back(TokView{t.begin, t.end, t.kind, text, text.toUpper()});
    }
    return out;
}

bool isSafeObjectPositionKeyword(const QString& upper) {
    static const QSet<QString> kKeywords = {
        QStringLiteral("TABLE"), QStringLiteral("VIEW"), QStringLiteral("INDEX"),
        QStringLiteral("SEQUENCE"), QStringLiteral("TRIGGER"), QStringLiteral("FUNCTION"),
        QStringLiteral("PROCEDURE"), QStringLiteral("PACKAGE"), QStringLiteral("BODY"),
        QStringLiteral("TYPE"), QStringLiteral("DOMAIN"), QStringLiteral("RULE"),
        QStringLiteral("POLICY"), QStringLiteral("EXTENSION"), QStringLiteral("COLLATION"),
        QStringLiteral("SYNONYM"), QStringLiteral("EVENT"), QStringLiteral("JOB"),
        QStringLiteral("MATERIALIZED"), QStringLiteral("TEMPORARY"), QStringLiteral("TEMP"),
        QStringLiteral("UNLOGGED"), QStringLiteral("FOREIGN"), QStringLiteral("EXTERNAL"),
        QStringLiteral("INTO"), QStringLiteral("FROM"), QStringLiteral("JOIN"),
        QStringLiteral("UPDATE"), QStringLiteral("DELETE"), QStringLiteral("REFERENCES"),
        QStringLiteral("ON"), QStringLiteral("OF"), QStringLiteral("EXISTS"),
        QStringLiteral("ONLY"), QStringLiteral("CONCURRENTLY"), QStringLiteral("CLUSTER"),
        QStringLiteral("TRUNCATE"), QStringLiteral("COMMENT"), QStringLiteral("GRANT"),
        QStringLiteral("REVOKE"), QStringLiteral("OWNED"), QStringLiteral("FOR"),
        QStringLiteral("CALL"), QStringLiteral("EXEC"), QStringLiteral("EXECUTE"),
        QStringLiteral("INHERITS"), QStringLiteral("LIKE"), QStringLiteral("PARTITION"),
        QStringLiteral("SCHEMA"), QStringLiteral("DEFAULT"),
    };
    return kKeywords.contains(upper);
}

bool isObjectListStarter(const QString& upper) {
    static const QSet<QString> kStarters = {
        QStringLiteral("FROM"), QStringLiteral("JOIN"), QStringLiteral("TRUNCATE"),
        QStringLiteral("DROP"), QStringLiteral("TABLE"), QStringLiteral("VIEW"),
        QStringLiteral("INDEX"), QStringLiteral("SEQUENCE"),
    };
    return kStarters.contains(upper);
}

bool isObjectListTerminator(const QString& upper) {
    static const QSet<QString> kTerms = {
        QStringLiteral("WHERE"), QStringLiteral("SET"), QStringLiteral("VALUES"),
        QStringLiteral("SELECT"), QStringLiteral("GROUP"), QStringLiteral("ORDER"),
        QStringLiteral("HAVING"), QStringLiteral("LIMIT"), QStringLiteral("RETURNING"),
        QStringLiteral("AS"), QStringLiteral("UNION"), QStringLiteral("INTERSECT"),
        QStringLiteral("EXCEPT"), QStringLiteral("INTO"),
    };
    return kTerms.contains(upper);
}

bool matchesQualifier(const QString& identToken, const QString& target) {
    return unquoteIdentifier(identToken).compare(target, Qt::CaseInsensitive) == 0;
}

bool isNamespaceBindingStatement(const QVector<TokView>& toks, sql::Dialect dialect, const QString& target) {
    if (toks.isEmpty())
        return false;
    const QString& first = toks[0].upper;

    // USE <target>
    if (first == QLatin1String("USE") && toks.size() >= 2 && isIdentLike(toks[1].kind)) {
        if (matchesQualifier(toks[1].text, target))
            return true;
    }

    // CREATE DATABASE / CREATE SCHEMA / CREATE KEYSPACE [IF NOT EXISTS] <target> [AUTHORIZATION ...]
    if (first == QLatin1String("CREATE") && toks.size() >= 3 &&
        (toks[1].upper == QLatin1String("DATABASE") || toks[1].upper == QLatin1String("SCHEMA") ||
         toks[1].upper == QLatin1String("KEYSPACE"))) {
        int nameIdx = 2;
        if (nameIdx + 2 < toks.size() && toks[nameIdx].upper == QLatin1String("IF") &&
            toks[nameIdx + 1].upper == QLatin1String("NOT") &&
            toks[nameIdx + 2].upper == QLatin1String("EXISTS")) {
            nameIdx += 3;
        }
        if (nameIdx < toks.size() && isIdentLike(toks[nameIdx].kind) &&
            matchesQualifier(toks[nameIdx].text, target)) {
            bool hasInlineSubObjects = false;
            for (int k = nameIdx + 1; k < toks.size(); ++k) {
                const QString& kw = toks[k].upper;
                if (kw == QLatin1String("CREATE") || kw == QLatin1String("TABLE") ||
                    kw == QLatin1String("VIEW") || kw == QLatin1String("GRANT")) {
                    hasInlineSubObjects = true;
                    break;
                }
            }
            if (!hasInlineSubObjects)
                return true;
        }
    }

    // PostgreSQL SET [LOCAL|SESSION] search_path ...
    if (dialect == sql::Dialect::PostgreSQL) {
        if (first == QLatin1String("SET")) {
            int k = 1;
            if (k < toks.size() && (toks[k].upper == QLatin1String("LOCAL") || toks[k].upper == QLatin1String("SESSION")))
                ++k;
            if (k < toks.size() && unquoteIdentifier(toks[k].text).compare(QStringLiteral("search_path"), Qt::CaseInsensitive) == 0)
                return true;
        }
        // SELECT [pg_catalog.]set_config('search_path', ...)
        if (first == QLatin1String("SELECT")) {
            int fnIdx = 1;
            if (fnIdx + 2 < toks.size() && isIdentLike(toks[fnIdx].kind) &&
                toks[fnIdx + 1].kind == sql::TokenKind::Symbol && toks[fnIdx + 1].text == QLatin1String(".") &&
                toks[fnIdx].upper == QLatin1String("PG_CATALOG")) {
                fnIdx += 2;
            }
            if (fnIdx + 2 < toks.size() && toks[fnIdx].upper == QLatin1String("SET_CONFIG") &&
                toks[fnIdx + 1].text == QLatin1String("(") && toks[fnIdx + 2].kind == sql::TokenKind::String) {
                if (unquoteSingleLiteral(toks[fnIdx + 2].text).compare(QStringLiteral("search_path"), Qt::CaseInsensitive) == 0)
                    return true;
            }
        }
    }

    // ALTER SESSION SET CURRENT_SCHEMA = <target>
    if (first == QLatin1String("ALTER") && toks.size() >= 6 &&
        toks[1].upper == QLatin1String("SESSION") && toks[2].upper == QLatin1String("SET") &&
        toks[3].upper == QLatin1String("CURRENT_SCHEMA") && toks[4].text == QLatin1String("=") &&
        isIdentLike(toks[5].kind) && matchesQualifier(toks[5].text, target)) {
        return true;
    }

    // SET [CURRENT] SCHEMA [=] <target>
    if (first == QLatin1String("SET")) {
        int k = 1;
        if (k < toks.size() && toks[k].upper == QLatin1String("CURRENT"))
            ++k;
        if (k + 1 < toks.size() && toks[k].upper == QLatin1String("SCHEMA")) {
            ++k;
            if (k < toks.size() && toks[k].text == QLatin1String("="))
                ++k;
            if (k < toks.size() && (isIdentLike(toks[k].kind) || toks[k].kind == sql::TokenKind::String)) {
                const QString val = toks[k].kind == sql::TokenKind::String
                    ? unquoteSingleLiteral(toks[k].text)
                    : toks[k].text;
                if (matchesQualifier(val, target))
                    return true;
            }
        }
    }

    return false;
}

std::size_t eatHorizontalSpace(const QByteArray& bytes, std::size_t pos) {
    while (pos < std::size_t(bytes.size())) {
        const char ch = bytes[int(pos)];
        if (ch == ' ' || ch == '\t')
            ++pos;
        else
            break;
    }
    return pos;
}

bool stripRegclassSchemaPrefix(const QString& literalInner, const QString& target, QString* rewrittenInner) {
    const QString trimmed = literalInner.trimmed();
    if (trimmed.isEmpty())
        return false;
    int dotPos = -1;
    QString schemaPart;
    if (trimmed.startsWith(QLatin1Char('"'))) {
        int i = 1;
        while (i < trimmed.size()) {
            if (trimmed[i] == QLatin1Char('"')) {
                if (i + 1 < trimmed.size() && trimmed[i + 1] == QLatin1Char('"')) {
                    i += 2;
                    continue;
                }
                schemaPart = trimmed.left(i + 1);
                int j = i + 1;
                while (j < trimmed.size() && trimmed[j].isSpace())
                    ++j;
                if (j < trimmed.size() && trimmed[j] == QLatin1Char('.'))
                    dotPos = j;
                break;
            }
            ++i;
        }
    } else {
        const int idx = trimmed.indexOf(QLatin1Char('.'));
        if (idx > 0) {
            schemaPart = trimmed.left(idx).trimmed();
            dotPos = idx;
        }
    }
    if (dotPos < 0 || !matchesQualifier(schemaPart, target))
        return false;
    const QString rest = trimmed.mid(dotPos + 1).trimmed();
    if (rest.isEmpty())
        return false;
    if (rewrittenInner)
        *rewrittenInner = rest;
    return true;
}

void collectMysqlDefinerEdits(const QByteArray& bytes, const QVector<TokView>& toks, QVector<ByteEdit>& edits) {
    // Pattern: DEFINER = <user> @ <host> (only inside CREATE statements)
    if (toks.isEmpty() || toks[0].upper != QLatin1String("CREATE"))
        return;
    for (int i = 1; i + 4 < toks.size(); ++i) {
        if (toks[i].upper != QLatin1String("DEFINER"))
            continue;
        if (toks[i + 1].text != QLatin1String("="))
            continue;
        if (i + 3 < toks.size() && toks[i + 3].text == QLatin1String("@")) {
            const std::size_t endPos = eatHorizontalSpace(bytes, toks[i + 4].end);
            edits.push_back(ByteEdit{toks[i].begin, endPos, {}});
            break;
        }
        if (toks[i + 2].upper == QLatin1String("CURRENT_USER")) {
            int endIdx = i + 2;
            if (endIdx + 2 < toks.size() && toks[endIdx + 1].text == QLatin1String("(") &&
                toks[endIdx + 2].text == QLatin1String(")")) {
                endIdx += 2;
            }
            const std::size_t endPos = eatHorizontalSpace(bytes, toks[endIdx].end);
            edits.push_back(ByteEdit{toks[i].begin, endPos, {}});
            break;
        }
    }
}

void collectMysqlExecutableCommentDefinerEdits(const QByteArray& bytes,
                                               const std::vector<sql::Token>& allTokens,
                                               QVector<ByteEdit>& edits) {
    for (const auto& t : allTokens) {
        if (t.kind != sql::TokenKind::Comment)
            continue;
        const std::size_t len = t.end - t.begin;
        if (len < 6)
            continue;
        const QByteArray raw(bytes.constData() + t.begin, int(len));
        if (!raw.startsWith("/*!") || !raw.endsWith("*/"))
            continue;
        if (raw.toUpper().indexOf("DEFINER") < 0)
            continue;
        std::size_t prefixEnd = 3;
        while (prefixEnd < std::size_t(raw.size()) - 2 &&
               std::isdigit(static_cast<unsigned char>(raw[int(prefixEnd)]))) {
            ++prefixEnd;
        }
        const QByteArray prefix = raw.left(int(prefixEnd));
        const QByteArray inner = raw.mid(int(prefixEnd), int(raw.size()) - int(prefixEnd) - 2);
        const auto innerLex = sql::lex(std::string_view(inner.constData(), std::size_t(inner.size())),
                                       sql::Dialect::MySQL);
        const auto innerToks = collectNonCommentTokens(inner, innerLex.tokens);
        std::size_t cutBegin = 0;
        std::size_t cutEnd = 0;
        bool found = false;
        for (int i = 0; i + 2 < innerToks.size(); ++i) {
            if (innerToks[i].upper == QLatin1String("DEFINER") &&
                innerToks[i + 1].text == QLatin1String("=")) {
                if (i + 4 < innerToks.size() && innerToks[i + 3].text == QLatin1String("@")) {
                    cutBegin = innerToks[i].begin;
                    cutEnd = eatHorizontalSpace(inner, innerToks[i + 4].end);
                    found = true;
                    break;
                }
                if (innerToks[i + 2].upper == QLatin1String("CURRENT_USER")) {
                    int endIdx = i + 2;
                    if (endIdx + 2 < innerToks.size() && innerToks[endIdx + 1].text == QLatin1String("(") &&
                        innerToks[endIdx + 2].text == QLatin1String(")")) {
                        endIdx += 2;
                    }
                    cutBegin = innerToks[i].begin;
                    cutEnd = eatHorizontalSpace(inner, innerToks[endIdx].end);
                    found = true;
                    break;
                }
            }
        }
        if (!found)
            continue;
        const QByteArray cleanedInner = (inner.left(int(cutBegin)) + inner.mid(int(cutEnd))).trimmed();
        if (cleanedInner.isEmpty()) {
            const std::size_t endPos = eatHorizontalSpace(bytes, t.end);
            edits.push_back(ByteEdit{t.begin, endPos, {}});
        } else {
            const QByteArray replaced = prefix + ' ' + cleanedInner + " */";
            edits.push_back(ByteEdit{t.begin, t.end, replaced});
        }
    }
}

} // namespace

QByteArray rewriteDumpStatementOmitQualifier(
    const QByteArray& statement,
    sql::Dialect dialect,
    const QString& sourceQualifier,
    bool* dropStatement) {
    if (dropStatement)
        *dropStatement = false;
    const QString target = unquoteIdentifier(sourceQualifier).trimmed();
    if (statement.isEmpty() || target.isEmpty())
        return statement;

    const std::string_view source(statement.constData(), std::size_t(statement.size()));
    const auto lexed = sql::lex(source, dialect);
    const auto toks = collectNonCommentTokens(statement, lexed.tokens);

    if (isNamespaceBindingStatement(toks, dialect, target)) {
        if (dropStatement)
            *dropStatement = true;
        return {};
    }

    QVector<ByteEdit> edits;
    bool inObjectList = false;

    for (int i = 0; i < toks.size(); ++i) {
        const TokView& tok = toks[i];

        if (isObjectListStarter(tok.upper)) {
            inObjectList = true;
        } else if (isObjectListTerminator(tok.upper) ||
                   tok.text == QLatin1String("(") || tok.text == QLatin1String(";")) {
            inObjectList = false;
        }

        // Rule C: PostgreSQL nextval/currval/setval('<schema>.<seq>'[::regclass])
        if (dialect == sql::Dialect::PostgreSQL && i + 2 < toks.size() &&
            (tok.upper == QLatin1String("NEXTVAL") ||
             tok.upper == QLatin1String("CURRVAL") ||
             tok.upper == QLatin1String("SETVAL")) &&
            toks[i + 1].text == QLatin1String("(") &&
            toks[i + 2].kind == sql::TokenKind::String) {
            const QString inner = unquoteSingleLiteral(toks[i + 2].text);
            QString rewrittenInner;
            if (stripRegclassSchemaPrefix(inner, target, &rewrittenInner)) {
                edits.push_back(ByteEdit{
                    toks[i + 2].begin, toks[i + 2].end,
                    quoteSingleLiteral(rewrittenInner).toUtf8()});
            }
            continue;
        }

        // Rule B: Context-aware <qualifier>.<object> stripping
        if (i + 2 >= toks.size())
            continue;
        const TokView& dot = toks[i + 1];
        const TokView& next = toks[i + 2];
        if (!isIdentLike(tok.kind) ||
            dot.kind != sql::TokenKind::Symbol || dot.text != QLatin1String(".") ||
            !isIdentLike(next.kind)) {
            continue;
        }
        if (i > 0 && toks[i - 1].kind == sql::TokenKind::Symbol && toks[i - 1].text == QLatin1String("."))
            continue;
        if (!matchesQualifier(tok.text, target))
            continue;

        const bool afterObjKeyword = (i > 0 && isSafeObjectPositionKeyword(toks[i - 1].upper));
        const bool afterListComma = (i > 0 && toks[i - 1].text == QLatin1String(",") && inObjectList);
        const bool isThreePartRef = (i + 4 < toks.size() &&
                                     toks[i + 3].kind == sql::TokenKind::Symbol &&
                                     toks[i + 3].text == QLatin1String(".") &&
                                     isIdentLike(toks[i + 4].kind));
        const bool isQualifiedCall = (i + 3 < toks.size() && toks[i + 3].text == QLatin1String("("));

        if (!afterObjKeyword && !afterListComma && !isThreePartRef && !isQualifiedCall)
            continue;

        const std::size_t removeEnd = eatHorizontalSpace(statement, dot.end);
        edits.push_back(ByteEdit{tok.begin, removeEnd, {}});
    }

    if (dialect == sql::Dialect::MySQL) {
        collectMysqlDefinerEdits(statement, toks, edits);
        collectMysqlExecutableCommentDefinerEdits(statement, lexed.tokens, edits);
    }

    if (edits.isEmpty())
        return statement;

    std::sort(edits.begin(), edits.end(), [](const ByteEdit& a, const ByteEdit& b) {
        return a.begin < b.begin || (a.begin == b.begin && a.end < b.end);
    });

    QByteArray out;
    out.reserve(statement.size());
    std::size_t cursor = 0;
    for (const auto& edit : edits) {
        if (edit.begin < cursor || edit.end > std::size_t(statement.size()))
            continue;
        if (edit.begin > cursor)
            out.append(statement.constData() + cursor, int(edit.begin - cursor));
        if (!edit.replacement.isEmpty())
            out.append(edit.replacement);
        cursor = edit.end;
    }
    if (cursor < std::size_t(statement.size()))
        out.append(statement.constData() + cursor, int(std::size_t(statement.size()) - cursor));
    return out;
}

} // namespace quesail
