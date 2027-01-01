#include "quesail/migration_task.hpp"
#include "quesail/i18n.hpp"
#include "quesail/migration_memory.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <utility>

namespace quesail {
namespace {

QString sanitizeTaskFileId(const QString &taskId) {
    QString clean = taskId.trimmed();
    clean.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_\\-]")), QStringLiteral("_"));
    if (clean.isEmpty())
        clean = QStringLiteral("default");
    return clean;
}

QString taskFilePath(const QString &taskDir, const QString &taskId) {
    return QDir(taskDir).filePath(sanitizeTaskFileId(taskId) + QStringLiteral(".json"));
}

MigrationTaskStepId migrationTaskStepFromKey(const QString &key) {
    const QString k = key.trimmed().toUpper();
    if (k == QLatin1String("S2") || k == QLatin1String("S2_TARGETPORTRAIT"))
        return MigrationTaskStepId::S2_TargetPortrait;
    if (k == QLatin1String("S3") || k == QLatin1String("S3_PRECHECK"))
        return MigrationTaskStepId::S3_PreCheck;
    if (k == QLatin1String("S4") || k == QLatin1String("S4_OBJECTDEFINITIONS"))
        return MigrationTaskStepId::S4_ObjectDefinitions;
    if (k == QLatin1String("S5") || k == QLatin1String("S5_DATAMIGRATION"))
        return MigrationTaskStepId::S5_DataMigration;
    if (k == QLatin1String("S6") || k == QLatin1String("S6_POSTCONSTRAINTS"))
        return MigrationTaskStepId::S6_PostConstraints;
    if (k == QLatin1String("S7") || k == QLatin1String("S7_POSTVERIFY"))
        return MigrationTaskStepId::S7_PostVerify;
    if (k == QLatin1String("S8") || k == QLatin1String("S8_SUMMARYREPORT"))
        return MigrationTaskStepId::S8_SummaryReport;
    return MigrationTaskStepId::S1_SourcePortrait;
}

QString preCheckSeverityKey(PreCheckSeverity severity) {
    switch (severity) {
    case PreCheckSeverity::Pass:
        return QStringLiteral("pass");
    case PreCheckSeverity::Warning:
        return QStringLiteral("warning");
    case PreCheckSeverity::Blocker:
        return QStringLiteral("blocker");
    }
    return QStringLiteral("pass");
}

PreCheckSeverity preCheckSeverityFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("warning"))
        return PreCheckSeverity::Warning;
    if (k == QLatin1String("blocker"))
        return PreCheckSeverity::Blocker;
    return PreCheckSeverity::Pass;
}

QString migrationErrorCategoryKey(MigrationErrorCategory category) {
    switch (category) {
    case MigrationErrorCategory::Syntax:
        return QStringLiteral("syntax");
    case MigrationErrorCategory::Permission:
        return QStringLiteral("permission");
    case MigrationErrorCategory::DataTypeIncompatible:
        return QStringLiteral("data_type_incompatible");
    case MigrationErrorCategory::MissingDependency:
        return QStringLiteral("missing_dependency");
    case MigrationErrorCategory::UniqueOrPkConflict:
        return QStringLiteral("unique_or_pk_conflict");
    case MigrationErrorCategory::Timeout:
        return QStringLiteral("timeout");
    case MigrationErrorCategory::Charset:
        return QStringLiteral("charset");
    case MigrationErrorCategory::Other:
        return QStringLiteral("other");
    }
    return QStringLiteral("other");
}

MigrationErrorCategory migrationErrorCategoryFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("syntax"))
        return MigrationErrorCategory::Syntax;
    if (k == QLatin1String("permission"))
        return MigrationErrorCategory::Permission;
    if (k == QLatin1String("data_type_incompatible") || k == QLatin1String("datatypeincompatible"))
        return MigrationErrorCategory::DataTypeIncompatible;
    if (k == QLatin1String("missing_dependency") || k == QLatin1String("missingdependency"))
        return MigrationErrorCategory::MissingDependency;
    if (k == QLatin1String("unique_or_pk_conflict") || k == QLatin1String("uniqueorpkconflict"))
        return MigrationErrorCategory::UniqueOrPkConflict;
    if (k == QLatin1String("timeout"))
        return MigrationErrorCategory::Timeout;
    if (k == QLatin1String("charset"))
        return MigrationErrorCategory::Charset;
    return MigrationErrorCategory::Other;
}

QString migrationPhaseKey(MigrationPhase phase) {
    switch (phase) {
    case MigrationPhase::SchemaCreate:
        return QStringLiteral("schema_create");
    case MigrationPhase::DataInsert:
        return QStringLiteral("data_insert");
    case MigrationPhase::RoutineCompile:
        return QStringLiteral("routine_compile");
    case MigrationPhase::ConstraintAdd:
        return QStringLiteral("constraint_add");
    case MigrationPhase::IndexCreate:
        return QStringLiteral("index_create");
    case MigrationPhase::Verification:
        return QStringLiteral("verification");
    }
    return QStringLiteral("schema_create");
}

MigrationPhase migrationPhaseFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("data_insert") || k == QLatin1String("datainsert"))
        return MigrationPhase::DataInsert;
    if (k == QLatin1String("routine_compile") || k == QLatin1String("routinecompile"))
        return MigrationPhase::RoutineCompile;
    if (k == QLatin1String("constraint_add") || k == QLatin1String("constraintadd"))
        return MigrationPhase::ConstraintAdd;
    if (k == QLatin1String("index_create") || k == QLatin1String("indexcreate"))
        return MigrationPhase::IndexCreate;
    if (k == QLatin1String("verification"))
        return MigrationPhase::Verification;
    return MigrationPhase::SchemaCreate;
}

QStringList stringListFromJsonArray(const QJsonArray &arr) {
    QStringList list;
    list.reserve(arr.size());
    for (const QJsonValue &val : arr)
        list.append(val.toString());
    return list;
}

bool isSensitiveQueryParam(const QString &paramName) {
    const QString lower = paramName.trimmed().toLower();
    return lower == QLatin1String("key") || lower == QLatin1String("sig") ||
           lower.contains(QLatin1String("token")) || lower.contains(QLatin1String("secret")) ||
           lower.contains(QLatin1String("password")) || lower.contains(QLatin1String("passwd")) ||
           lower.contains(QLatin1String("pwd")) || lower.contains(QLatin1String("apikey")) ||
           lower.contains(QLatin1String("api_key")) || lower.contains(QLatin1String("auth")) ||
           lower.contains(QLatin1String("signature"));
}

QString sanitizeWebhookUrlForStorage(const QString &rawUrl) {
    const QString trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    QUrl url(trimmed);
    if (!url.isValid())
        return {};
    // Strip any embedded userinfo or secret-bearing query parameters before persistence.
    url.setUserName({});
    url.setPassword({});
    if (url.hasQuery()) {
        QUrlQuery query(url);
        QUrlQuery filtered;
        const auto items = query.queryItems(QUrl::FullyDecoded);
        for (const auto &item : items) {
            if (!isSensitiveQueryParam(item.first))
                filtered.addQueryItem(item.first, item.second);
        }
        url.setQuery(filtered);
    }
    return url.toString();
}

QJsonObject stepStateToJson(const MigrationStepState &step) {
    QJsonObject obj;
    obj.insert(QStringLiteral("step"), migrationTaskStepKey(step.step));
    obj.insert(QStringLiteral("id"), step.id.isEmpty() ? migrationTaskStepKey(step.step) : step.id);
    obj.insert(QStringLiteral("name"), step.name);
    obj.insert(QStringLiteral("skippable"), step.skippable);
    obj.insert(QStringLiteral("status"), step.status);
    obj.insert(QStringLiteral("completed"), step.completed);
    obj.insert(QStringLiteral("total"), step.total);
    obj.insert(QStringLiteral("failed"), step.failed);
    obj.insert(QStringLiteral("elapsedMs"), step.elapsedMs);
    return obj;
}

MigrationStepState stepStateFromJson(const QJsonObject &obj) {
    MigrationStepState step;
    const QString stepKey = obj.value(QStringLiteral("step")).toString(obj.value(QStringLiteral("id")).toString());
    step.step = migrationTaskStepFromKey(stepKey);
    step.id = obj.value(QStringLiteral("id")).toString();
    if (step.id.isEmpty())
        step.id = migrationTaskStepKey(step.step);
    step.name = obj.value(QStringLiteral("name")).toString();
    step.skippable = obj.value(QStringLiteral("skippable")).toBool(true);
    step.status = obj.value(QStringLiteral("status")).toString(QStringLiteral("pending"));
    step.completed = obj.value(QStringLiteral("completed")).toInt();
    step.total = obj.value(QStringLiteral("total")).toInt();
    step.failed = obj.value(QStringLiteral("failed")).toInt();
    step.elapsedMs = obj.value(QStringLiteral("elapsedMs")).toVariant().toLongLong();
    return step;
}

QJsonObject tablePortraitToJson(const SourceTablePortrait &t) {
    QJsonObject obj;
    obj.insert(QStringLiteral("schema"), t.schema);
    obj.insert(QStringLiteral("name"), t.name);
    obj.insert(QStringLiteral("rowCount"), t.rowCount);
    obj.insert(QStringLiteral("sizeBytes"), t.sizeBytes);
    obj.insert(QStringLiteral("hasPrimaryKey"), t.hasPrimaryKey);
    obj.insert(QStringLiteral("hasLob"), t.hasLob);
    obj.insert(QStringLiteral("isPartitioned"), t.isPartitioned);
    obj.insert(QStringLiteral("hasTrigger"), t.hasTrigger);
    obj.insert(QStringLiteral("lobColumns"), QJsonArray::fromStringList(t.lobColumns));
    return obj;
}

