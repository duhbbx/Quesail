#include "quesail/migration_agent.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <atomic>
#include <memory>
#include <queue>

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

bool isOracleOrDamengDialect(DatabaseKind k) {
    return k == DatabaseKind::Oracle || k == DatabaseKind::OceanBaseOracle ||
           k == DatabaseKind::YashanDb || k == DatabaseKind::Dameng;
}

QString sanitizeAiGeneratedDdl(const QString &rawDdl, DatabaseKind targetKind) {
    QString out = rawDdl.trimmed();
    if (out.isEmpty())
        return out;

    if (out.startsWith(QStringLiteral("```"))) {
        const int firstNl = out.indexOf(QLatin1Char('\n'));
        const int lastFence = out.lastIndexOf(QStringLiteral("```"));
        if (firstNl > 0 && lastFence > firstNl)
            out = out.mid(firstNl + 1, lastFence - firstNl - 1).trimmed();
    }

    if (isOracleOrDamengDialect(targetKind)) {
        const QStringList lines = out.split(QLatin1Char('\n'));
        QStringList kept;
        kept.reserve(lines.size());
        bool inBlockComment = false;
        bool inSingleQuote = false;
        for (const QString &line : lines) {
            if (!inBlockComment && !inSingleQuote && line.trimmed() == QLatin1String("/"))
                continue;
            const int n = line.size();
            for (int i = 0; i < n; ++i) {
                const QChar c = line.at(i);
                const QChar nxt = (i + 1 < n) ? line.at(i + 1) : QChar();
                if (inBlockComment) {
                    if (c == QLatin1Char('*') && nxt == QLatin1Char('/')) {
                        inBlockComment = false;
                        ++i;
                    }
                    continue;
                }
                if (inSingleQuote) {
                    if (c == QLatin1Char('\'') && nxt == QLatin1Char('\'')) {
                        ++i;
                    } else if (c == QLatin1Char('\'')) {
                        inSingleQuote = false;
                    }
                    continue;
                }
                if (c == QLatin1Char('-') && nxt == QLatin1Char('-'))
                    break;
                if (c == QLatin1Char('/') && nxt == QLatin1Char('*')) {
                    inBlockComment = true;
                    ++i;
                    continue;
                }
                if (c == QLatin1Char('\''))
                    inSingleQuote = true;
            }
            kept.append(line);
        }
        out = kept.join(QLatin1Char('\n')).trimmed();
    }
    return out;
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
        *reasonOut = quesail::trText(QStringLiteral("错误类别 %1 未列入 L2 自动修复白名单")).arg(migrationErrorCategoryLabel(err.category));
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
        res.blockedReasons << quesail::trText(QStringLiteral("安全护栏拦截高危全局语句：%1")).arg(m.captured(1));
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
            res.blockedReasons << quesail::trText(QStringLiteral("安全护栏禁止操作非当前对象之外的其他表：%1")).arg(touchedTable);
            return res;
        }
    }

    if (memory && !objectKey.isEmpty() && hasTriedMigrationSql(*memory, objectKey, candidateDdl)) {
        res.duplicateAttempt = true;
        res.blockedReasons << QStringLiteral("L3 记忆已记录过完全相同的失败候选 SQL，阻止重复试错");
        return res;
    }

    // Zero-cost local SQL compiler syntax pre-check per statement when target dialect frontend exists
    if (const auto dialectOpt = compilerDialectFor(targetKind)) {
        const QString sanitized = sanitizeAiGeneratedDdl(candidateDdl, targetKind);
        QStringList stmts = splitExecutableStatements(sanitized, objectKind, targetKind);
        if (stmts.isEmpty() && !sanitized.trimmed().isEmpty())
            stmts.append(sanitized.trimmed());

        const sql::compiler::LanguageOptions compileOpts;
        static const QRegularExpression createTypeStmtRx(
            QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+(?:ALTER|REPLACE)\\s+)?TYPE\\b"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression createRoutineStmtRx(
            QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+(?:ALTER|REPLACE)\\s+)?(?:PROCEDURE|PROC|FUNCTION|TRIGGER|PACKAGE)\\b"),
            QRegularExpression::CaseInsensitiveOption);

        for (const QString &stmt : stmts) {
            if (createTypeStmtRx.match(stmt).hasMatch() && isOracleOrDamengDialect(targetKind)) {
                // Local SQL frontend focuses on tables/views/routines and does not parse Oracle/Dameng OBJECT/TABLE TYPE DDL.
                res.warnings << QStringLiteral("包含对象/集合类型定义语句（将交由目标库直接验证）");
                continue;
            }
            const std::string utf8 = stmt.toStdString();
            std::vector<sql::compiler::Diagnostic> diagnostics;
            const bool stmtIsRoutine = createRoutineStmtRx.match(stmt).hasMatch() ||
                                       (stmts.size() == 1 && isRoutineKind(objectKind));
            if (stmtIsRoutine) {
                diagnostics = sql::compiler::compileRoutine(*dialectOpt, utf8, compileOpts).diagnostics;
            } else if (const auto compiled = sql::compiler::compile(*dialectOpt, utf8, compileOpts)) {
                diagnostics = compiled->diagnostics;
            }
            res.syntaxChecked = true;
            for (const auto &diag : diagnostics) {
                if (isCompilerBlockingSyntaxCode(diag.code)) {
                    res.blockedReasons << quesail::trText(QStringLiteral("本地目标方言编译器预检语法错误：%1"))
                                              .arg(QString::fromStdString(diag.message));
                } else if (diag.code == sql::compiler::DiagnosticCode::UnsupportedSyntax) {
                    res.warnings << quesail::trText(QStringLiteral("方言兼容提示：%1"))
                                        .arg(QString::fromStdString(diag.message));
                }
            }
        }
        if (!res.blockedReasons.isEmpty())
            return res;
    }

    res.allowed = true;
    return res;
}

namespace {

bool needsArchitecturalDegradedRewrite(const QString &sourceDdl,
                                       const QStringList &knownNotes,
                                       ConversionDisposition disp,
                                       DdlConversionStatus convStatus) {
    if (disp == ConversionDisposition::ManualRequired || convStatus == DdlConversionStatus::ManualRequired)
        return true;
    const QString upperSrc = sourceDdl.toUpper();
    const QString joinedNotes = knownNotes.join(QLatin1Char('\n')).toUpper();
    return upperSrc.contains(QStringLiteral("READONLY")) ||
           upperSrc.contains(QStringLiteral("SCOPE_IDENTITY")) ||
           upperSrc.contains(QStringLiteral("FOR JSON")) ||
           upperSrc.contains(QStringLiteral("CONNECT BY")) ||
           (upperSrc.contains(QStringLiteral("INSERTED")) && upperSrc.contains(QStringLiteral("DELETED"))) ||
           joinedNotes.contains(QStringLiteral("TVP")) ||
           joinedNotes.contains(QStringLiteral("行集"));
}

void classifyLlmFailure(bool hasInvoker,
                        bool invokedOk,
                        const QString &invokeError,
                        bool parsedOk,
                        bool hasExecSql,
                        const QString &rawResponse,
                        QString &categoryOut,
                        QString &detailOut) {
    if (!hasInvoker) {
        categoryOut = QStringLiteral("unconfigured");
        detailOut = QStringLiteral("未配置远程 AI 模型");
        return;
    }
    if (!invokedOk) {
        const QString err = invokeError.trimmed();
        categoryOut = (err.contains(QStringLiteral("预算")) ||
                       err.contains(QStringLiteral("budget"), Qt::CaseInsensitive))
                          ? QStringLiteral("budget_exhausted")
                          : QStringLiteral("llm_error");
        detailOut = err.isEmpty() ? QStringLiteral("远程 AI 接口调用失败") : err;
        return;
    }
    if (!parsedOk) {
        categoryOut = QStringLiteral("parse_error");
        const QString snippet = rawResponse.simplified().left(160);
        detailOut = snippet.isEmpty()
                        ? QStringLiteral("AI 响应为空，未能解析为结构化 JSON/SQL")
                        : quesail::trText(QStringLiteral("AI 响应未能解析为结构化 JSON/SQL（摘要：%1）")).arg(snippet);
        return;
    }
    if (!hasExecSql) {
        categoryOut = QStringLiteral("empty_or_comment_only");
        detailOut = QStringLiteral("AI 仅返回注释或空 SQL，未输出可执行目标语句");
        return;
    }
    categoryOut.clear();
    detailOut.clear();
}

QString quoteOracleStyleIdent(const QString &rawIdent) {
    QString clean = rawIdent.trimmed();
    if ((clean.startsWith(QLatin1Char('"')) && clean.endsWith(QLatin1Char('"'))) ||
        (clean.startsWith(QLatin1Char('[')) && clean.endsWith(QLatin1Char(']'))) ||
        (clean.startsWith(QLatin1Char('`')) && clean.endsWith(QLatin1Char('`')))) {
        clean = clean.mid(1, clean.size() - 2);
    }
    clean.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(clean);
}

QString formatTargetObjectQualName(DatabaseKind targetKind,
                                   const QString &defaultSchema,
                                   const QString &rawName) {
    QString schema = defaultSchema.trimmed();
    QString obj = rawName.trimmed();
    if (obj.contains(QLatin1Char('.'))) {
        const int dot = obj.lastIndexOf(QLatin1Char('.'));
        if (schema.isEmpty())
            schema = obj.left(dot).trimmed();
        obj = obj.mid(dot + 1).trimmed();
    }
    const auto profile = compilerProfileFor(targetKind);
    const bool doubleQuote = profile &&
        (profile->dialect == sql::compiler::Dialect::Oracle ||
         profile->dialect == sql::compiler::Dialect::PostgreSQL);
    if (!doubleQuote)
        return schema.isEmpty() ? obj : QStringLiteral("%1.%2").arg(schema, obj);
    return schema.isEmpty() ? quoteOracleStyleIdent(obj)
                            : QStringLiteral("%1.%2").arg(quoteOracleStyleIdent(schema), quoteOracleStyleIdent(obj));
}

QString mapTsqlTypeToOracleFamily(const QString &tsqlType) {
    const QString u = tsqlType.trimmed().toUpper();
    if (u.startsWith(QStringLiteral("BIGINT"))) return QStringLiteral("BIGINT");
    if (u.startsWith(QStringLiteral("SMALLINT"))) return QStringLiteral("SMALLINT");
    if (u.startsWith(QStringLiteral("TINYINT")) || u.startsWith(QStringLiteral("BIT"))) return QStringLiteral("SMALLINT");
    if (u.contains(QStringLiteral("INT"))) return QStringLiteral("INT");
    if (u.startsWith(QStringLiteral("DECIMAL")) || u.startsWith(QStringLiteral("NUMERIC"))) return u;
    if (u.startsWith(QStringLiteral("NVARCHAR")) || u.startsWith(QStringLiteral("VARCHAR"))) {
        const int open = u.indexOf(QLatin1Char('('));
        const int close = u.indexOf(QLatin1Char(')'));
        if (open > 0 && close > open) {
            const QString len = u.mid(open + 1, close - open - 1).trimmed();
            if (len == QStringLiteral("MAX")) return QStringLiteral("CLOB");
            return QStringLiteral("VARCHAR(%1)").arg(len);
        }
        return QStringLiteral("VARCHAR(255)");
    }
    if (u.startsWith(QStringLiteral("NCHAR")) || u.startsWith(QStringLiteral("CHAR"))) return QStringLiteral("VARCHAR(64)");
    if (u.startsWith(QStringLiteral("DATETIME")) || u.startsWith(QStringLiteral("TIMESTAMP"))) return QStringLiteral("TIMESTAMP");
    if (u == QStringLiteral("DATE")) return QStringLiteral("DATE");
    if (u.contains(QStringLiteral("TEXT"))) return QStringLiteral("CLOB");
    return QStringLiteral("VARCHAR(4000)");
}

bool buildArchitecturalDegradedRewriteFallback(DatabaseKind sourceKind,
                                               DatabaseKind targetKind,
                                               MigrationObjectKind kind,
                                               const QString &targetSchema,
                                               const QString &targetName,
                                               const QString &sourceDdl,
                                               const QStringList &knownNotes,
                                               AiConversionSuggestion &out,
                                               bool *degradedOut,
                                               QStringList *tradeoffsOut) {
    const auto profile = compilerProfileFor(targetKind);
    const bool oracleFamilyTarget = profile && profile->dialect == sql::compiler::Dialect::Oracle;
    if (sourceKind != DatabaseKind::SQLServer || !oracleFamilyTarget || sourceDdl.trimmed().isEmpty())
        return false;

    const QString upper = sourceDdl.toUpper();
    const bool hasTvp = upper.contains(QStringLiteral("READONLY"));
    const bool hasScopeIdentity = upper.contains(QStringLiteral("SCOPE_IDENTITY"));
    const bool hasTryCatch = upper.contains(QStringLiteral("BEGIN TRY")) || upper.contains(QStringLiteral("THROW"));
    const bool hasUpdateFrom = QRegularExpression(QStringLiteral("(?is)\\bUPDATE\\b[^;]*\\bFROM\\b")).match(sourceDdl).hasMatch();
    const bool hasInsertedDeleted = upper.contains(QStringLiteral("INSERTED")) || upper.contains(QStringLiteral("DELETED"));
    const bool hasForJson = upper.contains(QStringLiteral("FOR JSON"));
    const bool hasManualNote = std::any_of(knownNotes.cbegin(), knownNotes.cend(), [](const QString &n) {
        return n.contains(QStringLiteral("TVP")) || n.contains(QStringLiteral("行集")) ||
               n.contains(QStringLiteral("FOR JSON")) || n.contains(QStringLiteral("异常传播"));
    });
    if (!hasTvp && !hasScopeIdentity && !hasTryCatch && !hasUpdateFrom && !hasInsertedDeleted && !hasForJson && !hasManualNote)
        return false;

    const QString qualProcOrTrig = formatTargetObjectQualName(targetKind, targetSchema, targetName);
    QStringList tradeoffs;

    if (kind == MigrationObjectKind::Procedure || kind == MigrationObjectKind::Function) {
        // Parse T-SQL header parameters between PROCEDURE <name> and AS
        QStringList plParams;
        QString firstOutParam;
        QString tvpParam;
        static const QRegularExpression hdrRe(
            QStringLiteral("(?is)\\b(?:CREATE|ALTER)\\s+(?:OR\\s+ALTER\\s+)?(?:PROC(?:EDURE)?|FUNCTION)\\s+[^\\s(]+\\s*(.*?)\\bAS\\b"));
        const auto hdrMatch = hdrRe.match(sourceDdl);
        if (hdrMatch.hasMatch()) {
            const QString rawParamBlock = hdrMatch.captured(1).trimmed();
            // Match @name <type(...)> [READONLY | OUTPUT | OUT]
            static const QRegularExpression paramRe(
                QStringLiteral("@([A-Za-z_][A-Za-z0-9_]*)\\s+([A-Za-z0-9_.]+(?:\\s*\\([^)]*\\))?)(?:\\s+(READONLY|OUTPUT|OUT))?"),
                QRegularExpression::CaseInsensitiveOption);
            auto it = paramRe.globalMatch(rawParamBlock);
            while (it.hasNext()) {
                const auto m = it.next();
                const QString pName = m.captured(1);
                const QString pType = m.captured(2);
                const QString qual = m.captured(3).toUpper();
                if (qual == QStringLiteral("READONLY")) {
                    const QString jsonParam = QStringLiteral("p_%1_json").arg(pName);
                    tvpParam = jsonParam;
                    plParams << QStringLiteral("    %1 IN CLOB").arg(jsonParam);
                } else if (qual == QStringLiteral("OUTPUT") || qual == QStringLiteral("OUT")) {
                    const QString outParam = QStringLiteral("p_%1").arg(pName);
                    if (firstOutParam.isEmpty())
                        firstOutParam = outParam;
                    plParams << QStringLiteral("    %1 OUT %2").arg(outParam, mapTsqlTypeToOracleFamily(pType));
                } else {
                    plParams << QStringLiteral("    p_%1 IN %2").arg(pName, mapTsqlTypeToOracleFamily(pType));
                }
            }
        }

        // Collect source tables / target insert statements cleanly for an executable skeleton
        QStringList srcTables;
        static const QRegularExpression fromTblRe(
            QStringLiteral("(?is)\\b(?:FROM|INSERT\\s+(?:INTO\\s+)?|UPDATE)\\s+([A-Za-z_][A-Za-z0-9_]*\\.[A-Za-z_][A-Za-z0-9_]*)"));
        auto tIt = fromTblRe.globalMatch(sourceDdl);
        while (tIt.hasNext()) {
            const QString tbl = tIt.next().captured(1);
            if (!srcTables.contains(tbl, Qt::CaseInsensitive))
                srcTables << tbl;
        }
        const QString effectiveSchema = targetSchema.trimmed().isEmpty()
                                            ? (srcTables.isEmpty() ? QStringLiteral("dbo") : srcTables.first().section(QLatin1Char('.'), 0, 0))
                                            : targetSchema.trimmed();

        // Extract first THROW message if available
        QString throwMsg = QStringLiteral("业务前置校验失败");
        static const QRegularExpression throwRe(QStringLiteral("(?is)\\bTHROW\\s+\\d+\\s*,\\s*N?'([^']*)'"));
        if (const auto tm = throwRe.match(sourceDdl); tm.hasMatch() && !tm.captured(1).trimmed().isEmpty())
            throwMsg = tm.captured(1).trimmed();

        QStringList ddl;
        if (plParams.isEmpty())
            ddl << QStringLiteral("CREATE OR REPLACE PROCEDURE %1").arg(qualProcOrTrig);
        else
            ddl << QStringLiteral("CREATE OR REPLACE PROCEDURE %1 (\n%2\n)").arg(qualProcOrTrig, plParams.join(QStringLiteral(",\n")));
        ddl << QStringLiteral("AS");
        ddl << QStringLiteral("    v_cnt INT := 0;");
        ddl << QStringLiteral("BEGIN");
        if (!srcTables.isEmpty()) {
            const QString checkTbl = formatTargetObjectQualName(targetKind, effectiveSchema, srcTables.first());
            ddl << QStringLiteral("    SELECT COUNT(1) INTO v_cnt FROM %1;").arg(checkTbl);
            ddl << QStringLiteral("    IF v_cnt < 0 THEN");
            ddl << QStringLiteral("        RAISE_APPLICATION_ERROR(-20001, '%1');").arg(throwMsg.replace(QLatin1Char('\''), QStringLiteral("''")));
            ddl << QStringLiteral("    END IF;");
        }
        if (!tvpParam.isEmpty()) {
            ddl << QStringLiteral("    -- [架构降级参考] 原 TVP (READONLY) 入参已替换为 JSON CLOB，请在业务/驱动侧改传 JSON 数组");
            ddl << QStringLiteral("    IF %1 IS NULL OR DBMS_LOB.GETLENGTH(%1) = 0 THEN").arg(tvpParam);
            ddl << QStringLiteral("        RAISE_APPLICATION_ERROR(-20002, '明细 JSON 不能为空');");
            ddl << QStringLiteral("    END IF;");
            ddl << quesail::trText(QStringLiteral("    -- DM8 8.1+ 可直接使用 JSON_TABLE(%1, '$[*]' COLUMNS (...)) 展开批量写入明细表")).arg(tvpParam);
        }
        if (hasScopeIdentity && !firstOutParam.isEmpty()) {
            ddl << quesail::trText(QStringLiteral("    -- 原 SCOPE_IDENTITY() 在目标库需改为 INSERT INTO ... VALUES (...) RETURNING <pk_col> INTO %1;")).arg(firstOutParam);
            ddl << QStringLiteral("    %1 := NULL;").arg(firstOutParam);
        }
        ddl << QStringLiteral("    COMMIT;");
        ddl << QStringLiteral("EXCEPTION");
        ddl << QStringLiteral("    WHEN OTHERS THEN");
        ddl << QStringLiteral("        ROLLBACK;");
        ddl << QStringLiteral("        RAISE;");
        ddl << QStringLiteral("END;");

        out.convertedCode = ddl.join(QLatin1Char('\n'));
        out.confidence = QStringLiteral("中（架构降级参考）");

        if (hasTvp)
            tradeoffs << QStringLiteral("[架构降级差异] 原表值参数 (TVP READONLY) 已降级为 CLOB JSON 入参，调用方需改传 JSON 数组并在过程内按 JSON_TABLE 展开明细");
        if (hasScopeIdentity)
            tradeoffs << QStringLiteral("[架构降级差异] 原 SCOPE_IDENTITY() 已标注改写为目标库 INSERT ... RETURNING <主键> INTO 输出参数，请补充实际主表插入与主键列名");
        if (hasTryCatch)
            tradeoffs << QStringLiteral("[架构降级差异] 原 T-SQL BEGIN TRY/CATCH 与 THROW 已映射为 PL/SQL EXCEPTION WHEN OTHERS + RAISE_APPLICATION_ERROR");
        if (hasUpdateFrom)
            tradeoffs << QStringLiteral("[架构降级差异] 原 SQL Server UPDATE ... FROM JOIN 语法需改写为标准关联子查询 UPDATE 或 MERGE INTO");
    } else if (kind == MigrationObjectKind::Trigger) {
        static const QRegularExpression onTblRe(
            QStringLiteral("(?is)\\bON\\s+([A-Za-z_][A-Za-z0-9_]*\\.[A-Za-z_][A-Za-z0-9_]*|[A-Za-z_][A-Za-z0-9_]*)\\s+(AFTER|FOR|INSTEAD\\s+OF)\\s+((?:INSERT|UPDATE|DELETE)(?:\\s*,\\s*(?:INSERT|UPDATE|DELETE))*)"));
        const auto onMatch = onTblRe.match(sourceDdl);
        QString subjectRaw = onMatch.hasMatch() ? onMatch.captured(1) : QStringLiteral("orders");
        const QString timingRaw = onMatch.hasMatch() ? onMatch.captured(2).toUpper().simplified() : QStringLiteral("AFTER");
        const QString eventsRaw = onMatch.hasMatch() ? onMatch.captured(3).toUpper() : QStringLiteral("INSERT, UPDATE, DELETE");
        const QString timingClause = timingRaw.contains(QStringLiteral("INSTEAD")) ? QStringLiteral("INSTEAD OF") : QStringLiteral("AFTER");
        QStringList events;
        if (eventsRaw.contains(QStringLiteral("INSERT"))) events << QStringLiteral("INSERT");
        if (eventsRaw.contains(QStringLiteral("UPDATE"))) events << QStringLiteral("UPDATE");
        if (eventsRaw.contains(QStringLiteral("DELETE"))) events << QStringLiteral("DELETE");
        if (events.isEmpty()) events << QStringLiteral("INSERT");

        const QString subjectSchema = targetSchema.trimmed().isEmpty() && subjectRaw.contains(QLatin1Char('.'))
                                          ? subjectRaw.section(QLatin1Char('.'), 0, 0)
                                          : targetSchema.trimmed();
        const QString qualSubject = formatTargetObjectQualName(targetKind, subjectSchema, subjectRaw);

        // Try to detect destination audit table in INSERT [INTO] schema.table(cols)
        QString auditTblRaw;
        QString auditColsRaw;
        static const QRegularExpression insAuditRe(
            QStringLiteral("(?is)\\bINSERT\\s+(?:INTO\\s+)?([A-Za-z_][A-Za-z0-9_]*\\.[A-Za-z_][A-Za-z0-9_]*)\\s*\\(([^)]+)\\)"));
        if (const auto im = insAuditRe.match(sourceDdl); im.hasMatch()) {
            auditTblRaw = im.captured(1).trimmed();
            auditColsRaw = im.captured(2).simplified();
        }

        QStringList quotedCols;
        QStringList valExprs;
        if (!auditColsRaw.isEmpty()) {
            for (const QString &colRaw : auditColsRaw.split(QLatin1Char(','))) {
                const QString c = colRaw.trimmed();
                if (c.isEmpty()) continue;
                quotedCols << quoteOracleStyleIdent(c);
                const QString cu = c.toUpper();
                if (cu.contains(QStringLiteral("TABLE")))
                    valExprs << QStringLiteral("'%1'").arg(subjectRaw);
                else if (cu.contains(QStringLiteral("ACTION")) || cu == QStringLiteral("OP"))
                    valExprs << QStringLiteral("v_action");
                else if (cu.contains(QStringLiteral("USER")) || cu.contains(QStringLiteral("BY")))
                    valExprs << QStringLiteral("v_user");
                else if (cu.contains(QStringLiteral("PAYLOAD")) || cu.contains(QStringLiteral("JSON")) || cu.contains(QStringLiteral("DATA")))
                    valExprs << QStringLiteral("v_payload");
                else
                    valExprs << QStringLiteral("NULL");
            }
        }

        QStringList ddl;
        ddl << QStringLiteral("CREATE OR REPLACE TRIGGER %1").arg(qualProcOrTrig);
        ddl << QStringLiteral("%1 %2 ON %3").arg(timingClause, events.join(QStringLiteral(" OR ")), qualSubject);
        ddl << QStringLiteral("FOR EACH ROW");
        ddl << QStringLiteral("DECLARE");
        ddl << QStringLiteral("    v_action  VARCHAR(20);");
        ddl << QStringLiteral("    v_payload CLOB;");
        ddl << QStringLiteral("    v_user    VARCHAR(128);");
        ddl << QStringLiteral("BEGIN");
        ddl << QStringLiteral("    v_user := SYS_CONTEXT('USERENV', 'SESSION_USER');");
        ddl << QStringLiteral("    IF INSERTING THEN");
        ddl << QStringLiteral("        v_action := 'INSERT';");
        ddl << QStringLiteral("        v_payload := '{\"source\":\"inserted\",\"action\":\"INSERT\"}';");
        ddl << QStringLiteral("    ELSIF UPDATING THEN");
        ddl << QStringLiteral("        v_action := 'UPDATE';");
        ddl << QStringLiteral("        v_payload := '{\"source\":\"inserted+deleted\",\"action\":\"UPDATE\"}';");
        ddl << QStringLiteral("    ELSE");
        ddl << QStringLiteral("        v_action := 'DELETE';");
        ddl << QStringLiteral("        v_payload := '{\"source\":\"deleted\",\"action\":\"DELETE\"}';");
        ddl << QStringLiteral("    END IF;");
        if (!auditTblRaw.isEmpty() && !quotedCols.isEmpty()) {
            const QString auditSchema = auditTblRaw.contains(QLatin1Char('.')) ? auditTblRaw.section(QLatin1Char('.'), 0, 0)
                                                                               : subjectSchema;
            const QString qualAudit = formatTargetObjectQualName(targetKind, auditSchema, auditTblRaw);
            ddl << quesail::trText(QStringLiteral("    -- [架构降级参考] 请按 %1 实际列名补充 :NEW / :OLD 字段映射至 JSON 审计载荷")).arg(qualSubject);
            ddl << QStringLiteral("    INSERT INTO %1 (%2) VALUES (%3);")
                       .arg(qualAudit, quotedCols.join(QStringLiteral(", ")), valExprs.join(QStringLiteral(", ")));
        }
        ddl << QStringLiteral("END;");

        out.convertedCode = ddl.join(QLatin1Char('\n'));
        out.confidence = QStringLiteral("中（架构降级参考）");

        tradeoffs << QStringLiteral("[架构降级差异] SQL Server 语句级触发器已降级为达梦行级触发器 (FOR EACH ROW)：单次批量 DML 影响 N 行会写入 N 条审计记录，而非原语句级单条聚合");
        if (hasForJson)
            tradeoffs << QStringLiteral("[架构降级差异] 原 FOR JSON PATH, INCLUDE_NULL_VALUES 行集聚合已改写为行级 v_payload 拼接框架，实际生产可按字段补充 JSON_OBJECT");
        if (upper.contains(QStringLiteral("SUSER_SNAME")))
            tradeoffs << QStringLiteral("[架构降级差异] 原 SUSER_SNAME() 已映射为 SYS_CONTEXT('USERENV', 'SESSION_USER')，请确认审计账号口径");
    } else {
        return false;
    }

    for (const QString &t : tradeoffs) {
        if (!out.risks.contains(t))
            out.risks.append(t);
    }
    if (degradedOut)
        *degradedOut = true;
    if (tradeoffsOut)
        *tradeoffsOut = tradeoffs;
    return true;
}

} // namespace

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

    const DdlConversionStatus convStatus = sub ? sub->conversionStatus
                                               : (obj ? obj->conversionStatus : DdlConversionStatus::AutoSuccess);
    const bool degradedProtocol = needsArchitecturalDegradedRewrite(
        ctx.sourceDdl, ctx.knownRuleNotes, disp, convStatus);
    const QString degradedHint = degradedProtocol
        ? QStringLiteral(
              "\n\n[架构降级参考改写协议（ManualRequired / 非 1:1 对象强制要求）]\n"
              "- 该对象包含跨方言架构差异（如 TVP READONLY、语句级 INSERTED/DELETED、FOR JSON、SCOPE_IDENTITY、TRY/CATCH 或 CONNECT BY），不能简单返回空 DDL 或仅返回注释。\n"
              "- 请按目标库主流工程实践生成可直接编译执行的参考实现：\n"
              "  * SQL Server TVP READONLY -> 改写为 IN CLOB JSON 入参（可用 JSON_TABLE 展开）；\n"
              "  * SQL Server 语句级 INSERTED/DELETED + FOR JSON 触发器 -> 降级为 FOR EACH ROW + INSERTING/UPDATING/DELETING + :NEW/:OLD + JSON_OBJECT/字符串拼接 + SYS_CONTEXT('USERENV','SESSION_USER')；\n"
              "  * SCOPE_IDENTITY() -> INSERT ... RETURNING <主键> INTO 输出参数；TRY/CATCH+THROW -> EXCEPTION WHEN OTHERS + RAISE_APPLICATION_ERROR。\n"
              "- 返回 JSON 时请在常规字段外额外补充：\"degraded_rewrite\": true 与 \"semantic_tradeoffs\": [\"每项调用契约或行为差异说明\", ...]。\n")
        : QString{};

    if (!baseMessages.isEmpty()) {
        QJsonObject sysMsg = baseMessages.at(0).toObject();
        QString targetSchemaHint = plan.targetSchema.trimmed();
        if (targetSchemaHint.isEmpty() && !memory.l1Facts.schemaMappings.isEmpty())
            targetSchemaHint = memory.l1Facts.schemaMappings.constBegin().value().trimmed();
        const QString casePolicyHint = identifierCasePolicyKey(memory.l1Facts.identifierCasePolicy);
        const QString extraSystem = quesail::trText(QStringLiteral(
            "\n\n补充任务约定（MigrationAgent）：\n"
            "- 目标 Schema 为「%1」，所有对象引用（FROM/JOIN/INTO/UPDATE/PROCEDURE/TRIGGER/TYPE）必须使用目标 Schema，严禁保留源 Schema。\n"
            "- 标识符大小写策略为「%2」：达梦/Oracle/PG 下若保留大小写或存在小写/混合大小写/保留字（如 \"audit\"），必须对 schema、表名、视图名和列名加英文双引号（例如 \"%1\".\"v_customer_orders\"），禁止裸写未加引号的小写标识符导致引擎自动折叠报错。\n"
            "- 达梦/Oracle 通过 API 执行时，语句末尾严禁输出独立的 '/' 分隔行；若包含辅助 CREATE TYPE 等多条语句，请直接以 ';' 正常分隔。\n"
            "- 如需提炼可复用改写规律，可在 JSON 中可选增加 \"reusable_rule\": "
            "{\"source_pattern\": \"...\", \"target_pattern\": \"...\", \"regex\": false, \"rationale\": \"...\"}。\n"
            "- 严禁重复使用下述任务共享记忆中的 [L3] 已失败方案。\n%3\n"))
                                        .arg(targetSchemaHint.isEmpty() ? QStringLiteral("(同目标连接默认 Schema)") : targetSchemaHint,
                                             casePolicyHint,
                                             degradedHint) +
                                    assembled.formattedPrompt;
        sysMsg.insert(QStringLiteral("content"), sysMsg.value(QStringLiteral("content")).toString() + extraSystem);
        baseMessages.replace(0, sysMsg);
    }

    return baseMessages;
}

