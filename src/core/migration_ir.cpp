#include "quesail/migration_ir.hpp"
#include "quesail/i18n.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"

#include <QSet>
#include <algorithm>
#include <vector>

namespace quesail {
namespace {

using K = DatabaseKind;

bool isPostgresFamily(DatabaseKind kind) {
    return usesPostgresCompatibleSql(kind) || usesPostgresCatalogDdl(kind) || isDistributedPostgres(kind) ||
           kind == K::GaussDb || kind == K::OpenGauss || kind == K::MogDb ||
           kind == K::Vastbase || kind == K::GBase8c || kind == K::Kingbase || kind == K::UxDb;
}

bool isSqliteFamily(DatabaseKind kind) {
    return kind == K::SQLite || usesRemoteSqliteDialect(kind);
}

bool usesOracleStyleDdl(DatabaseKind kind) {
    return usesOracleSql(kind) || kind == K::Dameng || kind == K::YashanDb || kind == K::Db2;
}

bool usesPostgresStyleDdl(DatabaseKind kind) {
    return isPostgresFamily(kind) || kind == K::DuckDb;
}

QString unquoteIdentToken(const QString &raw) {
    QString t = raw.trimmed();
    if (t.size() >= 2) {
        if (t.startsWith(QLatin1Char('[')) && t.endsWith(QLatin1Char(']'))) {
            t = t.mid(1, t.size() - 2);
            t.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return t;
        }
        if (t.startsWith(QLatin1Char('"')) && t.endsWith(QLatin1Char('"'))) {
            t = t.mid(1, t.size() - 2);
            t.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return t;
        }
        if (t.startsWith(QLatin1Char('`')) && t.endsWith(QLatin1Char('`'))) {
            t = t.mid(1, t.size() - 2);
            t.replace(QStringLiteral("``"), QStringLiteral("`"));
            return t;
        }
    }
    return t;
}

QString withoutLeadingComments(const QString &text, DatabaseKind sourceKind) {
    const auto bytes = text.toUtf8();
    const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(sourceKind));
    for (const auto &token : lexed.tokens) {
        if (token.kind != sql::TokenKind::Comment)
            return QString::fromUtf8(bytes.constData() + token.begin, bytes.size() - token.begin);
    }
    return {};
}

void classifySqlServerBody(const QString &source, RoutineBodyIR &body) {
    const auto bytes = source.toUtf8();
    const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, sql::Dialect::SQLServer);
    QString previous;
    for (const auto &token : lexed.tokens) {
        if (token.kind == sql::TokenKind::Comment)
            continue;
        const auto spelling = QString::fromUtf8(bytes.constData() + token.begin, token.end - token.begin);
        const auto word = token.kind == sql::TokenKind::Word ? spelling.toUpper() : QString{};
        const auto identifier = token.kind == sql::TokenKind::Identifier
            ? unquoteIdentToken(spelling).toUpper() : word;
        if ((previous == QLatin1String("FROM") || previous == QLatin1String("JOIN") ||
             previous == QLatin1String("USING") || previous == QLatin1String("OUTPUT")) &&
            (identifier == QLatin1String("INSERTED") || identifier == QLatin1String("DELETED")))
            body.usesTransitionRows = true;
        if (previous == QLatin1String("FOR") && word == QLatin1String("JSON"))
            body.usesJsonRowSerialization = true;
        if ((previous == QLatin1String("BEGIN") && word == QLatin1String("TRY")) ||
            word == QLatin1String("THROW") || word == QLatin1String("RAISERROR"))
            body.usesExceptionHandling = true;
        if ((previous == QLatin1String("BEGIN") && (word == QLatin1String("TRAN") || word == QLatin1String("TRANSACTION"))) ||
            word == QLatin1String("COMMIT") || word == QLatin1String("ROLLBACK") || word == QLatin1String("XACT_ABORT"))
            body.usesTransactionControl = true;
        if (word == QLatin1String("SCOPE_IDENTITY") || word == QLatin1String("IDENT_CURRENT"))
            body.readsGeneratedIdentity = true;
        previous = word;
    }
}

std::pair<QString, QString> splitQualifiedNameParts(const QString &rawQualified) {
    const QString trimmed = rawQualified.trimmed();
    if (trimmed.isEmpty())
        return {};
    QStringList parts;
    QString current;
    bool inQuote = false;
    QChar quoteOpen;
    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed[i];
        if (inQuote) {
            current.append(ch);
            if ((quoteOpen == QLatin1Char('[') && ch == QLatin1Char(']')) ||
                (quoteOpen != QLatin1Char('[') && ch == quoteOpen)) {
                if (quoteOpen != QLatin1Char('[') && i + 1 < trimmed.size() && trimmed[i + 1] == quoteOpen)
                    current.append(trimmed[++i]);
                else
                    inQuote = false;
            }
            continue;
        }
        if (ch == QLatin1Char('"') || ch == QLatin1Char('`') || ch == QLatin1Char('[')) {
            inQuote = true;
            quoteOpen = ch;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char('.')) {
            const QString cleaned = unquoteIdentToken(current);
            if (!cleaned.isEmpty())
                parts.append(cleaned);
            current.clear();
            continue;
        }
        current.append(ch);
    }
    const QString cleanedLast = unquoteIdentToken(current);
    if (!cleanedLast.isEmpty())
        parts.append(cleanedLast);

    if (parts.isEmpty())
        return {};
    if (parts.size() == 1)
        return {{}, parts.first()};
    return {parts.at(parts.size() - 2), parts.last()};
}

QString formatQualifiedIdent(const QString &schema, const QString &name, DatabaseKind kind) {
    if (name.trimmed().isEmpty())
        return {};
    if (schema.trimmed().isEmpty() || isSqliteFamily(kind))
        return quoteIdentifier(name.trimmed(), kind);
    return quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') + quoteIdentifier(name.trimmed(), kind);
}

QString appendSuffixToQualifiedIdent(const QString &schema, const QString &name, const QString &suffix, DatabaseKind kind) {
    return formatQualifiedIdent(schema, name + suffix, kind);
}

bool hasBalancedOuterParens(const QString &s) {
    if (s.size() < 2 || !s.startsWith(QLatin1Char('(')) || !s.endsWith(QLatin1Char(')')))
        return false;
    bool inStr = false;
    int depth = 0;
    for (int i = 0; i < s.size(); ++i) {
        const QChar ch = s[i];
        if (inStr) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < s.size() && s[i + 1] == QLatin1Char('\''))
                    ++i;
                else
                    inStr = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
        } else if (ch == QLatin1Char('(')) {
            ++depth;
        } else if (ch == QLatin1Char(')')) {
            --depth;
            if (depth == 0)
                return i == s.size() - 1;
            if (depth < 0)
                return false;
        }
    }
    return false;
}

QString stripOuterBalancedParens(QString s) {
    s = s.trimmed();
    while (hasBalancedOuterParens(s))
        s = s.mid(1, s.size() - 2).trimmed();
    return s;
}

QStringList splitTopLevelCommas(const QString &body) {
    QStringList items;
    QString current;
    int depth = 0;
    bool inStr = false;
    QChar quoteOpen;
    bool inIdent = false;
    QChar identOpen;
    for (int i = 0; i < body.size(); ++i) {
        const QChar ch = body[i];
        if (inStr) {
            current.append(ch);
            if (ch == quoteOpen) {
                if (i + 1 < body.size() && body[i + 1] == quoteOpen)
                    current.append(body[++i]);
                else
                    inStr = false;
            }
            continue;
        }
        if (inIdent) {
            current.append(ch);
            if ((identOpen == QLatin1Char('[') && ch == QLatin1Char(']')) ||
                (identOpen != QLatin1Char('[') && ch == identOpen)) {
                inIdent = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
            quoteOpen = ch;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char('"') || ch == QLatin1Char('`') || ch == QLatin1Char('[')) {
            inIdent = true;
            identOpen = ch;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char('(')) {
            ++depth;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char(')')) {
            if (depth > 0)
                --depth;
            current.append(ch);
            continue;
        }
        if (ch == QLatin1Char(',') && depth == 0) {
            const QString t = current.trimmed();
            if (!t.isEmpty())
                items.append(t);
            current.clear();
            continue;
        }
        current.append(ch);
    }
    const QString t = current.trimmed();
    if (!t.isEmpty())
        items.append(t);
    return items;
}

QString extractParenSection(const QString &text, int openPos, int *closePosOut = nullptr) {
    if (openPos < 0 || openPos >= text.size() || text[openPos] != QLatin1Char('('))
        return {};
    int depth = 0;
    bool inStr = false;
    for (int i = openPos; i < text.size(); ++i) {
        const QChar ch = text[i];
        if (inStr) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < text.size() && text[i + 1] == QLatin1Char('\''))
                    ++i;
                else
                    inStr = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
        } else if (ch == QLatin1Char('(')) {
            ++depth;
        } else if (ch == QLatin1Char(')')) {
            --depth;
            if (depth == 0) {
                if (closePosOut)
                    *closePosOut = i;
                return text.mid(openPos + 1, i - openPos - 1);
            }
        }
    }
    return {};
}


struct ByteEdit {
    size_t begin = 0;
    size_t end = 0;
    QString replacement;
};

QString applyByteEdits(const QByteArray &bytes, std::vector<ByteEdit> edits) {
    if (edits.empty())
        return QString::fromUtf8(bytes);
    std::sort(edits.begin(), edits.end(), [](const ByteEdit &a, const ByteEdit &b) {
        if (a.begin != b.begin)
            return a.begin < b.begin;
        return a.end < b.end;
    });
    QByteArray out;
    out.reserve(bytes.size());
    size_t cursor = 0;
    for (const auto &e : edits) {
        if (e.begin < cursor || e.end < e.begin || e.end > size_t(bytes.size()))
            continue;
        out.append(bytes.constData() + cursor, int(e.begin - cursor));
        out.append(e.replacement.toUtf8());
        cursor = e.end;
    }
    if (cursor < size_t(bytes.size()))
        out.append(bytes.constData() + cursor, int(size_t(bytes.size()) - cursor));
    return QString::fromUtf8(out);
}

int utf16OffsetForByte(const QByteArray &bytes, size_t bytePos) {
    const size_t clamped = std::min(bytePos, size_t(bytes.size()));
    return QString::fromUtf8(bytes.constData(), int(clamped)).size();
}

struct LexView {
    QByteArray bytes;
    sql::Dialect dialect = sql::Dialect::PostgreSQL;
    std::vector<sql::Token> sig;

    LexView(const QString &text, DatabaseKind kind)
        : bytes(text.toUtf8()), dialect(scriptDialect(kind)) {
        const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, dialect);
        sig.reserve(lexed.tokens.size());
        for (const auto &t : lexed.tokens) {
            if (t.kind != sql::TokenKind::Comment)
                sig.push_back(t);
        }
    }

    size_t size() const { return sig.size(); }
    bool empty() const { return sig.empty(); }

    QString raw(size_t idx) const {
        if (idx >= sig.size())
            return {};
        const auto &t = sig[idx];
        return QString::fromUtf8(bytes.constData() + t.begin, int(t.end - t.begin));
    }

    QString upper(size_t idx) const { return raw(idx).toUpper(); }

    bool isWord(size_t idx, const char *kw) const {
        return idx < sig.size() && sig[idx].kind == sql::TokenKind::Word &&
               raw(idx).compare(QLatin1String(kw), Qt::CaseInsensitive) == 0;
    }

    bool isSymbol(size_t idx, const char *sym) const {
        return idx < sig.size() && sig[idx].kind == sql::TokenKind::Symbol &&
               raw(idx) == QLatin1String(sym);
    }

    bool isIdentLike(size_t idx) const {
        return idx < sig.size() &&
               (sig[idx].kind == sql::TokenKind::Word || sig[idx].kind == sql::TokenKind::Identifier);
    }

    QString identText(size_t idx) const { return unquoteIdentToken(raw(idx)); }

    QString sliceBytes(size_t begin, size_t end) const {
        const size_t sz = size_t(bytes.size());
        const size_t b = std::min(begin, sz);
        const size_t e = std::min(std::max(b, end), sz);
        return QString::fromUtf8(bytes.constData() + b, int(e - b));
    }

    QString sliceTokens(size_t startIdx, size_t endIdx) const {
        if (startIdx >= sig.size() || startIdx >= endIdx)
            return {};
        const size_t clampedEnd = std::min(endIdx, sig.size());
        return sliceBytes(sig[startIdx].begin, sig[clampedEnd - 1].end);
    }

    QString sliceFromToken(size_t startIdx) const {
        if (startIdx >= sig.size())
            return {};
        return sliceBytes(sig[startIdx].begin, size_t(bytes.size()));
    }

    size_t skipParen(size_t openIdx) const {
        if (!isSymbol(openIdx, "("))
            return openIdx;
        int depth = 0;
        for (size_t k = openIdx; k < sig.size(); ++k) {
            if (isSymbol(k, "("))
                ++depth;
            else if (isSymbol(k, ")")) {
                --depth;
                if (depth == 0)
                    return k;
            }
        }
        return sig.size();
    }

    bool readQualifiedName(size_t &idx, QString &schemaOut, QString &nameOut,
                           int maxParts = 4, size_t endLimit = SIZE_MAX) const {
        schemaOut.clear();
        nameOut.clear();
        const size_t limit = std::min(endLimit, sig.size());
        if (idx >= limit || !isIdentLike(idx))
            return false;
        QStringList parts;
        parts.append(identText(idx++));
        while (parts.size() < maxParts && idx + 1 < limit && isSymbol(idx, ".") && isIdentLike(idx + 1)) {
            parts.append(identText(idx + 1));
            idx += 2;
        }
        if (parts.isEmpty() || parts.last().isEmpty())
            return false;
        nameOut = parts.last();
        if (parts.size() >= 2)
            schemaOut = parts.at(parts.size() - 2);
        return true;
    }

    QString readSignedNumber(size_t &idx) const {
        if (idx >= sig.size())
            return {};
        if ((isSymbol(idx, "-") || isSymbol(idx, "+")) && idx + 1 < sig.size() &&
            sig[idx + 1].kind == sql::TokenKind::Number) {
            const QString num = (isSymbol(idx, "-") ? QStringLiteral("-") : QString{}) + raw(idx + 1);
            idx += 2;
            return num;
        }
        if (sig[idx].kind == sql::TokenKind::Number) {
            return raw(idx++);
        }
        return {};
    }

    QString unquoteStringToken(size_t idx) const {
        if (idx >= sig.size() || sig[idx].kind != sql::TokenKind::String)
            return {};
        QString s = raw(idx);
        if (s.size() >= 2 && (s[0] == QLatin1Char('N') || s[0] == QLatin1Char('n')) && s[1] == QLatin1Char('\''))
            s.remove(0, 1);
        if (s.size() >= 2 && s.startsWith(QLatin1Char('\'')) && s.endsWith(QLatin1Char('\'')))
            s = s.mid(1, s.size() - 2).replace(QStringLiteral("''"), QStringLiteral("'"));
        return s;
    }

    size_t skipTsqlPreambleStart() const {
        size_t i = 0;
        while (i < sig.size()) {
            if (isWord(i, "GO")) {
                ++i;
                if (isSymbol(i, ";"))
                    ++i;
                continue;
            }
            if (isWord(i, "SET") && i + 2 < sig.size() &&
                (isWord(i + 1, "ANSI_NULLS") || isWord(i + 1, "QUOTED_IDENTIFIER") || isWord(i + 1, "NOCOUNT")) &&
                (isWord(i + 2, "ON") || isWord(i + 2, "OFF"))) {
                i += 3;
                if (isSymbol(i, ";"))
                    ++i;
                continue;
            }
            break;
        }
        return i;
    }
};

std::unique_ptr<sql::compiler::Compilation> tryCompileStatement(DatabaseKind kind, const QString &sql) {
    const auto dialect = compilerDialectFor(kind);
    if (!dialect)
        return {};
    try {
        sql::compiler::LanguageOptions opts;
        if (const auto profile = compilerProfileFor(kind))
            opts.extension = profile->extension;
        return sql::compiler::compile(*dialect, sql.toStdString(), opts);
    } catch (...) {
        return {};
    }
}

void splitQualifiedFromAst(const sql::compiler::ASTContext &ast,
                           const sql::compiler::QualifiedName &qn,
                           QString &schemaOut,
                           QString &nameOut) {
    schemaOut.clear();
    nameOut.clear();
    if (qn.empty())
        return;
    nameOut = QString::fromStdString(ast.identifier(qn.back().identifier));
    if (qn.size() >= 2)
        schemaOut = QString::fromStdString(ast.identifier(qn[qn.size() - 2].identifier));
}

bool startsWithBeginOrDeclare(const QString &sql, DatabaseKind kind) {
    const LexView lv(sql, kind);
    return !lv.empty() && (lv.isWord(0, "BEGIN") || lv.isWord(0, "DECLARE"));
}

QString rewriteNewOldDotToColon(const QString &sql, DatabaseKind kind) {
    const LexView lv(sql, kind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 1 < lv.size(); ++i) {
        if ((lv.isWord(i, "NEW") || lv.isWord(i, "OLD")) && lv.isSymbol(i + 1, ".")) {
            if (i > 0 && lv.isSymbol(i - 1, ":"))
                continue;
            edits.push_back({lv.sig[i].begin, lv.sig[i].end,
                             QLatin1Char(':') + lv.upper(i)});
        }
    }
    return applyByteEdits(lv.bytes, std::move(edits));
}

QString rewriteColonNewOldToBare(const QString &sql, DatabaseKind kind) {
    const LexView lv(sql, kind);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 1 < lv.size(); ++i) {
        if (lv.isSymbol(i, ":") && (lv.isWord(i + 1, "NEW") || lv.isWord(i + 1, "OLD"))) {
            edits.push_back({lv.sig[i].begin, lv.sig[i + 1].end, lv.upper(i + 1)});
            ++i;
        }
    }
    return applyByteEdits(lv.bytes, std::move(edits));
}

