#include "worker_sql_rpc_handlers.hpp"
#include "worker_protocol_ext.hpp"
#include "worker_diagnose_unused.hpp"
#include "quesail/worker_protocol.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/query_context.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_set>

namespace quesail {
namespace {
constexpr int kMaxScriptStatements = 200;
constexpr int kMaxWarmTablesPayload = 400;
} // namespace

QJsonObject handleWorkerSymbolInfo(const QJsonValue &id,
                                   const QJsonObject &params,
                                   const Cancellation &cancel,
                                   const WorkerSqlRpcDeps &deps) {
    if (!params.value(QStringLiteral("sql")).isString()) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }

    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (deps.parseProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    const QString driverStr = params.value(QStringLiteral("driver")).toString().trimmed();
    DatabaseKind kind = deps.parseDriver(driverStr);
    if (kind == DatabaseKind::Unknown && hasParsedProfile)
        kind = profile.driver;
    if (!driverStr.isEmpty() && kind == DatabaseKind::Unknown) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported driver"));
    }

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const int cursorUtf16 = std::clamp(
        params.value(QStringLiteral("cursor")).toInt(0),
        0,
        static_cast<int>(sqlText.size()));
    const QString explicitSymbol = params.value(QStringLiteral("symbol")).toString().trimmed();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = kind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = deps.lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = deps.ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    if (!snapshot || !snapshot->usable()) {
        return deps.makeSuccess(id, workerMakeNotFoundSymbolInfoJson(cursorUtf16));
    }
    if (kind == DatabaseKind::Unknown)
        kind = snapshot->driver;

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxSymbolInfoSqlBytes = 512 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxSymbolInfoSqlBytes) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 512 KiB symbol_info limit"));
    }

    const sql::Dialect splitDialect = (kind != DatabaseKind::Unknown)
        ? scriptDialect(kind)
        : sql::Dialect::PostgreSQL;
    const std::vector<WorkerSymbolLexToken> tokens = workerTokenizeSqlForSymbols(sqlBytes, splitDialect);
    const std::size_t utf8Cursor = static_cast<std::size_t>(sqlText.left(cursorUtf16).toUtf8().size());

    int fromUtf16 = cursorUtf16;
    int toUtf16 = cursorUtf16;
    QStringList parts = workerExtractSymbolChainAtCursor(tokens, utf8Cursor, sqlBytes, fromUtf16, toUtf16);
    if (!explicitSymbol.isEmpty()) {
        const std::vector<WorkerSymbolLexToken> symTokens = workerTokenizeSqlForSymbols(explicitSymbol.toUtf8(), splitDialect);
        QStringList explicitParts;
        for (const auto &tok : symTokens) {
            if (workerIsSymbolIdentToken(tok) && !tok.text.isEmpty())
                explicitParts.append(tok.text);
        }
        if (explicitParts.isEmpty()) {
            const QStringList splitParts = explicitSymbol.split(QLatin1Char('.'), Qt::SkipEmptyParts);
            for (const QString &p : splitParts)
                explicitParts.append(workerUnquoteSqlIdentifierToken(p.trimmed()));
        }
        if (!explicitParts.isEmpty()) {
            if (parts.join(QLatin1Char('.')).compare(explicitParts.join(QLatin1Char('.')), Qt::CaseInsensitive) != 0) {
                fromUtf16 = cursorUtf16;
                toUtf16 = cursorUtf16;
            }
            parts = explicitParts;
        }
    }

    if (parts.isEmpty()) {
        return deps.makeSuccess(id, workerMakeNotFoundSymbolInfoJson(cursorUtf16));
    }

    const std::string_view source(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
    const auto spans = sql::splitStatements(source, splitDialect, {kMaxSymbolInfoSqlBytes, 64});
    QVector<QPair<QString, QString>> referencedTables;
    QHash<QString, QPair<QString, QString>> explicitAliases;
    QHash<QString, QPair<QString, QString>> tableNames;
    workerExtractSqlTableBindings(tokens, spans, utf8Cursor, referencedTables, explicitAliases, tableNames);

    const QString preferredSchema = !schema.isEmpty() ? schema : snapshot->schema;
    const auto findRoutine = [&](const QString &sch, const QString &name) -> const MetadataObject * {
        const MetadataObject *fallback = nullptr;
        for (const auto &obj : snapshot->objects) {
            if (!workerIsSymbolRoutineKind(obj.kind))
                continue;
            if (obj.name.compare(name, Qt::CaseInsensitive) != 0)
                continue;
            if (!sch.isEmpty()) {
                if (obj.schema.compare(sch, Qt::CaseInsensitive) == 0)
                    return &obj;
                continue;
            }
            if (!preferredSchema.isEmpty() && obj.schema.compare(preferredSchema, Qt::CaseInsensitive) == 0)
                return &obj;
            if (!fallback)
                fallback = &obj;
        }
        return fallback;
    };

    const auto findRelation = [&](const QString &sch, const QString &name) -> const MetadataObject * {
        const MetadataObject *fallback = nullptr;
        for (const auto &obj : snapshot->objects) {
            if (workerNormalizeSymbolRelationKind(obj.kind).isEmpty())
                continue;
            if (obj.name.compare(name, Qt::CaseInsensitive) != 0)
                continue;
            if (!sch.isEmpty()) {
                if (obj.schema.compare(sch, Qt::CaseInsensitive) == 0)
                    return &obj;
                continue;
            }
            if (!preferredSchema.isEmpty() && obj.schema.compare(preferredSchema, Qt::CaseInsensitive) == 0)
                return &obj;
            if (!fallback)
                fallback = &obj;
        }
        return fallback;
    };

    const auto findColumn = [&](const MetadataObject &rel, const QString &colName) -> const MetadataColumn * {
        for (const auto &col : rel.columns) {
            if (col.name.compare(colName, Qt::CaseInsensitive) == 0)
                return &col;
        }
        return nullptr;
    };

    const MetadataObject *matchedRoutine = nullptr;
    const MetadataObject *matchedRelation = nullptr;
    const MetadataObject *matchedColumnRelation = nullptr;
    const MetadataColumn *matchedColumn = nullptr;

    if (parts.size() == 1) {
        const QString &target = parts[0];
        matchedRoutine = findRoutine(QString(), target);
        if (!matchedRoutine)
            matchedRelation = findRelation(QString(), target);
        if (!matchedRelation) {
            for (const auto &ref : referencedTables) {
                if (const MetadataObject *rel = findRelation(ref.first, ref.second)) {
                    if (const MetadataColumn *col = findColumn(*rel, target)) {
                        matchedColumnRelation = rel;
                        matchedColumn = col;
                        break;
                    }
                }
            }
        }
    } else if (parts.size() == 2) {
        const QString &qual = parts[0];
        const QString &target = parts[1];
        const QString qualKey = qual.toLower();
        if (explicitAliases.contains(qualKey)) {
            const auto ref = explicitAliases.value(qualKey);
            if (const MetadataObject *rel = findRelation(ref.first, ref.second)) {
                if (const MetadataColumn *col = findColumn(*rel, target)) {
                    matchedColumnRelation = rel;
                    matchedColumn = col;
                }
            }
        }
        if (!matchedColumn)
            matchedRoutine = findRoutine(qual, target);
        if (!matchedColumn && !matchedRoutine)
            matchedRelation = findRelation(qual, target);
        if (!matchedColumn && !matchedRoutine && !matchedRelation) {
            if (tableNames.contains(qualKey)) {
                const auto ref = tableNames.value(qualKey);
                if (const MetadataObject *rel = findRelation(ref.first, ref.second)) {
                    if (const MetadataColumn *col = findColumn(*rel, target)) {
                        matchedColumnRelation = rel;
                        matchedColumn = col;
                    }
                }
            }
            if (!matchedColumn) {
                if (const MetadataObject *rel = findRelation(QString(), qual)) {
                    if (const MetadataColumn *col = findColumn(*rel, target)) {
                        matchedColumnRelation = rel;
                        matchedColumn = col;
                    }
                }
            }
        }
    } else {
        const QString &p0 = parts[parts.size() - 3];
        const QString &p1 = parts[parts.size() - 2];
        const QString &p2 = parts[parts.size() - 1];
        if (const MetadataObject *rel = findRelation(p0, p1)) {
            if (const MetadataColumn *col = findColumn(*rel, p2)) {
                matchedColumnRelation = rel;
                matchedColumn = col;
            }
        }
        if (!matchedColumn)
            matchedRoutine = findRoutine(p1, p2);
        if (!matchedColumn && !matchedRoutine)
            matchedRelation = findRelation(p1, p2);
    }

    if (matchedRoutine) {
        QStringList paramParts;
        for (const auto &col : matchedRoutine->columns) {
            QString param = col.name;
            if (!col.type.isEmpty())
                param += (param.isEmpty() ? col.type : QLatin1Char(' ') + col.type);
            if (!param.isEmpty())
                paramParts.append(param);
        }
        const QString rKind = matchedRoutine->kind.trimmed().toLower();
        QString sig = matchedRoutine->name + QLatin1Char('(') + paramParts.join(QStringLiteral(", ")) + QLatin1Char(')');
        if (!matchedRoutine->type.isEmpty())
            sig += QStringLiteral(" -> ") + matchedRoutine->type;
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("found"), true},
                {QStringLiteral("kind"), rKind},
                {QStringLiteral("schema"), matchedRoutine->schema},
                {QStringLiteral("name"), matchedRoutine->name},
                {QStringLiteral("tableName"), QString()},
                {QStringLiteral("detail"), matchedRoutine->type.isEmpty() ? rKind : matchedRoutine->type},
                {QStringLiteral("comment"), matchedRoutine->comments},
                {QStringLiteral("columns"), QJsonArray{}},
                {QStringLiteral("signature"), sig},
                {QStringLiteral("targetKind"), rKind},
                {QStringLiteral("from"), fromUtf16},
                {QStringLiteral("to"), toUtf16},
            });
    }

    if (matchedRelation) {
        const QString relKind = workerNormalizeSymbolRelationKind(matchedRelation->kind);
        QJsonArray colsJson;
        for (const auto &col : matchedRelation->columns) {
            colsJson.append(QJsonObject{
                {QStringLiteral("name"), col.name},
                {QStringLiteral("type"), col.type},
                {QStringLiteral("primaryKey"), matchedRelation->primaryKey.contains(col.name, Qt::CaseInsensitive)},
                {QStringLiteral("comment"), col.comments},
            });
        }
        const QString sig = matchedRelation->schema.isEmpty()
            ? matchedRelation->name
            : (matchedRelation->schema + QLatin1Char('.') + matchedRelation->name);
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("found"), true},
                {QStringLiteral("kind"), relKind},
                {QStringLiteral("schema"), matchedRelation->schema},
                {QStringLiteral("name"), matchedRelation->name},
                {QStringLiteral("tableName"), matchedRelation->name},
                {QStringLiteral("detail"), matchedRelation->type.isEmpty() ? relKind : matchedRelation->type},
                {QStringLiteral("comment"), matchedRelation->comments},
                {QStringLiteral("columns"), colsJson},
                {QStringLiteral("signature"), sig},
                {QStringLiteral("targetKind"), relKind},
                {QStringLiteral("from"), fromUtf16},
                {QStringLiteral("to"), toUtf16},
            });
    }

    if (matchedColumn && matchedColumnRelation) {
        const QString relKind = workerNormalizeSymbolRelationKind(matchedColumnRelation->kind);
        const QString sig = matchedColumn->type.isEmpty()
            ? (matchedColumnRelation->name + QLatin1Char('.') + matchedColumn->name)
            : (matchedColumnRelation->name + QLatin1Char('.') + matchedColumn->name + QLatin1Char(' ') + matchedColumn->type);
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("found"), true},
                {QStringLiteral("kind"), QStringLiteral("column")},
                {QStringLiteral("schema"), matchedColumnRelation->schema},
                {QStringLiteral("name"), matchedColumn->name},
                {QStringLiteral("tableName"), matchedColumnRelation->name},
                {QStringLiteral("detail"), matchedColumn->type},
                {QStringLiteral("comment"), matchedColumn->comments},
                {QStringLiteral("columns"), QJsonArray{}},
                {QStringLiteral("signature"), sig},
                {QStringLiteral("targetKind"), relKind},
                {QStringLiteral("from"), fromUtf16},
                {QStringLiteral("to"), toUtf16},
            });
    }

    return deps.makeSuccess(id, workerMakeNotFoundSymbolInfoJson(cursorUtf16));
}


