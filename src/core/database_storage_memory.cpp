// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QRegularExpression>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

qint64 toNonNegInt(const QVariant &v) {
    bool ok = false;
    const qlonglong n = v.toLongLong(&ok);
    if (ok)
        return n >= 0 ? qint64(n) : 0;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d) && d >= 0.0) ? qint64(d) : 0;
}

double toDoubleOrNeg(const QVariant &v) {
    bool ok = false;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d)) ? d : -1.0;
}

qint64 parseSizeStringToBytes(const QString &raw) {
    const QString s = raw.trimmed();
    if (s.isEmpty())
        return -1;
    bool directOk = false;
    const qlonglong direct = s.toLongLong(&directOk);
    if (directOk)
        return direct >= 0 ? qint64(direct) : -1;
    static const QRegularExpression re(QStringLiteral("^\\s*([0-9]+(?:\\.[0-9]+)?)\\s*([A-Za-z]*)\\s*$"));
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch())
        return -1;
    bool numOk = false;
    const double val = m.captured(1).toDouble(&numOk);
    if (!numOk || !std::isfinite(val) || val < 0.0)
        return -1;
    const QString unit = m.captured(2).toLower();
    double mul = 1.0;
    if (unit.isEmpty() || unit == QLatin1String("b") || unit == QLatin1String("bytes"))
        mul = 1.0;
    else if (unit == QLatin1String("k") || unit == QLatin1String("kb") || unit == QLatin1String("kib"))
        mul = 1024.0;
    else if (unit == QLatin1String("m") || unit == QLatin1String("mb") || unit == QLatin1String("mib"))
        mul = 1024.0 * 1024.0;
    else if (unit == QLatin1String("g") || unit == QLatin1String("gb") || unit == QLatin1String("gib"))
        mul = 1024.0 * 1024.0 * 1024.0;
    else if (unit == QLatin1String("t") || unit == QLatin1String("tb") || unit == QLatin1String("tib"))
        mul = 1024.0 * 1024.0 * 1024.0 * 1024.0;
    else
        return -1;
    return qint64(val * mul);
}

qint64 parsePgSettingBytes(const QString &setting, const QString &unit) {
    bool ok = false;
    const qlonglong val = setting.trimmed().toLongLong(&ok);
    if (!ok || val < 0)
        return parseSizeStringToBytes(setting);
    const QString u = unit.trimmed().toLower();
    if (u == QLatin1String("8kb"))
        return qint64(val) * 8192LL;
    if (u == QLatin1String("16kb"))
        return qint64(val) * 16384LL;
    if (u == QLatin1String("kb"))
        return qint64(val) * 1024LL;
    if (u == QLatin1String("mb"))
        return qint64(val) * 1024LL * 1024LL;
    if (u == QLatin1String("gb"))
        return qint64(val) * 1024LL * 1024LL * 1024LL;
    return qint64(val);
}

QueryLimits memoryQueryLimits() {
    QueryLimits lim;
    lim.maxRows = 500;
    lim.maxCellBytes = 65536;
    lim.maxBytes = 8 * 1024 * 1024;
    return lim;
}

QueryResult safeMemoryQuery(Database &db, const QString &sql, const Cancellation &cancel) {
    QueryResult qr;
    if (cancel && cancel->load()) {
        qr.cancelled = true;
        return qr;
    }
    try {
        qr = db.execute(sql, memoryQueryLimits(), cancel);
    } catch (const std::exception &ex) {
        qr.error = QString::fromUtf8(ex.what());
    }
    return qr;
}

void addMemoryItem(DatabaseStorageSnapshot &snap,
                   const QString &name,
                   qint64 usedBytes,
                   qint64 limitBytes = -1,
                   double usagePercent = -1.0,
                   const QString &detail = {}) {
    StorageUsageItem item;
    item.kind = StorageBreakdownKind::Memory;
    item.name = name;
    item.totalBytes = usedBytes;
    item.limitBytes = limitBytes;
    item.usagePercent = usagePercent;
    item.detail = detail;
    snap.memoryItems.append(item);
}

} // namespace

