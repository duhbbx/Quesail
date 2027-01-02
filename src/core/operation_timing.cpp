#include "quesail/operation_timing.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/chrome_trace.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QQueue>
#include <QThread>
#include <algorithm>
#include <atomic>

namespace quesail {
namespace {
constexpr char header[] = "timestamp_utc\tthread\toperation\telapsed_ms";
constexpr int metadataTraceMaxEntries = 128;

std::atomic<bool> gOpLogEnabled{true};
std::atomic<qint64> gOpLogThresholdMs{100};

const char *operationName(TimedOperation operation) {
    switch (operation) {
    case TimedOperation::UiEventLoopDelay: return "ui_event_loop_delay";
    case TimedOperation::QueryExecute: return "query_execute";
    case TimedOperation::SqlAnalyze: return "sql_analyze";
    case TimedOperation::Explain: return "explain";
    case TimedOperation::ApplyQueryResults: return "apply_query_results";
    case TimedOperation::QueryFirstRows: return "query_first_rows";
    case TimedOperation::ApplyQueryDetails: return "apply_query_details";
    case TimedOperation::OpenConnection: return "open_connection";
    case TimedOperation::TestConnection: return "test_connection";
    case TimedOperation::LoadCatalog: return "load_catalog";
    case TimedOperation::ApplyCatalog: return "apply_catalog";
    case TimedOperation::LoadMetadataCache: return "load_metadata_cache";
    case TimedOperation::RefreshMetadata: return "refresh_metadata";
    case TimedOperation::ReadTableData: return "read_table_data";
    case TimedOperation::ApplyTableData: return "apply_table_data";
    case TimedOperation::SaveTableData: return "save_table_data";
    case TimedOperation::ReadTableDefinition: return "read_table_definition";
    case TimedOperation::SaveTableDefinition: return "save_table_definition";
    case TimedOperation::ReadSourceDefinition: return "read_source_definition";
    case TimedOperation::SaveSourceDefinition: return "save_source_definition";
    case TimedOperation::SqlFormat: return "sql_format";
    case TimedOperation::SqlConvert: return "sql_convert";
    case TimedOperation::SqlOptimize: return "sql_optimize";
    case TimedOperation::ErImport: return "er_import";
    case TimedOperation::ErLayout: return "er_layout";
    case TimedOperation::ErDisplay: return "er_display";
    case TimedOperation::ErExport: return "er_export";
    case TimedOperation::BackupOrRestore: return "backup_or_restore";
    case TimedOperation::ReadSqlFile: return "read_sql_file";
    case TimedOperation::DisplaySqlFile: return "display_sql_file";
    case TimedOperation::SwitchWorkspaceTab: return "switch_workspace_tab";
    case TimedOperation::SwitchScriptRepo: return "switch_script_repo";
    case TimedOperation::ResultGridRender: return "result_grid_render";
    case TimedOperation::SchemaTreeExpand: return "schema_tree_expand";
    case TimedOperation::SqlCompletion: return "sql_completion";
    case TimedOperation::SqlDiagnostics: return "sql_diagnostics";
    case TimedOperation::StartupPhase: return "startup_phase";
    case TimedOperation::ShutdownPhase: return "shutdown_phase";
    case TimedOperation::SessionRestore: return "session_restore";
    }
    return "unknown";
}

struct OperationLog {
    QMutex mutex;
    QQueue<OperationTimingEntry> entries;
    quint64 revision = 0;
};

OperationLog &operationLog() {
    static OperationLog log;
    return log;
}

struct BreadcrumbLog {
    QMutex mutex;
    QQueue<OperationBreadcrumb> entries;
};

BreadcrumbLog &breadcrumbLog() {
    static BreadcrumbLog log;
    return log;
}

struct MetadataTraceLog {
    QMutex mutex;
    QQueue<QString> entries;
};

MetadataTraceLog &metadataTraceLog() {
    static MetadataTraceLog log;
    return log;
}

QString sanitizeTraceField(QString text, int maxLen) {
    text = redactSecrets(text);
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\t'), QLatin1Char(' '));
    text = text.trimmed();
    if (int(text.size()) > maxLen)
        text = text.left(maxLen - 3) + QStringLiteral("...");
    return text;
}

qint64 percentileSorted(const QVector<qint64> &sorted, double p) {
    if (sorted.isEmpty())
        return 0;
    const double idx = (int(sorted.size()) - 1) * p;
    const int pos = qBound(0, static_cast<int>(idx + 0.5), int(sorted.size()) - 1);
    return sorted.at(pos);
}

QString currentThreadLabel() {
    const auto *app = QCoreApplication::instance();
    return (app && QThread::currentThread() == app->thread())
        ? QStringLiteral("ui")
        : QStringLiteral("worker");
}
} // namespace

qint64 operationTraceNowUs() {
    return chromeTraceNowUs();
}

void recordOperationTraceSpan(TimedOperation operation, qint64 startUs, qint64 durUs) {
    if (!isChromeTraceEnabled())
        return;
    const auto *app = QCoreApplication::instance();
    const bool ui = app && QThread::currentThread() == app->thread();
    recordChromeTraceSpan(ui ? QStringLiteral("ui.op") : QStringLiteral("worker.op"),
                          QString::fromLatin1(operationName(operation)),
                          startUs,
                          durUs);
}

void setOperationLoggingEnabled(bool enabled) {
    gOpLogEnabled.store(enabled, std::memory_order_relaxed);
}

bool operationLoggingEnabled() {
    return gOpLogEnabled.load(std::memory_order_relaxed);
}

void setOperationLogThresholdMs(qint64 thresholdMs) {
    gOpLogThresholdMs.store(qBound(qint64(16), thresholdMs, qint64(5000)), std::memory_order_relaxed);
}

qint64 operationLogThresholdMs() {
    return gOpLogThresholdMs.load(std::memory_order_relaxed);
}

QString timedOperationKey(TimedOperation operation) {
    return QString::fromLatin1(operationName(operation));
}

void recordOperationTiming(TimedOperation operation, qint64 elapsedMs) {
    recordOperationTiming(operation, elapsedMs, QString());
}

void recordOperationTiming(TimedOperation operation, qint64 elapsedMs, const QString &contextSummary) {
    if (!operationLoggingEnabled())
        return;
    if (elapsedMs < operationLogThresholdMs())
        return;
    OperationTimingEntry entry;
    entry.timestampUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    entry.thread = currentThreadLabel();
    entry.operation = timedOperationKey(operation);
    entry.elapsedMs = elapsedMs;
    if (!contextSummary.trimmed().isEmpty())
        entry.context = sanitizeTraceField(contextSummary, 160);

    auto &log = operationLog();
    QMutexLocker lock(&log.mutex);
    if (int(log.entries.size()) >= operationLogMaxEntries)
        log.entries.dequeue();
    log.entries.enqueue(entry);
    ++log.revision;
}

OperationLogSnapshot operationLogSnapshot(quint64 lastSavedRevision) {
    auto &log = operationLog();
    QMutexLocker lock(&log.mutex);
    OperationLogSnapshot snapshot{log.revision, {}};
    if (log.revision == lastSavedRevision)
        return snapshot;
    snapshot.text = QByteArray(header) + '\n';
    for (const auto &entry : std::as_const(log.entries)) {
        QByteArray row = entry.timestampUtc.toLatin1() + '\t' +
                         entry.thread.toLatin1() + '\t' +
                         entry.operation.toLatin1() + '\t' +
                         QByteArray::number(entry.elapsedMs);
        if (!entry.context.isEmpty())
            row += '\t' + entry.context.toUtf8();
        snapshot.text += row + '\n';
    }
    return snapshot;
}

void restoreOperationLog(const QByteArray &report) {
    const auto lines = report.split('\n');
    if (lines.isEmpty() || lines.front() != header)
        return;
    auto &log = operationLog();
    QMutexLocker lock(&log.mutex);
    for (int index = int(lines.size()) - 1; index > 0 &&
         int(log.entries.size()) < operationLogMaxEntries; --index) {
        const auto &row = lines.at(index);
        if (row.isEmpty() || row.size() > 384)
            continue;
        const auto cols = row.split('\t');
        if (int(cols.size()) < 4 || int(cols.size()) > 5)
            continue;
        bool ok = false;
        const qint64 ms = cols.at(3).toLongLong(&ok);
        if (!ok)
            continue;
        OperationTimingEntry entry;
        entry.timestampUtc = QString::fromLatin1(cols.at(0));
        entry.thread = QString::fromLatin1(cols.at(1));
        entry.operation = QString::fromLatin1(cols.at(2));
        entry.elapsedMs = ms;
        if (int(cols.size()) == 5)
            entry.context = QString::fromUtf8(cols.at(4));
        log.entries.prepend(entry);
    }
}

QVector<OperationTimingEntry> recentOperationTimings(int maxEntries) {
    if (maxEntries <= 0)
        return {};
    auto &log = operationLog();
    QMutexLocker lock(&log.mutex);
    const int count = int(log.entries.size());
    const int start = qMax(0, count - maxEntries);
    QVector<OperationTimingEntry> out;
    out.reserve(count - start);
    for (int i = count - 1; i >= start; --i)
        out.push_back(log.entries.at(i));
    return out;
}

QVector<OperationTimingAggregate> aggregateOperationTimings() {
    QHash<QString, QVector<qint64>> grouped;
    {
        auto &log = operationLog();
        QMutexLocker lock(&log.mutex);
        for (const auto &entry : std::as_const(log.entries))
            grouped[entry.operation].push_back(entry.elapsedMs);
    }
    QVector<OperationTimingAggregate> result;
    result.reserve(int(grouped.size()));
    for (auto it = grouped.begin(); it != grouped.end(); ++it) {
        QVector<qint64> values = it.value();
        std::sort(values.begin(), values.end());
        qint64 total = 0;
        for (const qint64 v : values)
            total += v;
        OperationTimingAggregate agg;
        agg.operation = it.key();
        agg.count = int(values.size());
        agg.p50Ms = percentileSorted(values, 0.50);
        agg.p95Ms = percentileSorted(values, 0.95);
        agg.maxMs = values.isEmpty() ? 0 : values.last();
        agg.totalMs = total;
        result.push_back(agg);
    }
    std::sort(result.begin(), result.end(), [](const OperationTimingAggregate &a, const OperationTimingAggregate &b) {
        if (a.maxMs != b.maxMs)
            return a.maxMs > b.maxMs;
        return a.totalMs > b.totalMs;
    });
    return result;
}

void clearOperationTimings() {
    auto &log = operationLog();
    QMutexLocker lock(&log.mutex);
    log.entries.clear();
    ++log.revision;
}

void recordBreadcrumb(const QString &category, const QString &action, const QString &detail) {
    OperationBreadcrumb bc;
    bc.timestampUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    bc.thread = currentThreadLabel();
    bc.category = sanitizeTraceField(category, 32);
    bc.action = sanitizeTraceField(action, 64);
    bc.detail = sanitizeTraceField(detail, 128);
    {
        auto &log = breadcrumbLog();
        QMutexLocker lock(&log.mutex);
        if (int(log.entries.size()) >= operationBreadcrumbMaxEntries)
            log.entries.dequeue();
        log.entries.enqueue(bc);
    }
    recordCrashBreadcrumb(bc.category + QLatin1Char('/') + bc.action, bc.detail);
}

QVector<OperationBreadcrumb> recentBreadcrumbs(int maxEntries) {
    if (maxEntries <= 0)
        return {};
    auto &log = breadcrumbLog();
    QMutexLocker lock(&log.mutex);
    const int count = int(log.entries.size());
    const int start = qMax(0, count - maxEntries);
    QVector<OperationBreadcrumb> out;
    out.reserve(count - start);
    for (int i = start; i < count; ++i)
        out.push_back(log.entries.at(i));
    return out;
}

void clearBreadcrumbs() {
    auto &log = breadcrumbLog();
    QMutexLocker lock(&log.mutex);
    log.entries.clear();
}

void recordMetadataTraceEvent(const QString &event, const QString &detail) {
    const QString time = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    const QString line = time + QLatin1Char('\t') + sanitizeTraceField(event, 48) +
                         QLatin1Char('\t') + sanitizeTraceField(detail, 240);
    auto &log = metadataTraceLog();
    QMutexLocker lock(&log.mutex);
    if (int(log.entries.size()) >= metadataTraceMaxEntries)
        log.entries.dequeue();
    log.entries.enqueue(line);
}

QStringList recentMetadataTraceEvents(int maxEntries) {
    if (maxEntries <= 0)
        return {};
    auto &log = metadataTraceLog();
    QMutexLocker lock(&log.mutex);
    QStringList out;
    const int count = int(log.entries.size());
    const int start = qMax(0, count - maxEntries);
    out.reserve(count - start);
    for (int i = start; i < count; ++i)
        out.push_back(log.entries.at(i));
    return out;
}

void clearMetadataTraceEvents() {
    auto &log = metadataTraceLog();
    QMutexLocker lock(&log.mutex);
    log.entries.clear();
}
} // namespace quesail
