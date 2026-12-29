// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/olap_designer.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QHash>
#include <QPair>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

constexpr int kMetaRowLimit = 4096;
constexpr qint64 kMetaByteLimit = 8 * 1024 * 1024;
constexpr int kMetaCellLimit = 16384;

void setError(QString *errorOut, const QString &message) {
    if (errorOut)
        *errorOut = message;
}

bool hasControlChars(const QString &value, bool allowWhitespaceControls) {
    for (const QChar ch : value) {
        if (ch == QChar::Null)
            return true;
        if (ch.category() == QChar::Other_Control) {
            if (allowWhitespaceControls &&
                (ch == QLatin1Char('\n') || ch == QLatin1Char('\r') || ch == QLatin1Char('\t')))
                continue;
            return true;
        }
    }
    return false;
}

bool validateAlterIdentifier(const QString &name,
                             const QString &label,
                             bool required,
                             QStringList &errors) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        if (required)
            errors << quesail::trText(QStringLiteral("%1不能为空。")).arg(label);
        return !required;
    }
    if (hasControlChars(name, false)) {
        errors << quesail::trText(QStringLiteral("%1不能包含空字符或控制字符。")).arg(label);
        return false;
    }
    if (trimmed.toUtf8().size() > 256) {
        errors << quesail::trText(QStringLiteral("%1长度不能超过 256 字节。")).arg(label);
        return false;
    }
    return true;
}

bool validateAlterSqlExpr(const QString &expr,
                          const QString &label,
                          bool allowTopLevelComma,
                          QStringList &errors) {
    const QString trimmed = expr.trimmed();
    if (trimmed.isEmpty())
        return true;
    if (hasControlChars(expr, true)) {
        errors << quesail::trText(QStringLiteral("%1不能包含空字符或非法控制字符。")).arg(label);
        return false;
    }
    const QByteArray bytes = trimmed.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<size_t>(bytes.size())),
                                sql::Dialect::MySQL);
    if (!lexed.diagnostics.empty()) {
        errors << quesail::trText(QStringLiteral("%1存在未闭合的引号或注释。")).arg(label);
        return false;
    }
    if (lexed.tokens.empty()) {
        errors << quesail::trText(QStringLiteral("%1不能为空。")).arg(label);
        return false;
    }

    static const QSet<QString> forbiddenTopLevelKeywords{
        QStringLiteral("DROP"),     QStringLiteral("ALTER"),    QStringLiteral("CREATE"),
        QStringLiteral("TRUNCATE"), QStringLiteral("INSERT"),   QStringLiteral("UPDATE"),
        QStringLiteral("GRANT"),    QStringLiteral("REVOKE"),   QStringLiteral("ATTACH"),
        QStringLiteral("DETACH"),   QStringLiteral("SYSTEM"),   QStringLiteral("KILL"),
        QStringLiteral("SELECT"),   QStringLiteral("UNION"),    QStringLiteral("RENAME"),
        QStringLiteral("REPLACE")};

    int parenDepth = 0;
    int bracketDepth = 0;
    for (const auto &token : lexed.tokens) {
        const QString text =
            QString::fromUtf8(bytes.mid(int(token.begin), int(token.end - token.begin)));
        if (token.kind == sql::TokenKind::Comment) {
            errors << quesail::trText(QStringLiteral("%1不能包含 SQL 注释。")).arg(label);
            return false;
        }
        if (token.kind == sql::TokenKind::Symbol) {
            if (text == QLatin1String(";")) {
                errors << quesail::trText(QStringLiteral("%1不能包含分号或多语句。")).arg(label);
                return false;
            }
            if (text == QLatin1String("(")) {
                ++parenDepth;
            } else if (text == QLatin1String("[")) {
                ++bracketDepth;
            } else if (text == QLatin1String("]")) {
                if (--bracketDepth < 0) {
                    errors << quesail::trText(QStringLiteral("%1括号不匹配。")).arg(label);
                    return false;
                }
            } else if (text == QLatin1String(")")) {
                if (parenDepth > 0) {
                    --parenDepth;
                } else if (allowTopLevelComma && bracketDepth > 0) {
                    --bracketDepth;
                } else {
                    errors << quesail::trText(QStringLiteral("%1括号不匹配。")).arg(label);
                    return false;
                }
            } else if (text == QLatin1String(",") && !allowTopLevelComma && parenDepth == 0) {
                errors << quesail::trText(QStringLiteral("%1只允许填写单个表达式。")).arg(label);
                return false;
            }
        } else if (token.kind == sql::TokenKind::Word && parenDepth == 0) {
            if (forbiddenTopLevelKeywords.contains(text.toUpper())) {
                errors << quesail::trText(QStringLiteral("%1包含不允许的 SQL 关键字「%2」。")).arg(label, text);
                return false;
            }
        }
    }
    if (parenDepth != 0 || bracketDepth != 0) {
        errors << quesail::trText(QStringLiteral("%1括号未闭合。")).arg(label);
        return false;
    }
    return true;
}

bool validateAlterColumnType(const QString &rawType,
                             const QString &columnName,
                             QStringList &errors) {
    const QString trimmed = rawType.trimmed();
    if (trimmed.isEmpty()) {
        errors << quesail::trText(QStringLiteral("字段「%1」缺少数据类型。")).arg(columnName);
        return false;
    }
    if (hasControlChars(rawType, false)) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型包含非法字符。")).arg(columnName);
        return false;
    }
    if (trimmed.toUtf8().size() > 512) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型过长。")).arg(columnName);
        return false;
    }
    const QByteArray bytes = trimmed.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<size_t>(bytes.size())),
                                sql::Dialect::MySQL);
    if (!lexed.diagnostics.empty()) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型引号或注释未闭合。")).arg(columnName);
        return false;
    }
    if (lexed.tokens.empty() || lexed.tokens.front().kind != sql::TokenKind::Word) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型格式无效。")).arg(columnName);
        return false;
    }

    static const QSet<QString> disallowedTypeTokens{
        QStringLiteral("DEFAULT"), QStringLiteral("NULL"),     QStringLiteral("NOT"),
        QStringLiteral("COMMENT"), QStringLiteral("CODEC"),    QStringLiteral("TTL"),
        QStringLiteral("KEY"),     QStringLiteral("AUTO_INCREMENT"),
        QStringLiteral("MATERIALIZED"), QStringLiteral("ALIAS"),
        QStringLiteral("EPHEMERAL"), QStringLiteral("SETTINGS"),
        QStringLiteral("DROP"),    QStringLiteral("ALTER"),    QStringLiteral("CREATE"),
        QStringLiteral("TRUNCATE"), QStringLiteral("INSERT"),  QStringLiteral("UPDATE"),
        QStringLiteral("DELETE"),  QStringLiteral("SELECT"),   QStringLiteral("UNION")};

    int parenDepth = 0;
    int angleDepth = 0;
    for (size_t idx = 0; idx < lexed.tokens.size(); ++idx) {
        const auto &token = lexed.tokens[idx];
        const QString text =
            QString::fromUtf8(bytes.mid(int(token.begin), int(token.end - token.begin)));
        if (token.kind == sql::TokenKind::Comment) {
            errors << quesail::trText(QStringLiteral("字段「%1」的数据类型不能包含 SQL 注释。")).arg(columnName);
            return false;
        }
        if (token.kind == sql::TokenKind::Symbol) {
            if (text == QLatin1String(";")) {
                errors << quesail::trText(QStringLiteral("字段「%1」的数据类型不能包含分号。")).arg(columnName);
                return false;
            }
            if (text == QLatin1String("(")) {
                ++parenDepth;
            } else if (text == QLatin1String(")")) {
                if (--parenDepth < 0) {
                    errors << quesail::trText(QStringLiteral("字段「%1」的数据类型括号不匹配。")).arg(columnName);
                    return false;
                }
            } else if (text == QLatin1String("<")) {
                ++angleDepth;
            } else if (text == QLatin1String(">")) {
                if (--angleDepth < 0) {
                    errors << quesail::trText(QStringLiteral("字段「%1」的数据类型尖括号不匹配。")).arg(columnName);
                    return false;
                }
            } else if (text == QLatin1String(">>")) {
                angleDepth -= 2;
                if (angleDepth < 0) {
                    errors << quesail::trText(QStringLiteral("字段「%1」的数据类型尖括号不匹配。")).arg(columnName);
                    return false;
                }
            } else if (parenDepth == 0 && angleDepth == 0) {
                errors << quesail::trText(QStringLiteral("字段「%1」的数据类型包含无效符号「%2」。")).arg(columnName, text);
                return false;
            }
        } else if (token.kind == sql::TokenKind::Word && parenDepth == 0 && angleDepth == 0) {
            const QString upper = text.toUpper();
            if (disallowedTypeTokens.contains(upper)) {
                errors << quesail::trText(QStringLiteral("字段「%1」的类型栏仅填写数据类型，勿包含「%2」。")).arg(columnName, text);
                return false;
            }
            if (idx > 0 && upper != QLatin1String("UNSIGNED") && upper != QLatin1String("PRECISION")) {
                errors << quesail::trText(QStringLiteral("字段「%1」的类型栏格式无效。")).arg(columnName);
                return false;
            }
        }
    }
    if (parenDepth != 0 || angleDepth != 0) {
        errors << quesail::trText(QStringLiteral("字段「%1」的数据类型括号未闭合。")).arg(columnName);
        return false;
    }
    return true;
}

