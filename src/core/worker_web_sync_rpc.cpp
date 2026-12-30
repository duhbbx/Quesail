// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "worker_web_sync_rpc.hpp"

#include "quesail/background_tasks.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_dictionary.hpp"
#include "quesail/expired_password.hpp"
#include "quesail/fulltext_data_search.hpp"
#include "quesail/namespace_rename.hpp"
#include "quesail/object_management.hpp"
#include "quesail/object_storage.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/repo_lineage_coordinator.hpp"
#include "quesail/result_profiler.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include "quesail/sql_dialect_override.hpp"
#include "quesail/vector_service.hpp"

#include <QBuffer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include <memory>

namespace quesail {
namespace {

constexpr int kErrInvalidParams = -32602;
constexpr int kErrExecution = -32001;

bool parseProfileHelper(const QJsonObject &params,
                        const WorkerWebSyncHelpers &helpers,
                        ConnectionProfile &out,
                        QString *errOut) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        if (errOut) *errOut = QStringLiteral("missing profile object");
        return false;
    }
    const QString dbOverride = params.value(QStringLiteral("database")).toString();
    if (!helpers.parseConnectionProfile ||
        !helpers.parseConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                        dbOverride, out, errOut)) {
        if (errOut && errOut->isEmpty()) *errOut = QStringLiteral("invalid profile object");
        return false;
    }
    const QString dialectOverride = params.value(QStringLiteral("dialectOverride")).toString().trimmed();
    if (!dialectOverride.isEmpty())
        out = profileWithSqlDialectOverride(out, dialectOverride);
    return true;
}

QString strategyKey(NamespaceRenameStrategy s) {
    switch (s) {
    case NamespaceRenameStrategy::NativeDdl: return QStringLiteral("native_ddl");
    case NamespaceRenameStrategy::LocalFileRename: return QStringLiteral("local_file_rename");
    case NamespaceRenameStrategy::MysqlFastMove: return QStringLiteral("mysql_fast_move");
    case NamespaceRenameStrategy::SqlServerSchemaTransfer: return QStringLiteral("sqlserver_schema_transfer");
    case NamespaceRenameStrategy::CloneVerifyDrop: return QStringLiteral("clone_verify_drop");
    case NamespaceRenameStrategy::Unsupported:
    default:
        return QStringLiteral("unsupported");
    }
}

NamespaceRenameStrategy parseStrategy(const QString &raw) {
    const QString k = raw.trimmed().toLower();
    if (k == QLatin1String("native_ddl")) return NamespaceRenameStrategy::NativeDdl;
    if (k == QLatin1String("local_file_rename")) return NamespaceRenameStrategy::LocalFileRename;
    if (k == QLatin1String("mysql_fast_move")) return NamespaceRenameStrategy::MysqlFastMove;
    if (k == QLatin1String("sqlserver_schema_transfer")) return NamespaceRenameStrategy::SqlServerSchemaTransfer;
    if (k == QLatin1String("clone_verify_drop")) return NamespaceRenameStrategy::CloneVerifyDrop;
    return NamespaceRenameStrategy::Unsupported;
}

NamespaceKind parseNamespaceKind(const QString &raw) {
    const QString k = raw.trimmed().toLower();
    if (k == QLatin1String("schema")) return NamespaceKind::Schema;
    return NamespaceKind::Database;
}

QJsonObject serializeColumnProfile(const ColumnProfile &col) {
    QJsonArray topArr;
    for (int i = 0; i < int(col.topValues.size()); ++i) {
        const auto &tv = col.topValues.at(i);
        topArr.append(QJsonObject{
            {QStringLiteral("value"), tv.displayValue},
            {QStringLiteral("count"), static_cast<qint64>(tv.count)},
            {QStringLiteral("percent"), tv.percent},
        });
    }
    QJsonArray flagArr;
    for (int i = 0; i < int(col.qualityFlags.size()); ++i) {
        const auto &fl = col.qualityFlags.at(i);
        flagArr.append(QJsonObject{
            {QStringLiteral("code"), fl.code},
            {QStringLiteral("label"), fl.label},
            {QStringLiteral("detail"), fl.detail},
            {QStringLiteral("severity"), fl.severity == ProfileQualitySeverity::Critical
                                           ? QStringLiteral("critical")
                                           : fl.severity == ProfileQualitySeverity::Warning
                                                 ? QStringLiteral("warning")
                                                 : QStringLiteral("info")},
        });
    }
    QJsonObject obj{
        {QStringLiteral("columnIndex"), col.columnIndex},
        {QStringLiteral("columnName"), col.columnName},
        {QStringLiteral("declaredType"), col.declaredType},
        {QStringLiteral("inferredKind"), col.inferredKindLabel},
        {QStringLiteral("totalRows"), static_cast<qint64>(col.totalRows)},
        {QStringLiteral("nonNullCount"), static_cast<qint64>(col.nonNullCount)},
        {QStringLiteral("nullCount"), static_cast<qint64>(col.nullCount)},
        {QStringLiteral("emptyStringCount"), static_cast<qint64>(col.emptyStringCount)},
        {QStringLiteral("fillRatePercent"), col.fillRatePercent},
        {QStringLiteral("nullRatePercent"), col.nullRatePercent},
        {QStringLiteral("distinctCount"), static_cast<qint64>(col.distinctCount)},
        {QStringLiteral("duplicateCount"), static_cast<qint64>(col.duplicateCount)},
        {QStringLiteral("cardinalityPercent"), col.cardinalityPercent},
        {QStringLiteral("cardinalityTag"), col.cardinalityTag},
        {QStringLiteral("minText"), col.minText},
        {QStringLiteral("maxText"), col.maxText},
        {QStringLiteral("topValues"), topArr},
        {QStringLiteral("qualityFlags"), flagArr},
    };
    if (col.hasNumeric) {
        obj.insert(QStringLiteral("min"), col.minNum);
        obj.insert(QStringLiteral("max"), col.maxNum);
        obj.insert(QStringLiteral("mean"), col.mean);
        obj.insert(QStringLiteral("median"), col.median);
        obj.insert(QStringLiteral("stddev"), col.stdDev);
        QJsonArray hist;
        for (int i = 0; i < int(col.histogram.size()); ++i) {
            const auto &b = col.histogram.at(i);
            hist.append(QJsonObject{
                {QStringLiteral("label"), b.label},
                {QStringLiteral("count"), static_cast<qint64>(b.count)},
                {QStringLiteral("percent"), b.percent},
                {QStringLiteral("hasOutliers"), b.hasOutliers},
            });
        }
        obj.insert(QStringLiteral("histogram"), hist);
    }
    return obj;
}

