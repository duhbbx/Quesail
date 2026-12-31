#include "quesail/multi_query.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/result_export.hpp"
#include "quesail/sql.hpp"
#include "quesail/session_reconnect.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/sql_policy_guard.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace quesail {
namespace {

bool isCancelled(const Cancellation &a, const Cancellation &b = {}) {
    return (a && a->load()) || (b && b->load());
}

qint64 estimateQueryResultBytes(const QueryResult &result) {
    if (result.cachedBytes > 0)
        return result.cachedBytes;
    qint64 total = 64;
    for (const auto &col : result.columns)
        total += col.size() * 2 + 16;
    for (const auto &row : result.rows) {
        total += 32;
        for (const auto &cell : row) {
            total += 24;
            if (cell.isNull())
                continue;
            switch (cell.userType()) {
            case QMetaType::QString:
                total += cell.toString().size() * 2;
                break;
            case QMetaType::QByteArray:
                total += cell.toByteArray().size();
                break;
            default:
                total += 16;
                break;
            }
        }
    }
    return total;
}

QString formatConversionDiagnostics(const sql::compiler::ConversionResult &conv,
                                    const sql::compiler::SourceBuffer *source) {
    QStringList lines;
    for (const auto &diag : conv.diagnostics) {
        const QString msg = QString::fromStdString(diag.message);
        if (source) {
            const auto pos = source->position(diag.range.begin);
            lines << QStringLiteral("%1:%2 %3").arg(pos.line).arg(pos.byteColumn).arg(msg);
        } else {
            lines << msg;
        }
    }
    return lines.join(QLatin1Char('\n'));
}

bool statementHasWriteOrDdlToken(const QString &statement, DatabaseKind kind) {
    const QByteArray bytes = statement.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
                                scriptDialect(kind));
    QString firstWord;
    bool isWithCte = false;
    int depth = 0;
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        const QString text = QString::fromUtf8(
            bytes.mid(static_cast<int>(tok.begin), static_cast<int>(tok.end - tok.begin)));
        if (tok.kind == sql::TokenKind::Symbol) {
            if (text == QLatin1String("("))
                ++depth;
            else if (text == QLatin1String(")") && depth > 0)
                --depth;
            continue;
        }
        if (tok.kind != sql::TokenKind::Word)
            continue;
        const QString upper = text.toUpper();
        if (firstWord.isEmpty()) {
            firstWord = upper;
            if (firstWord == QLatin1String("WITH")) {
                isWithCte = true;
                continue;
            }
            static const QSet<QString> kReadOnlyVerbs = {
                QStringLiteral("SELECT"),   QStringLiteral("SHOW"),     QStringLiteral("DESCRIBE"),
                QStringLiteral("DESC"),     QStringLiteral("EXPLAIN"),  QStringLiteral("VALUES"),
                QStringLiteral("TABLE"),    QStringLiteral("PRAGMA"),   QStringLiteral("HELP"),
                QStringLiteral("CHECK"),    QStringLiteral("ANALYZE")};
            if (firstWord == QLatin1String("PRAGMA"))
                return statement.contains(QLatin1Char('='));
            return !kReadOnlyVerbs.contains(firstWord);
        }
        if (isWithCte && depth == 0) {
            static const QSet<QString> kCteWriteVerbs = {
                QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
                QStringLiteral("MERGE"),  QStringLiteral("UPSERT"), QStringLiteral("REPLACE")};
            if (kCteWriteVerbs.contains(upper))
                return true;
        }
    }
    return false;
}

QString formatCellForDiff(const QVariant &cell, bool *isNullOut = nullptr, bool *isEmptyStringOut = nullptr) {
    const bool isNull = !cell.isValid() || cell.isNull();
    if (isNullOut)
        *isNullOut = isNull;
    if (isEmptyStringOut)
        *isEmptyStringOut = !isNull && cell.toString().isEmpty();
    if (isNull)
        return QStringLiteral("<NULL>");
    if (cell.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = cell.toByteArray();
        return QStringLiteral("0x%1").arg(QString::fromLatin1(bytes.left(64).toHex()));
    }
    const QString text = cell.toString();
    if (text.isEmpty())
        return QStringLiteral("\"\"");
    return text.size() > 256 ? text.left(256) + QStringLiteral("...") : text;
}

const QueryResult *primaryTabularResult(const MultiQueryTargetOutcome &outcome) {
    for (const auto &r : outcome.results) {
        if (!r.columns.isEmpty())
            return &r;
    }
    return outcome.results.isEmpty() ? nullptr : &outcome.results.front();
}

ConnectionProfile scopedTargetProfile(const ConnectionProfile &authenticatedProfile,
                                      const MultiQueryPreparedTarget &prepared,
                                      const MultiQueryOptions &options) {
    ConnectionProfile connProfile = authenticatedProfile;
    if (!options.readOnlyGuard && prepared.readOnly && prepared.allowReadOnlyWriteOverride)
        connProfile.readOnly = false;
    const auto caps = multiQueryScopeCapabilities(connProfile.driver);
    if (caps.supportsDatabase && !prepared.database.isEmpty()) {
        if (isInterSystems(connProfile.driver)) {
            CatalogNode scopeNode;
            scopeNode.kind = QStringLiteral("database");
            scopeNode.database = prepared.database;
            connProfile = scopeDatabase(connProfile, scopeNode);
        } else {
            connProfile.database = prepared.database;
        }
    }
    return connProfile;
}