QString normalizeBracketAndBacktickIdentsOutsideStrings(const QString &sql, DatabaseKind targetKind) {
    const QChar dstOpen = (targetKind == K::SQLServer) ? QLatin1Char('[')
                        : (isMySqlFamily(targetKind) ? QLatin1Char('`') : QLatin1Char('"'));
    const QChar dstClose = (targetKind == K::SQLServer) ? QLatin1Char(']')
                         : (isMySqlFamily(targetKind) ? QLatin1Char('`') : QLatin1Char('"'));

    QString out;
    out.reserve(sql.size() + 16);
    const int len = sql.size();
    for (int i = 0; i < len; ++i) {
        const QChar ch = sql[i];
        if (ch == QLatin1Char('\'')) {
            out.append(ch);
            ++i;
            while (i < len) {
                out.append(sql[i]);
                if (sql[i] == QLatin1Char('\'')) {
                    if (i + 1 < len && sql[i + 1] == QLatin1Char('\''))
                        out.append(sql[++i]);
                    else
                        break;
                }
                ++i;
            }
            continue;
        }
        if (ch == QLatin1Char('-') && i + 1 < len && sql[i + 1] == QLatin1Char('-')) {
            while (i < len && sql[i] != QLatin1Char('\n'))
                out.append(sql[i++]);
            if (i < len)
                out.append(sql[i]);
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < len && sql[i + 1] == QLatin1Char('*')) {
            out.append(QStringLiteral("/*"));
            i += 2;
            while (i < len) {
                if (sql[i] == QLatin1Char('*') && i + 1 < len && sql[i + 1] == QLatin1Char('/')) {
                    out.append(QStringLiteral("*/"));
                    ++i;
                    break;
                }
                out.append(sql[i++]);
            }
            continue;
        }
        if (ch == QLatin1Char('[')) {
            const int closeIdx = sql.indexOf(QLatin1Char(']'), i + 1);
            if (closeIdx > i + 1 && !sql.mid(i + 1, closeIdx - i - 1).contains(QLatin1Char('\n'))) {
                const QString ident = sql.mid(i + 1, closeIdx - i - 1);
                out.append(dstOpen);
                out.append(ident);
                out.append(dstClose);
                i = closeIdx;
                continue;
            }
        }
        if (ch == QLatin1Char('`')) {
            int j = i + 1;
            QString ident;
            while (j < len) {
                if (sql[j] == QLatin1Char('`')) {
                    if (j + 1 < len && sql[j + 1] == QLatin1Char('`')) {
                        ident.append(QLatin1Char('`'));
                        j += 2;
                        continue;
                    }
                    break;
                }
                ident.append(sql[j++]);
            }
            if (j < len) {
                out.append(dstOpen);
                out.append(ident);
                out.append(dstClose);
                i = j;
                continue;
            }
        }
        if (ch == QLatin1Char('"') && isMySqlFamily(targetKind)) {
            int j = i + 1;
            QString ident;
            while (j < len) {
                if (sql[j] == QLatin1Char('"')) {
                    if (j + 1 < len && sql[j + 1] == QLatin1Char('"')) {
                        ident.append(QLatin1Char('"'));
                        j += 2;
                        continue;
                    }
                    break;
                }
                ident.append(sql[j++]);
            }
            if (j < len) {
                out.append(dstOpen);
                out.append(ident);
                out.append(dstClose);
                i = j;
                continue;
            }
        }
        out.append(ch);
    }
    return out;
}

void addIrNote(QStringList &notes, const QString &note) {
    if (!note.trimmed().isEmpty() && !notes.contains(note))
        notes.append(note);
}

void escalateIrStatus(DdlConversionStatus &status, DdlConversionStatus next) {
    auto rank = [](DdlConversionStatus s) {
        switch (s) {
        case DdlConversionStatus::AutoSuccess: return 0;
        case DdlConversionStatus::Warning: return 1;
        case DdlConversionStatus::Degradable: return 2;
        case DdlConversionStatus::Skippable: return 3;
        case DdlConversionStatus::ManualRequired: return 4;
        case DdlConversionStatus::ManuallyEdited: return 5;
        }
        return 0;
    };
    if (rank(next) > rank(status))
        status = next;
}

QString stripSqlServerUnicodePrefix(const QString &expr) {
    QString out;
    out.reserve(expr.size());
    for (int i = 0; i < expr.size(); ++i) {
        const QChar ch = expr[i];
        if ((ch == QLatin1Char('N') || ch == QLatin1Char('n')) &&
            i + 1 < expr.size() && expr[i + 1] == QLatin1Char('\'') &&
            (i == 0 || !expr[i - 1].isLetterOrNumber())) {
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            out.append(ch);
            ++i;
            while (i < expr.size()) {
                out.append(expr[i]);
                if (expr[i] == QLatin1Char('\'')) {
                    if (i + 1 < expr.size() && expr[i + 1] == QLatin1Char('\''))
                        out.append(expr[++i]);
                    else
                        break;
                }
                ++i;
            }
            continue;
        }
        out.append(ch);
    }
    return out;
}

RoutineBodyIR lowerRoutineBody(QString text, DatabaseKind sourceKind) {
    RoutineBodyIR body;
    if (sourceKind == K::SQLServer) {
        classifySqlServerBody(text, body);
        text = stripSqlServerUnicodePrefix(text);
        const LexView lv(text, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i < lv.size(); ++i) {
            if (lv.isWord(i, "SET") && i + 2 < lv.size() && lv.isWord(i + 1, "NOCOUNT") &&
                (lv.isWord(i + 2, "ON") || lv.isWord(i + 2, "OFF"))) {
                size_t endByte = lv.sig[i + 2].end;
                if (i + 3 < lv.size() && lv.isSymbol(i + 3, ";"))
                    endByte = lv.sig[i + 3].end;
                edits.push_back({lv.sig[i].begin, endByte, {}});
                i += (i + 3 < lv.size() && lv.isSymbol(i + 3, ";")) ? 3 : 2;
                continue;
            }
            if (lv.isWord(i, "ISNULL") && i + 1 < lv.size() && lv.isSymbol(i + 1, "(")) {
                edits.push_back({lv.sig[i].begin, lv.sig[i + 1].end, QStringLiteral("COALESCE(")});
                ++i;
            }
        }
        text = applyByteEdits(lv.bytes, std::move(edits));
    }
    if (usesOracleStyleDdl(sourceKind)) {
        const LexView lv(text, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i + 1 < lv.size(); ++i) {
            if (lv.isWord(i, "NVL") && lv.isSymbol(i + 1, "(")) {
                edits.push_back({lv.sig[i].begin, lv.sig[i + 1].end, QStringLiteral("COALESCE(")});
                ++i;
            }
        }
        text = applyByteEdits(lv.bytes, std::move(edits));
    }
    if (isMySqlFamily(sourceKind)) {
        const LexView lv(text, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i + 1 < lv.size(); ++i) {
            if (lv.isWord(i, "IFNULL") && lv.isSymbol(i + 1, "(")) {
                edits.push_back({lv.sig[i].begin, lv.sig[i + 1].end, QStringLiteral("COALESCE(")});
                ++i;
            }
        }
        text = applyByteEdits(lv.bytes, std::move(edits));
    }
    body.sql = text.trimmed();
    if (sourceKind != K::SQLServer && !usesOracleStyleDdl(sourceKind) &&
        !usesPostgresStyleDdl(sourceKind) && !isMySqlFamily(sourceKind))
        return body;

    const LexView lv(body.sql, sourceKind);
    auto overlapsExisting = [&](int start, int length) {
        const int end = start + length;
        for (const auto &c : body.temporalCalls) {
            if (start < c.offset + c.length && end > c.offset)
                return true;
        }
        return false;
    };
    auto addSpanIf = [&](size_t byteBegin, size_t byteEnd, const DefaultExprIR &ir) {
        const int uStart = utf16OffsetForByte(lv.bytes, byteBegin);
        const int uEnd = utf16OffsetForByte(lv.bytes, byteEnd);
        const int uLen = uEnd - uStart;
        if (uLen > 0 && !overlapsExisting(uStart, uLen))
            body.temporalCalls.append({uStart, uLen, ir});
    };

    // Sequence expressions inside routine bodies (NEXT VALUE FOR / nextval('...') / qual.NEXTVAL)
    for (size_t i = 0; i < lv.size(); ++i) {
        if (lv.isWord(i, "NEXT") && i + 3 < lv.size() &&
            lv.isWord(i + 1, "VALUE") && lv.isWord(i + 2, "FOR")) {
            size_t k = i + 3;
            QString sch, seq;
            if (lv.readQualifiedName(k, sch, seq, 2)) {
                const QString rawExpr = lv.sliceBytes(lv.sig[i].begin, lv.sig[k - 1].end);
                const DefaultExprIR ir = parseDefaultExprToIr(rawExpr, sourceKind);
                if (ir.kind == DefaultExprKind::SequenceNextVal)
                    addSpanIf(lv.sig[i].begin, lv.sig[k - 1].end, ir);
                i = k - 1;
                continue;
            }
        }
        if (lv.isWord(i, "nextval") && i + 2 < lv.size() && lv.isSymbol(i + 1, "(")) {
            const size_t closeIdx = lv.skipParen(i + 1);
            if (closeIdx < lv.size()) {
                const QString rawExpr = lv.sliceBytes(lv.sig[i].begin, lv.sig[closeIdx].end);
                const DefaultExprIR ir = parseDefaultExprToIr(rawExpr, sourceKind);
                if (ir.kind == DefaultExprKind::SequenceNextVal)
                    addSpanIf(lv.sig[i].begin, lv.sig[closeIdx].end, ir);
                i = closeIdx;
                continue;
            }
        }
        if (i >= 2 && lv.isSymbol(i - 1, ".") && lv.isIdentLike(i - 2) &&
            (lv.isWord(i, "NEXTVAL") ||
             (lv.sig[i].kind == sql::TokenKind::Identifier &&
              lv.identText(i).compare(QLatin1String("NEXTVAL"), Qt::CaseInsensitive) == 0))) {
            size_t startIdx = i - 2;
            if (startIdx >= 2 && lv.isSymbol(startIdx - 1, ".") && lv.isIdentLike(startIdx - 2))
                startIdx -= 2;
            const QString rawExpr = lv.sliceBytes(lv.sig[startIdx].begin, lv.sig[i].end);
            const DefaultExprIR ir = parseDefaultExprToIr(rawExpr, sourceKind);
            if (ir.kind == DefaultExprKind::SequenceNextVal)
                addSpanIf(lv.sig[startIdx].begin, lv.sig[i].end, ir);
            continue;
        }
    }

    if (sourceKind == K::SQLServer || usesOracleStyleDdl(sourceKind) || isMySqlFamily(sourceKind)) {
        for (size_t i = 0; i < lv.size(); ++i) {
            if (sourceKind == K::SQLServer) {
                if ((lv.isWord(i, "GETDATE") || lv.isWord(i, "SYSDATETIME") ||
                     lv.isWord(i, "GETUTCDATE") || lv.isWord(i, "SYSUTCDATETIME")) &&
                    i + 2 < lv.size() && lv.isSymbol(i + 1, "(") && lv.isSymbol(i + 2, ")")) {
                    const QString rawExpr = lv.sliceBytes(lv.sig[i].begin, lv.sig[i + 2].end);
                    addSpanIf(lv.sig[i].begin, lv.sig[i + 2].end,
                              parseDefaultExprToIr(rawExpr, sourceKind));
                    i += 2;
                }
            } else if (isMySqlFamily(sourceKind)) {
                if ((lv.isWord(i, "NOW") || lv.isWord(i, "UTC_TIMESTAMP")) &&
                    i + 1 < lv.size() && lv.isSymbol(i + 1, "(")) {
                    const size_t closeIdx = lv.skipParen(i + 1);
                    if (closeIdx < lv.size() &&
                        (closeIdx == i + 2 || (closeIdx == i + 3 && lv.sig[i + 2].kind == sql::TokenKind::Number))) {
                        const QString rawExpr = lv.sliceBytes(lv.sig[i].begin, lv.sig[closeIdx].end);
                        DefaultExprIR timeIr = parseDefaultExprToIr(rawExpr, sourceKind);
                        if (lv.isWord(i, "UTC_TIMESTAMP"))
                            timeIr.kind = DefaultExprKind::CurrentUtcTimestamp;
                        addSpanIf(lv.sig[i].begin, lv.sig[closeIdx].end, timeIr);
                        i = closeIdx;
                    }
                }
            } else if (lv.isWord(i, "SYSDATE") || lv.isWord(i, "SYSTIMESTAMP")) {
                const QString rawExpr = lv.raw(i);
                addSpanIf(lv.sig[i].begin, lv.sig[i].end,
                          parseDefaultExprToIr(rawExpr, sourceKind));
            }
        }
    }

    std::sort(body.temporalCalls.begin(), body.temporalCalls.end(),
              [](const auto &a, const auto &b) { return a.offset < b.offset; });
    return body;
}

QString renderRoutineBody(const RoutineBodyIR &body, DatabaseKind targetKind) {
    QString sql = body.sql;
    for (auto it = body.temporalCalls.crbegin(); it != body.temporalCalls.crend(); ++it)
        sql.replace(it->offset, it->length, renderDefaultExprFromIr(it->expression, targetKind));
    return normalizeBracketAndBacktickIdentsOutsideStrings(sql, targetKind);
}

QString terminateDmsqlBlock(QString body) {
    const LexView lv(body, K::Dameng);
    if (!lv.empty()) {
        size_t endIdx = lv.size();
        if (lv.isSymbol(lv.size() - 1, ";") && lv.size() >= 2 && lv.isWord(lv.size() - 2, "END"))
            endIdx = lv.size() - 2;
        else if (lv.isWord(lv.size() - 1, "END"))
            endIdx = lv.size() - 1;
        if (endIdx < lv.size()) {
            QString beforeEnd = lv.sliceBytes(0, lv.sig[endIdx].begin).trimmed();
            if (endIdx > 0 && lv.isWord(endIdx - 1, "BEGIN"))
                beforeEnd += QStringLiteral("\n  NULL;");
            else if (!beforeEnd.endsWith(QLatin1Char(';')))
                beforeEnd += QLatin1Char(';');
            return beforeEnd + QStringLiteral("\nEND;");
        }
    }
    body = body.trimmed();
    if (!body.endsWith(QLatin1Char(';')))
        body += QLatin1Char(';');
    return body;
}

