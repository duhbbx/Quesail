#include "quesail/automation_pipeline.hpp"
#include "quesail/i18n.hpp"

#include "quesail/catalog.hpp"
#include "quesail/compare_hooks.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <stdexcept>
#include <tuple>

namespace quesail {
bool postAutomationWebhook(const QString &webhookUrl,
                           const QJsonObject &payload,
                           QString &summaryOut,
                           QString &errorOut);
namespace {

constexpr qint64 kMaxPipelineFileBytes = 8 * 1024 * 1024;
constexpr qint64 kMaxSqlFileBytes = 4 * 1024 * 1024;
constexpr int kMaxExportRows = 50000;
constexpr qint64 kMaxExportBytes = 32 * 1024 * 1024;
constexpr int kMaxExportCellBytes = 64 * 1024;

QString effectiveSchema(const ConnectionProfile &profile, const QString &schema) {
    const QString trimmed = schema.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    if (isMySqlFamily(profile.driver))
        return profile.database;
    if (profile.driver == DatabaseKind::SQLite || usesRemoteSqliteDialect(profile.driver))
        return QStringLiteral("main");
    return {};
}

ConnectionProfile scopedProfileWithDatabase(const ConnectionProfile &profile,
                                            const QString &database,
                                            const QString &schema) {
    ConnectionProfile scoped = profile;
    const QString dbTrimmed = database.trimmed();
    const QString schemaTrimmed = schema.trimmed();
    if (!dbTrimmed.isEmpty())
        scoped.database = dbTrimmed;
    else if (isMySqlFamily(scoped.driver) && !schemaTrimmed.isEmpty())
        scoped.database = schemaTrimmed;
    scoped.advanced.initialSql.clear();
    return scoped;
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QString loadSqlScriptText(const QString &sqlOrPath, QString &errorOut) {
    const QString trimmed = sqlOrPath.trimmed();
    if (trimmed.isEmpty()) {
        errorOut = QStringLiteral("SQL 脚本内容为空");
        return {};
    }

    if (!trimmed.contains(QLatin1Char('\n')) &&
        trimmed.endsWith(QLatin1String(".sql"), Qt::CaseInsensitive) &&
        QFileInfo::exists(trimmed) && QFileInfo(trimmed).isFile()) {
        QFile file(trimmed);
        if (!file.open(QIODevice::ReadOnly)) {
            errorOut = quesail::trText(QStringLiteral("无法打开 SQL 文件 %1：%2")).arg(trimmed, file.errorString());
            return {};
        }
        if (file.size() > kMaxSqlFileBytes) {
            errorOut = quesail::trText(QStringLiteral("SQL 文件超过 4 MB 上限：%1")).arg(trimmed);
            return {};
        }
        const QByteArray bytes = file.readAll();
        return QString::fromUtf8(bytes);
    }
    return sqlOrPath;
}

QString escapeMarkdownCell(QString text) {
    text.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return text.trimmed();
}

struct StepOutcome {
    bool success = false;
    bool cancelled = false;
    QString summary;
    QString error;
};

StepOutcome executeSingleAttempt(const AutomationStep &step,
                                 const ProfileResolver &resolver,
                                 const Cancellation &cancel) {
    StepOutcome out;
    if (isCancelled(cancel)) {
        out.cancelled = true;
        out.error = QStringLiteral("流水线执行已取消");
        return out;
    }

    if (!resolver) {
        out.error = QStringLiteral("未提供连接解析器");
        return out;
    }

    auto resolveProfile = [&](const QString &id, const QString &role, ConnectionProfile &profileOut) -> bool {
        if (id.trimmed().isEmpty()) {
            out.error = quesail::trText(QStringLiteral("%1连接 ID 不能为空")).arg(role);
            return false;
        }
        if (!resolver(id, profileOut)) {
            out.error = quesail::trText(QStringLiteral("无法解析%1连接：%2")).arg(role, id);
            return false;
        }
        return true;
    };

    switch (step.kind) {
    case AutomationStepKind::RunSqlScript: {
        ConnectionProfile src;
        if (!resolveProfile(step.connectionId, QStringLiteral("源"), src))
            return out;

        QString loadErr;
        const QString sqlText = loadSqlScriptText(step.sqlOrPath, loadErr);
        if (!loadErr.isEmpty()) {
            out.error = loadErr;
            return out;
        }

        const QByteArray utf8 = sqlText.toUtf8();
        const sql::Dialect dialect = connectionScriptDialect(src);
        const std::string_view sourceView(utf8.constData(), static_cast<std::size_t>(utf8.size()));
        const auto spans = sql::splitStatements(sourceView, dialect);
        if (spans.empty()) {
            out.error = QStringLiteral("未解析到可执行的 SQL 语句");
            return out;
        }

        const ConnectionProfile scoped = scopedProfileWithDatabase(src, step.sourceDatabase, step.sourceSchema);
        auto db = connectDatabase(scoped);
        const QString schemaTrimmed = step.sourceSchema.trimmed();
        if (!schemaTrimmed.isEmpty() && !isMySqlFamily(scoped.driver) &&
            scoped.driver != DatabaseKind::SQLite && !usesRemoteSqliteDialect(scoped.driver)) {
            try {
                db->setQuerySchema(schemaTrimmed, cancel);
            } catch (const std::exception &) {
                // Drivers without session schema switching rely on qualified SQL.
            }
        }

        int executed = 0;
        qint64 totalAffected = 0;
        for (const auto &span : spans) {
            if (isCancelled(cancel)) {
                out.cancelled = true;
                out.error = QStringLiteral("SQL 脚本执行已取消");
                return out;
            }
            const auto stmtView = sql::statementSource(sourceView, span, dialect);
            const QString stmt = QString::fromUtf8(stmtView.data(), static_cast<int>(stmtView.size())).trimmed();
            if (stmt.isEmpty())
                continue;

            const QueryResult res = db->execute(stmt, QueryLimits{}, cancel);
            if (res.cancelled || isCancelled(cancel)) {
                out.cancelled = true;
                out.error = QStringLiteral("SQL 脚本执行已取消");
                return out;
            }
            if (!res.error.isEmpty()) {
                out.error = res.error;
                return out;
            }
            ++executed;
            if (res.affectedRows > 0)
                totalAffected += res.affectedRows;
        }

        out.success = true;
        out.summary = quesail::trText(QStringLiteral("已执行 %1 条语句（影响 %2 行）")).arg(executed).arg(totalAffected);
        return out;
    }

    case AutomationStepKind::SchemaCompareCheck: {
        ConnectionProfile src;
        ConnectionProfile dst;
        if (!resolveProfile(step.connectionId, QStringLiteral("源"), src))
            return out;
        if (!resolveProfile(step.targetConnectionId, QStringLiteral("目标"), dst))
            return out;

        const ConnectionProfile scopedSrc = scopedProfileWithDatabase(src, step.sourceDatabase, step.sourceSchema);
        const ConnectionProfile scopedDst = scopedProfileWithDatabase(dst, step.targetDatabase, step.targetSchema);
        const QString srcSchema = effectiveSchema(scopedSrc, step.sourceSchema);
        const QString dstSchema = effectiveSchema(scopedDst, step.targetSchema);
        const auto hooks = compareRuntimeHooks();
        if (!hooks.compareSchemas) {
            out.error = trText(QStringLiteral("比对模块未初始化。"));
            return out;
        }
        const SchemaCompareResult cmp = hooks.compareSchemas(scopedSrc, srcSchema, scopedDst, dstSchema, {}, cancel);
        if (cmp.cancelled || isCancelled(cancel)) {
            out.cancelled = true;
            out.error = QStringLiteral("结构比对已取消");
            return out;
        }

        const int driftCount = cmp.onlyInSourceCount + cmp.onlyInTargetCount + cmp.modifiedCount;
        const QString detail = quesail::trText(QStringLiteral("一致 %1，仅源端 %2，仅目标 %3，有差异 %4"))
                                   .arg(cmp.identicalCount)
                                   .arg(cmp.onlyInSourceCount)
                                   .arg(cmp.onlyInTargetCount)
                                   .arg(cmp.modifiedCount);
        out.summary = detail;
        if (step.failOnDrift && driftCount > 0) {
            out.error = quesail::trText(QStringLiteral("检测到 %1 项结构漂移（%2）")).arg(driftCount).arg(detail);
            return out;
        }
        out.success = true;
        return out;
    }

    case AutomationStepKind::DataCompareCheck: {
        ConnectionProfile src;
        ConnectionProfile dst;
        if (!resolveProfile(step.connectionId, QStringLiteral("源"), src))
            return out;
        if (!resolveProfile(step.targetConnectionId, QStringLiteral("目标"), dst))
            return out;

        const QString table = step.tableName.trimmed();
        if (table.isEmpty()) {
            out.error = QStringLiteral("数据比对步骤必须指定表名");
            return out;
        }

        const ConnectionProfile scopedSrc = scopedProfileWithDatabase(src, step.sourceDatabase, step.sourceSchema);
        const ConnectionProfile scopedDst = scopedProfileWithDatabase(dst, step.targetDatabase, step.targetSchema);

        CatalogNode srcNode;
        srcNode.kind = QStringLiteral("table");
        srcNode.database = scopedSrc.database;
        srcNode.schema = effectiveSchema(scopedSrc, step.sourceSchema);
        srcNode.object = table;
        srcNode.name = table;

        CatalogNode dstNode;
        dstNode.kind = QStringLiteral("table");
        dstNode.database = scopedDst.database;
        dstNode.schema = effectiveSchema(scopedDst, step.targetSchema);
        dstNode.object = table;
        dstNode.name = table;

        const auto hooks = compareRuntimeHooks();
        if (!hooks.compareTableData) {
            out.error = trText(QStringLiteral("比对模块未初始化。"));
            return out;
        }
        const DataCompareResult cmp = hooks.compareTableData(scopedSrc, srcNode, scopedDst, dstNode, {}, cancel);
        if (cmp.cancelled || isCancelled(cancel)) {
            out.cancelled = true;
            out.error = QStringLiteral("数据比对已取消");
            return out;
        }

        const int driftCount = cmp.onlyInSourceCount + cmp.onlyInTargetCount + cmp.differentCount;
        const QString detail = quesail::trText(QStringLiteral("表 %1：一致 %2，仅源端 %3，仅目标 %4，差异 %5"))
                                   .arg(table)
                                   .arg(cmp.identicalCount)
                                   .arg(cmp.onlyInSourceCount)
                                   .arg(cmp.onlyInTargetCount)
                                   .arg(cmp.differentCount);
        out.summary = detail;
        if (step.failOnDrift && driftCount > 0) {
            out.error = quesail::trText(QStringLiteral("检测到 %1 行数据漂移（%2）")).arg(driftCount).arg(detail);
            return out;
        }
        out.success = true;
        return out;
    }

    case AutomationStepKind::DataTransfer: {
        ConnectionProfile src;
        ConnectionProfile dst;
        if (!resolveProfile(step.connectionId, QStringLiteral("源"), src))
            return out;
        if (!resolveProfile(step.targetConnectionId, QStringLiteral("目标"), dst))
            return out;
        if (dst.readOnly) {
            out.error = QStringLiteral("目标连接处于只读模式，无法执行数据迁移");
            return out;
        }

        QStringList filter;
        const QString tableRaw = step.tableName.trimmed();
        if (!tableRaw.isEmpty()) {
            const QStringList parts = tableRaw.split(QLatin1Char(','), Qt::SkipEmptyParts);
            for (const QString &part : parts) {
                const QString trimmed = part.trimmed();
                if (!trimmed.isEmpty())
                    filter.append(trimmed);
            }
        }

        const ConnectionProfile scopedSrc = scopedProfileWithDatabase(src, step.sourceDatabase, step.sourceSchema);
        const ConnectionProfile scopedDst = scopedProfileWithDatabase(dst, step.targetDatabase, step.targetSchema);
        const DataTransferPlan plan = planDataTransfer(
            scopedSrc,
            step.sourceSchema,
            scopedDst,
            step.targetSchema,
            filter,
            DataTransferMode::SchemaAndData,
            DataTransferConflict::DropAndRecreate,
            cancel);
        if (plan.cancelled || isCancelled(cancel)) {
            out.cancelled = true;
            out.error = QStringLiteral("迁移计划已取消");
            return out;
        }

        const DataTransferReport transfer = runDataTransfer(scopedSrc, scopedDst, plan, 500, cancel);
        if (transfer.cancelled || isCancelled(cancel)) {
            out.cancelled = true;
            out.error = QStringLiteral("数据迁移已取消");
            return out;
        }
        if (!transfer.error.isEmpty()) {
            out.error = transfer.error;
            return out;
        }

        out.success = true;
        out.summary = quesail::trText(QStringLiteral("已迁移 %1 张表，共 %2 行"))
                          .arg(transfer.tables.size())
                          .arg(transfer.totalTransferredRows);
        return out;
    }

    case AutomationStepKind::ExportQueryResult: {
        ConnectionProfile src;
        if (!resolveProfile(step.connectionId, QStringLiteral("源"), src))
            return out;

        const QString outPath = step.exportPath.trimmed();
        if (outPath.isEmpty()) {
            out.error = QStringLiteral("导出步骤未指定输出文件路径");
            return out;
        }

        QString sql = step.sqlOrPath.trimmed();
        if (sql.isEmpty()) {
            const QString table = step.tableName.trimmed();
            if (table.isEmpty()) {
                out.error = QStringLiteral("导出步骤未指定 SQL 查询或表名");
                return out;
            }
            const QString schema = step.sourceSchema.trimmed();
            const QString qualified = schema.isEmpty()
                                          ? quoteIdentifier(table, src.driver)
                                          : quoteIdentifier(schema, src.driver) + QLatin1Char('.') +
                                                quoteIdentifier(table, src.driver);
            sql = QStringLiteral("SELECT * FROM ") + qualified;
        }

        const ConnectionProfile scoped = scopedProfileWithDatabase(src, step.sourceDatabase, step.sourceSchema);
        auto db = connectDatabase(scoped);
        const QueryLimits limits{kMaxExportRows, kMaxExportBytes, kMaxExportCellBytes, false};
        const QueryResult qr = db->execute(sql, limits, cancel);
        if (qr.cancelled || isCancelled(cancel)) {
            out.cancelled = true;
            out.error = QStringLiteral("导出查询已取消");
            return out;
        }
        if (!qr.error.isEmpty()) {
            out.error = qr.error;
            return out;
        }

        const TaskContext ctx{cancel ? cancel : cancellation(), {}};
        const TaskResult expRes = exportResultFile(
            outPath, qr, step.exportFormat, scoped.driver, step.tableName.trimmed(), ctx, step.sourceSchema.trimmed());
        if (expRes.cancelled || isCancelled(cancel)) {
            out.cancelled = true;
            out.error = QStringLiteral("结果导出已取消");
            return out;
        }
        if (!expRes.error.isEmpty()) {
            out.error = expRes.error;
            return out;
        }

        out.success = true;
        out.summary = quesail::trText(QStringLiteral("已导出 %1 行到 %2")).arg(qr.rows.size()).arg(outPath);
        return out;
    }

    case AutomationStepKind::WebhookNotify: {
        QJsonObject payload;
        payload.insert(QStringLiteral("stepId"), step.id);
        payload.insert(QStringLiteral("stepName"), step.name);
        payload.insert(QStringLiteral("message"), step.sqlOrPath.trimmed());
        if (postAutomationWebhook(step.webhookUrl, payload, out.summary, out.error))
            out.success = true;
        return out;
    }
    }

    out.error = QStringLiteral("未知的自动化步骤类型");
    return out;
}

} // namespace

bool AutomationStep::operator==(const AutomationStep &other) const {
    return std::tie(id, name, kind, connectionId, targetConnectionId, sourceDatabase, targetDatabase,
                    sourceSchema, targetSchema, tableName, sqlOrPath, exportPath, exportFormat, failOnDrift,
                    maxRetries, enabled, runCondition, dependsOnStepId, retryDelayMs, webhookUrl) ==
           std::tie(other.id, other.name, other.kind, other.connectionId, other.targetConnectionId,
                    other.sourceDatabase, other.targetDatabase, other.sourceSchema, other.targetSchema,
                    other.tableName, other.sqlOrPath, other.exportPath, other.exportFormat, other.failOnDrift,
                    other.maxRetries, other.enabled, other.runCondition, other.dependsOnStepId,
                    other.retryDelayMs, other.webhookUrl);
}

bool AutomationPipeline::operator==(const AutomationPipeline &other) const {
    return std::tie(id, name, stopOnError, steps, variables, scheduleCron) ==
           std::tie(other.id, other.name, other.stopOnError, other.steps, other.variables, other.scheduleCron);
}

struct AutomationStepKindMeta {
    AutomationStepKind kind;
    const char *key;
    const char *label;
};

constexpr AutomationStepKindMeta kAutomationStepKindMeta[] = {
    {AutomationStepKind::RunSqlScript, "runSqlScript", "执行 SQL 脚本"},
    {AutomationStepKind::SchemaCompareCheck, "schemaCompareCheck", "结构比对检查"},
    {AutomationStepKind::DataCompareCheck, "dataCompareCheck", "数据比对检查"},
    {AutomationStepKind::DataTransfer, "dataTransfer", "跨库数据迁移"},
    {AutomationStepKind::ExportQueryResult, "exportQueryResult", "导出查询结果"},
    {AutomationStepKind::WebhookNotify, "webhookNotify", "Webhook 通知"},
};

const AutomationStepKindMeta &findAutomationStepKindMeta(AutomationStepKind kind) {
    for (int i = 0; i < int(sizeof(kAutomationStepKindMeta) / sizeof(kAutomationStepKindMeta[0])); ++i) {
        if (kAutomationStepKindMeta[i].kind == kind)
            return kAutomationStepKindMeta[i];
    }
    return kAutomationStepKindMeta[0];
}

QString automationStepKindKey(AutomationStepKind kind) {
    return QString::fromLatin1(findAutomationStepKindMeta(kind).key);
}

AutomationStepKind automationStepKindFromKey(const QString &key) {
    const QString trimmed = key.trimmed();
    for (int i = 0; i < int(sizeof(kAutomationStepKindMeta) / sizeof(kAutomationStepKindMeta[0])); ++i) {
        if (trimmed == QLatin1String(kAutomationStepKindMeta[i].key))
            return kAutomationStepKindMeta[i].kind;
    }
    return AutomationStepKind::RunSqlScript;
}

QString automationStepKindLabel(AutomationStepKind kind) {
    return QString::fromUtf8(findAutomationStepKindMeta(kind).label);
}

QString resultExportFormatKey(ResultExportFormat format) {
    switch (format) {
    case ResultExportFormat::Csv:
        return QStringLiteral("csv");
    case ResultExportFormat::Json:
        return QStringLiteral("json");
    case ResultExportFormat::Sql:
        return QStringLiteral("sql");
    case ResultExportFormat::Xlsx:
        return QStringLiteral("xlsx");
    case ResultExportFormat::Markdown:
        return QStringLiteral("markdown");
    case ResultExportFormat::Html:
        return QStringLiteral("html");
    case ResultExportFormat::Ndjson:
        return QStringLiteral("ndjson");
    }
    return QStringLiteral("csv");
}

ResultExportFormat resultExportFormatFromKey(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower == QLatin1String("json"))
        return ResultExportFormat::Json;
    if (lower == QLatin1String("sql"))
        return ResultExportFormat::Sql;
    if (lower == QLatin1String("xlsx"))
        return ResultExportFormat::Xlsx;
    if (lower == QLatin1String("markdown") || lower == QLatin1String("md"))
        return ResultExportFormat::Markdown;
    if (lower == QLatin1String("html"))
        return ResultExportFormat::Html;
    if (lower == QLatin1String("ndjson"))
        return ResultExportFormat::Ndjson;
    return ResultExportFormat::Csv;
}

QJsonObject serializeAutomationPipeline(const AutomationPipeline &pipeline) {
    QJsonArray stepsArr;
    for (const AutomationStep &step : pipeline.steps) {
        QJsonObject sObj;
        sObj.insert(QStringLiteral("id"), step.id);
        sObj.insert(QStringLiteral("name"), step.name);
        sObj.insert(QStringLiteral("kind"), automationStepKindKey(step.kind));
        sObj.insert(QStringLiteral("connectionId"), step.connectionId);
        sObj.insert(QStringLiteral("targetConnectionId"), step.targetConnectionId);
        if (!step.sourceDatabase.trimmed().isEmpty())
            sObj.insert(QStringLiteral("sourceDatabase"), step.sourceDatabase);
        if (!step.targetDatabase.trimmed().isEmpty())
            sObj.insert(QStringLiteral("targetDatabase"), step.targetDatabase);
        sObj.insert(QStringLiteral("sourceSchema"), step.sourceSchema);
        sObj.insert(QStringLiteral("targetSchema"), step.targetSchema);
        sObj.insert(QStringLiteral("tableName"), step.tableName);
        sObj.insert(QStringLiteral("sqlOrPath"), step.sqlOrPath);
        sObj.insert(QStringLiteral("exportPath"), step.exportPath);
        sObj.insert(QStringLiteral("exportFormat"), resultExportFormatKey(step.exportFormat));
        sObj.insert(QStringLiteral("failOnDrift"), step.failOnDrift);
        sObj.insert(QStringLiteral("maxRetries"), qMax(0, step.maxRetries));
        sObj.insert(QStringLiteral("enabled"), step.enabled);
        sObj.insert(QStringLiteral("runCondition"), automationStepConditionKey(step.runCondition));
        if (!step.dependsOnStepId.trimmed().isEmpty())
            sObj.insert(QStringLiteral("dependsOnStepId"), step.dependsOnStepId.trimmed());
        if (step.retryDelayMs != 1000)
            sObj.insert(QStringLiteral("retryDelayMs"), qMax(0, step.retryDelayMs));
        if (!step.webhookUrl.trimmed().isEmpty())
            sObj.insert(QStringLiteral("webhookUrl"), step.webhookUrl.trimmed());
        stepsArr.append(sObj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("formatVersion"), 1);
    root.insert(QStringLiteral("id"), pipeline.id);
    root.insert(QStringLiteral("name"), pipeline.name);
    root.insert(QStringLiteral("stopOnError"), pipeline.stopOnError);
    if (!pipeline.scheduleCron.trimmed().isEmpty())
        root.insert(QStringLiteral("scheduleCron"), pipeline.scheduleCron.trimmed());
    if (!pipeline.variables.isEmpty()) {
        QJsonObject varsObj;
        for (auto it = pipeline.variables.constBegin(); it != pipeline.variables.constEnd(); ++it)
            varsObj.insert(it.key(), it.value());
        root.insert(QStringLiteral("variables"), varsObj);
    }
    root.insert(QStringLiteral("steps"), stepsArr);
    return root;
}

AutomationPipeline parseAutomationPipeline(const QJsonObject &obj) {
    AutomationPipeline pipeline;
    pipeline.id = obj.value(QStringLiteral("id")).toString();
    pipeline.name = obj.value(QStringLiteral("name")).toString();
    pipeline.stopOnError = obj.value(QStringLiteral("stopOnError")).toBool(true);
    pipeline.scheduleCron = obj.value(QStringLiteral("scheduleCron")).toString();
    const QJsonObject varsObj = obj.value(QStringLiteral("variables")).toObject();
    for (auto it = varsObj.constBegin(); it != varsObj.constEnd(); ++it)
        pipeline.variables.insert(it.key(), it.value().toString());

    const QJsonArray stepsArr = obj.value(QStringLiteral("steps")).toArray();
    pipeline.steps.reserve(stepsArr.size());
    for (const QJsonValue &val : stepsArr) {
        if (!val.isObject())
            continue;
        const QJsonObject sObj = val.toObject();
        AutomationStep step;
        step.id = sObj.value(QStringLiteral("id")).toString();
        step.name = sObj.value(QStringLiteral("name")).toString();
        step.kind = automationStepKindFromKey(sObj.value(QStringLiteral("kind")).toString());
        step.connectionId = sObj.value(QStringLiteral("connectionId")).toString();
        step.targetConnectionId = sObj.value(QStringLiteral("targetConnectionId")).toString();
        step.sourceDatabase = sObj.value(QStringLiteral("sourceDatabase")).toString();
        step.targetDatabase = sObj.value(QStringLiteral("targetDatabase")).toString();
        step.sourceSchema = sObj.value(QStringLiteral("sourceSchema")).toString();
        step.targetSchema = sObj.value(QStringLiteral("targetSchema")).toString();
        step.tableName = sObj.value(QStringLiteral("tableName")).toString();
        step.sqlOrPath = sObj.value(QStringLiteral("sqlOrPath")).toString();
        step.exportPath = sObj.value(QStringLiteral("exportPath")).toString();
        step.exportFormat = resultExportFormatFromKey(sObj.value(QStringLiteral("exportFormat")).toString());
        step.failOnDrift = sObj.value(QStringLiteral("failOnDrift")).toBool(false);
        step.maxRetries = qMax(0, sObj.value(QStringLiteral("maxRetries")).toInt(0));
        step.enabled = sObj.value(QStringLiteral("enabled")).toBool(true);
        step.runCondition = automationStepConditionFromKey(sObj.value(QStringLiteral("runCondition")).toString());
        step.dependsOnStepId = sObj.value(QStringLiteral("dependsOnStepId")).toString();
        step.retryDelayMs = qMax(0, sObj.value(QStringLiteral("retryDelayMs")).toInt(1000));
        step.webhookUrl = sObj.value(QStringLiteral("webhookUrl")).toString();
        pipeline.steps.append(std::move(step));
    }
    return pipeline;
}

bool loadAutomationPipelineFile(const QString &path, AutomationPipeline &out, QString *error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法读取流水线文件：%1")).arg(file.errorString());
        return false;
    }
    if (file.size() > kMaxPipelineFileBytes) {
        if (error)
            *error = QStringLiteral("流水线文件超过 8 MB 大小限制");
        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = quesail::trText(QStringLiteral("流水线 JSON 解析失败：%1")).arg(parseError.errorString());
        return false;
    }

    out = parseAutomationPipeline(doc.object());
    return true;
}

bool saveAutomationPipelineFile(const QString &path, const AutomationPipeline &pipeline, QString *error) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法写入流水线文件：%1")).arg(file.errorString());
        return false;
    }

    const QJsonDocument doc(serializeAutomationPipeline(pipeline));
    const QByteArray bytes = doc.toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = quesail::trText(QStringLiteral("保存流水线文件失败：%1")).arg(file.errorString());
        return false;
    }
    return true;
}

