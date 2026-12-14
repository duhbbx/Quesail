#include "quesail/migration_memory.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ai_rag_advisor.hpp"
#include "quesail/pii_masking.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

constexpr int kMaxAttemptsPerObject = 20;
constexpr int kMaxChatHistoryMessages = 60;
constexpr int kMaxSqlPreviewChars = 480;

QString safeTaskIdSlug(const QString &taskId) {
    QString out;
    out.reserve(taskId.size());
    for (const QChar ch : taskId.trimmed()) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_'))
            out.append(ch);
        else
            out.append(QLatin1Char('_'));
    }
    return out;
}

QString nowIsoUtc() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

QString truncatePreview(const QString &text, int maxChars) {
    if (text.size() <= maxChars)
        return text;
    return text.left(maxChars);
}

QJsonArray toJsonArray(const QStringList &items) {
    QJsonArray arr;
    for (const QString &s : items)
        arr.append(s);
    return arr;
}

QStringList fromJsonStringArray(const QJsonArray &arr) {
    QStringList out;
    out.reserve(arr.size());
    for (const auto &v : arr)
        out.append(v.toString());
    return out;
}

QString sanitizeSensitiveFieldText(const QString &raw) {
    // Strip explicit password assignments or credential URLs if accidentally present in errors/messages.
    QString out = raw;
    static const QRegularExpression pwdUrlRe(QStringLiteral("(://[^:/@\\s]+:)[^@\\s]+(@)"));
    out.replace(pwdUrlRe, QStringLiteral("\\1***\\2"));
    static const QRegularExpression kvSecretRe(
        QStringLiteral("(?i)\\b(password|passwd|pwd|secret|api_key|apikey)\\s*=\\s*(['\"]?)[^'\"\\s;]+\\2"));
    out.replace(kvSecretRe, QStringLiteral("\\1=***"));
    return out;
}

QJsonObject decisionToJson(const MigrationMemoryDecision &d) {
    QJsonObject o;
    o.insert(QStringLiteral("id"), d.id);
    o.insert(QStringLiteral("scope"), d.scope);
    o.insert(QStringLiteral("decision"), d.decision);
    o.insert(QStringLiteral("rationale"), sanitizeSensitiveFieldText(d.rationale));
    o.insert(QStringLiteral("createdAt"), d.createdAt);
    o.insert(QStringLiteral("pinned"), d.pinned);
    return o;
}

MigrationMemoryDecision decisionFromJson(const QJsonObject &o) {
    MigrationMemoryDecision d;
    d.id = o.value(QStringLiteral("id")).toString();
    d.scope = o.value(QStringLiteral("scope")).toString();
    d.decision = o.value(QStringLiteral("decision")).toString();
    d.rationale = o.value(QStringLiteral("rationale")).toString();
    d.createdAt = o.value(QStringLiteral("createdAt")).toString();
    d.pinned = o.value(QStringLiteral("pinned")).toBool(false);
    return d;
}

QJsonObject verifiedRuleToJson(const MigrationVerifiedRule &r) {
    QJsonObject o;
    o.insert(QStringLiteral("ruleId"), r.ruleId);
    o.insert(QStringLiteral("phase"), r.phase);
    o.insert(QStringLiteral("errorCode"), r.errorCode);
    o.insert(QStringLiteral("errorSignature"), r.errorSignature);
    o.insert(QStringLiteral("errorCategory"), static_cast<int>(r.errorCategory));
    o.insert(QStringLiteral("sourcePattern"), r.sourcePattern);
    o.insert(QStringLiteral("targetPattern"), r.targetPattern);
    o.insert(QStringLiteral("rationale"), sanitizeSensitiveFieldText(r.rationale));
    o.insert(QStringLiteral("regexMode"), r.regexMode);
    o.insert(QStringLiteral("verifiedObjectKeys"), toJsonArray(r.verifiedObjectKeys));
    o.insert(QStringLiteral("hitCount"), r.hitCount);
    o.insert(QStringLiteral("updatedAt"), r.updatedAt);
    o.insert(QStringLiteral("enabled"), r.enabled);
    return o;
}

MigrationVerifiedRule verifiedRuleFromJson(const QJsonObject &o) {
    MigrationVerifiedRule r;
    r.ruleId = o.value(QStringLiteral("ruleId")).toString();
    r.phase = o.value(QStringLiteral("phase")).toString();
    r.errorCode = o.value(QStringLiteral("errorCode")).toString();
    r.errorSignature = o.value(QStringLiteral("errorSignature")).toString();
    r.errorCategory = static_cast<MigrationErrorCategory>(o.value(QStringLiteral("errorCategory")).toInt(0));
    r.sourcePattern = o.value(QStringLiteral("sourcePattern")).toString();
    r.targetPattern = o.value(QStringLiteral("targetPattern")).toString();
    r.rationale = o.value(QStringLiteral("rationale")).toString();
    r.regexMode = o.value(QStringLiteral("regexMode")).toBool(false);
    r.verifiedObjectKeys = fromJsonStringArray(o.value(QStringLiteral("verifiedObjectKeys")).toArray());
    r.hitCount = o.value(QStringLiteral("hitCount")).toInt(0);
    r.updatedAt = o.value(QStringLiteral("updatedAt")).toString();
    r.enabled = o.value(QStringLiteral("enabled")).toBool(true);
    return r;
}

QJsonObject attemptToJson(const MigrationAttemptEntry &a) {
    QJsonObject o;
    o.insert(QStringLiteral("attempt"), a.attempt);
    o.insert(QStringLiteral("timestamp"), a.timestamp);
    o.insert(QStringLiteral("stepId"), a.stepId);
    o.insert(QStringLiteral("phase"), static_cast<int>(a.phase));
    o.insert(QStringLiteral("errorCategory"), static_cast<int>(a.errorCategory));
    o.insert(QStringLiteral("errorCode"), a.errorCode);
    o.insert(QStringLiteral("errorMessage"), sanitizeSensitiveFieldText(a.errorMessage));
    o.insert(QStringLiteral("triedSqlHash"), a.triedSqlHash);
    o.insert(QStringLiteral("triedSqlPreview"), truncatePreview(sanitizeSensitiveFieldText(a.triedSqlPreview), kMaxSqlPreviewChars));
    o.insert(QStringLiteral("outcome"), a.outcome);
    o.insert(QStringLiteral("rejectedHypothesis"), sanitizeSensitiveFieldText(a.rejectedHypothesis));
    return o;
}

MigrationAttemptEntry attemptFromJson(const QJsonObject &o) {
    MigrationAttemptEntry a;
    a.attempt = o.value(QStringLiteral("attempt")).toInt(1);
    a.timestamp = o.value(QStringLiteral("timestamp")).toString();
    a.stepId = o.value(QStringLiteral("stepId")).toString();
    a.phase = static_cast<MigrationPhase>(o.value(QStringLiteral("phase")).toInt(0));
    a.errorCategory = static_cast<MigrationErrorCategory>(o.value(QStringLiteral("errorCategory")).toInt(0));
    a.errorCode = o.value(QStringLiteral("errorCode")).toString();
    a.errorMessage = o.value(QStringLiteral("errorMessage")).toString();
    a.triedSqlHash = o.value(QStringLiteral("triedSqlHash")).toString();
    a.triedSqlPreview = o.value(QStringLiteral("triedSqlPreview")).toString();
    a.outcome = o.value(QStringLiteral("outcome")).toString();
    a.rejectedHypothesis = o.value(QStringLiteral("rejectedHypothesis")).toString();
    return a;
}