int countTriggerBodyStatements(const QString &bodySql, DatabaseKind sourceKind) {
    QString work = bodySql.trimmed();
    if (work.isEmpty())
        return 0;
    // Strip outer BEGIN ... END[;] wrapper so inner statements are counted individually.
    static const QRegularExpression outerBeginRx(
        QStringLiteral("^\\s*(?:DECLARE\\b[\\s\\S]*?\\b)?BEGIN\\b([\\s\\S]*)\\bEND\\s*;?\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = outerBeginRx.match(work); m.hasMatch())
        work = m.captured(1).trimmed();
    if (work.isEmpty())
        return 0;

    const std::string utf8 = work.toStdString();
    const auto spans = sql::splitStatements(utf8, scriptDialect(sourceKind));
    int count = 0;
    for (const auto &sp : spans) {
        const auto sv = sql::statementSource(utf8, sp, scriptDialect(sourceKind));
        const QString s = QString::fromUtf8(sv.data(), static_cast<int>(sv.size())).trimmed();
        if (!s.isEmpty() && !s.startsWith(QStringLiteral("--")))
            ++count;
    }
    return count > 0 ? count : 1;
}

QString rewriteMysqlSetRowAssignments(const QString &body, bool oracleColonPrefix) {
    const LexView lv(body, K::MySQL);
    std::vector<ByteEdit> edits;
    for (size_t i = 0; i + 4 < lv.size(); ++i) {
        if (lv.isWord(i, "SET") &&
            (lv.isWord(i + 1, "NEW") || lv.isWord(i + 1, "OLD")) &&
            lv.isSymbol(i + 2, ".") &&
            lv.isIdentLike(i + 3) &&
            lv.isSymbol(i + 4, "=")) {
            const QString prefix = oracleColonPrefix ? QStringLiteral(":") : QString();
            const QString replacement = prefix + lv.upper(i + 1) + QLatin1Char('.') +
                                        lv.raw(i + 3) + QStringLiteral(" :=");
            edits.push_back({lv.sig[i].begin, lv.sig[i + 4].end, replacement});
            i += 4;
        }
    }
    return applyByteEdits(lv.bytes, std::move(edits));
}

QString ensurePgTriggerFunctionBody(QString body, bool rowLevel, const QStringList &events) {
    body = body.trimmed();
    if (!QRegularExpression(QStringLiteral("^\\s*(?:BEGIN|DECLARE)\\b"), QRegularExpression::CaseInsensitiveOption)
             .match(body)
             .hasMatch()) {
        if (!body.endsWith(QLatin1Char(';')))
            body += QLatin1Char(';');
        body = QStringLiteral("BEGIN\n  %1\nEND;").arg(body);
    }
    body = terminateDmsqlBlock(body);

    const bool hasReturn = QRegularExpression(QStringLiteral("\\bRETURN\\b"), QRegularExpression::CaseInsensitiveOption)
                               .match(body)
                               .hasMatch();
    if (!hasReturn) {
        QString retStmt = QStringLiteral("RETURN NEW;");
        if (!rowLevel) {
            retStmt = QStringLiteral("RETURN NULL;");
        } else if (events.size() == 1 && events.first().compare(QLatin1String("DELETE"), Qt::CaseInsensitive) == 0) {
            retStmt = QStringLiteral("RETURN OLD;");
        }
        static const QRegularExpression endRx(
            QStringLiteral("(\\bEND\\s*;?\\s*)$"), QRegularExpression::CaseInsensitiveOption);
        body.replace(endRx, QStringLiteral("  %1\n\\1").arg(retStmt));
    }
    return body;
}

} // namespace

// ============================================================================
// 1. DefaultExprIR: Source (M) -> IR -> Target (N)
// ============================================================================
DefaultExprIR parseDefaultExprToIr(const QString &expr, DatabaseKind sourceKind) {
    DefaultExprIR ir;
    ir.rawSource = expr.trimmed();
    if (ir.rawSource.isEmpty())
        return ir;

    QString work = ir.rawSource;

    // Strip PostgreSQL explicit type casts on literals/sequences outside strings
    // (e.g. 'active'::character varying, nextval('s'::regclass)).
    if (isPostgresFamily(sourceKind) || work.contains(QStringLiteral("::"))) {
        const LexView lv(work, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i + 1 < lv.size(); ++i) {
            if (!lv.isSymbol(i, "::"))
                continue;
            if (!lv.isIdentLike(i + 1))
                continue;
            size_t k = i + 2;
            while (k < lv.size() && lv.isIdentLike(k) &&
                   (lv.isWord(k, "VARYING") || lv.isWord(k, "PRECISION") ||
                    lv.isWord(k, "ZONE") || lv.isWord(k, "WITH") ||
                    lv.isWord(k, "WITHOUT") || lv.isWord(k, "TIME"))) {
                ++k;
            }
            if (k < lv.size() && lv.isSymbol(k, "(")) {
                const size_t closeIdx = lv.skipParen(k);
                if (closeIdx < lv.size())
                    k = closeIdx + 1;
            }
            while (k + 1 < lv.size() && lv.isSymbol(k, "[") && lv.isSymbol(k + 1, "]"))
                k += 2;
            edits.push_back({lv.sig[i].begin, lv.sig[k - 1].end, {}});
            i = k - 1;
        }
        work = applyByteEdits(lv.bytes, std::move(edits));
    }
    work = stripOuterBalancedParens(work);

    const LexView lv(work, sourceKind);
    if (lv.empty()) {
        ir.kind = DefaultExprKind::RawExpression;
        ir.value = work;
        return ir;
    }

    // 1. Sequence NEXTVAL defaults across dialects
    if (lv.size() >= 4 && lv.isWord(0, "NEXT") && lv.isWord(1, "VALUE") && lv.isWord(2, "FOR")) {
        size_t k = 3;
        QString sch, seq;
        if (lv.readQualifiedName(k, sch, seq) && k == lv.size()) {
            ir.kind = DefaultExprKind::SequenceNextVal;
            ir.sequenceSchema = sch;
            ir.sequenceName = seq;
            return ir;
        }
    }

    if (lv.isWord(0, "nextval") && lv.size() >= 4 && lv.isSymbol(1, "(") &&
        lv.skipParen(1) == lv.size() - 1) {
        size_t innerStart = 2;
        size_t innerEnd = lv.size() - 1;
        while (innerStart + 1 < innerEnd && lv.isSymbol(innerStart, "(") &&
               lv.skipParen(innerStart) == innerEnd - 1) {
            ++innerStart;
            --innerEnd;
        }
        if (innerStart + 1 == innerEnd && lv.sig[innerStart].kind == sql::TokenKind::String) {
            const auto [sch, seq] = splitQualifiedNameParts(lv.unquoteStringToken(innerStart));
            if (!seq.isEmpty()) {
                ir.kind = DefaultExprKind::SequenceNextVal;
                ir.sequenceSchema = sch;
                ir.sequenceName = seq;
                return ir;
            }
        }
    }

    if (lv.size() >= 3 && lv.isSymbol(lv.size() - 2, ".") &&
        (lv.isWord(lv.size() - 1, "NEXTVAL") ||
         (lv.sig[lv.size() - 1].kind == sql::TokenKind::Identifier &&
          lv.identText(lv.size() - 1).compare(QLatin1String("NEXTVAL"), Qt::CaseInsensitive) == 0))) {
        size_t k = 0;
        QString sch, seq;
        if (lv.readQualifiedName(k, sch, seq, 4, lv.size() - 2) &&
            k == lv.size() - 2 && !seq.isEmpty()) {
            ir.kind = DefaultExprKind::SequenceNextVal;
            ir.sequenceSchema = sch;
            ir.sequenceName = seq;
            return ir;
        }
    }

    // Check compiler expression AST for normalized SQL functions/literals where useful
    if (const auto compiled = tryCompileStatement(sourceKind, QStringLiteral("SELECT ") + work)) {
        if (!compiled->statements.empty()) {
            const auto &q = compiled->statements.front();
            if (!q.projections.empty() && q.projections.front().expression != 0 &&
                q.projections.front().expression <= compiled->ast.size()) {
                const auto &e = compiled->ast.expression(q.projections.front().expression);
                if (e.kind == sql::compiler::ExprKind::Null ||
                    e.kind == sql::compiler::ExprKind::Boolean) {
                    ir.kind = DefaultExprKind::Literal;
                    ir.value = work;
                    return ir;
                }
            }
        }
    }

    // 2. UUID generation functions (scan tokens outside strings/quoted identifiers)
    for (size_t i = 0; i < lv.size(); ++i) {
        if (lv.sig[i].kind != sql::TokenKind::Word)
            continue;
        const QString w = lv.upper(i);
        if (w == QLatin1String("SYS_GUID") ||
            ((w == QLatin1String("NEWID") || w == QLatin1String("NEWSEQUENTIALID") ||
              w == QLatin1String("GEN_RANDOM_UUID") || w == QLatin1String("UUID") ||
              w == QLatin1String("UUID_GENERATE_V4")) &&
             i + 1 < lv.size() && lv.isSymbol(i + 1, "("))) {
            ir.kind = DefaultExprKind::Uuid;
            ir.value = work;
            return ir;
        }
    }

    // 3. Temporal keywords / functions (including optional precision e.g. NOW(6))
    const bool emptyZeroArgCall =
        (lv.size() == 3 && lv.sig[0].kind == sql::TokenKind::Word &&
         lv.isSymbol(1, "(") && lv.isSymbol(2, ")")) ||
        (lv.size() == 4 && lv.sig[0].kind == sql::TokenKind::Word &&
         lv.isSymbol(1, "(") && lv.sig[2].kind == sql::TokenKind::Number &&
         lv.isSymbol(3, ")"));
    const QString headWord = lv.sig[0].kind == sql::TokenKind::Word ? lv.upper(0) : QString{};
    if ((lv.size() == 1 || emptyZeroArgCall) &&
        (headWord == QLatin1String("GETUTCDATE") || headWord == QLatin1String("SYSUTCDATETIME") ||
         headWord == QLatin1String("UTC_TIMESTAMP"))) {
        ir.kind = DefaultExprKind::CurrentUtcTimestamp;
        return ir;
    }
    if ((lv.size() == 1 || emptyZeroArgCall) &&
        (headWord == QLatin1String("CURRENT_TIMESTAMP") || headWord == QLatin1String("NOW") ||
         headWord == QLatin1String("GETDATE") || headWord == QLatin1String("SYSDATETIME") ||
         headWord == QLatin1String("SYSDATETIMEOFFSET") || headWord == QLatin1String("SYSDATE") ||
         headWord == QLatin1String("SYSTIMESTAMP") || headWord == QLatin1String("LOCALTIMESTAMP"))) {
        ir.kind = DefaultExprKind::CurrentTimestamp;
        return ir;
    }
    if ((lv.size() == 1 || emptyZeroArgCall) &&
        (headWord == QLatin1String("CURRENT_DATE") || headWord == QLatin1String("CURDATE"))) {
        ir.kind = DefaultExprKind::CurrentDate;
        return ir;
    }
    if ((lv.size() == 1 || emptyZeroArgCall) &&
        (headWord == QLatin1String("CURRENT_TIME") || headWord == QLatin1String("CURTIME"))) {
        ir.kind = DefaultExprKind::CurrentTime;
        return ir;
    }

    // 4. Literals (numbers, MySQL b'0'/b'1' bit literals, booleans, NULL, quoted strings) or general expression
    if (sourceKind == K::SQLServer)
        work = stripSqlServerUnicodePrefix(work);

    if (work.compare(QLatin1String("b'0'"), Qt::CaseInsensitive) == 0) {
        ir.kind = DefaultExprKind::Literal;
        ir.value = QStringLiteral("0");
        return ir;
    }
    if (work.compare(QLatin1String("b'1'"), Qt::CaseInsensitive) == 0) {
        ir.kind = DefaultExprKind::Literal;
        ir.value = QStringLiteral("1");
        return ir;
    }

    const LexView litLv(work, sourceKind);
    bool isSimpleLiteral = false;
    if (litLv.size() == 1) {
        const auto k = litLv.sig[0].kind;
        if (k == sql::TokenKind::Number || k == sql::TokenKind::String ||
            litLv.isWord(0, "NULL") || litLv.isWord(0, "TRUE") || litLv.isWord(0, "FALSE")) {
            isSimpleLiteral = true;
        }
    } else if (litLv.size() == 2 && litLv.isSymbol(0, "-") &&
               litLv.sig[1].kind == sql::TokenKind::Number) {
        isSimpleLiteral = true;
    }

    if (isSimpleLiteral) {
        ir.kind = DefaultExprKind::Literal;
        ir.value = work;
    } else {
        ir.kind = DefaultExprKind::RawExpression;
        ir.value = work;
    }
    return ir;
}

QString renderDefaultExprFromIr(const DefaultExprIR &ir, DatabaseKind targetKind,
                                const QString &colName, QStringList *warnings) {
    switch (ir.kind) {
    case DefaultExprKind::Empty:
        return {};
    case DefaultExprKind::CurrentTimestamp:
        return QStringLiteral("CURRENT_TIMESTAMP");
    case DefaultExprKind::CurrentUtcTimestamp:
        if (isPostgresFamily(targetKind))
            return QStringLiteral("TIMEZONE('UTC', CURRENT_TIMESTAMP)");
        if (targetKind == K::Dameng || usesOracleSql(targetKind))
            return QStringLiteral("SYS_EXTRACT_UTC(SYSTIMESTAMP)");
        if (targetKind == K::SQLServer)
            return QStringLiteral("SYSUTCDATETIME()");
        if (isMySqlFamily(targetKind))
            return QStringLiteral("UTC_TIMESTAMP()");
        return QStringLiteral("CURRENT_TIMESTAMP");
    case DefaultExprKind::CurrentDate:
        return QStringLiteral("CURRENT_DATE");
    case DefaultExprKind::CurrentTime:
        return QStringLiteral("CURRENT_TIME");
    case DefaultExprKind::Uuid:
        if (isPostgresFamily(targetKind)) {
            if (warnings) {
                warnings->append(quesail::trText(QStringLiteral("字段 %1 的 UUID 默认值表达式「%2」已映射为 gen_random_uuid()，请核验目标列类型与长度"))
                                     .arg(colName, ir.rawSource));
            }
            return QStringLiteral("gen_random_uuid()");
        }
        if ((targetKind == K::Dameng || usesOracleSql(targetKind)) &&
            ir.rawSource.contains(QStringLiteral("SYS_GUID"), Qt::CaseInsensitive)) {
            return QStringLiteral("SYS_GUID()");
        }
        if (warnings) {
            warnings->append(quesail::trText(QStringLiteral("字段 %1 的默认值表达式「%2」依赖源库函数，已在目标 DDL 中省略"))
                                 .arg(colName, ir.rawSource));
        }
        return {};
    case DefaultExprKind::SequenceNextVal: {
        const QString qSeq = formatQualifiedIdent(ir.sequenceSchema, ir.sequenceName, targetKind);
        if (qSeq.isEmpty())
            return {};
        if (ir.sequenceName.startsWith(QLatin1String("ISEQ$$_"), Qt::CaseInsensitive) && warnings) {
            warnings->append(quesail::trText(QStringLiteral("字段 %1 引用源库系统自增序列「%2」，建议改用目标库 IDENTITY / AUTO_INCREMENT 属性"))
                                 .arg(colName, ir.sequenceName));
        }
        if (usesOracleStyleDdl(targetKind))
            return qSeq + QStringLiteral(".NEXTVAL");
        if (usesPostgresStyleDdl(targetKind)) {
            QString lit = qSeq;
            lit.replace(QLatin1Char('\''), QStringLiteral("''"));
            return QStringLiteral("nextval('%1')").arg(lit);
        }
        if (targetKind == K::SQLServer)
            return QStringLiteral("NEXT VALUE FOR ") + qSeq;
        if (warnings) {
            warnings->append(quesail::trText(QStringLiteral("字段 %1 的默认值表达式「%2」依赖序列函数，目标库不支持并在 DDL 中省略"))
                                 .arg(colName, ir.rawSource));
        }
        return {};
    }
    case DefaultExprKind::Literal:
        return ir.value;
    case DefaultExprKind::RawExpression:
        return normalizeBracketAndBacktickIdentsOutsideStrings(ir.value, targetKind);
    }
    return ir.value;
}

// ============================================================================
// 2. SequenceSpecIR: Source (M) -> IR -> Target (N)
// ============================================================================
SequenceSpecIR parseSequenceDdlToIr(const QString &ddl, DatabaseKind sourceKind) {
    SequenceSpecIR spec;
    spec.sourceKind = sourceKind;
    const QString trimmed = ddl.trimmed();
    if (trimmed.isEmpty())
        return spec;

    const LexView lv(trimmed, sourceKind);
    size_t i = 0;
    if (lv.isWord(i, "CREATE")) {
        ++i;
        if (lv.isWord(i, "OR") && lv.isWord(i + 1, "REPLACE"))
            i += 2;
    } else if (lv.isWord(i, "ALTER")) {
        ++i;
    } else {
        return spec;
    }
    if (!lv.isWord(i, "SEQUENCE"))
        return spec;
    ++i;
    if (lv.isWord(i, "IF") && lv.isWord(i + 1, "NOT") && lv.isWord(i + 2, "EXISTS"))
        i += 3;

    if (!lv.readQualifiedName(i, spec.schema, spec.name) || spec.name.isEmpty())
        return spec;
    spec.parsed = true;

    // Try SQL compiler DDL AST first for sequence name & options when available
    if (const auto compiled = tryCompileStatement(sourceKind, trimmed)) {
        if (!compiled->statements.empty() && compiled->statements.front().ddl &&
            compiled->statements.front().ddl->object == sql::compiler::ObjectKind::Sequence) {
            const auto &ddlAst = *compiled->statements.front().ddl;
            if (!ddlAst.name.empty())
                splitQualifiedFromAst(compiled->ast, ddlAst.name, spec.schema, spec.name);
            if (!ddlAst.postgresSequenceType.empty())
                spec.dataType = QString::fromStdString(ddlAst.postgresSequenceType).simplified().toUpper();
            for (const auto &[optKind, exprId] : ddlAst.sequenceOptions) {
                QString valStr;
                if (exprId > 0 && exprId <= compiled->ast.size()) {
                    const auto sv = compiled->source.slice(compiled->ast.expression(exprId).range);
                    if (!sv.empty())
                        valStr = QString::fromUtf8(sv.data(), int(sv.size())).trimmed();
                }
                using SOK = sql::compiler::SequenceOptionKind;
                switch (optKind) {
                case SOK::Start:
                case SOK::Restart:
                    if (!valStr.isEmpty())
                        spec.startWith = valStr;
                    break;
                case SOK::Increment:
                    if (!valStr.isEmpty())
                        spec.incrementBy = valStr;
                    break;
                case SOK::Minimum:
                    if (!valStr.isEmpty()) {
                        spec.minValue = valStr;
                        spec.noMinValue = false;
                    }
                    break;
                case SOK::NoMinimum:
                    spec.noMinValue = true;
                    break;
                case SOK::Maximum:
                    if (!valStr.isEmpty()) {
                        spec.maxValue = valStr;
                        spec.noMaxValue = false;
                    }
                    break;
                case SOK::NoMaximum:
                    spec.noMaxValue = true;
                    break;
                case SOK::Cache:
                    if (!valStr.isEmpty()) {
                        spec.cacheSize = valStr;
                        spec.noCache = false;
                    }
                    break;
                case SOK::NoCache:
                    spec.noCache = true;
                    break;
                case SOK::Cycle:
                    spec.cycle = true;
                    break;
                case SOK::NoCycle:
                    spec.cycle = false;
                    break;
                case SOK::Order:
                    spec.ordered = true;
                    break;
                case SOK::NoOrder:
                    spec.ordered = false;
                    break;
                }
            }
        }
    }

    // Complete sequence attributes from token stream (cross-dialect keywords like TINYINT, NOCACHE, NOCYCLE, NOORDER)
    while (i < lv.size()) {
        if (lv.isSymbol(i, ";")) {
            ++i;
            continue;
        }
        if (lv.isWord(i, "AS") && i + 1 < lv.size()) {
            const QString ty = lv.upper(i + 1);
            if (ty == QLatin1String("BIGINT") || ty == QLatin1String("INTEGER") ||
                ty == QLatin1String("INT") || ty == QLatin1String("SMALLINT") ||
                ty == QLatin1String("TINYINT") || ty == QLatin1String("NUMBER") ||
                ty == QLatin1String("NUMERIC") || ty == QLatin1String("DECIMAL")) {
                size_t k = i + 2;
                if (k < lv.size() && lv.isSymbol(k, "(")) {
                    const size_t closeIdx = lv.skipParen(k);
                    if (closeIdx < lv.size())
                        k = closeIdx + 1;
                }
                if (spec.dataType.isEmpty())
                    spec.dataType = lv.sliceTokens(i + 1, k).simplified().toUpper();
                i = k;
                continue;
            }
        }
        if ((lv.isWord(i, "START") || lv.isWord(i, "RESTART")) &&
            i + 1 < lv.size() && lv.isWord(i + 1, "WITH")) {
            size_t k = i + 2;
            const QString num = lv.readSignedNumber(k);
            if (!num.isEmpty() && !spec.startWith)
                spec.startWith = num;
            i = k;
            continue;
        }
        if (lv.isWord(i, "INCREMENT") && i + 1 < lv.size() && lv.isWord(i + 1, "BY")) {
            size_t k = i + 2;
            const QString num = lv.readSignedNumber(k);
            if (!num.isEmpty() && !spec.incrementBy)
                spec.incrementBy = num;
            i = k;
            continue;
        }
        if (lv.isWord(i, "NOMINVALUE") || (lv.isWord(i, "NO") && lv.isWord(i + 1, "MINVALUE"))) {
            spec.noMinValue = true;
            i += lv.isWord(i, "NO") ? 2 : 1;
            continue;
        }
        if (lv.isWord(i, "MINVALUE")) {
            size_t k = i + 1;
            const QString num = lv.readSignedNumber(k);
            if (!num.isEmpty() && !spec.noMinValue)
                spec.minValue = num;
            i = k;
            continue;
        }
        if (lv.isWord(i, "NOMAXVALUE") || (lv.isWord(i, "NO") && lv.isWord(i + 1, "MAXVALUE"))) {
            spec.noMaxValue = true;
            i += lv.isWord(i, "NO") ? 2 : 1;
            continue;
        }
        if (lv.isWord(i, "MAXVALUE")) {
            size_t k = i + 1;
            const QString num = lv.readSignedNumber(k);
            if (!num.isEmpty() && !spec.noMaxValue)
                spec.maxValue = num;
            i = k;
            continue;
        }
        if (lv.isWord(i, "NOCACHE") || (lv.isWord(i, "NO") && lv.isWord(i + 1, "CACHE"))) {
            spec.noCache = true;
            i += lv.isWord(i, "NO") ? 2 : 1;
            continue;
        }
        if (lv.isWord(i, "CACHE")) {
            size_t k = i + 1;
            if (k < lv.size() && lv.sig[k].kind == sql::TokenKind::Number && !spec.noCache) {
                spec.cacheSize = lv.raw(k);
                ++k;
            }
            i = k;
            continue;
        }
        if (lv.isWord(i, "NOCYCLE") || (lv.isWord(i, "NO") && lv.isWord(i + 1, "CYCLE"))) {
            spec.cycle = false;
            i += lv.isWord(i, "NO") ? 2 : 1;
            continue;
        }
        if (lv.isWord(i, "CYCLE")) {
            spec.cycle = true;
            ++i;
            continue;
        }
        if (lv.isWord(i, "NOORDER") || (lv.isWord(i, "NO") && lv.isWord(i + 1, "ORDER"))) {
            spec.ordered = false;
            i += lv.isWord(i, "NO") ? 2 : 1;
            continue;
        }
        if (lv.isWord(i, "ORDER")) {
            spec.ordered = true;
            ++i;
            continue;
        }
        ++i;
    }

    return spec;
}

QString renderSequenceIr(const SequenceSpecIR &spec, DatabaseKind targetKind,
                         QStringList &notes, DdlConversionStatus &status) {
    if (!spec.parsed || spec.name.trimmed().isEmpty())
        return {};

    const QString qName = formatQualifiedIdent(spec.schema, spec.name, targetKind);
    QStringList parts;
    parts << QStringLiteral("CREATE SEQUENCE ") + qName;

    if (usesOracleStyleDdl(targetKind)) {
        if (spec.incrementBy)
            parts << QStringLiteral("  INCREMENT BY ") + *spec.incrementBy;
        if (spec.startWith)
            parts << QStringLiteral("  START WITH ") + *spec.startWith;
        if (spec.minValue)
            parts << QStringLiteral("  MINVALUE ") + *spec.minValue;
        else if (spec.noMinValue)
            parts << QStringLiteral("  NOMINVALUE");
        if (spec.maxValue)
            parts << QStringLiteral("  MAXVALUE ") + *spec.maxValue;
        else if (spec.noMaxValue)
            parts << QStringLiteral("  NOMAXVALUE");
        if (spec.cacheSize && spec.cacheSize->toLongLong() >= 2)
            parts << QStringLiteral("  CACHE ") + *spec.cacheSize;
        else if (spec.noCache || (spec.cacheSize && spec.cacheSize->toLongLong() < 2))
            parts << QStringLiteral("  NOCACHE");
        parts << (spec.cycle ? QStringLiteral("  CYCLE") : QStringLiteral("  NOCYCLE"));
        if (spec.ordered.has_value())
            parts << (*spec.ordered ? QStringLiteral("  ORDER") : QStringLiteral("  NOORDER"));

        if (spec.sourceKind != targetKind && !spec.dataType.isEmpty()) {
            const QString upperDt = spec.dataType.trimmed().toUpper();
            const bool narrowerThanInt64 = upperDt.contains(QStringLiteral("TINYINT")) ||
                                           upperDt.contains(QStringLiteral("SMALLINT"));
            const bool missingBounds = !spec.minValue.has_value() || !spec.maxValue.has_value();
            if (narrowerThanInt64 && missingBounds) {
                addIrNote(notes, quesail::trText(QStringLiteral("序列原数据类型 %1 在目标库已按 64 位整数序列创建，请核验上下限"))
                                     .arg(spec.dataType.trimmed()));
                escalateIrStatus(status, DdlConversionStatus::Warning);
            } else {
                addIrNote(notes, QStringLiteral("已通过序列 IR 无损转换为目标方言 CREATE SEQUENCE 语法"));
            }
        }
    } else if (usesPostgresStyleDdl(targetKind)) {
        if (!spec.dataType.isEmpty()) {
            const QString mapped = mapColumnTypeBetweenDialects(spec.dataType, spec.sourceKind, targetKind).toUpper();
            if (mapped == QLatin1String("SMALLINT") || mapped == QLatin1String("INTEGER") || mapped == QLatin1String("BIGINT"))
                parts << QStringLiteral("  AS ") + mapped;
        }
        if (spec.incrementBy)
            parts << QStringLiteral("  INCREMENT BY ") + *spec.incrementBy;
        if (spec.minValue)
            parts << QStringLiteral("  MINVALUE ") + *spec.minValue;
        else if (spec.noMinValue)
            parts << QStringLiteral("  NO MINVALUE");
        if (spec.maxValue)
            parts << QStringLiteral("  MAXVALUE ") + *spec.maxValue;
        else if (spec.noMaxValue)
            parts << QStringLiteral("  NO MAXVALUE");
        if (spec.startWith)
            parts << QStringLiteral("  START WITH ") + *spec.startWith;
        if (spec.cacheSize && spec.cacheSize->toLongLong() >= 1)
            parts << QStringLiteral("  CACHE ") + *spec.cacheSize;
        parts << (spec.cycle ? QStringLiteral("  CYCLE") : QStringLiteral("  NO CYCLE"));
    } else if (targetKind == K::SQLServer) {
        if (!spec.dataType.isEmpty()) {
            const QString mapped = mapColumnTypeBetweenDialects(spec.dataType, spec.sourceKind, targetKind);
            parts << QStringLiteral("  AS ") + mapped;
        }
        if (spec.startWith)
            parts << QStringLiteral("  START WITH ") + *spec.startWith;
        if (spec.incrementBy)
            parts << QStringLiteral("  INCREMENT BY ") + *spec.incrementBy;
        if (spec.minValue)
            parts << QStringLiteral("  MINVALUE ") + *spec.minValue;
        else if (spec.noMinValue)
            parts << QStringLiteral("  NO MINVALUE");
        if (spec.maxValue)
            parts << QStringLiteral("  MAXVALUE ") + *spec.maxValue;
        else if (spec.noMaxValue)
            parts << QStringLiteral("  NO MAXVALUE");
        parts << (spec.cycle ? QStringLiteral("  CYCLE") : QStringLiteral("  NO CYCLE"));
        if (spec.cacheSize && spec.cacheSize->toLongLong() >= 1)
            parts << QStringLiteral("  CACHE ") + *spec.cacheSize;
        else if (spec.noCache)
            parts << QStringLiteral("  NO CACHE");
    } else if (targetKind == K::OceanBase) {
        addIrNote(notes, QStringLiteral("OceanBase (MySQL 模式) 不支持独立 CREATE SEQUENCE 对象，建议改用 AUTO_INCREMENT 自增列或切换 OceanBase Oracle 模式"));
        escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        return {};
    } else {
        if (spec.startWith)
            parts << QStringLiteral("  START WITH ") + *spec.startWith;
        if (spec.incrementBy)
            parts << QStringLiteral("  INCREMENT BY ") + *spec.incrementBy;
        if (spec.minValue)
            parts << QStringLiteral("  MINVALUE ") + *spec.minValue;
        if (spec.maxValue)
            parts << QStringLiteral("  MAXVALUE ") + *spec.maxValue;
        if (spec.cacheSize && spec.cacheSize->toLongLong() >= 1)
            parts << QStringLiteral("  CACHE ") + *spec.cacheSize;
        parts << (spec.cycle ? QStringLiteral("  CYCLE") : QStringLiteral("  NOCYCLE"));
    }

    return parts.join(QLatin1Char('\n')) + QLatin1Char(';');
}

// ============================================================================
// 3. CustomTypeSpecIR: Source (M) -> IR -> Target (N)
// ============================================================================
namespace {

QVector<CustomTypeFieldIR> parseFieldEntries(const QString &innerBody, DatabaseKind sourceKind) {
    QVector<CustomTypeFieldIR> fields;
    for (const QString &entry : splitTopLevelCommas(innerBody)) {
        const QString t = entry.trimmed();
        if (t.isEmpty())
            continue;
        const LexView lv(t, sourceKind);
        if (lv.empty())
            continue;
        if (lv.isWord(0, "CONSTRAINT") || lv.isWord(0, "UNIQUE") ||
            lv.isWord(0, "CHECK") || lv.isWord(0, "INDEX") ||
            (lv.isWord(0, "PRIMARY") && lv.isWord(1, "KEY")) ||
            (lv.isWord(0, "FOREIGN") && lv.isWord(1, "KEY"))) {
            continue;
        }
        if (!lv.isIdentLike(0) || lv.size() < 2 || lv.sig[1].kind != sql::TokenKind::Word)
            continue;
        CustomTypeFieldIR field;
        field.name = lv.identText(0);
        size_t typeEnd = 2;
        if (typeEnd < lv.size() && lv.isSymbol(typeEnd, "(")) {
            const size_t closeIdx = lv.skipParen(typeEnd);
            if (closeIdx < lv.size())
                typeEnd = closeIdx + 1;
        }
        field.sourceType = lv.sliceTokens(1, typeEnd).simplified();
        field.nullable = true;
        for (size_t k = typeEnd; k + 1 < lv.size(); ++k) {
            if (lv.isWord(k, "NOT") && lv.isWord(k + 1, "NULL")) {
                field.nullable = false;
                break;
            }
        }
        fields.push_back(std::move(field));
    }
    return fields;
}

} // namespace

CustomTypeSpecIR parseCustomTypeDdlToIr(const QString &ddl, DatabaseKind sourceKind) {
    CustomTypeSpecIR spec;
    spec.sourceKind = sourceKind;
    spec.rawSource = ddl.trimmed();
    if (spec.rawSource.isEmpty())
        return spec;

    const LexView lv(spec.rawSource, sourceKind);
    size_t i = 0;
    if (!lv.isWord(i, "CREATE"))
        return spec;
    ++i;
    if (lv.isWord(i, "OR") && lv.isWord(i + 1, "REPLACE"))
        i += 2;

    // 1. CREATE DOMAIN <name> AS <base>
    if (lv.isWord(i, "DOMAIN")) {
        ++i;
        if (lv.readQualifiedName(i, spec.schema, spec.name) && lv.isWord(i, "AS") && i + 1 < lv.size()) {
            size_t endIdx = lv.size();
            for (size_t k = i + 1; k < lv.size(); ++k) {
                if (lv.isSymbol(k, ";")) {
                    endIdx = k;
                    break;
                }
            }
            if (endIdx > i + 1) {
                spec.parsed = !spec.name.isEmpty();
                spec.kind = CustomTypeKind::ScalarAlias;
                spec.baseType = lv.sliceTokens(i + 1, endIdx).simplified();
                return spec;
            }
        }
        return spec;
    }

    if (!lv.isWord(i, "TYPE"))
        return spec;
    ++i;
    QString sch, nm;
    if (!lv.readQualifiedName(i, sch, nm) || nm.isEmpty())
        return spec;

    // 2. CREATE TYPE <name> AS ENUM (...)
    if (lv.isWord(i, "AS") && lv.isWord(i + 1, "ENUM") && lv.isSymbol(i + 2, "(")) {
        const size_t openIdx = i + 2;
        const size_t closeIdx = lv.skipParen(openIdx);
        if (closeIdx < lv.size()) {
            const QString inner = lv.sliceBytes(lv.sig[openIdx].end, lv.sig[closeIdx].begin);
            if (!inner.trimmed().isEmpty()) {
                spec.parsed = true;
                spec.kind = CustomTypeKind::Enum;
                spec.schema = sch;
                spec.name = nm;
                for (const QString &rawVal : splitTopLevelCommas(inner)) {
                    QString v = rawVal.trimmed();
                    if (v.size() >= 2 && v.startsWith(QLatin1Char('\'')) && v.endsWith(QLatin1Char('\'')))
                        v = v.mid(1, v.size() - 2).replace(QStringLiteral("''"), QStringLiteral("'"));
                    if (!v.isEmpty())
                        spec.enumValues.append(v);
                }
                return spec;
            }
        }
    }

    // 3. CREATE TYPE <name> FROM <base> [NULL | NOT NULL]
    if (lv.isWord(i, "FROM") && i + 1 < lv.size()) {
        size_t endIdx = lv.size();
        for (size_t k = i + 1; k < lv.size(); ++k) {
            if (lv.isSymbol(k, ";")) {
                endIdx = k;
                break;
            }
        }
        if (endIdx > i + 1) {
            if (endIdx >= i + 3 && lv.isWord(endIdx - 2, "NOT") && lv.isWord(endIdx - 1, "NULL")) {
                spec.nullable = false;
                endIdx -= 2;
            } else if (endIdx >= i + 2 && lv.isWord(endIdx - 1, "NULL")) {
                spec.nullable = true;
                endIdx -= 1;
            }
            if (endIdx > i + 1) {
                spec.parsed = true;
                spec.kind = CustomTypeKind::ScalarAlias;
                spec.schema = sch;
                spec.name = nm;
                spec.baseType = lv.sliceTokens(i + 1, endIdx).simplified();
                return spec;
            }
        }
    }

    // 4. CREATE [OR REPLACE] TYPE <name> AS TABLE (...)
    if (lv.isWord(i, "AS") && lv.isWord(i + 1, "TABLE") && lv.isSymbol(i + 2, "(")) {
        const size_t openIdx = i + 2;
        const size_t closeIdx = lv.skipParen(openIdx);
        if (closeIdx < lv.size()) {
            const QString inner = lv.sliceBytes(lv.sig[openIdx].end, lv.sig[closeIdx].begin);
            if (!inner.trimmed().isEmpty()) {
                spec.parsed = true;
                spec.kind = CustomTypeKind::TableType;
                spec.schema = sch;
                spec.name = nm;
                spec.fields = parseFieldEntries(inner, sourceKind);
                return spec;
            }
        }
    }

    // 5. CREATE [OR REPLACE] TYPE <name> (AS|IS) [OBJECT] (...)
    if (lv.isWord(i, "AS") || lv.isWord(i, "IS")) {
        size_t j = i + 1;
        if (lv.isWord(j, "OBJECT"))
            ++j;
        if (lv.isSymbol(j, "(")) {
            const size_t closeIdx = lv.skipParen(j);
            if (closeIdx < lv.size()) {
                const QString inner = lv.sliceBytes(lv.sig[j].end, lv.sig[closeIdx].begin);
                if (!inner.trimmed().isEmpty()) {
                    spec.parsed = true;
                    spec.kind = CustomTypeKind::Composite;
                    spec.schema = sch;
                    spec.name = nm;
                    spec.fields = parseFieldEntries(inner, sourceKind);
                    return spec;
                }
            }
        }
    }

    // 6. CREATE [OR REPLACE] TYPE <name> (AS|IS) TABLE OF <elem>
    if ((lv.isWord(i, "AS") || lv.isWord(i, "IS")) &&
        lv.isWord(i + 1, "TABLE") && lv.isWord(i + 2, "OF") && i + 3 < lv.size()) {
        size_t endIdx = lv.size();
        for (size_t k = i + 3; k < lv.size(); ++k) {
            if (lv.isSymbol(k, ";")) {
                endIdx = k;
                break;
            }
        }
        if (endIdx > i + 3) {
            spec.parsed = true;
            spec.kind = CustomTypeKind::TableType;
            spec.schema = sch;
            spec.name = nm;
            spec.baseType = lv.sliceTokens(i + 3, endIdx).simplified();
            return spec;
        }
    }

    return spec;
}

QString renderCustomTypeIr(const CustomTypeSpecIR &spec, DatabaseKind targetKind,
                           QStringList &notes, DdlConversionStatus &status) {
    if (!spec.parsed || spec.name.trimmed().isEmpty())
        return spec.rawSource;

    const QString qName = formatQualifiedIdent(spec.schema, spec.name, targetKind);
    auto renderFields = [&](bool includeNullability) {
        QStringList lines;
        for (const auto &f : spec.fields) {
            const QString col = quoteIdentifier(f.name, targetKind);
            const QString mapped = mapColumnTypeBetweenDialects(f.sourceType, spec.sourceKind, targetKind);
            if (includeNullability)
                lines.append(QStringLiteral("  %1 %2 %3").arg(col, mapped, f.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL")));
            else
                lines.append(QStringLiteral("  %1 %2").arg(col, mapped));
        }
        return lines;
    };

    if (usesOracleStyleDdl(targetKind)) {
        if (spec.kind == CustomTypeKind::TableType) {
            if (!spec.fields.isEmpty()) {
                const QString qRowType = appendSuffixToQualifiedIdent(spec.schema, spec.name, QStringLiteral("_ROW"), targetKind);
                const QStringList lines = renderFields(false);
                addIrNote(notes, QStringLiteral("已通过自定义类型 IR 转换为 OBJECT + TABLE OF 复合类型，请在目标库核验引用表达式"));
                escalateIrStatus(status, DdlConversionStatus::Warning);
                return QStringLiteral("CREATE OR REPLACE TYPE %1 AS OBJECT (\n%2\n);\n/\nCREATE OR REPLACE TYPE %3 AS TABLE OF %1;")
                    .arg(qRowType, lines.join(QStringLiteral(",\n")), qName);
            }
            const QString mappedElem = mapColumnTypeBetweenDialects(spec.baseType, spec.sourceKind, targetKind);
            return QStringLiteral("CREATE OR REPLACE TYPE %1 AS TABLE OF %2;").arg(qName, mappedElem);
        }
        if (spec.kind == CustomTypeKind::Composite && !spec.fields.isEmpty()) {
            const QStringList lines = renderFields(false);
            if (spec.sourceKind != targetKind) {
                addIrNote(notes, QStringLiteral("已通过自定义类型 IR 转换为 OBJECT TYPE"));
                escalateIrStatus(status, DdlConversionStatus::Warning);
            }
            return QStringLiteral("CREATE OR REPLACE TYPE %1 AS OBJECT (\n%2\n);").arg(qName, lines.join(QStringLiteral(",\n")));
        }
        if (spec.kind == CustomTypeKind::ScalarAlias) {
            const QString mapped = mapColumnTypeBetweenDialects(spec.baseType, spec.sourceKind, targetKind);
            addIrNote(notes, QStringLiteral("标量别名类型在目标方言中已包装为 OBJECT TYPE，建议核验字段访问方式"));
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
            return QStringLiteral("CREATE OR REPLACE TYPE %1 AS OBJECT (\n  VAL %2\n);").arg(qName, mapped);
        }
        if (spec.kind == CustomTypeKind::Enum) {
            addIrNote(notes, QStringLiteral("目标方言无原生 ENUM 类型，已生成 VARCHAR2(128) OBJECT 占位并建议改用 CHECK 约束"));
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
            return QStringLiteral("CREATE OR REPLACE TYPE %1 AS OBJECT (\n  VAL %2\n);")
                .arg(qName, mapColumnTypeBetweenDialects(QStringLiteral("VARCHAR(128)"), spec.sourceKind, targetKind));
        }
    } else if (usesPostgresStyleDdl(targetKind)) {
        if (spec.kind == CustomTypeKind::Enum && !spec.enumValues.isEmpty()) {
            QStringList vals;
            for (QString v : spec.enumValues)
                vals.append(QLatin1Char('\'') + v.replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\''));
            return QStringLiteral("CREATE TYPE %1 AS ENUM (%2);").arg(qName, vals.join(QStringLiteral(", ")));
        }
        if ((spec.kind == CustomTypeKind::TableType || spec.kind == CustomTypeKind::Composite) && !spec.fields.isEmpty()) {
            const QStringList lines = renderFields(false);
            if (spec.sourceKind != targetKind) {
                addIrNote(notes, QStringLiteral("已通过自定义类型 IR 转换为 PostgreSQL 复合类型 (CREATE TYPE ... AS)"));
                escalateIrStatus(status, DdlConversionStatus::Warning);
            }
            return QStringLiteral("CREATE TYPE %1 AS (\n%2\n);").arg(qName, lines.join(QStringLiteral(",\n")));
        }
        if (spec.kind == CustomTypeKind::ScalarAlias) {
            const QString mapped = mapColumnTypeBetweenDialects(spec.baseType, spec.sourceKind, targetKind);
            if (spec.sourceKind != targetKind) {
                addIrNote(notes, QStringLiteral("已通过自定义类型 IR 转换为 PostgreSQL CREATE DOMAIN"));
                escalateIrStatus(status, DdlConversionStatus::Warning);
            }
            return QStringLiteral("CREATE DOMAIN %1 AS %2;").arg(qName, mapped);
        }
    } else if (targetKind == K::SQLServer) {
        if ((spec.kind == CustomTypeKind::TableType || spec.kind == CustomTypeKind::Composite) && !spec.fields.isEmpty()) {
            const QStringList lines = renderFields(true);
            if (spec.sourceKind != targetKind) {
                addIrNote(notes, QStringLiteral("已通过自定义类型 IR 转换为 SQL Server 表值类型 (AS TABLE)"));
                escalateIrStatus(status, DdlConversionStatus::Warning);
            }
            return QStringLiteral("CREATE TYPE %1 AS TABLE (\n%2\n);").arg(qName, lines.join(QStringLiteral(",\n")));
        }
        if (spec.kind == CustomTypeKind::ScalarAlias) {
            const QString mapped = mapColumnTypeBetweenDialects(spec.baseType, spec.sourceKind, targetKind);
            return QStringLiteral("CREATE TYPE %1 FROM %2 %3;")
                .arg(qName, mapped, spec.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
        }
        if (spec.kind == CustomTypeKind::Enum) {
            addIrNote(notes, QStringLiteral("SQL Server 无独立 ENUM 对象，已转换为标量类型 NVARCHAR(128) 并请辅以 CHECK 约束"));
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
            return QStringLiteral("CREATE TYPE %1 FROM NVARCHAR(128) NOT NULL;").arg(qName);
        }
    } else {
        addIrNote(notes, quesail::trText(QStringLiteral("目标数据库不支持用户自定义类型 %1，建议在表列定义中直接展开类型")).arg(spec.name));
        escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        return quesail::trText(QStringLiteral("-- 目标库不支持独立自定义类型，请人工展开\n-- %1")).arg(spec.rawSource);
    }

    return spec.rawSource;
}

// ============================================================================
// 4. Trigger & Routine Structural Header IR: Source (M) -> IR -> Target (N)
// ============================================================================
std::optional<QVector<IndexKeyIR>> parseIndexKeysToIr(const TableObject &object, DatabaseKind sourceKind) {
    if (classifyIndexStorageType(object.method) == IndexStorageType::ColumnStore)
        return std::nullopt;
    QVector<IndexKeyIR> keys;
    if (object.expression.trimmed().isEmpty()) {
        for (const auto &column : object.columns)
            keys.append({column});
        return keys.isEmpty() ? std::nullopt : std::make_optional(keys);
    }
    const auto bytes = object.expression.toUtf8();
    const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(sourceKind));
    if (!lexed.diagnostics.empty())
        return std::nullopt;
    const auto &tokens = lexed.tokens;
    const auto spelling = [&](size_t i) {
        const auto &token = tokens[i];
        return QString::fromUtf8(bytes.constData() + token.begin, token.end - token.begin);
    };
    size_t i = 0;
    while (i < tokens.size()) {
        if (tokens[i].kind != sql::TokenKind::Word && tokens[i].kind != sql::TokenKind::Identifier)
            return std::nullopt;
        IndexKeyIR key{unquoteIdentToken(spelling(i++))};
        if (key.column.isEmpty())
            return std::nullopt;
        if (i < tokens.size() && tokens[i].kind == sql::TokenKind::Word) {
            const auto order = spelling(i++).toUpper();
            if (order == QLatin1String("DESC"))
                key.order = IndexKeyOrder::Descending;
            else if (order == QLatin1String("ASC"))
                key.order = IndexKeyOrder::Ascending;
            else
                return std::nullopt;
        }
        keys.push_back(std::move(key));
        if (i == tokens.size())
            return keys;
        if (tokens[i].kind != sql::TokenKind::Symbol || spelling(i++) != QLatin1Char(','))
            return std::nullopt;
    }
    return std::nullopt;
}

QString renderIndexKeysFromIr(const QVector<IndexKeyIR> &keys, DatabaseKind targetKind) {
    QStringList expressions;
    for (const auto &key : keys) {
        QString value = quoteIdentifier(key.column, targetKind);
        if (key.order == IndexKeyOrder::Descending)
            value += QStringLiteral(" DESC");
        else if (key.order == IndexKeyOrder::Ascending)
            value += QStringLiteral(" ASC");
        expressions.append(value);
    }
    return expressions.join(QStringLiteral(", "));
}

namespace {

bool targetSupportsStorage(DatabaseKind targetKind, IndexStorageType storage) {
    switch (storage) {
    case IndexStorageType::BTree:
        return true;
    case IndexStorageType::ColumnStore:
        return targetKind == DatabaseKind::SQLServer;
    case IndexStorageType::Hash:
        return targetKind == DatabaseKind::PostgreSQL ||
               targetKind == DatabaseKind::MySQL ||
               targetKind == DatabaseKind::MariaDB ||
               targetKind == DatabaseKind::GaussDb ||
               targetKind == DatabaseKind::OpenGauss;
    case IndexStorageType::Bitmap:
        return targetKind == DatabaseKind::Oracle ||
               targetKind == DatabaseKind::Dameng ||
               targetKind == DatabaseKind::OceanBaseOracle;
    case IndexStorageType::Spatial:
    case IndexStorageType::FullText:
    case IndexStorageType::Unknown:
        return false;
    }
    return false;
}

bool targetSupportsIncludeColumns(DatabaseKind targetKind) {
    return targetKind == DatabaseKind::SQLServer ||
           targetKind == DatabaseKind::PostgreSQL ||
           targetKind == DatabaseKind::Db2 ||
           targetKind == DatabaseKind::GaussDb ||
           targetKind == DatabaseKind::OpenGauss;
}

} // namespace

IndexStorageType classifyIndexStorageType(const QString &rawMethod, bool *clusteredOut) {
    const QString upper = rawMethod.trimmed().toUpper();
    if (clusteredOut)
        *clusteredOut = false;

    const auto canonical = QString(upper).replace(QLatin1Char('_'), QLatin1Char(' ')).simplified();
    if (canonical == QLatin1String("CLUSTERED COLUMNSTORE") ||
        canonical == QLatin1String("NONCLUSTERED COLUMNSTORE") ||
        canonical == QLatin1String("COLUMNSTORE") ||
        canonical == QLatin1String("CLUSTERED COLUMNAR") ||
        canonical == QLatin1String("NONCLUSTERED COLUMNAR") ||
        canonical == QLatin1String("COLUMNAR")) {
        if (clusteredOut)
            *clusteredOut = (canonical == QLatin1String("CLUSTERED COLUMNSTORE") ||
                             canonical == QLatin1String("CLUSTERED COLUMNAR"));
        return IndexStorageType::ColumnStore;
    }
    if (upper.contains(QLatin1String("HASH")))
        return IndexStorageType::Hash;
    if (upper.contains(QLatin1String("BITMAP")))
        return IndexStorageType::Bitmap;
    if (upper.contains(QLatin1String("SPATIAL")) ||
        upper.contains(QLatin1String("RTREE")) ||
        upper.contains(QLatin1String("SPGIST")) ||
        upper.contains(QLatin1String("GIST"))) {
        return IndexStorageType::Spatial;
    }
    if (upper.contains(QLatin1String("FULLTEXT")) ||
        upper == QLatin1String("GIN") ||
        upper.contains(QLatin1String("CONTEXT")) ||
        upper.contains(QLatin1String("CTXSYS"))) {
        return IndexStorageType::FullText;
    }
    if (upper.isEmpty() ||
        upper == QLatin1String("BTREE") ||
        upper == QLatin1String("B-TREE") ||
        upper == QLatin1String("NORMAL") ||
        upper == QLatin1String("NONCLUSTERED") ||
        upper == QLatin1String("CLUSTERED") ||
        upper == QLatin1String("FUNCTION-BASED NORMAL") ||
        upper == QLatin1String("CLUSTERBTR")) {
        if (clusteredOut)
            *clusteredOut = (upper == QLatin1String("CLUSTERED") || upper == QLatin1String("CLUSTERBTR"));
        return IndexStorageType::BTree;
    }
    return IndexStorageType::Unknown;
}

QString indexStorageTypeLabel(IndexStorageType kind, bool clustered) {
    switch (kind) {
    case IndexStorageType::BTree:
        return clustered ? QStringLiteral("聚集 B-Tree 索引") : QStringLiteral("B-Tree 索引");
    case IndexStorageType::Hash:
        return QStringLiteral("Hash 索引");
    case IndexStorageType::Bitmap:
        return QStringLiteral("位图索引 (Bitmap)");
    case IndexStorageType::ColumnStore:
        return clustered ? QStringLiteral("聚集列存储索引") : QStringLiteral("非聚集列存储索引");
    case IndexStorageType::Spatial:
        return QStringLiteral("空间索引 (Spatial)");
    case IndexStorageType::FullText:
        return QStringLiteral("全文索引 (FullText)");
    case IndexStorageType::Unknown:
        return QStringLiteral("专有存储索引");
    }
    return QStringLiteral("B-Tree 索引");
}

QString conversionDispositionLabel(ConversionDisposition disposition) {
    switch (disposition) {
    case ConversionDisposition::Equivalent:
        return QStringLiteral("等价转换");
    case ConversionDisposition::Compatible:
        return QStringLiteral("兼容转换");
    case ConversionDisposition::Degradable:
        return QStringLiteral("可降级");
    case ConversionDisposition::Skippable:
        return QStringLiteral("可跳过");
    case ConversionDisposition::ManualRequired:
        return QStringLiteral("必须人工处理");
    }
    return QStringLiteral("等价转换");
}

DdlConversionStatus conversionStatusFromDisposition(ConversionDisposition disposition) {
    switch (disposition) {
    case ConversionDisposition::Equivalent:
        return DdlConversionStatus::AutoSuccess;
    case ConversionDisposition::Compatible:
        return DdlConversionStatus::Warning;
    case ConversionDisposition::Degradable:
        return DdlConversionStatus::Degradable;
    case ConversionDisposition::Skippable:
        return DdlConversionStatus::Skippable;
    case ConversionDisposition::ManualRequired:
        return DdlConversionStatus::ManualRequired;
    }
    return DdlConversionStatus::AutoSuccess;
}

IndexIR parseIndexToIr(const TableObject &index, DatabaseKind sourceKind) {
    IndexIR ir;
    ir.name = index.name.trimmed();
    ir.rawMethod = index.method.trimmed();
    ir.unique = index.unique;
    ir.enabled = index.enabled;
    ir.constraint = index.constraint;
    ir.predicate = index.predicate.trimmed();
    ir.storageKind = classifyIndexStorageType(index.method, &ir.clustered);

    if (ir.storageKind == IndexStorageType::ColumnStore) {
        ir.columnStoreColumns = !index.columns.isEmpty() ? index.columns : index.referenceColumns;
        return ir;
    }

    auto keys = parseIndexKeysToIr(index, sourceKind);
    if (keys) {
        ir.keyColumns = *keys;
    } else {
        ir.hasExpressionKeys = true;
    }
    ir.includeColumns = index.includedColumns.isEmpty() ? index.referenceColumns : index.includedColumns;
    return ir;
}

IndexMigrationDecision evaluateIndexMigration(const TableObject &index,
                                              DatabaseKind sourceKind,
                                              DatabaseKind targetKind,
                                              const QVector<TableColumn> &targetColumns) {
    IndexMigrationDecision out;
    out.ir = parseIndexToIr(index, sourceKind);
    out.storageLabel = indexStorageTypeLabel(out.ir.storageKind, out.ir.clustered);

    auto validateBoundKeys = [&](QString *errorOut) -> bool {
        if (out.ir.hasExpressionKeys || out.ir.keyColumns.isEmpty()) {
            if (errorOut)
                *errorOut = QStringLiteral("表达式索引需要可验证的目标表达式");
            return false;
        }
        for (const auto &key : out.ir.keyColumns) {
            const auto column = std::find_if(targetColumns.cbegin(), targetColumns.cend(),
                [&](const auto &col) { return col.name == key.column; });
            if (column == targetColumns.cend()) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("无法在目标表中绑定索引键列 %1")).arg(key.column);
                return false;
            }
            if (out.ir.unique && column->nullable) {
                if (errorOut)
                    *errorOut = QStringLiteral("可空唯一索引键需要核验目标库对 NULL 的判重规则");
                return false;
            }
        }
        return true;
    };

    // Validate logical semantics before allowing any physical omission or degradation.
    const auto &ir = out.ir;
    const bool ordinary = ir.storageKind == IndexStorageType::BTree;
    auto &audit = out.audit;
    audit.coverage = SemanticCoverage::Modeled;
    if (ir.storageKind == IndexStorageType::Unknown) {
        audit.coverage = SemanticCoverage::Unparsed;
        audit.atRisk << SemanticFeature::Unknown;
    } else if (!ordinary) {
        audit.coverage = SemanticCoverage::Partial;
        if (ir.storageKind == IndexStorageType::ColumnStore)
            audit.atRisk << SemanticFeature::ColumnStore;
        else if (!targetSupportsStorage(targetKind, ir.storageKind))
            audit.atRisk << SemanticFeature::AccessMethod;
    }
    if (ir.clustered)
        audit.atRisk << SemanticFeature::Clustering;
    if (ir.hasExpressionKeys)
        audit.atRisk << SemanticFeature::ExpressionKeys;
    if (!ir.predicate.isEmpty())
        audit.atRisk << SemanticFeature::FilterPredicate;
    if (!ir.enabled)
        audit.atRisk << SemanticFeature::DisabledState;
    const bool hasInclude = !ir.includeColumns.isEmpty() ||
        (ir.storageKind != IndexStorageType::ColumnStore &&
         index.protectedReason.contains(QLatin1String("INCLUDE"), Qt::CaseInsensitive));
    if (hasInclude)
        audit.atRisk << SemanticFeature::IncludedColumns;
    if (audit.coverage == SemanticCoverage::Modeled && !audit.atRisk.isEmpty())
        audit.coverage = SemanticCoverage::Partial;

    auto manual = [&](const QString &reason) {
        out.disposition = ConversionDisposition::ManualRequired;
        out.conversionStatus = DdlConversionStatus::ManualRequired;
        out.categoryLabel = QStringLiteral("索引语义需人工核验");
        out.reason = reason;
        out.impact = QStringLiteral("自动忽略或替换可能改变约束、索引范围或启用状态。");
        out.recommendation = QStringLiteral("请核对源定义与目标库能力，再提供目标 DDL。");
        out.allowAiSuggestion = false;
        return out;
    };
    if (ir.constraint || (ir.unique && (!ordinary || hasInclude || ir.hasExpressionKeys ||
                                        !ir.predicate.isEmpty() || !ir.enabled || ir.clustered))) {
        audit.atRisk << SemanticFeature::Uniqueness;
        return manual(QStringLiteral("索引承载唯一性或约束，不能直接跳过或降级。"));
    }
    if (!ir.enabled)
        return manual(QStringLiteral("源索引已禁用，不能默认在目标库启用。"));
    if (!ir.predicate.isEmpty())
        return manual(QStringLiteral("筛选索引的谓词需核验，不能直接创建全表索引。"));
    if (ir.hasExpressionKeys && ir.storageKind != IndexStorageType::Unknown)
        return manual(QStringLiteral("表达式索引需要可验证的目标表达式"));
    if (ordinary && ir.clustered && sourceKind != targetKind)
        return manual(QStringLiteral("聚集索引的表存储顺序需要单独映射。"));
    if (targetKind == K::Unknown && !ordinary)
        return manual(quesail::trText(QStringLiteral("%1的目标库能力未知。")).arg(out.storageLabel));

    // Storage capabilities alone do not establish a lossless rendering.
    if (out.ir.storageKind == IndexStorageType::ColumnStore) {
        if (sourceKind != DatabaseKind::Unknown && sourceKind == targetKind &&
            targetSupportsStorage(targetKind, IndexStorageType::ColumnStore)) {
            out.disposition = ConversionDisposition::Compatible;
            out.conversionStatus = DdlConversionStatus::Warning;
            out.categoryLabel = QStringLiteral("列存储兼容转换");
            out.reason = QStringLiteral("同方言列存储索引将按原物理结构迁移。");
            out.impact = QStringLiteral("无结构损失，请核验目标实例列存配置与文件组。");
            out.recommendation = QStringLiteral("迁移完成后检查行组压缩状态。");
            out.allowAiSuggestion = false;
            return out;
        }
        out.disposition = ConversionDisposition::Skippable;
        out.conversionStatus = DdlConversionStatus::Skippable;
        out.categoryLabel = QStringLiteral("物理存储能力不兼容");
        out.reason = QStringLiteral("目标数据库缺少等价的列存储索引能力。");
        out.impact = QStringLiteral("可能影响分析查询性能，不影响表结构、主键及数据完整性。");
        out.recommendation = QStringLiteral("迁移完成后根据实际查询负载优化索引。");
        out.allowAiSuggestion = false;
        return out;
    }

    const bool sameDialect = (sourceKind != DatabaseKind::Unknown && sourceKind == targetKind);
    if (out.ir.storageKind == IndexStorageType::Spatial ||
        out.ir.storageKind == IndexStorageType::FullText) {
        if (!sameDialect) {
            out.disposition = ConversionDisposition::Skippable;
            out.conversionStatus = DdlConversionStatus::Skippable;
            out.categoryLabel = QStringLiteral("物理存储能力不兼容");
            out.reason = quesail::trText(QStringLiteral("目标数据库缺少等价的%1能力。")).arg(out.storageLabel);
            out.impact = QStringLiteral("可能影响空间或全文检索查询性能，不影响表结构、主键及数据完整性。");
            out.recommendation = QStringLiteral("迁移完成后根据目标库扩展能力与查询负载重建索引。");
            out.allowAiSuggestion = false;
            return out;
        }
    }

    if (out.ir.storageKind == IndexStorageType::Hash ||
        out.ir.storageKind == IndexStorageType::Bitmap) {
        if (!targetSupportsStorage(targetKind, out.ir.storageKind)) {
            QString keyErr;
            if (validateBoundKeys(&keyErr)) {
                out.disposition = ConversionDisposition::Degradable;
                out.conversionStatus = DdlConversionStatus::Degradable;
                out.categoryLabel = QStringLiteral("物理存储能力可降级");
                out.reason = quesail::trText(QStringLiteral("目标数据库不支持等价的%1，可降级为普通 B-Tree 索引或跳过。")).arg(out.storageLabel);
                out.impact = QStringLiteral("等值或低基数查询性能特征可能变化，不影响表结构、主键及数据完整性。");
                out.recommendation = QStringLiteral("用户确认后可执行 B-Tree 降级索引，或跳过并在迁移后按负载优化。");
                out.canDegradeToBTree = true;
                out.allowAiSuggestion = false;
                return out;
            }
            out.disposition = ConversionDisposition::Skippable;
            out.conversionStatus = DdlConversionStatus::Skippable;
            out.categoryLabel = QStringLiteral("物理存储能力不兼容");
            out.reason = quesail::trText(QStringLiteral("目标数据库缺少等价的%1能力。")).arg(out.storageLabel);
            out.impact = QStringLiteral("可能影响查询性能，不影响表结构、主键及数据完整性。");
            out.recommendation = QStringLiteral("迁移完成后根据实际查询负载优化索引。");
            out.allowAiSuggestion = false;
            return out;
        }
    }

    if (out.ir.storageKind == IndexStorageType::Unknown) {
        out.disposition = ConversionDisposition::ManualRequired;
        out.conversionStatus = DdlConversionStatus::ManualRequired;
        out.categoryLabel = QStringLiteral("专有存储方法");
        out.reason = quesail::trText(QStringLiteral("索引的存储方法 %1 需要目标库人工映射")).arg(out.ir.rawMethod);
        out.impact = QStringLiteral("该索引需确认目标存储方法后创建。");
        out.recommendation = QStringLiteral("请人工确认目标数据库等价索引语法后执行。");
        out.allowAiSuggestion = true;
        return out;
    }

    // 3. Covering INCLUDE columns on B-Tree indexes
    if (hasInclude) {
        QString keyErr;
        if (!validateBoundKeys(&keyErr)) {
            out.disposition = ConversionDisposition::ManualRequired;
            out.conversionStatus = DdlConversionStatus::ManualRequired;
            out.categoryLabel = QStringLiteral("覆盖索引映射受限");
            out.reason = keyErr.isEmpty() ? QStringLiteral("索引的 INCLUDE 列需要目标库的覆盖索引映射") : keyErr;
            out.impact = QStringLiteral("需要核对目标表键列与覆盖列定义。");
            out.recommendation = QStringLiteral("请检查键列绑定或在目标库调整为复合索引。");
            out.allowAiSuggestion = true;
            return out;
        }
        if (ir.includeColumns.isEmpty())
            return manual(QStringLiteral("未读取到完整 INCLUDE 列清单。"));
        for (const auto &member : ir.includeColumns) {
            if (std::none_of(targetColumns.cbegin(), targetColumns.cend(),
                             [&](const auto &column) { return column.name == member; }))
                return manual(quesail::trText(QStringLiteral("无法在目标表中绑定 INCLUDE 列 %1")).arg(member));
        }
        if (targetKind != DatabaseKind::Unknown && !targetSupportsIncludeColumns(targetKind)) {
            out.disposition = ConversionDisposition::Degradable;
            out.conversionStatus = DdlConversionStatus::Degradable;
            out.categoryLabel = QStringLiteral("覆盖索引可降级");
            out.reason = QStringLiteral("目标数据库不支持索引 INCLUDE 覆盖列，可降级为仅保留键列的 B-Tree 索引或跳过。");
            out.impact = QStringLiteral("覆盖查询可能产生回表，不影响唯一性约束、表结构及数据完整性。");
            out.recommendation = QStringLiteral("确认后可采用降级 B-Tree 索引方案，或迁移完成后按查询负载补建复合索引。");
            out.canDegradeToBTree = true;
            out.allowAiSuggestion = true;
            return out;
        }
        out.disposition = ConversionDisposition::Compatible;
        out.conversionStatus = DdlConversionStatus::Warning;
        out.categoryLabel = QStringLiteral("覆盖索引兼容转换");
        out.reason = QStringLiteral("索引的 INCLUDE 列需要目标库的覆盖索引映射");
        out.impact = QStringLiteral("键列可迁移，请核验目标库 INCLUDE 语法支持。");
        out.recommendation = QStringLiteral("请在预览中核验 INCLUDE 列列表。");
        out.allowAiSuggestion = true;
        return out;
    }

    // 4. Validate bindings even for physically supported methods.
    QString keyErr;
    if (!validateBoundKeys(&keyErr)) {
        if (ir.unique)
            audit.atRisk << SemanticFeature::Uniqueness;
        audit.coverage = SemanticCoverage::Partial;
        out.disposition = ConversionDisposition::ManualRequired;
        out.conversionStatus = DdlConversionStatus::ManualRequired;
        out.categoryLabel = QStringLiteral("索引定义需人工核验");
        out.reason = keyErr;
        out.impact = QStringLiteral("该索引无法自动验证目标列或表达式兼容性。");
        out.recommendation = QStringLiteral("请在 SQL 预览中修正表达式或键列后执行。");
        out.allowAiSuggestion = true;
        return out;
    }

    out.disposition = ConversionDisposition::Equivalent;
    out.conversionStatus = DdlConversionStatus::AutoSuccess;
    out.categoryLabel = QStringLiteral("等价转换");
    return out;
}

