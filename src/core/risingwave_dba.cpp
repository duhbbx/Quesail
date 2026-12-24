// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/risingwave_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QMap>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void rwFail(const QString &msg) { throw std::runtime_error(msg.toStdString()); }

bool hasControlChars(const QString &v, bool allowNl = false) {
    for (int i = 0; i < int(v.size()); ++i) {
        const ushort ch = v.at(i).unicode();
        if (ch == 0) return true;
        if ((ch < 0x20 || ch == 0x7f) && !(allowNl && (ch == '\n' || ch == '\r' || ch == '\t')))
            return true;
    }
    return false;
}

qint64 clampInt64(qint64 v, qint64 lo, qint64 hi) { return std::max(lo, std::min(v, hi)); }

int colIdx(const QueryResult &res, const QStringList &cands) {
    for (int c = 0; c < int(res.columns.size()); ++c) {
        const QString col = res.columns.at(c).trimmed().toLower();
        for (int k = 0; k < int(cands.size()); ++k) {
            if (col == cands.at(k).toLower()) return c;
        }
    }
    return -1;
}

int colOr(const QueryResult &res, const QStringList &cands, int fallback) {
    const int idx = colIdx(res, cands);
    return idx >= 0 ? idx : fallback;
}

QString cStr(const QueryResult &res, int row, int col) {
    if (col < 0 || row < 0 || row >= int(res.rows.size()) || col >= int(res.rows.at(row).size()))
        return {};
    const QVariant &v = res.rows.at(row).at(col);
    return v.isNull() ? QString{} : v.toString().trimmed();
}

qint64 cI64(const QueryResult &res, int row, int col, qint64 fb = 0) {
    const QString t = cStr(res, row, col);
    if (t.isEmpty()) return fb;
    bool ok = false;
    const qint64 n = t.toLongLong(&ok);
    return ok ? n : fb;
}

bool cBool(const QueryResult &res, int row, int col) {
    const QString t = cStr(res, row, col).toLower();
    return t == QStringLiteral("t") || t == QStringLiteral("true") || t == QStringLiteral("1") || t == QStringLiteral("yes");
}

QString validateSafeKeyword(const QString &v, const QString &label) {
    const QString t = v.trimmed();
    static const QRegularExpression re(QStringLiteral("\\A[A-Za-z][A-Za-z0-9_\\-\\.]{0,63}\\z"));
    if (!re.match(t).hasMatch()) rwFail(trText(QStringLiteral("%1 包含非法字符或为空")).arg(label));
    return t;
}

QString validateIntervalText(const QString &v, const QString &label) {
    const QString t = v.trimmed();
    static const QRegularExpression re(
        QStringLiteral("\\A[0-9]+(?:\\.[0-9]+)?\\s+(?:ms|millisecond|milliseconds|s|sec|secs|second|seconds|m|min|mins|minute|minutes|h|hour|hours|d|day|days|w|week|weeks)\\z"),
        QRegularExpression::CaseInsensitiveOption);
    if (!re.match(t).hasMatch())
        rwFail(trText(QStringLiteral("%1 必须是有效时间间隔（如 5 seconds 或 1 minute）")).arg(label));
    return t;
}

QString validateObjectKind(const QString &kind) {
    const QString u = kind.trimmed().simplified().toUpper();
    if (u == QStringLiteral("MATERIALIZED VIEW") || u == QStringLiteral("MV"))
        return QStringLiteral("MATERIALIZED VIEW");
    if (u == QStringLiteral("SOURCE") || u == QStringLiteral("SINK") || u == QStringLiteral("TABLE") || u == QStringLiteral("INDEX"))
        return u;
    rwFail(trText(QStringLiteral("不支持的对象类型：%1")).arg(kind));
}

void appendExtraWithLines(QStringList &opts, const QString &extra) {
    const QString t = extra.trimmed();
    if (t.isEmpty()) return;
    if (hasControlChars(t, true)) rwFail(trText(QStringLiteral("附加 WITH 参数包含非法控制字符")));
    const QStringList lines = t.split(QRegularExpression(QStringLiteral("[\\r\\n]+")), Qt::SkipEmptyParts);
    for (int i = 0; i < int(lines.size()); ++i) {
        QString line = lines.at(i).trimmed();
        while (line.endsWith(QLatin1Char(','))) line.chop(1);
        if (line.isEmpty()) continue;
        if (line.contains(QLatin1Char(';')) || line.contains(QStringLiteral("--")) || line.contains(QStringLiteral("/*")))
            rwFail(trText(QStringLiteral("附加 WITH 参数不能包含分号或 SQL 注释")));
        if (!line.contains(QLatin1Char('=')))
            rwFail(trText(QStringLiteral("附加 WITH 参数格式应为 key = 'value'：%1")).arg(line));
        opts.append(line);
    }
}

QString escapeMermaid(QString text) {
    text.replace(QLatin1Char('"'), QStringLiteral("#quot;"));
    text.replace(QLatin1Char('\n'), QStringLiteral(" "));
    text.replace(QLatin1Char('\r'), QStringLiteral(" "));
    text.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
    text.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
    return text;
}

QString formatMermaidNode(const QString &id, const RisingWaveLineageNode &n) {
    const QString t = n.relationType.toLower();
    const QString label = escapeMermaid(t.isEmpty() ? n.qualifiedName : QStringLiteral("%1\\n(%2)").arg(n.qualifiedName, t));
    if (t.contains(QStringLiteral("source"))) return QStringLiteral("    %1([\"%2\"])").arg(id, label);
    if (t.contains(QStringLiteral("sink"))) return QStringLiteral("    %1[[\"%2\"]]").arg(id, label);
    if (t.contains(QStringLiteral("table"))) return QStringLiteral("    %1[(\"%2\")]").arg(id, label);
    return QStringLiteral("    %1[\"%2\"]").arg(id, label);
}

bool isFocusMatch(const QString &qualified, const QString &focusLower) {
    if (focusLower.isEmpty()) return false;
    const QString q = qualified.toLower();
    const int dot = q.lastIndexOf(QLatin1Char('.'));
    return q == focusLower || (dot >= 0 && q.mid(dot + 1) == focusLower);
}

QStringList validateColumnList(const QString &raw, const QString &label) {
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    QStringList out;
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString col = parts.at(i).trimmed();
        if (!col.isEmpty()) out.append(risingWaveDbaQuoteIdent(col));
    }
    if (out.isEmpty()) rwFail(trText(QStringLiteral("%1 不能为空")).arg(label));
    return out;
}

QString validateObjectRef(const QString &raw, const QString &label) {
    const QString t = raw.trimmed();
    if (t.isEmpty()) rwFail(trText(QStringLiteral("%1 不能为空")).arg(label));
    const QStringList p = t.split(QLatin1Char('.'));
    if (int(p.size()) == 1) return risingWaveDbaQuoteIdent(p.at(0));
    if (int(p.size()) == 2) return risingWaveDbaQualifyName(p.at(0), p.at(1));
    rwFail(trText(QStringLiteral("%1 最多支持 schema.name 两级名称")).arg(label));
}