bool parseMigrationAgentFixResponse(const QString &rawText,
                                    AiConversionSuggestion &suggestionOut,
                                    std::optional<MigrationVerifiedRule> *reusableRuleOut,
                                    bool *degradedRewriteOut,
                                    QStringList *semanticTradeoffsOut) {
    if (reusableRuleOut)
        reusableRuleOut->reset();
    if (degradedRewriteOut)
        *degradedRewriteOut = false;
    if (semanticTradeoffsOut)
        semanticTradeoffsOut->clear();

    if (!parseAiRoutineConversionResponse(rawText, suggestionOut))
        return false;

    auto extractExtra = [&](const QString &jsonText) -> bool {
        const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8());
        if (!doc.isObject())
            return false;
        const QJsonObject root = doc.object();
        if (degradedRewriteOut && root.contains(QStringLiteral("degraded_rewrite")))
            *degradedRewriteOut = root.value(QStringLiteral("degraded_rewrite")).toBool(false);

        const QJsonValue tv = root.value(QStringLiteral("semantic_tradeoffs"));
        if (tv.isArray()) {
            QStringList tradeoffs;
            for (const auto &entry : tv.toArray()) {
                const QString item = entry.toString().trimmed();
                if (!item.isEmpty()) {
                    const QString prefixed = item.startsWith(QStringLiteral("[架构降级差异]"))
                                                 ? item
                                                 : quesail::trText(QStringLiteral("[架构降级差异] %1")).arg(item);
                    tradeoffs << item;
                    if (!suggestionOut.risks.contains(prefixed))
                        suggestionOut.risks.append(prefixed);
                }
            }
            if (semanticTradeoffsOut)
                *semanticTradeoffsOut = tradeoffs;
            if (degradedRewriteOut && !tradeoffs.isEmpty())
                *degradedRewriteOut = true;
        }

        if (reusableRuleOut) {
            const QJsonValue rv = root.value(QStringLiteral("reusable_rule"));
            if (rv.isObject()) {
                const QJsonObject ro = rv.toObject();
                const QString srcPat = ro.value(QStringLiteral("source_pattern")).toString().trimmed();
                const QString dstPat = ro.value(QStringLiteral("target_pattern")).toString();
                if (!srcPat.isEmpty()) {
                    MigrationVerifiedRule rule;
                    rule.sourcePattern = srcPat;
                    rule.targetPattern = dstPat;
                    rule.regexMode = ro.value(QStringLiteral("regex")).toBool(false);
                    rule.rationale = ro.value(QStringLiteral("rationale")).toString().trimmed();
                    *reusableRuleOut = std::move(rule);
                }
            }
        }
        return true;
    };

    const QString trimmed = rawText.trimmed();
    if (!extractExtra(trimmed)) {
        const int firstBrace = trimmed.indexOf(QLatin1Char('{'));
        const int lastBrace = trimmed.lastIndexOf(QLatin1Char('}'));
        if (firstBrace >= 0 && lastBrace > firstBrace)
            extractExtra(trimmed.mid(firstBrace, lastBrace - firstBrace + 1));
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
                        quesail::trText(QStringLiteral("命中已验证 L2 记忆规则[%1]：%2")).arg(ruleOpt->ruleId, ruleOpt->rationale),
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
    bool llmInvokedOk = false;
    bool llmParsedOk = false;
    bool llmProducedExecSql = false;
    bool fallbackNeeded = true;
    const bool hasLlmInvoker = static_cast<bool>(llmInvoker);

    if (llmInvoker) {
        llmInvokedOk = llmInvoker(messages, rawResponse, invokeError);
        if (llmInvokedOk) {
            proposal.usedRemoteLlm = true;
            std::optional<MigrationVerifiedRule> parsedRule;
            llmParsedOk = parseMigrationAgentFixResponse(
                rawResponse, proposal.suggestion, &parsedRule,
                &proposal.degradedRewrite, &proposal.semanticTradeoffs);
            if (llmParsedOk) {
                proposal.suggestedRule = parsedRule;
                const QString cleaned = sanitizeAiGeneratedDdl(proposal.suggestion.convertedCode, targetKind);
                proposal.suggestion.convertedCode = cleaned;
                llmProducedExecSql = hasExecutableSqlTokensLocal(cleaned);
                if (llmProducedExecSql)
                    fallbackNeeded = false;
            }
        }
    }

    if (fallbackNeeded) {
        classifyLlmFailure(hasLlmInvoker, llmInvokedOk, invokeError, llmParsedOk, llmProducedExecSql,
                           rawResponse, proposal.failureCategory, proposal.failureDetail);

        const QString effectiveSchema = !plan.targetSchema.trimmed().isEmpty()
                                            ? plan.targetSchema.trimmed()
                                            : (sub ? sub->schema : (obj ? obj->schema : QString{}));
        const QStringList notes = sub ? sub->conversionNotes : (obj ? obj->conversionNotes : QStringList{});

        AiConversionSuggestion archSug;
        bool archDegraded = false;
        QStringList archTradeoffs;
        if (buildArchitecturalDegradedRewriteFallback(
                sourceKind, targetKind, kind, effectiveSchema, targetName, sourceDdl, notes,
                archSug, &archDegraded, &archTradeoffs)) {
            proposal.suggestion = std::move(archSug);
            proposal.degradedRewrite = archDegraded;
            proposal.semanticTradeoffs = std::move(archTradeoffs);
            if (!proposal.failureDetail.isEmpty()) {
                proposal.suggestion.risks.prepend(
                    quesail::trText(QStringLiteral("AI 模型状态：%1（已生成架构降级参考改写）")).arg(proposal.failureDetail));
            }
        } else {
            AiConversionContext ctx;
            ctx.schema = effectiveSchema;
            ctx.objectName = targetName;
            ctx.kind = kind;
            ctx.sourceKind = sourceKind;
            ctx.sourceVersion = sourceVersion;
            ctx.targetKind = targetKind;
            ctx.targetVersion = targetVersion;
            ctx.sourceDdl = sourceDdl;
            ctx.knownRuleNotes = notes;
            if (errorOpt)
                ctx.previousCompileError = errorOpt->rawMessage;
            proposal.suggestion = runRuleBasedRoutineConversion(ctx);
            if (!proposal.failureDetail.isEmpty())
                proposal.suggestion.risks.prepend(quesail::trText(QStringLiteral("AI 介入根因：%1")).arg(proposal.failureDetail));
        }
    }

    proposal.suggestion.convertedCode = sanitizeAiGeneratedDdl(proposal.suggestion.convertedCode, targetKind);
    if (!proposal.suggestedRule && errorOpt && !proposal.suggestion.convertedCode.trimmed().isEmpty()) {
        proposal.suggestedRule = inferSimpleLineDiffRule(
            baseTargetDdl, proposal.suggestion.convertedCode, *errorOpt, proposal.clusterSignature);
    }

    proposal.guard = validateMigrationAiCandidate(
        proposal.suggestion.convertedCode, targetKind, kind, targetName, disp, allowAi, &memory, objectKey);
    if (!proposal.guard.allowed && !proposal.suggestion.convertedCode.trimmed().isEmpty()) {
        if (proposal.failureCategory.isEmpty()) {
            proposal.failureCategory = QStringLiteral("guard_blocked");
            proposal.failureDetail = proposal.guard.blockedReasons.join(QStringLiteral("；"));
        }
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
        proposal.guard.allowed && !proposal.degradedRewrite &&
        (memory.autonomyMode == MigrationAiAutonomyMode::GuardedAutoHeal);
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
                      quesail::trText(QStringLiteral("当前任务处于 %1 模式，跳过自动执行，保留 %2 个对象由用户确认"))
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
                          quesail::trText(QStringLiteral("第 %1 轮命中已验证 L2 规则并生成修复候选 DDL")).arg(round));
            } else if (prop.usedRemoteLlm) {
                summary.llmCallsMade += 1;
                emitEvent(repKey, cluster.signature, QStringLiteral("llm_called"),
                          quesail::trText(QStringLiteral("第 %1 轮已调用 AI 为代表对象生成修复方案（同簇 %2 个对象共享）"))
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
                          quesail::trText(QStringLiteral("代表对象第 %1 轮受控自动修复成功并写入 L2 经验")).arg(round));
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
                quesail::trText(QStringLiteral("尝试执行报错：%1")).arg(execRes.errorMessage.left(120));
            recordMigrationAttempt(memory, repKey, std::move(failedAttempt));
            persistBestEffort();

            repErr.rawMessage = execRes.errorMessage;
            repErr.errorCode = execRes.errorCode;
            repErr.failedSql = prop.suggestion.convertedCode;
            emitEvent(repKey, cluster.signature, QStringLiteral("failed"),
                      quesail::trText(QStringLiteral("第 %1 轮目标库执行失败：%2")).arg(round).arg(execRes.errorMessage));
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
                          quesail::trText(QStringLiteral("沿用 L2 已验证规则[%1]批量自愈成功（0 额外模型调用）")).arg(ruleOpt->ruleId));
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
        reportDigest = quesail::trText(QStringLiteral("\n[最近一次执行统计] 已迁移行数=%1, 错误数=%2, 耗时=%3 ms"))
                           .arg(reportOpt->totalMigratedRows)
                           .arg(reportOpt->errors.size())
                           .arg(reportOpt->elapsedMs);
    }

    QJsonArray messages;
    messages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("system")},
        {QStringLiteral("content"),
         quesail::trText(QStringLiteral("你是 Quesail 跨库迁移 AI 副驾驶。请严格基于以下任务持久化共享记忆（L1 全局事实、L2 已验证规则、L3 失败轨迹）准确回答用户问题；切勿编造不存在的表或 SQL 执行结果。\n\n%1%2"))
             .arg(assembled.formattedPrompt, reportDigest)}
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
        fallbackLines << quesail::trText(QStringLiteral("（当前未配置或暂不可用远程 AI 模型%1，已依据任务持久化记忆汇总如下）"))
                             .arg(err.isEmpty() ? QString{} : quesail::trText(QStringLiteral("：%1")).arg(err));
        fallbackLines << quesail::trText(QStringLiteral("- 模式：%1（自动修复上限 %2 轮）"))
                             .arg(migrationAiAutonomyModeLabel(memory.autonomyMode))
                             .arg(memory.maxAutoRetryRounds);
        fallbackLines << quesail::trText(QStringLiteral("- L1 决策数：%1 条 | L2 已验证改写规则：%2 条 | L3 记录对象：%3 个"))
                             .arg(memory.l1Facts.confirmedDecisions.size())
                             .arg(memory.l2VerifiedRules.size())
                             .arg(memory.l3Attempts.size());
        if (!activeObjectKey.isEmpty() && memory.l3Attempts.contains(activeObjectKey)) {
            const auto &attempts = memory.l3Attempts.value(activeObjectKey);
            if (!attempts.isEmpty()) {
                const auto &last = attempts.last();
                fallbackLines << quesail::trText(QStringLiteral("- 当前对象 `%1` 最近一次尝试（第 %2 次）：状态=%3，信息=%4"))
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
            errorOut = quesail::trText(QStringLiteral("远程 AI 请求超时（%1 ms）")).arg(qMax(3000, timeoutMs));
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
            return quesail::trText(QStringLiteral("CREATE SCHEMA \"%1\"; -- 或开启「自动创建目标 Schema」"))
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
    return quesail::trText(QStringLiteral("[%1] 请根据检查详情人工核查并处理：%2")).arg(item.title, item.summary);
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
        advice.highRiskHighlights << quesail::trText(QStringLiteral("字符集长度风险：源库 (%1) → 目标库 (%2)，建议将字符串字段长度倍增至 %3x 并自动升级超长列为 TEXT/CLOB"))
                                         .arg(srcCharset.isEmpty() ? QStringLiteral("未知") : srcCharset,
                                              dstCharset.isEmpty() ? QStringLiteral("默认") : dstCharset)
                                         .arg(recMult, 0, 'f', 1);
        rationales << quesail::trText(QStringLiteral("字符长度扩倍至 %1x 并启用超长 TEXT/CLOB 提升")).arg(recMult, 0, 'f', 1);

        MigrationMemoryDecision dec;
        dec.id = QStringLiteral("dec_length_expansion");
        dec.scope = QStringLiteral("global:column_length");
        dec.decision = QStringLiteral("multiplier_%1x_and_promote_text").arg(recMult, 0, 'f', 1);
        dec.rationale = quesail::trText(QStringLiteral("源库(%1)向目标库(%2)迁移存在多字节/编码宽度差异风险"))
                            .arg(srcCharset.isEmpty() ? QStringLiteral("auto") : srcCharset,
                                 dstCharset.isEmpty() ? QStringLiteral("auto") : dstCharset);
        advice.suggestedDecisions.push_back(std::move(dec));
    }

    if (!sourcePortrait.circularFkTables.isEmpty()) {
        if (!options.splitTableConstraints)
            advice.strategyPatch.splitTableConstraints = true;
        advice.highRiskHighlights << quesail::trText(QStringLiteral("发现 %1 组外键循环依赖，必须启用 S4/S6 结构拆分并在 S6 统一补全外键。"))
                                         .arg(sourcePortrait.circularFkTables.size());
        rationales << QStringLiteral("开启 S4/S6 结构拆分规避循环外键");

        MigrationMemoryDecision dec;
        dec.id = QStringLiteral("dec_split_circular_fk");
        dec.scope = QStringLiteral("global:fk_cycle");
        dec.decision = QStringLiteral("split_s4_s6_constraints");
        dec.rationale = quesail::trText(QStringLiteral("检测到 %1 组表间外键循环引用")).arg(sourcePortrait.circularFkTables.size());
        advice.suggestedDecisions.push_back(std::move(dec));
    }

    if (!sourcePortrait.triggeredTables.isEmpty()) {
        if (!options.disableTriggersDuringDataLoad)
            advice.strategyPatch.disableTriggersDuringDataLoad = true;
        advice.highRiskHighlights << quesail::trText(QStringLiteral("存在 %1 张含触发器表，建议 S5 数据灌入期间临时禁用触发器，防止级联副作用或重复写入。"))
                                         .arg(sourcePortrait.triggeredTables.size());
        rationales << QStringLiteral("S5 数据写入前禁用触发器");

        MigrationMemoryDecision dec;
        dec.id = QStringLiteral("dec_disable_triggers_load");
        dec.scope = QStringLiteral("global:trigger");
        dec.decision = QStringLiteral("disable_triggers_during_s5");
        dec.rationale = quesail::trText(QStringLiteral("源库含 %1 张带触发器的表")).arg(sourcePortrait.triggeredTables.size());
        advice.suggestedDecisions.push_back(std::move(dec));
    }

    if (!sourcePortrait.noPrimaryKeyTables.isEmpty()) {
        advice.highRiskHighlights << quesail::trText(QStringLiteral("检测到 %1 张无主键表：不支持基于主键的细粒度断点续迁，中断后需整表重迁。"))
                                         .arg(sourcePortrait.noPrimaryKeyTables.size());
    }
    if (!sourcePortrait.lobTables.isEmpty()) {
        advice.highRiskHighlights << quesail::trText(QStringLiteral("检测到 %1 张包含 LOB/CLOB/BLOB 大字段表，建议适当控制批次大小以防单批内存飙升。"))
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
            advice.highRiskHighlights << quesail::trText(QStringLiteral("[阻塞项] %1：%2")).arg(item.title, item.summary);
        } else {
            ++warningCount;
        }
        const QString cmd = suggestPreCheckFixCommand(item, targetPortrait);
        if (!cmd.isEmpty() && !advice.preCheckFixCommands.contains(cmd))
            advice.preCheckFixCommands.append(cmd);
    }

    if (targetPortrait.spaceStatus == QStringLiteral("不足")) {
        advice.highRiskHighlights << quesail::trText(QStringLiteral("目标实例可用空间不足（预估需 %1，当前可用 %2），必须先扩容目标表空间。"))
                                         .arg(formatMigrationBytes(targetPortrait.estimatedRequiredBytes),
                                              formatMigrationBytes(targetPortrait.availableBytes));
    }

    advice.strategyPatch.rationale = rationales.isEmpty()
                                         ? QStringLiteral("当前迁移参数已基本符合源/目标库画像，仅需关注常规校验告警")
                                         : rationales.join(QStringLiteral("；"));

    advice.riskSummary = quesail::trText(QStringLiteral("源库 (%1, %2 表, 约 %3 行, %4) → 目标库 (%5): 发现 %6 项高风险/告警提示、%7 个未跳过阻塞项。"))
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
        quesail::trText(QStringLiteral("[AI 评估解读] %1")).arg(advice.riskSummary)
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
        quesail::trText(QStringLiteral("已应用 AI 策略补丁并写入 L1 记忆：%1")).arg(patchDec.decision)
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
                attr.explanation = quesail::trText(QStringLiteral("目标库按主键核对查询失败：%1")).arg(detail.targetValue);
                ++out.realMismatchCount;
            } else {
                QString normSrcDt, normDstDt;
                QString normSrcNum, normDstNum;
                if (normalizeTemporalForComparison(detail.sourceValue, normSrcDt) &&
                    normalizeTemporalForComparison(detail.targetValue, normDstDt) &&
                    normSrcDt == normDstDt) {
                    attr.classification = QStringLiteral("precision_trailing_zero");
                    attr.isFalsePositive = true;
                    attr.explanation = quesail::trText(QStringLiteral("时间小数精度末尾零格式差异（%1 vs %2），业务时间瞬间完全一致，判定为假阳性（False Positive）。"))
                                           .arg(detail.sourceValue, detail.targetValue);
                    ++out.falsePositiveCount;
                } else if (normalizeNumericForComparison(detail.sourceValue, normSrcNum) &&
                           normalizeNumericForComparison(detail.targetValue, normDstNum) &&
                           normSrcNum == normDstNum) {
                    attr.classification = QStringLiteral("precision_trailing_zero");
                    attr.isFalsePositive = true;
                    attr.explanation = quesail::trText(QStringLiteral("数值小数位末尾零显示差异（%1 vs %2），数值相等，判定为假阳性。")).arg(detail.sourceValue, detail.targetValue);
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
                    attr.explanation = quesail::trText(QStringLiteral("字段值存在实质性不一致（源=%1，目标=%2），请使用核对 SQL 进一步排查。"))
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
        out.postMigrationActions << quesail::trText(QStringLiteral("共 %1 张表源/目标总行数不一致，建议进入待处理队列执行单表重迁或增量核对。"))
                                        .arg(rowMismatchTables);
    }

    int invalidRoutines = 0;
    for (const auto &rt : verification.routineChecks) {
        if (!rt.valid)
            ++invalidRoutines;
    }
    if (invalidRoutines > 0) {
        out.postMigrationActions << quesail::trText(QStringLiteral("存在 %1 个目标库无效例程（视图/函数/存储过程/触发器），建议在队列中使用 AI 改写并重新编译。"))
                                        .arg(invalidRoutines);
    }

    int missingFks = 0;
    for (const auto &fk : verification.foreignKeyChecks) {
        if (!fk.existsInTarget)
            ++missingFks;
    }
    if (missingFks > 0) {
        out.postMigrationActions << quesail::trText(QStringLiteral("有 %1 个外键约束尚未在目标库生效，请在数据清理完成后补齐 S6 外键。"))
                                        .arg(missingFks);
    }

    out.summary = quesail::trText(QStringLiteral("抽样对比共归因 %1 项：其中格式/精度假阳性 %2 项（可忽略），真实数据/缺失行差异 %3 项；行数异常表 %4 张，无效例程 %5 个，缺失外键 %6 个。"))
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
        quesail::trText(QStringLiteral("[AI 差异归因] %1")).arg(out.summary)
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

    summary.healthConclusion = quesail::trText(QStringLiteral(
                                   "本次 %1 → %2 迁移任务（ID: %3）综合健康评分 %4 / 100（%5）："
                                   "共处理 %6 个条目，其中结构对象创建成功 %7 / %8 个，累计迁移数据 %9 行（失败 %10 行），"
                                   "已沉淀 L1 决策 %11 条与 L2 已验证改写规则 %12 条。"))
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
        summary.residualRisks << quesail::trText(QStringLiteral("仍有 %1 项未解决错误，请在待处理错误队列完成改写或手动标记修复后再切换流量。"))
                                     .arg(analysis.unresolvedErrorCount);
    }
    if (hasSkippedColumnStore) {
        summary.residualRisks << quesail::trText(QStringLiteral("目标库对 %1 缺少等价列存储物理索引能力，已按规则跳过并保留父表与数据；仅影响分析型查询性能，不影响数据完整性。"))
                                     .arg(skippedStorageObjects.join(QStringLiteral("、")));
        summary.postMigrationIndexAdvice << quesail::trText(QStringLiteral(
            "针对已跳过的列存储索引（%1），切勿在目标库盲目补建全字段 B 树索引；建议上线后依据真实高频分析 SQL 的过滤与排序列设计定向复合 B 树索引。"))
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
        summary.residualRisks << quesail::trText(QStringLiteral("S7 校验发现 %1 张表行数不一致，请核实是否为增量写入或 S5 部分失败。")).arg(rowMismatchCount);
    }

    int invalidRoutines = 0;
    for (const auto &rt : report.verification.routineChecks) {
        if (!rt.valid)
            ++invalidRoutines;
    }
    if (invalidRoutines > 0) {
        summary.residualRisks << quesail::trText(QStringLiteral("目标库存在 %1 个未通过编译检查的函数/存储过程/视图/触发器。")).arg(invalidRoutines);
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
        quesail::trText(QStringLiteral("[AI 报告总结] %1")).arg(summary.healthConclusion)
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
            hitNotes << quesail::trText(QStringLiteral("命中 L4 方言知识库规则[%1]：%2"))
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
            quesail::trText(QStringLiteral("[L4 先验应用] 新任务自动挂载 %1 条 L4 规则，已在零重试前预优化 %2 个对象 DDL（应用 %3 次规则）。"))
                .arg(result.mountedRuleCount)
                .arg(result.objectsUpdated)
                .arg(result.rulesAppliedCount)
        });
    }
    if (result.mountedRuleCount > 0 || result.objectsUpdated > 0)
        persistMemoryBestEffort(memory, taskDir);
    return result;
}

