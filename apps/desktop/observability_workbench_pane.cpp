// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "observability_workbench_pane.hpp"

#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QDateTime>
#include <QEvent>
#include <QFontMetricsF>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequence>
#include <QLabel>
#include <QMetaObject>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPlainTextEdit>
#include <QPointer>
#include <QShortcut>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextCursor>
#include <QThread>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail::ui {
namespace {

constexpr int kRoleIsMetric = Qt::UserRole + 1;
constexpr int kRoleLabelName = Qt::UserRole + 2;
constexpr int kRoleItemValue = Qt::UserRole + 3;
constexpr int kMaxChartSeries = 6;

QColor seriesColorForIndex(int index) {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    const QColor palette[kMaxChartSeries] = {
        QColor(c.accent),
        QColor(c.success),
        QColor(c.warning),
        QColor(c.danger),
        QColor(ed.functionName),
        QColor(ed.keyword),
    };
    return palette[index % kMaxChartSeries];
}

QColor severityColor(const QString &level) {
    const auto &c = quesail::activeThemeSpec().colors;
    if (level == QLatin1String("ERROR"))
        return QColor(c.danger);
    if (level == QLatin1String("WARN"))
        return QColor(c.warning);
    if (level == QLatin1String("INFO"))
        return QColor(c.accent);
    if (level == QLatin1String("DEBUG"))
        return QColor(c.textMuted);
    return QColor(c.textSecondary);
}

QString formatChartValue(double value) {
    if (!std::isfinite(value))
        return QStringLiteral("-");
    const double absVal = std::fabs(value);
    if (absVal >= 1e9)
        return QString::number(value / 1e9, 'f', 2) + QLatin1Char('G');
    if (absVal >= 1e6)
        return QString::number(value / 1e6, 'f', 2) + QLatin1Char('M');
    if (absVal >= 1e3)
        return QString::number(value / 1e3, 'f', 2) + QLatin1Char('K');
    if (absVal > 0.0 && absVal < 0.01)
        return QString::number(value, 'e', 2);
    return QString::number(value, 'g', 5);
}

QString formatAxisTime(qint64 epochMs, bool includeDate) {
    if (epochMs <= 0)
        return {};
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(epochMs, Qt::LocalTime);
    return dt.toString(includeDate ? QStringLiteral("MM-dd HH:mm") : QStringLiteral("HH:mm:ss"));
}

QString seriesDisplayLabel(const quesail::ObservabilitySeries &s) {
    if (!s.metricName.isEmpty() && s.labelsSummary != QLatin1String("{}"))
        return s.metricName + s.labelsSummary;
    if (!s.metricName.isEmpty())
        return s.metricName;
    if (!s.labelsSummary.isEmpty())
        return s.labelsSummary;
    return QStringLiteral("series");
}

QFont makeMonospaceFont(const QFont &base) {
    QFont mono = adjustedFont(base, 0.0, 10.0);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    return mono;
}

} // namespace

SparklineChartWidget::SparklineChartWidget(QWidget *parent)
    : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setMinimumHeight(180);
    bindThemeRefresh(this, [this]() { update(); });
}

void SparklineChartWidget::setSeries(const QVector<quesail::ObservabilitySeries> &series) {
    series_ = series;
    update();
}

void SparklineChartWidget::clear() {
    series_.clear();
    update();
}

QSize SparklineChartWidget::sizeHint() const {
    return QSize(640, 220);
}

QSize SparklineChartWidget::minimumSizeHint() const {
    return QSize(280, 160);
}

void SparklineChartWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        update();
    }
}