QString unsupportedIndexMigration(const TableObject &index, const std::optional<QVector<IndexKeyIR>> &keys,
                                  const QVector<TableColumn> &columns) {
    Q_UNUSED(keys);
    const IndexMigrationDecision decision =
        evaluateIndexMigration(index, DatabaseKind::Unknown, DatabaseKind::Unknown, columns);
    return decision.disposition == ConversionDisposition::Equivalent ? QString{} : decision.reason;
}

QString semanticAuditSummary(const SemanticAudit &audit) {
    if (audit.coverage == SemanticCoverage::Unassessed && audit.check == SemanticCheck::NotChecked)
        return {};
    QStringList text;
    switch (audit.coverage) {
    case SemanticCoverage::Unassessed: break;
    case SemanticCoverage::Modeled: text << QStringLiteral("IR 已识别基本索引定义"); break;
    case SemanticCoverage::Partial: text << QStringLiteral("IR 部分覆盖"); break;
    case SemanticCoverage::Unparsed: text << QStringLiteral("IR 无法解析源定义"); break;
    }
    QStringList features;
    for (const auto aspect : audit.atRisk) {
        switch (aspect) {
        case SemanticFeature::ColumnStore: features << QStringLiteral("列存储"); break;
        case SemanticFeature::Clustering: features << QStringLiteral("聚集布局"); break;
        case SemanticFeature::AccessMethod: features << QStringLiteral("索引方法"); break;
        case SemanticFeature::IncludedColumns: features << QStringLiteral("INCLUDE 覆盖列"); break;
        case SemanticFeature::FilterPredicate: features << QStringLiteral("筛选谓词"); break;
        case SemanticFeature::ExpressionKeys: features << QStringLiteral("表达式键"); break;
        case SemanticFeature::Uniqueness: features << QStringLiteral("唯一性"); break;
        case SemanticFeature::DisabledState: features << QStringLiteral("禁用状态"); break;
        case SemanticFeature::SchemaBinding: features << QStringLiteral("架构绑定"); break;
        case SemanticFeature::ViewQuery: features << QStringLiteral("视图查询结果"); break;
        case SemanticFeature::Unknown: features << QStringLiteral("未识别的源特性"); break;
        }
    }
    if (!features.isEmpty())
        text << quesail::trText(QStringLiteral("可能损失或需核验：%1")).arg(features.join(QStringLiteral("、")));
    switch (audit.check) {
    case SemanticCheck::NotChecked: text << QStringLiteral("尚未校验"); break;
    case SemanticCheck::Skipped: text << QStringLiteral("未创建，跳过校验"); break;
    case SemanticCheck::Matched: text << QStringLiteral("已核对项一致"); break;
    case SemanticCheck::Mismatch: text << QStringLiteral("校验不一致"); break;
    case SemanticCheck::Inconclusive: text << QStringLiteral("无法确认"); break;
    }
    if (!audit.detail.isEmpty())
        text << audit.detail;
    return text.join(QStringLiteral(" · "));
}

