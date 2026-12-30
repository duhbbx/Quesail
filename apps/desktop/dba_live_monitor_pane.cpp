// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_live_monitor_pane.hpp"
#include "main_window.hpp"
#include "quesail/database_types.hpp"
#include "workspace_tabs.hpp"

#include "quesail/db_monitor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "select.hpp"
#include "single_line_status_label.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLinearGradient>
#include <QMetaObject>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QScrollArea>
#include <QSplitter>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail::ui {
namespace {

constexpr int kMaxSamples = 120;
constexpr int kMaxAlerts = 100;
constexpr int kMaxSparklinePoints = 60;

QString formatConnectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile.host.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("-") : profile.user.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("-") : profile.database.trimmed();
    return QStringLiteral("%1  |  %2@%3:%4  |  %5")
        .arg(name, user, host)
        .arg(profile.port)
        .arg(db);
}

QString badgeKindForSeverity(DbaAlertSeverity sev) {
    switch (sev) {
    case DbaAlertSeverity::Critical: return QStringLiteral("danger");
    case DbaAlertSeverity::Warn: return QStringLiteral("warning");
    case DbaAlertSeverity::Ok: break;
    }
    return QStringLiteral("success");
}

QString formatMetricValue(const DbaAlertEvent &ev) {
    if (ev.metricKey == QLatin1String("connections") || ev.metricKey == QLatin1String("cache_hit"))
        return QStringLiteral("%1%").arg(QString::number(ev.value, 'f', ev.metricKey == QLatin1String("cache_hit") ? 2 : 1));
    if (ev.metricKey == QLatin1String("replication_lag"))
        return QStringLiteral("%1 s").arg(QString::number(ev.value, 'f', 1));
    return QString::number(qRound64(ev.value));
}

QString formatThresholdValue(const DbaAlertEvent &ev) {
    if (ev.metricKey == QLatin1String("connections") || ev.metricKey == QLatin1String("cache_hit"))
        return QStringLiteral("%1%").arg(QString::number(ev.threshold, 'f', 1));
    if (ev.metricKey == QLatin1String("replication_lag"))
        return QStringLiteral("%1 s").arg(QString::number(ev.threshold, 'f', 1));
    return QString::number(qRound64(ev.threshold));
}

QTableWidgetItem *makeCellItem(const QString &text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

} // namespace

class DbaLiveMonitorPane::SparklineChart final : public QWidget {
public:
    enum class Tone { Accent, Success, Warning, Danger };

    explicit SparklineChart(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumHeight(74);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAttribute(Qt::WA_NoSystemBackground, true);
    }

    void setSeries(const QVector<double> &values, double minHint = 0.0, double maxHint = -1.0) {
        values_ = values;
        minHint_ = minHint;
        maxHint_ = maxHint;
        update();
    }

    void setTone(Tone tone) {
        if (tone_ == tone)
            return;
        tone_ = tone;
        update();
    }

    void setUnitSuffix(const QString &suffix) {
        unitSuffix_ = suffix;
        update();
    }