QString buildMzCatalogUnion(const QString &schemaPred) {
    const QString w = schemaPred.isEmpty() ? QString{} : QStringLiteral(" WHERE ") + schemaPred;
    return QStringLiteral(
        "SELECT o.id::text AS id, s.name AS schema_name, o.name, 'source' AS relation_type, "
        "COALESCE(o.owner_id::text, '') AS owner, COALESCE(o.type, '') AS connector, '' AS format, '' AS definition "
        "FROM mz_catalog.mz_sources o JOIN mz_catalog.mz_schemas s ON s.id = o.schema_id%1 "
        "UNION ALL "
        "SELECT o.id::text AS id, s.name AS schema_name, o.name, 'materialized view' AS relation_type, "
        "COALESCE(o.owner_id::text, '') AS owner, '' AS connector, '' AS format, COALESCE(o.create_sql, '') AS definition "
        "FROM mz_catalog.mz_materialized_views o JOIN mz_catalog.mz_schemas s ON s.id = o.schema_id%1 "
        "UNION ALL "
        "SELECT o.id::text AS id, s.name AS schema_name, o.name, 'sink' AS relation_type, "
        "COALESCE(o.owner_id::text, '') AS owner, COALESCE(o.type, '') AS connector, '' AS format, '' AS definition "
        "FROM mz_catalog.mz_sinks o JOIN mz_catalog.mz_schemas s ON s.id = o.schema_id%1 "
        "ORDER BY schema_name, relation_type, name LIMIT 500").arg(w);
}

QString qualifyKey(const QString &schema, const QString &name) {
    return schema.isEmpty() ? name : (schema + QLatin1Char('.') + name);
}

QString orDef(const QString &val, const QString &def) { return val.isEmpty() ? def : val; }

} // namespace

// Engine detection, validation & quoting
bool risingWaveDbaIsMaterialize(DatabaseKind kind) { return kind == DatabaseKind::Materialize; }
bool risingWaveDbaIsMaterialize(const ConnectionProfile &p) { return risingWaveDbaIsMaterialize(p.driver); }

QString risingWaveDbaValidateIdentifier(const QString &name, const QString &label) {
    const QString t = name.trimmed();
    const QString fld = label.isEmpty() ? trText(QStringLiteral("对象名")) : label;
    if (t.isEmpty() || hasControlChars(t))
        rwFail(trText(QStringLiteral("%1 不能为空且不能包含控制字符")).arg(fld));
    if (t.toUtf8().size() > 63)
        rwFail(trText(QStringLiteral("%1 长度不能超过 63 字节")).arg(fld));
    return t;
}

QString risingWaveDbaQuoteIdent(const QString &name) {
    QString e = risingWaveDbaValidateIdentifier(name);
    e.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + e + QLatin1Char('"');
}

QString risingWaveDbaQuoteLiteral(const QString &value) {
    if (value.contains(QChar::Null)) rwFail(trText(QStringLiteral("SQL 字符串不能包含空字符")));
    QString e = value;
    e.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + e + QLatin1Char('\'');
}

QString risingWaveDbaQualifyName(const QString &schema, const QString &name) {
    return schema.trimmed().isEmpty()
        ? risingWaveDbaQuoteIdent(name)
        : risingWaveDbaQuoteIdent(schema.trimmed()) + QLatin1Char('.') + risingWaveDbaQuoteIdent(name);
}

QString risingWaveDbaValidateParallelism(const QString &mode, int value) {
    const QString u = mode.trimmed().toUpper();
    if (u == QStringLiteral("ADAPTIVE")) return QStringLiteral("ADAPTIVE");
    if (u == QStringLiteral("FIXED")) {
        if (value < 1 || value > 4096) rwFail(trText(QStringLiteral("FIXED 并行度必须在 1 至 4096 之间")));
        return QStringLiteral("FIXED(%1)").arg(value);
    }
    rwFail(trText(QStringLiteral("并行度模式必须是 FIXED 或 ADAPTIVE")));
}

// 1. Streaming Catalog Browser
QString risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind kind, bool isMaterialize, const QString &schemaFilter) {
    const QString schema = schemaFilter.trimmed();
    const QString pred = schema.isEmpty() ? QString{} : QStringLiteral("s.name = %1").arg(risingWaveDbaQuoteLiteral(schema));
    const QString w = pred.isEmpty() ? QString{} : QStringLiteral(" WHERE ") + pred;
    if (isMaterialize) {
        if (kind == RisingWaveCatalogKind::Sources) return materializeDbaBuildSourcesQuery();
        if (kind == RisingWaveCatalogKind::MaterializedViews) return materializeDbaBuildMaterializedViewsQuery();
        if (kind == RisingWaveCatalogKind::Sinks) return materializeDbaBuildSinksQuery();
        return buildMzCatalogUnion(pred);
    }
    switch (kind) {
    case RisingWaveCatalogKind::Sources:
        return QStringLiteral(
            "SELECT r.id::text AS id, s.name AS schema_name, r.name, 'source' AS relation_type, "
            "COALESCE(r.owner::text, '') AS owner, COALESCE(r.connector, '') AS connector, "
            "COALESCE(r.format, '') AS format, COALESCE(r.definition, '') AS definition "
            "FROM rw_catalog.rw_sources r JOIN rw_catalog.rw_schemas s ON s.id = r.schema_id%1 ORDER BY s.name, r.name LIMIT 500").arg(w);
    case RisingWaveCatalogKind::MaterializedViews:
        return QStringLiteral(
            "SELECT r.id::text AS id, s.name AS schema_name, r.name, 'materialized view' AS relation_type, "
            "COALESCE(r.owner::text, '') AS owner, '' AS connector, '' AS format, COALESCE(r.definition, '') AS definition "
            "FROM rw_catalog.rw_materialized_views r JOIN rw_catalog.rw_schemas s ON s.id = r.schema_id%1 ORDER BY s.name, r.name LIMIT 500").arg(w);
    case RisingWaveCatalogKind::Sinks:
        return QStringLiteral(
            "SELECT r.id::text AS id, s.name AS schema_name, r.name, 'sink' AS relation_type, "
            "COALESCE(r.owner::text, '') AS owner, COALESCE(r.connector, '') AS connector, "
            "COALESCE(r.sink_type, '') AS format, COALESCE(r.definition, '') AS definition "
            "FROM rw_catalog.rw_sinks r JOIN rw_catalog.rw_schemas s ON s.id = r.schema_id%1 ORDER BY s.name, r.name LIMIT 500").arg(w);
    case RisingWaveCatalogKind::Relations:
        return QStringLiteral(
            "SELECT r.id::text AS id, s.name AS schema_name, r.name, r.relation_type, "
            "COALESCE(r.owner::text, '') AS owner, '' AS connector, '' AS format, '' AS definition "
            "FROM rw_catalog.rw_relations r JOIN rw_catalog.rw_schemas s ON s.id = r.schema_id%1 ORDER BY s.name, r.relation_type, r.name LIMIT 500").arg(w);
    }
    return {};
}

QVector<RisingWaveCatalogEntry> risingWaveDbaParseCatalogEntries(const QueryResult &res) {
    QVector<RisingWaveCatalogEntry> out;
    const int cId = colOr(res, QStringList{QStringLiteral("id")}, 0);
    const int cSc = colOr(res, QStringList{QStringLiteral("schema_name"), QStringLiteral("schema")}, 1);
    const int cNm = colOr(res, QStringList{QStringLiteral("name")}, 2);
    const int cTy = colOr(res, QStringList{QStringLiteral("relation_type"), QStringLiteral("type")}, 3);
    const int cOw = colOr(res, QStringList{QStringLiteral("owner")}, 4);
    const int cCo = colIdx(res, QStringList{QStringLiteral("connector")});
    const int cFm = colIdx(res, QStringList{QStringLiteral("format"), QStringLiteral("sink_type")});
    const int cDf = colIdx(res, QStringList{QStringLiteral("definition"), QStringLiteral("create_sql")});
    for (int r = 0; r < int(res.rows.size()); ++r) {
        RisingWaveCatalogEntry e;
        e.id = cI64(res, r, cId);
        e.schema = cStr(res, r, cSc);
        e.name = cStr(res, r, cNm);
        e.relationType = cStr(res, r, cTy);
        e.owner = cStr(res, r, cOw);
        e.connector = cStr(res, r, cCo);
        e.format = cStr(res, r, cFm);
        e.definition = cStr(res, r, cDf);
        if (!e.name.isEmpty()) out.append(e);
    }
    return out;
}

