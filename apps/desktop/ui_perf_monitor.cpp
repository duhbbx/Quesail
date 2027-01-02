#include "ui_perf_monitor.hpp"
#include "quesail/chrome_trace.hpp"
#include "quesail/i18n.hpp"

#include <QApplication>
#include <QDebug>
#include <QEvent>
#include <QGuiApplication>
#include <QMetaEnum>
#include <QTimer>
#include <QVariantMap>
#include <QWidget>
#include <algorithm>

namespace quesail::ui {
namespace {

qint64 percentileFromSorted(const QVector<qint64> &sorted, double p) {
    if (sorted.isEmpty())
        return 0;
    const double idx = (sorted.size() - 1) * p;
    const int pos = qBound(0, static_cast<int>(idx + 0.5), sorted.size() - 1);
    return sorted.at(pos);
}

QString widgetLabel(const QWidget *w) {
    if (!w)
        return {};
    const QString name = w->objectName();
    if (!name.isEmpty())
        return name;
    return QString::fromLatin1(w->metaObject()->className());
}

} // namespace

UiPerfMonitor &UiPerfMonitor::instance() {
    static UiPerfMonitor monitor;
    return monitor;
}

UiPerfMonitor::UiPerfMonitor(QObject *parent) : QObject(parent) {
    bool ok = false;
    const QByteArray env = qgetenv("QUESAIL_UI_STALL_MS");
    if (!env.isEmpty()) {
        const qint64 parsed = env.toLongLong(&ok);
        if (ok) {
            stallThresholdMs_ = qBound(qint64(16), parsed, qint64(5000));
            logStalls_ = true;
        }
    }
    const QByteArray traceEnv = qgetenv("QUESAIL_UI_EVENT_TRACE_MS");
    if (!traceEnv.isEmpty()) {
        bool traceOk = false;
        const qint64 parsed = traceEnv.toLongLong(&traceOk);
        if (traceOk && parsed > 0) {
            slowEventThresholdMs_.store(qBound(qint64(1), parsed, qint64(5000)), std::memory_order_relaxed);
            slowEventTracingEnabled_.store(true, std::memory_order_relaxed);
        }
    }
    lagRing_.reserve(kMaxLagSamples);
}

void UiPerfMonitor::install(QApplication *app) {
    if (!app || installed_)
        return;
    installed_ = true;
    app_ = app;

    heartbeatTimer_ = new QTimer(this);
    heartbeatTimer_->setObjectName(QStringLiteral("uiPerfHeartbeatTimer"));
    heartbeatTimer_->setTimerType(Qt::PreciseTimer);
    heartbeatTimer_->setInterval(kHeartbeatIntervalMs);
    connect(heartbeatTimer_, &QTimer::timeout, this, &UiPerfMonitor::onHeartbeatTick);

    connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (!heartbeatTimer_)
            return;
        if (state == Qt::ApplicationActive) {
            active_ = true;
            tickClock_.start();
            heartbeatTimer_->start();
        } else {
            active_ = false;
            heartbeatTimer_->stop();
        }
    });

    active_ = (app->applicationState() == Qt::ApplicationActive);
    if (active_) {
        tickClock_.start();
        heartbeatTimer_->start();
    }
}

void UiPerfMonitor::setStartupReport(const QString &report) {
    startupReport_ = report;
}

void UiPerfMonitor::setStallThresholdMs(qint64 thresholdMs) {
    stallThresholdMs_ = qBound(qint64(16), thresholdMs, qint64(5000));
}

void UiPerfMonitor::setSlowEventTracingEnabled(bool enabled) {
    slowEventTracingEnabled_.store(enabled, std::memory_order_relaxed);
}

void UiPerfMonitor::setSlowEventThresholdMs(qint64 thresholdMs) {
    slowEventThresholdMs_.store(qBound(qint64(1), thresholdMs, qint64(5000)), std::memory_order_relaxed);
}