    void setWarningLine(double value, bool enabled) {
        warningLineValue_ = value;
        hasWarningLine_ = enabled;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        const ThemeSpec spec = activeThemeSpec();
        const ThemeColorTokens &c = spec.colors;

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRectF bounds = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QColor plotBg(c.bgSubtle);
        QColor borderColor(c.borderSubtle.isEmpty() ? c.border : c.borderSubtle);
        p.setPen(QPen(borderColor, 1.0));
        p.setBrush(plotBg);
        p.drawRoundedRect(bounds, 3.0, 3.0);

        const QRectF plot = bounds.adjusted(8.0, 10.0, -8.0, -10.0);
        if (plot.width() <= 10.0 || plot.height() <= 10.0)
            return;

        // Subtle horizontal gridlines.
        QColor gridColor(c.borderSubtle.isEmpty() ? c.border : c.borderSubtle);
        gridColor.setAlpha(150);
        p.setPen(QPen(gridColor, 1.0, Qt::SolidLine));
        for (int i = 0; i <= 2; ++i) {
            const qreal y = plot.top() + plot.height() * (qreal(i) / 2.0);
            p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }

        if (values_.isEmpty()) {
            QFont emptyFont = adjustedFont(font(), -1, 8.0);
            p.setFont(emptyFont);
            p.setPen(QColor(c.textMuted));
            p.drawText(plot, Qt::AlignCenter, trText(QStringLiteral("等待采样数据")));
            return;
        }

        double minVal = minHint_;
        double maxVal = maxHint_;
        bool computedMin = false;
        bool computedMax = (maxHint_ > minHint_);
        for (int i = 0; i < int(values_.size()); ++i) {
            const double v = std::isfinite(values_[i]) ? values_[i] : 0.0;
            if (!computedMin) {
                minVal = qMin(minVal, v);
                computedMin = true;
            } else {
                minVal = qMin(minVal, v);
            }
            if (!computedMax)
                maxVal = qMax(maxVal, v);
        }
        if (hasWarningLine_) {
            minVal = qMin(minVal, warningLineValue_);
            maxVal = qMax(maxVal, warningLineValue_);
        }
        if (maxVal <= minVal)
            maxVal = minVal + 1.0;

        // Give a gentle vertical margin so curves never clip against borders.
        const double span = maxVal - minVal;
        const double yMin = minVal;
        const double yMax = maxVal + span * 0.08;
        const double ySpan = qMax(1e-6, yMax - yMin);

        auto valueToY = [&](double v) -> qreal {
            const double ratio = qBound(0.0, (v - yMin) / ySpan, 1.0);
            return plot.bottom() - ratio * plot.height();
        };

        // Optional dashed warning threshold line.
        if (hasWarningLine_) {
            QColor warnLineColor(c.warning);
            warnLineColor.setAlpha(155);
            QPen dashPen(warnLineColor, 1.0, Qt::DashLine);
            p.setPen(dashPen);
            const qreal wy = valueToY(warningLineValue_);
            p.drawLine(QPointF(plot.left(), wy), QPointF(plot.right(), wy));
        }

        QColor strokeColor(c.accent);
        switch (tone_) {
        case Tone::Success: strokeColor = QColor(c.success); break;
        case Tone::Warning: strokeColor = QColor(c.warning); break;
        case Tone::Danger: strokeColor = QColor(c.danger); break;
        case Tone::Accent: strokeColor = QColor(c.accent); break;
        }

        const int count = int(values_.size());
        QVector<QPointF> pts;
        pts.reserve(count);
        for (int i = 0; i < count; ++i) {
            const double xRatio = count == 1 ? 1.0 : (double(i) / double(count - 1));
            const qreal x = plot.left() + xRatio * plot.width();
            const double v = std::isfinite(values_[i]) ? values_[i] : yMin;
            pts.append(QPointF(x, valueToY(v)));
        }

        if (count >= 2) {
            QPainterPath linePath;
            linePath.moveTo(pts[0]);
            for (int i = 1; i < count; ++i)
                linePath.lineTo(pts[i]);

            QPainterPath areaPath = linePath;
            areaPath.lineTo(pts[count - 1].x(), plot.bottom());
            areaPath.lineTo(pts[0].x(), plot.bottom());
            areaPath.closeSubpath();

            QColor fillTop = strokeColor;
            fillTop.setAlpha(56);
            QColor fillBottom = strokeColor;
            fillBottom.setAlpha(6);
            QLinearGradient grad(0.0, plot.top(), 0.0, plot.bottom());
            grad.setColorAt(0.0, fillTop);
            grad.setColorAt(1.0, fillBottom);

            p.setPen(Qt::NoPen);
            p.setBrush(grad);
            p.drawPath(areaPath);

            p.setPen(QPen(strokeColor, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(linePath);
        }

        // Latest sample marker dot with subtle halo.
        const QPointF lastPt = pts[count - 1];
        QColor haloColor = strokeColor;
        haloColor.setAlpha(64);
        p.setPen(Qt::NoPen);
        p.setBrush(haloColor);
        p.drawEllipse(lastPt, 5.5, 5.5);
        p.setBrush(strokeColor);
        p.drawEllipse(lastPt, 2.8, 2.8);

        // Min / Max subtle axis hints on left edge.
        QFont axisFont = adjustedFont(font(), -2, 8.0);
        p.setFont(axisFont);
        p.setPen(QColor(c.textMuted));
        const QString maxText = QString::number(maxVal, 'f', maxVal < 10.0 ? 1 : 0) + unitSuffix_;
        const QString minText = QString::number(minVal, 'f', minVal < 10.0 ? 1 : 0) + unitSuffix_;
        p.drawText(QRectF(plot.left() + 2.0, plot.top() - 1.0, 90.0, 13.0),
                   Qt::AlignLeft | Qt::AlignTop, maxText);
        p.drawText(QRectF(plot.left() + 2.0, plot.bottom() - 12.0, 90.0, 13.0),
                   Qt::AlignLeft | Qt::AlignBottom, minText);
    }

private:
    QVector<double> values_;
    double minHint_ = 0.0;
    double maxHint_ = -1.0;
    double warningLineValue_ = 0.0;
    bool hasWarningLine_ = false;
    QString unitSuffix_;
    Tone tone_ = Tone::Accent;
};

DbaLiveMonitorPane::DbaLiveMonitorPane(const ConnectionProfile &profile,
                                       bool embeddedInTab,
                                       QWidget *parent)
    : WorkspacePane(parent), profile_(profile), embeddedInTab_(embeddedInTab) {
    kind = WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = profile_.database;
    setObjectName(QStringLiteral("dbaMonitorPane"));

    pollTimer_ = new QTimer(this);
    pollTimer_->setSingleShot(false);
    connect(pollTimer_, &QTimer::timeout, this, &DbaLiveMonitorPane::onPollTick);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    updateLiveControls();

    if (supportsDbaTelemetry(profile_.driver)) {
        setStatusMessage(trText(QStringLiteral("就绪，可点击「开始监控」采集实时指标或点击「模拟演示」预览图表")));
    } else {
        setStatusMessage(trText(QStringLiteral("当前引擎暂不支持实时探针，仍可使用「模拟演示」预览监控面板")));
    }
}

DbaLiveMonitorPane::~DbaLiveMonitorPane() {
    if (pollTimer_)
        pollTimer_->stop();
    if (activeCancel_)
        activeCancel_->store(true);
}

QString DbaLiveMonitorPane::connectionKey() const {
    if (!profile_.id.trimmed().isEmpty())
        return profile_.id.trimmed();
    return QStringLiteral("%1|%2|%3|%4")
        .arg(databaseKindKey(profile_.driver), profile_.host.trimmed())
        .arg(profile_.port)
        .arg(profile_.database.trimmed());
}

QJsonObject DbaLiveMonitorPane::sessionState() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("tool"), QStringLiteral("dbaLiveMonitor"));
    obj.insert(QStringLiteral("profileId"), profile_.id);
    obj.insert(QStringLiteral("database"), profile_.database);
    return obj;
}

void DbaLiveMonitorPane::injectDemoSamples(int count) {
    if (count <= 0)
        return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const int stepMs = 5000;
    const int safeCount = qMin(count, kMaxSamples);
    for (int i = 0; i < safeCount; ++i) {
        const qint64 sampleTs = nowMs - qint64(safeCount - 1 - i) * stepMs;
        const DbaTelemetrySample sample = buildDemoDbaTelemetrySample(profile_.driver, demoTick_, sampleTs);
        ++demoTick_;
        ingestSample(sample, true);
    }
    demoMode_ = true;
    setBadgeAppearance(statusBadge_, trText(QStringLiteral("模拟演示")), QStringLiteral("staging"));
    setStatusMessage(trText(QStringLiteral("已注入 %1 条模拟采样数据（累计 %2 条，告警 %3 条）"))
                         .arg(safeCount)
                         .arg(int(samples_.size()))
                         .arg(int(alerts_.size())));
    updateLiveControls();
}

int DbaLiveMonitorPane::sampleCount() const {
    return int(samples_.size());
}

int DbaLiveMonitorPane::alertCount() const {
    return int(alerts_.size());
}