// ============================================================================
// Multi-Agent Collaboration, Bounded Tool-Calling ReAct & Dependency-Aware Waves
// ============================================================================

MigrationToolLlmInvoker makeBlockingRemoteToolAiInvoker(const AiModelRequest &request, int timeoutMs) {
    return [request, timeoutMs](const QJsonArray &messages,
                                const QJsonArray &tools,
                                QJsonObject &assistantMsgOut,
                                QString &errorOut) -> bool {
        if (!QCoreApplication::instance()) {
            errorOut = QStringLiteral("缺少 Qt 事件循环，无法发起带工具调用的远程 AI 请求");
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
        QJsonObject capturedReply;

        QObject::connect(&client, &AiCompletion::replied, &loop, [&](const QJsonObject &msg) {
            capturedReply = msg;
            ok = true;
            loop.quit();
        });
        QObject::connect(&client, &AiCompletion::completed, &loop, [&](const QString &ans) {
            if (!ok) {
                capturedReply = QJsonObject{
                    {QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), ans}
                };
                ok = true;
            }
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

        client.send(nonStreamReq, messages, tools);
        if (client.active()) {
            timer.start(qMax(3000, timeoutMs));
            loop.exec();
        }
        timer.stop();

        if (timedOut) {
            errorOut = quesail::trText(QStringLiteral("远程 Tool-Calling AI 请求超时（%1 ms）")).arg(qMax(3000, timeoutMs));
            return false;
        }
        assistantMsgOut = capturedReply;
        return ok;
    };
}

QJsonArray migrationAgentToolDefinitions() {
    auto makeTool = [](const QString &name, const QString &desc, const QJsonObject &props, const QStringList &req) {
        return QJsonObject{
            {QStringLiteral("name"), name},
            {QStringLiteral("description"), desc},
            {QStringLiteral("inputSchema"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("object")},
                {QStringLiteral("properties"), props},
                {QStringLiteral("required"), QJsonArray::fromStringList(req)}
            }}
        };
    };

    return QJsonArray{
        makeTool(
            QStringLiteral("migration_get_object_detail"),
            QStringLiteral("Read-only lookup of an object's source DDL, current target DDL, IR disposition, dependencies, and conversion notes."),
            QJsonObject{
                {QStringLiteral("object_key"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("name"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            },
            {}),
        makeTool(
            QStringLiteral("migration_search_schema"),
            QStringLiteral("Read-only search of related tables, column mappings, primary keys, and foreign keys in the migration plan."),
            QJsonObject{
                {QStringLiteral("keyword"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            },
            {QStringLiteral("keyword")}),
        makeTool(
            QStringLiteral("migration_query_memory"),
            QStringLiteral("Query persisted task shared memory (L1 decisions, L2 verified rules, L3 failed attempts) and L4 dialect KB rules."),
            QJsonObject{
                {QStringLiteral("object_key"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("keyword"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            },
            {}),
        makeTool(
            QStringLiteral("migration_validate_ddl_syntax"),
            QStringLiteral("Validate candidate target DDL against static safety guardrails and the local target SQL dialect compiler (zero DB writes)."),
            QJsonObject{
                {QStringLiteral("candidate_ddl"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("object_key"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            },
            {QStringLiteral("candidate_ddl")}),
        makeTool(
            QStringLiteral("migration_inspect_package_outline"),
            QStringLiteral("Decompose a large PL/SQL package into Spec shared types/globals/cursors/exceptions and subprogram boundaries."),
            QJsonObject{
                {QStringLiteral("object_key"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
            },
            {QStringLiteral("object_key")}),
        makeTool(
            QStringLiteral("migration_inspect_source_sample"),
            QStringLiteral("Opt-in PII-masked sample inspection (strictly refused unless allowSampleInspect is enabled; hard-capped at 5 rows)."),
            QJsonObject{
                {QStringLiteral("schema"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("table_name"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("max_rows"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}}
            },
            {QStringLiteral("table_name")})
    };
}

namespace {

QString truncateToolField(const QString &s, int maxLen = 2000) {
    return s.size() <= maxLen ? s : (s.left(maxLen) + QStringLiteral("...(truncated)"));
}

const MigrationObjectPlan *findPlanObjectByKeyOrName(const MigrationTaskPlan &plan,
                                                     const QString &objectKey,
                                                     const QString &name,
                                                     const TableSubObjectPlan **subOut = nullptr) {
    if (subOut)
        *subOut = nullptr;
    for (const auto &obj : plan.objects) {
        if ((!objectKey.isEmpty() && obj.objectKey == objectKey) ||
            (objectKey.isEmpty() && !name.isEmpty() &&
             (obj.name.compare(name, Qt::CaseInsensitive) == 0 ||
              obj.targetName.compare(name, Qt::CaseInsensitive) == 0))) {
            return &obj;
        }
        for (const auto &sub : obj.subObjects) {
            if ((!objectKey.isEmpty() && sub.objectKey == objectKey) ||
                (objectKey.isEmpty() && !name.isEmpty() &&
                 (sub.name.compare(name, Qt::CaseInsensitive) == 0 ||
                  sub.targetName.compare(name, Qt::CaseInsensitive) == 0))) {
                if (subOut)
                    *subOut = &sub;
                return &obj;
            }
        }
    }
    return nullptr;
}

QStringList extractMissingDependencyIdentifiers(const QString &rawMessage) {
    QStringList idents;
    static const QRegularExpression bracketRe(QStringLiteral("\\[([A-Za-z_][A-Za-z0-9_$.]*)\\]"));
    static const QRegularExpression dquoteRe(QStringLiteral("\"([A-Za-z_][A-Za-z0-9_$.]*)\""));
    static const QRegularExpression squoteRe(QStringLiteral("'([A-Za-z_][A-Za-z0-9_$.]*)'"));
    static const QRegularExpression enPhraseRe(
        QStringLiteral("(?i)\\b(?:relation|table|view|object|sequence|type|function|procedure|package)\\s+([A-Za-z_][A-Za-z0-9_$.]*)"));

    auto addPart = [&](const QString &raw) {
        const QString clean = lastQualifiedIdentifierPart(raw).trimmed();
        if (clean.size() >= 2 && !idents.contains(clean, Qt::CaseInsensitive))
            idents.append(clean);
    };

    for (const auto *re : {&bracketRe, &dquoteRe, &squoteRe, &enPhraseRe}) {
        auto it = re->globalMatch(rawMessage);
        while (it.hasNext())
            addPart(it.next().captured(1));
    }
    return idents;
}

int countKeywordMatches(const QString &upperSql, const QRegularExpression &re) {
    int count = 0;
    auto it = re.globalMatch(upperSql);
    while (it.hasNext()) {
        it.next();
        ++count;
    }
    return count;
}

} // namespace

QJsonObject executeMigrationReActTool(const QString &toolName,
                                      const QJsonObject &arguments,
                                      const MigrationTaskMemory &memory,
                                      const MigrationTaskPlan &plan,
                                      DatabaseKind targetKind,
                                      const MigrationDialectKnowledgeBase *kbOpt,
                                      const ConnectionProfile *sourceProfileOpt) {
    if (toolName == QLatin1String("migration_get_object_detail")) {
        const QString key = arguments.value(QStringLiteral("object_key")).toString().trimmed();
        const QString name = arguments.value(QStringLiteral("name")).toString().trimmed();
        const TableSubObjectPlan *sub = nullptr;
        const MigrationObjectPlan *obj = findPlanObjectByKeyOrName(plan, key, name, &sub);
        if (!obj) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Object not found in plan")}
            };
        }
        if (sub) {
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("object_key"), sub->objectKey},
                {QStringLiteral("parent_table_key"), sub->parentTableKey},
                {QStringLiteral("kind"), migrationObjectKindKey(sub->kind)},
                {QStringLiteral("schema"), sub->schema},
                {QStringLiteral("name"), sub->name},
                {QStringLiteral("target_name"), sub->targetName},
                {QStringLiteral("source_ddl"), truncateToolField(sub->sourceDdl)},
                {QStringLiteral("target_ddl"), truncateToolField(sub->activeTargetDdl())},
                {QStringLiteral("conversion_notes"), QJsonArray::fromStringList(sub->conversionNotes)}
            };
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("object_key"), obj->objectKey},
            {QStringLiteral("kind"), migrationObjectKindKey(obj->kind)},
            {QStringLiteral("schema"), obj->schema},
            {QStringLiteral("name"), obj->name},
            {QStringLiteral("target_name"), obj->targetName},
            {QStringLiteral("depends_on"), QJsonArray::fromStringList(obj->dependsOn)},
            {QStringLiteral("referenced_by"), QJsonArray::fromStringList(obj->referencedBy)},
            {QStringLiteral("source_ddl"), truncateToolField(obj->sourceDdl)},
            {QStringLiteral("target_ddl"), truncateToolField(obj->activeTargetDdl())},
            {QStringLiteral("conversion_notes"), QJsonArray::fromStringList(obj->conversionNotes)}
        };
    }

    if (toolName == QLatin1String("migration_search_schema")) {
        const QString kw = arguments.value(QStringLiteral("keyword")).toString().trimmed().toLower();
        QJsonArray matches;
        for (const auto &obj : plan.objects) {
            bool hit = kw.isEmpty() ||
                       obj.name.toLower().contains(kw) ||
                       obj.targetName.toLower().contains(kw) ||
                       obj.objectKey.toLower().contains(kw) ||
                       obj.sourceDdl.toLower().contains(kw);
            if (!hit) {
                for (const auto &col : obj.tablePlan.columnMappings) {
                    if (col.columnName.toLower().contains(kw) || col.targetType.toLower().contains(kw)) {
                        hit = true;
                        break;
                    }
                }
            }
            if (!hit)
                continue;
            QJsonArray cols;
            for (int i = 0; i < qMin(16, static_cast<int>(obj.tablePlan.columnMappings.size())); ++i) {
                const auto &c = obj.tablePlan.columnMappings.at(i);
                cols.append(QStringLiteral("%1: %2 -> %3").arg(c.columnName, c.sourceType, c.targetType));
            }
            matches.append(QJsonObject{
                {QStringLiteral("object_key"), obj.objectKey},
                {QStringLiteral("kind"), migrationObjectKindKey(obj.kind)},
                {QStringLiteral("name"), obj.name},
                {QStringLiteral("target_name"), obj.targetName},
                {QStringLiteral("primary_keys"), QJsonArray::fromStringList(obj.primaryKeyColumns)},
                {QStringLiteral("depends_on"), QJsonArray::fromStringList(obj.dependsOn)},
                {QStringLiteral("columns"), cols}
            });
            if (matches.size() >= 8)
                break;
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("matches"), matches}};
    }

    if (toolName == QLatin1String("migration_query_memory")) {
        const QString objKey = arguments.value(QStringLiteral("object_key")).toString().trimmed();
        const QString kw = arguments.value(QStringLiteral("keyword")).toString().trimmed().toLower();

        QJsonArray l1Arr;
        for (const auto &d : memory.l1Facts.confirmedDecisions) {
            if (kw.isEmpty() || d.decision.toLower().contains(kw) || d.rationale.toLower().contains(kw)) {
                l1Arr.append(QJsonObject{
                    {QStringLiteral("id"), d.id},
                    {QStringLiteral("scope"), d.scope},
                    {QStringLiteral("decision"), d.decision},
                    {QStringLiteral("rationale"), d.rationale}
                });
            }
        }
        QJsonArray l2Arr;
        for (const auto &r : memory.l2VerifiedRules) {
            if (!r.enabled)
                continue;
            if (kw.isEmpty() || r.sourcePattern.toLower().contains(kw) || r.rationale.toLower().contains(kw)) {
                l2Arr.append(QJsonObject{
                    {QStringLiteral("rule_id"), r.ruleId},
                    {QStringLiteral("source_pattern"), r.sourcePattern},
                    {QStringLiteral("target_pattern"), r.targetPattern},
                    {QStringLiteral("hit_count"), r.hitCount}
                });
            }
        }
        QJsonArray l3Arr;
        if (!objKey.isEmpty() && memory.l3Attempts.contains(objKey)) {
            for (const auto &a : memory.l3Attempts.value(objKey)) {
                l3Arr.append(QJsonObject{
                    {QStringLiteral("attempt"), a.attempt},
                    {QStringLiteral("outcome"), a.outcome},
                    {QStringLiteral("error"), a.errorMessage.left(240)},
                    {QStringLiteral("rejected_hypothesis"), a.rejectedHypothesis}
                });
            }
        }
        QJsonArray l4Arr;
        if (kbOpt) {
            const auto kbRules = queryKnowledgeBaseRulesForDialects(
                *kbOpt, memory.l1Facts.sourceDriver, targetKind, true);
            for (int i = 0; i < qMin(8, static_cast<int>(kbRules.size())); ++i) {
                const auto &k = kbRules.at(i);
                l4Arr.append(QJsonObject{
                    {QStringLiteral("kb_rule_id"), k.kbRuleId},
                    {QStringLiteral("source_pattern"), k.sourcePattern},
                    {QStringLiteral("target_pattern"), k.targetPattern},
                    {QStringLiteral("verified_count"), k.verifiedCount}
                });
            }
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("l1_decisions"), l1Arr},
            {QStringLiteral("l2_verified_rules"), l2Arr},
            {QStringLiteral("l3_attempts"), l3Arr},
            {QStringLiteral("l4_kb_rules"), l4Arr}
        };
    }

    if (toolName == QLatin1String("migration_validate_ddl_syntax")) {
        const QString ddl = arguments.value(QStringLiteral("candidate_ddl")).toString();
        const QString objKey = arguments.value(QStringLiteral("object_key")).toString().trimmed();
        const MigrationObjectPlan *obj = nullptr;
        const TableSubObjectPlan *sub = nullptr;
        ConversionDisposition disp = ConversionDisposition::Compatible;
        bool allowAi = true;
        QString targetName;
        MigrationObjectKind kind = MigrationObjectKind::Procedure;
        if (!objKey.isEmpty())
            locatePlanObjectMeta(&plan, objKey, &obj, &sub, disp, allowAi, targetName, kind);

        const auto guard = validateMigrationAiCandidate(
            ddl, targetKind, kind, targetName, disp, allowAi, &memory, objKey);
        return QJsonObject{
            {QStringLiteral("ok"), guard.allowed},
            {QStringLiteral("allowed"), guard.allowed},
            {QStringLiteral("syntax_checked"), guard.syntaxChecked},
            {QStringLiteral("duplicate_attempt"), guard.duplicateAttempt},
            {QStringLiteral("blocked_reasons"), QJsonArray::fromStringList(guard.blockedReasons)},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(guard.warnings)}
        };
    }

    if (toolName == QLatin1String("migration_inspect_package_outline")) {
        const QString objKey = arguments.value(QStringLiteral("object_key")).toString().trimmed();
        const TableSubObjectPlan *sub = nullptr;
        const MigrationObjectPlan *obj = findPlanObjectByKeyOrName(plan, objKey, {}, &sub);
        if (!obj) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Package object not found")}};
        }
        const PlSqlPackageDecomposition decomp = decomposePlSqlPackage(sub ? sub->sourceDdl : obj->sourceDdl);
        QJsonArray subs;
        for (const auto &u : decomp.subprograms) {
            subs.append(QJsonObject{
                {QStringLiteral("kind"), u.kind},
                {QStringLiteral("name"), u.name},
                {QStringLiteral("signature"), u.signature},
                {QStringLiteral("start_line"), u.startLine},
                {QStringLiteral("end_line"), u.endLine}
            });
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("package_name"), decomp.packageName},
            {QStringLiteral("is_large_or_complex"), decomp.isLargeOrComplex},
            {QStringLiteral("shared_symbol_summary"), decomp.sharedSymbolSummary},
            {QStringLiteral("subprograms"), subs}
        };
    }

    if (toolName == QLatin1String("migration_inspect_source_sample")) {
        if (!memory.allowSampleInspect) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("allowed"), false},
                {QStringLiteral("error"), QStringLiteral("Sample inspection is disabled by user policy (allowSampleInspect=false)")}
            };
        }
        if (!sourceProfileOpt) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Source connection profile not available in offline context")}
            };
        }
        const QString schema = arguments.value(QStringLiteral("schema")).toString();
        const QString tableName = arguments.value(QStringLiteral("table_name")).toString();
        const int maxRows = qBound(1, arguments.value(QStringLiteral("max_rows")).toInt(5), 5);
        const auto sample = inspectMigrationSourceSample(memory, *sourceProfileOpt, schema, tableName, maxRows);
        if (!sample.allowed) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("allowed"), false}, {QStringLiteral("error"), sample.error}};
        }
        QJsonArray rowsArr;
        for (const auto &row : sample.maskedRows.rows) {
            QJsonArray cells;
            for (const auto &cell : row)
                cells.append(cell.toString());
            rowsArr.append(cells);
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("allowed"), true},
            {QStringLiteral("columns"), QJsonArray::fromStringList(sample.maskedRows.columns)},
            {QStringLiteral("masked_cell_count"), sample.maskedCellCount},
            {QStringLiteral("rows"), rowsArr}
        };
    }

    return QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), QStringLiteral("Unknown migration tool: %1").arg(toolName)}
    };
}