SemanticAudit assessViewSemantics(const QString &ddl, DatabaseKind source, DatabaseKind target) {
    SemanticAudit audit;
    const auto ir = parseViewDdlToIr(ddl, source);
    audit.coverage = ir.name.isEmpty() || ir.query.isEmpty()
        ? SemanticCoverage::Unparsed : SemanticCoverage::Partial;
    if (ir.schemaBound && source != target)
        audit.atRisk << SemanticFeature::SchemaBinding;
    audit.atRisk << SemanticFeature::ViewQuery;
    return audit;
}

void compareViewColumns(SemanticAudit &audit, const QStringList &source,
                        const QStringList &target, Qt::CaseSensitivity cs) {
    if (source.isEmpty() || target.isEmpty()) {
        audit.check = SemanticCheck::Inconclusive;
        audit.detail = QStringLiteral("未获取完整的视图输出列");
        return;
    }
    audit.check = SemanticCheck::Mismatch;
    if (source.size() != target.size()) {
        audit.detail = quesail::trText(QStringLiteral("视图输出列数不同，源端 %1，目标端 %2")).arg(source.size()).arg(target.size());
        return;
    }
    for (int i = 0; i < source.size(); ++i) {
        if (source[i].compare(target[i], cs) != 0) {
            audit.detail = quesail::trText(QStringLiteral("视图第 %1 列不同，源端 %2，目标端 %3"))
                               .arg(i + 1).arg(source[i].left(128), target[i].left(128));
            return;
        }
    }
    audit.check = SemanticCheck::Matched;
    audit.detail = QStringLiteral("仅核对了输出列名和顺序，未比较类型及查询结果");
}

