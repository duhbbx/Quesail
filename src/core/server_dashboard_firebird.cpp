#include "server_dashboard_firebird.hpp"

#include "quesail/i18n.hpp"

#include <QHash>
#include <algorithm>

namespace quesail {
namespace {

QueryLimits monLimits() {
    QueryLimits limits;
    limits.maxRows = 50;
    limits.maxBytes = 1024 * 1024;
    limits.maxCellBytes = 4096;
    return limits;
}

QueryResult runMon(Database &db, const QString &sql, const Cancellation &cancel) {
    if (cancel && cancel->load())
        return {};
    try {
        return db.execute(sql, monLimits(), cancel);
    } catch (const std::exception &) {
        return {};
    }
}

double scalarMon(Database &db, const QString &sql, const Cancellation &cancel, double fallback = -1.0) {
    const auto res = runMon(db, sql, cancel);
    if (!res.error.isEmpty() || res.rows.isEmpty() || res.rows.front().isEmpty())
        return fallback;
    bool ok = false;
    const double val = res.rows.front().value(0).toDouble(&ok);
    return ok ? val : fallback;
}

QString fmtBytes(double bytes) {
    constexpr double kB = 1024.0;
    if (bytes >= kB * kB * kB) return QString::number(bytes / (kB * kB * kB), 'f', 2) + QStringLiteral(" GiB");
    if (bytes >= kB * kB) return QString::number(bytes / (kB * kB), 'f', 2) + QStringLiteral(" MiB");
    if (bytes >= kB) return QString::number(bytes / kB, 'f', 1) + QStringLiteral(" KiB");
    return QString::number(qRound64(bytes)) + QStringLiteral(" B");
}

} // namespace

ServerDashboardSnapshot collectFirebirdServerDashboard(Database &db,
                                                       const ConnectionProfile &,
                                                       const QString &version,
                                                       double latencyMs,
                                                       qint64 nowUtcMs,
                                                       const Cancellation &cancel) {
    ServerDashboardSnapshot snap;
    snap.serverVersion = version.isEmpty() ? QStringLiteral("Firebird") : version;
    snap.capturedAtUtcMs = nowUtcMs;
    snap.probeLatencyMs = latencyMs;
    snap.statusSectionTitle = quesail::trText(QStringLiteral("Firebird MON$ 指标"));

    QHash<QString, QString> vars;
    double dbBytes = -1.0;
    qint64 oit = 0, oat = 0, ost = 0, nextTx = 0;
    bool hasTxStats = false;

    const auto dbRes = runMon(db,
        QStringLiteral("SELECT MON$ODS_MAJOR, MON$ODS_MINOR, MON$PAGE_SIZE, MON$PAGE_BUFFERS, "
                       "MON$OLDEST_TRANSACTION, MON$OLDEST_ACTIVE, MON$OLDEST_SNAPSHOT, "
                       "MON$NEXT_TRANSACTION, MON$SWEEP_INTERVAL, MON$PAGES, "
                       "MON$FORCED_WRITES, MON$READ_ONLY, MON$SQL_DIALECT FROM MON$DATABASE"), cancel);
    if (dbRes.error.isEmpty() && !dbRes.rows.isEmpty()) {
        const auto &r = dbRes.rows.front();
        const int odsMaj = r.value(0).toInt();
        const int odsMin = r.value(1).toInt();
        const qint64 pageSize = r.value(2).toLongLong();
        const qint64 pageBuffers = r.value(3).toLongLong();
        oit = r.value(4).toLongLong();
        oat = r.value(5).toLongLong();
        ost = r.value(6).toLongLong();
        nextTx = r.value(7).toLongLong();
        const qint64 sweep = r.value(8).toLongLong();
        const qint64 pages = r.value(9).toLongLong();
        const bool forcedWrites = r.value(10).toInt() != 0;
        const bool readOnly = r.value(11).toInt() != 0;
        const int sqlDialect = r.value(12).toInt();
        hasTxStats = true;
        if (pageSize > 0 && pages >= 0) dbBytes = double(pageSize) * double(pages);
        vars.insert(QStringLiteral("ODS Version"), QStringLiteral("%1.%2").arg(odsMaj).arg(odsMin));
        vars.insert(QStringLiteral("Page Size"), QString::number(pageSize));
        vars.insert(QStringLiteral("Page Buffers"), QString::number(pageBuffers));
        vars.insert(QStringLiteral("Allocated Pages"), QString::number(pages));
        vars.insert(QStringLiteral("OIT (Oldest Transaction)"), QString::number(oit));
        vars.insert(QStringLiteral("OAT (Oldest Active)"), QString::number(oat));
        vars.insert(QStringLiteral("OST (Oldest Snapshot)"), QString::number(ost));
        vars.insert(QStringLiteral("Next Transaction"), QString::number(nextTx));
        vars.insert(QStringLiteral("Sweep Interval"), QString::number(sweep));
        vars.insert(QStringLiteral("Forced Writes"), forcedWrites ? QStringLiteral("ON") : QStringLiteral("OFF"));
        vars.insert(QStringLiteral("Read Only"), readOnly ? QStringLiteral("YES") : QStringLiteral("NO"));
        vars.insert(QStringLiteral("SQL Dialect"), QString::number(sqlDialect));
    } else if (!dbRes.error.isEmpty()) {
        snap.warnings << dbRes.error;
    }

    double cacheHit = -1.0;
    const auto ioRes = runMon(db,
        QStringLiteral("SELECT MON$PAGE_READS, MON$PAGE_WRITES, MON$PAGE_FETCHES, MON$PAGE_MARKS "
                       "FROM MON$IO_STATS WHERE MON$STAT_GROUP = 0"), cancel);
    if (ioRes.error.isEmpty() && !ioRes.rows.isEmpty()) {
        const auto &r = ioRes.rows.front();
        const double reads = r.value(0).toDouble();
        const double writes = r.value(1).toDouble();
        const double fetches = r.value(2).toDouble();
        const double marks = r.value(3).toDouble();
        cacheHit = fetches > 0.0 ? std::clamp((fetches - reads) * 100.0 / fetches, 0.0, 100.0) : 100.0;
        vars.insert(QStringLiteral("Page Reads"), QString::number(qRound64(reads)));
        vars.insert(QStringLiteral("Page Writes"), QString::number(qRound64(writes)));
        vars.insert(QStringLiteral("Page Fetches"), QString::number(qRound64(fetches)));
        vars.insert(QStringLiteral("Page Marks"), QString::number(qRound64(marks)));
    }

    double memUsed = -1.0;
    const auto memRes = runMon(db,
        QStringLiteral("SELECT MON$MEMORY_USED, MON$MEMORY_ALLOCATED "
                       "FROM MON$MEMORY_USAGE WHERE MON$STAT_GROUP = 0"), cancel);
    if (memRes.error.isEmpty() && !memRes.rows.isEmpty()) {
        const auto &r = memRes.rows.front();
        memUsed = std::max(0.0, r.value(0).toDouble());
        const double memAlloc = std::max(0.0, r.value(1).toDouble());
        vars.insert(QStringLiteral("Memory Used"), fmtBytes(memUsed));
        vars.insert(QStringLiteral("Memory Allocated"), fmtBytes(memAlloc));
    }

    const double totalConns = scalarMon(db, QStringLiteral("SELECT COUNT(*) FROM MON$ATTACHMENTS"), cancel);
    const double activeConns = scalarMon(db, QStringLiteral("SELECT COUNT(*) FROM MON$ATTACHMENTS WHERE MON$STATE = 1"), cancel);
    const double activeTx = scalarMon(db, QStringLiteral("SELECT COUNT(*) FROM MON$TRANSACTIONS WHERE MON$STATE = 1"), cancel);
    if (activeTx >= 0) vars.insert(QStringLiteral("Active Transactions"), QString::number(qRound64(activeTx)));

    const qint64 txGap = hasTxStats ? std::max<qint64>(0, nextTx - oat) : -1;
    const qint64 oitGap = hasTxStats ? std::max<qint64>(0, oat - oit) : -1;
    if (hasTxStats) {
        vars.insert(QStringLiteral("Transaction Gap (Next - OAT)"), QString::number(txGap));
        vars.insert(QStringLiteral("Sweep Gap (OAT - OIT)"), QString::number(oitGap));
        if (oitGap > 20000 || txGap > 20000)
            snap.warnings << quesail::trText(QStringLiteral("Firebird 事务代差偏大，建议检查长事务或执行 gfix -sweep。"));
    }

    snap.kpiCards = {
        {QStringLiteral("conns"), quesail::trText(QStringLiteral("活跃会话")),
         totalConns >= 0 ? QString::number(qRound64(totalConns)) : QStringLiteral("--"),
         activeConns >= 0 ? quesail::trText(QStringLiteral("执行中 %1")).arg(qRound64(activeConns)) : QString{},
         DashboardKpiIcon::Connections},
        {QStringLiteral("txgap"), quesail::trText(QStringLiteral("事务代差")),
         txGap >= 0 ? QString::number(txGap) : QStringLiteral("--"),
         hasTxStats ? QStringLiteral("OIT %1 / OAT %2").arg(oit).arg(oat) : QString{},
         DashboardKpiIcon::Transactions},
        {QStringLiteral("cache"), quesail::trText(QStringLiteral("缓存命中率")),
         cacheHit >= 0 ? QString::number(cacheHit, 'f', 2) + QLatin1Char('%') : QStringLiteral("--"),
         {}, DashboardKpiIcon::CacheHit},
        {QStringLiteral("size"), quesail::trText(QStringLiteral("数据库体积")),
         dbBytes >= 0 ? fmtBytes(dbBytes) : QStringLiteral("--"),
         {}, DashboardKpiIcon::Storage},
        {QStringLiteral("mem"), quesail::trText(QStringLiteral("内存占用")),
         memUsed >= 0 ? fmtBytes(memUsed) : QStringLiteral("--"),
         {}, DashboardKpiIcon::Storage},
        {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")),
         formatDashboardRate(latencyMs, DashboardUnit::Milliseconds),
         {}, DashboardKpiIcon::Latency},
    };

    snap.charts = {
        {QStringLiteral("latency"), quesail::trText(QStringLiteral("探活延迟")), DashboardUnit::Milliseconds,
         {{QStringLiteral("rtt"), QStringLiteral("RTT"), latencyMs, 0}}},
    };
    if (cacheHit >= 0) {
        snap.charts.push_back({QStringLiteral("cache"), quesail::trText(QStringLiteral("缓存命中率")), DashboardUnit::Percent,
                               {{QStringLiteral("hit"), quesail::trText(QStringLiteral("命中率")), cacheHit, 1}}});
    }
    if (totalConns >= 0) {
        snap.charts.push_back({QStringLiteral("sess"), quesail::trText(QStringLiteral("活跃会话")), DashboardUnit::Number,
                               {{QStringLiteral("sess"), quesail::trText(QStringLiteral("会话")), totalConns, 2}}});
    }
    if (memUsed >= 0) {
        snap.charts.push_back({QStringLiteral("mem"), quesail::trText(QStringLiteral("内存占用")), DashboardUnit::Bytes,
                               {{QStringLiteral("mem"), quesail::trText(QStringLiteral("内存")), memUsed, 3}}});
    }

    QStringList keys = vars.keys();
    keys.sort(Qt::CaseInsensitive);
    snap.statusVariables.reserve(keys.size());
    for (const auto &key : keys)
        snap.statusVariables.push_back({key, vars.value(key)});

    snap.nextCounters.capturedAtUtcMs = nowUtcMs;
    return snap;
}

} // namespace quesail
