// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/neo4j_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/neo4j.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void failDba(const QString &message) {
    throw std::runtime_error(message.toUtf8().constData());
}

bool hasControlChars(const QString &text, bool allowWhitespace = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowWhitespace && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

qint64 clampI64(qint64 value, qint64 minVal, qint64 maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

QString cypherValueFromJson(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return QStringLiteral("null");
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d))
            failDba(trText(QStringLiteral("Cypher 属性值包含非法浮点数")));
        const qint64 asInt = jsonInteger(val, 0);
        if (double(asInt) == d && std::trunc(d) == d)
            return QString::number(asInt);
        return QString::number(d, 'g', 15);
    }
    if (val.isString())
        return Neo4jDbaEscapeStringLiteral(val.toString());
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        QStringList items;
        items.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i)
            items.append(cypherValueFromJson(arr.at(i)));
        return QStringLiteral("[%1]").arg(items.join(QStringLiteral(", ")));
    }
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        QStringList pairs;
        const QStringList keys = obj.keys();
        for (int i = 0; i < int(keys.size()); ++i) {
            const QString k = keys.at(i);
            pairs.append(QStringLiteral("%1: %2")
                             .arg(Neo4jDbaValidateIdentifier(k), cypherValueFromJson(obj.value(k))));
        }
        return QStringLiteral("{%1}").arg(pairs.join(QStringLiteral(", ")));
    }
    return QStringLiteral("null");
}

QJsonObject parseStrictJsonObject(const QString &text, const QString &label) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (hasControlChars(trimmed, true))
        failDba(trText(QStringLiteral("%1 包含非法控制字符")).arg(label));
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        failDba(trText(QStringLiteral("%1 必须是合法的 JSON 对象")).arg(label));
    return doc.object();
}

QStringList normalizeTokenList(const QStringList &rawTokens, const QString &label) {
    QStringList out;
    for (int i = 0; i < int(rawTokens.size()); ++i) {
        const QString t = rawTokens.at(i).trimmed();
        if (t.isEmpty())
            continue;
        if (!out.contains(t))
            out.append(t);
    }
    if (out.isEmpty())
        failDba(trText(QStringLiteral("请至少提供一个 %1")).arg(label));
    return out;
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(result.columns.size()); ++c) {
        const QString col = result.columns.at(c).trimmed();
        for (int k = 0; k < int(candidates.size()); ++k) {
            if (col.compare(candidates.at(k), Qt::CaseInsensitive) == 0)
                return c;
        }
    }
    return -1;
}

QString cellText(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    const QVariant v = row.at(index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString().trimmed();
}

qint64 cellInt64(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    if (index < 0 || index >= int(row.size()))
        return fallback;
    const QVariant v = row.at(index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 direct = v.toLongLong(&ok);
    if (ok)
        return direct;
    const QString s = v.toString().trimmed();
    const qint64 parsed = s.toLongLong(&ok);
    return ok ? parsed : fallback;
}

double cellDouble(const QVector<QVariant> &row, int index, double fallback = 0.0) {
    if (index < 0 || index >= int(row.size()))
        return fallback;
    const QVariant v = row.at(index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d)) ? d : fallback;
}

bool cellBool(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return false;
    const QVariant v = row.at(index);
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    const QString s = v.toString().trimmed().toLower();
    return s == QStringLiteral("true") || s == QStringLiteral("1");
}

qint64 extractMaxMetric(const QString &text, const QRegularExpression &re) {
    qint64 total = 0;
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        bool ok = false;
        const qint64 n = m.captured(1).toLongLong(&ok);
        if (ok && n > 0)
            total += n;
    }
    return total;
}

qint64 extractPeakMetric(const QString &text, const QRegularExpression &re) {
    qint64 peak = 0;
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        bool ok = false;
        const qint64 n = m.captured(1).toLongLong(&ok);
        if (ok && n > peak)
            peak = n;
    }
    return peak;
}

} // namespace

// ---------------------------------------------------------------------------
// Validation, Escaping & Dialect Helpers
// ---------------------------------------------------------------------------

bool Neo4jDbaIsNebula(DatabaseKind kind) {
    return kind == DatabaseKind::NebulaGraph;
}

QString Neo4jDbaValidateIdentifier(const QString &name) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || int(trimmed.size()) > 1024 || hasControlChars(trimmed, false))
        failDba(trText(QStringLiteral("请输入合法的 Neo4j 标识符")));
    return neo4jIdentifier(trimmed);
}

QString Neo4jDbaValidateDatabaseName(const QString &name) {
    const QString trimmed = name.trimmed();
    static const QRegularExpression validDbRe(QStringLiteral(R"(\A[a-z][a-z0-9.-]{2,62}\z)"));
    if (!validDbRe.match(trimmed).hasMatch())
        failDba(trText(QStringLiteral("数据库名须为 3 至 63 位小写字母、数字、点或连字符，并以字母开头")));
    return trimmed;
}

QString Neo4jDbaEscapeStringLiteral(const QString &value) {
    if (value.contains(QChar(0)))
        failDba(trText(QStringLiteral("字符串字面量不能包含 NUL 字符")));
    QString out;
    out.reserve(int(value.size()) + 8);
    out.append(QLatin1Char('\''));
    for (int i = 0; i < int(value.size()); ++i) {
        const QChar c = value.at(i);
        if (c == QLatin1Char('\\'))
            out.append(QStringLiteral("\\\\"));
        else if (c == QLatin1Char('\''))
            out.append(QStringLiteral("\\'"));
        else if (c == QLatin1Char('\n'))
            out.append(QStringLiteral("\\n"));
        else if (c == QLatin1Char('\r'))
            out.append(QStringLiteral("\\r"));
        else if (c == QLatin1Char('\t'))
            out.append(QStringLiteral("\\t"));
        else
            out.append(c);
    }
    out.append(QLatin1Char('\''));
    return out;
}

QString Neo4jDbaValidateCsvUrl(const QString &url) {
    const QString trimmed = url.trimmed();
    if (trimmed.isEmpty() || hasControlChars(trimmed, false))
        failDba(trText(QStringLiteral("请输入有效的 CSV 文件 URL")));
    const QString lower = trimmed.toLower();
    if (!lower.startsWith(QStringLiteral("file:///")) &&
        !lower.startsWith(QStringLiteral("http://")) &&
        !lower.startsWith(QStringLiteral("https://"))) {
        failDba(trText(QStringLiteral("CSV URL 仅支持 file:///、http:// 或 https:// 协议")));
    }
    return trimmed;
}

