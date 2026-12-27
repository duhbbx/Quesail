// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/nosql_specialized_ops.hpp"

#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QTimeZone>

#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

QString compactJson(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

QJsonArray doublesToJsonArray(const QVector<double> &vec) {
    QJsonArray arr;
    for (double v : vec)
        arr.append(v);
    return arr;
}

QString qdrantDistanceName(VectorMetric metric) {
    switch (metric) {
    case VectorMetric::Cosine: return QStringLiteral("Cosine");
    case VectorMetric::Dot: return QStringLiteral("Dot");
    case VectorMetric::L2: return QStringLiteral("Euclid");
    }
    return QStringLiteral("Cosine");
}

QString milvusMetricName(VectorMetric metric) {
    switch (metric) {
    case VectorMetric::Cosine: return QStringLiteral("COSINE");
    case VectorMetric::Dot: return QStringLiteral("IP");
    case VectorMetric::L2: return QStringLiteral("L2");
    }
    return QStringLiteral("COSINE");
}

QString weaviateDistanceName(VectorMetric metric) {
    switch (metric) {
    case VectorMetric::Cosine: return QStringLiteral("cosine");
    case VectorMetric::Dot: return QStringLiteral("dot");
    case VectorMetric::L2: return QStringLiteral("l2-squared");
    }
    return QStringLiteral("cosine");
}

QString chromaSpaceName(VectorMetric metric) {
    switch (metric) {
    case VectorMetric::Cosine: return QStringLiteral("cosine");
    case VectorMetric::Dot: return QStringLiteral("ip");
    case VectorMetric::L2: return QStringLiteral("l2");
    }
    return QStringLiteral("cosine");
}

QString escapeDoubleQuoted(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    out.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return out;
}

QString escapeSingleQuoted(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return out;
}

QString jsonValueToString(const QJsonValue &val) {
    if (val.isString())
        return val.toString();
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (std::isfinite(d) && std::abs(d - std::round(d)) < 1e-9 && std::abs(d) < 1e15)
            return QString::number(static_cast<qlonglong>(std::llround(d)));
        return QString::number(d);
    }
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    return QString();
}

qint64 parseEpochMs(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return 0;

    bool okInt = false;
    const qlonglong num = trimmed.toLongLong(&okInt);
    if (okInt) {
        if (num > 1000000000000000LL) // nanoseconds -> ms
            return num / 1000000LL;
        if (num > 1000000000000LL) // already ms
            return num;
        if (num > 1000000000LL) // seconds -> ms
            return num * 1000LL;
        return num;
    }

    QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (!dt.isValid())
        dt = QDateTime::fromString(trimmed, Qt::ISODate);
    if (!dt.isValid())
        dt = QDateTime::fromString(trimmed, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (!dt.isValid())
        dt = QDateTime::fromString(trimmed, QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    if (dt.isValid()) {
        if (dt.timeSpec() == Qt::LocalTime) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
            dt.setTimeZone(QTimeZone::utc());
#else
            dt.setTimeSpec(Qt::UTC);
#endif
        }
        return dt.toMSecsSinceEpoch();
    }
    return 0;
}

QString sanitizeSqlIdent(const QString &raw, const QString &fallback) {
    QString s = raw.trimmed();
    if (s.isEmpty())
        return fallback;
    s.remove(QLatin1Char(';'));
    return s;
}

QStringList cleanStringList(const QStringList &items) {
    QStringList out;
    for (const QString &item : items) {
        const QString t = item.trimmed();
        if (!t.isEmpty() && !out.contains(t))
            out.append(t);
    }
    return out;
}

QJsonObject parseOptionalJsonObject(const QString &text, bool *ok = nullptr, QString *error = nullptr) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        if (ok) *ok = true;
        return QJsonObject();
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (ok) *ok = false;
        if (error) *error = trText(QStringLiteral("JSON 对象解析失败：%1")).arg(err.errorString());
        return QJsonObject();
    }
    if (ok) *ok = true;
    return doc.object();
}

QString buildDynamoValueJson(const QString &raw) {
    const QString trimmed = raw.trimmed();
    bool isNum = false;
    trimmed.toDouble(&isNum);
    if (isNum && !trimmed.isEmpty())
        return QStringLiteral("{\"N\":\"%1\"}").arg(trimmed);
    return QStringLiteral("{\"S\":\"%1\"}").arg(escapeDoubleQuoted(trimmed));
}

QJsonObject buildDynamoAttrValue(const QString &raw) {
    const QString trimmed = raw.trimmed();
    bool isNum = false;
    trimmed.toDouble(&isNum);
    if (isNum && !trimmed.isEmpty()) {
        return QJsonObject{{QStringLiteral("N"), trimmed}};
    }
    return QJsonObject{{QStringLiteral("S"), trimmed}};
}

} // namespace

// ---------------------------------------------------------------------------
// Vector DB helpers
// ---------------------------------------------------------------------------

bool isVectorDatabaseKind(DatabaseKind kind) {
    return kind == DatabaseKind::Qdrant ||
           kind == DatabaseKind::Milvus ||
           kind == DatabaseKind::Weaviate ||
           kind == DatabaseKind::ChromaDb;
}

QString vectorMetricKey(VectorMetric metric) {
    switch (metric) {
    case VectorMetric::Cosine: return QStringLiteral("cosine");
    case VectorMetric::Dot: return QStringLiteral("dot");
    case VectorMetric::L2: return QStringLiteral("l2");
    }
    return QStringLiteral("cosine");
}

