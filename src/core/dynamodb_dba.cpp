// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dynamodb_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

qint64 clampInt64(qint64 value, qint64 minVal, qint64 maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

QString compactJson(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QJsonObject parseJsonObjectStrict(const QString &text, const QString &label) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        fail(trText(QStringLiteral("%1 必须是有效的 JSON 对象。")).arg(label));
    }
    return doc.object();
}

QJsonArray parseJsonArrayStrict(const QString &text, const QString &label) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) {
        fail(trText(QStringLiteral("%1 必须是有效的 JSON 数组。")).arg(label));
    }
    return doc.array();
}

QString appendRegionArg(const QString &region) {
    const QString clean = dynamoDbaValidateRegion(region);
    if (clean.isEmpty())
        return {};
    return QStringLiteral(" --region %1").arg(dynamoDbaShellQuoteArg(clean));
}

QString formatEpochIso(const QJsonValue &val) {
    if (val.isString())
        return val.toString();
    if (!val.isDouble())
        return {};
    const double secs = val.toDouble();
    if (!std::isfinite(secs) || secs <= 0.0)
        return {};
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(secs * 1000.0)).toUTC();
    return dt.toString(Qt::ISODate);
}

QString validateBillingMode(const QString &mode) {
    const QString upper = mode.trimmed().toUpper();
    if (upper == QLatin1String("PAY_PER_REQUEST") || upper == QLatin1String("PROVISIONED"))
        return upper;
    fail(trText(QStringLiteral("计费模式仅支持 PAY_PER_REQUEST 或 PROVISIONED。")));
}

QString validateProjectionType(const QString &projectionType) {
    const QString upper = projectionType.trimmed().toUpper();
    if (upper.isEmpty())
        return QStringLiteral("ALL");
    if (upper == QLatin1String("ALL") || upper == QLatin1String("KEYS_ONLY") || upper == QLatin1String("INCLUDE"))
        return upper;
    fail(trText(QStringLiteral("投影类型仅支持 ALL、KEYS_ONLY 或 INCLUDE。")));
}

QString validateStreamViewType(const QString &viewType) {
    const QString upper = viewType.trimmed().toUpper();
    const QStringList allowed = QStringList{
        QStringLiteral("KEYS_ONLY"),
        QStringLiteral("NEW_IMAGE"),
        QStringLiteral("OLD_IMAGE"),
        QStringLiteral("NEW_AND_OLD_IMAGES")
    };
    if (allowed.contains(upper))
        return upper;
    fail(trText(QStringLiteral("Streams 视图类型无效：%1")).arg(viewType));
}

void ensureAttrDef(QJsonArray &attrDefs, QHash<QString, QString> &seenTypes,
                   const QString &rawName, const QString &rawType) {
    const QString name = dynamoDbaValidateAttributeName(rawName);
    const QString type = dynamoDbaValidateKeyType(rawType);
    if (seenTypes.contains(name)) {
        if (seenTypes.value(name) != type) {
            fail(trText(QStringLiteral("属性 %1 的类型冲突（%2 与 %3）。"))
                     .arg(name, seenTypes.value(name), type));
        }
        return;
    }
    seenTypes.insert(name, type);
    QJsonObject def{{QStringLiteral("AttributeName"), name}, {QStringLiteral("AttributeType"), type}};
    attrDefs.append(def);
}

QJsonObject buildKeySchemaEntry(const QString &name, const QString &keyType) {
    return QJsonObject{{QStringLiteral("AttributeName"), name}, {QStringLiteral("KeyType"), keyType}};
}

QJsonObject buildTypedScalarValue(const QString &type, const QString &rawValue, const QString &label) {
    const QString cleanType = dynamoDbaValidateKeyType(type);
    if (rawValue.isEmpty())
        fail(trText(QStringLiteral("%1 不能为空。")).arg(label));
    if (cleanType == QLatin1String("N")) {
        static const QRegularExpression numRe(QStringLiteral(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee][+-]?[0-9]+)?\z)"));
        if (!numRe.match(rawValue.trimmed()).hasMatch())
            fail(trText(QStringLiteral("%1 不是有效的 DynamoDB 数值（N）。")).arg(label));
        QJsonObject v{{QStringLiteral("N"), rawValue.trimmed()}};
        return v;
    }
    if (cleanType == QLatin1String("B")) {
        const QByteArray raw = rawValue.trimmed().toLatin1();
        const auto decoded = QByteArray::fromBase64Encoding(raw, QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded || decoded.decoded.toBase64() != raw)
            fail(trText(QStringLiteral("%1 必须是有效的标准 Base64（B）。")).arg(label));
        return QJsonObject{{QStringLiteral("B"), rawValue.trimmed()}};
    }
    return QJsonObject{{QStringLiteral("S"), rawValue}};
}

QJsonObject buildProjectionObject(const DynamoDbaIndexSpec &idx) {
    const QString projType = validateProjectionType(idx.projectionType);
    QJsonObject proj;
    proj.insert(QStringLiteral("ProjectionType"), projType);
    if (projType == QLatin1String("INCLUDE")) {
        QJsonArray nonKeys;
        for (int i = 0; i < int(idx.nonKeyAttributes.size()); ++i) {
            const QString a = idx.nonKeyAttributes.at(i).trimmed();
            if (!a.isEmpty())
                nonKeys.append(dynamoDbaValidateAttributeName(a));
        }
        if (nonKeys.isEmpty())
            fail(trText(QStringLiteral("索引 %1 使用 INCLUDE 投影时必须指定至少一个非键属性。")).arg(idx.indexName));
        proj.insert(QStringLiteral("NonKeyAttributes"), nonKeys);
    }
    return proj;
}

void mergeJsonObject(QJsonObject &target, const QString &jsonText, const QString &label) {
    if (jsonText.trimmed().isEmpty())
        return;
    const QJsonObject extra = parseJsonObjectStrict(jsonText, label);
    for (auto it = extra.constBegin(); it != extra.constEnd(); ++it)
        target.insert(it.key(), it.value());
}

