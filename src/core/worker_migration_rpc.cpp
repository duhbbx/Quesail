#include "worker_migration_rpc.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/conversion_matrix.hpp"
#include "quesail/sql/compiler/schema_migration_pipeline.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <chrono>
#include <vector>

namespace quesail {
namespace {

constexpr int kRpcInvalidParams = -32602;
constexpr int kMaxAssessItems = 100;
constexpr int kMaxTotalAssessBytes = 4 * 1024 * 1024;
constexpr int kMaxDiffLinesPerObject = 600;

struct LocalUtf8LineIndex {
    QByteArray bytes;
    std::vector<std::size_t> lineStarts{0};

    explicit LocalUtf8LineIndex(QByteArray utf8) : bytes(std::move(utf8)) {
        const std::size_t n = static_cast<std::size_t>(bytes.size());
        for (std::size_t i = 0; i < n; ++i) {
            if (bytes.at(static_cast<int>(i)) == '\r') {
                if (i + 1 < n && bytes.at(static_cast<int>(i + 1)) == '\n')
                    ++i;
                lineStarts.push_back(i + 1);
            } else if (bytes.at(static_cast<int>(i)) == '\n') {
                lineStarts.push_back(i + 1);
            }
        }
    }

    QPair<int, int> lineAndColumn(std::size_t offset) const {
        const std::size_t n = static_cast<std::size_t>(bytes.size());
        offset = std::min(offset, n);
        const auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), offset);
        const int line = static_cast<int>(it - lineStarts.begin());
        const std::size_t lineStart = lineStarts[static_cast<std::size_t>(line - 1)];
        const int col = 1 + QString::fromUtf8(
            bytes.constData() + lineStart, static_cast<int>(offset - lineStart)).size();
        return {line, col};
    }
};

QString diagSeverityKey(sql::compiler::DiagnosticSeverity sev) {
    switch (sev) {
    case sql::compiler::DiagnosticSeverity::Error:
        return QStringLiteral("error");
    case sql::compiler::DiagnosticSeverity::Warning:
        return QStringLiteral("warning");
    case sql::compiler::DiagnosticSeverity::Info:
        return QStringLiteral("info");
    case sql::compiler::DiagnosticSeverity::Hint:
        return QStringLiteral("hint");
    }
    return QStringLiteral("error");
}

QJsonArray mapCompilerDiags(const LocalUtf8LineIndex &lineIndex,
                            const std::vector<sql::compiler::Diagnostic> &diags) {
    QJsonArray out;
    for (const auto &diag : diags) {
        const auto [sl, sc] = lineIndex.lineAndColumn(diag.range.begin);
        const auto [el, ec] = lineIndex.lineAndColumn(std::max(diag.range.begin, diag.range.end));
        out.append(QJsonObject{
            {QStringLiteral("severity"), diagSeverityKey(diag.severity)},
            {QStringLiteral("line"), sl},
            {QStringLiteral("column"), sc},
            {QStringLiteral("endLine"), el},
            {QStringLiteral("endColumn"), ec},
            {QStringLiteral("message"), QString::fromStdString(diag.message)},
            {QStringLiteral("ruleId"), QString::fromStdString(diag.ruleId)},
        });
    }
    return out;
}

QString fidelityLevelKey(sql::compiler::FidelityLevel level) {
    return QString::fromStdString(sql::compiler::fidelityLevelName(level));
}

QString changeKindKey(sql::compiler::ConversionChangeKind kind) {
    using K = sql::compiler::ConversionChangeKind;
    switch (kind) {
    case K::Qualifier: return QStringLiteral("qualifier");
    case K::Type: return QStringLiteral("type");
    case K::NullOrdering: return QStringLiteral("null_ordering");
    case K::Pagination: return QStringLiteral("pagination");
    case K::TableShorthand: return QStringLiteral("table_shorthand");
    case K::DerivedValues: return QStringLiteral("derived_values");
    case K::CteSyntax: return QStringLiteral("cte_syntax");
    case K::WindowExclusion: return QStringLiteral("window_exclusion");
    case K::SymmetricBounds: return QStringLiteral("symmetric_bounds");
    case K::DateLiteral: return QStringLiteral("date_literal");
    case K::OneRowSource: return QStringLiteral("one_row_source");
    case K::UpdateTarget: return QStringLiteral("update_target");
    case K::DdlCommit: return QStringLiteral("ddl_commit");
    case K::RoutineBody: return QStringLiteral("routine_body");
    case K::AggregateFilter: return QStringLiteral("aggregate_filter");
    case K::GroupingQuantifier: return QStringLiteral("grouping_quantifier");
    case K::WindowNullTreatment: return QStringLiteral("window_null_treatment");
    case K::WindowValuePosition: return QStringLiteral("window_value_position");
    case K::WindowDeclaration: return QStringLiteral("window_declaration");
    case K::CopyOption: return QStringLiteral("copy_option");
    case K::NullSafeComparison: return QStringLiteral("null_safe_comparison");
    case K::GroupingAlias: return QStringLiteral("grouping_alias");
    case K::GroupingPosition: return QStringLiteral("grouping_position");
    case K::GroupingAll: return QStringLiteral("grouping_all");
    case K::SequenceCache: return QStringLiteral("sequence_cache");
    case K::DeleteTarget: return QStringLiteral("delete_target");
    case K::InspectionSyntax: return QStringLiteral("inspection_syntax");
    case K::ReplicationTerminology: return QStringLiteral("replication_terminology");
    case K::IntegerSeries: return QStringLiteral("integer_series");
    case K::DistinctSelection: return QStringLiteral("distinct_selection");
    case K::LegacyInsertDelayed: return QStringLiteral("legacy_insert_delayed");
    case K::TriggerCallbackSyntax: return QStringLiteral("trigger_callback_syntax");
    case K::TrimSyntax: return QStringLiteral("trim_syntax");
    case K::ArrayUnnest: return QStringLiteral("array_unnest");
    case K::WideCount: return QStringLiteral("wide_count");
    case K::ConditionalExpression: return QStringLiteral("conditional_expression");
    }
    return QStringLiteral("other");
}

QString compilerDispositionKey(sql::compiler::ConversionDisposition d) {
    switch (d) {
    case sql::compiler::ConversionDisposition::Equivalent:
        return QStringLiteral("equivalent");
    case sql::compiler::ConversionDisposition::Degraded:
        return QStringLiteral("degraded");
    case sql::compiler::ConversionDisposition::ManualRequired:
        return QStringLiteral("manual_required");
    }
    return QStringLiteral("manual_required");
}

QString migrationStageEnumKey(MigrationStage s) {
    switch (s) {
    case MigrationStage::SequencesAndTypes: return QStringLiteral("sequences_types");
    case MigrationStage::TablesAndPrimaryKeys: return QStringLiteral("tables_pk");
    case MigrationStage::TableData: return QStringLiteral("table_data");
    case MigrationStage::ForeignKeysAndIndexes: return QStringLiteral("fk_indexes");
    case MigrationStage::ViewsAndMaterialized: return QStringLiteral("views_mvs");
    case MigrationStage::RoutinesAndPackages: return QStringLiteral("routines_packages");
    case MigrationStage::TriggersAndDbLinks: return QStringLiteral("triggers_dblinks");
    }
    return QStringLiteral("tables_pk");
}

QString topoStageKey(sql::compiler::MigrationStage s) {
    switch (s) {
    case sql::compiler::MigrationStage::TypesAndSequences:
        return QStringLiteral("types_sequences");
    case sql::compiler::MigrationStage::Tables:
        return QStringLiteral("tables");
    case sql::compiler::MigrationStage::Views:
        return QStringLiteral("views");
    case sql::compiler::MigrationStage::IndexesAndDeferredForeignKeys:
        return QStringLiteral("indexes_fks");
    case sql::compiler::MigrationStage::RoutinesAndTriggers:
        return QStringLiteral("routines_triggers");
    }
    return QStringLiteral("tables");
}