SourceTablePortrait tablePortraitFromJson(const QJsonObject &obj) {
    SourceTablePortrait t;
    t.schema = obj.value(QStringLiteral("schema")).toString();
    t.name = obj.value(QStringLiteral("name")).toString();
    t.rowCount = obj.value(QStringLiteral("rowCount")).toVariant().toLongLong();
    t.sizeBytes = obj.value(QStringLiteral("sizeBytes")).toVariant().toLongLong();
    t.hasPrimaryKey = obj.value(QStringLiteral("hasPrimaryKey")).toBool(true);
    t.hasLob = obj.value(QStringLiteral("hasLob")).toBool(false);
    t.isPartitioned = obj.value(QStringLiteral("isPartitioned")).toBool(false);
    t.hasTrigger = obj.value(QStringLiteral("hasTrigger")).toBool(false);
    t.lobColumns = stringListFromJsonArray(obj.value(QStringLiteral("lobColumns")).toArray());
    return t;
}

QJsonArray tablePortraitListToJson(const QVector<SourceTablePortrait> &tables) {
    QJsonArray arr;
    for (const SourceTablePortrait &t : tables)
        arr.append(tablePortraitToJson(t));
    return arr;
}

QVector<SourceTablePortrait> tablePortraitListFromJson(const QJsonArray &arr) {
    QVector<SourceTablePortrait> tables;
    tables.reserve(arr.size());
    for (const QJsonValue &val : arr)
        tables.append(tablePortraitFromJson(val.toObject()));
    return tables;
}

QJsonObject sourcePortraitToJson(const SourceDatabasePortrait &portrait) {
    QJsonObject obj;
    obj.insert(QStringLiteral("databaseKind"), databaseKindKey(portrait.databaseKind));
    obj.insert(QStringLiteral("version"), portrait.version);
    obj.insert(QStringLiteral("charset"), portrait.charset);
    obj.insert(QStringLiteral("collation"), portrait.collation);
    obj.insert(QStringLiteral("instanceName"), portrait.instanceName);

    QJsonObject countsObj;
    for (auto it = portrait.objectCounts.cbegin(); it != portrait.objectCounts.cend(); ++it)
        countsObj.insert(migrationObjectKindKey(it.key()), it.value());
    obj.insert(QStringLiteral("objectCounts"), countsObj);

    QJsonArray schemasArr;
    for (const MigrationSchemaSummary &s : portrait.schemas) {
        QJsonObject sObj;
        sObj.insert(QStringLiteral("name"), s.name);
        sObj.insert(QStringLiteral("objectCount"), s.objectCount);
        sObj.insert(QStringLiteral("tableCount"), s.tableCount);
        sObj.insert(QStringLiteral("estimatedBytes"), s.estimatedBytes);
        sObj.insert(QStringLiteral("exists"), s.exists);
        schemasArr.append(sObj);
    }
    obj.insert(QStringLiteral("schemas"), schemasArr);

    obj.insert(QStringLiteral("totalEstimatedBytes"), portrait.totalEstimatedBytes);
    obj.insert(QStringLiteral("totalEstimatedRows"), portrait.totalEstimatedRows);
    obj.insert(QStringLiteral("topLargestTables"), tablePortraitListToJson(portrait.topLargestTables));
    obj.insert(QStringLiteral("lobTables"), tablePortraitListToJson(portrait.lobTables));
    obj.insert(QStringLiteral("partitionedTables"), tablePortraitListToJson(portrait.partitionedTables));
    obj.insert(QStringLiteral("noPrimaryKeyTables"), tablePortraitListToJson(portrait.noPrimaryKeyTables));
    obj.insert(QStringLiteral("triggeredTables"), tablePortraitListToJson(portrait.triggeredTables));

    QJsonArray fkArr;
    for (const CircularDependencyCycle &cycle : portrait.circularFkTables) {
        QJsonObject cObj;
        cObj.insert(QStringLiteral("tables"), QJsonArray::fromStringList(cycle.tables));
        cObj.insert(QStringLiteral("detail"), cycle.detail);
        fkArr.append(cObj);
    }
    obj.insert(QStringLiteral("circularFkTables"), fkArr);

    QJsonArray risksArr;
    for (const CompatibilityRiskItem &risk : portrait.compatibilityRisks) {
        QJsonObject rObj;
        rObj.insert(QStringLiteral("schema"), risk.schema);
        rObj.insert(QStringLiteral("objectName"), risk.objectName);
        rObj.insert(QStringLiteral("kind"), migrationObjectKindKey(risk.kind));
        rObj.insert(QStringLiteral("riskCategory"), risk.riskCategory);
        rObj.insert(QStringLiteral("detail"), risk.detail);
        rObj.insert(QStringLiteral("recommendedHandling"), risk.recommendedHandling);
        risksArr.append(rObj);
    }
    obj.insert(QStringLiteral("compatibilityRisks"), risksArr);
    obj.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(portrait.warnings));
    return obj;
}

SourceDatabasePortrait sourcePortraitFromJson(const QJsonObject &obj) {
    SourceDatabasePortrait portrait;
    portrait.databaseKind = databaseKindFromKey(obj.value(QStringLiteral("databaseKind")).toString());
    portrait.version = obj.value(QStringLiteral("version")).toString();
    portrait.charset = obj.value(QStringLiteral("charset")).toString();
    portrait.collation = obj.value(QStringLiteral("collation")).toString();
    portrait.instanceName = obj.value(QStringLiteral("instanceName")).toString();

    const QJsonObject countsObj = obj.value(QStringLiteral("objectCounts")).toObject();
    for (auto it = countsObj.begin(); it != countsObj.end(); ++it)
        portrait.objectCounts.insert(migrationObjectKindFromKey(it.key()), it.value().toInt());

    for (const QJsonValue &val : obj.value(QStringLiteral("schemas")).toArray()) {
        const QJsonObject sObj = val.toObject();
        MigrationSchemaSummary s;
        s.name = sObj.value(QStringLiteral("name")).toString();
        s.objectCount = sObj.value(QStringLiteral("objectCount")).toInt();
        s.tableCount = sObj.value(QStringLiteral("tableCount")).toInt();
        s.estimatedBytes = sObj.value(QStringLiteral("estimatedBytes")).toVariant().toLongLong();
        s.exists = sObj.value(QStringLiteral("exists")).toBool(true);
        portrait.schemas.append(std::move(s));
    }

    portrait.totalEstimatedBytes = obj.value(QStringLiteral("totalEstimatedBytes")).toVariant().toLongLong();
    portrait.totalEstimatedRows = obj.value(QStringLiteral("totalEstimatedRows")).toVariant().toLongLong();
    portrait.topLargestTables = tablePortraitListFromJson(obj.value(QStringLiteral("topLargestTables")).toArray());
    portrait.lobTables = tablePortraitListFromJson(obj.value(QStringLiteral("lobTables")).toArray());
    portrait.partitionedTables = tablePortraitListFromJson(obj.value(QStringLiteral("partitionedTables")).toArray());
    portrait.noPrimaryKeyTables = tablePortraitListFromJson(obj.value(QStringLiteral("noPrimaryKeyTables")).toArray());
    portrait.triggeredTables = tablePortraitListFromJson(obj.value(QStringLiteral("triggeredTables")).toArray());

    for (const QJsonValue &val : obj.value(QStringLiteral("circularFkTables")).toArray()) {
        const QJsonObject cObj = val.toObject();
        CircularDependencyCycle cycle;
        cycle.tables = stringListFromJsonArray(cObj.value(QStringLiteral("tables")).toArray());
        cycle.detail = cObj.value(QStringLiteral("detail")).toString();
        portrait.circularFkTables.append(std::move(cycle));
    }

    for (const QJsonValue &val : obj.value(QStringLiteral("compatibilityRisks")).toArray()) {
        const QJsonObject rObj = val.toObject();
        CompatibilityRiskItem risk;
        risk.schema = rObj.value(QStringLiteral("schema")).toString();
        risk.objectName = rObj.value(QStringLiteral("objectName")).toString();
        risk.kind = migrationObjectKindFromKey(rObj.value(QStringLiteral("kind")).toString());
        risk.riskCategory = rObj.value(QStringLiteral("riskCategory")).toString();
        risk.detail = rObj.value(QStringLiteral("detail")).toString();
        risk.recommendedHandling = rObj.value(QStringLiteral("recommendedHandling")).toString();
        portrait.compatibilityRisks.append(std::move(risk));
    }

    portrait.warnings = stringListFromJsonArray(obj.value(QStringLiteral("warnings")).toArray());
    return portrait;
}

QJsonObject targetPortraitToJson(const TargetDatabasePortrait &portrait) {
    QJsonObject obj;
    obj.insert(QStringLiteral("databaseKind"), databaseKindKey(portrait.databaseKind));
    obj.insert(QStringLiteral("version"), portrait.version);
    obj.insert(QStringLiteral("schemaName"), portrait.schemaName);
    obj.insert(QStringLiteral("exists"), portrait.exists);
    obj.insert(QStringLiteral("existingObjectCount"), portrait.existingObjectCount);
    obj.insert(QStringLiteral("existingObjects"), QJsonArray::fromStringList(portrait.existingObjects));
    obj.insert(QStringLiteral("charset"), portrait.charset);
    obj.insert(QStringLiteral("collation"), portrait.collation);
    obj.insert(QStringLiteral("availableBytes"), portrait.availableBytes);
    obj.insert(QStringLiteral("tablespaceCapacityBytes"), portrait.tablespaceCapacityBytes);
    obj.insert(QStringLiteral("indexOverheadFactor"), portrait.indexOverheadFactor);
    obj.insert(QStringLiteral("sourceEstimatedBytes"), portrait.sourceEstimatedBytes);
    obj.insert(QStringLiteral("estimatedRequiredBytes"), portrait.estimatedRequiredBytes);
    obj.insert(QStringLiteral("spaceStatus"), portrait.spaceStatus);
    obj.insert(QStringLiteral("detail"), portrait.detail);
    return obj;
}

