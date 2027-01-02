#include "memory_monitor_dialog.hpp"
#include "background_job.hpp"
#include "perf_diagnostics_tabs.hpp"
#include "quesail/diagnostic_bundle.hpp"
#include "quesail/i18n.hpp"
#include "quesail/version.hpp"
#include "unclean_exit_banner.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/operation_timing.hpp"
#include "theme_style.hpp"
#include "ui_perf_monitor.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QTimer>

namespace {
void setTableCellText(QTableWidget *table, int row, int col, const QString &text) {
    if (auto *existing = table->item(row, col)) {
        if (existing->text() != text)
            existing->setText(text);
        return;
    }
    table->setItem(row, col, new QTableWidgetItem(text));
}
} // namespace
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

namespace {

QString formatBytes(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("无限制");
    const QLocale locale;
    return locale.formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

QString formatUptime(qint64 ms) {
    if (ms < 0)
        return QStringLiteral("-");
    const qint64 secs = ms / 1000;
    const qint64 mins = secs / 60;
    const qint64 hours = mins / 60;
    if (hours > 0)
        return quesail::trText(QStringLiteral("%1 小时 %2 分")).arg(hours).arg(mins % 60);
    if (mins > 0)
        return quesail::trText(QStringLiteral("%1 分 %2 秒")).arg(mins).arg(secs % 60);
    return quesail::trText(QStringLiteral("%1 秒")).arg(secs);
}

QColor frameColor(const QString &name, bool matched) {
    if (matched)
        return QColor(217, 70, 239);
    const quint32 hash = qHash(name);
    const int r = 205 + int(hash % 45);
    const int g = 100 + int((hash >> 8) % 115);
    const int b = 60 + int((hash >> 16) % 50);
    return QColor(r, g, b);
}

} // namespace

class FlameGraphWidget final : public QWidget {
public:
    explicit FlameGraphWidget(QWidget *parent = nullptr) : QWidget(parent) {
        setObjectName("flameGraphWidget");
        setMouseTracking(true);
        setMinimumHeight(260);
    }

    void setStacks(const QVector<quesail::FoldedStackSample> &stacks) {
        root_ = std::make_shared<Node>();
        root_->name = QStringLiteral("all");
        root_->depth = 0;
        for (const auto &entry : stacks) {
            if (entry.samples <= 0 || entry.stack.isEmpty())
                continue;
            root_->value += entry.samples;
            Node *cur = root_.get();
            const auto parts = entry.stack.split(QLatin1Char(';'));
            for (int i = 0; i < parts.size(); ++i) {
                const auto &part = parts.at(i);
                Node *child = nullptr;
                for (const auto &existing : cur->children) {
                    if (existing->name == part) {
                        child = existing.get();
                        break;
                    }
                }
                if (!child) {
                    auto created = std::make_shared<Node>();
                    created->name = part;
                    created->depth = i + 1;
                    child = created.get();
                    cur->children.push_back(std::move(created));
                }
                child->value += entry.samples;
                cur = child;
            }
        }
        focus_ = root_.get();
        update();
    }

    void resetZoom() {
        focus_ = root_.get();
        update();
    }

