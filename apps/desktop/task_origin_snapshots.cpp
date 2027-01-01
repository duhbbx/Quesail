// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "task_origin_snapshots.hpp"

#include "components.hpp"
#include "data_compare_pane.hpp"
#include "data_generator_pane.hpp"
#include "data_pane.hpp"
#include "data_transfer_pane.hpp"
#include "import_wizard_dialog.hpp"
#include "main_window.hpp"
#include "main_window_internal.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "schema_compare_pane.hpp"
#include "table_task_dialog.hpp"
#include "task_center.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <algorithm>

namespace quesail::ui {
namespace {

QJsonObject nodeToJson(const quesail::CatalogNode &node) {
    QJsonObject obj;
    obj.insert(QStringLiteral("kind"), node.kind);
    obj.insert(QStringLiteral("name"), node.name);
    obj.insert(QStringLiteral("database"), node.database);
    obj.insert(QStringLiteral("schema"), node.schema);
    obj.insert(QStringLiteral("object"), node.object);
    obj.insert(QStringLiteral("key"), node.key);
    return obj;
}

quesail::CatalogNode nodeFromJson(const QJsonObject &obj) {
    quesail::CatalogNode node;
    node.kind = obj.value(QStringLiteral("kind")).toString();
    node.name = obj.value(QStringLiteral("name")).toString();
    node.database = obj.value(QStringLiteral("database")).toString();
    node.schema = obj.value(QStringLiteral("schema")).toString();
    node.object = obj.value(QStringLiteral("object")).toString();
    node.key = obj.value(QStringLiteral("key")).toString();
    return node;
}

QJsonArray cappedStringArray(const QStringList &items, int maxCount = kMaxTaskOriginFileEntries) {
    QJsonArray arr;
    const int limit = qMin(int(items.size()), maxCount);
    for (int i = 0; i < limit; ++i)
        arr.append(items.at(i));
    return arr;
}

QStringList readStringArray(const QJsonValue &val, int maxCount = kMaxTaskOriginFileEntries) {
    QStringList out;
    const auto arr = val.toArray();
    const int limit = qMin(int(arr.size()), maxCount);
    for (int i = 0; i < limit; ++i) {
        const QString s = arr.at(i).toString();
        if (!s.isEmpty())
            out << s;
    }
    return out;
}

bool hasProfile(const QVector<quesail::ConnectionProfile> &profiles, const QString &profileId) {
    if (profileId.isEmpty())
        return false;
    return std::any_of(profiles.cbegin(), profiles.cend(),
                       [&](const quesail::ConnectionProfile &p) { return p.id == profileId; });
}

void selectComboByData(quesail::ui::Select *combo, const QString &data) {
    if (!combo || data.isEmpty())
        return;
    const int idx = combo->findData(data);
    if (idx >= 0)
        combo->setCurrentIndex(idx);
}

bool matchScopeCombo(quesail::ui::Select *combo, const QString &database, const QString &schema) {
    if (!combo || combo->count() == 0)
        return false;
    const bool hasNodes = combo->itemData(0).canConvert<quesail::CatalogNode>();
    if (!hasNodes)
        return false;
    for (int i = 0; i < combo->count(); ++i) {
        const auto node = combo->itemData(i).value<quesail::CatalogNode>();
        const bool dbMatch = database.isEmpty() || node.database == database;
        const bool schemaMatch = schema.isEmpty() || node.schema == schema || node.name == schema;
        if (dbMatch && schemaMatch) {
            if (combo->currentIndex() != i)
                combo->setCurrentIndex(i);
            return true;
        }
    }
    return false;
}

bool matchTableCombo(quesail::ui::Select *combo, const QString &tableName) {
    if (!combo || combo->count() == 0 || tableName.isEmpty())
        return false;
    const bool hasNodes = combo->itemData(0).canConvert<quesail::CatalogNode>();
    if (!hasNodes)
        return false;
    for (int i = 0; i < combo->count(); ++i) {
        const auto node = combo->itemData(i).value<quesail::CatalogNode>();
        if (node.object == tableName || node.name == tableName ||
            node.object.compare(tableName, Qt::CaseInsensitive) == 0) {
            if (combo->currentIndex() != i)
                combo->setCurrentIndex(i);
            return true;
        }
    }
    return false;
}

} // namespace

QString serializeOriginPayload(const QJsonObject &obj) {
    if (obj.isEmpty())
        return {};
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (bytes.size() > kMaxTaskOriginPayloadBytes)
        return {};
    return QString::fromUtf8(bytes);
}

std::optional<QJsonObject> parseOriginPayload(const QString &json) {
    if (json.trimmed().isEmpty())
        return std::nullopt;
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isObject())
        return std::nullopt;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    return obj;
}

QJsonObject sqlFileSnapshotToJson(const SqlFileTaskSnapshot &s) {
    return QJsonObject{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("profileId"), s.profileId},
        {QStringLiteral("database"), s.database},
        {QStringLiteral("schema"), s.schema},
        {QStringLiteral("files"), cappedStringArray(s.files)},
        {QStringLiteral("encoding"), s.encoding},
        {QStringLiteral("transaction"), s.transaction},
        {QStringLiteral("continueOnError"), s.continueOnError},
        {QStringLiteral("expandReferences"), s.expandReferences},
        {QStringLiteral("disableForeignKeys"), s.disableForeignKeys},
        {QStringLiteral("autoClose"), s.autoClose}
    };
}

std::optional<SqlFileTaskSnapshot> sqlFileSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    SqlFileTaskSnapshot s;
    s.profileId = obj.value(QStringLiteral("profileId")).toString();
    if (s.profileId.isEmpty())
        return std::nullopt;
    s.database = obj.value(QStringLiteral("database")).toString();
    s.schema = obj.value(QStringLiteral("schema")).toString();
    s.files = readStringArray(obj.value(QStringLiteral("files")));
    s.encoding = obj.value(QStringLiteral("encoding")).toInt(-1);
    s.transaction = obj.value(QStringLiteral("transaction")).toBool(false);
    s.continueOnError = obj.value(QStringLiteral("continueOnError")).toBool(false);
    s.expandReferences = obj.value(QStringLiteral("expandReferences")).toBool(false);
    s.disableForeignKeys = obj.value(QStringLiteral("disableForeignKeys")).toBool(false);
    s.autoClose = obj.value(QStringLiteral("autoClose")).toBool(false);
    return s;
}

quesail::TableTask TableTaskSnapshot::toTableTask() const {
    quesail::TableTask task;
    task.node = node;
    task.action = static_cast<quesail::TableAction>(action);
    task.targetName = targetName;
    task.path = path;
    task.option = option;
    task.grantee = grantee;
    task.granteeHost = granteeHost;
    task.dimension = dimension;
    task.privileges = privileges;
    task.generationRules = generationRules;
    task.generation.sizeMode = static_cast<quesail::GenerationSizeMode>(generationSizeMode);
    task.generation.size = generationSize;
    task.generation.seed = quint64(qMax<qint64>(1, generationSeed));
    task.revoke = revoke;
    task.withData = withData;
    task.cascade = cascade;
    task.maxRows = maxRows;
    return task;
}