QueryResult parseTabularResult(const QJsonObject &obj) {
    QueryResult qr;
    const QJsonArray cols = obj.value(QStringLiteral("columns")).toArray();
    for (int i = 0; i < int(cols.size()); ++i)
        qr.columns.append(cols.at(i).toString());
    const QJsonArray types = obj.value(QStringLiteral("columnTypes")).toArray();
    for (int i = 0; i < int(types.size()); ++i)
        qr.columnTypes.append(types.at(i).toString());
    const QJsonArray rows = obj.value(QStringLiteral("rows")).toArray();
    qr.rows.reserve(std::min<int>(int(rows.size()), 10000));
    for (int i = 0; i < int(rows.size()) && i < 10000; ++i) {
        const QJsonArray rowArr = rows.at(i).toArray();
        QVector<QVariant> row;
        row.reserve(int(rowArr.size()));
        for (int c = 0; c < int(rowArr.size()); ++c)
            row.append(rowArr.at(c).toVariant());
        qr.rows.append(row);
    }
    return qr;
}

QJsonObject handleExportDictionary(const QJsonValue &id,
                                   const QJsonObject &params,
                                   const Cancellation &cancel,
                                   const WorkerWebSyncHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    try {
        const DatabaseDictionary dict = loadDatabaseDictionary(profile, schema, cancel);
        const QString html = databaseDictionaryHtml(dict, cancel);
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("html"), html},
            {QStringLiteral("scope"), dict.scope},
            {QStringLiteral("tableCount"), int(dict.tables.size())},
            {QStringLiteral("serverVersion"), dict.serverVersion},
        });
    } catch (const std::exception &ex) {
        return helpers.makeError(id, kErrExecution, QString::fromUtf8(ex.what()));
    }
}

QJsonObject handleFullTextSearch(const QJsonValue &id,
                                 const QJsonObject &params,
                                 const Cancellation &cancel,
                                 const WorkerWebSyncHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    FullTextDataSearchOptions opts;
    opts.database = params.value(QStringLiteral("database")).toString(profile.database).trimmed();
    opts.schema = params.value(QStringLiteral("schema")).toString().trimmed();
    opts.query = params.value(QStringLiteral("query")).toString();
    if (opts.query.trimmed().isEmpty())
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("query must not be empty"));
    opts.caseSensitive = params.value(QStringLiteral("caseSensitive")).toBool(false);
    opts.maxMatchesPerTable = std::clamp(params.value(QStringLiteral("maxMatchesPerTable")).toInt(20), 1, 50);
    opts.maxTotalMatches = std::clamp(params.value(QStringLiteral("maxTotalMatches")).toInt(200), 1, 500);
    opts.maxColumnsPerTable = std::clamp(params.value(QStringLiteral("maxColumnsPerTable")).toInt(40), 1, 80);
    const QString mode = params.value(QStringLiteral("mode")).toString().trimmed().toLower();
    if (mode == QLatin1String("exact")) opts.mode = DatabaseSearchMode::Exact;
    else if (mode == QLatin1String("prefix")) opts.mode = DatabaseSearchMode::StartsWith;
    else opts.mode = DatabaseSearchMode::Contains;
    const QString scope = params.value(QStringLiteral("columnScope")).toString().trimmed().toLower();
    if (scope == QLatin1String("text_only")) opts.columnScope = FullTextColumnScope::TextOnly;
    else if (scope == QLatin1String("all_scalar")) opts.columnScope = FullTextColumnScope::AllScalar;
    else opts.columnScope = FullTextColumnScope::TextAndNumeric;
    const QJsonArray tblArr = params.value(QStringLiteral("tables")).toArray();
    for (int i = 0; i < int(tblArr.size()) && i < 100; ++i) {
        const QString t = tblArr.at(i).toString().trimmed();
        if (!t.isEmpty()) opts.tables.append(t);
    }
    try {
        const FullTextDataSearchResult res = runFullTextDataSearch(profile, opts, cancel);
        QJsonArray matches;
        for (int i = 0; i < int(res.matches.size()); ++i) {
            const auto &m = res.matches.at(i);
            matches.append(QJsonObject{
                {QStringLiteral("schema"), m.table.schema},
                {QStringLiteral("table"), m.table.name},
                {QStringLiteral("column"), m.matchedColumn},
                {QStringLiteral("value"), m.matchedValue},
                {QStringLiteral("rowSummary"), m.rowSummary},
                {QStringLiteral("previewSql"), m.previewSql},
            });
        }
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("matches"), matches},
            {QStringLiteral("tablesScanned"), res.tablesScanned},
            {QStringLiteral("tablesMatched"), res.tablesMatched},
            {QStringLiteral("truncated"), res.truncated},
            {QStringLiteral("cancelled"), res.cancelled},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(res.warnings)},
        });
    } catch (const std::exception &ex) {
        return helpers.makeError(id, kErrExecution, QString::fromUtf8(ex.what()));
    }
}