QJsonObject handleWorkerOptimizeSql(const QJsonValue &id,
                                    const QJsonObject &params,
                                    const Cancellation &cancel,
                                    const WorkerSqlRpcDeps &deps) {
    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (deps.parseProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    DatabaseKind kind = resolveWorkerDialectOverride(params, deps.parseDriver(params.value(QStringLiteral("driver")).toString()), deps.parseDriver);
    if (kind == DatabaseKind::Unknown && hasParsedProfile) kind = profile.driver;
    if (!params.value(QStringLiteral("sql")).isString()) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = kind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = deps.lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = deps.ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    const bool hasCatalog = snapshot && snapshot->usable();
    if (kind == DatabaseKind::Unknown && hasCatalog)
        kind = snapshot->driver;
    if (kind == DatabaseKind::Unknown) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxOptimizeSqlBytes = 1024 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxOptimizeSqlBytes) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 1 MiB optimization limit"));
    }

    auto versions = compilerServerVersions(profile);
    if (hasCatalog)
        versions = compilerVersionsWithMetadata(versions, kind, lookupDb, snapshot);
    const auto frontend = compilerProfileFor(kind, versions);
    if (!frontend) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported compiler dialect"));
    }

    const Utf8LineIndex lineIndex(sqlBytes);
    const auto makeFailedOptResult = [&](const QJsonArray &diags) {
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("elapsedMs"), 0.0},
                {QStringLiteral("baselineCost"), 0.0},
                {QStringLiteral("bestCost"), 0.0},
                {QStringLiteral("rulesApplied"), QJsonArray{}},
                {QStringLiteral("advice"), QJsonArray{}},
                {QStringLiteral("planReport"), QString()},
                {QStringLiteral("diagnostics"), diags},
            });
    };

    try {
        std::unique_ptr<MetadataCatalog> catalog;
        if (hasCatalog)
            catalog = std::make_unique<MetadataCatalog>(snapshot);

        sql::compiler::LanguageOptions langOpts;
        langOpts.extension = frontend->extension;
        if (kind == DatabaseKind::SQLite)
            configureSqliteCompiler(langOpts);
        langOpts.setServerVersions(versions);
        langOpts.limits.sourceBytes = kMaxOptimizeSqlBytes;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
        langOpts.shouldStop = [deadline, &cancel] {
            return (cancel && cancel->load()) || std::chrono::steady_clock::now() >= deadline;
        };

        sql::compiler::NameResolutionContext names;
        names.database = (hasCatalog && !snapshot->database.isEmpty())
            ? snapshot->database.toStdString()
            : lookupDb.toStdString();
        names.schema = (!schema.isEmpty() ? schema : (hasCatalog ? snapshot->schema : QString())).toStdString();
        names.dialect = frontend->dialect;
        names.sqlServerScalarsComplete = (frontend->dialect == sql::compiler::Dialect::SQLServer);

        auto compiled = sql::compiler::compile(
            frontend->dialect,
            sqlBytes.toStdString(),
            langOpts,
            catalog.get(),
            std::move(names));
        if (!compiled || !compiled->ok()) {
            return makeFailedOptResult(compiled
                ? workerMapCompilerDiagnosticsJson(lineIndex, compiled->diagnostics)
                : QJsonArray{});
        }

        sql::optimizer::PlannerOptions plannerOpts;
        plannerOpts.maxTimeMs = 1000;
        plannerOpts.shouldStop = langOpts.shouldStop;

        const sql::optimizer::OptimizationResult opt =
            sql::optimizer::optimize(compiled->model, nullptr, plannerOpts);

        const double baselineCost =
            opt.baseline.root < opt.baseline.nodes.size()
                ? opt.baseline.nodes[opt.baseline.root].total.score(opt.weights)
                : 0.0;
        const double bestCost =
            opt.best.root < opt.best.nodes.size()
                ? opt.best.nodes[opt.best.root].total.score(opt.weights)
                : 0.0;

        QJsonArray rulesAppliedJson;
        QSet<QString> seenRules;
        for (const auto &ruleEvent : opt.rules) {
            const QString label = QString::fromStdString(ruleEvent.rule).trimmed();
            if (!label.isEmpty() && !seenRules.contains(label)) {
                seenRules.insert(label);
                rulesAppliedJson.append(label);
            }
        }

        QJsonArray adviceJson;
        for (const auto &adv : opt.advice) {
            const auto [advLine, advCol] = lineIndex.lineAndColumn(adv.origin.begin);
            Q_UNUSED(advCol);
            adviceJson.append(QJsonObject{
                {QStringLiteral("title"), QString::fromStdString(adv.title)},
                {QStringLiteral("detail"), QString::fromStdString(adv.detail)},
                {QStringLiteral("line"), advLine},
            });
        }

        QString planReport;
        if (opt.ok()) {
            try {
                planReport = QString::fromStdString(sql::optimizer::dumpOptimization(opt, 65536));
            } catch (const std::exception &) {
                planReport = QString();
            }
        }

        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("ok"), opt.ok()},
                {QStringLiteral("elapsedMs"), opt.elapsedMs},
                {QStringLiteral("baselineCost"), baselineCost},
                {QStringLiteral("bestCost"), bestCost},
                {QStringLiteral("rulesApplied"), rulesAppliedJson},
                {QStringLiteral("advice"), adviceJson},
                {QStringLiteral("planReport"), planReport},
                {QStringLiteral("diagnostics"), workerMapCompilerDiagnosticsJson(lineIndex, opt.diagnostics)},
            });
    } catch (const std::exception &ex) {
        return makeFailedOptResult(QJsonArray{QJsonObject{
            {QStringLiteral("severity"), QStringLiteral("error")},
            {QStringLiteral("line"), 1},
            {QStringLiteral("column"), 1},
            {QStringLiteral("endLine"), 1},
            {QStringLiteral("endColumn"), 1},
            {QStringLiteral("message"), QString::fromUtf8(ex.what())},
            {QStringLiteral("code"), QStringLiteral("internal_error")},
        }});
    }
}


