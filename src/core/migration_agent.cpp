#include "quesail/migration_agent.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>

namespace quesail {
namespace {

QString nowUtcIso() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

QString stripSqlCommentsAndLiteralsForGuard(const QString &sql) {
    QString out;
    out.reserve(sql.size());
    const int n = sql.size();
    bool inSingle = false;
    bool inDouble = false;
    bool inBracket = false;
    for (int i = 0; i < n; ++i) {
        const QChar c = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();
        if (!inSingle && !inDouble && !inBracket && c == QLatin1Char('-') && next == QLatin1Char('-')) {
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (!inSingle && !inDouble && !inBracket && c == QLatin1Char('/') && next == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < n && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                ++i;
            if (i + 1 < n)
                ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('\'') && !inDouble && !inBracket) {
            if (inSingle && next == QLatin1Char('\'')) {
                ++i;
                continue;
            }
            inSingle = !inSingle;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('"') && !inSingle && !inBracket) {
            inDouble = !inDouble;
            out.append(c);
            continue;
        }
        if (c == QLatin1Char('[') && !inSingle && !inDouble) {
            inBracket = true;
            out.append(c);
            continue;
        }
        if (c == QLatin1Char(']') && inBracket) {
            inBracket = false;
            out.append(c);
            continue;
        }
        if (!inSingle)
            out.append(c);
    }
    return out;
}

bool hasExecutableSqlTokensLocal(const QString &ddl) {
    QString stripped = stripSqlCommentsAndLiteralsForGuard(ddl);
    stripped.remove(QLatin1Char(';'));
    return !stripped.trimmed().isEmpty();
}

QString unquoteIdentifierSimple(QString ident) {
    ident = ident.trimmed();
    while (ident.size() >= 2 &&
           ((ident.startsWith(QLatin1Char('"')) && ident.endsWith(QLatin1Char('"'))) ||
            (ident.startsWith(QLatin1Char('`')) && ident.endsWith(QLatin1Char('`'))) ||
            (ident.startsWith(QLatin1Char('[')) && ident.endsWith(QLatin1Char(']'))))) {
        ident = ident.mid(1, ident.size() - 2).trimmed();
    }
    return ident;
}

QString lastQualifiedIdentifierPart(const QString &expr) {
    const QStringList parts = expr.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    return parts.isEmpty() ? QString{} : unquoteIdentifierSimple(parts.last());
}

void locatePlanObjectMeta(const MigrationTaskPlan *plan,
                          const QString &objectKey,
                          const MigrationObjectPlan **objOut,
                          const TableSubObjectPlan **subOut,
                          ConversionDisposition &dispOut,
                          bool &allowAiOut,
                          QString &targetNameOut,
                          MigrationObjectKind &kindOut) {
    *objOut = nullptr;
    *subOut = nullptr;
    dispOut = ConversionDisposition::Equivalent;
    allowAiOut = true;
    targetNameOut.clear();
    kindOut = MigrationObjectKind::Table;
    if (!plan)
        return;

    for (const auto &obj : plan->objects) {
        if (obj.objectKey == objectKey) {
            *objOut = &obj;
            dispOut = obj.disposition;
            allowAiOut = obj.allowAiSuggestion;
            targetNameOut = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
            kindOut = obj.kind;
            return;
        }
        for (const auto &sub : obj.subObjects) {
            if (sub.objectKey == objectKey) {
                *objOut = &obj;
                *subOut = &sub;
                dispOut = sub.disposition;
                allowAiOut = sub.allowAiSuggestion;
                targetNameOut = sub.targetName.trimmed().isEmpty() ? sub.name : sub.targetName.trimmed();
                kindOut = sub.kind;
                return;
            }
        }
    }
}

bool locatePlanObjectMutable(MigrationTaskPlan &plan,
                             const QString &objectKey,
                             MigrationObjectPlan **objOut,
                             TableSubObjectPlan **subOut) {
    *objOut = nullptr;
    *subOut = nullptr;
    for (auto &obj : plan.objects) {
        if (obj.objectKey == objectKey) {
            *objOut = &obj;
            return true;
        }
        for (auto &sub : obj.subObjects) {
            if (sub.objectKey == objectKey) {
                *objOut = &obj;
                *subOut = &sub;
                return true;
            }
        }
    }
    return false;
}

void updateObjectDdlInPlan(MigrationTaskPlan &plan, const QString &objectKey, const QString &newDdl) {
    MigrationObjectPlan *obj = nullptr;
    TableSubObjectPlan *sub = nullptr;
    if (!locatePlanObjectMutable(plan, objectKey, &obj, &sub))
        return;
    if (sub) {
        sub->editedDdl = newDdl;
        sub->manuallyEdited = true;
        sub->conversionStatus = DdlConversionStatus::ManuallyEdited;
    } else if (obj) {
        obj->editedDdl = newDdl;
        obj->manuallyEdited = true;
        obj->conversionStatus = DdlConversionStatus::ManuallyEdited;
    }
}

std::optional<MigrationVerifiedRule> inferSimpleLineDiffRule(const QString &sourceDdl,
                                                             const QString &targetDdl,
                                                             const MigrationErrorRecord &err,
                                                             const QString &signature) {
    const QString srcTrim = sourceDdl.trimmed();
    const QString dstTrim = targetDdl.trimmed();
    if (srcTrim.isEmpty() || dstTrim.isEmpty() || srcTrim == dstTrim)
        return std::nullopt;

    const QVector<DdlDiffLine> diff = computeDdlLineDiff(srcTrim, dstTrim);
    QStringList removedLines;
    QStringList addedLines;
    for (const auto &line : diff) {
        if (line.kind == DdlDiffKind::Removed && !line.sourceText.trimmed().isEmpty())
            removedLines.append(line.sourceText.trimmed());
        else if (line.kind == DdlDiffKind::Added && !line.targetText.trimmed().isEmpty())
            addedLines.append(line.targetText.trimmed());
    }

    // Look for a single focused token/clause substitution such as DEFAULT (getdate()) -> DEFAULT SYSDATE.
    if (removedLines.size() == 1 && addedLines.size() == 1) {
        const QString &rem = removedLines.first();
        const QString &add = addedLines.first();
        // Extract common prefix & suffix so we only capture the changed clause instead of column names.
        int prefix = 0;
        const int minLen = qMin(rem.size(), add.size());
        while (prefix < minLen && rem.at(prefix) == add.at(prefix))
            ++prefix;
        int suffix = 0;
        while (suffix < (minLen - prefix) &&
               rem.at(rem.size() - 1 - suffix) == add.at(add.size() - 1 - suffix)) {
            ++suffix;
        }
        const QString coreSrc = rem.mid(prefix, rem.size() - prefix - suffix).trimmed();
        const QString coreDst = add.mid(prefix, add.size() - prefix - suffix).trimmed();
        if (coreSrc.size() >= 4 && coreSrc.size() <= 160 && coreDst != coreSrc) {
            MigrationVerifiedRule rule;
            rule.phase = err.stepId.isEmpty() ? QStringLiteral("S4") : err.stepId;
            rule.errorCode = err.errorCode;
            rule.errorSignature = signature;
            rule.errorCategory = err.category;
            rule.sourcePattern = coreSrc;
            rule.targetPattern = coreDst;
            rule.rationale = QStringLiteral("从已验证修复自动归纳的同构语句改写规则");
            return rule;
        }
    }
    return std::nullopt;
}

bool isRoutineKind(MigrationObjectKind kind) {
    return kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure ||
           kind == MigrationObjectKind::Trigger || kind == MigrationObjectKind::Package;
}

bool isCompilerBlockingSyntaxCode(sql::compiler::DiagnosticCode code) {
    using DC = sql::compiler::DiagnosticCode;
    return code == DC::InvalidEncoding || code == DC::LexicalError || code == DC::ExpectedToken;
}

} // namespace

QString normalizeMigrationErrorSignature(const QString &errorCode,
                                         const QString &rawMessage,
                                         MigrationPhase phase,
                                         MigrationErrorCategory category) {
    QString msg = rawMessage.trimmed();
    static const QRegularExpression dmLineColRe(QStringLiteral("第\\s*\\d+\\s*行(?:\\s*[,，]\\s*第\\s*\\d+\\s*列)?"));
    msg.replace(dmLineColRe, QStringLiteral("第#行"));
    static const QRegularExpression enLineColRe(QStringLiteral("(?i)\\b(line|row|col|column|pos|position)\\s*[:#]?\\s*\\d+"));
    msg.replace(enLineColRe, QStringLiteral("\\1 #"));
    static const QRegularExpression bracketIdentRe(QStringLiteral("\\[[^\\]]{1,64}\\]"));
    msg.replace(bracketIdentRe, QStringLiteral("[?]"));
    static const QRegularExpression dquoteIdentRe(QStringLiteral("\"[^\"]{1,64}\""));
    msg.replace(dquoteIdentRe, QStringLiteral("\"?\""));
    static const QRegularExpression squoteIdentRe(QStringLiteral("'[^']{1,64}'"));
    msg.replace(squoteIdentRe, QStringLiteral("'?'"));
    static const QRegularExpression digitsRe(QStringLiteral("\\b\\d+\\b"));
    msg.replace(digitsRe, QStringLiteral("#"));
    static const QRegularExpression wsRe(QStringLiteral("\\s+"));
    msg.replace(wsRe, QStringLiteral(" "));
    msg = msg.trimmed().left(160);

    return QStringLiteral("%1|%2|%3|%4")
        .arg(migrationPhaseLabel(phase),
             migrationErrorCategoryLabel(category),
             errorCode.trimmed().toUpper(),
             msg);
}

bool isErrorEligibleForGuardedAutoHeal(const MigrationErrorRecord &err,
                                       ConversionDisposition disposition,
                                       bool allowAiSuggestion,
                                       QString *reasonOut) {
    if (disposition == ConversionDisposition::Skippable) {
        if (reasonOut)
            *reasonOut = QStringLiteral("对象属于目标库缺失的物理存储特性（Skippable），按规范跳过而不强制 AI 改写");
        return false;
    }
    if (!allowAiSuggestion) {
        if (reasonOut)
            *reasonOut = QStringLiteral("对象策略已禁用 AI 自动改写");
        return false;
    }
    if (err.resolvedManually) {
        if (reasonOut)
            *reasonOut = QStringLiteral("对象已标记为人工处理完成");
        return false;
    }
    if (err.phase == MigrationPhase::DataInsert) {
        if (reasonOut)
            *reasonOut = QStringLiteral("数据写入阶段错误属于 S5 调参/主键冲突/运行时范畴，禁止直接 DDL 自愈");
        return false;
    }
    if (err.category == MigrationErrorCategory::Permission) {
        if (reasonOut)
            *reasonOut = QStringLiteral("权限不足类错误无法通过改写 DDL 自动修复");
        return false;
    }
    if (err.category == MigrationErrorCategory::Timeout) {
        if (reasonOut)
            *reasonOut = QStringLiteral("超时或网络中断类错误不属于语法/类型自愈白名单");
        return false;
    }
    if (err.category == MigrationErrorCategory::UniqueOrPkConflict) {
        if (reasonOut)
            *reasonOut = QStringLiteral("主键/唯一冲突类错误需由用户核对数据冲突策略");
        return false;
    }
    if (err.category == MigrationErrorCategory::Syntax ||
        err.category == MigrationErrorCategory::DataTypeIncompatible ||
        err.phase == MigrationPhase::RoutineCompile) {
        return true;
    }
    const QString lower = err.rawMessage.toLower();
    if (lower.contains(QStringLiteral("default")) ||
        lower.contains(QStringLiteral("语法")) ||
        lower.contains(QStringLiteral("syntax")) ||
        lower.contains(QStringLiteral("datatype")) ||
        lower.contains(QStringLiteral("数据类型")) ||
        lower.contains(QStringLiteral("成员访问表达式"))) {
        return true;
    }

    if (reasonOut)
        *reasonOut = QStringLiteral("错误类别 %1 未列入 L2 自动修复白名单").arg(migrationErrorCategoryLabel(err.category));
    return false;
}

QVector<MigrationErrorCluster> clusterMigrationErrors(const QVector<MigrationErrorRecord> &errors,
                                                      const MigrationTaskPlan *plan) {
    QHash<QString, int> sigToIdx;
    QVector<MigrationErrorCluster> clusters;

    for (const auto &err : errors) {
        if (err.resolvedManually)
            continue;

        const MigrationObjectPlan *obj = nullptr;
        const TableSubObjectPlan *sub = nullptr;
        ConversionDisposition disp = ConversionDisposition::Equivalent;
        bool allowAi = true;
        QString targetName;
        MigrationObjectKind kind = err.kind;
        locatePlanObjectMeta(plan, err.objectKey, &obj, &sub, disp, allowAi, targetName, kind);

        const QString sig = normalizeMigrationErrorSignature(err.errorCode, err.rawMessage, err.phase, err.category);
        if (!sigToIdx.contains(sig)) {
            MigrationErrorCluster c;
            c.signature = sig;
            c.phase = err.stepId.isEmpty() ? migrationPhaseLabel(err.phase) : err.stepId;
            c.category = err.category;
            c.errorCode = err.errorCode;
            c.sampleMessage = err.rawMessage;
            c.representativeObjectKey = err.objectKey;
            QString ineligibleReason;
            c.autoHealEligible = isErrorEligibleForGuardedAutoHeal(err, disp, allowAi, &ineligibleReason);
            c.ineligibleReason = ineligibleReason;
            sigToIdx.insert(sig, static_cast<int>(clusters.size()));
            clusters.push_back(std::move(c));
        }
        auto &cluster = clusters[sigToIdx.value(sig)];
        if (!err.objectKey.isEmpty() && !cluster.memberObjectKeys.contains(err.objectKey))
            cluster.memberObjectKeys.append(err.objectKey);
    }

    return clusters;
}

MigrationSafetyGuardResult validateMigrationAiCandidate(const QString &candidateDdl,
                                                        DatabaseKind targetKind,
                                                        MigrationObjectKind objectKind,
                                                        const QString &expectedTargetName,
                                                        ConversionDisposition disposition,
                                                        bool allowAiSuggestion,
                                                        const MigrationTaskMemory *memory,
                                                        const QString &objectKey) {
    MigrationSafetyGuardResult res;

    if (disposition == ConversionDisposition::Skippable) {
        res.blockedReasons << QStringLiteral("对象被 IR 判定为不可等价迁移的物理特性（Skippable），禁止强制生成并执行 DDL");
        return res;
    }
    if (!allowAiSuggestion) {
        res.blockedReasons << QStringLiteral("对象已禁用 AI 辅助改写");
        return res;
    }
    if (candidateDdl.trimmed().isEmpty() || !hasExecutableSqlTokensLocal(candidateDdl)) {
        res.blockedReasons << QStringLiteral("候选 DDL 为空或仅包含注释，不包含可执行 SQL 语句");
        return res;
    }

    const QString upperClean = stripSqlCommentsAndLiteralsForGuard(candidateDdl).toUpper();
    static const QRegularExpression forbiddenGlobalRe(
        QStringLiteral("\\b(DROP\\s+DATABASE|DROP\\s+SCHEMA|DROP\\s+USER|ALTER\\s+SYSTEM|SHUTDOWN)\\b"));
    if (const auto m = forbiddenGlobalRe.match(upperClean); m.hasMatch()) {
        res.blockedReasons << QStringLiteral("安全护栏拦截高危全局语句：%1").arg(m.captured(1));
        return res;
    }

    // Reject DROP TABLE / TRUNCATE TABLE on an unrelated object name
    static const QRegularExpression destructiveTableRe(
        QStringLiteral("\\b(?:DROP|TRUNCATE)\\s+TABLE\\s+(?:IF\\s+EXISTS\\s+)?([\"`\\[]?[\\w.]+[\"`\\]]?)"));
    const QString cleanExpected = lastQualifiedIdentifierPart(expectedTargetName);
    auto matchIt = destructiveTableRe.globalMatch(upperClean);
    while (matchIt.hasNext()) {
        const QString touchedTable = lastQualifiedIdentifierPart(matchIt.next().captured(1));
        if (!cleanExpected.isEmpty() && !touchedTable.isEmpty() &&
            touchedTable.compare(cleanExpected, Qt::CaseInsensitive) != 0) {
            res.blockedReasons << QStringLiteral("安全护栏禁止操作非当前对象之外的其他表：%1").arg(touchedTable);
            return res;
        }
    }

    if (memory && !objectKey.isEmpty() && hasTriedMigrationSql(*memory, objectKey, candidateDdl)) {
        res.duplicateAttempt = true;
        res.blockedReasons << QStringLiteral("L3 记忆已记录过完全相同的失败候选 SQL，阻止重复试错");
        return res;
    }

    // Zero-cost local SQL compiler syntax pre-check when target dialect frontend exists
    if (const auto dialectOpt = compilerDialectFor(targetKind)) {
        const sql::compiler::LanguageOptions compileOpts;
        const std::string utf8 = candidateDdl.toStdString();
        std::vector<sql::compiler::Diagnostic> diagnostics;
        if (isRoutineKind(objectKind)) {
            diagnostics = sql::compiler::compileRoutine(*dialectOpt, utf8, compileOpts).diagnostics;
        } else if (const auto compiled = sql::compiler::compile(*dialectOpt, utf8, compileOpts)) {
            diagnostics = compiled->diagnostics;
        }
        res.syntaxChecked = true;
        for (const auto &diag : diagnostics) {
            if (isCompilerBlockingSyntaxCode(diag.code)) {
                res.blockedReasons << QStringLiteral("本地目标方言编译器预检语法错误：%1")
                                          .arg(QString::fromStdString(diag.message));
            } else if (diag.code == sql::compiler::DiagnosticCode::UnsupportedSyntax) {
                res.warnings << QStringLiteral("方言兼容提示：%1")
                                    .arg(QString::fromStdString(diag.message));
            }
        }
        if (!res.blockedReasons.isEmpty())
            return res;
    }

    res.allowed = true;
    return res;
}

QJsonArray buildMigrationAgentFixMessages(const MigrationTaskMemory &memory,
                                          const MigrationTaskPlan &plan,
                                          const QString &objectKey,
                                          DatabaseKind sourceKind,
                                          const QString &sourceVersion,
                                          DatabaseKind targetKind,
                                          const QString &targetVersion,
                                          const MigrationErrorRecord *errorOpt,
                                          QStringList *referencedMemoryIdsOut,
                                          int tokenBudget) {
    const MigrationObjectPlan *obj = nullptr;
    const TableSubObjectPlan *sub = nullptr;
    ConversionDisposition disp = ConversionDisposition::Equivalent;
    bool allowAi = true;
    QString targetName;
    MigrationObjectKind kind = MigrationObjectKind::Function;
    locatePlanObjectMeta(&plan, objectKey, &obj, &sub, disp, allowAi, targetName, kind);

    AiConversionContext ctx;
    if (sub) {
        ctx.schema = sub->schema;
        ctx.objectName = sub->name;
        ctx.kind = sub->kind;
        ctx.sourceDdl = sub->sourceDdl;
        ctx.knownRuleNotes = sub->conversionNotes;
        ctx.previousAttemptDdl = sub->activeTargetDdl();
    } else if (obj) {
        ctx.schema = obj->schema;
        ctx.objectName = obj->name;
        ctx.kind = obj->kind;
        ctx.sourceDdl = obj->sourceDdl;
        ctx.callsObjects = obj->dependsOn;
        ctx.calledByObjects = obj->referencedBy;
        ctx.knownRuleNotes = obj->conversionNotes;
        ctx.previousAttemptDdl = obj->activeTargetDdl();
    }
    ctx.sourceKind = sourceKind;
    ctx.sourceVersion = sourceVersion;
    ctx.targetKind = targetKind;
    ctx.targetVersion = targetVersion;
    if (errorOpt) {
        ctx.previousCompileError = errorOpt->rawMessage;
        if (!errorOpt->failedSql.trimmed().isEmpty())
            ctx.previousAttemptDdl = errorOpt->failedSql;
    } else if (const auto l3 = memory.l3Attempts.constFind(objectKey); l3 != memory.l3Attempts.cend() && !l3->isEmpty()) {
        const auto &last = l3->last();
        ctx.previousCompileError = last.errorMessage;
        if (ctx.previousAttemptDdl.trimmed().isEmpty())
            ctx.previousAttemptDdl = last.triedSqlPreview;
    }

    QJsonArray baseMessages = buildAiRoutineConversionMessages(ctx);
    const MigrationContextAssembly assembled =
        buildMigrationPromptContext(memory,
                                    errorOpt ? errorOpt->stepId : QStringLiteral("S4"),
                                    objectKey,
                                    &plan,
                                    tokenBudget);
    if (referencedMemoryIdsOut)
        *referencedMemoryIdsOut = assembled.referencedMemoryIds;

    if (!baseMessages.isEmpty()) {
        QJsonObject sysMsg = baseMessages.at(0).toObject();
        const QString extraSystem = QStringLiteral(
            "\n\n补充任务约定（MigrationAgent）：\n"
            "- 如需提炼可复用改写规律，可在 JSON 中可选增加 \"reusable_rule\": "
            "{\"source_pattern\": \"...\", \"target_pattern\": \"...\", \"regex\": false, \"rationale\": \"...\"}。\n"
            "- 严禁重复使用下述任务共享记忆中的 [L3] 已失败方案。\n\n") +
            assembled.formattedPrompt;
        sysMsg.insert(QStringLiteral("content"), sysMsg.value(QStringLiteral("content")).toString() + extraSystem);
        baseMessages.replace(0, sysMsg);
    }

    return baseMessages;
}

bool parseMigrationAgentFixResponse(const QString &rawText,
                                    AiConversionSuggestion &suggestionOut,
                                    std::optional<MigrationVerifiedRule> *reusableRuleOut) {
    if (reusableRuleOut)
        reusableRuleOut->reset();

    if (!parseAiRoutineConversionResponse(rawText, suggestionOut))
        return false;

    if (reusableRuleOut) {
        auto tryExtractRule = [&](const QString &jsonText) -> bool {
            const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8());
            if (!doc.isObject())
                return false;
            const QJsonObject root = doc.object();
            const QJsonValue rv = root.value(QStringLiteral("reusable_rule"));
            if (!rv.isObject())
                return false;
            const QJsonObject ro = rv.toObject();
            const QString srcPat = ro.value(QStringLiteral("source_pattern")).toString().trimmed();
            const QString dstPat = ro.value(QStringLiteral("target_pattern")).toString();
            if (srcPat.isEmpty())
                return false;
            MigrationVerifiedRule rule;
            rule.sourcePattern = srcPat;
            rule.targetPattern = dstPat;
            rule.regexMode = ro.value(QStringLiteral("regex")).toBool(false);
            rule.rationale = ro.value(QStringLiteral("rationale")).toString().trimmed();
            *reusableRuleOut = std::move(rule);
            return true;
        };

        const QString trimmed = rawText.trimmed();
        if (!tryExtractRule(trimmed)) {
            const int firstBrace = trimmed.indexOf(QLatin1Char('{'));
            const int lastBrace = trimmed.lastIndexOf(QLatin1Char('}'));
            if (firstBrace >= 0 && lastBrace > firstBrace)
                tryExtractRule(trimmed.mid(firstBrace, lastBrace - firstBrace + 1));
        }
    }
    return true;
}

MigrationAiFixProposal proposeMigrationObjectFix(MigrationTaskMemory &memory,
                                                 const MigrationTaskPlan &plan,
                                                 DatabaseKind sourceKind,
                                                 const QString &sourceVersion,
                                                 DatabaseKind targetKind,
                                                 const QString &targetVersion,
                                                 const QString &objectKey,
                                                 const MigrationErrorRecord *errorOpt,
                                                 const MigrationLlmInvoker &llmInvoker) {
    MigrationAiFixProposal proposal;
    proposal.objectKey = objectKey;

    const MigrationObjectPlan *obj = nullptr;
    const TableSubObjectPlan *sub = nullptr;
    ConversionDisposition disp = ConversionDisposition::Equivalent;
    bool allowAi = true;
    QString targetName;
    MigrationObjectKind kind = MigrationObjectKind::Table;
    locatePlanObjectMeta(&plan, objectKey, &obj, &sub, disp, allowAi, targetName, kind);

    const QString sourceDdl = sub ? sub->sourceDdl : (obj ? obj->sourceDdl : QString{});
    const QString baseTargetDdl = (errorOpt && !errorOpt->failedSql.trimmed().isEmpty())
                                      ? errorOpt->failedSql
                                      : (sub ? sub->activeTargetDdl() : (obj ? obj->activeTargetDdl() : QString{}));

    if (errorOpt) {
        proposal.clusterSignature = normalizeMigrationErrorSignature(
            errorOpt->errorCode, errorOpt->rawMessage, errorOpt->phase, errorOpt->category);
    }

    // 1. Try L2 verified rules first (zero LLM calls!)
    if (!proposal.clusterSignature.isEmpty() && errorOpt) {
        if (const auto ruleOpt = findMatchingVerifiedRule(
                memory,
                proposal.clusterSignature,
                errorOpt->category,
                errorOpt->stepId.isEmpty() ? QStringLiteral("S4") : errorOpt->stepId,
                baseTargetDdl)) {
            bool changed = false;
            const QString candidate = applyVerifiedRewriteRule(*ruleOpt, baseTargetDdl, &changed);
            if (changed) {
                const auto guard = validateMigrationAiCandidate(
                    candidate, targetKind, kind, targetName, disp, allowAi, &memory, objectKey);
                if (guard.allowed) {
                    proposal.usedL2Rule = true;
                    proposal.suggestedRule = *ruleOpt;
                    proposal.guard = guard;
                    proposal.referencedMemoryIds << ruleOpt->ruleId;
                    proposal.suggestion.convertedCode = candidate;
                    proposal.suggestion.confidence = QStringLiteral("高");
                    proposal.suggestion.changes.push_back({
                        ruleOpt->sourcePattern, ruleOpt->targetPattern,
                        QStringLiteral("命中已验证 L2 记忆规则[%1]：%2").arg(ruleOpt->ruleId, ruleOpt->rationale),
                        true});
                    proposal.autoExecuteEligible = (memory.autonomyMode == MigrationAiAutonomyMode::GuardedAutoHeal);
                    return proposal;
                }
            }
        }
    }

    // 2. Build token-budgeted context messages & invoke LLM (or deterministic fallback)
    QStringList memIds;
    const QJsonArray messages = buildMigrationAgentFixMessages(
        memory, plan, objectKey, sourceKind, sourceVersion, targetKind, targetVersion, errorOpt, &memIds);
    proposal.referencedMemoryIds = memIds;

    QString rawResponse;
    QString invokeError;
    if (llmInvoker && llmInvoker(messages, rawResponse, invokeError)) {
        proposal.usedRemoteLlm = true;
        std::optional<MigrationVerifiedRule> parsedRule;
        if (!parseMigrationAgentFixResponse(rawResponse, proposal.suggestion, &parsedRule)) {
            AiConversionContext fallbackCtx;
            fallbackCtx.schema = sub ? sub->schema : (obj ? obj->schema : QString{});
            fallbackCtx.objectName = targetName;
            fallbackCtx.kind = kind;
            fallbackCtx.sourceKind = sourceKind;
            fallbackCtx.targetKind = targetKind;
            fallbackCtx.sourceDdl = sourceDdl;
            proposal.suggestion = runRuleBasedRoutineConversion(fallbackCtx);
            proposal.suggestion.risks.prepend(QStringLiteral("模型响应未能解析为结构化 JSON，已回退本地规则"));
        } else {
            proposal.suggestedRule = parsedRule;
        }
    } else {
        AiConversionContext ctx;
        ctx.schema = sub ? sub->schema : (obj ? obj->schema : QString{});
        ctx.objectName = targetName;
        ctx.kind = kind;
        ctx.sourceKind = sourceKind;
        ctx.sourceVersion = sourceVersion;
        ctx.targetKind = targetKind;
        ctx.targetVersion = targetVersion;
        ctx.sourceDdl = sourceDdl;
        ctx.knownRuleNotes = sub ? sub->conversionNotes : (obj ? obj->conversionNotes : QStringList{});
        if (errorOpt)
            ctx.previousCompileError = errorOpt->rawMessage;
        proposal.suggestion = runRuleBasedRoutineConversion(ctx);
        if (!invokeError.isEmpty())
            proposal.suggestion.risks.prepend(QStringLiteral("远程 LLM 调用未完成（%1），已回退本地规则转换").arg(invokeError));
    }

    if (!proposal.suggestedRule && errorOpt && !proposal.suggestion.convertedCode.trimmed().isEmpty()) {
        proposal.suggestedRule = inferSimpleLineDiffRule(
            baseTargetDdl, proposal.suggestion.convertedCode, *errorOpt, proposal.clusterSignature);
    }

    proposal.guard = validateMigrationAiCandidate(
        proposal.suggestion.convertedCode, targetKind, kind, targetName, disp, allowAi, &memory, objectKey);
    if (!proposal.guard.allowed && !proposal.suggestion.convertedCode.trimmed().isEmpty()) {
        MigrationAttemptEntry rejected;
        rejected.phase = errorOpt ? errorOpt->phase : MigrationPhase::SchemaCreate;
        rejected.errorCategory = errorOpt ? errorOpt->category : MigrationErrorCategory::Syntax;
        rejected.stepId = errorOpt ? errorOpt->stepId : QStringLiteral("S4");
        rejected.errorCode = QStringLiteral("GUARD_BLOCKED");
        rejected.errorMessage = proposal.guard.blockedReasons.join(QStringLiteral("；"));
        rejected.triedSqlPreview = proposal.suggestion.convertedCode;
        rejected.triedSqlHash = computeMigrationSqlHash(proposal.suggestion.convertedCode);
        rejected.outcome = QStringLiteral("rejected_by_guard");
        rejected.rejectedHypothesis = proposal.guard.blockedReasons.join(QStringLiteral("；"));
        recordMigrationAttempt(memory, objectKey, std::move(rejected));
    }

    proposal.autoExecuteEligible =
        proposal.guard.allowed && (memory.autonomyMode == MigrationAiAutonomyMode::GuardedAutoHeal);
    return proposal;
}

MigrationAutoHealSummary runMigrationGuardedAutoHeal(MigrationTaskMemory &memory,
                                                     const QString &taskDir,
                                                     MigrationTaskPlan &plan,
                                                     DatabaseKind sourceKind,
                                                     const QString &sourceVersion,
                                                     DatabaseKind targetKind,
                                                     const QString &targetVersion,
                                                     const QVector<MigrationErrorRecord> &errors,
                                                     const MigrationObjectExecutor &executor,
                                                     const MigrationLlmInvoker &llmInvoker,
                                                     const MigrationAutoHealProgress &onEvent,
                                                     const Cancellation &cancel) {
    MigrationAutoHealSummary summary;
    const QVector<MigrationErrorCluster> clusters = clusterMigrationErrors(errors, &plan);
    summary.clustersTotal = clusters.size();

    auto emitEvent = [&](const QString &objKey, const QString &sig, const QString &status, const QString &detail) {
        MigrationAutoHealEvent ev{nowUtcIso(), objKey, sig, status, detail};
        summary.events.push_back(ev);
        if (onEvent)
            onEvent(ev);
    };

    auto persistBestEffort = [&] {
        if (!taskDir.trimmed().isEmpty() && !memory.taskId.trimmed().isEmpty())
            saveMigrationMemory(taskDir, memory);
    };

    if (memory.autonomyMode != MigrationAiAutonomyMode::GuardedAutoHeal) {
        for (const auto &c : clusters) {
            summary.manualQueueCount += c.memberObjectKeys.size();
            for (const QString &k : c.memberObjectKeys)
                summary.failedObjectKeys.append(k);
            emitEvent(c.representativeObjectKey, c.signature, QStringLiteral("skipped_mode"),
                      QStringLiteral("当前任务处于 %1 模式，跳过自动执行，保留 %2 个对象由用户确认")
                          .arg(migrationAiAutonomyModeLabel(memory.autonomyMode))
                          .arg(c.memberObjectKeys.size()));
        }
        return summary;
    }

    QHash<QString, MigrationErrorRecord> errorByKey;
    for (const auto &e : errors)
        errorByKey.insert(e.objectKey, e);

    const int maxRounds = qBound(1, memory.maxAutoRetryRounds, 3);

    for (const auto &cluster : clusters) {
        if (cancel && cancel->load())
            break;

        if (!cluster.autoHealEligible) {
            summary.manualQueueCount += cluster.memberObjectKeys.size();
            for (const QString &k : cluster.memberObjectKeys)
                summary.failedObjectKeys.append(k);
            emitEvent(cluster.representativeObjectKey, cluster.signature, QStringLiteral("skipped_ineligible"),
                      cluster.ineligibleReason);
            continue;
        }

        summary.clustersEligible += 1;
        const QString &repKey = cluster.representativeObjectKey;
        MigrationErrorRecord repErr = errorByKey.value(repKey);

        const MigrationObjectPlan *repObj = nullptr;
        const TableSubObjectPlan *repSub = nullptr;
        ConversionDisposition repDisp = ConversionDisposition::Equivalent;
        bool repAllowAi = true;
        QString repTargetName;
        MigrationObjectKind repKind = repErr.kind;
        locatePlanObjectMeta(&plan, repKey, &repObj, &repSub, repDisp, repAllowAi, repTargetName, repKind);
        if (repTargetName.isEmpty())
            repTargetName = repErr.objectName;

        bool repHealed = false;
        QString winningRuleId;

        for (int round = 1; round <= maxRounds; ++round) {
            if (cancel && cancel->load())
                break;

            const MigrationAiFixProposal prop = proposeMigrationObjectFix(
                memory, plan, sourceKind, sourceVersion, targetKind, targetVersion, repKey, &repErr, llmInvoker);
            if (prop.usedL2Rule) {
                summary.ruleHits += 1;
                emitEvent(repKey, cluster.signature, QStringLiteral("rule_hit"),
                          QStringLiteral("第 %1 轮命中已验证 L2 规则并生成修复候选 DDL").arg(round));
            } else if (prop.usedRemoteLlm) {
                summary.llmCallsMade += 1;
                emitEvent(repKey, cluster.signature, QStringLiteral("llm_called"),
                          QStringLiteral("第 %1 轮已调用 AI 为代表对象生成修复方案（同簇 %2 个对象共享）")
                              .arg(round)
                              .arg(cluster.memberObjectKeys.size()));
            }

            if (!prop.guard.allowed) {
                summary.guardBlockedCount += 1;
                emitEvent(repKey, cluster.signature, QStringLiteral("guard_blocked"),
                          prop.guard.blockedReasons.join(QStringLiteral("；")));
                persistBestEffort();
                // If static guard rejected duplicate or unsafe SQL and LLM wasn't invoked or failed again, stop retrying blindly.
                if (prop.guard.duplicateAttempt)
                    break;
                continue;
            }

            const SingleObjectExecutionResult execRes =
                executor ? executor(repKey, prop.suggestion.convertedCode, repKind, repTargetName)
                         : SingleObjectExecutionResult{};
            if (execRes.ok) {
                repHealed = true;
                summary.autoHealedCount += 1;
                summary.healedObjectKeys.append(repKey);
                updateObjectDdlInPlan(plan, repKey, prop.suggestion.convertedCode);

                MigrationAttemptEntry succ;
                succ.phase = repErr.phase;
                succ.errorCategory = repErr.category;
                succ.stepId = repErr.stepId;
                succ.triedSqlPreview = prop.suggestion.convertedCode;
                succ.triedSqlHash = computeMigrationSqlHash(prop.suggestion.convertedCode);
                succ.outcome = QStringLiteral("succeeded");
                recordMigrationAttempt(memory, repKey, std::move(succ));

                if (prop.suggestedRule) {
                    MigrationVerifiedRule promoted = *prop.suggestedRule;
                    if (promoted.errorSignature.isEmpty())
                        promoted.errorSignature = cluster.signature;
                    if (promoted.phase.isEmpty())
                        promoted.phase = cluster.phase;
                    if (promoted.errorCode.isEmpty())
                        promoted.errorCode = cluster.errorCode;
                    promoted.errorCategory = cluster.category;
                    recordVerifiedRewriteRule(memory, promoted, repKey);
                    winningRuleId = memory.l2VerifiedRules.last().ruleId;
                }
                persistBestEffort();
                emitEvent(repKey, cluster.signature, QStringLiteral("healed"),
                          QStringLiteral("代表对象第 %1 轮受控自动修复成功并写入 L2 经验").arg(round));
                break;
            }

            // Record failure in L3 so next round or resumed task knows what not to repeat.
            MigrationAttemptEntry failedAttempt;
            failedAttempt.phase = repErr.phase;
            failedAttempt.errorCategory = classifyMigrationError(execRes.errorMessage);
            failedAttempt.stepId = repErr.stepId;
            failedAttempt.errorCode = execRes.errorCode;
            failedAttempt.errorMessage = execRes.errorMessage;
            failedAttempt.triedSqlPreview = prop.suggestion.convertedCode;
            failedAttempt.triedSqlHash = computeMigrationSqlHash(prop.suggestion.convertedCode);
            failedAttempt.outcome = QStringLiteral("failed");
            failedAttempt.rejectedHypothesis =
                QStringLiteral("尝试执行报错：%1").arg(execRes.errorMessage.left(120));
            recordMigrationAttempt(memory, repKey, std::move(failedAttempt));
            persistBestEffort();

            repErr.rawMessage = execRes.errorMessage;
            repErr.errorCode = execRes.errorCode;
            repErr.failedSql = prop.suggestion.convertedCode;
            emitEvent(repKey, cluster.signature, QStringLiteral("failed"),
                      QStringLiteral("第 %1 轮目标库执行失败：%2").arg(round).arg(execRes.errorMessage));
        }

        // Apply verified L2 rule across sibling members of the same error cluster with 0 extra LLM calls!
        for (const QString &memberKey : cluster.memberObjectKeys) {
            if (memberKey == repKey)
                continue;
            if (!repHealed) {
                summary.manualQueueCount += 1;
                summary.failedObjectKeys.append(memberKey);
                continue;
            }
            MigrationErrorRecord mErr = errorByKey.value(memberKey);
            const MigrationObjectPlan *mObj = nullptr;
            const TableSubObjectPlan *mSub = nullptr;
            ConversionDisposition mDisp = ConversionDisposition::Equivalent;
            bool mAllowAi = true;
            QString mTargetName;
            MigrationObjectKind mKind = mErr.kind;
            locatePlanObjectMeta(&plan, memberKey, &mObj, &mSub, mDisp, mAllowAi, mTargetName, mKind);
            if (mTargetName.isEmpty())
                mTargetName = mErr.objectName;

            const QString mBaseDdl = !mErr.failedSql.trimmed().isEmpty()
                                         ? mErr.failedSql
                                         : (mSub ? mSub->activeTargetDdl() : (mObj ? mObj->activeTargetDdl() : QString{}));
            const auto ruleOpt = findMatchingVerifiedRule(
                memory, cluster.signature, mErr.category, cluster.phase, mBaseDdl);
            if (!ruleOpt) {
                summary.manualQueueCount += 1;
                summary.failedObjectKeys.append(memberKey);
                continue;
            }

            bool changed = false;
            const QString rewritten = applyVerifiedRewriteRule(*ruleOpt, mBaseDdl, &changed);
            const auto guard = changed
                                   ? validateMigrationAiCandidate(rewritten, targetKind, mKind, mTargetName,
                                                                  mDisp, mAllowAi, &memory, memberKey)
                                   : MigrationSafetyGuardResult{};
            if (!changed || !guard.allowed) {
                summary.manualQueueCount += 1;
                summary.failedObjectKeys.append(memberKey);
                continue;
            }

            summary.ruleHits += 1;
            const SingleObjectExecutionResult mExec =
                executor ? executor(memberKey, rewritten, mKind, mTargetName) : SingleObjectExecutionResult{};
            if (mExec.ok) {
                summary.autoHealedCount += 1;
                summary.batchRuleHealedCount += 1;
                summary.healedObjectKeys.append(memberKey);
                updateObjectDdlInPlan(plan, memberKey, rewritten);
                recordVerifiedRewriteRule(memory, *ruleOpt, memberKey);
                persistBestEffort();
                emitEvent(memberKey, cluster.signature, QStringLiteral("batch_healed"),
                          QStringLiteral("沿用 L2 已验证规则[%1]批量自愈成功（0 额外模型调用）").arg(ruleOpt->ruleId));
            } else {
                MigrationAttemptEntry mf;
                mf.phase = mErr.phase;
                mf.errorCategory = classifyMigrationError(mExec.errorMessage);
                mf.stepId = mErr.stepId;
                mf.errorCode = mExec.errorCode;
                mf.errorMessage = mExec.errorMessage;
                mf.triedSqlPreview = rewritten;
                mf.triedSqlHash = computeMigrationSqlHash(rewritten);
                mf.outcome = QStringLiteral("failed");
                recordMigrationAttempt(memory, memberKey, std::move(mf));
                persistBestEffort();
                summary.manualQueueCount += 1;
                summary.failedObjectKeys.append(memberKey);
            }
        }

        if (!repHealed) {
            summary.manualQueueCount += 1;
            summary.failedObjectKeys.append(repKey);
        }
        Q_UNUSED(winningRuleId);
    }

    return summary;
}

QString answerMigrationTaskQuestion(MigrationTaskMemory &memory,
                                    const QString &taskDir,
                                    const MigrationTaskPlan &plan,
                                    const MigrationTaskReport *reportOpt,
                                    const QString &stage,
                                    const QString &activeObjectKey,
                                    const QString &question,
                                    const MigrationLlmInvoker &llmInvoker) {
    const QString cleanQuestion = question.trimmed();
    if (cleanQuestion.isEmpty())
        return {};

    appendCopilotMessage(memory, {QStringLiteral("user"), nowUtcIso(), stage, activeObjectKey, cleanQuestion});

    const MigrationContextAssembly assembled =
        buildMigrationPromptContext(memory, stage, activeObjectKey, &plan, 4096);

    QString reportDigest;
    if (reportOpt) {
        reportDigest = QStringLiteral("\n[最近一次执行统计] 已迁移行数=%1, 错误数=%2, 耗时=%3 ms")
                           .arg(reportOpt->totalMigratedRows)
                           .arg(reportOpt->errors.size())
                           .arg(reportOpt->elapsedMs);
    }

    QJsonArray messages;
    messages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("system")},
        {QStringLiteral("content"),
         QStringLiteral("你是 Quesail 跨库迁移 AI 副驾驶。请严格基于以下任务持久化共享记忆（L1 全局事实、L2 已验证规则、L3 失败轨迹）准确回答用户问题；切勿编造不存在的表或 SQL 执行结果。\n\n") +
             assembled.formattedPrompt + reportDigest}
    });

    const int historyStart = qMax(0, static_cast<int>(memory.chatHistory.size()) - 6);
    for (int i = historyStart; i < memory.chatHistory.size(); ++i) {
        const auto &m = memory.chatHistory.at(i);
        messages.append(QJsonObject{
            {QStringLiteral("role"), m.role},
            {QStringLiteral("content"), m.text}
        });
    }

    QString answer;
    QString err;
    if (llmInvoker && llmInvoker(messages, answer, err) && !answer.trimmed().isEmpty()) {
        answer = answer.trimmed();
    } else {
        QStringList fallbackLines;
        fallbackLines << QStringLiteral("（当前未配置或暂不可用远程 AI 模型%1，已依据任务持久化记忆汇总如下）")
                             .arg(err.isEmpty() ? QString{} : QStringLiteral("：") + err);
        fallbackLines << QStringLiteral("- 模式：%1（自动修复上限 %2 轮）")
                             .arg(migrationAiAutonomyModeLabel(memory.autonomyMode))
                             .arg(memory.maxAutoRetryRounds);
        fallbackLines << QStringLiteral("- L1 决策数：%1 条 | L2 已验证改写规则：%2 条 | L3 记录对象：%3 个")
                             .arg(memory.l1Facts.confirmedDecisions.size())
                             .arg(memory.l2VerifiedRules.size())
                             .arg(memory.l3Attempts.size());
        if (!activeObjectKey.isEmpty() && memory.l3Attempts.contains(activeObjectKey)) {
            const auto &attempts = memory.l3Attempts.value(activeObjectKey);
            if (!attempts.isEmpty()) {
                const auto &last = attempts.last();
                fallbackLines << QStringLiteral("- 当前对象 `%1` 最近一次尝试（第 %2 次）：状态=%3，信息=%4")
                                     .arg(activeObjectKey)
                                     .arg(last.attempt)
                                     .arg(last.outcome, last.errorMessage.left(140));
            }
        }
        answer = fallbackLines.join(QLatin1Char('\n'));
    }

    appendCopilotMessage(memory, {QStringLiteral("assistant"), nowUtcIso(), stage, activeObjectKey, answer});
    if (!taskDir.trimmed().isEmpty() && !memory.taskId.trimmed().isEmpty())
        saveMigrationMemory(taskDir, memory);
    return answer;
}

