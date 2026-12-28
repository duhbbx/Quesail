// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_live_templates.hpp"
#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSettings>

namespace quesail {
namespace {

constexpr const char *kCustomTemplatesKey = "editor/custom_sql_live_templates";

bool isCursorInCommentOrString(const QString &sql, int cursorOffset) {
    const int limit = qBound(0, cursorOffset, sql.size());
    bool inSingle = false;
    bool inDouble = false;
    bool inLineComment = false;
    bool inBlockComment = false;

    for (int i = 0; i < limit; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < limit) ? sql.at(i + 1) : QChar();
        if (inLineComment) {
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            if (ch == QLatin1Char('\'') && next == QLatin1Char('\'')) {
                ++i;
                continue;
            }
            if (ch == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (inDouble) {
            if (ch == QLatin1Char('"'))
                inDouble = false;
            continue;
        }
        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
        } else if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('"')) {
            inDouble = true;
        }
    }
    return inSingle || inDouble || inLineComment || inBlockComment;
}

bool isIdentChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$') ||
           ch == QLatin1Char('`') || ch == QLatin1Char('"') || ch == QLatin1Char('[') || ch == QLatin1Char(']');
}

bool isWordChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

} // namespace

QVector<SqlLiveTemplate> builtInSqlLiveTemplates() {
    QVector<SqlLiveTemplate> list;
    list.append({QStringLiteral("sel"), quesail::trText(QStringLiteral("基础 SELECT 查询")),
                 QStringLiteral("SELECT ${1:*}\nFROM ${2:table_name}\nWHERE ${3:1 = 1};$END$"), true});
    list.append({QStringLiteral("selc"), quesail::trText(QStringLiteral("COUNT 聚合统计")),
                 QStringLiteral("SELECT COUNT(*) AS cnt\nFROM ${1:table_name}\nWHERE ${2:1 = 1};$END$"), true});
    list.append({QStringLiteral("selg"), quesail::trText(QStringLiteral("GROUP BY 分组统计")),
                 QStringLiteral("SELECT ${1:col}, COUNT(*) AS cnt\nFROM ${2:table_name}\nGROUP BY ${1:col}\nORDER BY cnt DESC;$END$"), true});
    list.append({QStringLiteral("ins"), quesail::trText(QStringLiteral("INSERT 插入语句")),
                 QStringLiteral("INSERT INTO ${1:table_name} (${2:col1, col2})\nVALUES (${3:val1, val2});$END$"), true});
    list.append({QStringLiteral("upd"), quesail::trText(QStringLiteral("UPDATE 更新语句")),
                 QStringLiteral("UPDATE ${1:table_name}\nSET ${2:col} = ${3:value}\nWHERE ${4:id = 1};$END$"), true});
    list.append({QStringLiteral("del"), quesail::trText(QStringLiteral("DELETE 删除语句")),
                 QStringLiteral("DELETE FROM ${1:table_name}\nWHERE ${2:id = 1};$END$"), true});
    list.append({QStringLiteral("cte"), quesail::trText(QStringLiteral("WITH CTE 公共表表达式")),
                 QStringLiteral("WITH ${1:cte_name} AS (\n    SELECT ${2:*}\n    FROM ${3:table_name}\n)\nSELECT *\nFROM ${1:cte_name};$END$"), true});
    list.append({QStringLiteral("join"), quesail::trText(QStringLiteral("LEFT JOIN 关联查询")),
                 QStringLiteral("SELECT ${1:a.*, b.*}\nFROM ${2:table_a} a\nLEFT JOIN ${3:table_b} b ON a.${4:id} = b.${5:a_id};$END$"), true});
    list.append({QStringLiteral("ctab"), quesail::trText(QStringLiteral("CREATE TABLE 建表模板")),
                 QStringLiteral("CREATE TABLE ${1:table_name} (\n    ${2:id} BIGINT PRIMARY KEY,\n    ${3:name} VARCHAR(128) NOT NULL\n);$END$"), true});
    list.append({QStringLiteral("case"), quesail::trText(QStringLiteral("CASE WHEN 条件分支")),
                 QStringLiteral("CASE\n    WHEN ${1:cond} THEN ${2:val1}\n    ELSE ${3:val2}\nEND$END$"), true});
    return list;
}

QVector<SqlLiveTemplate> loadCustomSqlLiveTemplates() {
    QVector<SqlLiveTemplate> out;
    QSettings settings;
    const QByteArray raw = settings.value(QLatin1String(kCustomTemplatesKey)).toByteArray();
    if (raw.isEmpty())
        return out;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        return out;
    const QJsonArray arr = doc.array();
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QString trig = obj.value(QStringLiteral("trigger")).toString().trimmed();
        const QString body = obj.value(QStringLiteral("body")).toString();
        if (trig.isEmpty() || body.isEmpty())
            continue;
        out.append({trig, obj.value(QStringLiteral("description")).toString(), body, false});
    }
    return out;
}