QJsonObject handleWorkerConvertSql(const QJsonValue &id,
                                   const QJsonObject &params,
                                   const Cancellation &cancel,
                                   const WorkerSqlRpcDeps &deps) {
    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (deps.parseProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    QString sourceDriverStr = params.value(QStringLiteral("sourceDriver")).toString().trimmed();
    if (sourceDriverStr.isEmpty())
        sourceDriverStr = params.value(QStringLiteral("driver")).toString().trimmed();
    DatabaseKind srcKind = deps.parseDriver(sourceDriverStr);
    if (srcKind == DatabaseKind::Unknown && hasParsedProfile) {
        srcKind = profile.driver;
        if (sourceDriverStr.isEmpty())
            sourceDriverStr = databaseKindKey(srcKind);
    }

    const QString targetDriverStr = params.value(QStringLiteral("targetDriver")).toString().trimmed();
    const DatabaseKind tgtKind = deps.parseDriver(targetDriverStr);

    if (srcKind == DatabaseKind::Unknown) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing sourceDriver"));
    }
    if (tgtKind == DatabaseKind::Unknown) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing targetDriver"));
    }
    if (!params.value(QStringLiteral("sql")).isString()) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }
    if (sourceDriverStr.isEmpty())
        sourceDriverStr = databaseKindKey(srcKind);

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = srcKind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxConvertSqlBytes = 1024 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxConvertSqlBytes) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 1 MiB conversion limit"));
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = deps.lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = deps.ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    const bool hasCatalog = snapshot && snapshot->usable();

    auto versions = compilerServerVersions(profile);
    if (hasCatalog && snapshot->driver == srcKind)
        versions = compilerVersionsWithMetadata(versions, srcKind, lookupDb, snapshot);

    const auto srcProfile = compilerProfileFor(srcKind, versions);
    const auto tgtProfile = compilerProfileFor(tgtKind);
    if (!srcProfile || !tgtProfile) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported compiler dialect for conversion"));
    }

    const Utf8LineIndex lineIndex(sqlBytes);
    try {
        sql::compiler::ConversionOptions opts;
        opts.language.extension = srcProfile->extension;
        if (srcKind == DatabaseKind::SQLite)
            configureSqliteCompiler(opts.language);
        opts.language.setServerVersions(versions);
        opts.language.limits.sourceBytes = kMaxConvertSqlBytes;

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        opts.language.shouldStop = [deadline, &cancel] {
            return (cancel && cancel->load()) || std::chrono::steady_clock::now() >= deadline;
        };

        opts.targetLanguage.emplace();
        opts.targetLanguage->extension = tgtProfile->extension;
        if (tgtKind == DatabaseKind::SQLite)
            configureSqliteCompiler(*opts.targetLanguage);
        opts.targetLanguage->limits.sourceBytes = opts.generation.maxBytes;
        opts.generation.shouldStop = opts.language.shouldStop;

        std::unique_ptr<MetadataCatalog> catalog;
        if (hasCatalog &&
            compilerDialectFor(snapshot->driver) == srcProfile->dialect &&
            compilerExtensionFor(snapshot->driver) == srcProfile->extension) {
            catalog = std::make_unique<MetadataCatalog>(snapshot);
            opts.catalog = catalog.get();
        }

        opts.names.dialect = srcProfile->dialect;
        opts.names.database = (hasCatalog && !snapshot->database.isEmpty())
            ? snapshot->database.toStdString()
            : lookupDb.toStdString();
        opts.names.schema = (!schema.isEmpty() ? schema : (hasCatalog ? snapshot->schema : QString())).toStdString();
        opts.names.sqlServerScalarsComplete = (srcProfile->dialect == sql::compiler::Dialect::SQLServer);
        opts.maxModelBytes = 0;

        const sql::compiler::ConversionResult conv = sql::compiler::convertSql(
            srcProfile->dialect,
            tgtProfile->dialect,
            sqlBytes.toStdString(),
            opts);

        QJsonArray notesJson;
        for (const auto &n : conv.notes)
            notesJson.append(QString::fromStdString(n));

        QJsonArray changesJson;
        for (const auto &c : conv.changes) {
            changesJson.append(QJsonObject{
                {QStringLiteral("statement"), static_cast<int>(c.statement)},
                {QStringLiteral("before"), QString::fromStdString(c.before)},
                {QStringLiteral("after"), QString::fromStdString(c.after)},
            });
        }

        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("ok"), conv.ok()},
                {QStringLiteral("targetValidated"), conv.targetValidated},
                {QStringLiteral("sourceDialect"), sourceDriverStr},
                {QStringLiteral("targetDialect"), targetDriverStr},
                {QStringLiteral("convertedSql"), QString::fromStdString(conv.sql)},
                {QStringLiteral("notes"), notesJson},
                {QStringLiteral("changes"), changesJson},
                {QStringLiteral("diagnostics"), workerMapCompilerDiagnosticsJson(lineIndex, conv.diagnostics)},
            });
    } catch (const std::exception &ex) {
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("targetValidated"), false},
                {QStringLiteral("sourceDialect"), sourceDriverStr},
                {QStringLiteral("targetDialect"), targetDriverStr},
                {QStringLiteral("convertedSql"), QString()},
                {QStringLiteral("notes"), QJsonArray{}},
                {QStringLiteral("changes"), QJsonArray{}},
                {QStringLiteral("diagnostics"), QJsonArray{QJsonObject{
                    {QStringLiteral("severity"), QStringLiteral("error")},
                    {QStringLiteral("line"), 1},
                    {QStringLiteral("column"), 1},
                    {QStringLiteral("endLine"), 1},
                    {QStringLiteral("endColumn"), 1},
                    {QStringLiteral("message"), QString::fromUtf8(ex.what())},
                    {QStringLiteral("code"), QStringLiteral("internal_error")},
                }}},
            });
    }
}


} // namespace quesail