QVector<double> parseVectorVectorText(const QString &csvOrJson, QString *error) {
    if (error)
        error->clear();

    QVector<double> result;
    const QString trimmed = csvOrJson.trimmed();
    if (trimmed.isEmpty())
        return result;

    if (trimmed.startsWith(QLatin1Char('['))) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isArray()) {
            if (error)
                *error = trText(QStringLiteral("向量 JSON 数组解析失败：%1")).arg(err.errorString());
            return QVector<double>();
        }
        const QJsonArray arr = doc.array();
        result.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonValue v = arr.at(i);
            if (!v.isDouble()) {
                if (error)
                    *error = trText(QStringLiteral("向量第 %1 个元素不是有效数字")).arg(i + 1);
                return QVector<double>();
            }
            const double d = v.toDouble();
            if (!std::isfinite(d)) {
                if (error)
                    *error = trText(QStringLiteral("向量第 %1 个元素不是有限数值")).arg(i + 1);
                return QVector<double>();
            }
            result.append(d);
        }
        return result;
    }

    static const QRegularExpression kSep(QStringLiteral("[,;\\s]+"));
    const QStringList parts = trimmed.split(kSep, Qt::SkipEmptyParts);
    result.reserve(int(parts.size()));
    for (int i = 0; i < int(parts.size()); ++i) {
        bool ok = false;
        const double d = parts.at(i).toDouble(&ok);
        if (!ok || !std::isfinite(d)) {
            if (error)
                *error = trText(QStringLiteral("无法解析第 %1 个向量分量：%2")).arg(i + 1).arg(parts.at(i));
            return QVector<double>();
        }
        result.append(d);
    }
    return result;
}

QString buildVectorSearchCommand(DatabaseKind kind, const VectorSearchRequest &req) {
    const QString collection = req.collection.trimmed().isEmpty()
        ? QStringLiteral("documents")
        : req.collection.trimmed();
    const int topK = qBound(1, req.topK, 10000);
    bool filterOk = false;
    const QJsonObject filterObj = parseOptionalJsonObject(req.payloadFilterJson, &filterOk);
    const QJsonArray vecArr = doublesToJsonArray(req.queryVector);

    if (kind == DatabaseKind::Qdrant) {
        QJsonObject body;
        body.insert(QStringLiteral("vector"), vecArr);
        body.insert(QStringLiteral("limit"), topK);
        body.insert(QStringLiteral("with_payload"), true);
        body.insert(QStringLiteral("with_vector"), false);
        if (!req.vectorField.trimmed().isEmpty()) {
            QJsonObject named;
            named.insert(QStringLiteral("name"), req.vectorField.trimmed());
            named.insert(QStringLiteral("vector"), vecArr);
            body.insert(QStringLiteral("vector"), named);
        }
        if (filterOk && !filterObj.isEmpty())
            body.insert(QStringLiteral("filter"), filterObj);
        QJsonObject cmd;
        cmd.insert(QStringLiteral("operation"), QStringLiteral("searchPoints"));
        cmd.insert(QStringLiteral("collection"), collection);
        cmd.insert(QStringLiteral("method"), QStringLiteral("POST"));
        cmd.insert(QStringLiteral("path"), QStringLiteral("/collections/%1/points/search").arg(collection));
        cmd.insert(QStringLiteral("metric"), qdrantDistanceName(req.metric));
        cmd.insert(QStringLiteral("body"), body);
        return compactJson(cmd);
    }

    if (kind == DatabaseKind::Milvus) {
        QJsonObject params;
        params.insert(QStringLiteral("metric_type"), milvusMetricName(req.metric));
        params.insert(QStringLiteral("params"), QJsonObject{{QStringLiteral("ef"), qMax(64, topK * 4)}});
        QJsonObject body;
        body.insert(QStringLiteral("collectionName"), collection);
        if (!req.databaseName.trimmed().isEmpty())
            body.insert(QStringLiteral("dbName"), req.databaseName.trimmed());
        body.insert(QStringLiteral("data"), QJsonArray{vecArr});
        body.insert(QStringLiteral("limit"), topK);
        body.insert(QStringLiteral("outputFields"), QJsonArray{QStringLiteral("*")});
        body.insert(QStringLiteral("annsField"),
                    req.vectorField.trimmed().isEmpty() ? QStringLiteral("vector") : req.vectorField.trimmed());
        body.insert(QStringLiteral("searchParams"), params);
        if (!req.payloadFilterJson.trimmed().isEmpty())
            body.insert(QStringLiteral("filter"), req.payloadFilterJson.trimmed());
        QJsonObject cmd;
        cmd.insert(QStringLiteral("operation"), QStringLiteral("search"));
        cmd.insert(QStringLiteral("collection"), collection);
        cmd.insert(QStringLiteral("method"), QStringLiteral("POST"));
        cmd.insert(QStringLiteral("path"), QStringLiteral("/v2/vectordb/entities/search"));
        cmd.insert(QStringLiteral("body"), body);
        return compactJson(cmd);
    }

    if (kind == DatabaseKind::Weaviate) {
        QString nearClause;
        if (!req.queryVector.isEmpty()) {
            QStringList numStrs;
            numStrs.reserve(int(req.queryVector.size()));
            for (double v : req.queryVector)
                numStrs.append(QString::number(v));
            nearClause = QStringLiteral("nearVector: { vector: [%1] }").arg(numStrs.join(QStringLiteral(", ")));
        } else {
            nearClause = QStringLiteral("nearText: { concepts: [\"%1\"] }").arg(escapeDoubleQuoted(req.queryText.trimmed()));
        }
        const QString graphql = QStringLiteral("{ Get { %1(%2, limit: %3) { _additional { id distance certainty vector } } } }")
                                    .arg(collection, nearClause)
                                    .arg(topK);
        QJsonObject body;
        body.insert(QStringLiteral("query"), graphql);
        if (filterOk && !filterObj.isEmpty())
            body.insert(QStringLiteral("where"), filterObj);
        QJsonObject cmd;
        cmd.insert(QStringLiteral("operation"), QStringLiteral("graphql"));
        cmd.insert(QStringLiteral("collection"), collection);
        cmd.insert(QStringLiteral("method"), QStringLiteral("POST"));
        cmd.insert(QStringLiteral("path"), QStringLiteral("/v1/graphql"));
        cmd.insert(QStringLiteral("distance"), weaviateDistanceName(req.metric));
        cmd.insert(QStringLiteral("body"), body);
        return compactJson(cmd);
    }

    // ChromaDB
    QJsonObject body;
    if (!req.queryVector.isEmpty())
        body.insert(QStringLiteral("query_embeddings"), QJsonArray{vecArr});
    else if (!req.queryText.trimmed().isEmpty())
        body.insert(QStringLiteral("query_texts"), QJsonArray{req.queryText.trimmed()});
    else
        body.insert(QStringLiteral("query_embeddings"), QJsonArray{vecArr});
    body.insert(QStringLiteral("n_results"), topK);
    body.insert(QStringLiteral("include"),
                QJsonArray{QStringLiteral("metadatas"), QStringLiteral("documents"), QStringLiteral("distances")});
    if (filterOk && !filterObj.isEmpty())
        body.insert(QStringLiteral("where"), filterObj);

    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("query"));
    cmd.insert(QStringLiteral("collection"), collection);
    cmd.insert(QStringLiteral("method"), QStringLiteral("POST"));
    cmd.insert(QStringLiteral("path"), QStringLiteral("/api/v2/collections/%1/query").arg(collection));
    cmd.insert(QStringLiteral("space"), chromaSpaceName(req.metric));
    cmd.insert(QStringLiteral("body"), body);
    return compactJson(cmd);
}