MultiQueryTargetOutcome runMultiQueryOnSession(
    Database *db,
    const ConnectionProfile &connProfile,
    const MultiQueryPreparedTarget &prepared,
    const MultiQueryOptions &options,
    const Cancellation &targetCancel,
    const Cancellation &globalCancel,
    const std::shared_ptr<std::atomic<qint64>> &sharedCachedBytes,
    bool reusedSession,
    bool *sessionReusableOut,
    bool *preExecSwitchFailedOut = nullptr) {
    if (sessionReusableOut)
        *sessionReusableOut = false;
    if (preExecSwitchFailedOut)
        *preExecSwitchFailedOut = false;

    MultiQueryTargetOutcome outcome;
    outcome.targetId = prepared.targetId;
    outcome.profileId = prepared.profileId;
    outcome.profileName = prepared.profileName.isEmpty() ? connProfile.name : prepared.profileName;
    outcome.driver = connProfile.driver;
    outcome.database = prepared.database;
    outcome.schema = prepared.schema;
    outcome.executedSql = prepared.resolvedSql;

    QElapsedTimer timer;
    timer.start();
    const Cancellation activeCancel =
        targetCancel ? targetCancel : (globalCancel ? globalCancel : cancellation());
    const auto checkCancelled = [&] {
        if (isCancelled(targetCancel, globalCancel)) {
            activeCancel->store(true);
            return true;
        }
        return activeCancel->load();
    };

    try {
        if (!db)
            throw std::runtime_error(quesail::trText(QStringLiteral("无法建立数据库连接。")).toStdString());
        if (checkCancelled()) {
            outcome.state = MultiQueryTargetState::Cancelled;
            outcome.elapsedMs = timer.elapsed();
            return outcome;
        }

        const auto caps = multiQueryScopeCapabilities(connProfile.driver);
        if (reusedSession && caps.supportsDatabase && !prepared.database.isEmpty() &&
            supportsMultiQueryInSessionDatabaseSwitch(connProfile.driver)) {
            const QString useSql = QStringLiteral("USE %1").arg(quoteIdentifier(prepared.database, connProfile.driver));
            QueryLimits switchLimits;
            switchLimits.maxRows = 1;
            switchLimits.maxBytes = 64 * 1024;
            switchLimits.maxCellBytes = 4 * 1024;
            const QueryResult swRes = db->execute(useSql, switchLimits, activeCancel);
            if (swRes.cancelled || checkCancelled()) {
                outcome.state = MultiQueryTargetState::Cancelled;
                outcome.error = swRes.error.isEmpty()
                    ? quesail::trText(QStringLiteral("执行已取消。"))
                    : swRes.error;
                outcome.elapsedMs = timer.elapsed();
                return outcome;
            }
            if (!swRes.error.isEmpty()) {
                if (preExecSwitchFailedOut)
                    *preExecSwitchFailedOut = true;
                outcome.state = MultiQueryTargetState::Failed;
                outcome.error = quesail::trText(QStringLiteral("切换数据库 `%1` 失败：%2"))
                                    .arg(prepared.database, swRes.error);
                outcome.elapsedMs = timer.elapsed();
                return outcome;
            }
        }

        if (caps.supportsSchema && !prepared.schema.isEmpty()) {
            try {
                ConnectionProfile schemaProfile = connProfile;
                if (!prepared.database.isEmpty())
                    schemaProfile.database = prepared.database;
                applyQuerySchema(*db, schemaProfile, prepared.schema, activeCancel);
            } catch (const std::exception &schemaErr) {
                if (reusedSession && preExecSwitchFailedOut) {
                    *preExecSwitchFailedOut = true;
                    outcome.state = MultiQueryTargetState::Failed;
                    outcome.error = QString::fromUtf8(schemaErr.what());
                    outcome.elapsedMs = timer.elapsed();
                    return outcome;
                }
                outcome.warnings << quesail::trText(QStringLiteral("切换 Schema `%1` 提示：%2"))
                                        .arg(prepared.schema, QString::fromUtf8(schemaErr.what()));
            }
        }

        bool txActive = false;
        bool txFailed = false;
        if (options.perTargetTransaction) {
            try {
                db->setAutoCommit(false);
                db->transaction(TransactionAction::Begin, activeCancel);
                txActive = true;
            } catch (const std::exception &txErr) {
                outcome.warnings << quesail::trText(QStringLiteral("开启单目标事务未生效（将按驱动默认模式执行）：%1"))
                                        .arg(QString::fromUtf8(txErr.what()));
            }
        }

        const QByteArray bytes = prepared.resolvedSql.toUtf8();
        const sql::Dialect lexDialect = scriptDialect(connProfile.driver, connProfile.iotdbTable);
        const auto spans = sql::splitStatements(
            std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
            lexDialect);

        QStringList statements;
        statements.reserve(static_cast<int>(spans.size()));
        for (const auto &span : spans) {
            const auto src = sql::statementSource(
                std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
                span, lexDialect);
            const QString stmt = QString::fromUtf8(src.data(), static_cast<int>(src.size())).trimmed();
            if (!stmt.isEmpty())
                statements << stmt;
        }
        if (statements.isEmpty() && !prepared.resolvedSql.trimmed().isEmpty())
            statements << prepared.resolvedSql.trimmed();

        const int rowLimit = qBound(1, options.maxRowsPerTarget, 100000);
        const qint64 memoryBudget = qMax<qint64>(1024 * 1024, options.maxTotalCachedBytes);
        QueryLimits limits;
        limits.maxRows = rowLimit;
        limits.maxBytes = memoryBudget;
        limits.maxCellBytes = 64 * 1024;

        bool failed = false;
        for (int i = 0; i < statements.size(); ++i) {
            if (checkCancelled()) {
                outcome.state = MultiQueryTargetState::Cancelled;
                break;
            }

            QueryResult res = db->execute(statements.at(i), limits, activeCancel);
            if (res.cancelled || checkCancelled()) {
                outcome.state = MultiQueryTargetState::Cancelled;
                outcome.error = res.error.isEmpty()
                    ? quesail::trText(QStringLiteral("执行已取消。"))
                    : res.error;
                failed = true;
                break;
            }

            if (!res.error.isEmpty()) {
                if (reusedSession && outcome.executedStatements == 0 && preExecSwitchFailedOut) {
                    SessionRetryContext retryCtx;
                    retryCtx.reusedSession = true;
                    retryCtx.cancelled = checkCancelled();
                    retryCtx.readOnlyOperation = isReadOnlySqlStatement(statements.at(i), lexDialect, false);
                    retryCtx.inActiveTransaction = txActive;
                    retryCtx.sessionHealthy = db->healthy();
                    retryCtx.hadPartialOutput = !res.rows.isEmpty();
                    retryCtx.executedStatements = outcome.executedStatements;
                    retryCtx.errorMessage = res.error;
                    if (canTransparentlyRetryAfterDisconnect(retryCtx)) {
                        *preExecSwitchFailedOut = true;
                        outcome.elapsedMs = timer.elapsed();
                        return outcome;
                    }
                }
                outcome.state = MultiQueryTargetState::Failed;
                outcome.error = quesail::trText(QStringLiteral("第 %1 条语句执行失败：%2"))
                                    .arg(i + 1)
                                    .arg(res.error);
                failed = true;
                break;
            }

            const auto appendBoundedResult = [&](QueryResult &itemRes) {
                if (itemRes.truncated)
                    outcome.truncatedByLimit = true;
                qint64 resBytes = estimateQueryResultBytes(itemRes);
                if (sharedCachedBytes) {
                    const qint64 current = sharedCachedBytes->load();
                    if (current + resBytes > memoryBudget && !itemRes.rows.isEmpty()) {
                        const qint64 remaining = qMax<qint64>(0, memoryBudget - current);
                        const qint64 avgRow = qMax<qint64>(64, resBytes / qMax(1, itemRes.rows.size()));
                        const int keepRows = static_cast<int>(qMin<qint64>(itemRes.rows.size(), remaining / avgRow));
                        if (keepRows < itemRes.rows.size()) {
                            itemRes.rows.resize(qMax(0, keepRows));
                            itemRes.truncated = true;
                            outcome.truncatedByMemoryBudget = true;
                        }
                        resBytes = estimateQueryResultBytes(itemRes);
                    }
                    sharedCachedBytes->fetch_add(resBytes);
                }
                itemRes.cachedBytes = resBytes;
                outcome.cachedBytes += resBytes;
                outcome.affectedRows += qMax<qint64>(0, itemRes.affectedRows);
                outcome.totalRows += itemRes.rows.size();
                outcome.results.push_back(itemRes);
            };

            auto extraResults = res.moreResults;
            res.moreResults.clear();
            appendBoundedResult(res);
            for (auto &extra : extraResults)
                appendBoundedResult(extra);

            ++outcome.executedStatements;
        }

        if (txActive) {
            try {
                if (failed || outcome.state == MultiQueryTargetState::Cancelled) {
                    db->transaction(TransactionAction::Rollback, cancellation());
                    outcome.warnings << quesail::trText(QStringLiteral("当前目标事务已回滚。"));
                } else {
                    db->transaction(TransactionAction::Commit, cancellation());
                }
                db->setAutoCommit(true);
            } catch (const std::exception &txEndErr) {
                txFailed = true;
                outcome.warnings << quesail::trText(QStringLiteral("结束事务提示：%1"))
                                        .arg(QString::fromUtf8(txEndErr.what()));
            }
        }

        if (!failed && outcome.state != MultiQueryTargetState::Cancelled)
            outcome.state = MultiQueryTargetState::Succeeded;
        if (outcome.truncatedByMemoryBudget) {
            outcome.warnings << quesail::trText(QStringLiteral("批次总结果缓存已达到内存上限（%1 MB），部分行已截断。"))
                                    .arg(memoryBudget / (1024 * 1024));
        }
        if (sessionReusableOut) {
            *sessionReusableOut = db->healthy() && !failed && !txFailed &&
                !isSessionDisconnectError(outcome.error) &&
                outcome.state == MultiQueryTargetState::Succeeded &&
                !isCancelled(targetCancel, globalCancel);
        }
    } catch (const std::exception &ex) {
        if (reusedSession && outcome.executedStatements == 0 && preExecSwitchFailedOut)
            *preExecSwitchFailedOut = true;
        outcome.state = isCancelled(targetCancel, globalCancel)
            ? MultiQueryTargetState::Cancelled
            : MultiQueryTargetState::Failed;
        outcome.error = QString::fromUtf8(ex.what());
    } catch (...) {
        if (reusedSession && outcome.executedStatements == 0 && preExecSwitchFailedOut)
            *preExecSwitchFailedOut = true;
        outcome.state = MultiQueryTargetState::Failed;
        outcome.error = quesail::trText(QStringLiteral("执行目标时发生未知异常。"));
    }

    outcome.elapsedMs = timer.elapsed();
    return outcome;
}

} // namespace

