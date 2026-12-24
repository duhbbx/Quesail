// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/milvus_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

void failInvalid(const QString &msg) { throw std::runtime_error(msg.toUtf8().constData()); }
QString formatJson(const QJsonObject &obj) { return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)).trimmed(); }
QString compactJson(const QJsonObject &obj) { return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)); }
QString compactArray(const QJsonArray &arr) { return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)); }

QJsonObject parseJsonObjectStrict(const QString &jsonText, const QString &fieldLabel) {
    const QString trimmed = jsonText.trimmed();
    if (trimmed.isEmpty()) failInvalid(trText(QStringLiteral("%1 不能为空")).arg(fieldLabel));
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        failInvalid(trText(QStringLiteral("%1 必须是有效的 JSON 对象")).arg(fieldLabel));
    return doc.object();
}

QJsonArray toJsonStringArray(const QStringList &items) {
    QJsonArray arr;
    for (int i = 0; i < int(items.size()); ++i) {
        const QString item = items.at(i).trimmed();
        if (!item.isEmpty()) arr.append(item);
    }
    return arr;
}

QString effectiveDb(const QString &dbName) {
    const QString trimmed = dbName.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("default") : milvusDbaValidateDatabaseName(trimmed);
}

QString resolveConfirm(const QString &provided, const QString &expected) {
    const QString trimmed = provided.trimmed();
    if (trimmed.isEmpty()) return expected;
    if (trimmed != expected) failInvalid(trText(QStringLiteral("请将 confirm 设置为完整目标 %1")).arg(expected));
    return trimmed;
}

QString validateSegment(const QString &name, const QString &fieldLabel) {
    const QString valid = milvusDbaValidateName(name, fieldLabel);
    if (valid.contains(QLatin1Char('/'))) failInvalid(trText(QStringLiteral("%1 不能包含斜杠")).arg(fieldLabel));
    return valid;
}

QString opJson(const QString &op, QJsonObject extra = {}) {
    extra.insert(QStringLiteral("operation"), op);
    return formatJson(extra);
}

QString scopedOpJson(const QString &op, const QString &dbName, const QString &collectionName, QJsonObject extra = {}) {
    extra.insert(QStringLiteral("operation"), op);
    extra.insert(QStringLiteral("dbName"), effectiveDb(dbName));
    extra.insert(QStringLiteral("collectionName"), milvusDbaValidateCollectionName(collectionName));
    return formatJson(extra);
}

QString pyEscape(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
    out.replace(QLatin1Char('\r'), QStringLiteral("\\r")).replace(QLatin1Char('\n'), QStringLiteral("\\n"));
    return out;
}

QString shellQuote(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QStringLiteral("'%1'").arg(escaped);
}

bool isScalarIndexType(const QString &upperType) {
    return upperType == QStringLiteral("BITMAP") || upperType == QStringLiteral("INVERTED");
}

qint64 clampInt64(qint64 val, qint64 minVal, qint64 maxVal) { return std::max(minVal, std::min(val, maxVal)); }
int clampInt(int val, int minVal, int maxVal) { return std::max(minVal, std::min(val, maxVal)); }

int columnIndexByName(const QueryResult &result, const QString &name) {
    for (int i = 0; i < int(result.columns.size()); ++i) {
        if (result.columns.at(i).compare(name, Qt::CaseInsensitive) == 0) return i;
    }
    return -1;
}

QString variantToJsonCompact(const QVariant &value) {
    const QJsonValue jv = QJsonValue::fromVariant(value);
    if (jv.isObject()) return compactJson(jv.toObject());
    if (jv.isArray()) return compactArray(jv.toArray());
    return value.toString();
}

QString normalizeUri(const QString &uri, const QString &fallback) {
    QString out = uri.trimmed().isEmpty() ? fallback : uri.trimmed();
    while (out.endsWith(QLatin1Char('/'))) out.chop(1);
    return out;
}

void validateEntityArray(const QJsonArray &entities) {
    if (entities.isEmpty() || int(entities.size()) > 1000)
        failInvalid(trText(QStringLiteral("data 必须包含 1 到 1000 个实体对象")));
    for (int i = 0; i < int(entities.size()); ++i) {
        if (!entities.at(i).isObject() || entities.at(i).toObject().isEmpty())
            failInvalid(trText(QStringLiteral("第 %1 条实体必须是非空 JSON 对象")).arg(i + 1));
    }
}

void appendReadOptionals(QJsonObject &obj, const QStringList &outputFields,
                         const QStringList &partitionNames, const QString &consistencyLevel) {
    const QJsonArray outFields = toJsonStringArray(outputFields);
    if (!outFields.isEmpty()) obj.insert(QStringLiteral("outputFields"), outFields);
    const QJsonArray partitions = toJsonStringArray(partitionNames);
    if (!partitions.isEmpty()) obj.insert(QStringLiteral("partitionNames"), partitions);
    if (!consistencyLevel.trimmed().isEmpty())
        obj.insert(QStringLiteral("consistencyLevel"), consistencyLevel.trimmed());
}

QJsonValue parseIdValue(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) failInvalid(trText(QStringLiteral("主键 ID 不能为空")));
    bool ok = false;
    const qint64 n = trimmed.toLongLong(&ok);
    if (ok && QString::number(n) == trimmed) {
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        if (n >= -9007199254740991LL && n <= 9007199254740991LL) return double(n);
        return trimmed;
#else
        return n;
#endif
    }
    return trimmed;
}

} // namespace

// ---------------------------------------------------------------------------
// Engine & Validation Helpers
// ---------------------------------------------------------------------------

VectorDbaEngine milvusDbaEngineForKind(DatabaseKind kind) {
    return kind == DatabaseKind::Qdrant ? VectorDbaEngine::Qdrant : VectorDbaEngine::Milvus;
}

QString milvusDbaEngineLabel(VectorDbaEngine engine) {
    return engine == VectorDbaEngine::Qdrant ? QStringLiteral("Qdrant") : QStringLiteral("Milvus");
}