QJsonObject tableTaskSnapshotToJson(const QString &profileId, const quesail::TableTask &t) {
    return QJsonObject{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("node"), nodeToJson(t.node)},
        {QStringLiteral("action"), int(t.action)},
        {QStringLiteral("targetName"), t.targetName},
        {QStringLiteral("path"), t.path},
        {QStringLiteral("option"), t.option},
        {QStringLiteral("grantee"), t.grantee},
        {QStringLiteral("granteeHost"), t.granteeHost},
        {QStringLiteral("dimension"), t.dimension},
        {QStringLiteral("privileges"), cappedStringArray(t.privileges, 128)},
        {QStringLiteral("generationRules"), t.generationRules},
        {QStringLiteral("generationSizeMode"), int(t.generation.sizeMode)},
        {QStringLiteral("generationSize"), t.generation.size},
        {QStringLiteral("generationSeed"), qint64(t.generation.seed)},
        {QStringLiteral("revoke"), t.revoke},
        {QStringLiteral("withData"), t.withData},
        {QStringLiteral("cascade"), t.cascade},
        {QStringLiteral("maxRows"), t.maxRows}
    };
}

std::optional<TableTaskSnapshot> tableTaskSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    TableTaskSnapshot s;
    s.profileId = obj.value(QStringLiteral("profileId")).toString();
    s.node = nodeFromJson(obj.value(QStringLiteral("node")).toObject());
    if (s.profileId.isEmpty() || s.node.object.isEmpty())
        return std::nullopt;
    s.action = obj.value(QStringLiteral("action")).toInt(int(quesail::TableAction::CountRows));
    if (s.action < int(quesail::TableAction::Rename) || s.action > int(quesail::TableAction::BuildBI))
        return std::nullopt;
    s.targetName = obj.value(QStringLiteral("targetName")).toString();
    s.path = obj.value(QStringLiteral("path")).toString();
    s.option = obj.value(QStringLiteral("option")).toString();
    s.grantee = obj.value(QStringLiteral("grantee")).toString();
    s.granteeHost = obj.value(QStringLiteral("granteeHost")).toString(QStringLiteral("%"));
    s.dimension = obj.value(QStringLiteral("dimension")).toString();
    s.privileges = readStringArray(obj.value(QStringLiteral("privileges")), 128);
    s.generationRules = obj.value(QStringLiteral("generationRules")).toObject();
    s.generationSizeMode = obj.value(QStringLiteral("generationSizeMode")).toInt(0);
    s.generationSize = obj.value(QStringLiteral("generationSize")).toString();
    s.generationSeed = qMax<qint64>(1, obj.value(QStringLiteral("generationSeed")).toVariant().toLongLong());
    s.revoke = obj.value(QStringLiteral("revoke")).toBool(false);
    s.withData = obj.value(QStringLiteral("withData")).toBool(true);
    s.cascade = obj.value(QStringLiteral("cascade")).toBool(false);
    s.maxRows = obj.value(QStringLiteral("maxRows")).toInt(100000);
    return s;
}

QJsonObject importWizardSnapshotToJson(const ImportWizardSnapshot &s) {
    return QJsonObject{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("profileId"), s.profileId},
        {QStringLiteral("tableNode"), nodeToJson(s.tableNode)},
        {QStringLiteral("files"), cappedStringArray(s.files)},
        {QStringLiteral("sheetIndex"), s.sheetIndex},
        {QStringLiteral("delimiterKey"), s.delimiterKey},
        {QStringLiteral("firstRowHeader"), s.firstRowHeader},
        {QStringLiteral("emptyAsNull"), s.emptyAsNull},
        {QStringLiteral("commaDecimal"), s.commaDecimal},
        {QStringLiteral("useTransaction"), s.useTransaction},
        {QStringLiteral("stopOnError"), s.stopOnError},
        {QStringLiteral("conflictMode"), s.conflictMode}
    };
}

std::optional<ImportWizardSnapshot> importWizardSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    ImportWizardSnapshot s;
    s.profileId = obj.value(QStringLiteral("profileId")).toString();
    s.tableNode = nodeFromJson(obj.value(QStringLiteral("tableNode")).toObject());
    if (s.profileId.isEmpty() || s.tableNode.object.isEmpty())
        return std::nullopt;
    s.files = readStringArray(obj.value(QStringLiteral("files")));
    s.sheetIndex = qMax(0, obj.value(QStringLiteral("sheetIndex")).toInt(0));
    s.delimiterKey = obj.value(QStringLiteral("delimiterKey")).toString(QStringLiteral("auto"));
    s.firstRowHeader = obj.value(QStringLiteral("firstRowHeader")).toBool(true);
    s.emptyAsNull = obj.value(QStringLiteral("emptyAsNull")).toBool(true);
    s.commaDecimal = obj.value(QStringLiteral("commaDecimal")).toBool(false);
    s.useTransaction = obj.value(QStringLiteral("useTransaction")).toBool(true);
    s.stopOnError = obj.value(QStringLiteral("stopOnError")).toBool(false);
    s.conflictMode = obj.value(QStringLiteral("conflictMode")).toInt(0);
    return s;
}

QJsonObject dataGeneratorSnapshotToJson(const DataGeneratorSnapshot &s) {
    return QJsonObject{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("profileId"), s.profileId},
        {QStringLiteral("state"), s.state}
    };
}

std::optional<DataGeneratorSnapshot> dataGeneratorSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    if (!obj.value(QStringLiteral("state")).isObject())
        return std::nullopt;
    DataGeneratorSnapshot s;
    s.profileId = obj.value(QStringLiteral("profileId")).toString();
    s.state = obj.value(QStringLiteral("state")).toObject();
    return s;
}

QJsonObject dataTransferSnapshotToJson(const DataTransferSnapshot &s) {
    return QJsonObject{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("migrationTaskId"), s.migrationTaskId},
        {QStringLiteral("sourceProfileId"), s.sourceProfileId},
        {QStringLiteral("targetProfileId"), s.targetProfileId},
        {QStringLiteral("sourceDatabase"), s.sourceDatabase},
        {QStringLiteral("targetDatabase"), s.targetDatabase},
        {QStringLiteral("sourceSchema"), s.sourceSchema},
        {QStringLiteral("targetSchema"), s.targetSchema},
        {QStringLiteral("pageIndex"), s.pageIndex}
    };
}

std::optional<DataTransferSnapshot> dataTransferSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    DataTransferSnapshot s;
    s.migrationTaskId = obj.value(QStringLiteral("migrationTaskId")).toString();
    s.sourceProfileId = obj.value(QStringLiteral("sourceProfileId")).toString();
    s.targetProfileId = obj.value(QStringLiteral("targetProfileId")).toString();
    s.sourceDatabase = obj.value(QStringLiteral("sourceDatabase")).toString();
    s.targetDatabase = obj.value(QStringLiteral("targetDatabase")).toString();
    s.sourceSchema = obj.value(QStringLiteral("sourceSchema")).toString();
    s.targetSchema = obj.value(QStringLiteral("targetSchema")).toString();
    s.pageIndex = qBound(0, obj.value(QStringLiteral("pageIndex")).toInt(0), 4);
    if (s.migrationTaskId.isEmpty() && s.sourceProfileId.isEmpty() && s.targetProfileId.isEmpty())
        return std::nullopt;
    return s;
}