    void setFilter(const QString &filter) {
        filter_ = filter.trimmed().toLower();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.fillRect(rect(), palette().base());
        rects_.clear();

        if (!root_ || root_->value <= 0) {
            painter.setPen(palette().placeholderText().color());
            painter.drawText(rect(), Qt::AlignCenter, quesail::trText(QStringLiteral("点击“开始采样”采集调用栈并生成火焰图")));
            return;
        }
        if (!focus_)
            focus_ = root_.get();

        const int rowHeight = 22;
        const int availWidth = qMax(100, width() - 16);
        const qint64 baseValue = qMax<qint64>(1, focus_->value);

        std::function<void(Node *, double, double)> drawNode =
            [&](Node *node, double x, double w) {
                if (w < 1.0)
                    return;
                const int level = node->depth - focus_->depth;
                const int y = height() - 10 - (level + 1) * rowHeight;
                if (y + rowHeight >= 4 && y < height()) {
                    const QRectF box(x, y, qMax(1.0, w), rowHeight - 1);
                    const bool matched = !filter_.isEmpty() && node->name.toLower().contains(filter_);
                    painter.fillRect(box, frameColor(node->name, matched));
                    painter.setPen(QColor(255, 255, 255, 190));
                    painter.drawRect(box);
                    if (w > 34.0) {
                        painter.setPen(QColor(20, 24, 31));
                        const QString elided = fontMetrics().elidedText(node->name, Qt::ElideRight, int(w) - 8);
                        painter.drawText(box.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, elided);
                    }
                    rects_.push_back({box, node});
                }
                QVector<Node *> sorted;
                sorted.reserve(node->children.size());
                for (const auto &c : node->children)
                    sorted.push_back(c.get());
                std::sort(sorted.begin(), sorted.end(), [](const Node *a, const Node *b) {
                    return a->name < b->name;
                });
                double cx = x;
                for (Node *child : sorted) {
                    const double cw = (double(child->value) / double(baseValue)) * availWidth;
                    drawNode(child, cx, cw);
                    cx += cw;
                }
            };
        drawNode(focus_, 8.0, double(availWidth));
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPointF localPos = event->position();
#else
            const QPointF localPos = event->localPos();
#endif
            for (auto it = rects_.crbegin(); it != rects_.crend(); ++it) {
                if (it->rect.contains(localPos)) {
                    focus_ = it->node;
                    update();
                    return;
                }
            }
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPointF localPos = event->position();
        const QPoint globalPos = event->globalPosition().toPoint();
#else
        const QPointF localPos = event->localPos();
        const QPoint globalPos = event->globalPos();
#endif
        for (auto it = rects_.crbegin(); it != rects_.crend(); ++it) {
            if (it->rect.contains(localPos)) {
                const double pct = root_ && root_->value > 0
                    ? (100.0 * double(it->node->value) / double(root_->value))
                    : 0.0;
                QToolTip::showText(globalPos,
                    quesail::trText(QStringLiteral("%1\n采样: %2 (%3%)"))
                        .arg(it->node->name)
                        .arg(it->node->value)
                        .arg(QString::number(pct, 'f', 2)),
                    this);
                return;
            }
        }
        QToolTip::hideText();
        QWidget::mouseMoveEvent(event);
    }

private:
    struct Node {
        QString name;
        qint64 value = 0;
        int depth = 0;
        QVector<std::shared_ptr<Node>> children;
    };
    struct HitRect {
        QRectF rect;
        Node *node = nullptr;
    };
    std::shared_ptr<Node> root_;
    Node *focus_ = nullptr;
    QString filter_;
    QVector<HitRect> rects_;
};

MemoryMonitorDialog::MemoryMonitorDialog(SnapshotCollector collectWorkspace,
                                         CleanupAction clearInactiveResults,
                                         CleanupAction clearMetadataCache,
                                         QWidget *parent,
                                         CleanupAction refreshCurrentMetadata)
    : QDialog(parent),
      collectWorkspace_(std::move(collectWorkspace)),
      clearInactiveResults_(std::move(clearInactiveResults)),
      clearMetadataCache_(std::move(clearMetadataCache)),
      refreshCurrentMetadata_(std::move(refreshCurrentMetadata)) {
    setObjectName("memoryMonitorDialog");
    setWindowTitle(quesail::trText(QStringLiteral("性能与诊断中心")));
    resize(980, 700);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(8);
    statusBarBadgeCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("状态栏显示性能指标")), this);
    statusBarBadgeCheck_->setObjectName(QStringLiteral("statusBarPerfBadgeCheck"));
    headerRow->addWidget(statusBarBadgeCheck_);
    headerRow->addStretch();
    copyIssueSummaryButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 Issue 摘要")),
                                                      QStringLiteral("copyIssueSummaryButton"),
                                                      quesail::ui::QuickActionIcon::Copy, this);
    exportBundleButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("导出诊断包")),
                                                  QStringLiteral("exportDiagnosticBundleButton"),
                                                  quesail::ui::QuickActionIcon::Export, this);
    headerRow->addWidget(copyIssueSummaryButton_);
    headerRow->addWidget(exportBundleButton_);
    root->addLayout(headerRow);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName("memoryMonitorTabs");
    root->addWidget(tabs_, 1);

    // Tab 1: Memory overview
    auto *overviewPage = new QWidget(tabs_);
    auto *overviewLayout = new QVBoxLayout(overviewPage);
    overviewLayout->setContentsMargins(10, 10, 10, 10);
    overviewLayout->setSpacing(10);

    timelineChart_ = new quesail::ui::PerfTimelineChartWidget(overviewPage);
    overviewLayout->addWidget(timelineChart_);

    auto *cardsRow = new QHBoxLayout;
    cardsRow->setSpacing(10);
    auto *processBox = new QGroupBox("Quesail 主进程", overviewPage);
    auto *processBoxLayout = new QVBoxLayout(processBox);
    processSummary_ = new QLabel(processBox);
    processSummary_->setObjectName("quesailProcessMemoryLabel");
    processSummary_->setTextFormat(Qt::PlainText);
    processSummary_->setWordWrap(true);
    processSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    processBoxLayout->addWidget(processSummary_);
    cardsRow->addWidget(processBox, 1);

    auto *jreBox = new QGroupBox("JRE / JDBC 桥接进程", overviewPage);
    auto *jreBoxLayout = new QVBoxLayout(jreBox);
    jreSummary_ = new QLabel(jreBox);
    jreSummary_->setObjectName("jreProcessMemoryLabel");
    jreSummary_->setTextFormat(Qt::PlainText);
    jreSummary_->setWordWrap(true);
    jreSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    jreBoxLayout->addWidget(jreSummary_);
    cardsRow->addWidget(jreBox, 1);
    overviewLayout->addLayout(cardsRow);

    breakdownTable_ = new QTableWidget(0, 4, overviewPage);
    breakdownTable_->setObjectName("memoryBreakdownTable");
    breakdownTable_->setHorizontalHeaderLabels({"组件 / 模块", "说明", "对象 / 行数", "估算占用"});
    breakdownTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    breakdownTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    breakdownTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    breakdownTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
    breakdownTable_->setColumnWidth(0, 200);
    breakdownTable_->setColumnWidth(2, 110);
    breakdownTable_->setColumnWidth(3, 120);
    breakdownTable_->verticalHeader()->setVisible(false);
    breakdownTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    breakdownTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    breakdownTable_->setAlternatingRowColors(true);
    overviewLayout->addWidget(breakdownTable_, 1);

    auto *actionRow = new QHBoxLayout;
    refreshButton_ = new quesail::ui::Button("刷新", "refreshMemoryMonitorButton");
    autoRefreshCheck_ = new quesail::ui::CheckBox("自动刷新");
    autoRefreshCheck_->setObjectName("autoRefreshMemoryCheck");
    releaseResultsButton_ = new quesail::ui::Button("释放非活动查询结果", "releaseQueryResultsButton");
    clearMetadataButton_ = new quesail::ui::Button("清理元数据缓存", "clearMetadataCacheButton");
    triggerGcButton_ = new quesail::ui::Button("触发 JRE GC", "triggerJdbcGcButton");
    releaseHeapButton_ = new quesail::ui::Button("释放闲置堆内存", "releaseHeapMemoryButton");
    actionRow->addWidget(refreshButton_);
    actionRow->addWidget(autoRefreshCheck_);
    actionRow->addStretch();
    actionRow->addWidget(releaseResultsButton_);
    actionRow->addWidget(clearMetadataButton_);
    actionRow->addWidget(triggerGcButton_);
    actionRow->addWidget(releaseHeapButton_);
    overviewLayout->addLayout(actionRow);

    statusLabel_ = new QLabel(overviewPage);
    statusLabel_->setObjectName("memoryMonitorStatusLabel");
    statusLabel_->setTextFormat(Qt::PlainText);
    overviewLayout->addWidget(statusLabel_);
    tabs_->addTab(overviewPage, "内存总览");

    // Tab 2: Flame graph profiling
    auto *flamePage = new QWidget(tabs_);
    auto *flameLayout = new QVBoxLayout(flamePage);
    flameLayout->setContentsMargins(10, 10, 10, 10);
    flameLayout->setSpacing(8);

    auto *flameControls = new QHBoxLayout;
    flameControls->addWidget(new QLabel("采样目标:", flamePage));
    profileTarget_ = new quesail::ui::Select(flamePage);
    profileTarget_->setObjectName("flameProfileTarget");
    flameControls->addWidget(profileTarget_);

    flameControls->addWidget(new QLabel("采样时长:", flamePage));
    profileDuration_ = new quesail::ui::Select(flamePage);
    profileDuration_->setObjectName("flameProfileDuration");
    profileDuration_->addItem("3 秒", 3);
    profileDuration_->addItem("5 秒", 5);
    profileDuration_->addItem("10 秒", 10);
    profileDuration_->setCurrentIndex(1);
    flameControls->addWidget(profileDuration_);

    startProfileButton_ = new quesail::ui::Button("开始采样", "startFlameProfileButton");
    resetZoomButton_ = new quesail::ui::Button("重置缩放", "resetFlameZoomButton");
    flameSearch_ = new quesail::ui::TextInput(flamePage);
    flameSearch_->setPlaceholderText(QStringLiteral("过滤函数或模块名称"));
    flameSearch_->setObjectName("flameSearchInput");
    exportHtmlButton_ = new quesail::ui::Button("导出火焰图 HTML", "exportFlameHtmlButton");
    exportFoldedButton_ = new quesail::ui::Button("导出折叠栈", "exportFoldedStacksButton");
    exportHtmlButton_->setEnabled(false);
    exportFoldedButton_->setEnabled(false);

    flameControls->addWidget(startProfileButton_);
    flameControls->addWidget(resetZoomButton_);
    flameControls->addWidget(flameSearch_, 1);
    flameControls->addWidget(exportHtmlButton_);
    flameControls->addWidget(exportFoldedButton_);
    flameLayout->addLayout(flameControls);

    auto *flameSplitter = new QSplitter(Qt::Vertical, flamePage);
    flameGraph_ = new FlameGraphWidget(flameSplitter);
    flameSplitter->addWidget(flameGraph_);

    hotFramesTable_ = new QTableWidget(0, 4, flameSplitter);
    hotFramesTable_->setObjectName("flameHotFramesTable");
    hotFramesTable_->setHorizontalHeaderLabels({"热点函数 / 栈帧", "自身采样", "总采样", "占比"});
    hotFramesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    hotFramesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    hotFramesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hotFramesTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    hotFramesTable_->verticalHeader()->setVisible(false);
    hotFramesTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    hotFramesTable_->setAlternatingRowColors(true);
    flameSplitter->addWidget(hotFramesTable_);
    flameSplitter->setStretchFactor(0, 3);
    flameSplitter->setStretchFactor(1, 2);
    flameLayout->addWidget(flameSplitter, 1);

    profileStatus_ = new QLabel("提示：点击火焰图矩形可放大对应调用子树，悬停查看采样数和百分比。", flamePage);
    profileStatus_->setObjectName("flameProfileStatus");
    profileStatus_->setTextFormat(Qt::PlainText);
    flameLayout->addWidget(profileStatus_);
    tabs_->addTab(flamePage, "火焰图采样");

    // Tab 3: Developer & leak diagnostics
    auto *devPage = new QWidget(tabs_);
    auto *devLayout = new QVBoxLayout(devPage);
    devLayout->setContentsMargins(10, 10, 10, 10);
    devLayout->setSpacing(8);
    diagnosticsGuide_ = new QPlainTextEdit(devPage);
    diagnosticsGuide_->setObjectName("diagnosticsGuideText");
    diagnosticsGuide_->setReadOnly(true);
    devLayout->addWidget(diagnosticsGuide_, 1);

    auto *devActions = new QHBoxLayout;
    copyCommandsButton_ = new quesail::ui::Button("复制排查命令", "copyDiagnosticsCommandsButton");
    devActions->addStretch();
    devActions->addWidget(copyCommandsButton_);
    devLayout->addLayout(devActions);
    tabs_->addTab(devPage, "开发与泄漏排查");

    // Tab 4: UI Smoothness & Stall Watchdog
    auto *smoothPage = new QWidget(tabs_);
    smoothPage->setObjectName(QStringLiteral("uiSmoothnessPage"));
    auto *smoothLayout = new QVBoxLayout(smoothPage);
    smoothLayout->setContentsMargins(10, 10, 10, 10);
    smoothLayout->setSpacing(8);

    smoothnessSummary_ = new QLabel(smoothPage);
    smoothnessSummary_->setObjectName(QStringLiteral("uiSmoothnessSummaryLabel"));
    smoothnessSummary_->setTextFormat(Qt::PlainText);
    smoothnessSummary_->setWordWrap(true);
    smoothnessSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    smoothLayout->addWidget(smoothnessSummary_);

    auto *smoothActions = new QHBoxLayout;
    smoothActions->setSpacing(8);
    auto *refreshSmoothBtn = new quesail::ui::Button(
        quesail::trText(QStringLiteral("刷新流畅度")), QStringLiteral("refreshSmoothnessButton"), smoothPage);
    auto *resetSmoothBtn = new quesail::ui::Button(
        quesail::trText(QStringLiteral("重置统计")), QStringLiteral("resetSmoothnessButton"), smoothPage);
    auto *copySmoothBtn = new quesail::ui::Button(
        quesail::trText(QStringLiteral("复制流畅度报告")), QStringLiteral("copySmoothnessReportButton"), smoothPage);
    exportTraceButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("导出 Perfetto 追踪")), QStringLiteral("exportPerfettoTraceButton"), smoothPage);
    slowEventTraceCheck_ = new QCheckBox(quesail::trText(QStringLiteral("慢事件归因追踪")), smoothPage);
    slowEventTraceCheck_->setObjectName(QStringLiteral("slowEventTraceCheck"));
    slowEventTraceCheck_->setChecked(quesail::ui::UiPerfMonitor::instance().isSlowEventTracingEnabled());
    smoothActions->addWidget(refreshSmoothBtn);
    smoothActions->addWidget(resetSmoothBtn);
    smoothActions->addWidget(copySmoothBtn);
    smoothActions->addWidget(exportTraceButton_);
    smoothActions->addWidget(slowEventTraceCheck_);
    smoothActions->addStretch();
    smoothLayout->addLayout(smoothActions);

    stallTable_ = new QTableWidget(0, 4, smoothPage);
    stallTable_->setObjectName(QStringLiteral("uiStallEventsTable"));
    stallTable_->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("阻塞时长 (ms)")),
        quesail::trText(QStringLiteral("活动窗口")),
        quesail::trText(QStringLiteral("焦点控件")),
    });
    stallTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    stallTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    stallTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    stallTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    stallTable_->setColumnWidth(0, 105);
    stallTable_->setColumnWidth(1, 115);
    stallTable_->setColumnWidth(2, 190);
    stallTable_->verticalHeader()->setVisible(false);
    stallTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    stallTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    stallTable_->setAlternatingRowColors(true);
    smoothLayout->addWidget(stallTable_, 1);

    auto *slowEventsLabel = new QLabel(quesail::trText(QStringLiteral("慢事件归因记录")), smoothPage);
    smoothLayout->addWidget(slowEventsLabel);
    slowEventsTable_ = new QTableWidget(0, 4, smoothPage);
    slowEventsTable_->setObjectName(QStringLiteral("uiSlowEventsTable"));
    slowEventsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("耗时 (ms)")),
        quesail::trText(QStringLiteral("事件类型")),
        quesail::trText(QStringLiteral("目标控件")),
    });
    slowEventsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    slowEventsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    slowEventsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    slowEventsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    slowEventsTable_->setColumnWidth(0, 105);
    slowEventsTable_->setColumnWidth(1, 95);
    slowEventsTable_->setColumnWidth(2, 160);
    slowEventsTable_->verticalHeader()->setVisible(false);
    slowEventsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    slowEventsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    slowEventsTable_->setAlternatingRowColors(true);
    slowEventsTable_->setMaximumHeight(140);
    smoothLayout->addWidget(slowEventsTable_);

    auto *startupLabel = new QLabel(quesail::trText(QStringLiteral("冷启动阶段耗时")), smoothPage);
    smoothLayout->addWidget(startupLabel);
    startupTimingView_ = new QPlainTextEdit(smoothPage);
    startupTimingView_->setObjectName(QStringLiteral("startupTimingReportView"));
    startupTimingView_->setReadOnly(true);
    startupTimingView_->setMaximumHeight(120);
    smoothLayout->addWidget(startupTimingView_);

    connect(refreshSmoothBtn, &QToolButton::clicked, this, &MemoryMonitorDialog::refreshSmoothness);
    connect(resetSmoothBtn, &QToolButton::clicked, this, [this] {
        quesail::ui::UiPerfMonitor::instance().reset();
        refreshSmoothness();
    });
    connect(copySmoothBtn, &QToolButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(quesail::ui::UiPerfMonitor::instance().formatSummaryReport());
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制界面流畅度报告到剪贴板")));
    });
    connect(slowEventTraceCheck_, &QCheckBox::toggled, this, [this](bool enabled) {
        quesail::ui::UiPerfMonitor::instance().setSlowEventTracingEnabled(enabled);
        refreshSmoothness();
    });
    connect(exportTraceButton_, &QToolButton::clicked, this, [this] {
        const QString defaultPath =
            quesail::ui::defaultSaveFilePath(this, QStringLiteral("quesail-perfetto-trace.json"));
        const QString path = QFileDialog::getSaveFileName(
            this, quesail::trText(QStringLiteral("导出 Perfetto 追踪")),
            defaultPath, QStringLiteral("Chrome Trace JSON (*.json)"));
        if (path.isEmpty())
            return;
        const QByteArray payload = quesail::ui::UiPerfMonitor::instance().exportPerfettoTraceJson();
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(payload) != payload.size() || !file.commit()) {
            if (statusLabel_)
                quesail::ui::setStatusLabelText(
                    statusLabel_, quesail::trText(QStringLiteral("导出追踪文件失败")),
                    quesail::ui::StatusTone::Error);
            return;
        }
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已导出 Perfetto 追踪文件：%1")).arg(path));
    });
    tabs_->addTab(smoothPage, quesail::trText(QStringLiteral("界面流畅度")));

    // Tab 5: Metadata cache scopes & redacted trace log
    auto *metaPage = new QWidget(tabs_);
    auto *metaLayout = new QVBoxLayout(metaPage);
    metaLayout->setContentsMargins(10, 10, 10, 10);
    metaLayout->setSpacing(8);

    auto *metaHeader = new QHBoxLayout;
    metadataSummary_ = new QLabel(metaPage);
    metadataSummary_->setObjectName(QStringLiteral("metadataCacheSummaryLabel"));
    metadataSummary_->setTextFormat(Qt::PlainText);
    metadataSummary_->setWordWrap(true);
    metaHeader->addWidget(metadataSummary_, 1);
    refreshCurrentMetadataButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("刷新当前页签元数据")), QStringLiteral("refreshCurrentMetadataCacheButton"));
    refreshCurrentMetadataButton_->setEnabled(bool(refreshCurrentMetadata_));
    copyMetadataTraceButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("复制诊断日志")), QStringLiteral("copyMetadataTraceButton"));
    metaHeader->addWidget(refreshCurrentMetadataButton_);
    metaHeader->addWidget(copyMetadataTraceButton_);
    metaLayout->addLayout(metaHeader);

    metadataScopesTable_ = new QTableWidget(0, 6, metaPage);
    metadataScopesTable_->setObjectName(QStringLiteral("metadataScopesTable"));
    metadataScopesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("连接")),
        quesail::trText(QStringLiteral("数据库类型")),
        quesail::trText(QStringLiteral("库 / Schema")),
        quesail::trText(QStringLiteral("对象 / 列")),
        quesail::trText(QStringLiteral("状态 / 剩余有效期")),
        quesail::trText(QStringLiteral("估算占用"))});
    metadataScopesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    metadataScopesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    metadataScopesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    metadataScopesTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
    metadataScopesTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Interactive);
    metadataScopesTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Interactive);
    metadataScopesTable_->setColumnWidth(0, 150);
    metadataScopesTable_->setColumnWidth(1, 110);
    metadataScopesTable_->setColumnWidth(3, 100);
    metadataScopesTable_->setColumnWidth(4, 140);
    metadataScopesTable_->setColumnWidth(5, 95);
    metadataScopesTable_->verticalHeader()->setVisible(false);
    metadataScopesTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    metadataScopesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    metadataScopesTable_->setAlternatingRowColors(true);
    metaLayout->addWidget(metadataScopesTable_, 1);

    auto *traceLabel = new QLabel(quesail::trText(QStringLiteral("最近元数据事件日志")), metaPage);
    metaLayout->addWidget(traceLabel);
    metadataTraceView_ = new QPlainTextEdit(metaPage);
    metadataTraceView_->setObjectName(QStringLiteral("metadataTraceView"));
    metadataTraceView_->setReadOnly(true);
    metadataTraceView_->setMaximumHeight(140);
    metaLayout->addWidget(metadataTraceView_);

    connect(refreshCurrentMetadataButton_, &QToolButton::clicked, this, [this] {
        if (refreshCurrentMetadata_)
            statusLabel_->setText(refreshCurrentMetadata_());
        refreshOverview();
    });
    connect(copyMetadataTraceButton_, &QToolButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(metadataTraceView_->toPlainText());
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制元数据诊断日志到剪贴板")));
    });
    tabs_->addTab(metaPage, quesail::trText(QStringLiteral("元数据缓存")));

    stallsTab_ = new quesail::ui::StallsDiagnosticsTab(dataDirectory_, tabs_);
    tabs_->addTab(stallsTab_, quesail::trText(QStringLiteral("卡顿现场")));
    opTimingTab_ = new quesail::ui::OperationTimingTab(tabs_);
    tabs_->addTab(opTimingTab_, quesail::trText(QStringLiteral("操作耗时")));
    logsCrashesTab_ = new quesail::ui::AppLogsAndCrashesTab(dataDirectory_, tabs_);
    tabs_->addTab(logsCrashesTab_, quesail::trText(QStringLiteral("日志与崩溃")));

    connect(statusBarBadgeCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (onStatusBarBadgeToggled_)
            onStatusBarBadgeToggled_(checked);
    });
    connect(copyIssueSummaryButton_, &QToolButton::clicked, this, [this] {
        quesail::DiagnosticBundleRequest req;
        req.dataDirectory = dataDirectory_;
        req.appVersion = quesail::versionString();
        req.uiSmoothnessReport = quesail::ui::UiPerfMonitor::instance().formatSummaryReport();
        req.startupReport = quesail::ui::UiPerfMonitor::instance().snapshot().startupReport;
        if (auto *cb = QApplication::clipboard())
            cb->setText(quesail::buildIssueMarkdownSummary(req));
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制 Issue 诊断摘要到剪贴板")));
    });
    connect(exportBundleButton_, &QToolButton::clicked, this, [this] {
        if (quesail::ui::exportDiagnosticBundleWithDialog(this, dataDirectory_, quesail::versionString()))
            statusLabel_->setText(quesail::trText(QStringLiteral("已导出脱敏诊断包")));
    });

    auto *footer = new QHBoxLayout;
    footer->addStretch();
    auto *closeButton = new quesail::ui::Button("关闭", "closeMemoryMonitorButton");
    footer->addWidget(closeButton);
    root->addLayout(footer);

    autoRefreshTimer_ = new QTimer(this);
    autoRefreshTimer_->setInterval(2000);
    connect(autoRefreshTimer_, &QTimer::timeout, this, &MemoryMonitorDialog::refreshOverview);
    connect(autoRefreshCheck_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (enabled) {
            autoRefreshTimer_->start();
            refreshOverview();
        } else {
            autoRefreshTimer_->stop();
        }
    });

    connect(refreshButton_, &QToolButton::clicked, this, &MemoryMonitorDialog::refreshOverview);
    connect(releaseResultsButton_, &QToolButton::clicked, this, [this] {
        if (clearInactiveResults_)
            statusLabel_->setText(clearInactiveResults_());
        refreshOverview();
    });
    connect(clearMetadataButton_, &QToolButton::clicked, this, [this] {
        if (clearMetadataCache_)
            statusLabel_->setText(clearMetadataCache_());
        refreshOverview();
    });
    connect(triggerGcButton_, &QToolButton::clicked, this, [this] {
        startBackgroundJdbcInspection(true);
    });
    connect(releaseHeapButton_, &QToolButton::clicked, this, [this] {
        quesail::ui::trimMacHiddenWindowResources();
        quesail::releaseUnusedProcessMemory();
        statusLabel_->setText(quesail::trText(QStringLiteral("已请求释放闲置堆内存与隐藏窗口图形缓存")));
        refreshOverview();
    });

    connect(startProfileButton_, &QToolButton::clicked, this, &MemoryMonitorDialog::startCpuProfiling);
    connect(resetZoomButton_, &QToolButton::clicked, flameGraph_, &FlameGraphWidget::resetZoom);
    connect(flameSearch_, &QLineEdit::textChanged, flameGraph_, &FlameGraphWidget::setFilter);
    connect(exportHtmlButton_, &QToolButton::clicked, this, &MemoryMonitorDialog::exportFlameGraphHtml);
    connect(exportFoldedButton_, &QToolButton::clicked, this, &MemoryMonitorDialog::exportFoldedStacks);
    connect(copyCommandsButton_, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(diagnosticsGuide_->toPlainText());
        statusLabel_->setText(QStringLiteral("已复制开发排查命令与指南到剪贴板"));
    });
    connect(closeButton, &QPushButton::clicked, this, &QDialog::close);

    updateTargetChoices({});
    updateDiagnosticsGuide({});
    refreshOverview();
}