TargetDatabasePortrait targetPortraitFromJson(const QJsonObject &obj) {
    TargetDatabasePortrait portrait;
    portrait.databaseKind = databaseKindFromKey(obj.value(QStringLiteral("databaseKind")).toString());
    portrait.version = obj.value(QStringLiteral("version")).toString();
    portrait.schemaName = obj.value(QStringLiteral("schemaName")).toString();
    portrait.exists = obj.value(QStringLiteral("exists")).toBool(false);
    portrait.existingObjectCount = obj.value(QStringLiteral("existingObjectCount")).toInt();
    portrait.existingObjects = stringListFromJsonArray(obj.value(QStringLiteral("existingObjects")).toArray());
    portrait.charset = obj.value(QStringLiteral("charset")).toString();
    portrait.collation = obj.value(QStringLiteral("collation")).toString();
    portrait.availableBytes = obj.value(QStringLiteral("availableBytes")).toVariant().toLongLong();
    if (!obj.contains(QStringLiteral("availableBytes")))
        portrait.availableBytes = -1;
    portrait.tablespaceCapacityBytes = obj.value(QStringLiteral("tablespaceCapacityBytes")).toVariant().toLongLong();
    if (!obj.contains(QStringLiteral("tablespaceCapacityBytes")))
        portrait.tablespaceCapacityBytes = -1;
    portrait.indexOverheadFactor = obj.value(QStringLiteral("indexOverheadFactor")).toDouble(1.3);
    portrait.sourceEstimatedBytes = obj.value(QStringLiteral("sourceEstimatedBytes")).toVariant().toLongLong();
    portrait.estimatedRequiredBytes = obj.value(QStringLiteral("estimatedRequiredBytes")).toVariant().toLongLong();
    portrait.spaceStatus = obj.value(QStringLiteral("spaceStatus")).toString();
    portrait.detail = obj.value(QStringLiteral("detail")).toString();
    return portrait;
}

QJsonArray preChecksToJson(const QVector<PreCheckItem> &items) {
    QJsonArray arr;
    for (const PreCheckItem &item : items) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), item.id);
        obj.insert(QStringLiteral("category"), item.category);
        obj.insert(QStringLiteral("title"), item.title);
        obj.insert(QStringLiteral("summary"), item.summary);
        obj.insert(QStringLiteral("detail"), item.detail);
        obj.insert(QStringLiteral("severity"), preCheckSeverityKey(item.severity));
        obj.insert(QStringLiteral("canForceOverride"), item.canForceOverride);
        obj.insert(QStringLiteral("userOverridden"), item.userOverridden);
        arr.append(obj);
    }
    return arr;
}

QVector<PreCheckItem> preChecksFromJson(const QJsonArray &arr) {
    QVector<PreCheckItem> items;
    items.reserve(arr.size());
    for (const QJsonValue &val : arr) {
        const QJsonObject obj = val.toObject();
        PreCheckItem item;
        item.id = obj.value(QStringLiteral("id")).toString();
        item.category = obj.value(QStringLiteral("category")).toString();
        item.title = obj.value(QStringLiteral("title")).toString();
        item.summary = obj.value(QStringLiteral("summary")).toString();
        item.detail = obj.value(QStringLiteral("detail")).toString();
        item.severity = preCheckSeverityFromKey(obj.value(QStringLiteral("severity")).toString());
        item.canForceOverride = obj.value(QStringLiteral("canForceOverride")).toBool(false);
        item.userOverridden = obj.value(QStringLiteral("userOverridden")).toBool(false);
        items.append(std::move(item));
    }
    return items;
}

QJsonObject lengthPolicyToJson(const ColumnLengthPolicy &policy) {
    QJsonObject obj;
    obj.insert(QStringLiteral("charLengthMultiplier"), policy.charLengthMultiplier);
    obj.insert(QStringLiteral("minVarcharLength"), policy.minVarcharLength);
    obj.insert(QStringLiteral("maxVarcharBeforeText"), policy.maxVarcharBeforeText);
    obj.insert(QStringLiteral("promoteOverLimitToText"), policy.promoteOverLimitToText);
    obj.insert(QStringLiteral("widenCharToVarchar"), policy.widenCharToVarchar);
    obj.insert(QStringLiteral("widenUnsignedAndNumber"), policy.widenUnsignedAndNumber);
    QJsonObject overrides;
    for (auto it = policy.perColumnLengthOverrides.cbegin(); it != policy.perColumnLengthOverrides.cend(); ++it)
        overrides.insert(it.key(), it.value());
    obj.insert(QStringLiteral("perColumnLengthOverrides"), overrides);
    return obj;
}

ColumnLengthPolicy lengthPolicyFromJson(const QJsonObject &obj) {
    ColumnLengthPolicy policy;
    if (obj.isEmpty())
        return policy;
    policy.charLengthMultiplier = obj.value(QStringLiteral("charLengthMultiplier")).toDouble(1.0);
    policy.minVarcharLength = obj.value(QStringLiteral("minVarcharLength")).toInt(0);
    policy.maxVarcharBeforeText = obj.value(QStringLiteral("maxVarcharBeforeText")).toInt(4000);
    policy.promoteOverLimitToText = obj.value(QStringLiteral("promoteOverLimitToText")).toBool(true);
    policy.widenCharToVarchar = obj.value(QStringLiteral("widenCharToVarchar")).toBool(false);
    policy.widenUnsignedAndNumber = obj.value(QStringLiteral("widenUnsignedAndNumber")).toBool(false);
    const QJsonObject overrides = obj.value(QStringLiteral("perColumnLengthOverrides")).toObject();
    for (auto it = overrides.begin(); it != overrides.end(); ++it)
        policy.perColumnLengthOverrides.insert(it.key(), it.value().toInt());
    return policy;
}

QJsonObject executionOptionsToJson(const MigrationExecutionOptions &options) {
    QJsonObject obj;
    obj.insert(QStringLiteral("batchSize"), options.batchSize);
    obj.insert(QStringLiteral("workerThreads"), options.workerThreads);
    obj.insert(QStringLiteral("indexOverheadFactor"), options.indexOverheadFactor);
    obj.insert(QStringLiteral("transactionPerChunk"), options.transactionPerChunk);
    obj.insert(QStringLiteral("continueOnError"), options.continueOnError);
    obj.insert(QStringLiteral("splitTableConstraints"), options.splitTableConstraints);
    obj.insert(QStringLiteral("disableTriggersDuringDataLoad"), options.disableTriggersDuringDataLoad);
    obj.insert(QStringLiteral("identifierCasePolicy"), identifierCasePolicyKey(options.identifierCasePolicy));
    obj.insert(QStringLiteral("caseSensitiveMatching"), options.caseSensitiveMatching);
    obj.insert(QStringLiteral("maxRowsPerSecond"), options.maxRowsPerSecond);
    obj.insert(QStringLiteral("maxBytesPerSecond"), options.maxBytesPerSecond);
    obj.insert(QStringLiteral("autoCreateTargetSchema"), options.autoCreateTargetSchema);
    obj.insert(QStringLiteral("sampleVerifyRows"), options.sampleVerifyRows);
    obj.insert(QStringLiteral("lengthPolicy"), lengthPolicyToJson(options.lengthPolicy));
    obj.insert(QStringLiteral("checkpointDir"), options.checkpointDir);
    obj.insert(QStringLiteral("notifyWebhookUrl"), sanitizeWebhookUrlForStorage(options.notifyWebhookUrl));
    obj.insert(QStringLiteral("notifyOnComplete"), options.notifyOnComplete);
    obj.insert(QStringLiteral("notifyOnFailure"), options.notifyOnFailure);
    obj.insert(QStringLiteral("notifyOnPause"), options.notifyOnPause);
    obj.insert(QStringLiteral("enableAiAssist"), options.enableAiAssist);
    obj.insert(QStringLiteral("emulateSequencesWithTable"), options.emulateSequencesWithTable);
    return obj;
}

MigrationExecutionOptions executionOptionsFromJson(const QJsonObject &obj) {
    MigrationExecutionOptions options;
    if (obj.isEmpty())
        return options;
    options.batchSize = obj.value(QStringLiteral("batchSize")).toInt(5000);
    options.workerThreads = obj.value(QStringLiteral("workerThreads")).toInt(4);
    options.indexOverheadFactor = obj.value(QStringLiteral("indexOverheadFactor")).toDouble(1.3);
    options.transactionPerChunk = obj.value(QStringLiteral("transactionPerChunk")).toBool(true);
    options.continueOnError = obj.value(QStringLiteral("continueOnError")).toBool(true);
    options.splitTableConstraints = obj.value(QStringLiteral("splitTableConstraints")).toBool(true);
    options.disableTriggersDuringDataLoad = obj.value(QStringLiteral("disableTriggersDuringDataLoad")).toBool(true);
    const QString caseKey = obj.value(QStringLiteral("identifierCasePolicy")).toString().trimmed();
    options.identifierCasePolicy = caseKey.isEmpty()
                                       ? IdentifierCasePolicy::Preserve
                                       : identifierCasePolicyFromKey(caseKey);
    options.caseSensitiveMatching = obj.value(QStringLiteral("caseSensitiveMatching")).toBool(false);
    options.maxRowsPerSecond = obj.value(QStringLiteral("maxRowsPerSecond")).toVariant().toLongLong();
    options.maxBytesPerSecond = obj.value(QStringLiteral("maxBytesPerSecond")).toVariant().toLongLong();
    options.autoCreateTargetSchema = obj.value(QStringLiteral("autoCreateTargetSchema")).toBool(true);
    options.sampleVerifyRows = obj.value(QStringLiteral("sampleVerifyRows")).toInt(20);
    options.lengthPolicy = lengthPolicyFromJson(obj.value(QStringLiteral("lengthPolicy")).toObject());
    options.checkpointDir = obj.value(QStringLiteral("checkpointDir")).toString();
    options.notifyWebhookUrl = obj.value(QStringLiteral("notifyWebhookUrl")).toString();
    options.notifyOnComplete = obj.value(QStringLiteral("notifyOnComplete")).toBool(false);
    options.notifyOnFailure = obj.value(QStringLiteral("notifyOnFailure")).toBool(false);
    options.notifyOnPause = obj.value(QStringLiteral("notifyOnPause")).toBool(false);
    options.enableAiAssist = obj.value(QStringLiteral("enableAiAssist")).toBool(false);
    options.emulateSequencesWithTable = obj.value(QStringLiteral("emulateSequencesWithTable")).toBool(false);
    return options;
}