QString milvusDbaValidateName(const QString &name, const QString &fieldLabel) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || trimmed.toUtf8().size() > 1024 || trimmed.contains(QChar(0)))
        failInvalid(trText(QStringLiteral("%1 必须是非空有效名称")).arg(fieldLabel));
    if (trimmed.contains(QLatin1Char('\r')) || trimmed.contains(QLatin1Char('\n')))
        failInvalid(trText(QStringLiteral("%1 不能包含换行符")).arg(fieldLabel));
    return trimmed;
}

QString milvusDbaValidateDatabaseName(const QString &dbName) { return validateSegment(dbName, QStringLiteral("dbName")); }
QString milvusDbaValidateCollectionName(const QString &collectionName) { return validateSegment(collectionName, QStringLiteral("collectionName")); }
QString milvusDbaValidatePartitionName(const QString &partitionName) { return validateSegment(partitionName, QStringLiteral("partitionName")); }
QString milvusDbaValidateIndexName(const QString &indexName) { return validateSegment(indexName, QStringLiteral("indexName")); }

QString milvusDbaConfirmationTarget(const QString &dbName, const QString &collectionName,
                                    const QString &partitionName, const QString &indexName) {
    QStringList parts{effectiveDb(dbName)};
    if (!collectionName.trimmed().isEmpty()) parts.append(milvusDbaValidateCollectionName(collectionName));
    if (!partitionName.trimmed().isEmpty()) parts.append(milvusDbaValidatePartitionName(partitionName));
    if (!indexName.trimmed().isEmpty()) parts.append(milvusDbaValidateIndexName(indexName));
    return parts.join(QLatin1Char('/'));
}

QVector<double> milvusDbaParseVector(const QString &text, int expectedDim) {
    const QString cleaned = text.trimmed();
    if (cleaned.isEmpty()) failInvalid(trText(QStringLiteral("查询向量不能为空")));
    QVector<double> values;
    if (cleaned.startsWith(QLatin1Char('['))) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(cleaned.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isArray())
            failInvalid(trText(QStringLiteral("向量 JSON 数组格式无效")));
        const QJsonArray arr = doc.array();
        values.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i) {
            const QJsonValue v = arr.at(i);
            if (!v.isDouble() || !std::isfinite(v.toDouble()))
                failInvalid(trText(QStringLiteral("向量第 %1 维不是有效浮点数")).arg(i + 1));
            values.append(v.toDouble());
        }
    } else {
        static const QRegularExpression sep(QStringLiteral("[\\s,;]+"));
        const QStringList tokens = cleaned.split(sep, Qt::SkipEmptyParts);
        values.reserve(int(tokens.size()));
        for (int i = 0; i < int(tokens.size()); ++i) {
            bool ok = false;
            const double d = tokens.at(i).toDouble(&ok);
            if (!ok || !std::isfinite(d))
                failInvalid(trText(QStringLiteral("向量第 %1 维不是有效浮点数")).arg(i + 1));
            values.append(d);
        }
    }
    if (values.isEmpty()) failInvalid(trText(QStringLiteral("查询向量至少需要 1 个维度")));
    if (int(values.size()) > 32768) failInvalid(trText(QStringLiteral("查询向量维度不能超过 32768")));
    if (expectedDim > 0 && int(values.size()) != expectedDim)
        failInvalid(trText(QStringLiteral("向量维度不匹配：期望 %1，实际 %2")).arg(expectedDim).arg(int(values.size())));
    return values;
}

QStringList milvusDbaParseCsvNames(const QString &text) {
    QStringList out;
    static const QRegularExpression sep(QStringLiteral("[,;\\s]+"));
    const QStringList parts = text.split(sep, Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        if (!parts.at(i).trimmed().isEmpty()) out.append(parts.at(i).trimmed());
    }
    return out;
}

QStringList supportedMilvusIndexTypes() {
    return QStringList{QStringLiteral("HNSW"), QStringLiteral("IVF_FLAT"), QStringLiteral("IVF_SQ8"),
                       QStringLiteral("IVF_PQ"), QStringLiteral("DISKANN"), QStringLiteral("AUTOINDEX"),
                       QStringLiteral("SCANN"), QStringLiteral("BITMAP"), QStringLiteral("INVERTED")};
}

QStringList supportedMilvusScalarFieldTypes() {
    return QStringList{QStringLiteral("VarChar"), QStringLiteral("Int64"), QStringLiteral("Int32"),
                       QStringLiteral("Int16"), QStringLiteral("Int8"), QStringLiteral("Float"),
                       QStringLiteral("Double"), QStringLiteral("Bool"), QStringLiteral("JSON")};
}

QStringList supportedMilvusMetricTypes() {
    return QStringList{QStringLiteral("COSINE"), QStringLiteral("L2"), QStringLiteral("IP"),
                       QStringLiteral("HAMMING"), QStringLiteral("JACCARD")};
}

QString defaultMilvusIndexParamsJson(const QString &indexType) {
    const QString u = indexType.trimmed().toUpper();
    if (u == QStringLiteral("HNSW")) return QStringLiteral("{\"M\":16,\"efConstruction\":200}");
    if (u == QStringLiteral("IVF_FLAT") || u == QStringLiteral("IVF_SQ8")) return QStringLiteral("{\"nlist\":1024}");
    if (u == QStringLiteral("IVF_PQ")) return QStringLiteral("{\"nlist\":1024,\"m\":16,\"nbits\":8}");
    if (u == QStringLiteral("SCANN")) return QStringLiteral("{\"nlist\":1024,\"with_raw_data\":true}");
    return QStringLiteral("{}");
}

// ---------------------------------------------------------------------------
// 1. Database & Collection / Schema REST v2 Command Builders
// ---------------------------------------------------------------------------

QString buildMilvusListDatabasesCommand() { return opJson(QStringLiteral("databases")); }

QString buildMilvusDatabasePropertiesCommand(const QString &dbName) {
    return opJson(QStringLiteral("databaseProperties"), QJsonObject{{QStringLiteral("dbName"), milvusDbaValidateDatabaseName(dbName)}});
}

QString buildMilvusCreateDatabaseCommand(const QString &dbName, const QJsonObject &properties) {
    QJsonObject obj{{QStringLiteral("dbName"), milvusDbaValidateDatabaseName(dbName)}};
    if (!properties.isEmpty()) obj.insert(QStringLiteral("properties"), properties);
    return opJson(QStringLiteral("createDatabase"), obj);
}