void saveCustomSqlLiveTemplates(const QVector<SqlLiveTemplate> &items) {
    QJsonArray arr;
    for (int i = 0; i < items.size(); ++i) {
        const auto &item = items.at(i);
        if (item.builtIn || item.trigger.trimmed().isEmpty() || item.body.isEmpty())
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("trigger"), item.trigger.trimmed());
        obj.insert(QStringLiteral("description"), item.description.trimmed());
        obj.insert(QStringLiteral("body"), item.body);
        arr.append(obj);
    }
    QSettings settings;
    if (arr.isEmpty())
        settings.remove(QLatin1String(kCustomTemplatesKey));
    else
        settings.setValue(QLatin1String(kCustomTemplatesKey), QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

QVector<SqlLiveTemplate> mergedSqlLiveTemplates() {
    QVector<SqlLiveTemplate> merged = builtInSqlLiveTemplates();
    const QVector<SqlLiveTemplate> custom = loadCustomSqlLiveTemplates();
    for (int i = 0; i < custom.size(); ++i) {
        bool replaced = false;
        for (int j = 0; j < merged.size(); ++j) {
            if (merged.at(j).trigger.compare(custom.at(i).trigger, Qt::CaseInsensitive) == 0) {
                merged[j] = custom.at(i);
                replaced = true;
                break;
            }
        }
        if (!replaced)
            merged.append(custom.at(i));
    }
    return merged;
}

QVector<QPair<QString, QString>> builtInSqlPostfixRules() {
    return QVector<QPair<QString, QString>>{
        {QStringLiteral(".sel"), quesail::trText(QStringLiteral("展开为 SELECT * FROM <表名>"))},
        {QStringLiteral(".cnt"), quesail::trText(QStringLiteral("展开为 SELECT COUNT(*) FROM <表名>"))},
        {QStringLiteral(".top"), quesail::trText(QStringLiteral("按方言展开为前 100 行查询（TOP / LIMIT / FETCH FIRST）"))},
        {QStringLiteral(".grp"), quesail::trText(QStringLiteral("展开为 GROUP BY 分组统计"))},
        {QStringLiteral(".ord"), quesail::trText(QStringLiteral("展开为 ORDER BY 排序查询"))},
        {QStringLiteral(".del"), quesail::trText(QStringLiteral("展开为 DELETE FROM <表名> WHERE ..."))},
        {QStringLiteral(".upd"), quesail::trText(QStringLiteral("展开为 UPDATE <表名> SET ... WHERE ..."))},
        {QStringLiteral(".nn"), quesail::trText(QStringLiteral("展开为 <表达式> IS NOT NULL"))},
        {QStringLiteral(".null"), quesail::trText(QStringLiteral("展开为 <表达式> IS NULL"))},
        {QStringLiteral(".in"), quesail::trText(QStringLiteral("展开为 <表达式> IN (...)"))},
        {QStringLiteral(".cte"), quesail::trText(QStringLiteral("展开为 WITH CTE 包装查询"))},
    };
}

TemplateExpansionResult parseLiveTemplateBody(const QString &body,
                                              int replaceStart,
                                              int replaceEnd,
                                              const QString &triggerLabel) {
    TemplateExpansionResult res;
    res.matched = true;
    res.replaceStart = replaceStart;
    res.replaceEnd = replaceEnd;
    res.triggerLabel = triggerLabel;

    QString out;
    out.reserve(body.size());
    QMap<int, QVector<TemplateTabStopSpan>> groupMap;
    int endOffset = -1;

    const int n = body.size();
    int i = 0;
    while (i < n) {
        if (body.at(i) == QLatin1Char('$')) {
            if (body.mid(i, 5) == QLatin1String("$END$")) {
                endOffset = out.size();
                i += 5;
                continue;
            }
            if (i + 1 < n && body.at(i + 1) == QLatin1Char('$')) {
                out.append(QLatin1Char('$'));
                i += 2;
                continue;
            }
            if (i + 1 < n && body.at(i + 1) == QLatin1Char('{')) {
                const int close = body.indexOf(QLatin1Char('}'), i + 2);
                if (close > i + 2) {
                    const QString inner = body.mid(i + 2, close - (i + 2));
                    const int colon = inner.indexOf(QLatin1Char(':'));
                    const QString numStr = colon >= 0 ? inner.left(colon) : inner;
                    const QString defText = colon >= 0 ? inner.mid(colon + 1) : QString{};
                    bool ok = false;
                    const int idx = numStr.toInt(&ok);
                    if (ok && idx > 0) {
                        const int spanStart = int(out.size());
                        out.append(defText);
                        groupMap[idx].append({spanStart, int(defText.size())});
                        i = close + 1;
                        continue;
                    }
                }
            }
            int j = i + 1;
            while (j < n && body.at(j).isDigit())
                ++j;
            if (j > i + 1) {
                bool ok = false;
                const int idx = body.mid(i + 1, j - (i + 1)).toInt(&ok);
                if (ok && idx > 0) {
                    groupMap[idx].append({int(out.size()), 0});
                    i = j;
                    continue;
                }
            }
        }
        out.append(body.at(i));
        ++i;
    }

    res.expandedText = out;
    res.endCursorOffset = endOffset >= 0 ? endOffset : out.size();
    for (auto it = groupMap.constBegin(); it != groupMap.constEnd(); ++it)
        res.groups.append({it.key(), it.value()});
    return res;
}

TemplateExpansionResult tryExpandSqlPostfix(const QString &sql,
                                            int cursorOffset,
                                            DatabaseKind dialect) {
    TemplateExpansionResult none;
    const int pos = qBound(0, cursorOffset, sql.size());
    if (pos == 0 || isCursorInCommentOrString(sql, pos))
        return none;

    int suffixStart = pos;
    while (suffixStart > 0 && isWordChar(sql.at(suffixStart - 1)))
        --suffixStart;
    if (suffixStart == pos || suffixStart == 0 || sql.at(suffixStart - 1) != QLatin1Char('.'))
        return none;

    const QString suffix = sql.mid(suffixStart, pos - suffixStart).toLower();
    const int exprEnd = suffixStart - 1;
    int exprStart = exprEnd;
    while (exprStart > 0 && (isIdentChar(sql.at(exprStart - 1)) || sql.at(exprStart - 1) == QLatin1Char('.')))
        --exprStart;
    const QString expr = sql.mid(exprStart, exprEnd - exprStart).trimmed();
    if (expr.isEmpty())
        return none;

    QString body;
    if (suffix == QLatin1String("sel")) {
        body = QStringLiteral("SELECT ${1:*} FROM %1$END$").arg(expr);
    } else if (suffix == QLatin1String("cnt")) {
        body = QStringLiteral("SELECT COUNT(*) FROM %1$END$").arg(expr);
    } else if (suffix == QLatin1String("top")) {
        if (dialect == DatabaseKind::SQLServer)
            body = QStringLiteral("SELECT TOP ${1:100} * FROM %1$END$").arg(expr);
        else if (usesOracleSql(dialect) || dialect == DatabaseKind::Db2)
            body = QStringLiteral("SELECT * FROM %1 FETCH FIRST ${1:100} ROWS ONLY$END$").arg(expr);
        else
            body = QStringLiteral("SELECT * FROM %1 LIMIT ${1:100}$END$").arg(expr);
    } else if (suffix == QLatin1String("grp")) {
        body = QStringLiteral("SELECT ${1:col}, COUNT(*) AS cnt FROM %1 GROUP BY ${1:col} ORDER BY cnt DESC$END$").arg(expr);
    } else if (suffix == QLatin1String("ord")) {
        body = QStringLiteral("SELECT * FROM %1 ORDER BY ${1:id} ${2:DESC}$END$").arg(expr);
    } else if (suffix == QLatin1String("del")) {
        body = QStringLiteral("DELETE FROM %1 WHERE ${1:id = 1}$END$").arg(expr);
    } else if (suffix == QLatin1String("upd")) {
        body = QStringLiteral("UPDATE %1 SET ${1:col} = ${2:value} WHERE ${3:id = 1}$END$").arg(expr);
    } else if (suffix == QLatin1String("nn")) {
        body = QStringLiteral("%1 IS NOT NULL$END$").arg(expr);
    } else if (suffix == QLatin1String("null")) {
        body = QStringLiteral("%1 IS NULL$END$").arg(expr);
    } else if (suffix == QLatin1String("in")) {
        body = QStringLiteral("%1 IN (${1:'a', 'b'})$END$").arg(expr);
    } else if (suffix == QLatin1String("cte")) {
        body = QStringLiteral("WITH ${1:cte_name} AS (\n    SELECT ${2:*} FROM %1\n)\nSELECT * FROM ${1:cte_name}$END$").arg(expr);
    } else {
        return none;
    }

    return parseLiveTemplateBody(body, exprStart, pos, QLatin1Char('.') + suffix);
}

TemplateExpansionResult tryExpandSqlLiveTemplate(const QString &sql,
                                                 int cursorOffset,
                                                 const QVector<SqlLiveTemplate> &templates) {
    TemplateExpansionResult none;
    const int pos = qBound(0, cursorOffset, sql.size());
    if (pos == 0 || isCursorInCommentOrString(sql, pos))
        return none;

    int start = pos;
    while (start > 0 && isWordChar(sql.at(start - 1)))
        --start;
    if (start == pos)
        return none;
    // Do not treat ".sel" as a plain live template — postfix handles it.
    if (start > 0 && sql.at(start - 1) == QLatin1Char('.'))
        return none;

    const QString word = sql.mid(start, pos - start);
    for (int i = 0; i < templates.size(); ++i) {
        const auto &tpl = templates.at(i);
        if (tpl.trigger.compare(word, Qt::CaseInsensitive) == 0)
            return parseLiveTemplateBody(tpl.body, start, pos, tpl.trigger);
    }
    return none;
}

} // namespace quesail
