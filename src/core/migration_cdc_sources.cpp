// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_cdc.hpp"

#include "migration_engine_internal.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace quesail {

WatermarkCdcSource::WatermarkCdcSource(Database &db,
                                       const ConnectionProfile &profile,
                                       const CatalogNode &tableNode,
                                       const QStringList &quotedColumns,
                                       const QStringList &rawColumns,
                                       const QString &watermarkColumn,
                                       const QStringList &pkColumns)
    : db_(db),
      profile_(profile),
      tableNode_(tableNode),
      quotedColumns_(quotedColumns),
      rawColumns_(rawColumns),
      watermarkColumn_(watermarkColumn),
      pkColumns_(pkColumns) {}

CdcCapabilities WatermarkCdcSource::probeCapabilities(const Cancellation &cancel) {
    CdcCapabilities caps;
    caps.engineLabel = QStringLiteral("Watermark Incremental (Universal)");
    caps.supportsDeletes = false;
    caps.supportsDdl = false;
    if (watermarkColumn_.trimmed().isEmpty()) {
        caps.diagnostic = QStringLiteral("未指定增量水位列（如 updated_at / id）。");
        return caps;
    }
    const QString qualified = tableQualifiedName(profile_, tableNode_);
    const QString qWm = quoteIdentifier(watermarkColumn_, profile_.driver);
    const QString sql = QStringLiteral("SELECT MAX(%1) FROM %2").arg(qWm, qualified);
    try {
        const QueryResult qr = db_.execute(sql, {1, 4096, 1024}, cancel);
        if (!qr.error.isEmpty()) {
            caps.diagnostic = qr.error;
            return caps;
        }
        caps.supported = true;
        if (!qr.rows.isEmpty() && !qr.rows.front().isEmpty())
            caps.startPosition = qr.rows.front().front().toString();
        caps.diagnostic = QStringLiteral("通用水位增量模式可用（仅捕获新增/更新，建议使用软删除字段）。");
    } catch (const std::exception &ex) {
        caps.diagnostic = QString::fromUtf8(ex.what());
    }
    return caps;
}

CdcBatchResult WatermarkCdcSource::readEvents(const CdcCursor &from,
                                              int maxEvents,
                                              const Cancellation &cancel) {
    CdcBatchResult out;
    out.nextCursor = from;
    out.nextCursor.engine = QStringLiteral("watermark");
    if (watermarkColumn_.trimmed().isEmpty() || quotedColumns_.isEmpty()) {
        out.supported = false;
        out.error = QStringLiteral("增量水位列或字段列表为空。");
        return out;
    }
    out.supported = true;
    const DatabaseKind k = profile_.driver;
    const QString qWm = quoteIdentifier(watermarkColumn_, k);
    QStringList orderCols;
    orderCols.append(qWm);
    for (int i = 0; i < int(pkColumns_.size()); ++i)
        orderCols.append(quoteIdentifier(pkColumns_.at(i), k));

    QStringList whereParts;
    if (!from.position.trimmed().isEmpty()) {
        const QString wmLit = migration_detail::sqlStringLiteral(from.position, k);
        if (!pkColumns_.isEmpty() && !from.tieBreakerPk.trimmed().isEmpty()) {
            const QString qPk = quoteIdentifier(pkColumns_.first(), k);
            const QString pkLit = migration_detail::sqlStringLiteral(from.tieBreakerPk, k);
            whereParts.append(QStringLiteral("(%1 > %2 OR (%1 = %2 AND %3 > %4))")
                                  .arg(qWm, wmLit, qPk, pkLit));
        } else {
            whereParts.append(QStringLiteral("%1 > %2").arg(qWm, wmLit));
        }
    }

    const int limit = qBound(1, maxEvents, 10000);
    const QString sql = migration_detail::buildFilteredPagedSelectSql(
        profile_, tableNode_, quotedColumns_, orderCols, whereParts, 0, limit);
    const QueryResult qr = db_.execute(sql, {limit + 1, 32 * 1024 * 1024, 1048576}, cancel);
    if (qr.cancelled || (cancel && cancel->load())) {
        out.cancelled = true;
        return out;
    }
    if (!qr.error.isEmpty()) {
        out.error = qr.error;
        return out;
    }

    int wmIdx = -1;
    int pkIdx = -1;
    for (int i = 0; i < int(rawColumns_.size()); ++i) {
        if (wmIdx < 0 && rawColumns_.at(i).compare(watermarkColumn_, Qt::CaseInsensitive) == 0)
            wmIdx = i;
        if (pkIdx < 0 && !pkColumns_.isEmpty() &&
            rawColumns_.at(i).compare(pkColumns_.first(), Qt::CaseInsensitive) == 0) {
            pkIdx = i;
        }
    }

    qint64 seq = from.sequence;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (int r = 0; r < int(qr.rows.size()); ++r) {
        const auto &row = qr.rows.at(r);
        CdcRawEvent ev;
        ev.op = CdcOpKind::Insert;
        ev.schema = tableNode_.schema;
        ev.table = tableNode_.object;
        ev.columns = rawColumns_;
        ev.pkColumns = pkColumns_;
        ev.afterValues.reserve(int(row.size()));
        for (int c = 0; c < int(row.size()); ++c)
            ev.afterValues.append(row.at(c));
        ev.commitTimeMs = nowMs;
        ev.cursor.engine = QStringLiteral("watermark");
        ev.cursor.sequence = ++seq;
        if (wmIdx >= 0 && wmIdx < int(row.size()))
            ev.cursor.position = row.at(wmIdx).toString();
        if (pkIdx >= 0 && pkIdx < int(row.size()))
            ev.cursor.tieBreakerPk = row.at(pkIdx).toString();
        out.nextCursor = ev.cursor;
        out.events.push_back(std::move(ev));
    }
    return out;
}