QString buildMilvusAlterDatabaseCommand(const QString &dbName, const QJsonObject &properties) {
    if (properties.isEmpty()) failInvalid(trText(QStringLiteral("修改数据库属性必须填写 properties")));
    return opJson(QStringLiteral("alterDatabase"), QJsonObject{{QStringLiteral("dbName"), milvusDbaValidateDatabaseName(dbName)}, {QStringLiteral("properties"), properties}});
}

QString buildMilvusDropDatabaseCommand(const QString &dbName, const QString &confirm) {
    const QString db = milvusDbaValidateDatabaseName(dbName);
    return opJson(QStringLiteral("dropDatabase"), QJsonObject{{QStringLiteral("dbName"), db}, {QStringLiteral("confirm"), resolveConfirm(confirm, milvusDbaConfirmationTarget(db))}});
}

QString buildMilvusListCollectionsCommand(const QString &dbName) {
    return opJson(QStringLiteral("collections"), QJsonObject{{QStringLiteral("dbName"), effectiveDb(dbName)}});
}

QString buildMilvusDescribeCollectionCommand(const QString &dbName, const QString &collectionName) {
    return scopedOpJson(QStringLiteral("describe"), dbName, collectionName);
}

QString buildMilvusListFieldsCommand(const QString &dbName, const QString &collectionName) {
    return scopedOpJson(QStringLiteral("fields"), dbName, collectionName);
}

QString buildMilvusCreateCollectionCommand(const MilvusCollectionCreateOptions &options) {
    if (options.dimension < 1 || options.dimension > 32768)
        failInvalid(trText(QStringLiteral("dimension 必须是 1 到 32768 之间的整数")));
    const QString idType = options.idType.trimmed().isEmpty() ? QStringLiteral("Int64") : options.idType.trimmed();
    if (idType != QStringLiteral("Int64") && idType != QStringLiteral("VarChar"))
        failInvalid(trText(QStringLiteral("idType 仅支持 Int64 或 VarChar")));
    const QString pkName = milvusDbaValidateName(options.primaryFieldName.trimmed().isEmpty() ? QStringLiteral("id") : options.primaryFieldName, QStringLiteral("primaryFieldName"));
    const QString vecName = milvusDbaValidateName(options.vectorFieldName.trimmed().isEmpty() ? QStringLiteral("vector") : options.vectorFieldName, QStringLiteral("vectorFieldName"));
    if (pkName == vecName) failInvalid(trText(QStringLiteral("主键字段名与向量字段名不能相同")));
    const QString metric = milvusDbaValidateName(options.metricType.trimmed().isEmpty() ? QStringLiteral("COSINE") : options.metricType.toUpper(), QStringLiteral("metricType"));
    QJsonObject extra{
        {QStringLiteral("dimension"), options.dimension}, {QStringLiteral("idType"), idType},
        {QStringLiteral("autoID"), options.autoId}, {QStringLiteral("primaryFieldName"), pkName},
        {QStringLiteral("vectorFieldName"), vecName}, {QStringLiteral("metricType"), metric}
    };
    if (!options.description.trimmed().isEmpty()) extra.insert(QStringLiteral("description"), options.description.trimmed());
    return scopedOpJson(QStringLiteral("createCollection"), options.dbName, options.collectionName, extra);
}

QString buildMilvusAddFieldCommand(const MilvusAddFieldOptions &options) {
    const QString fieldName = milvusDbaValidateName(options.fieldName, QStringLiteral("fieldName"));
    const QString dataType = milvusDbaValidateName(options.dataType.trimmed().isEmpty() ? QStringLiteral("VarChar") : options.dataType, QStringLiteral("dataType"));
    QJsonObject schema{{QStringLiteral("fieldName"), fieldName}, {QStringLiteral("dataType"), dataType}, {QStringLiteral("nullable"), true}};
    if (dataType == QStringLiteral("VarChar"))
        schema.insert(QStringLiteral("elementTypeParams"), QJsonObject{{QStringLiteral("max_length"), clampInt(options.maxLength > 0 ? options.maxLength : 256, 1, 65535)}});
    if (!options.description.trimmed().isEmpty()) schema.insert(QStringLiteral("description"), options.description.trimmed());
    if (!options.defaultValueJson.trimmed().isEmpty()) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(QStringLiteral("[%1]").arg(options.defaultValueJson.trimmed()).toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isArray() || doc.array().isEmpty())
            failInvalid(trText(QStringLiteral("defaultValue 必须是有效的 JSON 值")));
        schema.insert(QStringLiteral("defaultValue"), doc.array().at(0));
    }
    return scopedOpJson(QStringLiteral("addField"), options.dbName, options.collectionName, QJsonObject{{QStringLiteral("schema"), schema}});
}

QString buildMilvusAlterFieldCommand(const QString &dbName, const QString &collectionName,
                                     const QString &fieldName, const QJsonObject &fieldParams) {
    if (fieldParams.isEmpty()) failInvalid(trText(QStringLiteral("修改字段属性必须填写 fieldParams")));
    return scopedOpJson(QStringLiteral("alterField"), dbName, collectionName,
                        QJsonObject{{QStringLiteral("fieldName"), milvusDbaValidateName(fieldName, QStringLiteral("fieldName"))},
                                    {QStringLiteral("fieldParams"), fieldParams}});
}

QString buildMilvusAlterCollectionCommand(const QString &dbName, const QString &collectionName, const QJsonObject &properties) {
    if (properties.isEmpty()) failInvalid(trText(QStringLiteral("修改集合属性必须填写 properties")));
    return scopedOpJson(QStringLiteral("alterCollection"), dbName, collectionName, QJsonObject{{QStringLiteral("properties"), properties}});
}

QString buildMilvusRenameCollectionCommand(const QString &dbName, const QString &collectionName,
                                           const QString &newCollectionName, const QString &newDbName, const QString &confirm) {
    const QString db = effectiveDb(dbName), coll = milvusDbaValidateCollectionName(collectionName);
    QJsonObject extra{{QStringLiteral("newCollectionName"), milvusDbaValidateCollectionName(newCollectionName)},
                      {QStringLiteral("confirm"), resolveConfirm(confirm, milvusDbaConfirmationTarget(db, coll))}};
    if (!newDbName.trimmed().isEmpty()) extra.insert(QStringLiteral("newDbName"), milvusDbaValidateDatabaseName(newDbName));
    return scopedOpJson(QStringLiteral("renameCollection"), db, coll, extra);
}

