// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/query_instrumentation.hpp"

#include "quesail/chrome_trace.hpp"
#include "quesail/database.hpp"
#include "quesail/fault_injection.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_cursor_paging.hpp"
#include "quesail/types.hpp"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QUuid>
#include <QVariantMap>
#include <chrono>
#include <stdexcept>

namespace quesail {
namespace {

QString sanitizeCommentValue(const QString &raw) {
    QString clean = raw.trimmed();
    clean.replace(QStringLiteral("*/"), QStringLiteral(""));
    clean.replace(QStringLiteral("/*"), QStringLiteral(""));
    clean.replace(QStringLiteral("--"), QStringLiteral("-"));
    clean.replace(QLatin1Char('\r'), QLatin1Char(' '));
    clean.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (int(clean.size()) > 96)
        clean = clean.left(96);
    const QByteArray encoded = clean.toUtf8().toPercentEncoding("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~");
    return QString::fromLatin1(encoded);
}

QString formatMsOrUs(qint64 us) {
    if (us < 1000)
        return QStringLiteral("%1us").arg(us);
    return QStringLiteral("%1ms").arg(QString::number(static_cast<double>(us) / 1000.0, 'f', us < 10000 ? 2 : 1));
}

bool isValidLowerHex(const QString &value, int expectedLen) {
    if (int(value.size()) != expectedLen)
        return false;
    bool allZero = true;
    for (int i = 0; i < expectedLen; ++i) {
        const QChar ch = value.at(i);
        const bool isHex = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) ||
                           (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'));
        if (!isHex)
            return false;
        if (ch != QLatin1Char('0'))
            allZero = false;
    }
    return !allZero;
}

int trailingSemicolonOffset(const QString &sql) {
    int i = int(sql.size()) - 1;
    while (i >= 0 && sql.at(i).isSpace())
        --i;
    if (i >= 0 && sql.at(i) == QLatin1Char(';'))
        return i;
    return -1;
}

QString makeNonZeroHex(int length) {
    QString hex;
    hex.reserve(length);
    while (int(hex.size()) < length)
        hex += QUuid::createUuid().toString(QUuid::Id128).toLower();
    hex = hex.left(length);
    bool allZero = true;
    for (int i = 0; i < int(hex.size()); ++i) {
        if (hex.at(i) != QLatin1Char('0')) {
            allZero = false;
            break;
        }
    }
    if (allZero)
        hex[length - 1] = QLatin1Char('1');
    return hex;
}

} // namespace

QString QueryStageTimings::formatCompactSummary() const {
    if (!hasAnyStage())
        return QString();
    QStringList parts;
    if (connectUs >= 0) {
        parts << (sessionReused
                      ? quesail::trText(QStringLiteral("复用连接 %1")).arg(formatMsOrUs(connectUs))
                      : quesail::trText(QStringLiteral("建连 %1")).arg(formatMsOrUs(connectUs)));
    }
    if (prepareUs >= 0)
        parts << quesail::trText(QStringLiteral("准备 %1")).arg(formatMsOrUs(prepareUs));
    if (executeUs >= 0)
        parts << quesail::trText(QStringLiteral("执行 %1")).arg(formatMsOrUs(executeUs));
    if (firstRowUs >= 0)
        parts << quesail::trText(QStringLiteral("首行 %1")).arg(formatMsOrUs(firstRowUs));
    if (fetchUs >= 0)
        parts << quesail::trText(QStringLiteral("拉取 %1")).arg(formatMsOrUs(fetchUs));
    if (decodeUs >= 0)
        parts << quesail::trText(QStringLiteral("解码 %1")).arg(formatMsOrUs(decodeUs));
    return parts.join(QStringLiteral(" · "));
}

bool isSqlTraceContextEnvEnabled() {
    return qEnvironmentVariableIntValue("QUESAIL_SQL_TRACE_CONTEXT") != 0;
}

QString generateW3cTraceId() {
    return makeNonZeroHex(32);
}

QString generateW3cSpanId() {
    return makeNonZeroHex(16);
}

SqlTraceInjectionResult injectSqlTraceComment(const QString &sql,
                                                DatabaseKind driver,
                                                const SqlTraceContextConfig &config) {
    SqlTraceInjectionResult out;
    out.sql = sql;
    if (!config.enabled)
        return out;
    if (isCommandDatabase(driver) || isRedisFamily(driver))
        return out;
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return out;

    const QString traceId = isValidLowerHex(config.traceId.toLower(), 32)
                                ? config.traceId.toLower()
                                : generateW3cTraceId();
    const QString spanId = isValidLowerHex(config.spanId.toLower(), 16)
                               ? config.spanId.toLower()
                               : generateW3cSpanId();
    const QString traceparent = QStringLiteral("00-%1-%2-01").arg(traceId, spanId);

    QStringList kv;
    const QString app = config.application.trimmed().isEmpty()
                            ? QStringLiteral("quesail")
                            : config.application.trimmed();
    kv << QStringLiteral("application='%1'").arg(sanitizeCommentValue(app));
    if (!config.connectionName.trimmed().isEmpty())
        kv << QStringLiteral("conn='%1'").arg(sanitizeCommentValue(config.connectionName));
    if (!config.tabLabel.trimmed().isEmpty())
        kv << QStringLiteral("tab='%1'").arg(sanitizeCommentValue(config.tabLabel));
    if (config.includeTraceparent)
        kv << QStringLiteral("traceparent='%1'").arg(traceparent);

    // Place the SQLCommenter comment right before any trailing ';' (never before leading /*+ ... */ hints).
    const QString comment = QStringLiteral("/*") + kv.join(QStringLiteral(",")) + QStringLiteral("*/");
    const int semi = trailingSemicolonOffset(sql);
    if (semi >= 0) {
        const QString before = sql.left(semi);
        const QString after = sql.mid(semi);
        const bool needsSpace = !before.isEmpty() && !before.at(int(before.size()) - 1).isSpace();
        out.sql = before + (needsSpace ? QStringLiteral(" ") : QString()) + comment + after;
    } else {
        const bool needsSpace = !sql.isEmpty() && !sql.at(int(sql.size()) - 1).isSpace();
        out.sql = sql + (needsSpace ? QStringLiteral(" ") : QString()) + comment;
    }
    out.traceId = traceId;
    out.spanId = spanId;
    out.traceparent = traceparent;
    out.injected = true;
    return out;
}

QueryResult executeStatementInstrumented(
    Database &db,
    const ConnectionProfile &profile,
    const QString &sqlText,
    const BoundQueryStatement *bound,
    bool isCompound,
    bool usePreview,
    bool useCursorPaging,
    const QueryLimits &limits,
    const QByteArray &pageCursor,
    const Cancellation &cancel,
    const std::function<void(const QueryResult &)> &preview,
    const std::function<void(const QueryResult &)> &flushPreview,
    const SqlTraceContextConfig *traceConfig,
    qint64 connectUs,
    bool sessionReused) {
    const qint64 spanStartUs = chromeTraceNowUs();
    QElapsedTimer totalTimer;
    totalTimer.start();

    QueryStageTimings stages;
    stages.connectUs = connectUs;
    stages.sessionReused = sessionReused;

    const FaultHit hit = evaluateFaultPoint("query.before_execute", cancel);
    if (hit.triggered()) {
        if (hit.action == FaultAction::Cancel) {
            QueryResult res;
            res.cancelled = true;
            stages.totalUs = qMax<qint64>(0, totalTimer.nsecsElapsed() / 1000);
            res.stageTimings = stages;
            res.elapsedMs = totalTimer.elapsed();
            return res;
        }
        if (hit.action == FaultAction::FailWithError || hit.action == FaultAction::ReturnBusy) {
            throw std::runtime_error(
                hit.errorMessage.isEmpty()
                    ? std::string("Injected fault at query.before_execute")
                    : hit.errorMessage.toStdString());
        }
    }

    QElapsedTimer prepTimer;
    prepTimer.start();
    QString effectiveSql = bound ? bound->sql : sqlText;
    QString traceId;
    QString traceparent;
    SqlTraceContextConfig effectiveCfg;
    if (traceConfig) {
        effectiveCfg = *traceConfig;
    } else if (isSqlTraceContextEnvEnabled()) {
        effectiveCfg.enabled = true;
        effectiveCfg.connectionName = profile.name;
    }
    if (effectiveCfg.enabled && !isCompound) {
        const auto injected = injectSqlTraceComment(effectiveSql, profile.driver, effectiveCfg);
        if (injected.injected) {
            effectiveSql = injected.sql;
            traceId = injected.traceId;
            traceparent = injected.traceparent;
        }
    }
    stages.prepareUs = qMax<qint64>(0, prepTimer.nsecsElapsed() / 1000);

    qint64 firstRowUs = -1;
    std::function<void(const QueryResult &)> wrappedPreview;
    if (usePreview && preview) {
        wrappedPreview = [&](const QueryResult &chunk) {
            if (firstRowUs < 0 && !chunk.rows.isEmpty())
                firstRowUs = qMax<qint64>(0, totalTimer.nsecsElapsed() / 1000);
            preview(chunk);
        };
    }

    QElapsedTimer execTimer;
    execTimer.start();
    QueryResult result;
    if (wrappedPreview) {
        result = db.executeWithPreview(
            effectiveSql, bound ? &bound->values : nullptr, limits, cancel, wrappedPreview);
        if (flushPreview && result.error.isEmpty() && !result.cancelled)
            flushPreview(result);
    } else if (useCursorPaging) {
        result = executeWithCursorPaging(
            db, profile, effectiveSql,
            bound ? bound->values : QVector<QVariant>(),
            limits, pageCursor, cancel);
    } else if (bound) {
        result = isCompound
                     ? db.executeDefinition(effectiveSql, limits, cancel, bound->values)
                     : db.executeBound(effectiveSql, bound->values, limits, cancel);
    } else {
        result = isCompound
                     ? db.executeDefinition(effectiveSql, limits, cancel)
                     : db.execute(effectiveSql, limits, cancel);
    }
    const qint64 execWallUs = qMax<qint64>(0, execTimer.nsecsElapsed() / 1000);

    if (firstRowUs >= 0) {
        stages.firstRowUs = firstRowUs;
        stages.executeUs = qMax<qint64>(0, firstRowUs - stages.prepareUs);
        stages.fetchUs = qMax<qint64>(0, execWallUs - stages.executeUs);
    } else if (!result.rows.isEmpty()) {
        stages.executeUs = execWallUs;
        stages.firstRowUs = stages.prepareUs + execWallUs;
        stages.fetchUs = 0;
    } else {
        stages.executeUs = execWallUs;
    }

    QElapsedTimer postTimer;
    postTimer.start();
    stages.decodeUs = qMax<qint64>(0, postTimer.nsecsElapsed() / 1000);
    stages.totalUs = qMax<qint64>(0, totalTimer.nsecsElapsed() / 1000);

    result.stageTimings = stages;
    if (!traceId.isEmpty()) {
        result.traceId = traceId;
        result.traceparent = traceparent;
    }

    QVariantMap spanArgs;
    spanArgs.insert(QStringLiteral("driver"), databaseKindKey(profile.driver));
    spanArgs.insert(QStringLiteral("rows"), static_cast<qint64>(result.rows.size()));
    if (result.cachedBytes > 0)
        spanArgs.insert(QStringLiteral("bytes"), result.cachedBytes);
    if (!traceId.isEmpty())
        spanArgs.insert(QStringLiteral("traceId"), traceId);
    if (!result.error.isEmpty())
        spanArgs.insert(QStringLiteral("error"), true);
    recordChromeTraceSpan(QStringLiteral("db.execute"),
                          QStringLiteral("executeStatement"),
                          spanStartUs,
                          stages.totalUs,
                          spanArgs);
    return result;
}

} // namespace quesail