bool ExternalCdcAdapter::parseJsonLine(const QByteArray &line,
                                       CdcRawEvent &out,
                                       QString *errorOut) {
    const QByteArray trimmed = line.trimmed();
    if (trimmed.isEmpty())
        return false;
    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = perr.errorString();
        return false;
    }
    const QJsonObject obj = doc.object();
    const QJsonObject root = obj.contains(QLatin1String("payload")) && obj.value(QLatin1String("payload")).isObject()
                                 ? obj.value(QLatin1String("payload")).toObject()
                                 : obj;

    const QString opStr = root.value(QLatin1String("op")).toString().trimmed().toLower();
    if (opStr == QLatin1String("c") || opStr == QLatin1String("r") || opStr == QLatin1String("insert"))
        out.op = CdcOpKind::Insert;
    else if (opStr == QLatin1String("u") || opStr == QLatin1String("update"))
        out.op = CdcOpKind::Update;
    else if (opStr == QLatin1String("d") || opStr == QLatin1String("delete"))
        out.op = CdcOpKind::Delete;
    else if (opStr == QLatin1String("ddl"))
        out.op = CdcOpKind::Ddl;
    else
        out.op = CdcOpKind::Heartbeat;

    const QJsonObject src = root.value(QLatin1String("source")).toObject();
    out.schema = root.value(QLatin1String("schema")).toString(src.value(QLatin1String("schema")).toString());
    out.table = root.value(QLatin1String("table")).toString(src.value(QLatin1String("table")).toString());
    out.ddlSql = root.value(QLatin1String("ddl")).toString();
    out.commitTimeMs = jsonInteger(root.value(QLatin1String("ts_ms")), 0);
    out.cursor.engine = QStringLiteral("external");
    out.cursor.position = root.value(QLatin1String("pos")).toString();
    out.cursor.sequence = jsonInteger(root.value(QLatin1String("seq")), 0);

    out.columns.clear();
    out.beforeValues.clear();
    out.afterValues.clear();
    out.pkColumns.clear();
    for (const auto &v : root.value(QLatin1String("pk")).toArray())
        out.pkColumns.append(v.toString());

    const QJsonObject afterObj = root.value(QLatin1String("after")).toObject();
    const QJsonObject beforeObj = root.value(QLatin1String("before")).toObject();
    const QJsonObject keySource = !afterObj.isEmpty() ? afterObj : beforeObj;
    const QStringList keys = keySource.keys();
    out.columns = keys;
    for (int i = 0; i < int(keys.size()); ++i) {
        const QString &k = keys.at(i);
        const QJsonValue av = afterObj.value(k);
        const QJsonValue bv = beforeObj.value(k);
        out.afterValues.append((av.isNull() || av.isUndefined()) ? QVariant{} : av.toVariant());
        out.beforeValues.append((bv.isNull() || bv.isUndefined()) ? QVariant{} : bv.toVariant());
    }
    return true;
}

QVector<CdcRawEvent> ExternalCdcAdapter::readFromNdjsonFile(const QString &filePath,
                                                            qint64 afterSequence,
                                                            int maxEvents,
                                                            QString *errorOut) {
    QVector<CdcRawEvent> out;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = file.errorString();
        return out;
    }
    qint64 lineSeq = 0;
    const int limit = qMax(1, maxEvents);
    while (!file.atEnd() && int(out.size()) < limit) {
        const QByteArray line = file.readLine();
        ++lineSeq;
        if (line.trimmed().isEmpty())
            continue;
        CdcRawEvent ev;
        if (!parseJsonLine(line, ev))
            continue;
        if (ev.cursor.sequence <= 0)
            ev.cursor.sequence = lineSeq;
        if (ev.cursor.sequence <= afterSequence)
            continue;
        out.push_back(std::move(ev));
    }
    return out;
}