QJsonObject schemaCompareSnapshotToJson(const SchemaCompareSnapshot &s) {
    return QJsonObject{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("sourceProfileId"), s.sourceProfileId},
        {QStringLiteral("sourceDatabase"), s.sourceDatabase},
        {QStringLiteral("sourceSchema"), s.sourceSchema},
        {QStringLiteral("targetProfileId"), s.targetProfileId},
        {QStringLiteral("targetDatabase"), s.targetDatabase},
        {QStringLiteral("targetSchema"), s.targetSchema},
        {QStringLiteral("ignoreComments"), s.ignoreComments},
        {QStringLiteral("ignoreTableOptions"), s.ignoreTableOptions},
        {QStringLiteral("caseInsensitive"), s.caseInsensitive},
        {QStringLiteral("detectRenames"), s.detectRenames}
    };
}

std::optional<SchemaCompareSnapshot> schemaCompareSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    SchemaCompareSnapshot s;
    s.sourceProfileId = obj.value(QStringLiteral("sourceProfileId")).toString();
    s.targetProfileId = obj.value(QStringLiteral("targetProfileId")).toString();
    if (s.sourceProfileId.isEmpty() || s.targetProfileId.isEmpty())
        return std::nullopt;
    s.sourceDatabase = obj.value(QStringLiteral("sourceDatabase")).toString();
    s.sourceSchema = obj.value(QStringLiteral("sourceSchema")).toString();
    s.targetDatabase = obj.value(QStringLiteral("targetDatabase")).toString();
    s.targetSchema = obj.value(QStringLiteral("targetSchema")).toString();
    s.ignoreComments = obj.value(QStringLiteral("ignoreComments")).toBool(false);
    s.ignoreTableOptions = obj.value(QStringLiteral("ignoreTableOptions")).toBool(false);
    s.caseInsensitive = obj.value(QStringLiteral("caseInsensitive")).toBool(false);
    s.detectRenames = obj.value(QStringLiteral("detectRenames")).toBool(false);
    return s;
}

QJsonObject dataCompareSnapshotToJson(const DataCompareSnapshot &s) {
    return QJsonObject{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("sourceProfileId"), s.sourceProfileId},
        {QStringLiteral("sourceDatabase"), s.sourceDatabase},
        {QStringLiteral("sourceSchema"), s.sourceSchema},
        {QStringLiteral("sourceTable"), s.sourceTable},
        {QStringLiteral("targetProfileId"), s.targetProfileId},
        {QStringLiteral("targetDatabase"), s.targetDatabase},
        {QStringLiteral("targetSchema"), s.targetSchema},
        {QStringLiteral("targetTable"), s.targetTable},
        {QStringLiteral("keyColumns"), s.keyColumns},
        {QStringLiteral("caseInsensitive"), s.caseInsensitive},
        {QStringLiteral("nullEqualsEmpty"), s.nullEqualsEmpty},
        {QStringLiteral("trimStrings"), s.trimStrings},
        {QStringLiteral("wholeScope"), s.wholeScope},
        {QStringLiteral("tableFilter"), s.tableFilter},
        {QStringLiteral("maxRowsPerTable"), s.maxRowsPerTable},
        {QStringLiteral("skipNoPk"), s.skipNoPk}
    };
}

std::optional<DataCompareSnapshot> dataCompareSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    DataCompareSnapshot s;
    s.sourceProfileId = obj.value(QStringLiteral("sourceProfileId")).toString();
    s.targetProfileId = obj.value(QStringLiteral("targetProfileId")).toString();
    if (s.sourceProfileId.isEmpty() || s.targetProfileId.isEmpty())
        return std::nullopt;
    s.sourceDatabase = obj.value(QStringLiteral("sourceDatabase")).toString();
    s.sourceSchema = obj.value(QStringLiteral("sourceSchema")).toString();
    s.sourceTable = obj.value(QStringLiteral("sourceTable")).toString();
    s.targetDatabase = obj.value(QStringLiteral("targetDatabase")).toString();
    s.targetSchema = obj.value(QStringLiteral("targetSchema")).toString();
    s.targetTable = obj.value(QStringLiteral("targetTable")).toString();
    s.keyColumns = obj.value(QStringLiteral("keyColumns")).toString();
    s.caseInsensitive = obj.value(QStringLiteral("caseInsensitive")).toBool(false);
    s.nullEqualsEmpty = obj.value(QStringLiteral("nullEqualsEmpty")).toBool(false);
    s.trimStrings = obj.value(QStringLiteral("trimStrings")).toBool(false);
    s.wholeScope = obj.value(QStringLiteral("wholeScope")).toBool(false);
    s.tableFilter = obj.value(QStringLiteral("tableFilter")).toString();
    s.maxRowsPerTable = obj.value(QStringLiteral("maxRowsPerTable")).toInt(10000);
    s.skipNoPk = obj.value(QStringLiteral("skipNoPk")).toBool(true);
    return s;
}