QString chStringLiteral(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
        .replace(QLatin1Char('\''), QStringLiteral("\\'"))
        .replace(QLatin1Char('\n'), QStringLiteral("\\n"))
        .replace(QLatin1Char('\r'), QStringLiteral("\\r"))
        .replace(QChar::Null, QStringLiteral("\\0"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString dorisStringLiteral(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
        .replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString dorisDoubleQuoted(QString value) {
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
        .replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + value + QLatin1Char('"');
}

QString qualifiedTable(const QString &database, const QString &tableName, DatabaseKind kind) {
    const QString db = database.trimmed();
    const QString tbl = quoteIdentifier(tableName.trimmed(), kind);
    return db.isEmpty() ? tbl : quoteIdentifier(db, kind) + QLatin1Char('.') + tbl;
}

QString normalizeCodecInner(const QString &rawCodec) {
    const QString trimmed = rawCodec.trimmed();
    static const QRegularExpression codecWrapper(QStringLiteral(R"(^CODEC\s*\((.+)\)$)"),
                                                 QRegularExpression::CaseInsensitiveOption);
    const auto m = codecWrapper.match(trimmed);
    return m.hasMatch() ? m.captured(1).trimmed() : trimmed;
}

QString unwrapClickHouseNullable(const QString &rawType, bool *nullableOut) {
    const QString trimmed = rawType.trimmed();
    static const QRegularExpression lcNullable(QStringLiteral(R"(^LowCardinality\s*\(\s*Nullable\s*\((.+)\)\s*\)$)"),
                                               QRegularExpression::CaseInsensitiveOption);
    const auto lcMatch = lcNullable.match(trimmed);
    if (lcMatch.hasMatch()) {
        if (nullableOut)
            *nullableOut = true;
        return QStringLiteral("LowCardinality(%1)").arg(lcMatch.captured(1).trimmed());
    }
    static const QRegularExpression nullableRe(QStringLiteral(R"(^Nullable\s*\((.+)\)$)"),
                                               QRegularExpression::CaseInsensitiveOption);
    const auto nMatch = nullableRe.match(trimmed);
    if (nMatch.hasMatch()) {
        if (nullableOut)
            *nullableOut = true;
        return nMatch.captured(1).trimmed();
    }
    if (nullableOut)
        *nullableOut = false;
    return trimmed;
}

QString applyClickHouseNullable(const QString &rawType, bool nullable) {
    const QString trimmed = rawType.trimmed();
    if (!nullable)
        return trimmed;
    static const QRegularExpression hasNullable(QStringLiteral(R"(\bNullable\s*\()"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (hasNullable.match(trimmed).hasMatch())
        return trimmed;
    static const QRegularExpression lowCardinality(QStringLiteral(R"(^LowCardinality\s*\((.+)\)$)"),
                                                   QRegularExpression::CaseInsensitiveOption);
    const auto lcMatch = lowCardinality.match(trimmed);
    if (lcMatch.hasMatch())
        return QStringLiteral("LowCardinality(Nullable(%1))").arg(lcMatch.captured(1).trimmed());
    return QStringLiteral("Nullable(%1)").arg(trimmed);
}

QString unquoteIdentifierToken(const QString &token) {
    QString t = token.trimmed();
    if (t.size() >= 2 && t.startsWith(QLatin1Char('`')) && t.endsWith(QLatin1Char('`'))) {
        t = t.mid(1, t.size() - 2);
        t.replace(QStringLiteral("``"), QStringLiteral("`"));
    } else if (t.size() >= 2 && t.startsWith(QLatin1Char('"')) && t.endsWith(QLatin1Char('"'))) {
        t = t.mid(1, t.size() - 2);
        t.replace(QStringLiteral("\"\""), QStringLiteral("\""));
    }
    return t.trimmed();
}

QString unescapeSqlString(const QString &raw) {
    QString out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        const QChar ch = raw.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < raw.size()) {
            const QChar next = raw.at(++i);
            if (next == QLatin1Char('n'))
                out.append(QLatin1Char('\n'));
            else if (next == QLatin1Char('r'))
                out.append(QLatin1Char('\r'));
            else if (next == QLatin1Char('t'))
                out.append(QLatin1Char('\t'));
            else
                out.append(next);
        } else if (ch == QLatin1Char('\'') && i + 1 < raw.size() && raw.at(i + 1) == QLatin1Char('\'')) {
            out.append(QLatin1Char('\''));
            ++i;
        } else {
            out.append(ch);
        }
    }
    return out;
}

QStringList splitTopLevelComma(const QString &input) {
    QStringList parts;
    int start = 0;
    int paren = 0;
    int bracket = 0;
    bool inSingle = false;
    bool inBacktick = false;
    for (int i = 0; i < input.size(); ++i) {
        const QChar ch = input.at(i);
        if (inSingle) {
            if (ch == QLatin1Char('\\') && i + 1 < input.size())
                ++i;
            else if (ch == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (inBacktick) {
            if (ch == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }
        if (ch == QLatin1Char('\''))
            inSingle = true;
        else if (ch == QLatin1Char('`'))
            inBacktick = true;
        else if (ch == QLatin1Char('('))
            ++paren;
        else if (ch == QLatin1Char(')') && paren > 0)
            --paren;
        else if (ch == QLatin1Char('['))
            ++bracket;
        else if (ch == QLatin1Char(']') && bracket > 0)
            --bracket;
        else if (ch == QLatin1Char(',') && paren == 0 && bracket == 0) {
            const QString item = input.mid(start, i - start).trimmed();
            if (!item.isEmpty())
                parts << item;
            start = i + 1;
        }
    }
    const QString tail = input.mid(start).trimmed();
    if (!tail.isEmpty())
        parts << tail;
    return parts;
}

QString normalizeExprList(const QStringList &items) {
    QStringList out;
    for (const QString &item : items) {
        const QString trimmed = item.trimmed();
        if (!trimmed.isEmpty())
            out << trimmed;
    }
    return out.join(QStringLiteral(", "));
}

int findColumnIndex(const QStringList &columns, const QString &name) {
    for (int i = 0; i < columns.size(); ++i) {
        if (columns.at(i).compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QVariant rowValue(const QueryResult &result, int rowIdx, int colIdx, int fallbackCol = -1) {
    const int idx = colIdx >= 0 ? colIdx : fallbackCol;
    if (idx < 0 || rowIdx < 0 || rowIdx >= result.rows.size())
        return {};
    return result.rows.at(rowIdx).value(idx);
}

QString extractClickHouseTtlFromEngineFull(const QString &engineFull) {
    const QString src = engineFull.trimmed();
    if (src.isEmpty())
        return {};
    const QByteArray bytes = src.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<size_t>(bytes.size())),
                                sql::Dialect::MySQL);
    int paren = 0;
    int ttlEndOffset = -1;
    for (size_t i = 0; i < lexed.tokens.size(); ++i) {
        const auto &tok = lexed.tokens[i];
        const QString text = QString::fromUtf8(bytes.mid(int(tok.begin), int(tok.end - tok.begin)));
        if (tok.kind == sql::TokenKind::Symbol) {
            if (text == QLatin1String("("))
                ++paren;
            else if (text == QLatin1String(")") && paren > 0)
                --paren;
        } else if (tok.kind == sql::TokenKind::Word && paren == 0) {
            const QString upper = text.toUpper();
            if (ttlEndOffset < 0 && upper == QLatin1String("TTL")) {
                ttlEndOffset = int(tok.end);
            } else if (ttlEndOffset >= 0 &&
                       (upper == QLatin1String("SETTINGS") || upper == QLatin1String("COMMENT") ||
                        upper == QLatin1String("SAMPLE") || upper == QLatin1String("PRIMARY") ||
                        upper == QLatin1String("ORDER") || upper == QLatin1String("PARTITION"))) {
                return QString::fromUtf8(bytes.mid(ttlEndOffset, int(tok.begin) - ttlEndOffset)).trimmed();
            }
        }
    }
    if (ttlEndOffset >= 0)
        return QString::fromUtf8(bytes.mid(ttlEndOffset)).trimmed();
    return {};
}

void parseClickHouseEngine(const QString &engineName, const QString &engineFull, ClickHouseTableSpec &spec) {
    const QString eng = engineName.trimmed();
    if (eng.startsWith(QLatin1String("Replicated"), Qt::CaseInsensitive)) {
        spec.engine = ClickHouseEngine::ReplicatedMergeTree;
        static const QRegularExpression repArgsRe(
            QStringLiteral(R"(^Replicated\w*\s*\(\s*'((?:\\.|[^'])*)'\s*,\s*'((?:\\.|[^'])*)')"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m = repArgsRe.match(engineFull.trimmed());
        if (m.hasMatch()) {
            spec.replicatedZooPath = unescapeSqlString(m.captured(1));
            spec.replicatedReplicaName = unescapeSqlString(m.captured(2));
        }
        return;
    }
    if (eng.compare(QLatin1String("ReplacingMergeTree"), Qt::CaseInsensitive) == 0) {
        spec.engine = ClickHouseEngine::ReplacingMergeTree;
        static const QRegularExpression argRe(
            QStringLiteral(R"(^ReplacingMergeTree\s*\(\s*([^),]+))"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m = argRe.match(engineFull.trimmed());
        if (m.hasMatch())
            spec.replacingVersionCol = unquoteIdentifierToken(m.captured(1));
        return;
    }
    if (eng.compare(QLatin1String("SummingMergeTree"), Qt::CaseInsensitive) == 0) {
        spec.engine = ClickHouseEngine::SummingMergeTree;
        return;
    }
    if (eng.compare(QLatin1String("AggregatingMergeTree"), Qt::CaseInsensitive) == 0) {
        spec.engine = ClickHouseEngine::AggregatingMergeTree;
        return;
    }
    if (eng.compare(QLatin1String("CollapsingMergeTree"), Qt::CaseInsensitive) == 0) {
        spec.engine = ClickHouseEngine::CollapsingMergeTree;
        static const QRegularExpression argRe(
            QStringLiteral(R"(^CollapsingMergeTree\s*\(\s*([^),]+))"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m = argRe.match(engineFull.trimmed());
        if (m.hasMatch())
            spec.replacingVersionCol = unquoteIdentifierToken(m.captured(1));
        return;
    }
    spec.engine = ClickHouseEngine::MergeTree;
}

const QSet<QString> &allowedDorisAggKinds() {
    static const QSet<QString> kinds{
        QStringLiteral("SUM"),
        QStringLiteral("MAX"),
        QStringLiteral("MIN"),
        QStringLiteral("REPLACE"),
        QStringLiteral("REPLACE_IF_NOT_NULL"),
        QStringLiteral("HLL_UNION"),
        QStringLiteral("BITMAP_UNION"),
        QStringLiteral("QUANTILE_UNION"),
        QStringLiteral("GENERIC")};
    return kinds;
}

QHash<QString, QString> parseDorisAggregateKindsFromDdl(const QString &ddl) {
    QHash<QString, QString> out;
    const int openIdx = ddl.indexOf(QLatin1Char('('));
    if (openIdx < 0)
        return out;
    int depth = 0;
    int closeIdx = -1;
    bool inSingle = false;
    bool inBacktick = false;
    for (int i = openIdx; i < ddl.size(); ++i) {
        const QChar ch = ddl.at(i);
        if (inSingle) {
            if (ch == QLatin1Char('\\') && i + 1 < ddl.size())
                ++i;
            else if (ch == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (inBacktick) {
            if (ch == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }
        if (ch == QLatin1Char('\''))
            inSingle = true;
        else if (ch == QLatin1Char('`'))
            inBacktick = true;
        else if (ch == QLatin1Char('('))
            ++depth;
        else if (ch == QLatin1Char(')')) {
            if (--depth == 0) {
                closeIdx = i;
                break;
            }
        }
    }
    if (closeIdx <= openIdx)
        return out;

    const QString body = ddl.mid(openIdx + 1, closeIdx - openIdx - 1);
    const QStringList defs = splitTopLevelComma(body);
    static const QRegularExpression aggRe(
        QStringLiteral(R"(\b(SUM|MAX|MIN|REPLACE_IF_NOT_NULL|REPLACE|HLL_UNION|BITMAP_UNION|QUANTILE_UNION|GENERIC)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    for (const QString &def : defs) {
        const QString trimmed = def.trimmed();
        if (trimmed.isEmpty())
            continue;
        int nameEnd = -1;
        QString colName;
        if (trimmed.startsWith(QLatin1Char('`'))) {
            const int endTick = trimmed.indexOf(QLatin1Char('`'), 1);
            if (endTick > 1) {
                colName = trimmed.mid(1, endTick - 1);
                nameEnd = endTick + 1;
            }
        } else {
            const int sp = trimmed.indexOf(QRegularExpression(QStringLiteral(R"(\s)")));
            if (sp > 0) {
                colName = trimmed.left(sp);
                nameEnd = sp;
            }
        }
        if (colName.isEmpty() || nameEnd < 0)
            continue;
        const QString rest = trimmed.mid(nameEnd);
        const int commentPos = rest.indexOf(QRegularExpression(QStringLiteral(R"(\bCOMMENT\b)"),
                                                               QRegularExpression::CaseInsensitiveOption));
        const QString beforeComment = commentPos >= 0 ? rest.left(commentPos) : rest;
        const auto m = aggRe.match(beforeComment);
        if (m.hasMatch())
            out.insert(colName.toLower(), m.captured(1).toUpper());
    }
    return out;
}

QString extractDorisTableOptionsTail(const QString &ddl) {
    const int openIdx = ddl.indexOf(QLatin1Char('('));
    if (openIdx < 0)
        return ddl;
    int depth = 0;
    bool inSingle = false;
    bool inBacktick = false;
    for (int i = openIdx; i < ddl.size(); ++i) {
        const QChar ch = ddl.at(i);
        if (inSingle) {
            if (ch == QLatin1Char('\\') && i + 1 < ddl.size())
                ++i;
            else if (ch == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (inBacktick) {
            if (ch == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }
        if (ch == QLatin1Char('\''))
            inSingle = true;
        else if (ch == QLatin1Char('`'))
            inBacktick = true;
        else if (ch == QLatin1Char('('))
            ++depth;
        else if (ch == QLatin1Char(')')) {
            if (--depth == 0)
                return ddl.mid(i + 1).trimmed();
        }
    }
    return {};
}

QString formatClickHouseColumnDef(const OlapColumnSpec &col) {
    QString line = quoteIdentifier(col.name.trimmed(), DatabaseKind::ClickHouse) + QLatin1Char(' ') +
                   applyClickHouseNullable(col.type, col.nullable);
    if (!col.defaultExpr.trimmed().isEmpty())
        line += QStringLiteral(" DEFAULT ") + col.defaultExpr.trimmed();
    if (!col.comment.isEmpty())
        line += QStringLiteral(" COMMENT ") + chStringLiteral(col.comment);
    if (!col.codec.trimmed().isEmpty())
        line += QStringLiteral(" CODEC(%1)").arg(normalizeCodecInner(col.codec));
    return line;
}

QString formatDorisColumnDef(const OlapColumnSpec &col, DorisModelKind modelKind, DatabaseKind kind) {
    QString line = quoteIdentifier(col.name.trimmed(), kind) + QLatin1Char(' ') + col.type.trimmed();
    if (modelKind == DorisModelKind::Aggregate && !col.aggregateKind.trimmed().isEmpty())
        line += QLatin1Char(' ') + col.aggregateKind.trimmed().toUpper();
    line += col.nullable ? QStringLiteral(" NULL") : QStringLiteral(" NOT NULL");
    if (!col.defaultExpr.trimmed().isEmpty())
        line += QStringLiteral(" DEFAULT ") + col.defaultExpr.trimmed();
    if (!col.comment.isEmpty())
        line += QStringLiteral(" COMMENT ") + dorisStringLiteral(col.comment);
    return line;
}

QVector<QPair<QString, QString>> orderRenames(const QVector<QPair<QString, QString>> &renames,
                                              QStringList &warnings) {
    QVector<QPair<QString, QString>> pending = renames;
    QVector<QPair<QString, QString>> ordered;
    ordered.reserve(pending.size());
    while (!pending.isEmpty()) {
        QSet<QString> sources;
        for (const auto &p : pending)
            sources.insert(p.first);
        int picked = -1;
        for (int i = 0; i < pending.size(); ++i) {
            if (!sources.contains(pending.at(i).second)) {
                picked = i;
                break;
            }
        }
        if (picked < 0) {
            warnings << QStringLiteral("检测到字段循环重命名，请确认执行顺序或拆分步骤执行。");
            for (const auto &p : pending)
                ordered.append(p);
            break;
        }
        ordered.append(pending.at(picked));
        pending.removeAt(picked);
    }
    return ordered;
}

bool validateCommonAlterColumns(const QVector<OlapColumnSpec> &beforeCols,
                                const QVector<OlapColumnSpec> &afterCols,
                                bool isClickHouse,
                                DorisModelKind dorisModel,
                                QStringList &errors) {
    if (afterCols.isEmpty()) {
        errors << QStringLiteral("请至少保留一个字段。");
        return false;
    }

    QSet<QString> beforeNames;
    for (const auto &b : beforeCols)
        beforeNames.insert(b.name.trimmed());

    QSet<QString> afterNames;
    QSet<QString> seenOrigins;
    for (int i = 0; i < afterCols.size(); ++i) {
        const auto &col = afterCols.at(i);
        const QString colLabel = quesail::trText(QStringLiteral("第 %1 列名称")).arg(i + 1);
        const bool nameOk = validateAlterIdentifier(col.name, colLabel, true, errors);
        const QString trimmedName = col.name.trimmed();
        if (nameOk) {
            if (afterNames.contains(trimmedName))
                errors << quesail::trText(QStringLiteral("字段名重复：%1。")).arg(trimmedName);
            else
                afterNames.insert(trimmedName);
        }
        const QString origin = col.originalName.trimmed();
        if (!origin.isEmpty()) {
            if (!beforeNames.contains(origin)) {
                errors << quesail::trText(QStringLiteral("字段「%1」的原始名称「%2」不存在，请重新读取表结构。")
                                              .arg(trimmedName, origin));
            } else if (seenOrigins.contains(origin)) {
                errors << quesail::trText(QStringLiteral("原始字段「%1」被重复映射。")).arg(origin);
            } else {
                seenOrigins.insert(origin);
            }
        }
        validateAlterColumnType(col.type, trimmedName.isEmpty() ? colLabel : trimmedName, errors);
        if (!col.defaultExpr.trimmed().isEmpty()) {
            validateAlterSqlExpr(col.defaultExpr,
                                 quesail::trText(QStringLiteral("字段「%1」默认值")).arg(trimmedName),
                                 false,
                                 errors);
        }
        if (hasControlChars(col.comment, true)) {
            errors << quesail::trText(QStringLiteral("字段「%1」注释不能包含空字符或非法控制字符。")).arg(trimmedName);
        }
        if (isClickHouse) {
            if (!col.codec.trimmed().isEmpty()) {
                const QString inner = normalizeCodecInner(col.codec);
                if (inner.isEmpty()) {
                    errors << quesail::trText(QStringLiteral("字段「%1」的 CODEC 参数不能为空。")).arg(trimmedName);
                } else {
                    validateAlterSqlExpr(inner,
                                         quesail::trText(QStringLiteral("字段「%1」CODEC")).arg(trimmedName),
                                         true,
                                         errors);
                }
            }
        } else {
            const QString agg = col.aggregateKind.trimmed().toUpper();
            if (!agg.isEmpty()) {
                if (dorisModel != DorisModelKind::Aggregate) {
                    errors << quesail::trText(QStringLiteral("仅 AGGREGATE KEY 模型支持为字段「%1」设置聚合类型。"))
                                  .arg(trimmedName);
                } else if (!allowedDorisAggKinds().contains(agg)) {
                    errors << quesail::trText(QStringLiteral("字段「%1」的聚合类型无效：%2。"))
                                  .arg(trimmedName, col.aggregateKind);
                }
            }
        }
    }
    return errors.isEmpty();
}

} // namespace

ClickHouseTableSpec readClickHouseTableSpec(Database &db,
                                            const ConnectionProfile &profile,
                                            const QString &database,
                                            const QString &table,
                                            const Cancellation &cancel,
                                            QString *errorOut) {
    ClickHouseTableSpec spec;
    if (cancel && cancel->load()) {
        setError(errorOut, QStringLiteral("操作已取消。"));
        return spec;
    }

    QString dbName = database.trimmed().isEmpty() ? profile.database.trimmed() : database.trimmed();
    if (dbName.isEmpty()) {
        const auto cur = db.execute(QStringLiteral("SELECT currentDatabase()"),
                                    QueryLimits{1, 64 * 1024, 1024}, cancel);
        if (cur.cancelled || !cur.error.isEmpty()) {
            setError(errorOut, cur.cancelled ? QStringLiteral("操作已取消。") : cur.error);
            return spec;
        }
        if (!cur.rows.isEmpty())
            dbName = cur.rows.first().value(0).toString().trimmed();
    }

    QStringList idErrors;
    validateAlterIdentifier(dbName, QStringLiteral("数据库名"), true, idErrors);
    validateAlterIdentifier(table, QStringLiteral("表名"), true, idErrors);
    if (!idErrors.isEmpty()) {
        setError(errorOut, idErrors.join(QLatin1Char(' ')));
        return spec;
    }

    const QString trimmedTable = table.trimmed();
    const QString tableSql = QStringLiteral(
                                 "SELECT engine, sorting_key, partition_key, primary_key, engine_full, comment "
                                 "FROM system.tables WHERE database = %1 AND name = %2")
                                 .arg(chStringLiteral(dbName), chStringLiteral(trimmedTable));
    const auto tableRes = db.execute(tableSql, QueryLimits{kMetaRowLimit, kMetaByteLimit, kMetaCellLimit}, cancel);
    if (tableRes.cancelled) {
        setError(errorOut, QStringLiteral("操作已取消。"));
        return spec;
    }
    if (!tableRes.error.isEmpty()) {
        setError(errorOut, tableRes.error);
        return spec;
    }
    if (tableRes.rows.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("未找到 ClickHouse 表 %1.%2。")).arg(dbName, trimmedTable));
        return spec;
    }

    const QStringList &tCols = tableRes.columns;
    const QString engineName = rowValue(tableRes, 0, findColumnIndex(tCols, QStringLiteral("engine")), 0).toString();
    const QString sortingKey = rowValue(tableRes, 0, findColumnIndex(tCols, QStringLiteral("sorting_key")), 1).toString();
    const QString partitionKey = rowValue(tableRes, 0, findColumnIndex(tCols, QStringLiteral("partition_key")), 2).toString();
    const QString primaryKey = rowValue(tableRes, 0, findColumnIndex(tCols, QStringLiteral("primary_key")), 3).toString();
    const QString engineFull = rowValue(tableRes, 0, findColumnIndex(tCols, QStringLiteral("engine_full")), 4).toString();
    const QString tableComment = rowValue(tableRes, 0, findColumnIndex(tCols, QStringLiteral("comment")), 5).toString();

    spec.database = dbName;
    spec.tableName = trimmedTable;
    parseClickHouseEngine(engineName, engineFull, spec);
    spec.orderBy = splitTopLevelComma(sortingKey);
    spec.partitionBy = partitionKey.trimmed();
    spec.primaryKey = primaryKey.trimmed();
    spec.ttlExpr = extractClickHouseTtlFromEngineFull(engineFull);
    spec.comment = tableComment;

    const QString colSql = QStringLiteral(
                               "SELECT name, type, default_kind, default_expression, compression_codec, comment "
                               "FROM system.columns WHERE database = %1 AND table = %2 ORDER BY position")
                               .arg(chStringLiteral(dbName), chStringLiteral(trimmedTable));
    const auto colRes = db.execute(colSql, QueryLimits{kMetaRowLimit, kMetaByteLimit, kMetaCellLimit}, cancel);
    if (colRes.cancelled) {
        setError(errorOut, QStringLiteral("操作已取消。"));
        return {};
    }
    if (!colRes.error.isEmpty()) {
        setError(errorOut, colRes.error);
        return {};
    }

    QSet<QString> orderKeySet;
    for (const QString &k : spec.orderBy)
        orderKeySet.insert(unquoteIdentifierToken(k));

    const QStringList &cCols = colRes.columns;
    const int iName = findColumnIndex(cCols, QStringLiteral("name"));
    const int iType = findColumnIndex(cCols, QStringLiteral("type"));
    const int iDefaultKind = findColumnIndex(cCols, QStringLiteral("default_kind"));
    const int iDefaultExpr = findColumnIndex(cCols, QStringLiteral("default_expression"));
    const int iCodec = findColumnIndex(cCols, QStringLiteral("compression_codec"));
    const int iComment = findColumnIndex(cCols, QStringLiteral("comment"));

    spec.columns.reserve(colRes.rows.size());
    for (int r = 0; r < colRes.rows.size(); ++r) {
        OlapColumnSpec col;
        col.name = rowValue(colRes, r, iName, 0).toString();
        col.originalName = col.name;
        const QString rawType = rowValue(colRes, r, iType, 1).toString();
        col.type = unwrapClickHouseNullable(rawType, &col.nullable);
        const QString defaultKind = rowValue(colRes, r, iDefaultKind, 2).toString().trimmed();
        const QString defaultExpr = rowValue(colRes, r, iDefaultExpr, 3).toString().trimmed();
        if (defaultKind.isEmpty() || defaultKind.compare(QLatin1String("DEFAULT"), Qt::CaseInsensitive) == 0)
            col.defaultExpr = defaultExpr;
        col.codec = normalizeCodecInner(rowValue(colRes, r, iCodec, 4).toString());
        col.comment = rowValue(colRes, r, iComment, 5).toString();
        col.isKey = orderKeySet.contains(col.name);
        spec.columns.append(col);
    }

    if (spec.columns.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("ClickHouse 表 %1.%2 未返回任何字段定义。")).arg(dbName, trimmedTable));
        return {};
    }
    return spec;
}

DorisTableSpec readDorisTableSpec(Database &db,
                                  const ConnectionProfile &profile,
                                  const QString &database,
                                  const QString &table,
                                  const Cancellation &cancel,
                                  QString *errorOut) {
    DorisTableSpec spec;
    if (cancel && cancel->load()) {
        setError(errorOut, QStringLiteral("操作已取消。"));
        return spec;
    }

    QString dbName = database.trimmed().isEmpty() ? profile.database.trimmed() : database.trimmed();
    QStringList idErrors;
    validateAlterIdentifier(dbName, QStringLiteral("数据库名"), true, idErrors);
    validateAlterIdentifier(table, QStringLiteral("表名"), true, idErrors);
    if (!idErrors.isEmpty()) {
        setError(errorOut, idErrors.join(QLatin1Char(' ')));
        return spec;
    }

    const QString trimmedTable = table.trimmed();
    const bool isStarRocks = (profile.driver == DatabaseKind::StarRocks);
    const DatabaseKind kind = isStarRocks ? DatabaseKind::StarRocks : DatabaseKind::Doris;
    spec.database = dbName;
    spec.tableName = trimmedTable;
    spec.starRocks = isStarRocks;

    const QString createSql = QStringLiteral("SHOW CREATE TABLE %1").arg(qualifiedTable(dbName, trimmedTable, kind));
    const auto createRes = db.execute(createSql, QueryLimits{16, kMetaByteLimit, kMetaCellLimit}, cancel);
    if (createRes.cancelled) {
        setError(errorOut, QStringLiteral("操作已取消。"));
        return {};
    }
    if (!createRes.error.isEmpty()) {
        setError(errorOut, createRes.error);
        return {};
    }
    if (createRes.rows.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("未找到表 %1.%2 的建表定义。")).arg(dbName, trimmedTable));
        return {};
    }

    const int ddlColIdx = findColumnIndex(createRes.columns, QStringLiteral("Create Table"));
    const QString ddl = rowValue(createRes, 0, ddlColIdx, createRes.columns.size() > 1 ? 1 : 0).toString();
    const QString tail = extractDorisTableOptionsTail(ddl);
    const QHash<QString, QString> aggKindsByCol = parseDorisAggregateKindsFromDdl(ddl);

    static const QRegularExpression modelRe(
        QStringLiteral(R"(\b(DUPLICATE|AGGREGATE|UNIQUE|PRIMARY)\s+KEY\s*\(([^)]*)\))"),
        QRegularExpression::CaseInsensitiveOption);
    const auto modelMatch = modelRe.match(tail);
    if (modelMatch.hasMatch()) {
        const QString modelWord = modelMatch.captured(1).toUpper();
        if (modelWord == QLatin1String("AGGREGATE"))
            spec.modelKind = DorisModelKind::Aggregate;
        else if (modelWord == QLatin1String("UNIQUE"))
            spec.modelKind = DorisModelKind::Unique;
        else if (modelWord == QLatin1String("PRIMARY"))
            spec.modelKind = DorisModelKind::PrimaryKey;
        else
            spec.modelKind = DorisModelKind::Duplicate;

        for (const QString &k : splitTopLevelComma(modelMatch.captured(2))) {
            const QString cleaned = unquoteIdentifierToken(k);
            if (!cleaned.isEmpty())
                spec.keyColumns << cleaned;
        }
    }

    static const QRegularExpression tableCommentRe(
        QStringLiteral(R"(\bCOMMENT\s+'((?:\\.|''|[^'])*)')"),
        QRegularExpression::CaseInsensitiveOption);
    const int propsPos = tail.indexOf(QRegularExpression(QStringLiteral(R"(\bPROPERTIES\b)"),
                                                         QRegularExpression::CaseInsensitiveOption));
    const QString beforeProps = propsPos >= 0 ? tail.left(propsPos) : tail;
    const auto commentMatch = tableCommentRe.match(beforeProps);
    if (commentMatch.hasMatch())
        spec.comment = unescapeSqlString(commentMatch.captured(1));

    static const QRegularExpression partRe(
        QStringLiteral(R"(\bPARTITION\s+BY\s+([\s\S]+?)(?=\bDISTRIBUTED\s+BY\b|\bPROPERTIES\b|$))"),
        QRegularExpression::CaseInsensitiveOption);
    const auto partMatch = partRe.match(beforeProps);
    if (partMatch.hasMatch())
        spec.partitionByRangeOrList = partMatch.captured(1).trimmed();

    static const QRegularExpression randomDistRe(
        QStringLiteral(R"(\bDISTRIBUTED\s+BY\s+RANDOM(?:\s+BUCKETS\s+(\d+|AUTO))?)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression hashDistRe(
        QStringLiteral(R"(\bDISTRIBUTED\s+BY\s+HASH\s*\(([^)]*)\)(?:\s+BUCKETS\s+(\d+|AUTO))?)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto randMatch = randomDistRe.match(tail);
    if (randMatch.hasMatch()) {
        spec.distributedRandom = true;
        bool ok = false;
        const int b = randMatch.captured(1).toInt(&ok);
        if (ok && b > 0)
            spec.buckets = b;
    } else {
        const auto hashMatch = hashDistRe.match(tail);
        if (hashMatch.hasMatch()) {
            spec.distributedRandom = false;
            for (const QString &col : splitTopLevelComma(hashMatch.captured(1))) {
                const QString cleaned = unquoteIdentifierToken(col);
                if (!cleaned.isEmpty())
                    spec.distributedHashColumns << cleaned;
            }
            bool ok = false;
            const int b = hashMatch.captured(2).toInt(&ok);
            if (ok && b > 0)
                spec.buckets = b;
        }
    }

    static const QRegularExpression replRe(
        QStringLiteral(R"(["']replication_num["']\s*=\s*["']?(\d+)["']?)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto replMatch = replRe.match(tail);
    if (replMatch.hasMatch()) {
        bool ok = false;
        const int n = replMatch.captured(1).toInt(&ok);
        if (ok && n > 0)
            spec.replicationNum = n;
    }

    const QString colSql = QStringLiteral(
                               "SELECT COLUMN_NAME, COLUMN_TYPE, IS_NULLABLE, COLUMN_DEFAULT, COLUMN_COMMENT, COLUMN_KEY "
                               "FROM information_schema.columns "
                               "WHERE TABLE_SCHEMA = %1 AND TABLE_NAME = %2 ORDER BY ORDINAL_POSITION")
                               .arg(dorisStringLiteral(dbName), dorisStringLiteral(trimmedTable));
    const auto colRes = db.execute(colSql, QueryLimits{kMetaRowLimit, kMetaByteLimit, kMetaCellLimit}, cancel);
    if (colRes.cancelled) {
        setError(errorOut, QStringLiteral("操作已取消。"));
        return {};
    }
    if (!colRes.error.isEmpty()) {
        setError(errorOut, colRes.error);
        return {};
    }

    QSet<QString> keySetLower;
    for (const QString &k : spec.keyColumns)
        keySetLower.insert(k.toLower());

    const QStringList &cCols = colRes.columns;
    const int iName = findColumnIndex(cCols, QStringLiteral("COLUMN_NAME"));
    int iType = findColumnIndex(cCols, QStringLiteral("COLUMN_TYPE"));
    if (iType < 0)
        iType = findColumnIndex(cCols, QStringLiteral("DATA_TYPE"));
    const int iNull = findColumnIndex(cCols, QStringLiteral("IS_NULLABLE"));
    const int iDefault = findColumnIndex(cCols, QStringLiteral("COLUMN_DEFAULT"));
    const int iComment = findColumnIndex(cCols, QStringLiteral("COLUMN_COMMENT"));
    const int iKey = findColumnIndex(cCols, QStringLiteral("COLUMN_KEY"));

    spec.columns.reserve(colRes.rows.size());
    for (int r = 0; r < colRes.rows.size(); ++r) {
        OlapColumnSpec col;
        col.name = rowValue(colRes, r, iName, 0).toString();
        col.originalName = col.name;
        col.type = rowValue(colRes, r, iType, 1).toString().trimmed();
        const QString nullableStr = rowValue(colRes, r, iNull, 2).toString().trimmed();
        col.nullable = (nullableStr.compare(QLatin1String("YES"), Qt::CaseInsensitive) == 0);
        const QVariant defVar = rowValue(colRes, r, iDefault, 3);
        if (defVar.isValid() && !defVar.isNull())
            col.defaultExpr = defVar.toString().trimmed();
        col.comment = rowValue(colRes, r, iComment, 4).toString();
        const QString colKey = rowValue(colRes, r, iKey, 5).toString().trimmed().toUpper();
        col.isKey = keySetLower.contains(col.name.toLower()) ||
                    colKey == QLatin1String("PRI") || colKey == QLatin1String("DUP") ||
                    colKey == QLatin1String("AGG") || colKey == QLatin1String("UNI");
        if (spec.modelKind == DorisModelKind::Aggregate)
            col.aggregateKind = aggKindsByCol.value(col.name.toLower());
        spec.columns.append(col);
    }

    if (spec.columns.isEmpty()) {
        setError(errorOut, quesail::trText(QStringLiteral("表 %1.%2 未返回任何字段定义。")).arg(dbName, trimmedTable));
        return {};
    }
    return spec;
}

OlapTableAlterResult buildClickHouseAlterTableSql(const ClickHouseTableSpec &before,
                                                  const ClickHouseTableSpec &after) {
    OlapTableAlterResult result;
    const QString targetDb = before.database.trimmed().isEmpty() ? after.database.trimmed() : before.database.trimmed();
    const QString targetTbl = before.tableName.trimmed().isEmpty() ? after.tableName.trimmed() : before.tableName.trimmed();
    validateAlterIdentifier(targetDb, QStringLiteral("数据库名"), false, result.errors);
    validateAlterIdentifier(targetTbl, QStringLiteral("表名"), true, result.errors);

    if (hasControlChars(after.comment, true))
        result.errors << QStringLiteral("表注释不能包含空字符或非法控制字符。");
    if (!after.ttlExpr.trimmed().isEmpty())
        validateAlterSqlExpr(after.ttlExpr, QStringLiteral("TTL 表达式"), true, result.errors);

    validateCommonAlterColumns(before.columns, after.columns, true, DorisModelKind::Duplicate, result.errors);

    // Immutable clause warnings
    if (before.engine != after.engine) {
        result.warnings << quesail::trText(QStringLiteral("ClickHouse 表引擎（%1 → %2）不可通过 ALTER TABLE 修改，已忽略该变更。"))
                               .arg(clickHouseEngineName(before.engine), clickHouseEngineName(after.engine));
    }
    if (before.partitionBy.trimmed() != after.partitionBy.trimmed()) {
        result.warnings << QStringLiteral("ClickHouse PARTITION BY 不可通过 ALTER TABLE 修改，已忽略该变更。");
    }
    if (normalizeExprList(before.orderBy) != normalizeExprList(after.orderBy)) {
        result.warnings << QStringLiteral("ClickHouse ORDER BY 排序键不可通过 ALTER TABLE 修改，已忽略该变更。");
    }
    if (before.primaryKey.trimmed() != after.primaryKey.trimmed()) {
        result.warnings << QStringLiteral("ClickHouse PRIMARY KEY 不可通过 ALTER TABLE 修改，已忽略该变更。");
    }
    if (!before.database.trimmed().isEmpty() && !after.database.trimmed().isEmpty() &&
        before.database.trimmed() != after.database.trimmed()) {
        result.warnings << QStringLiteral("不支持在此界面直接修改所属数据库。");
    }
    if (!before.tableName.trimmed().isEmpty() && !after.tableName.trimmed().isEmpty() &&
        before.tableName.trimmed() != after.tableName.trimmed()) {
        result.warnings << QStringLiteral("不支持在此界面直接重命名表，请使用右键「重命名表」。");
    }

    if (!result.errors.isEmpty())
        return result;

    const QString target = qualifiedTable(targetDb, targetTbl, DatabaseKind::ClickHouse);
    QHash<QString, OlapColumnSpec> beforeMap;
    for (const auto &col : before.columns)
        beforeMap.insert(col.name.trimmed(), col);

    QSet<QString> keyCols;
    for (const QString &k : before.orderBy)
        keyCols.insert(unquoteIdentifierToken(k));
    for (const QString &k : splitTopLevelComma(before.primaryKey))
        keyCols.insert(unquoteIdentifierToken(k));

    QSet<QString> retainedOrigins;
    QVector<QPair<QString, QString>> renames;
    QVector<OlapColumnSpec> addedCols;
    QStringList modifyStmts;

    for (const auto &col : after.columns) {
        const QString origin = col.originalName.trimmed();
        const QString curName = col.name.trimmed();
        if (origin.isEmpty()) {
            addedCols.append(col);
            continue;
        }
        retainedOrigins.insert(origin);
        const auto &b = beforeMap[origin];
        if (origin != curName) {
            renames.append(qMakePair(origin, curName));
            if (keyCols.contains(origin)) {
                result.warnings << quesail::trText(QStringLiteral("字段「%1」参与排序键/主键，ClickHouse 可能拒绝重命名。")).arg(origin);
            }
        }

        const QString beforeType = applyClickHouseNullable(b.type, b.nullable);
        const QString afterType = applyClickHouseNullable(col.type, col.nullable);
        const QString beforeDef = b.defaultExpr.trimmed();
        const QString afterDef = col.defaultExpr.trimmed();
        const QString beforeCodec = normalizeCodecInner(b.codec);
        const QString afterCodec = normalizeCodecInner(col.codec);
        const bool typeChanged = (beforeType != afterType);
        const bool defChanged = (beforeDef != afterDef);
        const bool codecChanged = (beforeCodec != afterCodec);
        const bool commentChanged = (b.comment != col.comment);

        if (typeChanged || defChanged || codecChanged || commentChanged) {
            if (typeChanged && keyCols.contains(origin)) {
                result.warnings << quesail::trText(QStringLiteral("字段「%1」参与排序键/主键，修改类型可能被 ClickHouse 拒绝。")).arg(origin);
            }
            const bool needFullModify = typeChanged || (defChanged && !afterDef.isEmpty()) ||
                                        (codecChanged && !afterCodec.isEmpty()) ||
                                        (commentChanged && !col.comment.isEmpty());
            if (needFullModify) {
                modifyStmts << QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2;")
                                   .arg(target, formatClickHouseColumnDef(col));
            }
            if (defChanged && afterDef.isEmpty()) {
                modifyStmts << QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2 REMOVE DEFAULT;")
                                   .arg(target, quoteIdentifier(curName, DatabaseKind::ClickHouse));
            }
            if (codecChanged && afterCodec.isEmpty()) {
                modifyStmts << QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2 REMOVE CODEC;")
                                   .arg(target, quoteIdentifier(curName, DatabaseKind::ClickHouse));
            }
            if (commentChanged && col.comment.isEmpty()) {
                modifyStmts << QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2 REMOVE COMMENT;")
                                   .arg(target, quoteIdentifier(curName, DatabaseKind::ClickHouse));
            }
        }
    }

    // 1. DROP COLUMN
    for (const auto &b : before.columns) {
        const QString bName = b.name.trimmed();
        if (!retainedOrigins.contains(bName)) {
            if (keyCols.contains(bName)) {
                result.warnings << quesail::trText(QStringLiteral("字段「%1」参与排序键/主键，ClickHouse 可能拒绝删除。")).arg(bName);
            }
            result.statements << QStringLiteral("ALTER TABLE %1 DROP COLUMN %2;")
                                     .arg(target, quoteIdentifier(bName, DatabaseKind::ClickHouse));
        }
    }

    // 2. RENAME COLUMN
    for (const auto &pair : orderRenames(renames, result.warnings)) {
        result.statements << QStringLiteral("ALTER TABLE %1 RENAME COLUMN %2 TO %3;")
                                 .arg(target,
                                      quoteIdentifier(pair.first, DatabaseKind::ClickHouse),
                                      quoteIdentifier(pair.second, DatabaseKind::ClickHouse));
    }

    // 3. ADD COLUMN
    for (const auto &col : addedCols) {
        result.statements << QStringLiteral("ALTER TABLE %1 ADD COLUMN %2;")
                                 .arg(target, formatClickHouseColumnDef(col));
    }

    // 4. MODIFY COLUMN
    for (const QString &stmt : modifyStmts)
        result.statements << stmt;

    // 5. MODIFY COMMENT
    if (before.comment != after.comment) {
        result.statements << QStringLiteral("ALTER TABLE %1 MODIFY COMMENT %2;")
                                 .arg(target, chStringLiteral(after.comment));
    }

    // 6. MODIFY TTL / REMOVE TTL
    const QString beforeTtl = before.ttlExpr.trimmed();
    const QString afterTtl = after.ttlExpr.trimmed();
    if (beforeTtl != afterTtl) {
        if (afterTtl.isEmpty()) {
            result.statements << QStringLiteral("ALTER TABLE %1 REMOVE TTL;").arg(target);
        } else {
            result.statements << QStringLiteral("ALTER TABLE %1 MODIFY TTL %2;").arg(target, afterTtl);
        }
    }

    return result;
}

OlapTableAlterResult buildDorisAlterTableSql(const DorisTableSpec &before,
                                             const DorisTableSpec &after) {
    OlapTableAlterResult result;
    const bool isStarRocks = before.starRocks || after.starRocks;
    const DatabaseKind kind = isStarRocks ? DatabaseKind::StarRocks : DatabaseKind::Doris;
    const QString targetDb = before.database.trimmed().isEmpty() ? after.database.trimmed() : before.database.trimmed();
    const QString targetTbl = before.tableName.trimmed().isEmpty() ? after.tableName.trimmed() : before.tableName.trimmed();
    validateAlterIdentifier(targetDb, QStringLiteral("数据库名"), false, result.errors);
    validateAlterIdentifier(targetTbl, QStringLiteral("表名"), true, result.errors);

    if (hasControlChars(after.comment, true))
        result.errors << QStringLiteral("表注释不能包含空字符或非法控制字符。");
    if (after.replicationNum <= 0 || after.replicationNum > 32)
        result.errors << QStringLiteral("副本数（replication_num）必须为 1 至 32 之间的整数。");

    validateCommonAlterColumns(before.columns, after.columns, false, before.modelKind, result.errors);

    // Immutable model / key / distribution warnings
    if (before.modelKind != after.modelKind) {
        result.warnings << quesail::trText(QStringLiteral("数据模型（%1 → %2）不可通过 ALTER TABLE 修改，已忽略该变更。"))
                               .arg(dorisModelKeyword(before.modelKind, isStarRocks),
                                    dorisModelKeyword(after.modelKind, isStarRocks));
    }
    if (normalizeExprList(before.keyColumns) != normalizeExprList(after.keyColumns)) {
        result.warnings << QStringLiteral("Key 字段定义不可通过 ALTER TABLE 修改，已忽略该变更。");
    }
    if (before.partitionByRangeOrList.trimmed() != after.partitionByRangeOrList.trimmed()) {
        result.warnings << QStringLiteral("分区定义变更不可通过此简化 ALTER 生成，已忽略该变更。");
    }
    if (before.distributedRandom != after.distributedRandom ||
        before.buckets != after.buckets ||
        normalizeExprList(before.distributedHashColumns) != normalizeExprList(after.distributedHashColumns)) {
        result.warnings << QStringLiteral("分布策略或分桶数（DISTRIBUTED BY / BUCKETS）不可直接修改，已忽略该变更。");
    }
    if (!before.database.trimmed().isEmpty() && !after.database.trimmed().isEmpty() &&
        before.database.trimmed() != after.database.trimmed()) {
        result.warnings << QStringLiteral("不支持在此界面直接修改所属数据库。");
    }
    if (!before.tableName.trimmed().isEmpty() && !after.tableName.trimmed().isEmpty() &&
        before.tableName.trimmed() != after.tableName.trimmed()) {
        result.warnings << QStringLiteral("不支持在此界面直接重命名表，请使用右键「重命名表」。");
    }

    if (!result.errors.isEmpty())
        return result;

    const QString target = qualifiedTable(targetDb, targetTbl, kind);
    QHash<QString, OlapColumnSpec> beforeMap;
    for (const auto &col : before.columns)
        beforeMap.insert(col.name.trimmed(), col);

    QSet<QString> keyColsLower;
    for (const QString &k : before.keyColumns)
        keyColsLower.insert(k.trimmed().toLower());

    QSet<QString> retainedOrigins;
    QVector<QPair<QString, QString>> renames;
    QVector<OlapColumnSpec> addedCols;
    QStringList modifyStmts;

    for (const auto &col : after.columns) {
        const QString origin = col.originalName.trimmed();
        const QString curName = col.name.trimmed();
        if (origin.isEmpty()) {
            addedCols.append(col);
            continue;
        }
        retainedOrigins.insert(origin);
        const auto &b = beforeMap[origin];
        if (origin != curName) {
            renames.append(qMakePair(origin, curName));
            if (keyColsLower.contains(origin.toLower())) {
                result.warnings << quesail::trText(QStringLiteral("字段「%1」是 Key 列，重命名可能被数据库拒绝。")).arg(origin);
            }
        }

        const bool typeChanged = (b.type.trimmed().compare(col.type.trimmed(), Qt::CaseInsensitive) != 0);
        const bool nullChanged = (b.nullable != col.nullable);
        const bool defChanged = (b.defaultExpr.trimmed() != col.defaultExpr.trimmed());
        const bool commentChanged = (b.comment != col.comment);
        const bool aggChanged = (b.aggregateKind.trimmed().toUpper() != col.aggregateKind.trimmed().toUpper());

        if (typeChanged || nullChanged || defChanged || commentChanged || aggChanged) {
            if ((typeChanged || nullChanged) && keyColsLower.contains(origin.toLower())) {
                result.warnings << quesail::trText(QStringLiteral("字段「%1」是 Key 列，Schema Change 变更可能受限。")).arg(origin);
            }
            modifyStmts << QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2;")
                               .arg(target, formatDorisColumnDef(col, before.modelKind, kind));
        }
    }

    // 1. DROP COLUMN
    for (const auto &b : before.columns) {
        const QString bName = b.name.trimmed();
        if (!retainedOrigins.contains(bName)) {
            if (keyColsLower.contains(bName.toLower())) {
                result.warnings << quesail::trText(QStringLiteral("字段「%1」是 Key 列，数据库可能拒绝删除。")).arg(bName);
            }
            result.statements << QStringLiteral("ALTER TABLE %1 DROP COLUMN %2;")
                                     .arg(target, quoteIdentifier(bName, kind));
        }
    }

    // 2. RENAME COLUMN
    for (const auto &pair : orderRenames(renames, result.warnings)) {
        result.statements << QStringLiteral("ALTER TABLE %1 RENAME COLUMN %2 %3;")
                                 .arg(target,
                                      quoteIdentifier(pair.first, kind),
                                      quoteIdentifier(pair.second, kind));
    }

    // 3. ADD COLUMN
    for (const auto &col : addedCols) {
        result.statements << QStringLiteral("ALTER TABLE %1 ADD COLUMN %2;")
                                 .arg(target, formatDorisColumnDef(col, before.modelKind, kind));
    }

    // 4. MODIFY COLUMN
    for (const QString &stmt : modifyStmts)
        result.statements << stmt;

    // 5. MODIFY COMMENT
    if (before.comment != after.comment) {
        result.statements << QStringLiteral("ALTER TABLE %1 MODIFY COMMENT %2;")
                                 .arg(target, dorisStringLiteral(after.comment));
    }

    // 6. SET ("replication_num" = "N")
    if (before.replicationNum != after.replicationNum) {
        result.statements << QStringLiteral("ALTER TABLE %1 SET (%2 = %3);")
                                 .arg(target,
                                      dorisDoubleQuoted(QStringLiteral("replication_num")),
                                      dorisDoubleQuoted(QString::number(after.replicationNum)));
    }

    return result;
}

} // namespace quesail