namespace detail {

void collectMySqlMemory(Database &db,
                        bool summaryOnly,
                        const Cancellation &cancel,
                        DatabaseStorageSnapshot &snap) {
    if (cancel && cancel->load())
        return;
    QHash<QString, qint64> vars;
    const auto varRes = safeMemoryQuery(
        db,
        QStringLiteral("SHOW GLOBAL VARIABLES WHERE Variable_name IN "
                       "('innodb_buffer_pool_size','key_buffer_size','tmp_table_size',"
                       "'max_heap_table_size','innodb_log_buffer_size')"),
        cancel);
    if (varRes.error.isEmpty()) {
        for (int i = 0; i < int(varRes.rows.size()); ++i)
            vars.insert(varRes.rows.at(i).value(0).toString().toLower(), toNonNegInt(varRes.rows.at(i).value(1)));
    }
    QHash<QString, qint64> status;
    const auto stRes = safeMemoryQuery(
        db,
        QStringLiteral("SHOW GLOBAL STATUS WHERE Variable_name IN "
                       "('Innodb_buffer_pool_bytes_data','Innodb_buffer_pool_pages_data',"
                       "'Innodb_buffer_pool_pages_total','Innodb_buffer_pool_pages_free',"
                       "'Innodb_buffer_pool_pages_dirty')"),
        cancel);
    if (stRes.error.isEmpty()) {
        for (int i = 0; i < int(stRes.rows.size()); ++i)
            status.insert(stRes.rows.at(i).value(0).toString().toLower(), toNonNegInt(stRes.rows.at(i).value(1)));
    }
    const qint64 bpSize = vars.value(QStringLiteral("innodb_buffer_pool_size"), 0);
    const qint64 pagesTotal = status.value(QStringLiteral("innodb_buffer_pool_pages_total"), 0);
    const qint64 pagesData = status.value(QStringLiteral("innodb_buffer_pool_pages_data"), 0);
    const qint64 pagesFree = status.value(QStringLiteral("innodb_buffer_pool_pages_free"), 0);
    const qint64 pagesDirty = status.value(QStringLiteral("innodb_buffer_pool_pages_dirty"), 0);
    const qint64 bytesData = status.value(QStringLiteral("innodb_buffer_pool_bytes_data"), 0);
    const qint64 bpLimit = bpSize > 0 ? bpSize : pagesTotal * 16384LL;
    const qint64 bpUsed = bytesData > 0 ? bytesData : pagesData * 16384LL;
    if (bpLimit > 0 || bpUsed > 0) {
        const double pct = bpLimit > 0 ? double(bpUsed) * 100.0 / double(bpLimit) : -1.0;
        snap.memoryUsedBytes = bpUsed;
        snap.memoryLimitBytes = bpLimit > 0 ? bpLimit : -1;
        snap.memoryUsagePercent = pct;
        snap.memoryLabel = QStringLiteral("InnoDB Buffer Pool");
        addMemoryItem(snap, QStringLiteral("InnoDB Buffer Pool"), bpUsed, bpLimit > 0 ? bpLimit : -1, pct,
                      quesail::trText(QStringLiteral("空闲页 %1 · 脏页 %2")).arg(pagesFree).arg(pagesDirty));
    }
    const QStringList cfgKeys{
        QStringLiteral("key_buffer_size"),
        QStringLiteral("tmp_table_size"),
        QStringLiteral("max_heap_table_size"),
        QStringLiteral("innodb_log_buffer_size"),
    };
    for (int i = 0; i < int(cfgKeys.size()); ++i) {
        const QString &k = cfgKeys.at(i);
        if (vars.contains(k) && vars.value(k) > 0)
            addMemoryItem(snap, k, vars.value(k), -1, -1.0, quesail::trText(QStringLiteral("配置上限")));
    }
    if (!summaryOnly && !(cancel && cancel->load())) {
        const auto psRes = safeMemoryQuery(
            db,
            QStringLiteral("SELECT EVENT_NAME, CURRENT_NUMBER_OF_BYTES_USED, HIGH_NUMBER_OF_BYTES_USED "
                           "FROM performance_schema.memory_summary_global_by_event_name "
                           "WHERE CURRENT_NUMBER_OF_BYTES_USED > 0 "
                           "ORDER BY CURRENT_NUMBER_OF_BYTES_USED DESC LIMIT 10"),
            cancel);
        if (psRes.error.isEmpty()) {
            for (int i = 0; i < int(psRes.rows.size()); ++i) {
                const auto &r = psRes.rows.at(i);
                const qint64 cur = toNonNegInt(r.value(1));
                const qint64 peak = toNonNegInt(r.value(2));
                addMemoryItem(snap, r.value(0).toString(), cur, peak > 0 ? peak : -1, -1.0,
                              quesail::trText(QStringLiteral("performance_schema 实时分配（峰值对比）")));
            }
        }
    }
}

void collectPostgresMemory(Database &db,
                           bool summaryOnly,
                           const Cancellation &cancel,
                           DatabaseStorageSnapshot &snap) {
    if (cancel && cancel->load())
        return;
    QHash<QString, qint64> pgMemCfg;
    const auto cfgRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT name, setting, COALESCE(unit,'') FROM pg_catalog.pg_settings "
                       "WHERE name IN ('shared_buffers','work_mem','maintenance_work_mem',"
                       "'effective_cache_size','max_process_memory','cstore_buffers')"),
        cancel);
    if (cfgRes.error.isEmpty()) {
        for (int i = 0; i < int(cfgRes.rows.size()); ++i) {
            const auto &r = cfgRes.rows.at(i);
            pgMemCfg.insert(r.value(0).toString(),
                            parsePgSettingBytes(r.value(1).toString(), r.value(2).toString()));
        }
    }
    bool gotRealProcessMem = false;
    const auto pvRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT memorytype, memorymbytes FROM pv_total_memory_detail"),
        cancel);
    if (pvRes.error.isEmpty() && !pvRes.rows.isEmpty()) {
        qint64 maxProc = -1;
        qint64 usedProc = -1;
        for (int i = 0; i < int(pvRes.rows.size()); ++i) {
            const auto &r = pvRes.rows.at(i);
            const QString mtype = r.value(0).toString();
            const qint64 bytes = toNonNegInt(r.value(1)) * 1024LL * 1024LL;
            if (mtype == QLatin1String("max_process_memory"))
                maxProc = bytes;
            else if (mtype == QLatin1String("process_used_memory"))
                usedProc = bytes;
            if (bytes > 0)
                addMemoryItem(snap, mtype, bytes, -1, -1.0, QStringLiteral("pv_total_memory_detail"));
        }
        if (usedProc >= 0) {
            gotRealProcessMem = true;
            snap.memoryUsedBytes = usedProc;
            snap.memoryLimitBytes = maxProc > 0 ? maxProc : -1;
            snap.memoryUsagePercent = maxProc > 0 ? double(usedProc) * 100.0 / double(maxProc) : -1.0;
            snap.memoryLabel = QStringLiteral("进程内存 / max_process_memory");
        }
    }
    const qint64 sharedBuf = pgMemCfg.value(QStringLiteral("shared_buffers"), -1);
    const qint64 effCache = pgMemCfg.value(QStringLiteral("effective_cache_size"), -1);
    if (!gotRealProcessMem && sharedBuf >= 0) {
        snap.memoryUsedBytes = sharedBuf;
        snap.memoryLimitBytes = effCache > 0 ? effCache : -1;
        snap.memoryUsagePercent = -1.0; // config-only, avoid false alert
        snap.memoryLabel = QStringLiteral("shared_buffers (配置)");
    }
    for (auto it = pgMemCfg.cbegin(); it != pgMemCfg.cend(); ++it) {
        if (it.value() > 0)
            addMemoryItem(snap, it.key(), it.value(), -1, -1.0, quesail::trText(QStringLiteral("pg_settings 配置参数")));
    }
    if (!summaryOnly && !(cancel && cancel->load())) {
        const auto ctxRes = safeMemoryQuery(
            db,
            QStringLiteral("SELECT COALESCE(SUM(used_bytes),0)::bigint, COALESCE(SUM(total_bytes),0)::bigint "
                           "FROM pg_catalog.pg_backend_memory_contexts"),
            cancel);
        if (ctxRes.error.isEmpty() && !ctxRes.rows.isEmpty()) {
            const qint64 ctxUsed = toNonNegInt(ctxRes.rows.at(0).value(0));
            const qint64 ctxTotal = toNonNegInt(ctxRes.rows.at(0).value(1));
            if (ctxUsed > 0 || ctxTotal > 0) {
                const double pct = ctxTotal > 0 ? double(ctxUsed) * 100.0 / double(ctxTotal) : -1.0;
                addMemoryItem(snap, QStringLiteral("pg_backend_memory_contexts"), ctxUsed,
                              ctxTotal > 0 ? ctxTotal : -1, pct,
                              quesail::trText(QStringLiteral("当前会话后台内存上下文")));
            }
        }
    }
}

