#include "perf_diagnostics_tabs.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/diagnostic_bundle.hpp"
#include "quesail/i18n.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/session_sentinel.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {
namespace {

void setCellText(QTableWidget *table, int row, int col, const QString &text) {
    if (auto *item = table->item(row, col)) {
        if (item->text() != text)
            item->setText(text);
        return;
    }
    table->setItem(row, col, new QTableWidgetItem(text));
}

void drawSparklineCard(QPainter &painter,
                       const QRectF &rect,
                       const QString &title,
                       const QString &valueText,
                       const QVector<double> &values,
                       double fixedMax,
                       const QColor &lineColor,
                       const QColor &bgColor,
                       const QColor &borderColor,
                       const QColor &titleColor,
                       const QColor &valueColor) {
    painter.save();
    painter.setBrush(bgColor);
    painter.setPen(QPen(borderColor, 1.0));
    painter.drawRoundedRect(rect, 3.0, 3.0);

    const QRectF headerRect(rect.left() + 8, rect.top() + 5, rect.width() - 16, 16);
    painter.setPen(titleColor);
    painter.drawText(headerRect, Qt::AlignLeft | Qt::AlignVCenter, title);
    painter.setPen(valueColor);
    painter.drawText(headerRect, Qt::AlignRight | Qt::AlignVCenter, valueText);

    const QRectF plot = rect.adjusted(8, 25, -8, -7);
    if (values.size() >= 2 && plot.width() > 8 && plot.height() > 8) {
        double maxVal = fixedMax > 0.0 ? fixedMax : 1.0;
        if (fixedMax <= 0.0) {
            for (const double v : values)
                maxVal = qMax(maxVal, v * 1.15);
        }
        QPainterPath path;
        const int n = int(values.size());
        for (int i = 0; i < n; ++i) {
            const double x = plot.left() + (plot.width() * double(i)) / double(qMax(1, n - 1));
            const double ratio = qBound(0.0, values.at(i) / maxVal, 1.0);
            const double y = plot.bottom() - ratio * plot.height();
            if (i == 0)
                path.moveTo(x, y);
            else
                path.lineTo(x, y);
        }
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(lineColor, 1.5));
        painter.drawPath(path);
    }
    painter.restore();
}

} // namespace

PerfTimelineChartWidget::PerfTimelineChartWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("perfTimelineChart"));
    setMinimumHeight(94);
    setMaximumHeight(112);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void PerfTimelineChartWidget::setSamples(const QVector<quesail::ProcessResourceSample> &samples) {
    samples_ = samples;
    update();
}

void PerfTimelineChartWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        update();
}

void PerfTimelineChartWidget::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    const auto &c = quesail::activeThemeSpec().colors;
    const QColor bg(c.bgSurface);
    const QColor border(c.borderSubtle);
    const QColor titleFg(c.textSecondary);
    const QColor valueFg(c.textPrimary);

    QVector<double> cpuVals;
    QVector<double> memVals;
    QVector<double> lagVals;
    QVector<double> fpsVals;
    cpuVals.reserve(int(samples_.size()));
    memVals.reserve(int(samples_.size()));
    lagVals.reserve(int(samples_.size()));
    fpsVals.reserve(int(samples_.size()));

    for (const auto &s : std::as_const(samples_)) {
        cpuVals.push_back(s.processCpuPercent);
        const qint64 memBytes = s.physicalBytes > 0 ? s.physicalBytes : s.residentBytes;
        memVals.push_back(double(memBytes) / (1024.0 * 1024.0));
        lagVals.push_back(double(s.uiLagMs));
        fpsVals.push_back(s.estimatedFps);
    }

    const QString cpuText = cpuVals.isEmpty() ? QStringLiteral("0%")
        : QStringLiteral("%1%").arg(QString::number(cpuVals.last(), 'f', 1));
    const QString memText = memVals.isEmpty() ? QStringLiteral("0 MB")
        : QStringLiteral("%1 MB").arg(QString::number(memVals.last(), 'f', 0));
    const QString lagText = lagVals.isEmpty() ? QStringLiteral("0 ms")
        : QStringLiteral("%1 ms").arg(QString::number(lagVals.last(), 'f', 0));
    const QString fpsText = fpsVals.isEmpty() ? QStringLiteral("60 fps")
        : QStringLiteral("%1 fps").arg(QString::number(fpsVals.last(), 'f', 0));

    const double gap = 8.0;
    const double cardW = qMax(60.0, (double(width()) - gap * 3.0) / 4.0);
    const double cardH = qMax(60.0, double(height()) - 2.0);
    drawSparklineCard(painter, QRectF(0, 1, cardW, cardH),
                      quesail::trText(QStringLiteral("CPU 占用")), cpuText, cpuVals, 100.0,
                      QColor(c.accent), bg, border, titleFg, valueFg);
    drawSparklineCard(painter, QRectF(cardW + gap, 1, cardW, cardH),
                      quesail::trText(QStringLiteral("物理内存")), memText, memVals, 0.0,
                      QColor(c.success), bg, border, titleFg, valueFg);
    drawSparklineCard(painter, QRectF((cardW + gap) * 2, 1, cardW, cardH),
                      quesail::trText(QStringLiteral("UI 滞后")), lagText, lagVals, 0.0,
                      QColor(c.warning), bg, border, titleFg, valueFg);
    drawSparklineCard(painter, QRectF((cardW + gap) * 3, 1, cardW, cardH),
                      quesail::trText(QStringLiteral("估算帧率")), fpsText, fpsVals, 60.0,
                      QColor(c.accentHover), bg, border, titleFg, valueFg);
}