QJsonObject databaseCloneSnapshotToJson(const DatabaseCloneTaskSnapshot &s) {
    QJsonObject renamesObj;
    for (auto it = s.scope.tableRenames.cbegin(); it != s.scope.tableRenames.cend(); ++it) {
        if (renamesObj.size() >= 512)
            break;
        const QString dst = it.value().trimmed();
        if (!it.key().trimmed().isEmpty() && !dst.isEmpty() &&
            it.key().trimmed().compare(dst, Qt::CaseInsensitive) != 0) {
            renamesObj.insert(it.key().trimmed(), dst);
        }
    }
    QJsonObject scopeObj{
        {QStringLiteral("tables"), s.scope.includeTables},
        {QStringLiteral("views"), s.scope.includeViews},
        {QStringLiteral("routines"), s.scope.includeRoutines},
        {QStringLiteral("triggers"), s.scope.includeTriggers},
        {QStringLiteral("events"), s.scope.includeEvents},
        {QStringLiteral("sequences"), s.scope.includeSequences},
        {QStringLiteral("types"), s.scope.includeTypes},
        {QStringLiteral("tableFilter"), cappedStringArray(s.scope.tableFilter, 512)},
        {QStringLiteral("tableRenames"), renamesObj}
    };
    QJsonObject optsObj{
        {QStringLiteral("stripDefiner"), s.options.stripDefiner},
        {QStringLiteral("syncSequences"), s.options.syncSequences},
        {QStringLiteral("tryPgTemplateFirst"), s.options.tryPgTemplateFirst},
        {QStringLiteral("continueOnError"), s.options.continueOnError},
        {QStringLiteral("batchSize"), s.options.batchSize},
        {QStringLiteral("concurrency"), s.options.concurrency},
        {QStringLiteral("charset"), s.options.charset},
        {QStringLiteral("collation"), s.options.collation}
    };
    QJsonObject out{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("sourceProfileId"), s.sourceProfileId},
        {QStringLiteral("sourceProfileName"), s.sourceProfileName},
        {QStringLiteral("targetProfileId"), s.targetProfileId},
        {QStringLiteral("targetProfileName"), s.targetProfileName},
        {QStringLiteral("sourceDatabase"), s.sourceDatabase},
        {QStringLiteral("sourceSchema"), s.sourceSchema},
        {QStringLiteral("targetDatabase"), s.targetDatabase},
        {QStringLiteral("targetSchema"), s.targetSchema},
        {QStringLiteral("isSchemaScope"), s.isSchemaScope},
        {QStringLiteral("mode"), s.mode},
        {QStringLiteral("conflictPolicy"), s.conflictPolicy},
        {QStringLiteral("scope"), scopeObj},
        {QStringLiteral("options"), optsObj},
        {QStringLiteral("strategyLabel"), s.strategyLabel},
        {QStringLiteral("hasReport"), s.hasReport}
    };
    if (s.hasReport) {
        QJsonArray itemsArr;
        const int maxItems = qMin(int(s.report.items.size()), 120);
        for (int i = 0; i < maxItems; ++i) {
            const auto &it = s.report.items[i];
            itemsArr.append(QJsonObject{
                {QStringLiteral("kind"), int(it.kind)},
                {QStringLiteral("name"), it.name},
                {QStringLiteral("status"), int(it.status)},
                {QStringLiteral("rows"), qint64(it.rowsCopied)},
                {QStringLiteral("ms"), qint64(it.elapsedMs)},
                {QStringLiteral("msg"), it.message.left(512)}
            });
        }
        out.insert(QStringLiteral("report"), QJsonObject{
            {QStringLiteral("succeeded"), s.report.succeeded},
            {QStringLiteral("partial"), s.report.partial},
            {QStringLiteral("cancelled"), s.report.cancelled},
            {QStringLiteral("strategyUsed"), int(s.report.strategyUsed)},
            {QStringLiteral("fellBackFromPgTemplate"), s.report.fellBackFromPgTemplate},
            {QStringLiteral("fallbackNote"), s.report.fallbackNote},
            {QStringLiteral("totalElapsedMs"), qint64(s.report.totalElapsedMs)},
            {QStringLiteral("totalRowsCopied"), qint64(s.report.totalRowsCopied)},
            {QStringLiteral("tablesCopied"), s.report.tablesCopied},
            {QStringLiteral("objectsSucceeded"), s.report.objectsSucceeded},
            {QStringLiteral("objectsSkipped"), s.report.objectsSkipped},
            {QStringLiteral("objectsWarned"), s.report.objectsWarned},
            {QStringLiteral("objectsFailed"), s.report.objectsFailed},
            {QStringLiteral("summary"), s.report.summary},
            {QStringLiteral("items"), itemsArr}
        });
    }
    return out;
}

std::optional<DatabaseCloneTaskSnapshot> databaseCloneSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    DatabaseCloneTaskSnapshot s;
    s.sourceProfileId = obj.value(QStringLiteral("sourceProfileId")).toString();
    s.targetProfileId = obj.value(QStringLiteral("targetProfileId")).toString();
    if (s.sourceProfileId.isEmpty() || s.targetProfileId.isEmpty())
        return std::nullopt;
    s.sourceProfileName = obj.value(QStringLiteral("sourceProfileName")).toString();
    s.targetProfileName = obj.value(QStringLiteral("targetProfileName")).toString();
    s.sourceDatabase = obj.value(QStringLiteral("sourceDatabase")).toString();
    s.sourceSchema = obj.value(QStringLiteral("sourceSchema")).toString();
    s.targetDatabase = obj.value(QStringLiteral("targetDatabase")).toString();
    s.targetSchema = obj.value(QStringLiteral("targetSchema")).toString();
    s.isSchemaScope = obj.value(QStringLiteral("isSchemaScope")).toBool(false);
    s.mode = obj.value(QStringLiteral("mode")).toInt(0);
    s.conflictPolicy = obj.value(QStringLiteral("conflictPolicy")).toInt(0);
    s.strategyLabel = obj.value(QStringLiteral("strategyLabel")).toString();

    const QJsonObject scopeObj = obj.value(QStringLiteral("scope")).toObject();
    if (!scopeObj.isEmpty()) {
        s.scope.includeTables = scopeObj.value(QStringLiteral("tables")).toBool(true);
        s.scope.includeViews = scopeObj.value(QStringLiteral("views")).toBool(true);
        s.scope.includeRoutines = scopeObj.value(QStringLiteral("routines")).toBool(true);
        s.scope.includeTriggers = scopeObj.value(QStringLiteral("triggers")).toBool(true);
        s.scope.includeEvents = scopeObj.value(QStringLiteral("events")).toBool(true);
        s.scope.includeSequences = scopeObj.value(QStringLiteral("sequences")).toBool(true);
        s.scope.includeTypes = scopeObj.value(QStringLiteral("types")).toBool(true);
        s.scope.tableFilter = readStringArray(scopeObj.value(QStringLiteral("tableFilter")), 512);
        const QJsonObject renamesObj = scopeObj.value(QStringLiteral("tableRenames")).toObject();
        for (auto it = renamesObj.constBegin(); it != renamesObj.constEnd(); ++it) {
            if (s.scope.tableRenames.size() >= 512)
                break;
            const QString dst = it.value().toString().trimmed();
            if (!it.key().trimmed().isEmpty() && !dst.isEmpty())
                s.scope.tableRenames.insert(it.key().trimmed(), dst);
        }
    }

    const QJsonObject optsObj = obj.value(QStringLiteral("options")).toObject();
    if (!optsObj.isEmpty()) {
        s.options.stripDefiner = optsObj.value(QStringLiteral("stripDefiner")).toBool(true);
        s.options.syncSequences = optsObj.value(QStringLiteral("syncSequences")).toBool(true);
        s.options.tryPgTemplateFirst = optsObj.value(QStringLiteral("tryPgTemplateFirst")).toBool(true);
        s.options.continueOnError = optsObj.value(QStringLiteral("continueOnError")).toBool(false);
        s.options.batchSize = optsObj.value(QStringLiteral("batchSize")).toInt(500);
        s.options.concurrency = optsObj.value(QStringLiteral("concurrency")).toInt(1);
        s.options.charset = optsObj.value(QStringLiteral("charset")).toString();
        s.options.collation = optsObj.value(QStringLiteral("collation")).toString();
    }

    s.hasReport = obj.value(QStringLiteral("hasReport")).toBool(false);
    const QJsonObject repObj = obj.value(QStringLiteral("report")).toObject();
    if (s.hasReport && !repObj.isEmpty()) {
        s.report.succeeded = repObj.value(QStringLiteral("succeeded")).toBool(false);
        s.report.partial = repObj.value(QStringLiteral("partial")).toBool(false);
        s.report.cancelled = repObj.value(QStringLiteral("cancelled")).toBool(false);
        s.report.strategyUsed = static_cast<quesail::DatabaseCloneStrategy>(
            repObj.value(QStringLiteral("strategyUsed")).toInt(0));
        s.report.fellBackFromPgTemplate = repObj.value(QStringLiteral("fellBackFromPgTemplate")).toBool(false);
        s.report.fallbackNote = repObj.value(QStringLiteral("fallbackNote")).toString();
        s.report.totalElapsedMs = repObj.value(QStringLiteral("totalElapsedMs")).toVariant().toLongLong();
        s.report.totalRowsCopied = repObj.value(QStringLiteral("totalRowsCopied")).toVariant().toLongLong();
        s.report.tablesCopied = repObj.value(QStringLiteral("tablesCopied")).toInt(0);
        s.report.objectsSucceeded = repObj.value(QStringLiteral("objectsSucceeded")).toInt(0);
        s.report.objectsSkipped = repObj.value(QStringLiteral("objectsSkipped")).toInt(0);
        s.report.objectsWarned = repObj.value(QStringLiteral("objectsWarned")).toInt(0);
        s.report.objectsFailed = repObj.value(QStringLiteral("objectsFailed")).toInt(0);
        s.report.summary = repObj.value(QStringLiteral("summary")).toString();
        const QJsonArray itemsArr = repObj.value(QStringLiteral("items")).toArray();
        for (const auto &v : itemsArr) {
            const QJsonObject it = v.toObject();
            quesail::DatabaseCloneObjectReport r;
            r.kind = static_cast<quesail::DatabaseCloneObjectKind>(it.value(QStringLiteral("kind")).toInt(0));
            r.name = it.value(QStringLiteral("name")).toString();
            r.status = static_cast<quesail::DatabaseCloneItemStatus>(it.value(QStringLiteral("status")).toInt(0));
            r.rowsCopied = it.value(QStringLiteral("rows")).toVariant().toLongLong();
            r.elapsedMs = it.value(QStringLiteral("ms")).toVariant().toLongLong();
            r.message = it.value(QStringLiteral("msg")).toString();
            s.report.items.push_back(r);
        }
    }
    return s;
}

} // namespace quesail::ui