void UiPerfMonitor::recordSlowEvent(int eventType,
                                    const QString &receiverName,
                                    const QString &receiverClass,
                                    qint64 traceStartUs,
                                    qint64 elapsedUs) {
    const QMetaEnum eventEnum = QMetaEnum::fromType<QEvent::Type>();
    const char *rawKey = eventEnum.valueToKey(eventType);
    const QString typeName = rawKey ? QString::fromLatin1(rawKey) : QString::number(eventType);

    UiSlowEvent ev;
    ev.timestamp = QDateTime::currentDateTime();
    ev.elapsedUs = qMax<qint64>(0, elapsedUs);
    ev.traceStartUs = qMax<qint64>(0, traceStartUs);
    ev.eventType = eventType;
    ev.eventTypeName = typeName;
    ev.receiverName = receiverName;
    ev.receiverClass = receiverClass;
    if (int(recentSlowEvents_.size()) >= kMaxSlowEvents)
        recentSlowEvents_.removeFirst();
    recentSlowEvents_.push_back(ev);

    QVariantMap args;
    args.insert(QStringLiteral("eventType"), typeName);
    args.insert(QStringLiteral("receiver"), receiverName);
    args.insert(QStringLiteral("class"), receiverClass);
    quesail::recordChromeTraceSpan(QStringLiteral("ui.event"),
                                   typeName + QLatin1Char(':') + (receiverName.isEmpty() ? receiverClass : receiverName),
                                   ev.traceStartUs,
                                   ev.elapsedUs,
                                   args);
}

void UiPerfMonitor::recordSqlPhaseSummary(const QString &dialect,
                                          qint64 sourceBytes,
                                          qint64 totalUs,
                                          const QString &breakdown) {
    SqlPhaseReportEntry entry;
    entry.timestamp = QDateTime::currentDateTime();
    entry.dialect = dialect;
    entry.sourceBytes = qMax<qint64>(0, sourceBytes);
    entry.totalUs = qMax<qint64>(0, totalUs);
    entry.breakdown = breakdown;
    if (int(recentSqlPhases_.size()) >= kMaxSqlPhases)
        recentSqlPhases_.removeFirst();
    recentSqlPhases_.push_back(entry);
}

void UiPerfMonitor::onHeartbeatTick() {
    if (!tickClock_.isValid()) {
        tickClock_.start();
        return;
    }
    const qint64 elapsedMs = tickClock_.restart();
    if (!active_ || (app_ && app_->applicationState() != Qt::ApplicationActive))
        return;
    const qint64 lagMs = qMax<qint64>(0, elapsedMs - kHeartbeatIntervalMs);
    QString winName;
    QString focusName;
    if (lagMs >= stallThresholdMs_ && app_) {
        QWidget *activeWin = app_->activeWindow();
        if (!activeWin && !app_->activeModalWidget() && !app_->activePopupWidget()) {
            ++suppressedInactiveStalls_;
            return;
        }
        winName = widgetLabel(activeWin);
        focusName = widgetLabel(app_->focusWidget());
    }
    recordSample(lagMs, winName, focusName);
}

void UiPerfMonitor::recordSample(qint64 lagMs, const QString &activeWindow, const QString &focusWidget) {
    const qint64 clamped = qMax<qint64>(0, lagMs);
    ++totalSamples_;
    if (lagRing_.size() < kMaxLagSamples) {
        lagRing_.push_back(clamped);
    } else {
        lagRing_[lagWritePos_] = clamped;
        lagWritePos_ = (lagWritePos_ + 1) % kMaxLagSamples;
    }
    if (clamped > maxLagMs_)
        maxLagMs_ = clamped;
    if (clamped > 16)
        ++over16MsCount_;
    if (clamped > 50)
        ++over50MsCount_;
    if (clamped > 200)
        ++over200MsCount_;

    if (clamped >= stallThresholdMs_) {
        UiStallEvent ev;
        ev.timestamp = QDateTime::currentDateTime();
        ev.lagMs = clamped;
        ev.activeWindow = activeWindow;
        ev.focusWidget = focusWidget;
        if (recentStalls_.size() >= kMaxStallEvents)
            recentStalls_.removeFirst();
        recentStalls_.push_back(std::move(ev));
        if (logStalls_) {
            qWarning().noquote()
                << QStringLiteral("[UiPerfMonitor] UI stall %1 ms (window=%2, focus=%3)")
                       .arg(clamped)
                       .arg(activeWindow, focusWidget);
        }
    }
}