MigrationLlmInvoker makeBlockingRemoteAiInvoker(const AiModelRequest &request, int timeoutMs) {
    return [request, timeoutMs](const QJsonArray &messages, QString &responseOut, QString &errorOut) -> bool {
        if (!QCoreApplication::instance()) {
            errorOut = QStringLiteral("缺少 Qt 事件循环，无法发起远程 AI 请求");
            return false;
        }
        AiModelRequest nonStreamReq = request;
        nonStreamReq.stream = false;

        AiCompletion client;
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        bool ok = false;
        bool timedOut = false;

        QObject::connect(&client, &AiCompletion::completed, &loop, [&](const QString &ans) {
            responseOut = ans;
            ok = true;
            loop.quit();
        });
        QObject::connect(&client, &AiCompletion::failed, &loop, [&](const QString &err) {
            errorOut = err;
            ok = false;
            loop.quit();
        });
        QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
            timedOut = true;
            client.cancel();
            loop.quit();
        });

        client.send(nonStreamReq, messages);
        if (client.active()) {
            timer.start(qMax(3000, timeoutMs));
            loop.exec();
        }
        timer.stop();

        if (timedOut) {
            errorOut = QStringLiteral("远程 AI 请求超时（%1 ms）").arg(qMax(3000, timeoutMs));
            return false;
        }
        return ok;
    };
}