QString Neo4jDbaJsonObjectToCypherMap(const QString &jsonText) {
    const QJsonObject obj = parseStrictJsonObject(jsonText, trText(QStringLiteral("属性")));
    if (obj.isEmpty())
        return QStringLiteral("{}");
    return cypherValueFromJson(obj);
}

QString Neo4jDbaJsonScalarToCypherLiteral(const QString &jsonValueText) {
    const QString trimmed = jsonValueText.trimmed();
    if (trimmed.isEmpty())
        failDba(trText(QStringLiteral("属性值不能为空")));
    if (hasControlChars(trimmed, false))
        failDba(trText(QStringLiteral("属性值包含非法控制字符")));
    const QString wrapped = QStringLiteral("[%1]").arg(trimmed);
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(wrapped.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isArray() && int(doc.array().size()) == 1)
        return cypherValueFromJson(doc.array().at(0));
    return Neo4jDbaEscapeStringLiteral(trimmed);
}

// ---------------------------------------------------------------------------
// 1. Everyday Features: Schema Overview
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildListLabelsCypher() {
    return QStringLiteral("CALL db.labels() YIELD label RETURN label ORDER BY label");
}

QString Neo4jDbaBuildListRelationshipTypesCypher() {
    return QStringLiteral(
        "CALL db.relationshipTypes() YIELD relationshipType "
        "RETURN relationshipType ORDER BY relationshipType");
}

QString Neo4jDbaBuildListPropertyKeysCypher() {
    return QStringLiteral(
        "CALL db.propertyKeys() YIELD propertyKey RETURN propertyKey ORDER BY propertyKey");
}

QString Neo4jDbaBuildSchemaVisualizationCypher() {
    return QStringLiteral("CALL db.schema.visualization()");
}

QString Neo4jDbaBuildLabelCountsCypher(const QStringList &labels) {
    QStringList valid;
    for (int i = 0; i < int(labels.size()); ++i) {
        const QString t = labels.at(i).trimmed();
        if (!t.isEmpty())
            valid.append(t);
    }
    if (valid.isEmpty()) {
        return QStringLiteral(
            "MATCH (n) UNWIND labels(n) AS label "
            "RETURN label, count(*) AS nodeCount ORDER BY nodeCount DESC, label LIMIT 200");
    }
    QStringList branches;
    for (int i = 0; i < int(valid.size()); ++i) {
        const QString raw = valid.at(i);
        const QString q = Neo4jDbaValidateIdentifier(raw);
        branches.append(QStringLiteral("MATCH (n:%1) RETURN %2 AS label, count(n) AS nodeCount")
                            .arg(q, Neo4jDbaEscapeStringLiteral(raw)));
    }
    return branches.join(QStringLiteral("\nUNION ALL\n"));
}

// ---------------------------------------------------------------------------
// 2. Everyday Features: Visual Node & Relationship CRUD Cypher Builders
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildNodeCrudCypher(const Neo4jDbaNodeCrudOptions &options) {
    const QString label = Neo4jDbaValidateIdentifier(options.label);
    const QString keyProp = options.keyProperty.trimmed();
    const QJsonObject propsObj = parseStrictJsonObject(options.propertiesJson, trText(QStringLiteral("节点属性")));
    const QString propsMap = propsObj.isEmpty() ? QStringLiteral("{}") : cypherValueFromJson(propsObj);

    if (options.mode == Neo4jDbaNodeWriteMode::Create) {
        if (!propsObj.isEmpty())
            return QStringLiteral("CREATE (n:%1 %2) RETURN n").arg(label, propsMap);
        if (!keyProp.isEmpty()) {
            const QString qKey = Neo4jDbaValidateIdentifier(keyProp);
            const QString qVal = Neo4jDbaJsonScalarToCypherLiteral(options.keyValueJson);
            return QStringLiteral("CREATE (n:%1 {%2: %3}) RETURN n").arg(label, qKey, qVal);
        }
        return QStringLiteral("CREATE (n:%1) RETURN n").arg(label);
    }

    if (keyProp.isEmpty())
        failDba(trText(QStringLiteral("MERGE、SET 与 DETACH DELETE 操作必须指定匹配键属性")));
    const QString qKey = Neo4jDbaValidateIdentifier(keyProp);
    const QString qVal = Neo4jDbaJsonScalarToCypherLiteral(options.keyValueJson);

    if (options.mode == Neo4jDbaNodeWriteMode::Merge) {
        if (propsObj.isEmpty())
            return QStringLiteral("MERGE (n:%1 {%2: %3}) RETURN n").arg(label, qKey, qVal);
        return QStringLiteral("MERGE (n:%1 {%2: %3}) SET n += %4 RETURN n")
            .arg(label, qKey, qVal, propsMap);
    }
    if (options.mode == Neo4jDbaNodeWriteMode::Set) {
        if (propsObj.isEmpty())
            failDba(trText(QStringLiteral("SET 操作必须提供至少一个待更新属性")));
        return QStringLiteral("MATCH (n:%1 {%2: %3}) SET n += %4 RETURN n")
            .arg(label, qKey, qVal, propsMap);
    }
    return QStringLiteral("MATCH (n:%1 {%2: %3}) DETACH DELETE n").arg(label, qKey, qVal);
}

QString Neo4jDbaBuildRelCrudCypher(const Neo4jDbaRelCrudOptions &options) {
    const QString fromLabel = Neo4jDbaValidateIdentifier(options.fromLabel);
    const QString fromKey = Neo4jDbaValidateIdentifier(options.fromKeyProperty);
    const QString fromVal = Neo4jDbaJsonScalarToCypherLiteral(options.fromKeyValueJson);
    const QString relType = Neo4jDbaValidateIdentifier(options.relationshipType);
    const QString toLabel = Neo4jDbaValidateIdentifier(options.toLabel);
    const QString toKey = Neo4jDbaValidateIdentifier(options.toKeyProperty);
    const QString toVal = Neo4jDbaJsonScalarToCypherLiteral(options.toKeyValueJson);
    const QJsonObject propsObj = parseStrictJsonObject(options.propertiesJson, trText(QStringLiteral("关系属性")));
    const QString propsMap = propsObj.isEmpty() ? QStringLiteral("{}") : cypherValueFromJson(propsObj);

    const QString matchPrefix = QStringLiteral("MATCH (a:%1 {%2: %3}), (b:%4 {%5: %6})")
                                    .arg(fromLabel, fromKey, fromVal, toLabel, toKey, toVal);

    if (options.mode == Neo4jDbaRelWriteMode::Disconnect) {
        return QStringLiteral("%1 MATCH (a)-[r:%2]->(b) DELETE r").arg(matchPrefix, relType);
    }
    if (options.mode == Neo4jDbaRelWriteMode::Connect) {
        if (propsObj.isEmpty())
            return QStringLiteral("%1 CREATE (a)-[r:%2]->(b) RETURN r").arg(matchPrefix, relType);
        return QStringLiteral("%1 CREATE (a)-[r:%2 %3]->(b) RETURN r").arg(matchPrefix, relType, propsMap);
    }
    if (propsObj.isEmpty())
        return QStringLiteral("%1 MERGE (a)-[r:%2]->(b) RETURN r").arg(matchPrefix, relType);
    return QStringLiteral("%1 MERGE (a)-[r:%2]->(b) SET r += %3 RETURN r")
        .arg(matchPrefix, relType, propsMap);
}