AutomationRunReport runAutomationPipeline(
    const AutomationPipeline &pipeline,
    const ProfileResolver &resolver,
    const Cancellation &cancel,
    const std::function<void(int, int, const QString &)> &progress) {
    return runAutomationPipelineWithOptions(pipeline, resolver, {}, false, cancel, progress);
}

AutomationRunReport runAutomationPipelineWithOptions(
    const AutomationPipeline &pipeline,
    const ProfileResolver &resolver,
    const QMap<QString, QString> &varOverrides,
    bool dryRun,
    const Cancellation &cancel,
    const std::function<void(int, int, const QString &)> &progress) {
    AutomationRunReport report;
    report.pipelineName = pipeline.name;

    QElapsedTimer totalTimer;
    totalTimer.start();

    if (isCancelled(cancel)) {
        report.cancelled = true;
        report.error = QStringLiteral("流水线执行已取消");
        report.totalElapsedMs = totalTimer.elapsed();
        return report;
    }

    QMap<QString, QString> runtimeVars = pipeline.variables;
    for (auto it = varOverrides.constBegin(); it != varOverrides.constEnd(); ++it)
        runtimeVars.insert(it.key(), it.value());
    QHash<QString, bool> stepSucceededById;

    const int totalSteps = pipeline.steps.size();
    bool allSucceeded = true;
    bool prevFailed = false;

    for (int i = 0; i < totalSteps; ++i) {
        if (isCancelled(cancel)) {
            report.cancelled = true;
            report.error = QStringLiteral("流水线执行已取消");
            break;
        }

        AutomationStep step = pipeline.steps[i];
        step.sqlOrPath = substitutePipelineVariables(step.sqlOrPath, runtimeVars);
        step.exportPath = substitutePipelineVariables(step.exportPath, runtimeVars);
        step.sourceDatabase = substitutePipelineVariables(step.sourceDatabase, runtimeVars);
        step.targetDatabase = substitutePipelineVariables(step.targetDatabase, runtimeVars);
        step.sourceSchema = substitutePipelineVariables(step.sourceSchema, runtimeVars);
        step.targetSchema = substitutePipelineVariables(step.targetSchema, runtimeVars);
        step.tableName = substitutePipelineVariables(step.tableName, runtimeVars);
        step.webhookUrl = substitutePipelineVariables(step.webhookUrl, runtimeVars);

        const QString displayName = step.name.trimmed().isEmpty()
                                        ? automationStepKindLabel(step.kind)
                                        : step.name.trimmed();

        if (progress)
            progress(i, totalSteps, displayName);

        AutomationStepReport stepReport;
        stepReport.stepId = step.id;
        stepReport.stepName = displayName;
        stepReport.kind = step.kind;

        if (!step.enabled) {
            stepReport.success = true;
            stepReport.skipped = true;
            stepReport.attempts = 0;
            stepReport.summary = QStringLiteral("已跳过（步骤未启用）");
            report.stepReports.append(std::move(stepReport));
            if (progress)
                progress(i + 1, totalSteps, displayName);
            continue;
        }

        // Evaluate dependency + runCondition.
        bool upstreamFailed = prevFailed;
        if (!step.dependsOnStepId.trimmed().isEmpty() && stepSucceededById.contains(step.dependsOnStepId.trimmed()))
            upstreamFailed = !stepSucceededById.value(step.dependsOnStepId.trimmed());
        bool conditionMet = true;
        if (step.runCondition == AutomationStepCondition::OnSuccess && upstreamFailed)
            conditionMet = false;
        else if (step.runCondition == AutomationStepCondition::OnFailure && !upstreamFailed)
            conditionMet = false;
        if (!conditionMet) {
            stepReport.success = true;
            stepReport.skipped = true;
            stepReport.summary = quesail::trText(QStringLiteral("已跳过（不满足条件：%1）"))
                                     .arg(automationStepConditionLabel(step.runCondition));
            report.stepReports.append(std::move(stepReport));
            if (progress)
                progress(i + 1, totalSteps, displayName);
            continue;
        }

        if (dryRun) {
            stepReport.success = true;
            stepReport.attempts = 0;
            stepReport.summary = quesail::trText(QStringLiteral("[预演] 将执行 %1")).arg(automationStepKindLabel(step.kind));
            if (!step.id.trimmed().isEmpty()) {
                stepSucceededById.insert(step.id.trimmed(), true);
                runtimeVars.insert(QStringLiteral("step.%1.status").arg(step.id.trimmed()), QStringLiteral("success"));
                runtimeVars.insert(QStringLiteral("step.%1.summary").arg(step.id.trimmed()), stepReport.summary);
            }
            report.stepReports.append(std::move(stepReport));
            if (progress)
                progress(i + 1, totalSteps, displayName);
            continue;
        }

        QElapsedTimer stepTimer;
        stepTimer.start();

        const int maxAttempts = 1 + qMax(0, step.maxRetries);
        for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
            if (isCancelled(cancel)) {
                report.cancelled = true;
                stepReport.success = false;
                stepReport.error = QStringLiteral("流水线执行已取消");
                break;
            }

            stepReport.attempts = attempt;
            StepOutcome attemptOutcome;
            try {
                attemptOutcome = executeSingleAttempt(step, resolver, cancel);
            } catch (const std::exception &e) {
                attemptOutcome.success = false;
                attemptOutcome.error = QString::fromUtf8(e.what());
                attemptOutcome.cancelled = isCancelled(cancel);
            } catch (...) {
                attemptOutcome.success = false;
                attemptOutcome.error = QStringLiteral("执行步骤时发生未知异常");
                attemptOutcome.cancelled = isCancelled(cancel);
            }

            if (attemptOutcome.cancelled || isCancelled(cancel)) {
                report.cancelled = true;
                stepReport.success = false;
                stepReport.summary = attemptOutcome.summary;
                stepReport.error = attemptOutcome.error.isEmpty()
                                       ? QStringLiteral("流水线执行已取消")
                                       : attemptOutcome.error;
                break;
            }

            if (attemptOutcome.success) {
                stepReport.success = true;
                stepReport.summary = attemptOutcome.summary;
                stepReport.error.clear();
                break;
            }

            stepReport.success = false;
            stepReport.summary = attemptOutcome.summary;
            stepReport.error = attemptOutcome.error;
        }

        stepReport.elapsedMs = stepTimer.elapsed();
        if (!step.id.trimmed().isEmpty()) {
            stepSucceededById.insert(step.id.trimmed(), stepReport.success);
            runtimeVars.insert(QStringLiteral("step.%1.status").arg(step.id.trimmed()),
                               stepReport.success ? QStringLiteral("success") : QStringLiteral("failed"));
            runtimeVars.insert(QStringLiteral("step.%1.summary").arg(step.id.trimmed()), stepReport.summary);
        }
        report.stepReports.append(stepReport);

        if (progress)
            progress(i + 1, totalSteps, displayName);

        if (report.cancelled) {
            if (report.error.isEmpty())
                report.error = stepReport.error;
            break;
        }

        if (!stepReport.success) {
            allSucceeded = false;
            prevFailed = true;
            if (report.error.isEmpty())
                report.error = quesail::trText(QStringLiteral("步骤「%1」失败：%2")).arg(displayName, stepReport.error);
            if (pipeline.stopOnError) {
                bool hasFailureHandler = false;
                for (int j = i + 1; j < totalSteps; ++j) {
                    if (pipeline.steps.at(j).enabled &&
                        (pipeline.steps.at(j).runCondition == AutomationStepCondition::OnFailure ||
                         pipeline.steps.at(j).runCondition == AutomationStepCondition::Always)) {
                        hasFailureHandler = true;
                        break;
                    }
                }
                if (!hasFailureHandler)
                    break;
            }
        }
    }

    report.totalElapsedMs = totalTimer.elapsed();
    report.success = !report.cancelled && allSucceeded;
    return report;
}