QString buildMilvusDropCollectionCommand(const QString &dbName, const QString &collectionName, const QString &confirm) {
    const QString db = effectiveDb(dbName), coll = milvusDbaValidateCollectionName(collectionName);
    return scopedOpJson(QStringLiteral("dropCollection"), db, coll,
                        QJsonObject{{QStringLiteral("confirm"), resolveConfirm(confirm, milvusDbaConfirmationTarget(db, coll))}});
}

// ---------------------------------------------------------------------------
// 2. Load/Release, Stats & Partition REST v2 Command Builders
// ---------------------------------------------------------------------------

QString buildMilvusCollectionStatsCommand(const QString &dbName, const QString &collectionName) {
    return scopedOpJson(QStringLiteral("collectionStats"), dbName, collectionName);
}

QString buildMilvusLoadStateCommand(const QString &dbName, const QString &collectionName, const QStringList &partitionNames) {
    QJsonObject extra;
    const QJsonArray partitions = toJsonStringArray(partitionNames);
    if (!partitions.isEmpty()) extra.insert(QStringLiteral("partitionNames"), partitions);
    return scopedOpJson(QStringLiteral("loadState"), dbName, collectionName, extra);
}

QString buildMilvusLoadCollectionCommand(const QString &dbName, const QString &collectionName) {
    return scopedOpJson(QStringLiteral("loadCollection"), dbName, collectionName);
}

QString buildMilvusReleaseCollectionCommand(const QString &dbName, const QString &collectionName, const QString &confirm) {
    const QString db = effectiveDb(dbName), coll = milvusDbaValidateCollectionName(collectionName);
    return scopedOpJson(QStringLiteral("releaseCollection"), db, coll,
                        QJsonObject{{QStringLiteral("confirm"), resolveConfirm(confirm, milvusDbaConfirmationTarget(db, coll))}});
}

QString buildMilvusListPartitionsCommand(const QString &dbName, const QString &collectionName) {
    return scopedOpJson(QStringLiteral("partitions"), dbName, collectionName);
}

QString buildMilvusPartitionStatsCommand(const QString &dbName, const QString &collectionName, const QString &partitionName) {
    return scopedOpJson(QStringLiteral("partitionStats"), dbName, collectionName,
                        QJsonObject{{QStringLiteral("partitionName"), milvusDbaValidatePartitionName(partitionName)}});
}

QString buildMilvusCreatePartitionCommand(const QString &dbName, const QString &collectionName, const QString &partitionName) {
    return scopedOpJson(QStringLiteral("createPartition"), dbName, collectionName,
                        QJsonObject{{QStringLiteral("partitionName"), milvusDbaValidatePartitionName(partitionName)}});
}

QString buildMilvusDropPartitionCommand(const QString &dbName, const QString &collectionName,
                                        const QString &partitionName, const QString &confirm) {
    const QString db = effectiveDb(dbName), coll = milvusDbaValidateCollectionName(collectionName);
    const QString part = milvusDbaValidatePartitionName(partitionName);
    return scopedOpJson(QStringLiteral("dropPartition"), db, coll,
                        QJsonObject{{QStringLiteral("partitionName"), part},
                                    {QStringLiteral("confirm"), resolveConfirm(confirm, milvusDbaConfirmationTarget(db, coll, part))}});
}

// ---------------------------------------------------------------------------
// 3. Index REST v2 Command Builders
// ---------------------------------------------------------------------------

QString buildMilvusListIndexesCommand(const QString &dbName, const QString &collectionName) {
    return scopedOpJson(QStringLiteral("indexes"), dbName, collectionName);
}

QString buildMilvusDescribeIndexCommand(const QString &dbName, const QString &collectionName, const QString &indexName) {
    return scopedOpJson(QStringLiteral("describeIndex"), dbName, collectionName,
                        QJsonObject{{QStringLiteral("indexName"), milvusDbaValidateIndexName(indexName)}});
}

QString buildMilvusCreateIndexCommand(const MilvusIndexOptions &options) {
    const QString fieldName = milvusDbaValidateName(options.fieldName, QStringLiteral("fieldName"));
    const QString indexType = options.indexType.trimmed().toUpper();
    if (!supportedMilvusIndexTypes().contains(indexType))
        failInvalid(trText(QStringLiteral("不支持的索引类型：%1")).arg(options.indexType));
    const QString rawParams = options.paramsJson.trimmed().isEmpty() ? defaultMilvusIndexParamsJson(indexType) : options.paramsJson.trimmed();
    QJsonObject paramsObj = parseJsonObjectStrict(rawParams, QStringLiteral("params"));
    paramsObj.insert(QStringLiteral("index_type"), indexType);
    QJsonObject spec{{QStringLiteral("fieldName"), fieldName}, {QStringLiteral("params"), paramsObj}};
    if (!options.indexName.trimmed().isEmpty()) spec.insert(QStringLiteral("indexName"), milvusDbaValidateIndexName(options.indexName));
    if (!isScalarIndexType(indexType)) {
        spec.insert(QStringLiteral("metricType"), options.metricType.trimmed().isEmpty() ? QStringLiteral("COSINE") : options.metricType.trimmed().toUpper());
    }
    return scopedOpJson(QStringLiteral("createIndex"), options.dbName, options.collectionName,
                        QJsonObject{{QStringLiteral("indexParams"), QJsonArray{spec}}});
}

QString buildMilvusAlterIndexCommand(const QString &dbName, const QString &collectionName,
                                     const QString &indexName, const QJsonObject &properties) {
    if (properties.isEmpty()) failInvalid(trText(QStringLiteral("修改索引属性必须填写 properties")));
    return scopedOpJson(QStringLiteral("alterIndex"), dbName, collectionName,
                        QJsonObject{{QStringLiteral("indexName"), milvusDbaValidateIndexName(indexName)},
                                    {QStringLiteral("properties"), properties}});
}