template <class E, size_t N>
QString auditKey(E value, const std::pair<E, const char *> (&keys)[N]) {
    for (const auto &entry : keys)
        if (entry.first == value)
            return QString::fromLatin1(entry.second);
    return {};
}

template <class E, size_t N>
E auditValue(const QJsonValue &value, const std::pair<E, const char *> (&keys)[N], E fallback) {
    const QString key = value.toString();
    for (const auto &entry : keys)
        if (key == QLatin1String(entry.second))
            return entry.first;
    return fallback;
}

constexpr std::pair<ConversionDisposition, const char *> dispositionKeys[] = {
    {ConversionDisposition::Equivalent, "equivalent"},
    {ConversionDisposition::Compatible, "compatible"},
    {ConversionDisposition::Degradable, "degradable"},
    {ConversionDisposition::Skippable, "skippable"},
    {ConversionDisposition::ManualRequired, "manual_required"},
};
constexpr std::pair<SemanticCoverage, const char *> coverageKeys[] = {
    {SemanticCoverage::Unassessed, "unassessed"},
    {SemanticCoverage::Modeled, "modeled"},
    {SemanticCoverage::Partial, "partial"},
    {SemanticCoverage::Unparsed, "unparsed"},
};
constexpr std::pair<SemanticCheck, const char *> checkKeys[] = {
    {SemanticCheck::NotChecked, "not_checked"},
    {SemanticCheck::Skipped, "skipped"},
    {SemanticCheck::Matched, "matched"},
    {SemanticCheck::Mismatch, "mismatch"},
    {SemanticCheck::Inconclusive, "inconclusive"},
};
constexpr std::pair<SemanticFeature, const char *> featureKeys[] = {
    {SemanticFeature::ColumnStore, "column_store"},
    {SemanticFeature::Clustering, "clustering"},
    {SemanticFeature::AccessMethod, "access_method"},
    {SemanticFeature::IncludedColumns, "included_columns"},
    {SemanticFeature::FilterPredicate, "filter_predicate"},
    {SemanticFeature::ExpressionKeys, "expression_keys"},
    {SemanticFeature::Uniqueness, "uniqueness"},
    {SemanticFeature::DisabledState, "disabled_state"},
    {SemanticFeature::SchemaBinding, "schema_binding"},
    {SemanticFeature::ViewQuery, "view_query"},
    {SemanticFeature::Unknown, "unknown"},
};

QJsonObject auditToJson(const SemanticAudit &audit) {
    QJsonArray risks;
    for (auto risk : audit.atRisk)
        risks.append(auditKey(risk, featureKeys));
    return {{"coverage", auditKey(audit.coverage, coverageKeys)}, {"atRisk", risks},
            {"check", auditKey(audit.check, checkKeys)}, {"detail", audit.detail}};
}

SemanticAudit auditFromJson(const QJsonObject &obj) {
    SemanticAudit audit;
    audit.coverage = auditValue(obj["coverage"], coverageKeys, SemanticCoverage::Unassessed);
    audit.check = auditValue(obj["check"], checkKeys, SemanticCheck::NotChecked);
    audit.detail = obj["detail"].toString();
    for (const auto &risk : obj["atRisk"].toArray())
        audit.atRisk << auditValue(risk, featureKeys, SemanticFeature::Unknown);
    return audit;
}

QJsonObject verificationToJson(const PostMigrationVerification &v) {
    QJsonObject obj;

    QJsonArray objCountsArr;
    for (const ObjectCountCheck &c : v.objectCounts) {
        QJsonObject cObj;
        cObj.insert(QStringLiteral("kind"), migrationObjectKindKey(c.kind));
        cObj.insert(QStringLiteral("sourceCount"), c.sourceCount);
        cObj.insert(QStringLiteral("targetCount"), c.targetCount);
        objCountsArr.append(cObj);
    }
    obj.insert(QStringLiteral("objectCounts"), objCountsArr);

    QJsonArray rowCountsArr;
    for (const TableRowCountCheck &r : v.rowCounts) {
        QJsonObject rObj;
        rObj.insert(QStringLiteral("schema"), r.schema);
        rObj.insert(QStringLiteral("tableName"), r.tableName);
        rObj.insert(QStringLiteral("sourceRows"), r.sourceRows);
        rObj.insert(QStringLiteral("targetRows"), r.targetRows);
        rObj.insert(QStringLiteral("matched"), r.matched);
        rowCountsArr.append(rObj);
    }
    obj.insert(QStringLiteral("rowCounts"), rowCountsArr);

    QJsonArray routineArr;
    for (const RoutineCompileCheck &rc : v.routineChecks) {
        QJsonObject rcObj;
        rcObj.insert(QStringLiteral("schema"), rc.schema);
        rcObj.insert(QStringLiteral("objectName"), rc.objectName);
        rcObj.insert(QStringLiteral("kind"), migrationObjectKindKey(rc.kind));
        rcObj.insert(QStringLiteral("valid"), rc.valid);
        rcObj.insert(QStringLiteral("statusText"), rc.statusText);
        routineArr.append(rcObj);
    }
    obj.insert(QStringLiteral("routineChecks"), routineArr);

    QJsonArray diffsArr;
    for (const SampledDataDiff &d : v.sampledDiffs) {
        QJsonObject dObj;
        dObj.insert(QStringLiteral("schema"), d.schema);
        dObj.insert(QStringLiteral("tableName"), d.tableName);
        if (!d.sourceTableName.isEmpty())
            dObj.insert(QStringLiteral("sourceTableName"), d.sourceTableName);
        if (!d.targetSchema.isEmpty())
            dObj.insert(QStringLiteral("targetSchema"), d.targetSchema);
        if (!d.sourceSampleSql.isEmpty())
            dObj.insert(QStringLiteral("sourceSampleSql"), d.sourceSampleSql);
        QJsonArray colTypesArr;
        for (const SampledColumnTypeInfo &ct : d.columnTypes) {
            QJsonObject ctObj;
            ctObj.insert(QStringLiteral("columnIndex"), ct.columnIndex);
            ctObj.insert(QStringLiteral("sourceColumnName"), ct.sourceColumnName);
            ctObj.insert(QStringLiteral("sourceColumnType"), ct.sourceColumnType);
            ctObj.insert(QStringLiteral("targetColumnName"), ct.targetColumnName);
            ctObj.insert(QStringLiteral("targetColumnType"), ct.targetColumnType);
            colTypesArr.append(ctObj);
        }
        if (!colTypesArr.isEmpty())
            dObj.insert(QStringLiteral("columnTypes"), colTypesArr);
        dObj.insert(QStringLiteral("sampledRows"), d.sampledRows);
        dObj.insert(QStringLiteral("mismatchedRows"), d.mismatchedRows);
        dObj.insert(QStringLiteral("mismatchExamples"), QJsonArray::fromStringList(d.mismatchExamples));
        QJsonArray detailsArr;
        for (const SampledDiffDetail &dt : d.details) {
            QJsonObject dtObj;
            dtObj.insert(QStringLiteral("pkCondition"), dt.pkCondition);
            dtObj.insert(QStringLiteral("columnIndex"), dt.columnIndex);
            dtObj.insert(QStringLiteral("sourceColumnName"), dt.sourceColumnName);
            dtObj.insert(QStringLiteral("sourceColumnType"), dt.sourceColumnType);
            dtObj.insert(QStringLiteral("targetColumnName"), dt.targetColumnName);
            dtObj.insert(QStringLiteral("targetColumnType"), dt.targetColumnType);
            dtObj.insert(QStringLiteral("sourceValue"), dt.sourceValue);
            dtObj.insert(QStringLiteral("targetValue"), dt.targetValue);
            dtObj.insert(QStringLiteral("reason"), dt.reason);
            dtObj.insert(QStringLiteral("sourceLookupSql"), dt.sourceLookupSql);
            dtObj.insert(QStringLiteral("targetLookupSql"), dt.targetLookupSql);
            detailsArr.append(dtObj);
        }
        if (!detailsArr.isEmpty())
            dObj.insert(QStringLiteral("details"), detailsArr);
        diffsArr.append(dObj);
    }
    obj.insert(QStringLiteral("sampledDiffs"), diffsArr);

    QJsonArray fkArr;
    for (const ForeignKeyIntegrityCheck &fk : v.foreignKeyChecks) {
        QJsonObject fkObj;
        fkObj.insert(QStringLiteral("schema"), fk.schema);
        fkObj.insert(QStringLiteral("tableName"), fk.tableName);
        fkObj.insert(QStringLiteral("constraintName"), fk.constraintName);
        fkObj.insert(QStringLiteral("referenceTable"), fk.referenceTable);
        fkObj.insert(QStringLiteral("existsInTarget"), fk.existsInTarget);
        fkObj.insert(QStringLiteral("detail"), fk.detail);
        fkArr.append(fkObj);
    }
    obj.insert(QStringLiteral("foreignKeyChecks"), fkArr);
    QJsonObject checks;
    for (auto it = v.semanticChecks.cbegin(); it != v.semanticChecks.cend(); ++it)
        checks.insert(it.key(), auditToJson(it.value()));
    obj.insert(QStringLiteral("semanticChecks"), checks);
    obj.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(v.warnings));
    return obj;
}