namespace {

bool tryParseJsonObjectFromText(const QString &rawText, QJsonObject &outObj) {
    const QString trimmed = rawText.trimmed();
    QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8());
    if (doc.isObject()) {
        outObj = doc.object();
        return true;
    }
    const int firstBrace = trimmed.indexOf(QLatin1Char('{'));
    const int lastBrace = trimmed.lastIndexOf(QLatin1Char('}'));
    if (firstBrace >= 0 && lastBrace > firstBrace) {
        doc = QJsonDocument::fromJson(trimmed.mid(firstBrace, lastBrace - firstBrace + 1).toUtf8());
        if (doc.isObject()) {
            outObj = doc.object();
            return true;
        }
    }
    return false;
}

QStringList readStringListField(const QJsonObject &obj, const QString &key) {
    QStringList list;
    const QJsonValue v = obj.value(key);
    if (!v.isArray())
        return list;
    for (const auto &item : v.toArray()) {
        const QString s = item.toString().trimmed();
        if (!s.isEmpty() && !list.contains(s))
            list.append(s);
    }
    return list;
}

void mergeUniqueStrings(QStringList &dst, const QStringList &src) {
    for (const QString &s : src) {
        const QString clean = s.trimmed();
        if (!clean.isEmpty() && !dst.contains(clean))
            dst.append(clean);
    }
}

