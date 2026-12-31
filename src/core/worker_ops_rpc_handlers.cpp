// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "worker_protocol_internal.hpp"
#include <stdexcept>

namespace quesail {

QJsonObject WorkerRpcServer::Impl::handleHealthInspect(const QJsonValue &id,
                                                       const QJsonObject &params,
                                                       const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const HealthInspectionReport report = runDatabaseHealthInspection(profile, cancel);
    if (report.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    if (!report.error.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(report.error, profile.password));
    }

    QJsonArray findingsJson;
    for (const auto &f : report.findings) {
        findingsJson.append(QJsonObject{
            {QStringLiteral("category"), inspectionCategoryKey(f.category)},
            {QStringLiteral("severity"), inspectionSeverityKey(f.severity)},
            {QStringLiteral("title"), f.title},
            {QStringLiteral("detail"), scrubWorkerSecret(f.detail, profile.password)},
            {QStringLiteral("recommendation"), f.recommendation},
            {QStringLiteral("metricValue"), f.metricValue},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("connectionId"), report.connectionId},
            {QStringLiteral("connectionName"), report.connectionName},
            {QStringLiteral("driver"), databaseKindKey(report.driver)},
            {QStringLiteral("capturedAtUtcIso"), report.capturedAtUtcIso},
            {QStringLiteral("score"), report.score},
            {QStringLiteral("summary"), scrubWorkerSecret(report.summary, profile.password)},
            {QStringLiteral("findings"), findingsJson},
        });
}

QJsonObject WorkerRpcServer::Impl::handleDbMonitor(const QJsonValue &id,
                                                   const QJsonObject &params,
                                                   const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    DbMonitorSnapshot snapshot;
    try {
        snapshot = collectDbMonitorSnapshot(profile, cancel);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (snapshot.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    const QJsonObject metricsJson{
        {QStringLiteral("activeConnections"), static_cast<qint64>(snapshot.metrics.activeConnections)},
        {QStringLiteral("activeQueries"), static_cast<qint64>(snapshot.metrics.activeQueries)},
        {QStringLiteral("qpsEstimate"), snapshot.metrics.qpsEstimate},
        {QStringLiteral("bufferHitRatio"), snapshot.metrics.bufferHitRatio},
        {QStringLiteral("blockedSessions"), static_cast<qint64>(snapshot.metrics.blockedSessions)},
        {QStringLiteral("capturedAtUtcMs"), static_cast<qint64>(snapshot.metrics.capturedAtUtcMs)},
    };

    QJsonArray sessionsJson;
    for (const auto &s : snapshot.sessions) {
        sessionsJson.append(QJsonObject{
            {QStringLiteral("sessionId"), s.sessionId},
            {QStringLiteral("user"), s.user},
            {QStringLiteral("host"), s.host},
            {QStringLiteral("database"), s.database},
            {QStringLiteral("command"), s.command},
            {QStringLiteral("state"), s.state},
            {QStringLiteral("durationMs"), static_cast<qint64>(s.durationMs)},
            {QStringLiteral("waitEvent"), s.waitEvent},
            {QStringLiteral("blockingSessionId"), s.blockingSessionId},
            {QStringLiteral("sqlText"), s.sqlText},
        });
    }

    QJsonArray locksJson;
    for (const auto &l : snapshot.locks) {
        locksJson.append(QJsonObject{
            {QStringLiteral("blockedSessionId"), l.blockedSessionId},
            {QStringLiteral("blockingSessionId"), l.blockingSessionId},
            {QStringLiteral("waitResource"), l.waitResource},
            {QStringLiteral("waitType"), l.waitType},
            {QStringLiteral("waitMs"), static_cast<qint64>(l.waitMs)},
            {QStringLiteral("blockedSql"), l.blockedSql},
            {QStringLiteral("blockingSql"), l.blockingSql},
        });
    }

    QJsonArray treeJson;
    for (const auto &node : snapshot.blockingTree)
        treeJson.append(serializeBlockingNode(node));

    QJsonArray slowJson;
    for (const auto &q : snapshot.slowQueries) {
        slowJson.append(QJsonObject{
            {QStringLiteral("sqlDigest"), q.sqlDigest},
            {QStringLiteral("execCount"), static_cast<qint64>(q.execCount)},
            {QStringLiteral("totalTimeMs"), q.totalTimeMs},
            {QStringLiteral("maxTimeMs"), q.maxTimeMs},
            {QStringLiteral("rowsExamined"), static_cast<qint64>(q.rowsExamined)},
        });
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("metrics"), metricsJson},
            {QStringLiteral("sessions"), sessionsJson},
            {QStringLiteral("lockEdges"), locksJson},
            {QStringLiteral("blockingTree"), treeJson},
            {QStringLiteral("slowQueries"), slowJson},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(snapshot.warnings)},
        });
}