void collectOracleFamilyMemory(Database &db,
                               DatabaseKind driver,
                               const Cancellation &cancel,
                               DatabaseStorageSnapshot &snap) {
    if (cancel && cancel->load())
        return;
    if (driver == DatabaseKind::Dameng) {
        qint64 poolTotal = 0;
        qint64 poolData = 0;
        const auto mpRes = safeMemoryQuery(
            db,
            QStringLiteral("SELECT NAME, TOTAL_SIZE, RESERVED_SIZE, DATA_SIZE "
                           "FROM V$MEM_POOL ORDER BY TOTAL_SIZE DESC"),
            cancel);
        if (mpRes.error.isEmpty() && !mpRes.rows.isEmpty()) {
            for (int i = 0; i < int(mpRes.rows.size()) && i < 20; ++i) {
                const auto &r = mpRes.rows.at(i);
                const qint64 totalSz = toNonNegInt(r.value(1));
                const qint64 reservedSz = toNonNegInt(r.value(2));
                const qint64 dataSz = toNonNegInt(r.value(3));
                poolTotal += totalSz;
                poolData += dataSz;
                const double pct = totalSz > 0 ? double(dataSz) * 100.0 / double(totalSz) : -1.0;
                addMemoryItem(snap, r.value(0).toString(), dataSz, totalSz > 0 ? totalSz : -1, pct,
                              quesail::trText(QStringLiteral("保留 %1")).arg(formatUsageBytes(reservedSz)));
            }
        }
        const auto bpRes = safeMemoryQuery(
            db,
            QStringLiteral("SELECT SUM(N_PAGES * PAGE_SIZE), SUM(FREE * PAGE_SIZE) FROM V$BUFFERPOOL"),
            cancel);
        if (bpRes.error.isEmpty() && !bpRes.rows.isEmpty()) {
            const qint64 bpTotal = toNonNegInt(bpRes.rows.at(0).value(0));
            const qint64 bpFree = toNonNegInt(bpRes.rows.at(0).value(1));
            const qint64 bpUsed = qMax<qint64>(0, bpTotal - bpFree);
            if (bpTotal > 0) {
                const double pct = double(bpUsed) * 100.0 / double(bpTotal);
                addMemoryItem(snap, QStringLiteral("BufferPool"), bpUsed, bpTotal, pct,
                              quesail::trText(QStringLiteral("空闲 %1")).arg(formatUsageBytes(bpFree)));
                poolTotal += bpTotal;
                poolData += bpUsed;
            }
        }
        if (poolTotal > 0 || poolData > 0) {
            snap.memoryUsedBytes = poolData;
            snap.memoryLimitBytes = poolTotal > 0 ? poolTotal : -1;
            snap.memoryUsagePercent = poolTotal > 0 ? double(poolData) * 100.0 / double(poolTotal) : -1.0;
            snap.memoryLabel = QStringLiteral("达梦内存池 / BufferPool");
        }
        return;
    }

    qint64 sgaTotal = 0;
    const auto sgaRes = safeMemoryQuery(db, QStringLiteral("SELECT name, value FROM v$sga"), cancel);
    if (sgaRes.error.isEmpty()) {
        for (int i = 0; i < int(sgaRes.rows.size()); ++i) {
            const auto &r = sgaRes.rows.at(i);
            const qint64 val = toNonNegInt(r.value(1));
            sgaTotal += val;
            addMemoryItem(snap, QStringLiteral("SGA · ") + r.value(0).toString(), val, -1, -1.0,
                          quesail::trText(QStringLiteral("v$sga 组件")));
        }
    }
    qint64 sgaFree = 0;
    const auto sgaFreeRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT COALESCE(SUM(bytes), 0) FROM v$sgastat WHERE LOWER(name) LIKE '%free memory%'"),
        cancel);
    if (sgaFreeRes.error.isEmpty() && !sgaFreeRes.rows.isEmpty()) {
        sgaFree = qMin(sgaTotal, toNonNegInt(sgaFreeRes.rows.at(0).value(0)));
        if (sgaFree > 0) {
            addMemoryItem(snap, QStringLiteral("SGA · free memory"), sgaFree, sgaTotal > 0 ? sgaTotal : -1,
                          sgaTotal > 0 ? double(sgaFree) * 100.0 / double(sgaTotal) : -1.0,
                          quesail::trText(QStringLiteral("v$sga 组件")));
        }
    }
    qint64 pgaTarget = 0;
    qint64 pgaAlloc = 0;
    const auto pgaRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT name, value FROM v$pgastat WHERE name IN "
                       "('aggregate PGA target parameter','total PGA allocated',"
                       "'total PGA inuse','maximum PGA allocated')"),
        cancel);
    if (pgaRes.error.isEmpty()) {
        for (int i = 0; i < int(pgaRes.rows.size()); ++i) {
            const auto &r = pgaRes.rows.at(i);
            const QString name = r.value(0).toString();
            const qint64 val = toNonNegInt(r.value(1));
            if (name == QLatin1String("aggregate PGA target parameter"))
                pgaTarget = qMax(pgaTarget, val);
            else if (name == QLatin1String("total PGA allocated"))
                pgaAlloc = qMax(pgaAlloc, val);
            addMemoryItem(snap, QStringLiteral("PGA · ") + name, val, -1, -1.0,
                          quesail::trText(QStringLiteral("v$pgastat 统计")));
        }
    }
    qint64 sgaMax = 0;
    qint64 memMaxTarget = 0;
    qint64 pgaParamTarget = 0;
    qint64 pgaParamLimit = 0;
    const auto paramRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT name, value FROM v$parameter WHERE name IN "
                       "('sga_max_size','sga_target','memory_target','memory_max_target',"
                       "'pga_aggregate_target','pga_aggregate_limit')"),
        cancel);
    if (paramRes.error.isEmpty()) {
        for (int i = 0; i < int(paramRes.rows.size()); ++i) {
            const QString name = paramRes.rows.at(i).value(0).toString();
            const qint64 val = toNonNegInt(paramRes.rows.at(i).value(1));
            if (name == QLatin1String("sga_max_size"))
                sgaMax = val;
            else if (name == QLatin1String("memory_max_target"))
                memMaxTarget = val;
            else if (name == QLatin1String("pga_aggregate_target"))
                pgaParamTarget = val;
            else if (name == QLatin1String("pga_aggregate_limit"))
                pgaParamLimit = val;
        }
    }
    const qint64 effectivePgaBudget = qMax(pgaTarget, pgaParamTarget > 0 ? pgaParamTarget : pgaParamLimit);
    const qint64 sgaUsed = qMax<qint64>(0, sgaTotal - sgaFree);
    const qint64 used = sgaUsed + pgaAlloc;
    const qint64 limit = qMax(memMaxTarget, qMax(sgaMax + effectivePgaBudget, sgaTotal + effectivePgaBudget));
    if (used > 0 || limit > 0) {
        snap.memoryUsedBytes = used;
        snap.memoryLimitBytes = limit > 0 ? limit : -1;
        snap.memoryUsagePercent = limit > 0 ? double(used) * 100.0 / double(limit) : -1.0;
        snap.memoryLabel = QStringLiteral("SGA + PGA");
    }
}