// 2. Streaming Lineage DAG
QString risingWaveDbaBuildLineageQuery(const QString &schemaFilter) {
    const QString s = schemaFilter.trimmed();
    const QString f = s.isEmpty() ? QString{}
        : QStringLiteral(" AND (us.name = %1 OR ds.name = %1)").arg(risingWaveDbaQuoteLiteral(s));
    return QStringLiteral(
        "SELECT d.refobjid::text AS upstream_id, us.name AS upstream_schema, u.name AS upstream_name, u.relation_type AS upstream_type, "
        "d.objid::text AS downstream_id, ds.name AS downstream_schema, o.name AS downstream_name, o.relation_type AS downstream_type "
        "FROM rw_catalog.rw_depend d "
        "JOIN rw_catalog.rw_relations u ON u.id = d.refobjid JOIN rw_catalog.rw_schemas us ON us.id = u.schema_id "
        "JOIN rw_catalog.rw_relations o ON o.id = d.objid JOIN rw_catalog.rw_schemas ds ON ds.id = o.schema_id "
        "WHERE d.objid <> d.refobjid%1 ORDER BY us.name, u.name, ds.name, o.name LIMIT 1000").arg(f);
}

RisingWaveLineageGraph parseRisingWaveLineage(const QueryResult &res, const QString &focusObject) {
    RisingWaveLineageGraph g;
    g.focusObject = focusObject.trimmed();
    const int cUId = colOr(res, QStringList{QStringLiteral("upstream_id"), QStringLiteral("refobjid")}, 0);
    const int cUSc = colOr(res, QStringList{QStringLiteral("upstream_schema")}, 1);
    const int cUNm = colOr(res, QStringList{QStringLiteral("upstream_name")}, 2);
    const int cUTy = colOr(res, QStringList{QStringLiteral("upstream_type")}, 3);
    const int cDId = colOr(res, QStringList{QStringLiteral("downstream_id"), QStringLiteral("objid")}, 4);
    const int cDSc = colOr(res, QStringList{QStringLiteral("downstream_schema")}, 5);
    const int cDNm = colOr(res, QStringList{QStringLiteral("downstream_name")}, 6);
    const int cDTy = colOr(res, QStringList{QStringLiteral("downstream_type")}, 7);

    QMap<QString, int> idxMap;
    auto ensure = [&](qint64 id, const QString &sc, const QString &nm, const QString &ty) -> QString {
        const QString q = qualifyKey(sc, nm);
        if (!idxMap.contains(q)) {
            RisingWaveLineageNode n;
            n.id = id; n.qualifiedName = q; n.relationType = ty;
            idxMap.insert(q, int(g.nodes.size()));
            g.nodes.append(n);
        } else if (g.nodes.at(idxMap.value(q)).relationType.isEmpty() && !ty.isEmpty()) {
            g.nodes[idxMap.value(q)].relationType = ty;
        }
        return q;
    };

    QSet<QString> seen;
    QMap<QString, QStringList> adjDown, adjUp;
    for (int r = 0; r < int(res.rows.size()); ++r) {
        RisingWaveLineageEdge e;
        e.upstreamId = cI64(res, r, cUId); e.upstreamSchema = cStr(res, r, cUSc);
        e.upstreamName = cStr(res, r, cUNm); e.upstreamType = cStr(res, r, cUTy);
        e.downstreamId = cI64(res, r, cDId); e.downstreamSchema = cStr(res, r, cDSc);
        e.downstreamName = cStr(res, r, cDNm); e.downstreamType = cStr(res, r, cDTy);
        if (e.upstreamName.isEmpty() || e.downstreamName.isEmpty()) continue;
        const QString uKey = ensure(e.upstreamId, e.upstreamSchema, e.upstreamName, e.upstreamType);
        const QString dKey = ensure(e.downstreamId, e.downstreamSchema, e.downstreamName, e.downstreamType);
        const QString eKey = uKey + QStringLiteral("->") + dKey;
        if (uKey == dKey || seen.contains(eKey)) continue;
        seen.insert(eKey);
        g.edges.append(e);
        g.nodes[idxMap.value(uKey)].outDegree += 1;
        g.nodes[idxMap.value(dKey)].inDegree += 1;
        adjDown[uKey].append(dKey);
        adjUp[dKey].append(uKey);
    }

    QMap<QString, int> remIn;
    QQueue<QString> q;
    for (int i = 0; i < int(g.nodes.size()); ++i) {
        RisingWaveLineageNode &n = g.nodes[i];
        n.isRoot = (n.inDegree == 0);
        n.isLeaf = (n.outDegree == 0);
        if (n.isRoot) { g.roots.append(n.qualifiedName); q.enqueue(n.qualifiedName); }
        if (n.isLeaf) g.leaves.append(n.qualifiedName);
        remIn.insert(n.qualifiedName, n.inDegree);
    }
    g.roots.sort();
    g.leaves.sort();

    int visited = 0;
    while (!q.isEmpty()) {
        const QString cur = q.dequeue();
        ++visited;
        const QStringList nexts = adjDown.value(cur);
        for (int i = 0; i < int(nexts.size()); ++i) {
            const int d = --remIn[nexts.at(i)];
            if (d == 0) q.enqueue(nexts.at(i));
        }
    }
    g.hasCycle = (visited < int(g.nodes.size()));

    const QString fLow = g.focusObject.toLower();
    if (!fLow.isEmpty()) {
        QStringList starts;
        for (int i = 0; i < int(g.nodes.size()); ++i)
            if (isFocusMatch(g.nodes.at(i).qualifiedName, fLow)) starts.append(g.nodes.at(i).qualifiedName);
        auto bfs = [&](const QMap<QString, QStringList> &adj) {
            QSet<QString> vis; QQueue<QString> bq; QStringList found;
            for (int i = 0; i < int(starts.size()); ++i) { vis.insert(starts.at(i)); bq.enqueue(starts.at(i)); }
            while (!bq.isEmpty()) {
                const QStringList nbs = adj.value(bq.dequeue());
                for (int i = 0; i < int(nbs.size()); ++i) {
                    if (!vis.contains(nbs.at(i))) { vis.insert(nbs.at(i)); found.append(nbs.at(i)); bq.enqueue(nbs.at(i)); }
                }
            }
            found.sort();
            return found;
        };
        g.upstreamOfFocus = bfs(adjUp);
        g.downstreamOfFocus = bfs(adjDown);
    }

    g.summary = trText(QStringLiteral("节点 %1 个，依赖边 %2 条，根节点 %3 个，叶子节点 %4 个"))
        .arg(int(g.nodes.size())).arg(int(g.edges.size())).arg(int(g.roots.size())).arg(int(g.leaves.size()));
    if (g.hasCycle) g.summary.append(trText(QStringLiteral("（检测到环路）")));
    return g;
}