PostMigrationVerification verificationFromJson(const QJsonObject &obj) {
    PostMigrationVerification v;
    for (const QJsonValue &val : obj.value(QStringLiteral("objectCounts")).toArray()) {
        const QJsonObject cObj = val.toObject();
        ObjectCountCheck c;
        c.kind = migrationObjectKindFromKey(cObj.value(QStringLiteral("kind")).toString());
        c.sourceCount = cObj.value(QStringLiteral("sourceCount")).toInt();
        c.targetCount = cObj.value(QStringLiteral("targetCount")).toInt();
        v.objectCounts.append(c);
    }
    for (const QJsonValue &val : obj.value(QStringLiteral("rowCounts")).toArray()) {
        const QJsonObject rObj = val.toObject();
        TableRowCountCheck r;
        r.schema = rObj.value(QStringLiteral("schema")).toString();
        r.tableName = rObj.value(QStringLiteral("tableName")).toString();
        r.sourceRows = rObj.value(QStringLiteral("sourceRows")).toVariant().toLongLong();
        r.targetRows = rObj.value(QStringLiteral("targetRows")).toVariant().toLongLong();
        r.matched = rObj.value(QStringLiteral("matched")).toBool(false);
        v.rowCounts.append(std::move(r));
    }
    for (const QJsonValue &val : obj.value(QStringLiteral("routineChecks")).toArray()) {
        const QJsonObject rcObj = val.toObject();
        RoutineCompileCheck rc;
        rc.schema = rcObj.value(QStringLiteral("schema")).toString();
        rc.objectName = rcObj.value(QStringLiteral("objectName")).toString();
        rc.kind = migrationObjectKindFromKey(rcObj.value(QStringLiteral("kind")).toString());
        rc.valid = rcObj.value(QStringLiteral("valid")).toBool(true);
        rc.statusText = rcObj.value(QStringLiteral("statusText")).toString();
        v.routineChecks.append(std::move(rc));
    }
    for (const QJsonValue &val : obj.value(QStringLiteral("sampledDiffs")).toArray()) {
        const QJsonObject dObj = val.toObject();
        SampledDataDiff d;
        d.schema = dObj.value(QStringLiteral("schema")).toString();
        d.tableName = dObj.value(QStringLiteral("tableName")).toString();
        d.sourceTableName = dObj.value(QStringLiteral("sourceTableName")).toString();
        d.targetSchema = dObj.value(QStringLiteral("targetSchema")).toString();
        d.sourceSampleSql = dObj.value(QStringLiteral("sourceSampleSql")).toString();
        for (const QJsonValue &ctVal : dObj.value(QStringLiteral("columnTypes")).toArray()) {
            const QJsonObject ctObj = ctVal.toObject();
            SampledColumnTypeInfo ct;
            ct.columnIndex = ctObj.value(QStringLiteral("columnIndex")).toInt();
            ct.sourceColumnName = ctObj.value(QStringLiteral("sourceColumnName")).toString();
            ct.sourceColumnType = ctObj.value(QStringLiteral("sourceColumnType")).toString();
            ct.targetColumnName = ctObj.value(QStringLiteral("targetColumnName")).toString();
            ct.targetColumnType = ctObj.value(QStringLiteral("targetColumnType")).toString();
            d.columnTypes.append(std::move(ct));
        }
        d.sampledRows = dObj.value(QStringLiteral("sampledRows")).toInt();
        d.mismatchedRows = dObj.value(QStringLiteral("mismatchedRows")).toInt();
        d.mismatchExamples = stringListFromJsonArray(dObj.value(QStringLiteral("mismatchExamples")).toArray());
        for (const QJsonValue &dtVal : dObj.value(QStringLiteral("details")).toArray()) {
            const QJsonObject dtObj = dtVal.toObject();
            SampledDiffDetail dt;
            dt.pkCondition = dtObj.value(QStringLiteral("pkCondition")).toString();
            dt.columnIndex = dtObj.value(QStringLiteral("columnIndex")).toInt(-1);
            dt.sourceColumnName = dtObj.value(QStringLiteral("sourceColumnName")).toString();
            dt.sourceColumnType = dtObj.value(QStringLiteral("sourceColumnType")).toString();
            dt.targetColumnName = dtObj.value(QStringLiteral("targetColumnName")).toString();
            dt.targetColumnType = dtObj.value(QStringLiteral("targetColumnType")).toString();
            dt.sourceValue = dtObj.value(QStringLiteral("sourceValue")).toString();
            dt.targetValue = dtObj.value(QStringLiteral("targetValue")).toString();
            dt.reason = dtObj.value(QStringLiteral("reason")).toString();
            dt.sourceLookupSql = dtObj.value(QStringLiteral("sourceLookupSql")).toString();
            dt.targetLookupSql = dtObj.value(QStringLiteral("targetLookupSql")).toString();
            d.details.append(std::move(dt));
        }
        v.sampledDiffs.append(std::move(d));
    }
    for (const QJsonValue &val : obj.value(QStringLiteral("foreignKeyChecks")).toArray()) {
        const QJsonObject fkObj = val.toObject();
        ForeignKeyIntegrityCheck fk;
        fk.schema = fkObj.value(QStringLiteral("schema")).toString();
        fk.tableName = fkObj.value(QStringLiteral("tableName")).toString();
        fk.constraintName = fkObj.value(QStringLiteral("constraintName")).toString();
        fk.referenceTable = fkObj.value(QStringLiteral("referenceTable")).toString();
        fk.existsInTarget = fkObj.value(QStringLiteral("existsInTarget")).toBool(false);
        fk.detail = fkObj.value(QStringLiteral("detail")).toString();
        v.foreignKeyChecks.append(std::move(fk));
    }
    const auto checks = obj["semanticChecks"].toObject();
    for (auto it = checks.constBegin(); it != checks.constEnd(); ++it)
        v.semanticChecks.insert(it.key(), auditFromJson(it.value().toObject()));
    v.warnings = stringListFromJsonArray(obj.value(QStringLiteral("warnings")).toArray());
    return v;
}

QJsonObject reportToJson(const MigrationTaskReport &report) {
    QJsonObject obj;
    obj.insert(QStringLiteral("taskId"), report.taskId);
    obj.insert(QStringLiteral("sourceName"), report.sourceName);
    obj.insert(QStringLiteral("targetName"), report.targetName);
    obj.insert(QStringLiteral("sourceDriver"), databaseKindKey(report.sourceDriver));
    obj.insert(QStringLiteral("targetDriver"), databaseKindKey(report.targetDriver));
    obj.insert(QStringLiteral("sourceVersion"), report.sourceVersion);
    obj.insert(QStringLiteral("targetVersion"), report.targetVersion);
    obj.insert(QStringLiteral("startedAt"), report.startedAt);
    obj.insert(QStringLiteral("finishedAt"), report.finishedAt);
    obj.insert(QStringLiteral("elapsedMs"), report.elapsedMs);
    obj.insert(QStringLiteral("modeSummary"), report.modeSummary);
    obj.insert(QStringLiteral("paused"), report.paused);
    obj.insert(QStringLiteral("cancelled"), report.cancelled);
    obj.insert(QStringLiteral("totalMigratedRows"), report.totalMigratedRows);
    obj.insert(QStringLiteral("totalFailedRows"), report.totalFailedRows);
    obj.insert(QStringLiteral("sourceTotalBytes"), report.sourceTotalBytes);
    obj.insert(QStringLiteral("targetTotalBytes"), report.targetTotalBytes);

    QJsonObject stepElapsedObj;
    for (auto it = report.stepElapsedMs.cbegin(); it != report.stepElapsedMs.cend(); ++it)
        stepElapsedObj.insert(it.key(), it.value());
    obj.insert(QStringLiteral("stepElapsedMs"), stepElapsedObj);

    QJsonObject errCountsObj;
    for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it)
        errCountsObj.insert(migrationErrorCategoryKey(it.key()), it.value());
    obj.insert(QStringLiteral("errorCategoryCounts"), errCountsObj);

    QJsonArray objectsArr;
    for (const MigrationObjectResult &o : report.objects) {
        QJsonObject oObj;
        oObj.insert(QStringLiteral("objectKey"), o.objectKey);
        oObj.insert(QStringLiteral("parentObjectKey"), o.parentObjectKey);
        oObj.insert(QStringLiteral("schema"), o.schema);
        oObj.insert(QStringLiteral("objectName"), o.objectName);
        oObj.insert(QStringLiteral("targetName"), o.targetName);
        oObj.insert(QStringLiteral("kind"), migrationObjectKindKey(o.kind));
        oObj.insert(QStringLiteral("stageOrder"), o.stageOrder);
        oObj.insert(QStringLiteral("status"), o.status);
        oObj.insert(QStringLiteral("sourceRows"), o.sourceRows);
        oObj.insert(QStringLiteral("migratedRows"), o.migratedRows);
        oObj.insert(QStringLiteral("targetRows"), o.targetRows);
        oObj.insert(QStringLiteral("elapsedMs"), o.elapsedMs);
        oObj.insert(QStringLiteral("schemaApplied"), o.schemaApplied);
        if (!o.sourceDdl.isEmpty())
            oObj.insert(QStringLiteral("sourceDdl"), o.sourceDdl);
        if (!o.targetDdl.isEmpty())
            oObj.insert(QStringLiteral("targetDdl"), o.targetDdl);
        oObj.insert(QStringLiteral("errorSummary"), o.errorSummary);
        if (o.semanticAudit.coverage != SemanticCoverage::Unassessed || o.semanticAudit.check != SemanticCheck::NotChecked)
            oObj.insert(QStringLiteral("semanticAudit"), auditToJson(o.semanticAudit));
        oObj.insert(QStringLiteral("disposition"), auditKey(o.disposition, dispositionKeys));
        if (!o.storageTypeLabel.isEmpty()) oObj.insert(QStringLiteral("storageTypeLabel"), o.storageTypeLabel);
        if (!o.incompatibilityCategory.isEmpty()) oObj.insert(QStringLiteral("incompatibilityCategory"), o.incompatibilityCategory);
        if (!o.incompatibilityReason.isEmpty()) oObj.insert(QStringLiteral("incompatibilityReason"), o.incompatibilityReason);
        if (!o.migrationImpact.isEmpty()) oObj.insert(QStringLiteral("migrationImpact"), o.migrationImpact);
        if (!o.migrationRecommendation.isEmpty()) oObj.insert(QStringLiteral("migrationRecommendation"), o.migrationRecommendation);
        objectsArr.append(oObj);
    }
    obj.insert(QStringLiteral("objects"), objectsArr);

    QJsonArray errorsArr;
    for (const MigrationErrorRecord &e : report.errors) {
        QJsonObject eObj;
        eObj.insert(QStringLiteral("taskId"), e.taskId);
        eObj.insert(QStringLiteral("stepId"), e.stepId);
        eObj.insert(QStringLiteral("objectKey"), e.objectKey);
        eObj.insert(QStringLiteral("schema"), e.schema);
        eObj.insert(QStringLiteral("objectName"), e.objectName);
        eObj.insert(QStringLiteral("kind"), migrationObjectKindKey(e.kind));
        eObj.insert(QStringLiteral("phase"), migrationPhaseKey(e.phase));
        eObj.insert(QStringLiteral("category"), migrationErrorCategoryKey(e.category));
        eObj.insert(QStringLiteral("failedSql"), e.failedSql);
        eObj.insert(QStringLiteral("errorCode"), e.errorCode);
        eObj.insert(QStringLiteral("rawMessage"), e.rawMessage);
        eObj.insert(QStringLiteral("occurredAt"), e.occurredAt);
        eObj.insert(QStringLiteral("retryCount"), e.retryCount);
        eObj.insert(QStringLiteral("failedBatch"), e.failedBatch);
        eObj.insert(QStringLiteral("failedRowOffset"), e.failedRowOffset);
        eObj.insert(QStringLiteral("suggestedAction"), e.suggestedAction);
        eObj.insert(QStringLiteral("resolvedManually"), e.resolvedManually);
        errorsArr.append(eObj);
    }
    obj.insert(QStringLiteral("errors"), errorsArr);

    obj.insert(QStringLiteral("preChecks"), preChecksToJson(report.preChecks));
    if (report.sourcePortrait.databaseKind != DatabaseKind::Unknown)
        obj.insert(QStringLiteral("sourcePortrait"), sourcePortraitToJson(report.sourcePortrait));
    if (report.targetPortrait.databaseKind != DatabaseKind::Unknown)
        obj.insert(QStringLiteral("targetPortrait"), targetPortraitToJson(report.targetPortrait));
    obj.insert(QStringLiteral("verification"), verificationToJson(report.verification));
    if (!report.aiHealthSummary.trimmed().isEmpty())
        obj.insert(QStringLiteral("aiHealthSummary"), report.aiHealthSummary);
    if (!report.aiResidualRisks.isEmpty())
        obj.insert(QStringLiteral("aiResidualRisks"), QJsonArray::fromStringList(report.aiResidualRisks));
    if (!report.aiPreGoLiveChecklist.isEmpty())
        obj.insert(QStringLiteral("aiPreGoLiveChecklist"), QJsonArray::fromStringList(report.aiPreGoLiveChecklist));
    if (!report.aiIndexRecommendations.isEmpty())
        obj.insert(QStringLiteral("aiIndexRecommendations"), QJsonArray::fromStringList(report.aiIndexRecommendations));
    return obj;
}