void compareIndexSemantics(SemanticAudit &audit, const IndexIR &expected, const IndexIR &actual,
                           Qt::CaseSensitivity cs) {
    audit.check = SemanticCheck::Mismatch;
    if (expected.unique != actual.unique) {
        audit.detail = QStringLiteral("目标索引的唯一性与计划不同");
    } else if (expected.enabled != actual.enabled) {
        audit.detail = QStringLiteral("目标索引的启用状态与计划不同");
    } else if (expected.predicate.isEmpty() != actual.predicate.isEmpty()) {
        audit.detail = QStringLiteral("目标索引的筛选条件与计划不同");
    } else if (actual.storageKind == IndexStorageType::Unknown || expected.storageKind == IndexStorageType::Unknown ||
               actual.hasExpressionKeys || expected.hasExpressionKeys || !expected.predicate.isEmpty() ||
               expected.keyColumns.isEmpty() || actual.keyColumns.isEmpty()) {
        audit.check = SemanticCheck::Inconclusive;
        audit.detail = QStringLiteral("索引方法、键或谓词缺少可比较的元数据");
    } else if (expected.storageKind != actual.storageKind || expected.clustered != actual.clustered) {
        audit.detail = QStringLiteral("目标索引的存储方法或聚集布局与计划不同");
    } else if (expected.keyColumns.size() != actual.keyColumns.size()) {
        audit.detail = QStringLiteral("目标索引键列数量与计划不同");
    } else {
        for (int i = 0; i < expected.keyColumns.size(); ++i) {
            const auto &a = expected.keyColumns[i];
            const auto &b = actual.keyColumns[i];
            if (a.column.compare(b.column, cs) != 0 ||
                (a.order == IndexKeyOrder::Descending) != (b.order == IndexKeyOrder::Descending)) {
                audit.detail = quesail::trText(QStringLiteral("目标索引第 %1 个键列或排序方向与计划不同")).arg(i + 1);
                return;
            }
        }
        if (!expected.includeColumns.isEmpty() || !actual.includeColumns.isEmpty()) {
            audit.check = SemanticCheck::Inconclusive;
            audit.detail = QStringLiteral("基本键列相符，覆盖列仍需单独核对");
            return;
        }
        audit.check = SemanticCheck::Matched;
        audit.detail = QStringLiteral("核对了索引键列、顺序、方向和唯一性");
    }
}