QJsonObject WorkerRpcServer::Impl::handleSlowSql(const QJsonValue &id,
                                                 const QJsonObject &params,
                                                 const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    int limit = 50;
    if (params.contains(QStringLiteral("limit"))) {
        limit = params.value(QStringLiteral("limit")).toInt(-1);
        if (limit <= 0) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                      QStringLiteral("invalid limit"));
        }
        limit = std::clamp(limit, 1, kMaxSlowSqlLimit);
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    DbMonitorSnapshot snapshot;
    try {
        snapshot = collectDbMonitorSnapshot(profile, cancel);
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (snapshot.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QJsonArray entriesJson;
    const int count = std::min<int>(limit, snapshot.slowQueries.size());
    for (int i = 0; i < count; ++i) {
        const auto &q = snapshot.slowQueries.at(i);
        entriesJson.append(QJsonObject{
            {QStringLiteral("sqlDigest"), q.sqlDigest},
            {QStringLiteral("execCount"), static_cast<qint64>(q.execCount)},
            {QStringLiteral("totalTimeMs"), q.totalTimeMs},
            {QStringLiteral("maxTimeMs"), q.maxTimeMs},
            {QStringLiteral("rowsExamined"), static_cast<qint64>(q.rowsExamined)},
        });
    }

    return makeRpcSuccessObject(id, QJsonObject{{QStringLiteral("entries"), entriesJson}});
}

QJsonObject WorkerRpcServer::Impl::handleKillSession(const QJsonValue &id,
                                                     const QJsonObject &params,
                                                     const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString sessionId = params.value(QStringLiteral("sessionId")).toString().trimmed();
    if (sessionId.isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing sessionId"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    const bool queryOnly = params.value(QStringLiteral("queryOnly")).toBool(true);
    try {
        const QString err = terminateDbSession(profile, sessionId, queryOnly, cancel);
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        if (!err.isEmpty()) {
            return makeRpcErrorObject(
                id,
                static_cast<int>(WorkerRpcErrorCode::ExecutionError),
                scrubWorkerSecret(err, profile.password));
        }
    } catch (const std::invalid_argument &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::InvalidParams),
            QString::fromUtf8(ex.what()));
    } catch (const std::exception &ex) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ConnectionFailed),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("killed"), true},
            {QStringLiteral("message"), QStringLiteral("session terminated")},
        });
}