void persistMemoryBestEffort(MigrationTaskMemory &memory, const QString &taskDir) {
    if (!taskDir.trimmed().isEmpty() && !memory.taskId.trimmed().isEmpty())
        saveMigrationMemory(taskDir, memory);
}

bool normalizeTemporalForComparison(const QString &raw, QString &normalizedOut) {
    static const QRegularExpression dtRe(
        QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})[ T](\\d{2}:\\d{2}:\\d{2})(?:\\.(\\d+))?$"));
    const auto m = dtRe.match(raw.trimmed());
    if (!m.hasMatch())
        return false;
    QString frac = m.captured(3);
    while (frac.endsWith(QLatin1Char('0')))
        frac.chop(1);
    normalizedOut = frac.isEmpty()
                        ? QStringLiteral("%1 %2").arg(m.captured(1), m.captured(2))
                        : QStringLiteral("%1 %2.%3").arg(m.captured(1), m.captured(2), frac);
    return true;
}

bool normalizeNumericForComparison(const QString &raw, QString &normalizedOut) {
    static const QRegularExpression numRe(QStringLiteral("^([+-])?(\\d+)(?:\\.(\\d+))?$"));
    const auto m = numRe.match(raw.trimmed());
    if (!m.hasMatch())
        return false;
    const QString sign = (m.captured(1) == QLatin1String("-")) ? QStringLiteral("-") : QString{};
    QString intPart = m.captured(2);
    while (intPart.size() > 1 && intPart.startsWith(QLatin1Char('0')))
        intPart.remove(0, 1);
    QString fracPart = m.captured(3);
    while (fracPart.endsWith(QLatin1Char('0')))
        fracPart.chop(1);
    const QString base = fracPart.isEmpty() ? intPart : QStringLiteral("%1.%2").arg(intPart, fracPart);
    normalizedOut = (base == QLatin1String("0")) ? base : (sign + base);
    return true;
}