QString preCheckSeverityKey(PreCheckSeverity sev) {
    switch (sev) {
    case PreCheckSeverity::Pass: return QStringLiteral("pass");
    case PreCheckSeverity::Warning: return QStringLiteral("warning");
    case PreCheckSeverity::Blocker: return QStringLiteral("blocker");
    }
    return QStringLiteral("warning");
}

QString ddlStatusKey(DdlConversionStatus st) {
    switch (st) {
    case DdlConversionStatus::AutoSuccess: return QStringLiteral("auto_success");
    case DdlConversionStatus::Warning: return QStringLiteral("warning");
    case DdlConversionStatus::Degradable: return QStringLiteral("degradable");
    case DdlConversionStatus::Skippable: return QStringLiteral("skippable");
    case DdlConversionStatus::ManualRequired: return QStringLiteral("manual_required");
    case DdlConversionStatus::ManuallyEdited: return QStringLiteral("manually_edited");
    }
    return QStringLiteral("manual_required");
}

QString irDispositionKey(ConversionDisposition d) {
    switch (d) {
    case ConversionDisposition::Equivalent: return QStringLiteral("equivalent");
    case ConversionDisposition::Compatible: return QStringLiteral("compatible");
    case ConversionDisposition::Degradable: return QStringLiteral("degradable");
    case ConversionDisposition::Skippable: return QStringLiteral("skippable");
    case ConversionDisposition::ManualRequired: return QStringLiteral("manual_required");
    }
    return QStringLiteral("manual_required");
}

QString diffKindKey(DdlDiffKind k) {
    switch (k) {
    case DdlDiffKind::Unchanged: return QStringLiteral("unchanged");
    case DdlDiffKind::Added: return QStringLiteral("added");
    case DdlDiffKind::Removed: return QStringLiteral("removed");
    case DdlDiffKind::Modified: return QStringLiteral("modified");
    }
    return QStringLiteral("unchanged");
}

QJsonArray diffLinesToJson(const QString &src, const QString &tgt) {
    QJsonArray out;
    const QVector<DdlDiffLine> lines = computeDdlLineDiff(src, tgt);
    const int limit = std::min(static_cast<int>(lines.size()), kMaxDiffLinesPerObject);
    for (int i = 0; i < limit; ++i) {
        const auto &ln = lines.at(i);
        out.append(QJsonObject{
            {QStringLiteral("sourceLine"), ln.sourceLine},
            {QStringLiteral("targetLine"), ln.targetLine},
            {QStringLiteral("kind"), diffKindKey(ln.kind)},
            {QStringLiteral("sourceText"), ln.sourceText},
            {QStringLiteral("targetText"), ln.targetText},
        });
    }
    return out;
}

sql::compiler::ConversionMode parseConversionMode(const QString &raw) {
    const QString k = raw.trimmed().toLower();
    if (k == QLatin1String("strict"))
        return sql::compiler::ConversionMode::Strict;
    if (k == QLatin1String("best_effort") || k == QLatin1String("besteffort") ||
        k == QLatin1String("best_effort_annotated"))
        return sql::compiler::ConversionMode::BestEffortAnnotated;
    return sql::compiler::ConversionMode::Portable;
}