MigrationReActResult runMigrationReActLoop(const QJsonArray &initialMessages,
                                           const MigrationTaskMemory &memory,
                                           const MigrationTaskPlan &plan,
                                           DatabaseKind targetKind,
                                           const MigrationToolLlmInvoker &toolInvoker,
                                           const MigrationDialectKnowledgeBase *kbOpt,
                                           const ConnectionProfile *sourceProfileOpt,
                                           int maxToolSteps,
                                           const Cancellation &cancel) {
    MigrationReActResult res;
    if (!toolInvoker) {
        res.error = QStringLiteral("未提供支持 Tool-Calling 的模型调用器");
        return res;
    }

    const int cappedSteps = qBound(1, maxToolSteps, 10);
    const QJsonArray tools = migrationAgentToolDefinitions();
    QJsonArray messages = initialMessages;
    QSet<QString> seenCallSignatures;

    for (int step = 0; step <= cappedSteps; ++step) {
        if (cancel && cancel->load()) {
            res.error = QStringLiteral("任务已取消");
            return res;
        }

        QJsonObject assistantMsg;
        QString invokeErr;
        if (!toolInvoker(messages, tools, assistantMsg, invokeErr)) {
            res.error = invokeErr.isEmpty() ? QStringLiteral("Tool-Calling 模型调用失败") : invokeErr;
            return res;
        }
        ++res.llmCallsMade;

        const QJsonArray toolCalls = assistantMsg.value(QStringLiteral("tool_calls")).toArray();
        const QString content = assistantMsg.value(QStringLiteral("content")).toString();

        if (toolCalls.isEmpty()) {
            res.completed = true;
            res.finalAssistantText = content;
            return res;
        }

        if (step == cappedSteps) {
            // Reached max tool steps: append final assistant hint or summarize trace
            res.finalAssistantText = content;
            res.completed = !content.trimmed().isEmpty();
            if (!res.completed)
                res.error = quesail::trText(QStringLiteral("已达到 ReAct 工具调用上限（%1 步）")).arg(cappedSteps);
            return res;
        }

        QJsonObject normalizedAssistant = assistantMsg;
        if (!normalizedAssistant.contains(QStringLiteral("role")))
            normalizedAssistant.insert(QStringLiteral("role"), QStringLiteral("assistant"));
        messages.append(normalizedAssistant);

        for (const auto &tcVal : toolCalls) {
            const QJsonObject tc = tcVal.toObject();
            const QString tcId = tc.value(QStringLiteral("id")).toString();
            const QJsonObject fn = tc.value(QStringLiteral("function")).toObject();
            const QString toolName = fn.value(QStringLiteral("name")).toString().trimmed();
            const QString argsRaw = fn.value(QStringLiteral("arguments")).toString();
            QJsonObject argsObj;
            if (!argsRaw.trimmed().isEmpty()) {
                const QJsonDocument argsDoc = QJsonDocument::fromJson(argsRaw.toUtf8());
                if (argsDoc.isObject())
                    argsObj = argsDoc.object();
            }

            const QString canonicalArgs = QString::fromUtf8(QJsonDocument(argsObj).toJson(QJsonDocument::Compact));
            const QString callSig = toolName + QLatin1Char('|') + canonicalArgs;

            QJsonObject toolOutput;
            if (seenCallSignatures.contains(callSig)) {
                toolOutput = QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QStringLiteral("Duplicate tool call suppressed; reuse the previous observation.")}
                };
            } else {
                seenCallSignatures.insert(callSig);
                toolOutput = executeMigrationReActTool(
                    toolName, argsObj, memory, plan, targetKind, kbOpt, sourceProfileOpt);
            }

            QString serializedOut = QString::fromUtf8(QJsonDocument(toolOutput).toJson(QJsonDocument::Compact));
            if (serializedOut.size() > 6000)
                serializedOut = serializedOut.left(6000) + QStringLiteral("...(truncated)");

            ++res.toolStepsExecuted;
            res.trace.push_back({
                res.toolStepsExecuted,
                toolName,
                canonicalArgs.left(200),
                serializedOut.left(280),
                toolOutput.value(QStringLiteral("ok")).toBool(true)
            });

            messages.append(QJsonObject{
                {QStringLiteral("role"), QStringLiteral("tool")},
                {QStringLiteral("tool_call_id"), tcId},
                {QStringLiteral("name"), toolName},
                {QStringLiteral("content"), serializedOut}
            });
        }
    }

    res.completed = !res.finalAssistantText.trimmed().isEmpty();
    return res;
}

PlSqlPackageDecomposition decomposePlSqlPackage(const QString &sourceDdl) {
    PlSqlPackageDecomposition out;
    const QString trimmed = sourceDdl.trimmed();
    if (trimmed.isEmpty())
        return out;

    static const QRegularExpression pkgNameRe(
        QStringLiteral("(?is)\\bCREATE\\s+(?:OR\\s+REPLACE\\s+)?PACKAGE\\s+(?:BODY\\s+)?(?:[\"`\\[]?\\w+[\"`\\]]?\\.)?([\"`\\[]?[\\w$]+[\"`\\]]?)"));
    if (const auto m = pkgNameRe.match(trimmed); m.hasMatch())
        out.packageName = unquoteIdentifierSimple(m.captured(1));

    // Separate PACKAGE spec from PACKAGE BODY if a single script contains both
    static const QRegularExpression bodySplitRe(
        QStringLiteral("(?im)^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?PACKAGE\\s+BODY\\b"));
    if (const auto bm = bodySplitRe.match(trimmed); bm.hasMatch() && bm.capturedStart() > 0) {
        out.specDdl = trimmed.left(bm.capturedStart()).trimmed();
        out.bodyHeaderDdl = trimmed.mid(bm.capturedStart()).trimmed();
    } else if (trimmed.contains(QRegularExpression(QStringLiteral("(?i)\\bPACKAGE\\s+BODY\\b")))) {
        out.bodyHeaderDdl = trimmed;
    } else {
        out.specDdl = trimmed;
    }

    const QStringList lines = trimmed.split(QLatin1Char('\n'));
    QStringList sharedDecls;
    static const QRegularExpression symbolDeclRe(
        QStringLiteral("(?i)^\\s*(TYPE|SUBTYPE|CURSOR|PRAGMA|EXCEPTION|CONSTANT)\\b"));
    static const QRegularExpression subStartRe(
        QStringLiteral("(?i)^\\s*(PROCEDURE|FUNCTION)\\s+([\"`\\[]?[A-Za-z_][A-Za-z0-9_$]*[\"`\\]]?)\\b(.*)$"));

    int curStart = -1;
    QString curKind;
    QString curName;
    QString curSignature;
    QStringList curLines;
    int blockDepth = 0;

    auto flushSubprogram = [&](int endLine) {
        if (curStart < 0 || curLines.isEmpty())
            return;
        PlSqlSubprogramUnit unit;
        unit.kind = curKind.toUpper();
        unit.name = unquoteIdentifierSimple(curName);
        unit.signature = curSignature.trimmed();
        unit.sourceCode = curLines.join(QLatin1Char('\n'));
        unit.startLine = curStart + 1;
        unit.endLine = endLine + 1;
        out.subprograms.push_back(std::move(unit));
        curStart = -1;
        curKind.clear();
        curName.clear();
        curSignature.clear();
        curLines.clear();
        blockDepth = 0;
    };

    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        const QString upperLine = stripSqlCommentsAndLiteralsForGuard(line).toUpper();

        if (curStart < 0) {
            if (symbolDeclRe.match(line).hasMatch() ||
                upperLine.contains(QStringLiteral(" EXCEPTION;")) ||
                upperLine.contains(QStringLiteral(" EXCEPTION := ")) ||
                upperLine.contains(QStringLiteral("%ROWTYPE"))) {
                if (sharedDecls.size() < 40)
                    sharedDecls << QStringLiteral("L%1: %2").arg(i + 1).arg(line.trimmed().left(160));
            }
            if (const auto sm = subStartRe.match(line); sm.hasMatch()) {
                // Only treat lines ending in ';' without IS/AS as spec forward declarations; start body block when IS/AS/body appears
                const bool isForwardDecl =
                    upperLine.trimmed().endsWith(QLatin1Char(';')) &&
                    !upperLine.contains(QStringLiteral(" IS")) &&
                    !upperLine.contains(QStringLiteral(" AS"));
                if (isForwardDecl) {
                    if (sharedDecls.size() < 40)
                        sharedDecls << QStringLiteral("Spec L%1: %2").arg(i + 1).arg(line.trimmed().left(160));
                } else {
                    curStart = i;
                    curKind = sm.captured(1).toUpper();
                    curName = sm.captured(2);
                    curSignature = line.trimmed();
                    curLines << line;
                    blockDepth = 1;
                    if (upperLine.contains(QStringLiteral("BEGIN")) ||
                        upperLine.contains(QStringLiteral("CASE"))) {
                        // Top-level subprogram closes only when matching END matches subprogram blockDepth
                    }
                    static const QRegularExpression endSubInlineRe(
                        QStringLiteral("\\bEND\\s+[A-Za-z_][A-Za-z0-9_$]*\\s*;\\s*$"));
                    if (endSubInlineRe.match(upperLine).hasMatch())
                        flushSubprogram(i);
                }
            }
        } else {
            curLines << line;
            if (QRegularExpression(QStringLiteral("\\bIF\\b")).match(upperLine).hasMatch() &&
                !QRegularExpression(QStringLiteral("\\bEND\\s+IF\\b")).match(upperLine).hasMatch()) {
                ++blockDepth;
            }
            if (QRegularExpression(QStringLiteral("\\bLOOP\\b")).match(upperLine).hasMatch() &&
                !QRegularExpression(QStringLiteral("\\bEND\\s+LOOP\\b")).match(upperLine).hasMatch()) {
                ++blockDepth;
            }
            if (QRegularExpression(QStringLiteral("\\bCASE\\b")).match(upperLine).hasMatch() &&
                !QRegularExpression(QStringLiteral("\\bEND\\s+CASE\\b")).match(upperLine).hasMatch()) {
                ++blockDepth;
            }
            if (QRegularExpression(QStringLiteral("\\bBEGIN\\b")).match(upperLine).hasMatch() && curLines.size() > 2)
                ++blockDepth;

            static const QRegularExpression endSubNamedRe(
                QStringLiteral("\\bEND\\s+([A-Za-z_][A-Za-z0-9_$]*)\\s*;"));
            if (const auto em = endSubNamedRe.match(upperLine); em.hasMatch()) {
                const QString endName = em.captured(1);
                if (endName.compare(unquoteIdentifierSimple(curName), Qt::CaseInsensitive) == 0) {
                    flushSubprogram(i);
                    continue;
                }
            }
            if (QRegularExpression(QStringLiteral("\\bEND\\s*(?:IF|LOOP|CASE)?\\s*;")).match(upperLine).hasMatch()) {
                --blockDepth;
                if (blockDepth <= 0)
                    flushSubprogram(i);
            }
        }
    }
    if (curStart >= 0)
        flushSubprogram(static_cast<int>(lines.size()) - 1);

    out.sharedSymbolSummary = sharedDecls.join(QLatin1Char('\n'));
    const QString upperAll = trimmed.toUpper();
    out.isLargeOrComplex =
        (lines.size() >= 120) ||
        (out.subprograms.size() >= 2) ||
        upperAll.contains(QStringLiteral("%ROWTYPE")) ||
        upperAll.contains(QStringLiteral("BULK COLLECT")) ||
        upperAll.contains(QStringLiteral("EXECUTE IMMEDIATE")) ||
        upperAll.contains(QStringLiteral("PRAGMA")) ||
        upperAll.contains(QStringLiteral("CONNECT BY"));
    return out;
}