void DbaLiveMonitorPane::refreshThemeStyles() {
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (cards_[i])
            styleCardPanel(cards_[i]);
    }
    if (iconLabel_)
        iconLabel_->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    if (kpiConnections_.chart)
        kpiConnections_.chart->update();
    if (kpiQps_.chart)
        kpiQps_.chart->update();
    if (kpiLocks_.chart)
        kpiLocks_.chart->update();
    if (kpiCacheHit_.chart)
        kpiCacheHit_.chart->update();
    if (alertTable_)
        alertTable_->viewport()->update();
}

QFrame *DbaLiveMonitorPane::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

void DbaLiveMonitorPane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    root->addWidget(buildHeaderCard(this));

    auto *scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);

    auto *bodyWidget = new QWidget(scroll);
    auto *bodyLayout = new QVBoxLayout(bodyWidget);
    bodyLayout->setContentsMargins(0, 0, 2, 0);
    bodyLayout->setSpacing(10);

    bodyLayout->addWidget(buildKpiGrid(bodyWidget));
    bodyLayout->addWidget(buildThresholdCard(bodyWidget));

    auto *splitter = new QSplitter(Qt::Vertical, bodyWidget);
    splitter->setChildrenCollapsible(false);
    splitter->addWidget(buildAlertTableCard(splitter));
    splitter->setStretchFactor(0, 1);

    bodyLayout->addWidget(splitter, 1);
    scroll->setWidget(bodyWidget);
    root->addWidget(scroll, 1);

    root->addWidget(buildFooterBar(this));
}