StallsDiagnosticsTab::StallsDiagnosticsTab(const QString &dataDirectory, QWidget *parent)
    : QWidget(parent), dataDirectory_(dataDirectory) {
    setObjectName(QStringLiteral("stallsDiagnosticsTab"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);

    auto *topRow = new QHBoxLayout;
    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("独立看门狗线程实时监测主线程卡顿与调用栈")), this);
    summaryLabel_->setObjectName(QStringLiteral("stallsSummaryLabel"));
    topRow->addWidget(summaryLabel_, 1);

    auto *refreshBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("刷新")),
                                               QStringLiteral("refreshStallsBtn"),
                                               quesail::ui::QuickActionIcon::Refresh, this);
    auto *copyBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("复制堆栈")),
                                            QStringLiteral("copyStallStackBtn"),
                                            quesail::ui::QuickActionIcon::Copy, this);
    auto *exportBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("导出当前事件")),
                                              QStringLiteral("exportStallEventBtn"),
                                              quesail::ui::QuickActionIcon::Export, this);
    auto *clearBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("清空内存记录")),
                                             QStringLiteral("clearStallsBtn"),
                                             quesail::ui::QuickActionIcon::Erase, this);
    topRow->addWidget(refreshBtn);
    topRow->addWidget(copyBtn);
    topRow->addWidget(exportBtn);
    topRow->addWidget(clearBtn);
    layout->addLayout(topRow);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    table_ = new QTableWidget(0, 6, splitter);
    table_->setObjectName(QStringLiteral("hangCapturesTable"));
    table_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("级别")),
        quesail::trText(QStringLiteral("滞后 (ms)")),
        quesail::trText(QStringLiteral("活跃任务")),
        quesail::trText(QStringLiteral("窗口 / 焦点")),
        quesail::trText(QStringLiteral("栈帧数")),
    });
    table_->verticalHeader()->setVisible(false);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    splitter->addWidget(table_);

    detailView_ = new QPlainTextEdit(splitter);
    detailView_->setObjectName(QStringLiteral("hangCaptureDetailView"));
    detailView_->setReadOnly(true);
    splitter->addWidget(detailView_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter, 1);

    connect(table_, &QTableWidget::itemSelectionChanged, this, &StallsDiagnosticsTab::showSelectedDetails);
    connect(refreshBtn, &QToolButton::clicked, this, &StallsDiagnosticsTab::refresh);
    connect(copyBtn, &QToolButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(detailView_->toPlainText());
    });
    connect(exportBtn, &QToolButton::clicked, this, &StallsDiagnosticsTab::exportSelectedStall);
    connect(clearBtn, &QToolButton::clicked, this, [this] {
        UiHangWatchdog::instance().clearCaptures();
        refresh();
    });
    refresh();
}

void StallsDiagnosticsTab::setDataDirectory(const QString &dataDirectory) {
    dataDirectory_ = dataDirectory;
}