MigrationCriticReview reviewMigrationCandidateAsCritic(const QString &sourceDdl,
                                                       const QString &candidateDdl,
                                                       DatabaseKind sourceKind,
                                                       DatabaseKind targetKind,
                                                       MigrationObjectKind objectKind,
                                                       const QString &targetName,
                                                       ConversionDisposition disposition,
                                                       bool allowAiSuggestion,
                                                       const MigrationTaskMemory *memory,
                                                       const QString &objectKey,
                                                       const SingleObjectExecutionResult *targetExecOpt,
                                                       const MigrationLlmInvoker &criticLlmInvoker) {
    MigrationCriticReview review;
    review.semanticScore = 100;

    // 1. Static guard + local compiler grounded check
    const auto guard = validateMigrationAiCandidate(
        candidateDdl, targetKind, objectKind, targetName, disposition, allowAiSuggestion, memory, objectKey);
    for (const QString &b : guard.blockedReasons) {
        review.blockerIssues.push_back({
            QStringLiteral("blocker"),
            guard.syntaxChecked ? QStringLiteral("syntax") : QStringLiteral("guard"),
            b,
            QStringLiteral("必须满足目标方言语法与安全护栏要求")
        });
        review.semanticScore -= 35;
    }
    for (const QString &w : guard.warnings) {
        review.warningIssues.push_back({
            QStringLiteral("warning"),
            QStringLiteral("dialect"),
            w,
            QStringLiteral("建议人工核对目标方言兼容细节")
        });
        review.semanticScore -= 5;
    }

    // 2. Real target DB compile / execution probe (highest-authority ground truth)
    if (targetExecOpt && !targetExecOpt->ok) {
        review.blockerIssues.push_back({
            QStringLiteral("blocker"),
            QStringLiteral("syntax"),
            quesail::trText(QStringLiteral("目标库真实编译/执行失败：[%1] %2"))
                .arg(targetExecOpt->errorCode, targetExecOpt->errorMessage),
            QStringLiteral("依据目标库精确错误修正 SQL/PL-SQL 语法或对象引用")
        });
        review.semanticScore -= 40;
    }

    // 3. Deterministic dialect & semantic completeness checks
    const QString upperClean = stripSqlCommentsAndLiteralsForGuard(candidateDdl).toUpper();
    if (sourceKind == DatabaseKind::SQLServer && targetKind != DatabaseKind::SQLServer) {
        if (upperClean.contains(QStringLiteral("GETDATE()"))) {
            review.blockerIssues.push_back({
                QStringLiteral("blocker"), QStringLiteral("dialect"),
                QStringLiteral("仍残留 SQL Server 函数 GETDATE()，未转换为目标方言当前时间表达式"),
                QStringLiteral("替换为 SYSDATE / CURRENT_TIMESTAMP")
            });
            review.semanticScore -= 25;
        }
        if (QRegularExpression(QStringLiteral("@[A-Za-z_][A-Za-z0-9_]*")).match(upperClean).hasMatch()) {
            review.blockerIssues.push_back({
                QStringLiteral("blocker"), QStringLiteral("dialect"),
                QStringLiteral("仍残留 T-SQL @参数/局部变量前缀"),
                QStringLiteral("移除或重命名为目标方言合法参数/变量标识符（如 p_ / v_ 前缀）")
            });
            review.semanticScore -= 25;
        }
    }

    if (objectKind == MigrationObjectKind::Trigger &&
        QRegularExpression(QStringLiteral("\\b(COMMIT|ROLLBACK)\\b")).match(upperClean).hasMatch()) {
        review.blockerIssues.push_back({
            QStringLiteral("blocker"), QStringLiteral("transaction"),
            QStringLiteral("触发器体内禁止直接执行 COMMIT 或 ROLLBACK 事务控制语句"),
            QStringLiteral("移除触发器内的 COMMIT/ROLLBACK，或按目标库规范改写为自治事务（如确实需要）")
        });
        review.semanticScore -= 30;
    }

    if (isRoutineKind(objectKind) || objectKind == MigrationObjectKind::Package) {
        const int begins = countKeywordMatches(upperClean, QRegularExpression(QStringLiteral("\\bBEGIN\\b")));
        const int ends = countKeywordMatches(upperClean, QRegularExpression(QStringLiteral("\\bEND\\b")));
        if (begins > 0 && ends == 0) {
            review.blockerIssues.push_back({
                QStringLiteral("blocker"), QStringLiteral("syntax"),
                QStringLiteral("检测到 BEGIN 但缺少闭合 END，存在截断或不完整脚本风险"),
                QStringLiteral("补全所有复合块与过程/包结尾 END 语句")
            });
            review.semanticScore -= 30;
        }
        if (targetKind == DatabaseKind::PostgreSQL || isMySqlFamily(targetKind) || targetKind == DatabaseKind::SQLite) {
            if (upperClean.contains(QStringLiteral("DBMS_OUTPUT."))) {
                review.warningIssues.push_back({
                    QStringLiteral("warning"), QStringLiteral("dialect"),
                    QStringLiteral("目标方言默认不含 Oracle DBMS_OUTPUT 系统包，建议改写为 RAISE NOTICE 或删除调试输出"),
                    QStringLiteral("替换 DBMS_OUTPUT.PUT_LINE")
                });
                review.semanticScore -= 10;
            }
            if (upperClean.contains(QStringLiteral("%ROWTYPE")) && targetKind != DatabaseKind::PostgreSQL) {
                review.blockerIssues.push_back({
                    QStringLiteral("blocker"), QStringLiteral("dialect"),
                    QStringLiteral("目标库不支持 Oracle %ROWTYPE 锚定类型"),
                    QStringLiteral("展开为显式字段列表或结构化变量")
                });
                review.semanticScore -= 25;
            }
        }
        if (sourceDdl.toUpper().contains(QStringLiteral("EXCEPTION")) &&
            !upperClean.contains(QStringLiteral("EXCEPTION")) &&
            !upperClean.contains(QStringLiteral("HANDLER"))) {
            review.warningIssues.push_back({
                QStringLiteral("warning"), QStringLiteral("exception"),
                QStringLiteral("源对象包含 EXCEPTION 异常处理，目标代码未保留对应 EXCEPTION / HANDLER 块"),
                QStringLiteral("核对是否需要迁移源库异常处理分支")
            });
            review.semanticScore -= 8;
        }
    }

    // 4. Optional independent Critic LLM review (only when basic guard passed or we want deep semantic audit)
    if (criticLlmInvoker && guard.allowed) {
        const QJsonArray criticMsgs{
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("system")},
                {QStringLiteral("content"),
                 QStringLiteral("你是独立的数据库迁移编译与语义审查 Critic Agent。"
                                "只审查源 DDL 与候选目标 DDL 的语义等价性、参数/返回值一致性、事务与异常处理、目标方言兼容性。"
                                "严格只返回 JSON：{\"verdict\": \"approve\"|\"revise\", \"semanticScore\": 0..100, "
                                "\"blockerIssues\": [{\"category\": str, \"message\": str, \"requiredFix\": str}], "
                                "\"warningIssues\": [{\"category\": str, \"message\": str, \"requiredFix\": str}], "
                                "\"summary\": str}。不要因为纯代码风格偏好标记 blocker。")}
            },
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"),
                 quesail::trText(QStringLiteral("源方言：%1 | 目标方言：%2 | 对象类型：%3 | 目标名：%4\n\n"
                                "[源 DDL]\n%5\n\n[候选目标 DDL]\n%6%7"))
                     .arg(databaseKindName(sourceKind),
                          databaseKindName(targetKind),
                          migrationObjectKindLabel(objectKind),
                          targetName,
                          sourceDdl.left(5000),
                          candidateDdl.left(5000),
                          (targetExecOpt && !targetExecOpt->ok)
                              ? quesail::trText(QStringLiteral("\n\n[目标库真实报错]\n%1")).arg(targetExecOpt->errorMessage)
                              : QString{})}
            }
        };
        QString rawCritic, criticErr;
        if (criticLlmInvoker(criticMsgs, rawCritic, criticErr)) {
            QJsonObject root;
            if (tryParseJsonObjectFromText(rawCritic, root)) {
                review.usedRemoteCriticLlm = true;
                if (root.contains(QStringLiteral("semanticScore")))
                    review.semanticScore = qMin(review.semanticScore, qBound(0, root.value(QStringLiteral("semanticScore")).toInt(100), 100));
                for (const auto &v : root.value(QStringLiteral("blockerIssues")).toArray()) {
                    const QJsonObject io = v.toObject();
                    const QString msg = io.value(QStringLiteral("message")).toString().trimmed();
                    if (!msg.isEmpty()) {
                        review.blockerIssues.push_back({
                            QStringLiteral("blocker"),
                            io.value(QStringLiteral("category")).toString(QStringLiteral("semantic")),
                            msg,
                            io.value(QStringLiteral("requiredFix")).toString()
                        });
                    }
                }
                for (const auto &v : root.value(QStringLiteral("warningIssues")).toArray()) {
                    const QJsonObject io = v.toObject();
                    const QString msg = io.value(QStringLiteral("message")).toString().trimmed();
                    if (!msg.isEmpty()) {
                        review.warningIssues.push_back({
                            QStringLiteral("warning"),
                            io.value(QStringLiteral("category")).toString(QStringLiteral("semantic")),
                            msg,
                            io.value(QStringLiteral("requiredFix")).toString()
                        });
                    }
                }
                const QString sum = root.value(QStringLiteral("summary")).toString().trimmed();
                if (!sum.isEmpty())
                    review.summary = sum;
            }
        }
    }

    review.semanticScore = qBound(0, review.semanticScore, 100);
    review.approved = review.blockerIssues.isEmpty();
    if (review.summary.trimmed().isEmpty()) {
        review.summary = review.approved
                             ? quesail::trText(QStringLiteral("Critic 审查通过（评分 %1/100，警告 %2 项）"))
                                   .arg(review.semanticScore)
                                   .arg(review.warningIssues.size())
                             : quesail::trText(QStringLiteral("Critic 发现 %1 项阻塞缺陷（评分 %2/100），需回退 Converter 修正"))
                                   .arg(review.blockerIssues.size())
                                   .arg(review.semanticScore);
    }
    return review;
}

AdversarialRefinementResult runAdversarialPackageOrRoutineMigration(MigrationTaskMemory &memory,
                                                                    const MigrationTaskPlan &plan,
                                                                    const QString &objectKey,
                                                                    DatabaseKind sourceKind,
                                                                    const QString &sourceVersion,
                                                                    DatabaseKind targetKind,
                                                                    const QString &targetVersion,
                                                                    const MigrationErrorRecord *errorOpt,
                                                                    const MigrationObjectExecutor &optionalTestExecutor,
                                                                    const MigrationLlmInvoker &converterLlm,
                                                                    const MigrationLlmInvoker &criticLlm,
                                                                    const MigrationToolLlmInvoker &toolInvoker,
                                                                    const MigrationDialectKnowledgeBase *kbOpt,
                                                                    int maxAdversarialRounds,
                                                                    const Cancellation &cancel) {
    AdversarialRefinementResult out;
    out.objectKey = objectKey;

    const MigrationObjectPlan *obj = nullptr;
    const TableSubObjectPlan *sub = nullptr;
    ConversionDisposition disp = ConversionDisposition::Equivalent;
    bool allowAi = true;
    QString targetName;
    MigrationObjectKind kind = MigrationObjectKind::Procedure;
    locatePlanObjectMeta(&plan, objectKey, &obj, &sub, disp, allowAi, targetName, kind);

    const QString sourceDdl = sub ? sub->sourceDdl : (obj ? obj->sourceDdl : QString{});
    if (kind == MigrationObjectKind::Package ||
        sourceDdl.contains(QRegularExpression(QStringLiteral("(?i)\\bPACKAGE\\s+(?:BODY\\s+)?\\w+")))) {
        out.packageOutline = decomposePlSqlPackage(sourceDdl);
    }

    const int cappedRounds = qBound(1, maxAdversarialRounds, 3);
    QSet<QString> seenHashes;
    int bestRoundIdx = -1;
    int bestScore = -1000;
    MigrationErrorRecord rollingError = errorOpt ? *errorOpt : MigrationErrorRecord{};
    if (rollingError.objectKey.isEmpty())
        rollingError.objectKey = objectKey;
    if (rollingError.objectName.isEmpty())
        rollingError.objectName = targetName;
    if (rollingError.kind == MigrationObjectKind::Table && obj)
        rollingError.kind = obj->kind;

    QString lastCriticFeedback;

    for (int round = 1; round <= cappedRounds; ++round) {
        if (cancel && cancel->load())
            break;

        MigrationErrorRecord roundErr = rollingError;
        if (!lastCriticFeedback.isEmpty()) {
            roundErr.rawMessage = roundErr.rawMessage.isEmpty()
                                      ? lastCriticFeedback
                                      : quesail::trText(QStringLiteral("%1\n[上一轮 Critic 审查意见]\n%2")).arg(roundErr.rawMessage, lastCriticFeedback);
        }

        AiConversionSuggestion sug;
        std::optional<MigrationVerifiedRule> ruleOpt;
        bool converterProduced = false;
        bool roundDegraded = false;
        QStringList roundTradeoffs;
        QString converterFailCat;
        QString converterFailDetail;

        if (toolInvoker) {
            QJsonArray msgs = buildMigrationAgentFixMessages(
                memory, plan, objectKey, sourceKind, sourceVersion, targetKind, targetVersion, &roundErr);
            if (!msgs.isEmpty() && out.packageOutline.isLargeOrComplex && !out.packageOutline.sharedSymbolSummary.isEmpty()) {
                QJsonObject sys = msgs.at(0).toObject();
                sys.insert(QStringLiteral("content"),
                           sys.value(QStringLiteral("content")).toString() +
                               quesail::trText(QStringLiteral("\n\n[PL/SQL 包拆解符号表（%1）]\n%2"))
                                   .arg(out.packageOutline.packageName, out.packageOutline.sharedSymbolSummary));
                msgs.replace(0, sys);
            }
            const auto reactRes = runMigrationReActLoop(
                msgs, memory, plan, targetKind, toolInvoker, kbOpt, nullptr, 6, cancel);
            out.llmCallsMade += reactRes.llmCallsMade;
            out.reactToolSteps += reactRes.toolStepsExecuted;
            const bool parsed = reactRes.completed &&
                parseMigrationAgentFixResponse(reactRes.finalAssistantText, sug, &ruleOpt,
                                               &roundDegraded, &roundTradeoffs);
            const QString sanitized = parsed ? sanitizeAiGeneratedDdl(sug.convertedCode, targetKind) : QString{};
            if (parsed && hasExecutableSqlTokensLocal(sanitized)) {
                sug.convertedCode = sanitized;
                converterProduced = true;
            } else {
                classifyLlmFailure(true, reactRes.completed, reactRes.error, parsed,
                                   hasExecutableSqlTokensLocal(sanitized), reactRes.finalAssistantText,
                                   converterFailCat, converterFailDetail);
            }
        }

        if (!converterProduced) {
            if (converterLlm && out.packageOutline.isLargeOrComplex && !out.packageOutline.sharedSymbolSummary.isEmpty()) {
                QJsonArray msgs = buildMigrationAgentFixMessages(
                    memory, plan, objectKey, sourceKind, sourceVersion, targetKind, targetVersion, &roundErr);
                if (!msgs.isEmpty()) {
                    QJsonObject sys = msgs.at(0).toObject();
                    sys.insert(QStringLiteral("content"),
                               sys.value(QStringLiteral("content")).toString() +
                                   quesail::trText(QStringLiteral("\n\n[PL/SQL 包拆解符号表（%1，含 %2 个子程序）]\n%3"))
                                       .arg(out.packageOutline.packageName)
                                       .arg(out.packageOutline.subprograms.size())
                                       .arg(out.packageOutline.sharedSymbolSummary));
                    msgs.replace(0, sys);
                }
                QString rawResp, invErr;
                const bool invOk = converterLlm(msgs, rawResp, invErr);
                if (invOk) {
                    ++out.llmCallsMade;
                    const bool parsed = parseMigrationAgentFixResponse(
                        rawResp, sug, &ruleOpt, &roundDegraded, &roundTradeoffs);
                    const QString sanitized = parsed ? sanitizeAiGeneratedDdl(sug.convertedCode, targetKind) : QString{};
                    if (parsed && hasExecutableSqlTokensLocal(sanitized)) {
                        sug.convertedCode = sanitized;
                        converterProduced = true;
                        converterFailCat.clear();
                        converterFailDetail.clear();
                    } else {
                        classifyLlmFailure(true, true, invErr, parsed, hasExecutableSqlTokensLocal(sanitized),
                                           rawResp, converterFailCat, converterFailDetail);
                    }
                } else {
                    classifyLlmFailure(true, false, invErr, false, false, rawResp,
                                       converterFailCat, converterFailDetail);
                }
            }
            if (!converterProduced) {
                const auto prop = proposeMigrationObjectFix(
                    memory, plan, sourceKind, sourceVersion, targetKind, targetVersion, objectKey,
                    roundErr.rawMessage.isEmpty() ? nullptr : &roundErr, converterLlm);
                if (prop.usedRemoteLlm)
                    ++out.llmCallsMade;
                sug = prop.suggestion;
                ruleOpt = prop.suggestedRule;
                roundDegraded |= prop.degradedRewrite;
                for (const QString &t : prop.semanticTradeoffs) {
                    if (!roundTradeoffs.contains(t))
                        roundTradeoffs << t;
                }
                if (!prop.failureDetail.isEmpty()) {
                    converterFailCat = prop.failureCategory;
                    converterFailDetail = prop.failureDetail;
                }
            }
        }

        const QString candidateDdl = sanitizeAiGeneratedDdl(sug.convertedCode, targetKind);
        sug.convertedCode = candidateDdl;
        const QString hash = computeMigrationSqlHash(candidateDdl);
        if (!hash.isEmpty() && seenHashes.contains(hash)) {
            out.stoppedByOscillation = true;
            break;
        }
        if (!hash.isEmpty())
            seenHashes.insert(hash);

        const auto guard = validateMigrationAiCandidate(
            candidateDdl, targetKind, kind, targetName, disp, allowAi, &memory, objectKey);

        std::optional<SingleObjectExecutionResult> execOpt;
        if (guard.allowed && optionalTestExecutor)
            execOpt = optionalTestExecutor(objectKey, candidateDdl, kind, targetName);

        const MigrationCriticReview review = reviewMigrationCandidateAsCritic(
            sourceDdl, candidateDdl, sourceKind, targetKind, kind, targetName,
            disp, allowAi, &memory, objectKey, execOpt ? &(*execOpt) : nullptr, criticLlm);
        if (review.usedRemoteCriticLlm)
            ++out.llmCallsMade;

        AdversarialRefinementRound rr;
        rr.round = round;
        rr.candidateDdl = candidateDdl;
        rr.guard = guard;
        rr.criticReview = review;
        rr.targetExec = execOpt;
        rr.converterFailureCategory = converterFailCat;
        rr.converterFailureDetail = converterFailDetail;
        out.rounds.push_back(rr);
        out.roundsExecuted = static_cast<int>(out.rounds.size());

        // Compute ranking score so we never regress to a worse candidate at loop exit
        int rankScore = review.semanticScore;
        if (guard.allowed)
            rankScore += 100;
        if (execOpt && execOpt->ok)
            rankScore += 200;
        if (review.approved)
            rankScore += 150;
        if (rankScore > bestScore) {
            bestScore = rankScore;
            bestRoundIdx = out.roundsExecuted - 1;
            out.finalDdl = candidateDdl;
            out.finalSuggestion = sug;
            out.suggestedRule = ruleOpt;
            out.targetCompiled = execOpt && execOpt->ok;
            out.degradedRewrite = roundDegraded;
            out.semanticTradeoffs = roundTradeoffs;
            out.failureCategory = converterFailCat;
            out.failureDetail = converterFailDetail;
        }
        if (out.finalDdl.trimmed().isEmpty() && !converterFailDetail.isEmpty()) {
            out.failureCategory = converterFailCat;
            out.failureDetail = converterFailDetail;
        }

        const bool execPassedOrAbsent = !optionalTestExecutor || (execOpt && execOpt->ok);
        if (guard.allowed && review.approved && execPassedOrAbsent) {
            out.approved = true;
            break;
        }

        QStringList fb;
        for (const auto &b : review.blockerIssues) {
            fb << QStringLiteral("[%1] %2 -> %3").arg(b.category, b.message, b.requiredFix);
        }
        if (execOpt && !execOpt->ok) {
            fb << quesail::trText(QStringLiteral("[目标库编译错误] %1")).arg(execOpt->errorMessage);
            rollingError.failedSql = candidateDdl;
            rollingError.rawMessage = execOpt->errorMessage;
            rollingError.errorCode = execOpt->errorCode;
            MigrationAttemptEntry failAtt;
            failAtt.phase = rollingError.phase;
            failAtt.errorCategory = classifyMigrationError(execOpt->errorMessage);
            failAtt.stepId = rollingError.stepId.isEmpty() ? QStringLiteral("S4") : rollingError.stepId;
            failAtt.errorCode = execOpt->errorCode;
            failAtt.errorMessage = execOpt->errorMessage;
            failAtt.triedSqlPreview = candidateDdl;
            failAtt.triedSqlHash = hash;
            failAtt.outcome = QStringLiteral("failed");
            recordMigrationAttempt(memory, objectKey, std::move(failAtt));
        }
        lastCriticFeedback = fb.join(QLatin1Char('\n'));
    }

    if (bestRoundIdx >= 0 && out.finalSuggestion.risks.isEmpty() && !out.rounds.at(bestRoundIdx).criticReview.warningIssues.isEmpty()) {
        for (const auto &w : out.rounds.at(bestRoundIdx).criticReview.warningIssues)
            out.finalSuggestion.risks.append(QStringLiteral("[Critic] %1").arg(w.message));
    }
    return out;
}