MemoryMonitorDialog::~MemoryMonitorDialog() {
    if (autoRefreshTimer_)
        autoRefreshTimer_->stop();
}

void MemoryMonitorDialog::setDataDirectory(const QString &dataDir) {
    dataDirectory_ = dataDir;
    if (stallsTab_)
        stallsTab_->setDataDirectory(dataDir);
    if (logsCrashesTab_)
        logsCrashesTab_->setDataDirectory(dataDir);
}

void MemoryMonitorDialog::setPerfConfigHandlers(std::function<void(bool enabled, qint64 thresholdMs)> onPerfLogConfig,
                                                std::function<void(bool visible)> onStatusBarBadgeToggled,
                                                bool showStatusBarBadge) {
    onPerfLogConfig_ = std::move(onPerfLogConfig);
    onStatusBarBadgeToggled_ = std::move(onStatusBarBadgeToggled);
    if (opTimingTab_)
        opTimingTab_->setConfigChangedHandler(onPerfLogConfig_);
    if (statusBarBadgeCheck_) {
        const QSignalBlocker block(statusBarBadgeCheck_);
        statusBarBadgeCheck_->setChecked(showStatusBarBadge);
    }
}

void MemoryMonitorDialog::refreshOverview() {
    quesail::ProcessMemoryInfo quick = lastProcess_;
    if (quick.pid <= 0)
        quick.pid = QCoreApplication::applicationPid();
    const auto workspace = collectWorkspace_ ? collectWorkspace_() : WorkspaceMemorySnapshot{};
    lastWorkspace_ = workspace;
    if (dataDirectory_.isEmpty() && !workspace.dataDirectory.isEmpty())
        setDataDirectory(workspace.dataDirectory);
    const auto uiSnap = quesail::ui::UiPerfMonitor::instance().snapshot();
    const double fps = uiSnap.p95LagMs > 0
        ? qBound(1.0, 1000.0 / double(qMax<qint64>(16, uiSnap.p95LagMs + 16)), 60.0)
        : 60.0;
    quesail::recordResourceSample(quesail::sampleProcessResource(uiSnap.p95LagMs, fps));
    if (timelineChart_)
        timelineChart_->setSamples(quesail::recentResourceSamples(300));
    applyOverview(quick, workspace, lastBridges_);
    refreshSmoothness();
    if (stallsTab_)
        stallsTab_->refresh();
    if (opTimingTab_)
        opTimingTab_->refresh();
    if (logsCrashesTab_)
        logsCrashesTab_->refresh();
    startBackgroundJdbcInspection(false);
}