MigrationTaskReport reportFromJson(const QJsonObject &obj) {
    MigrationTaskReport report;
    report.taskId = obj.value(QStringLiteral("taskId")).toString();
    report.sourceName = obj.value(QStringLiteral("sourceName")).toString();
    report.targetName = obj.value(QStringLiteral("targetName")).toString();
    report.sourceDriver = databaseKindFromKey(obj.value(QStringLiteral("sourceDriver")).toString());
    report.targetDriver = databaseKindFromKey(obj.value(QStringLiteral("targetDriver")).toString());
    report.sourceVersion = obj.value(QStringLiteral("sourceVersion")).toString();
    report.targetVersion = obj.value(QStringLiteral("targetVersion")).toString();
    report.startedAt = obj.value(QStringLiteral("startedAt")).toString();
    report.finishedAt = obj.value(QStringLiteral("finishedAt")).toString();
    report.elapsedMs = obj.value(QStringLiteral("elapsedMs")).toVariant().toLongLong();
    report.modeSummary = obj.value(QStringLiteral("modeSummary")).toString();
    report.paused = obj.value(QStringLiteral("paused")).toBool(false);
    report.cancelled = obj.value(QStringLiteral("cancelled")).toBool(false);
    report.totalMigratedRows = obj.value(QStringLiteral("totalMigratedRows")).toVariant().toLongLong();
    report.totalFailedRows = obj.value(QStringLiteral("totalFailedRows")).toVariant().toLongLong();
    report.sourceTotalBytes = obj.value(QStringLiteral("sourceTotalBytes")).toVariant().toLongLong();
    report.targetTotalBytes = obj.value(QStringLiteral("targetTotalBytes")).toVariant().toLongLong();

    const QJsonObject stepElapsedObj = obj.value(QStringLiteral("stepElapsedMs")).toObject();
    for (auto it = stepElapsedObj.begin(); it != stepElapsedObj.end(); ++it)
        report.stepElapsedMs.insert(it.key(), it.value().toVariant().toLongLong());

    const QJsonObject errCountsObj = obj.value(QStringLiteral("errorCategoryCounts")).toObject();
    for (auto it = errCountsObj.begin(); it != errCountsObj.end(); ++it)
        report.errorCategoryCounts.insert(migrationErrorCategoryFromKey(it.key()), it.value().toInt());

    for (const QJsonValue &val : obj.value(QStringLiteral("objects")).toArray()) {
        const QJsonObject oObj = val.toObject();
        MigrationObjectResult o;
        o.objectKey = oObj.value(QStringLiteral("objectKey")).toString();
        o.parentObjectKey = oObj.value(QStringLiteral("parentObjectKey")).toString();
        o.schema = oObj.value(QStringLiteral("schema")).toString();
        o.objectName = oObj.value(QStringLiteral("objectName")).toString();
        o.targetName = oObj.value(QStringLiteral("targetName")).toString();
        o.kind = migrationObjectKindFromKey(oObj.value(QStringLiteral("kind")).toString());
        o.stageOrder = oObj.value(QStringLiteral("stageOrder")).toInt(migrationStageOrder(o.kind));
        o.status = oObj.value(QStringLiteral("status")).toString();
        o.sourceRows = oObj.value(QStringLiteral("sourceRows")).toVariant().toLongLong();
        o.migratedRows = oObj.value(QStringLiteral("migratedRows")).toVariant().toLongLong();
        o.targetRows = oObj.value(QStringLiteral("targetRows")).toVariant().toLongLong();
        o.elapsedMs = oObj.value(QStringLiteral("elapsedMs")).toVariant().toLongLong();
        o.schemaApplied = oObj.value(QStringLiteral("schemaApplied")).toBool(false);
        o.sourceDdl = oObj.value(QStringLiteral("sourceDdl")).toString();
        o.targetDdl = oObj.value(QStringLiteral("targetDdl")).toString();
        o.errorSummary = oObj.value(QStringLiteral("errorSummary")).toString();
        o.semanticAudit = auditFromJson(oObj["semanticAudit"].toObject());
        o.disposition = auditValue(oObj["disposition"], dispositionKeys, ConversionDisposition::Equivalent);
        o.storageTypeLabel = oObj["storageTypeLabel"].toString();
        o.incompatibilityCategory = oObj["incompatibilityCategory"].toString();
        o.incompatibilityReason = oObj["incompatibilityReason"].toString();
        o.migrationImpact = oObj["migrationImpact"].toString();
        o.migrationRecommendation = oObj["migrationRecommendation"].toString();
        report.objects.append(std::move(o));
    }

    for (const QJsonValue &val : obj.value(QStringLiteral("errors")).toArray()) {
        const QJsonObject eObj = val.toObject();
        MigrationErrorRecord e;
        e.taskId = eObj.value(QStringLiteral("taskId")).toString();
        e.stepId = eObj.value(QStringLiteral("stepId")).toString();
        e.objectKey = eObj.value(QStringLiteral("objectKey")).toString();
        e.schema = eObj.value(QStringLiteral("schema")).toString();
        e.objectName = eObj.value(QStringLiteral("objectName")).toString();
        e.kind = migrationObjectKindFromKey(eObj.value(QStringLiteral("kind")).toString());
        e.phase = migrationPhaseFromKey(eObj.value(QStringLiteral("phase")).toString());
        e.category = migrationErrorCategoryFromKey(eObj.value(QStringLiteral("category")).toString());
        e.failedSql = eObj.value(QStringLiteral("failedSql")).toString();
        e.errorCode = eObj.value(QStringLiteral("errorCode")).toString();
        e.rawMessage = eObj.value(QStringLiteral("rawMessage")).toString();
        e.occurredAt = eObj.value(QStringLiteral("occurredAt")).toString();
        e.retryCount = eObj.value(QStringLiteral("retryCount")).toInt();
        e.failedBatch = eObj.value(QStringLiteral("failedBatch")).toInt(-1);
        e.failedRowOffset = eObj.contains(QStringLiteral("failedRowOffset"))
                                ? eObj.value(QStringLiteral("failedRowOffset")).toVariant().toLongLong()
                                : -1;
        e.suggestedAction = eObj.value(QStringLiteral("suggestedAction")).toString();
        e.resolvedManually = eObj.value(QStringLiteral("resolvedManually")).toBool(false);
        report.errors.append(std::move(e));
    }

    report.preChecks = preChecksFromJson(obj.value(QStringLiteral("preChecks")).toArray());
    if (obj.contains(QStringLiteral("sourcePortrait")))
        report.sourcePortrait = sourcePortraitFromJson(obj.value(QStringLiteral("sourcePortrait")).toObject());
    if (obj.contains(QStringLiteral("targetPortrait")))
        report.targetPortrait = targetPortraitFromJson(obj.value(QStringLiteral("targetPortrait")).toObject());
    report.verification = verificationFromJson(obj.value(QStringLiteral("verification")).toObject());
    report.aiHealthSummary = obj.value(QStringLiteral("aiHealthSummary")).toString();
    report.aiResidualRisks = stringListFromJsonArray(obj.value(QStringLiteral("aiResidualRisks")).toArray());
    report.aiPreGoLiveChecklist = stringListFromJsonArray(obj.value(QStringLiteral("aiPreGoLiveChecklist")).toArray());
    report.aiIndexRecommendations = stringListFromJsonArray(obj.value(QStringLiteral("aiIndexRecommendations")).toArray());
    return report;
}