void SparklineChartWidget::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const QColor bg(c.bgSurface);
    const QColor borderCol(c.border);
    const QColor gridCol(c.borderSubtle);
    const QColor textPrimary(c.textPrimary);
    const QColor textSecondary(c.textSecondary);
    const QColor textMuted(c.textMuted);

    const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(borderCol, 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(frameRect, 3.0, 3.0);

    const int count = qMin(int(series_.size()), kMaxChartSeries);
    int totalPoints = 0;
    qint64 minTs = std::numeric_limits<qint64>::max();
    qint64 maxTs = std::numeric_limits<qint64>::min();
    double minVal = std::numeric_limits<double>::infinity();
    double maxVal = -std::numeric_limits<double>::infinity();

    for (int i = 0; i < count; ++i) {
        const auto &pts = series_.at(i).points;
        for (int j = 0; j < int(pts.size()); ++j) {
            const auto &pt = pts.at(j);
            if (!std::isfinite(pt.value))
                continue;
            if (pt.timestampMs < minTs) minTs = pt.timestampMs;
            if (pt.timestampMs > maxTs) maxTs = pt.timestampMs;
            if (pt.value < minVal) minVal = pt.value;
            if (pt.value > maxVal) maxVal = pt.value;
            ++totalPoints;
        }
    }

    if (count == 0 || totalPoints == 0) {
        p.setPen(textMuted);
        p.setFont(adjustedFont(font(), 0.0, 10.0));
        p.drawText(rect(), Qt::AlignCenter, quesail::trText(QStringLiteral("暂无时序数据，请输入 PromQL 并运行查询")));
        return;
    }

    if (maxVal <= minVal) {
        const double pad = std::fabs(minVal) > 1e-6 ? std::fabs(minVal) * 0.1 : 1.0;
        minVal -= pad;
        maxVal += pad;
    } else {
        const double pad = (maxVal - minVal) * 0.08;
        minVal -= pad;
        maxVal += pad;
    }
    if (maxTs <= minTs) {
        minTs -= 60000;
        maxTs += 60000;
    }

    const int legendRows = qMin(count, 3);
    const qreal legendHeight = legendRows * 18.0 + 8.0;
    const qreal leftMargin = 62.0;
    const qreal rightMargin = 16.0;
    const qreal topMargin = 14.0;
    const qreal bottomMargin = 24.0 + legendHeight;
    const QRectF plotRect(leftMargin,
                          topMargin,
                          qMax<qreal>(40.0, width() - leftMargin - rightMargin),
                          qMax<qreal>(40.0, height() - topMargin - bottomMargin));

    // Gridlines and Y-axis ticks
    const QFont axisFont = adjustedFont(font(), -1.5, 9.0);
    p.setFont(axisFont);
    constexpr int kTicks = 4;
    for (int t = 0; t <= kTicks; ++t) {
        const qreal ratio = qreal(t) / qreal(kTicks);
        const qreal y = plotRect.bottom() - ratio * plotRect.height();
        p.setPen(QPen(gridCol, 1.0, t == 0 ? Qt::SolidLine : Qt::DashLine));
        p.drawLine(QPointF(plotRect.left(), y), QPointF(plotRect.right(), y));

        const double tickVal = minVal + (maxVal - minVal) * ratio;
        p.setPen(textMuted);
        p.drawText(QRectF(4.0, y - 9.0, leftMargin - 10.0, 18.0),
                   Qt::AlignRight | Qt::AlignVCenter,
                   formatChartValue(tickVal));
    }

    // X-axis labels
    const bool includeDate = (maxTs - minTs) > (24LL * 3600LL * 1000LL);
    p.setPen(textMuted);
    p.drawText(QRectF(plotRect.left(), plotRect.bottom() + 4.0, 110.0, 16.0),
               Qt::AlignLeft | Qt::AlignVCenter,
               formatAxisTime(minTs, includeDate));
    p.drawText(QRectF(plotRect.center().x() - 55.0, plotRect.bottom() + 4.0, 110.0, 16.0),
               Qt::AlignCenter,
               formatAxisTime((minTs + maxTs) / 2, includeDate));
    p.drawText(QRectF(plotRect.right() - 110.0, plotRect.bottom() + 4.0, 110.0, 16.0),
               Qt::AlignRight | Qt::AlignVCenter,
               formatAxisTime(maxTs, includeDate));

    // Curves
    p.save();
    p.setClipRect(plotRect.adjusted(-2.0, -2.0, 2.0, 2.0));
    const double tsSpan = double(maxTs - minTs);
    const double valSpan = maxVal - minVal;

    for (int i = 0; i < count; ++i) {
        const auto &pts = series_.at(i).points;
        if (pts.isEmpty())
            continue;
        const QColor lineColor = seriesColorForIndex(i);
        QPainterPath path;
        int validPts = 0;
        QPointF lastPt;
        for (int j = 0; j < int(pts.size()); ++j) {
            const auto &pt = pts.at(j);
            if (!std::isfinite(pt.value))
                continue;
            const qreal x = plotRect.left() + (double(pt.timestampMs - minTs) / tsSpan) * plotRect.width();
            const qreal y = plotRect.bottom() - ((pt.value - minVal) / valSpan) * plotRect.height();
            lastPt = QPointF(x, y);
            if (validPts == 0)
                path.moveTo(lastPt);
            else
                path.lineTo(lastPt);
            ++validPts;
        }
        if (validPts == 1) {
            p.setPen(Qt::NoPen);
            p.setBrush(lineColor);
            p.drawEllipse(lastPt, 3.5, 3.5);
        } else if (validPts > 1) {
            p.setPen(QPen(lineColor, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
            if (i == 0) {
                QColor fill = lineColor;
                fill.setAlpha(spec.isDark ? 36 : 24);
                QPainterPath area = path;
                area.lineTo(lastPt.x(), plotRect.bottom());
                area.lineTo(path.elementAt(0).x, plotRect.bottom());
                area.closeSubpath();
                p.setPen(Qt::NoPen);
                p.setBrush(fill);
                p.drawPath(area);
            }
        }
    }
    p.restore();

    // Legend
    const int cols = (count <= 3) ? 1 : 2;
    const qreal legendTop = plotRect.bottom() + 24.0;
    const qreal colWidth = plotRect.width() / qreal(cols);
    const QFont legendFont = adjustedFont(font(), -1.0, 9.0);
    p.setFont(legendFont);
    const QFontMetricsF fm(legendFont);

    for (int i = 0; i < count; ++i) {
        const int row = i / cols;
        const int col = i % cols;
        const qreal x = plotRect.left() + col * colWidth;
        const qreal y = legendTop + row * 18.0;
        if (y + 14.0 > height() - 4.0)
            break;

        const QColor swatch = seriesColorForIndex(i);
        p.setPen(Qt::NoPen);
        p.setBrush(swatch);
        p.drawRoundedRect(QRectF(x, y + 5.0, 10.0, 4.0), 2.0, 2.0);

        const QString valText = formatChartValue(series_.at(i).lastValue);
        const qreal valWidth = fm.horizontalAdvance(valText) + 12.0;
        const qreal nameMaxW = qMax<qreal>(40.0, colWidth - 20.0 - valWidth);
        const QString elided = fm.elidedText(seriesDisplayLabel(series_.at(i)), Qt::ElideMiddle, nameMaxW);

        p.setPen(textSecondary);
        p.drawText(QRectF(x + 15.0, y, nameMaxW, 16.0), Qt::AlignLeft | Qt::AlignVCenter, elided);

        p.setPen(textPrimary);
        p.drawText(QRectF(x + colWidth - valWidth, y, valWidth - 8.0, 16.0),
                   Qt::AlignRight | Qt::AlignVCenter,
                   valText);
    }
}

ObservabilityWorkbenchPane::ObservabilityWorkbenchPane(const quesail::ConnectionProfile &profile,
                                                       QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    applyThemeStyles();
    bindThemeRefresh(this, [this]() { applyThemeStyles(); });
}

ObservabilityWorkbenchPane::~ObservabilityWorkbenchPane() = default;

bool ObservabilityWorkbenchPane::isMetricsEngine() const {
    return profile_.driver == quesail::DatabaseKind::Prometheus;
}

QString ObservabilityWorkbenchPane::engineDisplayName() const {
    static constexpr struct { quesail::DatabaseKind driver; const char *name; } kNames[] = {
        {quesail::DatabaseKind::Prometheus, "Prometheus"},
        {quesail::DatabaseKind::GrafanaLoki, "Grafana Loki"},
        {quesail::DatabaseKind::VictoriaLogs, "VictoriaLogs"},
    };
    for (const auto &entry : kNames) {
        if (entry.driver == profile_.driver)
            return QString::fromLatin1(entry.name);
    }
    return quesail::databaseKindName(profile_.driver);
}

QString ObservabilityWorkbenchPane::queryPlaceholder() const {
    if (profile_.driver == quesail::DatabaseKind::Prometheus)
        return quesail::trText(QStringLiteral("输入 PromQL，例如：up 或 rate(http_requests_total[5m])"));
    if (profile_.driver == quesail::DatabaseKind::GrafanaLoki)
        return quesail::trText(QStringLiteral("输入 LogQL，例如：{job=\"varlogs\"} |= \"error\""));
    if (profile_.driver == quesail::DatabaseKind::VictoriaLogs)
        return quesail::trText(QStringLiteral("输入 LogsQL，例如：_time:1h level:error"));
    return quesail::trText(QStringLiteral("输入查询语句"));
}

void ObservabilityWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top bar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(engineDisplayName(), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    auto *rangeLabel = new QLabel(quesail::trText(QStringLiteral("时间范围：")), this);
    topBar->addWidget(rangeLabel);

    timeRangeSelect_ = new Select(this);
    const auto rangeOpts = quesail::observabilityTimeRangeOptions();
    for (int i = 0; i < int(rangeOpts.size()); ++i) {
        timeRangeSelect_->addItem(quesail::trText(rangeOpts.at(i).label),
                                  int(rangeOpts.at(i).range));
    }
    timeRangeSelect_->setCurrentIndex(2); // Last1h
    timeRangeSelect_->setMinimumWidth(100);
    topBar->addWidget(timeRangeSelect_);

    stepLabel_ = new QLabel(quesail::trText(QStringLiteral("步长：")), this);
    topBar->addWidget(stepLabel_);

    stepSelect_ = new Select(this);
    stepSelect_->addItem(quesail::trText(QStringLiteral("自动")), 0);
    const int steps[] = {15, 30, 60, 300, 900, 3600};
    for (int s : steps) {
        stepSelect_->addItem(quesail::formatObservabilityDurationSec(s), s);
    }
    stepSelect_->setMinimumWidth(84);
    topBar->addWidget(stepSelect_);

    if (!isMetricsEngine()) {
        stepLabel_->setVisible(false);
        stepSelect_->setVisible(false);
    }

    refreshMetaBtn_ = new Button(quesail::trText(QStringLiteral("刷新元数据")),
                                 QStringLiteral("obsRefreshMetaBtn"),
                                 QuickActionIcon::Refresh,
                                 this);
    topBar->addWidget(refreshMetaBtn_);

    runQueryBtn_ = new Button(quesail::trText(QStringLiteral("运行查询")),
                              QStringLiteral("obsRunQueryBtn"),
                              QuickActionIcon::Run,
                              this);
    runQueryBtn_->setProperty("primary", true);
    topBar->addWidget(runQueryBtn_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    // Main horizontal splitter
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    // Left sidebar: Metadata browser
    auto *sidebar = new QWidget(mainSplitter_);
    auto *sidebarLayout = new QVBoxLayout(sidebar);
    sidebarLayout->setContentsMargins(0, 0, 4, 0);
    sidebarLayout->setSpacing(6);

    metadataSearch_ = new TextInput(sidebar);
    metadataSearch_->setPlaceholderText(isMetricsEngine()
                                            ? quesail::trText(QStringLiteral("搜索指标或标签"))
                                            : quesail::trText(QStringLiteral("搜索标签或字段")));
    metadataSearch_->setClearButtonEnabled(true);
    sidebarLayout->addWidget(metadataSearch_);

    metadataTree_ = new QTreeWidget(sidebar);
    metadataTree_->setHeaderHidden(true);
    metadataTree_->setRootIsDecorated(true);
    metadataTree_->setUniformRowHeights(true);
    metadataTree_->setProperty("i18nSkip", true);
    metadataTree_->setToolTip(quesail::trText(QStringLiteral("双击将片段插入查询编辑器")));
    sidebarLayout->addWidget(metadataTree_, 1);

    sidebar->setMinimumWidth(190);
    mainSplitter_->addWidget(sidebar);

    // Right side: Query editor + results
    auto *rightPane = new QWidget(mainSplitter_);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(4, 0, 0, 0);
    rightLayout->setSpacing(8);

    queryEditor_ = new QPlainTextEdit(rightPane);
    queryEditor_->setProperty("i18nSkip", true);
    queryEditor_->setPlaceholderText(queryPlaceholder());
    queryEditor_->setFont(makeMonospaceFont(font()));
    queryEditor_->setFixedHeight(88);
    queryEditor_->setTabChangesFocus(false);
    rightLayout->addWidget(queryEditor_);

    if (isMetricsEngine()) {
        buildMetricsView(rightPane);
    } else {
        buildLogsView(rightPane);
    }

    mainSplitter_->addWidget(rightPane);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setSizes(QList<int>{230, 770});

    root->addWidget(mainSplitter_, 1);

    // Connections
    connect(refreshMetaBtn_, &QToolButton::clicked, this, [this]() { refreshMetadata(); });
    connect(runQueryBtn_, &QToolButton::clicked, this, [this]() { runQuery(); });
    connect(metadataSearch_, &QLineEdit::textChanged, this, [this](const QString &text) {
        filterMetadataTree(text);
    });
    connect(metadataTree_, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item, int) { insertSnippetForItem(item); });

    auto *runShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), queryEditor_);
    connect(runShortcut, &QShortcut::activated, this, [this]() { runQuery(); });
    auto *runShortcutEnter = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Enter), queryEditor_);
    connect(runShortcutEnter, &QShortcut::activated, this, [this]() { runQuery(); });
}

