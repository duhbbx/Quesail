// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/change_plan.hpp"

#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/lint.hpp"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cstdint>

namespace quesail {

namespace {

constexpr qint64 kLargeTableRowsThreshold = 1000000LL;
constexpr qint64 kLargeTableBytesThreshold = 1024LL * 1024LL * 1024LL;

QString severityKey(ChangePlanDiagSeverity severity) {
    if (severity == ChangePlanDiagSeverity::Error)
        return QStringLiteral("error");
    if (severity == ChangePlanDiagSeverity::Warning)
        return QStringLiteral("warning");
    return QStringLiteral("info");
}

QString sensitivityKey(GovernanceSensitivity level) {
    if (level == GovernanceSensitivity::Critical)
        return QStringLiteral("critical");
    if (level == GovernanceSensitivity::High)
        return QStringLiteral("high");
    if (level == GovernanceSensitivity::Medium)
        return QStringLiteral("medium");
    if (level == GovernanceSensitivity::Low)
        return QStringLiteral("low");
    return QStringLiteral("none");
}

ChangePlanDiagSeverity mapCompilerSeverity(sql::compiler::DiagnosticSeverity severity) {
    if (severity == sql::compiler::DiagnosticSeverity::Error)
        return ChangePlanDiagSeverity::Error;
    if (severity == sql::compiler::DiagnosticSeverity::Warning)
        return ChangePlanDiagSeverity::Warning;
    return ChangePlanDiagSeverity::Info;
}

void pushDiag(ChangePlan &plan,
              const QString &stage,
              ChangePlanDiagSeverity severity,
              int stmtIdx,
              int byteOffset,
              const QString &message) {
    ChangePlanDiagnostic d;
    d.stage = stage;
    d.severity = severity;
    d.statementIndex = stmtIdx;
    d.byteOffset = byteOffset;
    d.message = message;
    plan.diagnostics.append(std::move(d));
}

QString leadingKeyword(const QString &sql) {
    static const QRegularExpression re(QStringLiteral("^\\s*([A-Za-z]+)"));
    const auto m = re.match(sql);
    return m.hasMatch() ? m.captured(1).toUpper() : QString{};
}

bool isDdlKeyword(const QString &kw) {
    return kw == QLatin1String("CREATE") || kw == QLatin1String("ALTER") ||
           kw == QLatin1String("DROP") || kw == QLatin1String("TRUNCATE") ||
           kw == QLatin1String("RENAME");
}

bool isDmlKeyword(const QString &kw) {
    return kw == QLatin1String("INSERT") || kw == QLatin1String("UPDATE") ||
           kw == QLatin1String("DELETE") || kw == QLatin1String("MERGE");
}

bool isExplainableKeyword(const QString &kw) {
    return kw == QLatin1String("SELECT") || kw == QLatin1String("WITH") ||
           kw == QLatin1String("UPDATE") || kw == QLatin1String("DELETE") ||
           kw == QLatin1String("INSERT");
}

QString buildExplainSqlForDriver(DatabaseKind driver, const QString &stmtSql) {
    QString clean = stmtSql.trimmed();
    while (clean.endsWith(QLatin1Char(';')))
        clean.chop(1);
    clean = clean.trimmed();
    if (clean.isEmpty())
        return {};
    if (driver == DatabaseKind::SQLite || driver == DatabaseKind::Turso ||
        driver == DatabaseKind::CloudflareD1 || driver == DatabaseKind::Rqlite) {
        return QStringLiteral("EXPLAIN QUERY PLAN ") + clean;
    }
    if (driver == DatabaseKind::Oracle || driver == DatabaseKind::OceanBaseOracle ||
        driver == DatabaseKind::Dameng) {
        return QStringLiteral("EXPLAIN PLAN FOR ") + clean;
    }
    if (driver == DatabaseKind::SQLServer) {
        return {};
    }
    return QStringLiteral("EXPLAIN ") + clean;
}

void parseExplainResultText(const QString &planText, ChangePlanExplainProbe &probe) {
    const QString upper = planText.toUpper();
    if (upper.contains(QLatin1String("SEQ SCAN")) ||
        upper.contains(QLatin1String("FULL TABLE SCAN")) ||
        upper.contains(QLatin1String("TABLE ACCESS FULL")) ||
        upper.contains(QLatin1String("TABLE SCAN")) ||
        upper.contains(QLatin1String("CLUSTERED INDEX SCAN")) ||
        upper.contains(QLatin1String("TYPE=ALL")) ||
        upper.contains(QLatin1String("TYPE: ALL")) ||
        (upper.contains(QLatin1String("SCAN ")) && !upper.contains(QLatin1String("USING INDEX")) &&
         !upper.contains(QLatin1String("USING COVERING INDEX")))) {
        probe.fullTableScan = true;
    }
    if (upper.contains(QLatin1String("LOCK")) &&
        (upper.contains(QLatin1String("EXCLUSIVE")) || upper.contains(QLatin1String("TABLE")) ||
         upper.contains(QLatin1String("WAIT")))) {
        probe.lockWaitRisk = true;
    }
    static const QRegularExpression rowsRe(QStringLiteral("\\brows\\s*[=:]\\s*(\\d+)"),
                                           QRegularExpression::CaseInsensitiveOption);
    const auto rm = rowsRe.match(planText);
    if (rm.hasMatch()) {
        bool ok = false;
        const qint64 parsed = rm.captured(1).toLongLong(&ok);
        if (ok)
            probe.estimatedRows = std::max(probe.estimatedRows, parsed);
    }
    static const QRegularExpression costRe(QStringLiteral("\\bcost\\s*[=:]\\s*(?:\\d+(?:\\.\\d+)?\\.\\.)?(\\d+(?:\\.\\d+)?)"),
                                           QRegularExpression::CaseInsensitiveOption);
    const auto cm = costRe.match(planText);
    if (cm.hasMatch()) {
        bool ok = false;
        const double parsed = cm.captured(1).toDouble(&ok);
        if (ok)
            probe.estimatedCost = std::max(probe.estimatedCost, parsed);
    }
}

std::optional<SemanticNode> resolveGraphNode(const SemanticGraph &graph,
                                             const QString &profileId,
                                             const QString &database,
                                             const QString &schema,
                                             const CatalogDependencyReference &ref) {
    const QString objName = ref.object.trimmed();
    if (objName.isEmpty())
        return std::nullopt;
    const QString db = ref.database.trimmed().isEmpty() ? database.trimmed() : ref.database.trimmed();
    const QString sch = ref.schema.trimmed().isEmpty() ? schema.trimmed() : ref.schema.trimmed();

    QVector<EntityKind> candidates;
    if (ref.functionCall || ref.procedureCall) {
        candidates.append(EntityKind::Routine);
    } else {
        candidates.append(EntityKind::Table);
        candidates.append(EntityKind::View);
        candidates.append(EntityKind::MaterializedView);
    }
    for (int i = 0; i < int(candidates.size()); ++i) {
        EntityId id;
        id.profileId = profileId;
        id.database = db;
        id.schema = sch;
        id.kind = candidates.at(i);
        id.name = objName;
        if (auto found = graph.findNode(id))
            return found;
        if (!db.isEmpty()) {
            EntityId noDb = id;
            noDb.database.clear();
            if (auto found = graph.findNode(noDb))
                return found;
        }
    }
    return std::nullopt;
}

void mergeImpactReport(SemanticImpactReport &dst,
                       const SemanticImpactReport &src,
                       QSet<QString> &seenKeys) {
    dst.graphRevision = std::max(dst.graphRevision, src.graphRevision);
    dst.truncated = dst.truncated || src.truncated;
    for (int i = 0; i < int(src.affected.size()); ++i) {
        const SemanticImpactEntry &e = src.affected.at(i);
        const QString key = e.entity.canonicalKey();
        if (seenKeys.contains(key))
            continue;
        seenKeys.insert(key);
        if (e.relationKind == SemanticEdgeKind::ForeignKey)
            ++dst.foreignKeyCount;
        else if (e.relationKind == SemanticEdgeKind::ScriptReference || e.entity.kind == EntityKind::Script)
            ++dst.scriptCount;
        else if (e.entity.kind == EntityKind::View || e.entity.kind == EntityKind::MaterializedView)
            ++dst.viewCount;
        else if (e.entity.kind == EntityKind::Routine || e.entity.kind == EntityKind::Trigger)
            ++dst.routineCount;
        dst.affected.append(e);
    }
}

void buildRollbackSkeleton(const QStringList &statements, ChangePlan &plan) {
    static const QRegularExpression createTableRe(
        QStringLiteral("^\\s*CREATE\\s+(?:TEMP(?:ORARY)?\\s+)?TABLE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression createIndexRe(
        QStringLiteral("^\\s*CREATE\\s+(?:UNIQUE\\s+)?INDEX\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression createViewRe(
        QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:TEMP(?:ORARY)?\\s+)?(?:MATERIALIZED\\s+)?VIEW\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression alterAddColRe(
        QStringLiteral("^\\s*ALTER\\s+TABLE\\s+(?:IF\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)\\s+ADD\\s+(?:COLUMN\\s+)?(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z0-9_\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);

    QStringList rollbackLines;
    bool hasIrreversible = false;
    bool hasDml = false;
    bool hasMutatingOrDdl = false;

    for (int i = 0; i < int(statements.size()); ++i) {
        const QString &stmt = statements.at(i);
        const QString kw = leadingKeyword(stmt);
        if (kw == QLatin1String("DROP") || kw == QLatin1String("TRUNCATE")) {
            hasIrreversible = true;
            hasMutatingOrDdl = true;
            continue;
        }
        if (isDmlKeyword(kw)) {
            hasDml = true;
            hasMutatingOrDdl = true;
            continue;
        }
        if (kw == QLatin1String("CREATE")) {
            hasMutatingOrDdl = true;
            if (const auto m = createTableRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("DROP TABLE IF EXISTS %1;").arg(m.captured(1)));
            } else if (const auto m = createIndexRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("DROP INDEX IF EXISTS %1;").arg(m.captured(1)));
            } else if (const auto m = createViewRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("DROP VIEW IF EXISTS %1;").arg(m.captured(1)));
            }
            continue;
        }
        if (kw == QLatin1String("ALTER")) {
            hasMutatingOrDdl = true;
            if (const auto m = alterAddColRe.match(stmt); m.hasMatch()) {
                rollbackLines.append(QStringLiteral("ALTER TABLE %1 DROP COLUMN %2;").arg(m.captured(1), m.captured(2)));
            } else {
                hasIrreversible = true;
            }
        }
    }

    if (hasIrreversible) {
        plan.rollbackReversible = false;
        plan.rollbackSql = rollbackLines.join(QLatin1Char('\n'));
        plan.rollbackNote = QStringLiteral("Contains irreversible DDL statement(s); capture a backup or snapshot before applying.");
    } else if (!rollbackLines.isEmpty()) {
        plan.rollbackReversible = true;
        plan.rollbackSql = rollbackLines.join(QLatin1Char('\n'));
        plan.rollbackNote = hasDml
                                ? QStringLiteral("Wrap DML in an explicit transaction and apply generated DDL rollback statements if needed.")
                                : QStringLiteral("Deterministic rollback SQL generated.");
    } else if (hasDml) {
        plan.rollbackReversible = true;
        plan.rollbackNote = QStringLiteral("Wrap DML in an explicit transaction (BEGIN ... ROLLBACK/COMMIT) to revert before commit.");
    } else if (!hasMutatingOrDdl) {
        plan.rollbackReversible = true;
        plan.rollbackNote = QStringLiteral("Read-only statement; no rollback required.");
    }
}

} // namespace

QString changePlanVerdictKey(ChangePlanVerdict verdict) {
    if (verdict == ChangePlanVerdict::Ready)
        return QStringLiteral("ready");
    if (verdict == ChangePlanVerdict::NeedsApproval)
        return QStringLiteral("needs_approval");
    return QStringLiteral("blocked");
}

int ChangePlan::errorCount() const {
    int count = 0;
    for (int i = 0; i < int(diagnostics.size()); ++i) {
        if (diagnostics.at(i).severity == ChangePlanDiagSeverity::Error)
            ++count;
    }
    return count;
}

int ChangePlan::warningCount() const {
    int count = 0;
    for (int i = 0; i < int(diagnostics.size()); ++i) {
        if (diagnostics.at(i).severity == ChangePlanDiagSeverity::Warning)
            ++count;
    }
    return count;
}

QJsonObject ChangePlanExplainProbe::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("attempted"), attempted);
    obj.insert(QStringLiteral("succeeded"), succeeded);
    obj.insert(QStringLiteral("fullTableScan"), fullTableScan);
    obj.insert(QStringLiteral("lockWaitRisk"), lockWaitRisk);
    if (estimatedRows >= 0)
        obj.insert(QStringLiteral("estimatedRows"), double(estimatedRows));
    if (estimatedCost >= 0.0)
        obj.insert(QStringLiteral("estimatedCost"), estimatedCost);
    if (!explainSql.isEmpty())
        obj.insert(QStringLiteral("explainSql"), explainSql);
    if (!summary.isEmpty())
        obj.insert(QStringLiteral("summary"), summary);
    if (!error.isEmpty())
        obj.insert(QStringLiteral("error"), error);
    return obj;
}