QString buildMilvusDropIndexCommand(const QString &dbName, const QString &collectionName,
                                    const QString &indexName, const QString &confirm) {
    const QString db = effectiveDb(dbName), coll = milvusDbaValidateCollectionName(collectionName);
    const QString idx = milvusDbaValidateIndexName(indexName);
    return scopedOpJson(QStringLiteral("dropIndex"), db, coll,
                        QJsonObject{{QStringLiteral("indexName"), idx},
                                    {QStringLiteral("confirm"), resolveConfirm(confirm, milvusDbaConfirmationTarget(db, coll, {}, idx))}});
}

// ---------------------------------------------------------------------------
// 4. Vector Search, Entity CRUD & JSONL Import/Export
// ---------------------------------------------------------------------------

QString buildMilvusSearchCommand(const MilvusSearchOptions &options) {
    const QVector<double> vec = milvusDbaParseVector(options.vectorText);
    QJsonArray vecArr;
    for (int i = 0; i < int(vec.size()); ++i) vecArr.append(vec.at(i));
    QJsonArray dataArr;
    dataArr.append(vecArr);
    const int offset = clampInt(options.offset, 0, 16383);
    QJsonObject extra{{QStringLiteral("data"), dataArr},
                      {QStringLiteral("limit"), clampInt(options.limit, 1, 16384 - offset)},
                      {QStringLiteral("offset"), offset}};
    if (!options.annsField.trimmed().isEmpty())
        extra.insert(QStringLiteral("annsField"), milvusDbaValidateName(options.annsField, QStringLiteral("annsField")));
    if (!options.filter.trimmed().isEmpty()) extra.insert(QStringLiteral("filter"), options.filter.trimmed());
    appendReadOptionals(extra, options.outputFields, options.partitionNames, options.consistencyLevel);
    if (!options.searchParamsJson.trimmed().isEmpty())
        extra.insert(QStringLiteral("searchParams"), parseJsonObjectStrict(options.searchParamsJson, QStringLiteral("searchParams")));
    return scopedOpJson(QStringLiteral("search"), options.dbName, options.collectionName, extra);
}

QString buildMilvusQueryCommand(const MilvusQueryOptions &options) {
    const int offset = clampInt(options.offset, 0, 16383);
    QJsonObject extra{{QStringLiteral("filter"), options.filter.trimmed()},
                      {QStringLiteral("limit"), clampInt(options.limit, 1, 16384 - offset)},
                      {QStringLiteral("offset"), offset}};
    appendReadOptionals(extra, options.outputFields, options.partitionNames, options.consistencyLevel);
    return scopedOpJson(QStringLiteral("query"), options.dbName, options.collectionName, extra);
}

QString buildMilvusGetCommand(const QString &dbName, const QString &collectionName, const QStringList &ids,
                              const QStringList &outputFields, const QStringList &partitionNames,
                              const QString &consistencyLevel) {
    QJsonArray idArray;
    for (int i = 0; i < int(ids.size()); ++i) {
        if (!ids.at(i).trimmed().isEmpty()) idArray.append(parseIdValue(ids.at(i)));
    }
    if (idArray.isEmpty() || int(idArray.size()) > 1000) failInvalid(trText(QStringLiteral("id 必须包含 1 到 1000 个主键值")));
    QJsonObject extra{{QStringLiteral("id"), idArray}};
    appendReadOptionals(extra, outputFields, partitionNames, consistencyLevel);
    return scopedOpJson(QStringLiteral("get"), dbName, collectionName, extra);
}

QString buildMilvusInsertCommand(const MilvusEntityWriteOptions &options, const QJsonArray &entities) {
    validateEntityArray(entities);
    QJsonObject extra{{QStringLiteral("data"), entities}};
    if (!options.partitionName.trimmed().isEmpty())
        extra.insert(QStringLiteral("partitionName"), milvusDbaValidatePartitionName(options.partitionName));
    return scopedOpJson(QStringLiteral("insert"), options.dbName, options.collectionName, extra);
}

QString buildMilvusUpsertCommand(const MilvusEntityWriteOptions &options, const QJsonArray &entities) {
    validateEntityArray(entities);
    const QString db = effectiveDb(options.dbName), coll = milvusDbaValidateCollectionName(options.collectionName);
    const QString part = options.partitionName.trimmed().isEmpty() ? QString{} : milvusDbaValidatePartitionName(options.partitionName);
    QJsonObject extra{{QStringLiteral("data"), entities},
                      {QStringLiteral("confirm"), resolveConfirm(options.confirm, milvusDbaConfirmationTarget(db, coll, part))}};
    if (!part.isEmpty()) extra.insert(QStringLiteral("partitionName"), part);
    if (options.partialUpdate) extra.insert(QStringLiteral("partialUpdate"), true);
    return scopedOpJson(QStringLiteral("upsert"), db, coll, extra);
}

QString buildMilvusDeleteCommand(const QString &dbName, const QString &collectionName, const QString &filter,
                                 const QString &partitionName, const QString &confirm) {
    const QString trimmedFilter = filter.trimmed();
    if (trimmedFilter.isEmpty()) failInvalid(trText(QStringLiteral("删除实体必须填写 filter")));
    const QString db = effectiveDb(dbName), coll = milvusDbaValidateCollectionName(collectionName);
    const QString part = partitionName.trimmed().isEmpty() ? QString{} : milvusDbaValidatePartitionName(partitionName);
    QJsonObject extra{{QStringLiteral("filter"), trimmedFilter},
                      {QStringLiteral("confirm"), resolveConfirm(confirm, milvusDbaConfirmationTarget(db, coll, part))}};
    if (!part.isEmpty()) extra.insert(QStringLiteral("partitionName"), part);
    return scopedOpJson(QStringLiteral("delete"), db, coll, extra);
}

MilvusJsonlParseResult parseMilvusEntitiesJsonl(const QString &jsonlText, int maxEntities) {
    MilvusJsonlParseResult out;
    const int limit = clampInt(maxEntities, 1, 10000);
    const QStringList lines = jsonlText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty()) { out.skippedEmptyLines += 1; continue; }
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(line.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject() || doc.object().isEmpty()) {
            out.errors.append(trText(QStringLiteral("第 %1 行不是有效的非空 JSON 对象")).arg(i + 1));
            continue;
        }
        if (int(out.entities.size()) + 1 > limit)
            failInvalid(trText(QStringLiteral("JSONL 实体数超过上限 %1")).arg(limit));
        out.entities.append(doc.object());
    }
    return out;
}