void collectSqlServerMemory(Database &db,
                            const Cancellation &cancel,
                            DatabaseStorageSnapshot &snap) {
    if (cancel && cancel->load())
        return;
    const auto procRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT physical_memory_in_use_kb * 1024, large_page_allocations_kb * 1024, "
                       "locked_page_allocations_kb * 1024, memory_utilization_percentage "
                       "FROM sys.dm_os_process_memory"),
        cancel);
    const auto sysRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT total_physical_memory_kb * 1024, available_physical_memory_kb * 1024 "
                       "FROM sys.dm_os_sys_memory"),
        cancel);
    const auto cfgRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT CAST(value_in_use AS BIGINT) * 1048576 "
                       "FROM sys.configurations WHERE name = 'max server memory (MB)'"),
        cancel);
    qint64 procUsed = -1;
    double procUtil = -1.0;
    if (procRes.error.isEmpty() && !procRes.rows.isEmpty()) {
        const auto &r = procRes.rows.at(0);
        procUsed = toNonNegInt(r.value(0));
        const qint64 largePg = toNonNegInt(r.value(1));
        const qint64 lockedPg = toNonNegInt(r.value(2));
        procUtil = toDoubleOrNeg(r.value(3));
        addMemoryItem(snap, QStringLiteral("physical_memory_in_use"), procUsed, -1, procUtil,
                      quesail::trText(QStringLiteral("大页 %1 · 锁定页 %2"))
                          .arg(formatUsageBytes(largePg), formatUsageBytes(lockedPg)));
    }
    qint64 totalPhys = -1;
    if (sysRes.error.isEmpty() && !sysRes.rows.isEmpty()) {
        totalPhys = toNonNegInt(sysRes.rows.at(0).value(0));
        const qint64 availPhys = toNonNegInt(sysRes.rows.at(0).value(1));
        addMemoryItem(snap, QStringLiteral("OS total_physical_memory"), totalPhys, -1, -1.0,
                      quesail::trText(QStringLiteral("可用 %1")).arg(formatUsageBytes(availPhys)));
    }
    qint64 maxServerMem = -1;
    if (cfgRes.error.isEmpty() && !cfgRes.rows.isEmpty()) {
        const qint64 rawMax = toNonNegInt(cfgRes.rows.at(0).value(0));
        // Default sentinel 2147483647 MB means unlimited.
        if (rawMax > 0 && rawMax < 2147483640LL * 1048576LL) {
            maxServerMem = rawMax;
            addMemoryItem(snap, QStringLiteral("max server memory"), maxServerMem, -1, -1.0,
                          quesail::trText(QStringLiteral("sys.configurations 上限")));
        }
    }
    if (procUsed >= 0) {
        qint64 effLimit = -1;
        if (maxServerMem > 0 && totalPhys > 0)
            effLimit = qMin(maxServerMem, totalPhys);
        else if (maxServerMem > 0)
            effLimit = maxServerMem;
        else if (totalPhys > 0)
            effLimit = totalPhys;
        snap.memoryUsedBytes = procUsed;
        snap.memoryLimitBytes = effLimit;
        snap.memoryUsagePercent = effLimit > 0 ? double(procUsed) * 100.0 / double(effLimit) : procUtil;
        snap.memoryLabel = QStringLiteral("SQL Server 进程内存");
    }
}

