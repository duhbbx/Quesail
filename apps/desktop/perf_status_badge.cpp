#include "perf_status_badge.hpp"
#include "quesail/i18n.hpp"
#include "quesail/memory_diagnostics.hpp"
#include "theme_style.hpp"
#include "ui_perf_monitor.hpp"

#include <QEvent>
#include <QTimer>

namespace quesail::ui {

PerfStatusBadge::PerfStatusBadge(QWidget *parent) : QToolButton(parent) {
    setObjectName(QStringLiteral("perfStatusBadge"));
    setAutoRaise(true);
    setCursor(Qt::PointingHandCursor);
    setToolButtonStyle(Qt::ToolButtonTextOnly);
    setToolTip(quesail::trText(QStringLiteral("点击打开性能与诊断中心")));
    setProperty("i18nSkip", true);

    connect(this, &QToolButton::clicked, this, [this] {
        if (onOpen_)
            onOpen_();
    });

    timer_ = new QTimer(this);
    timer_->setObjectName(QStringLiteral("perfStatusBadgeTimer"));
    timer_->setInterval(2000);
    connect(timer_, &QTimer::timeout, this, &PerfStatusBadge::refreshMetrics);

    applyBadgeTheme(0);
    setVisible(false);
}

void PerfStatusBadge::setOpenMonitorHandler(std::function<void()> handler) {
    onOpen_ = std::move(handler);
}

void PerfStatusBadge::setBadgeVisiblePreference(bool visible) {
    setVisible(visible);
    if (visible) {
        refreshMetrics();
        if (timer_ && !timer_->isActive())
            timer_->start();
    } else if (timer_) {
        timer_->stop();
    }
}

void PerfStatusBadge::refreshMetrics() {
    if (!isVisible())
        return;
    const auto uiSnap = UiPerfMonitor::instance().snapshot();
    const double fps = uiSnap.p95LagMs > 0
        ? qBound(1.0, 1000.0 / double(qMax<qint64>(16, uiSnap.p95LagMs + 16)), 60.0)
        : 60.0;
    const auto sample = quesail::sampleProcessResource(uiSnap.p95LagMs, fps);
    quesail::recordResourceSample(sample);

    const double memMb = double(sample.physicalBytes > 0 ? sample.physicalBytes : sample.residentBytes) / (1024.0 * 1024.0);
    setText(QStringLiteral("CPU %1% · %2 MB · %3fps")
                .arg(QString::number(sample.processCpuPercent, 'f', 0))
                .arg(QString::number(memMb, 'f', 0))
                .arg(QString::number(sample.estimatedFps, 'f', 0)));

    int tone = 0;
    if (uiSnap.p95LagMs >= 200 || memMb >= 2048.0)
        tone = 2;
    else if (uiSnap.p95LagMs >= 80 || memMb >= 1024.0)
        tone = 1;
    if (tone != lastTone_)
        applyBadgeTheme(tone);
}

void PerfStatusBadge::changeEvent(QEvent *event) {
    QToolButton::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        applyBadgeTheme(lastTone_);
}

void PerfStatusBadge::applyBadgeTheme(int toneLevel) {
    lastTone_ = toneLevel;
    const auto &spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;
    const QString fg = toneLevel == 2 ? e.errorText
        : toneLevel == 1 ? c.warning
        : c.textSecondary;
    const QString bg = toneLevel == 2 ? e.errorBg
        : toneLevel == 1 ? e.warningBg
        : QStringLiteral("transparent");
    const QString border = toneLevel == 2 ? c.danger
        : toneLevel == 1 ? c.warning
        : c.borderSubtle;
    const QString css = QStringLiteral(
        "QToolButton#perfStatusBadge { color:%1; background:%2; border:1px solid %3; "
        "border-radius:3px; padding:1px 6px; font-size:11px; }")
        .arg(fg, bg, border);
    if (styleSheet() != css)
        setStyleSheet(css);
}

} // namespace quesail::ui