QVector<VectorSearchHit> parseVectorSearchHits(DatabaseKind kind,
                                               const QByteArray &json,
                                               QString *error) {
    if (error)
        error->clear();

    QVector<VectorSearchHit> hits;
    if (json.trimmed().isEmpty())
        return hits;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = trText(QStringLiteral("检索响应 JSON 解析失败：%1")).arg(err.errorString());
        return hits;
    }

    const QJsonObject root = doc.object();

    if (kind == DatabaseKind::Qdrant) {
        const QJsonArray arr = root.value(QStringLiteral("result")).toArray();
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonObject obj = arr.at(i).toObject();
            VectorSearchHit hit;
            hit.id = jsonValueToString(obj.value(QStringLiteral("id")));
            hit.score = obj.value(QStringLiteral("score")).toDouble(0.0);
            if (obj.value(QStringLiteral("payload")).isObject()) {
                hit.payloadJson = QString::fromUtf8(
                    QJsonDocument(obj.value(QStringLiteral("payload")).toObject()).toJson(QJsonDocument::Indented));
            }
            if (obj.value(QStringLiteral("vector")).isArray())
                hit.vectorDims = int(obj.value(QStringLiteral("vector")).toArray().size());
            hits.append(hit);
        }
        return hits;
    }

    if (kind == DatabaseKind::Milvus) {
        const QJsonArray arr = root.value(QStringLiteral("data")).toArray();
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonObject obj = arr.at(i).toObject();
            VectorSearchHit hit;
            hit.id = jsonValueToString(obj.value(QStringLiteral("id")));
            if (hit.id.isEmpty())
                hit.id = jsonValueToString(obj.value(QStringLiteral("pk")));
            hit.score = obj.value(QStringLiteral("distance")).toDouble(obj.value(QStringLiteral("score")).toDouble(0.0));
            QJsonObject payload = obj;
            payload.remove(QStringLiteral("distance"));
            payload.remove(QStringLiteral("score"));
            if (payload.value(QStringLiteral("vector")).isArray())
                hit.vectorDims = int(payload.value(QStringLiteral("vector")).toArray().size());
            hit.payloadJson = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Indented));
            hits.append(hit);
        }
        return hits;
    }

    if (kind == DatabaseKind::Weaviate) {
        const QJsonObject getObj = root.value(QStringLiteral("data")).toObject().value(QStringLiteral("Get")).toObject();
        for (auto it = getObj.constBegin(); it != getObj.constEnd(); ++it) {
            const QJsonArray items = it.value().toArray();
            for (int i = 0; i < int(items.size()); ++i) {
                const QJsonObject obj = items.at(i).toObject();
                const QJsonObject add = obj.value(QStringLiteral("_additional")).toObject();
                VectorSearchHit hit;
                hit.id = add.value(QStringLiteral("id")).toString();
                if (add.contains(QStringLiteral("certainty")))
                    hit.score = add.value(QStringLiteral("certainty")).toDouble(0.0);
                else if (add.contains(QStringLiteral("score")))
                    hit.score = add.value(QStringLiteral("score")).toDouble(0.0);
                else if (add.contains(QStringLiteral("distance")))
                    hit.score = 1.0 - add.value(QStringLiteral("distance")).toDouble(0.0);
                if (add.value(QStringLiteral("vector")).isArray())
                    hit.vectorDims = int(add.value(QStringLiteral("vector")).toArray().size());
                QJsonObject payload = obj;
                payload.remove(QStringLiteral("_additional"));
                hit.payloadJson = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Indented));
                hits.append(hit);
            }
        }
        return hits;
    }

    // ChromaDB
    const QJsonArray idsOuter = root.value(QStringLiteral("ids")).toArray();
    const QJsonArray distOuter = root.value(QStringLiteral("distances")).toArray();
    const QJsonArray metaOuter = root.value(QStringLiteral("metadatas")).toArray();
    const QJsonArray docsOuter = root.value(QStringLiteral("documents")).toArray();
    const QJsonArray ids = idsOuter.isEmpty() ? QJsonArray() : idsOuter.at(0).toArray();
    const QJsonArray dists = distOuter.isEmpty() ? QJsonArray() : distOuter.at(0).toArray();
    const QJsonArray metas = metaOuter.isEmpty() ? QJsonArray() : metaOuter.at(0).toArray();
    const QJsonArray docs = docsOuter.isEmpty() ? QJsonArray() : docsOuter.at(0).toArray();

    for (int i = 0; i < int(ids.size()); ++i) {
        VectorSearchHit hit;
        hit.id = jsonValueToString(ids.at(i));
        if (i < int(dists.size()))
            hit.score = 1.0 / (1.0 + std::max(0.0, dists.at(i).toDouble(0.0)));
        QJsonObject payload;
        if (i < int(metas.size()) && metas.at(i).isObject())
            payload.insert(QStringLiteral("metadata"), metas.at(i).toObject());
        if (i < int(docs.size()) && !docs.at(i).isNull())
            payload.insert(QStringLiteral("document"), docs.at(i));
        hit.payloadJson = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Indented));
        hits.append(hit);
    }
    return hits;
}