NativeCdcQuerySpec buildNativeCdcQuerySpec(DatabaseKind kind,
                                           const QString &schema,
                                           const QString &table,
                                           const CdcCursor &from,
                                           int maxEvents) {
    NativeCdcQuerySpec spec;
    const int limit = qBound(1, maxEvents, 10000);
    if (migration_detail::isPostgresFamily(kind)) {
        spec.supported = true;
        spec.engineLabel = QStringLiteral("PostgreSQL Logical Replication (pg_logical_slot_get_changes)");
        spec.probeSql = QStringLiteral("SHOW wal_level");
        spec.readSql = QStringLiteral(
            "SELECT lsn::text, xid::text, data FROM pg_logical_slot_get_changes('%1', NULL, %2)")
                           .arg(from.engine.isEmpty() ? QStringLiteral("quesail_cdc_slot") : from.engine)
                           .arg(limit);
        spec.remediationSql = QStringLiteral("ALTER SYSTEM SET wal_level = logical;");
        spec.notes = QStringLiteral("需超级用户或 REPLICATION 权限并创建 logical replication slot。");
        return spec;
    }
    if (isMySqlFamily(kind)) {
        spec.supported = true;
        spec.engineLabel = QStringLiteral("MySQL Binlog / GTID");
        spec.probeSql = QStringLiteral("SHOW VARIABLES WHERE Variable_name IN ('log_bin','binlog_format','binlog_row_image','gtid_mode')");
        spec.readSql = QStringLiteral("SHOW BINLOG EVENTS LIMIT %1").arg(limit);
        spec.remediationSql = QStringLiteral("SET PERSIST binlog_format = 'ROW'; SET PERSIST binlog_row_image = 'FULL';");
        spec.notes = QStringLiteral("生产大规模场景建议配合 Debezium / Canal 通过 ExternalCdcAdapter 接入。");
        return spec;
    }
    if (kind == DatabaseKind::SQLServer) {
        spec.supported = true;
        spec.engineLabel = QStringLiteral("SQL Server Change Tracking / CDC");
        spec.probeSql = QStringLiteral("SELECT is_cdc_enabled FROM sys.databases WHERE name = DB_NAME()");
        const QString sch = schema.isEmpty() ? QStringLiteral("dbo") : schema;
        const QString ver = from.position.isEmpty() ? QStringLiteral("0") : from.position;
        spec.readSql = QStringLiteral("SELECT TOP (%1) * FROM CHANGETABLE(CHANGES [%2].[%3], %4) AS CT")
                           .arg(limit).arg(sch, table, ver);
        spec.remediationSql = QStringLiteral("EXEC sys.sp_cdc_enable_db;");
        spec.notes = QStringLiteral("支持 Change Tracking 与完整 CDC 双通道增量读取。");
        return spec;
    }
    if (migration_detail::isOracleFamily(kind)) {
        spec.supported = true;
        spec.engineLabel = QStringLiteral("Oracle LogMiner / Flashback SCN");
        spec.probeSql = QStringLiteral("SELECT log_mode, supplemental_log_data_min FROM v$database");
        spec.readSql = QStringLiteral(
            "SELECT scn, operation, seg_owner, table_name, sql_redo FROM v$logmnr_contents WHERE ROWNUM <= %1").arg(limit);
        spec.remediationSql = QStringLiteral("ALTER DATABASE ADD SUPPLEMENTAL LOG DATA;");
        spec.notes = QStringLiteral("需开启 ARCHIVELOG 与最小补充日志。");
        return spec;
    }
    spec.supported = false;
    spec.engineLabel = QStringLiteral("Watermark Incremental Fallback");
    spec.notes = QStringLiteral("该源库无内置日志订阅，已自动支持通用水位增量或外部 Debezium/Kafka 流接入。");
    return spec;
}