int estimateApproxTokens(const QString &text) {
    if (text.isEmpty())
        return 0;
    // Rough CJK + Latin hybrid estimate (~3 chars per token on mixed SQL/Chinese prose)
    return qMax(1, static_cast<int>((text.size() + 2) / 3));
}

QStringList findObjectDdlHints(const MigrationTaskPlan *plan, const QString &objectKey) {
    if (!plan || objectKey.isEmpty())
        return {};

    SchemaRagIndex rag;
    const MigrationObjectPlan *targetObj = nullptr;
    const TableSubObjectPlan *targetSub = nullptr;
    for (const auto &obj : plan->objects) {
        if (obj.objectKey == objectKey)
            targetObj = &obj;
        for (const auto &sub : obj.subObjects) {
            if (sub.objectKey == objectKey) {
                targetSub = &sub;
                targetObj = &obj;
            }
        }
        if (obj.kind == MigrationObjectKind::Table || obj.kind == MigrationObjectKind::View) {
            SchemaRagEntry e;
            e.schema = obj.schema;
            e.tableName = obj.name;
            e.qualifiedName = obj.schema.isEmpty() ? obj.name : QStringLiteral("%1.%2").arg(obj.schema, obj.name);
            e.comment = obj.incompatibilityReason;
            for (const auto &col : obj.tablePlan.columnMappings)
                e.columns.append(QStringLiteral("%1 %2").arg(col.columnName, col.targetType));
            e.foreignKeyTargets = obj.dependsOn;
            rag.addTable(e);
        }
    }

    QStringList relatedTerms;
    if (targetObj) {
        relatedTerms << targetObj->name << targetObj->dependsOn << targetObj->referencedBy;
    }
    if (targetSub)
        relatedTerms << targetSub->name << targetSub->tableName;

    const QString query = relatedTerms.join(QLatin1Char(' ')).trimmed();
    if (query.isEmpty() || rag.size() == 0)
        return {};

    const QVector<SchemaRagHit> hits = rag.search(query, 6);
    QStringList lines;
    for (const auto &hit : hits) {
        lines.append(QStringLiteral("- %1 (%2)")
                         .arg(hit.entry.qualifiedName,
                              hit.entry.columns.mid(0, 10).join(QStringLiteral(", "))));
    }
    return lines;
}

} // namespace

QString migrationAiAutonomyModeKey(MigrationAiAutonomyMode mode) {
    switch (mode) {
    case MigrationAiAutonomyMode::Advisory:
        return QStringLiteral("advisory");
    case MigrationAiAutonomyMode::Copilot:
        return QStringLiteral("copilot");
    case MigrationAiAutonomyMode::GuardedAutoHeal:
        return QStringLiteral("guarded_auto_heal");
    }
    return QStringLiteral("guarded_auto_heal");
}

QString migrationAiAutonomyModeLabel(MigrationAiAutonomyMode mode) {
    switch (mode) {
    case MigrationAiAutonomyMode::Advisory:
        return quesail::trText(QStringLiteral("仅分析建议 (L0)"));
    case MigrationAiAutonomyMode::Copilot:
        return quesail::trText(QStringLiteral("半自动确认 (L1)"));
    case MigrationAiAutonomyMode::GuardedAutoHeal:
        return quesail::trText(QStringLiteral("受控自动修复 (L2 · 默认)"));
    }
    return quesail::trText(QStringLiteral("受控自动修复 (L2 · 默认)"));
}

MigrationAiAutonomyMode migrationAiAutonomyModeFromKey(const QString &key) {
    const QString norm = key.trimmed().toLower();
    if (norm == QLatin1String("advisory") || norm == QLatin1String("l0"))
        return MigrationAiAutonomyMode::Advisory;
    if (norm == QLatin1String("copilot") || norm == QLatin1String("l1"))
        return MigrationAiAutonomyMode::Copilot;
    return MigrationAiAutonomyMode::GuardedAutoHeal;
}

QString migrationMemoryFilePath(const QString &taskDir, const QString &taskId) {
    return QDir(taskDir).filePath(safeTaskIdSlug(taskId) + QStringLiteral(".memory.json"));
}

bool saveMigrationMemory(const QString &taskDir, const MigrationTaskMemory &memory, QString *errorOut) {
    if (taskDir.trimmed().isEmpty() || memory.taskId.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("无效的记忆目录或任务 ID");
        return false;
    }

    QDir dir(taskDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建迁移记忆目录：%1")).arg(taskDir);
        return false;
    }

    QJsonObject l1Obj;
    l1Obj.insert(QStringLiteral("sourceDriver"), databaseKindKey(memory.l1Facts.sourceDriver));
    l1Obj.insert(QStringLiteral("targetDriver"), databaseKindKey(memory.l1Facts.targetDriver));
    l1Obj.insert(QStringLiteral("sourceVersion"), memory.l1Facts.sourceVersion);
    l1Obj.insert(QStringLiteral("targetVersion"), memory.l1Facts.targetVersion);
    l1Obj.insert(QStringLiteral("sourceCharset"), memory.l1Facts.sourceCharset);
    l1Obj.insert(QStringLiteral("targetCharset"), memory.l1Facts.targetCharset);
    l1Obj.insert(QStringLiteral("identifierCasePolicy"), identifierCasePolicyKey(memory.l1Facts.identifierCasePolicy));
    l1Obj.insert(QStringLiteral("caseSensitiveMatching"), memory.l1Facts.caseSensitiveMatching);
    l1Obj.insert(QStringLiteral("lengthPolicySummary"), memory.l1Facts.lengthPolicySummary);

    QJsonObject mappingsObj;
    for (auto it = memory.l1Facts.schemaMappings.cbegin(); it != memory.l1Facts.schemaMappings.cend(); ++it)
        mappingsObj.insert(it.key(), it.value());
    l1Obj.insert(QStringLiteral("schemaMappings"), mappingsObj);

    QJsonArray decisionsArr;
    for (const auto &d : memory.l1Facts.confirmedDecisions)
        decisionsArr.append(decisionToJson(d));
    l1Obj.insert(QStringLiteral("confirmedDecisions"), decisionsArr);

    QJsonArray l2Arr;
    for (const auto &r : memory.l2VerifiedRules)
        l2Arr.append(verifiedRuleToJson(r));

    QJsonObject l3Obj;
    for (auto it = memory.l3Attempts.cbegin(); it != memory.l3Attempts.cend(); ++it) {
        QJsonArray arr;
        const auto &entries = it.value();
        const int start = qMax(0, static_cast<int>(entries.size()) - kMaxAttemptsPerObject);
        for (int i = start; i < entries.size(); ++i)
            arr.append(attemptToJson(entries.at(i)));
        l3Obj.insert(it.key(), arr);
    }

    QJsonArray chatArr;
    const int chatStart = qMax(0, static_cast<int>(memory.chatHistory.size()) - kMaxChatHistoryMessages);
    for (int i = chatStart; i < memory.chatHistory.size(); ++i) {
        const auto &m = memory.chatHistory.at(i);
        QJsonObject mo;
        mo.insert(QStringLiteral("role"), m.role);
        mo.insert(QStringLiteral("timestamp"), m.timestamp);
        mo.insert(QStringLiteral("stage"), m.stage);
        mo.insert(QStringLiteral("objectKey"), m.objectKey);
        mo.insert(QStringLiteral("text"), sanitizeSensitiveFieldText(m.text));
        chatArr.append(mo);
    }

    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"), memory.schemaVersion > 0 ? memory.schemaVersion : 1);
    root.insert(QStringLiteral("taskId"), memory.taskId);
    root.insert(QStringLiteral("updatedAt"), memory.updatedAt.isEmpty() ? nowIsoUtc() : memory.updatedAt);
    root.insert(QStringLiteral("autonomyMode"), migrationAiAutonomyModeKey(memory.autonomyMode));
    root.insert(QStringLiteral("maxAutoRetryRounds"), qBound(1, memory.maxAutoRetryRounds, 3));
    root.insert(QStringLiteral("allowSampleInspect"), memory.allowSampleInspect);
    root.insert(QStringLiteral("archivedReadOnly"), memory.archivedReadOnly);
    root.insert(QStringLiteral("l1Facts"), l1Obj);
    root.insert(QStringLiteral("l2VerifiedRules"), l2Arr);
    root.insert(QStringLiteral("l3Attempts"), l3Obj);
    root.insert(QStringLiteral("chatHistory"), chatArr);

    QSaveFile file(migrationMemoryFilePath(taskDir, memory.taskId));
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size() || !file.commit()) {
        if (errorOut)
            *errorOut = file.errorString();
        file.cancelWriting();
        return false;
    }
    return true;
}