VectorBatchValidation validateVectorPointsJson(const QString &pointsJson) {
    VectorBatchValidation out;
    const QString trimmed = pointsJson.trimmed();
    if (trimmed.isEmpty()) {
        out.error = trText(QStringLiteral("请输入待导入的 JSON 点位数组"));
        return out;
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) {
        out.error = trText(QStringLiteral("点位数据必须是合法 JSON 数组：%1")).arg(err.errorString());
        return out;
    }

    const QJsonArray arr = doc.array();
    if (arr.isEmpty()) {
        out.error = trText(QStringLiteral("点位数组不能为空"));
        return out;
    }

    int firstDims = -1;
    for (int i = 0; i < int(arr.size()); ++i) {
        if (!arr.at(i).isObject()) {
            out.error = trText(QStringLiteral("第 %1 条记录不是 JSON 对象")).arg(i + 1);
            return out;
        }
        const QJsonObject obj = arr.at(i).toObject();
        QJsonArray vec;
        if (obj.value(QStringLiteral("vector")).isArray())
            vec = obj.value(QStringLiteral("vector")).toArray();
        else if (obj.value(QStringLiteral("embedding")).isArray())
            vec = obj.value(QStringLiteral("embedding")).toArray();
        else {
            out.error = trText(QStringLiteral("第 %1 条记录缺少 vector / embedding 数组")).arg(i + 1);
            return out;
        }
        if (vec.isEmpty()) {
            out.error = trText(QStringLiteral("第 %1 条记录的向量数组为空")).arg(i + 1);
            return out;
        }
        for (int j = 0; j < int(vec.size()); ++j) {
            if (!vec.at(j).isDouble()) {
                out.error = trText(QStringLiteral("第 %1 条记录向量第 %2 项不是数字")).arg(i + 1).arg(j + 1);
                return out;
            }
        }
        const int dims = int(vec.size());
        if (firstDims < 0)
            firstDims = dims;
        else if (dims != firstDims)
            out.consistentDims = false;
    }

    out.itemCount = int(arr.size());
    out.vectorDims = std::max(0, firstDims);
    out.valid = out.consistentDims;
    if (!out.consistentDims)
        out.error = trText(QStringLiteral("检测到各记录向量维度不一致（首条为 %1 维）")).arg(firstDims);
    return out;
}

QString buildVectorBatchUpsertCommand(DatabaseKind kind,
                                      const QString &collection,
                                      const QString &pointsJson,
                                      QString *error) {
    if (error)
        error->clear();

    const VectorBatchValidation check = validateVectorPointsJson(pointsJson);
    if (!check.valid) {
        if (error)
            *error = check.error;
        return QString();
    }

    const QString coll = collection.trimmed().isEmpty() ? QStringLiteral("documents") : collection.trimmed();
    const QJsonArray arr = QJsonDocument::fromJson(pointsJson.toUtf8()).array();

    if (kind == DatabaseKind::Qdrant) {
        QJsonObject cmd;
        cmd.insert(QStringLiteral("operation"), QStringLiteral("upsertPoints"));
        cmd.insert(QStringLiteral("collection"), coll);
        cmd.insert(QStringLiteral("method"), QStringLiteral("PUT"));
        cmd.insert(QStringLiteral("path"), QStringLiteral("/collections/%1/points?wait=true").arg(coll));
        cmd.insert(QStringLiteral("body"), QJsonObject{{QStringLiteral("points"), arr}});
        return compactJson(cmd);
    }

    if (kind == DatabaseKind::Milvus) {
        QJsonObject cmd;
        cmd.insert(QStringLiteral("operation"), QStringLiteral("upsert"));
        cmd.insert(QStringLiteral("collection"), coll);
        cmd.insert(QStringLiteral("method"), QStringLiteral("POST"));
        cmd.insert(QStringLiteral("path"), QStringLiteral("/v2/vectordb/entities/upsert"));
        cmd.insert(QStringLiteral("body"),
                   QJsonObject{{QStringLiteral("collectionName"), coll},
                               {QStringLiteral("data"), arr}});
        return compactJson(cmd);
    }

    if (kind == DatabaseKind::Weaviate) {
        QJsonArray objects;
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonObject p = arr.at(i).toObject();
            QJsonObject wObj;
            wObj.insert(QStringLiteral("class"), coll);
            if (p.contains(QStringLiteral("id")))
                wObj.insert(QStringLiteral("id"), jsonValueToString(p.value(QStringLiteral("id"))));
            if (p.value(QStringLiteral("vector")).isArray())
                wObj.insert(QStringLiteral("vector"), p.value(QStringLiteral("vector")).toArray());
            else if (p.value(QStringLiteral("embedding")).isArray())
                wObj.insert(QStringLiteral("vector"), p.value(QStringLiteral("embedding")).toArray());
            if (p.value(QStringLiteral("payload")).isObject())
                wObj.insert(QStringLiteral("properties"), p.value(QStringLiteral("payload")).toObject());
            else if (p.value(QStringLiteral("properties")).isObject())
                wObj.insert(QStringLiteral("properties"), p.value(QStringLiteral("properties")).toObject());
            objects.append(wObj);
        }
        QJsonObject cmd;
        cmd.insert(QStringLiteral("operation"), QStringLiteral("batchObjects"));
        cmd.insert(QStringLiteral("collection"), coll);
        cmd.insert(QStringLiteral("method"), QStringLiteral("POST"));
        cmd.insert(QStringLiteral("path"), QStringLiteral("/v1/batch/objects"));
        cmd.insert(QStringLiteral("body"), QJsonObject{{QStringLiteral("objects"), objects}});
        return compactJson(cmd);
    }

    // ChromaDB
    QJsonArray ids;
    QJsonArray embeddings;
    QJsonArray metadatas;
    QJsonArray documents;
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject p = arr.at(i).toObject();
        const QString id = jsonValueToString(p.value(QStringLiteral("id")));
        ids.append(id.isEmpty() ? QStringLiteral("doc_%1").arg(i + 1) : id);
        if (p.value(QStringLiteral("vector")).isArray())
            embeddings.append(p.value(QStringLiteral("vector")).toArray());
        else
            embeddings.append(p.value(QStringLiteral("embedding")).toArray());
        metadatas.append(p.value(QStringLiteral("payload")).isObject()
                             ? p.value(QStringLiteral("payload")).toObject()
                             : p.value(QStringLiteral("metadata")).toObject());
        documents.append(p.value(QStringLiteral("document")).toString());
    }
    QJsonObject body;
    body.insert(QStringLiteral("ids"), ids);
    body.insert(QStringLiteral("embeddings"), embeddings);
    body.insert(QStringLiteral("metadatas"), metadatas);
    body.insert(QStringLiteral("documents"), documents);
    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("upsert"));
    cmd.insert(QStringLiteral("collection"), coll);
    cmd.insert(QStringLiteral("method"), QStringLiteral("POST"));
    cmd.insert(QStringLiteral("path"), QStringLiteral("/api/v2/collections/%1/upsert").arg(coll));
    cmd.insert(QStringLiteral("body"), body);
    return compactJson(cmd);
}