void StallsDiagnosticsTab::refresh() {
    QVector<HangCaptureEvent> combined = UiHangWatchdog::instance().recentCaptures(40);
    if (!dataDirectory_.isEmpty()) {
        const auto persisted = UiHangWatchdog::loadPersistedCaptures(dataDirectory_, 40);
        for (const auto &ev : persisted) {
            bool duplicate = false;
            for (const auto &existing : std::as_const(combined)) {
                if (!ev.filePath.isEmpty() && existing.filePath == ev.filePath) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate)
                combined.push_back(ev);
        }
    }
    std::sort(combined.begin(), combined.end(), [](const HangCaptureEvent &a, const HangCaptureEvent &b) {
        return a.timestampUtc > b.timestampUtc;
    });
    events_ = combined;
    table_->setRowCount(int(events_.size()));
    int severeCount = 0;
    for (int i = 0; i < int(events_.size()); ++i) {
        const auto &ev = events_.at(i);
        if (ev.severe)
            ++severeCount;
        setCellText(table_, i, 0, ev.timestampUtc.toLocalTime().toString(QStringLiteral("MM-dd HH:mm:ss.zzz")));
        setCellText(table_, i, 1, quesail::trText(ev.severe ? QStringLiteral("重度卡死") : QStringLiteral("轻度卡顿")));
        setCellText(table_, i, 2, QString::number(ev.lagMs));
        setCellText(table_, i, 3, ev.activity.isEmpty() ? QStringLiteral("-") : ev.activity);
        setCellText(table_, i, 4, ev.activeWindow + (ev.focusWidget.isEmpty() ? QString() : QStringLiteral(" / ") + ev.focusWidget));
        setCellText(table_, i, 5, QString::number(int(ev.stackFrames.size())));
    }
    summaryLabel_->setText(quesail::trText(QStringLiteral("已记录 %1 条卡顿事件（重度抓栈 %2 条） · 轻度阈值 %3 ms / 重度阈值 %4 ms"))
                               .arg(int(events_.size()))
                               .arg(severeCount)
                               .arg(UiHangWatchdog::instance().lightStallThresholdMs())
                               .arg(UiHangWatchdog::instance().severeHangThresholdMs()));
    if (!events_.isEmpty() && table_->currentRow() < 0)
        table_->selectRow(0);
    else
        showSelectedDetails();
}

void StallsDiagnosticsTab::showSelectedDetails() {
    const int row = table_->currentRow();
    if (row < 0 || row >= int(events_.size())) {
        detailView_->setPlainText(quesail::trText(QStringLiteral("暂无卡顿事件。当主线程响应超过阈值时会自动记录调用栈与操作面包屑。")));
        return;
    }
    const auto &ev = events_.at(row);
    QStringList lines;
    lines << quesail::trText(QStringLiteral("时间：%1  滞后：%2 ms  级别：%3"))
                 .arg(ev.timestampUtc.toString(Qt::ISODateWithMs))
                 .arg(ev.lagMs)
                 .arg(quesail::trText(ev.severe ? QStringLiteral("重度卡死") : QStringLiteral("轻度卡顿")));
    lines << quesail::trText(QStringLiteral("活跃任务：%1  窗口：%2  焦点：%3"))
                 .arg(ev.activity.isEmpty() ? QStringLiteral("-") : ev.activity,
                      ev.activeWindow.isEmpty() ? QStringLiteral("-") : ev.activeWindow,
                      ev.focusWidget.isEmpty() ? QStringLiteral("-") : ev.focusWidget);
    lines << quesail::trText(QStringLiteral("瞬时内存：物理 %1 MB / RSS %2 MB / IOSurface %3 MB"))
                 .arg(double(ev.physicalBytes) / (1024.0 * 1024.0), 0, 'f', 1)
                 .arg(double(ev.residentBytes) / (1024.0 * 1024.0), 0, 'f', 1)
                 .arg(double(ev.iosurfaceBytes) / (1024.0 * 1024.0), 0, 'f', 1);
    if (!ev.stackFrames.isEmpty()) {
        lines << QString();
        lines << quesail::trText(QStringLiteral("主线程调用栈（%1 帧）：")).arg(int(ev.stackFrames.size()));
        for (int i = 0; i < int(ev.stackFrames.size()); ++i)
            lines << QStringLiteral("  #%1  %2").arg(i, 2).arg(ev.stackFrames.at(i));
    }
    if (!ev.breadcrumbs.isEmpty()) {
        lines << QString();
        lines << quesail::trText(QStringLiteral("事发前操作面包屑："));
        for (const auto &b : ev.breadcrumbs) {
            lines << QStringLiteral("  %1 [%2] %3/%4 %5")
                         .arg(b.timestampUtc, b.thread, b.category, b.action, b.detail);
        }
    }
    detailView_->setPlainText(lines.join(QLatin1Char('\n')));
}