QString buildRisingWaveLineageMermaid(const RisingWaveLineageGraph &g, const QString &focusObject) {
    QStringList lines = QStringList{QStringLiteral("flowchart LR")};
    if (g.nodes.isEmpty()) {
        lines.append(QStringLiteral("    empty[\"No streaming dependencies\"]"));
        return lines.join(QLatin1Char('\n'));
    }
    QMap<QString, QString> ids;
    const QString fLow = (focusObject.trimmed().isEmpty() ? g.focusObject : focusObject.trimmed()).toLower();
    QStringList focusIds;
    for (int i = 0; i < int(g.nodes.size()); ++i) {
        const QString id = QStringLiteral("N%1").arg(i + 1);
        ids.insert(g.nodes.at(i).qualifiedName, id);
        lines.append(formatMermaidNode(id, g.nodes.at(i)));
        if (isFocusMatch(g.nodes.at(i).qualifiedName, fLow)) focusIds.append(id);
    }
    for (int i = 0; i < int(g.edges.size()); ++i) {
        const auto &e = g.edges.at(i);
        const QString u = qualifyKey(e.upstreamSchema, e.upstreamName);
        const QString d = qualifyKey(e.downstreamSchema, e.downstreamName);
        if (ids.contains(u) && ids.contains(d))
            lines.append(QStringLiteral("    %1 --> %2").arg(ids.value(u), ids.value(d)));
    }
    if (!focusIds.isEmpty()) {
        lines.append(QStringLiteral("    classDef rwFocus stroke-width:3px"));
        lines.append(QStringLiteral("    class %1 rwFocus").arg(focusIds.join(QLatin1Char(','))));
    }
    return lines.join(QLatin1Char('\n'));
}

// 3. Source, Sink & Materialized View SQL Wizards
QStringList risingWaveDbaSupportedSourceConnectors() {
    return QStringList{QStringLiteral("kafka"), QStringLiteral("postgres-cdc"), QStringLiteral("mysql-cdc"),
                       QStringLiteral("s3"), QStringLiteral("kinesis"), QStringLiteral("pulsar")};
}

QString risingWaveDbaBuildCreateSourceSql(const RisingWaveSourceOptions &o) {
    const QString qualified = risingWaveDbaQualifyName(o.schema, o.name);
    const QString conn = o.connector.trimmed().toLower();
    if (!risingWaveDbaSupportedSourceConnectors().contains(conn))
        rwFail(trText(QStringLiteral("不支持的 Source 连接器：%1")).arg(o.connector));
    const QString fmt = o.format.trimmed().isEmpty() ? QStringLiteral("PLAIN") : validateSafeKeyword(o.format, QStringLiteral("FORMAT")).toUpper();
    const QString enc = o.encode.trimmed().isEmpty() ? QStringLiteral("JSON") : validateSafeKeyword(o.encode, QStringLiteral("ENCODE")).toUpper();
    const QString ep = o.endpoint.trimmed(), tgt = o.topicOrTable.trimmed(), usr = o.user.trimmed();
    const QString db = o.databaseName.trimmed(), reg = o.region.trimmed(), grp = o.groupOrSlot.trimmed();

    QStringList w = QStringList{QStringLiteral("connector = %1").arg(risingWaveDbaQuoteLiteral(conn))};
    auto kv = [&](const char *k, const QString &v) { w.append(QStringLiteral("%1 = %2").arg(QLatin1String(k), risingWaveDbaQuoteLiteral(v))); };

    if (conn == QStringLiteral("kafka")) {
        kv("topic", orDef(tgt, QStringLiteral("events")));
        kv("properties.bootstrap.server", orDef(ep, QStringLiteral("localhost:9092")));
        if (!grp.isEmpty()) w.append(QStringLiteral("scan.startup.mode = 'earliest'"));
    } else if (conn == QStringLiteral("postgres-cdc") || conn == QStringLiteral("mysql-cdc")) {
        const QStringList hp = ep.split(QLatin1Char(':'));
        const QString defPort = (conn == QStringLiteral("postgres-cdc")) ? QStringLiteral("5432") : QStringLiteral("3306");
        kv("hostname", hp.isEmpty() || hp.at(0).trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : hp.at(0).trimmed());
        kv("port", int(hp.size()) > 1 && !hp.at(1).trimmed().isEmpty() ? hp.at(1).trimmed() : defPort);
        kv("username", orDef(usr, QStringLiteral("cdc_user")));
        if (o.includeSecretPlaceholder) w.append(QStringLiteral("password = '<PASSWORD>'"));
        kv("database.name", orDef(db, QStringLiteral("app")));
        kv("table.name", orDef(tgt, QStringLiteral("orders")));
        if (conn == QStringLiteral("postgres-cdc") && !grp.isEmpty()) kv("slot.name", grp);
    } else if (conn == QStringLiteral("s3")) {
        kv("s3.region_name", orDef(reg, QStringLiteral("us-east-1")));
        kv("s3.bucket_name", orDef(ep, QStringLiteral("my-bucket")));
        if (!tgt.isEmpty()) kv("match_pattern", tgt);
        if (o.includeSecretPlaceholder) {
            w.append(QStringLiteral("s3.credentials.access = '<AWS_ACCESS_KEY_ID>'"));
            w.append(QStringLiteral("s3.credentials.secret = '<AWS_SECRET_ACCESS_KEY>'"));
        }
    } else if (conn == QStringLiteral("kinesis")) {
        kv("stream", orDef(tgt, QStringLiteral("events-stream")));
        kv("aws.region", orDef(reg, QStringLiteral("us-east-1")));
        if (!ep.isEmpty()) kv("endpoint", ep);
        if (o.includeSecretPlaceholder) {
            w.append(QStringLiteral("aws.credentials.access_key_id = '<AWS_ACCESS_KEY_ID>'"));
            w.append(QStringLiteral("aws.credentials.secret_access_key = '<AWS_SECRET_ACCESS_KEY>'"));
        }
    } else if (conn == QStringLiteral("pulsar")) {
        kv("topic", orDef(tgt, QStringLiteral("persistent://public/default/events")));
        kv("service.url", orDef(ep, QStringLiteral("pulsar://localhost:6650")));
        if (!grp.isEmpty()) kv("admin.url", grp);
    }
    appendExtraWithLines(w, o.extraWithOptions);

    QStringList cols;
    if (!o.columnsSpec.trimmed().isEmpty()) {
        if (hasControlChars(o.columnsSpec, true) || o.columnsSpec.contains(QLatin1Char(';')))
            rwFail(trText(QStringLiteral("列定义包含非法字符")));
        cols.append(QStringLiteral("    %1").arg(o.columnsSpec.trimmed()));
    }
    if (!o.watermarkColumn.trimmed().isEmpty()) {
        const QString wm = risingWaveDbaQuoteIdent(o.watermarkColumn.trimmed());
        const QString dly = o.watermarkDelay.trimmed().isEmpty() ? QStringLiteral("5 seconds")
            : validateIntervalText(o.watermarkDelay, QStringLiteral("WATERMARK"));
        cols.append(QStringLiteral("    WATERMARK FOR %1 AS %1 - INTERVAL %2").arg(wm, risingWaveDbaQuoteLiteral(dly)));
    }
    QString sql = QStringLiteral("CREATE SOURCE %1%2").arg(o.ifNotExists ? QStringLiteral("IF NOT EXISTS ") : QString{}, qualified);
    if (!cols.isEmpty()) sql.append(QStringLiteral(" (\n%1\n)").arg(cols.join(QStringLiteral(",\n"))));
    sql.append(QStringLiteral(" WITH (\n    %1\n) FORMAT %2 ENCODE %3").arg(w.join(QStringLiteral(",\n    ")), fmt, enc));
    if (!o.schemaRegistryUrl.trimmed().isEmpty())
        sql.append(QStringLiteral(" (\n    schema.registry = %1\n)").arg(risingWaveDbaQuoteLiteral(o.schemaRegistryUrl.trimmed())));
    return sql + QLatin1Char(';');
}