QString formatAutomationReportMarkdown(const AutomationRunReport &report) {
    QStringList lines;
    const QString title = report.pipelineName.trimmed().isEmpty()
                              ? QStringLiteral("未命名流水线")
                              : report.pipelineName.trimmed();
    lines << quesail::trText(QStringLiteral("# 自动化流水线报告：%1")).arg(title);
    lines << QString();

    const QString statusText = report.cancelled
                                   ? QStringLiteral("已取消")
                                   : (report.success ? QStringLiteral("成功") : QStringLiteral("失败"));
    int okCount = 0;
    int failCount = 0;
    int skipCount = 0;
    for (const auto &s : report.stepReports) {
        if (s.skipped)
            ++skipCount;
        else if (s.success)
            ++okCount;
        else
            ++failCount;
    }

    lines << quesail::trText(QStringLiteral("- **总体状态**：%1")).arg(statusText);
    lines << quesail::trText(QStringLiteral("- **总耗时**：%1 ms")).arg(report.totalElapsedMs);
    lines << quesail::trText(QStringLiteral("- **步骤统计**：共 %1 步（成功 %2，失败 %3，跳过 %4）"))
                 .arg(report.stepReports.size())
                 .arg(okCount)
                 .arg(failCount)
                 .arg(skipCount);
    if (!report.error.isEmpty())
        lines << quesail::trText(QStringLiteral("- **错误摘要**：%1")).arg(escapeMarkdownCell(report.error));

    lines << QString();
    lines << QStringLiteral("| # | 步骤 | 类型 | 状态 | 尝试 | 耗时 (ms) | 摘要 / 错误 |");
    lines << QStringLiteral("| --- | --- | --- | --- | --- | --- | --- |");

    for (int i = 0; i < report.stepReports.size(); ++i) {
        const auto &s = report.stepReports[i];
        const QString stepStatus = s.skipped
                                       ? QStringLiteral("跳过")
                                       : (s.success ? QStringLiteral("成功") : QStringLiteral("失败"));
        QString detail = s.summary;
        if (!s.error.isEmpty()) {
            detail = detail.isEmpty()
                         ? s.error
                         : quesail::trText(QStringLiteral("%1；错误：%2")).arg(detail, s.error);
        }
        lines << QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 |")
                     .arg(i + 1)
                     .arg(escapeMarkdownCell(s.stepName))
                     .arg(escapeMarkdownCell(automationStepKindLabel(s.kind)))
                     .arg(stepStatus)
                     .arg(s.attempts)
                     .arg(s.elapsedMs)
                     .arg(escapeMarkdownCell(detail));
    }

    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

namespace {
void collectSensitiveCredentialKeys(const QJsonValue &val, QStringList &foundKeys) {
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            const QString lower = it.key().trimmed().toLower();
            if (lower == QLatin1String("password") || lower == QLatin1String("passwd") ||
                lower == QLatin1String("secret") || lower == QLatin1String("token") ||
                lower == QLatin1String("apikey") || lower == QLatin1String("api_key") ||
                lower == QLatin1String("accesskey") || lower == QLatin1String("privatekey")) {
                if (!foundKeys.contains(it.key()))
                    foundKeys.append(it.key());
            }
            collectSensitiveCredentialKeys(it.value(), foundKeys);
        }
    } else if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (const QJsonValue &elem : arr)
            collectSensitiveCredentialKeys(elem, foundKeys);
    }
}
} // namespace