NamespaceRenameRequest buildRenameRequest(const ConnectionProfile &profile, const QJsonObject &params) {
    NamespaceRenameRequest req;
    req.profile = profile;
    req.kind = parseNamespaceKind(params.value(QStringLiteral("kind")).toString());
    req.oldName = params.value(QStringLiteral("oldName")).toString().trimmed();
    req.newName = params.value(QStringLiteral("newName")).toString().trimmed();
    req.strategy = parseStrategy(params.value(QStringLiteral("strategy")).toString());
    if (req.strategy == NamespaceRenameStrategy::Unsupported) {
        const auto supported = supportedNamespaceRenameStrategies(profile.driver, req.kind);
        if (!supported.isEmpty()) req.strategy = supported.first();
    }
    req.terminateSessions = params.value(QStringLiteral("terminateSessions")).toBool(false);
    req.rewriteReferences = params.value(QStringLiteral("rewriteReferences")).toBool(true);
    req.stripDefiner = params.value(QStringLiteral("stripDefiner")).toBool(true);
    req.migrateGrants = params.value(QStringLiteral("migrateGrants")).toBool(true);
    req.dropOldAfterVerify = params.value(QStringLiteral("dropOldAfterVerify")).toBool(false);
    req.lockWaitTimeoutSeconds = std::clamp(params.value(QStringLiteral("lockWaitTimeoutSeconds")).toInt(15), 1, 120);
    return req;
}

QJsonObject handleRenameNamespacePlan(const QJsonValue &id,
                                      const QJsonObject &params,
                                      const Cancellation &cancel,
                                      const WorkerWebSyncHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    const auto req = buildRenameRequest(profile, params);
    if (req.oldName.isEmpty() || req.newName.isEmpty())
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("oldName and newName are required"));
    try {
        const NamespaceRenamePreflight pf = inspectNamespaceRenamePreflight(req, cancel);
        const QString planSql = buildNamespaceRenameChangePlanSql(req, pf);
        QJsonArray rewrites;
        for (int i = 0; i < int(pf.rewrites.size()); ++i) {
            const auto &rw = pf.rewrites.at(i);
            rewrites.append(QJsonObject{
                {QStringLiteral("objectKind"), rw.objectKind},
                {QStringLiteral("objectName"), rw.objectName},
                {QStringLiteral("replacements"), rw.replacements},
                {QStringLiteral("diff"), formatNamespaceRewriteDiff(rw)},
            });
        }
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("strategy"), strategyKey(req.strategy)},
            {QStringLiteral("strategyLabel"), namespaceRenameStrategyLabel(req.strategy)},
            {QStringLiteral("strategyDescription"), namespaceRenameStrategyDescription(req.strategy)},
            {QStringLiteral("canProceed"), pf.canProceed},
            {QStringLiteral("blocked"), pf.blocked},
            {QStringLiteral("targetExists"), pf.targetExists},
            {QStringLiteral("isProtected"), pf.isProtected},
            {QStringLiteral("isReadOnly"), pf.isReadOnly},
            {QStringLiteral("activeSessions"), pf.activeSessions},
            {QStringLiteral("tableCount"), pf.tableCount},
            {QStringLiteral("viewCount"), pf.viewCount},
            {QStringLiteral("routineCount"), pf.routineCount},
            {QStringLiteral("triggerCount"), pf.triggerCount},
            {QStringLiteral("eventCount"), pf.eventCount},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(pf.warnings)},
            {QStringLiteral("blockers"), QJsonArray::fromStringList(pf.blockers)},
            {QStringLiteral("schemaBoundObjects"), QJsonArray::fromStringList(pf.schemaBoundObjects)},
            {QStringLiteral("previewSqls"), QJsonArray::fromStringList(pf.previewSqls)},
            {QStringLiteral("postRenameHints"), QJsonArray::fromStringList(pf.postRenameHints)},
            {QStringLiteral("changePlanSql"), planSql},
            {QStringLiteral("rewrites"), rewrites},
            {QStringLiteral("error"), pf.error},
        });
    } catch (const std::exception &ex) {
        return helpers.makeError(id, kErrExecution, QString::fromUtf8(ex.what()));
    }
}

QJsonObject handleRenameNamespaceExecute(const QJsonValue &id,
                                         const QJsonObject &params,
                                         const Cancellation &cancel,
                                         const WorkerWebSyncHelpers &helpers) {
    if (!params.value(QStringLiteral("confirmed")).toBool(false))
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("confirmed=true is required"));
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    const auto req = buildRenameRequest(profile, params);
    if (req.oldName.isEmpty() || req.newName.isEmpty())
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("oldName and newName are required"));
    try {
        TaskContext task;
        task.cancel = cancel;
        const NamespaceRenameReport rep = executeNamespaceRename(req, task);
        QJsonArray steps;
        for (int i = 0; i < int(rep.steps.size()); ++i) {
            const auto &st = rep.steps.at(i);
            steps.append(QJsonObject{
                {QStringLiteral("stage"), st.stage},
                {QStringLiteral("objectName"), st.objectName},
                {QStringLiteral("succeeded"), st.succeeded},
                {QStringLiteral("warning"), st.warning},
                {QStringLiteral("rowsVerified"), static_cast<qint64>(st.rowsVerified)},
                {QStringLiteral("message"), st.message},
                {QStringLiteral("sql"), st.sql},
            });
        }
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("succeeded"), rep.succeeded},
            {QStringLiteral("partial"), rep.partial},
            {QStringLiteral("oldNamespaceDropped"), rep.oldNamespaceDropped},
            {QStringLiteral("strategyUsed"), strategyKey(rep.strategyUsed)},
            {QStringLiteral("tablesVerified"), rep.tablesVerified},
            {QStringLiteral("objectsMigrated"), rep.objectsMigrated},
            {QStringLiteral("referencesRewritten"), rep.referencesRewritten},
            {QStringLiteral("failedSteps"), rep.failedSteps},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(rep.elapsedMs)},
            {QStringLiteral("summary"), rep.summary},
            {QStringLiteral("rollbackSqls"), QJsonArray::fromStringList(rep.rollbackSqls)},
            {QStringLiteral("steps"), steps},
        });
    } catch (const std::exception &ex) {
        return helpers.makeError(id, kErrExecution, QString::fromUtf8(ex.what()));
    }
}

