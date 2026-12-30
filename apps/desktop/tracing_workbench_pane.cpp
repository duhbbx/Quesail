// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tracing_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QDateTime>
#include <QEvent>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScrollArea>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QTimeZone>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kHeaderHeight = 28;
constexpr int kRowHeight = 26;
constexpr int kDepthIndentPx = 14;
constexpr int kMinLabelColWidth = 180;
constexpr int kMaxLabelColWidth = 280;
constexpr int kBarColorSlots = 4;

QString formatDurationUs(qint64 durationUs) {
    const qint64 us = qMax<qint64>(0, durationUs);
    if (us >= 1000000LL)
        return QString::number(double(us) / 1000000.0, 'f', 2) + QStringLiteral(" s");
    if (us >= 1000LL)
        return QString::number(double(us) / 1000.0, 'f', 2) + QStringLiteral(" ms");
    return QString::number(us) + QStringLiteral(" us");
}

QString formatStartTimeUs(qint64 startTimeUs) {
    if (startTimeUs <= 0)
        return QStringLiteral("-");
    const qint64 epochMs = startTimeUs / 1000LL;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(epochMs, QTimeZone::systemTimeZone());
#else
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(epochMs, Qt::LocalTime);
#endif
    return dt.toString(QStringLiteral("MM-dd HH:mm:ss.zzz"));
}

QFont makeMonospaceFont(const QFont &base) {
    QFont mono = adjustedFont(base, 0.0, 10.0);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    return mono;
}

} // namespace

SpanWaterfallWidget::SpanWaterfallWidget(QWidget *parent)
    : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setMouseTracking(true);
    setMinimumHeight(180);
    bindThemeRefresh(this, [this]() { update(); });
}

void SpanWaterfallWidget::setTrace(const quesail::TraceRecord &trace) {
    trace_ = trace;
    selectedIndex_ = trace_.spans.isEmpty() ? -1 : 0;
    hoveredIndex_ = -1;
    rebuildServiceColorMap();
    const int contentHeight = kHeaderHeight + int(trace_.spans.size()) * kRowHeight + 12;
    setMinimumHeight(qMax(180, contentHeight));
    updateGeometry();
    update();
}

void SpanWaterfallWidget::clear() {
    trace_ = quesail::TraceRecord{};
    serviceColorSlot_.clear();
    selectedIndex_ = -1;
    hoveredIndex_ = -1;
    setMinimumHeight(180);
    updateGeometry();
    update();
}

void SpanWaterfallWidget::setSelectedSpanIndex(int index) {
    const int clamped = (index >= 0 && index < int(trace_.spans.size())) ? index : -1;
    if (selectedIndex_ != clamped) {
        selectedIndex_ = clamped;
        update();
    }
}

QSize SpanWaterfallWidget::sizeHint() const {
    const int contentHeight = kHeaderHeight + int(trace_.spans.size()) * kRowHeight + 12;
    return QSize(680, qMax(220, contentHeight));
}

QSize SpanWaterfallWidget::minimumSizeHint() const {
    return QSize(320, 180);
}

void SpanWaterfallWidget::rebuildServiceColorMap() {
    serviceColorSlot_.clear();
    int nextSlot = 0;
    for (int i = 0; i < int(trace_.spans.size()); ++i) {
        const QString svc = trace_.spans.at(i).serviceName;
        if (!serviceColorSlot_.contains(svc)) {
            serviceColorSlot_.insert(svc, nextSlot % kBarColorSlots);
            ++nextSlot;
        }
    }
}

QColor SpanWaterfallWidget::colorForSpan(const quesail::TraceSpan &span) const {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    if (span.isError)
        return QColor(c.danger);
    const int slot = serviceColorSlot_.value(span.serviceName, 0);
    const QColor palette[kBarColorSlots] = {
        QColor(c.accent),
        QColor(ed.functionName),
        QColor(c.success),
        QColor(c.warning),
    };
    return palette[slot % kBarColorSlots];
}

int SpanWaterfallWidget::spanIndexAtY(int y) const {
    if (y < kHeaderHeight || trace_.spans.isEmpty())
        return -1;
    const int idx = (y - kHeaderHeight) / kRowHeight;
    if (idx < 0 || idx >= int(trace_.spans.size()))
        return -1;
    return idx;
}