bool loadMigrationMemory(const QString &taskDir, const QString &taskId, MigrationTaskMemory &out) {
    out = MigrationTaskMemory{};
    out.taskId = taskId;
    if (taskDir.trimmed().isEmpty() || taskId.trimmed().isEmpty())
        return false;

    QFile file(migrationMemoryFilePath(taskDir, taskId));
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return false;

    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        return false;

    const QJsonObject root = doc.object();
    out.schemaVersion = root.value(QStringLiteral("schemaVersion")).toInt(1);
    out.taskId = root.value(QStringLiteral("taskId")).toString(taskId);
    out.updatedAt = root.value(QStringLiteral("updatedAt")).toString();
    out.autonomyMode = migrationAiAutonomyModeFromKey(root.value(QStringLiteral("autonomyMode")).toString());
    out.maxAutoRetryRounds = qBound(1, root.value(QStringLiteral("maxAutoRetryRounds")).toInt(2), 3);
    out.allowSampleInspect = root.value(QStringLiteral("allowSampleInspect")).toBool(false);
    out.archivedReadOnly = root.value(QStringLiteral("archivedReadOnly")).toBool(false);

    const QJsonObject l1Obj = root.value(QStringLiteral("l1Facts")).toObject();
    out.l1Facts.sourceDriver = databaseKindFromKey(l1Obj.value(QStringLiteral("sourceDriver")).toString());
    out.l1Facts.targetDriver = databaseKindFromKey(l1Obj.value(QStringLiteral("targetDriver")).toString());
    out.l1Facts.sourceVersion = l1Obj.value(QStringLiteral("sourceVersion")).toString();
    out.l1Facts.targetVersion = l1Obj.value(QStringLiteral("targetVersion")).toString();
    out.l1Facts.sourceCharset = l1Obj.value(QStringLiteral("sourceCharset")).toString();
    out.l1Facts.targetCharset = l1Obj.value(QStringLiteral("targetCharset")).toString();
    out.l1Facts.identifierCasePolicy = identifierCasePolicyFromKey(
        l1Obj.value(QStringLiteral("identifierCasePolicy")).toString());
    out.l1Facts.caseSensitiveMatching = l1Obj.value(QStringLiteral("caseSensitiveMatching")).toBool(false);
    out.l1Facts.lengthPolicySummary = l1Obj.value(QStringLiteral("lengthPolicySummary")).toString();

    const QJsonObject mapObj = l1Obj.value(QStringLiteral("schemaMappings")).toObject();
    for (auto it = mapObj.constBegin(); it != mapObj.constEnd(); ++it)
        out.l1Facts.schemaMappings.insert(it.key(), it.value().toString());

    for (const auto &v : l1Obj.value(QStringLiteral("confirmedDecisions")).toArray()) {
        if (v.isObject())
            out.l1Facts.confirmedDecisions.push_back(decisionFromJson(v.toObject()));
    }

    for (const auto &v : root.value(QStringLiteral("l2VerifiedRules")).toArray()) {
        if (v.isObject())
            out.l2VerifiedRules.push_back(verifiedRuleFromJson(v.toObject()));
    }

    const QJsonObject l3Obj = root.value(QStringLiteral("l3Attempts")).toObject();
    for (auto it = l3Obj.constBegin(); it != l3Obj.constEnd(); ++it) {
        QVector<MigrationAttemptEntry> entries;
        for (const auto &v : it.value().toArray()) {
            if (v.isObject())
                entries.push_back(attemptFromJson(v.toObject()));
        }
        if (!entries.isEmpty())
            out.l3Attempts.insert(it.key(), std::move(entries));
    }

    for (const auto &v : root.value(QStringLiteral("chatHistory")).toArray()) {
        if (!v.isObject())
            continue;
        const QJsonObject mo = v.toObject();
        MigrationCopilotMessage m;
        m.role = mo.value(QStringLiteral("role")).toString();
        m.timestamp = mo.value(QStringLiteral("timestamp")).toString();
        m.stage = mo.value(QStringLiteral("stage")).toString();
        m.objectKey = mo.value(QStringLiteral("objectKey")).toString();
        m.text = mo.value(QStringLiteral("text")).toString();
        out.chatHistory.push_back(std::move(m));
    }
    return true;
}

bool deleteMigrationMemory(const QString &taskDir, const QString &taskId) {
    if (taskDir.trimmed().isEmpty() || taskId.trimmed().isEmpty())
        return false;
    return QFile::remove(migrationMemoryFilePath(taskDir, taskId));
}

QString computeMigrationSqlHash(const QString &sql) {
    QString normalized = sql;
    static const QRegularExpression wsRe(QStringLiteral("\\s+"));
    normalized.replace(wsRe, QStringLiteral(" "));
    normalized = normalized.trimmed();
    return QString::fromLatin1(
        QCryptographicHash::hash(normalized.toUtf8(), QCryptographicHash::Sha256).toHex());
}

void syncMigrationMemoryL1(MigrationTaskMemory &memory, const MigrationTaskRecord &task,
                           const MigrationTaskPlan *plan) {
    if (!task.taskId.trimmed().isEmpty())
        memory.taskId = task.taskId.trimmed();
    if (memory.archivedReadOnly)
        return;

    if (task.sourceDriver != DatabaseKind::Unknown)
        memory.l1Facts.sourceDriver = task.sourceDriver;
    if (task.targetDriver != DatabaseKind::Unknown)
        memory.l1Facts.targetDriver = task.targetDriver;
    if (!task.sourcePortrait.version.trimmed().isEmpty())
        memory.l1Facts.sourceVersion = task.sourcePortrait.version.trimmed();
    if (!task.sourcePortrait.charset.trimmed().isEmpty())
        memory.l1Facts.sourceCharset = task.sourcePortrait.charset.trimmed();
    if (!task.targetPortrait.charset.trimmed().isEmpty())
        memory.l1Facts.targetCharset = task.targetPortrait.charset.trimmed();
    if (!task.report.sourceVersion.trimmed().isEmpty())
        memory.l1Facts.sourceVersion = task.report.sourceVersion.trimmed();
    if (!task.report.targetVersion.trimmed().isEmpty())
        memory.l1Facts.targetVersion = task.report.targetVersion.trimmed();

    memory.l1Facts.identifierCasePolicy = task.options.identifierCasePolicy;
    memory.l1Facts.caseSensitiveMatching = task.options.caseSensitiveMatching;

    if (!task.targetSchema.trimmed().isEmpty()) {
        for (const QString &srcSchema : task.sourceSchemas) {
            if (!srcSchema.trimmed().isEmpty())
                memory.l1Facts.schemaMappings.insert(srcSchema.trimmed(), task.targetSchema.trimmed());
        }
    } else if (plan && !plan->targetSchema.trimmed().isEmpty()) {
        for (const QString &srcSchema : plan->sourceSchemas) {
            if (!srcSchema.trimmed().isEmpty())
                memory.l1Facts.schemaMappings.insert(srcSchema.trimmed(), plan->targetSchema.trimmed());
        }
    }

    memory.l1Facts.lengthPolicySummary =
        QStringLiteral("%1x, min=%2, maxBeforeText=%3, autoText=%4, widenChar=%5")
            .arg(task.lengthPolicy.charLengthMultiplier, 0, 'f', 2)
            .arg(task.lengthPolicy.minVarcharLength)
            .arg(task.lengthPolicy.maxVarcharBeforeText)
            .arg(task.lengthPolicy.promoteOverLimitToText ? QStringLiteral("on") : QStringLiteral("off"))
            .arg(task.lengthPolicy.widenCharToVarchar ? QStringLiteral("on") : QStringLiteral("off"));

    if (task.status == MigrationTaskStatus::Archived)
        memory.archivedReadOnly = true;
    memory.updatedAt = nowIsoUtc();
}