QVector<MultiAgentWavePlan> planDependencyAwareErrorWaves(const QVector<MigrationErrorRecord> &errors,
                                                          const MigrationTaskPlan &plan) {
    // 1. Cluster by (normalizedErrorSignature + migrationStageOrder) so upstream tables never merge with downstream views/routines
    QHash<QString, int> keyToClusterIdx;
    QVector<MigrationErrorCluster> clusters;
    QHash<QString, int> clusterStageOrder;
    QHash<QString, QStringList> clusterAllNamesLower;

    for (const auto &err : errors) {
        if (err.resolvedManually)
            continue;
        const MigrationObjectPlan *obj = nullptr;
        const TableSubObjectPlan *sub = nullptr;
        ConversionDisposition disp = ConversionDisposition::Equivalent;
        bool allowAi = true;
        QString targetName;
        MigrationObjectKind kind = err.kind;
        locatePlanObjectMeta(&plan, err.objectKey, &obj, &sub, disp, allowAi, targetName, kind);
        const int stageOrd = migrationStageOrder(kind);
        const QString sig = normalizeMigrationErrorSignature(err.errorCode, err.rawMessage, err.phase, err.category);
        const QString clusterKey = QStringLiteral("%1#stage%2").arg(sig).arg(stageOrd);

        if (!keyToClusterIdx.contains(clusterKey)) {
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
            const int idx = static_cast<int>(clusters.size());
            keyToClusterIdx.insert(clusterKey, idx);
            clusterStageOrder.insert(clusterKey, stageOrd);
            clusters.push_back(std::move(c));
        }

        const int idx = keyToClusterIdx.value(clusterKey);
        if (!err.objectKey.isEmpty() && !clusters[idx].memberObjectKeys.contains(err.objectKey))
            clusters[idx].memberObjectKeys.append(err.objectKey);

        auto addName = [&](const QString &n) {
            const QString clean = n.trimmed().toLower();
            if (!clean.isEmpty() && !clusterAllNamesLower[clusterKey].contains(clean))
                clusterAllNamesLower[clusterKey].append(clean);
        };
        addName(err.objectName);
        if (obj) {
            addName(obj->name);
            addName(obj->targetName);
        }
        if (sub) {
            addName(sub->name);
            addName(sub->targetName);
        }
    }

    const int n = static_cast<int>(clusters.size());
    if (n == 0)
        return {};

    // Map every failed object key & lowercase name -> cluster index
    QHash<QString, int> objKeyToCluster;
    QHash<QString, int> nameLowerToCluster;
    QVector<int> stageOf(n, 2);
    for (int i = 0; i < n; ++i) {
        for (const QString &mk : clusters.at(i).memberObjectKeys) {
            objKeyToCluster.insert(mk, i);
            const MigrationObjectPlan *obj = nullptr;
            const TableSubObjectPlan *sub = nullptr;
            ConversionDisposition d = ConversionDisposition::Equivalent;
            bool a = true;
            QString tn;
            MigrationObjectKind k = MigrationObjectKind::Table;
            locatePlanObjectMeta(&plan, mk, &obj, &sub, d, a, tn, k);
            stageOf[i] = migrationStageOrder(k);
            if (!tn.isEmpty())
                nameLowerToCluster.insert(tn.toLower(), i);
            if (obj && !obj->name.isEmpty())
                nameLowerToCluster.insert(obj->name.toLower(), i);
            if (sub && !sub->name.isEmpty())
                nameLowerToCluster.insert(sub->name.toLower(), i);
        }
    }

    // 2. Build dependency DAG edges: u -> v means upstream cluster u should resolve before downstream cluster v
    QVector<QSet<int>> adj(n);
    QVector<int> indegree(n, 0);
    auto addEdge = [&](int u, int v) {
        if (u >= 0 && v >= 0 && u != v && !adj[u].contains(v)) {
            adj[u].insert(v);
            indegree[v] += 1;
        }
    };

    for (int v = 0; v < n; ++v) {
        const auto &c = clusters.at(v);
        for (const QString &mk : c.memberObjectKeys) {
            const TableSubObjectPlan *sub = nullptr;
            const MigrationObjectPlan *obj = findPlanObjectByKeyOrName(plan, mk, {}, &sub);
            if (obj) {
                for (const QString &dep : obj->dependsOn) {
                    if (objKeyToCluster.contains(dep))
                        addEdge(objKeyToCluster.value(dep), v);
                    const QString depLower = lastQualifiedIdentifierPart(dep).toLower();
                    if (nameLowerToCluster.contains(depLower))
                        addEdge(nameLowerToCluster.value(depLower), v);
                }
                if (sub && objKeyToCluster.contains(sub->parentTableKey))
                    addEdge(objKeyToCluster.value(sub->parentTableKey), v);
            }
        }
        // Infer missing dependency from error text identifiers (e.g. "无效的表或视图名[CUSTOMERS]")
        for (const QString &errIdent : extractMissingDependencyIdentifiers(c.sampleMessage)) {
            const QString low = errIdent.toLower();
            if (nameLowerToCluster.contains(low))
                addEdge(nameLowerToCluster.value(low), v);
        }
    }

    // Also add stage precedence edges between MissingDependency downstream clusters and earlier-stage failed clusters if no explicit edge was captured
    for (int v = 0; v < n; ++v) {
        if (clusters.at(v).category != MigrationErrorCategory::MissingDependency)
            continue;
        bool hasExplicitParent = (indegree[v] > 0);
        if (!hasExplicitParent) {
            for (int u = 0; u < n; ++u) {
                if (u != v && stageOf[u] < stageOf[v])
                    addEdge(u, v);
            }
        }
    }

    // 3. Kahn topological layering by waves
    QVector<bool> assigned(n, false);
    QVector<MultiAgentWavePlan> waves;

    while (true) {
        QVector<int> ready;
        for (int i = 0; i < n; ++i) {
            if (!assigned[i] && indegree[i] == 0)
                ready.push_back(i);
        }
        if (ready.isEmpty()) {
            // Cycle or remaining nodes: pick minimum stage order nodes first
            int minStage = 999;
            for (int i = 0; i < n; ++i) {
                if (!assigned[i])
                    minStage = qMin(minStage, stageOf[i]);
            }
            if (minStage == 999)
                break;
            for (int i = 0; i < n; ++i) {
                if (!assigned[i] && stageOf[i] == minStage)
                    ready.push_back(i);
            }
        }

        std::stable_sort(ready.begin(), ready.end(), [&](int a, int b) {
            return stageOf[a] < stageOf[b];
        });

        // Group same-ready wave further by stageOf so e.g. Sequences/Tables run before Views/Procedures even without explicit edges
        int currentMinStage = stageOf[ready.first()];
        MultiAgentWavePlan wave;
        wave.waveIndex = static_cast<int>(waves.size());
        wave.stageLabel = quesail::trText(QStringLiteral("Wave %1 (阶段权重 %2)")).arg(wave.waveIndex + 1).arg(currentMinStage);
        for (int idx : ready) {
            if (stageOf[idx] != currentMinStage && indegree[idx] == 0)
                continue;
            assigned[idx] = true;
            wave.clusters.push_back(clusters.at(idx));
            for (int nxt : adj[idx])
                indegree[nxt] = qMax(0, indegree[nxt] - 1);
        }
        if (!wave.clusters.isEmpty())
            waves.push_back(std::move(wave));
        else
            break;
    }

    return waves;
}