DynamoDbaIndexSpec parseIndexObject(const QJsonObject &obj,
                                    const QHash<QString, QString> &attrTypes,
                                    bool isLocal) {
    DynamoDbaIndexSpec spec;
    spec.indexName = obj.value(QStringLiteral("IndexName")).toString();
    spec.isLocal = isLocal;
    spec.status = obj.value(QStringLiteral("IndexStatus")).toString();
    spec.itemCount = jsonInteger(obj.value(QStringLiteral("ItemCount")), 0);
    spec.sizeBytes = jsonInteger(obj.value(QStringLiteral("IndexSizeBytes")), 0);

    const QJsonArray keys = obj.value(QStringLiteral("KeySchema")).toArray();
    for (int i = 0; i < int(keys.size()); ++i) {
        const QJsonObject k = keys.at(i).toObject();
        const QString attr = k.value(QStringLiteral("AttributeName")).toString();
        const QString kt = k.value(QStringLiteral("KeyType")).toString();
        if (kt == QLatin1String("HASH")) {
            spec.partitionKey = attr;
            spec.partitionType = attrTypes.value(attr, QStringLiteral("S"));
        } else if (kt == QLatin1String("RANGE")) {
            spec.sortKey = attr;
            spec.sortType = attrTypes.value(attr, QStringLiteral("S"));
        }
    }

    const QJsonObject proj = obj.value(QStringLiteral("Projection")).toObject();
    spec.projectionType = proj.value(QStringLiteral("ProjectionType")).toString();
    const QJsonArray nonKeys = proj.value(QStringLiteral("NonKeyAttributes")).toArray();
    for (int i = 0; i < int(nonKeys.size()); ++i)
        spec.nonKeyAttributes.append(nonKeys.at(i).toString());

    const QJsonObject throughput = obj.value(QStringLiteral("ProvisionedThroughput")).toObject();
    spec.readCapacityUnits = jsonInteger(throughput.value(QStringLiteral("ReadCapacityUnits")), 0);
    spec.writeCapacityUnits = jsonInteger(throughput.value(QStringLiteral("WriteCapacityUnits")), 0);
    return spec;
}

} // namespace

// ---------------------------------------------------------------------------
// Validation & Shell Helpers
// ---------------------------------------------------------------------------

QString dynamoDbaValidateTableName(const QString &tableName) {
    const QString name = tableName.trimmed();
    static const QRegularExpression valid(QStringLiteral(R"(\A[A-Za-z0-9_.-]{3,255}\z)"));
    if (!valid.match(name).hasMatch()) {
        fail(trText(QStringLiteral("DynamoDB 表名或索引名须为 3 至 255 个字母、数字、点、连字符或下划线。")));
    }
    return name;
}

QString dynamoDbaValidateAttributeName(const QString &attrName) {
    const QString name = attrName.trimmed();
    if (name.isEmpty() || name.toUtf8().size() > 255 || name.contains(QChar(0))) {
        fail(trText(QStringLiteral("DynamoDB 属性名无效（不能为空且不超过 255 字节）。")));
    }
    return name;
}

QString dynamoDbaValidateKeyType(const QString &type) {
    const QString upper = type.trimmed().toUpper();
    if (upper == QLatin1String("S") || upper == QLatin1String("N") || upper == QLatin1String("B"))
        return upper;
    fail(trText(QStringLiteral("DynamoDB 键类型仅支持 S、N 或 B。")));
}

QString dynamoDbaValidateRegion(const QString &region) {
    const QString clean = region.trimmed();
    if (clean.isEmpty())
        return {};
    static const QRegularExpression regionRe(QStringLiteral(R"(\A[a-z]{2}(?:-[a-z]+)+-[0-9]{1,2}\z)"));
    if (!regionRe.match(clean).hasMatch()) {
        fail(trText(QStringLiteral("AWS 区域格式无效：%1")).arg(clean));
    }
    return clean;
}

QString dynamoDbaShellQuoteArg(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QStringLiteral("'%1'").arg(out);
}

// ---------------------------------------------------------------------------
// 1. Table Description & GSI / LSI Designer
// ---------------------------------------------------------------------------

QString dynamoDbaBuildListTablesCommand(int limit, const QString &after) {
    QJsonObject cmd{{QStringLiteral("operation"), QStringLiteral("tables")}, {QStringLiteral("limit"), int(clampInt64(limit, 1, 100))}};
    if (!after.trimmed().isEmpty()) cmd.insert(QStringLiteral("after"), dynamoDbaValidateTableName(after));
    return compactJson(cmd);
}

QString dynamoDbaBuildDescribeTableCommand(const QString &tableName) {
    return compactJson(QJsonObject{{QStringLiteral("operation"), QStringLiteral("describe")},
                                   {QStringLiteral("table"), dynamoDbaValidateTableName(tableName)}});
}

QString dynamoDbaBuildCreateTableCommand(const DynamoDbaCreateTableSpec &spec) {
    const QString table = dynamoDbaValidateTableName(spec.tableName);
    const QString pk = dynamoDbaValidateAttributeName(spec.partitionKey);
    const QString pkType = dynamoDbaValidateKeyType(spec.partitionType);
    QJsonObject cmd{{QStringLiteral("operation"), QStringLiteral("createTable")},
                    {QStringLiteral("table"), table},
                    {QStringLiteral("partition"), QJsonObject{{QStringLiteral("name"), pk}, {QStringLiteral("type"), pkType}}}};
    if (!spec.sortKey.trimmed().isEmpty()) {
        const QString sk = dynamoDbaValidateAttributeName(spec.sortKey);
        const QString skType = dynamoDbaValidateKeyType(spec.sortType);
        if (sk == pk) fail(trText(QStringLiteral("排序键名称不能与分区键相同。")));
        cmd.insert(QStringLiteral("sort"), QJsonObject{{QStringLiteral("name"), sk}, {QStringLiteral("type"), skType}});
    }
    if (spec.deletionProtection) cmd.insert(QStringLiteral("protectDeletion"), true);
    return compactJson(cmd);
}

QString dynamoDbaBuildUpdateTableProtectionCommand(const QString &tableName, const QString &tableId, bool protectDeletion) {
    const QString table = dynamoDbaValidateTableName(tableName);
    const QString tid = tableId.trimmed();
    if (tid.isEmpty()) fail(trText(QStringLiteral("更新表属性需要先加载表定义以获取 TableId。")));
    return compactJson(QJsonObject{{QStringLiteral("operation"), QStringLiteral("updateTable")},
                                   {QStringLiteral("table"), table},
                                   {QStringLiteral("tableId"), tid},
                                   {QStringLiteral("protectDeletion"), protectDeletion}});
}

QString dynamoDbaBuildDeleteTableCommand(const QString &tableName, const QString &tableId, const QString &confirmTableName) {
    const QString table = dynamoDbaValidateTableName(tableName);
    const QString tid = tableId.trimmed();
    if (tid.isEmpty()) fail(trText(QStringLiteral("删除表需要先加载表定义以获取 TableId。")));
    if (confirmTableName.trimmed() != table) fail(trText(QStringLiteral("请输入完整表名确认删除操作。")));
    return compactJson(QJsonObject{{QStringLiteral("operation"), QStringLiteral("deleteTable")},
                                   {QStringLiteral("table"), table},
                                   {QStringLiteral("tableId"), tid},
                                   {QStringLiteral("confirm"), table}});
}