void upsertMemoryDecision(MigrationTaskMemory &memory, const MigrationMemoryDecision &decision) {
    if (memory.archivedReadOnly || decision.decision.trimmed().isEmpty())
        return;

    MigrationMemoryDecision clean = decision;
    if (clean.id.trimmed().isEmpty())
        clean.id = QStringLiteral("dec_%1").arg(memory.l1Facts.confirmedDecisions.size() + 1);
    if (clean.createdAt.trimmed().isEmpty())
        clean.createdAt = nowIsoUtc();

    for (auto &existing : memory.l1Facts.confirmedDecisions) {
        if (existing.id == clean.id) {
            existing = std::move(clean);
            memory.updatedAt = nowIsoUtc();
            return;
        }
    }
    memory.l1Facts.confirmedDecisions.push_back(std::move(clean));
    memory.updatedAt = nowIsoUtc();
}

bool removeMemoryDecision(MigrationTaskMemory &memory, const QString &decisionId) {
    if (memory.archivedReadOnly)
        return false;
    for (int i = 0; i < memory.l1Facts.confirmedDecisions.size(); ++i) {
        if (memory.l1Facts.confirmedDecisions[i].id == decisionId) {
            memory.l1Facts.confirmedDecisions.removeAt(i);
            memory.updatedAt = nowIsoUtc();
            return true;
        }
    }
    return false;
}

void recordVerifiedRewriteRule(MigrationTaskMemory &memory, const MigrationVerifiedRule &rule,
                               const QString &verifiedObjectKey) {
    if (memory.archivedReadOnly || rule.sourcePattern.trimmed().isEmpty())
        return;

    MigrationVerifiedRule clean = rule;
    if (clean.ruleId.trimmed().isEmpty()) {
        clean.ruleId = QStringLiteral("rule_%1").arg(
            computeMigrationSqlHash(clean.errorSignature + QLatin1Char('|') + clean.sourcePattern).left(12));
    }
    if (clean.updatedAt.trimmed().isEmpty())
        clean.updatedAt = nowIsoUtc();
    if (!verifiedObjectKey.trimmed().isEmpty() && !clean.verifiedObjectKeys.contains(verifiedObjectKey))
        clean.verifiedObjectKeys.append(verifiedObjectKey);
    if (clean.hitCount <= 0)
        clean.hitCount = 1;

    for (auto &existing : memory.l2VerifiedRules) {
        const bool sameId = existing.ruleId == clean.ruleId;
        const bool samePattern = existing.sourcePattern == clean.sourcePattern &&
                                 existing.targetPattern == clean.targetPattern &&
                                 existing.regexMode == clean.regexMode;
        if (sameId || samePattern) {
            existing.targetPattern = clean.targetPattern;
            existing.rationale = clean.rationale.isEmpty() ? existing.rationale : clean.rationale;
            if (existing.errorSignature.isEmpty())
                existing.errorSignature = clean.errorSignature;
            if (!verifiedObjectKey.trimmed().isEmpty() && !existing.verifiedObjectKeys.contains(verifiedObjectKey))
                existing.verifiedObjectKeys.append(verifiedObjectKey);
            existing.hitCount += 1;
            existing.enabled = true;
            existing.updatedAt = nowIsoUtc();
            memory.updatedAt = existing.updatedAt;
            return;
        }
    }

    memory.l2VerifiedRules.push_back(std::move(clean));
    memory.updatedAt = nowIsoUtc();
}

bool setVerifiedRuleEnabled(MigrationTaskMemory &memory, const QString &ruleId, bool enabled) {
    if (memory.archivedReadOnly)
        return false;
    for (auto &r : memory.l2VerifiedRules) {
        if (r.ruleId == ruleId) {
            r.enabled = enabled;
            r.updatedAt = nowIsoUtc();
            memory.updatedAt = r.updatedAt;
            return true;
        }
    }
    return false;
}

bool removeVerifiedRule(MigrationTaskMemory &memory, const QString &ruleId) {
    if (memory.archivedReadOnly)
        return false;
    for (int i = 0; i < memory.l2VerifiedRules.size(); ++i) {
        if (memory.l2VerifiedRules[i].ruleId == ruleId) {
            memory.l2VerifiedRules.removeAt(i);
            memory.updatedAt = nowIsoUtc();
            return true;
        }
    }
    return false;
}

void recordMigrationAttempt(MigrationTaskMemory &memory, const QString &objectKey, MigrationAttemptEntry entry) {
    if (memory.archivedReadOnly || objectKey.trimmed().isEmpty())
        return;

    auto &list = memory.l3Attempts[objectKey];
    if (entry.attempt <= 0)
        entry.attempt = static_cast<int>(list.size()) + 1;
    if (entry.timestamp.trimmed().isEmpty())
        entry.timestamp = nowIsoUtc();
    if (entry.triedSqlHash.trimmed().isEmpty() && !entry.triedSqlPreview.trimmed().isEmpty())
        entry.triedSqlHash = computeMigrationSqlHash(entry.triedSqlPreview);
    entry.triedSqlPreview = truncatePreview(entry.triedSqlPreview, kMaxSqlPreviewChars);

    list.push_back(std::move(entry));
    while (list.size() > kMaxAttemptsPerObject)
        list.removeFirst();
    memory.updatedAt = nowIsoUtc();
}

bool hasTriedMigrationSql(const MigrationTaskMemory &memory, const QString &objectKey, const QString &candidateSql) {
    const auto it = memory.l3Attempts.constFind(objectKey);
    if (it == memory.l3Attempts.cend() || candidateSql.trimmed().isEmpty())
        return false;
    const QString hash = computeMigrationSqlHash(candidateSql);
    for (const auto &entry : it.value()) {
        if (entry.triedSqlHash == hash &&
            (entry.outcome == QLatin1String("failed") || entry.outcome == QLatin1String("rejected_by_guard"))) {
            return true;
        }
    }
    return false;
}

void appendCopilotMessage(MigrationTaskMemory &memory, const MigrationCopilotMessage &msg) {
    if (memory.archivedReadOnly || msg.text.trimmed().isEmpty())
        return;
    MigrationCopilotMessage clean = msg;
    if (clean.timestamp.trimmed().isEmpty())
        clean.timestamp = nowIsoUtc();
    memory.chatHistory.push_back(std::move(clean));
    while (memory.chatHistory.size() > kMaxChatHistoryMessages)
        memory.chatHistory.removeFirst();
    memory.updatedAt = nowIsoUtc();
}