QWidget *DbaLiveMonitorPane::buildHeaderCard(QWidget *parent) {
    QFrame *card = makeCard(parent);
    card->setObjectName(QStringLiteral("dbaMonitorHeaderCard"));
    auto *outer = new QVBoxLayout(card);
    outer->setContentsMargins(16, 12, 16, 12);
    outer->setSpacing(10);

    // Row 1: DB icon + title/subtitle + engine badge + live status badge
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(12);

    iconLabel_ = new QLabel(card);
    iconLabel_->setFixedSize(28, 28);
    iconLabel_->setScaledContents(true);
    iconLabel_->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    topRow->addWidget(iconLabel_);

    auto *titleBox = new QVBoxLayout();
    titleBox->setSpacing(2);
    titleLabel_ = new QLabel(trText(QStringLiteral("实时性能监控")), card);
    applyRelativeFont(titleLabel_, 3, true);
    titleBox->addWidget(titleLabel_);

    subtitleLabel_ = new QLabel(formatConnectionSubtitle(profile_), card);
    subtitleLabel_->setProperty("i18nSkip", true);
    subtitleLabel_->setProperty("muted", true);
    titleBox->addWidget(subtitleLabel_);
    topRow->addLayout(titleBox, 1);

    engineBadge_ = makeBadgeLabel(dbaTelemetryFamilyLabel(profile_.driver), QStringLiteral("staging"), card);
    engineBadge_->setObjectName(QStringLiteral("dbaMonitorEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    topRow->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("未启动")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("dbaMonitorStatusBadge"));
    topRow->addWidget(statusBadge_);
    outer->addLayout(topRow);

    // Row 2: Polling interval selector + action buttons
    auto *ctrlRow = new QHBoxLayout();
    ctrlRow->setSpacing(8);

    auto *intervalLabel = new QLabel(trText(QStringLiteral("采样间隔")), card);
    intervalLabel->setProperty("muted", true);
    ctrlRow->addWidget(intervalLabel);

    intervalSelect_ = new Select(card);
    intervalSelect_->setObjectName(QStringLiteral("dbaMonitorIntervalSelect"));
    intervalSelect_->setFixedWidth(104);
    intervalSelect_->addItem(trText(QStringLiteral("2 秒")), 2000);
    intervalSelect_->addItem(trText(QStringLiteral("5 秒")), 5000);
    intervalSelect_->addItem(trText(QStringLiteral("10 秒")), 10000);
    intervalSelect_->addItem(trText(QStringLiteral("30 秒")), 30000);
    intervalSelect_->setCurrentIndex(1);
    connect(intervalSelect_, QOverload<int>::of(&Select::currentIndexChanged),
            this, [this](int) { onIntervalChanged(); });
    ctrlRow->addWidget(intervalSelect_);

    ctrlRow->addStretch(1);

    startBtn_ = new PushButton(trText(QStringLiteral("开始监控")), card);
    startBtn_->setObjectName(QStringLiteral("dbaMonitorStartBtn"));
    startBtn_->setProperty("primary", true);
    connect(startBtn_, &PushButton::clicked, this, &DbaLiveMonitorPane::onStartMonitoring);
    ctrlRow->addWidget(startBtn_);

    pauseBtn_ = new PushButton(trText(QStringLiteral("暂停")), card);
    pauseBtn_->setObjectName(QStringLiteral("dbaMonitorPauseBtn"));
    connect(pauseBtn_, &PushButton::clicked, this, &DbaLiveMonitorPane::onPauseMonitoring);
    ctrlRow->addWidget(pauseBtn_);

    sampleBtn_ = new PushButton(trText(QStringLiteral("立即采样")), card);
    sampleBtn_->setObjectName(QStringLiteral("dbaMonitorSampleBtn"));
    connect(sampleBtn_, &PushButton::clicked, this, &DbaLiveMonitorPane::onSampleNow);
    ctrlRow->addWidget(sampleBtn_);

    demoBtn_ = new PushButton(trText(QStringLiteral("模拟演示")), card);
    demoBtn_->setObjectName(QStringLiteral("dbaMonitorDemoBtn"));
    connect(demoBtn_, &PushButton::clicked, this, &DbaLiveMonitorPane::onSimulateDemo);
    ctrlRow->addWidget(demoBtn_);

    exportCsvBtn_ = new PushButton(trText(QStringLiteral("导出 CSV")), card);
    exportCsvBtn_->setObjectName(QStringLiteral("dbaMonitorExportBtn"));
    connect(exportCsvBtn_, &PushButton::clicked, this, &DbaLiveMonitorPane::onExportCsv);
    ctrlRow->addWidget(exportCsvBtn_);

    outer->addLayout(ctrlRow);
    return card;
}

DbaLiveMonitorPane::KpiCardWidgets DbaLiveMonitorPane::buildKpiCard(
    const QString &cardObjectName,
    const QString &chartObjectName,
    const QString &title,
    const QString &initialDetail,
    QWidget *parent) {
    KpiCardWidgets w;
    w.card = makeCard(parent);
    w.card->setObjectName(cardObjectName);

    auto *layout = new QVBoxLayout(w.card);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(6);

    auto *headRow = new QHBoxLayout();
    headRow->setSpacing(8);
    w.titleLabel = new QLabel(title, w.card);
    applyRelativeFont(w.titleLabel, 1, true);
    headRow->addWidget(w.titleLabel, 1);

    w.badgeLabel = makeBadgeLabel(trText(QStringLiteral("待采样")), QStringLiteral("default"), w.card);
    headRow->addWidget(w.badgeLabel);
    layout->addLayout(headRow);

    auto *valRow = new QHBoxLayout();
    valRow->setSpacing(10);
    w.valueLabel = new QLabel(QStringLiteral("--"), w.card);
    w.valueLabel->setProperty("i18nSkip", true);
    applyRelativeFont(w.valueLabel, 7, true);
    valRow->addWidget(w.valueLabel);
    valRow->addStretch(1);

    w.detailLabel = new QLabel(initialDetail, w.card);
    w.detailLabel->setProperty("i18nSkip", true);
    w.detailLabel->setProperty("muted", true);
    valRow->addWidget(w.detailLabel);
    layout->addLayout(valRow);

    w.chart = new SparklineChart(w.card);
    w.chart->setObjectName(chartObjectName);
    layout->addWidget(w.chart);

    return w;
}

QWidget *DbaLiveMonitorPane::buildKpiGrid(QWidget *parent) {
    auto *container = new QWidget(parent);
    auto *grid = new QGridLayout(container);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(10);

    kpiConnections_ = buildKpiCard(
        QStringLiteral("dbaMonitorKpiConnections"),
        QStringLiteral("dbaMonitorSparkConnections"),
        trText(QStringLiteral("活跃连接")),
        trText(QStringLiteral("占用率: --")),
        container);
    kpiConnections_.chart->setUnitSuffix(QStringLiteral("%"));

    kpiQps_ = buildKpiCard(
        QStringLiteral("dbaMonitorKpiQps"),
        QStringLiteral("dbaMonitorSparkQps"),
        trText(QStringLiteral("实时 QPS")),
        trText(QStringLiteral("每秒查询增量")),
        container);

    kpiLocks_ = buildKpiCard(
        QStringLiteral("dbaMonitorKpiLocks"),
        QStringLiteral("dbaMonitorSparkLocks"),
        trText(QStringLiteral("锁等待 / 阻塞")),
        trText(QStringLiteral("阻塞会话数")),
        container);

    kpiCacheHit_ = buildKpiCard(
        QStringLiteral("dbaMonitorKpiCacheHit"),
        QStringLiteral("dbaMonitorSparkCacheHit"),
        trText(QStringLiteral("缓存命中率")),
        trText(QStringLiteral("复制延迟: --")),
        container);
    kpiCacheHit_.chart->setUnitSuffix(QStringLiteral("%"));

    grid->addWidget(kpiConnections_.card, 0, 0);
    grid->addWidget(kpiQps_.card, 0, 1);
    grid->addWidget(kpiLocks_.card, 1, 0);
    grid->addWidget(kpiCacheHit_.card, 1, 1);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);
    return container;
}

QWidget *DbaLiveMonitorPane::buildThresholdCard(QWidget *parent) {
    QFrame *card = makeCard(parent);
    card->setObjectName(QStringLiteral("dbaMonitorThresholdCard"));
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(10);

    auto *title = new QLabel(trText(QStringLiteral("告警阈值配置")), card);
    applyRelativeFont(title, 1, true);
    layout->addWidget(title);

    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(8);

    const DbaAlertThresholds defaults;

    // Connections %
    grid->addWidget(new QLabel(trText(QStringLiteral("连接率警告 (%)")), card), 0, 0);
    connWarnSpin_ = new DecimalInput(card);
    connWarnSpin_->setRange(1.0, 99.0);
    connWarnSpin_->setDecimals(1);
    connWarnSpin_->setValue(defaults.connectionWarnPct);
    grid->addWidget(connWarnSpin_, 0, 1);

    grid->addWidget(new QLabel(trText(QStringLiteral("连接率严重 (%)")), card), 0, 2);
    connCritSpin_ = new DecimalInput(card);
    connCritSpin_->setRange(1.0, 100.0);
    connCritSpin_->setDecimals(1);
    connCritSpin_->setValue(defaults.connectionCritPct);
    grid->addWidget(connCritSpin_, 0, 3);

    // Lock waits
    grid->addWidget(new QLabel(trText(QStringLiteral("锁等待警告")), card), 0, 4);
    lockWarnSpin_ = new NumberInput(card);
    lockWarnSpin_->setRange(1, 10000);
    lockWarnSpin_->setValue(int(defaults.lockWaitWarn));
    grid->addWidget(lockWarnSpin_, 0, 5);

    grid->addWidget(new QLabel(trText(QStringLiteral("锁等待严重")), card), 0, 6);
    lockCritSpin_ = new NumberInput(card);
    lockCritSpin_->setRange(1, 10000);
    lockCritSpin_->setValue(int(defaults.lockWaitCrit));
    grid->addWidget(lockCritSpin_, 0, 7);

    // Cache hit min %
    grid->addWidget(new QLabel(trText(QStringLiteral("命中率警告下限 (%)")), card), 1, 0);
    cacheWarnSpin_ = new DecimalInput(card);
    cacheWarnSpin_->setRange(0.0, 100.0);
    cacheWarnSpin_->setDecimals(1);
    cacheWarnSpin_->setValue(defaults.cacheHitWarnMinPct);
    grid->addWidget(cacheWarnSpin_, 1, 1);

    grid->addWidget(new QLabel(trText(QStringLiteral("命中率严重下限 (%)")), card), 1, 2);
    cacheCritSpin_ = new DecimalInput(card);
    cacheCritSpin_->setRange(0.0, 100.0);
    cacheCritSpin_->setDecimals(1);
    cacheCritSpin_->setValue(defaults.cacheHitCritMinPct);
    grid->addWidget(cacheCritSpin_, 1, 3);

    // Replication lag sec
    grid->addWidget(new QLabel(trText(QStringLiteral("延迟警告 (秒)")), card), 1, 4);
    lagWarnSpin_ = new DecimalInput(card);
    lagWarnSpin_->setRange(0.1, 86400.0);
    lagWarnSpin_->setDecimals(1);
    lagWarnSpin_->setValue(defaults.replicationLagWarnSec);
    grid->addWidget(lagWarnSpin_, 1, 5);

    grid->addWidget(new QLabel(trText(QStringLiteral("延迟严重 (秒)")), card), 1, 6);
    lagCritSpin_ = new DecimalInput(card);
    lagCritSpin_->setRange(0.1, 86400.0);
    lagCritSpin_->setDecimals(1);
    lagCritSpin_->setValue(defaults.replicationLagCritSec);
    grid->addWidget(lagCritSpin_, 1, 7);

    for (int col = 1; col <= 7; col += 2)
        grid->setColumnStretch(col, 1);

    connect(connWarnSpin_, QOverload<double>::of(&DecimalInput::valueChanged),
            this, [this](double) { onThresholdsChanged(); });
    connect(connCritSpin_, QOverload<double>::of(&DecimalInput::valueChanged),
            this, [this](double) { onThresholdsChanged(); });
    connect(lockWarnSpin_, QOverload<int>::of(&NumberInput::valueChanged),
            this, [this](int) { onThresholdsChanged(); });
    connect(lockCritSpin_, QOverload<int>::of(&NumberInput::valueChanged),
            this, [this](int) { onThresholdsChanged(); });
    connect(cacheWarnSpin_, QOverload<double>::of(&DecimalInput::valueChanged),
            this, [this](double) { onThresholdsChanged(); });
    connect(cacheCritSpin_, QOverload<double>::of(&DecimalInput::valueChanged),
            this, [this](double) { onThresholdsChanged(); });
    connect(lagWarnSpin_, QOverload<double>::of(&DecimalInput::valueChanged),
            this, [this](double) { onThresholdsChanged(); });
    connect(lagCritSpin_, QOverload<double>::of(&DecimalInput::valueChanged),
            this, [this](double) { onThresholdsChanged(); });

    layout->addLayout(grid);
    return card;
}

QWidget *DbaLiveMonitorPane::buildAlertTableCard(QWidget *parent) {
    QFrame *card = makeCard(parent);
    card->setObjectName(QStringLiteral("dbaMonitorAlertCard"));
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(8);

    auto *headRow = new QHBoxLayout();
    headRow->setSpacing(8);
    auto *title = new QLabel(trText(QStringLiteral("告警历史")), card);
    applyRelativeFont(title, 1, true);
    headRow->addWidget(title);

    alertCountBadge_ = makeBadgeLabel(QStringLiteral("0"), QStringLiteral("default"), card);
    alertCountBadge_->setProperty("i18nSkip", true);
    headRow->addWidget(alertCountBadge_);
    headRow->addStretch(1);

    clearAlertsBtn_ = new PushButton(trText(QStringLiteral("清空告警")), card);
    clearAlertsBtn_->setObjectName(QStringLiteral("dbaMonitorClearAlertsBtn"));
    connect(clearAlertsBtn_, &PushButton::clicked, this, &DbaLiveMonitorPane::onClearAlerts);
    headRow->addWidget(clearAlertsBtn_);
    layout->addLayout(headRow);

    alertTable_ = new QTableWidget(card);
    alertTable_->setObjectName(QStringLiteral("dbaMonitorAlertTable"));
    alertTable_->setColumnCount(6);
    alertTable_->setHorizontalHeaderLabels(QStringList{
        trText(QStringLiteral("时间")),
        trText(QStringLiteral("级别")),
        trText(QStringLiteral("指标")),
        trText(QStringLiteral("当前值")),
        trText(QStringLiteral("阈值")),
        trText(QStringLiteral("告警详情"))
    });
    alertTable_->setAlternatingRowColors(true);
    alertTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    alertTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    alertTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    alertTable_->setShowGrid(false);
    alertTable_->verticalHeader()->setVisible(false);
    alertTable_->verticalHeader()->setDefaultSectionSize(30);
    alertTable_->horizontalHeader()->setStretchLastSection(true);
    alertTable_->setColumnWidth(0, 108);
    alertTable_->setColumnWidth(1, 72);
    alertTable_->setColumnWidth(2, 118);
    alertTable_->setColumnWidth(3, 92);
    alertTable_->setColumnWidth(4, 92);
    alertTable_->setMinimumHeight(140);
    layout->addWidget(alertTable_, 1);

    return card;
}

QWidget *DbaLiveMonitorPane::buildFooterBar(QWidget *parent) {
    auto *bar = new QWidget(parent);
    auto *row = new QHBoxLayout(bar);
    row->setContentsMargins(2, 2, 2, 0);
    row->setSpacing(10);

    statusLabel_ = new SingleLineStatusLabel(bar);
    statusLabel_->setObjectName(QStringLiteral("dbaMonitorStatusLabel"));
    statusLabel_->setProperty("i18nSkip", true);
    row->addWidget(statusLabel_, 1);

    cancelBtn_ = new PushButton(trText(QStringLiteral("取消采样")), bar);
    cancelBtn_->setObjectName(QStringLiteral("dbaMonitorCancelBtn"));
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, &DbaLiveMonitorPane::onCancelSampling);
    row->addWidget(cancelBtn_);

    if (!embeddedInTab_) {
        closeBtn_ = new PushButton(trText(QStringLiteral("关闭")), bar);
        closeBtn_->setObjectName(QStringLiteral("dbaMonitorCloseBtn"));
        connect(closeBtn_, &PushButton::clicked, this, [this] { emit closeRequested(); });
        row->addWidget(closeBtn_);
    }

    return bar;
}