QVector<PreCheckItem> assessScaleAndOnlineReadiness(
    Database *srcDb,
    const ConnectionProfile &source,
    const MigrationTaskPlan &plan,
    const ScaleMigrationOptions &scaleOpts,
    const Cancellation &cancel) {
    QVector<PreCheckItem> items;
    Q_UNUSED(plan);
    const DatabaseKind k = source.driver;

    if (scaleOpts.availabilityMode == MigrationAvailabilityMode::ConsistentSnapshot) {
        PreCheckItem item;
        item.category = QStringLiteral("一致快照能力");
        const bool nativeSnap = migration_detail::isPostgresFamily(k) || isMySqlFamily(k) ||
                                migration_detail::isOracleFamily(k) || k == DatabaseKind::SQLServer;
        item.severity = nativeSnap ? PreCheckSeverity::Pass : PreCheckSeverity::Warning;
        item.title = nativeSnap
                         ? QStringLiteral("源库支持无锁/低锁一致快照锚点")
                         : QStringLiteral("源库不支持跨连接一致快照，将降级为表级快照");
        item.detail = nativeSnap
                          ? QStringLiteral("迁移期间将导出统一快照令牌（PG Exported Snapshot / MySQL GTID / Oracle SCN）供并发分片共享。")
                          : QStringLiteral("建议在低峰窗口执行，或勾选离线极速模式以获取最高吞吐。");
        items.push_back(std::move(item));
    }

    if (scaleOpts.availabilityMode == MigrationAvailabilityMode::OnlineCdcCutover) {
        const NativeCdcQuerySpec spec = buildNativeCdcQuerySpec(k, {}, {}, {}, 10);
        PreCheckItem item;
        item.category = QStringLiteral("在线不停机 CDC 就绪检查");
        if (scaleOpts.onlineCdc.cdcEngine == QLatin1String("external")) {
            item.severity = scaleOpts.onlineCdc.externalStreamFile.trimmed().isEmpty()
                                ? PreCheckSeverity::Warning
                                : PreCheckSeverity::Pass;
            item.title = QStringLiteral("外部 CDC 流适配器（Debezium / SeaTunnel / Kafka NDJSON）");
            item.detail = item.severity == PreCheckSeverity::Warning
                              ? QStringLiteral("请指定外部 NDJSON 变更流文件路径。")
                              : quesail::trText(QStringLiteral("已配置外部变更流：%1")).arg(scaleOpts.onlineCdc.externalStreamFile);
            items.push_back(std::move(item));
        } else if (scaleOpts.onlineCdc.cdcEngine == QLatin1String("watermark")) {
            item.severity = scaleOpts.onlineCdc.watermarkColumn.trimmed().isEmpty()
                                ? PreCheckSeverity::Warning
                                : PreCheckSeverity::Pass;
            item.title = QStringLiteral("通用水位增量模式（全库兼容）");
            item.detail = item.severity == PreCheckSeverity::Warning
                              ? QStringLiteral("请填写增量水位列名（例如 updated_at）。")
                              : QStringLiteral("仅捕获新增与更新，建议源表采用软删除标记。");
            items.push_back(std::move(item));
        } else if (spec.supported) {
            item.severity = PreCheckSeverity::Pass;
            item.title = quesail::trText(QStringLiteral("原生 CDC 通道：%1")).arg(spec.engineLabel);
            item.detail = spec.notes;
            if (srcDb && !spec.probeSql.isEmpty()) {
                try {
                    const QueryResult qr = srcDb->execute(spec.probeSql, {8, 4096, 512}, cancel);
                    if (qr.error.isEmpty() && !qr.rows.isEmpty()) {
                        if (migration_detail::isPostgresFamily(k)) {
                            const QString wal = qr.rows.front().value(0).toString().trimmed().toLower();
                            if (wal != QLatin1String("logical")) {
                                item.severity = PreCheckSeverity::Warning;
                                item.detail = quesail::trText(QStringLiteral("当前 wal_level=%1，建议执行：%2")).arg(wal, spec.remediationSql);
                            }
                        }
                    }
                } catch (const std::exception &) {
                }
            }
            items.push_back(std::move(item));
        } else {
            item.severity = PreCheckSeverity::Warning;
            item.title = QStringLiteral("源库不支持原生日志 CDC，可自动降级为水位增量或接入外部流");
            item.detail = spec.notes;
            items.push_back(std::move(item));
        }
    }

    if (scaleOpts.executionTopology == MigrationExecutionTopology::DistributedCluster &&
        scaleOpts.remoteCoordinatorUrl.trimmed().isEmpty()) {
        PreCheckItem item;
        item.category = QStringLiteral("分布式调度拓扑");
        item.severity = PreCheckSeverity::Warning;
        item.title = QStringLiteral("未配置分布式 Coordinator URL");
        item.detail = QStringLiteral("请填写 services/web-api 控制面地址（例如 https://quesail-master/api/v1），否则将回退为本机并发模式。");
        items.push_back(std::move(item));
    }

    return items;
}

} // namespace quesail