bool supportsMultiQuerySql(DatabaseKind kind) {
    return !isNonDatabaseConnection(kind) && !isCommandDatabase(kind);
}

MultiQueryScopeCapabilities multiQueryScopeCapabilities(DatabaseKind kind) {
    using K = DatabaseKind;
    if (kind == K::Firebird || kind == K::Access || kind == K::SQLite || usesRemoteSqliteDialect(kind))
        return {false, false};
    if (isInterSystems(kind))
        return {true, true};
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == K::GoldenDb || kind == K::TdSql ||
        kind == K::SelectDb || kind == K::Dolt)
        return {true, false};
    const bool sparkCatalog = usesSparkObjectDialect(kind);
    const bool postgresDbCatalogJdbc =
        kind == K::GaussDb || kind == K::Kingbase || kind == K::UxDb;
    const bool schemaAtRoot = kind != K::Kylin && !sparkCatalog &&
        (usesSchemaAtConnection(kind) || isManualJdbc(kind) ||
         kind == K::DuckDb || kind == K::IvorySql) &&
        !hasGaussDatabaseNode(kind) &&
        kind != K::Snowflake && kind != K::DatabricksSql && !postgresDbCatalogJdbc;
    if (schemaAtRoot)
        return {false, true};
    const bool hasSchema = isSpanner(kind) || kind == K::KwDb || kind == K::Kylin ||
        sparkCatalog || usesNativePostgres(kind) || isTrinoFamily(kind) ||
        kind == K::SQLServer || hasGaussDatabaseNode(kind) || postgresDbCatalogJdbc ||
        kind == K::Snowflake || kind == K::DatabricksSql || isGenericJdbc(kind);
    return {true, hasSchema};
}

QString multiQueryConversionStatusLabel(MultiQueryConversionStatus status) {
    switch (status) {
    case MultiQueryConversionStatus::Direct:
        return quesail::trText(QStringLiteral("直发"));
    case MultiQueryConversionStatus::Equivalent:
        return quesail::trText(QStringLiteral("语义等价"));
    case MultiQueryConversionStatus::Degraded:
        return quesail::trText(QStringLiteral("近似降级"));
    case MultiQueryConversionStatus::ManualRequired:
        return quesail::trText(QStringLiteral("需人工覆写"));
    case MultiQueryConversionStatus::Failed:
        return quesail::trText(QStringLiteral("转换失败"));
    case MultiQueryConversionStatus::Custom:
        return quesail::trText(QStringLiteral("自定义覆写"));
    }
    return {};
}

QString multiQueryTargetStateLabel(MultiQueryTargetState state) {
    switch (state) {
    case MultiQueryTargetState::Pending:
        return quesail::trText(QStringLiteral("待执行"));
    case MultiQueryTargetState::Authenticating:
        return quesail::trText(QStringLiteral("认证中"));
    case MultiQueryTargetState::Connecting:
        return quesail::trText(QStringLiteral("连接中"));
    case MultiQueryTargetState::Running:
        return quesail::trText(QStringLiteral("执行中"));
    case MultiQueryTargetState::Succeeded:
        return quesail::trText(QStringLiteral("成功"));
    case MultiQueryTargetState::Failed:
        return quesail::trText(QStringLiteral("失败"));
    case MultiQueryTargetState::Cancelled:
        return quesail::trText(QStringLiteral("已取消"));
    case MultiQueryTargetState::Skipped:
        return quesail::trText(QStringLiteral("已跳过"));
    }
    return {};
}

QString multiQueryDiffKindLabel(MultiQueryDiffKind kind) {
    switch (kind) {
    case MultiQueryDiffKind::Match:
        return quesail::trText(QStringLiteral("一致"));
    case MultiQueryDiffKind::ValueDiff:
        return quesail::trText(QStringLiteral("值差异"));
    case MultiQueryDiffKind::NullVsEmpty:
        return quesail::trText(QStringLiteral("NULL 与空串差异"));
    case MultiQueryDiffKind::MissingColumn:
        return quesail::trText(QStringLiteral("列缺失"));
    case MultiQueryDiffKind::RowCountDiff:
        return quesail::trText(QStringLiteral("行数差异"));
    }
    return {};
}

bool isMultiQueryWriteOrDdlSql(DatabaseKind kind, const QString &sql) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return false;

    QuerySafetyPolicy policy;
    policy.ddlGuard = DdlGuardMode::Block;
    const auto findings = inspectQuerySafety(kind, trimmed, policy);
    for (const auto &finding : findings) {
        if (finding.risk != QueryRisk::None || !finding.operation.isEmpty() || finding.writeLimit.has_value())
            return true;
    }

    const QByteArray bytes = trimmed.toUtf8();
    const auto spans = sql::splitStatements(
        std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
        scriptDialect(kind));
    if (spans.empty())
        return statementHasWriteOrDdlToken(trimmed, kind);
    for (const auto &span : spans) {
        const auto view = sql::statementSource(
            std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
            span, scriptDialect(kind));
        const QString stmt = QString::fromUtf8(view.data(), static_cast<int>(view.size())).trimmed();
        if (!stmt.isEmpty() && statementHasWriteOrDdlToken(stmt, kind))
            return true;
    }
    return false;
}