QString buildVectorCollectionIndexSummary(DatabaseKind kind,
                                          const QString &collection,
                                          VectorMetric metric,
                                          int dims,
                                          int hnswM,
                                          int hnswEfConstruct) {
    const QString coll = collection.trimmed().isEmpty() ? QStringLiteral("documents") : collection.trimmed();
    const int safeDims = qMax(1, dims);
    const int safeM = qBound(4, hnswM, 128);
    const int safeEf = qBound(16, hnswEfConstruct, 2000);

    if (kind == DatabaseKind::Qdrant) {
        QJsonObject summary{
            {QStringLiteral("engine"), QStringLiteral("Qdrant")},
            {QStringLiteral("collection"), coll},
            {QStringLiteral("vectors"), QJsonObject{
                {QStringLiteral("size"), safeDims},
                {QStringLiteral("distance"), qdrantDistanceName(metric)}
            }},
            {QStringLiteral("hnsw_config"), QJsonObject{
                {QStringLiteral("m"), safeM},
                {QStringLiteral("ef_construct"), safeEf}
            }},
            {QStringLiteral("optimizers_config"), QJsonObject{
                {QStringLiteral("indexing_threshold"), 20000},
                {QStringLiteral("default_segment_number"), 2}
            }}
        };
        return compactJson(summary);
    }

    if (kind == DatabaseKind::Milvus) {
        QJsonObject summary{
            {QStringLiteral("engine"), QStringLiteral("Milvus")},
            {QStringLiteral("collectionName"), coll},
            {QStringLiteral("dimension"), safeDims},
            {QStringLiteral("indexParams"), QJsonObject{
                {QStringLiteral("indexType"), QStringLiteral("HNSW")},
                {QStringLiteral("metricType"), milvusMetricName(metric)},
                {QStringLiteral("M"), safeM},
                {QStringLiteral("efConstruction"), safeEf}
            }},
            {QStringLiteral("segmentMaxSizeMB"), 512}
        };
        return compactJson(summary);
    }

    if (kind == DatabaseKind::Weaviate) {
        QJsonObject summary{
            {QStringLiteral("engine"), QStringLiteral("Weaviate")},
            {QStringLiteral("class"), coll},
            {QStringLiteral("vectorIndexType"), QStringLiteral("hnsw")},
            {QStringLiteral("vectorIndexConfig"), QJsonObject{
                {QStringLiteral("dimension"), safeDims},
                {QStringLiteral("distance"), weaviateDistanceName(metric)},
                {QStringLiteral("maxConnections"), safeM},
                {QStringLiteral("efConstruction"), safeEf},
                {QStringLiteral("dynamicEfMin"), 100}
            }}
        };
        return compactJson(summary);
    }

    QJsonObject summary{
        {QStringLiteral("engine"), QStringLiteral("ChromaDB")},
        {QStringLiteral("collection"), coll},
        {QStringLiteral("metadata"), QJsonObject{
            {QStringLiteral("hnsw:space"), chromaSpaceName(metric)},
            {QStringLiteral("hnsw:M"), safeM},
            {QStringLiteral("hnsw:construction_ef"), safeEf},
            {QStringLiteral("dimension"), safeDims}
        }}
    };
    return compactJson(summary);
}

// ---------------------------------------------------------------------------
// DynamoDB helpers
// ---------------------------------------------------------------------------