QStringList risingWaveDbaSupportedSinkConnectors() {
    return QStringList{QStringLiteral("kafka"), QStringLiteral("jdbc"), QStringLiteral("iceberg"),
                       QStringLiteral("clickhouse"), QStringLiteral("elasticsearch"), QStringLiteral("starrocks"),
                       QStringLiteral("blackhole")};
}

QString risingWaveDbaBuildCreateSinkSql(const RisingWaveSinkOptions &o) {
    const QString qualified = risingWaveDbaQualifyName(o.schema, o.name);
    const QString conn = o.connector.trimmed().toLower();
    if (!risingWaveDbaSupportedSinkConnectors().contains(conn))
        rwFail(trText(QStringLiteral("不支持的 Sink 连接器：%1")).arg(o.connector));
    const QString sType = o.sinkType.trimmed().isEmpty() ? QStringLiteral("append-only") : o.sinkType.trimmed().toLower();
    if (sType != QStringLiteral("append-only") && sType != QStringLiteral("upsert"))
        rwFail(trText(QStringLiteral("Sink type 仅支持 append-only 或 upsert")));

    QStringList w;
    auto kv = [&](const char *k, const QString &v) { w.append(QStringLiteral("%1 = %2").arg(QLatin1String(k), risingWaveDbaQuoteLiteral(v))); };
    kv("connector", conn);
    kv("type", sType);
    if (sType == QStringLiteral("upsert")) {
        const QStringList pks = o.primaryKey.trimmed().split(QLatin1Char(','), Qt::SkipEmptyParts);
        QStringList clean;
        for (int i = 0; i < int(pks.size()); ++i)
            clean.append(risingWaveDbaValidateIdentifier(pks.at(i), QStringLiteral("primary_key")));
        if (clean.isEmpty()) rwFail(trText(QStringLiteral("upsert Sink 必须指定 primary_key")));
        kv("primary_key", clean.join(QLatin1Char(',')));
    }
    const QString ep = o.endpoint.trimmed(), tgt = o.target.trimmed(), usr = o.user.trimmed(), db = o.databaseName.trimmed();
    if (conn == QStringLiteral("kafka")) {
        kv("properties.bootstrap.server", orDef(ep, QStringLiteral("localhost:9092")));
        kv("topic", orDef(tgt, QStringLiteral("sink-events")));
    } else if (conn == QStringLiteral("jdbc")) {
        kv("jdbc.url", orDef(ep, QStringLiteral("jdbc:postgresql://127.0.0.1:5432/app")));
        kv("table.name", orDef(tgt, QStringLiteral("sink_table")));
        if (!usr.isEmpty()) kv("user", usr);
        if (o.includeSecretPlaceholder) w.append(QStringLiteral("password = '<PASSWORD>'"));
    } else if (conn == QStringLiteral("iceberg")) {
        kv("warehouse.path", orDef(ep, QStringLiteral("s3://warehouse/")));
        kv("database.name", orDef(db, QStringLiteral("analytics")));
        kv("table.name", orDef(tgt, QStringLiteral("events")));
        if (o.includeSecretPlaceholder) {
            w.append(QStringLiteral("s3.access.key = '<AWS_ACCESS_KEY_ID>'"));
            w.append(QStringLiteral("s3.secret.key = '<AWS_SECRET_ACCESS_KEY>'"));
        }
    } else if (conn == QStringLiteral("clickhouse")) {
        kv("clickhouse.url", orDef(ep, QStringLiteral("http://127.0.0.1:8123")));
        kv("clickhouse.database", orDef(db, QStringLiteral("default")));
        kv("clickhouse.table", orDef(tgt, QStringLiteral("events")));
        kv("clickhouse.user", orDef(usr, QStringLiteral("default")));
        if (o.includeSecretPlaceholder) w.append(QStringLiteral("clickhouse.password = '<PASSWORD>'"));
    } else if (conn == QStringLiteral("elasticsearch")) {
        kv("index", orDef(tgt, QStringLiteral("events")));
        kv("endpoints", orDef(ep, QStringLiteral("http://127.0.0.1:9200")));
        if (!usr.isEmpty()) kv("username", usr);
        if (o.includeSecretPlaceholder) w.append(QStringLiteral("password = '<PASSWORD>'"));
    } else if (conn == QStringLiteral("starrocks")) {
        kv("starrocks.host", orDef(ep, QStringLiteral("127.0.0.1")));
        w.append(QStringLiteral("starrocks.mysqlport = '9030'"));
        w.append(QStringLiteral("starrocks.httpport = '8030'"));
        kv("starrocks.database", orDef(db, QStringLiteral("analytics")));
        kv("starrocks.table", orDef(tgt, QStringLiteral("events")));
        kv("starrocks.user", orDef(usr, QStringLiteral("root")));
        if (o.includeSecretPlaceholder) w.append(QStringLiteral("starrocks.password = '<PASSWORD>'"));
    }
    appendExtraWithLines(w, o.extraWithOptions);

    QString srcClause;
    if (!o.selectSql.trimmed().isEmpty()) {
        if (hasControlChars(o.selectSql, true) || o.selectSql.contains(QLatin1Char(';')))
            rwFail(trText(QStringLiteral("自定义 SELECT 语句包含非法字符或分号")));
        srcClause = QStringLiteral("AS %1").arg(o.selectSql.trimmed());
    } else {
        srcClause = QStringLiteral("FROM %1").arg(validateObjectRef(o.fromObject, trText(QStringLiteral("来源对象"))));
    }
    return QStringLiteral("CREATE SINK %1%2\n%3\nWITH (\n    %4\n);")
        .arg(o.ifNotExists ? QStringLiteral("IF NOT EXISTS ") : QString{}, qualified, srcClause, w.join(QStringLiteral(",\n    ")));
}