QString dynamoDbaBuildCreateTableAwsPayload(const DynamoDbaCreateTableSpec &spec) {
    const QString table = dynamoDbaValidateTableName(spec.tableName);
    const QString pk = dynamoDbaValidateAttributeName(spec.partitionKey);
    const QString pkType = dynamoDbaValidateKeyType(spec.partitionType);
    const QString mode = validateBillingMode(spec.billingMode);

    QJsonArray attrDefs;
    QHash<QString, QString> seenTypes;
    QJsonArray keySchema;
    ensureAttrDef(attrDefs, seenTypes, pk, pkType);
    keySchema.append(buildKeySchemaEntry(pk, QStringLiteral("HASH")));

    if (!spec.sortKey.trimmed().isEmpty()) {
        const QString sk = dynamoDbaValidateAttributeName(spec.sortKey);
        const QString skType = dynamoDbaValidateKeyType(spec.sortType);
        if (sk == pk)
            fail(trText(QStringLiteral("排序键名称不能与分区键相同。")));
        ensureAttrDef(attrDefs, seenTypes, sk, skType);
        keySchema.append(buildKeySchemaEntry(sk, QStringLiteral("RANGE")));
    }

    QJsonObject payload;
    payload.insert(QStringLiteral("TableName"), table);
    payload.insert(QStringLiteral("BillingMode"), mode);

    if (mode == QLatin1String("PROVISIONED")) {
        QJsonObject pt;
        pt.insert(QStringLiteral("ReadCapacityUnits"), clampInt64(spec.readCapacityUnits, 1, 40000));
        pt.insert(QStringLiteral("WriteCapacityUnits"), clampInt64(spec.writeCapacityUnits, 1, 40000));
        payload.insert(QStringLiteral("ProvisionedThroughput"), pt);
    }

    QSet<QString> seenIndexes;
    if (!spec.gsis.isEmpty()) {
        QJsonArray gsiArr;
        for (int i = 0; i < int(spec.gsis.size()); ++i) {
            const DynamoDbaIndexSpec &idx = spec.gsis.at(i);
            const QString idxName = dynamoDbaValidateTableName(idx.indexName);
            if (seenIndexes.contains(idxName))
                fail(trText(QStringLiteral("索引名称重复：%1")).arg(idxName));
            seenIndexes.insert(idxName);

            const QString gPk = dynamoDbaValidateAttributeName(idx.partitionKey);
            const QString gPkType = dynamoDbaValidateKeyType(idx.partitionType);
            ensureAttrDef(attrDefs, seenTypes, gPk, gPkType);

            QJsonArray idxKeys;
            idxKeys.append(buildKeySchemaEntry(gPk, QStringLiteral("HASH")));
            if (!idx.sortKey.trimmed().isEmpty()) {
                const QString gSk = dynamoDbaValidateAttributeName(idx.sortKey);
                const QString gSkType = dynamoDbaValidateKeyType(idx.sortType);
                if (gSk == gPk)
                    fail(trText(QStringLiteral("GSI %1 的排序键不能与分区键相同。")).arg(idxName));
                ensureAttrDef(attrDefs, seenTypes, gSk, gSkType);
                idxKeys.append(buildKeySchemaEntry(gSk, QStringLiteral("RANGE")));
            }

            QJsonObject gsiObj;
            gsiObj.insert(QStringLiteral("IndexName"), idxName);
            gsiObj.insert(QStringLiteral("KeySchema"), idxKeys);
            gsiObj.insert(QStringLiteral("Projection"), buildProjectionObject(idx));
            if (mode == QLatin1String("PROVISIONED")) {
                QJsonObject pt;
                pt.insert(QStringLiteral("ReadCapacityUnits"), clampInt64(idx.readCapacityUnits, 1, 40000));
                pt.insert(QStringLiteral("WriteCapacityUnits"), clampInt64(idx.writeCapacityUnits, 1, 40000));
                gsiObj.insert(QStringLiteral("ProvisionedThroughput"), pt);
            }
            gsiArr.append(gsiObj);
        }
        payload.insert(QStringLiteral("GlobalSecondaryIndexes"), gsiArr);
    }

    if (!spec.lsis.isEmpty()) {
        if (spec.sortKey.trimmed().isEmpty())
            fail(trText(QStringLiteral("定义本地二级索引（LSI）时，主表必须包含排序键。")));
        QJsonArray lsiArr;
        for (int i = 0; i < int(spec.lsis.size()); ++i) {
            const DynamoDbaIndexSpec &idx = spec.lsis.at(i);
            const QString idxName = dynamoDbaValidateTableName(idx.indexName);
            if (seenIndexes.contains(idxName))
                fail(trText(QStringLiteral("索引名称重复：%1")).arg(idxName));
            seenIndexes.insert(idxName);

            const QString lSk = dynamoDbaValidateAttributeName(idx.sortKey);
            const QString lSkType = dynamoDbaValidateKeyType(idx.sortType);
            if (lSk == pk)
                fail(trText(QStringLiteral("LSI %1 的排序键不能与主表分区键相同。")).arg(idxName));
            ensureAttrDef(attrDefs, seenTypes, lSk, lSkType);

            QJsonArray idxKeys;
            idxKeys.append(buildKeySchemaEntry(pk, QStringLiteral("HASH")));
            idxKeys.append(buildKeySchemaEntry(lSk, QStringLiteral("RANGE")));

            QJsonObject lsiObj;
            lsiObj.insert(QStringLiteral("IndexName"), idxName);
            lsiObj.insert(QStringLiteral("KeySchema"), idxKeys);
            lsiObj.insert(QStringLiteral("Projection"), buildProjectionObject(idx));
            lsiArr.append(lsiObj);
        }
        payload.insert(QStringLiteral("LocalSecondaryIndexes"), lsiArr);
    }

    payload.insert(QStringLiteral("AttributeDefinitions"), attrDefs);
    payload.insert(QStringLiteral("KeySchema"), keySchema);
    if (spec.deletionProtection)
        payload.insert(QStringLiteral("DeletionProtectionEnabled"), true);
    return compactJson(payload);
}

QString dynamoDbaBuildCreateTableCli(const DynamoDbaCreateTableSpec &spec, const QString &region) {
    const QString payload = dynamoDbaBuildCreateTableAwsPayload(spec);
    return QStringLiteral("aws dynamodb create-table --cli-input-json %1%2")
        .arg(dynamoDbaShellQuoteArg(payload), appendRegionArg(region));
}

QStringList dynamoDbaParseTableList(const QueryResult &result) {
    QStringList names;
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        if (row.isEmpty())
            continue;
        const QString name = row.at(0).toString().trimmed();
        if (!name.isEmpty())
            names.append(name);
    }
    return names;
}

DynamoDbaTableDescription dynamoDbaParseTableDescription(const QueryResult &result) {
    if (result.rows.isEmpty())
        return {};
    const auto &row = result.rows.at(0);
    // dynamoOperation("describe") returns columns: [表, 标识, 定义]
    if (row.size() >= 3 && row.at(2).toString().trimmed().startsWith(QLatin1Char('{'))) {
        DynamoDbaTableDescription desc = dynamoDbaParseTableDescriptionJson(row.at(2).toString());
        if (desc.tableId.isEmpty())
            desc.tableId = row.at(1).toString().trimmed();
        return desc;
    }
    if (!row.isEmpty())
        return dynamoDbaParseTableDescriptionJson(row.at(0).toString());
    return {};
}