void SpanWaterfallWidget::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        const int idx = spanIndexAtY(event->pos().y());
        if (idx >= 0) {
            selectedIndex_ = idx;
            update();
            emit spanSelected(idx);
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void SpanWaterfallWidget::mouseMoveEvent(QMouseEvent *event) {
    const int idx = spanIndexAtY(event->pos().y());
    if (idx != hoveredIndex_) {
        hoveredIndex_ = idx;
        setCursor(idx >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void SpanWaterfallWidget::leaveEvent(QEvent *event) {
    if (hoveredIndex_ != -1) {
        hoveredIndex_ = -1;
        setCursor(Qt::ArrowCursor);
        update();
    }
    QWidget::leaveEvent(event);
}

void SpanWaterfallWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        update();
    }
}

void SpanWaterfallWidget::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const QColor bg(c.bgSurface);
    const QColor headerBg(c.bgSubtle);
    const QColor borderCol(c.border);
    const QColor gridCol(c.borderSubtle);
    const QColor selectedBg(c.bgSelected);
    const QColor hoverBg(c.bgHover);
    const QColor textPrimary(c.textPrimary);
    const QColor textSecondary(c.textSecondary);
    const QColor textMuted(c.textMuted);
    const QColor accentCol(c.accent);
    const QColor dangerCol(c.danger);

    const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(borderCol, 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(frameRect, 4.0, 4.0);

    if (trace_.spans.isEmpty()) {
        p.setPen(textMuted);
        p.setFont(adjustedFont(font(), 0.0, 10.0));
        p.drawText(rect(), Qt::AlignCenter,
                   quesail::trText(QStringLiteral("请选择一条链路以查看 Span 瀑布图")));
        return;
    }

    const int labelColW = qBound(kMinLabelColWidth, width() / 3, kMaxLabelColWidth);
    const qreal timelineLeft = qreal(labelColW) + 12.0;
    const qreal timelineRight = qreal(width()) - 14.0;
    const qreal timelineWidth = qMax<qreal>(60.0, timelineRight - timelineLeft);

    // Header ruler background
    p.setPen(Qt::NoPen);
    p.setBrush(headerBg);
    p.drawRect(QRectF(1.0, 1.0, qMax<qreal>(0.0, width() - 2.0), kHeaderHeight - 1.0));
    p.setPen(QPen(borderCol, 1.0));
    p.drawLine(QPointF(1.0, kHeaderHeight), QPointF(width() - 1.0, kHeaderHeight));
    p.drawLine(QPointF(labelColW, 1.0), QPointF(labelColW, height() - 1.0));

    const QFont smallFont = adjustedFont(font(), -1.5, 9.0);
    const QFont rowFont = adjustedFont(font(), -0.5, 9.5);
    const QFontMetricsF rowFm(rowFont);

    p.setFont(smallFont);
    p.setPen(textSecondary);
    p.drawText(QRectF(10.0, 0.0, labelColW - 18.0, kHeaderHeight),
               Qt::AlignLeft | Qt::AlignVCenter,
               quesail::trText(QStringLiteral("服务 / 操作 (%1)")).arg(int(trace_.spans.size())));

    const qint64 traceStart = trace_.startTimeUs;
    const qint64 traceDur = qMax<qint64>(1, trace_.durationUs);

    // Ruler ticks and vertical grid lines
    constexpr int kTicks = 4;
    for (int t = 0; t <= kTicks; ++t) {
        const qreal ratio = qreal(t) / qreal(kTicks);
        const qreal x = timelineLeft + ratio * timelineWidth;
        p.setPen(QPen(gridCol, 1.0, Qt::DashLine));
        p.drawLine(QPointF(x, kHeaderHeight), QPointF(x, height() - 2.0));

        const qint64 tickUs = qint64(double(traceDur) * ratio);
        const QString tickText = formatDurationUs(tickUs);
        p.setPen(textMuted);
        Qt::Alignment align = Qt::AlignCenter;
        qreal textX = x - 34.0;
        if (t == 0) {
            align = Qt::AlignLeft | Qt::AlignVCenter;
            textX = x;
        } else if (t == kTicks) {
            align = Qt::AlignRight | Qt::AlignVCenter;
            textX = x - 68.0;
        } else {
            align = Qt::AlignCenter;
        }
        p.drawText(QRectF(textX, 0.0, 68.0, kHeaderHeight), align, tickText);
    }

    // Span rows
    const int spanCount = int(trace_.spans.size());
    for (int i = 0; i < spanCount; ++i) {
        const quesail::TraceSpan &sp = trace_.spans.at(i);
        const qreal y = kHeaderHeight + i * kRowHeight;
        if (y > height())
            break;

        const QRectF rowRect(1.0, y, qMax<qreal>(0.0, width() - 2.0), kRowHeight);
        if (i == selectedIndex_) {
            p.setPen(Qt::NoPen);
            p.setBrush(selectedBg);
            p.drawRect(rowRect);
            p.setBrush(accentCol);
            p.drawRect(QRectF(1.0, y, 3.0, kRowHeight));
        } else if (i == hoveredIndex_) {
            p.setPen(Qt::NoPen);
            p.setBrush(hoverBg);
            p.drawRect(rowRect);
        }

        // Row bottom hairline
        p.setPen(QPen(gridCol, 0.75));
        p.drawLine(QPointF(1.0, y + kRowHeight), QPointF(width() - 1.0, y + kRowHeight));

        // Indentation guide bars
        const int clampedDepth = qMin(sp.depth, 10);
        const qreal indent = qreal(clampedDepth * kDepthIndentPx);
        for (int d = 0; d < clampedDepth; ++d) {
            const qreal guideX = 10.0 + d * kDepthIndentPx + 3.0;
            p.setPen(QPen(borderCol, 1.0));
            p.drawLine(QPointF(guideX, y + 2.0), QPointF(guideX, y + kRowHeight - 2.0));
        }

        // Error indicator dot or service swatch
        const QColor barColor = colorForSpan(sp);
        const qreal dotX = 10.0 + indent;
        const qreal dotY = y + (kRowHeight - 6.0) / 2.0;
        p.setPen(Qt::NoPen);
        p.setBrush(sp.isError ? dangerCol : barColor);
        p.drawEllipse(QRectF(dotX, dotY, 6.0, 6.0));

        // Label text (service: operation)
        const qreal labelX = dotX + 10.0;
        const qreal maxLabelW = qMax<qreal>(24.0, labelColW - labelX - 8.0);
        const QString fullLabel = sp.serviceName.isEmpty()
            ? sp.operationName
            : (sp.serviceName + QStringLiteral(": ") + sp.operationName);
        p.setFont(rowFont);
        p.setPen(sp.isError ? dangerCol : textPrimary);
        const QString elided = rowFm.elidedText(fullLabel, Qt::ElideRight, maxLabelW);
        p.drawText(QRectF(labelX, y, maxLabelW, kRowHeight),
                   Qt::AlignLeft | Qt::AlignVCenter,
                   elided);

        // Span timing bar
        const qreal startFrac = qBound<qreal>(0.0, qreal(sp.startTimeUs - traceStart) / qreal(traceDur), 1.0);
        const qreal durFrac = qBound<qreal>(0.0, qreal(qMax<qint64>(0, sp.durationUs)) / qreal(traceDur), 1.0 - startFrac);
        const qreal barX = timelineLeft + startFrac * timelineWidth;
        const qreal barW = qMax<qreal>(3.0, qMin<qreal>(timelineRight - barX, durFrac * timelineWidth));
        const qreal barH = 14.0;
        const qreal barY = y + (kRowHeight - barH) / 2.0;

        p.setPen(Qt::NoPen);
        p.setBrush(barColor);
        p.drawRoundedRect(QRectF(barX, barY, barW, barH), 3.0, 3.0);

        if (i == selectedIndex_) {
            p.setPen(QPen(textPrimary, 1.0));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(barX, barY, barW, barH), 3.0, 3.0);
        }

        // Duration label beside the bar
        const QString durText = formatDurationUs(sp.durationUs);
        p.setFont(smallFont);
        const QFontMetricsF durFm(smallFont);
        const qreal durW = durFm.horizontalAdvance(durText) + 6.0;
        p.setPen(textSecondary);
        if (barX + barW + 4.0 + durW <= timelineRight) {
            p.drawText(QRectF(barX + barW + 4.0, y, durW, kRowHeight),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       durText);
        } else if (barX - 4.0 - durW >= timelineLeft) {
            p.drawText(QRectF(barX - 4.0 - durW, y, durW, kRowHeight),
                       Qt::AlignRight | Qt::AlignVCenter,
                       durText);
        }
    }
}

TracingWorkbenchPane::TracingWorkbenchPane(const quesail::ConnectionProfile &profile,
                                           QWidget *parent)
    : QWidget(parent),
      profile_(profile),
      cancel_(quesail::cancellation()) {
    setupUi();
    applyThemeStyles();
    bindThemeRefresh(this, [this]() { applyThemeStyles(); });
}

TracingWorkbenchPane::~TracingWorkbenchPane() {
    if (cancel_)
        cancel_->store(true, std::memory_order_relaxed);
}

QString TracingWorkbenchPane::engineDisplayName() const {
    if (profile_.driver == quesail::DatabaseKind::GrafanaTempo)
        return QStringLiteral("Grafana Tempo");
    return QStringLiteral("Jaeger");
}

void TracingWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top control bar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(engineDisplayName(), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    auto *serviceLabel = new QLabel(quesail::trText(QStringLiteral("服务：")), this);
    topBar->addWidget(serviceLabel);

    serviceSelect_ = new Select(this);
    serviceSelect_->setMinimumWidth(140);
    serviceSelect_->addItem(quesail::trText(QStringLiteral("全部服务")), QString());
    topBar->addWidget(serviceSelect_);

    auto *opLabel = new QLabel(quesail::trText(QStringLiteral("操作：")), this);
    topBar->addWidget(opLabel);

    operationSelect_ = new Select(this);
    operationSelect_->setMinimumWidth(140);
    operationSelect_->addItem(quesail::trText(QStringLiteral("全部操作")), QString());
    topBar->addWidget(operationSelect_);

    auto *lookbackLabel = new QLabel(quesail::trText(QStringLiteral("时间范围：")), this);
    topBar->addWidget(lookbackLabel);

    lookbackSelect_ = new Select(this);
    lookbackSelect_->addItem(quesail::trText(QStringLiteral("15 分钟")), 900);
    lookbackSelect_->addItem(quesail::trText(QStringLiteral("1 小时")), 3600);
    lookbackSelect_->addItem(quesail::trText(QStringLiteral("6 小时")), 21600);
    lookbackSelect_->addItem(quesail::trText(QStringLiteral("24 小时")), 86400);
    lookbackSelect_->addItem(quesail::trText(QStringLiteral("7 天")), 604800);
    lookbackSelect_->setCurrentIndex(1); // 1 小时
    lookbackSelect_->setMinimumWidth(92);
    topBar->addWidget(lookbackSelect_);

    auto *minDurLabel = new QLabel(quesail::trText(QStringLiteral("最小耗时：")), this);
    topBar->addWidget(minDurLabel);

    minDurationSpin_ = new NumberInput(this);
    minDurationSpin_->setRange(0, 600000);
    minDurationSpin_->setSingleStep(50);
    minDurationSpin_->setSuffix(QStringLiteral(" ms"));
    minDurationSpin_->setMinimumWidth(88);
    topBar->addWidget(minDurationSpin_);

    errorsOnlyCheck_ = new CheckBox(quesail::trText(QStringLiteral("仅错误")), this);
    topBar->addWidget(errorsOnlyCheck_);

    refreshServicesBtn_ = new Button(quesail::trText(QStringLiteral("刷新服务")),
                                     QStringLiteral("tracingRefreshServicesBtn"),
                                     QuickActionIcon::Refresh,
                                     this);
    topBar->addWidget(refreshServicesBtn_);

    searchBtn_ = new Button(quesail::trText(QStringLiteral("搜索链路")),
                            QStringLiteral("tracingSearchBtn"),
                            QuickActionIcon::Run,
                            this);
    searchBtn_->setProperty("primary", true);
    topBar->addWidget(searchBtn_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    // Main horizontal splitter
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    // Left: Trace list table
    traceTable_ = new QTableWidget(0, 5, mainSplitter_);
    traceTable_->setProperty("i18nSkip", true);
    traceTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("开始时间")),
        quesail::trText(QStringLiteral("服务 / 操作")),
        quesail::trText(QStringLiteral("耗时")),
        quesail::trText(QStringLiteral("Span")),
        quesail::trText(QStringLiteral("错误")),
    });
    traceTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    traceTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    traceTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    traceTable_->setAlternatingRowColors(true);
    traceTable_->verticalHeader()->setVisible(false);
    traceTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    traceTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    traceTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    traceTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    traceTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    traceTable_->setMinimumWidth(280);
    mainSplitter_->addWidget(traceTable_);

    // Right vertical splitter: Waterfall + Span details
    rightSplitter_ = new QSplitter(Qt::Vertical, mainSplitter_);
    rightSplitter_->setChildrenCollapsible(false);

    waterfallScroll_ = new QScrollArea(rightSplitter_);
    waterfallScroll_->setWidgetResizable(true);
    waterfallScroll_->setFrameShape(QFrame::NoFrame);
    waterfall_ = new SpanWaterfallWidget(waterfallScroll_);
    waterfallScroll_->setWidget(waterfall_);
    rightSplitter_->addWidget(waterfallScroll_);

    detailTabs_ = new QTabWidget(rightSplitter_);

    tagsTable_ = new QTableWidget(0, 3, detailTabs_);
    tagsTable_->setProperty("i18nSkip", true);
    tagsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("来源")),
        quesail::trText(QStringLiteral("键")),
        quesail::trText(QStringLiteral("值")),
    });
    tagsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tagsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tagsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    tagsTable_->setAlternatingRowColors(true);
    tagsTable_->verticalHeader()->setVisible(false);
    tagsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tagsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    tagsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    tagsTable_->setColumnWidth(1, 200);
    detailTabs_->addTab(tagsTable_, quesail::trText(QStringLiteral("标签与属性")));

    logsTable_ = new QTableWidget(0, 3, detailTabs_);
    logsTable_->setProperty("i18nSkip", true);
    logsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("相对时间")),
        quesail::trText(QStringLiteral("事件")),
        quesail::trText(QStringLiteral("字段")),
    });
    logsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    logsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    logsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    logsTable_->setAlternatingRowColors(true);
    logsTable_->verticalHeader()->setVisible(false);
    logsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    logsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    logsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    logsTable_->setColumnWidth(1, 160);
    detailTabs_->addTab(logsTable_, quesail::trText(QStringLiteral("日志事件")));

    rawJsonView_ = new QPlainTextEdit(detailTabs_);
    rawJsonView_->setProperty("i18nSkip", true);
    rawJsonView_->setReadOnly(true);
    rawJsonView_->setFont(makeMonospaceFont(font()));
    rawJsonView_->setPlaceholderText(quesail::trText(QStringLiteral("选择一个 Span 以查看原始 JSON")));
    detailTabs_->addTab(rawJsonView_, quesail::trText(QStringLiteral("原始 JSON")));

    rightSplitter_->addWidget(detailTabs_);
    rightSplitter_->setSizes(QList<int>{320, 220});

    mainSplitter_->addWidget(rightSplitter_);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setSizes(QList<int>{340, 680});

    root->addWidget(mainSplitter_, 1);

    // Signals
    connect(refreshServicesBtn_, &QToolButton::clicked, this, [this]() { refreshServices(); });
    connect(searchBtn_, &QToolButton::clicked, this, [this]() { runSearch(); });
    connect(serviceSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                if (serviceSelect_)
                    refreshOperations(serviceSelect_->currentData().toString());
            });
    connect(traceTable_, &QTableWidget::itemSelectionChanged, this,
            [this]() { onTraceSelectionChanged(); });
    connect(waterfall_, &SpanWaterfallWidget::spanSelected, this,
            [this](int idx) { populateSpanDetails(idx); });
}