QJsonObject handleSqlBatchAssess(const QJsonValue &id,
                                 const QJsonObject &params,
                                 const Cancellation &cancel,
                                 const WorkerMigrationHelpers &helpers) {
    const QString srcStr = params.value(QStringLiteral("sourceDriver")).toString().trimmed();
    const QString tgtStr = params.value(QStringLiteral("targetDriver")).toString().trimmed();
    const DatabaseKind srcKind = helpers.parseDriverKind(srcStr);
    const DatabaseKind tgtKind = helpers.parseDriverKind(tgtStr);
    if (srcKind == DatabaseKind::Unknown)
        return helpers.makeError(id, kRpcInvalidParams, QStringLiteral("unsupported or missing sourceDriver"));
    if (tgtKind == DatabaseKind::Unknown)
        return helpers.makeError(id, kRpcInvalidParams, QStringLiteral("unsupported or missing targetDriver"));

    const auto srcProfile = compilerProfileFor(srcKind);
    const auto tgtProfile = compilerProfileFor(tgtKind);
    if (!srcProfile || !tgtProfile)
        return helpers.makeError(id, kRpcInvalidParams, QStringLiteral("unsupported compiler dialect"));

    const QJsonArray rawItems = params.value(QStringLiteral("items")).toArray();
    if (rawItems.isEmpty())
        return helpers.makeError(id, kRpcInvalidParams, QStringLiteral("missing items array"));
    if (rawItems.size() > kMaxAssessItems) {
        return helpers.makeError(id, kRpcInvalidParams,
                                 QStringLiteral("too many SQL items (max %1)").arg(kMaxAssessItems));
    }

    const QString modeStr = params.value(QStringLiteral("mode")).toString(QStringLiteral("portable"));
    const bool enableCanonical = params.value(QStringLiteral("enableCanonicalMatrix")).toBool(true);
    const bool topologicalSchema = params.value(QStringLiteral("topologicalSchema")).toBool(false);
    const QString srcQual = params.value(QStringLiteral("sourceQualifier")).toString().trimmed();
    const QString tgtQual = params.value(QStringLiteral("targetQualifier")).toString().trimmed();

    int totalBytes = 0;
    struct InputEntry {
        QString fileName;
        QByteArray utf8;
    };
    std::vector<InputEntry> entries;
    entries.reserve(static_cast<std::size_t>(rawItems.size()));
    for (int i = 0; i < rawItems.size(); ++i) {
        const QJsonObject obj = rawItems.at(i).toObject();
        const QString sql = obj.value(QStringLiteral("sql")).toString();
        if (sql.trimmed().isEmpty())
            continue;
        QString fileName = obj.value(QStringLiteral("fileName")).toString().trimmed();
        if (fileName.isEmpty())
            fileName = QStringLiteral("snippet_%1.sql").arg(i + 1);
        const QByteArray bytes = sql.toUtf8();
        totalBytes += bytes.size();
        if (totalBytes > kMaxTotalAssessBytes)
            return helpers.makeError(id, kRpcInvalidParams, QStringLiteral("total SQL exceeds 4 MiB limit"));
        entries.push_back({fileName, bytes});
    }
    if (entries.empty())
        return helpers.makeError(id, kRpcInvalidParams, QStringLiteral("all SQL items are empty"));

    QElapsedTimer timer;
    timer.start();

    int totalStatements = 0;
    int directRunCount = 0;
    int autoRewrittenCount = 0;
    int manualReviewCount = 0;
    int exactCount = 0;
    int equivalentCount = 0;
    int approximateCount = 0;
    int manualFidelityCount = 0;
    int unsupportedCount = 0;
    auto worstFidelity = sql::compiler::FidelityLevel::Exact;

    QHash<QString, int> categoryCounts;
    QHash<QString, sql::compiler::FidelityLevel> categoryWorstLevel;
    QJsonArray assessedItemsJson;
    QStringList combinedParts;
    QStringList joinedSourceParts;

    auto bumpWorst = [&](sql::compiler::FidelityLevel &cur, sql::compiler::FidelityLevel next) {
        if (static_cast<int>(next) > static_cast<int>(cur))
            cur = next;
    };

    for (const auto &entry : entries) {
        if (cancel && cancel->load())
            return helpers.makeError(id, -32001, QStringLiteral("cancelled"));

        joinedSourceParts.append(QString::fromUtf8(entry.utf8));
        const LocalUtf8LineIndex lineIndex(entry.utf8);
        const std::string utf8Str(entry.utf8.constData(), static_cast<std::size_t>(entry.utf8.size()));

        sql::compiler::ConversionOptions opts;
        opts.mode = parseConversionMode(modeStr);
        opts.enableCanonicalFunctionMatrix = enableCanonical;
        opts.language.extension = srcProfile->extension;
        if (srcKind == DatabaseKind::SQLite)
            configureSqliteCompiler(opts.language);
        opts.language.limits.sourceBytes = static_cast<std::size_t>(entry.utf8.size()) + 1024;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4000);
        opts.language.shouldStop = [deadline, &cancel] {
            return (cancel && cancel->load()) || std::chrono::steady_clock::now() >= deadline;
        };
        opts.targetLanguage.emplace();
        opts.targetLanguage->extension = tgtProfile->extension;
        if (tgtKind == DatabaseKind::SQLite)
            configureSqliteCompiler(*opts.targetLanguage);
        opts.targetLanguage->limits.sourceBytes = opts.generation.maxBytes;
        opts.generation.shouldStop = opts.language.shouldStop;
        opts.names.dialect = srcProfile->dialect;
        if (!srcQual.isEmpty() && !tgtQual.isEmpty()) {
            sql::compiler::QualifierMapping qm;
            for (const auto &part : srcQual.split(QLatin1Char('.')))
                qm.source.push_back(part.toStdString());
            for (const auto &part : tgtQual.split(QLatin1Char('.')))
                qm.target.push_back(part.toStdString());
            opts.qualifiers.push_back(std::move(qm));
        }
        opts.maxModelBytes = 0;

        const sql::compiler::ConversionResult conv = sql::compiler::convertSql(
            srcProfile->dialect, tgtProfile->dialect, utf8Str, opts);

        exactCount += static_cast<int>(conv.fidelity.exactCount);
        equivalentCount += static_cast<int>(conv.fidelity.equivalentCount);
        approximateCount += static_cast<int>(conv.fidelity.approximateCount);
        manualFidelityCount += static_cast<int>(conv.fidelity.manualReviewCount);
        unsupportedCount += static_cast<int>(conv.fidelity.unsupportedCount);
        bumpWorst(worstFidelity, conv.fidelity.overall);

        for (const auto &fe : conv.fidelity.entries) {
            const QString cat = QString::fromStdString(fe.category);
            if (cat.isEmpty())
                continue;
            categoryCounts[cat] = categoryCounts.value(cat, 0) + 1;
            if (!categoryWorstLevel.contains(cat))
                categoryWorstLevel.insert(cat, fe.level);
            else {
                auto prev = categoryWorstLevel.value(cat);
                bumpWorst(prev, fe.level);
                categoryWorstLevel.insert(cat, prev);
            }
        }

        if (!conv.sql.empty()) {
            combinedParts.append(QStringLiteral("-- File: %1\n%2")
                                     .arg(entry.fileName, QString::fromStdString(conv.sql).trimmed()));
        }

        if (conv.statementOutcomes.empty()) {
            ++totalStatements;
            const bool hasErrorDiag = std::any_of(
                conv.diagnostics.begin(), conv.diagnostics.end(), [](const auto &d) {
                    return d.severity == sql::compiler::DiagnosticSeverity::Error;
                });
            QString tier;
            if (!conv.ok() || hasErrorDiag || conv.sql.empty() ||
                conv.fidelity.manualReviewCount > 0 || conv.fidelity.unsupportedCount > 0) {
                tier = QStringLiteral("manual_review");
                ++manualReviewCount;
            } else if (conv.changes.empty() && conv.fidelity.approximateCount == 0) {
                tier = QStringLiteral("direct_run");
                ++directRunCount;
            } else {
                tier = QStringLiteral("auto_rewritten");
                ++autoRewrittenCount;
            }

            QJsonArray changesJson;
            for (const auto &ch : conv.changes) {
                changesJson.append(QJsonObject{
                    {QStringLiteral("kind"), changeKindKey(ch.kind)},
                    {QStringLiteral("before"), QString::fromStdString(ch.before)},
                    {QStringLiteral("after"), QString::fromStdString(ch.after)},
                });
            }
            QJsonArray fidelityJson;
            for (const auto &fe : conv.fidelity.entries) {
                fidelityJson.append(QJsonObject{
                    {QStringLiteral("level"), fidelityLevelKey(fe.level)},
                    {QStringLiteral("category"), QString::fromStdString(fe.category)},
                    {QStringLiteral("sourceConstruct"), QString::fromStdString(fe.sourceConstruct)},
                    {QStringLiteral("targetConstruct"), QString::fromStdString(fe.targetConstruct)},
                    {QStringLiteral("detail"), QString::fromStdString(fe.detail)},
                });
            }
            const QString srcText = QString::fromUtf8(entry.utf8);
            const QString tgtText = QString::fromStdString(conv.sql);
            assessedItemsJson.append(QJsonObject{
                {QStringLiteral("index"), assessedItemsJson.size()},
                {QStringLiteral("fileName"), entry.fileName},
                {QStringLiteral("statement"), 1},
                {QStringLiteral("tier"), tier},
                {QStringLiteral("disposition"), compilerDispositionKey(conv.ok()
                    ? sql::compiler::ConversionDisposition::Equivalent
                    : sql::compiler::ConversionDisposition::ManualRequired)},
                {QStringLiteral("fidelityLevel"), fidelityLevelKey(conv.fidelity.overall)},
                {QStringLiteral("sourceSql"), srcText},
                {QStringLiteral("targetSql"), tgtText},
                {QStringLiteral("changes"), changesJson},
                {QStringLiteral("fidelityEntries"), fidelityJson},
                {QStringLiteral("diagnostics"), mapCompilerDiags(lineIndex, conv.diagnostics)},
                {QStringLiteral("diffLines"), diffLinesToJson(srcText, tgtText)},
            });
            continue;
        }

        for (const auto &stmt : conv.statementOutcomes) {
            ++totalStatements;
            const std::size_t stmtNo = stmt.statement;

            QJsonArray changesJson;
            for (const auto &ch : conv.changes) {
                if (ch.statement != stmtNo)
                    continue;
                changesJson.append(QJsonObject{
                    {QStringLiteral("kind"), changeKindKey(ch.kind)},
                    {QStringLiteral("before"), QString::fromStdString(ch.before)},
                    {QStringLiteral("after"), QString::fromStdString(ch.after)},
                });
            }

            auto stmtFidelity = sql::compiler::FidelityLevel::Exact;
            QJsonArray fidelityJson;
            for (const auto &fe : conv.fidelity.entries) {
                if (fe.statement != stmtNo && fe.statement != 0)
                    continue;
                bumpWorst(stmtFidelity, fe.level);
                fidelityJson.append(QJsonObject{
                    {QStringLiteral("level"), fidelityLevelKey(fe.level)},
                    {QStringLiteral("category"), QString::fromStdString(fe.category)},
                    {QStringLiteral("sourceConstruct"), QString::fromStdString(fe.sourceConstruct)},
                    {QStringLiteral("targetConstruct"), QString::fromStdString(fe.targetConstruct)},
                    {QStringLiteral("detail"), QString::fromStdString(fe.detail)},
                });
            }

            const std::vector<sql::compiler::Diagnostic> &diagsRef =
                stmt.diagnostics.empty() && stmt.disposition == sql::compiler::ConversionDisposition::ManualRequired
                    ? conv.diagnostics
                    : stmt.diagnostics;
            const bool hasErrorDiag = std::any_of(
                diagsRef.begin(), diagsRef.end(), [](const auto &d) {
                    return d.severity == sql::compiler::DiagnosticSeverity::Error;
                });

            const QString tgtText = QString::fromStdString(stmt.sql).trimmed();
            QString srcText;
            if (stmt.origin.end > stmt.origin.begin && stmt.origin.end <= utf8Str.size()) {
                srcText = QString::fromUtf8(
                    utf8Str.data() + stmt.origin.begin,
                    static_cast<int>(stmt.origin.end - stmt.origin.begin)).trimmed();
            } else {
                srcText = QString::fromUtf8(entry.utf8).trimmed();
            }

            QString tier;
            if (stmt.disposition == sql::compiler::ConversionDisposition::ManualRequired ||
                hasErrorDiag || tgtText.isEmpty() ||
                stmtFidelity == sql::compiler::FidelityLevel::ManualReviewRequired ||
                stmtFidelity == sql::compiler::FidelityLevel::Unsupported) {
                tier = QStringLiteral("manual_review");
                ++manualReviewCount;
            } else if (stmt.disposition == sql::compiler::ConversionDisposition::Equivalent &&
                       changesJson.isEmpty() && diagsRef.empty() &&
                       stmtFidelity != sql::compiler::FidelityLevel::Approximate) {
                tier = QStringLiteral("direct_run");
                ++directRunCount;
            } else {
                tier = QStringLiteral("auto_rewritten");
                ++autoRewrittenCount;
            }

            assessedItemsJson.append(QJsonObject{
                {QStringLiteral("index"), assessedItemsJson.size()},
                {QStringLiteral("fileName"), entry.fileName},
                {QStringLiteral("statement"), static_cast<int>(stmtNo)},
                {QStringLiteral("tier"), tier},
                {QStringLiteral("disposition"), compilerDispositionKey(stmt.disposition)},
                {QStringLiteral("fidelityLevel"), fidelityLevelKey(stmtFidelity)},
                {QStringLiteral("sourceSql"), srcText},
                {QStringLiteral("targetSql"), tgtText},
                {QStringLiteral("changes"), changesJson},
                {QStringLiteral("fidelityEntries"), fidelityJson},
                {QStringLiteral("diagnostics"), mapCompilerDiags(lineIndex, diagsRef)},
                {QStringLiteral("diffLines"), diffLinesToJson(srcText, tgtText)},
            });
        }
    }

    QJsonArray catBreakdownJson;
    for (auto it = categoryCounts.constBegin(); it != categoryCounts.constEnd(); ++it) {
        catBreakdownJson.append(QJsonObject{
            {QStringLiteral("category"), it.key()},
            {QStringLiteral("count"), it.value()},
            {QStringLiteral("level"), fidelityLevelKey(categoryWorstLevel.value(it.key()))},
        });
    }

    const int denom = std::max(1, totalStatements);
    const int compatScore = qBound(0, (directRunCount * 100 + autoRewrittenCount * 75) / denom, 100);

    QJsonObject result{
        {QStringLiteral("sourceDialect"), srcStr},
        {QStringLiteral("targetDialect"), tgtStr},
        {QStringLiteral("mode"), modeStr},
        {QStringLiteral("totalFiles"), static_cast<int>(entries.size())},
        {QStringLiteral("totalStatements"), totalStatements},
        {QStringLiteral("directRunCount"), directRunCount},
        {QStringLiteral("autoRewrittenCount"), autoRewrittenCount},
        {QStringLiteral("manualReviewCount"), manualReviewCount},
        {QStringLiteral("compatibilityScore"), compatScore},
        {QStringLiteral("overallFidelity"), fidelityLevelKey(worstFidelity)},
        {QStringLiteral("fidelityCounts"), QJsonObject{
            {QStringLiteral("exact"), exactCount},
            {QStringLiteral("equivalent"), equivalentCount},
            {QStringLiteral("approximate"), approximateCount},
            {QStringLiteral("manualReview"), manualFidelityCount},
            {QStringLiteral("unsupported"), unsupportedCount},
        }},
        {QStringLiteral("categoryBreakdown"), catBreakdownJson},
        {QStringLiteral("combinedTargetSql"), combinedParts.join(QStringLiteral("\n\n"))},
        {QStringLiteral("items"), assessedItemsJson},
        {QStringLiteral("elapsedMs"), static_cast<qint64>(timer.elapsed())},
    };

    if (topologicalSchema) {
        const QString joinedSrc = joinedSourceParts.join(QStringLiteral("\n"));
        const QByteArray joinedBytes = joinedSrc.toUtf8();
        const LocalUtf8LineIndex joinedLineIdx(joinedBytes);
        sql::compiler::ConversionOptions topoOpts;
        topoOpts.mode = parseConversionMode(modeStr);
        topoOpts.enableCanonicalFunctionMatrix = enableCanonical;
        topoOpts.language.extension = srcProfile->extension;
        if (srcKind == DatabaseKind::SQLite)
            configureSqliteCompiler(topoOpts.language);
        topoOpts.targetLanguage.emplace();
        topoOpts.targetLanguage->extension = tgtProfile->extension;
        if (tgtKind == DatabaseKind::SQLite)
            configureSqliteCompiler(*topoOpts.targetLanguage);
        if (!srcQual.isEmpty() && !tgtQual.isEmpty()) {
            sql::compiler::QualifierMapping qm;
            for (const auto &part : srcQual.split(QLatin1Char('.')))
                qm.source.push_back(part.toStdString());
            for (const auto &part : tgtQual.split(QLatin1Char('.')))
                qm.target.push_back(part.toStdString());
            topoOpts.qualifiers.push_back(std::move(qm));
        }
        topoOpts.maxModelBytes = 0;

        const auto topoRes = sql::compiler::planTopologicalSchemaConversion(
            srcProfile->dialect, tgtProfile->dialect, joinedBytes.toStdString(), topoOpts);
        QJsonArray stagesJson;
        for (const auto &stItem : topoRes.items) {
            stagesJson.append(QJsonObject{
                {QStringLiteral("stage"), topoStageKey(stItem.stage)},
                {QStringLiteral("objectName"), QString::fromStdString(stItem.objectName)},
                {QStringLiteral("sourceSql"), QString::fromStdString(stItem.sourceSql)},
                {QStringLiteral("targetSql"), QString::fromStdString(stItem.targetSql)},
                {QStringLiteral("deferredForeignKey"), stItem.deferredForeignKey},
                {QStringLiteral("fidelityLevel"), fidelityLevelKey(stItem.fidelity.overall)},
                {QStringLiteral("diagnostics"), mapCompilerDiags(joinedLineIdx, stItem.diagnostics)},
            });
        }
        result.insert(QStringLiteral("topological"), QJsonObject{
            {QStringLiteral("ok"), topoRes.ok()},
            {QStringLiteral("targetValidated"), topoRes.targetValidated},
            {QStringLiteral("cyclicForeignKeysDeferred"), static_cast<int>(topoRes.cyclicForeignKeysDeferred)},
            {QStringLiteral("combinedSql"), QString::fromStdString(topoRes.combinedSql)},
            {QStringLiteral("stages"), stagesJson},
            {QStringLiteral("diagnostics"), mapCompilerDiags(joinedLineIdx, topoRes.diagnostics)},
        });
    }

    return helpers.makeSuccess(id, result);
}