DynamoDbaTableDescription dynamoDbaParseTableDescriptionJson(const QString &jsonText) {
    DynamoDbaTableDescription desc;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return desc;

    QJsonObject obj = doc.object();
    if (obj.contains(QStringLiteral("Table")) && obj.value(QStringLiteral("Table")).isObject())
        obj = obj.value(QStringLiteral("Table")).toObject();

    desc.tableName = obj.value(QStringLiteral("TableName")).toString();
    desc.tableId = obj.value(QStringLiteral("TableId")).toString();
    desc.tableArn = obj.value(QStringLiteral("TableArn")).toString();
    desc.status = obj.value(QStringLiteral("TableStatus")).toString();
    desc.itemCount = jsonInteger(obj.value(QStringLiteral("ItemCount")), 0);
    desc.sizeBytes = jsonInteger(obj.value(QStringLiteral("TableSizeBytes")), 0);
    desc.deletionProtection = obj.value(QStringLiteral("DeletionProtectionEnabled")).toBool(false);
    desc.latestStreamArn = obj.value(QStringLiteral("LatestStreamArn")).toString();
    desc.creationDateTime = formatEpochIso(obj.value(QStringLiteral("CreationDateTime")));

    const QJsonObject billingSummary = obj.value(QStringLiteral("BillingModeSummary")).toObject();
    desc.billingMode = billingSummary.value(QStringLiteral("BillingMode")).toString();
    const QJsonObject pt = obj.value(QStringLiteral("ProvisionedThroughput")).toObject();
    desc.readCapacityUnits = jsonInteger(pt.value(QStringLiteral("ReadCapacityUnits")), 0);
    desc.writeCapacityUnits = jsonInteger(pt.value(QStringLiteral("WriteCapacityUnits")), 0);
    if (desc.billingMode.isEmpty()) {
        desc.billingMode = (desc.readCapacityUnits > 0 || desc.writeCapacityUnits > 0)
            ? QStringLiteral("PROVISIONED") : QStringLiteral("PAY_PER_REQUEST");
    }

    const QJsonObject streamSpec = obj.value(QStringLiteral("StreamSpecification")).toObject();
    desc.streamEnabled = streamSpec.value(QStringLiteral("StreamEnabled")).toBool(false);
    desc.streamViewType = streamSpec.value(QStringLiteral("StreamViewType")).toString();

    QHash<QString, QString> attrTypes;
    const QJsonArray defs = obj.value(QStringLiteral("AttributeDefinitions")).toArray();
    for (int i = 0; i < int(defs.size()); ++i) {
        const QJsonObject d = defs.at(i).toObject();
        attrTypes.insert(d.value(QStringLiteral("AttributeName")).toString(),
                         d.value(QStringLiteral("AttributeType")).toString());
    }

    const QJsonArray keys = obj.value(QStringLiteral("KeySchema")).toArray();
    for (int i = 0; i < int(keys.size()); ++i) {
        const QJsonObject k = keys.at(i).toObject();
        DynamoDbaKeyAttr ka;
        ka.name = k.value(QStringLiteral("AttributeName")).toString();
        ka.type = attrTypes.value(ka.name, QStringLiteral("S"));
        desc.keySchema.append(ka);
    }

    const QJsonArray gsis = obj.value(QStringLiteral("GlobalSecondaryIndexes")).toArray();
    for (int i = 0; i < int(gsis.size()); ++i)
        desc.gsis.append(parseIndexObject(gsis.at(i).toObject(), attrTypes, false));

    const QJsonArray lsis = obj.value(QStringLiteral("LocalSecondaryIndexes")).toArray();
    for (int i = 0; i < int(lsis.size()); ++i)
        desc.lsis.append(parseIndexObject(lsis.at(i).toObject(), attrTypes, true));

    desc.valid = !desc.tableName.isEmpty();
    return desc;
}

// ---------------------------------------------------------------------------
// 2. Visual Query / Scan & PartiQL Builders
// ---------------------------------------------------------------------------

QString dynamoDbaKeyOpName(DynamoDbaKeyOp op) {
    switch (op) {
    case DynamoDbaKeyOp::Eq: return QStringLiteral("=");
    case DynamoDbaKeyOp::Lt: return QStringLiteral("<");
    case DynamoDbaKeyOp::Le: return QStringLiteral("<=");
    case DynamoDbaKeyOp::Gt: return QStringLiteral(">");
    case DynamoDbaKeyOp::Ge: return QStringLiteral(">=");
    case DynamoDbaKeyOp::Between: return QStringLiteral("BETWEEN");
    case DynamoDbaKeyOp::BeginsWith: return QStringLiteral("begins_with");
    }
    return QStringLiteral("=");
}

DynamoDbaKeyOp dynamoDbaKeyOpFromName(const QString &name) {
    const QString s = name.trimmed().toLower();
    if (s == QLatin1String("<")) return DynamoDbaKeyOp::Lt;
    if (s == QLatin1String("<=")) return DynamoDbaKeyOp::Le;
    if (s == QLatin1String(">")) return DynamoDbaKeyOp::Gt;
    if (s == QLatin1String(">=")) return DynamoDbaKeyOp::Ge;
    if (s == QLatin1String("between")) return DynamoDbaKeyOp::Between;
    if (s == QLatin1String("begins_with")) return DynamoDbaKeyOp::BeginsWith;
    return DynamoDbaKeyOp::Eq;
}

QString dynamoDbaBuildQueryCommand(const DynamoDbaQuerySpec &spec) {
    const QString table = dynamoDbaValidateTableName(spec.tableName);
    const QString pk = dynamoDbaValidateAttributeName(spec.partitionKey);

    QJsonObject names;
    QJsonObject values;
    mergeJsonObject(names, spec.extraNamesJson, QStringLiteral("ExpressionAttributeNames"));
    mergeJsonObject(values, spec.extraValuesJson, QStringLiteral("ExpressionAttributeValues"));

    names.insert(QStringLiteral("#pk"), pk);
    values.insert(QStringLiteral(":pk"), buildTypedScalarValue(spec.partitionType, spec.partitionValue, QStringLiteral("分区键值")));
    QString condition = QStringLiteral("#pk = :pk");

    if (!spec.sortKey.trimmed().isEmpty() && !spec.sortValue.isEmpty()) {
        const QString sk = dynamoDbaValidateAttributeName(spec.sortKey);
        names.insert(QStringLiteral("#sk"), sk);
        values.insert(QStringLiteral(":sk"), buildTypedScalarValue(spec.sortType, spec.sortValue, QStringLiteral("排序键值")));
        switch (spec.sortOp) {
        case DynamoDbaKeyOp::Eq:
            condition += QStringLiteral(" AND #sk = :sk");
            break;
        case DynamoDbaKeyOp::Lt:
            condition += QStringLiteral(" AND #sk < :sk");
            break;
        case DynamoDbaKeyOp::Le:
            condition += QStringLiteral(" AND #sk <= :sk");
            break;
        case DynamoDbaKeyOp::Gt:
            condition += QStringLiteral(" AND #sk > :sk");
            break;
        case DynamoDbaKeyOp::Ge:
            condition += QStringLiteral(" AND #sk >= :sk");
            break;
        case DynamoDbaKeyOp::Between:
            values.insert(QStringLiteral(":sk2"), buildTypedScalarValue(spec.sortType, spec.sortValueEnd, QStringLiteral("排序键结束值")));
            condition += QStringLiteral(" AND #sk BETWEEN :sk AND :sk2");
            break;
        case DynamoDbaKeyOp::BeginsWith:
            if (dynamoDbaValidateKeyType(spec.sortType) == QLatin1String("N"))
                fail(trText(QStringLiteral("数值类型（N）的排序键不支持 begins_with。")));
            condition += QStringLiteral(" AND begins_with(#sk, :sk)");
            break;
        }
    }

    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("query"));
    cmd.insert(QStringLiteral("table"), table);
    cmd.insert(QStringLiteral("condition"), condition);
    cmd.insert(QStringLiteral("names"), names);
    cmd.insert(QStringLiteral("values"), values);
    cmd.insert(QStringLiteral("ascending"), spec.scanIndexForward);
    cmd.insert(QStringLiteral("limit"), int(clampInt64(spec.limit, 1, 1000)));
    if (!spec.indexName.trimmed().isEmpty())
        cmd.insert(QStringLiteral("index"), dynamoDbaValidateTableName(spec.indexName));
    if (!spec.filterExpression.trimmed().isEmpty())
        cmd.insert(QStringLiteral("filter"), spec.filterExpression.trimmed());
    if (!spec.cursorJson.trimmed().isEmpty())
        cmd.insert(QStringLiteral("cursor"), parseJsonObjectStrict(spec.cursorJson, QStringLiteral("cursor")));
    return compactJson(cmd);
}

