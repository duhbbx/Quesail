#include "quesail/migration_ir.hpp"
#include "quesail/i18n.hpp"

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
    if (isMySqlFamily(sourceKind)) {
        static const QRegularExpression ifNullRx(QStringLiteral(R"(\bIFNULL\s*\()"),
                                                 QRegularExpression::CaseInsensitiveOption);
        text = replaceRegexOutsideStrings(text, ifNullRx, [](const QRegularExpressionMatch &) {
            return QStringLiteral("COALESCE(");
        });
    }
    body.sql = text.trimmed();
    if (sourceKind != K::SQLServer && !usesOracleStyleDdl(sourceKind) &&
        !usesPostgresStyleDdl(sourceKind) && !isMySqlFamily(sourceKind))
        return body;

    static const QRegularExpression tsqlTimeCallRx(
        QStringLiteral(R"(\b(?:GETDATE|SYSDATETIME|GETUTCDATE|SYSUTCDATETIME)\s*\(\s*\))"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression oracleTimeCallRx(
        QStringLiteral(R"(\b(?:SYSDATE|SYSTIMESTAMP)\b)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression mysqlTimeCallRx(
        QStringLiteral(R"(\b(?:NOW|UTC_TIMESTAMP)\s*\(\s*(?:\d+\s*)?\))"),
        QRegularExpression::CaseInsensitiveOption);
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

    if (sourceKind == K::SQLServer || usesOracleStyleDdl(sourceKind) || isMySqlFamily(sourceKind)) {
        const auto &timeCallRx = (sourceKind == K::SQLServer)
                                     ? tsqlTimeCallRx
                                     : (isMySqlFamily(sourceKind) ? mysqlTimeCallRx : oracleTimeCallRx);
        auto calls = timeCallRx.globalMatch(mask);
        while (calls.hasNext()) {
            const auto call = calls.next();
            const int start = static_cast<int>(call.capturedStart());
            const int len = static_cast<int>(call.capturedLength());
            if (overlapsExisting(start, len))
                continue;
            const QString cap = call.captured();
            DefaultExprIR timeIr = parseDefaultExprToIr(cap, sourceKind);
            if (cap.toUpper().startsWith(QLatin1String("UTC_TIMESTAMP")))
                timeIr.kind = DefaultExprKind::CurrentUtcTimestamp;
            body.temporalCalls.append({start, len, timeIr});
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
    static const QRegularExpression setRowRx(
        QStringLiteral("(?i)\\bSET\\s+(NEW|OLD)\\s*\\.\\s*([`\"\\[]?[^`\"\\[\\].\\s=]+[`\"\\]]?)\\s*="));
    return replaceRegexOutsideStrings(body, setRowRx, [oracleColonPrefix](const QRegularExpressionMatch &m) {
        const QString prefix = oracleColonPrefix ? QStringLiteral(":") : QString();
        return prefix + m.captured(1).toUpper() + QLatin1Char('.') + m.captured(2) + QStringLiteral(" :=");
    });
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

    // 3. Temporal keywords / functions (strip optional fractional precision e.g. CURRENT_TIMESTAMP(6), NOW(6))
    static const QRegularExpression emptyOrPrecCallRx(QStringLiteral(R"(\s*\(\s*(?:\d+\s*)?\)$)"));
    QString timeFunction = upper;
    timeFunction.replace(emptyOrPrecCallRx, QStringLiteral("()"));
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
        timeFunction == QLatin1String("LOCALTIMESTAMP") || timeFunction == QLatin1String("LOCALTIMESTAMP()")) {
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

    // 4. Literals (numbers, MySQL b'0'/b'1' bit literals, booleans, NULL, quoted strings) or general expression
    if (sourceKind == K::SQLServer)
        work = stripSqlServerUnicodePrefix(work);

    static const QRegularExpression mysqlBitLitRx(
        QStringLiteral("^b'([01])'$"), QRegularExpression::CaseInsensitiveOption);
    if (const auto bm = mysqlBitLitRx.match(work); bm.hasMatch()) {
        ir.kind = DefaultExprKind::Literal;
        ir.value = bm.captured(1);
        return ir;
    }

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
        canonical.contains(QLatin1String("COLUMNSTORE")) ||
        canonical.contains(QLatin1String("COLUMNAR"))) {
        if (clusteredOut)
            *clusteredOut = canonical.contains(QLatin1String("CLUSTERED")) &&
                            !canonical.contains(QLatin1String("NONCLUSTERED"));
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
    const int bodyStmtCount = countTriggerBodyStatements(ir.body.sql, ir.sourceKind);

    if (usesOracleStyleDdl(targetKind)) {
        if (isMySqlFamily(ir.sourceKind))
            body = rewriteMysqlSetRowAssignments(body, true);
        if (!ir.usesOracleNewOld) {
            body = replaceRegexOutsideStrings(
                body,
                QRegularExpression(QStringLiteral("(?<!:)\\b(NEW|OLD)\\."), QRegularExpression::CaseInsensitiveOption),
                [](const QRegularExpressionMatch &m) { return QLatin1Char(':') + m.captured(1).toUpper() + QLatin1Char('.'); });
        }
        if (!QRegularExpression(QStringLiteral("^(?:BEGIN|DECLARE)\\b"), QRegularExpression::CaseInsensitiveOption)
                 .match(body)
                 .hasMatch()) {
            body = QStringLiteral("BEGIN\n  %1\nEND;").arg(body);
        }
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
        if (ir.usesOracleNewOld) {
            body = replaceRegexOutsideStrings(
                body,
                QRegularExpression(QStringLiteral(":(NEW|OLD)\\b"), QRegularExpression::CaseInsensitiveOption),
                [](const QRegularExpressionMatch &m) { return m.captured(1).toUpper(); });
        }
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
        if (ir.usesOracleNewOld) {
            body = replaceRegexOutsideStrings(
                body,
                QRegularExpression(QStringLiteral(":(NEW|OLD)\\b"), QRegularExpression::CaseInsensitiveOption),
                [](const QRegularExpressionMatch &m) { return m.captured(1).toUpper(); });
        }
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
    if (ir.usesOracleNewOld) {
        body = replaceRegexOutsideStrings(
            body,
            QRegularExpression(QStringLiteral(":(NEW|OLD)\\b"), QRegularExpression::CaseInsensitiveOption),
            [](const QRegularExpressionMatch &m) { return m.captured(1).toUpper(); });
    }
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