QString buildDynamoQueryJson(const DynamoQuerySpec &spec) {
    const QString table = spec.table.trimmed().isEmpty() ? QStringLiteral("orders") : spec.table.trimmed();
    const QString pk = spec.partitionKey.trimmed().isEmpty() ? QStringLiteral("pk") : spec.partitionKey.trimmed();
    const QString sk = spec.sortKey.trimmed();
    const QString op = spec.sortOp.trimmed().toUpper();
    const int limit = qBound(1, spec.limit, 10000);

    QString keyCondition = QStringLiteral("#pk = :pk");
    QJsonObject exprNames{{QStringLiteral("#pk"), pk}};
    QJsonObject exprValues{{QStringLiteral(":pk"), buildDynamoAttrValue(spec.partitionValue)}};

    if (!sk.isEmpty() && !spec.sortValue.trimmed().isEmpty()) {
        exprNames.insert(QStringLiteral("#sk"), sk);
        exprValues.insert(QStringLiteral(":sk"), buildDynamoAttrValue(spec.sortValue));
        if (op == QLatin1String("BEGINS_WITH")) {
            keyCondition += QStringLiteral(" AND begins_with(#sk, :sk)");
        } else if (op == QLatin1String("BETWEEN")) {
            exprValues.insert(QStringLiteral(":skEnd"), buildDynamoAttrValue(spec.sortValueEnd));
            keyCondition += QStringLiteral(" AND #sk BETWEEN :sk AND :skEnd");
        } else if (op == QLatin1String("<") || op == QLatin1String("<=") ||
                   op == QLatin1String(">") || op == QLatin1String(">=") ||
                   op == QLatin1String("=")) {
            keyCondition += QStringLiteral(" AND #sk %1 :sk").arg(op);
        } else {
            keyCondition += QStringLiteral(" AND #sk = :sk");
        }
    }

    QJsonObject payload;
    payload.insert(QStringLiteral("operation"), QStringLiteral("query"));
    payload.insert(QStringLiteral("TableName"), table);
    if (!spec.indexName.trimmed().isEmpty())
        payload.insert(QStringLiteral("IndexName"), spec.indexName.trimmed());
    payload.insert(QStringLiteral("KeyConditionExpression"), keyCondition);
    payload.insert(QStringLiteral("ExpressionAttributeNames"), exprNames);
    payload.insert(QStringLiteral("ExpressionAttributeValues"), exprValues);
    payload.insert(QStringLiteral("Limit"), limit);
    payload.insert(QStringLiteral("ScanIndexForward"), spec.scanForward);
    return compactJson(payload);
}

QString buildDynamoPartiQl(const DynamoQuerySpec &spec) {
    const QString table = spec.table.trimmed().isEmpty() ? QStringLiteral("orders") : spec.table.trimmed();
    const QString pk = spec.partitionKey.trimmed().isEmpty() ? QStringLiteral("pk") : spec.partitionKey.trimmed();
    const QString sk = spec.sortKey.trimmed();
    const QString op = spec.sortOp.trimmed().toUpper();
    const QString target = spec.indexName.trimmed().isEmpty()
        ? QStringLiteral("\"%1\"").arg(escapeDoubleQuoted(table))
        : QStringLiteral("\"%1\".\"%2\"").arg(escapeDoubleQuoted(table), escapeDoubleQuoted(spec.indexName.trimmed()));

    QString whereClause = QStringLiteral("\"%1\" = '%2'")
                              .arg(escapeDoubleQuoted(pk), escapeSingleQuoted(spec.partitionValue.trimmed()));
    if (!sk.isEmpty() && !spec.sortValue.trimmed().isEmpty()) {
        const QString skIdent = QStringLiteral("\"%1\"").arg(escapeDoubleQuoted(sk));
        if (op == QLatin1String("BEGINS_WITH")) {
            whereClause += QStringLiteral(" AND begins_with(%1, '%2')")
                               .arg(skIdent, escapeSingleQuoted(spec.sortValue.trimmed()));
        } else if (op == QLatin1String("BETWEEN")) {
            whereClause += QStringLiteral(" AND %1 BETWEEN '%2' AND '%3'")
                               .arg(skIdent,
                                    escapeSingleQuoted(spec.sortValue.trimmed()),
                                    escapeSingleQuoted(spec.sortValueEnd.trimmed()));
        } else if (op == QLatin1String("<") || op == QLatin1String("<=") ||
                   op == QLatin1String(">") || op == QLatin1String(">=") ||
                   op == QLatin1String("=")) {
            whereClause += QStringLiteral(" AND %1 %2 '%3'")
                               .arg(skIdent, op, escapeSingleQuoted(spec.sortValue.trimmed()));
        } else {
            whereClause += QStringLiteral(" AND %1 = '%2'")
                               .arg(skIdent, escapeSingleQuoted(spec.sortValue.trimmed()));
        }
    }

    QString sql = QStringLiteral("SELECT * FROM %1 WHERE %2").arg(target, whereClause);
    if (!spec.scanForward)
        sql += QStringLiteral(" ORDER BY \"%1\" DESC").arg(sk.isEmpty() ? pk : sk);
    Q_UNUSED(buildDynamoValueJson);
    return sql + QLatin1Char(';');
}

// ---------------------------------------------------------------------------
// HBase helpers
// ---------------------------------------------------------------------------

QString buildHBaseScanCommand(const HBaseScanSpec &spec) {
    const QString table = spec.table.trimmed().isEmpty() ? QStringLiteral("default:events") : spec.table.trimmed();
    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), QStringLiteral("scan"));
    obj.insert(QStringLiteral("table"), table);
    if (!spec.rowPrefix.trimmed().isEmpty())
        obj.insert(QStringLiteral("rowPrefix"), spec.rowPrefix.trimmed());
    if (!spec.startRow.trimmed().isEmpty())
        obj.insert(QStringLiteral("startRow"), spec.startRow.trimmed());
    if (!spec.stopRow.trimmed().isEmpty())
        obj.insert(QStringLiteral("stopRow"), spec.stopRow.trimmed());
    if (!spec.columnFamily.trimmed().isEmpty())
        obj.insert(QStringLiteral("columnFamily"), spec.columnFamily.trimmed());
    obj.insert(QStringLiteral("maxVersions"), qBound(1, spec.maxVersions, 1000));
    obj.insert(QStringLiteral("limit"), qBound(1, spec.limit, 10000));
    return compactJson(obj);
}