QString exportMilvusEntitiesJsonl(const QJsonArray &entities) {
    QStringList lines;
    lines.reserve(int(entities.size()));
    for (int i = 0; i < int(entities.size()); ++i) {
        if (entities.at(i).isObject()) lines.append(compactJson(entities.at(i).toObject()));
    }
    return lines.join(QLatin1Char('\n'));
}

QString exportMilvusEntitiesJsonl(const QueryResult &result) {
    QJsonArray entities;
    for (int r = 0; r < int(result.rows.size()); ++r) {
        QJsonObject obj;
        for (int c = 0; c < int(result.columns.size()) && c < int(result.rows.at(r).size()); ++c)
            obj.insert(result.columns.at(c), QJsonValue::fromVariant(result.rows.at(r).at(c)));
        if (!obj.isEmpty()) entities.append(obj);
    }
    return exportMilvusEntitiesJsonl(entities);
}

// ---------------------------------------------------------------------------
// 5. RBAC REST v2 Commands
// ---------------------------------------------------------------------------

QString buildMilvusListUsersCommand() { return opJson(QStringLiteral("accountListUsers")); }
QString buildMilvusListRolesCommand() { return opJson(QStringLiteral("accountListRoles")); }

QString buildMilvusGrantRoleCommand(const QString &userName, const QString &roleName) {
    return opJson(QStringLiteral("accountGrantRole"),
                  QJsonObject{{QStringLiteral("userName"), milvusDbaValidateName(userName, QStringLiteral("userName"))},
                              {QStringLiteral("roleName"), milvusDbaValidateName(roleName, QStringLiteral("roleName"))}});
}

QString buildMilvusGrantPrivilegeCommand(const QString &roleName, const QString &dbName,
                                         const QString &collectionName, const QString &privilege) {
    return opJson(QStringLiteral("accountGrantPrivilege"),
                  QJsonObject{{QStringLiteral("roleName"), milvusDbaValidateName(roleName, QStringLiteral("roleName"))},
                              {QStringLiteral("dbName"), milvusDbaValidateName(dbName, QStringLiteral("dbName"))},
                              {QStringLiteral("collectionName"), milvusDbaValidateName(collectionName, QStringLiteral("collectionName"))},
                              {QStringLiteral("privilege"), milvusDbaValidateName(privilege, QStringLiteral("privilege"))}});
}

// ---------------------------------------------------------------------------
// 6. QueryResult Parsers
// ---------------------------------------------------------------------------

QStringList parseMilvusNameList(const QueryResult &result) {
    QStringList names;
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        if (!row.isEmpty() && !row.at(0).toString().trimmed().isEmpty()) names.append(row.at(0).toString().trimmed());
    }
    return names;
}

QVector<QPair<QString, QString>> parseMilvusKeyValueProperties(const QueryResult &result) {
    QVector<QPair<QString, QString>> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        if (int(result.rows.at(r).size()) >= 2)
            out.append(qMakePair(result.rows.at(r).at(0).toString(), variantToJsonCompact(result.rows.at(r).at(1))));
    }
    return out;
}

MilvusCollectionStats parseMilvusCollectionStats(const QueryResult &result) {
    MilvusCollectionStats stats;
    stats.properties = parseMilvusKeyValueProperties(result);
    for (int i = 0; i < int(stats.properties.size()); ++i) {
        const QString key = stats.properties.at(i).first;
        if (key == QStringLiteral("rowCount") || key == QStringLiteral("row_count")) {
            bool ok = false;
            const qint64 n = stats.properties.at(i).second.toLongLong(&ok);
            if (ok) { stats.rowCount = n; stats.hasRowCount = true; }
        }
    }
    return stats;
}

MilvusLoadStateInfo parseMilvusLoadState(const QueryResult &result) {
    MilvusLoadStateInfo info;
    const auto props = parseMilvusKeyValueProperties(result);
    QStringList parts;
    for (int i = 0; i < int(props.size()); ++i) {
        const QString key = props.at(i).first, val = props.at(i).second;
        parts.append(QStringLiteral("%1=%2").arg(key, val));
        if (key == QStringLiteral("loadState") || key == QStringLiteral("state")) {
            info.loadState = val;
            info.loaded = (val.compare(QStringLiteral("LoadStateLoaded"), Qt::CaseInsensitive) == 0 ||
                           val.compare(QStringLiteral("Loaded"), Qt::CaseInsensitive) == 0);
        } else if (key == QStringLiteral("loadProgress") || key == QStringLiteral("progress")) {
            info.loadProgress = val;
        }
    }
    info.rawSummary = parts.join(QStringLiteral(" · "));
    return info;
}

QVector<MilvusFieldInfo> parseMilvusFields(const QueryResult &result) {
    QVector<MilvusFieldInfo> out;
    const int nCol = columnIndexByName(result, QStringLiteral("name"));
    const int tCol = columnIndexByName(result, QStringLiteral("type"));
    const int pCol = columnIndexByName(result, QStringLiteral("primaryKey"));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        MilvusFieldInfo f{
            (nCol >= 0 && nCol < int(row.size())) ? row.at(nCol).toString() : row.value(0).toString(),
            (tCol >= 0 && tCol < int(row.size())) ? row.at(tCol).toString() : row.value(1).toString(),
            (pCol >= 0 && pCol < int(row.size())) ? row.at(pCol).toBool() : row.value(2).toBool()
        };
        if (!f.name.isEmpty()) out.append(f);
    }
    return out;
}