MultiQueryPlan prepareMultiQueryPlan(const QString &masterSql,
                                     const QVector<MultiQueryTargetSpec> &targets,
                                     const MultiQueryOptions &options,
                                     const Cancellation &cancel) {
    MultiQueryPlan plan;
    const auto sourceCompilerDialect = compilerDialectFor(options.sourceDialect);
    const auto defaultPolicyRules = defaultEnterpriseSqlPolicyRuleSet();

    for (const auto &spec : targets) {
        if (!spec.enabled)
            continue;
        if (isCancelled(cancel))
            break;

        MultiQueryPreparedTarget item;
        item.targetId = spec.targetId.isEmpty() ? spec.profileId : spec.targetId;
        item.profileId = spec.profileId;
        item.profileName = spec.profileName;
        item.driver = spec.driver;
        item.environment = spec.environment;
        item.readOnly = spec.readOnly;
        item.allowReadOnlyWriteOverride = spec.allowReadOnlyWriteOverride;
        item.database = spec.database.trimmed();
        item.schema = spec.schema.trimmed();
        item.timeoutMs = qBound(1000, spec.timeoutMs, 600000);

        if (!supportsMultiQuerySql(spec.driver)) {
            item.blocked = true;
            item.blockedReason = quesail::trText(QStringLiteral("该连接类型（%1）不支持多连接 SQL 执行。"))
                                     .arg(databaseKindName(spec.driver));
            ++plan.blockedCount;
            plan.targets.push_back(item);
            continue;
        }

        const QString trimmedCustom = spec.customSql.trimmed();
        const QString trimmedMaster = masterSql.trimmed();

        if (spec.sqlMode == MultiQuerySqlMode::CustomOverride && !trimmedCustom.isEmpty()) {
            item.conversionStatus = MultiQueryConversionStatus::Custom;
            item.resolvedSql = spec.customSql;
            item.conversionSummary = quesail::trText(QStringLiteral("使用目标独立覆写 SQL"));
        } else if (trimmedMaster.isEmpty()) {
            item.conversionStatus = MultiQueryConversionStatus::Direct;
            item.blocked = true;
            item.blockedReason = quesail::trText(QStringLiteral("SQL 内容为空，请输入要执行的语句。"));
            ++plan.blockedCount;
            plan.targets.push_back(item);
            continue;
        } else {
            const auto targetCompilerDialect = compilerDialectFor(spec.driver);
            const bool sameSqlDialect =
                (options.sourceDialect == spec.driver) ||
                (sourceCompilerDialect.has_value() && targetCompilerDialect.has_value() &&
                 *sourceCompilerDialect == *targetCompilerDialect &&
                 compilerExtensionFor(options.sourceDialect) == compilerExtensionFor(spec.driver));

            if (!options.autoConvertHeterogeneous || spec.sqlMode == MultiQuerySqlMode::Raw || sameSqlDialect) {
                item.conversionStatus = MultiQueryConversionStatus::Direct;
                item.resolvedSql = masterSql;
                item.conversionSummary = quesail::trText(QStringLiteral("同方言直发或已关闭自动转换"));
            } else if (!sourceCompilerDialect.has_value() || !targetCompilerDialect.has_value()) {
                item.conversionStatus = MultiQueryConversionStatus::Direct;
                item.resolvedSql = masterSql;
                item.conversionSummary = quesail::trText(QStringLiteral("无自动转换规则，按原 SQL 直发"));
                item.conversionNotes << quesail::trText(QStringLiteral("方言 %1 到 %2 暂无离线语法转换器，将按原样下发。"))
                                            .arg(databaseKindName(options.sourceDialect),
                                                 databaseKindName(spec.driver));
            } else {
                sql::compiler::ConversionOptions convOpts;
                convOpts.mode = sql::compiler::ConversionMode::Strict;
                convOpts.language.extension = compilerExtensionFor(options.sourceDialect);
                convOpts.language.limits.sourceBytes = 1024 * 1024;
                convOpts.targetLanguage.emplace();
                convOpts.targetLanguage->extension = compilerExtensionFor(spec.driver);
                convOpts.targetLanguage->limits.sourceBytes = 4 * 1024 * 1024;
                convOpts.generation.maxBytes = 4 * 1024 * 1024;
                convOpts.generation.compactExpressions = true;
                convOpts.allowDamengReadOnlyQuery = true;
                convOpts.enableCanonicalFunctionMatrix = true;
                convOpts.maxModelBytes = 0;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                convOpts.language.shouldStop = [cancel, deadline] {
                    return (cancel && cancel->load()) || std::chrono::steady_clock::now() > deadline;
                };

                const sql::compiler::ConversionResult conv = sql::compiler::convertSql(
                    *sourceCompilerDialect, *targetCompilerDialect,
                    masterSql.toUtf8().toStdString(), convOpts);

                for (const auto &note : conv.notes)
                    item.conversionNotes << QString::fromStdString(note);
                for (const auto &diag : conv.diagnostics)
                    item.conversionDiagnostics << QString::fromStdString(diag.message);

                if (conv.ok() && conv.degradedStatements == 0 && conv.manualStatements == 0) {
                    item.conversionStatus = MultiQueryConversionStatus::Equivalent;
                    item.resolvedSql = QString::fromStdString(conv.sql);
                    item.conversionSummary = quesail::trText(QStringLiteral("已自动转换为 %1 等价语句"))
                                                 .arg(databaseKindName(spec.driver));
                } else if (!conv.sql.empty() && conv.manualStatements == 0 && conv.diagnostics.empty()) {
                    item.conversionStatus = MultiQueryConversionStatus::Degraded;
                    item.resolvedSql = QString::fromStdString(conv.sql);
                    item.conversionSummary = quesail::trText(QStringLiteral("存在 %1 条近似降级语句，请确认"))
                                                 .arg(qulonglong(conv.degradedStatements));
                    if (!options.allowDegradedConversion) {
                        item.blocked = true;
                        item.blockedReason = quesail::trText(QStringLiteral("异构方言转换存在 %1 条近似降级语句，请先预览覆写或勾选「允许近似降级执行」。"))
                                                 .arg(qulonglong(conv.degradedStatements));
                        ++plan.conversionReviewCount;
                    }
                } else if (conv.manualStatements > 0) {
                    item.conversionStatus = MultiQueryConversionStatus::ManualRequired;
                    item.resolvedSql = conv.sql.empty() ? masterSql : QString::fromStdString(conv.sql);
                    item.conversionSummary = quesail::trText(QStringLiteral("需人工覆写 %1 条语句"))
                                                 .arg(qulonglong(conv.manualStatements));
                    item.blocked = true;
                    item.blockedReason = quesail::trText(QStringLiteral("目标方言（%1）存在无法自动等价转换的语法，请在「目标 SQL 预览与覆写」中单独调整。"))
                                             .arg(databaseKindName(spec.driver));
                    ++plan.conversionReviewCount;
                } else {
                    item.conversionStatus = MultiQueryConversionStatus::Failed;
                    item.resolvedSql = masterSql;
                    const QString diagText = formatConversionDiagnostics(conv, nullptr);
                    item.conversionSummary = diagText.isEmpty()
                        ? quesail::trText(QStringLiteral("语法转换失败"))
                        : diagText;
                    item.blocked = true;
                    item.blockedReason = quesail::trText(QStringLiteral("无法自动转换为 %1 方言：%2"))
                                             .arg(databaseKindName(spec.driver), item.conversionSummary);
                    ++plan.conversionReviewCount;
                }
            }
        }

        // Split using each target's own lexical dialect so block delimiters and quoting match the server.
        const QByteArray sqlBytes = item.resolvedSql.toUtf8();
        const sql::Dialect lexDialect = scriptDialect(spec.driver);
        const auto spans = sql::splitStatements(
            std::string_view(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size())),
            lexDialect);
        item.statementCount = static_cast<int>(spans.size());
        if (!item.blocked && item.statementCount <= 0 && !item.resolvedSql.trimmed().isEmpty())
            item.statementCount = 1;
        if (!item.blocked && item.statementCount <= 0) {
            item.blocked = true;
            item.blockedReason = quesail::trText(QStringLiteral("目标 SQL 未包含可执行语句。"));
        }

        item.hasWriteOrDdl = isMultiQueryWriteOrDdlSql(spec.driver, item.resolvedSql);
        const SqlPolicyEvaluation policyEval = evaluateSqlPolicy(
            spec.driver, spec.environment, item.resolvedSql, defaultPolicyRules);
        if (!policyEval.summary.isEmpty())
            item.safetySummary = policyEval.summary;

        if (!item.blocked && item.hasWriteOrDdl) {
            if (options.readOnlyGuard) {
                item.blocked = true;
                item.blockedReason = quesail::trText(QStringLiteral("已开启只读保护，请取消勾选「只读保护」后再执行写入或 DDL 语句。"));
            } else if (spec.readOnly && !spec.allowReadOnlyWriteOverride) {
                item.blocked = true;
                item.blockedReason = quesail::trText(QStringLiteral("该连接配置为只读，请在目标列表中手动开启「允许只读写入」后再执行。"));
            }
        }

        if (!item.blocked && !policyEval.allowed && policyEval.effectiveAction == SqlPolicyAction::Block) {
            item.blocked = true;
            item.blockedReason = policyEval.summary.isEmpty()
                ? quesail::trText(QStringLiteral("命中企业 SQL 安全拦截策略。"))
                : policyEval.summary;
        }

        if (!item.blocked && (item.hasWriteOrDdl || !policyEval.violations.isEmpty()) &&
            spec.environment == ConnectionEnvironment::Production) {
            item.requiresProductionConfirmation = true;
            ++plan.productionWriteCount;
        }

        if (item.blocked)
            ++plan.blockedCount;
        else
            ++plan.runnableCount;

        plan.targets.push_back(item);
    }

    if (targets.isEmpty() || plan.targets.isEmpty())
        plan.warnings << quesail::trText(QStringLiteral("请至少勾选一个数据库目标连接。"));
    return plan;
}