QVector<HBaseScannedCellVersion> parseHBaseVersionsJson(const QByteArray &json, QString *error) {
    if (error)
        error->clear();

    QVector<HBaseScannedCellVersion> out;
    if (json.trimmed().isEmpty())
        return out;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError) {
        if (error)
            *error = trText(QStringLiteral("HBase 版本数据 JSON 解析失败：%1")).arg(err.errorString());
        return out;
    }

    auto appendCell = [&](const QString &rowKey, const QJsonObject &cellObj) {
        HBaseScannedCellVersion cell;
        cell.rowKey = rowKey.isEmpty() ? cellObj.value(QStringLiteral("rowKey")).toString() : rowKey;
        const QString col = cellObj.value(QStringLiteral("column")).toString();
        if (!col.isEmpty() && col.contains(QLatin1Char(':'))) {
            const int colon = col.indexOf(QLatin1Char(':'));
            cell.columnFamily = col.left(colon);
            cell.qualifier = col.mid(colon + 1);
        } else {
            cell.columnFamily = cellObj.value(QStringLiteral("columnFamily")).toString();
            if (cell.columnFamily.isEmpty())
                cell.columnFamily = cellObj.value(QStringLiteral("family")).toString();
            cell.qualifier = cellObj.value(QStringLiteral("qualifier")).toString();
        }
        if (cellObj.contains(QStringLiteral("timestamp"))) {
            const QJsonValue tv = cellObj.value(QStringLiteral("timestamp"));
            if (tv.isDouble())
                cell.timestamp = static_cast<qint64>(tv.toDouble());
            else
                cell.timestamp = tv.toString().toLongLong();
        }
        cell.value = cellObj.value(QStringLiteral("value")).isString()
            ? cellObj.value(QStringLiteral("value")).toString()
            : jsonValueToString(cellObj.value(QStringLiteral("value")));
        out.append(cell);
    };

    if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonObject item = arr.at(i).toObject();
            if (item.value(QStringLiteral("cells")).isArray()) {
                const QString rk = item.value(QStringLiteral("rowKey")).toString();
                const QJsonArray cells = item.value(QStringLiteral("cells")).toArray();
                for (int j = 0; j < int(cells.size()); ++j)
                    appendCell(rk, cells.at(j).toObject());
            } else {
                appendCell(item.value(QStringLiteral("rowKey")).toString(), item);
            }
        }
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        const QJsonArray rows = root.value(QStringLiteral("rows")).toArray();
        const QJsonArray cells = root.value(QStringLiteral("cells")).toArray();
        for (int i = 0; i < int(rows.size()); ++i) {
            const QJsonObject row = rows.at(i).toObject();
            const QString rk = row.value(QStringLiteral("rowKey")).toString();
            const QJsonArray rowCells = row.value(QStringLiteral("cells")).toArray();
            for (int j = 0; j < int(rowCells.size()); ++j)
                appendCell(rk, rowCells.at(j).toObject());
        }
        for (int i = 0; i < int(cells.size()); ++i) {
            appendCell(QString(), cells.at(i).toObject());
        }
    }

    std::sort(out.begin(), out.end(), [](const HBaseScannedCellVersion &a, const HBaseScannedCellVersion &b) {
        if (a.rowKey != b.rowKey)
            return a.rowKey < b.rowKey;
        if (a.columnFamily != b.columnFamily)
            return a.columnFamily < b.columnFamily;
        if (a.qualifier != b.qualifier)
            return a.qualifier < b.qualifier;
        return a.timestamp > b.timestamp;
    });
    return out;
}

// ---------------------------------------------------------------------------
// Meilisearch helpers
// ---------------------------------------------------------------------------

QString buildMeilisearchSettingsJson(const QStringList &rankingRules,
                                     const QString &synonymsJson,
                                     const QStringList &filterableAttrs,
                                     const QStringList &searchableAttrs,
                                     const QStringList &sortableAttrs,
                                     QString *error) {
    if (error)
        error->clear();

    bool synOk = true;
    QString synErr;
    const QJsonObject synObj = parseOptionalJsonObject(synonymsJson, &synOk, &synErr);
    if (!synOk) {
        if (error)
            *error = trText(QStringLiteral("同义词配置必须是合法 JSON 对象：%1")).arg(synErr);
        return QString();
    }

    QJsonObject settings;
    const QStringList cleanRules = cleanStringList(rankingRules);
    if (!cleanRules.isEmpty())
        settings.insert(QStringLiteral("rankingRules"), QJsonArray::fromStringList(cleanRules));
    const QStringList cleanSearchable = cleanStringList(searchableAttrs);
    if (!cleanSearchable.isEmpty())
        settings.insert(QStringLiteral("searchableAttributes"), QJsonArray::fromStringList(cleanSearchable));
    const QStringList cleanFilterable = cleanStringList(filterableAttrs);
    if (!cleanFilterable.isEmpty())
        settings.insert(QStringLiteral("filterableAttributes"), QJsonArray::fromStringList(cleanFilterable));
    const QStringList cleanSortable = cleanStringList(sortableAttrs);
    if (!cleanSortable.isEmpty())
        settings.insert(QStringLiteral("sortableAttributes"), QJsonArray::fromStringList(cleanSortable));
    if (!synObj.isEmpty())
        settings.insert(QStringLiteral("synonyms"), synObj);

    return compactJson(settings);
}

// ---------------------------------------------------------------------------
// Time-Series helpers
// ---------------------------------------------------------------------------