DbaAlertThresholds DbaLiveMonitorPane::collectThresholds() const {
    DbaAlertThresholds t;
    if (connWarnSpin_)
        t.connectionWarnPct = connWarnSpin_->value();
    if (connCritSpin_)
        t.connectionCritPct = qMax(t.connectionWarnPct, connCritSpin_->value());
    if (lockWarnSpin_)
        t.lockWaitWarn = qint64(lockWarnSpin_->value());
    if (lockCritSpin_)
        t.lockWaitCrit = qMax(t.lockWaitWarn, qint64(lockCritSpin_->value()));
    if (cacheWarnSpin_)
        t.cacheHitWarnMinPct = cacheWarnSpin_->value();
    if (cacheCritSpin_)
        t.cacheHitCritMinPct = qMin(t.cacheHitWarnMinPct, cacheCritSpin_->value());
    if (lagWarnSpin_)
        t.replicationLagWarnSec = lagWarnSpin_->value();
    if (lagCritSpin_)
        t.replicationLagCritSec = qMax(t.replicationLagWarnSec, lagCritSpin_->value());
    return t;
}

int DbaLiveMonitorPane::selectedIntervalMs() const {
    if (!intervalSelect_)
        return 5000;
    const int ms = intervalSelect_->currentData().toInt();
    return qBound(1000, ms > 0 ? ms : 5000, 300000);
}