QJsonObject handleMigrationSchemas(const QJsonValue &id,
                                   const QJsonObject &params,
                                   const Cancellation &cancel,
                                   const WorkerMigrationHelpers &helpers) {
    ConnectionProfile profile;
    QString err;
    if (!helpers.parseConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                        params.value(QStringLiteral("database")).toString(),
                                        profile,
                                        &err)) {
        return helpers.makeError(id, kRpcInvalidParams, err);
    }

    const QVector<MigrationSchemaSummary> schemas = discoverMigrationSchemas(profile, cancel);
    QJsonArray arr;
    for (const auto &s : schemas) {
        arr.append(QJsonObject{
            {QStringLiteral("name"), s.name},
            {QStringLiteral("objectCount"), s.objectCount},
            {QStringLiteral("tableCount"), s.tableCount},
            {QStringLiteral("estimatedBytes"), static_cast<qint64>(s.estimatedBytes)},
            {QStringLiteral("exists"), s.exists},
        });
    }
    return helpers.makeSuccess(id, QJsonObject{{QStringLiteral("schemas"), arr}});
}

bool parseSourceTargetProfiles(const QJsonObject &params,
                               const WorkerMigrationHelpers &helpers,
                               ConnectionProfile &srcOut,
                               ConnectionProfile &tgtOut,
                               QString &errOut) {
    if (!helpers.parseConnectionProfile(params.value(QStringLiteral("sourceProfile")).toObject(),
                                        params.value(QStringLiteral("sourceDatabase")).toString(),
                                        srcOut,
                                        &errOut)) {
        errOut = QStringLiteral("sourceProfile: ") + errOut;
        return false;
    }
    if (!helpers.parseConnectionProfile(params.value(QStringLiteral("targetProfile")).toObject(),
                                        params.value(QStringLiteral("targetDatabase")).toString(),
                                        tgtOut,
                                        &errOut)) {
        errOut = QStringLiteral("targetProfile: ") + errOut;
        return false;
    }
    return true;
}

