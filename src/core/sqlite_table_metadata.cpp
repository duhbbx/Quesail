#include "quesail/i18n.hpp"
#include "table_design_internal.hpp"
#include <algorithm>

namespace quesail::design {
namespace {

bool isWord(const Token &token, const char *keyword) {
    return token.kind == sql::TokenKind::Word &&
           token.text.compare(QLatin1String(keyword), Qt::CaseInsensitive) == 0;
}

bool isSymbol(const Token &token, const char *symbol) {
    return token.kind == sql::TokenKind::Symbol && token.text == QLatin1String(symbol);
}

QVector<Token> stripComments(const QVector<Token> &raw) {
    QVector<Token> out;
    out.reserve(raw.size());
    for (const auto &token : raw) {
        if (token.kind != sql::TokenKind::Comment)
            out << token;
    }
    return out;
}

QString stripSqlComments(const QString &source) {
    const auto raw = tokens(source, K::SQLite);
    QByteArray bytes = source.toUtf8();
    for (int i = int(raw.size()) - 1; i >= 0; --i) {
        const auto &token = raw.at(i);
        if (token.kind == sql::TokenKind::Comment && token.begin >= 0 &&
            token.end >= token.begin && token.end <= bytes.size()) {
            bytes.replace(token.begin, token.end - token.begin, " ");
        }
    }
    return QString::fromUtf8(bytes);
}

QString snippetText(const QString &source, int maxChars = 120) {
    QString text = stripSqlComments(source).simplified();
    if (text.size() > maxChars)
        text = text.left(maxChars) + QStringLiteral("...");
    return text;
}

QString unquoteSqliteIdent(QString text) {
    if (text.size() >= 2) {
        const QChar first = text.front();
        const QChar last = text.back();
        if ((first == QLatin1Char('"') && last == QLatin1Char('"')) ||
            (first == QLatin1Char('`') && last == QLatin1Char('`')) ||
            (first == QLatin1Char('\'') && last == QLatin1Char('\''))) {
            const QString delim(first);
            text = text.mid(1, int(text.size()) - 2);
            text.replace(delim + delim, delim);
            return text;
        }
        if (first == QLatin1Char('[') && last == QLatin1Char(']')) {
            text = text.mid(1, int(text.size()) - 2);
            text.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return text;
        }
    }
    return text;
}

QString readIdent(const QString &source, const QVector<Token> &ts, int index, int &nextIndex) {
    if (index < 0 || index >= int(ts.size())) {
        nextIndex = index;
        return {};
    }
    if (isSymbol(ts.at(index), "[")) {
        for (int j = index + 1; j < int(ts.size()); ++j) {
            if (isSymbol(ts.at(j), "]")) {
                QString raw = slice(source, ts.at(index).end, ts.at(j).begin);
                raw.replace(QStringLiteral("]]"), QStringLiteral("]"));
                nextIndex = j + 1;
                return raw;
            }
        }
    }
    nextIndex = index + 1;
    return unquoteSqliteIdent(ts.at(index).text);
}

int findMatchingParen(const QVector<Token> &ts, int openIndex) {
    if (openIndex < 0 || openIndex >= int(ts.size()) || !isSymbol(ts.at(openIndex), "("))
        return -1;
    int depth = 0;
    for (int i = openIndex; i < int(ts.size()); ++i) {
        if (isSymbol(ts.at(i), "("))
            ++depth;
        else if (isSymbol(ts.at(i), ")") && --depth == 0)
            return i;
    }
    return -1;
}

QString extractBalancedParen(const QString &source, const QVector<Token> &ts, int openIndex, int *closeOut = nullptr) {
    const int closeIndex = findMatchingParen(ts, openIndex);
    if (closeIndex < 0)
        return {};
    if (closeOut)
        *closeOut = closeIndex;
    return slice(source, ts.at(openIndex).end, ts.at(closeIndex).begin);
}

QStringList splitTopLevelCommaParts(const QString &body) {
    const auto ts = stripComments(tokens(body, K::SQLite));
    QStringList out;
    int depth = 0;
    int start = 0;
    for (int i = 0; i < int(ts.size()); ++i) {
        const auto &token = ts.at(i);
        if (token.kind != sql::TokenKind::Symbol)
            continue;
        if (token.text == QLatin1String("(")) {
            ++depth;
        } else if (token.text == QLatin1String(")")) {
            --depth;
        } else if (token.text == QLatin1String(",") && depth == 0) {
            out << slice(body, start, token.begin).trimmed();
            start = token.end;
        }
    }
    out << slice(body, start, body.toUtf8().size()).trimmed();
    return out;
}

bool isVirtualTableDdl(const QVector<Token> &ts) {
    int i = 0;
    if (i >= int(ts.size()) || !isWord(ts.at(i), "CREATE"))
        return false;
    ++i;
    if (i < int(ts.size()) && (isWord(ts.at(i), "TEMP") || isWord(ts.at(i), "TEMPORARY")))
        ++i;
    return i + 1 < int(ts.size()) && isWord(ts.at(i), "VIRTUAL") && isWord(ts.at(i + 1), "TABLE");
}

bool isTableConstraintStarter(const QVector<Token> &pts, int index) {
    if (index < 0 || index >= int(pts.size()))
        return false;
    if (isWord(pts.at(index), "PRIMARY") && index + 1 < int(pts.size()) && isWord(pts.at(index + 1), "KEY"))
        return true;
    if (isWord(pts.at(index), "FOREIGN") && index + 1 < int(pts.size()) && isWord(pts.at(index + 1), "KEY"))
        return true;
    if (isWord(pts.at(index), "UNIQUE") && index + 1 < int(pts.size()) && isSymbol(pts.at(index + 1), "("))
        return true;
    if (isWord(pts.at(index), "CHECK") && index + 1 < int(pts.size()) && isSymbol(pts.at(index + 1), "("))
        return true;
    return false;
}

bool isOnConflictAction(const QVector<Token> &pts, int &i) {
    if (i + 2 < int(pts.size()) && isWord(pts.at(i), "ON") && isWord(pts.at(i + 1), "CONFLICT")) {
        i += 3;
        return true;
    }
    return false;
}

void parseSqliteForeignRule(TableObject &object, const QString &clause) {
    const auto ts = stripComments(tokens(clause, K::SQLite));
    for (int i = 0; i < int(ts.size()); ++i) {
        if (isWord(ts.at(i), "REFERENCES") && i + 1 < int(ts.size())) {
            int j = i + 1;
            QString first = readIdent(clause, ts, j, j);
            object.referenceTable = first;
            while (j + 1 < int(ts.size()) && isSymbol(ts.at(j), ".")) {
                object.referenceSchema = object.referenceTable;
                object.referenceTable = readIdent(clause, ts, j + 1, j);
            }
            if (j < int(ts.size()) && isSymbol(ts.at(j), "(")) {
                int closeIdx = -1;
                const QString cols = stripSqlComments(extractBalancedParen(clause, ts, j, &closeIdx));
                if (closeIdx >= 0) {
                    object.referenceColumns = parseIdentifierList(cols, K::SQLite);
                    j = closeIdx + 1;
                }
            }
            i = j - 1;
            continue;
        }
        if (isWord(ts.at(i), "ON") && i + 2 < int(ts.size())) {
            const QString which = ts.at(i + 1).text.toUpper();
            QString rule = ts.at(i + 2).text.toUpper();
            if ((rule == QLatin1String("SET") || rule == QLatin1String("NO")) && i + 3 < int(ts.size()))
                rule += QLatin1Char(' ') + ts.at(i + 3).text.toUpper();
            if (which == QLatin1String("DELETE"))
                object.onDelete = rule;
            else if (which == QLatin1String("UPDATE"))
                object.onUpdate = rule;
            continue;
        }
        if (isWord(ts.at(i), "DEFERRABLE") && (i == 0 || !isWord(ts.at(i - 1), "NOT")))
            object.deferrable = true;
        if (isWord(ts.at(i), "INITIALLY") && i + 1 < int(ts.size()))
            object.initiallyDeferred = isWord(ts.at(i + 1), "DEFERRED");
    }
}

int consumeForeignKeyClause(const QString &part, const QVector<Token> &pts, int refIndex) {
    int j = refIndex + 1;
    if (j >= int(pts.size()))
        return j;
    // Target table name (optionally schema-qualified)
    readIdent(part, pts, j, j);
    while (j + 1 < int(pts.size()) && isSymbol(pts.at(j), ".")) {
        readIdent(part, pts, j + 1, j);
    }
    // Optional referenced column list
    if (j < int(pts.size()) && isSymbol(pts.at(j), "(")) {
        const int closeIdx = findMatchingParen(pts, j);
        if (closeIdx >= 0)
            j = closeIdx + 1;
    }
    // Optional ON DELETE/UPDATE, MATCH, [NOT] DEFERRABLE [INITIALLY ...]
    while (j < int(pts.size())) {
        if (isWord(pts.at(j), "ON") && j + 2 < int(pts.size()) &&
            (isWord(pts.at(j + 1), "DELETE") || isWord(pts.at(j + 1), "UPDATE"))) {
            const bool twoWordAction = isWord(pts.at(j + 2), "SET") || isWord(pts.at(j + 2), "NO");
            j += (twoWordAction && j + 3 < int(pts.size())) ? 4 : 3;
            continue;
        }
        if (isWord(pts.at(j), "MATCH") && j + 1 < int(pts.size())) {
            j += 2;
            continue;
        }
        if (isWord(pts.at(j), "NOT") && j + 1 < int(pts.size()) && isWord(pts.at(j + 1), "DEFERRABLE")) {
            j += 2;
            if (j + 1 < int(pts.size()) && isWord(pts.at(j), "INITIALLY"))
                j += 2;
            continue;
        }
        if (isWord(pts.at(j), "DEFERRABLE")) {
            ++j;
            if (j + 1 < int(pts.size()) && isWord(pts.at(j), "INITIALLY"))
                j += 2;
            continue;
        }
        break;
    }
    return j;
}

} // namespace

void parseSqliteTableDdl(TableDefinition &d) {
    const auto ts = stripComments(tokens(d.rawSql, K::SQLite));
    if (isVirtualTableDdl(ts)) {
        for (auto &col : d.columns) {
            if (col.protectedReason.isEmpty())
                col.protectedReason = quesail::trText(QStringLiteral("虚拟表请使用 SQL 修改"));
        }
        return;
    }

    int openIdx = -1;
    for (int i = 0; i < int(ts.size()); ++i) {
        if (isSymbol(ts.at(i), "(")) {
            openIdx = i;
            break;
        }
    }
    if (openIdx < 0) {
        fail(quesail::trText(QStringLiteral("无法完整解析 SQLite 表 %1 的建表语句：未找到字段定义括号区间（片段：%2）"))
                 .arg(d.node.object, snippetText(d.rawSql)));
    }
    int closeIdx = -1;
    const QString body = extractBalancedParen(d.rawSql, ts, openIdx, &closeIdx);
    if (closeIdx < 0) {
        fail(quesail::trText(QStringLiteral("无法完整解析 SQLite 表 %1 的建表语句：字段定义括号未闭合（片段：%2）"))
                 .arg(d.node.object, snippetText(d.rawSql)));
    }

    // Parse table options from non-comment tokens after closing ')'
    d.withoutRowid = false;
    d.strict = false;
    for (int i = closeIdx + 1; i < int(ts.size()); ++i) {
        if (isSymbol(ts.at(i), ";"))
            break;
        if (isWord(ts.at(i), "WITHOUT") && i + 1 < int(ts.size()) && isWord(ts.at(i + 1), "ROWID")) {
            d.withoutRowid = true;
            ++i;
        } else if (isWord(ts.at(i), "STRICT")) {
            d.strict = true;
        }
    }

    int ordinal = 0;
    const auto addConstraint = [&](const QString &rawClause, const QString &type,
                                   const QString &constraintName, const QString &column) {
        const QString clause = stripSqlComments(rawClause).trimmed();
        TableObject o;
        o.originalName = o.name = constraintName.isEmpty()
            ? QString(type.toLower() + QLatin1Char('_') + QString::number(++ordinal))
            : constraintName;
        o.sql = clause;
        const auto clauseTokens = stripComments(tokens(clause, K::SQLite));
        int clauseParen = -1;
        for (int ti = 0; ti < int(clauseTokens.size()); ++ti) {
            if (isSymbol(clauseTokens.at(ti), "(")) {
                clauseParen = ti;
                break;
            }
        }
        const QString inside = clauseParen >= 0
            ? extractBalancedParen(clause, clauseTokens, clauseParen).trimmed()
            : QString{};
        if (type == QLatin1String("CHECK")) {
            o.kind = TableObjectKind::Check;
            o.expression = inside;
        } else if (type == QLatin1String("UNIQUE")) {
            o.kind = TableObjectKind::Index;
            o.constraint = o.unique = true;
            o.expression = column.isEmpty() ? inside : quoteIdentifier(column, K::SQLite);
            if (!column.isEmpty()) {
                const QString tail = clause.mid(QStringLiteral("UNIQUE").size());
                o.sql = QStringLiteral("UNIQUE (") + quoteIdentifier(column, K::SQLite) + QLatin1Char(')') + tail;
            }
        } else {
            o.kind = TableObjectKind::ForeignKey;
            o.columns = column.isEmpty() ? parseIdentifierList(inside, K::SQLite) : QStringList{column};
            parseSqliteForeignRule(o, clause);
            if (!column.isEmpty())
                o.sql = QStringLiteral("FOREIGN KEY (") + quoteIdentifier(column, K::SQLite) + QStringLiteral(") ") + clause;
        }
        d.objects << o;
    };

    for (const auto &part : splitTopLevelCommaParts(body)) {
        const auto pts = stripComments(tokens(part, K::SQLite));
        if (pts.isEmpty())
            continue;

        int first = 0;
        QString tableCname;
        if (isWord(pts.at(0), "CONSTRAINT") && pts.size() >= 3) {
            int afterName = 1;
            const QString candidate = readIdent(part, pts, 1, afterName);
            if (isTableConstraintStarter(pts, afterName)) {
                tableCname = candidate;
                first = afterName;
            }
        }

        if (isTableConstraintStarter(pts, first)) {
            if (isWord(pts.at(first), "PRIMARY")) {
                if (!tableCname.isEmpty())
                    d.primaryKeyName = tableCname;
                continue;
            }
            const QString type = isWord(pts.at(first), "FOREIGN") ? QStringLiteral("FOREIGN")
                                                                 : pts.at(first).text.toUpper();
            const QString constraintBody = slice(part, pts.at(first).begin, part.toUtf8().size());
            addConstraint(constraintBody, type, tableCname, {});
            continue;
        }

        int afterCol = 0;
        const QString colName = readIdent(part, pts, 0, afterCol);
        auto col = std::find_if(d.columns.begin(), d.columns.end(),
                                [&](const TableColumn &c) { return c.name == colName; });
        if (col == d.columns.end()) {
            col = std::find_if(d.columns.begin(), d.columns.end(), [&](const TableColumn &c) {
                return c.name.compare(colName, Qt::CaseInsensitive) == 0;
            });
        }
        if (col == d.columns.end()) {
            const QString snippet = snippetText(part);
            if (d.columns.isEmpty()) {
                fail(quesail::trText(QStringLiteral("无法完整解析 SQLite 表 %1 的字段定义：PRAGMA table_xinfo 未返回任何字段（片段：%2）"))
                         .arg(d.node.object, snippet));
            }
            fail(quesail::trText(QStringLiteral("无法完整解析 SQLite 表 %1 的字段定义：未在表字段中找到「%2」（片段：%3）"))
                     .arg(d.node.object, colName, snippet));
        }

        col->attributes.clear();
        QString inlineCname;
        for (int i = afterCol; i < int(pts.size()); ++i) {
            const auto &token = pts.at(i);
            if (isSymbol(token, "(")) {
                const int closeParen = findMatchingParen(pts, i);
                if (closeParen >= 0)
                    i = closeParen;
                continue;
            }
            if (token.kind != sql::TokenKind::Word)
                continue;

            if (isWord(token, "CONSTRAINT") && i + 1 < int(pts.size())) {
                int nextIdx = i + 1;
                inlineCname = readIdent(part, pts, i + 1, nextIdx);
                i = nextIdx - 1;
                continue;
            }
            if (isWord(token, "PRIMARY") && i + 1 < int(pts.size()) && isWord(pts.at(i + 1), "KEY")) {
                if (!inlineCname.isEmpty() && d.primaryKeyName.isEmpty())
                    d.primaryKeyName = inlineCname;
                inlineCname.clear();
                int nextIdx = i + 2;
                if (nextIdx < int(pts.size()) && (isWord(pts.at(nextIdx), "ASC") || isWord(pts.at(nextIdx), "DESC")))
                    ++nextIdx;
                isOnConflictAction(pts, nextIdx);
                if (nextIdx < int(pts.size()) && isWord(pts.at(nextIdx), "AUTOINCREMENT")) {
                    col->autoIncrement = true;
                    ++nextIdx;
                }
                i = nextIdx - 1;
                continue;
            }
            if (isWord(token, "AUTOINCREMENT")) {
                col->autoIncrement = true;
                continue;
            }
            if (isWord(token, "COLLATE") && i + 1 < int(pts.size())) {
                int nextIdx = i + 1;
                col->collation = readIdent(part, pts, i + 1, nextIdx);
                inlineCname.clear();
                i = nextIdx - 1;
                continue;
            }
            if (isWord(token, "DEFAULT")) {
                inlineCname.clear();
                int nextIdx = i + 1;
                if (nextIdx < int(pts.size())) {
                    if (isSymbol(pts.at(nextIdx), "(")) {
                        const int closeParen = findMatchingParen(pts, nextIdx);
                        if (closeParen >= 0)
                            nextIdx = closeParen + 1;
                    } else if ((isSymbol(pts.at(nextIdx), "+") || isSymbol(pts.at(nextIdx), "-")) &&
                               nextIdx + 1 < int(pts.size())) {
                        nextIdx += 2;
                    } else if (pts.at(nextIdx).kind == sql::TokenKind::Word &&
                               nextIdx + 1 < int(pts.size()) && isSymbol(pts.at(nextIdx + 1), "(")) {
                        const int closeParen = findMatchingParen(pts, nextIdx + 1);
                        nextIdx = closeParen >= 0 ? closeParen + 1 : nextIdx + 1;
                    } else {
                        ++nextIdx;
                    }
                }
                i = nextIdx - 1;
                continue;
            }
            if (isWord(token, "NOT") && i + 1 < int(pts.size()) && isWord(pts.at(i + 1), "NULL")) {
                inlineCname.clear();
                int nextIdx = i + 2;
                isOnConflictAction(pts, nextIdx);
                i = nextIdx - 1;
                continue;
            }
            if (isWord(token, "NULL")) {
                inlineCname.clear();
                int nextIdx = i + 1;
                isOnConflictAction(pts, nextIdx);
                i = nextIdx - 1;
                continue;
            }
            if (isWord(token, "GENERATED") || isWord(token, "AS")) {
                int openGen = i;
                while (openGen < int(pts.size()) && !isSymbol(pts.at(openGen), "("))
                    ++openGen;
                if (openGen < int(pts.size())) {
                    const int closeGen = findMatchingParen(pts, openGen);
                    if (closeGen < 0) {
                        fail(quesail::trText(QStringLiteral("无法完整解析 SQLite 表 %1 的生成字段「%2」：表达式括号未闭合（片段：%3）"))
                                 .arg(d.node.object, col->name, snippetText(part)));
                    }
                    col->generatedExpression = slice(part, pts.at(openGen).end, pts.at(closeGen).begin);
                    col->generation = (closeGen + 1 < int(pts.size()) && isWord(pts.at(closeGen + 1), "STORED"))
                        ? QStringLiteral("STORED")
                        : QStringLiteral("VIRTUAL");
                    col->protectedReason.clear();
                    int nextIdx = closeGen + 1;
                    if (nextIdx < int(pts.size()) &&
                        (isWord(pts.at(nextIdx), "STORED") || isWord(pts.at(nextIdx), "VIRTUAL"))) {
                        ++nextIdx;
                    }
                    inlineCname.clear();
                    i = nextIdx - 1;
                    continue;
                }
            }
            if (isWord(token, "CHECK")) {
                int stop = int(pts.size());
                if (i + 1 < int(pts.size()) && isSymbol(pts.at(i + 1), "(")) {
                    const int closeCheck = findMatchingParen(pts, i + 1);
                    if (closeCheck >= 0)
                        stop = closeCheck + 1;
                }
                const int endByte = stop < int(pts.size()) ? pts.at(stop).begin : int(part.toUtf8().size());
                addConstraint(slice(part, token.begin, endByte), QStringLiteral("CHECK"), inlineCname, col->name);
                inlineCname.clear();
                i = stop - 1;
                continue;
            }
            if (isWord(token, "UNIQUE")) {
                int stop = i + 1;
                isOnConflictAction(pts, stop);
                const int endByte = stop < int(pts.size()) ? pts.at(stop).begin : int(part.toUtf8().size());
                addConstraint(slice(part, token.begin, endByte), QStringLiteral("UNIQUE"), inlineCname, col->name);
                inlineCname.clear();
                i = stop - 1;
                continue;
            }
            if (isWord(token, "REFERENCES")) {
                const int stop = consumeForeignKeyClause(part, pts, i);
                const int endByte = stop < int(pts.size()) ? pts.at(stop).begin : int(part.toUtf8().size());
                addConstraint(slice(part, token.begin, endByte), QStringLiteral("FOREIGN"), inlineCname, col->name);
                inlineCname.clear();
                i = stop - 1;
                continue;
            }
        }
    }
}

void readSqliteTableDetails(Database &db, const ConnectionProfile &, TableDefinition &d, const Cancellation &cancel) {
    const QString schema = d.node.schema.isEmpty() ? QStringLiteral("main") : d.node.schema;
    const QString qschema = quoteIdentifier(schema, K::SQLite);
    const auto readSchema = [&](const QString &selectList, const QString &whereClause) {
        try {
            return read(db, QStringLiteral("SELECT ") + selectList + QStringLiteral(" FROM ") +
                                qschema + QStringLiteral(".sqlite_schema WHERE ") + whereClause, cancel);
        } catch (const std::exception &) {
            if (cancel && cancel->load())
                throw;
            return read(db, QStringLiteral("SELECT ") + selectList + QStringLiteral(" FROM ") +
                                qschema + QStringLiteral(".sqlite_master WHERE ") + whereClause, cancel);
        }
    };

    const auto tableRow = readSchema(
        QStringLiteral("sql"),
        QStringLiteral("type='table' AND name=") + lit(d.node.object, K::SQLite));
    if (tableRow.rows.isEmpty())
        fail(quesail::trText(QStringLiteral("表不存在")));
    d.rawSql = tableRow.rows.at(0).at(0).toString();
    parseSqliteTableDdl(d);

    const auto related = readSchema(
        QStringLiteral("type,name,sql"),
        QStringLiteral("tbl_name=") + lit(d.node.object, K::SQLite) +
            QStringLiteral(" AND type IN ('index','trigger') AND sql IS NOT NULL ORDER BY type,name"));
    for (const auto &row : related.rows) {
        TableObject o;
        const QString type = row.at(0).toString();
        o.name = o.originalName = row.at(1).toString();
        const QString ddl = row.at(2).toString();
        o.kind = (type == QLatin1String("trigger")) ? TableObjectKind::Trigger : TableObjectKind::Index;
        if (o.kind == TableObjectKind::Trigger) {
            o.sql = ddl;
        } else {
            const auto idxTokens = stripComments(tokens(ddl, K::SQLite));
            o.unique = idxTokens.size() >= 3 && isWord(idxTokens.at(0), "CREATE") &&
                       isWord(idxTokens.at(1), "UNIQUE") && isWord(idxTokens.at(2), "INDEX");
            parseIndexDefinition(o, ddl, K::SQLite);
        }
        d.objects << o;
    }
}

} // namespace quesail::design
