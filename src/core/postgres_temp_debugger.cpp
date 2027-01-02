// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "postgres_temp_debugger.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>
#include <cstdint>
#include <stdexcept>

namespace quesail {
namespace {
constexpr int kMaxTraceSteps = 500;
constexpr int kMaxCapturedVars = 32;

[[noreturn]] void failPg(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QueryResult runPg(Database &db, const QString &sql, const Cancellation &cancel,
                  QueryLimits limits = {50, 1024 * 1024, 65536}) {
    if (cancel->load())
        failPg(QStringLiteral("调试操作已停止。"));
    auto res = db.executeDefinition(sql, limits, cancel);
    if (res.cancelled)
        failPg(QStringLiteral("调试操作已停止。"));
    if (!res.error.isEmpty())
        failPg(res.error);
    return res;
}

QString formatLogpoint(const QString &tpl, const QVector<DebugVariable> &vars) {
    QHash<QString, QString> lookup;
    for (const auto &v : vars)
        lookup.insert(v.name.toCaseFolded(),
                      v.isNull ? QStringLiteral("NULL") : v.value.left(256));
    QString out;
    int i = 0;
    const int n = int(tpl.size());
    while (i < n) {
        if (tpl.at(i) == QLatin1Char('{')) {
            const int end = tpl.indexOf(QLatin1Char('}'), i + 1);
            if (end > i + 1) {
                const QString name = tpl.mid(i + 1, end - i - 1).trimmed();
                const auto it = lookup.constFind(name.toCaseFolded());
                if (it != lookup.cend()) {
                    out += it.value();
                    i = end + 1;
                    continue;
                }
            }
        }
        out += tpl.at(i);
        ++i;
    }
    return out;
}

QStringList extractParameterNames(const QString &headerSql) {
    QStringList names;
    const int lp = headerSql.indexOf(QLatin1Char('('));
    const int rp = headerSql.lastIndexOf(QLatin1Char(')'));
    if (lp < 0 || rp <= lp)
        return names;
    const QString argsText = headerSql.mid(lp + 1, rp - lp - 1);
    const QByteArray bytes = argsText.toUtf8();
    const std::string src(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    const auto lexed = sql::lex(src, sql::Dialect::PostgreSQL);
    static const QSet<QString> modes = {
        QStringLiteral("IN"), QStringLiteral("OUT"),
        QStringLiteral("INOUT"), QStringLiteral("VARIADIC")};
    int depth = 0;
    bool expectingName = true;
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        const QString raw = QString::fromUtf8(
            bytes.constData() + static_cast<int>(tok.begin),
            static_cast<int>(tok.end - tok.begin));
        if (raw == QLatin1String("(")) {
            ++depth;
            continue;
        }
        if (raw == QLatin1String(")")) {
            depth = qMax(0, depth - 1);
            continue;
        }
        if (depth != 0)
            continue;
        if (raw == QLatin1String(",")) {
            expectingName = true;
            continue;
        }
        if (expectingName &&
            (tok.kind == sql::TokenKind::Word || tok.kind == sql::TokenKind::Identifier)) {
            if (modes.contains(raw.toUpper()))
                continue;
            QString name = raw;
            if (name.startsWith(QLatin1Char('"')) && name.endsWith(QLatin1Char('"')) && name.size() >= 2)
                name = name.mid(1, int(name.size()) - 2);
            if (!names.contains(name, Qt::CaseInsensitive) && int(names.size()) < kMaxCapturedVars)
                names << name;
            expectingName = false;
        }
    }
    return names;
}

QString rewriteInvocationToTemp(const QString &invocation,
                                const QString &schema, const QString &routine,
                                const QString &tempFuncName) {
    QString out = invocation;
    const QString qualifiedPattern =
        QStringLiteral("(?:\\\"?") + QRegularExpression::escape(schema) +
        QStringLiteral("\\\"?\\s*\\.\\s*)?\\\"?") +
        QRegularExpression::escape(routine) + QStringLiteral("\\\"?(?=\\s*\\()");
    const QRegularExpression re(qualifiedPattern, QRegularExpression::CaseInsensitiveOption);
    const auto match = re.match(out);
    if (match.hasMatch())
        out.replace(match.capturedStart(), match.capturedLength(),
                    QStringLiteral("pg_temp.") + tempFuncName);
    return out;
}
} // namespace

bool supportsPostgresTempFallback(DatabaseKind kind) {
    return (usesPostgresCatalogDdl(kind) && !usesGaussCatalog(kind) &&
            kind != DatabaseKind::Oscar) ||
           kind == DatabaseKind::YugabyteDb;
}

PlPgSqlInstrumentation instrumentPlPgSql(const QString &sourceSql,
                                         const QString &tempFuncName,
                                         const QString &traceTableName) {
    PlPgSqlInstrumentation out;
    const QRegularExpression dollarTag(QStringLiteral("\\$[a-zA-Z_0-9]*\\$"));
    const auto first = dollarTag.match(sourceSql);
    if (!first.hasMatch())
        failPg(QStringLiteral("未能定位 PL/pgSQL 函数体（$...$ 定界符）。"));
    const int bodyStart = first.capturedEnd();
    const int bodyEnd = sourceSql.indexOf(first.captured(), bodyStart);
    if (bodyEnd < 0)
        failPg(QStringLiteral("PL/pgSQL 函数体定界符未闭合。"));

    const int bodyStartLine =
        1 + int(sourceSql.left(bodyStart).count(QLatin1Char('\n')));
    QString header = sourceSql.left(first.capturedStart());
    const QRegularExpression headerRe(
        QStringLiteral("(CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:FUNCTION|PROCEDURE)\\s+)"
                       "(?:(?:\"[^\"]+\"|[A-Za-z_][A-Za-z0-9_$]*)\\s*\\.\\s*)?"
                       "(?:\"[^\"]+\"|[A-Za-z_][A-Za-z0-9_$]*)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto hMatch = headerRe.match(header);
    if (!hMatch.hasMatch())
        failPg(QStringLiteral("未能重写 PL/pgSQL 函数头。"));
    header.replace(hMatch.capturedStart(), hMatch.capturedLength(),
                   hMatch.captured(1) + QStringLiteral("pg_temp.") + tempFuncName);

    QStringList vars = extractParameterNames(header);
    const QString body = sourceSql.mid(bodyStart, bodyEnd - bodyStart);

    // Locate DECLARE / BEGIN inside body and collect local variable names.
    const QRegularExpression beginRe(QStringLiteral("\\bBEGIN\\b"),
                                     QRegularExpression::CaseInsensitiveOption);
    const auto beginMatch = beginRe.match(body);
    if (!beginMatch.hasMatch())
        failPg(QStringLiteral("PL/pgSQL 函数体缺少 BEGIN。"));

    QString declarePart = body.left(beginMatch.capturedStart());
    const QRegularExpression declareKwRe(QStringLiteral("\\bDECLARE\\b"),
                                         QRegularExpression::CaseInsensitiveOption);
    const bool hasDeclare = declareKwRe.match(declarePart).hasMatch();
    if (hasDeclare) {
        const auto declLines = declarePart.split(QLatin1Char('\n'));
        for (const auto &dl : declLines) {
            const QString t = dl.trimmed();
            if (t.isEmpty() || t.startsWith(QLatin1String("--")) ||
                t.toUpper().startsWith(QLatin1String("DECLARE"))) {
                continue;
            }
            const QRegularExpression varRe(QStringLiteral("^\"?([A-Za-z_][A-Za-z0-9_$]*)\"?\\s+"));
            const auto vm = varRe.match(t);
            if (vm.hasMatch()) {
                const QString name = vm.captured(1);
                if (!vars.contains(name, Qt::CaseInsensitive) &&
                    int(vars.size()) < kMaxCapturedVars) {
                    vars << name;
                }
            }
        }
        declarePart += QStringLiteral("\n  _nd_dbg_ts TIMESTAMPTZ := clock_timestamp();\n");
    } else {
        declarePart = QStringLiteral("\nDECLARE\n  _nd_dbg_ts TIMESTAMPTZ := clock_timestamp();\n") + declarePart;
    }

    QStringList jsonPairs;
    for (const auto &v : vars) {
        const QString qv = quoteIdentifier(v, DatabaseKind::PostgreSQL);
        jsonPairs << QLatin1Char('\'') + v + QStringLiteral("', ") + qv + QStringLiteral("::text");
    }
    const QString varsJsonExpr = jsonPairs.isEmpty()
                                     ? QStringLiteral("'{}'")
                                     : QStringLiteral("json_build_object(") +
                                           jsonPairs.join(QStringLiteral(", ")) +
                                           QStringLiteral(")::text");

    const QString execPart = body.mid(beginMatch.capturedStart());
    const QStringList execLines = execPart.split(QLatin1Char('\n'));
    const int execStartLine =
        bodyStartLine + int(declarePart.count(QLatin1Char('\n'))) - 1;
    // Actually compute offset from original body to preserve exact line numbers!
    const int origExecStartLine =
        bodyStartLine + int(body.left(beginMatch.capturedStart()).count(QLatin1Char('\n')));

    static const QRegularExpression skipRe(
        QStringLiteral("^\\s*(?:BEGIN|END\\b|ELSE\\b|ELSIF\\b|WHEN\\b|EXCEPTION\\b|DECLARE\\b|LOOP\\b|IF\\b|CASE\\b|FOR\\b|WHILE\\b|--|/\\*)"),
        QRegularExpression::CaseInsensitiveOption);

    QStringList instrumentedExec;
    int pendingDepth = 0;
    bool inMultiLineComment = false;
    for (int i = 0; i < int(execLines.size()); ++i) {
        const QString &ln = execLines.at(i);
        const QString trimmed = ln.trimmed();
        const int srcLine = origExecStartLine + i;
        if (trimmed.contains(QLatin1String("/*")))
            inMultiLineComment = true;
        const bool isSkippable = inMultiLineComment || trimmed.isEmpty() ||
                                 skipRe.match(trimmed).hasMatch() ||
                                 trimmed == QLatin1String(";");
        if (!isSkippable && pendingDepth == 0 &&
            (trimmed.contains(QLatin1Char('=')) ||
             trimmed.toUpper().startsWith(QLatin1String("RETURN")) ||
             trimmed.toUpper().startsWith(QLatin1String("SELECT")) ||
             trimmed.toUpper().startsWith(QLatin1String("PERFORM")) ||
             trimmed.toUpper().startsWith(QLatin1String("INSERT")) ||
             trimmed.toUpper().startsWith(QLatin1String("UPDATE")) ||
             trimmed.toUpper().startsWith(QLatin1String("DELETE")) ||
             trimmed.toUpper().startsWith(QLatin1String("RAISE")))) {
            out.executableLines.insert(srcLine);
            const QString probe =
                QStringLiteral("  IF (SELECT count(*) FROM pg_temp.") + traceTableName +
                QStringLiteral(") < ") + QString::number(kMaxTraceSteps) +
                QStringLiteral(" THEN INSERT INTO pg_temp.") + traceTableName +
                QStringLiteral("(line_no, elapsed_us, vars_json) VALUES (") +
                QString::number(srcLine) +
                QStringLiteral(", COALESCE(EXTRACT(EPOCH FROM (clock_timestamp() - _nd_dbg_ts)) * 1000000, 0)::BIGINT, ") +
                varsJsonExpr + QStringLiteral("); END IF; _nd_dbg_ts := clock_timestamp();");
            instrumentedExec << probe;
        }
        instrumentedExec << ln;
        if (trimmed.contains(QLatin1String("*/")))
            inMultiLineComment = false;
        Q_UNUSED(execStartLine);
    }

    const QString suffix = sourceSql.mid(bodyEnd);
    out.variableNames = std::move(vars);
    out.rewrittenSql = header + first.captured() + declarePart +
                       instrumentedExec.join(QLatin1Char('\n')) + suffix;
    return out;
}

PostgresTempDebugger::PostgresTempDebugger(ConnectionProfile profile,
                                           DebugSession::Factory factory)
    : profile_(std::move(profile)), factory_(std::move(factory)) {}

PostgresTempDebugger::~PostgresTempDebugger() = default;

DebugCapabilities PostgresTempDebugger::inspect(const CatalogNode &node,
                                                const Cancellation &cancel) {
    DebugCapabilities caps;
    caps.backend = DebugBackend::PostgresTempCopy;
    caps.level = DebugLevel::Limited;
    caps.context = false;
    try {
        bool ok = false;
        const auto oidVal = node.key.toULongLong(&ok);
        if (!ok || oidVal == 0) {
            caps.checks.push_back(
                {QStringLiteral("例程 OID"),
                 QStringLiteral("请从目录树重新打开例程以获取精确 OID。"), {}, false, true});
            return caps;
        }
        auto db = factory_(profile_);
        const auto res = runPg(
            *db,
            QStringLiteral("SELECT l.lanname, has_function_privilege(p.oid, 'EXECUTE') "
                           "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_language l "
                           "ON l.oid = p.prolang WHERE p.oid = ") +
                QString::number(oidVal),
            cancel, {1, 4096, 1024});
        if (res.rows.isEmpty())
            return caps;
        const QString lang = res.rows.front().value(0).toString().toLower();
        const auto execVar = res.rows.front().value(1);
        const bool canExec = [&execVar]() {
            if (execVar.userType() == QMetaType::Bool)
                return execVar.toBool();
            const QString s = execVar.toString().trimmed().toLower();
            return s == QLatin1String("t") || s == QLatin1String("true") ||
                   s == QLatin1String("1") || s == QLatin1String("yes") ||
                   s == QLatin1String("y");
        }();
        if (lang != QLatin1String("plpgsql") || !canExec)
            return caps;
        ready_ = caps.ready = true;
        caps.summary = QStringLiteral(
            "未安装 pldbgapi 或无超级用户权限，已自动启用 pg_temp 无插件插桩回放调试（独立事务回滚，无需 DBA 权限）。");
        caps.checks.push_back(
            {QStringLiteral("pg_temp 无插件模式"), caps.summary, {}, true, false});
    } catch (const std::exception &e) {
        caps.checks.push_back(
            {QStringLiteral("pg_temp 环境检查"), QString::fromUtf8(e.what()), {}, false, true});
    }
    return caps;
}

DebugSnapshot PostgresTempDebugger::start(const DebugStart &start,
                                          QVector<DebugBreakpoint> breakpoints,
                                          const Cancellation &cancel,
                                          const Cancellation &targetCancel) {
    snapshot_ = {};
    snapshot_.source = start.definition.sql;
    snapshot_.routine = start.definition.node.object;
    snapshot_.schema = start.definition.node.schema;
    snapshot_.sourceKey = start.definition.node.key;
    breakpoints_ = std::move(breakpoints);

    if (!ready_) {
        snapshot_.state = DebugState::Error;
        snapshot_.error = QStringLiteral("请先完成 pg_temp 环境检查。");
        return snapshot_;
    }

    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(16);
    const QString tempFunc = QStringLiteral("nd_dbg_copy_") + uid;
    const QString traceTable = QStringLiteral("nd_dbg_trace_") + uid;
    std::unique_ptr<Database> db;
    bool inTx = false;
    try {
        const auto plan =
            instrumentPlPgSql(start.definition.sql, tempFunc, traceTable);
        snapshot_.executableLines = plan.executableLines;

        db = factory_(profile_);
        runPg(*db, QStringLiteral("BEGIN"), cancel);
        inTx = true;
        runPg(*db,
              QStringLiteral("CREATE TEMP TABLE pg_temp.") + traceTable +
                  QStringLiteral(" (seq INT GENERATED ALWAYS AS IDENTITY, "
                                 "line_no INT NOT NULL, elapsed_us BIGINT NOT NULL, "
                                 "vars_json TEXT NOT NULL) ON COMMIT DROP"),
              cancel);
        runPg(*db, plan.rewrittenSql, cancel);

        const QString tempCall = rewriteInvocationToTemp(
            start.invocation, start.definition.node.schema,
            start.definition.node.object, tempFunc);
        QString callErr;
        QString callOut;
        try {
            const auto callRes = runPg(*db, tempCall, targetCancel, {50, 256 * 1024, 4096});
            if (!callRes.rows.isEmpty() && !callRes.rows.front().isEmpty()) {
                callOut = quesail::trText(QStringLiteral("返回结果：%1"))
                              .arg(callRes.rows.front().front().toString());
            }
        } catch (const std::exception &e) {
            callErr = QString::fromUtf8(e.what());
        }

        // Read trace rows BEFORE ROLLBACK (temp table ON COMMIT DROP still visible if no abort).
        QVector<DebugSnapshot> steps;
        QStringList logLines;
        if (callErr.isEmpty()) {
            const auto trRes = runPg(
                *db,
                QStringLiteral("SELECT seq, line_no, elapsed_us, vars_json FROM pg_temp.") +
                    traceTable + QStringLiteral(" ORDER BY seq ASC LIMIT ") +
                    QString::number(kMaxTraceSteps),
                cancel, {kMaxTraceSteps, 4 * 1024 * 1024, 65536});
            QHash<QString, QString> prevVals;
            for (const auto &row : trRes.rows) {
                const int ln = row.value(1).toInt();
                const qint64 elapsedUs = qMax<qint64>(0, row.value(2).toLongLong());
                const QJsonObject varsObj =
                    QJsonDocument::fromJson(row.value(3).toString().toUtf8()).object();
                DebugSnapshot step;
                step.state = DebugState::Paused;
                step.routine = snapshot_.routine;
                step.schema = snapshot_.schema;
                step.sourceKey = snapshot_.sourceKey;
                step.source = snapshot_.source;
                step.line = ln;
                step.frames = {{0, ln, snapshot_.routine, snapshot_.schema, snapshot_.sourceKey, {}}};
                for (const auto &vName : plan.variableNames) {
                    DebugVariable v;
                    v.name = vName;
                    const QJsonValue jv = varsObj.value(vName);
                    v.isNull = jv.isNull() || jv.isUndefined();
                    v.value = v.isNull ? QStringLiteral("NULL") : jv.toString();
                    if (prevVals.contains(vName) && prevVals.value(vName) != v.value)
                        v.changed = true;
                    prevVals.insert(vName, v.value);
                    step.variables.push_back(std::move(v));
                }
                auto &prof = snapshot_.lineStats[ln];
                prof.hitCount += 1;
                prof.totalMicros += elapsedUs;
                for (const auto &b : breakpoints_) {
                    if (b.enabled && b.line == ln && !b.logMessage.trimmed().isEmpty()) {
                        logLines << quesail::trText(QStringLiteral("[日志断点 行 %1] %2"))
                                        .arg(ln)
                                        .arg(formatLogpoint(b.logMessage, step.variables));
                    }
                }
                steps.push_back(std::move(step));
            }
        }
        runPg(*db, QStringLiteral("ROLLBACK"), cancellation());
        inTx = false;

        snapshot_.traceSteps = std::move(steps);
        snapshot_.state = callErr.isEmpty() ? DebugState::Finished : DebugState::Error;
        snapshot_.error = callErr;
        if (!logLines.isEmpty())
            snapshot_.output = logLines.join(QLatin1Char('\n'));
        if (!callOut.isEmpty()) {
            if (!snapshot_.output.isEmpty())
                snapshot_.output += QLatin1Char('\n');
            snapshot_.output += callOut;
        }
    } catch (const std::exception &e) {
        if (inTx && db) {
            try { runPg(*db, QStringLiteral("ROLLBACK"), cancellation()); } catch (...) {}
        }
        snapshot_.state = DebugState::Error;
        snapshot_.error = QString::fromUtf8(e.what());
    }
    return snapshot_;
}

DebugSnapshot PostgresTempDebugger::advance(DebugCommand, const Cancellation &) {
    return snapshot_;
}

DebugSnapshot PostgresTempDebugger::refresh(QVector<DebugBreakpoint> breakpoints) {
    breakpoints_ = std::move(breakpoints);
    return snapshot_;
}

DebugSnapshot PostgresTempDebugger::stop() {
    snapshot_.state = DebugState::Stopped;
    return snapshot_;
}

std::optional<DebugSnapshot> PostgresTempDebugger::heartbeat() {
    return std::nullopt;
}

} // namespace quesail
