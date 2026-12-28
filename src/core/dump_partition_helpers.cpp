// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dump_partition_helpers.hpp"

#include "quesail/mysql_fast_dump.hpp"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <vector>

namespace quesail {
namespace {

QString unquoteIdentToken(QString s) {
    s = s.trimmed();
    if (s.size() >= 2 && ((s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"'))) ||
                          (s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`'))) ||
                          (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']'))))) {
        return s.mid(1, int(s.size()) - 2);
    }
    return s;
}

QString readQualifiedTableName(const QStringList& rawTokens, int startIdx, int* nextIdxOut = nullptr) {
    if (startIdx < 0 || startIdx >= int(rawTokens.size())) {
        if (nextIdxOut) *nextIdxOut = startIdx;
        return {};
    }
    int idx = startIdx;
    QString name = unquoteIdentToken(rawTokens.at(idx));
    if (idx + 2 < int(rawTokens.size()) && rawTokens.at(idx + 1) == QLatin1String(".")) {
        name = unquoteIdentToken(rawTokens.at(idx + 2));
        idx += 3;
    } else {
        idx += 1;
    }
    if (nextIdxOut) *nextIdxOut = idx;
    return name;
}

std::vector<sql::Token> nonCommentTokens(const QByteArray& stmtBytes, sql::Dialect dialect) {
    const std::string_view view(stmtBytes.constData(), std::size_t(stmtBytes.size()));
    const auto lexed = sql::lex(view, dialect);
    std::vector<sql::Token> out;
    out.reserve(lexed.tokens.size());
    for (const auto& t : lexed.tokens) {
        if (t.kind != sql::TokenKind::Comment)
            out.push_back(t);
    }
    return out;
}

QString tokenSlice(const QByteArray& bytes, const sql::Token& t) {
    return QString::fromUtf8(bytes.constData() + t.begin, int(t.end - t.begin));
}

bool isCreateTableHeader(const QStringList& upper) {
    if (upper.value(0) != QLatin1String("CREATE"))
        return false;
    const int limit = std::min<int>(int(upper.size()), 6);
    for (int i = 1; i < limit; ++i) {
        if (upper.at(i) == QLatin1String("TABLE"))
            return true;
    }
    return false;
}

QByteArray trimTrailingSemicolonAndSpace(QByteArray out, bool* hadSemicolon) {
    if (hadSemicolon) *hadSemicolon = false;
    while (!out.isEmpty() && (out.endsWith(' ') || out.endsWith('\t') || out.endsWith('\r') || out.endsWith('\n')))
        out.chop(1);
    if (out.endsWith(';')) {
        if (hadSemicolon) *hadSemicolon = true;
        out.chop(1);
        while (!out.isEmpty() && (out.endsWith(' ') || out.endsWith('\t') || out.endsWith('\r') || out.endsWith('\n')))
            out.chop(1);
    }
    return out;
}

} // namespace

bool isPreTablePartitionDdl(const QStringList& upperTokens, sql::Dialect dialect) {
    Q_UNUSED(dialect);
    if (upperTokens.size() < 3)
        return false;
    const QString& t0 = upperTokens.at(0);
    if (t0 != QLatin1String("CREATE") && t0 != QLatin1String("ALTER") && t0 != QLatin1String("DROP"))
        return false;
    if (upperTokens.at(1) != QLatin1String("PARTITION"))
        return false;
    const QString& t2 = upperTokens.at(2);
    return t2 == QLatin1String("FUNCTION") || t2 == QLatin1String("SCHEME");
}

DumpPartitionRelation inspectDumpPartitionStatement(const QByteArray& stmtBytes,
                                                    sql::Dialect dialect) {
    DumpPartitionRelation rel;
    const auto toks = nonCommentTokens(stmtBytes, dialect);
    if (toks.size() < 4)
        return rel;

    const int scanLimit = std::min<int>(int(toks.size()), 24);
    QStringList raw;
    QStringList upper;
    raw.reserve(scanLimit);
    upper.reserve(scanLimit);
    for (int i = 0; i < scanLimit; ++i) {
        const QString s = tokenSlice(stmtBytes, toks[std::size_t(i)]);
        raw.append(s);
        upper.append(s.toUpper());
    }

    if (upper.value(0) == QLatin1String("CREATE")) {
        int tablePos = -1;
        const int limit = std::min<int>(int(upper.size()), 6);
        for (int i = 1; i < limit; ++i) {
            if (upper.at(i) == QLatin1String("TABLE")) {
                tablePos = i + 1;
                break;
            }
        }
        if (tablePos < 0 || tablePos >= int(raw.size()))
            return rel;
        if (tablePos + 2 < int(upper.size()) &&
            upper.at(tablePos) == QLatin1String("IF") &&
            upper.at(tablePos + 1) == QLatin1String("NOT") &&
            upper.at(tablePos + 2) == QLatin1String("EXISTS")) {
            tablePos += 3;
        }
        int afterChild = tablePos;
        const QString childName = readQualifiedTableName(raw, tablePos, &afterChild);
        if (!childName.isEmpty() && afterChild + 2 < int(upper.size()) &&
            upper.at(afterChild) == QLatin1String("PARTITION") &&
            upper.at(afterChild + 1) == QLatin1String("OF")) {
            const QString parentName = readQualifiedTableName(raw, afterChild + 2);
            if (!parentName.isEmpty()) {
                rel.isPartitionChildCreate = true;
                rel.childTable = childName;
                rel.parentTable = parentName;
                return rel;
            }
        }
    }

    if (upper.value(0) == QLatin1String("ALTER") && upper.value(1) == QLatin1String("TABLE")) {
        int parentPos = 2;
        if (parentPos < int(upper.size()) && upper.at(parentPos) == QLatin1String("ONLY"))
            ++parentPos;
        int afterParent = parentPos;
        const QString parentName = readQualifiedTableName(raw, parentPos, &afterParent);
        if (!parentName.isEmpty() && afterParent + 3 <= int(upper.size()) &&
            upper.at(afterParent) == QLatin1String("ATTACH") &&
            upper.at(afterParent + 1) == QLatin1String("PARTITION")) {
            const QString childName = readQualifiedTableName(raw, afterParent + 2);
            if (!childName.isEmpty()) {
                rel.isAttachPartition = true;
                rel.parentTable = parentName;
                rel.childTable = childName;
                return rel;
            }
        }
    }
    return rel;
}

QByteArray stripPartitionClauseFromCreateTable(const QByteArray& stmtBytes,
                                               sql::Dialect dialect) {
    if (stmtBytes.trimmed().isEmpty())
        return stmtBytes;

    if (dialect == sql::Dialect::MySQL) {
        QByteArray stripped = stripMysqlCreateTablePartitionClause(stmtBytes);
        if (stripped != stmtBytes)
            return stripped;
    }

    const auto toks = nonCommentTokens(stmtBytes, dialect);
    if (toks.size() < 4)
        return stmtBytes;

    const int headCount = std::min<int>(int(toks.size()), 6);
    QStringList upperHead;
    for (int i = 0; i < headCount; ++i)
        upperHead.append(tokenSlice(stmtBytes, toks[std::size_t(i)]).toUpper());
    if (!isCreateTableHeader(upperHead))
        return stmtBytes;

    int depth = 0;
    std::size_t cutPos = std::size_t(-1);
    int lastTopCloseParenIdx = -1;
    for (std::size_t i = 0; i < toks.size(); ++i) {
        const auto& t = toks[i];
        const QString s = tokenSlice(stmtBytes, t);
        if (t.kind == sql::TokenKind::Symbol) {
            if (s == QLatin1String("(")) {
                ++depth;
            } else if (s == QLatin1String(")") && depth > 0) {
                --depth;
                if (depth == 0)
                    lastTopCloseParenIdx = int(i);
            }
            continue;
        }
        if (depth == 0 && lastTopCloseParenIdx >= 0 && t.kind == sql::TokenKind::Word) {
            const QString u = s.toUpper();
            if (u == QLatin1String("PARTITION") && i + 1 < toks.size() &&
                tokenSlice(stmtBytes, toks[i + 1]).toUpper() == QLatin1String("BY")) {
                cutPos = t.begin;
                break;
            }
            if (dialect == sql::Dialect::SQLServer && u == QLatin1String("ON") &&
                i + 4 < toks.size()) {
                const QString nextSym = tokenSlice(stmtBytes, toks[i + 2]);
                if (nextSym == QLatin1String("(")) {
                    cutPos = t.begin;
                    break;
                }
            }
        }
    }

    if (cutPos == std::size_t(-1))
        return stmtBytes;

    bool hadSemicolon = false;
    (void)trimTrailingSemicolonAndSpace(stmtBytes, &hadSemicolon);
    QByteArray out = stmtBytes.left(int(cutPos));
    while (!out.isEmpty() && (out.endsWith(' ') || out.endsWith('\t') || out.endsWith('\r') || out.endsWith('\n')))
        out.chop(1);
    if (hadSemicolon && !out.endsWith(';'))
        out.append(';');
    return out;
}

QString resolvePartitionRootParent(const QString& tableName,
                                   const QHash<QString, QString>& childToParent) {
    QString current = tableName.trimmed().toLower();
    if (current.isEmpty())
        return {};
    QSet<QString> visited;
    while (!visited.contains(current)) {
        visited.insert(current);
        const auto it = childToParent.constFind(current);
        if (it == childToParent.constEnd() || it.value().isEmpty())
            break;
        current = it.value().toLower();
    }
    return current;
}

QVector<QByteArray> orderTableBucketForPartitions(const QVector<DumpTableBucketEntry>& entries) {
    const int n = int(entries.size());
    QVector<QByteArray> out;
    out.reserve(n);
    if (n <= 1) {
        for (const auto& e : entries)
            out.append(e.formattedSql);
        return out;
    }

    // Separate ATTACH PARTITION statements so they always follow CREATE TABLE statements
    // (yet remain in the Tables bucket before Data in cycleFreeOrder).
    QVector<int> attachIndices;
    QVector<int> nonAttachIndices;
    nonAttachIndices.reserve(n);
    for (int i = 0; i < n; ++i) {
        if (entries.at(i).relation.isAttachPartition)
            attachIndices.append(i);
        else
            nonAttachIndices.append(i);
    }

    // Map each table name (lowercase) -> index of its CREATE TABLE entry in nonAttachIndices.
    QHash<QString, int> createPosByTable;
    for (int pos = 0; pos < int(nonAttachIndices.size()); ++pos) {
        const auto& e = entries.at(nonAttachIndices.at(pos));
        if (e.targetTable.isEmpty())
            continue;
        const QString upperPrefix = QString::fromUtf8(e.formattedSql.left(64)).trimmed().toUpper();
        if (upperPrefix.startsWith(QLatin1String("CREATE "))) {
            const QString key = e.targetTable.toLower();
            if (!createPosByTable.contains(key))
                createPosByTable.insert(key, pos);
        }
    }

    const int m = int(nonAttachIndices.size());
    QVector<int> indegree(m, 0);
    QVector<QVector<int>> dependents(m);
    for (int pos = 0; pos < m; ++pos) {
        const auto& e = entries.at(nonAttachIndices.at(pos));
        if (!e.relation.isPartitionChildCreate || e.relation.parentTable.isEmpty())
            continue;
        const auto pit = createPosByTable.constFind(e.relation.parentTable.toLower());
        if (pit != createPosByTable.constEnd() && pit.value() != pos) {
            dependents[pit.value()].append(pos);
            indegree[pos] += 1;
        }
    }

    // Kahn's topological sort keeping original order as tie-breaker.
    QVector<bool> emitted(m, false);
    int emittedCount = 0;
    while (emittedCount < m) {
        int pick = -1;
        for (int pos = 0; pos < m; ++pos) {
            if (!emitted.at(pos) && indegree.at(pos) == 0) {
                pick = pos;
                break;
            }
        }
        if (pick < 0) {
            // Cycle fallback: emit remaining in original order.
            for (int pos = 0; pos < m; ++pos) {
                if (!emitted.at(pos)) {
                    emitted[pos] = true;
                    out.append(entries.at(nonAttachIndices.at(pos)).formattedSql);
                    ++emittedCount;
                }
            }
            break;
        }
        emitted[pick] = true;
        out.append(entries.at(nonAttachIndices.at(pick)).formattedSql);
        ++emittedCount;
        for (int dep : dependents.at(pick))
            indegree[dep] -= 1;
    }

    for (int idx : attachIndices)
        out.append(entries.at(idx).formattedSql);
    return out;
}

} // namespace quesail
