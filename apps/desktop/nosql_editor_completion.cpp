// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "nosql_editor_completion.hpp"

#include "quesail/document_commands.hpp"
#include "quesail/i18n.hpp"
#include "quesail/search_index.hpp"

#include <QRegularExpression>
#include <QSet>

namespace quesail {
namespace {

bool matchesPrefix(const QString &candidate, const QString &prefix) {
    return prefix.isEmpty() || candidate.contains(prefix, Qt::CaseInsensitive);
}

void addUniqueItem(EditorCompletionResult &result,
                   QSet<QString> &seen,
                   const QString &label,
                   const QString &insertText,
                   const QString &kind,
                   const QString &detail,
                   int begin,
                   int end,
                   int cursorOffset = -1) {
    const QString key = kind + QLatin1Char(':') + label;
    if (seen.contains(key))
        return;
    seen.insert(key);
    EditorCompletionItem item;
    item.label = label;
    item.insertText = insertText;
    item.kind = kind;
    item.detail = detail;
    item.begin = begin;
    item.end = end;
    item.cursor = cursorOffset >= 0 ? cursorOffset : int(insertText.size());
    result.items << item;
}

QString extractActiveJsonKey(const QString &text, int pos) {
    const QString before = text.left(pos);
    const QRegularExpression re(QStringLiteral(R"re("([^"\\]+)"\s*:\s*(?:"[^"]*)?$)re"));
    const auto m = re.match(before);
    return m.hasMatch() ? m.captured(1) : QString{};
}

void computeTokenBounds(const QString &source,
                        int pos,
                        bool &inString,
                        QString &prefix,
                        int &begin,
                        int &end,
                        bool &hasOpenQuote,
                        bool &hasCloseQuote) {
    inString = false;
    bool escaped = false;
    int quoteStart = -1;
    for (int i = 0; i < pos; ++i) {
        const QChar ch = source.at(i);
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                inString = false;
            }
        } else if (ch == QLatin1Char('"')) {
            inString = true;
            quoteStart = i;
        }
    }
    begin = pos;
    end = pos;
    hasOpenQuote = inString;
    hasCloseQuote = false;
    if (inString) {
        begin = quoteStart + 1;
        prefix = source.mid(begin, pos - begin);
        while (end < source.size()) {
            const QChar c = source.at(end);
            if (c == QLatin1Char('"')) {
                hasCloseQuote = true;
                break;
            }
            if (c == QLatin1Char('\n') || c == QLatin1Char('\r'))
                break;
            ++end;
        }
    } else {
        while (begin > 0) {
            const QChar c = source.at(begin - 1);
            if (c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('$') || c == QLatin1Char('-'))
                --begin;
            else
                break;
        }
        while (end < source.size()) {
            const QChar c = source.at(end);
            if (c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('$') || c == QLatin1Char('-'))
                ++end;
            else
                break;
        }
        prefix = source.mid(begin, pos - begin);
    }
}

QString quoteInsert(const QString &name, bool hasOpenQuote, bool hasCloseQuote) {
    if (hasOpenQuote)
        return hasCloseQuote ? name : (name + QLatin1Char('"'));
    return QLatin1Char('"') + name + QLatin1Char('"');
}

QString quoteKeyInsert(const QString &name,
                       bool hasOpenQuote,
                       bool hasCloseQuote,
                       const QString &text,
                       int end) {
    QString out = quoteInsert(name, hasOpenQuote, hasCloseQuote);
    if (!hasCloseQuote && !text.mid(end).trimmed().startsWith(QLatin1Char(':')))
        out += QLatin1String(": ");
    return out;
}

EditorCompletionResult completeMongo(const QString &text,
                                     int cursor,
                                     const MetadataSnapshotPtr &metadata) {
    EditorCompletionResult result;
    const int pos = qBound(0, cursor, int(text.size()));
    bool inString = false, hasOpen = false, hasClose = false;
    int begin = 0, end = 0;
    QString prefix;
    computeTokenBounds(text, pos, inString, prefix, begin, end, hasOpen, hasClose);

    const QString activeKey = extractActiveJsonKey(text, begin);
    QSet<QString> seen;

    if (activeKey == QLatin1String("find") ||
        activeKey == QLatin1String("aggregate") ||
        activeKey == QLatin1String("count") ||
        activeKey == QLatin1String("distinct") ||
        activeKey == QLatin1String("insert") ||
        activeKey == QLatin1String("update") ||
        activeKey == QLatin1String("delete")) {
        if (metadata) {
            for (const auto &obj : metadata->objects) {
                if (matchesPrefix(obj.name, prefix)) {
                    addUniqueItem(result, seen, obj.name, quoteInsert(obj.name, hasOpen, hasClose),
                                  QStringLiteral("table"), quesail::trText(QStringLiteral("集合")), begin, end);
                }
            }
        }
        result.status = quesail::trText(QStringLiteral("MongoDB 集合补全"));
        return result;
    }

    const QString before = text.left(begin);
    const bool inPipeline = before.contains(QLatin1String("\"pipeline\""));
    const bool inGroup = before.contains(QLatin1String("\"$group\""));
    const bool inFilterOrMatch = before.contains(QLatin1String("\"filter\"")) ||
                                 before.contains(QLatin1String("\"$match\"")) ||
                                 before.contains(QLatin1String("\"query\"")) ||
                                 before.contains(QLatin1String("\"projection\"")) ||
                                 before.contains(QLatin1String("\"sort\""));

    if (prefix.startsWith(QLatin1Char('$')) || inPipeline || inGroup || inFilterOrMatch) {
        static const char *const kTopKeys[] = {
            "find", "filter", "projection", "sort", "limit", "skip",
            "aggregate", "pipeline", "cursor", "count", "query",
            "distinct", "key", "listCollections", "insert", "update", "delete"
        };
        static const char *const kStages[] = {
            "$match", "$project", "$group", "$sort", "$limit", "$skip",
            "$unwind", "$lookup", "$count", "$addFields", "$facet"
        };
        static const char *const kQueryOps[] = {
            "$eq", "$ne", "$gt", "$gte", "$lt", "$lte", "$in", "$nin",
            "$and", "$or", "$not", "$exists", "$regex", "$elemMatch"
        };
        static const char *const kAccums[] = {
            "$sum", "$avg", "$min", "$max", "$push", "$addToSet", "$first", "$last"
        };

        if (inGroup) {
            for (const char *op : kAccums) {
                const QString name = QString::fromLatin1(op);
                if (matchesPrefix(name, prefix))
                    addUniqueItem(result, seen, name, quoteInsert(name, hasOpen, hasClose),
                                  QStringLiteral("function"), quesail::trText(QStringLiteral("MongoDB 聚合累加器")), begin, end);
            }
        }
        if (inPipeline) {
            for (const char *st : kStages) {
                const QString name = QString::fromLatin1(st);
                if (matchesPrefix(name, prefix))
                    addUniqueItem(result, seen, name, quoteInsert(name, hasOpen, hasClose),
                                  QStringLiteral("keyword"), quesail::trText(QStringLiteral("MongoDB 聚合阶段")), begin, end);
            }
        }
        if (inFilterOrMatch || prefix.startsWith(QLatin1Char('$'))) {
            for (const char *op : kQueryOps) {
                const QString name = QString::fromLatin1(op);
                if (matchesPrefix(name, prefix))
                    addUniqueItem(result, seen, name, quoteInsert(name, hasOpen, hasClose),
                                  QStringLiteral("keyword"), quesail::trText(QStringLiteral("MongoDB 查询操作符")), begin, end);
            }
        }
        if (!inPipeline && !inGroup && !inFilterOrMatch) {
            for (const char *k : kTopKeys) {
                const QString name = QString::fromLatin1(k);
                if (matchesPrefix(name, prefix))
                    addUniqueItem(result, seen, name, quoteInsert(name, hasOpen, hasClose),
                                  QStringLiteral("keyword"), quesail::trText(QStringLiteral("MongoDB 命令字段")), begin, end);
            }
        }
    } else {
        static const QRegularExpression firstCmdRe(QStringLiteral(R"re(^\s*\{\s*"([a-zA-Z]+)"\s*:)re"));
        const auto firstMatch = firstCmdRe.match(before);
        static const char *const kTopKeys[] = {
            "find", "filter", "projection", "sort", "limit", "skip",
            "aggregate", "pipeline", "cursor", "count", "query",
            "distinct", "key", "listCollections", "insert", "update", "delete"
        };
        if (firstMatch.hasMatch()) {
            const QStringList opts = quesail::mongoCommandOptions(firstMatch.captured(1));
            for (const QString &opt : opts) {
                if (matchesPrefix(opt, prefix)) {
                    addUniqueItem(result, seen, opt,
                                  quoteKeyInsert(opt, hasOpen, hasClose, text, end),
                                  QStringLiteral("keyword"),
                                  quesail::trText(QStringLiteral("MongoDB 命令字段")), begin, end);
                }
            }
        } else {
            const QStringList cmds = quesail::mongoCommandNames();
            for (const QString &cmd : cmds) {
                if (matchesPrefix(cmd, prefix)) {
                    addUniqueItem(result, seen, cmd,
                                  quoteKeyInsert(cmd, hasOpen, hasClose, text, end),
                                  QStringLiteral("keyword"),
                                  quesail::trText(QStringLiteral("MongoDB 命令字段")), begin, end);
                }
            }
        }
        if (result.items.isEmpty()) {
            for (const char *k : kTopKeys) {
                const QString name = QString::fromLatin1(k);
                if (matchesPrefix(name, prefix))
                    addUniqueItem(result, seen, name,
                                  quoteKeyInsert(name, hasOpen, hasClose, text, end),
                                  QStringLiteral("keyword"),
                                  quesail::trText(QStringLiteral("MongoDB 命令字段")), begin, end);
            }
        }
    }

    // Add cached collection field names from metadata
    if (metadata && (inFilterOrMatch || inGroup || inPipeline)) {
        QString targetCollection;
        const QRegularExpression colRe(QStringLiteral(R"re("(?:find|aggregate|count|distinct)"\s*:\s*"([^"]+)")re"));
        const auto m = colRe.match(text);
        if (m.hasMatch())
            targetCollection = m.captured(1);
        for (const auto &obj : metadata->objects) {
            if (!targetCollection.isEmpty() &&
                obj.name.compare(targetCollection, Qt::CaseInsensitive) != 0) {
                continue;
            }
            for (const auto &col : obj.columns) {
                if (matchesPrefix(col.name, prefix)) {
                    addUniqueItem(result, seen, col.name, quoteInsert(col.name, hasOpen, hasClose),
                                  QStringLiteral("column"),
                                  col.type.isEmpty() ? obj.name : QStringLiteral("%1 · %2").arg(obj.name, col.type),
                                  begin, end);
                }
            }
        }
    }

    result.status = quesail::trText(QStringLiteral("MongoDB 命令补全"));
    return result;
}

EditorCompletionResult completeGraph(DatabaseKind kind,
                                     const QString &text,
                                     int cursor,
                                     const MetadataSnapshotPtr &metadata) {
    EditorCompletionResult result;
    const int pos = qBound(0, cursor, int(text.size()));
    int begin = pos;
    while (begin > 0) {
        const QChar c = text.at(begin - 1);
        if (c.isLetterOrNumber() || c == QLatin1Char('_'))
            --begin;
        else
            break;
    }
    int end = pos;
    while (end < text.size()) {
        const QChar c = text.at(end);
        if (c.isLetterOrNumber() || c == QLatin1Char('_'))
            ++end;
        else
            break;
    }
    const QString prefix = text.mid(begin, pos - begin);
    const QChar prevChar = begin > 0 ? text.at(begin - 1) : QChar();
    QSet<QString> seen;

    if (prevChar == QLatin1Char(':')) {
        if (metadata) {
            for (const auto &obj : metadata->objects) {
                if (matchesPrefix(obj.name, prefix)) {
                    addUniqueItem(result, seen, obj.name, obj.name,
                                  QStringLiteral("table"),
                                  obj.kind.isEmpty() ? quesail::trText(QStringLiteral("节点标签")) : obj.kind,
                                  begin, end);
                }
            }
        }
        result.status = quesail::trText(QStringLiteral("图标签补全"));
        return result;
    }

    if (prevChar == QLatin1Char('.')) {
        if (metadata) {
            for (const auto &obj : metadata->objects) {
                for (const auto &col : obj.columns) {
                    if (matchesPrefix(col.name, prefix)) {
                        addUniqueItem(result, seen, col.name, col.name,
                                      QStringLiteral("column"),
                                      col.type.isEmpty() ? obj.name : QStringLiteral("%1 · %2").arg(obj.name, col.type),
                                      begin, end);
                    }
                }
            }
        }
        result.status = quesail::trText(QStringLiteral("图属性补全"));
        return result;
    }

    static const char *const kCypherKeywords[] = {
        "MATCH", "OPTIONAL MATCH", "WHERE", "RETURN", "WITH", "ORDER BY",
        "LIMIT", "SKIP", "CREATE", "MERGE", "SET", "DELETE", "DETACH DELETE",
        "UNWIND", "CALL", "SHOW INDEXES", "SHOW CONSTRAINTS", "COUNT", "DISTINCT"
    };
    static const char *const kNebulaKeywords[] = {
        "MATCH", "WHERE", "RETURN", "LIMIT", "GO FROM", "OVER", "YIELD",
        "FETCH PROP ON", "LOOKUP ON", "SHOW SPACES", "SHOW TAGS", "SHOW EDGES",
        "USE", "DESCRIBE TAG", "DESCRIBE EDGE", "INSERT VERTEX", "INSERT EDGE"
    };

    const bool isNebula = kind == DatabaseKind::NebulaGraph;
    if (isNebula) {
        for (const char *kw : kNebulaKeywords) {
            const QString s = QString::fromLatin1(kw);
            if (matchesPrefix(s, prefix))
                addUniqueItem(result, seen, s, s, QStringLiteral("keyword"), QStringLiteral("nGQL"), begin, end);
        }
    } else {
        for (const char *kw : kCypherKeywords) {
            const QString s = QString::fromLatin1(kw);
            if (matchesPrefix(s, prefix))
                addUniqueItem(result, seen, s, s, QStringLiteral("keyword"), QStringLiteral("Cypher"), begin, end);
        }
    }

    if (metadata) {
        for (const auto &obj : metadata->objects) {
            if (matchesPrefix(obj.name, prefix))
                addUniqueItem(result, seen, obj.name, obj.name, QStringLiteral("table"), obj.kind, begin, end);
        }
    }
    result.status = isNebula
        ? quesail::trText(QStringLiteral("nGQL 补全"))
        : quesail::trText(QStringLiteral("Cypher 补全"));
    return result;
}

} // namespace

std::optional<EditorCompletionResult> completeNoSqlQuery(
    DatabaseKind kind,
    const QString &text,
    int cursor,
    const MetadataSnapshotPtr &metadata) {
    if (isMongoFamily(kind))
        return completeMongo(text, cursor, metadata);
    if (isGraphDatabase(kind))
        return completeGraph(kind, text, cursor, metadata);
    return std::nullopt;
}

void appendSearchMappingFieldCompletions(
    const QString &text,
    const QString &prefix,
    int tokenBegin,
    int tokenEnd,
    bool hasOpeningQuote,
    bool hasClosingQuote,
    const MetadataSnapshotPtr &metadata,
    EditorCompletionResult &result) {
    if (!metadata)
        return;
    const QRegularExpression idxRe(QStringLiteral(R"re("index"\s*:\s*"([^"]+)")re"));
    const auto m = idxRe.match(text);
    const QString targetIndex = m.hasMatch() ? m.captured(1) : QString{};

    QSet<QString> seen;
    for (const auto &it : result.items)
        seen.insert(it.kind + QLatin1Char(':') + it.label);

    for (const auto &obj : metadata->objects) {
        if (!targetIndex.isEmpty() &&
            obj.name.compare(targetIndex, Qt::CaseInsensitive) != 0) {
            continue;
        }
        for (const auto &col : obj.columns) {
            if (matchesPrefix(col.name, prefix)) {
                addUniqueItem(result, seen, col.name,
                              quoteInsert(col.name, hasOpeningQuote, hasClosingQuote),
                              QStringLiteral("column"),
                              col.type.isEmpty() ? obj.name : QStringLiteral("%1 · %2").arg(obj.name, col.type),
                              tokenBegin, tokenEnd);
            }
        }
    }
}

} // namespace quesail