MultiQueryTargetOutcome executeMultiQueryTarget(
    const ConnectionProfile &authenticatedProfile,
    const MultiQueryPreparedTarget &prepared,
    const MultiQueryOptions &options,
    const Cancellation &targetCancel,
    const Cancellation &globalCancel,
    const std::shared_ptr<std::atomic<qint64>> &sharedCachedBytes) {

    if (prepared.blocked) {
        MultiQueryTargetOutcome outcome;
        outcome.targetId = prepared.targetId;
        outcome.profileId = prepared.profileId;
        outcome.profileName = prepared.profileName.isEmpty() ? authenticatedProfile.name : prepared.profileName;
        outcome.driver = authenticatedProfile.driver;
        outcome.database = prepared.database;
        outcome.schema = prepared.schema;
        outcome.executedSql = prepared.resolvedSql;
        outcome.state = MultiQueryTargetState::Skipped;
        outcome.error = prepared.blockedReason;
        return outcome;
    }

    if (isCancelled(targetCancel, globalCancel)) {
        MultiQueryTargetOutcome outcome;
        outcome.targetId = prepared.targetId;
        outcome.profileId = prepared.profileId;
        outcome.profileName = prepared.profileName.isEmpty() ? authenticatedProfile.name : prepared.profileName;
        outcome.driver = authenticatedProfile.driver;
        outcome.database = prepared.database;
        outcome.schema = prepared.schema;
        outcome.executedSql = prepared.resolvedSql;
        outcome.state = MultiQueryTargetState::Cancelled;
        outcome.error = quesail::trText(QStringLiteral("执行前已取消。"));
        return outcome;
    }

    try {
        const ConnectionProfile connProfile = scopedTargetProfile(authenticatedProfile, prepared, options);
        auto db = connectDatabase(connProfile);
        return runMultiQueryOnSession(
            db.get(), connProfile, prepared, options, targetCancel, globalCancel, sharedCachedBytes, false, nullptr);
    } catch (const std::exception &ex) {
        MultiQueryTargetOutcome outcome;
        outcome.targetId = prepared.targetId;
        outcome.profileId = prepared.profileId;
        outcome.profileName = prepared.profileName.isEmpty() ? authenticatedProfile.name : prepared.profileName;
        outcome.driver = authenticatedProfile.driver;
        outcome.database = prepared.database;
        outcome.schema = prepared.schema;
        outcome.executedSql = prepared.resolvedSql;
        outcome.state = isCancelled(targetCancel, globalCancel)
            ? MultiQueryTargetState::Cancelled
            : MultiQueryTargetState::Failed;
        outcome.error = QString::fromUtf8(ex.what());
        return outcome;
    } catch (...) {
        MultiQueryTargetOutcome outcome;
        outcome.targetId = prepared.targetId;
        outcome.profileId = prepared.profileId;
        outcome.profileName = prepared.profileName.isEmpty() ? authenticatedProfile.name : prepared.profileName;
        outcome.driver = authenticatedProfile.driver;
        outcome.database = prepared.database;
        outcome.schema = prepared.schema;
        outcome.executedSql = prepared.resolvedSql;
        outcome.state = MultiQueryTargetState::Failed;
        outcome.error = quesail::trText(QStringLiteral("执行目标时发生未知异常。"));
        return outcome;
    }
}