QJsonObject logEntryToJson(const MigrationTaskLogEntry &entry) {
    QJsonObject obj;
    obj.insert(QStringLiteral("timestamp"), entry.timestamp);
    obj.insert(QStringLiteral("stepId"), entry.stepId);
    obj.insert(QStringLiteral("level"), entry.level);
    obj.insert(QStringLiteral("objectName"), entry.objectName);
    obj.insert(QStringLiteral("message"), entry.message);
    return obj;
}

MigrationTaskLogEntry logEntryFromJson(const QJsonObject &obj) {
    MigrationTaskLogEntry entry;
    entry.timestamp = obj.value(QStringLiteral("timestamp")).toString();
    entry.stepId = obj.value(QStringLiteral("stepId")).toString();
    entry.level = obj.value(QStringLiteral("level")).toString();
    entry.objectName = obj.value(QStringLiteral("objectName")).toString();
    entry.message = obj.value(QStringLiteral("message")).toString();
    return entry;
}

} // namespace

QString migrationTaskStatusKey(MigrationTaskStatus status) {
    switch (status) {
    case MigrationTaskStatus::Pending:
        return QStringLiteral("pending");
    case MigrationTaskStatus::Profiling:
        return QStringLiteral("profiling");
    case MigrationTaskStatus::PreChecking:
        return QStringLiteral("prechecking");
    case MigrationTaskStatus::Running:
        return QStringLiteral("running");
    case MigrationTaskStatus::Paused:
        return QStringLiteral("paused");
    case MigrationTaskStatus::Completed:
        return QStringLiteral("completed");
    case MigrationTaskStatus::CompletedWithErrors:
        return QStringLiteral("completed_with_errors");
    case MigrationTaskStatus::Confirmed:
        return QStringLiteral("confirmed");
    case MigrationTaskStatus::Archived:
        return QStringLiteral("archived");
    }
    return QStringLiteral("pending");
}

QString migrationTaskStatusLabel(MigrationTaskStatus status) {
    switch (status) {
    case MigrationTaskStatus::Pending:
        return quesail::trText(QStringLiteral("待启动"));
    case MigrationTaskStatus::Profiling:
        return quesail::trText(QStringLiteral("画像中"));
    case MigrationTaskStatus::PreChecking:
        return quesail::trText(QStringLiteral("校验中"));
    case MigrationTaskStatus::Running:
        return quesail::trText(QStringLiteral("迁移中"));
    case MigrationTaskStatus::Paused:
        return quesail::trText(QStringLiteral("已暂停"));
    case MigrationTaskStatus::Completed:
        return quesail::trText(QStringLiteral("迁移完成"));
    case MigrationTaskStatus::CompletedWithErrors:
        return quesail::trText(QStringLiteral("部分失败"));
    case MigrationTaskStatus::Confirmed:
        return quesail::trText(QStringLiteral("结果确认"));
    case MigrationTaskStatus::Archived:
        return quesail::trText(QStringLiteral("已归档"));
    }
    return quesail::trText(QStringLiteral("待启动"));
}

MigrationTaskStatus migrationTaskStatusFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("profiling"))
        return MigrationTaskStatus::Profiling;
    if (k == QLatin1String("prechecking") || k == QLatin1String("pre_checking"))
        return MigrationTaskStatus::PreChecking;
    if (k == QLatin1String("running"))
        return MigrationTaskStatus::Running;
    if (k == QLatin1String("paused"))
        return MigrationTaskStatus::Paused;
    if (k == QLatin1String("completed"))
        return MigrationTaskStatus::Completed;
    if (k == QLatin1String("completed_with_errors") || k == QLatin1String("completedwitherrors"))
        return MigrationTaskStatus::CompletedWithErrors;
    if (k == QLatin1String("confirmed"))
        return MigrationTaskStatus::Confirmed;
    if (k == QLatin1String("archived"))
        return MigrationTaskStatus::Archived;
    return MigrationTaskStatus::Pending;
}

QString migrationTaskStepKey(MigrationTaskStepId step) {
    switch (step) {
    case MigrationTaskStepId::S1_SourcePortrait:
        return QStringLiteral("S1");
    case MigrationTaskStepId::S2_TargetPortrait:
        return QStringLiteral("S2");
    case MigrationTaskStepId::S3_PreCheck:
        return QStringLiteral("S3");
    case MigrationTaskStepId::S4_ObjectDefinitions:
        return QStringLiteral("S4");
    case MigrationTaskStepId::S5_DataMigration:
        return QStringLiteral("S5");
    case MigrationTaskStepId::S6_PostConstraints:
        return QStringLiteral("S6");
    case MigrationTaskStepId::S7_PostVerify:
        return QStringLiteral("S7");
    case MigrationTaskStepId::S8_SummaryReport:
        return QStringLiteral("S8");
    }
    return QStringLiteral("S1");
}

QVector<MigrationStepState> defaultMigrationTaskSteps() {
    auto makeStep = [](MigrationTaskStepId id, const QString &name, bool skippable) {
        MigrationStepState s;
        s.step = id;
        s.id = migrationTaskStepKey(id);
        s.name = name;
        s.skippable = skippable;
        s.status = QStringLiteral("pending");
        return s;
    };

    return {
        makeStep(MigrationTaskStepId::S1_SourcePortrait, QStringLiteral("源库画像"), true),
        makeStep(MigrationTaskStepId::S2_TargetPortrait, QStringLiteral("目标库画像"), true),
        makeStep(MigrationTaskStepId::S3_PreCheck, QStringLiteral("迁移前校验"), false),
        makeStep(MigrationTaskStepId::S4_ObjectDefinitions, QStringLiteral("对象定义迁移"), false),
        makeStep(MigrationTaskStepId::S5_DataMigration, QStringLiteral("全量数据迁移"), true),
        makeStep(MigrationTaskStepId::S6_PostConstraints, QStringLiteral("约束与索引后建"), true),
        makeStep(MigrationTaskStepId::S7_PostVerify, QStringLiteral("迁移后校验"), true),
        makeStep(MigrationTaskStepId::S8_SummaryReport, QStringLiteral("汇总报告"), false),
    };
}

QVector<MigrationTaskLogEntry> filterMigrationLogs(const QVector<MigrationTaskLogEntry> &logs,
                                                   const QString &stepFilter,
                                                   const QString &levelFilter,
                                                   const QString &objectFilter) {
    const QString step = stepFilter.trimmed();
    const QString level = levelFilter.trimmed();
    const QString obj = objectFilter.trimmed();

    const bool filterStep = !step.isEmpty() && step.compare(QLatin1String("ALL"), Qt::CaseInsensitive) != 0;
    const bool filterLevel = !level.isEmpty() && level.compare(QLatin1String("ALL"), Qt::CaseInsensitive) != 0;
    const bool filterObject = !obj.isEmpty();

    if (!filterStep && !filterLevel && !filterObject)
        return logs;

    QVector<MigrationTaskLogEntry> result;
    result.reserve(logs.size());
    for (const MigrationTaskLogEntry &entry : logs) {
        if (filterStep && entry.stepId.trimmed().compare(step, Qt::CaseInsensitive) != 0)
            continue;
        if (filterLevel && entry.level.trimmed().compare(level, Qt::CaseInsensitive) != 0)
            continue;
        if (filterObject &&
            !entry.objectName.contains(obj, Qt::CaseInsensitive) &&
            !entry.message.contains(obj, Qt::CaseInsensitive)) {
            continue;
        }
        result.append(entry);
    }
    return result;
}

