// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/firebird_profiler.hpp"

#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QStringList>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

int parseFirebirdMajor(const QString &version) {
    static const QRegularExpression re(QStringLiteral("(?:V|^)([0-9]+)\\."));
    const auto m = re.match(version.trimmed());
    return m.hasMatch() ? m.captured(1).toInt() : 0;
}

double nsToMs(double ns) {
    return ns / 1000000.0;
}

} // namespace

bool supportsFirebirdProfiler(Database &db) {
    if (parseFirebirdMajor(db.serverVersion()) >= 5)
        return true;
    try {
        const auto r = db.execute(
            QStringLiteral("SELECT RDB$GET_CONTEXT('SYSTEM', 'ENGINE_VERSION') FROM RDB$DATABASE"),
            {1, 4096, 1024}, cancellation());
        if (r.error.isEmpty() && !r.rows.isEmpty())
            return parseFirebirdMajor(r.rows.front().value(0).toString()) >= 5;
    } catch (...) {
    }
    return false;
}

FirebirdProfileReport runFirebirdProfiledQuery(Database &db,
                                               const QString &sql,
                                               QueryLimits limits,
                                               const Cancellation &cancel) {
    FirebirdProfileReport report;
    if (sql.trimmed().isEmpty()) {
        report.error = quesail::trText(QStringLiteral("请先输入需要剖析的 SQL 语句。"));
        return report;
    }
    if (!supportsFirebirdProfiler(db)) {
        report.error = quesail::trText(QStringLiteral("RDB$PROFILER 真实耗时剖析需要 Firebird 5.0 及以上版本。"));
        return report;
    }

    const auto startRes = db.execute(
        QStringLiteral("SELECT RDB$PROFILER.START_SESSION('Quesail') FROM RDB$DATABASE"),
        {1, 4096, 1024}, cancel);
    if (startRes.cancelled || (cancel && cancel->load())) {
        report.error = quesail::trText(QStringLiteral("操作已停止"));
        return report;
    }
    if (!startRes.error.isEmpty() || startRes.rows.isEmpty()) {
        report.error = startRes.error.isEmpty()
                           ? quesail::trText(QStringLiteral("未能启动 Firebird RDB$PROFILER 会话。"))
                           : startRes.error;
        return report;
    }
    report.sessionId = startRes.rows.front().value(0).toLongLong();

    QElapsedTimer timer;
    timer.start();
    try {
        const auto qRes = db.execute(sql, limits, cancel);
        report.totalElapsedMs = double(timer.nsecsElapsed()) / 1000000.0;
        if (qRes.cancelled || (cancel && cancel->load())) {
            report.error = quesail::trText(QStringLiteral("操作已停止"));
        } else if (!qRes.error.isEmpty()) {
            report.error = qRes.error;
        } else {
            report.resultRowCount = qRes.rows.size();
        }
    } catch (const std::exception &e) {
        report.totalElapsedMs = double(timer.nsecsElapsed()) / 1000000.0;
        report.error = QString::fromUtf8(e.what());
    }

    // Always flush & finish profiler session so server stats tables are populated and freed.
    try {
        (void)db.execute(QStringLiteral("EXECUTE PROCEDURE RDB$PROFILER.FINISH_SESSION(TRUE)"),
                         {1, 4096, 1024}, cancellation());
    } catch (...) {
    }

    // Query operator-level record source statistics for this session.
    try {
        const QString opSql =
            QStringLiteral("SELECT s.CURSOR_ID, s.RECORD_SOURCE_ID, COALESCE(r.PARENT_RECORD_SOURCE_ID, 0), "
                           "COALESCE(r.LEVEL, 0), r.ACCESS_PATH, "
                           "COALESCE(s.OPEN_COUNTER, 0), COALESCE(s.FETCH_COUNTER, 0), "
                           "COALESCE(s.OPEN_TOTAL_ELAPSED_TIME, 0), COALESCE(s.FETCH_TOTAL_ELAPSED_TIME, 0) "
                           "FROM PLG$PROF_RECORD_SOURCE_STATS s "
                           "LEFT JOIN PLG$PROF_RECORD_SOURCES r "
                           "ON r.PROFILE_ID = s.PROFILE_ID AND r.STATEMENT_ID = s.STATEMENT_ID "
                           "AND r.CURSOR_ID = s.CURSOR_ID AND r.RECORD_SOURCE_ID = s.RECORD_SOURCE_ID "
                           "WHERE s.PROFILE_ID = %1 "
                           "ORDER BY s.STATEMENT_ID, s.CURSOR_ID, s.RECORD_SOURCE_ID")
                .arg(report.sessionId);
        const auto opRes = db.execute(opSql, {500, 4 * 1024 * 1024, 65536}, cancellation());
        if (opRes.error.isEmpty()) {
            for (const auto &row : opRes.rows) {
                FirebirdProfileOperator op;
                op.cursorId = row.value(0).toLongLong();
                op.recordSourceId = row.value(1).toLongLong();
                op.parentId = row.value(2).toLongLong();
                op.level = row.value(3).toInt();
                op.accessPath = row.value(4).toString().trimmed();
                op.openCount = row.value(5).toLongLong();
                op.fetchCount = row.value(6).toLongLong();
                op.openMs = nsToMs(row.value(7).toDouble());
                op.fetchMs = nsToMs(row.value(8).toDouble());
                report.operators.push_back(std::move(op));
            }
        }
    } catch (...) {
    }

    // Query PSQL routine line-level statistics (if any routine/trigger fired).
    try {
        const QString psqlSql =
            QStringLiteral("SELECT TRIM(TRAILING FROM st.ROUTINE_NAME), TRIM(TRAILING FROM st.ROUTINE_TYPE), "
                           "p.LINE_NUM, p.COL_NUM, COALESCE(p.COUNTER, 0), COALESCE(p.TOTAL_ELAPSED_TIME, 0) "
                           "FROM PLG$PROF_PSQL_STATS p "
                           "LEFT JOIN PLG$PROF_STATEMENTS st "
                           "ON st.PROFILE_ID = p.PROFILE_ID AND st.STATEMENT_ID = p.STATEMENT_ID "
                           "WHERE p.PROFILE_ID = %1 "
                           "ORDER BY p.TOTAL_ELAPSED_TIME DESC "
                           "FETCH FIRST 100 ROWS ONLY")
                .arg(report.sessionId);
        const auto pRes = db.execute(psqlSql, {100, 2 * 1024 * 1024, 16384}, cancellation());
        if (pRes.error.isEmpty()) {
            for (const auto &row : pRes.rows) {
                FirebirdProfilePsqlLine line;
                line.routineName = row.value(0).toString();
                line.routineType = row.value(1).toString();
                line.lineNum = row.value(2).toInt();
                line.colNum = row.value(3).toInt();
                line.counter = row.value(4).toLongLong();
                line.totalMs = nsToMs(row.value(5).toDouble());
                report.psqlLines.push_back(std::move(line));
            }
        }
    } catch (...) {
    }

    QStringList lines;
    lines << quesail::trText(QStringLiteral("Firebird RDB$PROFILER 会话 #%1 · 总耗时 %2 ms · 返回 %3 行"))
                 .arg(report.sessionId)
                 .arg(QString::number(report.totalElapsedMs, 'f', 3))
                 .arg(report.resultRowCount);
    if (!report.operators.isEmpty()) {
        lines << QStringLiteral("\n[Record Source Stats]");
        for (const auto &op : report.operators) {
            const QString indent(op.level * 2, QLatin1Char(' '));
            const QString label = op.accessPath.isEmpty()
                                      ? QStringLiteral("RecordSource #%1").arg(op.recordSourceId)
                                      : op.accessPath.simplified();
            lines << QStringLiteral("%1%2  [open=%3 (%4 ms), fetch=%5 (%6 ms)]")
                         .arg(indent, label)
                         .arg(op.openCount)
                         .arg(QString::number(op.openMs, 'f', 3))
                         .arg(op.fetchCount)
                         .arg(QString::number(op.fetchMs, 'f', 3));
        }
    }
    if (!report.psqlLines.isEmpty()) {
        lines << QStringLiteral("\n[PSQL Hot Lines]");
        for (const auto &pl : report.psqlLines) {
            lines << QStringLiteral("  %1 (%2) L%3:%4  hits=%5  %6 ms")
                         .arg(pl.routineName, pl.routineType)
                         .arg(pl.lineNum)
                         .arg(pl.colNum)
                         .arg(pl.counter)
                         .arg(QString::number(pl.totalMs, 'f', 3));
        }
    }
    report.summaryText = lines.join(QLatin1Char('\n'));
    return report;
}

} // namespace quesail