void DbaLiveMonitorPane::setBadgeAppearance(QLabel *label, const QString &text, const QString &kind) {
    if (!label)
        return;
    label->setText(text);
    label->setProperty("badgeKind", kind.isEmpty() ? QStringLiteral("default") : kind);
    if (label->style()) {
        label->style()->unpolish(label);
        label->style()->polish(label);
    }
    label->update();
}

void DbaLiveMonitorPane::setStatusMessage(const QString &text) {
    if (statusLabel_)
        statusLabel_->setText(text);
}

void DbaLiveMonitorPane::setSamplingState(bool sampling) {
    sampling_ = sampling;
    updateLiveControls();
}

void DbaLiveMonitorPane::updateLiveControls() {
    if (startBtn_)
        startBtn_->setEnabled(!monitoring_);
    if (pauseBtn_)
        pauseBtn_->setEnabled(monitoring_);
    if (sampleBtn_)
        sampleBtn_->setEnabled(!sampling_);
    if (cancelBtn_)
        cancelBtn_->setEnabled(sampling_);
    if (exportCsvBtn_)
        exportCsvBtn_->setEnabled(!samples_.isEmpty());
}

void DbaLiveMonitorPane::ingestSample(const DbaTelemetrySample &sample, bool isDemo) {
    samples_.append(sample);
    while (int(samples_.size()) > kMaxSamples)
        samples_.removeFirst();

    const QVector<DbaAlertEvent> newAlerts = evaluateDbaAlerts(sample, collectThresholds());
    if (!newAlerts.isEmpty())
        appendAlertsToHistory(newAlerts);

    refreshKpiCards();

    if (exportCsvBtn_)
        exportCsvBtn_->setEnabled(!samples_.isEmpty());

    if (!isDemo && !sample.note.isEmpty()) {
        setStatusMessage(sample.note);
    } else if (!isDemo) {
        setStatusMessage(trText(QStringLiteral("采样完成（累计 %1 条样本，告警 %2 条）"))
                             .arg(int(samples_.size()))
                             .arg(int(alerts_.size())));
    }
}