QJsonObject ChangePlan::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("sql"), sql);
    obj.insert(QStringLiteral("driver"), databaseKindKey(driver));
    obj.insert(QStringLiteral("statementCount"), statementCount);
    obj.insert(QStringLiteral("verdict"), changePlanVerdictKey(verdict));
    obj.insert(QStringLiteral("riskTier"), capabilityRiskTierKey(riskTier));
    obj.insert(QStringLiteral("compilerPassed"), compilerPassed);
    obj.insert(QStringLiteral("semanticPassed"), semanticPassed);
    obj.insert(QStringLiteral("policyAllowed"), policyAllowed);
    obj.insert(QStringLiteral("requiresApproval"), requiresApproval);
    if (!policyReason.isEmpty())
        obj.insert(QStringLiteral("policyReason"), policyReason);
    obj.insert(QStringLiteral("targetObjects"), QJsonArray::fromStringList(targetObjects));

    QJsonArray diagArr;
    for (int i = 0; i < int(diagnostics.size()); ++i) {
        const ChangePlanDiagnostic &d = diagnostics.at(i);
        QJsonObject dObj;
        dObj.insert(QStringLiteral("stage"), d.stage);
        dObj.insert(QStringLiteral("severity"), severityKey(d.severity));
        dObj.insert(QStringLiteral("statementIndex"), d.statementIndex);
        dObj.insert(QStringLiteral("byteOffset"), d.byteOffset);
        dObj.insert(QStringLiteral("message"), d.message);
        diagArr.append(dObj);
    }
    obj.insert(QStringLiteral("diagnostics"), diagArr);

    QJsonObject impactObj;
    impactObj.insert(QStringLiteral("graphRevision"), double(impact.graphRevision));
    impactObj.insert(QStringLiteral("totalAffected"), impact.totalAffected());
    impactObj.insert(QStringLiteral("foreignKeyCount"), impact.foreignKeyCount);
    impactObj.insert(QStringLiteral("viewCount"), impact.viewCount);
    impactObj.insert(QStringLiteral("routineCount"), impact.routineCount);
    impactObj.insert(QStringLiteral("scriptCount"), impact.scriptCount);
    impactObj.insert(QStringLiteral("truncated"), impact.truncated);
    obj.insert(QStringLiteral("impact"), impactObj);

    QJsonObject safetyObj;
    safetyObj.insert(QStringLiteral("touchesSensitiveData"), touchesSensitiveData);
    safetyObj.insert(QStringLiteral("highestPiiRisk"), sensitivityKey(highestPiiRisk));
    safetyObj.insert(QStringLiteral("largeTableLockRisk"), largeTableLockRisk);
    if (maxTouchedTableBytes >= 0)
        safetyObj.insert(QStringLiteral("maxTouchedTableBytes"), double(maxTouchedTableBytes));
    if (maxTouchedTableRows >= 0)
        safetyObj.insert(QStringLiteral("maxTouchedTableRows"), double(maxTouchedTableRows));
    obj.insert(QStringLiteral("safety"), safetyObj);
    if (explainProbe.attempted)
        obj.insert(QStringLiteral("explainProbe"), explainProbe.toJson());

    QJsonObject rollbackObj;
    rollbackObj.insert(QStringLiteral("reversible"), rollbackReversible);
    if (!rollbackSql.isEmpty())
        rollbackObj.insert(QStringLiteral("sql"), rollbackSql);
    if (!rollbackNote.isEmpty())
        rollbackObj.insert(QStringLiteral("note"), rollbackNote);
    obj.insert(QStringLiteral("rollback"), rollbackObj);
    return obj;
}