QString quoteIdentifierByDriver(const QString &ident, DatabaseKind kind) {
    QString s = ident.trimmed();
    if (s.isEmpty())
        return s;
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == DatabaseKind::BigQuery) {
        s.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QStringLiteral("`%1`").arg(s);
    }
    if (kind == DatabaseKind::SQLServer) {
        s.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QStringLiteral("[%1]").arg(s);
    }
    s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(s);
}

QString buildBoundedSampleSelectSql(const ConnectionProfile &profile,
                                    const QString &schema,
                                    const QString &tableName,
                                    int limitRows) {
    const DatabaseKind kind = profile.driver;
    const QString qTable = quoteIdentifierByDriver(tableName, kind);
    const QString cleanSchema = schema.trimmed().isEmpty() ? profile.database.trimmed() : schema.trimmed();
    const QString qualified = (cleanSchema.isEmpty() || kind == DatabaseKind::SQLite)
                                  ? qTable
                                  : QStringLiteral("%1.%2").arg(quoteIdentifierByDriver(cleanSchema, kind), qTable);
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT TOP %1 * FROM %2").arg(limitRows).arg(qualified);
    if (usesOracleSql(kind) || kind == DatabaseKind::Db2)
        return QStringLiteral("SELECT * FROM %1 FETCH FIRST %2 ROWS ONLY").arg(qualified).arg(limitRows);
    return QStringLiteral("SELECT * FROM %1 LIMIT %2").arg(qualified).arg(limitRows);
}

QString suggestPreCheckFixCommand(const PreCheckItem &item,
                                  const TargetDatabasePortrait &targetPortrait) {
    const QString combined = (item.id + QLatin1Char(' ') + item.category + QLatin1Char(' ') +
                              item.title + QLatin1Char(' ') + item.summary + QLatin1Char(' ') + item.detail)
                                 .toLower();
    if (combined.contains(QStringLiteral("charset")) || combined.contains(QStringLiteral("字符集")) ||
        combined.contains(QStringLiteral("编码"))) {
        return QStringLiteral("调整字段长度策略（建议倍率 1.5x~2.0x 并开启超长自动升级 TEXT/CLOB），避免多字节字符截断。");
    }
    if (combined.contains(QStringLiteral("schema")) || combined.contains(QStringLiteral("不存在"))) {
        if (!targetPortrait.schemaName.trimmed().isEmpty()) {
            return QStringLiteral("CREATE SCHEMA \"%1\"; -- 或开启「自动创建目标 Schema」")
                .arg(targetPortrait.schemaName.trimmed());
        }
    }
    if (combined.contains(QStringLiteral("space")) || combined.contains(QStringLiteral("tablespace")) ||
        combined.contains(QStringLiteral("容量")) || combined.contains(QStringLiteral("空间"))) {
        return QStringLiteral("-- 扩容目标表空间（示例：Oracle/DM8）\nALTER TABLESPACE MAIN ADD DATAFILE 'main_ext02.dbf' SIZE 2048M AUTOEXTEND ON;");
    }
    if (combined.contains(QStringLiteral("perm")) || combined.contains(QStringLiteral("priv")) ||
        combined.contains(QStringLiteral("权限"))) {
        return QStringLiteral("-- 授予目标库迁移所需最小 DDL/DML 权限\nGRANT CREATE TABLE, CREATE VIEW, CREATE PROCEDURE, INSERT ANY TABLE TO <migration_user>;");
    }
    if (combined.contains(QStringLiteral("循环")) || combined.contains(QStringLiteral("circular"))) {
        return QStringLiteral("开启「拆分表结构并延后补全索引/外键（S4/S6）」，由迁移引擎自动在 S6 统一补全外键。");
    }
    return QStringLiteral("[%1] 请根据检查详情人工核查并处理：%2").arg(item.title, item.summary);
}

} // namespace

MigrationAssessmentAiAdvice analyzeMigrationAssessmentWithAi(MigrationTaskMemory &memory,
                                                             const QString &taskDir,
                                                             const SourceDatabasePortrait &sourcePortrait,
                                                             const TargetDatabasePortrait &targetPortrait,
                                                             const QVector<PreCheckItem> &preChecks,
                                                             const ColumnLengthPolicy &lengthPolicy,
                                                             const MigrationExecutionOptions &options,
                                                             const MigrationLlmInvoker &llmInvoker) {
    MigrationAssessmentAiAdvice advice;
    QStringList rationales;

    const QString srcCharset = sourcePortrait.charset.trimmed().toUpper();
    const QString dstCharset = targetPortrait.charset.trimmed().toUpper();
    const bool charsetMismatch = !srcCharset.isEmpty() && !dstCharset.isEmpty() && srcCharset != dstCharset;
    const bool gbkToUtf = (srcCharset.contains(QStringLiteral("GB")) && dstCharset.contains(QStringLiteral("UTF")));
    const bool hasUnicodeExpansionRisk =
        charsetMismatch ||
        srcCharset.contains(QStringLiteral("UTF8MB4")) ||
        sourcePortrait.databaseKind == DatabaseKind::SQLServer ||
        sourcePortrait.databaseKind == DatabaseKind::MySQL ||
        sourcePortrait.databaseKind == DatabaseKind::MariaDB;

    if (hasUnicodeExpansionRisk && lengthPolicy.charLengthMultiplier < 1.5) {
        const double recMult = gbkToUtf ? 2.0 : 1.5;
        advice.strategyPatch.charLengthMultiplier = recMult;
        advice.strategyPatch.promoteOverLimitToText = true;
        advice.highRiskHighlights << QStringLiteral("字符集长度风险：源库 (%1) → 目标库 (%2)，建议将字符串字段长度倍增至 %3x 并自动升级超长列为 TEXT/CLOB")
                                         .arg(srcCharset.isEmpty() ? QStringLiteral("未知") : srcCharset,
                                              dstCharset.isEmpty() ? QStringLiteral("默认") : dstCharset)
                                         .arg(recMult, 0, 'f', 1);
        rationales << QStringLiteral("字符长度扩倍至 %1x 并启用超长 TEXT/CLOB 提升").arg(recMult, 0, 'f', 1);

        MigrationMemoryDecision dec;
        dec.id = QStringLiteral("dec_length_expansion");
        dec.scope = QStringLiteral("global:column_length");
        dec.decision = QStringLiteral("multiplier_%1x_and_promote_text").arg(recMult, 0, 'f', 1);
        dec.rationale = QStringLiteral("源库(%1)向目标库(%2)迁移存在多字节/编码宽度差异风险")
                            .arg(srcCharset.isEmpty() ? QStringLiteral("auto") : srcCharset,
                                 dstCharset.isEmpty() ? QStringLiteral("auto") : dstCharset);
        advice.suggestedDecisions.push_back(std::move(dec));
    }

    if (!sourcePortrait.circularFkTables.isEmpty()) {
        if (!options.splitTableConstraints)
            advice.strategyPatch.splitTableConstraints = true;
        advice.highRiskHighlights << QStringLiteral("发现 %1 组外键循环依赖，必须启用 S4/S6 结构拆分并在 S6 统一补全外键。")
                                         .arg(sourcePortrait.circularFkTables.size());
        rationales << QStringLiteral("开启 S4/S6 结构拆分规避循环外键");

        MigrationMemoryDecision dec;
        dec.id = QStringLiteral("dec_split_circular_fk");
        dec.scope = QStringLiteral("global:fk_cycle");
        dec.decision = QStringLiteral("split_s4_s6_constraints");
        dec.rationale = QStringLiteral("检测到 %1 组表间外键循环引用").arg(sourcePortrait.circularFkTables.size());
        advice.suggestedDecisions.push_back(std::move(dec));
    }

    if (!sourcePortrait.triggeredTables.isEmpty()) {
        if (!options.disableTriggersDuringDataLoad)
            advice.strategyPatch.disableTriggersDuringDataLoad = true;
        advice.highRiskHighlights << QStringLiteral("存在 %1 张含触发器表，建议 S5 数据灌入期间临时禁用触发器，防止级联副作用或重复写入。")
                                         .arg(sourcePortrait.triggeredTables.size());
        rationales << QStringLiteral("S5 数据写入前禁用触发器");

        MigrationMemoryDecision dec;
        dec.id = QStringLiteral("dec_disable_triggers_load");
        dec.scope = QStringLiteral("global:trigger");
        dec.decision = QStringLiteral("disable_triggers_during_s5");
        dec.rationale = QStringLiteral("源库含 %1 张带触发器的表").arg(sourcePortrait.triggeredTables.size());
        advice.suggestedDecisions.push_back(std::move(dec));
    }

    if (!sourcePortrait.noPrimaryKeyTables.isEmpty()) {
        advice.highRiskHighlights << QStringLiteral("检测到 %1 张无主键表：不支持基于主键的细粒度断点续迁，中断后需整表重迁。")
                                         .arg(sourcePortrait.noPrimaryKeyTables.size());
    }
    if (!sourcePortrait.lobTables.isEmpty()) {
        advice.highRiskHighlights << QStringLiteral("检测到 %1 张包含 LOB/CLOB/BLOB 大字段表，建议适当控制批次大小以防单批内存飙升。")
                                         .arg(sourcePortrait.lobTables.size());
        if (options.batchSize > 2000) {
            advice.strategyPatch.batchSize = 2000;
            rationales << QStringLiteral("含 LOB 字段将每批行数调整为 2000");
        }
    } else if (sourcePortrait.totalEstimatedRows > 500000 || sourcePortrait.totalEstimatedBytes > 100LL * 1024 * 1024) {
        if (options.workerThreads < 4) {
            advice.strategyPatch.workerThreads = 6;
            rationales << QStringLiteral("大数据量将并发线程调整为 6");
        }
        if (options.batchSize < 5000) {
            advice.strategyPatch.batchSize = 5000;
            rationales << QStringLiteral("每批行数提升至 5000");
        }
    }

    int blockerCount = 0;
    int warningCount = 0;
    for (const auto &item : preChecks) {
        if (item.userOverridden || item.severity == PreCheckSeverity::Pass)
            continue;
        if (item.severity == PreCheckSeverity::Blocker) {
            ++blockerCount;
            advice.highRiskHighlights << QStringLiteral("[阻塞项] %1：%2").arg(item.title, item.summary);
        } else {
            ++warningCount;
        }
        const QString cmd = suggestPreCheckFixCommand(item, targetPortrait);
        if (!cmd.isEmpty() && !advice.preCheckFixCommands.contains(cmd))
            advice.preCheckFixCommands.append(cmd);
    }

    if (targetPortrait.spaceStatus == QLatin1String("不足")) {
        advice.highRiskHighlights << QStringLiteral("目标实例可用空间不足（预估需 %1，当前可用 %2），必须先扩容目标表空间。")
                                         .arg(formatMigrationBytes(targetPortrait.estimatedRequiredBytes),
                                              formatMigrationBytes(targetPortrait.availableBytes));
    }

    advice.strategyPatch.rationale = rationales.isEmpty()
                                         ? QStringLiteral("当前迁移参数已基本符合源/目标库画像，仅需关注常规校验告警")
                                         : rationales.join(QStringLiteral("；"));

    advice.riskSummary = QStringLiteral("源库 (%1, %2 表, 约 %3 行, %4) → 目标库 (%5): 发现 %6 项高风险/告警提示、%7 个未跳过阻塞项。")
                             .arg(databaseKindName(sourcePortrait.databaseKind))
                             .arg(sourcePortrait.objectCounts.value(MigrationObjectKind::Table))
                             .arg(sourcePortrait.totalEstimatedRows)
                             .arg(formatMigrationBytes(sourcePortrait.totalEstimatedBytes),
                                  databaseKindName(targetPortrait.databaseKind))
                             .arg(advice.highRiskHighlights.size())
                             .arg(blockerCount);
    Q_UNUSED(warningCount);

    if (llmInvoker) {
        QJsonObject payload;
        payload.insert(QStringLiteral("sourceDriver"), databaseKindName(sourcePortrait.databaseKind));
        payload.insert(QStringLiteral("sourceCharset"), sourcePortrait.charset);
        payload.insert(QStringLiteral("targetDriver"), databaseKindName(targetPortrait.databaseKind));
        payload.insert(QStringLiteral("targetCharset"), targetPortrait.charset);
        payload.insert(QStringLiteral("tableCount"), sourcePortrait.objectCounts.value(MigrationObjectKind::Table));
        payload.insert(QStringLiteral("estimatedRows"), sourcePortrait.totalEstimatedRows);
        payload.insert(QStringLiteral("estimatedBytes"), sourcePortrait.totalEstimatedBytes);
        payload.insert(QStringLiteral("circularFkCount"), sourcePortrait.circularFkTables.size());
        payload.insert(QStringLiteral("noPkTableCount"), sourcePortrait.noPrimaryKeyTables.size());
        payload.insert(QStringLiteral("triggeredTableCount"), sourcePortrait.triggeredTables.size());
        payload.insert(QStringLiteral("lobTableCount"), sourcePortrait.lobTables.size());
        payload.insert(QStringLiteral("blockers"), blockerCount);
        payload.insert(QStringLiteral("baselineHighlights"), QJsonArray::fromStringList(advice.highRiskHighlights));

        const QJsonArray messages{
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("system")},
                {QStringLiteral("content"),
                 QStringLiteral("你是 Quesail 迁移评估专家（Phase 2 S1-S3）。严格只根据提供的元数据和预检摘要返回 JSON 对象："
                                "{\"riskSummary\": string, \"highRiskHighlights\": [string], "
                                "\"preCheckFixCommands\": [string], "
                                "\"strategyPatch\": {\"charLengthMultiplier\": number, \"promoteOverLimitToText\": bool, "
                                "\"widenCharToVarchar\": bool, \"workerThreads\": int, \"batchSize\": int, "
                                "\"splitTableConstraints\": bool, \"disableTriggersDuringDataLoad\": bool, \"rationale\": string}}。"
                                "禁止编造未提供的表名或具体业务数据。")}
            },
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact))}
            }
        };

        QString rawResp, invokeErr;
        if (llmInvoker(messages, rawResp, invokeErr)) {
            QJsonObject root;
            if (tryParseJsonObjectFromText(rawResp, root)) {
                advice.usedRemoteLlm = true;
                const QString llmSummary = root.value(QStringLiteral("riskSummary")).toString().trimmed();
                if (!llmSummary.isEmpty())
                    advice.riskSummary = llmSummary;
                mergeUniqueStrings(advice.highRiskHighlights, readStringListField(root, QStringLiteral("highRiskHighlights")));
                mergeUniqueStrings(advice.preCheckFixCommands, readStringListField(root, QStringLiteral("preCheckFixCommands")));
                const QJsonValue patchVal = root.value(QStringLiteral("strategyPatch"));
                if (patchVal.isObject()) {
                    const QJsonObject pObj = patchVal.toObject();
                    if (pObj.contains(QStringLiteral("charLengthMultiplier")) && pObj.value(QStringLiteral("charLengthMultiplier")).isDouble()) {
                        const double mult = qBound(1.0, pObj.value(QStringLiteral("charLengthMultiplier")).toDouble(), 3.0);
                        advice.strategyPatch.charLengthMultiplier = mult;
                    }
                    if (pObj.contains(QStringLiteral("promoteOverLimitToText")) && pObj.value(QStringLiteral("promoteOverLimitToText")).isBool())
                        advice.strategyPatch.promoteOverLimitToText = pObj.value(QStringLiteral("promoteOverLimitToText")).toBool();
                    if (pObj.contains(QStringLiteral("widenCharToVarchar")) && pObj.value(QStringLiteral("widenCharToVarchar")).isBool())
                        advice.strategyPatch.widenCharToVarchar = pObj.value(QStringLiteral("widenCharToVarchar")).toBool();
                    if (pObj.contains(QStringLiteral("workerThreads")) && pObj.value(QStringLiteral("workerThreads")).isDouble())
                        advice.strategyPatch.workerThreads = qBound(1, pObj.value(QStringLiteral("workerThreads")).toInt(), 16);
                    if (pObj.contains(QStringLiteral("batchSize")) && pObj.value(QStringLiteral("batchSize")).isDouble())
                        advice.strategyPatch.batchSize = qBound(100, pObj.value(QStringLiteral("batchSize")).toInt(), 50000);
                    if (pObj.contains(QStringLiteral("splitTableConstraints")) && pObj.value(QStringLiteral("splitTableConstraints")).isBool())
                        advice.strategyPatch.splitTableConstraints = pObj.value(QStringLiteral("splitTableConstraints")).toBool();
                    if (pObj.contains(QStringLiteral("disableTriggersDuringDataLoad")) && pObj.value(QStringLiteral("disableTriggersDuringDataLoad")).isBool())
                        advice.strategyPatch.disableTriggersDuringDataLoad = pObj.value(QStringLiteral("disableTriggersDuringDataLoad")).toBool();
                    const QString llmRat = pObj.value(QStringLiteral("rationale")).toString().trimmed();
                    if (!llmRat.isEmpty())
                        advice.strategyPatch.rationale = llmRat;
                }
            }
        }
    }

    appendCopilotMessage(memory, {
        QStringLiteral("assistant"),
        nowUtcIso(),
        QStringLiteral("S1-S3"),
        {},
        QStringLiteral("[AI 评估解读] %1").arg(advice.riskSummary)
    });
    persistMemoryBestEffort(memory, taskDir);
    return advice;
}