QString risingWaveDbaBuildCreateMvSql(const RisingWaveMvOptions &o) {
    const QString qualified = risingWaveDbaQualifyName(o.schema, o.name);
    const QString srcRef = validateObjectRef(o.sourceObject, trText(QStringLiteral("来源对象")));
    const QString aggs = orDef(o.aggregations.trimmed(), QStringLiteral("COUNT(*) AS event_cnt"));
    if (hasControlChars(aggs, true) || aggs.contains(QLatin1Char(';')))
        rwFail(trText(QStringLiteral("聚合表达式包含非法字符或分号")));
    QStringList sel, grp;
    QString from = srcRef;
    if (o.windowKind == RisingWaveWindowKind::Tumble || o.windowKind == RisingWaveWindowKind::Hop) {
        const QString tc = risingWaveDbaQuoteIdent(orDef(o.timeColumn.trimmed(), QStringLiteral("event_time")));
        const QString ws = validateIntervalText(orDef(o.windowSize.trimmed(), QStringLiteral("1 minute")), trText(QStringLiteral("窗口大小")));
        sel << QStringLiteral("window_start") << QStringLiteral("window_end");
        grp << QStringLiteral("window_start") << QStringLiteral("window_end");
        if (o.windowKind == RisingWaveWindowKind::Tumble) {
            from = QStringLiteral("TUMBLE(%1, %2, INTERVAL %3)").arg(srcRef, tc, risingWaveDbaQuoteLiteral(ws));
        } else {
            const QString sl = validateIntervalText(orDef(o.slideInterval.trimmed(), QStringLiteral("10 seconds")), trText(QStringLiteral("滑动步长")));
            from = QStringLiteral("HOP(%1, %2, INTERVAL %3, INTERVAL %4)").arg(srcRef, tc, risingWaveDbaQuoteLiteral(sl), risingWaveDbaQuoteLiteral(ws));
        }
    }
    if (!o.groupByColumns.trimmed().isEmpty()) {
        const QStringList extra = validateColumnList(o.groupByColumns, QStringLiteral("GROUP BY"));
        for (int i = 0; i < int(extra.size()); ++i) { sel.append(extra.at(i)); grp.append(extra.at(i)); }
    }
    sel.append(aggs);
    QString sql = QStringLiteral("CREATE MATERIALIZED VIEW %1%2 AS\nSELECT\n    %3\nFROM %4")
        .arg(o.ifNotExists ? QStringLiteral("IF NOT EXISTS ") : QString{}, qualified, sel.join(QStringLiteral(",\n    ")), from);
    if (!o.whereClause.trimmed().isEmpty()) {
        if (hasControlChars(o.whereClause, true) || o.whereClause.contains(QLatin1Char(';')))
            rwFail(trText(QStringLiteral("WHERE 条件包含非法字符或分号")));
        sql.append(QStringLiteral("\nWHERE %1").arg(o.whereClause.trimmed()));
    }
    if (!grp.isEmpty()) sql.append(QStringLiteral("\nGROUP BY %1").arg(grp.join(QStringLiteral(", "))));
    return sql + QLatin1Char(';');
}

// 4. DBA: DDL/Backfill Jobs
QString risingWaveDbaBuildShowJobsSql() { return QStringLiteral("SHOW JOBS;"); }
QString risingWaveDbaBuildDdlProgressQuery() {
    return QStringLiteral("SELECT ddl_id::text AS ddl_id, ddl_statement, progress, COALESCE(initialized_at::text, '') AS initialized_at "
                          "FROM rw_catalog.rw_ddl_progress ORDER BY ddl_id LIMIT 200;");
}
QString risingWaveDbaBuildCancelJobsSql(qint64 jobId) {
    if (jobId <= 0) rwFail(trText(QStringLiteral("作业 ID 必须为正整数")));
    return QStringLiteral("CANCEL JOBS %1;").arg(jobId);
}
QVector<RisingWaveDdlJobEntry> risingWaveDbaParseDdlJobs(const QueryResult &res) {
    QVector<RisingWaveDdlJobEntry> out;
    const int cId = colOr(res, QStringList{QStringLiteral("ddl_id"), QStringLiteral("id")}, 0);
    const int cSt = colOr(res, QStringList{QStringLiteral("ddl_statement"), QStringLiteral("statement")}, 1);
    const int cPr = colOr(res, QStringList{QStringLiteral("progress")}, 2);
    const int cIn = colIdx(res, QStringList{QStringLiteral("initialized_at")});
    for (int r = 0; r < int(res.rows.size()); ++r) {
        RisingWaveDdlJobEntry e;
        e.ddlId = cI64(res, r, cId); e.ddlStatement = cStr(res, r, cSt);
        e.progress = cStr(res, r, cPr); e.initializedAt = cStr(res, r, cIn);
        e.isCancelled = e.progress.toLower().contains(QStringLiteral("cancel"));
        out.append(e);
    }
    return out;
}

// 5. DBA: Fragments & Actors + Parallelism
QString risingWaveDbaBuildFragmentsQuery(const QString &relationFilter) {
    const QString f = relationFilter.trimmed();
    const QString w = f.isEmpty() ? QString{}
        : QStringLiteral(" WHERE r.name ILIKE %1").arg(risingWaveDbaQuoteLiteral(QLatin1Char('%') + f + QLatin1Char('%')));
    return QStringLiteral(
        "SELECT f.fragment_id::text AS fragment_id, f.table_id::text AS table_id, "
        "COALESCE(s.name || '.' || r.name, f.table_id::text) AS relation_name, "
        "f.distribution_type, COALESCE(f.state_table_ids::text, '') AS state_table_ids, "
        "COALESCE(f.parallelism, 0) AS parallelism, COALESCE(a.actor_cnt, 0) AS actor_count, COALESCE(f.flags::text, '') AS flags "
        "FROM rw_catalog.rw_fragments f LEFT JOIN rw_catalog.rw_relations r ON r.id = f.table_id "
        "LEFT JOIN rw_catalog.rw_schemas s ON s.id = r.schema_id "
        "LEFT JOIN (SELECT fragment_id, COUNT(*) AS actor_cnt FROM rw_catalog.rw_actors GROUP BY fragment_id) a "
        "ON a.fragment_id = f.fragment_id%1 ORDER BY f.table_id, f.fragment_id LIMIT 500;").arg(w);
}

QString risingWaveDbaBuildActorsQuery(qint64 fragmentId, int limit) {
    const QString w = fragmentId > 0 ? QStringLiteral(" WHERE fragment_id = %1").arg(fragmentId) : QString{};
    return QStringLiteral("SELECT actor_id::text AS actor_id, fragment_id::text AS fragment_id, worker_id::text AS worker_id, "
                          "state, COALESCE(vnode_bitmap::text, '') AS vnode_bitmap FROM rw_catalog.rw_actors%1 "
                          "ORDER BY fragment_id, actor_id LIMIT %2;").arg(w).arg(int(clampInt64(limit, 1, 1000)));
}

QString risingWaveDbaBuildSetParallelismSql(const QString &objectKind, const QString &schema,
                                             const QString &objectName, const QString &mode, int fixedValue) {
    return QStringLiteral("ALTER %1 %2 SET PARALLELISM = %3;")
        .arg(validateObjectKind(objectKind), risingWaveDbaQualifyName(schema, objectName), risingWaveDbaValidateParallelism(mode, fixedValue));
}

QVector<RisingWaveFragmentEntry> risingWaveDbaParseFragments(const QueryResult &res) {
    QVector<RisingWaveFragmentEntry> out;
    const int cF = colOr(res, QStringList{QStringLiteral("fragment_id")}, 0), cT = colOr(res, QStringList{QStringLiteral("table_id")}, 1);
    const int cR = colOr(res, QStringList{QStringLiteral("relation_name")}, 2), cD = colOr(res, QStringList{QStringLiteral("distribution_type")}, 3);
    const int cS = colOr(res, QStringList{QStringLiteral("state_table_ids")}, 4), cP = colOr(res, QStringList{QStringLiteral("parallelism")}, 5);
    const int cA = colOr(res, QStringList{QStringLiteral("actor_count")}, 6), cFl = colOr(res, QStringList{QStringLiteral("flags")}, 7);
    for (int r = 0; r < int(res.rows.size()); ++r) {
        out.append(RisingWaveFragmentEntry{cI64(res, r, cF), cI64(res, r, cT), cStr(res, r, cR), cStr(res, r, cD),
                                           cStr(res, r, cS), int(cI64(res, r, cP)), int(cI64(res, r, cA)), cStr(res, r, cFl)});
    }
    return out;
}