QVector<MilvusIndexInfo> parseMilvusIndexes(const QueryResult &result) {
    QVector<MilvusIndexInfo> out;
    const int iCol = columnIndexByName(result, QStringLiteral("indexName"));
    const int fCol = columnIndexByName(result, QStringLiteral("fieldName"));
    const int tCol = columnIndexByName(result, QStringLiteral("indexType"));
    const int mCol = columnIndexByName(result, QStringLiteral("metricType"));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        MilvusIndexInfo info{
            (iCol >= 0 && iCol < int(row.size())) ? row.at(iCol).toString() : row.value(0).toString(),
            (fCol >= 0 && fCol < int(row.size())) ? row.at(fCol).toString() : row.value(1).toString(),
            (tCol >= 0 && tCol < int(row.size())) ? row.at(tCol).toString() : row.value(2).toString(),
            (mCol >= 0 && mCol < int(row.size())) ? row.at(mCol).toString() : row.value(3).toString()
        };
        if (!info.indexName.isEmpty() || !info.fieldName.isEmpty()) out.append(info);
    }
    return out;
}

QVector<MilvusSearchHit> parseMilvusSearchHits(const QueryResult &result) {
    QVector<MilvusSearchHit> hits;
    const int idCol = columnIndexByName(result, QStringLiteral("id"));
    const int distCol = columnIndexByName(result, QStringLiteral("distance"));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        MilvusSearchHit hit;
        if (idCol >= 0 && idCol < int(row.size())) hit.id = row.at(idCol).toString();
        if (distCol >= 0 && distCol < int(row.size())) {
            bool ok = false;
            const double d = row.at(distCol).toDouble(&ok);
            if (ok && std::isfinite(d)) { hit.distance = d; hit.hasDistance = true; }
        }
        QJsonObject extra;
        for (int c = 0; c < int(result.columns.size()) && c < int(row.size()); ++c) {
            if (c != idCol && c != distCol) extra.insert(result.columns.at(c), QJsonValue::fromVariant(row.at(c)));
        }
        hit.fieldsJson = extra.isEmpty() ? QStringLiteral("{}") : compactJson(extra);
        hits.append(hit);
    }
    return hits;
}

// ---------------------------------------------------------------------------
// 7. PyMilvus / REST Maintenance Script Builders
// ---------------------------------------------------------------------------

QString buildMilvusFlushScript(const QString &dbName, const QString &collectionName, const QString &uri) {
    const QString db = effectiveDb(dbName), coll = milvusDbaValidateCollectionName(collectionName);
    const QString base = normalizeUri(uri, QStringLiteral("http://localhost:19530"));
    return QStringLiteral(
        "# PyMilvus Flush\nfrom pymilvus import MilvusClient\nimport os\n\n"
        "client = MilvusClient(uri=\"%1\", db_name=\"%2\", token=os.environ.get(\"MILVUS_TOKEN\", \"\"))\n"
        "client.flush(collection_name=\"%3\")\n"
        "print(\"Flush completed:\", client.get_collection_stats(collection_name=\"%3\"))\n")
        .arg(pyEscape(base), pyEscape(db), pyEscape(coll));
}

QString buildMilvusCompactionScript(const QString &dbName, const QString &collectionName, bool waitForComplete, const QString &uri) {
    const QString db = effectiveDb(dbName), coll = milvusDbaValidateCollectionName(collectionName);
    const QString base = normalizeUri(uri, QStringLiteral("http://localhost:19530"));
    const QString waitBlock = waitForComplete
        ? QStringLiteral("print(\"Compaction state:\", client.get_compaction_state(job_id=job_id))\n") : QString{};
    return QStringLiteral(
        "# PyMilvus Compaction\nfrom pymilvus import MilvusClient\nimport os\n\n"
        "client = MilvusClient(uri=\"%1\", db_name=\"%2\", token=os.environ.get(\"MILVUS_TOKEN\", \"\"))\n"
        "job_id = client.compact(collection_name=\"%3\")\nprint(\"Compaction job_id:\", job_id)\n%4")
        .arg(pyEscape(base), pyEscape(db), pyEscape(coll), waitBlock);
}

QString buildMilvusAliasSwitchScript(const QString &dbName, const QString &aliasName,
                                     const QString &targetCollection, const QString &uri) {
    const QString db = effectiveDb(dbName), alias = milvusDbaValidateName(aliasName, QStringLiteral("aliasName"));
    const QString coll = milvusDbaValidateCollectionName(targetCollection);
    const QString base = normalizeUri(uri, QStringLiteral("http://localhost:19530"));
    const QString payload = compactJson(QJsonObject{{QStringLiteral("dbName"), db}, {QStringLiteral("aliasName"), alias}, {QStringLiteral("collectionName"), coll}});
    return QStringLiteral(
        "# PyMilvus Alias Switch\nfrom pymilvus import MilvusClient\nimport os\n\n"
        "client = MilvusClient(uri=\"%1\", db_name=\"%2\", token=os.environ.get(\"MILVUS_TOKEN\", \"\"))\n"
        "client.alter_alias(collection_name=\"%3\", alias=\"%4\")\nprint(client.describe_alias(alias=\"%4\"))\n\n"
        "# REST v2 Alternative\ncurl -X POST %5 -H \"Authorization: Bearer ${MILVUS_TOKEN}\" -H \"Content-Type: application/json\" -d %6\n")
        .arg(pyEscape(base), pyEscape(db), pyEscape(coll), pyEscape(alias),
             shellQuote(base + QStringLiteral("/v2/vectordb/aliases/alter")), shellQuote(payload));
}

