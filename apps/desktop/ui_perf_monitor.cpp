#include "ui_perf_monitor.hpp"
#include "quesail/i18n.hpp"

#include <QApplication>
#include <QDebug>
#include <QGuiApplication>
#include <QTimer>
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
    snap.recentStalls = recentStalls_;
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
    if (!s.startupReport.trimmed().isEmpty()) {
        lines << QString();
        lines << s.startupReport.trimmed();
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail::ui