QJsonObject handleColumnImpact(const QJsonValue &id,
                               const QJsonObject &params,
                               const WorkerWebSyncHelpers &helpers) {
    const DatabaseKind kind = helpers.parseDriverKind
                                  ? helpers.parseDriverKind(params.value(QStringLiteral("driver")).toString())
                                  : DatabaseKind::PostgreSQL;
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    const QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    const QString database = params.value(QStringLiteral("database")).toString().trimmed();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString table = params.value(QStringLiteral("table")).toString().trimmed();
    const QString column = params.value(QStringLiteral("column")).toString().trimmed();
    if (table.isEmpty() || column.isEmpty())
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("table and column are required"));

    const QString chgRaw = params.value(QStringLiteral("changeKind")).toString().trimmed().toLower();
    sql::compiler::ColumnSchemaChangeKind chg = sql::compiler::ColumnSchemaChangeKind::Drop;
    if (chgRaw == QLatin1String("rename")) chg = sql::compiler::ColumnSchemaChangeKind::Rename;
    else if (chgRaw == QLatin1String("retype")) chg = sql::compiler::ColumnSchemaChangeKind::NarrowTypeOrLength;

    try {
        RepoLineageCoordinator coord;
        if (helpers.lookupCachedMetadata && !connectionId.isEmpty()) {
            if (auto snap = helpers.lookupCachedMetadata(tenantUserId, connectionId, database, schema)) {
                coord.indexMetadataSnapshot(snap, kind);
            }
        }
        const QJsonArray extraDocs = params.value(QStringLiteral("extraSqlDocs")).toArray();
        QTemporaryDir tempDir;
        if (!extraDocs.isEmpty() && tempDir.isValid()) {
            for (int i = 0; i < int(extraDocs.size()) && i < 64; ++i) {
                const QJsonObject doc = extraDocs.at(i).toObject();
                const QString sql = doc.value(QStringLiteral("sql")).toString();
                if (sql.trimmed().isEmpty()) continue;
                QFile f(tempDir.filePath(QStringLiteral("doc_%1.sql").arg(i)));
                if (f.open(QIODevice::WriteOnly)) {
                    f.write(sql.toUtf8());
                    f.close();
                }
            }
            coord.indexGitRepository(tempDir.path(), kind);
        }
        const auto report = coord.analyzeColumnChange(
            schema, table, column, chg, params.value(QStringLiteral("proposedNewName")).toString().trimmed());
        QJsonArray itemsArr;
        int directCount = 0;
        int indirectCount = 0;
        for (const auto &path : report.impactPaths) {
            const bool isDirect = path.chain.size() <= 2;
            if (isDirect) ++directCount;
            else ++indirectCount;
            itemsArr.append(QJsonObject{
                {QStringLiteral("source"), QString::fromUtf8(sql::compiler::lineageSourceKindName(path.sourceKind))},
                {QStringLiteral("kind"), isDirect ? QStringLiteral("direct") : QStringLiteral("transitive")},
                {QStringLiteral("location"), QStringLiteral("%1@%2").arg(QString::fromStdString(path.uri)).arg(int(path.range.begin))},
                {QStringLiteral("excerpt"), QString::fromStdString(path.snippet)},
            });
        }
        const QString summary = QStringLiteral("Views: %1, Routines: %2, Triggers: %3, Repo SQL: %4, Mapper XML: %5")
                                    .arg(int(report.viewCount + report.materializedViewCount))
                                    .arg(int(report.routineCount))
                                    .arg(int(report.triggerCount))
                                    .arg(int(report.repoSqlFileCount + report.migrationFileCount))
                                    .arg(int(report.mapperXmlFileCount));
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("schema"), schema},
            {QStringLiteral("table"), table},
            {QStringLiteral("column"), column},
            {QStringLiteral("directCount"), directCount},
            {QStringLiteral("indirectCount"), indirectCount},
            {QStringLiteral("items"), itemsArr},
            {QStringLiteral("summary"), summary},
        });
    } catch (const std::exception &ex) {
        return helpers.makeError(id, kErrExecution, QString::fromUtf8(ex.what()));
    }
}

QJsonObject handleChangeExpiredPassword(const QJsonValue &id,
                                        const QJsonObject &params,
                                        const Cancellation &cancel,
                                        const WorkerWebSyncHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    const QString oldPwd = params.value(QStringLiteral("oldPassword")).toString();
    const QString newPwd = params.value(QStringLiteral("newPassword")).toString();
    const QString confirmPwd = params.value(QStringLiteral("confirmPassword")).toString(newPwd);
    QString valErr;
    if (!validateExpiredPasswordInputs(oldPwd, newPwd, confirmPwd, &valErr))
        return helpers.makeError(id, kErrInvalidParams, valErr);
    const auto support = detectExpiredPasswordSupport(profile, QString());
    if (!support.supported) {
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("supported"), false},
            {QStringLiteral("succeeded"), false},
            {QStringLiteral("error"), support.reason},
        });
    }
    const auto res = changeExpiredDatabasePassword(profile, oldPwd, newPwd, cancel);
    return helpers.makeSuccess(id, QJsonObject{
        {QStringLiteral("supported"), true},
        {QStringLiteral("succeeded"), res.succeeded},
        {QStringLiteral("cancelled"), res.cancelled},
        {QStringLiteral("error"), res.error},
    });
}