void ObservabilityWorkbenchPane::buildMetricsView(QWidget *container) {
    auto *layout = qobject_cast<QVBoxLayout *>(container->layout());
    auto *vSplit = new QSplitter(Qt::Vertical, container);
    vSplit->setChildrenCollapsible(false);

    sparklineChart_ = new SparklineChartWidget(vSplit);
    vSplit->addWidget(sparklineChart_);

    resultTable_ = new QTableWidget(0, 6, vSplit);
    resultTable_->setProperty("i18nSkip", true);
    resultTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("指标")),
        quesail::trText(QStringLiteral("标签")),
        quesail::trText(QStringLiteral("最新值")),
        quesail::trText(QStringLiteral("最小值")),
        quesail::trText(QStringLiteral("最大值")),
        quesail::trText(QStringLiteral("平均值")),
    });
    resultTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    resultTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    resultTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    resultTable_->setAlternatingRowColors(true);
    resultTable_->verticalHeader()->setVisible(false);
    resultTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    resultTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    for (int col = 2; col <= 5; ++col) {
        resultTable_->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    }
    vSplit->addWidget(resultTable_);
    vSplit->setSizes(QList<int>{240, 240});
    layout->addWidget(vSplit, 1);
}

void ObservabilityWorkbenchPane::buildLogsView(QWidget *container) {
    auto *layout = qobject_cast<QVBoxLayout *>(container->layout());

    auto *filterBar = new QHBoxLayout();
    filterBar->setSpacing(6);
    auto *filterLabel = new QLabel(quesail::trText(QStringLiteral("级别筛选：")), container);
    filterBar->addWidget(filterLabel);

    severityGroup_ = new QButtonGroup(this);
    severityGroup_->setExclusive(true);

    struct SeverityItem {
        QString key;
        QString label;
    };
    const SeverityItem items[] = {
        {QString(),                 quesail::trText(QStringLiteral("全部"))},
        {QStringLiteral("ERROR"),   QStringLiteral("ERROR")},
        {QStringLiteral("WARN"),    QStringLiteral("WARN")},
        {QStringLiteral("INFO"),    QStringLiteral("INFO")},
        {QStringLiteral("DEBUG"),   QStringLiteral("DEBUG")},
    };

    for (int i = 0; i < 5; ++i) {
        auto *btn = new Button(items[i].label,
                               QStringLiteral("obsSeverity_%1").arg(i),
                               container);
        btn->setCheckable(true);
        btn->setChecked(i == 0);
        if (i > 0)
            btn->setProperty("i18nSkip", true);
        severityGroup_->addButton(btn, i);
        filterBar->addWidget(btn);

        const QString key = items[i].key;
        connect(btn, &QToolButton::clicked, this, [this, key]() {
            activeSeverityFilter_ = key;
            populateLogTable();
        });
    }
    filterBar->addStretch(1);

    toggleDetailBtn_ = new Button(quesail::trText(QStringLiteral("原始 JSON 详情")),
                                  QStringLiteral("obsToggleDetailBtn"),
                                  container);
    toggleDetailBtn_->setCheckable(true);
    toggleDetailBtn_->setChecked(false);
    filterBar->addWidget(toggleDetailBtn_);

    layout->addLayout(filterBar);

    auto *vSplit = new QSplitter(Qt::Vertical, container);
    vSplit->setChildrenCollapsible(false);

    resultTable_ = new QTableWidget(0, 4, vSplit);
    resultTable_->setProperty("i18nSkip", true);
    resultTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("级别")),
        quesail::trText(QStringLiteral("流 / 字段")),
        quesail::trText(QStringLiteral("日志内容")),
    });
    resultTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    resultTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    resultTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    resultTable_->setAlternatingRowColors(false);
    resultTable_->verticalHeader()->setVisible(false);
    resultTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    resultTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    resultTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    resultTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    resultTable_->setColumnWidth(2, 220);
    vSplit->addWidget(resultTable_);

    rawDetailView_ = new QPlainTextEdit(vSplit);
    rawDetailView_->setProperty("i18nSkip", true);
    rawDetailView_->setReadOnly(true);
    rawDetailView_->setFont(makeMonospaceFont(font()));
    rawDetailView_->setPlaceholderText(quesail::trText(QStringLiteral("选择一条日志以查看原始 JSON 详情")));
    rawDetailView_->setVisible(false);
    vSplit->addWidget(rawDetailView_);
    vSplit->setSizes(QList<int>{380, 140});

    layout->addWidget(vSplit, 1);

    connect(resultTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        updateLogDetailFromSelection();
    });
    connect(toggleDetailBtn_, &QToolButton::toggled, this, [this](bool checked) {
        if (rawDetailView_)
            rawDetailView_->setVisible(checked);
    });
}