QJsonObject WorkerRpcServer::Impl::handleServerOpsParse(const QJsonValue &id, const QJsonObject &params) {
    const QString kind = params.value(QStringLiteral("kind")).toString().trimmed().toLower();
    if (kind.isEmpty() || !params.value(QStringLiteral("rawOutput")).isString()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("kind and rawOutput are required"));
    }

    const QString rawOutput = params.value(QStringLiteral("rawOutput")).toString();
    QJsonObject summary;
    QJsonArray items;
    QJsonArray diagnostics;

    const auto appendDiagnostics = [&diagnostics](const QVector<ConfigDiagnostic> &list) {
        for (const auto &d : list) {
            diagnostics.append(QJsonObject{
                {QStringLiteral("line"), d.line},
                {QStringLiteral("severity"), d.severity},
                {QStringLiteral("message"), d.message},
            });
        }
    };

    if (kind == QLatin1String("processes")) {
        const auto rows = parsePsAuxOutput(rawOutput);
        summary.insert(QStringLiteral("count"), rows.size());
        for (const auto &r : rows) {
            items.append(QJsonObject{
                {QStringLiteral("user"), r.user},
                {QStringLiteral("pid"), r.pid},
                {QStringLiteral("cpu"), r.cpu},
                {QStringLiteral("mem"), r.mem},
                {QStringLiteral("stat"), r.stat},
                {QStringLiteral("command"), r.command},
            });
        }
    } else if (kind == QLatin1String("systemd") ||
               kind == QLatin1String("systemd_unit") ||
               kind == QLatin1String("systemd_units")) {
        const bool looksLikeUnitFile =
            kind == QLatin1String("systemd_unit") ||
            (kind != QLatin1String("systemd_units") &&
             (rawOutput.contains(QStringLiteral("[Unit]")) ||
              rawOutput.contains(QStringLiteral("[Service]")) ||
              rawOutput.contains(QStringLiteral("ExecStart="))));
        if (looksLikeUnitFile) {
            const SystemdUnitSummary unit = parseSystemdUnit(rawOutput);
            summary.insert(QStringLiteral("sections"), QJsonArray::fromStringList(unit.sections));
            summary.insert(QStringLiteral("description"), unit.description);
            summary.insert(QStringLiteral("execStart"), unit.execStart);
            summary.insert(QStringLiteral("serviceType"), unit.serviceType);
            appendDiagnostics(unit.diagnostics);
        } else {
            const auto units = parseSystemdUnitsOutput(rawOutput);
            summary.insert(QStringLiteral("count"), units.size());
            for (const auto &u : units) {
                items.append(QJsonObject{
                    {QStringLiteral("unit"), u.unit},
                    {QStringLiteral("load"), u.load},
                    {QStringLiteral("active"), u.active},
                    {QStringLiteral("sub"), u.sub},
                    {QStringLiteral("description"), u.description},
                });
            }
        }
    } else if (kind == QLatin1String("docker")) {
        const auto containers = parseDockerPsOutput(rawOutput);
        summary.insert(QStringLiteral("count"), containers.size());
        for (const auto &c : containers) {
            items.append(QJsonObject{
                {QStringLiteral("id"), c.id},
                {QStringLiteral("name"), c.name},
                {QStringLiteral("image"), c.image},
                {QStringLiteral("status"), c.status},
                {QStringLiteral("ports"), c.ports},
            });
        }
    } else if (kind == QLatin1String("nginx")) {
        const NginxConfigSummary cfg = parseNginxConfig(rawOutput);
        summary.insert(QStringLiteral("servers"), QJsonArray::fromStringList(cfg.servers));
        summary.insert(QStringLiteral("upstreams"), QJsonArray::fromStringList(cfg.upstreams));
        summary.insert(QStringLiteral("listens"), QJsonArray::fromStringList(cfg.listens));
        appendDiagnostics(cfg.diagnostics);
    } else if (kind == QLatin1String("frp")) {
        const FrpConfigSummary cfg = parseFrpConfig(rawOutput);
        summary.insert(QStringLiteral("format"), cfg.format);
        summary.insert(QStringLiteral("serverAddr"), cfg.serverAddr);
        summary.insert(QStringLiteral("bindOrServerPort"), cfg.bindOrServerPort);
        summary.insert(QStringLiteral("proxies"), QJsonArray::fromStringList(cfg.proxies));
        appendDiagnostics(cfg.diagnostics);
    } else if (kind == QLatin1String("dns")) {
        const auto entries = parseDnsInspectOutput(rawOutput);
        summary.insert(QStringLiteral("count"), entries.size());
        for (const auto &e : entries) {
            items.append(QJsonObject{
                {QStringLiteral("source"), e.source},
                {QStringLiteral("directive"), e.directive},
                {QStringLiteral("value"), e.value},
                {QStringLiteral("detail"), e.detail},
            });
        }
    } else if (kind == QLatin1String("firewall")) {
        const FirewallInspectResult fw = parseFirewallInspectOutput(rawOutput);
        summary.insert(QStringLiteral("backend"), fw.backend);
        summary.insert(QStringLiteral("status"), fw.status);
        summary.insert(QStringLiteral("requiresPrivilege"), fw.requiresPrivilege);
        summary.insert(QStringLiteral("privilegeHint"), fw.privilegeHint);
        for (const auto &r : fw.rules) {
            items.append(QJsonObject{
                {QStringLiteral("backend"), r.backend},
                {QStringLiteral("scope"), r.scope},
                {QStringLiteral("target"), r.target},
                {QStringLiteral("action"), r.action},
                {QStringLiteral("source"), r.source},
                {QStringLiteral("detail"), r.detail},
            });
        }
    } else if (kind == QLatin1String("python")) {
        const PythonInspectResult py = parsePythonInspectOutput(rawOutput);
        summary.insert(QStringLiteral("environmentCount"), py.environments.size());
        summary.insert(QStringLiteral("packageCount"), py.packages.size());
        for (const auto &env : py.environments) {
            items.append(QJsonObject{
                {QStringLiteral("itemType"), QStringLiteral("environment")},
                {QStringLiteral("name"), env.name},
                {QStringLiteral("kind"), env.kind},
                {QStringLiteral("version"), env.version},
                {QStringLiteral("path"), env.path},
                {QStringLiteral("active"), env.active},
            });
        }
        for (const auto &pkg : py.packages) {
            items.append(QJsonObject{
                {QStringLiteral("itemType"), QStringLiteral("package")},
                {QStringLiteral("name"), pkg.name},
                {QStringLiteral("version"), pkg.version},
            });
        }
    } else if (kind == QLatin1String("updates")) {
        const SystemUpdatesInspectResult upd = parseSystemUpdatesOutput(rawOutput);
        summary.insert(QStringLiteral("distro"), upd.distro);
        summary.insert(QStringLiteral("manager"), upd.manager);
        summary.insert(QStringLiteral("requiresPrivilege"), upd.requiresPrivilege);
        summary.insert(QStringLiteral("privilegeHint"), upd.privilegeHint);
        for (const auto &u : upd.updates) {
            items.append(QJsonObject{
                {QStringLiteral("package"), u.package},
                {QStringLiteral("currentVersion"), u.currentVersion},
                {QStringLiteral("candidateVersion"), u.candidateVersion},
                {QStringLiteral("source"), u.source},
                {QStringLiteral("manager"), u.manager},
            });
        }
    } else if (kind == QLatin1String("files")) {
        const auto files = parseServerFileSearchOutput(rawOutput);
        summary.insert(QStringLiteral("count"), files.size());
        for (const auto &f : files) {
            items.append(QJsonObject{
                {QStringLiteral("path"), f.path},
                {QStringLiteral("directory"), f.directory},
                {QStringLiteral("fileName"), f.fileName},
            });
        }
    } else {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported server_ops_parse kind: %1").arg(kind));
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("kind"), kind},
            {QStringLiteral("summary"), summary},
            {QStringLiteral("items"), items},
            {QStringLiteral("diagnostics"), diagnostics},
        });
}