void collectClickHouseMemory(Database &db,
                             const Cancellation &cancel,
                             DatabaseStorageSnapshot &snap) {
    if (cancel && cancel->load())
        return;
    QHash<QString, qint64> chMem;
    const auto asyncRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT metric, value FROM system.asynchronous_metrics WHERE metric IN "
                       "('MemoryResident','MemoryVirtual','OSMemoryTotal','OSMemoryAvailable',"
                       "'MarkCacheBytes','UncompressedCacheBytes')"),
        cancel);
    if (asyncRes.error.isEmpty()) {
        for (int i = 0; i < int(asyncRes.rows.size()); ++i) {
            const QString k = asyncRes.rows.at(i).value(0).toString();
            const qint64 v = toNonNegInt(asyncRes.rows.at(i).value(1));
            chMem.insert(k, v);
            addMemoryItem(snap, k, v, -1, -1.0, QStringLiteral("system.asynchronous_metrics"));
        }
    }
    const auto metRes = safeMemoryQuery(
        db,
        QStringLiteral("SELECT metric, value FROM system.metrics WHERE metric = 'MemoryTracking'"),
        cancel);
    if (metRes.error.isEmpty() && !metRes.rows.isEmpty()) {
        const qint64 tracked = toNonNegInt(metRes.rows.at(0).value(1));
        chMem.insert(QStringLiteral("MemoryTracking"), tracked);
        addMemoryItem(snap, QStringLiteral("MemoryTracking"), tracked, -1, -1.0,
                      quesail::trText(QStringLiteral("system.metrics 实时跟踪内存")));
    }
    const qint64 used = chMem.contains(QStringLiteral("MemoryTracking"))
                            ? chMem.value(QStringLiteral("MemoryTracking"))
                            : chMem.value(QStringLiteral("MemoryResident"), -1);
    const qint64 limit = chMem.value(QStringLiteral("OSMemoryTotal"), -1);
    if (used >= 0) {
        snap.memoryUsedBytes = used;
        snap.memoryLimitBytes = limit > 0 ? limit : -1;
        snap.memoryUsagePercent = limit > 0 ? double(used) * 100.0 / double(limit) : -1.0;
        snap.memoryLabel = QStringLiteral("ClickHouse 内存占用");
    }
}