void ObservabilityWorkbenchPane::applyThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;

    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (sparklineChart_)
        sparklineChart_->update();
    if (!isMetricsEngine() && !allLogs_.isEmpty())
        populateLogTable();
}

quesail::ObservabilityTimeRange ObservabilityWorkbenchPane::selectedTimeRange() const {
    if (!timeRangeSelect_)
        return quesail::ObservabilityTimeRange::Last1h;
    return static_cast<quesail::ObservabilityTimeRange>(timeRangeSelect_->currentData().toInt());
}

int ObservabilityWorkbenchPane::selectedStepSec() const {
    if (!stepSelect_)
        return 0;
    return stepSelect_->currentData().toInt();
}

void ObservabilityWorkbenchPane::setBusyState(bool busy, const QString &message) {
    if (refreshMetaBtn_)
        refreshMetaBtn_->setEnabled(!metadataLoading_);
    if (runQueryBtn_)
        runQueryBtn_->setEnabled(!queryRunning_);
    if (statusLabel_) {
        statusLabel_->setText(message);
        setStatusLabelTone(statusLabel_, busy ? QStringLiteral("muted") : QStringLiteral("normal"));
    }
}

void ObservabilityWorkbenchPane::refreshMetadata() {
    if (metadataLoading_)
        return;
    metadataLoading_ = true;
    const quint64 gen = ++metadataGen_;
    setBusyState(true, quesail::trText(QStringLiteral("正在加载元数据")));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<ObservabilityWorkbenchPane> self(this);
    QThread *worker = QThread::create([self, profileCopy, gen]() {
        quesail::ObservabilityMetadataResult meta;
        try {
            meta = quesail::fetchObservabilityMetadata(profileCopy);
        } catch (const std::exception &ex) {
            meta.ok = false;
            meta.error = QString::fromUtf8(ex.what());
        } catch (...) {
            meta.ok = false;
            meta.error = QStringLiteral("unexpected error");
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, meta, gen]() {
                if (!self || gen != self->metadataGen_)
                    return;
                self->metadataLoading_ = false;
                if (!meta.ok) {
                    if (self->refreshMetaBtn_)
                        self->refreshMetaBtn_->setEnabled(true);
                    if (self->runQueryBtn_)
                        self->runQueryBtn_->setEnabled(!self->queryRunning_);
                    if (self->statusLabel_) {
                        self->statusLabel_->setText(
                            quesail::trText(QStringLiteral("元数据加载失败：%1")).arg(meta.error));
                        setStatusLabelTone(self->statusLabel_, QStringLiteral("error"));
                    }
                    return;
                }
                self->lastMetadata_ = meta;
                self->populateMetadataTree(meta);
                const QString okMsg = quesail::trText(QStringLiteral("已加载 %1 个指标、%2 个标签"))
                                          .arg(int(meta.metrics.size()))
                                          .arg(int(meta.labels.size()));
                if (self->refreshMetaBtn_)
                    self->refreshMetaBtn_->setEnabled(true);
                if (self->runQueryBtn_)
                    self->runQueryBtn_->setEnabled(!self->queryRunning_);
                if (self->statusLabel_) {
                    self->statusLabel_->setText(okMsg);
                    setStatusLabelTone(self->statusLabel_, QStringLiteral("success"));
                }
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void ObservabilityWorkbenchPane::populateMetadataTree(const quesail::ObservabilityMetadataResult &meta) {
    if (!metadataTree_)
        return;
    metadataTree_->clear();

    if (!meta.metrics.isEmpty()) {
        auto *metricsRoot = new QTreeWidgetItem(
            metadataTree_,
            QStringList{quesail::trText(QStringLiteral("指标 (%1)")).arg(int(meta.metrics.size()))});
        metricsRoot->setExpanded(true);
        for (int i = 0; i < int(meta.metrics.size()); ++i) {
            auto *child = new QTreeWidgetItem(metricsRoot, QStringList{meta.metrics.at(i)});
            child->setData(0, kRoleIsMetric, true);
            child->setData(0, kRoleItemValue, meta.metrics.at(i));
        }
    }

    if (!meta.labels.isEmpty()) {
        auto *labelsRoot = new QTreeWidgetItem(
            metadataTree_,
            QStringList{quesail::trText(QStringLiteral("标签 (%1)")).arg(int(meta.labels.size()))});
        labelsRoot->setExpanded(true);
        for (int i = 0; i < int(meta.labels.size()); ++i) {
            const QString lbl = meta.labels.at(i);
            auto *lblItem = new QTreeWidgetItem(labelsRoot, QStringList{lbl});
            lblItem->setData(0, kRoleIsMetric, false);
            lblItem->setData(0, kRoleItemValue, lbl);

            const QStringList vals = meta.labelValues.value(lbl);
            for (int j = 0; j < int(vals.size()); ++j) {
                auto *valItem = new QTreeWidgetItem(lblItem, QStringList{vals.at(j)});
                valItem->setData(0, kRoleIsMetric, false);
                valItem->setData(0, kRoleLabelName, lbl);
                valItem->setData(0, kRoleItemValue, vals.at(j));
            }
        }
    }

    if (metadataSearch_ && !metadataSearch_->text().trimmed().isEmpty())
        filterMetadataTree(metadataSearch_->text());
}

void ObservabilityWorkbenchPane::filterMetadataTree(const QString &keyword) {
    if (!metadataTree_)
        return;
    const QString needle = keyword.trimmed();
    for (int i = 0; i < metadataTree_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *group = metadataTree_->topLevelItem(i);
        bool groupAnyVisible = false;
        for (int j = 0; j < group->childCount(); ++j) {
            QTreeWidgetItem *child = group->child(j);
            const bool selfMatch = needle.isEmpty() || child->text(0).contains(needle, Qt::CaseInsensitive);
            bool subMatch = false;
            for (int k = 0; k < child->childCount(); ++k) {
                QTreeWidgetItem *grandChild = child->child(k);
                const bool match = selfMatch || grandChild->text(0).contains(needle, Qt::CaseInsensitive);
                grandChild->setHidden(!match);
                if (match)
                    subMatch = true;
            }
            const bool visible = selfMatch || subMatch;
            child->setHidden(!visible);
            if (visible) {
                groupAnyVisible = true;
                if (!needle.isEmpty() && subMatch)
                    child->setExpanded(true);
            }
        }
        group->setHidden(!groupAnyVisible && !needle.isEmpty());
    }
}

void ObservabilityWorkbenchPane::insertSnippetForItem(QTreeWidgetItem *item) {
    if (!item || !queryEditor_)
        return;
    const QString value = item->data(0, kRoleItemValue).toString();
    if (value.isEmpty())
        return;
    const bool isMetric = item->data(0, kRoleIsMetric).toBool();
    const QString labelName = item->data(0, kRoleLabelName).toString();
    const QString snippet = quesail::buildObservabilitySnippet(profile_.driver, value, isMetric, labelName);
    if (snippet.isEmpty())
        return;
    QTextCursor cursor = queryEditor_->textCursor();
    cursor.insertText(snippet);
    queryEditor_->setTextCursor(cursor);
    queryEditor_->setFocus();
}

void ObservabilityWorkbenchPane::runQuery() {
    if (queryRunning_ || !queryEditor_)
        return;
    const QString query = queryEditor_->toPlainText().trimmed();
    if (query.isEmpty()) {
        if (statusLabel_) {
            statusLabel_->setText(quesail::trText(QStringLiteral("请输入查询语句")));
            setStatusLabelTone(statusLabel_, QStringLiteral("warning"));
        }
        return;
    }

    queryRunning_ = true;
    const quint64 gen = ++queryGen_;
    setBusyState(true, quesail::trText(QStringLiteral("正在执行查询")));

    const quesail::ConnectionProfile profileCopy = profile_;
    const quesail::ObservabilityTimeRange range = selectedTimeRange();
    const int stepSec = selectedStepSec();

    QPointer<ObservabilityWorkbenchPane> self(this);
    QThread *worker = QThread::create([self, profileCopy, query, range, stepSec, gen]() {
        quesail::ObservabilityQueryResult res;
        try {
            res = quesail::executeObservabilityQuery(profileCopy, query, range, stepSec, 500);
        } catch (const std::exception &ex) {
            res.ok = false;
            res.error = QString::fromUtf8(ex.what());
        } catch (...) {
            res.ok = false;
            res.error = QStringLiteral("unexpected error");
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, res, gen]() {
                if (!self || gen != self->queryGen_)
                    return;
                self->queryRunning_ = false;
                self->applyQueryResult(res);
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void ObservabilityWorkbenchPane::applyQueryResult(const quesail::ObservabilityQueryResult &result) {
    if (refreshMetaBtn_)
        refreshMetaBtn_->setEnabled(!metadataLoading_);
    if (runQueryBtn_)
        runQueryBtn_->setEnabled(true);

    if (!result.ok) {
        if (statusLabel_) {
            statusLabel_->setText(quesail::trText(QStringLiteral("查询失败：%1")).arg(result.error));
            setStatusLabelTone(statusLabel_, QStringLiteral("error"));
        }
        return;
    }

    if (isMetricsEngine()) {
        if (sparklineChart_)
            sparklineChart_->setSeries(result.series);
        populateSeriesTable(result.series);
        const QString msg = result.truncated
            ? quesail::trText(QStringLiteral("返回 %1 条序列（已截断），耗时 %2 ms"))
                  .arg(int(result.series.size()))
                  .arg(result.elapsedMs)
            : quesail::trText(QStringLiteral("返回 %1 条序列，耗时 %2 ms"))
                  .arg(int(result.series.size()))
                  .arg(result.elapsedMs);
        if (statusLabel_) {
            statusLabel_->setText(msg);
            setStatusLabelTone(statusLabel_, result.truncated ? QStringLiteral("warning") : QStringLiteral("success"));
        }
    } else {
        allLogs_ = result.logs;
        populateLogTable();
        const QString msg = result.truncated
            ? quesail::trText(QStringLiteral("返回 %1 条日志（已截断），耗时 %2 ms"))
                  .arg(int(result.logs.size()))
                  .arg(result.elapsedMs)
            : quesail::trText(QStringLiteral("返回 %1 条日志，耗时 %2 ms"))
                  .arg(int(result.logs.size()))
                  .arg(result.elapsedMs);
        if (statusLabel_) {
            statusLabel_->setText(msg);
            setStatusLabelTone(statusLabel_, result.truncated ? QStringLiteral("warning") : QStringLiteral("success"));
        }
    }
}

void ObservabilityWorkbenchPane::populateSeriesTable(const QVector<quesail::ObservabilitySeries> &series) {
    if (!resultTable_)
        return;
    resultTable_->setUpdatesEnabled(false);
    resultTable_->setRowCount(int(series.size()));

    for (int i = 0; i < int(series.size()); ++i) {
        const auto &s = series.at(i);
        auto *metricItem = new QTableWidgetItem(s.metricName.isEmpty() ? QStringLiteral("-") : s.metricName);
        auto *labelsItem = new QTableWidgetItem(s.labelsSummary);
        auto *lastItem = new QTableWidgetItem(QString::number(s.lastValue, 'g', 8));
        auto *minItem = new QTableWidgetItem(QString::number(s.minValue, 'g', 8));
        auto *maxItem = new QTableWidgetItem(QString::number(s.maxValue, 'g', 8));
        auto *avgItem = new QTableWidgetItem(QString::number(s.avgValue, 'g', 8));

        lastItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        minItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        maxItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        avgItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        resultTable_->setItem(i, 0, metricItem);
        resultTable_->setItem(i, 1, labelsItem);
        resultTable_->setItem(i, 2, lastItem);
        resultTable_->setItem(i, 3, minItem);
        resultTable_->setItem(i, 4, maxItem);
        resultTable_->setItem(i, 5, avgItem);
    }

    resultTable_->setUpdatesEnabled(true);
}

void ObservabilityWorkbenchPane::populateLogTable() {
    if (!resultTable_)
        return;
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const QColor baseBg(c.bgSurface);

    QVector<int> visibleIndices;
    visibleIndices.reserve(int(allLogs_.size()));
    for (int i = 0; i < int(allLogs_.size()); ++i) {
        if (activeSeverityFilter_.isEmpty() ||
            allLogs_.at(i).level == activeSeverityFilter_) {
            visibleIndices.append(i);
        }
    }

    resultTable_->setUpdatesEnabled(false);
    resultTable_->setRowCount(int(visibleIndices.size()));

    for (int row = 0; row < int(visibleIndices.size()); ++row) {
        const int srcIdx = visibleIndices.at(row);
        const auto &entry = allLogs_.at(srcIdx);

        auto *timeItem = new QTableWidgetItem(entry.timestampText);
        auto *levelItem = new QTableWidgetItem(entry.level);
        auto *streamItem = new QTableWidgetItem(entry.streamSummary);
        auto *msgItem = new QTableWidgetItem(entry.line);

        timeItem->setData(Qt::UserRole, srcIdx);
        levelItem->setTextAlignment(Qt::AlignCenter);

        const QColor fg = severityColor(entry.level);
        levelItem->setForeground(fg);

        QColor rowBg = baseBg;
        if (entry.level == QLatin1String("ERROR")) {
            QColor tint(c.danger);
            tint.setAlpha(spec.isDark ? 36 : 20);
            rowBg = tint;
        } else if (entry.level == QLatin1String("WARN")) {
            QColor tint(c.warning);
            tint.setAlpha(spec.isDark ? 32 : 18);
            rowBg = tint;
        }

        if (entry.level == QLatin1String("ERROR") || entry.level == QLatin1String("WARN")) {
            timeItem->setBackground(rowBg);
            levelItem->setBackground(rowBg);
            streamItem->setBackground(rowBg);
            msgItem->setBackground(rowBg);
        }

        resultTable_->setItem(row, 0, timeItem);
        resultTable_->setItem(row, 1, levelItem);
        resultTable_->setItem(row, 2, streamItem);
        resultTable_->setItem(row, 3, msgItem);
    }

    resultTable_->setUpdatesEnabled(true);
    updateLogDetailFromSelection();
}

void ObservabilityWorkbenchPane::updateLogDetailFromSelection() {
    if (!rawDetailView_ || !resultTable_)
        return;
    const int row = resultTable_->currentRow();
    if (row < 0) {
        rawDetailView_->clear();
        return;
    }
    const QTableWidgetItem *item = resultTable_->item(row, 0);
    if (!item) {
        rawDetailView_->clear();
        return;
    }
    const int srcIdx = item->data(Qt::UserRole).toInt();
    if (srcIdx >= 0 && srcIdx < int(allLogs_.size())) {
        rawDetailView_->setPlainText(allLogs_.at(srcIdx).rawJson);
    } else {
        rawDetailView_->clear();
    }
}

} // namespace quesail::ui