QStringList parseStringList(const QJsonArray &arr) {
    QStringList out;
    out.reserve(arr.size());
    for (const auto &v : arr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty())
            out.append(s);
    }
    return out;
}

QJsonObject handleMigrationAssess(const QJsonValue &id,
                                  const QJsonObject &params,
                                  const Cancellation &cancel,
                                  const WorkerMigrationHelpers &helpers) {
    ConnectionProfile srcProf;
    ConnectionProfile tgtProf;
    QString err;
    if (!parseSourceTargetProfiles(params, helpers, srcProf, tgtProf, err))
        return helpers.makeError(id, kRpcInvalidParams, err);

    QStringList srcSchemas = parseStringList(params.value(QStringLiteral("sourceSchemas")).toArray());
    if (srcSchemas.isEmpty() && !srcProf.database.trimmed().isEmpty())
        srcSchemas.append(srcProf.database.trimmed());
    const QString tgtSchema = params.value(QStringLiteral("targetSchema")).toString().trimmed();
    const double indexOverhead = std::clamp(params.value(QStringLiteral("indexOverheadFactor")).toDouble(1.3), 1.0, 4.0);
    const bool autoCreateSchema = params.value(QStringLiteral("autoCreateTargetSchema")).toBool(true);
    const bool caseSensitive = params.value(QStringLiteral("caseSensitive")).toBool(false);

    const SourceDatabasePortrait srcPortrait = collectSourcePortrait(srcProf, srcSchemas, tgtProf.driver, cancel);
    const TargetDatabasePortrait tgtPortrait = collectTargetPortrait(tgtProf, tgtSchema, &srcPortrait, indexOverhead, cancel);
    const MigrationStrategy strategy = generateMigrationStrategy(srcPortrait, tgtProf.driver);
    const QVector<PreCheckItem> preChecks = runMigrationPreChecks(
        srcProf, srcSchemas, tgtProf, tgtSchema, &srcPortrait, autoCreateSchema, cancel, indexOverhead, caseSensitive);
    const QString reportHtml = renderAssessmentReportHtml(
        srcPortrait,
        strategy,
        preChecks,
        srcProf.name.isEmpty() ? databaseKindKey(srcPortrait.databaseKind) : srcProf.name,
        tgtProf.name.isEmpty() ? databaseKindKey(tgtPortrait.databaseKind) : tgtProf.name);

    QJsonObject objectCountsJson;
    for (auto it = srcPortrait.objectCounts.constBegin(); it != srcPortrait.objectCounts.constEnd(); ++it)
        objectCountsJson.insert(migrationObjectKindKey(it.key()), it.value());

    QJsonArray largestTablesJson;
    for (const auto &t : srcPortrait.topLargestTables) {
        largestTablesJson.append(QJsonObject{
            {QStringLiteral("schema"), t.schema},
            {QStringLiteral("name"), t.name},
            {QStringLiteral("rowCount"), static_cast<qint64>(t.rowCount)},
            {QStringLiteral("sizeBytes"), static_cast<qint64>(t.sizeBytes)},
            {QStringLiteral("hasPrimaryKey"), t.hasPrimaryKey},
            {QStringLiteral("hasLob"), t.hasLob},
            {QStringLiteral("isPartitioned"), t.isPartitioned},
            {QStringLiteral("hasTrigger"), t.hasTrigger},
        });
    }

    QJsonArray risksJson;
    for (const auto &r : srcPortrait.compatibilityRisks) {
        risksJson.append(QJsonObject{
            {QStringLiteral("schema"), r.schema},
            {QStringLiteral("objectName"), r.objectName},
            {QStringLiteral("kind"), migrationObjectKindKey(r.kind)},
            {QStringLiteral("kindLabel"), migrationObjectKindLabel(r.kind)},
            {QStringLiteral("riskCategory"), r.riskCategory},
            {QStringLiteral("detail"), r.detail},
            {QStringLiteral("recommendedHandling"), r.recommendedHandling},
        });
    }

    QJsonArray cyclesJson;
    for (const auto &cy : srcPortrait.circularFkTables) {
        QJsonArray tbls;
        for (const auto &t : cy.tables)
            tbls.append(t);
        cyclesJson.append(QJsonObject{
            {QStringLiteral("tables"), tbls},
            {QStringLiteral("detail"), cy.detail},
        });
    }

    QJsonArray preChecksJson;
    for (const auto &pc : preChecks) {
        preChecksJson.append(QJsonObject{
            {QStringLiteral("id"), pc.id},
            {QStringLiteral("category"), pc.category},
            {QStringLiteral("title"), pc.title},
            {QStringLiteral("summary"), pc.summary},
            {QStringLiteral("detail"), pc.detail},
            {QStringLiteral("severity"), preCheckSeverityKey(pc.severity)},
            {QStringLiteral("canForceOverride"), pc.canForceOverride},
        });
    }

    QJsonArray recJson;
    for (const auto &r : strategy.targetInitRecommendations)
        recJson.append(r);
    QJsonArray orderJson;
    for (const auto &o : strategy.recommendedOrder)
        orderJson.append(o);
    QJsonArray warnJson;
    for (const auto &w : srcPortrait.warnings)
        warnJson.append(w);

    return helpers.makeSuccess(
        id,
        QJsonObject{
            {QStringLiteral("sourcePortrait"), QJsonObject{
                {QStringLiteral("databaseKind"), databaseKindKey(srcPortrait.databaseKind)},
                {QStringLiteral("version"), srcPortrait.version},
                {QStringLiteral("charset"), srcPortrait.charset},
                {QStringLiteral("collation"), srcPortrait.collation},
                {QStringLiteral("objectCounts"), objectCountsJson},
                {QStringLiteral("totalEstimatedBytes"), static_cast<qint64>(srcPortrait.totalEstimatedBytes)},
                {QStringLiteral("totalEstimatedRows"), static_cast<qint64>(srcPortrait.totalEstimatedRows)},
                {QStringLiteral("topLargestTables"), largestTablesJson},
                {QStringLiteral("lobTableCount"), srcPortrait.lobTables.size()},
                {QStringLiteral("partitionedTableCount"), srcPortrait.partitionedTables.size()},
                {QStringLiteral("noPrimaryKeyTableCount"), srcPortrait.noPrimaryKeyTables.size()},
                {QStringLiteral("triggeredTableCount"), srcPortrait.triggeredTables.size()},
                {QStringLiteral("circularFkTables"), cyclesJson},
                {QStringLiteral("compatibilityRisks"), risksJson},
                {QStringLiteral("warnings"), warnJson},
            }},
            {QStringLiteral("targetPortrait"), QJsonObject{
                {QStringLiteral("databaseKind"), databaseKindKey(tgtPortrait.databaseKind)},
                {QStringLiteral("version"), tgtPortrait.version},
                {QStringLiteral("schemaName"), tgtPortrait.schemaName},
                {QStringLiteral("exists"), tgtPortrait.exists},
                {QStringLiteral("existingObjectCount"), tgtPortrait.existingObjectCount},
                {QStringLiteral("charset"), tgtPortrait.charset},
                {QStringLiteral("collation"), tgtPortrait.collation},
                {QStringLiteral("availableBytes"), static_cast<qint64>(tgtPortrait.availableBytes)},
                {QStringLiteral("estimatedRequiredBytes"), static_cast<qint64>(tgtPortrait.estimatedRequiredBytes)},
                {QStringLiteral("spaceStatus"), tgtPortrait.spaceStatus},
                {QStringLiteral("detail"), tgtPortrait.detail},
            }},
            {QStringLiteral("strategy"), QJsonObject{
                {QStringLiteral("targetInitRecommendations"), recJson},
                {QStringLiteral("recommendedOrder"), orderJson},
                {QStringLiteral("totalObjects"), strategy.totalObjects},
                {QStringLiteral("totalEstimatedBytes"), static_cast<qint64>(strategy.totalEstimatedBytes)},
                {QStringLiteral("estimatedMinSeconds"), strategy.estimatedMinSeconds},
                {QStringLiteral("estimatedMaxSeconds"), strategy.estimatedMaxSeconds},
            }},
            {QStringLiteral("preChecks"), preChecksJson},
            {QStringLiteral("reportHtml"), reportHtml},
        });
}