void StallsDiagnosticsTab::exportSelectedStall() {
    const int row = table_->currentRow();
    if (row < 0 || row >= int(events_.size()))
        return;
    const QString defaultName = QStringLiteral("quesail-stall-%1ms.json").arg(events_.at(row).lagMs);
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出卡顿事件 JSON")),
        QDir(quesail::ui::defaultOpenDirectory(this)).filePath(defaultName),
        quesail::trText(QStringLiteral("JSON 文件 (*.json)")));
    if (path.isEmpty())
        return;
    const QByteArray bytes = UiHangWatchdog::formatCaptureJson(events_.at(row)).toUtf8();
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size())
        file.commit();
}

OperationTimingTab::OperationTimingTab(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("operationTimingTab"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);

    auto *ctrl = new QHBoxLayout;
    enabledCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("记录性能耗时日志")), this);
    enabledCheck_->setObjectName(QStringLiteral("perfLogEnabledCheck"));
    enabledCheck_->setChecked(quesail::operationLoggingEnabled());
    ctrl->addWidget(enabledCheck_);

    ctrl->addWidget(new QLabel(quesail::trText(QStringLiteral("阈值 (ms):")), this));
    thresholdSpin_ = new QSpinBox(this);
    thresholdSpin_->setObjectName(QStringLiteral("perfLogThresholdSpin"));
    thresholdSpin_->setRange(16, 2000);
    thresholdSpin_->setValue(int(quesail::operationLogThresholdMs()));
    ctrl->addWidget(thresholdSpin_);

    filterEdit_ = new quesail::ui::TextInput(this);
    filterEdit_->setObjectName(QStringLiteral("perfLogFilterEdit"));
    filterEdit_->setPlaceholderText(quesail::trText(QStringLiteral("筛选操作名或上下文")));
    ctrl->addWidget(filterEdit_, 1);

    auto *refreshBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("刷新")),
                                               QStringLiteral("refreshOpTimingBtn"),
                                               quesail::ui::QuickActionIcon::Refresh, this);
    auto *clearBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("清空")),
                                             QStringLiteral("clearOpTimingBtn"),
                                             quesail::ui::QuickActionIcon::Erase, this);
    ctrl->addWidget(refreshBtn);
    ctrl->addWidget(clearBtn);
    layout->addLayout(ctrl);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    aggregateTable_ = new QTableWidget(0, 5, splitter);
    aggregateTable_->setObjectName(QStringLiteral("opTimingAggregateTable"));
    aggregateTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("操作")),
        quesail::trText(QStringLiteral("次数")),
        quesail::trText(QStringLiteral("P50 (ms)")),
        quesail::trText(QStringLiteral("P95 (ms)")),
        quesail::trText(QStringLiteral("最大 (ms)")),
    });
    aggregateTable_->verticalHeader()->setVisible(false);
    aggregateTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    aggregateTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    aggregateTable_->setAlternatingRowColors(true);
    aggregateTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    splitter->addWidget(aggregateTable_);

    entriesTable_ = new QTableWidget(0, 5, splitter);
    entriesTable_->setObjectName(QStringLiteral("opTimingEntriesTable"));
    entriesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("线程")),
        quesail::trText(QStringLiteral("操作")),
        quesail::trText(QStringLiteral("耗时 (ms)")),
        quesail::trText(QStringLiteral("上下文")),
    });
    entriesTable_->verticalHeader()->setVisible(false);
    entriesTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    entriesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    entriesTable_->setAlternatingRowColors(true);
    entriesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    entriesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    entriesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    entriesTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    entriesTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    splitter->addWidget(entriesTable_);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    layout->addWidget(splitter, 1);

    const auto applyConfig = [this] {
        quesail::setOperationLoggingEnabled(enabledCheck_->isChecked());
        quesail::setOperationLogThresholdMs(thresholdSpin_->value());
        if (onConfigChanged_)
            onConfigChanged_(enabledCheck_->isChecked(), qint64(thresholdSpin_->value()));
    };
    connect(enabledCheck_, &QCheckBox::toggled, this, applyConfig);
    connect(thresholdSpin_, qOverload<int>(&QSpinBox::valueChanged), this, applyConfig);
    connect(filterEdit_, &QLineEdit::textChanged, this, &OperationTimingTab::refresh);
    connect(refreshBtn, &QToolButton::clicked, this, &OperationTimingTab::refresh);
    connect(clearBtn, &QToolButton::clicked, this, [this] {
        quesail::clearOperationTimings();
        refresh();
    });
    refresh();
}