std::optional<MigrationVerifiedRule> findMatchingVerifiedRule(const MigrationTaskMemory &memory,
                                                              const QString &errorSignature,
                                                              MigrationErrorCategory category,
                                                              const QString &phase,
                                                              const QString &candidateText) {
    const MigrationVerifiedRule *best = nullptr;
    int bestScore = -1;

    for (const auto &rule : memory.l2VerifiedRules) {
        if (!rule.enabled || rule.sourcePattern.trimmed().isEmpty())
            continue;
        bool patternApplies = false;
        if (rule.regexMode) {
            const QRegularExpression re(rule.sourcePattern, QRegularExpression::CaseInsensitiveOption);
            patternApplies = re.isValid() && re.match(candidateText).hasMatch();
        } else {
            patternApplies = candidateText.contains(rule.sourcePattern, Qt::CaseInsensitive);
        }
        if (!patternApplies)
            continue;

        int score = rule.hitCount;
        if (!errorSignature.isEmpty() && rule.errorSignature == errorSignature)
            score += 1000;
        if (!phase.isEmpty() && rule.phase.compare(phase, Qt::CaseInsensitive) == 0)
            score += 100;
        if (rule.errorCategory == category)
            score += 50;

        if (score > bestScore) {
            bestScore = score;
            best = &rule;
        }
    }

    if (best)
        return *best;
    return std::nullopt;
}

QString applyVerifiedRewriteRule(const MigrationVerifiedRule &rule, const QString &ddl, bool *changedOut) {
    if (changedOut)
        *changedOut = false;
    if (!rule.enabled || rule.sourcePattern.trimmed().isEmpty())
        return ddl;

    QString out = ddl;
    if (rule.regexMode) {
        const QRegularExpression re(rule.sourcePattern, QRegularExpression::CaseInsensitiveOption);
        if (re.isValid())
            out.replace(re, rule.targetPattern);
    } else {
        out.replace(rule.sourcePattern, rule.targetPattern, Qt::CaseInsensitive);
    }
    if (changedOut)
        *changedOut = (out != ddl);
    return out;
}

MigrationContextAssembly buildMigrationPromptContext(const MigrationTaskMemory &memory,
                                                     const QString &stage,
                                                     const QString &objectKey,
                                                     const MigrationTaskPlan *plan,
                                                     int tokenBudget,
                                                     const MigrationDialectKnowledgeBase *kb) {
    MigrationContextAssembly res;
    const int budgetChars = qMax(1200, tokenBudget * 3);

    // 1. Fixed L1 header (~25% budget)
    QStringList l1Lines;
    l1Lines << QStringLiteral("[L1 任务全局事实]");
    l1Lines << quesail::trText(QStringLiteral("- 任务 ID: %1 | 当前阶段: %2 | 自主模式: %3 (自动修复上限 %4 轮)"))
                   .arg(memory.taskId, stage.isEmpty() ? QStringLiteral("通用") : stage,
                        migrationAiAutonomyModeLabel(memory.autonomyMode))
                   .arg(memory.maxAutoRetryRounds);
    l1Lines << quesail::trText(QStringLiteral("- 源库: %1 %2 (字符集: %3) -> 目标库: %4 %5 (字符集: %6)"))
                   .arg(databaseKindName(memory.l1Facts.sourceDriver),
                        memory.l1Facts.sourceVersion,
                        memory.l1Facts.sourceCharset.isEmpty() ? QStringLiteral("未知") : memory.l1Facts.sourceCharset,
                        databaseKindName(memory.l1Facts.targetDriver),
                        memory.l1Facts.targetVersion,
                        memory.l1Facts.targetCharset.isEmpty() ? QStringLiteral("未知") : memory.l1Facts.targetCharset);
    if (!memory.l1Facts.schemaMappings.isEmpty()) {
        QStringList maps;
        for (auto it = memory.l1Facts.schemaMappings.cbegin(); it != memory.l1Facts.schemaMappings.cend(); ++it)
            maps.append(QStringLiteral("%1->%2").arg(it.key(), it.value()));
        l1Lines << quesail::trText(QStringLiteral("- Schema 映射: %1")).arg(maps.join(QStringLiteral(", ")));
    }
    if (!memory.l1Facts.lengthPolicySummary.isEmpty())
        l1Lines << quesail::trText(QStringLiteral("- 字段长度策略: %1")).arg(memory.l1Facts.lengthPolicySummary);
    l1Lines << quesail::trText(QStringLiteral("- 大小写策略: %1 | 精确匹配: %2"))
                   .arg(identifierCasePolicyLabel(memory.l1Facts.identifierCasePolicy),
                        memory.l1Facts.caseSensitiveMatching ? QStringLiteral("是") : QStringLiteral("否"));
    for (const auto &dec : memory.l1Facts.confirmedDecisions) {
        l1Lines << quesail::trText(QStringLiteral("- 决策[%1](%2): %3 — %4")).arg(dec.id, dec.scope, dec.decision, dec.rationale);
        res.referencedMemoryIds.append(dec.id);
    }

    QString prompt = l1Lines.join(QLatin1Char('\n'));

    // 2. Targeted Schema RAG context
    const QStringList ragLines = findObjectDdlHints(plan, objectKey);
    if (!ragLines.isEmpty()) {
        const QString ragBlock = quesail::trText(QStringLiteral("\n\n[关联 Schema 依赖检索]\n%1"))
                                     .arg(ragLines.join(QLatin1Char('\n')));
        if (prompt.size() + ragBlock.size() <= budgetChars)
            prompt += ragBlock;
    }

    // 3. L2 verified rewrite rules (newest / highest hits first)
    if (!memory.l2VerifiedRules.isEmpty()) {
        QStringList l2Lines;
        l2Lines << QStringLiteral("\n\n[L2 已验证通过的改写经验]");
        int added = 0;
        for (int i = memory.l2VerifiedRules.size() - 1; i >= 0 && added < 10; --i) {
            const auto &r = memory.l2VerifiedRules.at(i);
            if (!r.enabled)
                continue;
            const QString line = quesail::trText(QStringLiteral("- [%1|%2|命中%3次] %4 => %5 (%6)"))
                                     .arg(r.ruleId, r.errorCode.isEmpty() ? r.phase : r.errorCode)
                                     .arg(r.hitCount)
                                     .arg(truncatePreview(r.sourcePattern, 120),
                                          truncatePreview(r.targetPattern, 120),
                                          r.rationale);
            if (prompt.size() + l2Lines.join(QLatin1Char('\n')).size() + line.size() > budgetChars)
                break;
            l2Lines.append(line);
            res.referencedMemoryIds.append(r.ruleId);
            ++added;
        }
        if (l2Lines.size() > 1)
            prompt += l2Lines.join(QLatin1Char('\n'));
    }

    // 4. L3 episodic attempts for current objectKey (prevent repeating failed solutions!)
    if (!objectKey.isEmpty() && memory.l3Attempts.contains(objectKey)) {
        const auto &entries = memory.l3Attempts.value(objectKey);
        QStringList l3Lines;
        l3Lines << quesail::trText(QStringLiteral("\n\n[L3 当前对象历史失败与排除方向 (%1)]")).arg(objectKey);
        const int start = qMax(0, static_cast<int>(entries.size()) - 6);
        for (int i = start; i < entries.size(); ++i) {
            const auto &a = entries.at(i);
            const QString line = quesail::trText(QStringLiteral("- 第%1次(%2): 报错=[%3] %4 | 排除假设=%5 | SQL摘要=%6"))
                                     .arg(a.attempt)
                                     .arg(a.outcome,
                                          a.errorCode.isEmpty() ? migrationErrorCategoryLabel(a.errorCategory) : a.errorCode,
                                          truncatePreview(a.errorMessage, 140),
                                          a.rejectedHypothesis.isEmpty() ? QStringLiteral("相同 SQL 不可重试") : a.rejectedHypothesis,
                                          truncatePreview(a.triedSqlPreview, 120));
            if (prompt.size() + l3Lines.join(QLatin1Char('\n')).size() + line.size() > budgetChars)
                break;
            l3Lines.append(line);
            res.referencedMemoryIds.append(QStringLiteral("%1#attempt%2").arg(objectKey).arg(a.attempt));
        }
        if (l3Lines.size() > 1)
            prompt += l3Lines.join(QLatin1Char('\n'));
    }

    // 5. L4 Cross-Task Desensitized Dialect Knowledge Base (prior knowledge)
    if (kb) {
        const auto kbRules = queryKnowledgeBaseRulesForDialects(
            *kb, memory.l1Facts.sourceDriver, memory.l1Facts.targetDriver, true);
        if (!kbRules.isEmpty()) {
            QStringList l4Lines;
            l4Lines << QStringLiteral("\n\n[L4 跨任务方言知识库先验]");
            int added = 0;
            for (const auto &r : kbRules) {
                if (added >= 8)
                    break;
                const QString line = quesail::trText(QStringLiteral("- [%1|%2|验证%3次] %4 => %5 (%6)"))
                                         .arg(r.kbRuleId, r.errorCode.isEmpty() ? r.phase : r.errorCode)
                                         .arg(r.verifiedCount)
                                         .arg(truncatePreview(r.sourcePattern, 120),
                                              truncatePreview(r.targetPattern, 120),
                                              r.rationale);
                if (prompt.size() + l4Lines.join(QLatin1Char('\n')).size() + line.size() > budgetChars)
                    break;
                l4Lines.append(line);
                res.referencedMemoryIds.append(r.kbRuleId);
                ++added;
            }
            if (l4Lines.size() > 1)
                prompt += l4Lines.join(QLatin1Char('\n'));
        }
    }

    if (prompt.size() > budgetChars)
        prompt = prompt.left(budgetChars);

    res.formattedPrompt = prompt;
    res.estimatedTokens = estimateApproxTokens(prompt);
    return res;
}