MultiAgentRepairSummary runMultiAgentParallelRepair(MigrationTaskMemory &memory,
                                                    const QString &taskDir,
                                                    MigrationTaskPlan &plan,
                                                    DatabaseKind sourceKind,
                                                    const QString &sourceVersion,
                                                    DatabaseKind targetKind,
                                                    const QString &targetVersion,
                                                    const QVector<MigrationErrorRecord> &errors,
                                                    const MigrationObjectExecutor &executor,
                                                    const MultiAgentRepairOptions &options,
                                                    const MigrationLlmInvoker &llmInvoker,
                                                    const MigrationToolLlmInvoker &toolInvoker,
                                                    const MigrationDialectKnowledgeBase *kbOpt,
                                                    const MigrationAutoHealProgress &onEvent,
                                                    const Cancellation &cancel) {
    MultiAgentRepairSummary summary;
    const QVector<MultiAgentWavePlan> waves = planDependencyAwareErrorWaves(errors, plan);
    for (const auto &w : waves)
        summary.healSummary.clustersTotal += static_cast<int>(w.clusters.size());

    QMutex summaryMutex;
    QMutex memoryMutex;
    QMutex execMutex;

    auto emitEvent = [&](const QString &objKey, const QString &sig, const QString &status, const QString &detail) {
        MigrationAutoHealEvent ev{nowUtcIso(), objKey, sig, status, detail};
        {
            QMutexLocker lk(&summaryMutex);
            summary.healSummary.events.push_back(ev);
        }
        if (onEvent)
            onEvent(ev);
    };

    auto persistUnderMemoryLock = [&] {
        if (!taskDir.trimmed().isEmpty() && !memory.taskId.trimmed().isEmpty())
            saveMigrationMemory(taskDir, memory);
    };

    if (memory.autonomyMode != MigrationAiAutonomyMode::GuardedAutoHeal) {
        for (const auto &w : waves) {
            for (const auto &c : w.clusters) {
                summary.healSummary.manualQueueCount += static_cast<int>(c.memberObjectKeys.size());
                for (const QString &k : c.memberObjectKeys)
                    summary.healSummary.failedObjectKeys.append(k);
                emitEvent(c.representativeObjectKey, c.signature, QStringLiteral("skipped_mode"),
                          quesail::trText(QStringLiteral("当前任务处于 %1 模式，跳过多 Agent 自动执行，保留 %2 个对象由用户确认"))
                              .arg(migrationAiAutonomyModeLabel(memory.autonomyMode))
                              .arg(c.memberObjectKeys.size()));
            }
        }
        return summary;
    }

    QHash<QString, MigrationErrorRecord> errorByKey;
    for (const auto &e : errors) {
        if (!e.resolvedManually)
            errorByKey.insert(e.objectKey, e);
    }

    QSet<QString> healedKeys;
    QSet<QString> healedNamesLower;
    auto markObjectHealedState = [&](const QString &objectKey, const QString &ddl) {
        healedKeys.insert(objectKey);
        updateObjectDdlInPlan(plan, objectKey, ddl);
        const MigrationObjectPlan *obj = nullptr;
        const TableSubObjectPlan *sub = nullptr;
        ConversionDisposition disp = ConversionDisposition::Equivalent;
        bool allowAi = true;
        QString targetName;
        MigrationObjectKind kind = MigrationObjectKind::Table;
        locatePlanObjectMeta(&plan, objectKey, &obj, &sub, disp, allowAi, targetName, kind);
        if (!targetName.trimmed().isEmpty())
            healedNamesLower.insert(targetName.trimmed().toLower());
        if (obj && !obj->name.trimmed().isEmpty())
            healedNamesLower.insert(obj->name.trimmed().toLower());
        if (sub && !sub->name.trimmed().isEmpty())
            healedNamesLower.insert(sub->name.trimmed().toLower());
    };

    auto recordManualFailure = [&](const QString &objectKey, const QString &statusHint = {}) {
        QMutexLocker lk(&summaryMutex);
        if (!summary.healSummary.healedObjectKeys.contains(objectKey) &&
            !summary.healSummary.failedObjectKeys.contains(objectKey)) {
            summary.healSummary.manualQueueCount += 1;
            summary.healSummary.failedObjectKeys.append(objectKey);
        }
        if (!statusHint.trimmed().isEmpty()) {
            summary.aiStatusByObjectKey.insert(objectKey, statusHint.trimmed());
        } else if (!summary.aiStatusByObjectKey.contains(objectKey)) {
            const bool hasLlm = static_cast<bool>(llmInvoker) || static_cast<bool>(toolInvoker);
            if (!hasLlm) {
                summary.aiStatusByObjectKey.insert(
                    objectKey, QStringLiteral("未配置远程 AI 模型（仅执行本地规则与编译器预检）"));
            } else if (summary.bestCandidateDdls.contains(objectKey)) {
                summary.aiStatusByObjectKey.insert(
                    objectKey, QStringLiteral("AI 已介入并生成候选脚本（待微调后重试）"));
            } else {
                summary.aiStatusByObjectKey.insert(
                    objectKey, QStringLiteral("AI 已介入尝试，未能生成有效可执行脚本（待人工处理）"));
            }
        }
    };

    std::atomic<int> llmCallsUsed{0};
    const int totalLlmBudget = qMax(1, options.maxTotalLlmCalls);

    auto tryConsumeLlmBudget = [&]() -> bool {
        int cur = llmCallsUsed.load();
        while (cur < totalLlmBudget) {
            if (llmCallsUsed.compare_exchange_weak(cur, cur + 1))
                return true;
        }
        QMutexLocker lk(&summaryMutex);
        summary.stoppedByLlmBudget = true;
        return false;
    };

    auto recordL3AttemptUnderLock = [&](const QString &objKey,
                                        const MigrationErrorRecord &err,
                                        const QString &ddl,
                                        const SingleObjectExecutionResult &execRes,
                                        const QString &outcome) {
        QMutexLocker mlk(&memoryMutex);
        MigrationAttemptEntry att;
        att.phase = err.phase;
        att.errorCategory = classifyMigrationError(execRes.errorMessage);
        att.stepId = err.stepId.isEmpty() ? QStringLiteral("S4") : err.stepId;
        att.errorCode = execRes.errorCode;
        att.errorMessage = execRes.errorMessage;
        att.triedSqlPreview = ddl;
        att.triedSqlHash = computeMigrationSqlHash(ddl);
        att.outcome = outcome;
        if (!execRes.ok)
            att.rejectedHypothesis = quesail::trText(QStringLiteral("尝试执行报错：%1")).arg(execRes.errorMessage.left(120));
        recordMigrationAttempt(memory, objKey, std::move(att));
        persistUnderMemoryLock();
    };

    auto tryZeroLlmDependencyReplay = [&](MigrationErrorCluster &cluster) -> bool {
        if (!options.enableDependencyReplay || cluster.category != MigrationErrorCategory::MissingDependency)
            return false;

        bool upstreamMayHaveHealed = false;
        const QStringList msgIdents = extractMissingDependencyIdentifiers(cluster.sampleMessage);
        {
            QMutexLocker mlk(&memoryMutex);
            for (const QString &id : msgIdents) {
                if (healedNamesLower.contains(id.toLower())) {
                    upstreamMayHaveHealed = true;
                    break;
                }
            }
            if (!upstreamMayHaveHealed) {
                for (const QString &mk : cluster.memberObjectKeys) {
                    const TableSubObjectPlan *sub = nullptr;
                    const MigrationObjectPlan *obj = findPlanObjectByKeyOrName(plan, mk, {}, &sub);
                    if (obj) {
                        for (const QString &dep : obj->dependsOn) {
                            if (healedKeys.contains(dep) ||
                                healedNamesLower.contains(lastQualifiedIdentifierPart(dep).toLower())) {
                                upstreamMayHaveHealed = true;
                                break;
                            }
                        }
                    }
                    if (upstreamMayHaveHealed)
                        break;
                }
            }
        }
        if (!upstreamMayHaveHealed)
            return false;

        bool allReplayed = true;
        QStringList escalatedMembers;
        for (const QString &mk : cluster.memberObjectKeys) {
            if (cancel && cancel->load())
                break;

            MigrationErrorRecord err = errorByKey.value(mk);
            const MigrationObjectPlan *obj = nullptr;
            const TableSubObjectPlan *sub = nullptr;
            ConversionDisposition disp = ConversionDisposition::Equivalent;
            bool allowAi = true;
            QString targetName;
            MigrationObjectKind kind = err.kind;
            locatePlanObjectMeta(&plan, mk, &obj, &sub, disp, allowAi, targetName, kind);
            if (targetName.isEmpty())
                targetName = err.objectName;

            const QString replayDdl = !err.failedSql.trimmed().isEmpty()
                                          ? err.failedSql
                                          : (sub ? sub->activeTargetDdl() : (obj ? obj->activeTargetDdl() : QString{}));
            if (replayDdl.trimmed().isEmpty()) {
                allReplayed = false;
                escalatedMembers.append(mk);
                continue;
            }

            SingleObjectExecutionResult execRes;
            {
                QMutexLocker elk(&execMutex);
                execRes = executor ? executor(mk, replayDdl, kind, targetName) : SingleObjectExecutionResult{};
            }
            if (execRes.ok) {
                {
                    QMutexLocker mlk(&memoryMutex);
                    markObjectHealedState(mk, replayDdl);
                    persistUnderMemoryLock();
                }
                {
                    QMutexLocker slk(&summaryMutex);
                    summary.healSummary.autoHealedCount += 1;
                    summary.dependencyReplayedCount += 1;
                    summary.healSummary.healedObjectKeys.append(mk);
                    summary.replayedObjectKeys.append(mk);
                    summary.bestCandidateDdls.insert(mk, replayDdl);
                    summary.aiStatusByObjectKey.insert(mk, QStringLiteral("前置依赖愈合后零成本重放编译通过"));
                }
                emitEvent(mk, cluster.signature, QStringLiteral("dependency_replayed"),
                          QStringLiteral("前置依赖已愈合，零 LLM 调用直接重放执行成功"));
            } else {
                // Upstream fixed, downstream revealed a real new error (e.g. syntax/type) -> update cluster for AI healing
                err.rawMessage = execRes.errorMessage;
                err.errorCode = execRes.errorCode;
                err.category = classifyMigrationError(execRes.errorMessage);
                errorByKey[mk] = err;
                QString newReason;
                if (isErrorEligibleForGuardedAutoHeal(err, disp, allowAi, &newReason)) {
                    cluster.category = err.category;
                    cluster.errorCode = err.errorCode;
                    cluster.sampleMessage = err.rawMessage;
                    cluster.signature = normalizeMigrationErrorSignature(
                        err.errorCode, err.rawMessage, err.phase, err.category);
                    cluster.autoHealEligible = true;
                    cluster.ineligibleReason.clear();
                } else {
                    cluster.ineligibleReason = newReason;
                }
                allReplayed = false;
                escalatedMembers.append(mk);
            }
        }
        if (!escalatedMembers.isEmpty())
            cluster.memberObjectKeys = escalatedMembers;
        return allReplayed;
    };

    const int maxWorkers = qBound(1, options.maxParallelAgents, 6);
    const int maxRounds = qBound(1, memory.maxAutoRetryRounds, 3);

    for (const auto &wavePlan : waves) {
        if (cancel && cancel->load())
            break;
        ++summary.wavesExecuted;

        QVector<MigrationErrorCluster> eligibleWaveClusters;
        for (MigrationErrorCluster c : wavePlan.clusters) {
            if (tryZeroLlmDependencyReplay(c))
                continue;

            if (!c.autoHealEligible) {
                const QString skipHint = quesail::trText(QStringLiteral("未进入 AI 自愈队列：%1")).arg(c.ineligibleReason);
                for (const QString &k : c.memberObjectKeys)
                    recordManualFailure(k, skipHint);
                emitEvent(c.representativeObjectKey, c.signature, QStringLiteral("skipped_ineligible"),
                          c.ineligibleReason);
                continue;
            }
            {
                QMutexLocker slk(&summaryMutex);
                summary.healSummary.clustersEligible += 1;
            }
            eligibleWaveClusters.push_back(std::move(c));
        }

        if (eligibleWaveClusters.isEmpty())
            continue;

        std::atomic<int> nextClusterIdx{0};
        std::atomic<int> activeWorkerCount{0};
        const int spawnCount = qMin(maxWorkers, static_cast<int>(eligibleWaveClusters.size()));

        auto processCluster = [&](const MigrationErrorCluster &cluster) {
            const int activeNow = activeWorkerCount.fetch_add(1) + 1;
            {
                QMutexLocker slk(&summaryMutex);
                if (activeNow > summary.peakParallelWorkers)
                    summary.peakParallelWorkers = activeNow;
            }
            struct WorkerGuard {
                std::atomic<int> &counter;
                ~WorkerGuard() { counter.fetch_sub(1); }
            } activeGuard{activeWorkerCount};

            if (cancel && cancel->load())
                return;

            const QString repKey = cluster.representativeObjectKey;
            MigrationErrorRecord repErr = errorByKey.value(repKey);

            MigrationTaskMemory memSnap;
            MigrationTaskPlan planSnap;
            {
                QMutexLocker mlk(&memoryMutex);
                memSnap = memory;
                planSnap = plan;
            }

            const MigrationObjectPlan *repObj = nullptr;
            const TableSubObjectPlan *repSub = nullptr;
            ConversionDisposition repDisp = ConversionDisposition::Equivalent;
            bool repAllowAi = true;
            QString repTargetName;
            MigrationObjectKind repKind = repErr.kind;
            locatePlanObjectMeta(&planSnap, repKey, &repObj, &repSub, repDisp, repAllowAi, repTargetName, repKind);
            if (repTargetName.isEmpty())
                repTargetName = repErr.objectName;

            bool repHealed = false;

            const bool useAdversarial = options.enableAdversarialCritic &&
                                        (repKind == MigrationObjectKind::Package ||
                                         isRoutineKind(repKind));

            // First try zero-cost L2 verified rule before spending any LLM call
            {
                const QString baseTargetDdl = !repErr.failedSql.trimmed().isEmpty()
                                                  ? repErr.failedSql
                                                  : (repSub ? repSub->activeTargetDdl() : (repObj ? repObj->activeTargetDdl() : QString{}));
                if (const auto ruleOpt = findMatchingVerifiedRule(
                        memSnap,
                        cluster.signature,
                        repErr.category,
                        repErr.stepId.isEmpty() ? QStringLiteral("S4") : repErr.stepId,
                        baseTargetDdl)) {
                    bool changed = false;
                    const QString candidate = applyVerifiedRewriteRule(*ruleOpt, baseTargetDdl, &changed);
                    const auto guard = changed
                                           ? validateMigrationAiCandidate(
                                                 candidate, targetKind, repKind, repTargetName,
                                                 repDisp, repAllowAi, &memSnap, repKey)
                                           : MigrationSafetyGuardResult{};
                    if (changed && guard.allowed) {
                        {
                            QMutexLocker slk(&summaryMutex);
                            summary.healSummary.ruleHits += 1;
                        }
                        emitEvent(repKey, cluster.signature, QStringLiteral("rule_hit"),
                                  quesail::trText(QStringLiteral("并行 Worker 命中 L2 规则[%1]")).arg(ruleOpt->ruleId));
                        SingleObjectExecutionResult execRes;
                        {
                            QMutexLocker elk(&execMutex);
                            execRes = executor ? executor(repKey, candidate, repKind, repTargetName)
                                               : SingleObjectExecutionResult{};
                        }
                        if (execRes.ok) {
                            repHealed = true;
                            {
                                QMutexLocker mlk(&memoryMutex);
                                markObjectHealedState(repKey, candidate);
                                recordVerifiedRewriteRule(memory, *ruleOpt, repKey);
                            }
                            recordL3AttemptUnderLock(repKey, repErr, candidate, execRes, QStringLiteral("succeeded"));
                            {
                                QMutexLocker slk(&summaryMutex);
                                summary.healSummary.autoHealedCount += 1;
                                summary.healSummary.healedObjectKeys.append(repKey);
                                summary.bestCandidateDdls.insert(repKey, candidate);
                                summary.aiStatusByObjectKey.insert(
                                    repKey, quesail::trText(QStringLiteral("命中 L2 规则[%1]自动修复并编译通过")).arg(ruleOpt->ruleId));
                            }
                            emitEvent(repKey, cluster.signature, QStringLiteral("healed"),
                                      QStringLiteral("L2 规则自愈成功并更新共享记忆"));
                        } else {
                            recordL3AttemptUnderLock(repKey, repErr, candidate, execRes, QStringLiteral("failed"));
                            repErr.rawMessage = execRes.errorMessage;
                            repErr.errorCode = execRes.errorCode;
                            repErr.failedSql = candidate;
                        }
                    }
                }
            }

            if (!repHealed && useAdversarial) {
                MigrationLlmInvoker budgetedLlm;
                if (llmInvoker) {
                    budgetedLlm = [&](const QJsonArray &m, QString &resp, QString &errOut) -> bool {
                        if (!tryConsumeLlmBudget()) {
                            errOut = QStringLiteral("达到本次修复全局模型调用预算上限");
                            return false;
                        }
                        return llmInvoker(m, resp, errOut);
                    };
                }
                MigrationToolLlmInvoker budgetedToolLlm;
                if (options.enableToolReAct && toolInvoker) {
                    budgetedToolLlm = [&](const QJsonArray &m, const QJsonArray &t, QJsonObject &msgOut, QString &errOut) -> bool {
                        if (!tryConsumeLlmBudget()) {
                            errOut = QStringLiteral("达到本次修复全局模型调用预算上限");
                            return false;
                        }
                        return toolInvoker(m, t, msgOut, errOut);
                    };
                }
                MigrationObjectExecutor lockedExecutor = [&](const QString &k, const QString &ddl,
                                                             MigrationObjectKind kd, const QString &tn) {
                    QMutexLocker elk(&execMutex);
                    return executor ? executor(k, ddl, kd, tn) : SingleObjectExecutionResult{};
                };

                const auto advRes = runAdversarialPackageOrRoutineMigration(
                    memSnap, planSnap, repKey,
                    sourceKind, sourceVersion, targetKind, targetVersion,
                    &repErr, lockedExecutor, budgetedLlm, budgetedLlm, budgetedToolLlm,
                    kbOpt, options.maxAdversarialRounds, cancel);

                {
                    QMutexLocker slk(&summaryMutex);
                    summary.adversarialRefinedCount += 1;
                    summary.reactToolStepsTotal += advRes.reactToolSteps;
                    summary.healSummary.llmCallsMade += advRes.llmCallsMade;
                }
                {
                    QMutexLocker mlk(&memoryMutex);
                    if (memSnap.l3Attempts.contains(repKey)) {
                        for (const auto &a : memSnap.l3Attempts.value(repKey))
                            recordMigrationAttempt(memory, repKey, a);
                    }
                }

                QString repLastFailureHint;
                if (advRes.targetCompiled && !advRes.finalDdl.isEmpty()) {
                    repHealed = true;
                    {
                        QMutexLocker mlk(&memoryMutex);
                        markObjectHealedState(repKey, advRes.finalDdl);
                        if (advRes.suggestedRule) {
                            MigrationVerifiedRule promoted = *advRes.suggestedRule;
                            if (promoted.errorSignature.isEmpty())
                                promoted.errorSignature = cluster.signature;
                            if (promoted.phase.isEmpty())
                                promoted.phase = cluster.phase;
                            if (promoted.errorCode.isEmpty())
                                promoted.errorCode = cluster.errorCode;
                            promoted.errorCategory = cluster.category;
                            recordVerifiedRewriteRule(memory, promoted, repKey);
                        }
                        persistUnderMemoryLock();
                    }
                    {
                        QMutexLocker slk(&summaryMutex);
                        summary.healSummary.autoHealedCount += 1;
                        summary.healSummary.healedObjectKeys.append(repKey);
                        summary.bestCandidateDdls.insert(repKey, advRes.finalDdl);
                        summary.aiStatusByObjectKey.insert(
                            repKey, quesail::trText(QStringLiteral("Converter + Critic 对抗精修 %1 轮后目标库编译通过"))
                                        .arg(advRes.roundsExecuted));
                    }
                    emitEvent(repKey, cluster.signature, QStringLiteral("healed"),
                              quesail::trText(QStringLiteral("Converter + Critic 对抗精修 %1 轮后目标库编译通过"))
                                  .arg(advRes.roundsExecuted));
                } else {
                    QString fallbackDraft = advRes.finalDdl.trimmed();
                    if (fallbackDraft.isEmpty() && !advRes.rounds.isEmpty())
                        fallbackDraft = advRes.rounds.last().candidateDdl.trimmed();
                    if (!fallbackDraft.isEmpty()) {
                        QMutexLocker slk(&summaryMutex);
                        summary.bestCandidateDdls.insert(repKey, fallbackDraft);
                    }
                    QString roundReason;
                    if (!advRes.failureDetail.isEmpty()) {
                        roundReason = QStringLiteral("[%1] %2").arg(
                            advRes.failureCategory.isEmpty() ? QStringLiteral("ai_error") : advRes.failureCategory,
                            advRes.failureDetail);
                    } else if (!advRes.rounds.isEmpty()) {
                        const auto &lastR = advRes.rounds.last();
                        if (!lastR.converterFailureDetail.isEmpty())
                            roundReason = QStringLiteral("[%1] %2").arg(lastR.converterFailureCategory, lastR.converterFailureDetail);
                        else if (lastR.targetExec && !lastR.targetExec->ok)
                            roundReason = lastR.targetExec->errorMessage;
                        else if (!lastR.guard.allowed && !lastR.guard.blockedReasons.isEmpty())
                            roundReason = lastR.guard.blockedReasons.join(QStringLiteral("；"));
                        else if (!lastR.criticReview.blockerIssues.isEmpty())
                            roundReason = lastR.criticReview.blockerIssues.first().message;
                    }
                    repLastFailureHint =
                        !fallbackDraft.isEmpty()
                            ? (advRes.degradedRewrite
                                   ? quesail::trText(QStringLiteral("已生成架构降级参考改写（需人工确认调用与语义差异）%1"))
                                         .arg(roundReason.isEmpty() ? QString{} : quesail::trText(QStringLiteral("：%1")).arg(roundReason))
                                   : quesail::trText(QStringLiteral("AI 对抗精修已尝试 %1 轮并生成候选脚本（待微调）%2"))
                                         .arg(advRes.roundsExecuted)
                                         .arg(roundReason.isEmpty() ? QString{} : quesail::trText(QStringLiteral("：%1")).arg(roundReason)))
                            : quesail::trText(QStringLiteral("AI 对抗精修 %1 轮后未生成可执行 SQL%2"))
                                  .arg(advRes.roundsExecuted)
                                  .arg(roundReason.isEmpty() ? QString{} : quesail::trText(QStringLiteral("（根因：%1）")).arg(roundReason));
                    {
                        QMutexLocker mlk(&memoryMutex);
                        persistUnderMemoryLock();
                    }
                    emitEvent(repKey, cluster.signature, QStringLiteral("failed"),
                              quesail::trText(QStringLiteral("Converter + Critic %1 轮后仍需人工确认%2"))
                                  .arg(advRes.roundsExecuted)
                                  .arg(advRes.stoppedByOscillation ? QStringLiteral("（触发防震荡早停）") : QString{}));
                }
                if (!repHealed && !repLastFailureHint.isEmpty()) {
                    QMutexLocker slk(&summaryMutex);
                    summary.aiStatusByObjectKey.insert(repKey, repLastFailureHint);
                }
            } else if (!repHealed) {
                QString repLastFailureHint;
                // Standard cluster multi-round healing (with optional Tool ReAct)
                for (int round = 1; round <= maxRounds; ++round) {
                    if (cancel && cancel->load())
                        break;

                    MigrationLlmInvoker budgetedLlm;
                    if (llmInvoker) {
                        budgetedLlm = [&](const QJsonArray &m, QString &resp, QString &errOut) -> bool {
                            if (!tryConsumeLlmBudget()) {
                                errOut = QStringLiteral("达到本次修复全局模型调用预算上限");
                                return false;
                            }
                            return llmInvoker(m, resp, errOut);
                        };
                    }

                    MigrationAiFixProposal prop;
                    if (options.enableToolReAct && toolInvoker) {
                        QJsonArray msgs = buildMigrationAgentFixMessages(
                            memSnap, planSnap, repKey, sourceKind, sourceVersion, targetKind, targetVersion, &repErr);
                        MigrationToolLlmInvoker budgetedTool = [&](const QJsonArray &m, const QJsonArray &t,
                                                                   QJsonObject &msgOut, QString &errOut) -> bool {
                            if (!tryConsumeLlmBudget()) {
                                errOut = QStringLiteral("达到本次修复全局模型调用预算上限");
                                return false;
                            }
                            return toolInvoker(m, t, msgOut, errOut);
                        };
                        const auto reactRes = runMigrationReActLoop(
                            msgs, memSnap, planSnap, targetKind, budgetedTool, kbOpt, nullptr, options.maxReActToolSteps, cancel);
                        {
                            QMutexLocker slk(&summaryMutex);
                            summary.reactToolStepsTotal += reactRes.toolStepsExecuted;
                            summary.healSummary.llmCallsMade += reactRes.llmCallsMade;
                        }
                        if (reactRes.completed &&
                            parseMigrationAgentFixResponse(reactRes.finalAssistantText, prop.suggestion, &prop.suggestedRule)) {
                            prop.suggestion.convertedCode = sanitizeAiGeneratedDdl(prop.suggestion.convertedCode, targetKind);
                            prop.objectKey = repKey;
                            prop.clusterSignature = cluster.signature;
                            prop.usedRemoteLlm = true;
                            prop.guard = validateMigrationAiCandidate(
                                prop.suggestion.convertedCode, targetKind, repKind, repTargetName,
                                repDisp, repAllowAi, &memSnap, repKey);
                        } else {
                            prop = proposeMigrationObjectFix(
                                memSnap, planSnap, sourceKind, sourceVersion, targetKind, targetVersion, repKey, &repErr, budgetedLlm);
                            if (prop.usedRemoteLlm) {
                                QMutexLocker slk(&summaryMutex);
                                summary.healSummary.llmCallsMade += 1;
                            }
                        }
                    } else {
                        prop = proposeMigrationObjectFix(
                            memSnap, planSnap, sourceKind, sourceVersion, targetKind, targetVersion, repKey, &repErr, budgetedLlm);
                        if (prop.usedRemoteLlm) {
                            QMutexLocker slk(&summaryMutex);
                            summary.healSummary.llmCallsMade += 1;
                        }
                    }

                    if (!prop.suggestion.convertedCode.trimmed().isEmpty()) {
                        QMutexLocker slk(&summaryMutex);
                        summary.bestCandidateDdls.insert(repKey, prop.suggestion.convertedCode);
                    }

                    if (!prop.guard.allowed) {
                        {
                            QMutexLocker slk(&summaryMutex);
                            summary.healSummary.guardBlockedCount += 1;
                        }
                        const QString rootCauseSuffix = prop.failureDetail.isEmpty()
                                                            ? prop.guard.blockedReasons.join(QStringLiteral("；"))
                                                            : quesail::trText(QStringLiteral("%1（AI 根因：[%2] %3）"))
                                                                  .arg(prop.guard.blockedReasons.join(QStringLiteral("；")),
                                                                       prop.failureCategory,
                                                                       prop.failureDetail);
                        repLastFailureHint = quesail::trText(QStringLiteral("AI 第 %1 轮未通过预检：%2"))
                                                 .arg(round)
                                                 .arg(rootCauseSuffix);
                        emitEvent(repKey, cluster.signature, QStringLiteral("guard_blocked"), rootCauseSuffix);
                        if (prop.guard.duplicateAttempt)
                            break;
                        continue;
                    }

                    SingleObjectExecutionResult execRes;
                    {
                        QMutexLocker elk(&execMutex);
                        execRes = executor ? executor(repKey, prop.suggestion.convertedCode, repKind, repTargetName)
                                           : SingleObjectExecutionResult{};
                    }
                    if (execRes.ok) {
                        repHealed = true;
                        {
                            QMutexLocker mlk(&memoryMutex);
                            markObjectHealedState(repKey, prop.suggestion.convertedCode);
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
                            }
                        }
                        recordL3AttemptUnderLock(repKey, repErr, prop.suggestion.convertedCode, execRes, QStringLiteral("succeeded"));
                        {
                            QMutexLocker slk(&summaryMutex);
                            summary.healSummary.autoHealedCount += 1;
                            summary.healSummary.healedObjectKeys.append(repKey);
                            summary.bestCandidateDdls.insert(repKey, prop.suggestion.convertedCode);
                            summary.aiStatusByObjectKey.insert(
                                repKey, quesail::trText(QStringLiteral("AI 第 %1 轮自动修复并编译通过")).arg(round));
                        }
                        emitEvent(repKey, cluster.signature, QStringLiteral("healed"),
                                  quesail::trText(QStringLiteral("并行 Worker 第 %1 轮自愈成功并沉淀 L2 经验")).arg(round));
                        break;
                    }

                    repLastFailureHint = quesail::trText(QStringLiteral("AI 已介入尝试 %1 轮并生成候选脚本（目标库执行失败）：%2"))
                                             .arg(round)
                                             .arg(execRes.errorMessage);
                    recordL3AttemptUnderLock(repKey, repErr, prop.suggestion.convertedCode, execRes, QStringLiteral("failed"));
                    {
                        QMutexLocker mlk(&memoryMutex);
                        memSnap = memory;
                    }
                    repErr.rawMessage = execRes.errorMessage;
                    repErr.errorCode = execRes.errorCode;
                    repErr.failedSql = prop.suggestion.convertedCode;
                    emitEvent(repKey, cluster.signature, QStringLiteral("failed"),
                              quesail::trText(QStringLiteral("第 %1 轮目标库执行失败：%2")).arg(round).arg(execRes.errorMessage));
                }
                if (!repHealed && !repLastFailureHint.isEmpty()) {
                    QMutexLocker slk(&summaryMutex);
                    summary.aiStatusByObjectKey.insert(repKey, repLastFailureHint);
                }
            }

            if (!repHealed)
                recordManualFailure(repKey);

            // Propagate verified L2 rule to sibling cluster members under lock (0 extra LLM calls!)
            for (const QString &memberKey : cluster.memberObjectKeys) {
                if (memberKey == repKey)
                    continue;
                if (!repHealed) {
                    recordManualFailure(memberKey);
                    continue;
                }
                MigrationErrorRecord mErr = errorByKey.value(memberKey);
                const MigrationObjectPlan *mObj = nullptr;
                const TableSubObjectPlan *mSub = nullptr;
                ConversionDisposition mDisp = ConversionDisposition::Equivalent;
                bool mAllowAi = true;
                QString mTargetName;
                MigrationObjectKind mKind = mErr.kind;
                QString mBaseDdl;
                std::optional<MigrationVerifiedRule> ruleOpt;
                MigrationTaskMemory latestMemSnap;
                {
                    QMutexLocker mlk(&memoryMutex);
                    locatePlanObjectMeta(&plan, memberKey, &mObj, &mSub, mDisp, mAllowAi, mTargetName, mKind);
                    if (mTargetName.isEmpty())
                        mTargetName = mErr.objectName;
                    mBaseDdl = !mErr.failedSql.trimmed().isEmpty()
                                   ? mErr.failedSql
                                   : (mSub ? mSub->activeTargetDdl() : (mObj ? mObj->activeTargetDdl() : QString{}));
                    ruleOpt = findMatchingVerifiedRule(
                        memory, cluster.signature, mErr.category, cluster.phase, mBaseDdl);
                    latestMemSnap = memory;
                }
                if (!ruleOpt) {
                    recordManualFailure(memberKey);
                    continue;
                }
                bool changed = false;
                const QString rewritten = applyVerifiedRewriteRule(*ruleOpt, mBaseDdl, &changed);
                const auto guard = changed
                                       ? validateMigrationAiCandidate(rewritten, targetKind, mKind, mTargetName,
                                                                      mDisp, mAllowAi, &latestMemSnap, memberKey)
                                       : MigrationSafetyGuardResult{};
                if (!changed || !guard.allowed) {
                    recordManualFailure(memberKey);
                    continue;
                }
                {
                    QMutexLocker slk(&summaryMutex);
                    summary.healSummary.ruleHits += 1;
                }
                SingleObjectExecutionResult mExec;
                {
                    QMutexLocker elk(&execMutex);
                    mExec = executor ? executor(memberKey, rewritten, mKind, mTargetName) : SingleObjectExecutionResult{};
                }
                if (mExec.ok) {
                    {
                        QMutexLocker mlk(&memoryMutex);
                        markObjectHealedState(memberKey, rewritten);
                        recordVerifiedRewriteRule(memory, *ruleOpt, memberKey);
                    }
                    recordL3AttemptUnderLock(memberKey, mErr, rewritten, mExec, QStringLiteral("succeeded"));
                    {
                        QMutexLocker slk(&summaryMutex);
                        summary.healSummary.autoHealedCount += 1;
                        summary.healSummary.batchRuleHealedCount += 1;
                        summary.healSummary.healedObjectKeys.append(memberKey);
                        summary.bestCandidateDdls.insert(memberKey, rewritten);
                        summary.aiStatusByObjectKey.insert(
                            memberKey, quesail::trText(QStringLiteral("沿用 L2 规则[%1]批量自动修复并编译通过")).arg(ruleOpt->ruleId));
                    }
                    emitEvent(memberKey, cluster.signature, QStringLiteral("batch_healed"),
                              quesail::trText(QStringLiteral("沿用 L2 规则[%1]批量自愈成功（0 额外模型调用）")).arg(ruleOpt->ruleId));
                } else {
                    {
                        QMutexLocker slk(&summaryMutex);
                        summary.bestCandidateDdls.insert(memberKey, rewritten);
                    }
                    recordL3AttemptUnderLock(memberKey, mErr, rewritten, mExec, QStringLiteral("failed"));
                    recordManualFailure(memberKey, quesail::trText(QStringLiteral("沿用 L2 规则重试仍失败（待微调）：%1")).arg(mExec.errorMessage));
                }
            }
        };

        if (spawnCount <= 1) {
            for (const auto &c : eligibleWaveClusters)
                processCluster(c);
        } else {
            QVector<QThread *> workers;
            workers.reserve(spawnCount);
            for (int w = 0; w < spawnCount; ++w) {
                auto *t = QThread::create([&] {
                    while (true) {
                        if (cancel && cancel->load())
                            break;
                        const int idx = nextClusterIdx.fetch_add(1);
                        if (idx >= eligibleWaveClusters.size())
                            break;
                        processCluster(eligibleWaveClusters.at(idx));
                    }
                });
                t->setStackSize(sql::compiler::workerStackBytes);
                workers.push_back(t);
                t->start();
            }
            for (QThread *t : workers) {
                t->wait();
                delete t;
            }
        }
    }

    // Final cascade check: replay any MissingDependency error if its upstream resolved in an earlier wave
    if (options.enableDependencyReplay && !(cancel && cancel->load())) {
        QStringList stillFailed = summary.healSummary.failedObjectKeys;
        for (const QString &mk : stillFailed) {
            if (!errorByKey.contains(mk))
                continue;
            const auto err = errorByKey.value(mk);
            if (err.category != MigrationErrorCategory::MissingDependency)
                continue;
            MigrationErrorCluster single;
            single.signature = normalizeMigrationErrorSignature(err.errorCode, err.rawMessage, err.phase, err.category);
            single.phase = err.stepId;
            single.category = err.category;
            single.errorCode = err.errorCode;
            single.sampleMessage = err.rawMessage;
            single.representativeObjectKey = mk;
            single.memberObjectKeys = QStringList{mk};
            if (tryZeroLlmDependencyReplay(single)) {
                summary.healSummary.failedObjectKeys.removeAll(mk);
                summary.healSummary.manualQueueCount = static_cast<int>(summary.healSummary.failedObjectKeys.size());
            }
        }
    }

    return summary;
}