void applyMigrationStrategyPatch(ColumnLengthPolicy &lengthPolicy,
                                 MigrationExecutionOptions &options,
                                 MigrationTaskMemory &memory,
                                 const QString &taskDir,
                                 const MigrationStrategyPatch &patch,
                                 const QVector<MigrationMemoryDecision> &decisions) {
    QStringList appliedSummary;
    if (patch.charLengthMultiplier.has_value()) {
        lengthPolicy.charLengthMultiplier = qBound(1.0, *patch.charLengthMultiplier, 3.0);
        appliedSummary << QStringLiteral("charLengthMultiplier=%1x").arg(lengthPolicy.charLengthMultiplier, 0, 'f', 1);
    }
    if (patch.promoteOverLimitToText.has_value()) {
        lengthPolicy.promoteOverLimitToText = *patch.promoteOverLimitToText;
        appliedSummary << QStringLiteral("promoteOverLimitToText=%1")
                              .arg(lengthPolicy.promoteOverLimitToText ? QStringLiteral("true") : QStringLiteral("false"));
    }
    if (patch.widenCharToVarchar.has_value()) {
        lengthPolicy.widenCharToVarchar = *patch.widenCharToVarchar;
        appliedSummary << QStringLiteral("widenCharToVarchar=%1")
                              .arg(lengthPolicy.widenCharToVarchar ? QStringLiteral("true") : QStringLiteral("false"));
    }
    options.lengthPolicy = lengthPolicy;

    if (patch.workerThreads.has_value()) {
        options.workerThreads = qBound(1, *patch.workerThreads, 16);
        appliedSummary << QStringLiteral("workerThreads=%1").arg(options.workerThreads);
    }
    if (patch.batchSize.has_value()) {
        options.batchSize = qBound(100, *patch.batchSize, 50000);
        appliedSummary << QStringLiteral("batchSize=%1").arg(options.batchSize);
    }
    if (patch.splitTableConstraints.has_value()) {
        options.splitTableConstraints = *patch.splitTableConstraints;
        appliedSummary << QStringLiteral("splitTableConstraints=%1")
                              .arg(options.splitTableConstraints ? QStringLiteral("true") : QStringLiteral("false"));
    }
    if (patch.disableTriggersDuringDataLoad.has_value()) {
        options.disableTriggersDuringDataLoad = *patch.disableTriggersDuringDataLoad;
        appliedSummary << QStringLiteral("disableTriggersDuringDataLoad=%1")
                              .arg(options.disableTriggersDuringDataLoad ? QStringLiteral("true") : QStringLiteral("false"));
    }

    if (!appliedSummary.isEmpty())
        memory.l1Facts.lengthPolicySummary = appliedSummary.join(QStringLiteral(", "));

    MigrationMemoryDecision patchDec;
    patchDec.id = QStringLiteral("dec_strategy_patch");
    patchDec.scope = QStringLiteral("global:strategy_patch");
    patchDec.decision = appliedSummary.isEmpty() ? QStringLiteral("strategy_verified") : appliedSummary.join(QStringLiteral("; "));
    patchDec.rationale = patch.rationale.trimmed().isEmpty()
                             ? QStringLiteral("用户一键应用 S1-S3 AI 策略补丁")
                             : patch.rationale.trimmed();
    patchDec.pinned = true;
    upsertMemoryDecision(memory, patchDec);

    for (MigrationMemoryDecision d : decisions) {
        d.pinned = true;
        upsertMemoryDecision(memory, d);
    }

    appendCopilotMessage(memory, {
        QStringLiteral("system"),
        nowUtcIso(),
        QStringLiteral("S1-S3"),
        {},
        QStringLiteral("已应用 AI 策略补丁并写入 L1 记忆：%1").arg(patchDec.decision)
    });
    persistMemoryBestEffort(memory, taskDir);
}