// --- Window / Pane Snapshot & Restore Methods ---

QJsonObject ImportWizardDialog::captureOriginSnapshot() const {
    quesail::ui::ImportWizardSnapshot snap;
    snap.profileId = profile_.id;
    snap.tableNode = tableNode_;
    snap.files = batchSourceFiles_;
    if (snap.files.isEmpty() && filePath_ && !filePath_->text().trimmed().isEmpty())
        snap.files = QStringList{filePath_->text().trimmed()};
    snap.sheetIndex = sheetSelect_ ? qMax(0, sheetSelect_->currentIndex()) : 0;
    snap.delimiterKey = delimiterSelect_ ? delimiterSelect_->currentData().toString() : QStringLiteral("auto");
    snap.firstRowHeader = firstRowHeader_ && firstRowHeader_->isChecked();
    snap.emptyAsNull = emptyAsNull_ && emptyAsNull_->isChecked();
    snap.commaDecimal = commaDecimal_ && commaDecimal_->isChecked();
    snap.useTransaction = useTransaction_ && useTransaction_->isChecked();
    snap.stopOnError = stopOnError_ && stopOnError_->isChecked();
    snap.conflictMode = conflictModeSelect_ ? conflictModeSelect_->currentData().toInt() : 0;
    return quesail::ui::importWizardSnapshotToJson(snap);
}

quesail::TaskSpec ImportWizardDialog::buildBackgroundTaskSpec(const QString &scope) const {
    quesail::TaskSpec spec;
    spec.title = QStringLiteral("导入数据");
    spec.scope = scope;
    spec.originKind = QString::fromLatin1(quesail::ui::kOriginImportWizard);
    spec.originPayloadJson = quesail::ui::serializeOriginPayload(captureOriginSnapshot());
    return spec;
}

void ImportWizardDialog::applyOriginSnapshot(const QJsonObject &snapshot) {
    const auto snap = quesail::ui::importWizardSnapshotFromJson(snapshot);
    if (!snap)
        return;
    {
        const QSignalBlocker b1(firstRowHeader_);
        const QSignalBlocker b2(delimiterSelect_);
        const QSignalBlocker b3(conflictModeSelect_);
        const QSignalBlocker b4(ignoreDuplicates_);
        if (firstRowHeader_) firstRowHeader_->setChecked(snap->firstRowHeader);
        if (emptyAsNull_) emptyAsNull_->setChecked(snap->emptyAsNull);
        if (commaDecimal_) commaDecimal_->setChecked(snap->commaDecimal);
        if (useTransaction_) useTransaction_->setChecked(snap->useTransaction);
        if (stopOnError_) stopOnError_->setChecked(snap->stopOnError);
        if (delimiterSelect_) {
            const int dIdx = delimiterSelect_->findData(snap->delimiterKey);
            if (dIdx >= 0) delimiterSelect_->setCurrentIndex(dIdx);
        }
        if (conflictModeSelect_) {
            const int cIdx = conflictModeSelect_->findData(snap->conflictMode);
            if (cIdx >= 0) conflictModeSelect_->setCurrentIndex(cIdx);
        }
        if (ignoreDuplicates_) {
            ignoreDuplicates_->setChecked(
                static_cast<ImportConflictMode>(snap->conflictMode) == ImportConflictMode::IgnoreDuplicates);
        }
    }

    QStringList existing;
    int missing = 0;
    for (const auto &path : snap->files) {
        if (QFileInfo::exists(path))
            existing << path;
        else
            ++missing;
    }
    if (!existing.isEmpty()) {
        batchSourceFiles_ = existing;
        const QString first = existing.front();
        if (filePath_) filePath_->setText(first);
        if (globalSourceBanner_) {
            globalSourceBanner_->setText(formatImportBatchBanner(batchSourceFiles_));
            globalSourceBanner_->setToolTip(QDir::toNativeSeparators(existing.join(QLatin1Char('\n'))));
        }
        isXlsx_ = first.endsWith(QStringLiteral(".xlsx"), Qt::CaseInsensitive);
        reloadPreview();
    }
    if (missing > 0 && statusLabel_) {
        statusLabel_->setText(
            quesail::trText(QStringLiteral("已跳过 %1 个不存在的导入文件")).arg(missing));
    }
    updateControls();
}

quesail::TaskSpec DataGeneratorPane::buildBackgroundTaskSpec(const QString &title, const QString &scope) const {
    quesail::TaskSpec spec;
    spec.title = title;
    spec.scope = scope;
    quesail::ui::DataGeneratorSnapshot snap;
    snap.profileId = currentProfileId();
    snap.state = sessionState();
    spec.originKind = QString::fromLatin1(quesail::ui::kOriginDataGenerator);
    spec.originPayloadJson = quesail::ui::serializeOriginPayload(quesail::ui::dataGeneratorSnapshotToJson(snap));
    return spec;
}

quesail::TaskSpec DataTransferPane::buildBackgroundTaskSpec(const QString &title, const QString &scope) const {
    quesail::TaskSpec spec;
    spec.title = title;
    spec.scope = scope;
    quesail::ui::DataTransferSnapshot snap;
    snap.migrationTaskId = currentTask_.taskId;
    snap.sourceProfileId = sourceConnSelect_ ? sourceConnSelect_->currentData().toString() : QString{};
    snap.targetProfileId = targetConnSelect_ ? targetConnSelect_->currentData().toString() : QString{};
    snap.sourceDatabase = selectedDatabase(Side::Source);
    snap.targetDatabase = selectedDatabase(Side::Target);
    const auto srcSchemas = selectedSourceSchemas();
    if (!srcSchemas.isEmpty())
        snap.sourceSchema = srcSchemas.front();
    snap.targetSchema = selectedTargetSchema();
    snap.pageIndex = currentPageIndex();
    spec.originKind = QString::fromLatin1(quesail::ui::kOriginDataTransfer);
    spec.originPayloadJson = quesail::ui::serializeOriginPayload(quesail::ui::dataTransferSnapshotToJson(snap));
    return spec;
}