// ---------------------------------------------------------------------------
// 3. Everyday Features: LOAD CSV Bulk Import Generator
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildLoadCsvCypher(const Neo4jDbaCsvImportOptions &options) {
    const QString url = Neo4jDbaValidateCsvUrl(options.csvUrl);
    const QString label = Neo4jDbaValidateIdentifier(options.label);
    const int batchSize = int(clampI64(options.batchSize, 1, 100000));
    const QJsonObject mapping = parseStrictJsonObject(options.fieldMappingJson, trText(QStringLiteral("字段映射")));
    if (mapping.isEmpty())
        failDba(trText(QStringLiteral("请提供 JSON 格式的字段映射，例如 {\"id\":\"id\",\"name\":\"name\"}")));

    QStringList setAssignments;
    const QStringList propKeys = mapping.keys();
    for (int i = 0; i < int(propKeys.size()); ++i) {
        const QString propName = propKeys.at(i);
        const QString qProp = Neo4jDbaValidateIdentifier(propName);
        const QJsonValue colVal = mapping.value(propName);
        if (options.withHeaders) {
            if (!colVal.isString() || colVal.toString().trimmed().isEmpty())
                failDba(trText(QStringLiteral("带表头 CSV 导入时，映射值必须为非空列名字符串")));
            setAssignments.append(
                QStringLiteral("n.%1 = row[%2]").arg(qProp, Neo4jDbaEscapeStringLiteral(colVal.toString().trimmed())));
        } else {
            const qint64 colIndex = jsonInteger(colVal, -1);
            if (colIndex < 0 || colIndex > 10000)
                failDba(trText(QStringLiteral("无表头 CSV 导入时，映射值必须为非负列索引整数")));
            setAssignments.append(QStringLiteral("n.%1 = row[%2]").arg(qProp).arg(colIndex));
        }
    }

    QString terminatorClause;
    if (!options.fieldTerminator.isEmpty()) {
        if (options.fieldTerminator.size() > 4 || hasControlChars(options.fieldTerminator, true))
            failDba(trText(QStringLiteral("CSV 分隔符不合法")));
        terminatorClause = QStringLiteral(" FIELDTERMINATOR %1")
                               .arg(Neo4jDbaEscapeStringLiteral(options.fieldTerminator));
    }

    QString writeClause;
    if (options.useMerge) {
        const QString mergeKey = options.mergeKeyProperty.trimmed();
        if (mergeKey.isEmpty() || !mapping.contains(mergeKey))
            failDba(trText(QStringLiteral("MERGE 导入模式必须指定存在于字段映射中的主键属性")));
        const QString qMergeKey = Neo4jDbaValidateIdentifier(mergeKey);
        const QString rhs = options.withHeaders
            ? QStringLiteral("row[%1]").arg(Neo4jDbaEscapeStringLiteral(mapping.value(mergeKey).toString().trimmed()))
            : QStringLiteral("row[%1]").arg(jsonInteger(mapping.value(mergeKey), 0));
        writeClause = QStringLiteral("MERGE (n:%1 {%2: %3}) SET %4")
                          .arg(label, qMergeKey, rhs, setAssignments.join(QStringLiteral(", ")));
    } else {
        writeClause = QStringLiteral("CREATE (n:%1) SET %2")
                          .arg(label, setAssignments.join(QStringLiteral(", ")));
    }

    return QStringLiteral(
               "LOAD CSV %1FROM %2 AS row%3\n"
               "CALL {\n"
               "    WITH row\n"
               "    %4\n"
               "} IN TRANSACTIONS OF %5 ROWS")
        .arg(options.withHeaders ? QStringLiteral("WITH HEADERS ") : QString{},
             Neo4jDbaEscapeStringLiteral(url),
             terminatorClause,
             writeClause,
             QString::number(batchSize));
}

// ---------------------------------------------------------------------------
// 4. Everyday Features: EXPLAIN / PROFILE Plan Runner & Bottleneck Analyzer
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildExplainCypher(const QString &cypher, bool profile) {
    QString trimmed = cypher.trimmed();
    if (trimmed.isEmpty())
        failDba(trText(QStringLiteral("请输入待分析的 Cypher 查询语句")));
    if (trimmed.contains(QChar(0)))
        failDba(trText(QStringLiteral("Cypher 语句不能包含 NUL 字符")));
    static const QRegularExpression prefixRe(QStringLiteral(R"(^\s*(EXPLAIN|PROFILE)\b\s*)"),
                                             QRegularExpression::CaseInsensitiveOption);
    trimmed.remove(prefixRe);
    if (trimmed.isEmpty())
        failDba(trText(QStringLiteral("EXPLAIN / PROFILE 后缺少查询正文")));
    return QStringLiteral("%1 %2").arg(profile ? QStringLiteral("PROFILE") : QStringLiteral("EXPLAIN"), trimmed);
}