QVector<MultiQueryTargetOutcome> executeMultiQueryBatch(
    const QVector<ConnectionProfile> &authenticatedProfiles,
    const MultiQueryPlan &plan,
    const MultiQueryOptions &options,
    const Cancellation &globalCancel,
    const std::function<void(const QString &targetId, MultiQueryTargetState state)> &onStateChanged,
    const std::function<void(const MultiQueryTargetOutcome &outcome)> &onTargetCompleted,
    const QVector<Cancellation> &perTargetCancellations) {

    const int count = plan.targets.size();
    QVector<MultiQueryTargetOutcome> outcomes(count);
    if (count == 0)
        return outcomes;

    QHash<QString, ConnectionProfile> profileMap;
    profileMap.reserve(authenticatedProfiles.size());
    for (const auto &p : authenticatedProfiles)
        profileMap.insert(p.id, p);

    const auto sharedCachedBytes = std::make_shared<std::atomic<qint64>>(0);
    const Cancellation effectiveGlobalCancel = globalCancel ? globalCancel : cancellation();
    const int maxWorkers = qBound(1, qMin(options.maxConcurrency, count), 16);
    const int perConnCap = qBound(1, options.maxConcurrencyPerConnection, maxWorkers);

    std::mutex schedMutex;
    std::condition_variable schedCv;
    QVector<int> pending;
    pending.reserve(count);
    for (int i = 0; i < count; ++i)
        pending.push_back(i);
    QHash<QString, int> activeByProfile;
    int totalActive = 0;

    std::mutex poolMutex;
    std::map<QString, std::vector<std::unique_ptr<Database>>> idleSessions;

    class BatchWorkerThread final : public QThread {
    public:
        explicit BatchWorkerThread(std::function<void()> fn) : fn_(std::move(fn)) {
            setStackSize(sql::compiler::workerStackBytes);
        }
        void joinAndSync() {
            wait();
            std::lock_guard<std::mutex> lk(doneMu_);
            (void)done_;
        }
    protected:
        void run() override {
            struct DoneSignal {
                std::mutex &mu;
                bool &done;
                ~DoneSignal() {
                    std::lock_guard<std::mutex> lk(mu);
                    done = true;
                }
            } signal{doneMu_, done_};
            fn_();
        }
    private:
        std::function<void()> fn_;
        std::mutex doneMu_;
        bool done_ = false;
    };

    const auto finalizeImmediate = [&](int idx, MultiQueryTargetState state, const QString &errText) {
        const auto &prepared = plan.targets.at(idx);
        MultiQueryTargetOutcome item;
        item.targetId = prepared.targetId;
        item.profileId = prepared.profileId;
        item.profileName = prepared.profileName;
        item.driver = prepared.driver;
        item.database = prepared.database;
        item.schema = prepared.schema;
        item.executedSql = prepared.resolvedSql;
        item.state = state;
        item.error = errText;
        outcomes[idx] = item;
        if (onStateChanged)
            onStateChanged(prepared.targetId, state);
        if (onTargetCompleted)
            onTargetCompleted(item);
    };

    const auto runWorker = [&] {
        for (;;) {
            int idx = -1;
            bool immediateDone = false;
            QString heldProfileId;

            {
                std::unique_lock<std::mutex> lock(schedMutex);
                for (;;) {
                    if (pending.isEmpty())
                        return;
                    // Fast-finalize blocked, cancelled, or unauthenticated entries without taking a slot.
                    for (int p = 0; p < pending.size(); ++p) {
                        const int cand = pending.at(p);
                        const auto &prepared = plan.targets.at(cand);
                        const Cancellation tc =
                            cand < perTargetCancellations.size() ? perTargetCancellations.at(cand) : Cancellation{};
                        if (prepared.blocked || isCancelled(tc, effectiveGlobalCancel) ||
                            !profileMap.contains(prepared.profileId)) {
                            idx = cand;
                            pending.removeAt(p);
                            immediateDone = true;
                            break;
                        }
                        if (activeByProfile.value(prepared.profileId) < perConnCap) {
                            idx = cand;
                            pending.removeAt(p);
                            heldProfileId = prepared.profileId;
                            activeByProfile[heldProfileId] = activeByProfile.value(heldProfileId) + 1;
                            ++totalActive;
                            break;
                        }
                    }
                    if (idx >= 0)
                        break;
                    if (totalActive == 0) {
                        idx = pending.takeFirst();
                        heldProfileId = plan.targets.at(idx).profileId;
                        activeByProfile[heldProfileId] = activeByProfile.value(heldProfileId) + 1;
                        ++totalActive;
                        break;
                    }
                    schedCv.wait(lock);
                }
            }

            const auto &prepared = plan.targets.at(idx);
            const Cancellation targetCancel =
                idx < perTargetCancellations.size() ? perTargetCancellations.at(idx) : Cancellation{};

            if (immediateDone) {
                if (prepared.blocked)
                    finalizeImmediate(idx, MultiQueryTargetState::Skipped, prepared.blockedReason);
                else if (isCancelled(targetCancel, effectiveGlobalCancel))
                    finalizeImmediate(idx, MultiQueryTargetState::Cancelled,
                                      quesail::trText(QStringLiteral("已取消或跳过。")));
                else
                    finalizeImmediate(idx, MultiQueryTargetState::Skipped,
                                      quesail::trText(QStringLiteral("未找到连接配置或未完成认证，已跳过。")));
                continue;
            }

            if (onStateChanged)
                onStateChanged(prepared.targetId, MultiQueryTargetState::Running);

            MultiQueryTargetOutcome outcome;
            const auto &authProfile = profileMap.value(prepared.profileId);
            const QString reuseKey = multiQuerySessionReuseKey(authProfile, prepared, options);
            std::unique_ptr<Database> pooledDb;
            if (!reuseKey.isEmpty()) {
                std::lock_guard<std::mutex> pLock(poolMutex);
                auto it = idleSessions.find(reuseKey);
                while (it != idleSessions.end() && !it->second.empty()) {
                    auto cand = std::move(it->second.back());
                    it->second.pop_back();
                    if (cand && cand->healthy()) {
                        pooledDb = std::move(cand);
                        break;
                    }
                }
            }

            bool reusable = false;
            bool switchFailed = false;
            const ConnectionProfile connProfile = scopedTargetProfile(authProfile, prepared, options);
            try {
                if (pooledDb) {
                    outcome = runMultiQueryOnSession(
                        pooledDb.get(), connProfile, prepared, options, targetCancel,
                        effectiveGlobalCancel, sharedCachedBytes, true, &reusable, &switchFailed);
                    if (switchFailed && !isCancelled(targetCancel, effectiveGlobalCancel)) {
                        pooledDb.reset();
                        auto freshDb = connectDatabase(connProfile);
                        outcome = runMultiQueryOnSession(
                            freshDb.get(), connProfile, prepared, options, targetCancel,
                            effectiveGlobalCancel, sharedCachedBytes, false, &reusable, nullptr);
                        pooledDb = std::move(freshDb);
                    }
                } else {
                    auto freshDb = connectDatabase(connProfile);
                    outcome = runMultiQueryOnSession(
                        freshDb.get(), connProfile, prepared, options, targetCancel,
                        effectiveGlobalCancel, sharedCachedBytes, false, &reusable, nullptr);
                    pooledDb = std::move(freshDb);
                }
            } catch (const std::exception &ex) {
                outcome.targetId = prepared.targetId;
                outcome.profileId = prepared.profileId;
                outcome.profileName = prepared.profileName;
                outcome.driver = authProfile.driver;
                outcome.database = prepared.database;
                outcome.schema = prepared.schema;
                outcome.executedSql = prepared.resolvedSql;
                outcome.state = isCancelled(targetCancel, effectiveGlobalCancel)
                    ? MultiQueryTargetState::Cancelled
                    : MultiQueryTargetState::Failed;
                outcome.error = QString::fromUtf8(ex.what());
                reusable = false;
            } catch (...) {
                outcome.targetId = prepared.targetId;
                outcome.profileId = prepared.profileId;
                outcome.profileName = prepared.profileName;
                outcome.driver = authProfile.driver;
                outcome.database = prepared.database;
                outcome.schema = prepared.schema;
                outcome.executedSql = prepared.resolvedSql;
                outcome.state = MultiQueryTargetState::Failed;
                outcome.error = quesail::trText(QStringLiteral("执行目标时发生未知异常。"));
                reusable = false;
            }

            if (reusable && pooledDb && !reuseKey.isEmpty()) {
                std::lock_guard<std::mutex> pLock(poolMutex);
                idleSessions[reuseKey].push_back(std::move(pooledDb));
            } else {
                pooledDb.reset();
            }

            outcomes[idx] = outcome;

            if (options.failurePolicy == MultiQueryFailurePolicy::FailFast &&
                outcome.state == MultiQueryTargetState::Failed) {
                effectiveGlobalCancel->store(true);
                for (const auto &c : perTargetCancellations) {
                    if (c)
                        c->store(true);
                }
            }

            if (onStateChanged)
                onStateChanged(prepared.targetId, outcome.state);
            if (onTargetCompleted)
                onTargetCompleted(outcome);

            {
                std::lock_guard<std::mutex> lock(schedMutex);
                const int remain = activeByProfile.value(heldProfileId) - 1;
                if (remain <= 0)
                    activeByProfile.remove(heldProfileId);
                else
                    activeByProfile[heldProfileId] = remain;
                --totalActive;
            }
            schedCv.notify_all();
        }
    };

    std::vector<std::unique_ptr<BatchWorkerThread>> threads;
    threads.reserve(static_cast<std::size_t>(maxWorkers));
    for (int w = 0; w < maxWorkers; ++w) {
        auto thread = std::make_unique<BatchWorkerThread>(runWorker);
        thread->start();
        threads.push_back(std::move(thread));
    }
    for (auto &thread : threads)
        thread->joinAndSync();

    return outcomes;
}