QString buildMilvusRbacScript(const MilvusRbacGrantOptions &options, const QString &uri) {
    const QString user = milvusDbaValidateName(options.userName, QStringLiteral("userName"));
    const QString role = milvusDbaValidateName(options.roleName, QStringLiteral("roleName"));
    const QString db = effectiveDb(options.dbName);
    const QString coll = options.collectionName.trimmed().isEmpty() ? QStringLiteral("*") : milvusDbaValidateName(options.collectionName, QStringLiteral("collectionName"));
    const QString priv = options.privilege.trimmed();
    const QString base = normalizeUri(uri, QStringLiteral("http://localhost:19530"));
    const QString roleOp = options.revoke ? QStringLiteral("revoke_role") : QStringLiteral("grant_role");
    const QString privOp = options.revoke ? QStringLiteral("revoke_privilege_v2") : QStringLiteral("grant_privilege_v2");
    const QString rolePayload = compactJson(QJsonObject{{QStringLiteral("userName"), user}, {QStringLiteral("roleName"), role}});
    QString pyPriv, curlPriv;
    if (!priv.isEmpty()) {
        milvusDbaValidateName(priv, QStringLiteral("privilege"));
        pyPriv = QStringLiteral("client.%1(role_name=\"%2\", privilege=\"%3\", collection_name=\"%4\", db_name=\"%5\")\n")
            .arg(privOp, pyEscape(role), pyEscape(priv), pyEscape(coll), pyEscape(db));
        const QString privPayload = compactJson(QJsonObject{{QStringLiteral("roleName"), role}, {QStringLiteral("dbName"), db}, {QStringLiteral("collectionName"), coll}, {QStringLiteral("privilege"), priv}});
        curlPriv = QStringLiteral("curl -X POST %1 -H \"Authorization: Bearer ${MILVUS_TOKEN}\" -H \"Content-Type: application/json\" -d %2\n")
            .arg(shellQuote(base + QStringLiteral("/v2/vectordb/roles/") + privOp), shellQuote(privPayload));
    }
    return QStringLiteral(
        "# PyMilvus RBAC\nfrom pymilvus import MilvusClient\nimport os\n\n"
        "client = MilvusClient(uri=\"%1\", token=os.environ.get(\"MILVUS_TOKEN\", \"\"))\n"
        "client.%2(user_name=\"%3\", role_name=\"%4\")\n%5\n"
        "# REST v2 Alternative\ncurl -X POST %6 -H \"Authorization: Bearer ${MILVUS_TOKEN}\" -H \"Content-Type: application/json\" -d %7\n%8")
        .arg(pyEscape(base), roleOp, pyEscape(user), pyEscape(role), pyPriv,
             shellQuote(base + QStringLiteral("/v2/vectordb/users/") + roleOp), shellQuote(rolePayload), curlPriv);
}

// ---------------------------------------------------------------------------
// 8. Qdrant JSON Template Builders
// ---------------------------------------------------------------------------

QString buildQdrantListCollectionsCommand() { return opJson(QStringLiteral("collections")); }

QString buildQdrantCreateCollectionCommand(const QdrantCollectionTemplateOptions &options) {
    const QString coll = milvusDbaValidateCollectionName(options.collectionName);
    if (options.vectorSize < 1 || options.vectorSize > 65536)
        failInvalid(trText(QStringLiteral("vectorSize 必须是 1 到 65536 之间的整数")));
    const QString dist = options.distance.trimmed().isEmpty() ? QStringLiteral("Cosine") : options.distance.trimmed();
    QJsonObject obj{{QStringLiteral("collectionName"), coll},
                    {QStringLiteral("vectors"), QJsonObject{{QStringLiteral("size"), options.vectorSize}, {QStringLiteral("distance"), dist}}}};
    if (options.onDiskPayload) obj.insert(QStringLiteral("on_disk_payload"), true);
    return opJson(QStringLiteral("createCollection"), obj);
}

QString buildQdrantSearchCommand(const QdrantSearchTemplateOptions &options) {
    const QString coll = milvusDbaValidateCollectionName(options.collectionName);
    const QVector<double> vec = milvusDbaParseVector(options.vectorText);
    QJsonArray vecArr;
    for (int i = 0; i < int(vec.size()); ++i) vecArr.append(vec.at(i));
    QJsonObject obj{{QStringLiteral("collectionName"), coll}, {QStringLiteral("query"), vecArr},
                    {QStringLiteral("limit"), clampInt(options.limit, 1, 1000)},
                    {QStringLiteral("with_payload"), options.withPayload}, {QStringLiteral("with_vector"), options.withVector}};
    if (!options.filterJson.trimmed().isEmpty())
        obj.insert(QStringLiteral("filter"), parseJsonObjectStrict(options.filterJson, QStringLiteral("filter")));
    return opJson(QStringLiteral("query"), obj);
}

QString buildQdrantSnapshotTemplate(const QString &collectionName, const QString &host) {
    const QString coll = milvusDbaValidateCollectionName(collectionName);
    const QString base = normalizeUri(host, QStringLiteral("http://localhost:6333"));
    const QString createUrl = QStringLiteral("%1/collections/%2/snapshots").arg(base, coll);
    const QString recoverUrl = QStringLiteral("%1/collections/%2/snapshots/recover").arg(base, coll);
    const QString recoverBody = compactJson(QJsonObject{{QStringLiteral("location"), QStringLiteral("file:///qdrant/snapshots/%1/<snapshot-file>.snapshot").arg(coll)}});
    return QStringLiteral(
        "# Qdrant Snapshot Create\ncurl -X POST %1 -H \"api-key: ${QDRANT_API_KEY}\"\n\n"
        "# Qdrant Snapshot List\ncurl -X GET %1 -H \"api-key: ${QDRANT_API_KEY}\"\n\n"
        "# Qdrant Snapshot Recover\ncurl -X PUT %2 -H \"api-key: ${QDRANT_API_KEY}\" -H \"Content-Type: application/json\" -d %3\n")
        .arg(shellQuote(createUrl), shellQuote(recoverUrl), shellQuote(recoverBody));
}

// ---------------------------------------------------------------------------
// 9. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult milvusDbaExecuteCommand(const ConnectionProfile &profile, const QString &commandJson,
                                    const Cancellation &cancel, QueryLimits limits) {
    if (cancel && cancel->load()) { QueryResult c; c.cancelled = true; return c; }
    try {
        QueryLimits bounded = limits;
        bounded.maxRows = int(clampInt64(limits.maxRows, 1, 500));
        bounded.maxBytes = clampInt64(limits.maxBytes, 1024, 16 * 1024 * 1024);
        bounded.maxCellBytes = int(clampInt64(limits.maxCellBytes, 256, 256 * 1024));
        auto db = connectDatabase(profile);
        if (!db) { QueryResult err; err.error = trText(QStringLiteral("无法创建向量数据库连接会话")); return err; }
        return db->execute(commandJson, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err; err.error = QString::fromUtf8(e.what()); return err;
    } catch (...) {
        QueryResult err; err.error = trText(QStringLiteral("执行向量数据库 DBA 命令时发生未知错误")); return err;
    }
}

} // namespace quesail