QString dynamoDbaBuildScanCommand(const DynamoDbaScanSpec &spec) {
    const QString table = dynamoDbaValidateTableName(spec.tableName);
    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("scan"));
    cmd.insert(QStringLiteral("table"), table);
    cmd.insert(QStringLiteral("limit"), int(clampInt64(spec.limit, 1, 1000)));
    if (!spec.indexName.trimmed().isEmpty())
        cmd.insert(QStringLiteral("index"), dynamoDbaValidateTableName(spec.indexName));
    if (!spec.filterExpression.trimmed().isEmpty())
        cmd.insert(QStringLiteral("filter"), spec.filterExpression.trimmed());
    if (!spec.extraNamesJson.trimmed().isEmpty())
        cmd.insert(QStringLiteral("names"), parseJsonObjectStrict(spec.extraNamesJson, QStringLiteral("ExpressionAttributeNames")));
    if (!spec.extraValuesJson.trimmed().isEmpty())
        cmd.insert(QStringLiteral("values"), parseJsonObjectStrict(spec.extraValuesJson, QStringLiteral("ExpressionAttributeValues")));
    if (!spec.cursorJson.trimmed().isEmpty())
        cmd.insert(QStringLiteral("cursor"), parseJsonObjectStrict(spec.cursorJson, QStringLiteral("cursor")));
    return compactJson(cmd);
}

QString dynamoDbaBuildQueryCli(const DynamoDbaQuerySpec &spec, const QString &region) {
    const QJsonObject cmd = parseJsonObjectStrict(dynamoDbaBuildQueryCommand(spec), QStringLiteral("Query"));
    QStringList parts = QStringList{
        QStringLiteral("aws dynamodb query"),
        QStringLiteral("--table-name %1").arg(dynamoDbaShellQuoteArg(cmd.value(QStringLiteral("table")).toString())),
        QStringLiteral("--key-condition-expression %1").arg(dynamoDbaShellQuoteArg(cmd.value(QStringLiteral("condition")).toString())),
        QStringLiteral("--expression-attribute-names %1").arg(dynamoDbaShellQuoteArg(compactJson(cmd.value(QStringLiteral("names")).toObject()))),
        QStringLiteral("--expression-attribute-values %1").arg(dynamoDbaShellQuoteArg(compactJson(cmd.value(QStringLiteral("values")).toObject()))),
        QStringLiteral("--limit %1").arg(jsonInteger(cmd.value(QStringLiteral("limit")), 100))
    };
    if (cmd.contains(QStringLiteral("index")))
        parts.append(QStringLiteral("--index-name %1").arg(dynamoDbaShellQuoteArg(cmd.value(QStringLiteral("index")).toString())));
    if (cmd.contains(QStringLiteral("filter")))
        parts.append(QStringLiteral("--filter-expression %1").arg(dynamoDbaShellQuoteArg(cmd.value(QStringLiteral("filter")).toString())));
    if (!spec.projectionExpression.trimmed().isEmpty())
        parts.append(QStringLiteral("--projection-expression %1").arg(dynamoDbaShellQuoteArg(spec.projectionExpression.trimmed())));
    if (spec.consistentRead)
        parts.append(QStringLiteral("--consistent-read"));
    if (!spec.scanIndexForward)
        parts.append(QStringLiteral("--no-scan-index-forward"));
    const QString reg = appendRegionArg(region);
    if (!reg.isEmpty())
        parts.append(reg.trimmed());
    return parts.join(QLatin1Char(' '));
}

QString dynamoDbaBuildScanCli(const DynamoDbaScanSpec &spec, const QString &region) {
    const QJsonObject cmd = parseJsonObjectStrict(dynamoDbaBuildScanCommand(spec), QStringLiteral("Scan"));
    QStringList parts = QStringList{
        QStringLiteral("aws dynamodb scan"),
        QStringLiteral("--table-name %1").arg(dynamoDbaShellQuoteArg(cmd.value(QStringLiteral("table")).toString())),
        QStringLiteral("--limit %1").arg(jsonInteger(cmd.value(QStringLiteral("limit")), 100))
    };
    if (cmd.contains(QStringLiteral("index")))
        parts.append(QStringLiteral("--index-name %1").arg(dynamoDbaShellQuoteArg(cmd.value(QStringLiteral("index")).toString())));
    if (cmd.contains(QStringLiteral("filter")))
        parts.append(QStringLiteral("--filter-expression %1").arg(dynamoDbaShellQuoteArg(cmd.value(QStringLiteral("filter")).toString())));
    if (cmd.contains(QStringLiteral("names")))
        parts.append(QStringLiteral("--expression-attribute-names %1").arg(dynamoDbaShellQuoteArg(compactJson(cmd.value(QStringLiteral("names")).toObject()))));
    if (cmd.contains(QStringLiteral("values")))
        parts.append(QStringLiteral("--expression-attribute-values %1").arg(dynamoDbaShellQuoteArg(compactJson(cmd.value(QStringLiteral("values")).toObject()))));
    if (!spec.projectionExpression.trimmed().isEmpty())
        parts.append(QStringLiteral("--projection-expression %1").arg(dynamoDbaShellQuoteArg(spec.projectionExpression.trimmed())));
    if (spec.consistentRead)
        parts.append(QStringLiteral("--consistent-read"));
    const QString reg = appendRegionArg(region);
    if (!reg.isEmpty())
        parts.append(reg.trimmed());
    return parts.join(QLatin1Char(' '));
}