ObjectConflictPolicy parseObjectConflict(const QString &raw) {
    const QString k = raw.trimmed().toLower();
    if (k == QLatin1String("skip"))
        return ObjectConflictPolicy::Skip;
    if (k == QLatin1String("rename"))
        return ObjectConflictPolicy::Rename;
    return ObjectConflictPolicy::Overwrite;
}

DataConflictPolicy parseDataConflict(const QString &raw) {
    const QString k = raw.trimmed().toLower();
    if (k == QLatin1String("append"))
        return DataConflictPolicy::Append;
    if (k == QLatin1String("upsert"))
        return DataConflictPolicy::UpsertByPrimaryKey;
    return DataConflictPolicy::TruncateAndInsert;
}

ColumnLengthPolicy parseLengthPolicy(const QJsonObject &obj) {
    ColumnLengthPolicy p;
    if (obj.isEmpty())
        return p;
    p.charLengthMultiplier = std::clamp(obj.value(QStringLiteral("charLengthMultiplier")).toDouble(1.0), 1.0, 4.0);
    p.minVarcharLength = std::clamp(obj.value(QStringLiteral("minVarcharLength")).toInt(0), 0, 10000);
    p.maxVarcharBeforeText = std::clamp(obj.value(QStringLiteral("maxVarcharBeforeText")).toInt(4000), 255, 65535);
    p.promoteOverLimitToText = obj.value(QStringLiteral("promoteOverLimitToText")).toBool(true);
    p.widenCharToVarchar = obj.value(QStringLiteral("widenCharToVarchar")).toBool(false);
    p.widenUnsignedAndNumber = obj.value(QStringLiteral("widenUnsignedAndNumber")).toBool(false);
    return p;
}

MigrationTaskPlan buildConfiguredPlan(const ConnectionProfile &srcProf,
                                      const ConnectionProfile &tgtProf,
                                      const QJsonObject &params,
                                      const Cancellation &cancel) {
    QStringList srcSchemas = parseStringList(params.value(QStringLiteral("sourceSchemas")).toArray());
    if (srcSchemas.isEmpty() && !srcProf.database.trimmed().isEmpty())
        srcSchemas.append(srcProf.database.trimmed());
    const QString tgtSchema = params.value(QStringLiteral("targetSchema")).toString().trimmed();
    const ObjectConflictPolicy objConflict = parseObjectConflict(params.value(QStringLiteral("objectConflict")).toString());
    const DataConflictPolicy dataConflict = parseDataConflict(params.value(QStringLiteral("dataConflict")).toString());
    const QString caseKey = params.value(QStringLiteral("identifierCase")).toString(QStringLiteral("preserve"));
    const IdentifierCasePolicy casePolicy = identifierCasePolicyFromKey(caseKey);
    const bool caseSensitive = params.value(QStringLiteral("caseSensitiveMatching")).toBool(false);
    const ColumnLengthPolicy lengthPolicy = parseLengthPolicy(params.value(QStringLiteral("lengthPolicy")).toObject());

    MigrationTaskPlan plan = planMigrationTask(
        srcProf, srcSchemas, tgtProf, tgtSchema,
        ObjectSelectionMode::AllLive, objConflict, dataConflict, cancel);
    plan.emulateSequencesWithTable = params.value(QStringLiteral("emulateSequencesWithTable")).toBool(false);
    applyIdentifierCaseAndSchemaPolicy(srcProf, tgtProf, plan, casePolicy, caseSensitive);
    reapplyColumnLengthPolicy(tgtProf, plan, lengthPolicy);
    return plan;
}

QString composeOrderedPlanSql(const MigrationTaskPlan &plan) {
    struct StageChunk {
        int order = 0;
        QString label;
        QString sql;
    };
    QVector<StageChunk> chunks;
    for (const auto &obj : plan.objects) {
        if (!obj.selected)
            continue;
        const QString ddl = obj.activeTargetDdl().trimmed();
        if (!ddl.isEmpty()) {
            const MigrationStage st = migrationStageForKind(obj.kind);
            chunks.append({
                migrationStageOrder(obj.kind),
                QStringLiteral("-- [%1] %2").arg(migrationStageLabel(st), obj.targetName.isEmpty() ? obj.name : obj.targetName),
                ddl,
            });
        }
        for (const auto &sub : obj.subObjects) {
            if (!sub.selected)
                continue;
            const QString subDdl = sub.activeTargetDdl().trimmed();
            if (subDdl.isEmpty())
                continue;
            chunks.append({
                migrationStageOrder(sub.kind),
                QStringLiteral("-- [%1] %2.%3").arg(
                    migrationStageLabel(MigrationStage::ForeignKeysAndIndexes),
                    obj.name,
                    sub.name),
                subDdl,
            });
        }
    }
    std::stable_sort(chunks.begin(), chunks.end(), [](const StageChunk &a, const StageChunk &b) {
        return a.order < b.order;
    });
    QStringList out;
    out.reserve(chunks.size());
    for (const auto &c : chunks)
        out.append(c.label + QLatin1Char('\n') + c.sql);
    return out.join(QStringLiteral("\n\n"));
}