QJsonObject WorkerRpcServer::Impl::handleExplain(const QJsonValue &id,
                                                 const QJsonObject &params,
                                                 const Cancellation &cancel) {
    if (!params.value(QStringLiteral("profile")).isObject()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("missing profile object"));
    }

    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    ConnectionProfile profile;
    QString profileErr;
    if (!parseWorkerConnectionProfile(params.value(QStringLiteral("profile")).toObject(),
                                      params.value(QStringLiteral("database")).toString(),
                                      profile,
                                      &profileErr)) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  profileErr);
    }

    if (cancel && cancel->load()) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }

    QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    if ((profile.driver == DatabaseKind::SQLite || usesRemoteSqliteDialect(profile.driver)) &&
        schema.compare(QStringLiteral("main"), Qt::CaseInsensitive) == 0) {
        schema.clear();
    } else if (isMySqlFamily(profile.driver) && !schema.isEmpty() && schema == profile.database) {
        schema.clear();
    }
    QueryLimits limits;
    limits.maxRows = 1000;
    limits.maxBytes = 4 * 1024 * 1024;
    limits.maxCellBytes = 1024 * 1024;

    QElapsedTimer timer;
    timer.start();

    QueryResult res;
    try {
        res = readQueryPlan(profile, sql, limits, cancel, {}, schema);
    } catch (const std::exception &ex) {
        if (cancel && cancel->load()) {
            return makeRpcErrorObject(id,
                                      static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                      QStringLiteral("request cancelled"));
        }
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password));
    }

    if (res.cancelled || (cancel && cancel->load())) {
        return makeRpcErrorObject(id,
                                  static_cast<int>(WorkerRpcErrorCode::Cancelled),
                                  QStringLiteral("request cancelled"));
    }
    if (!res.error.isEmpty()) {
        return makeRpcErrorObject(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            scrubWorkerSecret(res.error, profile.password));
    }

    QStringList alignedTypes;
    QJsonArray jsonRows;
    serializeQueryRowsAndTypes(res, alignedTypes, jsonRows);

    QStringList planLines;
    if (res.columns.size() == 1) {
        for (const auto &row : std::as_const(res.rows)) {
            if (!row.isEmpty())
                planLines.append(row.at(0).toString());
        }
    } else if (!res.rows.isEmpty()) {
        if (!res.columns.isEmpty())
            planLines.append(res.columns.join(QStringLiteral(" | ")));
        for (const auto &row : std::as_const(res.rows)) {
            QStringList cells;
            cells.reserve(row.size());
            for (const auto &cell : row) {
                cells.append((!cell.isValid() || cell.isNull()) ? QStringLiteral("NULL") : cell.toString());
            }
            planLines.append(cells.join(QStringLiteral(" | ")));
        }
    }

    return makeRpcSuccessObject(
        id,
        QJsonObject{
            {QStringLiteral("columns"), QJsonArray::fromStringList(res.columns)},
            {QStringLiteral("columnTypes"), QJsonArray::fromStringList(alignedTypes)},
            {QStringLiteral("rows"), jsonRows},
            {QStringLiteral("planText"), planLines.join(QLatin1Char('\n'))},
            {QStringLiteral("elapsedMs"), static_cast<qint64>(timer.elapsed())},
            {QStringLiteral("error"), QString()},
        });
}


} // namespace quesail
