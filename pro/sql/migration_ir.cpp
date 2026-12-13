#include "quesail/migration_ir.hpp"

#include "quesail/database_sql.hpp"

#include <QRegularExpression>
#include <QSet>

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
        if ((previous == QLatin1String("FROM") || previous == QLatin1String("JOIN")) &&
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

template <typename Fn>
QString transformCodeOutsideStrings(const QString &sql, Fn fn) {
    QString out;
    out.reserve(sql.size());
    int pos = 0;
    const int len = sql.size();
    while (pos < len) {
        const int nextQuote = sql.indexOf(QLatin1Char('\''), pos);
        if (nextQuote < 0) {
            out.append(fn(sql.mid(pos)));
            break;
        }
        if (nextQuote > pos)
            out.append(fn(sql.mid(pos, nextQuote - pos)));
        int endQuote = nextQuote + 1;
        while (endQuote < len) {
            if (sql[endQuote] == QLatin1Char('\'')) {
                if (endQuote + 1 < len && sql[endQuote + 1] == QLatin1Char('\''))
                    endQuote += 2;
                else {
                    ++endQuote;
                    break;
                }
            } else {
                ++endQuote;
            }
        }
        out.append(sql.mid(nextQuote, endQuote - nextQuote));
        pos = endQuote;
    }
    return out;
}

QString replaceRegexOutsideStrings(const QString &sql, const QRegularExpression &rx,
                                   const std::function<QString(const QRegularExpressionMatch &)> &replacer,
                                   bool *changedOut = nullptr) {
    if (changedOut)
        *changedOut = false;
    return transformCodeOutsideStrings(sql, [&](const QString &segment) -> QString {
        QString rebuilt;
        int last = 0;
        for (auto it = rx.globalMatch(segment); it.hasNext();) {
            const auto m = it.next();
            rebuilt.append(segment.mid(last, m.capturedStart() - last));
            const QString rep = replacer(m);
            if (rep != m.captured(0) && changedOut)
                *changedOut = true;
            rebuilt.append(rep);
            last = m.capturedEnd();
        }
        rebuilt.append(segment.mid(last));
        return rebuilt;
    });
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
        case DdlConversionStatus::ManualRequired: return 2;
        case DdlConversionStatus::ManuallyEdited: return 3;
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
        static const QRegularExpression noCountRx(
            QStringLiteral(R"(\bSET\s+NOCOUNT\s+(?:ON|OFF)\b\s*;?)"),
            QRegularExpression::CaseInsensitiveOption);
        text = replaceRegexOutsideStrings(text, noCountRx, [](const QRegularExpressionMatch &) { return QString{}; });
        static const QRegularExpression isNullRx(
            QStringLiteral(R"(\bISNULL\s*\()"), QRegularExpression::CaseInsensitiveOption);
        text = replaceRegexOutsideStrings(text, isNullRx, [](const QRegularExpressionMatch &) {
            return QStringLiteral("COALESCE(");
        });
    }
    if (usesOracleStyleDdl(sourceKind)) {
        static const QRegularExpression nvlRx(QStringLiteral(R"(\bNVL\s*\()"),
                                              QRegularExpression::CaseInsensitiveOption);
        text = replaceRegexOutsideStrings(text, nvlRx, [](const QRegularExpressionMatch &) {
            return QStringLiteral("COALESCE(");
        });
    }
    body.sql = text.trimmed();
    if (sourceKind != K::SQLServer && !usesOracleStyleDdl(sourceKind) && !usesPostgresStyleDdl(sourceKind))
        return body;

    static const QRegularExpression tsqlTimeCallRx(
        QStringLiteral(R"(\b(?:GETDATE|SYSDATETIME|GETUTCDATE|SYSUTCDATETIME)\s*\(\s*\))"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression oracleTimeCallRx(
        QStringLiteral(R"(\b(?:SYSDATE|SYSTIMESTAMP)\b)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression nonExecLiteralRx(
        QStringLiteral(R"sql('(?:''|[^'])*'|--[^\r\n]*|/\*[\s\S]*?\*/)sql"));
    static const QRegularExpression quotedIdentRx(
        QStringLiteral(R"sql("(?:""|[^"])*"|\[(?:[^\]]|\]\])*\])sql"));

    QVector<QPair<int, int>> nonExecSpans;
    QString mask = body.sql;
    for (auto it = nonExecLiteralRx.globalMatch(body.sql); it.hasNext();) {
        const auto m = it.next();
        nonExecSpans.append({static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedEnd())});
        mask.replace(m.capturedStart(), m.capturedLength(), QString(m.capturedLength(), QLatin1Char(' ')));
    }
    for (auto it = quotedIdentRx.globalMatch(mask); it.hasNext();) {
        const auto m = it.next();
        mask.replace(m.capturedStart(), m.capturedLength(), QString(m.capturedLength(), QLatin1Char(' ')));
    }

    auto insideNonExec = [&](int pos) {
        for (const auto &span : nonExecSpans) {
            if (pos >= span.first && pos < span.second)
                return true;
        }
        return false;
    };
    auto overlapsExisting = [&](int start, int length) {
        const int end = start + length;
        for (const auto &c : body.temporalCalls) {
            if (start < c.offset + c.length && end > c.offset)
                return true;
        }
        return false;
    };

    // Sequence expressions inside routine bodies (NEXT VALUE FOR / nextval('...') / qual.NEXTVAL)
    static const QRegularExpression routineSeqRx(
        QStringLiteral(
            R"sql((?:\bNEXT\s+VALUE\s+FOR\s+(?:(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[A-Za-z_][\w$#]*)\s*\.\s*)?(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[A-Za-z_][\w$#]*)|\bnextval\s*\(\s*\(*\s*'(?:''|[^'])*'(?:\s*::[A-Za-z_][A-Za-z0-9_ ()\[\]"]*)?\s*\)*\s*\)|(?:(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[A-Za-z_][\w$#]*)\s*\.\s*){1,2}"?NEXTVAL"?\b))sql"),
        QRegularExpression::CaseInsensitiveOption);
    for (auto it = routineSeqRx.globalMatch(body.sql); it.hasNext();) {
        const auto m = it.next();
        const int start = static_cast<int>(m.capturedStart());
        const int len = static_cast<int>(m.capturedLength());
        if (insideNonExec(start) || overlapsExisting(start, len))
            continue;
        const QString rawExpr = body.sql.mid(start, len);
        const DefaultExprIR ir = parseDefaultExprToIr(rawExpr, sourceKind);
        if (ir.kind == DefaultExprKind::SequenceNextVal)
            body.temporalCalls.append({start, len, ir});
    }

    if (sourceKind == K::SQLServer || usesOracleStyleDdl(sourceKind)) {
        const auto &timeCallRx = sourceKind == K::SQLServer ? tsqlTimeCallRx : oracleTimeCallRx;
        auto calls = timeCallRx.globalMatch(mask);
        while (calls.hasNext()) {
            const auto call = calls.next();
            const int start = static_cast<int>(call.capturedStart());
            const int len = static_cast<int>(call.capturedLength());
            if (overlapsExisting(start, len))
                continue;
            body.temporalCalls.append({start, len, parseDefaultExprToIr(call.captured(), sourceKind)});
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
    static const QRegularExpression endRx(
        QStringLiteral(R"(\bEND\s*;?\s*$)"), QRegularExpression::CaseInsensitiveOption);
    const auto end = endRx.match(body);
    if (end.hasMatch()) {
        QString beforeEnd = body.left(end.capturedStart()).trimmed();
        if (beforeEnd.endsWith(QStringLiteral("BEGIN"), Qt::CaseInsensitive))
            beforeEnd += QStringLiteral("\n  NULL;");
        else if (!beforeEnd.endsWith(QLatin1Char(';')))
            beforeEnd += QLatin1Char(';');
        return beforeEnd + QStringLiteral("\nEND;");
    }
    body = body.trimmed();
    if (!body.endsWith(QLatin1Char(';')))
        body += QLatin1Char(';');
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

    // Strip PostgreSQL explicit type casts on literals/sequences (e.g. 'active'::character varying, nextval('s'::regclass)).
    static const QRegularExpression pgCastRx(
        QStringLiteral(R"(::[A-Za-z_][A-Za-z0-9_ ]*(?:\([^)]*\))?(?:\[\])*)"));
    if (isPostgresFamily(sourceKind) || work.contains(QStringLiteral("::")))
        work.remove(pgCastRx);
    work = stripOuterBalancedParens(work);

    // 1. Sequence NEXTVAL defaults across dialects
    static const QRegularExpression sqlServerNextValRx(
        QStringLiteral("^NEXT\\s+VALUE\\s+FOR\\s+(.+)$"), QRegularExpression::CaseInsensitiveOption);
    if (const auto m = sqlServerNextValRx.match(work); m.hasMatch()) {
        const auto [sch, seq] = splitQualifiedNameParts(m.captured(1));
        if (!seq.isEmpty()) {
            ir.kind = DefaultExprKind::SequenceNextVal;
            ir.sequenceSchema = sch;
            ir.sequenceName = seq;
            return ir;
        }
    }

    static const QRegularExpression pgNextValRx(
        QStringLiteral(R"(^nextval\s*\(\s*\(*\s*'((?:''|[^'])*)'\s*\)*\s*\)$)"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = pgNextValRx.match(work); m.hasMatch()) {
        QString seqText = m.captured(1);
        seqText.replace(QStringLiteral("''"), QStringLiteral("'"));
        const auto [sch, seq] = splitQualifiedNameParts(seqText);
        if (!seq.isEmpty()) {
            ir.kind = DefaultExprKind::SequenceNextVal;
            ir.sequenceSchema = sch;
            ir.sequenceName = seq;
            return ir;
        }
    }

    static const QRegularExpression oraNextValRx(
        QStringLiteral(R"(^(.+)\."?NEXTVAL"?$)"), QRegularExpression::CaseInsensitiveOption);
    if (const auto m = oraNextValRx.match(work); m.hasMatch()) {
        const auto [sch, seq] = splitQualifiedNameParts(m.captured(1));
        if (!seq.isEmpty()) {
            ir.kind = DefaultExprKind::SequenceNextVal;
            ir.sequenceSchema = sch;
            ir.sequenceName = seq;
            return ir;
        }
    }

    // 2. UUID generation functions
    const QString upper = work.toUpper();
    if (upper.contains(QStringLiteral("SYS_GUID")) ||
        upper.contains(QStringLiteral("NEWID(")) || upper.contains(QStringLiteral("NEWSEQUENTIALID(")) ||
        upper.contains(QStringLiteral("GEN_RANDOM_UUID")) || upper.contains(QStringLiteral("UUID("))) {
        ir.kind = DefaultExprKind::Uuid;
        ir.value = work;
        return ir;
    }

    // 3. Temporal keywords / functions
    static const QRegularExpression emptyCallRx(QStringLiteral(R"(\s*\(\s*\)$)"));
    QString timeFunction = upper;
    timeFunction.replace(emptyCallRx, QStringLiteral("()"));
    if (sourceKind == K::SQLServer && (timeFunction == QLatin1String("SYSUTCDATETIME()") ||
                                      timeFunction == QLatin1String("GETUTCDATE()"))) {
        ir.kind = DefaultExprKind::CurrentUtcTimestamp;
        return ir;
    }
    if (timeFunction == QLatin1String("GETUTCDATE()") || timeFunction == QLatin1String("SYSUTCDATETIME()")) {
        ir.kind = DefaultExprKind::CurrentUtcTimestamp;
        return ir;
    }
    if (timeFunction == QLatin1String("CURRENT_TIMESTAMP") || timeFunction == QLatin1String("CURRENT_TIMESTAMP()") ||
        timeFunction == QLatin1String("NOW()") || timeFunction == QLatin1String("GETDATE()") ||
        timeFunction == QLatin1String("SYSDATETIME()") || timeFunction == QLatin1String("SYSDATETIMEOFFSET()") ||
        timeFunction == QLatin1String("SYSDATE") || timeFunction == QLatin1String("SYSTIMESTAMP") ||
        timeFunction == QLatin1String("LOCALTIMESTAMP")) {
        ir.kind = DefaultExprKind::CurrentTimestamp;
        return ir;
    }
    if (upper == QLatin1String("CURRENT_DATE") || upper == QLatin1String("CURRENT_DATE()")) {
        ir.kind = DefaultExprKind::CurrentDate;
        return ir;
    }
    if (upper == QLatin1String("CURRENT_TIME") || upper == QLatin1String("CURRENT_TIME()")) {
        ir.kind = DefaultExprKind::CurrentTime;
        return ir;
    }

    // 4. Literals (numbers, booleans, NULL, quoted strings) or general expression
    if (sourceKind == K::SQLServer)
        work = stripSqlServerUnicodePrefix(work);

    static const QRegularExpression simpleLiteralRx(
        QStringLiteral("^(?:-?\\d+(?:\\.\\d+)?|'(?:''|[^'])*'|NULL|TRUE|FALSE)$"),
        QRegularExpression::CaseInsensitiveOption);
    if (simpleLiteralRx.match(work).hasMatch()) {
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
        if (warnings) {
            warnings->append(QStringLiteral("字段 %1 的默认值表达式「%2」依赖源库函数，已在目标 DDL 中省略")
                                 .arg(colName, ir.rawSource));
        }
        return {};
    case DefaultExprKind::SequenceNextVal: {
        const QString qSeq = formatQualifiedIdent(ir.sequenceSchema, ir.sequenceName, targetKind);
        if (qSeq.isEmpty())
            return {};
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
            warnings->append(QStringLiteral("字段 %1 的默认值表达式「%2」依赖序列函数，目标库不支持并在 DDL 中省略")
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

    static const QRegularExpression headRx(
        QStringLiteral("^\\s*(?:CREATE(?:\\s+OR\\s+REPLACE)?|ALTER)\\s+SEQUENCE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?((?:(?:[`\"\\[]?[^`\"\\[\\].\\s;]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s;]+[`\"\\]]?)([\\s\\S]*)$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch hm = headRx.match(trimmed);
    if (!hm.hasMatch())
        return spec;

    const auto [sch, seq] = splitQualifiedNameParts(hm.captured(1));
    if (seq.isEmpty())
        return spec;

    spec.parsed = true;
    spec.schema = sch;
    spec.name = seq;
    QString rest = hm.captured(2);
    if (rest.endsWith(QLatin1Char(';')))
        rest.chop(1);

    if (const auto m = QRegularExpression(
            QStringLiteral("\\bAS\\s+(BIGINT|INTEGER|INT|SMALLINT|TINYINT|NUMBER(?:\\s*\\([^)]*\\))?|NUMERIC(?:\\s*\\([^)]*\\))?|DECIMAL(?:\\s*\\([^)]*\\))?)\\b"),
            QRegularExpression::CaseInsensitiveOption).match(rest); m.hasMatch()) {
        spec.dataType = m.captured(1).simplified().toUpper();
    }
    if (const auto m = QRegularExpression(QStringLiteral("\\b(?:START|RESTART)\\s+WITH\\s+(-?\\d+)\\b"),
                                          QRegularExpression::CaseInsensitiveOption).match(rest); m.hasMatch()) {
        spec.startWith = m.captured(1);
    }
    if (const auto m = QRegularExpression(QStringLiteral("\\bINCREMENT\\s+BY\\s+(-?\\d+)\\b"),
                                          QRegularExpression::CaseInsensitiveOption).match(rest); m.hasMatch()) {
        spec.incrementBy = m.captured(1);
    }
    if (QRegularExpression(QStringLiteral("\\bNO\\s*MINVALUE\\b"), QRegularExpression::CaseInsensitiveOption).match(rest).hasMatch()) {
        spec.noMinValue = true;
    } else if (const auto m = QRegularExpression(QStringLiteral("\\bMINVALUE\\s+(-?\\d+)\\b"),
                                                 QRegularExpression::CaseInsensitiveOption).match(rest); m.hasMatch()) {
        spec.minValue = m.captured(1);
    }
    if (QRegularExpression(QStringLiteral("\\bNO\\s*MAXVALUE\\b"), QRegularExpression::CaseInsensitiveOption).match(rest).hasMatch()) {
        spec.noMaxValue = true;
    } else if (const auto m = QRegularExpression(QStringLiteral("\\bMAXVALUE\\s+(-?\\d+)\\b"),
                                                 QRegularExpression::CaseInsensitiveOption).match(rest); m.hasMatch()) {
        spec.maxValue = m.captured(1);
    }
    if (QRegularExpression(QStringLiteral("\\bNO\\s*CACHE\\b"), QRegularExpression::CaseInsensitiveOption).match(rest).hasMatch()) {
        spec.noCache = true;
    } else if (const auto m = QRegularExpression(QStringLiteral("\\bCACHE\\s+(\\d+)\\b"),
                                                 QRegularExpression::CaseInsensitiveOption).match(rest); m.hasMatch()) {
        spec.cacheSize = m.captured(1);
    }
    if (QRegularExpression(QStringLiteral("\\bNO\\s*CYCLE\\b"), QRegularExpression::CaseInsensitiveOption).match(rest).hasMatch()) {
        spec.cycle = false;
    } else if (QRegularExpression(QStringLiteral("\\bCYCLE\\b"), QRegularExpression::CaseInsensitiveOption).match(rest).hasMatch()) {
        spec.cycle = true;
    }
    if (QRegularExpression(QStringLiteral("\\bNO\\s*ORDER\\b"), QRegularExpression::CaseInsensitiveOption).match(rest).hasMatch()) {
        spec.ordered = false;
    } else if (QRegularExpression(QStringLiteral("\\bORDER\\b"), QRegularExpression::CaseInsensitiveOption).match(rest).hasMatch()) {
        spec.ordered = true;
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
                addIrNote(notes, QStringLiteral("序列原数据类型 %1 在目标库已按 64 位整数序列创建，请核验上下限")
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

QVector<CustomTypeFieldIR> parseFieldEntries(const QString &innerBody) {
    QVector<CustomTypeFieldIR> fields;
    for (const QString &entry : splitTopLevelCommas(innerBody)) {
        const QString t = entry.trimmed();
        if (t.isEmpty())
            continue;
        if (QRegularExpression(QStringLiteral("^(?:CONSTRAINT|PRIMARY\\s+KEY|UNIQUE|CHECK|INDEX|FOREIGN\\s+KEY)\\b"),
                               QRegularExpression::CaseInsensitiveOption)
                .match(t)
                .hasMatch()) {
            continue;
        }
        static const QRegularExpression fieldRx(
            QStringLiteral("^(\\[[^\\]]+\\]|\"[^\"]+\"|`[^`]+`|[A-Za-z_][A-Za-z0-9_$#]*)\\s+([A-Za-z_][A-Za-z0-9_]*(?:\\s*\\([^)]*\\))?)(.*)$"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch fm = fieldRx.match(t);
        if (!fm.hasMatch())
            continue;
        CustomTypeFieldIR field;
        field.name = unquoteIdentToken(fm.captured(1));
        field.sourceType = fm.captured(2).simplified();
        const QString tail = fm.captured(3);
        field.nullable = !QRegularExpression(QStringLiteral("\\bNOT\\s+NULL\\b"),
                                             QRegularExpression::CaseInsensitiveOption)
                              .match(tail)
                              .hasMatch();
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

    // 1. CREATE DOMAIN <name> AS <base>
    static const QRegularExpression domainRx(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?DOMAIN\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?)\\s+AS\\s+([^;\\r\\n]+)"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = domainRx.match(spec.rawSource); m.hasMatch()) {
        const auto [sch, nm] = splitQualifiedNameParts(m.captured(1));
        spec.parsed = !nm.isEmpty();
        spec.kind = CustomTypeKind::ScalarAlias;
        spec.schema = sch;
        spec.name = nm;
        spec.baseType = m.captured(2).simplified();
        return spec;
    }

    // 2. CREATE TYPE <name> AS ENUM (...)
    static const QRegularExpression enumRx(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?TYPE\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s(]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s(]+[`\"\\]]?)\\s+AS\\s+ENUM\\s*\\("),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = enumRx.match(spec.rawSource); m.hasMatch()) {
        const int openPos = spec.rawSource.indexOf(QLatin1Char('('), m.capturedStart());
        const QString inner = extractParenSection(spec.rawSource, openPos);
        const auto [sch, nm] = splitQualifiedNameParts(m.captured(1));
        if (!nm.isEmpty() && !inner.isEmpty()) {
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

    // 3. CREATE TYPE <name> FROM <base> [NULL | NOT NULL]
    static const QRegularExpression scalarAliasRx(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?TYPE\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?)\\s+FROM\\s+([^;]+)"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = scalarAliasRx.match(spec.rawSource); m.hasMatch()) {
        const auto [sch, nm] = splitQualifiedNameParts(m.captured(1));
        QString rawBase = m.captured(2).trimmed();
        spec.nullable = !QRegularExpression(QStringLiteral("\\bNOT\\s+NULL\\s*$"),
                                            QRegularExpression::CaseInsensitiveOption)
                             .match(rawBase)
                             .hasMatch();
        rawBase.remove(QRegularExpression(QStringLiteral("\\s+(?:NOT\\s+)?NULL\\s*$"),
                                          QRegularExpression::CaseInsensitiveOption));
        spec.parsed = !nm.isEmpty();
        spec.kind = CustomTypeKind::ScalarAlias;
        spec.schema = sch;
        spec.name = nm;
        spec.baseType = rawBase.simplified();
        return spec;
    }

    // 4. CREATE [OR REPLACE] TYPE <name> AS TABLE (...)
    static const QRegularExpression tvpRx(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?TYPE\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s(]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s(]+[`\"\\]]?)\\s+AS\\s+TABLE\\s*\\("),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = tvpRx.match(spec.rawSource); m.hasMatch()) {
        const int openPos = spec.rawSource.indexOf(QLatin1Char('('), m.capturedStart());
        const QString inner = extractParenSection(spec.rawSource, openPos);
        const auto [sch, nm] = splitQualifiedNameParts(m.captured(1));
        if (!nm.isEmpty() && !inner.isEmpty()) {
            spec.parsed = true;
            spec.kind = CustomTypeKind::TableType;
            spec.schema = sch;
            spec.name = nm;
            spec.fields = parseFieldEntries(inner);
            return spec;
        }
    }

    // 5. CREATE [OR REPLACE] TYPE <name> AS OBJECT (...) or AS (...)
    static const QRegularExpression compRx(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?TYPE\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s(]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s(]+[`\"\\]]?)\\s+(?:AS|IS)\\s+(?:OBJECT\\s*)?\\("),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = compRx.match(spec.rawSource); m.hasMatch()) {
        const int openPos = spec.rawSource.indexOf(QLatin1Char('('), m.capturedStart());
        const QString inner = extractParenSection(spec.rawSource, openPos);
        const auto [sch, nm] = splitQualifiedNameParts(m.captured(1));
        if (!nm.isEmpty() && !inner.isEmpty()) {
            spec.parsed = true;
            spec.kind = CustomTypeKind::Composite;
            spec.schema = sch;
            spec.name = nm;
            spec.fields = parseFieldEntries(inner);
            return spec;
        }
    }

    // 6. CREATE [OR REPLACE] TYPE <name> AS TABLE OF <elem>
    static const QRegularExpression tableOfRx(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?TYPE\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?)\\s+(?:AS|IS)\\s+TABLE\\s+OF\\s+([^;]+)"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = tableOfRx.match(spec.rawSource); m.hasMatch()) {
        const auto [sch, nm] = splitQualifiedNameParts(m.captured(1));
        spec.parsed = !nm.isEmpty();
        spec.kind = CustomTypeKind::TableType;
        spec.schema = sch;
        spec.name = nm;
        spec.baseType = m.captured(2).simplified();
        return spec;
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
        addIrNote(notes, QStringLiteral("目标数据库不支持用户自定义类型 %1，建议在表列定义中直接展开类型").arg(spec.name));
        escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        return QStringLiteral("-- 目标库不支持独立自定义类型，请人工展开\n-- %1").arg(spec.rawSource);
    }

    return spec.rawSource;
}

// ============================================================================
// 4. Trigger & Routine Structural Header IR: Source (M) -> IR -> Target (N)
// ============================================================================
std::optional<QVector<IndexKeyIR>> parseIndexKeysToIr(const TableObject &object, DatabaseKind sourceKind) {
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

QString unsupportedIndexMigration(const TableObject &index, const std::optional<QVector<IndexKeyIR>> &keys,
                                  const QVector<TableColumn> &columns) {
    if (!index.predicate.trimmed().isEmpty())
        return QStringLiteral("筛选索引的谓词需要经过语义转换，不能当作全表索引创建");
    if (!index.referenceColumns.isEmpty() || index.protectedReason.contains(QLatin1String("INCLUDE"), Qt::CaseInsensitive))
        return QStringLiteral("索引的 INCLUDE 列需要目标库的覆盖索引映射");
    static const QStringList ordinaryMethods{QString{}, QStringLiteral("BTREE"), QStringLiteral("NORMAL"),
                                             QStringLiteral("NONCLUSTERED")};
    if (!ordinaryMethods.contains(index.method.trimmed().toUpper()) || !index.enabled)
        return QStringLiteral("索引的存储方法或启用状态需要目标库映射");
    if (!keys)
        return QStringLiteral("表达式索引需要可验证的目标表达式");
    for (const auto &key : *keys) {
        const auto column = std::find_if(columns.cbegin(), columns.cend(),
            [&](const auto &column) { return column.name == key.column; });
        if (column == columns.cend())
            return QStringLiteral("无法在目标表中绑定索引键列 %1").arg(key.column);
        if (index.unique && column->nullable)
            return QStringLiteral("可空唯一索引键需要核验目标库对 NULL 的判重规则");
    }
    return {};
}

ViewSpecIR parseViewDdlToIr(const QString &ddl, DatabaseKind sourceKind) {
    static const QRegularExpression header(
        QStringLiteral(R"sql(^\s*CREATE\s+(?:OR\s+(?:REPLACE|ALTER)\s+)?VIEW\s+((?:(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[\w$#]+)\s*\.\s*)?(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[\w$#]+))(\s+WITH\s+SCHEMABINDING)?\s+AS\s+([\s\S]+)$)sql"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = header.match(withoutLeadingComments(ddl, sourceKind));
    if (!match.hasMatch())
        return {};
    const auto [schema, name] = splitQualifiedNameParts(match.captured(1));
    return {schema, name, match.captured(3).trimmed(), !match.captured(2).isEmpty()};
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
    QString work = ddl.trimmed();
    work.remove(QRegularExpression(QStringLiteral("(?mi)^\\s*SET\\s+(?:ANSI_NULLS|QUOTED_IDENTIFIER|NOCOUNT)\\s+(?:ON|OFF)\\s*;?\\s*$")));
    work.remove(QRegularExpression(QStringLiteral("(?mi)^\\s*GO\\s*;?\\s*$")));
    work = withoutLeadingComments(work, sourceKind);

    ir.usesRowSetPseudoTables = QRegularExpression(QStringLiteral("\\b(?:INSERTED|DELETED)\\b"),
                                                   QRegularExpression::CaseInsensitiveOption)
                                    .match(work)
                                    .hasMatch();
    ir.usesOracleNewOld = QRegularExpression(QStringLiteral(":(?:NEW|OLD)\\b"),
                                             QRegularExpression::CaseInsensitiveOption)
                              .match(work)
                              .hasMatch();

    // T-SQL style: CREATE [OR ALTER] TRIGGER <trg> ON <tbl> (AFTER|FOR|INSTEAD OF) <events> AS <body>
    static const QRegularExpression tsqlRx(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+(?:ALTER|REPLACE)\\s+)?TRIGGER\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?)\\s+ON\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?)\\s+(AFTER|BEFORE|FOR|INSTEAD\\s+OF)\\s+((?:INSERT|UPDATE|DELETE)(?:\\s*(?:,|OR)\\s*(?:INSERT|UPDATE|DELETE))*)\\s+AS\\s+([\\s\\S]+)$"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto tm = tsqlRx.match(work); tm.hasMatch()) {
        const auto [tSch, tNm] = splitQualifiedNameParts(tm.captured(1));
        const auto [tblSch, tblNm] = splitQualifiedNameParts(tm.captured(2));
        ir.parsed = !tNm.isEmpty() && !tblNm.isEmpty();
        ir.schema = tSch;
        ir.name = tNm;
        ir.tableSchema = tblSch;
        ir.tableName = tblNm;
        ir.timing = tm.captured(3).simplified().toUpper();
        if (ir.timing == QLatin1String("FOR"))
            ir.timing = QStringLiteral("AFTER");
        const QString rawEvents = tm.captured(4).simplified().toUpper();
        for (const QString &ev : rawEvents.split(QRegularExpression(QStringLiteral("\\s*(?:,|OR)\\s*")), Qt::SkipEmptyParts))
            ir.events.append(ev.trimmed());
        ir.rowLevel = false;
        ir.body = lowerRoutineBody(tm.captured(5), sourceKind);
        if (sourceKind == K::SQLServer)
            ir.usesRowSetPseudoTables = ir.body.usesTransitionRows;
        return ir;
    }

    // Standard SQL / Oracle / MySQL / SQLite / PG style:
    // CREATE [OR REPLACE] TRIGGER <trg> (BEFORE|AFTER|INSTEAD OF) <events> ON <tbl> [FOR EACH ROW] <body>
    static const QRegularExpression stdRx(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?TRIGGER\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?((?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?)\\s+(BEFORE|AFTER|INSTEAD\\s+OF)\\s+((?:INSERT|UPDATE|DELETE)(?:\\s+(?:OR)\\s+(?:INSERT|UPDATE|DELETE))*)\\s+ON\\s+((?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?)(?:\\s+FOR\\s+EACH\\s+(ROW|STATEMENT))?\\s*([\\s\\S]+)$"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto sm = stdRx.match(work); sm.hasMatch()) {
        const auto [tSch, tNm] = splitQualifiedNameParts(sm.captured(1));
        const auto [tblSch, tblNm] = splitQualifiedNameParts(sm.captured(4));
        ir.parsed = !tNm.isEmpty() && !tblNm.isEmpty();
        ir.schema = tSch;
        ir.name = tNm;
        ir.timing = sm.captured(2).simplified().toUpper();
        const QString rawEvents = sm.captured(3).simplified().toUpper();
        for (const QString &ev : rawEvents.split(QRegularExpression(QStringLiteral("\\s+OR\\s+")), Qt::SkipEmptyParts))
            ir.events.append(ev.trimmed());
        ir.tableSchema = tblSch;
        ir.tableName = tblNm;
        ir.rowLevel = sm.captured(5).compare(QStringLiteral("ROW"), Qt::CaseInsensitive) == 0 ||
                      (sm.captured(5).isEmpty() && !usesOracleStyleDdl(sourceKind));
        ir.body = lowerRoutineBody(sm.captured(6), sourceKind);
        return ir;
    }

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

    if (usesOracleStyleDdl(targetKind)) {
        if (!ir.usesOracleNewOld) {
            body = replaceRegexOutsideStrings(
                body,
                QRegularExpression(QStringLiteral("\\b(NEW|OLD)\\."), QRegularExpression::CaseInsensitiveOption),
                [](const QRegularExpressionMatch &m) { return QLatin1Char(':') + m.captured(1).toUpper() + QLatin1Char('.'); });
        }
        if (!QRegularExpression(QStringLiteral("^(?:BEGIN|DECLARE)\\b"), QRegularExpression::CaseInsensitiveOption)
                 .match(body)
                 .hasMatch()) {
            body = QStringLiteral("BEGIN\n  %1\nEND;").arg(body);
        }
        if (ir.usesRowSetPseudoTables) {
            addIrNote(notes, QStringLiteral("触发器引用 INSERTED / DELETED 行集，需按目标库重写并验证多行语句的行为"));
            escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        } else {
            addIrNote(notes, QStringLiteral("已通过触发器 IR 转换触发器头部与基础表达式，请在目标库编译验证"));
            escalateIrStatus(status, DdlConversionStatus::Warning);
        }
        const bool statementLevel = !ir.rowLevel && ir.timing != QLatin1String("INSTEAD OF");
        if (targetKind == K::Dameng)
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
        if (ir.usesOracleNewOld) {
            body = replaceRegexOutsideStrings(
                body,
                QRegularExpression(QStringLiteral(":(NEW|OLD)\\b"), QRegularExpression::CaseInsensitiveOption),
                [](const QRegularExpressionMatch &m) { return m.captured(1).toUpper(); });
        }
        addIrNote(notes, QStringLiteral("已通过触发器 IR 转换为 SQL Server 语法，请核验触发器体逻辑"));
        escalateIrStatus(status, DdlConversionStatus::ManualRequired);
        return QStringLiteral("CREATE OR ALTER TRIGGER %1 ON %2\n%3 %4\nAS\n%5")
            .arg(qTrg, qTbl, ir.timing, ir.events.join(QStringLiteral(", ")), body);
    }

    // Standard SQL / PostgreSQL / MySQL / SQLite
    if (ir.usesOracleNewOld) {
        body = replaceRegexOutsideStrings(
            body,
            QRegularExpression(QStringLiteral(":(NEW|OLD)\\b"), QRegularExpression::CaseInsensitiveOption),
            [](const QRegularExpressionMatch &m) { return m.captured(1).toUpper(); });
    }
    if (ir.sourceKind != targetKind) {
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

    QString work = ddl.trimmed();
    work.remove(QRegularExpression(QStringLiteral("(?mi)^\\s*SET\\s+(?:ANSI_NULLS|QUOTED_IDENTIFIER|NOCOUNT)\\s+(?:ON|OFF)\\s*;?\\s*$")));
    work.remove(QRegularExpression(QStringLiteral("(?mi)^\\s*GO\\s*;?\\s*$")));
    work = withoutLeadingComments(work, sourceKind);

    static const QRegularExpression procRx(
        QStringLiteral(R"sql(^\s*CREATE\s+(?:OR\s+(?:ALTER|REPLACE)\s+)?(PROCEDURE|PROC|FUNCTION)\s+(?:IF\s+NOT\s+EXISTS\s+)?((?:(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[\w$#]+)\s*\.\s*)?(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[\w$#]+))(?=\s|\()([\s\S]*?)\b(?:AS|IS|BEGIN)\b([\s\S]+)$)sql"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch pm = procRx.match(work);
    if (!pm.hasMatch())
        return ir;

    const auto [sch, nm] = splitQualifiedNameParts(pm.captured(2));
    if (nm.isEmpty())
        return ir;

    ir.parsed = true;
    ir.isFunction = pm.captured(1).compare(QLatin1String("FUNCTION"), Qt::CaseInsensitive) == 0;
    ir.schema = sch;
    ir.name = nm;
    QString headerTail = pm.captured(3).trimmed();
    QString body = pm.captured(4).trimmed();
    if (work.contains(QRegularExpression(QStringLiteral("\\bBEGIN\\b([\\s\\S]+)$"), QRegularExpression::CaseInsensitiveOption)) &&
        !body.startsWith(QStringLiteral("BEGIN"), Qt::CaseInsensitive) &&
        pm.captured(0).contains(QRegularExpression(QStringLiteral("\\)\\s*BEGIN\\b"), QRegularExpression::CaseInsensitiveOption))) {
        body = QStringLiteral("BEGIN\n") + body;
    }

    if (const auto retM = QRegularExpression(
            QStringLiteral("\\bRETURNS?\\s+([A-Za-z_][A-Za-z0-9_]*(?:\\s*\\([^)]*\\))?)\\b"),
            QRegularExpression::CaseInsensitiveOption).match(headerTail); retM.hasMatch()) {
        ir.returnType = retM.captured(1).simplified();
        headerTail.remove(retM.capturedStart(), retM.capturedLength());
        headerTail = headerTail.trimmed();
    }

    if (headerTail.startsWith(QLatin1Char('(')) && headerTail.endsWith(QLatin1Char(')')))
        headerTail = headerTail.mid(1, headerTail.size() - 2).trimmed();

    for (const QString &rawParam : splitTopLevelCommas(headerTail)) {
        QString item = rawParam.trimmed();
        if (item.isEmpty())
            continue;
        RoutineParamIR param;
        param.mode = QStringLiteral("IN");

        if (item.startsWith(QLatin1Char('@'))) {
            static const QRegularExpression tsParamRx(
                QStringLiteral(R"sql(^@([A-Za-z_][A-Za-z0-9_]*)\s+((?:(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[\w$#]+)\s*\.\s*)?(?:"(?:[^"]|"")*"|\[(?:[^\]]|\]\])*\]|[\w$#]+)(?:\s*\([^)]*\))?)([\s\S]*)$)sql"),
                QRegularExpression::CaseInsensitiveOption);
            if (const auto m = tsParamRx.match(item); m.hasMatch()) {
                param.name = m.captured(1);
                param.sourceType = m.captured(2).simplified();
                QString tail = m.captured(3).trimmed();
                if (QRegularExpression(QStringLiteral("\\b(?:OUT|OUTPUT)\\b"), QRegularExpression::CaseInsensitiveOption).match(tail).hasMatch())
                    param.mode = QStringLiteral("IN OUT");
                if (QRegularExpression(QStringLiteral("\\bREADONLY\\b"), QRegularExpression::CaseInsensitiveOption).match(tail).hasMatch())
                    param.readOnly = true;
                tail.remove(QRegularExpression(QStringLiteral("\\b(?:READONLY|OUT|OUTPUT)\\b"), QRegularExpression::CaseInsensitiveOption));
                tail = tail.trimmed();
                if (tail.startsWith(QLatin1Char('=')))
                    param.defaultValue = tail.mid(1).trimmed();
                if (!tail.isEmpty() && !tail.startsWith(QLatin1Char('=')))
                    ir.hasComplexControlFlow = true;
                ir.params.push_back(std::move(param));
            } else {
                ir.hasComplexControlFlow = true;
            }
        } else {
            static const QRegularExpression stdParamRx(
                QStringLiteral("^([`\"\\[]?[^`\"\\[\\]\\s]+[`\"\\]]?)(?:\\s+(IN\\s+OUT|INOUT|IN|OUT))?\\s+([A-Za-z_][A-Za-z0-9_]*(?:\\s*\\([^)]*\\))?)(.*)$"),
                QRegularExpression::CaseInsensitiveOption);
            if (const auto m = stdParamRx.match(item); m.hasMatch()) {
                param.name = unquoteIdentToken(m.captured(1));
                const QString mod = m.captured(2).simplified().toUpper();
                if (mod == QLatin1String("INOUT") || mod == QLatin1String("IN OUT"))
                    param.mode = QStringLiteral("IN OUT");
                else if (mod == QLatin1String("OUT"))
                    param.mode = QStringLiteral("OUT");
                param.sourceType = m.captured(3).simplified();
                QString tail = m.captured(4).trimmed();
                if (const auto defM = QRegularExpression(QStringLiteral("^(?:DEFAULT|:=)\\s*(.+)$"),
                                                         QRegularExpression::CaseInsensitiveOption).match(tail); defM.hasMatch()) {
                    param.defaultValue = defM.captured(1).trimmed();
                }
                ir.params.push_back(std::move(param));
            }
        }
    }

    ir.hasComplexControlFlow |= QRegularExpression(
        QStringLiteral("\\b(?:READONLY|TRY\\b|CATCH\\b|THROW\\b|RAISERROR|SCOPE_IDENTITY|OUTPUT\\s+INSERTED|PIPE\\s+ROW|BULK\\s+COLLECT|FORALL)\\b"),
        QRegularExpression::CaseInsensitiveOption)
        .match(work)
        .hasMatch();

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
        static const QRegularExpression atVarRx(QStringLiteral("@([A-Za-z_][A-Za-z0-9_]*)"));
        body = replaceRegexOutsideStrings(body, atVarRx, [&paramNames](const QRegularExpressionMatch &m) {
            const QString n = m.captured(1);
            return (paramNames.contains(n.toLower()) ? QStringLiteral("p_") : QStringLiteral("v_")) + n;
        });
        static const QRegularExpression setAssignRx(
            QStringLiteral("(?mi)^([ \\t]*)SET\\s+(v_[A-Za-z0-9_]+|p_[A-Za-z0-9_]+)\\s*="),
            QRegularExpression::CaseInsensitiveOption);
        body = replaceRegexOutsideStrings(body, setAssignRx, [](const QRegularExpressionMatch &m) {
            return m.captured(1) + m.captured(2) + QStringLiteral(" :=");
        });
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

    if (!QRegularExpression(QStringLiteral("^\\s*(?:BEGIN|DECLARE)\\b"), QRegularExpression::CaseInsensitiveOption)
             .match(body)
             .hasMatch()) {
        body = QStringLiteral("BEGIN\n  %1\nEND;").arg(body);
    }

    const QString paramBlock = renderedParams.isEmpty()
                                   ? QString{}
                                   : QStringLiteral(" (\n%1\n)").arg(renderedParams.join(QStringLiteral(",\n")));

    if (usesOracleStyleDdl(targetKind)) {
        const QString retClause = (ir.isFunction && !ir.returnType.isEmpty())
                                      ? QStringLiteral(" RETURN %1").arg(mapColumnTypeBetweenDialects(ir.returnType, ir.sourceKind, targetKind))
                                      : QString{};
        if (targetKind == K::Dameng) {
            static const QRegularExpression topParameterRx(
                QStringLiteral(R"(\bTOP\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\))"),
                QRegularExpression::CaseInsensitiveOption);
            body = replaceRegexOutsideStrings(body, topParameterRx, [](const QRegularExpressionMatch &m) {
                return QStringLiteral("TOP ") + m.captured(1);
            });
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
        static const QRegularExpression ifNullRx(
            QStringLiteral(R"(\bIFNULL\s*\()"), QRegularExpression::CaseInsensitiveOption);
        sql = replaceRegexOutsideStrings(sql, ifNullRx, [](const QRegularExpressionMatch &) {
            return QStringLiteral("COALESCE(");
        });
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