QJsonObject handleBatchObjectSql(const QJsonValue &id,
                                 const QJsonObject &params,
                                 const Cancellation &cancel,
                                 const WorkerWebSyncHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    const QString action = params.value(QStringLiteral("action")).toString().trimmed().toLower();
    const ObjectBatchSqlKind kind =
        action == QLatin1String("truncate") ? ObjectBatchSqlKind::Truncate : ObjectBatchSqlKind::Drop;
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString objKind = params.value(QStringLiteral("objectKind")).toString(QStringLiteral("table")).trimmed().toLower();
    const QJsonArray namesArr = params.value(QStringLiteral("names")).toArray();
    if (namesArr.isEmpty())
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("names must not be empty"));
    QVector<CatalogNode> nodes;
    for (int i = 0; i < int(namesArr.size()) && i < 200; ++i) {
        const QString n = namesArr.at(i).toString().trimmed();
        if (n.isEmpty()) continue;
        CatalogNode node;
        node.database = profile.database;
        node.schema = schema;
        node.kind = objKind;
        node.name = n;
        nodes.append(node);
    }
    if (nodes.isEmpty())
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("no valid object names supplied"));
    try {
        QBuffer buf;
        buf.open(QIODevice::WriteOnly);
        TaskContext task;
        task.cancel = cancel;
        writeCatalogBatchSql(profile, nodes, kind, buf, task, 2 * 1024 * 1024);
        const QString combined = QString::fromUtf8(buf.data()).trimmed();
        QStringList stmts = combined.split(QStringLiteral("\n\n"), Qt::SkipEmptyParts);
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("combinedSql"), combined},
            {QStringLiteral("statements"), QJsonArray::fromStringList(stmts)},
            {QStringLiteral("count"), int(stmts.size())},
        });
    } catch (const std::exception &ex) {
        return helpers.makeError(id, kErrExecution, QString::fromUtf8(ex.what()));
    }
}

QJsonObject handleProfileResult(const QJsonValue &id,
                                const QJsonObject &params,
                                const Cancellation &cancel,
                                const WorkerWebSyncHelpers &helpers) {
    const QueryResult qr = parseTabularResult(params);
    if (qr.columns.isEmpty())
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("columns must not be empty"));
    const DatasetProfileReport report = computeDatasetProfile(qr, DatasetProfileOptions{}, cancel);
    QJsonArray colsArr;
    for (int i = 0; i < int(report.columns.size()); ++i)
        colsArr.append(serializeColumnProfile(report.columns.at(i)));
    QJsonObject out{
        {QStringLiteral("totalRows"), static_cast<qint64>(report.totalRows)},
        {QStringLiteral("sampledRows"), static_cast<qint64>(report.sampledRows)},
        {QStringLiteral("columnCount"), report.columnCount},
        {QStringLiteral("avgFillRatePercent"), report.avgFillRatePercent},
        {QStringLiteral("alertColumnCount"), report.alertColumnCount},
        {QStringLiteral("highNullColumnCount"), report.highNullColumnCount},
        {QStringLiteral("outlierColumnCount"), report.outlierColumnCount},
        {QStringLiteral("elapsedMs"), static_cast<qint64>(report.elapsedMs)},
        {QStringLiteral("columns"), colsArr},
    };
    if (params.value(QStringLiteral("compareBaseline")).isObject()) {
        const QueryResult baseQr = parseTabularResult(params.value(QStringLiteral("compareBaseline")).toObject());
        if (!baseQr.columns.isEmpty()) {
            const DatasetProfileReport baseRep = computeDatasetProfile(baseQr, DatasetProfileOptions{}, cancel);
            const DatasetProfileDiffReport diff = compareDatasetProfiles(baseRep, report);
            QJsonArray diffCols;
            for (int i = 0; i < int(diff.columns.size()); ++i) {
                const auto &dc = diff.columns.at(i);
                diffCols.append(QJsonObject{
                    {QStringLiteral("columnName"), dc.columnName},
                    {QStringLiteral("significantDrift"), dc.significantDrift},
                    {QStringLiteral("fillRateDelta"), dc.fillRateDelta},
                    {QStringLiteral("cardinalityDelta"), dc.cardinalityDelta},
                    {QStringLiteral("meanDeltaPercent"), dc.meanDeltaPercent},
                    {QStringLiteral("topValueChanged"), dc.topValueChanged},
                    {QStringLiteral("summary"), dc.summary},
                });
            }
            out.insert(QStringLiteral("drift"), QJsonObject{
                {QStringLiteral("driftedCount"), diff.driftedCount},
                {QStringLiteral("addedCount"), diff.addedCount},
                {QStringLiteral("removedCount"), diff.removedCount},
                {QStringLiteral("columns"), diffCols},
            });
        }
    }
    return helpers.makeSuccess(id, out);
}

QJsonObject handleConvertProcedural(const QJsonValue &id,
                                    const QJsonObject &params,
                                    const WorkerWebSyncHelpers &helpers) {
    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty())
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("sql must not be empty"));
    const QString srcRaw = params.value(QStringLiteral("sourceDialect")).toString(QStringLiteral("oracle"));
    const QString tgtRaw = params.value(QStringLiteral("targetDialect")).toString(QStringLiteral("postgresql"));
    const auto srcProf = sql::compiler::parseDialectProfile(srcRaw.toStdString());
    const auto tgtProf = sql::compiler::parseDialectProfile(tgtRaw.toStdString());
    if (!srcProf || !tgtProf)
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("unsupported source or target dialect"));
    const auto res = sql::compiler::convertProceduralViaRvsdg(*srcProf, *tgtProf, sql.toStdString());
    QJsonArray audits;
    for (const auto &a : res.audits) {
        audits.append(QJsonObject{
            {QStringLiteral("code"), QString::fromStdString(a.code)},
            {QStringLiteral("message"), QString::fromStdString(a.message)},
            {QStringLiteral("line"), a.line},
            {QStringLiteral("isWarning"), a.isWarning},
        });
    }
    QJsonArray notes;
    for (const auto &n : res.notes)
        notes.append(QString::fromStdString(n));
    return helpers.makeSuccess(id, QJsonObject{
        {QStringLiteral("ok"), res.ok},
        {QStringLiteral("convertedSql"), QString::fromStdString(res.sql)},
        {QStringLiteral("audits"), audits},
        {QStringLiteral("notes"), notes},
    });
}