void TracingWorkbenchPane::applyThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (waterfall_)
        waterfall_->update();
    if (!traces_.isEmpty())
        populateTraceTable();
}

void TracingWorkbenchPane::setStatus(const QString &message, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(message);
    setStatusLabelTone(statusLabel_, tone);
}

void TracingWorkbenchPane::updateBusyButtons() {
    if (refreshServicesBtn_)
        refreshServicesBtn_->setEnabled(!servicesLoading_);
    if (searchBtn_)
        searchBtn_->setEnabled(!searchRunning_);
}

void TracingWorkbenchPane::refreshServices() {
    if (servicesLoading_)
        return;
    servicesLoading_ = true;
    const quint64 gen = ++servicesGen_;
    updateBusyButtons();
    setStatus(quesail::trText(QStringLiteral("正在加载服务列表")), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    const quesail::Cancellation cancelCopy = cancel_;
    QPointer<TracingWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("tracing-workbench", [self, profileCopy, cancelCopy, gen]() {
        QString err;
        const QStringList services = quesail::fetchTracingServices(profileCopy, &err, cancelCopy);
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, services, err, gen]() {
                if (!self || gen != self->servicesGen_)
                    return;
                self->servicesLoading_ = false;
                self->updateBusyButtons();
                if (!err.isEmpty()) {
                    self->setStatus(quesail::trText(QStringLiteral("服务加载失败：%1")).arg(err),
                                    QStringLiteral("error"));
                    return;
                }
                if (self->serviceSelect_) {
                    const QString prev = self->serviceSelect_->currentData().toString();
                    self->serviceSelect_->blockSignals(true);
                    self->serviceSelect_->clear();
                    self->serviceSelect_->addItem(quesail::trText(QStringLiteral("全部服务")), QString());
                    int restoreIdx = 0;
                    for (int i = 0; i < int(services.size()); ++i) {
                        self->serviceSelect_->addItem(services.at(i), services.at(i));
                        if (!prev.isEmpty() && services.at(i) == prev)
                            restoreIdx = i + 1;
                    }
                    self->serviceSelect_->setCurrentIndex(restoreIdx);
                    self->serviceSelect_->blockSignals(false);
                    if (restoreIdx > 0)
                        self->refreshOperations(services.at(restoreIdx - 1));
                }
                self->setStatus(quesail::trText(QStringLiteral("已加载 %1 个服务")).arg(int(services.size())),
                                QStringLiteral("success"));
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void TracingWorkbenchPane::refreshOperations(const QString &service) {
    if (!operationSelect_)
        return;
    const quint64 gen = ++opsGen_;
    if (service.trimmed().isEmpty()) {
        operationsLoading_ = false;
        operationSelect_->clear();
        operationSelect_->addItem(quesail::trText(QStringLiteral("全部操作")), QString());
        return;
    }

    operationsLoading_ = true;
    const quesail::ConnectionProfile profileCopy = profile_;
    const quesail::Cancellation cancelCopy = cancel_;
    QPointer<TracingWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("tracing-workbench", [self, profileCopy, service, cancelCopy, gen]() {
        QString err;
        const QStringList ops =
            quesail::fetchTracingOperations(profileCopy, service, &err, cancelCopy);
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, ops, err, gen]() {
                if (!self || gen != self->opsGen_)
                    return;
                self->operationsLoading_ = false;
                if (!self->operationSelect_)
                    return;
                self->operationSelect_->clear();
                self->operationSelect_->addItem(quesail::trText(QStringLiteral("全部操作")), QString());
                if (err.isEmpty()) {
                    for (int i = 0; i < int(ops.size()); ++i) {
                        self->operationSelect_->addItem(ops.at(i), ops.at(i));
                    }
                }
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void TracingWorkbenchPane::runSearch() {
    if (searchRunning_)
        return;
    searchRunning_ = true;
    const quint64 gen = ++searchGen_;
    updateBusyButtons();
    setStatus(quesail::trText(QStringLiteral("正在搜索链路")), QStringLiteral("muted"));

    quesail::TraceSearchFilter filter;
    if (serviceSelect_)
        filter.service = serviceSelect_->currentData().toString();
    if (operationSelect_)
        filter.operation = operationSelect_->currentData().toString();
    if (lookbackSelect_)
        filter.lookbackSec = lookbackSelect_->currentData().toInt();
    if (minDurationSpin_)
        filter.minDurationMs = minDurationSpin_->value();
    if (errorsOnlyCheck_)
        filter.errorsOnly = errorsOnlyCheck_->isChecked();
    filter.limit = 50;

    const quesail::ConnectionProfile profileCopy = profile_;
    const quesail::Cancellation cancelCopy = cancel_;
    QPointer<TracingWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("tracing-workbench", [self, profileCopy, filter, cancelCopy, gen]() {
        const quesail::TraceSearchResult result =
            quesail::searchTraces(profileCopy, filter, cancelCopy);
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, result, gen]() {
                if (!self || gen != self->searchGen_)
                    return;
                self->searchRunning_ = false;
                self->updateBusyButtons();
                self->applySearchResult(result);
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void TracingWorkbenchPane::applySearchResult(const quesail::TraceSearchResult &result) {
    if (!result.ok) {
        setStatus(quesail::trText(QStringLiteral("搜索失败：%1")).arg(result.error),
                  QStringLiteral("error"));
        return;
    }

    traces_ = result.traces;
    populateTraceTable();
    hasActiveTrace_ = false;
    activeTrace_ = quesail::TraceRecord{};
    if (waterfall_)
        waterfall_->clear();
    clearSpanDetails();

    if (!traces_.isEmpty() && traceTable_) {
        traceTable_->selectRow(0);
    }

    const QString msg = result.truncated
        ? quesail::trText(QStringLiteral("返回 %1 条链路（已截断），耗时 %2 ms"))
              .arg(int(traces_.size()))
              .arg(result.elapsedMs)
        : quesail::trText(QStringLiteral("返回 %1 条链路，耗时 %2 ms"))
              .arg(int(traces_.size()))
              .arg(result.elapsedMs);
    setStatus(msg, result.truncated ? QStringLiteral("warning") : QStringLiteral("success"));
}

void TracingWorkbenchPane::populateTraceTable() {
    if (!traceTable_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    const QColor dangerFg(c.danger);
    const QColor mutedFg(c.textMuted);

    const int prevRow = traceTable_->currentRow();
    traceTable_->blockSignals(true);
    traceTable_->setUpdatesEnabled(false);
    traceTable_->setRowCount(int(traces_.size()));

    for (int i = 0; i < int(traces_.size()); ++i) {
        const quesail::TraceRecord &tr = traces_.at(i);
        const QString title = tr.rootService.isEmpty()
            ? tr.rootOperation
            : (tr.rootService + QStringLiteral(" / ") + tr.rootOperation);

        auto *timeItem = new QTableWidgetItem(formatStartTimeUs(tr.startTimeUs));
        auto *titleItem = new QTableWidgetItem(title.isEmpty() ? tr.traceId : title);
        auto *durItem = new QTableWidgetItem(formatDurationUs(tr.durationUs));
        auto *spanItem = new QTableWidgetItem(tr.spanCount > 0 ? QString::number(tr.spanCount) : QStringLiteral("-"));
        auto *errItem = new QTableWidgetItem(tr.errorCount > 0 ? QString::number(tr.errorCount) : QStringLiteral("0"));

        timeItem->setData(Qt::UserRole, i);
        titleItem->setToolTip(tr.traceId);
        durItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        spanItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        errItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        if (tr.errorCount > 0) {
            errItem->setForeground(dangerFg);
        } else {
            errItem->setForeground(mutedFg);
        }

        traceTable_->setItem(i, 0, timeItem);
        traceTable_->setItem(i, 1, titleItem);
        traceTable_->setItem(i, 2, durItem);
        traceTable_->setItem(i, 3, spanItem);
        traceTable_->setItem(i, 4, errItem);
    }

    traceTable_->setUpdatesEnabled(true);
    if (prevRow >= 0 && prevRow < int(traces_.size()))
        traceTable_->selectRow(prevRow);
    traceTable_->blockSignals(false);
}

void TracingWorkbenchPane::onTraceSelectionChanged() {
    if (!traceTable_)
        return;
    const int row = traceTable_->currentRow();
    if (row < 0 || row >= int(traces_.size()))
        return;
    const quesail::TraceRecord &rec = traces_.at(row);
    if (!rec.spans.isEmpty()) {
        displayTrace(rec);
    } else if (!rec.traceId.isEmpty()) {
        loadTraceDetailAsync(rec.traceId);
    }
}

void TracingWorkbenchPane::loadTraceDetailAsync(const QString &traceId) {
    const quint64 gen = ++traceLoadGen_;
    setStatus(quesail::trText(QStringLiteral("正在加载链路详情：%1")).arg(traceId),
              QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    const quesail::Cancellation cancelCopy = cancel_;
    QPointer<TracingWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("tracing-workbench", [self, profileCopy, traceId, cancelCopy, gen]() {
        QString err;
        const std::optional<quesail::TraceRecord> trace =
            quesail::fetchTraceById(profileCopy, traceId, &err, cancelCopy);
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, trace, err, gen]() {
                if (!self || gen != self->traceLoadGen_)
                    return;
                if (!trace.has_value()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("链路详情加载失败：%1"))
                            .arg(err.isEmpty() ? quesail::trText(QStringLiteral("未知错误")) : err),
                        QStringLiteral("error"));
                    return;
                }
                self->displayTrace(*trace);
                self->setStatus(quesail::trText(QStringLiteral("已加载 %1 个 Span"))
                                    .arg(int(trace->spans.size())),
                                QStringLiteral("success"));
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void TracingWorkbenchPane::displayTrace(const quesail::TraceRecord &trace) {
    activeTrace_ = trace;
    hasActiveTrace_ = true;
    if (waterfall_)
        waterfall_->setTrace(trace);
    if (!trace.spans.isEmpty()) {
        populateSpanDetails(0);
    } else {
        clearSpanDetails();
    }
}

void TracingWorkbenchPane::populateSpanDetails(int spanIndex) {
    if (!hasActiveTrace_ || spanIndex < 0 || spanIndex >= int(activeTrace_.spans.size())) {
        clearSpanDetails();
        return;
    }

    const quesail::TraceSpan &sp = activeTrace_.spans.at(spanIndex);

    if (tagsTable_) {
        const int totalRows = int(sp.tags.size()) + int(sp.processTags.size());
        tagsTable_->setUpdatesEnabled(false);
        tagsTable_->setRowCount(totalRows);
        int row = 0;
        const QString spanLabel = quesail::trText(QStringLiteral("Span"));
        for (int i = 0; i < int(sp.tags.size()); ++i, ++row) {
            tagsTable_->setItem(row, 0, new QTableWidgetItem(spanLabel));
            tagsTable_->setItem(row, 1, new QTableWidgetItem(sp.tags.at(i).key));
            tagsTable_->setItem(row, 2, new QTableWidgetItem(sp.tags.at(i).value));
        }
        const QString procLabel = quesail::trText(QStringLiteral("Process"));
        for (int i = 0; i < int(sp.processTags.size()); ++i, ++row) {
            tagsTable_->setItem(row, 0, new QTableWidgetItem(procLabel));
            tagsTable_->setItem(row, 1, new QTableWidgetItem(sp.processTags.at(i).key));
            tagsTable_->setItem(row, 2, new QTableWidgetItem(sp.processTags.at(i).value));
        }
        tagsTable_->setUpdatesEnabled(true);
    }

    if (logsTable_) {
        logsTable_->setUpdatesEnabled(false);
        logsTable_->setRowCount(int(sp.logs.size()));
        for (int i = 0; i < int(sp.logs.size()); ++i) {
            const quesail::TraceLogEvent &ev = sp.logs.at(i);
            const qint64 relUs = ev.timestampUs > 0 ? (ev.timestampUs - activeTrace_.startTimeUs) : 0;
            QStringList fieldPairs;
            fieldPairs.reserve(int(ev.fields.size()));
            for (int f = 0; f < int(ev.fields.size()); ++f) {
                fieldPairs.append(ev.fields.at(f).key + QLatin1Char('=') + ev.fields.at(f).value);
            }
            logsTable_->setItem(i, 0, new QTableWidgetItem(formatDurationUs(relUs)));
            logsTable_->setItem(i, 1, new QTableWidgetItem(ev.name));
            logsTable_->setItem(i, 2, new QTableWidgetItem(fieldPairs.join(QStringLiteral(", "))));
        }
        logsTable_->setUpdatesEnabled(true);
    }

    if (rawJsonView_) {
        rawJsonView_->setPlainText(sp.rawJson);
    }
}

void TracingWorkbenchPane::clearSpanDetails() {
    if (tagsTable_)
        tagsTable_->setRowCount(0);
    if (logsTable_)
        logsTable_->setRowCount(0);
    if (rawJsonView_)
        rawJsonView_->clear();
}

} // namespace quesail::ui