QString dynamoDbaBuildPartiqlCommand(const QString &statement,
                                     int limit,
                                     const QString &parametersJson,
                                     const QString &nextToken) {
    const QString stmt = statement.trimmed();
    if (stmt.isEmpty())
        fail(trText(QStringLiteral("PartiQL 语句不能为空。")));
    if (!stmt.toUpper().startsWith(QStringLiteral("SELECT")))
        fail(trText(QStringLiteral("Quesail 在线执行仅支持只读 PartiQL SELECT 语句。")));
    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("partiql"));
    cmd.insert(QStringLiteral("statement"), stmt);
    cmd.insert(QStringLiteral("limit"), int(clampInt64(limit, 1, 1000)));
    if (!parametersJson.trimmed().isEmpty())
        cmd.insert(QStringLiteral("parameters"), parseJsonArrayStrict(parametersJson, QStringLiteral("parameters")));
    if (!nextToken.trimmed().isEmpty())
        cmd.insert(QStringLiteral("next"), nextToken.trimmed());
    return compactJson(cmd);
}

QString dynamoDbaBuildPartiqlTemplate(const QString &templateId,
                                      const QString &tableName,
                                      const QString &partitionKey,
                                      const QString &sortKey) {
    const QString table = dynamoDbaValidateTableName(tableName);
    const QString pk = partitionKey.trimmed().isEmpty() ? QStringLiteral("pk") : dynamoDbaValidateAttributeName(partitionKey);
    const QString sk = sortKey.trimmed().isEmpty() ? QStringLiteral("sk") : dynamoDbaValidateAttributeName(sortKey);
    if (templateId == QLatin1String("selectByPk")) {
        return QStringLiteral("SELECT * FROM \"%1\" WHERE \"%2\" = 'example-pk'").arg(table, pk);
    }
    if (templateId == QLatin1String("selectByPkSk")) {
        return QStringLiteral("SELECT * FROM \"%1\" WHERE \"%2\" = 'example-pk' AND begins_with(\"%3\", 'PREFIX#')")
            .arg(table, pk, sk);
    }
    if (templateId == QLatin1String("selectContains")) {
        return QStringLiteral("SELECT * FROM \"%1\" WHERE contains(\"status\", 'ACTIVE')").arg(table);
    }
    if (templateId == QLatin1String("selectIndex")) {
        return QStringLiteral("SELECT * FROM \"%1\".\"your-gsi-name\" WHERE \"%2\" = 'example-value'").arg(table, pk);
    }
    if (templateId == QLatin1String("selectOrdered")) {
        return QStringLiteral("SELECT * FROM \"%1\" WHERE \"%2\" = 'example-pk' ORDER BY \"%3\" DESC").arg(table, pk, sk);
    }
    return QStringLiteral("SELECT * FROM \"%1\"").arg(table);
}

// ---------------------------------------------------------------------------
// 3. Item CRUD & JSONL Export / Import
// ---------------------------------------------------------------------------

QString dynamoDbaBuildGetItemCommand(const QString &tableName, const QString &keyJson) {
    return compactJson(QJsonObject{{QStringLiteral("operation"), QStringLiteral("getItem")},
                                   {QStringLiteral("table"), dynamoDbaValidateTableName(tableName)},
                                   {QStringLiteral("key"), parseJsonObjectStrict(keyJson, QStringLiteral("key"))}});
}

QString dynamoDbaBuildInsertItemCommand(const QString &tableName, const QString &tableId, const QString &itemJson) {
    const QString table = dynamoDbaValidateTableName(tableName);
    const QString tid = tableId.trimmed();
    if (tid.isEmpty()) fail(trText(QStringLiteral("新增数据项需要先加载表定义以获取 TableId。")));
    return compactJson(QJsonObject{{QStringLiteral("operation"), QStringLiteral("insertItem")},
                                   {QStringLiteral("table"), table}, {QStringLiteral("tableId"), tid},
                                   {QStringLiteral("item"), parseJsonObjectStrict(itemJson, QStringLiteral("item"))}});
}

QString dynamoDbaBuildUpdateItemCommand(const QString &tableName, const QString &tableId,
                                        const QString &keyJson, const QString &originalJson, const QString &itemJson) {
    const QString table = dynamoDbaValidateTableName(tableName);
    const QString tid = tableId.trimmed();
    if (tid.isEmpty()) fail(trText(QStringLiteral("更新数据项需要先加载表定义以获取 TableId。")));
    return compactJson(QJsonObject{{QStringLiteral("operation"), QStringLiteral("updateItem")},
                                   {QStringLiteral("table"), table}, {QStringLiteral("tableId"), tid},
                                   {QStringLiteral("key"), parseJsonObjectStrict(keyJson, QStringLiteral("key"))},
                                   {QStringLiteral("original"), parseJsonObjectStrict(originalJson, QStringLiteral("original"))},
                                   {QStringLiteral("item"), parseJsonObjectStrict(itemJson, QStringLiteral("item"))}});
}

QString dynamoDbaBuildDeleteItemCommand(const QString &tableName, const QString &tableId,
                                        const QString &keyJson, const QString &originalJson, const QString &confirmTableName) {
    const QString table = dynamoDbaValidateTableName(tableName);
    const QString tid = tableId.trimmed();
    if (tid.isEmpty()) fail(trText(QStringLiteral("删除数据项需要先加载表定义以获取 TableId。")));
    if (confirmTableName.trimmed() != table) fail(trText(QStringLiteral("请输入完整表名确认删除数据项。")));
    return compactJson(QJsonObject{{QStringLiteral("operation"), QStringLiteral("deleteItem")},
                                   {QStringLiteral("table"), table}, {QStringLiteral("tableId"), tid},
                                   {QStringLiteral("key"), parseJsonObjectStrict(keyJson, QStringLiteral("key"))},
                                   {QStringLiteral("original"), parseJsonObjectStrict(originalJson, QStringLiteral("original"))},
                                   {QStringLiteral("confirm"), table}});
}

QVector<DynamoDbaItemEntry> dynamoDbaParseItems(const QueryResult &result) {
    QVector<DynamoDbaItemEntry> items;
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DynamoDbaItemEntry entry;
        if (row.size() > 0)
            entry.keyJson = row.at(0).toString();
        if (row.size() > 1)
            entry.documentJson = row.at(1).toString();
        if (row.size() > 2)
            entry.attributeJson = row.at(2).toString();
        items.append(entry);
    }
    return items;
}

QString dynamoDbaExportItemsJsonl(const QVector<DynamoDbaItemEntry> &items, bool typedAttributes) {
    QStringList lines;
    for (int i = 0; i < int(items.size()); ++i) {
        const DynamoDbaItemEntry &item = items.at(i);
        const QString raw = typedAttributes ? item.attributeJson : item.documentJson;
        if (raw.trimmed().isEmpty())
            continue;
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject())
            lines.append(QString::fromUtf8(doc.toJson(QJsonDocument::Compact)));
        else
            lines.append(raw.trimmed());
    }
    return lines.join(QLatin1Char('\n'));
}