void OperationTimingTab::setConfigChangedHandler(std::function<void(bool enabled, qint64 thresholdMs)> handler) {
    onConfigChanged_ = std::move(handler);
}

void OperationTimingTab::refresh() {
    const QString needle = filterEdit_->text().trimmed().toLower();
    const auto aggs = quesail::aggregateOperationTimings();
    int aggRow = 0;
    aggregateTable_->setRowCount(int(aggs.size()));
    for (const auto &a : aggs) {
        if (!needle.isEmpty() && !a.operation.toLower().contains(needle))
            continue;
        setCellText(aggregateTable_, aggRow, 0, a.operation);
        setCellText(aggregateTable_, aggRow, 1, QString::number(a.count));
        setCellText(aggregateTable_, aggRow, 2, QString::number(a.p50Ms));
        setCellText(aggregateTable_, aggRow, 3, QString::number(a.p95Ms));
        setCellText(aggregateTable_, aggRow, 4, QString::number(a.maxMs));
        ++aggRow;
    }
    aggregateTable_->setRowCount(aggRow);

    const auto entries = quesail::recentOperationTimings(256);
    int entryRow = 0;
    entriesTable_->setRowCount(int(entries.size()));
    for (const auto &e : entries) {
        if (!needle.isEmpty() &&
            !e.operation.toLower().contains(needle) &&
            !e.context.toLower().contains(needle)) {
            continue;
        }
        setCellText(entriesTable_, entryRow, 0, e.timestampUtc);
        setCellText(entriesTable_, entryRow, 1, e.thread);
        setCellText(entriesTable_, entryRow, 2, e.operation);
        setCellText(entriesTable_, entryRow, 3, QString::number(e.elapsedMs));
        setCellText(entriesTable_, entryRow, 4, e.context);
        ++entryRow;
    }
    entriesTable_->setRowCount(entryRow);
}

AppLogsAndCrashesTab::AppLogsAndCrashesTab(const QString &dataDirectory, QWidget *parent)
    : QWidget(parent), dataDirectory_(dataDirectory) {
    setObjectName(QStringLiteral("appLogsAndCrashesTab"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);

    auto *ctrl = new QHBoxLayout;
    levelFilter_ = new quesail::ui::Select(this);
    levelFilter_->setObjectName(QStringLiteral("appLogLevelFilter"));
    levelFilter_->addItem(quesail::trText(QStringLiteral("全部级别")), QString());
    levelFilter_->addItem(QStringLiteral("DEBUG"), QStringLiteral("[DEBUG]"));
    levelFilter_->addItem(QStringLiteral("INFO"), QStringLiteral("[INFO]"));
    levelFilter_->addItem(QStringLiteral("WARN"), QStringLiteral("[WARN]"));
    levelFilter_->addItem(QStringLiteral("ERROR"), QStringLiteral("[ERROR]"));
    ctrl->addWidget(levelFilter_);

    searchEdit_ = new quesail::ui::TextInput(this);
    searchEdit_->setObjectName(QStringLiteral("appLogSearchEdit"));
    searchEdit_->setPlaceholderText(quesail::trText(QStringLiteral("搜索日志模块或关键词")));
    ctrl->addWidget(searchEdit_, 1);

    auto *refreshBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("刷新")),
                                               QStringLiteral("refreshAppLogsBtn"),
                                               quesail::ui::QuickActionIcon::Refresh, this);
    auto *copyBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("复制日志")),
                                            QStringLiteral("copyAppLogsBtn"),
                                            quesail::ui::QuickActionIcon::Copy, this);
    auto *clearBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("清空日志")),
                                             QStringLiteral("clearAppLogsBtn"),
                                             quesail::ui::QuickActionIcon::Erase, this);
    ctrl->addWidget(refreshBtn);
    ctrl->addWidget(copyBtn);
    ctrl->addWidget(clearBtn);
    layout->addLayout(ctrl);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    logView_ = new QPlainTextEdit(splitter);
    logView_->setObjectName(QStringLiteral("appLogViewer"));
    logView_->setReadOnly(true);
    splitter->addWidget(logView_);

    auto *crashSplit = new QSplitter(Qt::Horizontal, splitter);
    crashTable_ = new QTableWidget(0, 3, crashSplit);
    crashTable_->setObjectName(QStringLiteral("crashReportsTable"));
    crashTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("崩溃报告")),
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("大小")),
    });
    crashTable_->verticalHeader()->setVisible(false);
    crashTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    crashTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    crashTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    crashTable_->setAlternatingRowColors(true);
    crashTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    crashSplit->addWidget(crashTable_);

    crashView_ = new QPlainTextEdit(crashSplit);
    crashView_->setObjectName(QStringLiteral("crashReportDetailView"));
    crashView_->setReadOnly(true);
    crashSplit->addWidget(crashView_);
    crashSplit->setStretchFactor(0, 2);
    crashSplit->setStretchFactor(1, 3);
    splitter->addWidget(crashSplit);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter, 1);

    connect(levelFilter_, qOverload<int>(&QComboBox::currentIndexChanged), this, &AppLogsAndCrashesTab::refreshLogView);
    connect(searchEdit_, &QLineEdit::textChanged, this, &AppLogsAndCrashesTab::refreshLogView);
    connect(refreshBtn, &QToolButton::clicked, this, &AppLogsAndCrashesTab::refresh);
    connect(copyBtn, &QToolButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(logView_->toPlainText());
    });
    connect(clearBtn, &QToolButton::clicked, this, [this] {
        quesail::clearAppLogFiles();
        refresh();
    });
    connect(crashTable_, &QTableWidget::itemSelectionChanged, this, &AppLogsAndCrashesTab::showSelectedCrash);
    refresh();
}