QueryResult buildUnifiedMultiQueryResult(const QVector<MultiQueryTargetOutcome> &outcomes,
                                         bool caseInsensitiveColumns,
                                         int maxTotalRows) {
    QueryResult unified;
    unified.title = quesail::trText(QStringLiteral("多连接聚合结果"));
    const int rowCap = qBound(1, maxTotalRows, 200000);

    unified.columns << QStringLiteral("_connection")
                    << QStringLiteral("_driver")
                    << QStringLiteral("_database");
    unified.columnTypes << QStringLiteral("TEXT")
                        << QStringLiteral("TEXT")
                        << QStringLiteral("TEXT");

    QHash<QString, int> colMap;
    const auto columnKey = [caseInsensitiveColumns](const QString &col) {
        return caseInsensitiveColumns ? col.toCaseFolded() : col;
    };

    for (const auto &outcome : outcomes) {
        if (outcome.state != MultiQueryTargetState::Succeeded)
            continue;
        for (const auto &res : outcome.results) {
            if (res.columns.isEmpty())
                continue;
            for (int c = 0; c < res.columns.size(); ++c) {
                const QString &colName = res.columns.at(c);
                const QString key = columnKey(colName);
                if (!colMap.contains(key)) {
                    const int newIndex = unified.columns.size();
                    colMap.insert(key, newIndex);
                    unified.columns << colName;
                    unified.columnTypes << res.columnTypes.value(c);
                }
            }
        }
    }

    const int totalCols = unified.columns.size();
    if (totalCols <= 3)
        return unified;

    for (const auto &outcome : outcomes) {
        if (outcome.state != MultiQueryTargetState::Succeeded)
            continue;
        const QString driverLabel = databaseKindName(outcome.driver);
        const QString dbLabel = !outcome.schema.isEmpty() && !outcome.database.isEmpty()
            ? (outcome.database + QLatin1Char('.') + outcome.schema)
            : (!outcome.database.isEmpty() ? outcome.database : outcome.schema);

        for (const auto &res : outcome.results) {
            if (res.columns.isEmpty())
                continue;
            QVector<int> colMapping(res.columns.size(), -1);
            for (int c = 0; c < res.columns.size(); ++c)
                colMapping[c] = colMap.value(columnKey(res.columns.at(c)), -1);

            for (const auto &srcRow : res.rows) {
                if (unified.rows.size() >= rowCap) {
                    unified.truncated = true;
                    return unified;
                }
                QVector<QVariant> row(totalCols);
                row[0] = outcome.profileName;
                row[1] = driverLabel;
                row[2] = dbLabel;
                for (int c = 0; c < colMapping.size() && c < srcRow.size(); ++c) {
                    const int dstIdx = colMapping.at(c);
                    if (dstIdx >= 3)
                        row[dstIdx] = srcRow.at(c);
                }
                unified.rows.push_back(std::move(row));
            }
        }
    }

    return unified;
}