bool DataTransferPane::restoreFromTaskSnapshot(const QJsonObject &snapshot) {
    const auto snap = quesail::ui::dataTransferSnapshotFromJson(snapshot);
    if (!snap)
        return false;
    if (!snap->migrationTaskId.isEmpty()) {
        const auto found = std::find_if(savedTasks_.cbegin(), savedTasks_.cend(),
            [&](const quesail::MigrationTaskRecord &rec) { return rec.taskId == snap->migrationTaskId; });
        if (found != savedTasks_.cend()) {
            openTaskDetailById(snap->migrationTaskId);
            setCurrentPageIndex(snap->pageIndex);
            return true;
        }
    }
    const bool hasSrc = profiles_ && quesail::ui::hasProfile(*profiles_, snap->sourceProfileId);
    const bool hasDst = profiles_ && quesail::ui::hasProfile(*profiles_, snap->targetProfileId);
    if (!hasSrc && !hasDst)
        return false;
    if (hasSrc) setSourceSelection(snap->sourceProfileId, snap->sourceSchema, snap->sourceDatabase);
    if (hasDst) setTargetSelection(snap->targetProfileId, snap->targetSchema, snap->targetDatabase);
    return true;
}

quesail::TaskSpec SchemaComparePane::buildBackgroundTaskSpec(const QString &title, const QString &scope) const {
    quesail::TaskSpec spec;
    spec.title = title;
    spec.scope = scope;
    quesail::ui::SchemaCompareSnapshot snap;
    snap.sourceProfileId = currentProfileId(Side::Source);
    snap.sourceDatabase = currentDatabase(Side::Source);
    snap.sourceSchema = currentSchema(Side::Source);
    snap.targetProfileId = currentProfileId(Side::Target);
    snap.targetDatabase = currentDatabase(Side::Target);
    snap.targetSchema = currentSchema(Side::Target);
    snap.ignoreComments = ignoreCommentsCheck_ && ignoreCommentsCheck_->isChecked();
    snap.ignoreTableOptions = ignoreTableOptionsCheck_ && ignoreTableOptionsCheck_->isChecked();
    snap.caseInsensitive = caseInsensitiveCheck_ && caseInsensitiveCheck_->isChecked();
    snap.detectRenames = detectRenamesCheck_ && detectRenamesCheck_->isChecked();
    spec.originKind = QString::fromLatin1(quesail::ui::kOriginSchemaCompare);
    spec.originPayloadJson = quesail::ui::serializeOriginPayload(quesail::ui::schemaCompareSnapshotToJson(snap));
    return spec;
}

bool SchemaComparePane::restoreFromTaskSnapshot(const QJsonObject &snapshot) {
    const auto snap = quesail::ui::schemaCompareSnapshotFromJson(snapshot);
    if (!snap || !profiles_)
        return false;
    if (!quesail::ui::hasProfile(*profiles_, snap->sourceProfileId) ||
        !quesail::ui::hasProfile(*profiles_, snap->targetProfileId))
        return false;
    refreshConnections();
    setSourceSelection(snap->sourceProfileId, snap->sourceSchema, snap->sourceDatabase);
    setTargetSelection(snap->targetProfileId, snap->targetSchema, snap->targetDatabase);
    if (ignoreCommentsCheck_) ignoreCommentsCheck_->setChecked(snap->ignoreComments);
    if (ignoreTableOptionsCheck_) ignoreTableOptionsCheck_->setChecked(snap->ignoreTableOptions);
    if (caseInsensitiveCheck_) caseInsensitiveCheck_->setChecked(snap->caseInsensitive);
    if (detectRenamesCheck_) detectRenamesCheck_->setChecked(snap->detectRenames);
    return true;
}

quesail::TaskSpec DataComparePane::buildBackgroundTaskSpec(const QString &title, const QString &scope) const {
    quesail::TaskSpec spec;
    spec.title = title;
    spec.scope = scope;
    const auto srcNode = currentTableNode(Side::Source);
    const auto dstNode = currentTableNode(Side::Target);
    quesail::ui::DataCompareSnapshot snap;
    snap.sourceProfileId = currentProfileId(Side::Source);
    snap.sourceDatabase = currentDatabase(Side::Source);
    snap.sourceSchema = currentSchema(Side::Source);
    snap.sourceTable = srcNode.object;
    snap.targetProfileId = currentProfileId(Side::Target);
    snap.targetDatabase = currentDatabase(Side::Target);
    snap.targetSchema = currentSchema(Side::Target);
    snap.targetTable = dstNode.object;
    snap.keyColumns = keyColumnsInput_ ? keyColumnsInput_->text().trimmed() : QString{};
    snap.caseInsensitive = caseInsensitiveCheck_ && caseInsensitiveCheck_->isChecked();
    snap.nullEqualsEmpty = nullEqualsEmptyCheck_ && nullEqualsEmptyCheck_->isChecked();
    snap.trimStrings = trimStringsCheck_ && trimStringsCheck_->isChecked();
    snap.wholeScope = (mode_ == CompareMode::WholeScope);
    snap.tableFilter = tableFilterInput_ ? tableFilterInput_->text().trimmed() : QString{};
    snap.maxRowsPerTable = maxRowsSpin_ ? maxRowsSpin_->value() : 10000;
    snap.skipNoPk = !skipNoPkCheck_ || skipNoPkCheck_->isChecked();
    spec.originKind = QString::fromLatin1(quesail::ui::kOriginDataCompare);
    spec.originPayloadJson = quesail::ui::serializeOriginPayload(quesail::ui::dataCompareSnapshotToJson(snap));
    return spec;
}