QJsonObject exportAutomationPipelinesBundle(const QVector<AutomationPipeline> &pipelines) {
    QJsonArray arr;
    for (const AutomationPipeline &pipeline : pipelines)
        arr.append(serializeAutomationPipeline(pipeline));
    QJsonObject root;
    root.insert(QStringLiteral("formatVersion"), 1);
    root.insert(QStringLiteral("kind"), QStringLiteral("quesail.automation.bundle"));
    root.insert(QStringLiteral("pipelines"), arr);
    return root;
}

QVector<AutomationPipeline> importAutomationPipelinesBundle(const QJsonObject &bundle,
                                                            QStringList *warnings) {
    if (warnings)
        warnings->clear();

    QStringList sensitiveKeys;
    collectSensitiveCredentialKeys(bundle, sensitiveKeys);
    if (warnings && !sensitiveKeys.isEmpty()) {
        warnings->append(quesail::trText(QStringLiteral("已忽略导入 JSON 中的敏感凭证字段：%1"))
                             .arg(sensitiveKeys.join(QStringLiteral(", "))));
    }

    QVector<AutomationPipeline> out;
    auto ingestPipelineObj = [&](const QJsonObject &obj, int idx) {
        AutomationPipeline p = parseAutomationPipeline(obj);
        if (p.id.trimmed().isEmpty())
            p.id = QStringLiteral("pipeline_%1").arg(idx + 1);
        QSet<QString> seenStepIds;
        for (int s = 0; s < p.steps.size(); ++s) {
            AutomationStep &step = p.steps[s];
            if (step.id.trimmed().isEmpty()) {
                step.id = QStringLiteral("step_%1").arg(s + 1);
            } else if (seenStepIds.contains(step.id)) {
                const QString origId = step.id;
                step.id = QStringLiteral("%1_%2").arg(origId).arg(s + 1);
                if (warnings)
                    warnings->append(quesail::trText(QStringLiteral("流水线「%1」存在重复步骤 ID「%2」，已重命名为「%3」"))
                                         .arg(p.name.isEmpty() ? p.id : p.name, origId, step.id));
            }
            seenStepIds.insert(step.id);
            if (step.connectionId.trimmed().isEmpty() && warnings) {
                warnings->append(quesail::trText(QStringLiteral("流水线「%1」的步骤「%2」缺少连接 ID"))
                                     .arg(p.name.isEmpty() ? p.id : p.name,
                                          step.name.isEmpty() ? step.id : step.name));
            }
        }
        out.append(std::move(p));
    };

    if (bundle.value(QStringLiteral("pipelines")).isArray()) {
        const QJsonArray arr = bundle.value(QStringLiteral("pipelines")).toArray();
        out.reserve(arr.size());
        for (int i = 0; i < arr.size(); ++i) {
            if (arr.at(i).isObject())
                ingestPipelineObj(arr.at(i).toObject(), i);
        }
    } else if (bundle.value(QStringLiteral("steps")).isArray()) {
        ingestPipelineObj(bundle, 0);
    }
    return out;
}

} // namespace quesail