QVector<RisingWaveActorEntry> risingWaveDbaParseActors(const QueryResult &res) {
    QVector<RisingWaveActorEntry> out;
    const int cA = colOr(res, QStringList{QStringLiteral("actor_id")}, 0), cF = colOr(res, QStringList{QStringLiteral("fragment_id")}, 1);
    const int cW = colOr(res, QStringList{QStringLiteral("worker_id")}, 2), cS = colOr(res, QStringList{QStringLiteral("state")}, 3);
    const int cV = colOr(res, QStringList{QStringLiteral("vnode_bitmap")}, 4);
    for (int r = 0; r < int(res.rows.size()); ++r)
        out.append(RisingWaveActorEntry{cI64(res, r, cA), cI64(res, r, cF), cI64(res, r, cW), cStr(res, r, cS), cStr(res, r, cV)});
    return out;
}

// 6. DBA: Workers, Internal Tables, Parameters & Sessions
QString risingWaveDbaBuildWorkerNodesQuery() {
    return QStringLiteral("SELECT id::text AS id, host, port, type, state, COALESCE(parallelism, 0) AS parallelism, "
                          "is_streaming, is_serving, is_unschedulable FROM rw_catalog.rw_worker_nodes ORDER BY type, id LIMIT 200;");
}

QString risingWaveDbaBuildInternalTablesQuery(const QString &nameFilter) {
    const QString f = nameFilter.trimmed();
    const QString w = f.isEmpty() ? QString{}
        : QStringLiteral(" WHERE t.name ILIKE %1").arg(risingWaveDbaQuoteLiteral(QLatin1Char('%') + f + QLatin1Char('%')));
    return QStringLiteral("SELECT t.id::text AS id, COALESCE(s.name, '') AS schema_name, t.name, "
                          "COALESCE(t.job_id::text, '0') AS job_id, COALESCE(r.name, '') AS job_name, "
                          "COALESCE(t.distribution_key::text, '') AS distribution_key, COALESCE(t.pk_indices::text, '') AS pk_indices "
                          "FROM rw_catalog.rw_internal_tables t LEFT JOIN rw_catalog.rw_schemas s ON s.id = t.schema_id "
                          "LEFT JOIN rw_catalog.rw_relations r ON r.id = t.job_id%1 ORDER BY t.id LIMIT 500;").arg(w);
}

QString risingWaveDbaBuildShowParametersSql() { return QStringLiteral("SHOW PARAMETERS;"); }
QString risingWaveDbaBuildFlushSql() { return QStringLiteral("FLUSH;"); }
QString risingWaveDbaBuildRecoverSql() { return QStringLiteral("RECOVER;"); }

QString risingWaveDbaBuildAlterSystemSetSql(const QString &key, const QString &value) {
    const QString k = key.trimmed(), v = value.trimmed();
    static const QRegularExpression keyRe(QStringLiteral("\\A[a-z][a-z0-9_]{0,80}\\z"));
    static const QRegularExpression numRe(QStringLiteral("\\A-?[0-9]+(?:\\.[0-9]+)?\\z"));
    if (!keyRe.match(k).hasMatch()) rwFail(trText(QStringLiteral("系统参数名不合法：%1")).arg(key));
    if (v.isEmpty() || hasControlChars(v)) rwFail(trText(QStringLiteral("系统参数值不能为空或含控制字符")));
    const QString vl = v.toLower();
    const QString formatted = (numRe.match(v).hasMatch() || vl == QStringLiteral("true") || vl == QStringLiteral("false"))
        ? v : risingWaveDbaQuoteLiteral(v);
    return QStringLiteral("ALTER SYSTEM SET %1 = %2;").arg(k, formatted);
}

QString risingWaveDbaBuildSessionsQuery(bool activeOnly, int limit) {
    const QString w = activeOnly ? QStringLiteral(" WHERE state = 'active'") : QString{};
    return QStringLiteral("SELECT pid::text AS pid, COALESCE(usename, '') AS usename, COALESCE(datname, '') AS datname, "
                          "COALESCE(client_addr::text, '') AS client_addr, COALESCE(state, '') AS state, "
                          "COALESCE(wait_event, '') AS wait_event, COALESCE(LEFT(query, 512), '') AS query "
                          "FROM pg_stat_activity%1 ORDER BY pid LIMIT %2;").arg(w).arg(int(clampInt64(limit, 1, 500)));
}

QVector<RisingWaveWorkerNodeEntry> risingWaveDbaParseWorkerNodes(const QueryResult &res) {
    QVector<RisingWaveWorkerNodeEntry> out;
    const int cId = colOr(res, QStringList{QStringLiteral("id")}, 0), cHo = colOr(res, QStringList{QStringLiteral("host")}, 1);
    const int cPo = colOr(res, QStringList{QStringLiteral("port")}, 2), cTy = colOr(res, QStringList{QStringLiteral("type")}, 3);
    const int cSt = colOr(res, QStringList{QStringLiteral("state")}, 4), cPa = colOr(res, QStringList{QStringLiteral("parallelism")}, 5);
    const int cSm = colIdx(res, QStringList{QStringLiteral("is_streaming")}), cSv = colIdx(res, QStringList{QStringLiteral("is_serving")});
    const int cUn = colIdx(res, QStringList{QStringLiteral("is_unschedulable")});
    for (int r = 0; r < int(res.rows.size()); ++r)
        out.append(RisingWaveWorkerNodeEntry{cI64(res, r, cId), cStr(res, r, cHo), int(cI64(res, r, cPo)), cStr(res, r, cTy),
                                             cStr(res, r, cSt), int(cI64(res, r, cPa)), cBool(res, r, cSm), cBool(res, r, cSv), cBool(res, r, cUn)});
    return out;
}

QVector<RisingWaveInternalTableEntry> risingWaveDbaParseInternalTables(const QueryResult &res) {
    QVector<RisingWaveInternalTableEntry> out;
    const int cId = colOr(res, QStringList{QStringLiteral("id")}, 0), cSc = colOr(res, QStringList{QStringLiteral("schema_name"), QStringLiteral("schema")}, 1);
    const int cNm = colOr(res, QStringList{QStringLiteral("name")}, 2), cJi = colOr(res, QStringList{QStringLiteral("job_id")}, 3);
    const int cJn = colOr(res, QStringList{QStringLiteral("job_name")}, 4), cDk = colIdx(res, QStringList{QStringLiteral("distribution_key")});
    const int cPk = colIdx(res, QStringList{QStringLiteral("pk_indices")});
    for (int r = 0; r < int(res.rows.size()); ++r)
        out.append(RisingWaveInternalTableEntry{cI64(res, r, cId), cStr(res, r, cSc), cStr(res, r, cNm), cI64(res, r, cJi),
                                                cStr(res, r, cJn), cStr(res, r, cDk), cStr(res, r, cPk)});
    return out;
}

QVector<RisingWaveParameterEntry> risingWaveDbaParseParameters(const QueryResult &res) {
    QVector<RisingWaveParameterEntry> out;
    const int cNm = colOr(res, QStringList{QStringLiteral("Name"), QStringLiteral("name")}, 0);
    const int cVa = colOr(res, QStringList{QStringLiteral("Value"), QStringLiteral("value")}, 1);
    const int cMu = colOr(res, QStringList{QStringLiteral("Mutable"), QStringLiteral("mutable")}, 2);
    for (int r = 0; r < int(res.rows.size()); ++r) {
        const QString name = cStr(res, r, cNm);
        if (!name.isEmpty()) out.append(RisingWaveParameterEntry{name, cStr(res, r, cVa), cBool(res, r, cMu)});
    }
    return out;
}