void UiPerfMonitor::reset() {
    lagRing_.clear();
    lagWritePos_ = 0;
    totalSamples_ = 0;
    maxLagMs_ = 0;
    over16MsCount_ = 0;
    over50MsCount_ = 0;
    over200MsCount_ = 0;
    suppressedInactiveStalls_ = 0;
    recentStalls_.clear();
    recentSlowEvents_.clear();
    recentSqlPhases_.clear();
}

UiPerfSnapshot UiPerfMonitor::snapshot() const {
    UiPerfSnapshot snap;
    snap.totalSamples = totalSamples_;
    snap.maxLagMs = maxLagMs_;
    snap.over16MsCount = over16MsCount_;
    snap.over50MsCount = over50MsCount_;
    snap.over200MsCount = over200MsCount_;
    snap.suppressedInactiveStalls = suppressedInactiveStalls_;
    snap.stallThresholdMs = stallThresholdMs_;
    snap.active = active_;
    snap.slowEventTracingEnabled = isSlowEventTracingEnabled();
    snap.slowEventThresholdMs = slowEventThresholdMs();
    snap.recentStalls = recentStalls_;
    snap.recentSlowEvents = recentSlowEvents_;
    snap.recentSqlPhases = recentSqlPhases_;
    snap.startupReport = startupReport_;

    if (!lagRing_.isEmpty()) {
        QVector<qint64> sorted = lagRing_;
        std::sort(sorted.begin(), sorted.end());
        snap.p50LagMs = percentileFromSorted(sorted, 0.50);
        snap.p95LagMs = percentileFromSorted(sorted, 0.95);
    }
    return snap;
}

QString UiPerfMonitor::formatSummaryReport() const {
    const UiPerfSnapshot s = snapshot();
    QStringList lines;
    lines << quesail::trText(QStringLiteral("Quesail 界面流畅度报告"));
    lines << quesail::trText(QStringLiteral("监控状态：%1 · 告警阈值：%2 ms · 采样次数：%3"))
                 .arg(quesail::trText(s.active ? QStringLiteral("运行中") : QStringLiteral("已暂停")))
                 .arg(s.stallThresholdMs)
                 .arg(s.totalSamples);
    lines << quesail::trText(QStringLiteral("事件循环滞后：P50 %1 ms · P95 %2 ms · 最大 %3 ms"))
                 .arg(s.p50LagMs)
                 .arg(s.p95LagMs)
                 .arg(s.maxLagMs);
    lines << quesail::trText(QStringLiteral("掉帧 / 卡顿计数：>16ms %1 次 · >50ms %2 次 · >200ms %3 次"))
                 .arg(s.over16MsCount)
                 .arg(s.over50MsCount)
                 .arg(s.over200MsCount);
    if (!s.recentStalls.isEmpty()) {
        lines << quesail::trText(QStringLiteral("最近卡顿事件（%1 条）：")).arg(s.recentStalls.size());
        for (int i = s.recentStalls.size() - 1; i >= 0; --i) {
            const auto &ev = s.recentStalls.at(i);
            lines << QStringLiteral("  %1  %2 ms  window=%3  focus=%4")
                         .arg(ev.timestamp.toString(QStringLiteral("HH:mm:ss.zzz")))
                         .arg(ev.lagMs)
                         .arg(ev.activeWindow, ev.focusWidget);
        }
    }
    if (!s.recentSlowEvents.isEmpty()) {
        lines << quesail::trText(QStringLiteral("最近慢事件（%1 条）：")).arg(int(s.recentSlowEvents.size()));
        for (int i = int(s.recentSlowEvents.size()) - 1; i >= 0; --i) {
            const auto &ev = s.recentSlowEvents.at(i);
            lines << QStringLiteral("  %1  %2 ms  event=%3  target=%4 (%5)")
                         .arg(ev.timestamp.toString(QStringLiteral("HH:mm:ss.zzz")))
                         .arg(QString::number(static_cast<double>(ev.elapsedUs) / 1000.0, 'f', 2))
                         .arg(ev.eventTypeName, ev.receiverName, ev.receiverClass);
        }
    }
    if (!s.startupReport.trimmed().isEmpty()) {
        lines << QString();
        lines << s.startupReport.trimmed();
    }
    return lines.join(QLatin1Char('\n'));
}

QByteArray UiPerfMonitor::exportPerfettoTraceJson() const {
    return quesail::exportChromeTraceJson(startupReport_);
}

} // namespace quesail::ui