void collectFileDbMemory(Database &db,
                         const ConnectionProfile &profile,
                         qint64 sqlitePageSize,
                         const Cancellation &cancel,
                         DatabaseStorageSnapshot &snap) {
    if (cancel && cancel->load())
        return;
    if (profile.driver == DatabaseKind::SQLite) {
        const auto cs = safeMemoryQuery(db, QStringLiteral("PRAGMA cache_size"), cancel);
        if (!cs.rows.isEmpty()) {
            const qlonglong rawCache = cs.rows.at(0).value(0).toLongLong();
            const qint64 pageSize = sqlitePageSize > 0 ? sqlitePageSize : 4096LL;
            const qint64 cacheBytes = rawCache < 0 ? qint64(-rawCache) * 1024LL : qint64(rawCache) * pageSize;
            if (cacheBytes > 0) {
                snap.memoryUsedBytes = cacheBytes;
                snap.memoryLabel = QStringLiteral("SQLite 页缓存 (配置)");
                addMemoryItem(snap, QStringLiteral("SQLite cache_size"), cacheBytes, -1, -1.0,
                              quesail::trText(QStringLiteral("PRAGMA cache_size=%1")).arg(rawCache));
            }
        }
    } else if (profile.driver == DatabaseKind::DuckDb) {
        const auto ds = safeMemoryQuery(
            db,
            QStringLiteral("SELECT memory_usage, memory_limit FROM pragma_database_size()"),
            cancel);
        if (ds.error.isEmpty() && !ds.rows.isEmpty()) {
            const qint64 used = parseSizeStringToBytes(ds.rows.at(0).value(0).toString());
            const qint64 limit = parseSizeStringToBytes(ds.rows.at(0).value(1).toString());
            if (used >= 0) {
                const double pct = limit > 0 ? double(used) * 100.0 / double(limit) : -1.0;
                snap.memoryUsedBytes = used;
                snap.memoryLimitBytes = limit > 0 ? limit : -1;
                snap.memoryUsagePercent = pct;
                snap.memoryLabel = QStringLiteral("DuckDB 内存占用");
                addMemoryItem(snap, QStringLiteral("DuckDB memory_usage"), used, limit > 0 ? limit : -1, pct,
                              QStringLiteral("pragma_database_size()"));
            }
        }
    }
}

} // namespace detail
} // namespace quesail