Neo4jDbaPlanAnalysis analyzeNeo4jQueryPlan(const QString &planText,
                                            qint64 totalDbHits,
                                            qint64 pageCacheHits,
                                            qint64 pageCacheMisses) {
    Neo4jDbaPlanAnalysis out;
    const QString text = planText;

    static const QRegularExpression dbHitsRe(
        QStringLiteral(R"(db\s*hits?\s*[:=]\s*(\d+))"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression rowsRe(
        QStringLiteral(R"(\brows\s*[:=]\s*(\d+))"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression pcHitsRe(
        QStringLiteral(R"(page\s*cache\s*hits?\s*[:=]\s*(\d+))"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression pcMissRe(
        QStringLiteral(R"(page\s*cache\s*misses?\s*[:=]\s*(\d+))"), QRegularExpression::CaseInsensitiveOption);

    out.totalDbHits = totalDbHits > 0 ? totalDbHits : extractMaxMetric(text, dbHitsRe);
    out.maxRows = extractPeakMetric(text, rowsRe);
    out.pageCacheHits = pageCacheHits > 0 ? pageCacheHits : extractMaxMetric(text, pcHitsRe);
    out.pageCacheMisses = pageCacheMisses > 0 ? pageCacheMisses : extractMaxMetric(text, pcMissRe);

    const qint64 pcTotal = out.pageCacheHits + out.pageCacheMisses;
    if (pcTotal > 0)
        out.pageCacheMissRate = double(out.pageCacheMisses) / double(pcTotal);

    const QStringList knownOps = QStringList{
        QStringLiteral("AllNodesScan"),
        QStringLiteral("NodeByLabelScan"),
        QStringLiteral("CartesianProduct"),
        QStringLiteral("Expand(All)"),
        QStringLiteral("Expand(Into)"),
        QStringLiteral("Eager"),
        QStringLiteral("NodeIndexSeek"),
        QStringLiteral("NodeUniqueIndexSeek"),
        QStringLiteral("NodeHashJoin"),
        QStringLiteral("Filter"),
        QStringLiteral("Sort"),
        QStringLiteral("Top")
    };
    for (int i = 0; i < int(knownOps.size()); ++i) {
        if (text.contains(knownOps.at(i), Qt::CaseInsensitive))
            out.operators.append(knownOps.at(i));
    }

    if (text.contains(QStringLiteral("AllNodesScan"), Qt::CaseInsensitive)) {
        out.findings.append(Neo4jDbaPlanFinding{
            QStringLiteral("critical"),
            QStringLiteral("AllNodesScan"),
            trText(QStringLiteral("触发全图节点扫描，数据量大时会严重拖慢查询并放大 I/O")),
            trText(QStringLiteral("为 MATCH 模式添加明确的标签与筛选属性，并创建 RANGE 或 UNIQUE 索引"))
        });
    }
    if (text.contains(QStringLiteral("NodeByLabelScan"), Qt::CaseInsensitive)) {
        out.findings.append(Neo4jDbaPlanFinding{
            QStringLiteral("warning"),
            QStringLiteral("NodeByLabelScan"),
            trText(QStringLiteral("按标签全量扫描节点，未能命中属性索引")),
            trText(QStringLiteral("检查 WHERE 条件属性是否为对应标签创建了 RANGE/TEXT/POINT 索引，或避免对索引键套用函数"))
        });
    }
    if (text.contains(QStringLiteral("CartesianProduct"), Qt::CaseInsensitive)) {
        out.findings.append(Neo4jDbaPlanFinding{
            QStringLiteral("critical"),
            QStringLiteral("CartesianProduct"),
            trText(QStringLiteral("存在笛卡尔积算子，中间结果集可能呈指数级膨胀")),
            trText(QStringLiteral("确认多个 MATCH 模式之间是否缺少关系连接，或使用 WITH/LIMIT 先行收敛两侧基数"))
        });
    }
    if (text.contains(QStringLiteral("Expand(All)"), Qt::CaseInsensitive)) {
        out.findings.append(Neo4jDbaPlanFinding{
            QStringLiteral("warning"),
            QStringLiteral("Expand(All)"),
            trText(QStringLiteral("执行无界或宽范围关系展开，超级节点场景下易产生大量 dbHits")),
            trText(QStringLiteral("明确关系方向与类型，限制变长路径跳数上限，并在目标节点上先过滤高选择性属性"))
        });
    }
    if (text.contains(QStringLiteral("Eager"), Qt::CaseInsensitive)) {
        out.findings.append(Neo4jDbaPlanFinding{
            QStringLiteral("warning"),
            QStringLiteral("Eager"),
            trText(QStringLiteral("出现 Eager 物化屏障，所有中间行会被缓存在内存中导致高内存开销")),
            trText(QStringLiteral("拆分读写阶段或使用 CALL { ... } IN TRANSACTIONS 分批提交，避免同句读写同一标签"))
        });
    }
    if (out.totalDbHits >= 100000) {
        out.findings.append(Neo4jDbaPlanFinding{
            QStringLiteral("critical"),
            QStringLiteral("dbHits"),
            trText(QStringLiteral("累计 dbHits 过高（%1），查询存在明显存储访问放大")).arg(out.totalDbHits),
            trText(QStringLiteral("优先消除全扫描与笛卡尔积，补充复合索引或缩小 RETURN/WITH 提前过滤"))
        });
    } else if (out.totalDbHits >= 10000) {
        out.findings.append(Neo4jDbaPlanFinding{
            QStringLiteral("warning"),
            QStringLiteral("dbHits"),
            trText(QStringLiteral("累计 dbHits 偏高（%1）")).arg(out.totalDbHits),
            trText(QStringLiteral("核对热点属性索引命中率与路径展开方向，评估是否需要索引优化"))
        });
    }
    if (out.pageCacheMisses >= 1000 || (pcTotal >= 100 && out.pageCacheMissRate >= 0.10)) {
        out.findings.append(Neo4jDbaPlanFinding{
            out.pageCacheMissRate >= 0.25 ? QStringLiteral("critical") : QStringLiteral("warning"),
            QStringLiteral("pageCacheMisses"),
            trText(QStringLiteral("PageCache 未命中偏高（misses=%1，未命中率=%2%）"))
                .arg(out.pageCacheMisses)
                .arg(QString::number(out.pageCacheMissRate * 100.0, 'f', 1)),
            trText(QStringLiteral("建议增大 dbms.memory.pagecache.size 或通过索引减少冷页随机读取"))
        });
    }

    if (out.findings.isEmpty()) {
        out.summary = trText(QStringLiteral("未检测到显著执行计划瓶颈（dbHits=%1，pageCacheMisses=%2）"))
                          .arg(out.totalDbHits)
                          .arg(out.pageCacheMisses);
    } else {
        out.summary = trText(QStringLiteral("发现 %1 项性能风险（dbHits=%2，pageCacheMisses=%3，未命中率=%4%）"))
                          .arg(int(out.findings.size()))
                          .arg(out.totalDbHits)
                          .arg(out.pageCacheMisses)
                          .arg(QString::number(out.pageCacheMissRate * 100.0, 'f', 1));
    }
    return out;
}

Neo4jDbaPlanAnalysis analyzeNeo4jQueryPlan(const QueryResult &result) {
    QStringList lines;
    const int dbHitsCol = findColumnIndex(result, QStringList{QStringLiteral("dbHits"), QStringLiteral("db_hits")});
    const int pcHitsCol = findColumnIndex(result, QStringList{QStringLiteral("pageCacheHits"), QStringLiteral("page_cache_hits")});
    const int pcMissCol = findColumnIndex(result, QStringList{QStringLiteral("pageCacheMisses"), QStringLiteral("page_cache_misses")});

    qint64 totalHits = 0;
    qint64 totalPcHits = 0;
    qint64 totalPcMiss = 0;

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        if (dbHitsCol >= 0)
            totalHits += cellInt64(row, dbHitsCol);
        if (pcHitsCol >= 0)
            totalPcHits += cellInt64(row, pcHitsCol);
        if (pcMissCol >= 0)
            totalPcMiss += cellInt64(row, pcMissCol);
        QStringList cells;
        for (int c = 0; c < int(row.size()); ++c)
            cells.append(row.at(c).toString());
        lines.append(cells.join(QStringLiteral(" | ")));
    }
    return analyzeNeo4jQueryPlan(lines.join(QLatin1Char('\n')), totalHits, totalPcHits, totalPcMiss);
}

// ---------------------------------------------------------------------------
// 5. DBA: Constraints & Indexes Manager
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildShowIndexesCypher() {
    return QStringLiteral(
        "SHOW INDEXES YIELD name, state, type, entityType, labelsOrTypes, properties, "
        "populationPercent, owningConstraint "
        "RETURN name, state, type, entityType, labelsOrTypes, properties, "
        "populationPercent, owningConstraint ORDER BY name");
}

QString Neo4jDbaBuildShowConstraintsCypher() {
    return QStringLiteral(
        "SHOW CONSTRAINTS YIELD name, type, entityType, labelsOrTypes, properties "
        "RETURN name, type, entityType, labelsOrTypes, properties ORDER BY name");
}

QString Neo4jDbaBuildCreateIndexCypher(const Neo4jDbaIndexSpec &spec) {
    const QString namePart = spec.name.trimmed().isEmpty()
        ? QString{}
        : QStringLiteral(" %1").arg(Neo4jDbaValidateIdentifier(spec.name));
    const QString ifNotExistsPart = spec.ifNotExists ? QStringLiteral(" IF NOT EXISTS") : QString{};
    const QStringList tokens = normalizeTokenList(spec.tokens, trText(QStringLiteral("标签或关系类型")));
    const QStringList props = normalizeTokenList(spec.properties, trText(QStringLiteral("属性")));

    if (spec.kind != Neo4jDbaIndexKind::Fulltext && int(tokens.size()) != 1)
        failDba(trText(QStringLiteral("仅 FULLTEXT 索引支持多个标签或关系类型")));
    if ((spec.kind == Neo4jDbaIndexKind::Text || spec.kind == Neo4jDbaIndexKind::Point ||
         spec.kind == Neo4jDbaIndexKind::Vector) && int(props.size()) != 1) {
        failDba(trText(QStringLiteral("TEXT、POINT 与 VECTOR 索引仅支持单个属性")));
    }

    // Reuse existing neo4jSchemaDdl helper when standard single-token Range/Text without IF NOT EXISTS.
    if (!spec.ifNotExists && !spec.name.trimmed().isEmpty() &&
        (spec.kind == Neo4jDbaIndexKind::Range || spec.kind == Neo4jDbaIndexKind::Text)) {
        return neo4jSchemaDdl(
            spec.kind == Neo4jDbaIndexKind::Range ? Neo4jSchemaAction::RangeIndex : Neo4jSchemaAction::TextIndex,
            spec.isRelationship, tokens.first(), spec.name.trimmed(), props);
    }

    QStringList quotedTokens;
    for (int i = 0; i < int(tokens.size()); ++i)
        quotedTokens.append(Neo4jDbaValidateIdentifier(tokens.at(i)));
    QStringList propExprs;
    for (int i = 0; i < int(props.size()); ++i)
        propExprs.append(QStringLiteral("item.%1").arg(Neo4jDbaValidateIdentifier(props.at(i))));

    const QString targetPattern = spec.isRelationship
        ? QStringLiteral("()-[item:%1]-()").arg(quotedTokens.join(QLatin1Char('|')))
        : QStringLiteral("(item:%1)").arg(quotedTokens.join(QLatin1Char('|')));

    static constexpr struct { Neo4jDbaIndexKind kind; const char *kw; } kIdxKw[] = {
        {Neo4jDbaIndexKind::Range, "RANGE"},
        {Neo4jDbaIndexKind::Text, "TEXT"},
        {Neo4jDbaIndexKind::Point, "POINT"},
        {Neo4jDbaIndexKind::Fulltext, "FULLTEXT"},
        {Neo4jDbaIndexKind::Vector, "VECTOR"},
    };
    QString kindKeyword;
    for (int i = 0; i < int(sizeof(kIdxKw) / sizeof(kIdxKw[0])); ++i) {
        if (kIdxKw[i].kind == spec.kind) {
            kindKeyword = QString::fromLatin1(kIdxKw[i].kw);
            break;
        }
    }

    const QString onExpr = (spec.kind == Neo4jDbaIndexKind::Fulltext)
        ? QStringLiteral("EACH [%1]").arg(propExprs.join(QStringLiteral(", ")))
        : QStringLiteral("(%1)").arg(propExprs.join(QStringLiteral(", ")));

    QString ddl = QStringLiteral("CREATE %1 INDEX%2%3 FOR %4 ON %5")
                      .arg(kindKeyword, namePart, ifNotExistsPart, targetPattern, onExpr);

    if (spec.kind == Neo4jDbaIndexKind::Vector) {
        const int dims = spec.vectorDimensions > 0 ? int(clampI64(spec.vectorDimensions, 1, 4096)) : 1536;
        QString sim = spec.vectorSimilarity.trimmed().toLower();
        if (sim.isEmpty())
            sim = QStringLiteral("cosine");
        if (sim != QStringLiteral("cosine") && sim != QStringLiteral("euclidean"))
            failDba(trText(QStringLiteral("VECTOR 相似度函数仅支持 cosine 或 euclidean")));
        ddl += QStringLiteral(
                   " OPTIONS {indexConfig: {`vector.dimensions`: %1, `vector.similarity_function`: %2}}")
                   .arg(dims)
                   .arg(Neo4jDbaEscapeStringLiteral(sim));
    }
    return ddl;
}

QString Neo4jDbaBuildDropIndexCypher(const QString &name, bool ifExists) {
    const QString q = Neo4jDbaValidateIdentifier(name);
    return ifExists ? QStringLiteral("DROP INDEX %1 IF EXISTS").arg(q)
                    : QStringLiteral("DROP INDEX %1").arg(q);
}

QString Neo4jDbaBuildCreateConstraintCypher(const Neo4jDbaConstraintSpec &spec) {
    const QString namePart = spec.name.trimmed().isEmpty()
        ? QString{}
        : QStringLiteral(" %1").arg(Neo4jDbaValidateIdentifier(spec.name));
    const QString ifNotExistsPart = spec.ifNotExists ? QStringLiteral(" IF NOT EXISTS") : QString{};
    const QString token = Neo4jDbaValidateIdentifier(spec.token);
    const QStringList props = normalizeTokenList(spec.properties, trText(QStringLiteral("约束属性")));

    const bool isRel = spec.isRelationship || (spec.kind == Neo4jDbaConstraintKind::RelationshipKey);
    if (spec.kind == Neo4jDbaConstraintKind::NotNull && int(props.size()) != 1)
        failDba(trText(QStringLiteral("NOT NULL 约束仅支持单个属性")));
    if (spec.kind == Neo4jDbaConstraintKind::NodeKey && spec.isRelationship)
        failDba(trText(QStringLiteral("NODE KEY 约束仅适用于节点标签")));

    QStringList propExprs;
    for (int i = 0; i < int(props.size()); ++i)
        propExprs.append(QStringLiteral("item.%1").arg(Neo4jDbaValidateIdentifier(props.at(i))));
    const QString requireTarget = int(propExprs.size()) == 1
        ? propExprs.first()
        : QStringLiteral("(%1)").arg(propExprs.join(QStringLiteral(", ")));
    const QString matchPattern = isRel
        ? QStringLiteral("()-[item:%1]-()").arg(token)
        : QStringLiteral("(item:%1)").arg(token);

    static constexpr struct { Neo4jDbaConstraintKind kind; const char *req; } kConReq[] = {
        {Neo4jDbaConstraintKind::Unique, "IS UNIQUE"},
        {Neo4jDbaConstraintKind::NotNull, "IS NOT NULL"},
        {Neo4jDbaConstraintKind::NodeKey, "IS NODE KEY"},
        {Neo4jDbaConstraintKind::RelationshipKey, "IS RELATIONSHIP KEY"},
    };
    QString requirement;
    for (int i = 0; i < int(sizeof(kConReq) / sizeof(kConReq[0])); ++i) {
        if (kConReq[i].kind == spec.kind) {
            requirement = QString::fromLatin1(kConReq[i].req);
            break;
        }
    }

    return QStringLiteral("CREATE CONSTRAINT%1%2 FOR %3 REQUIRE %4 %5")
        .arg(namePart, ifNotExistsPart, matchPattern, requireTarget, requirement);
}

QString Neo4jDbaBuildDropConstraintCypher(const QString &name, bool ifExists) {
    const QString q = Neo4jDbaValidateIdentifier(name);
    return ifExists ? QStringLiteral("DROP CONSTRAINT %1 IF EXISTS").arg(q)
                    : QStringLiteral("DROP CONSTRAINT %1").arg(q);
}

QVector<Neo4jDbaIndexEntry> Neo4jDbaParseIndexes(const QueryResult &result) {
    QVector<Neo4jDbaIndexEntry> out;
    const int nameCol = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int stateCol = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int typeCol = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int entityCol = findColumnIndex(result, QStringList{QStringLiteral("entityType")});
    const int labelsCol = findColumnIndex(result, QStringList{QStringLiteral("labelsOrTypes")});
    const int propsCol = findColumnIndex(result, QStringList{QStringLiteral("properties")});
    const int popCol = findColumnIndex(result, QStringList{QStringLiteral("populationPercent")});
    const int ownerCol = findColumnIndex(result, QStringList{QStringLiteral("owningConstraint")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Neo4jDbaIndexEntry e;
        e.name = cellText(row, nameCol >= 0 ? nameCol : 0);
        e.state = cellText(row, stateCol >= 0 ? stateCol : 1);
        e.type = cellText(row, typeCol >= 0 ? typeCol : 2);
        e.entityType = cellText(row, entityCol >= 0 ? entityCol : 3);
        e.labelsOrTypes = cellText(row, labelsCol >= 0 ? labelsCol : 4);
        e.properties = cellText(row, propsCol >= 0 ? propsCol : 5);
        e.populationPercent = cellDouble(row, popCol >= 0 ? popCol : 6, 0.0);
        e.owningConstraint = cellText(row, ownerCol >= 0 ? ownerCol : 7);
        out.append(e);
    }
    return out;
}

QVector<Neo4jDbaConstraintEntry> Neo4jDbaParseConstraints(const QueryResult &result) {
    QVector<Neo4jDbaConstraintEntry> out;
    const int nameCol = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int typeCol = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int entityCol = findColumnIndex(result, QStringList{QStringLiteral("entityType")});
    const int labelsCol = findColumnIndex(result, QStringList{QStringLiteral("labelsOrTypes")});
    const int propsCol = findColumnIndex(result, QStringList{QStringLiteral("properties")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Neo4jDbaConstraintEntry e;
        e.name = cellText(row, nameCol >= 0 ? nameCol : 0);
        e.type = cellText(row, typeCol >= 0 ? typeCol : 1);
        e.entityType = cellText(row, entityCol >= 0 ? entityCol : 2);
        e.labelsOrTypes = cellText(row, labelsCol >= 0 ? labelsCol : 3);
        e.properties = cellText(row, propsCol >= 0 ? propsCol : 4);
        out.append(e);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 6. DBA: Active Transactions Monitor
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildShowTransactionsCypher() {
    return QStringLiteral(
        "SHOW TRANSACTIONS YIELD transactionId, database, username, status, "
        "currentQuery, elapsedTime, allocatedBytes "
        "RETURN transactionId, database, username, status, currentQuery, "
        "elapsedTime, allocatedBytes ORDER BY elapsedTime DESC");
}

QString Neo4jDbaBuildTerminateTransactionCypher(const QString &transactionId) {
    const QString trimmed = transactionId.trimmed();
    if (trimmed.isEmpty() || hasControlChars(trimmed, false))
        failDba(trText(QStringLiteral("请输入有效的事务 ID")));
    return QStringLiteral("TERMINATE TRANSACTIONS %1").arg(Neo4jDbaEscapeStringLiteral(trimmed));
}

QVector<Neo4jDbaTransactionEntry> Neo4jDbaParseTransactions(const QueryResult &result) {
    QVector<Neo4jDbaTransactionEntry> out;
    const int idCol = findColumnIndex(result, QStringList{QStringLiteral("transactionId")});
    const int dbCol = findColumnIndex(result, QStringList{QStringLiteral("database")});
    const int userCol = findColumnIndex(result, QStringList{QStringLiteral("username")});
    const int statusCol = findColumnIndex(result, QStringList{QStringLiteral("status")});
    const int queryCol = findColumnIndex(result, QStringList{QStringLiteral("currentQuery")});
    const int elapsedCol = findColumnIndex(result, QStringList{QStringLiteral("elapsedTime")});
    const int memCol = findColumnIndex(result, QStringList{QStringLiteral("allocatedBytes")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Neo4jDbaTransactionEntry e;
        e.transactionId = cellText(row, idCol >= 0 ? idCol : 0);
        e.database = cellText(row, dbCol >= 0 ? dbCol : 1);
        e.username = cellText(row, userCol >= 0 ? userCol : 2);
        e.status = cellText(row, statusCol >= 0 ? statusCol : 3);
        e.currentQuery = cellText(row, queryCol >= 0 ? queryCol : 4);
        e.elapsedTime = cellText(row, elapsedCol >= 0 ? elapsedCol : 5);
        e.allocatedBytes = cellInt64(row, memCol >= 0 ? memCol : 6, 0);
        out.append(e);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 7. DBA: Multi-Database Lifecycle
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildShowDatabasesCypher() {
    return QStringLiteral(
        "SHOW DATABASES YIELD name, role, requestedStatus, currentStatus, error, default, home "
        "RETURN name, role, requestedStatus, currentStatus, error, default, home ORDER BY name");
}

QString Neo4jDbaBuildCreateDatabaseCypher(const QString &name, bool ifNotExists) {
    const QString db = Neo4jDbaValidateDatabaseName(name);
    if (db.startsWith(QStringLiteral("system")))
        failDba(trText(QStringLiteral("不能创建 system 保留数据库")));
    if (!ifNotExists)
        return neo4jDatabaseDdl(db, false, false);
    return QStringLiteral("CREATE DATABASE %1 IF NOT EXISTS WAIT 30 SECONDS")
        .arg(Neo4jDbaValidateIdentifier(db));
}

QString Neo4jDbaBuildStartDatabaseCypher(const QString &name) {
    const QString db = Neo4jDbaValidateDatabaseName(name);
    return QStringLiteral("START DATABASE %1 WAIT 30 SECONDS").arg(Neo4jDbaValidateIdentifier(db));
}

QString Neo4jDbaBuildStopDatabaseCypher(const QString &name) {
    const QString db = Neo4jDbaValidateDatabaseName(name);
    if (db == QStringLiteral("system"))
        failDba(trText(QStringLiteral("不能停止 system 系统数据库")));
    return QStringLiteral("STOP DATABASE %1 WAIT 30 SECONDS").arg(Neo4jDbaValidateIdentifier(db));
}

QString Neo4jDbaBuildDropDatabaseCypher(const QString &name, bool ifExists, bool destroyData) {
    const QString db = Neo4jDbaValidateDatabaseName(name);
    if (db.startsWith(QStringLiteral("system")))
        failDba(trText(QStringLiteral("不能删除 system 系统数据库")));
    if (!ifExists && destroyData)
        return neo4jDatabaseDdl(db, true, false);
    return QStringLiteral("DROP DATABASE %1%2 %3 WAIT 30 SECONDS")
        .arg(Neo4jDbaValidateIdentifier(db),
             ifExists ? QStringLiteral(" IF EXISTS") : QString{},
             destroyData ? QStringLiteral("DESTROY DATA") : QStringLiteral("DUMP DATA"));
}

QVector<Neo4jDbaDatabaseEntry> Neo4jDbaParseDatabases(const QueryResult &result) {
    QVector<Neo4jDbaDatabaseEntry> out;
    const int nameCol = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int roleCol = findColumnIndex(result, QStringList{QStringLiteral("role")});
    const int reqCol = findColumnIndex(result, QStringList{QStringLiteral("requestedStatus")});
    const int curCol = findColumnIndex(result, QStringList{QStringLiteral("currentStatus")});
    const int errCol = findColumnIndex(result, QStringList{QStringLiteral("error")});
    const int defCol = findColumnIndex(result, QStringList{QStringLiteral("default")});
    const int homeCol = findColumnIndex(result, QStringList{QStringLiteral("home")});

    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        Neo4jDbaDatabaseEntry e;
        e.name = cellText(row, nameCol >= 0 ? nameCol : 0);
        e.role = cellText(row, roleCol >= 0 ? roleCol : 1);
        e.requestedStatus = cellText(row, reqCol >= 0 ? reqCol : 2);
        e.currentStatus = cellText(row, curCol >= 0 ? curCol : 3);
        e.error = cellText(row, errCol >= 0 ? errCol : 4);
        e.isDefault = cellBool(row, defCol >= 0 ? defCol : 5);
        e.isHome = cellBool(row, homeCol >= 0 ? homeCol : 6);
        out.append(e);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 8. DBA: Server Components, Settings, Store/PageCache Diagnostics & RBAC
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildComponentsCypher() {
    return QStringLiteral(
        "CALL dbms.components() YIELD name, versions, edition "
        "RETURN name, versions, edition");
}

QString Neo4jDbaBuildShowSettingsCypher(const QString &nameFilter) {
    const QString f = nameFilter.trimmed();
    if (f.isEmpty()) {
        return QStringLiteral(
            "SHOW SETTINGS YIELD name, value, isDynamic, description "
            "RETURN name, value, isDynamic, description ORDER BY name");
    }
    if (hasControlChars(f, false))
        failDba(trText(QStringLiteral("配置过滤关键词包含非法控制字符")));
    return QStringLiteral(
               "SHOW SETTINGS YIELD name, value, isDynamic, description "
               "WHERE name CONTAINS %1 "
               "RETURN name, value, isDynamic, description ORDER BY name")
        .arg(Neo4jDbaEscapeStringLiteral(f));
}

QString Neo4jDbaBuildStatsRetrieveCypher(const QString &section) {
    const QString s = section.trimmed().toUpper();
    static const QStringList allowed = QStringList{
        QStringLiteral("GRAPH COUNTS"),
        QStringLiteral("QUERIES"),
        QStringLiteral("QUERY INVOCATIONS"),
        QStringLiteral("GRAPH COUNTS ONLY")
    };
    if (!allowed.contains(s))
        failDba(trText(QStringLiteral("不支持的 db.stats.retrieve 统计分区：%1")).arg(section));
    return QStringLiteral("CALL db.stats.retrieve(%1)").arg(Neo4jDbaEscapeStringLiteral(s));
}

QString Neo4jDbaBuildShowUsersCypher() {
    return QStringLiteral(
        "SHOW USERS YIELD user, roles, passwordChangeRequired, suspended, home "
        "RETURN user, roles, passwordChangeRequired, suspended, home ORDER BY user");
}

QString Neo4jDbaBuildShowRolesCypher() {
    return QStringLiteral("SHOW ROLES YIELD role RETURN role ORDER BY role");
}

QString Neo4jDbaBuildRoleAssignmentCypher(bool grant, const QString &role, const QString &username) {
    const QString qRole = Neo4jDbaValidateIdentifier(role);
    const QString qUser = Neo4jDbaValidateIdentifier(username);
    return grant ? QStringLiteral("GRANT ROLE %1 TO %2").arg(qRole, qUser)
                 : QStringLiteral("REVOKE ROLE %1 FROM %2").arg(qRole, qUser);
}

QString Neo4jDbaBuildPrivilegeCypher(bool grant,
                                     const QString &privilege,
                                     const QString &database,
                                     const QString &role) {
    const QString priv = privilege.trimmed().toUpper();
    static const QStringList allowedPrivs = QStringList{
        QStringLiteral("READ {*}"),
        QStringLiteral("WRITE"),
        QStringLiteral("MATCH {*}"),
        QStringLiteral("TRAVERSE"),
        QStringLiteral("ACCESS"),
        QStringLiteral("ALL GRAPH PRIVILEGES"),
        QStringLiteral("ALL DATABASE PRIVILEGES")
    };
    if (!allowedPrivs.contains(priv))
        failDba(trText(QStringLiteral("不支持的权限声明：%1")).arg(privilege));
    const QString qRole = Neo4jDbaValidateIdentifier(role);
    const QString dbTrim = database.trimmed();
    const QString scope = (dbTrim.isEmpty() || dbTrim == QStringLiteral("*"))
        ? QStringLiteral("*")
        : Neo4jDbaValidateIdentifier(Neo4jDbaValidateDatabaseName(dbTrim));
    return grant ? QStringLiteral("GRANT %1 ON GRAPH %2 TO %3").arg(priv, scope, qRole)
                 : QStringLiteral("REVOKE %1 ON GRAPH %2 FROM %3").arg(priv, scope, qRole);
}

// ---------------------------------------------------------------------------
// 9. NebulaGraph nGQL Operations
// ---------------------------------------------------------------------------

QString NebulaDbaBuildShowSpacesNgql() {
    return QStringLiteral("SHOW SPACES;");
}

QString NebulaDbaBuildShowHostsNgql() {
    return QStringLiteral("SHOW HOSTS;");
}

QString NebulaDbaBuildShowSessionsNgql() {
    return QStringLiteral("SHOW SESSIONS;");
}

QString NebulaDbaBuildShowJobsNgql() {
    return QStringLiteral("SHOW JOBS;");
}

QString NebulaDbaBuildShowTagsNgql() {
    return QStringLiteral("SHOW TAGS;");
}

QString NebulaDbaBuildShowEdgesNgql() {
    return QStringLiteral("SHOW EDGES;");
}

QString NebulaDbaBuildKillQueryNgql(qint64 sessionId, qint64 planId) {
    if (sessionId <= 0 || planId <= 0)
        failDba(trText(QStringLiteral("NebulaGraph KILL QUERY 的 session 与 plan ID 必须为正整数")));
    return QStringLiteral("KILL QUERY (session=%1, plan=%2);").arg(sessionId).arg(planId);
}

QString NebulaDbaBuildSubmitJobNgql(const QString &jobKind) {
    const QString kind = jobKind.trimmed().toUpper();
    if (kind != QStringLiteral("COMPACT") &&
        kind != QStringLiteral("STATS") &&
        kind != QStringLiteral("FLUSH")) {
        failDba(trText(QStringLiteral("仅支持 COMPACT、STATS 或 FLUSH 后台作业类型")));
    }
    return QStringLiteral("SUBMIT JOB %1;").arg(kind);
}

QString NebulaDbaBuildBalanceDataNgql() {
    return QStringLiteral("BALANCE DATA;");
}

// ---------------------------------------------------------------------------
// 10. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult Neo4jDbaExecuteCypher(const ConnectionProfile &profile,
                                  const QString &database,
                                  const QString &statement,
                                  const Cancellation &cancel,
                                  QueryLimits limits) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        ConnectionProfile target = profile;
        const QString db = database.trimmed();
        if (!db.isEmpty())
            target.database = db;
        else if (target.database.trimmed().isEmpty() && !Neo4jDbaIsNebula(target.driver))
            target.database = QStringLiteral("neo4j");

        QueryLimits bounded = limits;
        bounded.maxRows = int(clampI64(limits.maxRows, 1, 500));
        bounded.maxBytes = clampI64(limits.maxBytes, 1024, 16 * 1024 * 1024);
        bounded.maxCellBytes = int(clampI64(limits.maxCellBytes, 256, 256 * 1024));

        auto conn = connectDatabase(target);
        if (!conn) {
            QueryResult err;
            err.error = Neo4jDbaIsNebula(target.driver)
                ? trText(QStringLiteral("无法创建 NebulaGraph 数据库会话"))
                : trText(QStringLiteral("无法创建 Neo4j 数据库会话"));
            return err;
        }
        return conn->execute(statement, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行图数据库 DBA 语句时发生未知错误"));
        return err;
    }
}

} // namespace quesail