ViewSpecIR parseViewDdlToIr(const QString &ddl, DatabaseKind sourceKind) {
    const QString cleaned = withoutLeadingComments(ddl, sourceKind);
    ViewSpecIR ir;

    // Primary path: compiler DDL AST when available
    if (const auto compiled = tryCompileStatement(sourceKind, cleaned)) {
        if (!compiled->statements.empty() && compiled->statements.front().ddl &&
            compiled->statements.front().ddl->object == sql::compiler::ObjectKind::View) {
            const auto &st = compiled->statements.front();
            const auto &ddlAst = *st.ddl;
            splitQualifiedFromAst(compiled->ast, ddlAst.name, ir.schema, ir.name);
            for (const auto attr : ddlAst.sqlServerViewAttributes) {
                if (attr == sql::compiler::SqlServerViewAttribute::SchemaBinding)
                    ir.schemaBound = true;
            }
            if (st.source > 0 && st.source <= compiled->ast.queryCount()) {
                const auto sv = compiled->source.slice(compiled->ast.query(st.source).range);
                if (!sv.empty())
                    ir.query = QString::fromUtf8(sv.data(), int(sv.size())).trimmed();
            }
            if (!ir.name.isEmpty() && !ir.query.isEmpty())
                return ir;
        }
    }

    // Fallback: token scan on CREATE [OR (REPLACE|ALTER)] VIEW [IF NOT EXISTS] <qual> [(cols)] [WITH SCHEMABINDING] AS <query>
    const LexView lv(cleaned, sourceKind);
    size_t i = 0;
    if (!lv.isWord(i, "CREATE"))
        return {};
    ++i;
    if (lv.isWord(i, "OR") && (lv.isWord(i + 1, "REPLACE") || lv.isWord(i + 1, "ALTER")))
        i += 2;
    if (!lv.isWord(i, "VIEW"))
        return {};
    ++i;
    if (lv.isWord(i, "IF") && lv.isWord(i + 1, "NOT") && lv.isWord(i + 2, "EXISTS"))
        i += 3;

    if (!lv.readQualifiedName(i, ir.schema, ir.name) || ir.name.isEmpty())
        return {};
    if (lv.isSymbol(i, "(")) {
        const size_t closeIdx = lv.skipParen(i);
        if (closeIdx >= lv.size())
            return {};
        i = closeIdx + 1;
    }
    if (lv.isWord(i, "WITH")) {
        ++i;
        while (i < lv.size() && !lv.isWord(i, "AS")) {
            if (lv.isWord(i, "SCHEMABINDING"))
                ir.schemaBound = true;
            ++i;
        }
    }
    if (!lv.isWord(i, "AS") || i + 1 >= lv.size())
        return {};
    ir.query = lv.sliceFromToken(i + 1).trimmed();
    return ir.query.isEmpty() ? ViewSpecIR{} : ir;
}

QString renderViewFromIr(const ViewSpecIR &view, const QString &targetQuery, DatabaseKind targetKind) {
    const QString name = formatQualifiedIdent(view.schema, view.name, targetKind);
    if (name.isEmpty() || targetQuery.trimmed().isEmpty())
        return {};
    return QStringLiteral("CREATE VIEW %1 AS\n%2").arg(name, targetQuery.trimmed());
}

TriggerHeaderIR parseTriggerHeaderToIr(const QString &ddl, DatabaseKind sourceKind) {
    TriggerHeaderIR ir;
    ir.sourceKind = sourceKind;
    const LexView lv(ddl, sourceKind);
    size_t i = lv.skipTsqlPreambleStart();
    if (i >= lv.size())
        return ir;

    for (size_t k = i; k < lv.size(); ++k) {
        if (lv.isIdentLike(k)) {
            const QString id = lv.identText(k).toUpper();
            if (id == QLatin1String("INSERTED") || id == QLatin1String("DELETED"))
                ir.usesRowSetPseudoTables = true;
        }
        if (lv.isSymbol(k, ":") && k + 1 < lv.size() &&
            (lv.isWord(k + 1, "NEW") || lv.isWord(k + 1, "OLD"))) {
            ir.usesOracleNewOld = true;
        }
    }

    if (!lv.isWord(i, "CREATE"))
        return ir;
    ++i;
    if (lv.isWord(i, "OR") && (lv.isWord(i + 1, "ALTER") || lv.isWord(i + 1, "REPLACE")))
        i += 2;
    if (!lv.isWord(i, "TRIGGER"))
        return ir;
    ++i;

    const bool hasIfNotExists = lv.isWord(i, "IF") && lv.isWord(i + 1, "NOT") && lv.isWord(i + 2, "EXISTS");
    if (hasIfNotExists)
        i += 3;

    if (!lv.readQualifiedName(i, ir.schema, ir.name) || ir.name.isEmpty())
        return ir;

    auto readTiming = [&](size_t &idx) -> QString {
        if (lv.isWord(idx, "AFTER") || lv.isWord(idx, "BEFORE") || lv.isWord(idx, "FOR")) {
            const QString w = lv.upper(idx++);
            return w == QLatin1String("FOR") ? QStringLiteral("AFTER") : w;
        }
        if (lv.isWord(idx, "INSTEAD") && lv.isWord(idx + 1, "OF")) {
            idx += 2;
            return QStringLiteral("INSTEAD OF");
        }
        return {};
    };
    auto readEvents = [&](size_t &idx) -> QStringList {
        QStringList evs;
        while (idx < lv.size()) {
            if (lv.isWord(idx, "INSERT") || lv.isWord(idx, "UPDATE") || lv.isWord(idx, "DELETE")) {
                evs.append(lv.upper(idx++));
                if (lv.isSymbol(idx, ",") || lv.isWord(idx, "OR")) {
                    ++idx;
                    continue;
                }
            }
            break;
        }
        return evs;
    };

    // T-SQL style: CREATE [OR ALTER] TRIGGER <trg> ON <tbl> (AFTER|BEFORE|FOR|INSTEAD OF) <events> AS <body>
    if (!hasIfNotExists && lv.isWord(i, "ON")) {
        ++i;
        if (!lv.readQualifiedName(i, ir.tableSchema, ir.tableName) || ir.tableName.isEmpty())
            return ir;
        ir.timing = readTiming(i);
        if (ir.timing.isEmpty())
            return ir;
        ir.events = readEvents(i);
        if (ir.events.isEmpty() || !lv.isWord(i, "AS") || i + 1 >= lv.size())
            return ir;
        ir.parsed = true;
        ir.rowLevel = false;
        ir.body = lowerRoutineBody(lv.sliceFromToken(i + 1), sourceKind);
        if (sourceKind == K::SQLServer)
            ir.usesRowSetPseudoTables = ir.body.usesTransitionRows;
        return ir;
    }

    // Standard SQL / Oracle / MySQL / SQLite / PG style:
    // CREATE [OR REPLACE] TRIGGER [IF NOT EXISTS] <trg> (BEFORE|AFTER|INSTEAD OF) <events> ON <tbl> [FOR EACH ROW|STATEMENT] <body>
    ir.timing = readTiming(i);
    if (ir.timing.isEmpty())
        return ir;
    ir.events = readEvents(i);
    if (ir.events.isEmpty() || !lv.isWord(i, "ON"))
        return ir;
    ++i;
    if (!lv.readQualifiedName(i, ir.tableSchema, ir.tableName) || ir.tableName.isEmpty())
        return ir;

    bool explicitRowLevel = false;
    bool rowLevelVal = true;
    if (lv.isWord(i, "FOR") && lv.isWord(i + 1, "EACH") &&
        (lv.isWord(i + 2, "ROW") || lv.isWord(i + 2, "STATEMENT"))) {
        explicitRowLevel = true;
        rowLevelVal = lv.isWord(i + 2, "ROW");
        i += 3;
    }
    if (i >= lv.size())
        return ir;
    ir.parsed = true;
    ir.rowLevel = explicitRowLevel ? rowLevelVal : !usesOracleStyleDdl(sourceKind);
    ir.body = lowerRoutineBody(lv.sliceFromToken(i), sourceKind);
    return ir;
}

QString renderTriggerFromIr(const TriggerHeaderIR &ir, DatabaseKind targetKind,
                            QStringList &notes, DdlConversionStatus &status) {
    if (!ir.parsed)
        return {};

    if (ir.sourceKind != targetKind && ir.body.usesJsonRowSerialization) {
        if (ir.usesRowSetPseudoTables)
            addIrNote(notes, QStringLiteral("语句级触发器依赖 INSERTED / DELETED 行集，须保留每条 DML 的完整前后镜像"));
        addIrNote(notes, QStringLiteral("FOR JSON 的行集聚合、NULL 字段和空行集行为需要目标库映射"));
        escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        return {};
    }

    const QString qTrg = formatQualifiedIdent(ir.schema, ir.name, targetKind);
    const QString qTbl = formatQualifiedIdent(ir.tableSchema, ir.tableName, targetKind);
    QString body = renderRoutineBody(ir.body, targetKind);
    const int bodyStmtCount = countTriggerBodyStatements(ir.body.sql, ir.sourceKind);

    if (usesOracleStyleDdl(targetKind)) {
        if (isMySqlFamily(ir.sourceKind))
            body = rewriteMysqlSetRowAssignments(body, true);
        if (!ir.usesOracleNewOld)
            body = rewriteNewOldDotToColon(body, targetKind);
        if (!startsWithBeginOrDeclare(body, targetKind))
            body = QStringLiteral("BEGIN\n  %1\nEND;").arg(body);
        if (ir.usesRowSetPseudoTables) {
            addIrNote(notes, QStringLiteral("触发器引用 INSERTED / DELETED 行集，需按目标库重写并验证多行语句的行为"));
            if (bodyStmtCount > 1) {
                addIrNote(notes, quesail::trText(QStringLiteral("检测到多语句触发器体（%1 条语句）且依赖行集过渡表，请改写为复合触发器或批处理逻辑"))
                                     .arg(bodyStmtCount));
            }
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        } else {
            if (bodyStmtCount > 1) {
                addIrNote(notes, quesail::trText(QStringLiteral("检测到多语句触发器体（%1 条语句），已保留 PL/SQL 块结构并映射行变量，请核验事务与异常语义"))
                                     .arg(bodyStmtCount));
            } else {
                addIrNote(notes, QStringLiteral("已通过触发器 IR 转换触发器头部与基础表达式，请在目标库编译验证"));
            }
            escalateIrStatus(status, DdlConversionStatus::Warning);
        }
        const bool statementLevel = !ir.rowLevel && ir.timing != QLatin1String("INSTEAD OF");
        if (targetKind == K::Dameng || usesOracleSql(targetKind))
            body = terminateDmsqlBlock(body);
        if (!ir.rowLevel && ir.timing == QLatin1String("INSTEAD OF")) {
            addIrNote(notes, QStringLiteral("目标 INSTEAD OF 触发器为行级，需核验源语句级语义"));
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        }
        return QStringLiteral("CREATE OR REPLACE TRIGGER %1\n%2 %3 ON %4\n%5\n%6")
            .arg(qTrg, ir.timing, ir.events.join(QStringLiteral(" OR ")), qTbl,
                 statementLevel ? QStringLiteral("FOR EACH STATEMENT") : QStringLiteral("FOR EACH ROW"), body);
    }

    if (targetKind == K::SQLServer) {
        if (ir.usesOracleNewOld)
            body = rewriteColonNewOldToBare(body, targetKind);
        if (bodyStmtCount > 1) {
            addIrNote(notes, quesail::trText(QStringLiteral("触发器体包含 %1 条语句，请在 SQL Server 中核验行集与事务控制")).arg(bodyStmtCount));
        }
        addIrNote(notes, QStringLiteral("已通过触发器 IR 转换为 SQL Server 语法，请核验触发器体逻辑"));
        escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        return QStringLiteral("CREATE OR ALTER TRIGGER %1 ON %2\n%3 %4\nAS\n%5")
            .arg(qTrg, qTbl, ir.timing, ir.events.join(QStringLiteral(", ")), body);
    }

    // PostgreSQL / KingbaseES / OpenGauss / GaussDB: emit PL/pgSQL trigger function + CREATE TRIGGER ... EXECUTE FUNCTION
    if (isPostgresFamily(targetKind)) {
        if (ir.usesOracleNewOld)
            body = rewriteColonNewOldToBare(body, targetKind);
        if (isMySqlFamily(ir.sourceKind))
            body = rewriteMysqlSetRowAssignments(body, false);

        const QString qFn = appendSuffixToQualifiedIdent(ir.schema, ir.name, QStringLiteral("_fn"), targetKind);
        const QString fnBody = ensurePgTriggerFunctionBody(body, ir.rowLevel, ir.events);

        QString referencingClause;
        if (ir.usesRowSetPseudoTables) {
            if (!ir.rowLevel && ir.timing == QLatin1String("AFTER") && ir.events.size() == 1) {
                const QString ev = ir.events.first().toUpper();
                if (ev == QLatin1String("INSERT"))
                    referencingClause = QStringLiteral("REFERENCING NEW TABLE AS inserted\n");
                else if (ev == QLatin1String("DELETE"))
                    referencingClause = QStringLiteral("REFERENCING OLD TABLE AS deleted\n");
                else if (ev == QLatin1String("UPDATE"))
                    referencingClause = QStringLiteral("REFERENCING OLD TABLE AS deleted NEW TABLE AS inserted\n");
            }
            if (!referencingClause.isEmpty()) {
                addIrNote(notes, quesail::trText(QStringLiteral("语句级触发器依赖 INSERTED / DELETED 行集，已映射为过渡表（%1），请核验行集引用与并发语义"))
                                     .arg(referencingClause.trimmed()));
                if (bodyStmtCount > 1) {
                    addIrNote(notes, quesail::trText(QStringLiteral("检测到多语句触发器体（%1 条语句），请核验 PL/pgSQL 触发函数异常处理与事务边界"))
                                         .arg(bodyStmtCount));
                    escalateIrStatus(status, DdlConversionStatus::ManualRequired);
                } else {
                    escalateIrStatus(status, DdlConversionStatus::Warning);
                }
            } else {
                addIrNote(notes, QStringLiteral("触发器引用 INSERTED / DELETED 行集，多事件或非 AFTER 语句级触发器无法直接使用 REFERENCING 过渡表，请拆分为单事件 AFTER STATEMENT 触发器或改用 NEW/OLD 行变量"));
                if (bodyStmtCount > 1) {
                    addIrNote(notes, quesail::trText(QStringLiteral("检测到多语句触发器体（%1 条语句），请拆分后逐一验证"))
                                         .arg(bodyStmtCount));
                }
                escalateIrStatus(status, DdlConversionStatus::ManualRequired);
            }
        } else if (ir.sourceKind != targetKind) {
            if (bodyStmtCount > 1) {
                addIrNote(notes, quesail::trText(QStringLiteral("检测到多语句触发器体（%1 条语句），已拆分为 PL/pgSQL 触发函数与触发器定义，请核验返回值与异常逻辑"))
                                     .arg(bodyStmtCount));
            } else {
                addIrNote(notes, QStringLiteral("已通过触发器 IR 拆分为 PL/pgSQL 触发函数与 CREATE TRIGGER 定义，请在目标库编译验证"));
            }
            escalateIrStatus(status, DdlConversionStatus::Warning);
        }

        const QString fnDdl = QStringLiteral("CREATE OR REPLACE FUNCTION %1()\nRETURNS TRIGGER\nLANGUAGE plpgsql\nAS $$\n%2\n$$;")
                                  .arg(qFn, fnBody);
        const QString trgDdl = QStringLiteral("CREATE TRIGGER %1\n%2 %3 ON %4\n%5FOR EACH %6\nEXECUTE FUNCTION %7();")
                                   .arg(qTrg,
                                        ir.timing,
                                        ir.events.join(QStringLiteral(" OR ")),
                                        qTbl,
                                        referencingClause,
                                        ir.rowLevel ? QStringLiteral("ROW") : QStringLiteral("STATEMENT"),
                                        qFn);
        return fnDdl + QStringLiteral("\n\n") + trgDdl;
    }

    // MySQL / OceanBase (MySQL mode) / SQLite
    if (ir.usesOracleNewOld)
        body = rewriteColonNewOldToBare(body, targetKind);
    if (isMySqlFamily(targetKind)) {
        if (!ir.rowLevel || ir.usesRowSetPseudoTables) {
            addIrNote(notes, QStringLiteral("MySQL / OceanBase (MySQL 模式) 仅支持行级触发器 (FOR EACH ROW) 与 NEW/OLD 行变量，不支持语句级 INSERTED / DELETED 过渡表"));
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        }
        if (ir.events.size() > 1) {
            addIrNote(notes, quesail::trText(QStringLiteral("目标方言单条 CREATE TRIGGER 仅支持单一 DML 事件（当前为 %1），请拆分为独立触发器"))
                                 .arg(ir.events.join(QStringLiteral(", "))));
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        }
        if (ir.timing == QLatin1String("INSTEAD OF")) {
            addIrNote(notes, QStringLiteral("目标方言不支持 INSTEAD OF 触发器，请改写为 BEFORE/AFTER 行级触发器"));
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        }
        if (bodyStmtCount > 1) {
            addIrNote(notes, quesail::trText(QStringLiteral("触发器体包含 %1 条语句，请在 MySQL/OceanBase 中核验 BEGIN ... END 复合块与分号界定"))
                                 .arg(bodyStmtCount));
            escalateIrStatus(status, DdlConversionStatus::Warning);
        }
    }
    if (ir.sourceKind != targetKind && status == DdlConversionStatus::AutoSuccess) {
        addIrNote(notes, QStringLiteral("跨方言触发器已通过统一 IR 转换头部结构，请在目标库编译验证"));
        escalateIrStatus(status, DdlConversionStatus::ManualRequired);
    }
    return QStringLiteral("CREATE TRIGGER %1\n%2 %3 ON %4\nFOR EACH ROW\n%5")
        .arg(qTrg, ir.timing, ir.events.join(QStringLiteral(" OR ")), qTbl, body);
}