QByteArray runBoundedHttpRequest(const QUrl &url,
                                 const QByteArray &method,
                                 const QList<QPair<QByteArray, QByteArray>> &headers,
                                 const QByteArray &body,
                                 int *statusOut,
                                 QString *errOut,
                                 qint64 maxBytes = 1024 * 1024,
                                 int timeoutMs = 15000) {
    QNetworkAccessManager mgr;
    QNetworkRequest req(url);
    req.setTransferTimeout(timeoutMs);
    for (int i = 0; i < int(headers.size()); ++i) {
        req.setRawHeader(headers.at(i).first, headers.at(i).second);
    }
    QNetworkReply *reply = nullptr;
    if (method == "GET") reply = mgr.get(req);
    else if (method == "POST") reply = mgr.post(req, body);
    else if (method == "PUT") reply = mgr.put(req, body);
    else if (method == "DELETE") reply = mgr.deleteResource(req);
    else {
        QBuffer *buf = new QBuffer();
        buf->setData(body);
        buf->open(QIODevice::ReadOnly);
        reply = mgr.sendCustomRequest(req, method, buf);
        buf->setParent(reply);
    }
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        if (reply && reply->isRunning()) reply->abort();
        loop.quit();
    });
    timer.start(timeoutMs);
    loop.exec();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (statusOut) *statusOut = status;
    QByteArray out = reply->read(maxBytes);
    if (reply->error() != QNetworkReply::NoError && status == 0 && errOut) {
        *errOut = reply->errorString();
    }
    reply->deleteLater();
    return out;
}

QJsonObject handleScanPii(const QJsonValue &id,
                          const QJsonObject &params,
                          const Cancellation &cancel,
                          const WorkerWebSyncHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    profile.readOnly = true;

    ComplianceScanOptions opts;
    opts.sampleRowsPerTable = std::clamp(params.value(QStringLiteral("sampleRowsPerTable")).toInt(100), 1, 500);
    opts.maxTables = std::clamp(params.value(QStringLiteral("maxTables")).toInt(100), 1, 200);
    opts.maxCellBytes = std::clamp(params.value(QStringLiteral("maxCellBytes")).toInt(4096), 128, 4096);
    opts.scanPii = params.value(QStringLiteral("scanPii")).toBool(true);
    opts.scanSecrets = params.value(QStringLiteral("scanSecrets")).toBool(true);
    opts.customRegex = params.value(QStringLiteral("customRegex")).toString().trimmed();
    opts.customRuleLabel = params.value(QStringLiteral("customRuleLabel")).toString().trimmed();

    std::unique_ptr<Database> db;
    try {
        db = connectDatabase(profile);
    } catch (const std::exception &ex) {
        return helpers.makeError(id, kErrExecution, QString::fromUtf8(ex.what()));
    }
    if (!db)
        return helpers.makeError(id, kErrExecution, QStringLiteral("connect failed"));

    const QString schemaFilter = params.value(QStringLiteral("schema")).toString().trimmed();
    const auto report = runPiiComplianceScan(*db, profile, schemaFilter, opts, cancel);
    QJsonArray findings;
    for (int i = 0; i < int(report.findings.size()); ++i) {
        const auto &f = report.findings.at(i);
        QJsonArray samples;
        for (int j = 0; j < int(f.maskedSamples.size()); ++j) samples.append(f.maskedSamples.at(j));
        findings.append(QJsonObject{
            {QStringLiteral("schema"), f.schema},
            {QStringLiteral("table"), f.table},
            {QStringLiteral("column"), f.column},
            {QStringLiteral("findingKind"), complianceFindingKindKey(f.kind)},
            {QStringLiteral("findingLabel"), complianceFindingKindLabel(f.kind)},
            {QStringLiteral("riskLevel"), complianceRiskLevelKey(f.risk)},
            {QStringLiteral("riskLabel"), complianceRiskLevelLabel(f.risk)},
            {QStringLiteral("matchedRows"), static_cast<qint64>(f.matchedRows)},
            {QStringLiteral("sampledRows"), static_cast<qint64>(f.sampledRows)},
            {QStringLiteral("hitRate"), f.hitRate},
            {QStringLiteral("maskedSamples"), samples},
            {QStringLiteral("remediationSql"), f.remediationSql},
        });
    }
    QJsonArray warnings;
    for (int i = 0; i < int(report.warnings.size()); ++i) warnings.append(report.warnings.at(i));
    return helpers.makeSuccess(id, QJsonObject{
        {QStringLiteral("database"), report.database},
        {QStringLiteral("schema"), report.schema},
        {QStringLiteral("tablesScanned"), report.tablesScanned},
        {QStringLiteral("columnsScanned"), report.columnsScanned},
        {QStringLiteral("rowsSampled"), static_cast<qint64>(report.rowsSampled)},
        {QStringLiteral("criticalCount"), report.criticalCount},
        {QStringLiteral("highCount"), report.highCount},
        {QStringLiteral("mediumCount"), report.mediumCount},
        {QStringLiteral("lowCount"), report.lowCount},
        {QStringLiteral("findings"), findings},
        {QStringLiteral("batchMaskingSql"), buildBatchInPlaceMaskingSql(profile.driver, report.findings)},
        {QStringLiteral("markdown"), renderComplianceReportMarkdown(report)},
        {QStringLiteral("warnings"), warnings},
        {QStringLiteral("cancelled"), report.cancelled},
        {QStringLiteral("error"), report.error},
    });
}