QJsonObject handleMigrationPlan(const QJsonValue &id,
                                const QJsonObject &params,
                                const Cancellation &cancel,
                                const WorkerMigrationHelpers &helpers) {
    ConnectionProfile srcProf;
    ConnectionProfile tgtProf;
    QString err;
    if (!parseSourceTargetProfiles(params, helpers, srcProf, tgtProf, err))
        return helpers.makeError(id, kRpcInvalidParams, err);

    const MigrationTaskPlan plan = buildConfiguredPlan(srcProf, tgtProf, params, cancel);

    int directCount = 0;
    int degradedCount = 0;
    int manualCount = 0;
    qint64 totalRows = 0;
    qint64 totalBytes = 0;
    QJsonArray objectsJson;

    for (const auto &obj : plan.objects) {
        if (obj.disposition == ConversionDisposition::Equivalent ||
            obj.disposition == ConversionDisposition::Compatible) {
            ++directCount;
        } else if (obj.disposition == ConversionDisposition::Degradable ||
                   obj.disposition == ConversionDisposition::Skippable) {
            ++degradedCount;
        } else {
            ++manualCount;
        }
        totalRows += obj.rowCount;
        totalBytes += obj.sizeBytes;

        QJsonArray depsJson;
        for (const auto &d : obj.dependsOn)
            depsJson.append(d);
        QJsonArray notesJson;
        for (const auto &n : obj.conversionNotes)
            notesJson.append(n);

        QJsonArray subJson;
        for (const auto &sub : obj.subObjects) {
            subJson.append(QJsonObject{
                {QStringLiteral("objectKey"), sub.objectKey},
                {QStringLiteral("name"), sub.name},
                {QStringLiteral("targetName"), sub.targetName},
                {QStringLiteral("kind"), migrationObjectKindKey(sub.kind)},
                {QStringLiteral("kindLabel"), migrationObjectKindLabel(sub.kind)},
                {QStringLiteral("selected"), sub.selected},
                {QStringLiteral("unique"), sub.unique},
                {QStringLiteral("sourceDdl"), sub.sourceDdl},
                {QStringLiteral("convertedDdl"), sub.activeTargetDdl()},
                {QStringLiteral("conversionStatus"), ddlStatusKey(sub.conversionStatus)},
                {QStringLiteral("disposition"), irDispositionKey(sub.disposition)},
                {QStringLiteral("incompatibilityReason"), sub.incompatibilityReason},
            });
        }

        const MigrationStage st = migrationStageForKind(obj.kind);
        const QString targetDdl = obj.activeTargetDdl();
        objectsJson.append(QJsonObject{
            {QStringLiteral("objectKey"), obj.objectKey},
            {QStringLiteral("schema"), obj.schema},
            {QStringLiteral("name"), obj.name},
            {QStringLiteral("targetName"), obj.targetName},
            {QStringLiteral("kind"), migrationObjectKindKey(obj.kind)},
            {QStringLiteral("kindLabel"), migrationObjectKindLabel(obj.kind)},
            {QStringLiteral("stage"), migrationStageEnumKey(st)},
            {QStringLiteral("stageLabel"), migrationStageLabel(st)},
            {QStringLiteral("stageOrder"), migrationStageOrder(obj.kind)},
            {QStringLiteral("selected"), obj.selected},
            {QStringLiteral("migrateData"), obj.migrateData},
            {QStringLiteral("rowCount"), static_cast<qint64>(obj.rowCount)},
            {QStringLiteral("sizeBytes"), static_cast<qint64>(obj.sizeBytes)},
            {QStringLiteral("hasPrimaryKey"), obj.hasPrimaryKey},
            {QStringLiteral("dependsOn"), depsJson},
            {QStringLiteral("sourceDdl"), obj.sourceDdl},
            {QStringLiteral("convertedDdl"), targetDdl},
            {QStringLiteral("conversionStatus"), ddlStatusKey(obj.conversionStatus)},
            {QStringLiteral("conversionStatusLabel"), ddlConversionStatusLabel(obj.conversionStatus)},
            {QStringLiteral("disposition"), irDispositionKey(obj.disposition)},
            {QStringLiteral("conversionNotes"), notesJson},
            {QStringLiteral("incompatibilityCategory"), obj.incompatibilityCategory},
            {QStringLiteral("incompatibilityReason"), obj.incompatibilityReason},
            {QStringLiteral("migrationImpact"), obj.migrationImpact},
            {QStringLiteral("migrationRecommendation"), obj.migrationRecommendation},
            {QStringLiteral("diffLines"), diffLinesToJson(obj.sourceDdl, targetDdl)},
            {QStringLiteral("subObjects"), subJson},
        });
    }

    QJsonArray warnJson;
    for (const auto &w : plan.warnings)
        warnJson.append(w);

    return helpers.makeSuccess(
        id,
        QJsonObject{
            {QStringLiteral("taskId"), plan.taskId},
            {QStringLiteral("warnings"), warnJson},
            {QStringLiteral("summary"), QJsonObject{
                {QStringLiteral("totalObjects"), plan.objects.size()},
                {QStringLiteral("directCount"), directCount},
                {QStringLiteral("degradedCount"), degradedCount},
                {QStringLiteral("manualCount"), manualCount},
                {QStringLiteral("totalRows"), static_cast<qint64>(totalRows)},
                {QStringLiteral("totalBytes"), static_cast<qint64>(totalBytes)},
            }},
            {QStringLiteral("combinedDdl"), composeOrderedPlanSql(plan)},
            {QStringLiteral("objects"), objectsJson},
        });
}