void MemoryMonitorDialog::refreshSmoothness() {
    if (!smoothnessSummary_ || !stallTable_ || !startupTimingView_)
        return;
    const auto snap = quesail::ui::UiPerfMonitor::instance().snapshot();
    const QString stateLabel = quesail::trText(snap.active ? QStringLiteral("运行中") : QStringLiteral("已暂停"));
    smoothnessSummary_->setText(
        quesail::trText(QStringLiteral("监控状态：%1 · 告警阈值：%2 ms · 采样次数：%3\n"
                                       "事件循环滞后：P50 %4 ms · P95 %5 ms · 最大 %6 ms\n"
                                       "掉帧 / 卡顿：>16ms %7 次 · >50ms %8 次 · >200ms %9 次"))
            .arg(stateLabel)
            .arg(snap.stallThresholdMs)
            .arg(snap.totalSamples)
            .arg(snap.p50LagMs)
            .arg(snap.p95LagMs)
            .arg(snap.maxLagMs)
            .arg(snap.over16MsCount)
            .arg(snap.over50MsCount)
            .arg(snap.over200MsCount));

    const bool suppress = stallTable_->updatesEnabled();
    if (suppress)
        stallTable_->setUpdatesEnabled(false);
    stallTable_->setRowCount(snap.recentStalls.size());
    for (int i = 0; i < snap.recentStalls.size(); ++i) {
        const auto &ev = snap.recentStalls.at(snap.recentStalls.size() - 1 - i);
        setTableCellText(stallTable_, i, 0, ev.timestamp.toString(QStringLiteral("HH:mm:ss.zzz")));
        setTableCellText(stallTable_, i, 1, QString::number(ev.lagMs));
        setTableCellText(stallTable_, i, 2, ev.activeWindow);
        setTableCellText(stallTable_, i, 3, ev.focusWidget);
    }
    if (suppress)
        stallTable_->setUpdatesEnabled(true);

    if (slowEventTraceCheck_ && slowEventTraceCheck_->isChecked() != snap.slowEventTracingEnabled) {
        const QSignalBlocker blocker(slowEventTraceCheck_);
        slowEventTraceCheck_->setChecked(snap.slowEventTracingEnabled);
    }
    if (slowEventsTable_) {
        const bool suppressSlow = slowEventsTable_->updatesEnabled();
        if (suppressSlow)
            slowEventsTable_->setUpdatesEnabled(false);
        slowEventsTable_->setRowCount(int(snap.recentSlowEvents.size()));
        for (int i = 0; i < int(snap.recentSlowEvents.size()); ++i) {
            const auto &ev = snap.recentSlowEvents.at(int(snap.recentSlowEvents.size()) - 1 - i);
            const QString target = ev.receiverName.isEmpty()
                                       ? ev.receiverClass
                                       : (ev.receiverName + QStringLiteral(" (") + ev.receiverClass + QLatin1Char(')'));
            setTableCellText(slowEventsTable_, i, 0, ev.timestamp.toString(QStringLiteral("HH:mm:ss.zzz")));
            setTableCellText(slowEventsTable_, i, 1, QString::number(static_cast<double>(ev.elapsedUs) / 1000.0, 'f', 2));
            setTableCellText(slowEventsTable_, i, 2, ev.eventTypeName);
            setTableCellText(slowEventsTable_, i, 3, target);
        }
        if (suppressSlow)
            slowEventsTable_->setUpdatesEnabled(true);
    }

    startupTimingView_->setPlainText(
        snap.startupReport.trimmed().isEmpty()
            ? quesail::trText(QStringLiteral("尚无冷启动采样记录"))
            : snap.startupReport.trimmed());
}