bool isMigrationTaskTitleAvailable(const QString &taskDir, const QString &title, const QString &excludeTaskId) {
    const QString candidate = title.trimmed();
    if (candidate.isEmpty())
        return false;
    if (taskDir.trimmed().isEmpty())
        return true;
    const QVector<MigrationTaskRecord> existing = listMigrationTasks(taskDir);
    for (const MigrationTaskRecord &t : existing) {
        if (!excludeTaskId.isEmpty() && t.taskId == excludeTaskId)
            continue;
        if (t.title.trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
            return false;
    }
    return true;
}

QString generateUniqueMigrationTaskTitle(const QString &taskDir, const QString &baseTitle) {
    const QString base = baseTitle.trimmed().isEmpty() ? QStringLiteral("迁移任务") : baseTitle.trimmed();
    if (isMigrationTaskTitleAvailable(taskDir, base))
        return base;
    for (int i = 2; i < 10000; ++i) {
        const QString candidate = QStringLiteral("%1 %2").arg(base).arg(i);
        if (isMigrationTaskTitleAvailable(taskDir, candidate))
            return candidate;
    }
    return QStringLiteral("%1 %2").arg(base, QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMddHHmmss")));
}

bool saveMigrationTask(const QString &taskDir, const MigrationTaskRecord &record, QString *errorOut) {
    if (taskDir.trimmed().isEmpty() || record.taskId.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("任务目录或任务 ID 为空");
        return false;
    }

    const QString trimmedTitle = record.title.trimmed();
    if (!trimmedTitle.isEmpty() && !isMigrationTaskTitleAvailable(taskDir, trimmedTitle, record.taskId)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(trimmedTitle);
        return false;
    }

    QDir dir(taskDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建迁移任务目录：%1")).arg(taskDir);
        return false;
    }

    // Never persist credentials, passwords, API keys, or secret tokens in task JSON files.
    QJsonObject root;
    root.insert(QStringLiteral("taskId"), record.taskId);
    root.insert(QStringLiteral("title"), trimmedTitle);
    root.insert(QStringLiteral("sourceProfileId"), record.sourceProfileId);
    root.insert(QStringLiteral("targetProfileId"), record.targetProfileId);
    if (!record.sourceDatabase.isEmpty())
        root.insert(QStringLiteral("sourceDatabase"), record.sourceDatabase);
    if (!record.targetDatabase.isEmpty())
        root.insert(QStringLiteral("targetDatabase"), record.targetDatabase);
    root.insert(QStringLiteral("sourceName"), record.sourceName);
    root.insert(QStringLiteral("targetName"), record.targetName);
    root.insert(QStringLiteral("sourceSchemas"), QJsonArray::fromStringList(record.sourceSchemas));
    root.insert(QStringLiteral("targetSchema"), record.targetSchema);
    root.insert(QStringLiteral("sourceDriver"), databaseKindKey(record.sourceDriver));
    root.insert(QStringLiteral("targetDriver"), databaseKindKey(record.targetDriver));
    root.insert(QStringLiteral("status"), migrationTaskStatusKey(record.status));
    root.insert(QStringLiteral("createdAt"), record.createdAt);
    root.insert(QStringLiteral("updatedAt"),
                record.updatedAt.isEmpty() ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                                           : record.updatedAt);
    root.insert(QStringLiteral("archivedAt"), record.archivedAt);

    QJsonArray stepsArr;
    for (const MigrationStepState &s : record.steps)
        stepsArr.append(stepStateToJson(s));
    root.insert(QStringLiteral("steps"), stepsArr);

    root.insert(QStringLiteral("sourcePortrait"), sourcePortraitToJson(record.sourcePortrait));
    root.insert(QStringLiteral("targetPortrait"), targetPortraitToJson(record.targetPortrait));
    root.insert(QStringLiteral("preChecks"), preChecksToJson(record.preChecks));
    root.insert(QStringLiteral("lengthPolicy"), lengthPolicyToJson(record.lengthPolicy));
    root.insert(QStringLiteral("options"), executionOptionsToJson(record.options));
    root.insert(QStringLiteral("report"), reportToJson(record.report));

    QJsonArray logsArr;
    for (const MigrationTaskLogEntry &entry : record.logs)
        logsArr.append(logEntryToJson(entry));
    root.insert(QStringLiteral("logs"), logsArr);

    const QString path = taskFilePath(taskDir, record.taskId);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("打开迁移任务文件失败：%1")).arg(file.errorString());
        return false;
    }

    const QByteArray jsonBytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(jsonBytes) != jsonBytes.size() || !file.commit()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("保存迁移任务文件失败：%1")).arg(file.errorString());
        return false;
    }
    return true;
}

bool loadMigrationTask(const QString &taskDir, const QString &taskId, MigrationTaskRecord &out) {
    if (taskDir.trimmed().isEmpty() || taskId.trimmed().isEmpty())
        return false;

    QFile file(taskFilePath(taskDir, taskId));
    if (!file.open(QIODevice::ReadOnly))
        return false;

    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return false;

    const QJsonObject root = doc.object();
    out = MigrationTaskRecord{};
    out.taskId = root.value(QStringLiteral("taskId")).toString();
    if (out.taskId.isEmpty())
        return false;

    out.title = root.value(QStringLiteral("title")).toString();
    out.sourceProfileId = root.value(QStringLiteral("sourceProfileId")).toString();
    out.targetProfileId = root.value(QStringLiteral("targetProfileId")).toString();
    out.sourceDatabase = root.value(QStringLiteral("sourceDatabase")).toString();
    out.targetDatabase = root.value(QStringLiteral("targetDatabase")).toString();
    out.sourceName = root.value(QStringLiteral("sourceName")).toString();
    out.targetName = root.value(QStringLiteral("targetName")).toString();
    out.sourceSchemas = stringListFromJsonArray(root.value(QStringLiteral("sourceSchemas")).toArray());
    out.targetSchema = root.value(QStringLiteral("targetSchema")).toString();
    out.sourceDriver = databaseKindFromKey(root.value(QStringLiteral("sourceDriver")).toString());
    out.targetDriver = databaseKindFromKey(root.value(QStringLiteral("targetDriver")).toString());
    out.status = migrationTaskStatusFromKey(root.value(QStringLiteral("status")).toString());
    out.createdAt = root.value(QStringLiteral("createdAt")).toString();
    out.updatedAt = root.value(QStringLiteral("updatedAt")).toString();
    out.archivedAt = root.value(QStringLiteral("archivedAt")).toString();

    for (const QJsonValue &val : root.value(QStringLiteral("steps")).toArray())
        out.steps.append(stepStateFromJson(val.toObject()));

    out.sourcePortrait = sourcePortraitFromJson(root.value(QStringLiteral("sourcePortrait")).toObject());
    out.targetPortrait = targetPortraitFromJson(root.value(QStringLiteral("targetPortrait")).toObject());
    out.preChecks = preChecksFromJson(root.value(QStringLiteral("preChecks")).toArray());
    out.options = executionOptionsFromJson(root.value(QStringLiteral("options")).toObject());
    if (root.contains(QStringLiteral("lengthPolicy")))
        out.lengthPolicy = lengthPolicyFromJson(root.value(QStringLiteral("lengthPolicy")).toObject());
    else
        out.lengthPolicy = out.options.lengthPolicy;
    out.report = reportFromJson(root.value(QStringLiteral("report")).toObject());
    if (out.report.sourcePortrait.databaseKind == DatabaseKind::Unknown &&
        out.sourcePortrait.databaseKind != DatabaseKind::Unknown)
        out.report.sourcePortrait = out.sourcePortrait;
    if (out.report.targetPortrait.databaseKind == DatabaseKind::Unknown &&
        out.targetPortrait.databaseKind != DatabaseKind::Unknown)
        out.report.targetPortrait = out.targetPortrait;

    for (const QJsonValue &val : root.value(QStringLiteral("logs")).toArray())
        out.logs.append(logEntryFromJson(val.toObject()));

    return true;
}

QVector<MigrationTaskRecord> listMigrationTasks(const QString &taskDir) {
    QVector<MigrationTaskRecord> list;
    QDir dir(taskDir);
    if (!dir.exists())
        return list;

    const QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files);
    list.reserve(files.size());
    for (const QFileInfo &fi : files) {
        MigrationTaskRecord record;
        if (loadMigrationTask(taskDir, fi.completeBaseName(), record))
            list.push_back(std::move(record));
    }

    std::sort(list.begin(), list.end(), [](const MigrationTaskRecord &a, const MigrationTaskRecord &b) {
        if (a.updatedAt != b.updatedAt)
            return a.updatedAt > b.updatedAt;
        if (a.createdAt != b.createdAt)
            return a.createdAt > b.createdAt;
        return a.taskId < b.taskId;
    });
    return list;
}

bool archiveMigrationTask(const QString &taskDir, const QString &taskId, QString *errorOut) {
    MigrationTaskRecord record;
    if (!loadMigrationTask(taskDir, taskId, record)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("未找到要归档的迁移任务：%1")).arg(taskId);
        return false;
    }

    const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    record.status = MigrationTaskStatus::Archived;
    if (record.archivedAt.isEmpty())
        record.archivedAt = now;
    record.updatedAt = now;
    return saveMigrationTask(taskDir, record, errorOut);
}

bool deleteMigrationTask(const QString &taskDir, const QString &taskId) {
    if (taskDir.trimmed().isEmpty() || taskId.trimmed().isEmpty())
        return false;
    const bool removedTask = QFile::remove(taskFilePath(taskDir, taskId));
    const bool removedMemory = deleteMigrationMemory(taskDir, taskId);
    return removedTask || removedMemory;
}

QJsonObject buildMigrationNotificationPayload(const MigrationTaskRecord &task, const QString &eventName) {
    QJsonObject payload;
    payload.insert(QStringLiteral("event"), eventName);
    payload.insert(QStringLiteral("taskId"), task.taskId);
    payload.insert(QStringLiteral("title"), task.title);
    payload.insert(QStringLiteral("status"), migrationTaskStatusKey(task.status));
    payload.insert(QStringLiteral("sourceName"), task.sourceName);
    payload.insert(QStringLiteral("targetName"), task.targetName);
    payload.insert(QStringLiteral("totalMigratedRows"), task.report.totalMigratedRows);
    payload.insert(QStringLiteral("totalFailedRows"), task.report.totalFailedRows);
    payload.insert(QStringLiteral("errorCount"), task.report.errors.size());
    payload.insert(QStringLiteral("elapsedMs"), task.report.elapsedMs);
    payload.insert(QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    return payload;
}

bool sendMigrationWebhookNotification(const QString &webhookUrl, const QJsonObject &payload, QString *errorOut) {
    const QUrl url(webhookUrl.trimmed());
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || url.host().isEmpty() ||
        (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        if (errorOut)
            *errorOut = QStringLiteral("Webhook URL 无效，仅支持 http 或 https 协议");
        return false;
    }

    if (!QCoreApplication::instance()) {
        if (errorOut)
            *errorOut = QStringLiteral("缺少 Qt 事件循环上下文，无法发送 Webhook 通知");
        return false;
    }

    QNetworkAccessManager manager;
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setRawHeader("Accept", "application/json");

    const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = manager.post(request, body);
    if (!reply) {
        if (errorOut)
            *errorOut = QStringLiteral("创建 Webhook 网络请求失败");
        return false;
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;

    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });

    if (!reply->isFinished()) {
        timer.start(8000);
        loop.exec();
    }
    timer.stop();

    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrText = reply->errorString();
    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    delete reply;

    if (timedOut) {
        if (errorOut)
            *errorOut = QStringLiteral("Webhook 通知请求超时（8000 ms）");
        return false;
    }

    if (httpStatus >= 200 && httpStatus <= 299 && netErr == QNetworkReply::NoError)
        return true;

    if (errorOut) {
        if (httpStatus > 0)
            *errorOut = quesail::trText(QStringLiteral("Webhook 通知失败（HTTP %1）：%2")).arg(httpStatus).arg(netErrText);
        else
            *errorOut = quesail::trText(QStringLiteral("Webhook 通知网络错误：%1")).arg(netErrText);
    }
    return false;
}

} // namespace quesail