MigrationVerificationAiAnalysis analyzeMigrationVerificationDiffsWithAi(MigrationTaskMemory &memory,
                                                                        const QString &taskDir,
                                                                        const MigrationTaskPlan &plan,
                                                                        const PostMigrationVerification &verification,
                                                                        const MigrationLlmInvoker &llmInvoker) {
    MigrationVerificationAiAnalysis out;
    const DatabaseKind targetKind = memory.l1Facts.targetDriver;
    const bool oracleEmptyAsNull = usesOracleSql(targetKind) || targetKind == DatabaseKind::Dameng ||
                                   targetKind == DatabaseKind::YashanDb || targetKind == DatabaseKind::Oscar;

    for (const SampledDataDiff &tableDiff : verification.sampledDiffs) {
        const QString tgtSchema = tableDiff.targetSchema.trimmed().isEmpty() ? plan.targetSchema : tableDiff.targetSchema;
        for (const SampledDiffDetail &detail : tableDiff.details) {
            SampleDiffAttribution attr;
            attr.schema = tableDiff.schema;
            attr.tableName = tableDiff.tableName;
            attr.pkCondition = detail.pkCondition;
            attr.columnName = !detail.sourceColumnName.trimmed().isEmpty()
                                  ? detail.sourceColumnName
                                  : (!detail.targetColumnName.trimmed().isEmpty()
                                         ? detail.targetColumnName
                                         : QStringLiteral("col#%1").arg(detail.columnIndex + 1));

            const QString srcTable = tableDiff.sourceTableName.trimmed().isEmpty() ? tableDiff.tableName : tableDiff.sourceTableName;
            const QString whereClause = detail.pkCondition.trimmed().isEmpty()
                                            ? QString{}
                                            : QStringLiteral(" WHERE %1").arg(detail.pkCondition.trimmed());
            attr.sourceLookupSql = !detail.sourceLookupSql.trimmed().isEmpty()
                                       ? detail.sourceLookupSql
                                       : QStringLiteral("SELECT * FROM %1%2;")
                                             .arg(tableDiff.schema.trimmed().isEmpty()
                                                      ? srcTable
                                                      : QStringLiteral("%1.%2").arg(tableDiff.schema.trimmed(), srcTable),
                                                  whereClause);
            attr.targetLookupSql = !detail.targetLookupSql.trimmed().isEmpty()
                                       ? detail.targetLookupSql
                                       : QStringLiteral("SELECT * FROM %1%2;")
                                             .arg(tgtSchema.trimmed().isEmpty()
                                                      ? tableDiff.tableName
                                                      : QStringLiteral("%1.%2").arg(tgtSchema.trimmed(), tableDiff.tableName),
                                                  whereClause);

            if (detail.reason == QLatin1String("missing_in_target")) {
                attr.classification = QStringLiteral("missing_row");
                attr.isFalsePositive = false;
                attr.explanation = QStringLiteral("目标表中缺失该主键记录，需核对 S5 数据迁移错误日志或执行单表重迁。");
                ++out.realMismatchCount;
            } else if (detail.reason == QLatin1String("target_query_error")) {
                attr.classification = QStringLiteral("query_error");
                attr.isFalsePositive = false;
                attr.explanation = QStringLiteral("目标库按主键核对查询失败：%1").arg(detail.targetValue);
                ++out.realMismatchCount;
            } else {
                QString normSrcDt, normDstDt;
                QString normSrcNum, normDstNum;
                if (normalizeTemporalForComparison(detail.sourceValue, normSrcDt) &&
                    normalizeTemporalForComparison(detail.targetValue, normDstDt) &&
                    normSrcDt == normDstDt) {
                    attr.classification = QStringLiteral("precision_trailing_zero");
                    attr.isFalsePositive = true;
                    attr.explanation = QStringLiteral("时间小数精度末尾零格式差异（%1 vs %2），业务时间瞬间完全一致，判定为假阳性（False Positive）。")
                                           .arg(detail.sourceValue, detail.targetValue);
                    ++out.falsePositiveCount;
                } else if (normalizeNumericForComparison(detail.sourceValue, normSrcNum) &&
                           normalizeNumericForComparison(detail.targetValue, normDstNum) &&
                           normSrcNum == normDstNum) {
                    attr.classification = QStringLiteral("precision_trailing_zero");
                    attr.isFalsePositive = true;
                    attr.explanation = QStringLiteral("数值小数位末尾零显示差异（%1 vs %2），数值相等，判定为假阳性。").arg(detail.sourceValue, detail.targetValue);
                    ++out.falsePositiveCount;
                } else if (detail.sourceValue.trimmed() == detail.targetValue.trimmed() &&
                           (!detail.sourceValue.isEmpty() || !detail.targetValue.isEmpty())) {
                    attr.classification = QStringLiteral("whitespace_padding");
                    attr.isFalsePositive = true;
                    attr.explanation = QStringLiteral("定长 CHAR 尾随空格填充导致的文本表示差异，去空格后一致，判定为假阳性。");
                    ++out.falsePositiveCount;
                } else if (oracleEmptyAsNull &&
                           ((detail.sourceValue.isEmpty() &&
                             (detail.targetValue.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0 ||
                              detail.targetValue == QLatin1String("(null)"))) ||
                            (detail.targetValue.isEmpty() &&
                             (detail.sourceValue.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0 ||
                              detail.sourceValue == QLatin1String("(null)"))))) {
                    attr.classification = QStringLiteral("null_empty_compat");
                    attr.isFalsePositive = true;
                    attr.explanation = QStringLiteral("Oracle/达梦方言空字符串与 NULL 等价语义差异，判定为兼容假阳性。");
                    ++out.falsePositiveCount;
                } else {
                    attr.classification = QStringLiteral("real_data_mismatch");
                    attr.isFalsePositive = false;
                    attr.explanation = QStringLiteral("字段值存在实质性不一致（源=%1，目标=%2），请使用核对 SQL 进一步排查。")
                                           .arg(detail.sourceValue, detail.targetValue);
                    ++out.realMismatchCount;
                }
            }
            out.attributions.push_back(std::move(attr));
        }
    }

    int rowMismatchTables = 0;
    for (const auto &rc : verification.rowCounts) {
        if (!rc.matched)
            ++rowMismatchTables;
    }
    if (rowMismatchTables > 0) {
        out.postMigrationActions << QStringLiteral("共 %1 张表源/目标总行数不一致，建议进入待处理队列执行单表重迁或增量核对。")
                                        .arg(rowMismatchTables);
    }

    int invalidRoutines = 0;
    for (const auto &rt : verification.routineChecks) {
        if (!rt.valid)
            ++invalidRoutines;
    }
    if (invalidRoutines > 0) {
        out.postMigrationActions << QStringLiteral("存在 %1 个目标库无效例程（视图/函数/存储过程/触发器），建议在队列中使用 AI 改写并重新编译。")
                                        .arg(invalidRoutines);
    }

    int missingFks = 0;
    for (const auto &fk : verification.foreignKeyChecks) {
        if (!fk.existsInTarget)
            ++missingFks;
    }
    if (missingFks > 0) {
        out.postMigrationActions << QStringLiteral("有 %1 个外键约束尚未在目标库生效，请在数据清理完成后补齐 S6 外键。")
                                        .arg(missingFks);
    }

    out.summary = QStringLiteral("抽样对比共归因 %1 项：其中格式/精度假阳性 %2 项（可忽略），真实数据/缺失行差异 %3 项；行数异常表 %4 张，无效例程 %5 个，缺失外键 %6 个。")
                      .arg(out.attributions.size())
                      .arg(out.falsePositiveCount)
                      .arg(out.realMismatchCount)
                      .arg(rowMismatchTables)
                      .arg(invalidRoutines)
                      .arg(missingFks);

    if (llmInvoker) {
        QJsonObject digest;
        digest.insert(QStringLiteral("falsePositiveCount"), out.falsePositiveCount);
        digest.insert(QStringLiteral("realMismatchCount"), out.realMismatchCount);
        digest.insert(QStringLiteral("rowMismatchTables"), rowMismatchTables);
        digest.insert(QStringLiteral("invalidRoutines"), invalidRoutines);
        digest.insert(QStringLiteral("missingFks"), missingFks);
        QJsonArray attrPatterns;
        for (int i = 0; i < qMin(12, static_cast<int>(out.attributions.size())); ++i) {
            const auto &a = out.attributions.at(i);
            attrPatterns.append(QJsonObject{
                {QStringLiteral("table"), a.tableName},
                {QStringLiteral("column"), a.columnName},
                {QStringLiteral("classification"), a.classification},
                {QStringLiteral("isFalsePositive"), a.isFalsePositive}
            });
        }
        digest.insert(QStringLiteral("samplePatterns"), attrPatterns);

        const QJsonArray messages{
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("system")},
                {QStringLiteral("content"),
                 QStringLiteral("你是 Quesail 迁移校验归因专家（S7）。请依据差异统计摘要返回 JSON 对象："
                                "{\"summary\": string, \"postMigrationActions\": [string]}。不要包含无关猜测。")}
            },
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(digest).toJson(QJsonDocument::Compact))}
            }
        };
        QString rawResp, invokeErr;
        if (llmInvoker(messages, rawResp, invokeErr)) {
            QJsonObject root;
            if (tryParseJsonObjectFromText(rawResp, root)) {
                out.usedRemoteLlm = true;
                const QString llmSum = root.value(QStringLiteral("summary")).toString().trimmed();
                if (!llmSum.isEmpty())
                    out.summary = llmSum;
                mergeUniqueStrings(out.postMigrationActions, readStringListField(root, QStringLiteral("postMigrationActions")));
            }
        }
    }

    MigrationMemoryDecision verifyDec;
    verifyDec.id = QStringLiteral("dec_verify_attribution");
    verifyDec.scope = QStringLiteral("global:s7_verification");
    verifyDec.decision = QStringLiteral("false_positive=%1,real_mismatch=%2")
                             .arg(out.falsePositiveCount)
                             .arg(out.realMismatchCount);
    verifyDec.rationale = out.summary;
    upsertMemoryDecision(memory, verifyDec);

    appendCopilotMessage(memory, {
        QStringLiteral("assistant"),
        nowUtcIso(),
        QStringLiteral("S7"),
        {},
        QStringLiteral("[AI 差异归因] %1").arg(out.summary)
    });
    persistMemoryBestEffort(memory, taskDir);
    return out;
}

MigrationReportAiSummary generateMigrationReportAiSummary(MigrationTaskMemory &memory,
                                                          const QString &taskDir,
                                                          const MigrationTaskReport &report,
                                                          const MigrationReportAnalysis &analysis,
                                                          const MigrationLlmInvoker &llmInvoker) {
    MigrationReportAiSummary summary;
    const QString srcName = databaseKindName(report.sourceDriver);
    const QString dstName = databaseKindName(report.targetDriver);

    summary.healthConclusion = QStringLiteral(
                                   "本次 %1 → %2 迁移任务（ID: %3）综合健康评分 %4 / 100（%5）："
                                   "共处理 %6 个条目，其中结构对象创建成功 %7 / %8 个，累计迁移数据 %9 行（失败 %10 行），"
                                   "已沉淀 L1 决策 %11 条与 L2 已验证改写规则 %12 条。")
                                   .arg(srcName, dstName, report.taskId)
                                   .arg(analysis.healthScore)
                                   .arg(analysis.healthGrade)
                                   .arg(analysis.totalItems)
                                   .arg(analysis.createdObjectCount)
                                   .arg(analysis.schemaObjectCount)
                                   .arg(analysis.migratedRows)
                                   .arg(analysis.failedRows)
                                   .arg(memory.l1Facts.confirmedDecisions.size())
                                   .arg(memory.l2VerifiedRules.size());

    bool hasSkippedColumnStore = false;
    QStringList skippedStorageObjects;
    for (const auto &obj : report.objects) {
        const bool isStorageSkip =
            (obj.disposition == ConversionDisposition::Skippable ||
             obj.storageTypeLabel.contains(QStringLiteral("列存储"), Qt::CaseInsensitive) ||
             obj.incompatibilityCategory.contains(QStringLiteral("物理存储"), Qt::CaseInsensitive) ||
             obj.objectName.contains(QStringLiteral("cci_"), Qt::CaseInsensitive));
        if (isStorageSkip && (obj.status == QLatin1String("skipped") || obj.status == QLatin1String("warning"))) {
            hasSkippedColumnStore = true;
            skippedStorageObjects << QStringLiteral("%1 (%2)").arg(obj.objectName,
                                                                     obj.storageTypeLabel.isEmpty() ? QStringLiteral("列存储/特定物理索引") : obj.storageTypeLabel);
            if (!obj.migrationRecommendation.trimmed().isEmpty() &&
                !summary.postMigrationIndexAdvice.contains(obj.migrationRecommendation.trimmed())) {
                summary.postMigrationIndexAdvice.append(obj.migrationRecommendation.trimmed());
            }
        }
    }

    if (analysis.unresolvedErrorCount > 0) {
        summary.residualRisks << QStringLiteral("仍有 %1 项未解决错误，请在待处理错误队列完成改写或手动标记修复后再切换流量。")
                                     .arg(analysis.unresolvedErrorCount);
    }
    if (hasSkippedColumnStore) {
        summary.residualRisks << QStringLiteral("目标库对 %1 缺少等价列存储物理索引能力，已按规则跳过并保留父表与数据；仅影响分析型查询性能，不影响数据完整性。")
                                     .arg(skippedStorageObjects.join(QStringLiteral("、")));
        summary.postMigrationIndexAdvice << QStringLiteral(
            "针对已跳过的列存储索引（%1），切勿在目标库盲目补建全字段 B 树索引；建议上线后依据真实高频分析 SQL 的过滤与排序列设计定向复合 B 树索引。")
                                                .arg(skippedStorageObjects.join(QStringLiteral("、")));
    }
    if (analysis.postConstraintsElapsedMs == 0 && analysis.dataTableCount > 0) {
        summary.postMigrationIndexAdvice << QStringLiteral("若 S6 外键与二级索引阶段未产生耗时或部分跳过，请核对目标表外键及热点查询索引是否完整建立。");
    }

    int rowMismatchCount = 0;
    for (const auto &rc : report.verification.rowCounts) {
        if (!rc.matched)
            ++rowMismatchCount;
    }
    if (rowMismatchCount > 0) {
        summary.residualRisks << QStringLiteral("S7 校验发现 %1 张表行数不一致，请核实是否为增量写入或 S5 部分失败。").arg(rowMismatchCount);
    }

    int invalidRoutines = 0;
    for (const auto &rt : report.verification.routineChecks) {
        if (!rt.valid)
            ++invalidRoutines;
    }
    if (invalidRoutines > 0) {
        summary.residualRisks << QStringLiteral("目标库存在 %1 个未通过编译检查的函数/存储过程/视图/触发器。").arg(invalidRoutines);
    }

    if (summary.residualRisks.isEmpty())
        summary.residualRisks << QStringLiteral("未发现阻塞业务切换的重大遗留风险，各对象与校验结果处于健康状态。");

    if (summary.postMigrationIndexAdvice.isEmpty()) {
        summary.postMigrationIndexAdvice << QStringLiteral("建议在业务切流前执行目标库统计信息收集（ANALYZE / UPDATE STATISTICS），以保证优化器生成最优执行计划。");
    }

    summary.preGoLiveChecklist
        << QStringLiteral("1. 确认 S7 对象数量核对与重点业务表 COUNT(*) 行数比对全部通过。")
        << QStringLiteral("2. 检查所有 S6 外键、唯一约束及触发器已启用且处于 VALID 状态。")
        << QStringLiteral("3. 对关键读/写接口执行目标库冒烟测试，验证中文字符长度、时间精度与自增序列连续性。")
        << QStringLiteral("4. 归档本次迁移任务与诊断报告，保留源库只读回退窗口直至稳定运行。");

    if (llmInvoker) {
        QJsonObject payload;
        payload.insert(QStringLiteral("sourceDriver"), srcName);
        payload.insert(QStringLiteral("targetDriver"), dstName);
        payload.insert(QStringLiteral("healthScore"), analysis.healthScore);
        payload.insert(QStringLiteral("healthGrade"), analysis.healthGrade);
        payload.insert(QStringLiteral("migratedRows"), analysis.migratedRows);
        payload.insert(QStringLiteral("failedRows"), analysis.failedRows);
        payload.insert(QStringLiteral("unresolvedErrors"), analysis.unresolvedErrorCount);
        payload.insert(QStringLiteral("skippedStorageObjects"), QJsonArray::fromStringList(skippedStorageObjects));
        payload.insert(QStringLiteral("baselineConclusion"), summary.healthConclusion);

        const QJsonArray messages{
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("system")},
                {QStringLiteral("content"),
                 QStringLiteral("你是 Quesail 跨库迁移报告总结专家（S8）。根据统计指标返回 JSON 对象："
                                "{\"healthConclusion\": string, \"residualRisks\": [string], "
                                "\"preGoLiveChecklist\": [string], \"postMigrationIndexAdvice\": [string]}。")}
            },
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact))}
            }
        };
        QString rawResp, invokeErr;
        if (llmInvoker(messages, rawResp, invokeErr)) {
            QJsonObject root;
            if (tryParseJsonObjectFromText(rawResp, root)) {
                summary.usedRemoteLlm = true;
                const QString conc = root.value(QStringLiteral("healthConclusion")).toString().trimmed();
                if (!conc.isEmpty())
                    summary.healthConclusion = conc;
                mergeUniqueStrings(summary.residualRisks, readStringListField(root, QStringLiteral("residualRisks")));
                mergeUniqueStrings(summary.preGoLiveChecklist, readStringListField(root, QStringLiteral("preGoLiveChecklist")));
                mergeUniqueStrings(summary.postMigrationIndexAdvice, readStringListField(root, QStringLiteral("postMigrationIndexAdvice")));
            }
        }
    }

    appendCopilotMessage(memory, {
        QStringLiteral("assistant"),
        nowUtcIso(),
        QStringLiteral("S8"),
        {},
        QStringLiteral("[AI 报告总结] %1").arg(summary.healthConclusion)
    });
    persistMemoryBestEffort(memory, taskDir);
    return summary;
}