bool DataComparePane::restoreFromTaskSnapshot(const QJsonObject &snapshot) {
    const auto snap = quesail::ui::dataCompareSnapshotFromJson(snapshot);
    if (!snap || !profiles_)
        return false;
    if (!quesail::ui::hasProfile(*profiles_, snap->sourceProfileId) ||
        !quesail::ui::hasProfile(*profiles_, snap->targetProfileId))
        return false;
    populateConnections();
    if (keyColumnsInput_) keyColumnsInput_->setText(snap->keyColumns);
    if (caseInsensitiveCheck_) caseInsensitiveCheck_->setChecked(snap->caseInsensitive);
    if (nullEqualsEmptyCheck_) nullEqualsEmptyCheck_->setChecked(snap->nullEqualsEmpty);
    if (trimStringsCheck_) trimStringsCheck_->setChecked(snap->trimStrings);
    if (tableFilterInput_) tableFilterInput_->setText(snap->tableFilter);
    if (maxRowsSpin_ && snap->maxRowsPerTable > 0) maxRowsSpin_->setValue(snap->maxRowsPerTable);
    if (skipNoPkCheck_) skipNoPkCheck_->setChecked(snap->skipNoPk);
    setCompareMode(snap->wholeScope ? CompareMode::WholeScope : CompareMode::SingleTable);
    setSourceSelection(snap->sourceProfileId, snap->sourceDatabase, snap->sourceSchema);
    setTargetSelection(snap->targetProfileId, snap->targetDatabase, snap->targetSchema);

    // Apply table selections once async loaders populate the combos in single-table mode.
    if (!snap->wholeScope && (!snap->sourceTable.isEmpty() || !snap->targetTable.isEmpty())) {
        struct PendingState {
            bool srcTableDone = false;
            bool dstTableDone = false;
            int ticks = 0;
        };
        auto state = std::make_shared<PendingState>();
        state->srcTableDone = snap->sourceTable.isEmpty();
        state->dstTableDone = snap->targetTable.isEmpty();
        auto *timer = new QTimer(this);
        timer->setInterval(50);
        QPointer<DataComparePane> self(this);
        connect(timer, &QTimer::timeout, this, [self, timer, state, s = *snap] {
            if (!self || ++state->ticks > 100) {
                timer->stop();
                timer->deleteLater();
                return;
            }
            if (!state->srcTableDone && quesail::ui::matchTableCombo(self->sourceTable_, s.sourceTable))
                state->srcTableDone = true;
            if (!state->dstTableDone && quesail::ui::matchTableCombo(self->targetTable_, s.targetTable))
                state->dstTableDone = true;
            if (state->srcTableDone && state->dstTableDone) {
                timer->stop();
                timer->deleteLater();
            }
        });
        timer->start();
    }
    return true;
}

// --- MainWindow Origin Restorers ---

bool MainWindow::restoreSqlFileTaskDialog(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::sqlFileSnapshotFromJson(*obj);
    if (!snap || !quesail::ui::hasProfile(profiles_, snap->profileId))
        return false;
    quesail::CatalogNode node;
    node.kind = snap->schema.isEmpty() ? QStringLiteral("database") : QStringLiteral("schema");
    node.database = snap->database;
    node.schema = snap->schema;
    runDatabaseSqlFileWithSnapshot(snap->profileId, node, &*snap);
    return true;
}

bool MainWindow::restoreTableTaskDialog(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::tableTaskSnapshotFromJson(*obj);
    if (!snap || !quesail::ui::hasProfile(profiles_, snap->profileId))
        return false;
    const auto target = databaseToolProfile(snap->profileId, snap->node);
    if (!target)
        return false;
    const auto restoredTask = snap->toTableTask();
    auto *dialog = new TableTaskDialog(*target, restoredTask, service_, this,
                                       quesail::localStorePath(dataDirectory_),
                                       preferences_.requireNameConfirmOnDrop);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &TableTaskDialog::backgroundStarted, this, [this, dialog](const QString &job) {
        taskCenter_->rememberDialog(job, *dialog, true);
    });
    connect(dialog, &TableTaskDialog::backgroundCompleted, this,
            [this, id = target->id](const quesail::TableTask &request, const quesail::TableTaskResult &outcome) {
        if (!outcome.applied || !quesail::tableActionWrites(request.action))
            return;
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i));
                pane && pane->matchesTable(id, request.node))
                pane->invalidateTable();
        }
    });
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    return true;
}

bool MainWindow::restoreImportWizardDialog(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::importWizardSnapshotFromJson(*obj);
    if (!snap || !quesail::ui::hasProfile(profiles_, snap->profileId))
        return false;
    const auto profile = connectionController_->authenticatedProfile(snap->profileId);
    if (!profile)
        return false;
    status_->setText(quesail::trText(QStringLiteral("正在读取目标表结构…")));
    QPointer<MainWindow> guarded(this);
    const auto resolved = *profile;
    const auto node = snap->tableNode;
    const auto rawPayload = *obj;
    auto *worker = QThread::create([resolved, node, rawPayload, guarded]() {
        quesail::TableDefinition def;
        QString error;
        try {
            const auto scoped = quesail::scopeDatabase(resolved, node);
            auto db = quesail::connectDatabase(scoped);
            def = quesail::readTableDefinition(*db, scoped, node, quesail::cancellation(), false);
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        } catch (...) {
            error = quesail::trText(QStringLiteral("未知内部异常"));
        }
        if (guarded) {
            QMetaObject::invokeMethod(guarded, [guarded, resolved, node, rawPayload, def = std::move(def), error]() {
                if (!guarded)
                    return;
                guarded->status_->setText(error.isEmpty() ? quesail::trText(QStringLiteral("表结构已就绪")) : error);
                if (!error.isEmpty()) {
                    guarded->showError(quesail::trText(QStringLiteral("无法读取表结构")), error);
                    return;
                }
                auto *dialog = new ImportWizardDialog(resolved, node, def, guarded);
                dialog->setAttribute(Qt::WA_DeleteOnClose);
                dialog->setWindowModality(Qt::NonModal);
                connect(dialog, &ImportWizardDialog::openSqlInNewQueryRequested, guarded,
                        [guarded, id = resolved.id, node](const QString &sql) {
                            if (guarded)
                                guarded->newQuery(sql, id, node.database,
                                                  quesail::WorkspaceTabKind::Query,
                                                  node.schema, true, false);
                        });
                dialog->applyOriginSnapshot(rawPayload);
                dialog->show();
                dialog->raise();
                dialog->activateWindow();
            }, Qt::QueuedConnection);
        }
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    return true;
}

bool MainWindow::restoreDataGeneratorPane(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::dataGeneratorSnapshotFromJson(*obj);
    if (!snap)
        return false;
    if (!snap->profileId.isEmpty() && !quesail::ui::hasProfile(profiles_, snap->profileId))
        return false;
    if (auto *pane = openDataGenerator({}, {}, false)) {
        pane->restoreView(snap->state);
        return true;
    }
    return false;
}

bool MainWindow::restoreDataTransferPane(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::dataTransferSnapshotFromJson(*obj);
    if (!snap)
        return false;
    openDataTransfer();
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = qobject_cast<DataTransferPane *>(tabs_->widget(i))) {
            tabs_->setCurrentIndex(i);
            return pane->restoreFromTaskSnapshot(*obj);
        }
    }
    return false;
}

bool MainWindow::restoreSchemaComparePane(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::schemaCompareSnapshotFromJson(*obj);
    if (!snap || !quesail::ui::hasProfile(profiles_, snap->sourceProfileId) ||
        !quesail::ui::hasProfile(profiles_, snap->targetProfileId))
        return false;
    openSchemaCompare();
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = qobject_cast<SchemaComparePane *>(tabs_->widget(i))) {
            tabs_->setCurrentIndex(i);
            return pane->restoreFromTaskSnapshot(*obj);
        }
    }
    return false;
}

bool MainWindow::restoreDataComparePane(const quesail::TaskInfo &task) {
    const auto obj = quesail::ui::parseOriginPayload(task.spec.originPayloadJson);
    if (!obj)
        return false;
    const auto snap = quesail::ui::dataCompareSnapshotFromJson(*obj);
    if (!snap || !quesail::ui::hasProfile(profiles_, snap->sourceProfileId) ||
        !quesail::ui::hasProfile(profiles_, snap->targetProfileId))
        return false;
    openDataCompare();
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = qobject_cast<DataComparePane *>(tabs_->widget(i))) {
            tabs_->setCurrentIndex(i);
            return pane->restoreFromTaskSnapshot(*obj);
        }
    }
    return false;
}