MigrationAiPreConvertSummary preConvertManualObjectsWithAi(MigrationTaskMemory &memory,
                                                           const QString &taskDir,
                                                           MigrationTaskPlan &plan,
                                                           DatabaseKind sourceKind,
                                                           const QString &sourceVersion,
                                                           DatabaseKind targetKind,
                                                           const QString &targetVersion,
                                                           const MultiAgentRepairOptions &options,
                                                           const MigrationLlmInvoker &llmInvoker,
                                                           const MigrationToolLlmInvoker &toolInvoker,
                                                           const MigrationDialectKnowledgeBase *kbOpt,
                                                           const MigrationAutoHealProgress &onEvent,
                                                           const Cancellation &cancel,
                                                           const std::function<void(const MigrationObjectPlan &, const QString &aiStatus)> &onObjectCompleted) {
    MigrationAiPreConvertSummary summary;
    syncMigrationMemoryL1(memory, {}, &plan);

    if (memory.archivedReadOnly || memory.autonomyMode == MigrationAiAutonomyMode::Advisory)
        return summary;

    QVector<int> candidateIndices;
    for (int i = 0; i < plan.objects.size(); ++i) {
        const auto &obj = plan.objects.at(i);
        if (!obj.selected || obj.manuallyEdited)
            continue;
        if (obj.conversionStatus != DdlConversionStatus::ManualRequired)
            continue;
        if (obj.disposition == ConversionDisposition::Skippable || !obj.allowAiSuggestion)
            continue;
        candidateIndices.push_back(i);
    }

    std::stable_sort(candidateIndices.begin(), candidateIndices.end(), [&](int a, int b) {
        return static_cast<int>(migrationStageForKind(plan.objects.at(a).kind)) <
               static_cast<int>(migrationStageForKind(plan.objects.at(b).kind));
    });

    summary.totalManualFound = static_cast<int>(candidateIndices.size());
    if (candidateIndices.isEmpty())
        return summary;

    auto notifyCompleted = [&](const MigrationObjectPlan &snapshotObj, const QString &aiStatus) {
        if (onObjectCompleted)
            onObjectCompleted(snapshotObj, aiStatus);
    };

    QMutex memoryMutex;
    QMutex summaryMutex;
    std::atomic<int> llmCallsUsed{0};
    const int totalLlmBudget = qMax(1, options.maxTotalLlmCalls);

    auto tryConsumeBudget = [&]() -> bool {
        int cur = llmCallsUsed.load();
        while (cur < totalLlmBudget) {
            if (llmCallsUsed.compare_exchange_weak(cur, cur + 1))
                return true;
        }
        return false;
    };

    auto emitEvent = [&](const QString &objKey, const QString &status, const QString &detail) {
        if (!onEvent)
            return;
        MigrationAutoHealEvent ev;
        ev.objectKey = objKey;
        ev.status = status;
        ev.detail = detail;
        onEvent(ev);
    };

    auto persistUnderMemoryLock = [&]() {
        if (!taskDir.trimmed().isEmpty() && !memory.taskId.trimmed().isEmpty())
            saveMigrationMemory(taskDir, memory);
    };

    const int maxWorkers = qBound(1, options.maxParallelAgents, 6);
    const int spawnCount = qMin(maxWorkers, static_cast<int>(candidateIndices.size()));
    std::atomic<int> nextItemIdx{0};

    auto processIndex = [&](int planIdx) {
        MigrationTaskMemory memSnap;
        MigrationTaskPlan planSnap;
        MigrationObjectPlan objSnap;
        {
            QMutexLocker mlk(&memoryMutex);
            memSnap = memory;
            planSnap = plan;
            objSnap = plan.objects.at(planIdx);
        }

        if (cancel && cancel->load()) {
            const QString cancelStatus = QStringLiteral("迁移已取消，停止 AI 预转换");
            {
                QMutexLocker slk(&summaryMutex);
                summary.skippedCount += 1;
                summary.aiStatusByObjectKey.insert(objSnap.objectKey, cancelStatus);
            }
            notifyCompleted(objSnap, cancelStatus);
            return;
        }

        const QString objKey = objSnap.objectKey;
        const MigrationObjectKind kind = objSnap.kind;
        const QString targetName = objSnap.targetName.trimmed().isEmpty() ? objSnap.name : objSnap.targetName.trimmed();

        MigrationLlmInvoker budgetedLlm;
        if (llmInvoker) {
            budgetedLlm = [&](const QJsonArray &m, QString &resp, QString &errOut) -> bool {
                if (!tryConsumeBudget()) {
                    errOut = QStringLiteral("达到 AI 预转换预算上限");
                    return false;
                }
                return llmInvoker(m, resp, errOut);
            };
        }
        MigrationToolLlmInvoker budgetedTool;
        if (options.enableToolReAct && toolInvoker) {
            budgetedTool = [&](const QJsonArray &m, const QJsonArray &t, QJsonObject &msgOut, QString &errOut) -> bool {
                if (!tryConsumeBudget()) {
                    errOut = QStringLiteral("达到 AI 预转换预算上限");
                    return false;
                }
                return toolInvoker(m, t, msgOut, errOut);
            };
        }

        MigrationErrorRecord synthErr;
        synthErr.stepId = QStringLiteral("S4");
        synthErr.objectKey = objKey;
        synthErr.schema = objSnap.schema;
        synthErr.objectName = objSnap.name;
        synthErr.kind = kind;
        synthErr.phase = MigrationPhase::RoutineCompile;
        synthErr.rawMessage = objSnap.conversionNotes.isEmpty()
                                  ? QStringLiteral("需结合目标方言语义进行等价转换")
                                  : objSnap.conversionNotes.join(QStringLiteral("；"));
        synthErr.failedSql = objSnap.activeTargetDdl();

        QString candidate;
        QStringList risks;
        MigrationSafetyGuardResult guard;
        QString failCategory;
        QString failDetail;
        bool isDegradedRewrite = false;
        QStringList semanticTradeoffs;
        int calls = 0;

        if (options.enableAdversarialCritic && isRoutineKind(kind) && (llmInvoker || toolInvoker)) {
            const auto advRes = runAdversarialPackageOrRoutineMigration(
                memSnap, planSnap, objKey, sourceKind, sourceVersion, targetKind, targetVersion,
                &synthErr, {}, budgetedLlm, budgetedLlm, budgetedTool, kbOpt,
                qBound(1, options.maxAdversarialRounds, 2), cancel);
            calls += advRes.llmCallsMade;
            candidate = sanitizeAiGeneratedDdl(advRes.finalDdl, targetKind);
            if (candidate.isEmpty() && !advRes.rounds.isEmpty())
                candidate = sanitizeAiGeneratedDdl(advRes.rounds.last().candidateDdl, targetKind);
            risks = advRes.finalSuggestion.risks;
            isDegradedRewrite = advRes.degradedRewrite;
            semanticTradeoffs = advRes.semanticTradeoffs;
            failCategory = advRes.failureCategory;
            failDetail = advRes.failureDetail;
            if (failDetail.isEmpty() && !advRes.rounds.isEmpty() && !advRes.rounds.last().converterFailureDetail.isEmpty()) {
                failCategory = advRes.rounds.last().converterFailureCategory;
                failDetail = advRes.rounds.last().converterFailureDetail;
            }
            guard = validateMigrationAiCandidate(
                candidate, targetKind, kind, targetName, objSnap.disposition, objSnap.allowAiSuggestion,
                nullptr, objKey);
        } else {
            const auto prop = proposeMigrationObjectFix(
                memSnap, planSnap, sourceKind, sourceVersion, targetKind, targetVersion, objKey,
                &synthErr, budgetedLlm);
            if (prop.usedRemoteLlm)
                calls += 1;
            candidate = sanitizeAiGeneratedDdl(prop.suggestion.convertedCode, targetKind);
            risks = prop.suggestion.risks;
            isDegradedRewrite = prop.degradedRewrite;
            semanticTradeoffs = prop.semanticTradeoffs;
            failCategory = prop.failureCategory;
            failDetail = prop.failureDetail;
            guard = validateMigrationAiCandidate(
                candidate, targetKind, kind, targetName, objSnap.disposition, objSnap.allowAiSuggestion,
                nullptr, objKey);
        }

        if (candidate.trimmed().isEmpty() || !hasExecutableSqlTokensLocal(candidate)) {
            const QString reason = !failDetail.isEmpty()
                                       ? QStringLiteral("[%1] %2").arg(
                                             failCategory.isEmpty() ? QStringLiteral("ai_empty") : failCategory,
                                             failDetail)
                                       : QStringLiteral("AI 仅返回注释或未生成可执行目标 SQL");
            const QString skipStatus = quesail::trText(QStringLiteral("AI 预转换未生成可执行 SQL：%1")).arg(reason);
            MigrationObjectPlan updatedSnap;
            {
                QMutexLocker mlk(&memoryMutex);
                auto &targetObj = plan.objects[planIdx];
                if (!targetObj.conversionNotes.contains(skipStatus))
                    targetObj.conversionNotes.prepend(skipStatus);
                updatedSnap = targetObj;
            }
            {
                QMutexLocker slk(&summaryMutex);
                summary.llmCallsMade += calls;
                summary.skippedCount += 1;
                summary.aiStatusByObjectKey.insert(objKey, skipStatus);
            }
            emitEvent(objKey, QStringLiteral("preconvert_skipped"), skipStatus);
            notifyCompleted(updatedSnap, skipStatus);
            return;
        }

        if (guard.allowed) {
            MigrationObjectPlan updatedSnap;
            const QString okStatus = isDegradedRewrite
                                         ? QStringLiteral("AI 已生成架构降级参考改写（含调用/语义差异，请人工确认）")
                                         : QStringLiteral("AI 已等价预转换（含警告，待目标库编译验证）");
            {
                QMutexLocker mlk(&memoryMutex);
                auto &targetObj = plan.objects[planIdx];
                targetObj.convertedDdl = candidate;
                targetObj.aiPreConverted = true;
                targetObj.conversionStatus = DdlConversionStatus::Warning;
                const QString badgeNote = isDegradedRewrite
                                              ? QStringLiteral("架构降级参考改写（非 1:1 等价，请人工核对调用契约与事务/触发粒度差异）")
                                              : QStringLiteral("AI 已等价预转换（含警告，迁移时将在目标库编译验证）");
                if (!targetObj.conversionNotes.contains(badgeNote))
                    targetObj.conversionNotes.prepend(badgeNote);
                for (const QString &rk : risks) {
                    const QString cleanRisk = rk.startsWith(QStringLiteral("["))
                                                  ? rk.trimmed()
                                                  : quesail::trText(QStringLiteral("[AI 提示] %1")).arg(rk.trimmed());
                    if (!rk.trimmed().isEmpty() && !targetObj.conversionNotes.contains(cleanRisk))
                        targetObj.conversionNotes.append(cleanRisk);
                }
                for (const QString &tr : semanticTradeoffs) {
                    const QString cleanTr = tr.startsWith(QStringLiteral("[架构降级差异]"))
                                                ? tr.trimmed()
                                                : quesail::trText(QStringLiteral("[架构降级差异] %1")).arg(tr.trimmed());
                    if (!tr.trimmed().isEmpty() && !targetObj.conversionNotes.contains(cleanTr))
                        targetObj.conversionNotes.append(cleanTr);
                }
                MigrationAttemptEntry att;
                att.stepId = QStringLiteral("S4");
                att.phase = MigrationPhase::RoutineCompile;
                att.errorCategory = MigrationErrorCategory::Syntax;
                att.errorMessage = badgeNote;
                att.triedSqlPreview = candidate;
                att.triedSqlHash = computeMigrationSqlHash(candidate);
                att.outcome = isDegradedRewrite ? QStringLiteral("degraded_preconverted") : QStringLiteral("preconverted");
                recordMigrationAttempt(memory, objKey, std::move(att));
                persistUnderMemoryLock();
                updatedSnap = targetObj;
            }
            {
                QMutexLocker slk(&summaryMutex);
                summary.llmCallsMade += calls;
                summary.preConvertedCount += 1;
                summary.convertedKeys.append(objKey);
                summary.aiStatusByObjectKey.insert(objKey, okStatus);
            }
            emitEvent(objKey, QStringLiteral("preconverted"), okStatus);
            notifyCompleted(updatedSnap, okStatus);
        } else {
            const QString guardMsg = guard.blockedReasons.join(QStringLiteral("；"));
            const QString aiReasonSuffix = !failDetail.isEmpty()
                                               ? quesail::trText(QStringLiteral("（AI 根因 %1: %2）"))
                                                     .arg(failCategory.isEmpty() ? QStringLiteral("unknown") : failCategory,
                                                          failDetail)
                                               : QString{};
            const QString draftStatus =
                quesail::trText(QStringLiteral("AI 已生成候选脚本（待微调）%1：%2")).arg(aiReasonSuffix, guardMsg);
            MigrationObjectPlan updatedSnap;
            {
                QMutexLocker mlk(&memoryMutex);
                auto &targetObj = plan.objects[planIdx];
                targetObj.convertedDdl = candidate;
                targetObj.aiPreConverted = true;
                const QString draftNote =
                    quesail::trText(QStringLiteral("AI 已生成候选脚本（本地预检未通过，待微调）%1：%2")).arg(aiReasonSuffix, guardMsg);
                if (!targetObj.conversionNotes.contains(draftNote))
                    targetObj.conversionNotes.prepend(draftNote);
                MigrationAttemptEntry att;
                att.stepId = QStringLiteral("S4");
                att.phase = MigrationPhase::RoutineCompile;
                att.errorCategory = MigrationErrorCategory::Syntax;
                att.errorCode = QStringLiteral("GUARD_BLOCKED");
                att.errorMessage = guardMsg;
                att.triedSqlPreview = candidate;
                att.triedSqlHash = computeMigrationSqlHash(candidate);
                att.outcome = QStringLiteral("rejected_by_guard");
                recordMigrationAttempt(memory, objKey, std::move(att));
                persistUnderMemoryLock();
                updatedSnap = targetObj;
            }
            {
                QMutexLocker slk(&summaryMutex);
                summary.llmCallsMade += calls;
                summary.draftOnlyCount += 1;
                summary.draftKeys.append(objKey);
                summary.aiStatusByObjectKey.insert(objKey, draftStatus);
            }
            emitEvent(objKey, QStringLiteral("preconvert_draft"),
                      quesail::trText(QStringLiteral("AI 已生成候选脚本但本地预检未通过：%1")).arg(guardMsg));
            notifyCompleted(updatedSnap, draftStatus);
        }
    };

    if (spawnCount <= 1) {
        for (int idx : candidateIndices)
            processIndex(idx);
    } else {
        QVector<QThread *> workers;
        workers.reserve(spawnCount);
        for (int w = 0; w < spawnCount; ++w) {
            auto *t = QThread::create([&] {
                while (true) {
                    const int pos = nextItemIdx.fetch_add(1);
                    if (pos >= candidateIndices.size())
                        break;
                    processIndex(candidateIndices.at(pos));
                }
            });
            t->setStackSize(sql::compiler::workerStackBytes);
            workers.push_back(t);
            t->start();
        }
        for (QThread *t : workers) {
            t->wait();
            delete t;
        }
    }

    return summary;
}

} // namespace quesail