QJsonObject handleObjectStorageOp(const QJsonValue &id,
                                  const QJsonObject &params,
                                  const WorkerWebSyncHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    const ObjectStorageProfile osProf = objectStorageProfileFromConnection(profile);
    const QString action = params.value(QStringLiteral("action")).toString(QStringLiteral("list_buckets")).trimmed().toLower();
    const QString bucket = params.value(QStringLiteral("bucket")).toString(osProf.bucket).trimmed();
    const QString prefix = params.value(QStringLiteral("prefix")).toString().trimmed();
    const QString key = params.value(QStringLiteral("key")).toString().trimmed();

    const auto toHeadersList = [](const QMap<QByteArray, QByteArray> &m) {
        QList<QPair<QByteArray, QByteArray>> list;
        for (auto it = m.cbegin(); it != m.cend(); ++it) list.append(qMakePair(it.key(), it.value()));
        return list;
    };

    if (action == QLatin1String("list_buckets")) {
        const auto signedReq = signS3Request(osProf, QByteArrayLiteral("GET"), QString(), QString(), {});
        int status = 0;
        const QByteArray raw = runBoundedHttpRequest(signedReq.url, QByteArrayLiteral("GET"), toHeadersList(signedReq.headers), {}, &status, &err);
        if (status == 0 && !err.isEmpty()) return helpers.makeError(id, kErrExecution, err);
        const auto buckets = parseS3BucketsXml(raw);
        QJsonArray arr;
        for (int i = 0; i < int(buckets.size()); ++i) {
            arr.append(QJsonObject{{QStringLiteral("name"), buckets.at(i).name}, {QStringLiteral("createdAt"), buckets.at(i).createdAt}});
        }
        return helpers.makeSuccess(id, QJsonObject{{QStringLiteral("buckets"), arr}, {QStringLiteral("status"), status}});
    }
    if (action == QLatin1String("list_objects")) {
        if (bucket.isEmpty()) return helpers.makeError(id, kErrInvalidParams, QStringLiteral("bucket is required"));
        QMap<QString, QString> q;
        q.insert(QStringLiteral("list-type"), QStringLiteral("2"));
        q.insert(QStringLiteral("delimiter"), QStringLiteral("/"));
        q.insert(QStringLiteral("max-keys"), QString::number(std::clamp(params.value(QStringLiteral("maxKeys")).toInt(100), 1, 500)));
        if (!prefix.isEmpty()) q.insert(QStringLiteral("prefix"), prefix);
        const auto signedReq = signS3Request(osProf, QByteArrayLiteral("GET"), bucket, QString(), q);
        int status = 0;
        const QByteArray raw = runBoundedHttpRequest(signedReq.url, QByteArrayLiteral("GET"), toHeadersList(signedReq.headers), {}, &status, &err);
        if (status == 0 && !err.isEmpty()) return helpers.makeError(id, kErrExecution, err);
        const auto listRes = parseS3ListObjectsV2Xml(raw, prefix);
        QJsonArray arr;
        for (int i = 0; i < int(listRes.entries.size()); ++i) {
            const auto &e = listRes.entries.at(i);
            arr.append(QJsonObject{
                {QStringLiteral("key"), e.key},
                {QStringLiteral("name"), e.displayName},
                {QStringLiteral("isPrefix"), e.folder},
                {QStringLiteral("size"), static_cast<qint64>(e.size)},
                {QStringLiteral("lastModified"), e.lastModified},
                {QStringLiteral("storageClass"), e.storageClass},
                {QStringLiteral("etag"), e.etag},
            });
        }
        return helpers.makeSuccess(id, QJsonObject{{QStringLiteral("bucket"), bucket}, {QStringLiteral("prefix"), prefix}, {QStringLiteral("entries"), arr}, {QStringLiteral("truncated"), listRes.truncated}, {QStringLiteral("status"), status}});
    }
    if (action == QLatin1String("preview_object")) {
        if (bucket.isEmpty() || key.isEmpty()) return helpers.makeError(id, kErrInvalidParams, QStringLiteral("bucket and key are required"));
        auto signedReq = signS3Request(osProf, QByteArrayLiteral("GET"), bucket, key, {});
        auto hdrs = toHeadersList(signedReq.headers);
        hdrs.append(qMakePair(QByteArrayLiteral("Range"), QByteArrayLiteral("bytes=0-262143")));
        int status = 0;
        const QByteArray raw = runBoundedHttpRequest(signedReq.url, QByteArrayLiteral("GET"), hdrs, {}, &status, &err, 262144);
        if (status == 0 && !err.isEmpty()) return helpers.makeError(id, kErrExecution, err);
        const QString s3Uri = QStringLiteral("s3://%1/%2").arg(bucket, key);
        const QString duckdbSql = QStringLiteral("SELECT * FROM '%1' LIMIT 100;").arg(s3Uri);
        return helpers.makeSuccess(id, QJsonObject{
            {QStringLiteral("bucket"), bucket},
            {QStringLiteral("key"), key},
            {QStringLiteral("size"), static_cast<qint64>(raw.size())},
            {QStringLiteral("preview"), QString::fromUtf8(raw)},
            {QStringLiteral("duckdbSql"), duckdbSql},
            {QStringLiteral("status"), status},
        });
    }
    return helpers.makeError(id, kErrInvalidParams, QStringLiteral("unsupported object storage action"));
}