QJsonObject handleMigrationExecute(const QJsonValue &id,
                                   const QJsonObject &params,
                                   const Cancellation &cancel,
                                   const WorkerMigrationHelpers &helpers) {
    ConnectionProfile srcProf;
    ConnectionProfile tgtProf;
    QString err;
    if (!parseSourceTargetProfiles(params, helpers, srcProf, tgtProf, err))
        return helpers.makeError(id, kRpcInvalidParams, err);

    MigrationTaskPlan plan = buildConfiguredPlan(srcProf, tgtProf, params, cancel);

    const QStringList selectedKeysList = parseStringList(params.value(QStringLiteral("selectedObjectKeys")).toArray());
    const QSet<QString> selectedKeys(selectedKeysList.begin(), selectedKeysList.end());
    const bool hasSelectedFilter = !selectedKeys.isEmpty();

    const QStringList migrateDataList = parseStringList(params.value(QStringLiteral("migrateDataKeys")).toArray());
    const QSet<QString> migrateDataKeys(migrateDataList.begin(), migrateDataList.end());
    const bool hasDataFilter = params.contains(QStringLiteral("migrateDataKeys"));
    const QJsonObject editedDdls = params.value(QStringLiteral("editedDdls")).toObject();

    int selectedCount = 0;
    for (auto &obj : plan.objects) {
        if (hasSelectedFilter)
            obj.selected = selectedKeys.contains(obj.objectKey);
        if (hasDataFilter)
            obj.migrateData = obj.selected && migrateDataKeys.contains(obj.objectKey);
        if (editedDdls.contains(obj.objectKey)) {
            const QString customSql = editedDdls.value(obj.objectKey).toString().trimmed();
            if (!customSql.isEmpty()) {
                obj.manuallyEdited = true;
                obj.editedDdl = customSql;
            }
        }
        if (obj.selected)
            ++selectedCount;
    }

    const QString generatedSql = composeOrderedPlanSql(plan);
    const bool dryRun = params.value(QStringLiteral("dryRun")).toBool(true);
    if (dryRun) {
        return helpers.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("dryRun"), true},
                {QStringLiteral("ok"), true},
                {QStringLiteral("generatedSql"), generatedSql},
                {QStringLiteral("totalObjects"), plan.objects.size()},
                {QStringLiteral("selectedObjects"), selectedCount},
            });
    }

    MigrationExecutionOptions execOpts;
    execOpts.batchSize = std::clamp(params.value(QStringLiteral("batchSize")).toInt(2000), 50, 20000);
    execOpts.workerThreads = std::clamp(params.value(QStringLiteral("workerThreads")).toInt(2), 1, 8);
    execOpts.continueOnError = params.value(QStringLiteral("continueOnError")).toBool(true);
    execOpts.splitTableConstraints = params.value(QStringLiteral("splitTableConstraints")).toBool(true);
    execOpts.autoCreateTargetSchema = params.value(QStringLiteral("autoCreateTargetSchema")).toBool(true);
    execOpts.sampleVerifyRows = std::clamp(params.value(QStringLiteral("sampleVerifyRows")).toInt(20), 0, 200);
    execOpts.identifierCasePolicy = plan.identifierCasePolicy;
    execOpts.caseSensitiveMatching = plan.caseSensitiveMatching;
    execOpts.emulateSequencesWithTable = plan.emulateSequencesWithTable;
    execOpts.lengthPolicy = parseLengthPolicy(params.value(QStringLiteral("lengthPolicy")).toObject());
    if (params.contains(QLatin1String("scale")) && params.value(QLatin1String("scale")).isObject())
        execOpts.scale = scaleMigrationOptionsFromJson(params.value(QLatin1String("scale")).toObject());

    const MigrationTaskReport report = runMigrationTask(srcProf, tgtProf, plan, execOpts, nullptr, cancel);
    const MigrationReportAnalysis analysis = analyzeMigrationReport(report);
    const QString reportHtml = renderMigrationReportHtml(report);
    const QString failedSql = exportFailedObjectsSql(plan, report.errors);

    QJsonArray resultsJson;
    for (const auto &r : report.objects) {
        resultsJson.append(QJsonObject{
            {QStringLiteral("objectKey"), r.objectKey},
            {QStringLiteral("schema"), r.schema},
            {QStringLiteral("objectName"), r.objectName},
            {QStringLiteral("targetName"), r.targetName},
            {QStringLiteral("kind"), migrationObjectKindKey(r.kind)},
            {QStringLiteral("kindLabel"), migrationObjectKindLabel(r.kind)},
            {QStringLiteral("stageOrder"), r.stageOrder},
            {QStringLiteral("status"), r.status},
            {QStringLiteral("sourceRows"), static_cast<qint64>(r.sourceRows)},
            {QStringLiteral("migratedRows"), static_cast<qint64>(r.migratedRows)},
            {QStringLiteral("targetRows"), static_cast<qint64>(r.targetRows)},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(r.elapsedMs)},
            {QStringLiteral("schemaApplied"), r.schemaApplied},
            {QStringLiteral("errorSummary"), r.errorSummary},
        });
    }

    QJsonArray errorsJson;
    for (const auto &e : report.errors) {
        errorsJson.append(QJsonObject{
            {QStringLiteral("objectKey"), e.objectKey},
            {QStringLiteral("objectName"), e.objectName},
            {QStringLiteral("kind"), migrationObjectKindKey(e.kind)},
            {QStringLiteral("phase"), migrationPhaseLabel(e.phase)},
            {QStringLiteral("category"), migrationErrorCategoryLabel(e.category)},
            {QStringLiteral("failedSql"), e.failedSql},
            {QStringLiteral("errorCode"), e.errorCode},
            {QStringLiteral("rawMessage"), e.rawMessage},
            {QStringLiteral("suggestedAction"), e.suggestedAction},
        });
    }

    QJsonArray rowChecksJson;
    for (const auto &rc : report.verification.rowCounts) {
        rowChecksJson.append(QJsonObject{
            {QStringLiteral("schema"), rc.schema},
            {QStringLiteral("tableName"), rc.tableName},
            {QStringLiteral("sourceRows"), static_cast<qint64>(rc.sourceRows)},
            {QStringLiteral("targetRows"), static_cast<qint64>(rc.targetRows)},
            {QStringLiteral("matched"), rc.matched},
        });
    }

    QJsonArray phaseTimingsJson;
    for (const auto &pt : analysis.phaseTimings) {
        phaseTimingsJson.append(QJsonObject{
            {QStringLiteral("key"), pt.key},
            {QStringLiteral("label"), pt.label},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(pt.elapsedMs)},
            {QStringLiteral("sharePercent"), pt.sharePercent},
        });
    }

    return helpers.makeSuccess(
        id,
        QJsonObject{
            {QStringLiteral("dryRun"), false},
            {QStringLiteral("ok"), report.errors.isEmpty()},
            {QStringLiteral("totalObjects"), selectedCount},
            {QStringLiteral("succeededObjects"), analysis.successCount + analysis.resolvedCount},
            {QStringLiteral("failedObjects"), analysis.failedCount},
            {QStringLiteral("skippedObjects"), analysis.skippedCount},
            {QStringLiteral("totalRowsMigrated"), static_cast<qint64>(report.totalMigratedRows)},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(report.elapsedMs)},
            {QStringLiteral("generatedSql"), generatedSql},
            {QStringLiteral("failedObjectsSql"), failedSql},
            {QStringLiteral("reportHtml"), reportHtml},
            {QStringLiteral("objectResults"), resultsJson},
            {QStringLiteral("errors"), errorsJson},
            {QStringLiteral("verification"), QJsonObject{
                {QStringLiteral("rowCounts"), rowChecksJson},
                {QStringLiteral("sampledDiffCount"), report.verification.sampledDiffs.size()},
                {QStringLiteral("foreignKeyCheckCount"), report.verification.foreignKeyChecks.size()},
            }},
            {QStringLiteral("analysis"), QJsonObject{
                {QStringLiteral("healthScore"), analysis.healthScore},
                {QStringLiteral("healthGrade"), analysis.healthGrade},
                {QStringLiteral("executiveSummary"), analysis.executiveSummary},
                {QStringLiteral("throughputRowsPerSec"), analysis.throughputRowsPerSec},
                {QStringLiteral("phaseTimings"), phaseTimingsJson},
            }},
        });
}

} // namespace

bool isMigrationFastLaneMethod(const QString &method) {
    return method == QLatin1String("worker.sql_batch_assess");
}

bool isMigrationQueryLaneMethod(const QString &method) {
    return method == QLatin1String("worker.migration_schemas") ||
           method == QLatin1String("worker.migration_assess") ||
           method == QLatin1String("worker.migration_plan") ||
           method == QLatin1String("worker.migration_execute");
}

std::optional<QJsonObject> dispatchMigrationWorkerRpc(const QString &method,
                                                      const QJsonValue &id,
                                                      const QJsonObject &params,
                                                      const Cancellation &cancel,
                                                      const WorkerMigrationHelpers &helpers) {
    try {
        if (method == QLatin1String("worker.sql_batch_assess"))
            return handleSqlBatchAssess(id, params, cancel, helpers);
        if (method == QLatin1String("worker.migration_schemas"))
            return handleMigrationSchemas(id, params, cancel, helpers);
        if (method == QLatin1String("worker.migration_assess"))
            return handleMigrationAssess(id, params, cancel, helpers);
        if (method == QLatin1String("worker.migration_plan"))
            return handleMigrationPlan(id, params, cancel, helpers);
        if (method == QLatin1String("worker.migration_execute"))
            return handleMigrationExecute(id, params, cancel, helpers);
    } catch (const std::exception &ex) {
        return helpers.makeError(id, -32603, QString::fromUtf8(ex.what()));
    } catch (...) {
        return helpers.makeError(id, -32603, QStringLiteral("internal migration worker error"));
    }
    return std::nullopt;
}

} // namespace quesail