RoutineHeaderIR parseRoutineHeaderToIr(const QString &ddl, DatabaseKind sourceKind, bool isFunction) {
    RoutineHeaderIR ir;
    ir.isFunction = isFunction;
    ir.sourceKind = sourceKind;

    const LexView lv(ddl, sourceKind);
    size_t i = lv.skipTsqlPreambleStart();
    if (!lv.isWord(i, "CREATE"))
        return ir;
    ++i;
    if (lv.isWord(i, "OR") && (lv.isWord(i + 1, "ALTER") || lv.isWord(i + 1, "REPLACE")))
        i += 2;

    if (lv.isWord(i, "FUNCTION")) {
        ir.isFunction = true;
    } else if (lv.isWord(i, "PROCEDURE") || lv.isWord(i, "PROC")) {
        ir.isFunction = false;
    } else {
        return ir;
    }
    ++i;
    if (lv.isWord(i, "IF") && lv.isWord(i + 1, "NOT") && lv.isWord(i + 2, "EXISTS"))
        i += 3;

    if (!lv.readQualifiedName(i, ir.schema, ir.name) || ir.name.isEmpty())
        return ir;

    const size_t scanStart = i;
    size_t introIdx = lv.size();
    int depth = 0;
    for (size_t k = scanStart; k < lv.size(); ++k) {
        if (lv.isSymbol(k, "(")) {
            ++depth;
        } else if (lv.isSymbol(k, ")")) {
            if (depth > 0)
                --depth;
        } else if (depth == 0 && (lv.isWord(k, "AS") || lv.isWord(k, "IS") || lv.isWord(k, "BEGIN"))) {
            introIdx = k;
            break;
        }
    }
    if (introIdx >= lv.size())
        return ir;

    size_t bodyTokStart = lv.isWord(introIdx, "BEGIN") ? introIdx : introIdx + 1;
    if (bodyTokStart >= lv.size())
        return ir;

    ir.parsed = true;
    QString body = lv.sliceFromToken(bodyTokStart).trimmed();

    size_t paramStart = scanStart;
    size_t paramEnd = introIdx;
    if (lv.isSymbol(scanStart, "(")) {
        const size_t closeIdx = lv.skipParen(scanStart);
        if (closeIdx < introIdx) {
            paramStart = scanStart + 1;
            paramEnd = closeIdx;
            for (size_t k = closeIdx + 1; k < introIdx; ++k) {
                if ((lv.isWord(k, "RETURNS") || lv.isWord(k, "RETURN")) && k + 1 < introIdx) {
                    size_t retEnd = k + 2;
                    if (retEnd < introIdx && lv.isSymbol(retEnd, "(")) {
                        const size_t rc = lv.skipParen(retEnd);
                        if (rc < introIdx)
                            retEnd = rc + 1;
                    }
                    ir.returnType = lv.sliceTokens(k + 1, retEnd).simplified();
                    break;
                }
            }
        }
    } else {
        for (size_t k = scanStart; k < introIdx; ++k) {
            if ((lv.isWord(k, "RETURNS") || lv.isWord(k, "RETURN")) && k + 1 < introIdx) {
                size_t retEnd = k + 2;
                if (retEnd < introIdx && lv.isSymbol(retEnd, "(")) {
                    const size_t rc = lv.skipParen(retEnd);
                    if (rc < introIdx)
                        retEnd = rc + 1;
                }
                ir.returnType = lv.sliceTokens(k + 1, retEnd).simplified();
                paramEnd = k;
                break;
            }
        }
    }

    auto parseParamSlice = [&](size_t s, size_t e) {
        if (s >= e)
            return;
        RoutineParamIR param;
        param.mode = QStringLiteral("IN");

        const bool isTsqlAt = lv.raw(s).startsWith(QLatin1Char('@'));
        if (isTsqlAt) {
            size_t k = s;
            if (lv.isSymbol(k, "@") && k + 1 < e && lv.sig[k + 1].kind == sql::TokenKind::Word) {
                param.name = lv.raw(k + 1);
                k += 2;
            } else {
                param.name = lv.raw(k).mid(1);
                ++k;
            }
            if (param.name.isEmpty()) {
                ir.hasComplexControlFlow = true;
                return;
            }
            if (k < e && lv.isWord(k, "AS"))
                ++k;
            QString tSch, tNm;
            const size_t typeStart = k;
            if (!lv.readQualifiedName(k, tSch, tNm, 2)) {
                ir.hasComplexControlFlow = true;
                return;
            }
            if (k < e && lv.isSymbol(k, "(")) {
                const size_t rc = lv.skipParen(k);
                if (rc < e)
                    k = rc + 1;
            }
            param.sourceType = lv.sliceTokens(typeStart, k).simplified();

            std::optional<size_t> eqPos;
            bool unexpectedTail = false;
            for (size_t t = k; t < e; ++t) {
                if (lv.isWord(t, "OUT") || lv.isWord(t, "OUTPUT")) {
                    param.mode = QStringLiteral("IN OUT");
                } else if (lv.isWord(t, "READONLY")) {
                    param.readOnly = true;
                } else if (lv.isSymbol(t, "=") && !eqPos) {
                    eqPos = t;
                    break;
                } else {
                    unexpectedTail = true;
                }
            }
            if (eqPos) {
                size_t defEnd = e;
                while (defEnd > *eqPos + 1 &&
                       (lv.isWord(defEnd - 1, "OUTPUT") || lv.isWord(defEnd - 1, "OUT") ||
                        lv.isWord(defEnd - 1, "READONLY"))) {
                    if (lv.isWord(defEnd - 1, "READONLY"))
                        param.readOnly = true;
                    else
                        param.mode = QStringLiteral("IN OUT");
                    --defEnd;
                }
                if (defEnd > *eqPos + 1)
                    param.defaultValue = lv.sliceTokens(*eqPos + 1, defEnd).trimmed();
            } else if (unexpectedTail) {
                ir.hasComplexControlFlow = true;
            }
            ir.params.push_back(std::move(param));
            return;
        }

        // Standard / Oracle / PostgreSQL / MySQL parameter
        size_t k = s;
        if (!lv.isIdentLike(k))
            return;
        param.name = lv.identText(k++);
        if (k < e && lv.isWord(k, "IN") && k + 1 < e && lv.isWord(k + 1, "OUT")) {
            param.mode = QStringLiteral("IN OUT");
            k += 2;
        } else if (k < e && lv.isWord(k, "INOUT")) {
            param.mode = QStringLiteral("IN OUT");
            ++k;
        } else if (k < e && lv.isWord(k, "OUT")) {
            param.mode = QStringLiteral("OUT");
            ++k;
        } else if (k < e && lv.isWord(k, "IN")) {
            param.mode = QStringLiteral("IN");
            ++k;
        }
        if (k >= e || lv.sig[k].kind != sql::TokenKind::Word)
            return;
        const size_t typeStart = k++;
        if (k < e && lv.isSymbol(k, "(")) {
            const size_t rc = lv.skipParen(k);
            if (rc < e)
                k = rc + 1;
        }
        param.sourceType = lv.sliceTokens(typeStart, k).simplified();
        if (k + 1 <= e && (lv.isWord(k, "DEFAULT") || lv.isSymbol(k, ":=")) && k + 1 < e)
            param.defaultValue = lv.sliceTokens(k + 1, e).trimmed();
        ir.params.push_back(std::move(param));
    };

    if (paramStart < paramEnd) {
        size_t itemStart = paramStart;
        int pDepth = 0;
        for (size_t k = paramStart; k < paramEnd; ++k) {
            if (lv.isSymbol(k, "(")) {
                ++pDepth;
            } else if (lv.isSymbol(k, ")")) {
                if (pDepth > 0)
                    --pDepth;
            } else if (pDepth == 0 && lv.isSymbol(k, ",")) {
                parseParamSlice(itemStart, k);
                itemStart = k + 1;
            }
        }
        parseParamSlice(itemStart, paramEnd);
    }

    for (size_t k = scanStart; k < lv.size(); ++k) {
        if (lv.isWord(k, "READONLY") || lv.isWord(k, "TRY") || lv.isWord(k, "CATCH") ||
            lv.isWord(k, "THROW") || lv.isWord(k, "RAISERROR") || lv.isWord(k, "SCOPE_IDENTITY") ||
            lv.isWord(k, "FORALL") ||
            (lv.isWord(k, "OUTPUT") && k + 1 < lv.size() && lv.isWord(k + 1, "INSERTED")) ||
            (lv.isWord(k, "PIPE") && k + 1 < lv.size() && lv.isWord(k + 1, "ROW")) ||
            (lv.isWord(k, "BULK") && k + 1 < lv.size() && lv.isWord(k + 1, "COLLECT"))) {
            ir.hasComplexControlFlow = true;
            break;
        }
    }

    ir.body = lowerRoutineBody(body, sourceKind);
    ir.hasComplexControlFlow |= ir.body.usesExceptionHandling || ir.body.usesTransactionControl ||
                                ir.body.readsGeneratedIdentity || ir.body.usesJsonRowSerialization;
    return ir;
}

QString renderRoutineFromIr(const RoutineHeaderIR &ir, DatabaseKind targetKind,
                            QStringList &notes, DdlConversionStatus &status) {
    if (!ir.parsed || ir.name.trimmed().isEmpty())
        return {};

    const QString qName = formatQualifiedIdent(ir.schema, ir.name, targetKind);
    const QString kindWord = ir.isFunction ? QStringLiteral("FUNCTION") : QStringLiteral("PROCEDURE");
    QString body = renderRoutineBody(ir.body, targetKind);

    QSet<QString> paramNames;
    for (const auto &p : ir.params)
        paramNames.insert(p.name.toLower());

    if (ir.sourceKind == K::SQLServer && targetKind != K::SQLServer) {
        {
            const LexView lv(body, K::SQLServer);
            std::vector<ByteEdit> edits;
            for (size_t i = 0; i < lv.size(); ++i) {
                const QString tok = lv.raw(i);
                if (tok.size() >= 2 && tok.startsWith(QLatin1Char('@')) && tok[1] != QLatin1Char('@') &&
                    (tok[1].isLetter() || tok[1] == QLatin1Char('_'))) {
                    const QString n = tok.mid(1);
                    const QString rep = (paramNames.contains(n.toLower()) ? QStringLiteral("p_") : QStringLiteral("v_")) + n;
                    edits.push_back({lv.sig[i].begin, lv.sig[i].end, rep});
                }
            }
            body = applyByteEdits(lv.bytes, std::move(edits));
        }
        {
            const LexView lv(body, targetKind);
            std::vector<ByteEdit> edits;
            for (size_t i = 0; i + 2 < lv.size(); ++i) {
                if (lv.isWord(i, "SET") && lv.sig[i + 1].kind == sql::TokenKind::Word &&
                    lv.isSymbol(i + 2, "=")) {
                    const QString varName = lv.raw(i + 1);
                    if (varName.startsWith(QStringLiteral("v_"), Qt::CaseInsensitive) ||
                        varName.startsWith(QStringLiteral("p_"), Qt::CaseInsensitive)) {
                        edits.push_back({lv.sig[i].begin, lv.sig[i + 2].end,
                                         varName + QStringLiteral(" :=")});
                        i += 2;
                    }
                }
            }
            body = applyByteEdits(lv.bytes, std::move(edits));
        }
    }

    QStringList renderedParams;
    for (const auto &p : ir.params) {
        const QString mappedType = mapColumnTypeBetweenDialects(p.sourceType, ir.sourceKind, targetKind);
        const QString paramIdent = (targetKind == K::SQLServer)
                                       ? (QStringLiteral("@") + p.name)
                                       : ((ir.sourceKind == K::SQLServer) ? (QStringLiteral("p_") + p.name) : quoteIdentifier(p.name, targetKind));
        QString defClause;
        if (!p.defaultValue.isEmpty()) {
            const QString renderedDef = renderDefaultExprFromIr(parseDefaultExprToIr(p.defaultValue, ir.sourceKind), targetKind);
            if (!renderedDef.isEmpty())
                defClause = (targetKind == K::SQLServer ? QStringLiteral(" = ") : QStringLiteral(" DEFAULT ")) + renderedDef;
        }
        if (targetKind == K::SQLServer) {
            const QString mod = (p.mode == QLatin1String("IN")) ? QString{} : QStringLiteral(" OUTPUT");
            renderedParams.append(QStringLiteral("  %1 %2%3%4").arg(paramIdent, mappedType, defClause, mod));
        } else {
            const QString mod = isMySqlFamily(targetKind)
                                    ? (p.mode == QLatin1String("IN OUT") ? QStringLiteral("INOUT") : p.mode)
                                    : p.mode;
            renderedParams.append(QStringLiteral("  %1 %2 %3%4").arg(paramIdent, mod, mappedType, defClause));
        }
    }

    if (ir.sourceKind != targetKind && ir.hasComplexControlFlow) {
        if (std::any_of(ir.params.cbegin(), ir.params.cend(), [](const auto &param) { return param.readOnly; }))
            addIrNote(notes, QStringLiteral("表值参数 TVP READONLY 需要目标端行集输入及调用接口映射"));
        if (ir.body.usesExceptionHandling || ir.body.usesTransactionControl)
            addIrNote(notes, QStringLiteral("例程的异常传播和事务回滚边界需要目标库映射"));
        if (ir.body.readsGeneratedIdentity)
            addIrNote(notes, QStringLiteral("生成主键必须绑定到当前 INSERT，需保留作用域及并发语义"));
        if (ir.body.usesJsonRowSerialization)
            addIrNote(notes, QStringLiteral("FOR JSON 的序列化语义需要目标库映射"));
        if (notes.isEmpty())
            addIrNote(notes, QStringLiteral("例程包含需要目标库映射的控制流或参数声明"));
        escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        if (ir.body.usesExceptionHandling || ir.body.usesTransactionControl ||
            ir.body.readsGeneratedIdentity || ir.body.usesJsonRowSerialization)
            return {};
    } else if (ir.sourceKind != targetKind) {
        addIrNote(notes, QStringLiteral("已通过例程 IR 转换参数签名与基础表达式，请在目标库编译验证"));
        escalateIrStatus(status, DdlConversionStatus::Warning);
    }

    if (!startsWithBeginOrDeclare(body, targetKind))
        body = QStringLiteral("BEGIN\n  %1\nEND;").arg(body);

    const QString paramBlock = renderedParams.isEmpty()
                                   ? QString{}
                                   : QStringLiteral(" (\n%1\n)").arg(renderedParams.join(QStringLiteral(",\n")));

    if (usesOracleStyleDdl(targetKind)) {
        const QString retClause = (ir.isFunction && !ir.returnType.isEmpty())
                                      ? QStringLiteral(" RETURN %1").arg(mapColumnTypeBetweenDialects(ir.returnType, ir.sourceKind, targetKind))
                                      : QString{};
        if (targetKind == K::Dameng) {
            const LexView lv(body, targetKind);
            std::vector<ByteEdit> edits;
            for (size_t i = 0; i + 3 < lv.size(); ++i) {
                if (lv.isWord(i, "TOP") && lv.isSymbol(i + 1, "(") &&
                    lv.sig[i + 2].kind == sql::TokenKind::Word && lv.isSymbol(i + 3, ")")) {
                    edits.push_back({lv.sig[i].begin, lv.sig[i + 3].end,
                                     QStringLiteral("TOP ") + lv.raw(i + 2)});
                    i += 3;
                }
            }
            body = applyByteEdits(lv.bytes, std::move(edits));
            body = terminateDmsqlBlock(body);
        }
        return QStringLiteral("CREATE OR REPLACE %1 %2%3%4\nAS\n%5").arg(kindWord, qName, paramBlock, retClause, body);
    }
    if (usesPostgresStyleDdl(targetKind)) {
        const QString retClause = (ir.isFunction && !ir.returnType.isEmpty())
                                      ? QStringLiteral(" RETURNS %1").arg(mapColumnTypeBetweenDialects(ir.returnType, ir.sourceKind, targetKind))
                                      : QString{};
        return QStringLiteral("CREATE OR REPLACE %1 %2%3%4\nLANGUAGE plpgsql\nAS $$\n%5\n$$;").arg(kindWord, qName, paramBlock, retClause, body);
    }
    if (targetKind == K::SQLServer) {
        const QString retClause = (ir.isFunction && !ir.returnType.isEmpty())
                                      ? QStringLiteral(" RETURNS %1").arg(mapColumnTypeBetweenDialects(ir.returnType, ir.sourceKind, targetKind))
                                      : QString{};
        return QStringLiteral("CREATE OR ALTER %1 %2%3%4\nAS\n%5").arg(kindWord, qName, paramBlock, retClause, body);
    }
    return QStringLiteral("CREATE %1 %2%3\n%4").arg(kindWord, qName, paramBlock, body);
}

QString lowerPortableQueryFunctionsForCompilerIr(const QString &querySql,
                                                 DatabaseKind sourceKind,
                                                 DatabaseKind targetKind,
                                                 QStringList &notes,
                                                 DdlConversionStatus &status) {
    Q_UNUSED(status);
    QString sql = querySql.trimmed();
    if (sql.isEmpty())
        return {};
    if (isMySqlFamily(sourceKind) || isSqliteFamily(sourceKind)) {
        const LexView lv(sql, sourceKind);
        std::vector<ByteEdit> edits;
        for (size_t i = 0; i + 1 < lv.size(); ++i) {
            if (lv.isWord(i, "IFNULL") && lv.isSymbol(i + 1, "(")) {
                edits.push_back({lv.sig[i].begin, lv.sig[i + 1].end, QStringLiteral("COALESCE(")});
                ++i;
            }
        }
        sql = applyByteEdits(lv.bytes, std::move(edits));
    }
    const RoutineBodyIR body = lowerRoutineBody(sql, sourceKind);
    sql = body.sql;
    for (auto it = body.temporalCalls.crbegin(); it != body.temporalCalls.crend(); ++it)
        sql.replace(it->offset, it->length, renderDefaultExprFromIr(it->expression, targetKind));
    if (sql.trimmed() != querySql.trimmed()) {
        addIrNote(notes, QStringLiteral("已通过查询函数 IR 规范化可移植函数调用后交由 SQL 编译器降级"));
    }
    return sql.trimmed();
}

} // namespace quesail