void DbaLiveMonitorPane::refreshKpiCards() {
    if (samples_.isEmpty())
        return;

    const DbaTelemetrySample &latest = samples_[int(samples_.size()) - 1];
    const DbaAlertThresholds thresholds = collectThresholds();

    const int startIdx = qMax(0, int(samples_.size()) - kMaxSparklinePoints);
    QVector<double> connSeries;
    QVector<double> qpsSeries;
    QVector<double> lockSeries;
    QVector<double> cacheSeries;
    const int reserveCount = int(samples_.size()) - startIdx;
    connSeries.reserve(reserveCount);
    qpsSeries.reserve(reserveCount);
    lockSeries.reserve(reserveCount);
    cacheSeries.reserve(reserveCount);

    for (int i = startIdx; i < int(samples_.size()); ++i) {
        const DbaTelemetrySample &s = samples_[i];
        connSeries.append(s.connectionUtilizationPct());
        qpsSeries.append(s.qps);
        lockSeries.append(double(s.lockWaits));
        cacheSeries.append(s.cacheHitRatioPct >= 0.0 ? s.cacheHitRatioPct : 0.0);
    }

    // 1. Active Connections
    const double util = latest.connectionUtilizationPct();
    DbaAlertSeverity connSev = DbaAlertSeverity::Ok;
    if (latest.maxConnections > 0) {
        if (util >= thresholds.connectionCritPct)
            connSev = DbaAlertSeverity::Critical;
        else if (util >= thresholds.connectionWarnPct)
            connSev = DbaAlertSeverity::Warn;
    }
    kpiConnections_.valueLabel->setText(
        latest.maxConnections > 0
            ? QStringLiteral("%1 / %2").arg(latest.activeConnections).arg(latest.maxConnections)
            : QString::number(latest.activeConnections));
    kpiConnections_.detailLabel->setText(
        trText(QStringLiteral("占用率: %1%")).arg(QString::number(util, 'f', 1)));
    setBadgeAppearance(kpiConnections_.badgeLabel, dbaAlertSeverityLabel(connSev), badgeKindForSeverity(connSev));
    kpiConnections_.chart->setWarningLine(thresholds.connectionWarnPct, true);
    kpiConnections_.chart->setTone(
        connSev == DbaAlertSeverity::Critical ? SparklineChart::Tone::Danger
        : connSev == DbaAlertSeverity::Warn ? SparklineChart::Tone::Warning
        : SparklineChart::Tone::Accent);
    kpiConnections_.chart->setSeries(connSeries, 0.0, 100.0);

    // 2. Real-time QPS
    kpiQps_.valueLabel->setText(
        latest.qps >= 100.0 ? QString::number(qRound64(latest.qps)) : QString::number(latest.qps, 'f', 1));
    kpiQps_.detailLabel->setText(
        trText(QStringLiteral("样本数: %1")).arg(int(samples_.size())));
    setBadgeAppearance(kpiQps_.badgeLabel, trText(QStringLiteral("实时")), QStringLiteral("staging"));
    kpiQps_.chart->setTone(SparklineChart::Tone::Accent);
    kpiQps_.chart->setSeries(qpsSeries, 0.0, -1.0);

    // 3. Lock Waits / Blocking
    DbaAlertSeverity lockSev = DbaAlertSeverity::Ok;
    if (latest.lockWaits >= thresholds.lockWaitCrit)
        lockSev = DbaAlertSeverity::Critical;
    else if (latest.lockWaits >= thresholds.lockWaitWarn)
        lockSev = DbaAlertSeverity::Warn;
    kpiLocks_.valueLabel->setText(QString::number(latest.lockWaits));
    kpiLocks_.detailLabel->setText(
        trText(QStringLiteral("告警阈值: %1 / %2"))
            .arg(thresholds.lockWaitWarn)
            .arg(thresholds.lockWaitCrit));
    setBadgeAppearance(kpiLocks_.badgeLabel, dbaAlertSeverityLabel(lockSev), badgeKindForSeverity(lockSev));
    kpiLocks_.chart->setWarningLine(double(thresholds.lockWaitWarn), true);
    kpiLocks_.chart->setTone(
        lockSev == DbaAlertSeverity::Critical ? SparklineChart::Tone::Danger
        : lockSev == DbaAlertSeverity::Warn ? SparklineChart::Tone::Warning
        : SparklineChart::Tone::Success);
    kpiLocks_.chart->setSeries(lockSeries, 0.0, -1.0);

    // 4. Cache Hit Ratio & Replication Lag
    DbaAlertSeverity cacheSev = DbaAlertSeverity::Ok;
    if (latest.cacheHitRatioPct >= 0.0) {
        if (latest.cacheHitRatioPct <= thresholds.cacheHitCritMinPct)
            cacheSev = DbaAlertSeverity::Critical;
        else if (latest.cacheHitRatioPct <= thresholds.cacheHitWarnMinPct)
            cacheSev = DbaAlertSeverity::Warn;
        kpiCacheHit_.valueLabel->setText(
            QStringLiteral("%1%").arg(QString::number(latest.cacheHitRatioPct, 'f', 2)));
    } else {
        kpiCacheHit_.valueLabel->setText(QStringLiteral("--"));
    }
    if (latest.replicationLagSec >= 0.0) {
        if (latest.replicationLagSec >= thresholds.replicationLagCritSec)
            cacheSev = DbaAlertSeverity::Critical;
        else if (latest.replicationLagSec >= thresholds.replicationLagWarnSec &&
                 cacheSev == DbaAlertSeverity::Ok)
            cacheSev = DbaAlertSeverity::Warn;
        kpiCacheHit_.detailLabel->setText(
            trText(QStringLiteral("复制延迟: %1 s")).arg(QString::number(latest.replicationLagSec, 'f', 1)));
    } else {
        kpiCacheHit_.detailLabel->setText(trText(QStringLiteral("复制延迟: --")));
    }
    setBadgeAppearance(kpiCacheHit_.badgeLabel, dbaAlertSeverityLabel(cacheSev), badgeKindForSeverity(cacheSev));
    kpiCacheHit_.chart->setWarningLine(thresholds.cacheHitWarnMinPct, true);
    kpiCacheHit_.chart->setTone(
        cacheSev == DbaAlertSeverity::Critical ? SparklineChart::Tone::Danger
        : cacheSev == DbaAlertSeverity::Warn ? SparklineChart::Tone::Warning
        : SparklineChart::Tone::Success);
    kpiCacheHit_.chart->setSeries(cacheSeries, 70.0, 100.0);
}

void DbaLiveMonitorPane::appendAlertsToHistory(const QVector<DbaAlertEvent> &events) {
    for (int i = 0; i < int(events.size()); ++i)
        alerts_.prepend(events[i]);
    while (int(alerts_.size()) > kMaxAlerts)
        alerts_.removeLast();
    rebuildAlertTable();
}

void DbaLiveMonitorPane::rebuildAlertTable() {
    if (!alertTable_)
        return;
    const int rows = int(alerts_.size());
    alertTable_->setRowCount(rows);
    for (int i = 0; i < rows; ++i) {
        const DbaAlertEvent &ev = alerts_[i];
        const QString timeStr = ev.timestampMs > 0
                                    ? QDateTime::fromMSecsSinceEpoch(ev.timestampMs, Qt::LocalTime)
                                          .toString(QStringLiteral("HH:mm:ss"))
                                    : QStringLiteral("--");
        alertTable_->setItem(i, 0, makeCellItem(timeStr, Qt::AlignCenter));
        alertTable_->setItem(i, 1, makeCellItem(dbaAlertSeverityLabel(ev.severity), Qt::AlignCenter));
        alertTable_->setItem(i, 2, makeCellItem(ev.metricLabel));
        alertTable_->setItem(i, 3, makeCellItem(formatMetricValue(ev), Qt::AlignRight | Qt::AlignVCenter));
        alertTable_->setItem(i, 4, makeCellItem(formatThresholdValue(ev), Qt::AlignRight | Qt::AlignVCenter));
        alertTable_->setItem(i, 5, makeCellItem(ev.message));
    }

    if (alertCountBadge_) {
        const DbaAlertSeverity highest = highestDbaAlertSeverity(alerts_);
        const QString kind = alerts_.isEmpty() ? QStringLiteral("default") : badgeKindForSeverity(highest);
        setBadgeAppearance(alertCountBadge_, QString::number(rows), kind);
    }
}

void DbaLiveMonitorPane::onStartMonitoring() {
    monitoring_ = true;
    consecutiveErrors_ = 0;
    demoMode_ = !supportsDbaTelemetry(profile_.driver);
    pollTimer_->setInterval(selectedIntervalMs());
    pollTimer_->start();
    if (demoMode_) {
        setBadgeAppearance(statusBadge_, trText(QStringLiteral("模拟监控中")), QStringLiteral("staging"));
    } else {
        setBadgeAppearance(statusBadge_, trText(QStringLiteral("实时监控中")), QStringLiteral("success"));
    }
    updateLiveControls();
    onPollTick();
}

void DbaLiveMonitorPane::onPauseMonitoring() {
    monitoring_ = false;
    if (pollTimer_)
        pollTimer_->stop();
    setBadgeAppearance(statusBadge_, trText(QStringLiteral("已暂停")), QStringLiteral("warning"));
    setStatusMessage(trText(QStringLiteral("已暂停自动采样")));
    updateLiveControls();
}