MultiQueryDiffSummary buildMultiQueryDiff(const QVector<MultiQueryTargetOutcome> &outcomes,
                                          const QString &baselineTargetId,
                                          bool caseInsensitiveColumns,
                                          int maxDiffEntriesPerTarget) {
    MultiQueryDiffSummary summary;
    const MultiQueryTargetOutcome *baseline = nullptr;
    const QueryResult *baselineRes = nullptr;

    if (!baselineTargetId.isEmpty()) {
        for (const auto &o : outcomes) {
            if (o.targetId == baselineTargetId && o.state == MultiQueryTargetState::Succeeded) {
                if (const auto *r = primaryTabularResult(o); r && !r->columns.isEmpty()) {
                    baseline = &o;
                    baselineRes = r;
                    break;
                }
            }
        }
    }
    if (!baseline) {
        for (const auto &o : outcomes) {
            if (o.state != MultiQueryTargetState::Succeeded)
                continue;
            if (const auto *r = primaryTabularResult(o); r && !r->columns.isEmpty()) {
                baseline = &o;
                baselineRes = r;
                break;
            }
        }
    }

    if (!baseline || !baselineRes)
        return summary;

    summary.valid = true;
    summary.baselineTargetId = baseline->targetId;
    summary.baselineName = multiQueryTargetDisplayName(
        baseline->profileName, baseline->database, baseline->schema);

    const auto keyOf = [caseInsensitiveColumns](const QString &col) {
        return caseInsensitiveColumns ? col.toCaseFolded() : col;
    };

    QHash<QString, int> baseColIndex;
    for (int c = 0; c < baselineRes->columns.size(); ++c) {
        const QString k = keyOf(baselineRes->columns.at(c));
        if (!baseColIndex.contains(k))
            baseColIndex.insert(k, c);
    }

    const int maxSamples = qBound(1, maxDiffEntriesPerTarget, 2000);

    for (const auto &o : outcomes) {
        MultiQueryDiffTargetSummary item;
        item.targetId = o.targetId;
        item.profileName = o.profileName;
        item.driver = o.driver;
        item.database = o.database;
        item.schema = o.schema;
        item.isBaseline = (o.targetId == baseline->targetId);
        item.baselineRows = baselineRes->rows.size();

        if (o.state != MultiQueryTargetState::Succeeded) {
            item.comparable = false;
            item.statusNote = o.error.isEmpty() ? multiQueryTargetStateLabel(o.state) : o.error;
            summary.targets.push_back(item);
            continue;
        }

        const QueryResult *res = primaryTabularResult(o);
        if (!res || res->columns.isEmpty()) {
            item.comparable = false;
            item.statusNote = quesail::trText(QStringLiteral("无表格结果集"));
            summary.targets.push_back(item);
            continue;
        }

        item.comparable = true;
        item.targetRows = res->rows.size();
        ++summary.comparedTargets;

        if (item.isBaseline) {
            item.statusNote = quesail::trText(QStringLiteral("基准目标"));
            ++summary.matchingTargets;
            summary.targets.push_back(item);
            continue;
        }

        QHash<QString, int> targetColIndex;
        for (int c = 0; c < res->columns.size(); ++c) {
            const QString k = keyOf(res->columns.at(c));
            if (!targetColIndex.contains(k))
                targetColIndex.insert(k, c);
            if (!baseColIndex.contains(k))
                item.extraColumns << res->columns.at(c);
        }

        for (int bc = 0; bc < baselineRes->columns.size(); ++bc) {
            const QString &bCol = baselineRes->columns.at(bc);
            if (!targetColIndex.contains(keyOf(bCol))) {
                item.missingColumns << bCol;
                if (item.samples.size() < maxSamples) {
                    MultiQueryDiffEntry entry;
                    entry.columnName = bCol;
                    entry.kind = MultiQueryDiffKind::MissingColumn;
                    entry.baselineValue = bCol;
                    entry.targetValue = quesail::trText(QStringLiteral("缺少列"));
                    item.samples.push_back(entry);
                }
            }
        }

        if (baselineRes->rows.size() != res->rows.size() && item.samples.size() < maxSamples) {
            MultiQueryDiffEntry entry;
            entry.rowIndex = qMin(baselineRes->rows.size(), res->rows.size());
            entry.columnName = QStringLiteral("_row_count");
            entry.baselineValue = QString::number(baselineRes->rows.size());
            entry.targetValue = QString::number(res->rows.size());
            entry.kind = MultiQueryDiffKind::RowCountDiff;
            item.samples.push_back(entry);
        }

        const int commonRows = qMin(baselineRes->rows.size(), res->rows.size());
        for (int r = 0; r < commonRows; ++r) {
            const auto &bRow = baselineRes->rows.at(r);
            const auto &tRow = res->rows.at(r);
            for (int bc = 0; bc < baselineRes->columns.size(); ++bc) {
                const QString &colName = baselineRes->columns.at(bc);
                const int tc = targetColIndex.value(keyOf(colName), -1);
                if (tc < 0)
                    continue;
                const QVariant bVar = bRow.value(bc);
                const QVariant tVar = tRow.value(tc);
                bool bNull = false, bEmpty = false, tNull = false, tEmpty = false;
                const QString bText = formatCellForDiff(bVar, &bNull, &bEmpty);
                const QString tText = formatCellForDiff(tVar, &tNull, &tEmpty);
                if (bNull && tNull)
                    continue;
                if (!bNull && !tNull && bVar == tVar)
                    continue;
                if (!bNull && !tNull && bVar.toString() == tVar.toString())
                    continue;

                ++item.differingCells;
                const bool nullVsEmpty = (bNull && tEmpty) || (tNull && bEmpty);
                if (nullVsEmpty)
                    ++item.nullVsEmptyCells;

                if (item.samples.size() < maxSamples) {
                    MultiQueryDiffEntry entry;
                    entry.rowIndex = r;
                    entry.columnName = colName;
                    entry.baselineValue = bText;
                    entry.targetValue = tText;
                    entry.kind = nullVsEmpty ? MultiQueryDiffKind::NullVsEmpty : MultiQueryDiffKind::ValueDiff;
                    item.samples.push_back(entry);
                }
            }
        }

        const bool same = item.missingColumns.isEmpty() && item.extraColumns.isEmpty() &&
                          item.baselineRows == item.targetRows && item.differingCells == 0;
        if (same) {
            item.statusNote = quesail::trText(QStringLiteral("完全一致"));
            ++summary.matchingTargets;
        } else {
            item.statusNote = quesail::trText(QStringLiteral("发现 %1 处差异")).arg(
                item.differingCells + item.missingColumns.size() +
                (item.baselineRows != item.targetRows ? 1 : 0));
            ++summary.differingTargets;
        }
        summary.targets.push_back(item);
    }

    return summary;
}

QVector<XlsxSheetData> buildMultiQueryXlsxSheets(const QVector<MultiQueryTargetOutcome> &outcomes,
                                                 const QueryResult &unifiedResult,
                                                 const MultiQueryDiffSummary &diffSummary) {
    QVector<XlsxSheetData> sheets;
    QSet<QString> usedLower;

    XlsxSheetData summarySheet;
    summarySheet.name = sanitizeXlsxSheetName(quesail::trText(QStringLiteral("执行总览")), usedLower);
    summarySheet.columns = QStringList{
        quesail::trText(QStringLiteral("连接名称")),
        quesail::trText(QStringLiteral("数据库类型")),
        quesail::trText(QStringLiteral("数据库")),
        QStringLiteral("Schema"),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("耗时(ms)")),
        quesail::trText(QStringLiteral("返回行数")),
        quesail::trText(QStringLiteral("影响行数")),
        quesail::trText(QStringLiteral("错误信息"))};
    for (const auto &o : outcomes) {
        summarySheet.rows.push_back({
            o.profileName,
            databaseKindName(o.driver),
            o.database,
            o.schema,
            multiQueryTargetStateLabel(o.state),
            o.elapsedMs,
            o.totalRows,
            o.affectedRows,
            o.error});
    }
    sheets.push_back(std::move(summarySheet));

    if (!unifiedResult.columns.isEmpty()) {
        XlsxSheetData unifiedSheet;
        unifiedSheet.name = sanitizeXlsxSheetName(quesail::trText(QStringLiteral("聚合结果")), usedLower);
        unifiedSheet.columns = unifiedResult.columns;
        unifiedSheet.rows = unifiedResult.rows;
        sheets.push_back(std::move(unifiedSheet));
    }

    if (diffSummary.valid) {
        XlsxSheetData diffSheet;
        diffSheet.name = sanitizeXlsxSheetName(quesail::trText(QStringLiteral("结果对比")), usedLower);
        diffSheet.columns = QStringList{
            quesail::trText(QStringLiteral("连接名称")),
            quesail::trText(QStringLiteral("数据库类型")),
            quesail::trText(QStringLiteral("对比状态")),
            quesail::trText(QStringLiteral("基准行数")),
            quesail::trText(QStringLiteral("目标行数")),
            quesail::trText(QStringLiteral("差异单元格数")),
            quesail::trText(QStringLiteral("NULL/空串差异"))};
        for (const auto &t : diffSummary.targets) {
            diffSheet.rows.push_back({
                multiQueryTargetDisplayName(t.profileName, t.database, t.schema),
                databaseKindName(t.driver),
                t.statusNote,
                t.baselineRows,
                t.targetRows,
                t.differingCells,
                t.nullVsEmptyCells});
        }
        sheets.push_back(std::move(diffSheet));
    }

    for (const auto &o : outcomes) {
        if (o.state != MultiQueryTargetState::Succeeded)
            continue;
        const QueryResult *res = primaryTabularResult(o);
        if (!res || res->columns.isEmpty())
            continue;
        XlsxSheetData targetSheet;
        targetSheet.name = sanitizeXlsxSheetName(
            multiQueryTargetDisplayName(o.profileName, o.database, o.schema), usedLower);
        targetSheet.columns = res->columns;
        targetSheet.rows = res->rows;
        sheets.push_back(std::move(targetSheet));
    }

    return sheets;
}

} // namespace quesail