namespace {

bool isSqlCommonKeywordOrFormatToken(const QString &tok) {
    static const QSet<QString> kKeep = {
        QStringLiteral("TABLE"), QStringLiteral("VIEW"), QStringLiteral("INDEX"),
        QStringLiteral("TRIGGER"), QStringLiteral("SEQUENCE"), QStringLiteral("PROCEDURE"),
        QStringLiteral("FUNCTION"), QStringLiteral("SELECT"), QStringLiteral("FROM"),
        QStringLiteral("WHERE"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"),
        QStringLiteral("DELETE"), QStringLiteral("CREATE"), QStringLiteral("ALTER"),
        QStringLiteral("DROP"), QStringLiteral("DEFAULT"), QStringLiteral("SYSDATE"),
        QStringLiteral("GETDATE"), QStringLiteral("NOW"), QStringLiteral("NULL"),
        QStringLiteral("NOT"), QStringLiteral("INT"), QStringLiteral("VARCHAR"),
        QStringLiteral("DATETIME"), QStringLiteral("TIMESTAMP"), QStringLiteral("DATE"),
        QStringLiteral("TEXT"), QStringLiteral("CLOB"), QStringLiteral("BLOB"),
        QStringLiteral("PRIMARY"), QStringLiteral("KEY"), QStringLiteral("FOREIGN"),
        QStringLiteral("CONSTRAINT"), QStringLiteral("NUMBER"), QStringLiteral("NUMERIC"),
        QStringLiteral("DECIMAL"), QStringLiteral("CHAR"), QStringLiteral("BOOLEAN")
    };
    return kKeep.contains(tok.trimmed().toUpper());
}

bool isSqlFormatSpecifierLiteral(const QString &inner) {
    static const QSet<QString> kFmt = {
        QStringLiteral("YYYY-MM-DD"), QStringLiteral("YYYY-MM-DD HH24:MI:SS"),
        QStringLiteral("YYYY-MM-DD HH:MI:SS"), QStringLiteral("HH24:MI:SS"),
        QStringLiteral("%Y-%m-%d"), QStringLiteral("%Y-%m-%d %H:%i:%s"),
        QStringLiteral("UTF8"), QStringLiteral("UTF8MB4"), QStringLiteral("GBK")
    };
    return inner.trimmed().isEmpty() || kFmt.contains(inner.trimmed().toUpper());
}

void replaceIdentifierWithPlaceholder(QString &text, const QString &ident, const QString &placeholder) {
    const QString clean = ident.trimmed();
    if (clean.size() < 3 || isSqlCommonKeywordOrFormatToken(clean))
        return;
    const QString esc = QRegularExpression::escape(clean);
    const QRegularExpression quotedRe(
        QStringLiteral("(?:\"%1\"|\\[%1\\]|`%1`)").arg(esc),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(quotedRe, placeholder);

    const QRegularExpression bareRe(
        QStringLiteral("(?<![A-Za-z0-9_])%1(?![A-Za-z0-9_])").arg(esc),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(bareRe, placeholder);
}

QJsonObject kbRuleToJson(const MigrationDialectKbRule &r) {
    QJsonObject o;
    o.insert(QStringLiteral("kbRuleId"), r.kbRuleId);
    o.insert(QStringLiteral("sourceDriver"), databaseKindKey(r.sourceDriver));
    o.insert(QStringLiteral("targetDriver"), databaseKindKey(r.targetDriver));
    o.insert(QStringLiteral("phase"), r.phase);
    o.insert(QStringLiteral("errorCode"), r.errorCode);
    o.insert(QStringLiteral("errorSignature"), r.errorSignature);
    o.insert(QStringLiteral("errorCategory"), static_cast<int>(r.errorCategory));
    o.insert(QStringLiteral("sourcePattern"), desensitizeTextForL4Rule(r.sourcePattern));
    o.insert(QStringLiteral("targetPattern"), desensitizeTextForL4Rule(r.targetPattern));
    o.insert(QStringLiteral("rationale"), desensitizeTextForL4Rule(r.rationale));
    o.insert(QStringLiteral("regexMode"), r.regexMode);
    o.insert(QStringLiteral("verifiedCount"), r.verifiedCount);
    o.insert(QStringLiteral("enabled"), r.enabled);
    o.insert(QStringLiteral("updatedAt"), r.updatedAt);
    return o;
}

MigrationDialectKbRule kbRuleFromJson(const QJsonObject &o) {
    MigrationDialectKbRule r;
    r.kbRuleId = o.value(QStringLiteral("kbRuleId")).toString();
    r.sourceDriver = databaseKindFromKey(o.value(QStringLiteral("sourceDriver")).toString());
    r.targetDriver = databaseKindFromKey(o.value(QStringLiteral("targetDriver")).toString());
    r.phase = o.value(QStringLiteral("phase")).toString();
    r.errorCode = o.value(QStringLiteral("errorCode")).toString();
    r.errorSignature = desensitizeTextForL4Rule(o.value(QStringLiteral("errorSignature")).toString());
    r.errorCategory = static_cast<MigrationErrorCategory>(o.value(QStringLiteral("errorCategory")).toInt(0));
    r.sourcePattern = desensitizeTextForL4Rule(o.value(QStringLiteral("sourcePattern")).toString());
    r.targetPattern = desensitizeTextForL4Rule(o.value(QStringLiteral("targetPattern")).toString());
    r.rationale = desensitizeTextForL4Rule(o.value(QStringLiteral("rationale")).toString());
    r.regexMode = o.value(QStringLiteral("regexMode")).toBool(false);
    r.verifiedCount = qMax(1, o.value(QStringLiteral("verifiedCount")).toInt(1));
    r.enabled = o.value(QStringLiteral("enabled")).toBool(true);
    r.updatedAt = o.value(QStringLiteral("updatedAt")).toString();
    return r;
}

bool writeKbJsonToFile(const QString &filePath, const MigrationDialectKnowledgeBase &kb, QString *errorOut) {
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("知识库文件路径为空");
        return false;
    }
    const QFileInfo fi(filePath);
    QDir().mkpath(fi.absolutePath());

    QJsonArray rulesArr;
    for (const auto &r : kb.rules)
        rulesArr.append(kbRuleToJson(r));

    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"), kb.schemaVersion > 0 ? kb.schemaVersion : 1);
    root.insert(QStringLiteral("updatedAt"), kb.updatedAt.isEmpty() ? nowIsoUtc() : kb.updatedAt);
    root.insert(QStringLiteral("rules"), rulesArr);

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (errorOut)
            *errorOut = file.errorString();
        file.cancelWriting();
        return false;
    }
    return true;
}

} // namespace

QString migrationKnowledgeBaseFilePath(const QString &dataDir) {
    return QDir(dataDir).filePath(QStringLiteral("migration_kb.json"));
}

QString desensitizeTextForL4Rule(const QString &text,
                                 const QStringList &knownSchemas,
                                 const QStringList &knownObjects) {
    if (text.isEmpty())
        return text;

    QString out = sanitizeSensitiveFieldText(text);

    // Strip token/secret patterns (e.g., token=..., sk-..., Bearer ...)
    static const QRegularExpression tokenKvRe(
        QStringLiteral("(?i)\\b(token|credential|private_key|access_key|secret_key)\\s*[:=]\\s*(['\"]?)[^'\"\\s;]+\\2"));
    out.replace(tokenKvRe, QStringLiteral("\\1=***"));
    static const QRegularExpression skPrefixRe(QStringLiteral("\\b(?:sk|pk|ak)-[A-Za-z0-9_-]{6,}\\b"));
    out.replace(skPrefixRe, QStringLiteral("<SECRET>"));
    static const QRegularExpression bearerRe(QStringLiteral("(?i)\\bBearer\\s+[A-Za-z0-9._-]{8,}"));
    out.replace(bearerRe, QStringLiteral("Bearer <SECRET>"));

    // Replace schema names first, then object/table names
    for (const QString &schema : knownSchemas)
        replaceIdentifierWithPlaceholder(out, schema, QStringLiteral("<SCHEMA>"));
    for (const QString &obj : knownObjects)
        replaceIdentifierWithPlaceholder(out, obj, QStringLiteral("<OBJECT>"));

    // Replace non-format single-quoted literals containing email, phone, token, or multi-char business strings
    static const QRegularExpression singleQuotedRe(QStringLiteral("'([^']{2,160})'"));
    QString rebuilt;
    rebuilt.reserve(out.size());
    int lastEnd = 0;
    auto it = singleQuotedRe.globalMatch(out);
    while (it.hasNext()) {
        const auto m = it.next();
        rebuilt.append(out.mid(lastEnd, m.capturedStart() - lastEnd));
        const QString inner = m.captured(1);
        const bool isSensitiveOrBusinessLiteral =
            !isSqlFormatSpecifierLiteral(inner) &&
            (inner.contains(QLatin1Char('@')) ||
             inner.contains(QLatin1Char('*')) ||
             inner.size() >= 4 ||
             QRegularExpression(QStringLiteral("\\d{4,}")).match(inner).hasMatch());
        rebuilt.append(isSensitiveOrBusinessLiteral ? QStringLiteral("'<LITERAL>'") : m.captured(0));
        lastEnd = m.capturedEnd();
    }
    rebuilt.append(out.mid(lastEnd));
    out = std::move(rebuilt);

    // Replace bare email addresses & long numeric sequences / phone numbers
    static const QRegularExpression emailRe(QStringLiteral("[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\\.[A-Za-z]{2,}"));
    out.replace(emailRe, QStringLiteral("<EMAIL>"));
    static const QRegularExpression longDigitsRe(QStringLiteral("\\b\\d{8,}\\b"));
    out.replace(longDigitsRe, QStringLiteral("<NUMBER>"));

    // Final PII safeguard sweep
    out = maskSqlOrTextForAi(out, defaultPiiMaskingConfig());
    return out;
}

MigrationDialectKbRule abstractL2RuleToL4KbRule(const MigrationVerifiedRule &l2Rule,
                                                DatabaseKind sourceDriver,
                                                DatabaseKind targetDriver,
                                                const QStringList &knownSchemas,
                                                const QStringList &knownObjects) {
    QStringList schemas = knownSchemas;
    QStringList objects = knownObjects;

    // Derive additional schema & object names from L2 verifiedObjectKeys (`kind:schema:name[:sub]`)
    for (const QString &key : l2Rule.verifiedObjectKeys) {
        const QStringList parts = key.split(QLatin1Char(':'), Qt::SkipEmptyParts);
        if (parts.size() >= 2 && !schemas.contains(parts.at(1)))
            schemas.append(parts.at(1));
        for (int i = 2; i < parts.size(); ++i) {
            if (!objects.contains(parts.at(i)))
                objects.append(parts.at(i));
        }
    }

    MigrationDialectKbRule kbRule;
    kbRule.sourceDriver = sourceDriver;
    kbRule.targetDriver = targetDriver;
    kbRule.phase = l2Rule.phase.trimmed().isEmpty() ? QStringLiteral("S4") : l2Rule.phase.trimmed();
    kbRule.errorCode = l2Rule.errorCode.trimmed();
    kbRule.errorSignature = desensitizeTextForL4Rule(l2Rule.errorSignature, schemas, objects);
    kbRule.errorCategory = l2Rule.errorCategory;
    kbRule.sourcePattern = desensitizeTextForL4Rule(l2Rule.sourcePattern, schemas, objects);
    kbRule.targetPattern = desensitizeTextForL4Rule(l2Rule.targetPattern, schemas, objects);
    kbRule.rationale = desensitizeTextForL4Rule(l2Rule.rationale, schemas, objects);
    kbRule.regexMode = l2Rule.regexMode;
    kbRule.verifiedCount = qMax(1, l2Rule.hitCount);
    kbRule.enabled = true;
    kbRule.updatedAt = nowIsoUtc();

    const QString sigInput = QStringLiteral("%1|%2|%3|%4")
                                 .arg(databaseKindKey(sourceDriver),
                                      databaseKindKey(targetDriver),
                                      kbRule.sourcePattern,
                                      kbRule.targetPattern);
    const QByteArray digest = QCryptographicHash::hash(sigInput.toUtf8(), QCryptographicHash::Sha256).toHex();
    kbRule.kbRuleId = QStringLiteral("kb_") + QString::fromLatin1(digest.left(8));
    return kbRule;
}

void upsertKnowledgeBaseRule(MigrationDialectKnowledgeBase &kb, const MigrationDialectKbRule &rule) {
    MigrationDialectKbRule clean = rule;
    clean.sourcePattern = desensitizeTextForL4Rule(clean.sourcePattern);
    clean.targetPattern = desensitizeTextForL4Rule(clean.targetPattern);
    clean.rationale = desensitizeTextForL4Rule(clean.rationale);
    clean.errorSignature = desensitizeTextForL4Rule(clean.errorSignature);
    if (clean.kbRuleId.trimmed().isEmpty()) {
        const QString sigInput = QStringLiteral("%1|%2|%3|%4")
                                     .arg(databaseKindKey(clean.sourceDriver),
                                          databaseKindKey(clean.targetDriver),
                                          clean.sourcePattern,
                                          clean.targetPattern);
        const QByteArray digest = QCryptographicHash::hash(sigInput.toUtf8(), QCryptographicHash::Sha256).toHex();
        clean.kbRuleId = QStringLiteral("kb_") + QString::fromLatin1(digest.left(8));
    }
    if (clean.updatedAt.trimmed().isEmpty())
        clean.updatedAt = nowIsoUtc();
    clean.verifiedCount = qMax(1, clean.verifiedCount);

    for (auto &existing : kb.rules) {
        const bool sameId = (existing.kbRuleId == clean.kbRuleId);
        const bool sameSemantic =
            (existing.sourceDriver == clean.sourceDriver &&
             existing.targetDriver == clean.targetDriver &&
             existing.regexMode == clean.regexMode &&
             existing.sourcePattern == clean.sourcePattern &&
             existing.targetPattern == clean.targetPattern);
        if (sameId || sameSemantic) {
            existing.verifiedCount = qMax(existing.verifiedCount + 1, clean.verifiedCount);
            if (!clean.rationale.trimmed().isEmpty())
                existing.rationale = clean.rationale;
            if (!clean.errorCode.trimmed().isEmpty())
                existing.errorCode = clean.errorCode;
            existing.updatedAt = nowIsoUtc();
            kb.updatedAt = existing.updatedAt;
            return;
        }
    }

    kb.rules.push_back(std::move(clean));
    kb.updatedAt = nowIsoUtc();
}

bool setKnowledgeBaseRuleEnabled(MigrationDialectKnowledgeBase &kb, const QString &kbRuleId, bool enabled) {
    for (auto &r : kb.rules) {
        if (r.kbRuleId == kbRuleId) {
            r.enabled = enabled;
            r.updatedAt = nowIsoUtc();
            kb.updatedAt = r.updatedAt;
            return true;
        }
    }
    return false;
}

bool removeKnowledgeBaseRule(MigrationDialectKnowledgeBase &kb, const QString &kbRuleId) {
    for (int i = 0; i < kb.rules.size(); ++i) {
        if (kb.rules.at(i).kbRuleId == kbRuleId) {
            kb.rules.removeAt(i);
            kb.updatedAt = nowIsoUtc();
            return true;
        }
    }
    return false;
}

QVector<MigrationDialectKbRule> queryKnowledgeBaseRulesForDialects(const MigrationDialectKnowledgeBase &kb,
                                                                   DatabaseKind sourceDriver,
                                                                   DatabaseKind targetDriver,
                                                                   bool enabledOnly) {
    QVector<MigrationDialectKbRule> matches;
    for (const auto &r : kb.rules) {
        if (enabledOnly && !r.enabled)
            continue;
        const bool srcOk = (r.sourceDriver == DatabaseKind::Unknown || sourceDriver == DatabaseKind::Unknown || r.sourceDriver == sourceDriver);
        const bool dstOk = (r.targetDriver == DatabaseKind::Unknown || targetDriver == DatabaseKind::Unknown || r.targetDriver == targetDriver);
        if (srcOk && dstOk)
            matches.push_back(r);
    }
    std::stable_sort(matches.begin(), matches.end(), [](const MigrationDialectKbRule &a, const MigrationDialectKbRule &b) {
        return a.verifiedCount > b.verifiedCount;
    });
    return matches;
}

int mountKnowledgeBaseRulesIntoTaskMemory(MigrationTaskMemory &memory,
                                          const MigrationDialectKnowledgeBase &kb,
                                          DatabaseKind sourceDriver,
                                          DatabaseKind targetDriver) {
    if (memory.archivedReadOnly)
        return 0;
    const auto matches = queryKnowledgeBaseRulesForDialects(kb, sourceDriver, targetDriver, true);
    int mounted = 0;
    for (const auto &kbRule : matches) {
        if (kbRule.sourcePattern.trimmed().isEmpty())
            continue;
        const QString mountedId = QStringLiteral("l4_") + kbRule.kbRuleId;
        bool exists = false;
        for (const auto &l2 : memory.l2VerifiedRules) {
            if (l2.ruleId == mountedId ||
                (l2.sourcePattern == kbRule.sourcePattern &&
                 l2.targetPattern == kbRule.targetPattern &&
                 l2.regexMode == kbRule.regexMode)) {
                exists = true;
                break;
            }
        }
        if (exists)
            continue;

        MigrationVerifiedRule mountedRule;
        mountedRule.ruleId = mountedId;
        mountedRule.phase = kbRule.phase.isEmpty() ? QStringLiteral("S4") : kbRule.phase;
        mountedRule.errorCode = kbRule.errorCode;
        mountedRule.errorSignature = kbRule.errorSignature;
        mountedRule.errorCategory = kbRule.errorCategory;
        mountedRule.sourcePattern = kbRule.sourcePattern;
        mountedRule.targetPattern = kbRule.targetPattern;
        mountedRule.rationale = quesail::trText(QStringLiteral("[L4 知识库] %1")).arg(kbRule.rationale);
        mountedRule.regexMode = kbRule.regexMode;
        mountedRule.hitCount = kbRule.verifiedCount;
        mountedRule.updatedAt = kbRule.updatedAt.isEmpty() ? nowIsoUtc() : kbRule.updatedAt;
        mountedRule.enabled = true;
        memory.l2VerifiedRules.push_back(std::move(mountedRule));
        ++mounted;
    }
    if (mounted > 0)
        memory.updatedAt = nowIsoUtc();
    return mounted;
}

bool saveMigrationKnowledgeBase(const QString &dataDir,
                                  const MigrationDialectKnowledgeBase &kb,
                                  QString *errorOut) {
    if (dataDir.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("工作区数据目录为空");
        return false;
    }
    return writeKbJsonToFile(migrationKnowledgeBaseFilePath(dataDir), kb, errorOut);
}

bool loadMigrationKnowledgeBase(const QString &dataDir, MigrationDialectKnowledgeBase &out) {
    out = MigrationDialectKnowledgeBase{};
    if (dataDir.trimmed().isEmpty())
        return false;
    QFile file(migrationKnowledgeBaseFilePath(dataDir));
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return false;

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;

    const QJsonObject root = doc.object();
    out.schemaVersion = root.value(QStringLiteral("schemaVersion")).toInt(1);
    out.updatedAt = root.value(QStringLiteral("updatedAt")).toString();
    for (const auto &v : root.value(QStringLiteral("rules")).toArray()) {
        if (v.isObject())
            out.rules.push_back(kbRuleFromJson(v.toObject()));
    }
    return true;
}

bool exportMigrationKnowledgeBaseToFile(const QString &filePath,
                                          const MigrationDialectKnowledgeBase &kb,
                                          QString *errorOut) {
    return writeKbJsonToFile(filePath, kb, errorOut);
}

bool importMigrationKnowledgeBaseFromFile(const QString &filePath,
                                            MigrationDialectKnowledgeBase &kb,
                                            int *importedCountOut,
                                            QString *errorOut) {
    if (importedCountOut)
        *importedCountOut = 0;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("知识库 JSON 格式无效：%1")).arg(err.errorString());
        return false;
    }
    const QJsonArray arr = doc.object().value(QStringLiteral("rules")).toArray();
    int imported = 0;
    for (const auto &v : arr) {
        if (!v.isObject())
            continue;
        MigrationDialectKbRule r = kbRuleFromJson(v.toObject());
        if (r.sourcePattern.trimmed().isEmpty())
            continue;
        upsertKnowledgeBaseRule(kb, r);
        ++imported;
    }
    if (importedCountOut)
        *importedCountOut = imported;
    return true;
}

} // namespace quesail