void DbaLiveMonitorPane::onSampleNow() {
    if (sampling_)
        return;
    if (demoMode_ || !supportsDbaTelemetry(profile_.driver)) {
        const DbaTelemetrySample sample = buildDemoDbaTelemetrySample(profile_.driver, demoTick_);
        ++demoTick_;
        ingestSample(sample, true);
        setStatusMessage(trText(QStringLiteral("已追加 1 条模拟采样（累计 %1 条）")).arg(int(samples_.size())));
        return;
    }

    const Cancellation cancel = cancellation();
    activeCancel_ = cancel;
    setSamplingState(true);
    setStatusMessage(trText(QStringLiteral("正在后台采样数据库性能指标")));

    const ConnectionProfile profileCopy = profile_;
    const DbaTelemetryCounters countersCopy = counters_;
    QPointer<DbaLiveMonitorPane> self(this);

    QThread *worker = QThread::create([self, profileCopy, countersCopy, cancel]() {
        DbaTelemetrySample sample;
        DbaTelemetryCounters nextCounters = countersCopy;
        bool failed = false;
        QString errorText;
        try {
            sample = sampleDbaTelemetry(profileCopy, nextCounters, cancel);
        } catch (const std::exception &e) {
            failed = true;
            errorText = QString::fromUtf8(e.what());
            sample.timestampMs = QDateTime::currentMSecsSinceEpoch();
            sample.note = errorText;
        } catch (...) {
            failed = true;
            errorText = trText(QStringLiteral("后台采样出现未知异常"));
            sample.timestampMs = QDateTime::currentMSecsSinceEpoch();
            sample.note = errorText;
        }

        if (!self)
            return;
        QMetaObject::invokeMethod(
            self.data(),
            [self, sample, nextCounters, cancel, failed, errorText]() {
                if (!self)
                    return;
                if (self->activeCancel_ == cancel) {
                    self->counters_ = nextCounters;
                    self->setSamplingState(false);
                }
                if (cancel && cancel->load()) {
                    self->setStatusMessage(trText(QStringLiteral("已取消本次采样")));
                    return;
                }
                self->ingestSample(sample, false);
                if (!failed) {
                    self->consecutiveErrors_ = 0;
                } else {
                    ++self->consecutiveErrors_;
                    if (self->monitoring_ &&
                        shouldPauseMonitorAutoRefresh(true, errorText, self->consecutiveErrors_, 3)) {
                        self->onPauseMonitoring();
                        self->setStatusMessage(isAuthenticationFailureError(errorText)
                            ? trText(QStringLiteral("认证失败，已自动暂停采样：%1")).arg(errorText)
                            : trText(QStringLiteral("连续采样失败 3 次，已自动暂停采样：%1")).arg(errorText));
                    }
                }
            },
            Qt::QueuedConnection);
    });

    activeThread_ = worker;
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void DbaLiveMonitorPane::onSimulateDemo() {
    injectDemoSamples(24);
}

void DbaLiveMonitorPane::onExportCsv() {
    if (samples_.isEmpty()) {
        setStatusMessage(trText(QStringLiteral("暂无可导出的采样数据")));
        return;
    }
    const QString defaultName = QStringLiteral("dba-telemetry-%1.csv")
                                    .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString path = QFileDialog::getSaveFileName(
        this,
        trText(QStringLiteral("导出监控采样 CSV")),
        defaultName,
        trText(QStringLiteral("CSV 文件 (*.csv)")));
    if (path.isEmpty())
        return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        setStatusMessage(trText(QStringLiteral("导出失败：%1")).arg(file.errorString()));
        return;
    }
    const QByteArray payload = exportDbaTelemetryCsv(samples_).toUtf8();
    const qint64 written = file.write(payload);
    file.close();
    if (written != qint64(payload.size())) {
        setStatusMessage(trText(QStringLiteral("导出 CSV 未完整写入")));
        return;
    }
    setStatusMessage(trText(QStringLiteral("已导出 %1 条采样数据至 CSV")).arg(int(samples_.size())));
}

void DbaLiveMonitorPane::onCancelSampling() {
    if (activeCancel_)
        activeCancel_->store(true);
    setStatusMessage(trText(QStringLiteral("正在取消当前采样")));
}

void DbaLiveMonitorPane::onClearAlerts() {
    alerts_.clear();
    rebuildAlertTable();
    setStatusMessage(trText(QStringLiteral("已清空告警历史")));
}

void DbaLiveMonitorPane::onIntervalChanged() {
    if (pollTimer_ && monitoring_)
        pollTimer_->setInterval(selectedIntervalMs());
}

void DbaLiveMonitorPane::onThresholdsChanged() {
    refreshKpiCards();
}

void DbaLiveMonitorPane::onPollTick() {
    if (!monitoring_)
        return;
    onSampleNow();
}

void openDbaLiveMonitorPane(MainWindow *window, const ConnectionProfile &profile) {
    if (!window || !window->tabs_)
        return;
    const QString targetKey = !profile.id.trimmed().isEmpty()
        ? profile.id.trimmed()
        : QStringLiteral("%1|%2|%3|%4")
              .arg(databaseKindKey(profile.driver), profile.host.trimmed())
              .arg(profile.port)
              .arg(profile.database.trimmed());

    for (int i = 0; i < window->tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<DbaLiveMonitorPane *>(window->tabs_->widget(i))) {
            if (existing->driver() == profile.driver && existing->connectionKey() == targetKey) {
                window->tabs_->setCurrentIndex(i);
                return;
            }
        }
    }

    auto *pane = new DbaLiveMonitorPane(profile, true, window);
    const QString engineName = databaseKindName(profile.driver);
    const QString connName = profile.name.trimmed().isEmpty()
        ? (profile.host.trimmed().isEmpty() ? engineName : profile.host.trimmed())
        : profile.name.trimmed();
    const QString title = trText(QStringLiteral("%1 · 实时性能监控")).arg(connName);
    const int idx = window->addWorkspaceTab(pane, title, databaseIcon(profile.driver));
    window->tabs_->setCurrentIndex(idx);
}

} // namespace quesail::ui
