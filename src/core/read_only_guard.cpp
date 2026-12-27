// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/read_only_guard.hpp"

#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_context.hpp"

#include <QRegularExpression>
#include <QSet>

namespace quesail {
namespace {

sql::Dialect effectiveDialect(DatabaseKind driver, std::optional<sql::Dialect> overrideDialect) {
    if (overrideDialect.has_value())
        return *overrideDialect;
    return scriptDialect(driver);
}

int lineNumberAtOffset(const QByteArray &utf8, std::size_t byteOffset) {
    int line = 1;
    const std::size_t limit = byteOffset < static_cast<std::size_t>(utf8.size())
                                  ? byteOffset
                                  : static_cast<std::size_t>(utf8.size());
    for (std::size_t i = 0; i < limit; ++i) {
        if (utf8.at(int(i)) == '\n')
            ++line;
    }
    return line;
}

QString singleLineSnippet(const QString &text, int maxLen = 180) {
    static const QRegularExpression kWhitespace(QStringLiteral("\\s+"));
    QString compact = text.trimmed();
    compact.replace(kWhitespace, QStringLiteral(" "));
    if (compact.size() > maxLen)
        return compact.left(maxLen - 1) + QStringLiteral("…");
    return compact;
}

QString tokenText(const std::string_view src, const sql::Token &tok) {
    if (tok.begin >= src.size() || tok.end <= tok.begin || tok.end > src.size())
        return {};
    return QString::fromUtf8(src.data() + tok.begin, int(tok.end - tok.begin));
}

bool isSkippableTargetWord(const QString &upper) {
    static const QSet<QString> kSkip{
        QStringLiteral("OR"),           QStringLiteral("REPLACE"),   QStringLiteral("IF"),
        QStringLiteral("NOT"),          QStringLiteral("EXISTS"),    QStringLiteral("INTO"),
        QStringLiteral("FROM"),         QStringLiteral("ONLY"),      QStringLiteral("LOW_PRIORITY"),
        QStringLiteral("DELAYED"),      QStringLiteral("HIGH_PRIORITY"), QStringLiteral("IGNORE"),
        QStringLiteral("QUICK"),        QStringLiteral("TEMP"),      QStringLiteral("TEMPORARY"),
        QStringLiteral("GLOBAL"),       QStringLiteral("LOCAL"),     QStringLiteral("UNLOGGED"),
        QStringLiteral("UNIQUE"),       QStringLiteral("FULLTEXT"),  QStringLiteral("SPATIAL"),
        QStringLiteral("CONCURRENTLY"), QStringLiteral("ONLINE"),    QStringLiteral("OFFLINE"),
        QStringLiteral("PUBLIC"),       QStringLiteral("PRIVATE"),   QStringLiteral("FORCE"),
        QStringLiteral("EXTERNAL"),     QStringLiteral("INTERNAL"),  QStringLiteral("MATERIALIZED"),
        QStringLiteral("RECURSIVE"),    QStringLiteral("VIRTUAL"),   QStringLiteral("TABLE"),
        QStringLiteral("TABLES"),       QStringLiteral("VIEW"),      QStringLiteral("INDEX"),
        QStringLiteral("DATABASE"),     QStringLiteral("SCHEMA"),    QStringLiteral("SEQUENCE"),
        QStringLiteral("TRIGGER"),      QStringLiteral("FUNCTION"),  QStringLiteral("PROCEDURE"),
        QStringLiteral("PACKAGE"),      QStringLiteral("BODY"),      QStringLiteral("TYPE"),
        QStringLiteral("DOMAIN"),       QStringLiteral("EXTENSION"), QStringLiteral("ROLE"),
        QStringLiteral("USER"),         QStringLiteral("GROUP"),     QStringLiteral("TABLESPACE"),
        QStringLiteral("SYNONYM"),      QStringLiteral("EVENT"),     QStringLiteral("COLLECTION"),
        QStringLiteral("KEYSPACE"),     QStringLiteral("CATALOG"),   QStringLiteral("COLUMN"),
        QStringLiteral("PARTITION"),    QStringLiteral("POLICY"),    QStringLiteral("RULE"),
        QStringLiteral("PUBLICATION"),  QStringLiteral("SUBSCRIPTION"),
    };
    return kSkip.contains(upper);
}

QString extractTargetObject(const std::string_view src,
                            const std::vector<sql::Token> &tokens,
                            std::size_t startIdx) {
    for (std::size_t i = startIdx; i < tokens.size(); ++i) {
        const auto &tok = tokens[i];
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        if (tok.kind == sql::TokenKind::Word) {
            const QString raw = tokenText(src, tok);
            const QString upper = raw.toUpper();
            if (isSkippableTargetWord(upper))
                continue;
            QString target = raw;
            std::size_t j = i + 1;
            while (j < tokens.size()) {
                if (tokens[j].kind == sql::TokenKind::Comment) {
                    ++j;
                    continue;
                }
                if (tokens[j].kind == sql::TokenKind::Symbol && tokenText(src, tokens[j]) == QLatin1String(".")) {
                    target.append(QLatin1Char('.'));
                    ++j;
                    while (j < tokens.size() && tokens[j].kind == sql::TokenKind::Comment)
                        ++j;
                    if (j < tokens.size() &&
                        (tokens[j].kind == sql::TokenKind::Word || tokens[j].kind == sql::TokenKind::Identifier)) {
                        target.append(tokenText(src, tokens[j]));
                        ++j;
                        continue;
                    }
                }
                break;
            }
            return target;
        }
        if (tok.kind == sql::TokenKind::Identifier) {
            QString target = tokenText(src, tok);
            std::size_t j = i + 1;
            while (j < tokens.size()) {
                if (tokens[j].kind == sql::TokenKind::Comment) {
                    ++j;
                    continue;
                }
                if (tokens[j].kind == sql::TokenKind::Symbol && tokenText(src, tokens[j]) == QLatin1String(".")) {
                    target.append(QLatin1Char('.'));
                    ++j;
                    while (j < tokens.size() && tokens[j].kind == sql::TokenKind::Comment)
                        ++j;
                    if (j < tokens.size() &&
                        (tokens[j].kind == sql::TokenKind::Word || tokens[j].kind == sql::TokenKind::Identifier)) {
                        target.append(tokenText(src, tokens[j]));
                        ++j;
                        continue;
                    }
                }
                break;
            }
            return target;
        }
        if (tok.kind == sql::TokenKind::Symbol) {
            const QString sym = tokenText(src, tok);
            if (sym == QLatin1String("(") || sym == QLatin1String(";"))
                break;
        }
    }
    return {};
}

bool isDdlVerb(const QString &upper) {
    static const QSet<QString> kDdl{
        QStringLiteral("CREATE"), QStringLiteral("ALTER"),   QStringLiteral("DROP"),
        QStringLiteral("TRUNCATE"), QStringLiteral("RENAME"), QStringLiteral("COMMENT"),
        QStringLiteral("REINDEX"), QStringLiteral("CLUSTER"),
    };
    return kDdl.contains(upper);
}

bool isDmlVerb(const QString &upper) {
    static const QSet<QString> kDml{
        QStringLiteral("INSERT"),  QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
        QStringLiteral("MERGE"),   QStringLiteral("UPSERT"), QStringLiteral("REPLACE"),
        QStringLiteral("LOAD"),    QStringLiteral("IMPORT"), QStringLiteral("COPY"),
    };
    return kDml.contains(upper);
}

bool isCteWriteVerb(const QString &upper) {
    static const QSet<QString> kCteWrite{
        QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
        QStringLiteral("MERGE"),  QStringLiteral("REPLACE"),
    };
    return kCteWrite.contains(upper);
}

bool isDclOrAdminVerb(const QString &upper) {
    static const QSet<QString> kAdmin{
        QStringLiteral("GRANT"),   QStringLiteral("REVOKE"), QStringLiteral("CALL"),
        QStringLiteral("EXEC"),    QStringLiteral("EXECUTE"), QStringLiteral("ATTACH"),
        QStringLiteral("DETACH"),  QStringLiteral("VACUUM"), QStringLiteral("PURGE"),
        QStringLiteral("RESET"),   QStringLiteral("DISCARD"), QStringLiteral("LOCK"),
    };
    return kAdmin.contains(upper);
}

QString composeDdlVerb(const std::string_view src,
                       const std::vector<sql::Token> &tokens,
                       std::size_t firstIdx,
                       const QString &firstUpper) {
    static const QSet<QString> kObjTypes{
        QStringLiteral("TABLE"),     QStringLiteral("VIEW"),      QStringLiteral("INDEX"),
        QStringLiteral("DATABASE"),  QStringLiteral("SCHEMA"),    QStringLiteral("SEQUENCE"),
        QStringLiteral("TRIGGER"),   QStringLiteral("FUNCTION"),  QStringLiteral("PROCEDURE"),
        QStringLiteral("PACKAGE"),   QStringLiteral("TYPE"),      QStringLiteral("DOMAIN"),
        QStringLiteral("EXTENSION"), QStringLiteral("ROLE"),      QStringLiteral("USER"),
        QStringLiteral("TABLESPACE"), QStringLiteral("SYNONYM"),  QStringLiteral("EVENT"),
        QStringLiteral("COLLECTION"), QStringLiteral("KEYSPACE"),
    };
    for (std::size_t i = firstIdx + 1; i < tokens.size() && i <= firstIdx + 5; ++i) {
        if (tokens[i].kind == sql::TokenKind::Comment)
            continue;
        if (tokens[i].kind != sql::TokenKind::Word)
            break;
        const QString w = tokenText(src, tokens[i]).toUpper();
        if (kObjTypes.contains(w))
            return firstUpper + QLatin1Char(' ') + w;
        if (w == QLatin1String("OR") || w == QLatin1String("REPLACE") ||
            w == QLatin1String("TEMP") || w == QLatin1String("TEMPORARY") ||
            w == QLatin1String("GLOBAL") || w == QLatin1String("LOCAL") ||
            w == QLatin1String("UNIQUE") || w == QLatin1String("MATERIALIZED") ||
            w == QLatin1String("EXTERNAL") || w == QLatin1String("UNLOGGED"))
            continue;
        break;
    }
    return firstUpper;
}

} // namespace

QString readOnlyBlockCategoryLabel(ReadOnlyBlockCategory category) {
    switch (category) {
    case ReadOnlyBlockCategory::Ddl:
        return trText(QStringLiteral("DDL 结构变更"));
    case ReadOnlyBlockCategory::Dml:
        return trText(QStringLiteral("DML 数据写入"));
    case ReadOnlyBlockCategory::DclOrAdmin:
        return trText(QStringLiteral("管理写操作"));
    }
    return trText(QStringLiteral("写入操作"));
}

QVector<ReadOnlyBlockedStatement> inspectReadOnlyBlockedSql(
    DatabaseKind driver,
    const QString &sql,
    std::optional<sql::Dialect> lexicalDialect) {
    QVector<ReadOnlyBlockedStatement> blocked;
    if (isCommandDatabase(driver) || sql.trimmed().isEmpty())
        return blocked;

    const sql::Dialect baseDialect = effectiveDialect(driver, lexicalDialect);
    const QByteArray utf8 = sql.toUtf8();
    const std::string_view fullView(utf8.constData(), static_cast<std::size_t>(utf8.size()));

    std::vector<sql::StatementSpan> spans = sql::splitStatements(fullView, baseDialect);
    if (spans.empty()) {
        sql::StatementSpan single;
        single.begin = 0;
        single.end = fullView.size();
        single.compound = false;
        spans.push_back(single);
    }

    for (std::size_t si = 0; si < spans.size(); ++si) {
        const auto &span = spans[si];
        const sql::Dialect stmtDialect = sql::statementLexicalDialect(baseDialect, span);
        const std::string_view stmtView = sql::statementSource(fullView, span, baseDialect);
        if (stmtView.empty())
            continue;

        const auto lexed = sql::lex(stmtView, stmtDialect);
        std::size_t firstIdx = lexed.tokens.size();
        for (std::size_t i = 0; i < lexed.tokens.size(); ++i) {
            if (lexed.tokens[i].kind != sql::TokenKind::Comment) {
                firstIdx = i;
                break;
            }
        }
        if (firstIdx >= lexed.tokens.size())
            continue;

        const auto &firstTok = lexed.tokens[firstIdx];
        if (firstTok.kind != sql::TokenKind::Word)
            continue;

        const QString firstUpper = tokenText(stmtView, firstTok).toUpper();
        std::optional<ReadOnlyBlockCategory> category;
        QString verb;
        QString target;

        if (isDdlVerb(firstUpper)) {
            category = ReadOnlyBlockCategory::Ddl;
            verb = composeDdlVerb(stmtView, lexed.tokens, firstIdx, firstUpper);
            target = extractTargetObject(stmtView, lexed.tokens, firstIdx + 1);
        } else if (isDmlVerb(firstUpper)) {
            category = ReadOnlyBlockCategory::Dml;
            verb = firstUpper;
            target = extractTargetObject(stmtView, lexed.tokens, firstIdx + 1);
        } else if (isDclOrAdminVerb(firstUpper)) {
            category = ReadOnlyBlockCategory::DclOrAdmin;
            verb = firstUpper;
            target = extractTargetObject(stmtView, lexed.tokens, firstIdx + 1);
        } else if (firstUpper == QLatin1String("PRAGMA")) {
            bool hasEquals = false;
            for (std::size_t i = firstIdx + 1; i < lexed.tokens.size(); ++i) {
                if (lexed.tokens[i].kind == sql::TokenKind::Symbol &&
                    tokenText(stmtView, lexed.tokens[i]).contains(QLatin1Char('='))) {
                    hasEquals = true;
                    break;
                }
            }
            if (hasEquals) {
                category = ReadOnlyBlockCategory::DclOrAdmin;
                verb = QStringLiteral("PRAGMA");
                target = extractTargetObject(stmtView, lexed.tokens, firstIdx + 1);
            }
        } else if (firstUpper == QLatin1String("WITH")) {
            int depth = 0;
            for (std::size_t i = firstIdx + 1; i < lexed.tokens.size(); ++i) {
                const auto &tok = lexed.tokens[i];
                if (tok.kind == sql::TokenKind::Comment)
                    continue;
                if (tok.kind == sql::TokenKind::Symbol) {
                    const QString sym = tokenText(stmtView, tok);
                    if (sym == QLatin1String("("))
                        ++depth;
                    else if (sym == QLatin1String(")") && depth > 0)
                        --depth;
                    continue;
                }
                if (depth == 0 && tok.kind == sql::TokenKind::Word) {
                    const QString w = tokenText(stmtView, tok).toUpper();
                    if (isCteWriteVerb(w)) {
                        category = ReadOnlyBlockCategory::Dml;
                        verb = QStringLiteral("WITH … ") + w;
                        target = extractTargetObject(stmtView, lexed.tokens, i + 1);
                        break;
                    }
                    if (w == QLatin1String("SELECT") || w == QLatin1String("VALUES") || w == QLatin1String("TABLE"))
                        break;
                }
            }
        } else if (firstUpper == QLatin1String("SELECT")) {
            int depth = 0;
            for (std::size_t i = firstIdx + 1; i < lexed.tokens.size(); ++i) {
                const auto &tok = lexed.tokens[i];
                if (tok.kind == sql::TokenKind::Comment)
                    continue;
                if (tok.kind == sql::TokenKind::Symbol) {
                    const QString sym = tokenText(stmtView, tok);
                    if (sym == QLatin1String("("))
                        ++depth;
                    else if (sym == QLatin1String(")") && depth > 0)
                        --depth;
                    continue;
                }
                if (depth == 0 && tok.kind == sql::TokenKind::Word) {
                    const QString w = tokenText(stmtView, tok).toUpper();
                    if (w == QLatin1String("INTO")) {
                        std::size_t next = i + 1;
                        while (next < lexed.tokens.size() && lexed.tokens[next].kind == sql::TokenKind::Comment)
                            ++next;
                        if (next < lexed.tokens.size() && lexed.tokens[next].kind == sql::TokenKind::Word) {
                            const QString nw = tokenText(stmtView, lexed.tokens[next]).toUpper();
                            if (nw == QLatin1String("OUTFILE") || nw == QLatin1String("DUMPFILE")) {
                                category = ReadOnlyBlockCategory::DclOrAdmin;
                                verb = QStringLiteral("SELECT INTO ") + nw;
                                break;
                            }
                        }
                    }
                }
            }
        }

        if (!category.has_value())
            continue;

        // Advance start offset past leading comments/whitespace for accurate line number.
        const std::size_t stmtBaseOffset = (stmtView.data() >= fullView.data())
            ? static_cast<std::size_t>(stmtView.data() - fullView.data())
            : span.begin;
        const std::size_t stmtByteStart = stmtBaseOffset + firstTok.begin;

        ReadOnlyBlockedStatement entry;
        entry.statementIndex = int(si) + 1;
        entry.line = lineNumberAtOffset(utf8, stmtByteStart);
        entry.category = *category;
        entry.verb = verb;
        entry.target = target;
        entry.snippet = singleLineSnippet(QString::fromUtf8(stmtView.data(), int(stmtView.size())));
        blocked.push_back(entry);
    }

    return blocked;
}

} // namespace quesail