ChangePlan verifyChangePlan(const ChangePlanRequest &request) {
    ChangePlan plan;
    plan.sql = request.sql.trimmed();
    plan.driver = request.driver;

    if (plan.sql.isEmpty()) {
        plan.compilerPassed = false;
        plan.policyAllowed = false;
        plan.verdict = ChangePlanVerdict::Blocked;
        pushDiag(plan, QStringLiteral("compiler"), ChangePlanDiagSeverity::Error, 0, 0,
                 QStringLiteral("SQL proposal is empty."));
        return plan;
    }

    // Stage 1: Deterministic SQL compilation + optimizer linting.
    const QByteArray utf8 = plan.sql.toUtf8();
    const std::string_view sv(utf8.constData(), std::size_t(utf8.size()));
    const sql::Dialect lexDialect = scriptDialect(request.driver);
    const auto spans = sql::splitStatements(sv, lexDialect);
    const auto compilerDialect = compilerDialectFor(request.driver);

    QStringList statementTexts;
    bool hasDdl = false;
    bool hasCreateOnly = true;
    for (int i = 0; i < int(spans.size()); ++i) {
        const auto stmtView = sql::statementSource(sv, spans.at(i), lexDialect);
        const QString stmtText = QString::fromUtf8(stmtView.data(), int(stmtView.size())).trimmed();
        if (stmtText.isEmpty())
            continue;
        statementTexts.append(stmtText);
        const QString kw = leadingKeyword(stmtText);
        if (isDdlKeyword(kw))
            hasDdl = true;
        if (kw != QLatin1String("CREATE"))
            hasCreateOnly = false;

        if (!compilerDialect.has_value())
            continue;
        auto compilation = sql::compiler::compile(*compilerDialect, stmtText.toStdString());
        if (!compilation)
            continue;
        for (int d = 0; d < int(compilation->diagnostics.size()); ++d) {
            const auto &cd = compilation->diagnostics.at(std::size_t(d));
            const ChangePlanDiagSeverity sev = mapCompilerSeverity(cd.severity);
            if (sev == ChangePlanDiagSeverity::Error)
                plan.compilerPassed = false;
            pushDiag(plan,
                     QStringLiteral("compiler"),
                     sev,
                     int(statementTexts.size()) - 1,
                     int(cd.range.begin),
                     QString::fromStdString(cd.message));
        }
        if (compilation->ok()) {
            const auto lintDiags = sql::optimizer::lintSql(*compilerDialect, stmtText.toStdString(), *compilation);
            for (int d = 0; d < int(lintDiags.size()); ++d) {
                const auto &ld = lintDiags.at(std::size_t(d));
                const ChangePlanDiagSeverity sev = (ld.severity == sql::compiler::DiagnosticSeverity::Error)
                                                       ? ChangePlanDiagSeverity::Warning
                                                       : mapCompilerSeverity(ld.severity);
                pushDiag(plan,
                         QStringLiteral("linter"),
                         sev,
                         int(statementTexts.size()) - 1,
                         int(ld.range.begin),
                         QString::fromStdString(ld.message));
            }
        }
    }
    plan.statementCount = int(statementTexts.size());

    // Stage 2: SemanticGraph entity existence, downstream impact, PII governance, and lock risk.
    auto refs = extractCatalogDependencyReferences(plan.sql, request.driver, request.schema);
    static const QRegularExpression ddlTargetRe(
        QStringLiteral("^\\s*(?:DROP|TRUNCATE|ALTER)\\s+(?:TABLE|VIEW|MATERIALIZED\\s+VIEW)\\s+(?:IF\\s+EXISTS\\s+)?([A-Za-z0-9_.\"`\\[\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    for (int s = 0; s < int(statementTexts.size()); ++s) {
        const auto m = ddlTargetRe.match(statementTexts.at(s));
        if (!m.hasMatch())
            continue;
        QString raw = m.captured(1).trimmed();
        raw.remove(QLatin1Char('"'));
        raw.remove(QLatin1Char('`'));
        raw.remove(QLatin1Char('['));
        raw.remove(QLatin1Char(']'));
        const QStringList parts = raw.split(QLatin1Char('.'), Qt::SkipEmptyParts);
        if (parts.isEmpty())
            continue;
        CatalogDependencyReference ddlRef;
        if (parts.size() >= 3) {
            ddlRef.database = parts.at(parts.size() - 3);
            ddlRef.schema = parts.at(parts.size() - 2);
            ddlRef.object = parts.at(parts.size() - 1);
        } else if (parts.size() == 2) {
            ddlRef.schema = parts.at(0);
            ddlRef.object = parts.at(1);
        } else {
            ddlRef.schema = request.schema;
            ddlRef.object = parts.at(0);
        }
        refs.append(ddlRef);
    }
    QSet<QString> seenTargets;
    QSet<QString> seenImpactKeys;
    for (int i = 0; i < int(refs.size()); ++i) {
        const auto &ref = refs.at(i);
        const QString objName = ref.object.trimmed();
        if (objName.isEmpty())
            continue;
        const QString qualified = ref.schema.trimmed().isEmpty()
                                      ? objName
                                      : (ref.schema.trimmed() + QLatin1Char('.') + objName);
        if (!seenTargets.contains(qualified.toLower())) {
            seenTargets.insert(qualified.toLower());
            plan.targetObjects.append(qualified);
        }

        if (!request.semanticGraph)
            continue;
        const auto node = resolveGraphNode(*request.semanticGraph,
                                           request.profileId,
                                           request.database,
                                           request.schema,
                                           ref);
        if (!node.has_value()) {
            if (request.verifyObjectsExistInGraph &&
                request.semanticGraph->nodeCount() > 0 &&
                !hasCreateOnly) {
                plan.semanticPassed = false;
                pushDiag(plan, QStringLiteral("semantic_graph"), ChangePlanDiagSeverity::Error, 0, 0,
                         QStringLiteral("Referenced object not found in SemanticGraph: %1").arg(qualified));
            }
            continue;
        }

        if (node->governance.present) {
            if (int(node->governance.highestRisk) > int(plan.highestPiiRisk))
                plan.highestPiiRisk = node->governance.highestRisk;
            if (int(node->governance.highestRisk) >= int(GovernanceSensitivity::High)) {
                plan.touchesSensitiveData = true;
                pushDiag(plan, QStringLiteral("semantic_graph"), ChangePlanDiagSeverity::Warning, 0, 0,
                         QStringLiteral("Target touches sensitive data (%1): %2")
                             .arg(sensitivityKey(node->governance.highestRisk), qualified));
            }
        }

        if (node->storage.present) {
            plan.maxTouchedTableBytes = std::max(plan.maxTouchedTableBytes, node->storage.totalBytes);
            plan.maxTouchedTableRows = std::max(plan.maxTouchedTableRows, node->storage.estimatedRows);
            if (hasDdl &&
                (node->storage.estimatedRows >= kLargeTableRowsThreshold ||
                 node->storage.totalBytes >= kLargeTableBytesThreshold)) {
                plan.largeTableLockRisk = true;
                pushDiag(plan, QStringLiteral("semantic_graph"), ChangePlanDiagSeverity::Warning, 0, 0,
                         QStringLiteral("DDL targets a large table with potential lock risk: %1").arg(qualified));
            }
        }

        if (hasDdl) {
            const SemanticImpactReport subImpact = computeSemanticDropImpact(*request.semanticGraph, node->id, 3, 64);
            mergeImpactReport(plan.impact, subImpact, seenImpactKeys);
        }
    }

    // Stage 2.5: Optional live read-only EXPLAIN / lock-risk probe.
    if (request.liveExplainProbe && plan.compilerPassed && !statementTexts.isEmpty()) {
        QString probeTarget;
        for (int s = 0; s < int(statementTexts.size()); ++s) {
            const QString kw = leadingKeyword(statementTexts.at(s));
            if (isExplainableKeyword(kw)) {
                probeTarget = statementTexts.at(s);
                break;
            }
        }
        if (!probeTarget.isEmpty()) {
            plan.explainProbe = request.liveExplainProbe(request.driver, probeTarget);
            plan.explainProbe.attempted = true;
            if (plan.explainProbe.succeeded) {
                const QString targetKw = leadingKeyword(probeTarget);
                if (plan.explainProbe.estimatedRows >= 0) {
                    plan.maxTouchedTableRows = std::max(plan.maxTouchedTableRows,
                                                        plan.explainProbe.estimatedRows);
                }
                if (plan.explainProbe.fullTableScan) {
                    pushDiag(plan, QStringLiteral("explain"), ChangePlanDiagSeverity::Warning, 0, 0,
                             QStringLiteral("EXPLAIN detected a full table scan."));
                }
                if (plan.explainProbe.estimatedRows >= kLargeTableRowsThreshold) {
                    pushDiag(plan, QStringLiteral("explain"), ChangePlanDiagSeverity::Warning, 0, 0,
                             QStringLiteral("EXPLAIN estimated high row count: %1")
                                 .arg(plan.explainProbe.estimatedRows));
                }
                if (plan.explainProbe.lockWaitRisk ||
                    (isDmlKeyword(targetKw) && plan.explainProbe.fullTableScan &&
                     plan.maxTouchedTableRows >= kLargeTableRowsThreshold)) {
                    plan.largeTableLockRisk = true;
                    pushDiag(plan, QStringLiteral("explain"), ChangePlanDiagSeverity::Warning, 0, 0,
                             QStringLiteral("EXPLAIN flagged potential lock-wait risk on large write target."));
                }
            } else if (!plan.explainProbe.error.trimmed().isEmpty()) {
                pushDiag(plan, QStringLiteral("explain"), ChangePlanDiagSeverity::Info, 0, 0,
                         QStringLiteral("EXPLAIN probe skipped: %1").arg(plan.explainProbe.error.trimmed()));
            }
        }
    }

    // Stage 3: Risk classification & unified CapabilityCatalog policy gate.
    const AgentSqlRiskAssessment risk = assessAgentSqlWriteRisk(request.driver, plan.sql);
    if (risk.level == AgentSqlWriteRisk::HighRiskWrite ||
        plan.largeTableLockRisk ||
        (hasDdl && plan.impact.totalAffected() > 0)) {
        plan.riskTier = CapabilityRiskTier::Destructive;
    } else if (risk.level == AgentSqlWriteRisk::LowWrite || hasDdl) {
        plan.riskTier = CapabilityRiskTier::Mutating;
    } else {
        plan.riskTier = CapabilityRiskTier::ReadOnly;
    }

    CapabilitySpec spec;
    spec.id = (plan.riskTier == CapabilityRiskTier::ReadOnly)
                  ? QStringLiteral("quesail_query")
                  : QStringLiteral("quesail_execute");
    spec.category = (plan.riskTier == CapabilityRiskTier::ReadOnly)
                        ? QStringLiteral("query")
                        : QStringLiteral("execution");
    spec.riskTier = plan.riskTier;
    spec.requiresApproval = risk.requiresConfirmation || (plan.riskTier == CapabilityRiskTier::Destructive);

    const CapabilityPolicyDecision decision =
        CapabilityCatalog::evaluatePolicy(spec,
                                          request.permission,
                                          request.requireWriteConfirmation,
                                          request.isProduction);
    plan.policyAllowed = decision.allowed;
    plan.requiresApproval = decision.requiresApproval;
    plan.policyReason = decision.reason;
    if (!decision.allowed && !decision.reason.isEmpty()) {
        pushDiag(plan, QStringLiteral("policy"), ChangePlanDiagSeverity::Error, 0, 0, decision.reason);
    }

    if (!plan.compilerPassed || !plan.semanticPassed || !plan.policyAllowed)
        plan.verdict = ChangePlanVerdict::Blocked;
    else if (plan.requiresApproval)
        plan.verdict = ChangePlanVerdict::NeedsApproval;
    else
        plan.verdict = ChangePlanVerdict::Ready;

    // Stage 4: Deterministic rollback skeleton.
    buildRollbackSkeleton(statementTexts, plan);
    return plan;
}

ChangePlanExplainProbe runLiveExplainProbe(Database &db,
                                           DatabaseKind driver,
                                           const QString &statementSql) {
    ChangePlanExplainProbe probe;
    probe.attempted = true;
    const QString stmt = statementSql.trimmed();
    const QString kw = leadingKeyword(stmt);
    if (stmt.isEmpty() || !isExplainableKeyword(kw)) {
        probe.error = QStringLiteral("Statement kind does not support read-only EXPLAIN.");
        return probe;
    }
    const QString explainSql = buildExplainSqlForDriver(driver, stmt);
    if (explainSql.isEmpty()) {
        probe.error = QStringLiteral("Dialect does not expose a side-effect-free EXPLAIN statement.");
        return probe;
    }
    probe.explainSql = explainSql;
    QueryLimits limits;
    limits.maxRows = 128;
    limits.maxCellBytes = 8192;
    limits.maxBytes = 512 * 1024;
    try {
        const QueryResult res = db.execute(explainSql, limits, cancellation());
        if (!res.error.trimmed().isEmpty()) {
            probe.error = res.error.trimmed();
            return probe;
        }
        QStringList lines;
        for (int r = 0; r < int(res.rows.size()); ++r) {
            const auto &row = res.rows.at(r);
            QStringList cells;
            for (int c = 0; c < int(row.size()); ++c) {
                const QString cellText = row.at(c).toString().trimmed();
                if (!cellText.isEmpty())
                    cells.append(cellText);
            }
            if (!cells.isEmpty())
                lines.append(cells.join(QStringLiteral(" | ")));
        }
        const QString fullText = lines.join(QLatin1Char('\n'));
        parseExplainResultText(fullText, probe);
        probe.succeeded = true;
        probe.summary = lines.isEmpty()
                            ? QStringLiteral("EXPLAIN returned no rows.")
                            : lines.mid(0, std::min(6, int(lines.size()))).join(QStringLiteral("\n"));
    } catch (const std::exception &ex) {
        probe.error = QString::fromUtf8(ex.what());
    } catch (...) {
        probe.error = QStringLiteral("Unexpected error during read-only EXPLAIN probe.");
    }
    return probe;
}

QString formatChangePlanRepairFeedback(const ChangePlan &failedPlan) {
    QStringList lines;
    lines.append(QStringLiteral("The proposed %1 SQL failed deterministic verification. Fix every issue below and return only valid SQL:")
                     .arg(databaseKindKey(failedPlan.driver)));
    for (int i = 0; i < int(failedPlan.diagnostics.size()); ++i) {
        const auto &d = failedPlan.diagnostics.at(i);
        if (d.severity == ChangePlanDiagSeverity::Info)
            continue;
        lines.append(QStringLiteral("- [%1/%2] %3")
                         .arg(d.stage, severityKey(d.severity), d.message));
    }
    if (!failedPlan.sql.trimmed().isEmpty()) {
        lines.append(QStringLiteral("Original SQL:\n%1").arg(failedPlan.sql.trimmed()));
    }
    return lines.join(QLatin1Char('\n'));
}

ChangePlanRepairResult verifyAndRepairChangePlan(const ChangePlanRequest &request,
                                                 const ChangePlanRepairCallback &repairFn,
                                                 int maxRepairRounds) {
    ChangePlanRepairResult out;
    ChangePlanRequest currentReq = request;
    ChangePlan current = verifyChangePlan(currentReq);
    out.history.append(current);

    const int maxRounds = qBound(0, maxRepairRounds, 3);
    while ((!current.compilerPassed || !current.semanticPassed) &&
           out.repairAttempts < maxRounds &&
           repairFn) {
        const auto nextSqlOpt = repairFn(current, out.repairAttempts + 1);
        if (!nextSqlOpt.has_value())
            break;
        const QString nextSql = nextSqlOpt->trimmed();
        if (nextSql.isEmpty() || nextSql == current.sql)
            break;
        ++out.repairAttempts;
        currentReq.sql = nextSql;
        current = verifyChangePlan(currentReq);
        out.history.append(current);
        if (current.compilerPassed && current.semanticPassed) {
            out.repaired = true;
            break;
        }
    }

    out.finalPlan = std::move(current);
    return out;
}

} // namespace quesail