void AppLogsAndCrashesTab::setDataDirectory(const QString &dataDirectory) {
    dataDirectory_ = dataDirectory;
}

void AppLogsAndCrashesTab::refresh() {
    cachedLogText_ = quesail::readRecentAppLogText(256 * 1024);
    refreshLogView();
    refreshCrashList();
}

void AppLogsAndCrashesTab::refreshLogView() {
    const QString levelTag = levelFilter_->currentData().toString();
    const QString needle = searchEdit_->text().trimmed().toLower();
    if (cachedLogText_.isEmpty()) {
        logView_->setPlainText(quesail::trText(QStringLiteral("当前暂无应用日志")));
        return;
    }
    if (levelTag.isEmpty() && needle.isEmpty()) {
        logView_->setPlainText(cachedLogText_);
        return;
    }
    QStringList filtered;
    const QStringList lines = cachedLogText_.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (!levelTag.isEmpty() && !line.contains(levelTag))
            continue;
        if (!needle.isEmpty() && !line.toLower().contains(needle))
            continue;
        filtered.append(line);
    }
    logView_->setPlainText(filtered.join(QLatin1Char('\n')));
}

void AppLogsAndCrashesTab::refreshCrashList() {
    crashPaths_.clear();
    const QString logsDir = dataDirectory_.isEmpty()
        ? QString()
        : QDir(dataDirectory_).filePath(QStringLiteral("logs"));
    const auto reports = logsDir.isEmpty() ? QVector<quesail::CrashReportEntry>() : quesail::listCrashReports(logsDir, 20);
    crashTable_->setRowCount(int(reports.size()));
    for (int i = 0; i < int(reports.size()); ++i) {
        const auto &r = reports.at(i);
        crashPaths_.append(r.path);
        setCellText(crashTable_, i, 0, r.fileName);
        setCellText(crashTable_, i, 1, r.modifiedUtc.toLocalTime().toString(QStringLiteral("MM-dd HH:mm:ss")));
        setCellText(crashTable_, i, 2, QStringLiteral("%1 B").arg(r.sizeBytes));
    }
    if (!reports.isEmpty() && crashTable_->currentRow() < 0)
        crashTable_->selectRow(0);
    else
        showSelectedCrash();
}

void AppLogsAndCrashesTab::showSelectedCrash() {
    const int row = crashTable_->currentRow();
    if (row < 0 || row >= int(crashPaths_.size())) {
        crashView_->setPlainText(quesail::trText(QStringLiteral("未发现历史崩溃报告。")));
        return;
    }
    const QString path = crashPaths_.at(row);
    if (path.endsWith(QStringLiteral(".dmp"), Qt::CaseInsensitive)) {
        crashView_->setPlainText(quesail::trText(QStringLiteral("Windows Minidump 二进制文件：%1\n可使用 cdb 配合对应版本的 .pdb 进行符号化分析。")).arg(path));
        return;
    }
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        crashView_->setPlainText(quesail::scrubDiagnosticText(QString::fromUtf8(f.read(256 * 1024))));
    } else {
        crashView_->setPlainText(quesail::trText(QStringLiteral("无法读取崩溃报告文件：%1")).arg(path));
    }
}

} // namespace quesail::ui