DynamoDbaJsonlParseResult dynamoDbaParseItemsJsonl(const QString &jsonlText, int maxItems) {
    DynamoDbaJsonlParseResult out;
    const int limit = int(clampInt64(maxItems, 1, 5000));
    const QStringList lines = jsonlText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty()) {
            out.skippedEmpty += 1;
            continue;
        }
        if (int(out.itemsJson.size()) >= limit) {
            out.errors.append(trText(QStringLiteral("已达到单次导入上限 %1 条，后续行已忽略。")).arg(limit));
            break;
        }
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(line.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            out.errors.append(trText(QStringLiteral("第 %1 行不是有效的 JSON 对象：%2")).arg(i + 1).arg(err.errorString()));
            continue;
        }
        out.itemsJson.append(QString::fromUtf8(doc.toJson(QJsonDocument::Compact)));
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. DBA: Billing Mode, Capacity Advisor & AWS CLI Generators
// ---------------------------------------------------------------------------

QString dynamoDbaBuildBillingModePayload(const DynamoDbaBillingSwitchSpec &spec) {
    const QString table = dynamoDbaValidateTableName(spec.tableName);
    const QString mode = validateBillingMode(spec.targetMode);
    QJsonObject payload;
    payload.insert(QStringLiteral("TableName"), table);
    payload.insert(QStringLiteral("BillingMode"), mode);

    if (mode == QLatin1String("PROVISIONED")) {
        QJsonObject pt;
        pt.insert(QStringLiteral("ReadCapacityUnits"), clampInt64(spec.readCapacityUnits, 1, 40000));
        pt.insert(QStringLiteral("WriteCapacityUnits"), clampInt64(spec.writeCapacityUnits, 1, 40000));
        payload.insert(QStringLiteral("ProvisionedThroughput"), pt);

        if (!spec.gsiUpdates.isEmpty()) {
            QJsonArray updates;
            for (int i = 0; i < int(spec.gsiUpdates.size()); ++i) {
                const DynamoDbaIndexSpec &idx = spec.gsiUpdates.at(i);
                QJsonObject updPt;
                updPt.insert(QStringLiteral("ReadCapacityUnits"), clampInt64(idx.readCapacityUnits, 1, 40000));
                updPt.insert(QStringLiteral("WriteCapacityUnits"), clampInt64(idx.writeCapacityUnits, 1, 40000));
                QJsonObject updBody;
                updBody.insert(QStringLiteral("IndexName"), dynamoDbaValidateTableName(idx.indexName));
                updBody.insert(QStringLiteral("ProvisionedThroughput"), updPt);
                QJsonObject wrap;
                wrap.insert(QStringLiteral("Update"), updBody);
                updates.append(wrap);
            }
            payload.insert(QStringLiteral("GlobalSecondaryIndexUpdates"), updates);
        }
    }
    return compactJson(payload);
}

QString dynamoDbaBuildBillingModeCli(const DynamoDbaBillingSwitchSpec &spec, const QString &region) {
    const QString payload = dynamoDbaBuildBillingModePayload(spec);
    return QStringLiteral("aws dynamodb update-table --cli-input-json %1%2")
        .arg(dynamoDbaShellQuoteArg(payload), appendRegionArg(region));
}

QVector<DynamoDbaAdvisorFinding> dynamoDbaAdviseCapacity(const DynamoDbaCapacityInput &input) {
    QVector<DynamoDbaAdvisorFinding> findings;
    const QString mode = input.billingMode.trimmed().toUpper();
    const double sizeMb = double(std::max<qint64>(0, input.sizeBytes)) / (1024.0 * 1024.0);
    const double sizeGb = sizeMb / 1024.0;
    const double avgItemBytes = input.itemCount > 0 ? double(input.sizeBytes) / double(input.itemCount) : 0.0;

    if (input.readThrottleCount > 0.0 || input.writeThrottleCount > 0.0) {
        findings.append(DynamoDbaAdvisorFinding{
            QStringLiteral("critical"),
            trText(QStringLiteral("检测到读写限流")),
            trText(QStringLiteral("读限流：%1，写限流：%2。"))
                .arg(QString::number(input.readThrottleCount, 'f', 0),
                     QString::number(input.writeThrottleCount, 'f', 0)),
            trText(QStringLiteral("优先检查分区键基数与热分区（Hot Partition）；若为 PROVISIONED 模式可上调 RCU/WCU 或切换至 PAY_PER_REQUEST。"))
        });
    }

    if (mode == QLatin1String("PROVISIONED")) {
        if (input.peakReadUtilization >= 80.0 || input.peakWriteUtilization >= 80.0) {
            findings.append(DynamoDbaAdvisorFinding{
                QStringLiteral("warning"),
                trText(QStringLiteral("预置吞吐量接近上限")),
                trText(QStringLiteral("峰值读利用率：%1%，峰值写利用率：%2%。"))
                    .arg(QString::number(input.peakReadUtilization, 'f', 1),
                         QString::number(input.peakWriteUtilization, 'f', 1)),
                trText(QStringLiteral("建议配置 DynamoDB Auto Scaling（目标利用率 70%）或提前预留突发容量。"))
            });
        } else if (input.peakReadUtilization > 0.0 && input.peakReadUtilization < 20.0 &&
                   input.peakWriteUtilization > 0.0 && input.peakWriteUtilization < 20.0 &&
                   (input.readCapacityUnits > 25 || input.writeCapacityUnits > 25)) {
            findings.append(DynamoDbaAdvisorFinding{
                QStringLiteral("info"),
                trText(QStringLiteral("预置容量偏高，存在成本优化空间")),
                trText(QStringLiteral("当前 RCU=%1，WCU=%2，峰值利用率均低于 20%。"))
                    .arg(input.readCapacityUnits).arg(input.writeCapacityUnits),
                trText(QStringLiteral("可评估下调预置容量，或切换为按需模式（PAY_PER_REQUEST）以降低空闲费用。"))
            });
        }
    } else if (sizeGb >= 10.0 && (input.readCapacityUnits == 0 && input.writeCapacityUnits == 0)) {
        findings.append(DynamoDbaAdvisorFinding{
            QStringLiteral("info"),
            trText(QStringLiteral("大表按需计费成本评估")),
            trText(QStringLiteral("表数据量约 %1 GB，当前为 PAY_PER_REQUEST 模式。")).arg(QString::number(sizeGb, 'f', 2)),
            trText(QStringLiteral("若流量平稳且可预测，切换至 PROVISIONED + Auto Scaling 通常可显著降低成本。"))
        });
    }

    if (input.gsiCount > 5) {
        findings.append(DynamoDbaAdvisorFinding{
            QStringLiteral("warning"),
            trText(QStringLiteral("GSI 数量较多，写入放大风险")),
            trText(QStringLiteral("当前共有 %1 个全局二级索引（GSI）。")).arg(input.gsiCount),
            trText(QStringLiteral("每次写入会同步复制到相关 GSI，请检查并清理低频或冗余索引，并优先使用 KEYS_ONLY/INCLUDE 投影。"))
        });
    }

    if (input.lsiCount > 0 && sizeGb >= 8.0) {
        findings.append(DynamoDbaAdvisorFinding{
            QStringLiteral("warning"),
            trText(QStringLiteral("LSI 集合 10 GB 分区上限提醒")),
            trText(QStringLiteral("当前表存在 %1 个 LSI，表总大小约 %2 GB。"))
                .arg(input.lsiCount).arg(QString::number(sizeGb, 'f', 2)),
            trText(QStringLiteral("含 LSI 的单个分区键集合上限为 10 GB，接近上限时请规划迁移为 GSI 或拆分分区键。"))
        });
    }

    if (avgItemBytes > 100.0 * 1024.0) {
        findings.append(DynamoDbaAdvisorFinding{
            QStringLiteral("warning"),
            trText(QStringLiteral("平均数据项体积偏大")),
            trText(QStringLiteral("估算平均单条数据项约 %1 KB（上限 400 KB）。"))
                .arg(QString::number(avgItemBytes / 1024.0, 'f', 1)),
            trText(QStringLiteral("大对象建议外置存储到 Amazon S3 并在 DynamoDB 中仅保存引用 URL，同时减少 WCU/RCU 消耗。"))
        });
    }

    if (findings.isEmpty()) {
        findings.append(DynamoDbaAdvisorFinding{
            QStringLiteral("info"),
            trText(QStringLiteral("容量配置健康")),
            trText(QStringLiteral("当前表 %1 未检测到明显限流、热分区或索引膨胀风险。"))
                .arg(input.tableName.isEmpty() ? QStringLiteral("-") : input.tableName),
            trText(QStringLiteral("建议持续关注 CloudWatch 的 ConsumedReadCapacityUnits、ConsumedWriteCapacityUnits 与 ThrottledRequests 指标。"))
        });
    }
    return findings;
}