void attachAiSummaryToReport(MigrationTaskReport &report,
                             const MigrationReportAiSummary &summary) {
    report.aiHealthSummary = summary.healthConclusion.trimmed();
    report.aiResidualRisks = summary.residualRisks;
    report.aiPreGoLiveChecklist = summary.preGoLiveChecklist;
    report.aiIndexRecommendations = summary.postMigrationIndexAdvice;
}

SanitizedSampleResult sanitizeMigrationSampleRows(const MigrationTaskMemory &memory,
                                                  const QueryResult &rawRows,
                                                  int maxRows,
                                                  const PiiMaskingConfig *piiConfig) {
    SanitizedSampleResult result;
    if (!memory.allowSampleInspect) {
        result.error = QStringLiteral("已禁止读取源库样本数据：默认仅允许元数据、DDL 与脱敏误差摘要；如需抽样，请在任务记忆中显式开启「允许抽样脱敏数据（最多 5 行）」。");
        return result;
    }

    const int cappedRows = qBound(1, maxRows, 5);
    QueryResult sliced = rawRows;
    if (sliced.rows.size() > cappedRows) {
        sliced.rows.resize(cappedRows);
        sliced.truncated = true;
    }

    PiiMaskingConfig effectiveConfig = piiConfig ? *piiConfig : defaultPiiMaskingConfig();
    effectiveConfig.enabled = true;

    QueryResult masked = sliced;
    int maskedCount = 0;
    const int colCount = masked.columns.size();
    static const QRegularExpression secretColRe(
        QStringLiteral("(?i)(password|passwd|pwd|secret|token|credential|api_?key|private_?key|salt)"));

    for (auto &row : masked.rows) {
        for (int c = 0; c < row.size(); ++c) {
            const QString colName = (c < colCount) ? masked.columns.at(c) : QString{};
            const QVariant orig = row.at(c);
            if (!orig.isValid() || orig.isNull())
                continue;

            bool cellMasked = false;
            QVariant newVal = maskCellValue(colName, orig, effectiveConfig, &cellMasked);
            if (!cellMasked && secretColRe.match(colName).hasMatch()) {
                newVal = QStringLiteral("***");
                cellMasked = true;
            }
            if (cellMasked || newVal != orig)
                ++maskedCount;
            row[c] = newVal;
        }
    }

    result.allowed = true;
    result.maskedRows = std::move(masked);
    result.maskedCellCount = maskedCount;
    return result;
}

SanitizedSampleResult inspectMigrationSourceSample(const MigrationTaskMemory &memory,
                                                   const ConnectionProfile &sourceProfile,
                                                   const QString &schema,
                                                   const QString &tableName,
                                                   int maxRows,
                                                   const PiiMaskingConfig *piiConfig,
                                                   const Cancellation &cancel) {
    if (!memory.allowSampleInspect) {
        SanitizedSampleResult refused;
        refused.allowed = false;
        refused.error = QStringLiteral("已禁止读取源库样本数据：默认仅允许元数据与 DDL；请先开启「允许抽样脱敏数据（最多 5 行）」开关。");
        return refused;
    }

    const int cappedRows = qBound(1, maxRows, 5);
    try {
        auto db = connectDatabase(sourceProfile);
        if (!db) {
            SanitizedSampleResult fail;
            fail.allowed = false;
            fail.error = QStringLiteral("无法建立源库只读采样连接");
            return fail;
        }
        const QString sql = buildBoundedSampleSelectSql(sourceProfile, schema, tableName, cappedRows);
        QueryLimits limits;
        limits.maxRows = cappedRows;
        limits.maxBytes = 1024 * 1024;
        limits.maxCellBytes = 4096;
        const QueryResult raw = db->execute(sql, limits, cancel);
        return sanitizeMigrationSampleRows(memory, raw, cappedRows, piiConfig);
    } catch (const std::exception &ex) {
        SanitizedSampleResult fail;
        fail.allowed = false;
        fail.error = QString::fromUtf8(ex.what());
        return fail;
    }
}

namespace {

bool isExecutableL4RewriteRule(const MigrationDialectKbRule &rule) {
    if (!rule.enabled || rule.sourcePattern.trimmed().isEmpty())
        return false;
    static const QStringList kAbstractPlaceholders = {
        QStringLiteral("<SCHEMA>"), QStringLiteral("<OBJECT>"),
        QStringLiteral("<LITERAL>"), QStringLiteral("<EMAIL>"),
        QStringLiteral("<NUMBER>"), QStringLiteral("<SECRET>")
    };
    for (const QString &ph : kAbstractPlaceholders) {
        if (rule.sourcePattern.contains(ph) || rule.targetPattern.contains(ph))
            return false;
    }
    return true;
}

MigrationVerifiedRule kbRuleAsTempVerifiedRule(const MigrationDialectKbRule &kbRule) {
    MigrationVerifiedRule r;
    r.ruleId = QStringLiteral("l4_") + kbRule.kbRuleId;
    r.phase = kbRule.phase;
    r.errorCode = kbRule.errorCode;
    r.errorSignature = kbRule.errorSignature;
    r.errorCategory = kbRule.errorCategory;
    r.sourcePattern = kbRule.sourcePattern;
    r.targetPattern = kbRule.targetPattern;
    r.rationale = kbRule.rationale;
    r.regexMode = kbRule.regexMode;
    r.hitCount = kbRule.verifiedCount;
    r.enabled = kbRule.enabled;
    return r;
}

} // namespace

L4PlanApplicationResult applyKnowledgeBaseToMigrationPlan(MigrationTaskPlan &plan,
                                                          MigrationTaskMemory &memory,
                                                          const MigrationDialectKnowledgeBase &kb,
                                                          DatabaseKind sourceDriver,
                                                          DatabaseKind targetDriver,
                                                          const QString &taskDir) {
    L4PlanApplicationResult result;
    result.mountedRuleCount = mountKnowledgeBaseRulesIntoTaskMemory(memory, kb, sourceDriver, targetDriver);

    const auto kbRules = queryKnowledgeBaseRulesForDialects(kb, sourceDriver, targetDriver, true);
    QVector<MigrationDialectKbRule> execRules;
    execRules.reserve(kbRules.size());
    for (const auto &r : kbRules) {
        if (isExecutableL4RewriteRule(r))
            execRules.push_back(r);
    }
    if (execRules.isEmpty()) {
        if (result.mountedRuleCount > 0)
            persistMemoryBestEffort(memory, taskDir);
        return result;
    }

    auto tryRewriteItem = [&](const QString &objectKey,
                              const QString &targetName,
                              MigrationObjectKind kind,
                              ConversionDisposition disp,
                              bool allowAi,
                              bool manuallyEdited,
                              QString &ddl,
                              QString *splitBaseSqlOpt,
                              QStringList &notes) {
        if (disp == ConversionDisposition::Skippable || !allowAi || manuallyEdited || ddl.trimmed().isEmpty())
            return;

        QString currentDdl = ddl;
        QString currentSplit = splitBaseSqlOpt ? *splitBaseSqlOpt : QString{};
        QStringList hitNotes;
        QStringList hitRuleIds;

        for (const auto &kbRule : execRules) {
            const MigrationVerifiedRule vr = kbRuleAsTempVerifiedRule(kbRule);
            bool changedDdl = false;
            const QString cand = applyVerifiedRewriteRule(vr, currentDdl, &changedDdl);
            if (!changedDdl)
                continue;

            const auto guard = validateMigrationAiCandidate(
                cand, targetDriver, kind, targetName, disp, allowAi, &memory, objectKey);
            if (!guard.allowed)
                continue;

            currentDdl = cand;
            if (splitBaseSqlOpt && !currentSplit.trimmed().isEmpty()) {
                bool changedSplit = false;
                const QString splitCand = applyVerifiedRewriteRule(vr, currentSplit, &changedSplit);
                if (changedSplit)
                    currentSplit = splitCand;
            }
            hitRuleIds << kbRule.kbRuleId;
            hitNotes << QStringLiteral("命中 L4 方言知识库规则[%1]：%2")
                            .arg(kbRule.kbRuleId,
                                 kbRule.rationale.trimmed().isEmpty() ? kbRule.targetPattern : kbRule.rationale);
        }

        if (!hitRuleIds.isEmpty()) {
            ddl = currentDdl;
            if (splitBaseSqlOpt)
                *splitBaseSqlOpt = currentSplit;
            for (const QString &n : hitNotes) {
                if (!notes.contains(n))
                    notes.append(n);
            }
            ++result.objectsUpdated;
            result.rulesAppliedCount += static_cast<int>(hitRuleIds.size());
            if (!result.updatedObjectKeys.contains(objectKey))
                result.updatedObjectKeys.append(objectKey);
            for (const QString &rid : hitRuleIds) {
                if (!result.appliedRuleIds.contains(rid))
                    result.appliedRuleIds.append(rid);
            }
        }
    };

    for (auto &obj : plan.objects) {
        const QString tName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        QString *splitPtr = (obj.kind == MigrationObjectKind::Table && !obj.splitDdl.baseTableSql.isEmpty())
                                ? &obj.splitDdl.baseTableSql
                                : nullptr;
        tryRewriteItem(obj.objectKey, tName, obj.kind, obj.disposition, obj.allowAiSuggestion,
                       obj.manuallyEdited, obj.convertedDdl, splitPtr, obj.conversionNotes);

        for (auto &sub : obj.subObjects) {
            const QString sName = sub.targetName.trimmed().isEmpty() ? sub.name : sub.targetName.trimmed();
            tryRewriteItem(sub.objectKey, sName, sub.kind, sub.disposition, sub.allowAiSuggestion,
                           sub.manuallyEdited, sub.convertedDdl, nullptr, sub.conversionNotes);
        }
    }

    if (result.objectsUpdated > 0) {
        appendCopilotMessage(memory, {
            QStringLiteral("system"),
            nowUtcIso(),
            QStringLiteral("S4"),
            {},
            QStringLiteral("[L4 先验应用] 新任务自动挂载 %1 条 L4 规则，已在零重试前预优化 %2 个对象 DDL（应用 %3 次规则）。")
                .arg(result.mountedRuleCount)
                .arg(result.objectsUpdated)
                .arg(result.rulesAppliedCount)
        });
    }
    if (result.mountedRuleCount > 0 || result.objectsUpdated > 0)
        persistMemoryBestEffort(memory, taskDir);
    return result;
}

} // namespace quesail