QJsonObject handleVectorOp(const QJsonValue &id,
                           const QJsonObject &params,
                           const Cancellation &cancel,
                           const WorkerWebSyncHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!parseProfileHelper(params, helpers, profile, &err))
        return helpers.makeError(id, kErrInvalidParams, err);
    if (!supportsVectorService(profile.driver))
        return helpers.makeError(id, kErrInvalidParams, QStringLiteral("driver does not support vector service"));

    const QString action = params.value(QStringLiteral("action")).toString(QStringLiteral("command")).trimmed().toLower();
    if (action == QLatin1String("templates")) {
        CatalogNode node;
        node.kind = params.value(QStringLiteral("collection")).toString().trimmed().isEmpty()
                        ? QStringLiteral("database")
                        : QStringLiteral("collection");
        node.object = params.value(QStringLiteral("collection")).toString().trimmed();
        node.database = profile.database;
        const auto tpls = vectorServiceTemplates(profile.driver, node);
        QJsonArray arr;
        for (int i = 0; i < int(tpls.size()); ++i) {
            arr.append(QJsonObject{
                {QStringLiteral("label"), tpls.at(i).label},
                {QStringLiteral("command"), tpls.at(i).command},
                {QStringLiteral("writes"), tpls.at(i).writes},
            });
        }
        return helpers.makeSuccess(id, QJsonObject{{QStringLiteral("templates"), arr}});
    }

    QJsonObject cmd = params.value(QStringLiteral("command")).toObject();
    if (cmd.isEmpty()) {
        const QString cmdText = params.value(QStringLiteral("commandText")).toString();
        if (!cmdText.trimmed().isEmpty()) cmd = parseVectorServiceCommand(profile.driver, cmdText.toUtf8());
    }
    if (cmd.isEmpty()) return helpers.makeError(id, kErrInvalidParams, QStringLiteral("command object is required"));

    QueryLimits limits{std::clamp(params.value(QStringLiteral("topK")).toInt(20), 1, 200), 4 * 1024 * 1024, 262144};
    const auto req = vectorServiceRequest(profile, cmd, limits);
    if (profile.readOnly && req.writes)
        return helpers.makeError(id, kErrExecution, QStringLiteral("read-only profile blocks vector write operation"));

    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    QUrl url(QStringLiteral("%1://%2:%3%4").arg(scheme, profile.host).arg(profile.port).arg(QString::fromUtf8(req.path)));
    QList<QPair<QByteArray, QByteArray>> hdrs;
    for (int i = 0; i < int(req.headers.size()); ++i) hdrs.append(req.headers.at(i));
    int status = 0;
    const QByteArray body = req.wireBody.isEmpty() ? QJsonDocument(req.body).toJson(QJsonDocument::Compact) : req.wireBody;
    const QByteArray raw = runBoundedHttpRequest(url, req.method, hdrs, body, &status, &err);
    if (status == 0 && !err.isEmpty()) return helpers.makeError(id, kErrExecution, err);
    const QueryResult qr = decodeVectorServiceResult(profile.driver, req, status, raw, limits, cancel);
    QJsonArray cols, rows;
    for (int i = 0; i < int(qr.columns.size()); ++i) cols.append(qr.columns.at(i));
    for (int r = 0; r < int(qr.rows.size()); ++r) {
        QJsonArray rowArr;
        for (int c = 0; c < int(qr.rows.at(r).size()); ++c) rowArr.append(QJsonValue::fromVariant(qr.rows.at(r).at(c)));
        rows.append(rowArr);
    }
    return helpers.makeSuccess(id, QJsonObject{
        {QStringLiteral("status"), status},
        {QStringLiteral("columns"), cols},
        {QStringLiteral("rows"), rows},
        {QStringLiteral("rowCount"), int(qr.rows.size())},
        {QStringLiteral("error"), qr.error},
    });
}

} // namespace

bool isWebSyncFastLaneMethod(const QString &method) {
    return method == QLatin1String("worker.column_impact") ||
           method == QLatin1String("worker.profile_result") ||
           method == QLatin1String("worker.convert_procedural") ||
           method == QLatin1String("worker.batch_object_sql");
}

bool isWebSyncQueryLaneMethod(const QString &method) {
    return method == QLatin1String("worker.export_dictionary") ||
           method == QLatin1String("worker.fulltext_search") ||
           method == QLatin1String("worker.rename_namespace_plan") ||
           method == QLatin1String("worker.rename_namespace_execute") ||
           method == QLatin1String("worker.change_expired_password") ||
           method == QLatin1String("worker.scan_pii") ||
           method == QLatin1String("worker.object_storage_op") ||
           method == QLatin1String("worker.vector_op");
}

std::optional<QJsonObject> dispatchWebSyncWorkerRpc(const QString &method,
                                                    const QJsonValue &id,
                                                    const QJsonObject &params,
                                                    const Cancellation &cancel,
                                                    const WorkerWebSyncHelpers &helpers) {
    if (method == QLatin1String("worker.export_dictionary"))
        return handleExportDictionary(id, params, cancel, helpers);
    if (method == QLatin1String("worker.fulltext_search"))
        return handleFullTextSearch(id, params, cancel, helpers);
    if (method == QLatin1String("worker.rename_namespace_plan"))
        return handleRenameNamespacePlan(id, params, cancel, helpers);
    if (method == QLatin1String("worker.rename_namespace_execute"))
        return handleRenameNamespaceExecute(id, params, cancel, helpers);
    if (method == QLatin1String("worker.column_impact"))
        return handleColumnImpact(id, params, helpers);
    if (method == QLatin1String("worker.change_expired_password"))
        return handleChangeExpiredPassword(id, params, cancel, helpers);
    if (method == QLatin1String("worker.batch_object_sql"))
        return handleBatchObjectSql(id, params, cancel, helpers);
    if (method == QLatin1String("worker.profile_result"))
        return handleProfileResult(id, params, cancel, helpers);
    if (method == QLatin1String("worker.convert_procedural"))
        return handleConvertProcedural(id, params, helpers);
    if (method == QLatin1String("worker.scan_pii"))
        return handleScanPii(id, params, cancel, helpers);
    if (method == QLatin1String("worker.object_storage_op"))
        return handleObjectStorageOp(id, params, helpers);
    if (method == QLatin1String("worker.vector_op"))
        return handleVectorOp(id, params, cancel, helpers);
    return std::nullopt;
}

} // namespace quesail