QVector<TsSeries> parseTimeSeriesMultiResult(const QVector<QString> &cols,
                                             const QVector<QVector<QString>> &rows) {
    QVector<TsSeries> result;
    if (cols.size() < 2 || rows.isEmpty())
        return result;

    // Identify timestamp column (first column matching time/ts/date, else col 0).
    int tsCol = 0;
    for (int c = 0; c < int(cols.size()); ++c) {
        const QString lower = cols.at(c).trimmed().toLower();
        if (lower == QLatin1String("ts") || lower == QLatin1String("time") ||
            lower == QLatin1String("_time") || lower == QLatin1String("timestamp") ||
            lower.contains(QLatin1String("time"))) {
            tsCol = c;
            break;
        }
    }

    // Detect numeric value columns & optional tag columns.
    QVector<int> valueCols;
    QVector<int> tagCols;
    for (int c = 0; c < int(cols.size()); ++c) {
        if (c == tsCol)
            continue;
        int numHits = 0;
        int nonEmpty = 0;
        const int sampleRows = std::min(int(rows.size()), 32);
        for (int r = 0; r < sampleRows; ++r) {
            if (c >= int(rows.at(r).size()))
                continue;
            const QString v = rows.at(r).at(c).trimmed();
            if (v.isEmpty())
                continue;
            ++nonEmpty;
            bool ok = false;
            const double d = v.toDouble(&ok);
            if (ok && std::isfinite(d))
                ++numHits;
        }
        if (nonEmpty > 0 && numHits == nonEmpty)
            valueCols.append(c);
        else
            tagCols.append(c);
    }

    if (valueCols.isEmpty())
        return result;

    QHash<QString, int> seriesIndex;
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &row = rows.at(r);
        if (tsCol >= int(row.size()))
            continue;
        const qint64 epochMs = parseEpochMs(row.at(tsCol));

        QStringList tagParts;
        for (int tc : tagCols) {
            if (tc < int(row.size()) && !row.at(tc).trimmed().isEmpty())
                tagParts.append(QStringLiteral("%1=%2").arg(cols.at(tc), row.at(tc).trimmed()));
        }
        const QString tagStr = tagParts.join(QStringLiteral(", "));

        for (int vc : valueCols) {
            if (vc >= int(row.size()))
                continue;
            bool ok = false;
            const double val = row.at(vc).trimmed().toDouble(&ok);
            if (!ok || !std::isfinite(val))
                continue;

            const QString key = tagStr.isEmpty()
                ? cols.at(vc)
                : QStringLiteral("%1 {%2}").arg(cols.at(vc), tagStr);
            int idx = seriesIndex.value(key, -1);
            if (idx < 0) {
                TsSeries s;
                s.name = key;
                s.tags = tagStr;
                idx = int(result.size());
                seriesIndex.insert(key, idx);
                result.append(s);
            }
            result[idx].points.append(TsSeriesPoint{epochMs, val});
        }
    }

    for (TsSeries &s : result) {
        std::sort(s.points.begin(), s.points.end(), [](const TsSeriesPoint &a, const TsSeriesPoint &b) {
            return a.epochMs < b.epochMs;
        });
    }
    return result;
}

TsSeriesStats computeSeriesStats(const TsSeries &series) {
    TsSeriesStats stats;
    if (series.points.isEmpty())
        return stats;

    double minV = std::numeric_limits<double>::infinity();
    double maxV = -std::numeric_limits<double>::infinity();
    double sum = 0.0;
    int validCount = 0;
    double lastV = 0.0;

    for (const TsSeriesPoint &pt : series.points) {
        if (!std::isfinite(pt.value))
            continue;
        minV = std::min(minV, pt.value);
        maxV = std::max(maxV, pt.value);
        sum += pt.value;
        lastV = pt.value;
        ++validCount;
    }

    if (validCount == 0)
        return stats;

    stats.valid = true;
    stats.count = validCount;
    stats.minValue = minV;
    stats.maxValue = maxV;
    stats.avgValue = sum / static_cast<double>(validCount);
    stats.lastValue = lastV;
    return stats;
}

QString buildRetentionPolicySql(DatabaseKind kind, const QString &target, int days) {
    const int safeDays = qBound(1, days, 36500);
    const QString tgt = sanitizeSqlIdent(target, QStringLiteral("metrics"));

    switch (kind) {
    case DatabaseKind::InfluxDb:
        return QStringLiteral("ALTER RETENTION POLICY \"autogen\" ON \"%1\" DURATION %2d REPLICATION 1 DEFAULT;")
            .arg(escapeDoubleQuoted(tgt))
            .arg(safeDays);
    case DatabaseKind::InfluxDb3:
        return QStringLiteral("-- InfluxDB 3 retention configuration\n"
                              "ALTER DATABASE \"%1\" SET RETENTION '%2d';")
            .arg(escapeDoubleQuoted(tgt))
            .arg(safeDays);
    case DatabaseKind::Tdengine:
        return QStringLiteral("ALTER DATABASE %1 KEEP %2d;").arg(tgt).arg(safeDays);
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::PostgreSQL:
        return QStringLiteral("SELECT add_retention_policy('%1', INTERVAL '%2 days');")
            .arg(escapeSingleQuoted(tgt))
            .arg(safeDays);
    case DatabaseKind::QuestDb:
        return QStringLiteral("ALTER TABLE %1 SET TTL %2 DAYS;").arg(tgt).arg(safeDays);
    case DatabaseKind::IoTDb:
        return QStringLiteral("SET TTL TO root.%1 %2; -- %3 days")
            .arg(tgt.startsWith(QLatin1String("root.")) ? tgt.mid(5) : tgt)
            .arg(static_cast<qlonglong>(safeDays) * 86400000LL)
            .arg(safeDays);
    case DatabaseKind::VictoriaMetrics:
        return QStringLiteral("# VictoriaMetrics startup flag / retention config\n"
                              "-retentionPeriod=%1d # target=%2")
            .arg(safeDays)
            .arg(tgt);
    case DatabaseKind::CnosDb:
        return QStringLiteral("ALTER DATABASE %1 SET TTL '%2d';").arg(tgt).arg(safeDays);
    default:
        return QStringLiteral("-- Retention policy (%1 days) for %2\n"
                              "ALTER TABLE %2 SET RETENTION '%1 days';")
            .arg(safeDays)
            .arg(tgt);
    }
}

} // namespace quesail