namespace quesail::ui {

QJsonObject namespaceRenameSnapshotToJson(const NamespaceRenameTaskSnapshot &s) {
    QJsonObject out{
        {QStringLiteral("version"), kTaskOriginSnapshotVersion},
        {QStringLiteral("profileId"), s.profileId},
        {QStringLiteral("profileName"), s.profileName},
        {QStringLiteral("kind"), s.kind},
        {QStringLiteral("oldName"), s.oldName},
        {QStringLiteral("newName"), s.newName},
        {QStringLiteral("strategy"), s.strategy},
        {QStringLiteral("terminateSessions"), s.terminateSessions},
        {QStringLiteral("rewriteReferences"), s.rewriteReferences},
        {QStringLiteral("stripDefiner"), s.stripDefiner},
        {QStringLiteral("migrateGrants"), s.migrateGrants},
        {QStringLiteral("dropOldAfterVerify"), s.dropOldAfterVerify},
        {QStringLiteral("updateProfileReference"), s.updateProfileReference},
        {QStringLiteral("hasReport"), s.hasReport}
    };
    if (s.hasReport) {
        QJsonArray steps;
        const int maxSteps = std::min(int(s.report.steps.size()), 128);
        for (int i = 0; i < maxSteps; ++i) {
            const auto &st = s.report.steps[i];
            steps.push_back(QJsonObject{
                {QStringLiteral("stage"), st.stage},
                {QStringLiteral("objectName"), st.objectName},
                {QStringLiteral("succeeded"), st.succeeded},
                {QStringLiteral("warning"), st.warning},
                {QStringLiteral("rowsVerified"), double(st.rowsVerified)},
                {QStringLiteral("message"), st.message}
            });
        }
        out.insert(QStringLiteral("report"), QJsonObject{
            {QStringLiteral("succeeded"), s.report.succeeded},
            {QStringLiteral("partial"), s.report.partial},
            {QStringLiteral("cancelled"), s.report.cancelled},
            {QStringLiteral("oldNamespaceDropped"), s.report.oldNamespaceDropped},
            {QStringLiteral("strategyUsed"), int(s.report.strategyUsed)},
            {QStringLiteral("oldName"), s.report.oldName},
            {QStringLiteral("newName"), s.report.newName},
            {QStringLiteral("tablesVerified"), s.report.tablesVerified},
            {QStringLiteral("objectsMigrated"), s.report.objectsMigrated},
            {QStringLiteral("referencesRewritten"), s.report.referencesRewritten},
            {QStringLiteral("grantsApplied"), s.report.grantsApplied},
            {QStringLiteral("failedSteps"), s.report.failedSteps},
            {QStringLiteral("elapsedMs"), double(s.report.elapsedMs)},
            {QStringLiteral("failedSqlExport"), s.report.failedSqlExport.left(8192)},
            {QStringLiteral("summary"), s.report.summary},
            {QStringLiteral("steps"), steps}
        });
    }
    return out;
}

std::optional<NamespaceRenameTaskSnapshot> namespaceRenameSnapshotFromJson(const QJsonObject &obj) {
    if (obj.value(QStringLiteral("version")).toInt(0) != kTaskOriginSnapshotVersion)
        return std::nullopt;
    NamespaceRenameTaskSnapshot s;
    s.profileId = obj.value(QStringLiteral("profileId")).toString();
    s.oldName = obj.value(QStringLiteral("oldName")).toString();
    s.newName = obj.value(QStringLiteral("newName")).toString();
    if (s.profileId.isEmpty() || s.oldName.isEmpty() || s.newName.isEmpty())
        return std::nullopt;
    s.profileName = obj.value(QStringLiteral("profileName")).toString();
    s.kind = obj.value(QStringLiteral("kind")).toInt(int(quesail::NamespaceKind::Database));
    s.strategy = obj.value(QStringLiteral("strategy")).toInt(int(quesail::NamespaceRenameStrategy::Unsupported));
    s.terminateSessions = obj.value(QStringLiteral("terminateSessions")).toBool(false);
    s.rewriteReferences = obj.value(QStringLiteral("rewriteReferences")).toBool(true);
    s.stripDefiner = obj.value(QStringLiteral("stripDefiner")).toBool(true);
    s.migrateGrants = obj.value(QStringLiteral("migrateGrants")).toBool(true);
    s.dropOldAfterVerify = obj.value(QStringLiteral("dropOldAfterVerify")).toBool(false);
    s.updateProfileReference = obj.value(QStringLiteral("updateProfileReference")).toBool(true);
    s.hasReport = obj.value(QStringLiteral("hasReport")).toBool(false);
    if (s.hasReport && obj.value(QStringLiteral("report")).isObject()) {
        const auto ro = obj.value(QStringLiteral("report")).toObject();
        s.report.succeeded = ro.value(QStringLiteral("succeeded")).toBool(false);
        s.report.partial = ro.value(QStringLiteral("partial")).toBool(false);
        s.report.cancelled = ro.value(QStringLiteral("cancelled")).toBool(false);
        s.report.oldNamespaceDropped = ro.value(QStringLiteral("oldNamespaceDropped")).toBool(false);
        s.report.strategyUsed = static_cast<quesail::NamespaceRenameStrategy>(ro.value(QStringLiteral("strategyUsed")).toInt(0));
        s.report.oldName = ro.value(QStringLiteral("oldName")).toString();
        s.report.newName = ro.value(QStringLiteral("newName")).toString();
        s.report.tablesVerified = ro.value(QStringLiteral("tablesVerified")).toInt(0);
        s.report.objectsMigrated = ro.value(QStringLiteral("objectsMigrated")).toInt(0);
        s.report.referencesRewritten = ro.value(QStringLiteral("referencesRewritten")).toInt(0);
        s.report.grantsApplied = ro.value(QStringLiteral("grantsApplied")).toInt(0);
        s.report.failedSteps = ro.value(QStringLiteral("failedSteps")).toInt(0);
        s.report.elapsedMs = qint64(ro.value(QStringLiteral("elapsedMs")).toDouble(0));
        s.report.failedSqlExport = ro.value(QStringLiteral("failedSqlExport")).toString();
        s.report.summary = ro.value(QStringLiteral("summary")).toString();
        for (const auto &v : ro.value(QStringLiteral("steps")).toArray()) {
            const auto so = v.toObject();
            quesail::NamespaceRenameStepResult st;
            st.stage = so.value(QStringLiteral("stage")).toString();
            st.objectName = so.value(QStringLiteral("objectName")).toString();
            st.succeeded = so.value(QStringLiteral("succeeded")).toBool(false);
            st.warning = so.value(QStringLiteral("warning")).toBool(false);
            st.rowsVerified = qint64(so.value(QStringLiteral("rowsVerified")).toDouble(0));
            st.message = so.value(QStringLiteral("message")).toString();
            s.report.steps.push_back(st);
        }
    }
    return s;
}

} // namespace quesail::ui