QString dynamoDbaBuildTtlCli(const QString &tableName, const QString &attributeName, bool enabled, const QString &region) {
    const QString table = dynamoDbaValidateTableName(tableName);
    const QJsonObject spec{{QStringLiteral("Enabled"), enabled}, {QStringLiteral("AttributeName"), dynamoDbaValidateAttributeName(attributeName)}};
    return QStringLiteral("aws dynamodb update-time-to-live --table-name %1 --time-to-live-specification %2%3")
        .arg(dynamoDbaShellQuoteArg(table), dynamoDbaShellQuoteArg(compactJson(spec)), appendRegionArg(region));
}

QString dynamoDbaBuildStreamsCli(const QString &tableName, bool enabled, const QString &viewType, const QString &region) {
    const QString table = dynamoDbaValidateTableName(tableName);
    QJsonObject spec{{QStringLiteral("StreamEnabled"), enabled}};
    if (enabled) spec.insert(QStringLiteral("StreamViewType"), validateStreamViewType(viewType));
    return QStringLiteral("aws dynamodb update-table --table-name %1 --stream-specification %2%3")
        .arg(dynamoDbaShellQuoteArg(table), dynamoDbaShellQuoteArg(compactJson(spec)), appendRegionArg(region));
}

QString dynamoDbaBuildPitrCli(const QString &tableName, bool enabled, const QString &region) {
    const QString table = dynamoDbaValidateTableName(tableName);
    const QJsonObject spec{{QStringLiteral("PointInTimeRecoveryEnabled"), enabled}};
    return QStringLiteral("aws dynamodb update-continuous-backups --table-name %1 --point-in-time-recovery-specification %2%3")
        .arg(dynamoDbaShellQuoteArg(table), dynamoDbaShellQuoteArg(compactJson(spec)), appendRegionArg(region));
}

QString dynamoDbaBuildCreateBackupCli(const QString &tableName, const QString &backupName, const QString &region) {
    return QStringLiteral("aws dynamodb create-backup --table-name %1 --backup-name %2%3")
        .arg(dynamoDbaShellQuoteArg(dynamoDbaValidateTableName(tableName)),
             dynamoDbaShellQuoteArg(dynamoDbaValidateTableName(backupName)), appendRegionArg(region));
}

QString dynamoDbaBuildRestoreBackupCli(const QString &targetTableName, const QString &backupArn, const QString &region) {
    const QString arn = backupArn.trimmed();
    if (arn.isEmpty() || arn.contains(QChar(0))) fail(trText(QStringLiteral("BackupArn 不能为空。")));
    return QStringLiteral("aws dynamodb restore-table-from-backup --target-table-name %1 --backup-arn %2%3")
        .arg(dynamoDbaShellQuoteArg(dynamoDbaValidateTableName(targetTableName)), dynamoDbaShellQuoteArg(arn), appendRegionArg(region));
}

QString dynamoDbaBuildGlobalTableReplicaCli(const QString &tableName, const QString &replicaRegion, bool addReplica, const QString &region) {
    const QString targetRegion = dynamoDbaValidateRegion(replicaRegion);
    if (targetRegion.isEmpty()) fail(trText(QStringLiteral("请填写目标副本 AWS 区域。")));
    const QJsonArray updates{QJsonObject{{addReplica ? QStringLiteral("Create") : QStringLiteral("Delete"),
                                          QJsonObject{{QStringLiteral("RegionName"), targetRegion}}}}};
    return QStringLiteral("aws dynamodb update-table --table-name %1 --replica-updates %2%3")
        .arg(dynamoDbaShellQuoteArg(dynamoDbaValidateTableName(tableName)),
             dynamoDbaShellQuoteArg(QString::fromUtf8(QJsonDocument(updates).toJson(QJsonDocument::Compact))),
             appendRegionArg(region));
}

QStringList dynamoDbaGlobalTableTips() {
    return QStringList{
        trText(QStringLiteral("Global Tables V2 要求表使用 PAY_PER_REQUEST 或启用 Auto Scaling 的预置模式。")),
        trText(QStringLiteral("跨区域多活副本会自动开启 DynamoDB Streams（NEW_AND_OLD_IMAGES）。")),
        trText(QStringLiteral("写入冲突采用 Last-Writer-Wins（LWW）策略，业务层需注意幂等与时间戳一致。")),
        trText(QStringLiteral("删除或新增副本为异步操作，请通过 DescribeTable 检查 ReplicaStatus 变为 ACTIVE。"))
    };
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult dynamoDbaExecuteCommand(const ConnectionProfile &profile,
                                    const QString &commandJson,
                                    const Cancellation &cancel,
                                    QueryLimits limits) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        QueryLimits bounded = limits;
        bounded.maxRows = int(clampInt64(limits.maxRows, 1, 1000));
        bounded.maxBytes = clampInt64(limits.maxBytes, 1024, 16 * 1024 * 1024);
        bounded.maxCellBytes = int(clampInt64(limits.maxCellBytes, 256, 256 * 1024));

        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 DynamoDB 数据库会话。"));
            return err;
        }
        return db->execute(commandJson, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 DynamoDB 工具命令时发生未知错误。"));
        return err;
    }
}

} // namespace quesail