QVector<RisingWaveSessionEntry> risingWaveDbaParseSessions(const QueryResult &res) {
    QVector<RisingWaveSessionEntry> out;
    const int cPi = colOr(res, QStringList{QStringLiteral("pid")}, 0), cUs = colOr(res, QStringList{QStringLiteral("usename"), QStringLiteral("user")}, 1);
    const int cDb = colOr(res, QStringList{QStringLiteral("datname"), QStringLiteral("database")}, 2), cCl = colOr(res, QStringList{QStringLiteral("client_addr")}, 3);
    const int cSt = colOr(res, QStringList{QStringLiteral("state")}, 4), cWa = colOr(res, QStringList{QStringLiteral("wait_event")}, 5);
    const int cQu = colOr(res, QStringList{QStringLiteral("query")}, 6);
    for (int r = 0; r < int(res.rows.size()); ++r)
        out.append(RisingWaveSessionEntry{cI64(res, r, cPi), cStr(res, r, cUs), cStr(res, r, cDb), cStr(res, r, cCl),
                                          cStr(res, r, cSt), cStr(res, r, cWa), cStr(res, r, cQu)});
    return out;
}

// 7. Materialize Catalog & Introspection
QString materializeDbaBuildClustersQuery() {
    return QStringLiteral("SELECT id::text AS id, name, COALESCE(managed::text, 'false') AS managed, "
                          "COALESCE(owner_id::text, '') AS owner FROM mz_catalog.mz_clusters ORDER BY name LIMIT 200;");
}
QString materializeDbaBuildClusterReplicasQuery() {
    return QStringLiteral("SELECT c.name AS cluster_name, r.name AS replica_name, COALESCE(r.size, '') AS size, "
                          "COALESCE(s.status, 'unknown') AS state FROM mz_catalog.mz_cluster_replicas r "
                          "JOIN mz_catalog.mz_clusters c ON c.id = r.cluster_id "
                          "LEFT JOIN mz_introspection.mz_cluster_replica_statuses s ON s.replica_id = r.id "
                          "ORDER BY c.name, r.name LIMIT 500;");
}
QString materializeDbaBuildSourcesQuery() {
    return QStringLiteral("SELECT o.id::text AS id, s.name AS schema_name, o.name, 'source' AS relation_type, "
                          "COALESCE(o.owner_id::text, '') AS owner, COALESCE(o.type, '') AS connector, '' AS format, "
                          "COALESCE(o.create_sql, '') AS definition FROM mz_catalog.mz_sources o "
                          "JOIN mz_catalog.mz_schemas s ON s.id = o.schema_id ORDER BY s.name, o.name LIMIT 500;");
}
QString materializeDbaBuildSinksQuery() {
    return QStringLiteral("SELECT o.id::text AS id, s.name AS schema_name, o.name, 'sink' AS relation_type, "
                          "COALESCE(o.owner_id::text, '') AS owner, COALESCE(o.type, '') AS connector, '' AS format, "
                          "COALESCE(o.create_sql, '') AS definition FROM mz_catalog.mz_sinks o "
                          "JOIN mz_catalog.mz_schemas s ON s.id = o.schema_id ORDER BY s.name, o.name LIMIT 500;");
}
QString materializeDbaBuildMaterializedViewsQuery() {
    return QStringLiteral("SELECT o.id::text AS id, s.name AS schema_name, o.name, 'materialized view' AS relation_type, "
                          "COALESCE(o.owner_id::text, '') AS owner, '' AS connector, '' AS format, "
                          "COALESCE(o.create_sql, '') AS definition FROM mz_catalog.mz_materialized_views o "
                          "JOIN mz_catalog.mz_schemas s ON s.id = o.schema_id ORDER BY s.name, o.name LIMIT 500;");
}
QString materializeDbaBuildSourceStatusesQuery() {
    return QStringLiteral("SELECT source_id::text AS source_id, name, COALESCE(type, '') AS type, "
                          "COALESCE(status, '') AS status, COALESCE(error, '') AS error "
                          "FROM mz_introspection.mz_source_statuses ORDER BY name LIMIT 500;");
}

QVector<MaterializeClusterEntry> materializeDbaParseClusters(const QueryResult &res) {
    QVector<MaterializeClusterEntry> out;
    const int cId = colOr(res, QStringList{QStringLiteral("id")}, 0), cNm = colOr(res, QStringList{QStringLiteral("name")}, 1);
    const int cMg = colOr(res, QStringList{QStringLiteral("managed")}, 2), cOw = colOr(res, QStringList{QStringLiteral("owner")}, 3);
    for (int r = 0; r < int(res.rows.size()); ++r) {
        const QString name = cStr(res, r, cNm);
        if (!name.isEmpty()) out.append(MaterializeClusterEntry{cStr(res, r, cId), name, cStr(res, r, cMg), cStr(res, r, cOw)});
    }
    return out;
}

QVector<MaterializeReplicaEntry> materializeDbaParseClusterReplicas(const QueryResult &res) {
    QVector<MaterializeReplicaEntry> out;
    const int cCl = colOr(res, QStringList{QStringLiteral("cluster_name")}, 0), cNm = colOr(res, QStringList{QStringLiteral("replica_name"), QStringLiteral("name")}, 1);
    const int cSz = colOr(res, QStringList{QStringLiteral("size")}, 2), cSt = colOr(res, QStringList{QStringLiteral("state"), QStringLiteral("status")}, 3);
    for (int r = 0; r < int(res.rows.size()); ++r) {
        const QString rn = cStr(res, r, cNm);
        if (!rn.isEmpty()) out.append(MaterializeReplicaEntry{cStr(res, r, cCl), rn, cStr(res, r, cSz), cStr(res, r, cSt), rn.startsWith(QStringLiteral("mz_"))});
    }
    return out;
}

QVector<MaterializeSourceStatusEntry> materializeDbaParseSourceStatuses(const QueryResult &res) {
    QVector<MaterializeSourceStatusEntry> out;
    const int cId = colOr(res, QStringList{QStringLiteral("source_id")}, 0), cNm = colOr(res, QStringList{QStringLiteral("name")}, 1);
    const int cTy = colOr(res, QStringList{QStringLiteral("type")}, 2), cSt = colOr(res, QStringList{QStringLiteral("status")}, 3);
    const int cEr = colOr(res, QStringList{QStringLiteral("error")}, 4);
    for (int r = 0; r < int(res.rows.size()); ++r) {
        const QString name = cStr(res, r, cNm);
        if (!name.isEmpty()) out.append(MaterializeSourceStatusEntry{cStr(res, r, cId), name, cStr(res, r, cTy), cStr(res, r, cSt), cStr(res, r, cEr)});
    }
    return out;
}

// 8. Bounded Live Query Execution
QueryResult risingWaveDbaExecuteQuery(const ConnectionProfile &profile, const QString &sql,
                                      const Cancellation &cancel, QueryLimits limits) {
    if (cancel && cancel->load()) { QueryResult c; c.cancelled = true; return c; }
    try {
        QueryLimits bounded = limits;
        bounded.maxRows = int(clampInt64(limits.maxRows, 1, 2000));
        bounded.maxBytes = clampInt64(limits.maxBytes, 1024, 16 * 1024 * 1024);
        bounded.maxCellBytes = int(clampInt64(limits.maxCellBytes, 256, 256 * 1024));
        auto db = connectDatabase(profile);
        if (!db) { QueryResult err; err.error = trText(QStringLiteral("无法创建 RisingWave / Materialize 数据库会话")); return err; }
        return db->execute(sql, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err; err.error = QString::fromUtf8(e.what()); return err;
    } catch (...) {
        QueryResult err; err.error = trText(QStringLiteral("执行 RisingWave / Materialize SQL 时发生未知错误")); return err;
    }
}

} // namespace quesail