void MemoryMonitorDialog::startBackgroundJdbcInspection(bool triggerGc) {
    if (jdbcInspecting_)
        return;
    jdbcInspecting_ = true;
    if (triggerGc)
        statusLabel_->setText(QStringLiteral("正在触发 JRE GC 并刷新内存统计"));

    QPointer<MemoryMonitorDialog> self(this);
    auto *worker = quesail::ui::createGuardedThread("memory-monitor", [self, triggerGc] {
        bool gcOk = false;
        if (triggerGc)
            gcOk = quesail::triggerJdbcBridgeGc();
        auto bridges = quesail::inspectJdbcBridges();
        const auto process = quesail::readProcessMemory();
        quesail::ui::postToGui(self, [self, triggerGc, gcOk, process, bridges = std::move(bridges)] {
            self->jdbcInspecting_ = false;
            self->lastBridges_ = bridges;
            const auto workspace = self->collectWorkspace_ ? self->collectWorkspace_() : self->lastWorkspace_;
            self->lastWorkspace_ = workspace;
            self->applyOverview(process, workspace, bridges);
            if (triggerGc) {
                self->statusLabel_->setText(gcOk
                    ? QStringLiteral("已触发 JRE Full GC 并刷新 JVM 内存占用")
                    : QStringLiteral("当前没有运行中的 JRE / JDBC 桥接进程"));
            }
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void MemoryMonitorDialog::applyOverview(const quesail::ProcessMemoryInfo &process,
                                        const WorkspaceMemorySnapshot &workspace,
                                        const QVector<quesail::JdbcBridgeMemorySnapshot> &bridges) {
    lastProcess_ = process;
    hasOverview_ = true;
    const QString instanceMode = quesail::trText(workspace.primaryInstance ? QStringLiteral("主实例") : QStringLiteral("独立副实例"));
    const QString processTpl = quesail::trText(QStringLiteral("PID: %1 · %2（共 %3 个运行实例）\n"))
        + quesail::trText(QStringLiteral("物理内存占用 (Footprint): %4\n"))
        + quesail::trText(QStringLiteral("常驻内存 (RSS): %5 · 虚拟内存: %6\n"))
        + quesail::trText(QStringLiteral("C++ 堆使用 / 已分配: %7 / %8\n"))
        + quesail::trText(QStringLiteral("工作区: %9 个标签 · %10 个打开连接 · %11 个后台会话 · %12 个任务"));
    QString processText = processTpl
        .arg(process.pid)
        .arg(instanceMode)
        .arg(workspace.runningInstanceCount)
        .arg(process.valid ? formatBytes(process.physicalBytes) : quesail::trText(QStringLiteral("不可用")))
        .arg(process.valid ? formatBytes(process.residentBytes) : quesail::trText(QStringLiteral("不可用")))
        .arg(process.valid && process.virtualBytes > 0 ? formatBytes(process.virtualBytes) : QStringLiteral("-"))
        .arg(process.heapUsedBytes > 0 ? formatBytes(process.heapUsedBytes) : QStringLiteral("-"))
        .arg(process.heapAllocatedBytes > 0 ? formatBytes(process.heapAllocatedBytes) : QStringLiteral("-"))
        .arg(workspace.openTabs)
        .arg(workspace.openConnections)
        .arg(workspace.activeSessions)
        .arg(workspace.activeTasks);
    if (process.heapFragmentationBytes > 0) {
        processText += QLatin1Char('\n') +
            quesail::trText(QStringLiteral("C++ 堆闲置碎片: %1")).arg(formatBytes(process.heapFragmentationBytes));
    }
    if (process.iosurfaceBytes > 0 || process.iosurfaceRegionCount > 0) {
        processText += QLatin1Char('\n') +
            quesail::trText(QStringLiteral("图形帧缓冲 (IOSurface): %1（%2 个区域）"))
                .arg(formatBytes(process.iosurfaceBytes))
                .arg(process.iosurfaceRegionCount);
    }
    processSummary_->setText(processText);

    if (bridges.isEmpty()) {
        const QString jreEmptyTpl = quesail::trText(QStringLiteral("状态: 未启动（未打开 JDBC 连接时按需启动，空闲 60 秒后自动退出）\n"))
            + quesail::trText(QStringLiteral("共享模式: %1"));
        jreSummary_->setText(jreEmptyTpl
            .arg(quesail::trText(quesail::jdbcSharedDirectory().isEmpty() ? QStringLiteral("未启用")
                                                                        : QStringLiteral("已启用（同工作区多实例共享一个 JVM）"))));
    } else {
        QStringList blocks;
        const QString bridgeTpl = quesail::trText(QStringLiteral("PID: %1 · %2 · Java %3 · 运行 %4\n"))
            + quesail::trText(QStringLiteral("OS 物理 / RSS: %5 / %6 · 线程数: %7\n"))
            + quesail::trText(QStringLiteral("JVM Heap 已用 / 已提交 / 上限: %8 / %9 / %10\n"))
            + quesail::trText(QStringLiteral("JVM Non-Heap 已用 / 已提交: %11 / %12\n"))
            + quesail::trText(QStringLiteral("共享客户端: %13 · 活跃 JDBC 会话: %14 · 驱动: %15"));
        for (const auto &b : bridges) {
            blocks << bridgeTpl
                .arg(b.pid)
                .arg(b.label)
                .arg(b.javaVersion.isEmpty() ? QStringLiteral("-") : b.javaVersion)
                .arg(formatUptime(b.uptimeMs))
                .arg(b.osPhysicalBytes > 0 ? formatBytes(b.osPhysicalBytes) : QStringLiteral("-"))
                .arg(b.osResidentBytes > 0 ? formatBytes(b.osResidentBytes) : QStringLiteral("-"))
                .arg(b.threadCount)
                .arg(formatBytes(b.heapUsedBytes))
                .arg(formatBytes(b.heapCommittedBytes))
                .arg(formatBytes(b.heapMaxBytes))
                .arg(formatBytes(b.nonHeapUsedBytes))
                .arg(formatBytes(b.nonHeapCommittedBytes))
                .arg(b.activeClients)
                .arg(b.activeSessions)
                .arg(b.loadedDrivers.isEmpty() ? quesail::trText(QStringLiteral("尚未加载")) : b.loadedDrivers.join(QStringLiteral(", ")));
        }
        jreSummary_->setText(blocks.join(QStringLiteral("\n---\n")));
    }

    QVector<MemoryBreakdownRow> rows = workspace.rows;
    if (process.iosurfaceBytes > 0 || process.iosurfaceRegionCount > 0) {
        rows.push_back({
            quesail::trText(QStringLiteral("macOS 图形帧缓冲 (IOSurface)")),
            quesail::trText(QStringLiteral("Qt / CoreAnimation 窗口与弹窗帧缓冲（非 SQL 数据缓存）")),
            process.iosurfaceBytes,
            process.iosurfaceRegionCount
        });
    }
    if (process.heapFragmentationBytes > 0) {
        rows.push_back({
            quesail::trText(QStringLiteral("C++ 堆闲置页 / 碎片")),
            quesail::trText(QStringLiteral("已向系统申请但当前未使用的 malloc 空闲块，可点击“释放闲置堆内存”回收")),
            process.heapFragmentationBytes,
            0
        });
    }
    for (const auto &b : bridges) {
        for (const auto &pool : b.pools) {
            rows.push_back({
                quesail::trText(QStringLiteral("JRE %1 内存池（PID %2）")).arg(pool.heap ? QStringLiteral("Heap") : QStringLiteral("Non-Heap")).arg(b.pid),
                pool.name + quesail::trText(QStringLiteral("（已提交 %1 / 上限 %2）")).arg(formatBytes(pool.committedBytes), formatBytes(pool.maxBytes)),
                pool.usedBytes,
                0
            });
        }
        for (const auto &gc : b.collectors) {
            rows.push_back({
                QStringLiteral("JRE GC（PID %1）").arg(b.pid),
                quesail::trText(QStringLiteral("%1 · 累计 %2 次 · 耗时 %3 ms")).arg(gc.name).arg(gc.count).arg(gc.timeMs),
                0,
                gc.count
            });
        }
    }
    std::sort(rows.begin(), rows.end(), [](const MemoryBreakdownRow &a, const MemoryBreakdownRow &b) {
        if (a.bytes != b.bytes)
            return a.bytes > b.bytes;
        return a.itemCount > b.itemCount;
    });

    const bool suppressBreakdown = breakdownTable_->updatesEnabled();
    if (suppressBreakdown)
        breakdownTable_->setUpdatesEnabled(false);
    breakdownTable_->setRowCount(rows.size());
    for (int i = 0; i < rows.size(); ++i) {
        const auto &row = rows.at(i);
        setTableCellText(breakdownTable_, i, 0, row.category);
        setTableCellText(breakdownTable_, i, 1, row.detail);
        setTableCellText(breakdownTable_, i, 2, row.itemCount > 0 ? QString::number(row.itemCount) : QStringLiteral("-"));
        setTableCellText(breakdownTable_, i, 3, row.bytes > 0 ? formatBytes(row.bytes) : QStringLiteral("-"));
    }
    if (suppressBreakdown)
        breakdownTable_->setUpdatesEnabled(true);

    if (metadataScopesTable_ && metadataSummary_ && metadataTraceView_) {
        const auto &scopes = workspace.metadataScopes;
        int totalObjs = 0;
        qint64 totalBytes = 0;
        for (const auto &s : scopes) {
            totalObjs += s.objectCount;
            totalBytes += s.estimatedBytes;
        }
        metadataSummary_->setText(
            quesail::trText(QStringLiteral("已缓存 %1 个作用域 · %2 个对象 · 估算占用 %3"))
                .arg(scopes.size())
                .arg(totalObjs)
                .arg(formatBytes(totalBytes)));
        const bool suppressMeta = metadataScopesTable_->updatesEnabled();
        if (suppressMeta)
            metadataScopesTable_->setUpdatesEnabled(false);
        metadataScopesTable_->setRowCount(scopes.size());
        for (int i = 0; i < scopes.size(); ++i) {
            const auto &s = scopes.at(i);
            const QString scopeName = (!s.database.isEmpty() && !s.schema.isEmpty())
                ? (s.database + QLatin1Char('.') + s.schema)
                : (!s.database.isEmpty() ? s.database : (!s.schema.isEmpty() ? s.schema : QStringLiteral("-")));
            const QString ttlText = s.remainingTtlSec > 0
                ? quesail::trText(QStringLiteral("%1（剩余 %2s）")).arg(s.state).arg(s.remainingTtlSec)
                : s.state;
            setTableCellText(metadataScopesTable_, i, 0, s.connection);
            setTableCellText(metadataScopesTable_, i, 1, s.driver);
            setTableCellText(metadataScopesTable_, i, 2, scopeName);
            setTableCellText(metadataScopesTable_, i, 3, QStringLiteral("%1 / %2").arg(s.objectCount).arg(s.columnCount));
            setTableCellText(metadataScopesTable_, i, 4, ttlText);
            setTableCellText(metadataScopesTable_, i, 5, s.estimatedBytes > 0 ? formatBytes(s.estimatedBytes) : QStringLiteral("-"));
        }
        if (suppressMeta)
            metadataScopesTable_->setUpdatesEnabled(true);
        const auto traces = quesail::recentMetadataTraceEvents(64);
        metadataTraceView_->setPlainText(
            traces.isEmpty() ? quesail::trText(QStringLiteral("尚无元数据事件记录")) : traces.join(QLatin1Char('\n')));
    }

    updateTargetChoices(bridges);
    updateDiagnosticsGuide(bridges);
    statusLabel_->setText(quesail::trText(QStringLiteral("最近刷新: %1 · 已统计对象缓存: %2"))
        .arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")),
             formatBytes(workspace.totalTrackedBytes)));
}

void MemoryMonitorDialog::updateTargetChoices(const QVector<quesail::JdbcBridgeMemorySnapshot> &bridges) {
    const qint64 selected = profileTarget_->currentData().toLongLong();
    profileTarget_->clear();
    const qint64 selfPid = QCoreApplication::applicationPid();
    profileTarget_->addItem(quesail::trText(QStringLiteral("Quesail 主进程 (PID %1)")).arg(selfPid), selfPid);
    for (const auto &b : bridges) {
        if (b.pid > 0)
            profileTarget_->addItem(QStringLiteral("%1 (PID %2)").arg(b.label).arg(b.pid), b.pid);
    }
    const int idx = profileTarget_->findData(selected);
    if (idx >= 0)
        profileTarget_->setCurrentIndex(idx);
}

void MemoryMonitorDialog::updateDiagnosticsGuide(const QVector<quesail::JdbcBridgeMemorySnapshot> &bridges) {
    const qint64 selfPid = QCoreApplication::applicationPid();
    const qint64 jrePid = bridges.isEmpty() ? 0 : bridges.first().pid;
    const QString dataDir = lastWorkspace_.dataDirectory.isEmpty() ? QStringLiteral("<data-dir>") : lastWorkspace_.dataDirectory;

    const QString guideHeaderTpl = quesail::trText(QStringLiteral("当前运行信息\n"))
        + QStringLiteral("- Quesail PID: %1\n- JRE / JDBC PID: %2\n")
        + quesail::trText(QStringLiteral("- 共享工作区目录: %3\n"))
        + quesail::trText(QStringLiteral("- 完整跨平台指南: docs/profiling-and-memory-diagnostics.md\n\n"));
    QString text = guideHeaderTpl
        .arg(selfPid)
        .arg(jrePid > 0 ? QString::number(jrePid) : quesail::trText(QStringLiteral("未启动")))
        .arg(dataDir);

#if defined(Q_OS_MACOS)
    const QString macTpl = quesail::trText(QStringLiteral("1. 开发 / 测试环境火焰图采集（macOS sample + SVG/HTML）\n"))
        + QStringLiteral("  ./scripts/profile-flamegraph.sh --pid %1 --seconds 5 --open\n"
                         "  xcrun xctrace record --template 'Time Profiler' --attach %1 --time-limit 10s --output quesail.trace\n\n")
        + quesail::trText(QStringLiteral("2. 运行中进程内存分布与泄漏检查（macOS）\n"))
        + QStringLiteral("  ./scripts/check-memory-leaks.sh --pid %1\n  footprint %1\n  vmmap --summary %1\n  leaks %1\n\n")
        + quesail::trText(QStringLiteral("3. 测试用例内存泄漏扫描（MallocStackLogging + leaks）\n"))
        + QStringLiteral("  ./scripts/check-memory-leaks.sh --test ./build/quesail-tests\n"
                         "  QT_QPA_PLATFORM=offscreen MallocStackLogging=1 leaks --atExit -- ./build/quesail-ui-tests\n\n")
        + quesail::trText(QStringLiteral("4. AddressSanitizer / LeakSanitizer 构建（捕获越界与 C++ 堆泄漏）\n"))
        + QStringLiteral("  ./scripts/check-memory-leaks.sh --asan-build\n");
    text += macTpl.arg(selfPid);
#elif defined(Q_OS_LINUX)
    const QString linuxTpl = quesail::trText(QStringLiteral("1. 开发 / 测试环境火焰图采集（Linux perf + SVG/HTML）\n"))
        + QStringLiteral("  ./scripts/profile-flamegraph.sh --pid %1 --seconds 5 --open\n"
                         "  perf record -F 99 -g -p %1 -- sleep 10 && perf script > quesail.perf\n\n")
        + quesail::trText(QStringLiteral("2. 运行中进程内存分布检查（Linux /proc）\n"))
        + QStringLiteral("  ./scripts/check-memory-leaks.sh --pid %1\n  cat /proc/%1/smaps_rollup\n  pmap -x %1 | tail -n 15\n\n")
        + quesail::trText(QStringLiteral("3. 测试用例内存泄漏扫描（Valgrind / ASan+LSan）\n"))
        + QStringLiteral("  ./scripts/check-memory-leaks.sh --test ./build/quesail-tests\n"
                         "  valgrind --leak-check=full --show-leak-kinds=definite,possible ./build/quesail-tests\n\n")
        + quesail::trText(QStringLiteral("4. AddressSanitizer / LeakSanitizer 构建\n"))
        + QStringLiteral("  ./scripts/check-memory-leaks.sh --asan-build\n"
                         "  ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-asan --output-on-failure\n");
    text += linuxTpl.arg(selfPid);
#elif defined(Q_OS_WIN)
    const QString winTpl = quesail::trText(QStringLiteral("1. Windows 进程诊断与 CPU 追踪脚本\n"))
        + QStringLiteral("  powershell -ExecutionPolicy Bypass -File scripts\\diagnostics-windows.ps1 -ProcessId %1\n"
                         "  powershell -ExecutionPolicy Bypass -File scripts\\diagnostics-windows.ps1 -ProcessId %1 -ProfileSeconds 10\n\n")
        + quesail::trText(QStringLiteral("2. Windows 原生性能与堆分析\n"))
        + QStringLiteral("  wpr -start CPU && timeout /t 10 && wpr -stop quesail.etl\n  ")
        + quesail::trText(QStringLiteral("Visual Studio 调试 -> 性能探查器（CPU 使用率 / 内存使用率快照对比）\n\n"))
        + quesail::trText(QStringLiteral("3. C++ 内存清理与 ASan 构建提示\n"))
        + QStringLiteral("  powershell -ExecutionPolicy Bypass -File scripts\\diagnostics-windows.ps1 -AsanGuide\n");
    text += winTpl.arg(selfPid);
#endif

    if (jrePid > 0) {
        const QString jreGuideTpl = quesail::trText(QStringLiteral("\nJRE / JDBC 进程内存与线程排查\n"))
            + QStringLiteral("  jcmd %1 GC.heap_info\n  jcmd %1 Thread.print\n  jcmd %1 VM.native_memory summary\n");
        text += jreGuideTpl.arg(jrePid);
#if !defined(Q_OS_WIN)
        text += QStringLiteral("  ./scripts/profile-flamegraph.sh --pid %1 --seconds 5 --open\n").arg(jrePid);
#endif
    }
    if (diagnosticsGuide_->toPlainText() != text)
        diagnosticsGuide_->setPlainText(text);
}

void MemoryMonitorDialog::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange) {
        if (hasOverview_) {
            applyOverview(lastProcess_, lastWorkspace_, lastBridges_);
        } else {
            updateTargetChoices(lastBridges_);
            updateDiagnosticsGuide(lastBridges_);
        }
    }
}

void MemoryMonitorDialog::startCpuProfiling() {
    if (profiling_)
        return;
    profiling_ = true;
    const qint64 pid = profileTarget_->currentData().toLongLong();
    const int duration = profileDuration_->currentData().toInt();
    startProfileButton_->setEnabled(false);
    profileStatus_->setText(quesail::trText(QStringLiteral("正在对 PID %1 采样 %2 秒，请稍候")).arg(pid).arg(duration));

    QPointer<MemoryMonitorDialog> self(this);
    auto *worker = quesail::ui::createGuardedThread(
        "memory-monitor",
        [self, pid, duration] {
            auto result = quesail::captureProcessCpuProfile(pid, duration);
            quesail::ui::postToGui(self, [self, result = std::move(result)] {
                self->applyProfileResult(result);
            });
        },
        [self](const QString &err) {
            quesail::StackProfileResult failed;
            failed.error = err;
            quesail::ui::postToGui(self, [self, failed] { self->applyProfileResult(failed); });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void MemoryMonitorDialog::applyProfileResult(const quesail::StackProfileResult &result) {
    profiling_ = false;
    startProfileButton_->setEnabled(true);
    lastProfile_ = result;
    if (!result.error.isEmpty()) {
        profileStatus_->setText(result.error);
        return;
    }
    flameGraph_->setStacks(result.stacks);
    const int count = qMin<int>(200, result.hotFrames.size());
    hotFramesTable_->setRowCount(count);
    const double total = qMax<double>(1.0, double(result.totalSamples));
    for (int i = 0; i < count; ++i) {
        const auto &item = result.hotFrames.at(i);
        hotFramesTable_->setItem(i, 0, new QTableWidgetItem(item.frame));
        hotFramesTable_->setItem(i, 1, new QTableWidgetItem(QString::number(item.selfSamples)));
        hotFramesTable_->setItem(i, 2, new QTableWidgetItem(QString::number(item.totalSamples)));
        hotFramesTable_->setItem(i, 3, new QTableWidgetItem(
            QStringLiteral("%1%").arg(QString::number(100.0 * double(item.totalSamples) / total, 'f', 2))));
    }
    const bool hasStacks = !result.stacks.isEmpty();
    exportHtmlButton_->setEnabled(hasStacks);
    exportFoldedButton_->setEnabled(hasStacks);
    profileStatus_->setText(quesail::trText(QStringLiteral("采样完成：共 %1 个样本，%2 条折叠调用栈"))
        .arg(result.totalSamples)
        .arg(result.stacks.size()));
}

void MemoryMonitorDialog::exportFlameGraphHtml() {
    if (lastProfile_.stacks.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, "导出火焰图 HTML",
        quesail::ui::defaultSaveFilePath(this, QStringLiteral("quesail-flamegraph.html")),
        QStringLiteral("HTML 文件 (*.html)"));
    if (path.isEmpty())
        return;
    const QString html = quesail::buildFlameGraphHtml(lastProfile_.stacks, QStringLiteral("Quesail 火焰图"));
    QSaveFile file(path);
    const auto bytes = html.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        profileStatus_->setText(quesail::trText(QStringLiteral("导出火焰图失败: %1")).arg(file.errorString()));
        return;
    }
    profileStatus_->setText(quesail::trText(QStringLiteral("已导出火焰图 HTML: %1")).arg(path));
}

void MemoryMonitorDialog::exportFoldedStacks() {
    if (lastProfile_.stacks.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, "导出折叠栈",
        quesail::ui::defaultSaveFilePath(this, QStringLiteral("quesail-stacks.folded")),
        QStringLiteral("Folded Stacks (*.folded *.txt)"));
    if (path.isEmpty())
        return;
    const QString folded = quesail::formatFoldedStacks(lastProfile_.stacks);
    QSaveFile file(path);
    const auto bytes = folded.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        profileStatus_->setText(quesail::trText(QStringLiteral("导出折叠栈失败: %1")).arg(file.errorString()));
        return;
    }
    profileStatus_->setText(quesail::trText(QStringLiteral("已导出折叠栈: %1")).arg(path));
}
