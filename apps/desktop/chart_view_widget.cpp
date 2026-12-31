// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "chart_view_widget.hpp"
#include "chart_painter.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QImage>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;

bool looksNumericColumn(const quesail::QueryResult &result, int col) {
    if (col < 0 || col >= int(result.columns.size()))
        return false;
    const QString declared = result.columnTypes.value(col).toUpper();
    if (!declared.isEmpty()) {
        if (declared.contains(QLatin1String("INT")) || declared.contains(QLatin1String("NUM")) ||
            declared.contains(QLatin1String("DEC")) || declared.contains(QLatin1String("FLOAT")) ||
            declared.contains(QLatin1String("DOUBLE")) || declared.contains(QLatin1String("REAL")) ||
            declared.contains(QLatin1String("SERIAL"))) {
            return true;
        }
        if (declared.contains(QLatin1String("CHAR")) || declared.contains(QLatin1String("TEXT")) ||
            declared.contains(QLatin1String("DATE")) || declared.contains(QLatin1String("TIME")) ||
            declared.contains(QLatin1String("BOOL"))) {
            return false;
        }
    }
    int checked = 0;
    int hits = 0;
    for (int r = 0; r < int(result.rows.size()) && checked < 20; ++r) {
        const auto &row = result.rows.at(r);
        if (col >= int(row.size()))
            continue;
        const auto &cell = row.at(col);
        if (!cell.isValid() || cell.isNull())
            continue;
        ++checked;
        switch (cell.userType()) {
        case QMetaType::SChar:
        case QMetaType::Short:
        case QMetaType::Int:
        case QMetaType::Long:
        case QMetaType::LongLong:
        case QMetaType::UChar:
        case QMetaType::UShort:
        case QMetaType::UInt:
        case QMetaType::ULong:
        case QMetaType::ULongLong:
        case QMetaType::Float:
        case QMetaType::Double:
            ++hits;
            break;
        case QMetaType::QString: {
            bool ok = false;
            const double val = cell.toString().trimmed().toDouble(&ok);
            if (ok && std::isfinite(val))
                ++hits;
            break;
        }
        default:
            break;
        }
    }
    return checked > 0 && hits == checked;
}

} // namespace

class ChartViewWidget::ChartCanvas final : public QWidget {
public:
    explicit ChartCanvas(QWidget *parent = nullptr) : QWidget(parent) {
        setMouseTracking(true);
        setMinimumSize(0, 0);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    std::function<void(const QString &)> onCategoryClicked;

    QSize sizeHint() const override { return {520, 300}; }

    void setData(const quesail::ChartSeriesData &data, const quesail::ChartSpec &spec) {
        data_ = data;
        spec_ = spec;
        state_.hoveredIndex = -1;
        state_.hiddenSeries.clear();
        state_.hitTargets.clear();
        state_.legendHits.clear();
        update();
    }

    void clear() {
        data_ = {};
        state_.hoveredIndex = -1;
        state_.hiddenSeries.clear();
        state_.hitTargets.clear();
        state_.legendHits.clear();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        const auto theme = quesail::ui::buildActiveChartTheme();
        quesail::ui::paintRichChart(painter, QRectF(rect()), data_, spec_, theme, &state_);
    }

    int hitTestTarget(const QPointF &pos, QString *outCategory = nullptr) const {
        int found = -1;
        double bestDist = 1e9;
        for (const auto &target : state_.hitTargets) {
            if (target.isRect) {
                if (target.rect.contains(pos)) {
                    found = target.pointIndex;
                    if (outCategory) *outCategory = target.category;
                    break;
                }
            } else if (target.isPie) {
                const double dx = pos.x() - target.center.x();
                const double dy = pos.y() - target.center.y();
                const double dist = std::hypot(dx, dy);
                if (dist <= target.radius && dist >= target.innerRadius) {
                    double deg = std::atan2(dx, -dy) * 180.0 / kPi;
                    if (deg < 0.0) deg += 360.0;
                    if (deg >= target.startAngleDeg && deg <= target.startAngleDeg + target.spanAngleDeg) {
                        found = target.pointIndex;
                        if (outCategory) *outCategory = target.category;
                        break;
                    }
                }
            } else {
                const double dist = std::hypot(pos.x() - target.center.x(), pos.y() - target.center.y());
                if (dist <= target.radius && dist < bestDist) {
                    bestDist = dist;
                    found = target.pointIndex;
                    if (outCategory) *outCategory = target.category;
                }
            }
        }
        return found;
    }

    void mouseMoveEvent(QMouseEvent *event) override {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPointF pos = event->position();
#else
        const QPointF pos = event->localPos();
#endif
        bool overLegend = false;
        for (const auto &lh : state_.legendHits) {
            if (lh.rect.contains(pos)) {
                overLegend = true;
                break;
            }
        }
        const int found = overLegend ? -1 : hitTestTarget(pos);
        setCursor((overLegend || found >= 0) ? Qt::PointingHandCursor : Qt::ArrowCursor);
        state_.hoverPos = pos;
        if (found != state_.hoveredIndex) {
            state_.hoveredIndex = found;
            update();
        }
        QWidget::mouseMoveEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPointF pos = event->position();
#else
            const QPointF pos = event->localPos();
#endif
            for (const auto &lh : state_.legendHits) {
                if (lh.rect.contains(pos)) {
                    if (state_.hiddenSeries.contains(lh.seriesIndex))
                        state_.hiddenSeries.remove(lh.seriesIndex);
                    else
                        state_.hiddenSeries.insert(lh.seriesIndex);
                    update();
                    return;
                }
            }
            QString cat;
            if (hitTestTarget(pos, &cat) >= 0 && !cat.isEmpty() && onCategoryClicked) {
                onCategoryClicked(cat);
                return;
            }
        }
        QWidget::mousePressEvent(event);
    }

    void leaveEvent(QEvent *event) override {
        if (state_.hoveredIndex != -1) {
            state_.hoveredIndex = -1;
            update();
        }
        unsetCursor();
        QWidget::leaveEvent(event);
    }

    void changeEvent(QEvent *event) override {
        if (event && (event->type() == QEvent::PaletteChange ||
                      event->type() == QEvent::StyleChange ||
                      event->type() == QEvent::ApplicationPaletteChange)) {
            update();
        }
        QWidget::changeEvent(event);
    }

private:
    quesail::ChartSeriesData data_;
    quesail::ChartSpec spec_;
    quesail::ui::ChartPaintState state_;
};

ChartViewWidget::ChartViewWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("chartViewWidget"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ─── Primary toolbar ────────────────────────────────────────────
    primaryBar_ = new QWidget(this);
    primaryBar_->setObjectName(QStringLiteral("queryViewToolbar"));
    primaryBar_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *pRow = new QHBoxLayout(primaryBar_);
    quesail::ui::compactToolbarRow(pRow, 5, 5, 10);
    pRow->setSpacing(6);

    auto addLbl = [&](QWidget *bar, QHBoxLayout *lay, const QString &text) {
        auto *lbl = new QLabel(text, bar);
        lbl->setObjectName(QStringLiteral("muted"));
        lay->addWidget(lbl);
        return lbl;
    };

    addLbl(primaryBar_, pRow, QStringLiteral("类型"));
    chartKindSelect_ = new quesail::ui::Select(primaryBar_);
    chartKindSelect_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    chartKindSelect_->setMinimumWidth(104);
    chartKindSelect_->addItem(QStringLiteral("柱状图"), static_cast<int>(quesail::ChartKind::Bar));
    chartKindSelect_->addItem(QStringLiteral("横向条形图"), static_cast<int>(quesail::ChartKind::HorizontalBar));
    chartKindSelect_->addItem(QStringLiteral("堆叠柱状图"), static_cast<int>(quesail::ChartKind::StackedBar));
    chartKindSelect_->addItem(QStringLiteral("折线图"), static_cast<int>(quesail::ChartKind::Line));
    chartKindSelect_->addItem(QStringLiteral("面积图"), static_cast<int>(quesail::ChartKind::Area));
    chartKindSelect_->addItem(QStringLiteral("环形图"), static_cast<int>(quesail::ChartKind::Donut));
    chartKindSelect_->addItem(QStringLiteral("饼图"), static_cast<int>(quesail::ChartKind::Pie));
    chartKindSelect_->addItem(QStringLiteral("组合图"), static_cast<int>(quesail::ChartKind::Combo));
    chartKindSelect_->addItem(QStringLiteral("散点图"), static_cast<int>(quesail::ChartKind::Scatter));
    chartKindSelect_->addItem(QStringLiteral("KPI 指标卡"), static_cast<int>(quesail::ChartKind::Kpi));
    pRow->addWidget(chartKindSelect_);

    addLbl(primaryBar_, pRow, QStringLiteral("X 轴"));
    xColumnSelect_ = new quesail::ui::Select(primaryBar_);
    xColumnSelect_->setMinimumWidth(108);
    pRow->addWidget(xColumnSelect_);

    addLbl(primaryBar_, pRow, QStringLiteral("Y 轴"));
    yColumnSelect_ = new quesail::ui::Select(primaryBar_);
    yColumnSelect_->setMinimumWidth(108);
    pRow->addWidget(yColumnSelect_);

    recommendButton_ = new quesail::ui::Button(QStringLiteral("智能推荐"), QStringLiteral("chartAutoRecommend"),
                                                 quesail::ui::QuickActionIcon::Bi, primaryBar_);
    pRow->addWidget(recommendButton_);

    pRow->addStretch(1);

    summaryLabel_ = new QLabel(primaryBar_);
    summaryLabel_->setObjectName(QStringLiteral("muted"));
    pRow->addWidget(summaryLabel_);

    advancedToggleButton_ = new quesail::ui::Button(QStringLiteral("配置"), QStringLiteral("chartAdvancedToggle"),
                                                      quesail::ui::QuickActionIcon::Edit, primaryBar_);
    advancedToggleButton_->setCheckable(true);
    pRow->addWidget(advancedToggleButton_);

    pinButton_ = new quesail::ui::Button(QStringLiteral("固定到看板"), QStringLiteral("chartPinToDashboard"),
                                         quesail::ui::QuickActionIcon::Add, primaryBar_);
    pRow->addWidget(pinButton_);
    pinButton_->hide();

    exportButton_ = new quesail::ui::Button(QStringLiteral("导出"), QStringLiteral("chartExportMenu"),
                                            quesail::ui::QuickActionIcon::Export, primaryBar_);
    exportMenu_ = new QMenu(exportButton_);
    exportMenu_->addAction(QStringLiteral("导出 PNG"), this, [this] { exportPng(); });
    exportMenu_->addAction(QStringLiteral("导出 SVG"), this, [this] { exportSvg(); });
    exportMenu_->addSeparator();
    exportMenu_->addAction(QStringLiteral("复制图片"), this, [this] { copyImageToClipboard(); });
    exportButton_->setMenu(exportMenu_);
    exportButton_->setPopupMode(QToolButton::InstantPopup);
    pRow->addWidget(exportButton_);

    root->addWidget(primaryBar_);

    // ─── Collapsible advanced configuration strip ───────────────────
    advancedBar_ = new QFrame(this);
    advancedBar_->setObjectName(QStringLiteral("chartAdvancedStrip"));
    advancedBar_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *aRow = new QHBoxLayout(advancedBar_);
    quesail::ui::compactToolbarRow(aRow, 4, 4, 10);
    aRow->setSpacing(6);

    addLbl(advancedBar_, aRow, QStringLiteral("聚合"));
    aggregationSelect_ = new quesail::ui::Select(advancedBar_);
    aggregationSelect_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    aggregationSelect_->setMinimumWidth(82);
    aggregationSelect_->addItem(QStringLiteral("原始值"), static_cast<int>(quesail::ChartAggregation::Raw));
    aggregationSelect_->addItem(QStringLiteral("求和"), static_cast<int>(quesail::ChartAggregation::Sum));
    aggregationSelect_->addItem(QStringLiteral("计数"), static_cast<int>(quesail::ChartAggregation::Count));
    aggregationSelect_->addItem(QStringLiteral("均值"), static_cast<int>(quesail::ChartAggregation::Avg));
    aggregationSelect_->addItem(QStringLiteral("最小值"), static_cast<int>(quesail::ChartAggregation::Min));
    aggregationSelect_->addItem(QStringLiteral("最大值"), static_cast<int>(quesail::ChartAggregation::Max));
    aggregationSelect_->setCurrentIndex(1);
    aRow->addWidget(aggregationSelect_);

    addLbl(advancedBar_, aRow, QStringLiteral("系列"));
    seriesColumnSelect_ = new quesail::ui::Select(advancedBar_);
    seriesColumnSelect_->setMinimumWidth(92);
    aRow->addWidget(seriesColumnSelect_);

    y2Label_ = addLbl(advancedBar_, aRow, QStringLiteral("副轴"));
    y2ColumnSelect_ = new quesail::ui::Select(advancedBar_);
    y2ColumnSelect_->setMinimumWidth(92);
    aRow->addWidget(y2ColumnSelect_);

    addLbl(advancedBar_, aRow, QStringLiteral("排序"));
    sortOrderSelect_ = new quesail::ui::Select(advancedBar_);
    sortOrderSelect_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    sortOrderSelect_->addItem(QStringLiteral("原序"), static_cast<int>(quesail::ChartSortOrder::Original));
    sortOrderSelect_->addItem(QStringLiteral("降序"), static_cast<int>(quesail::ChartSortOrder::Descending));
    sortOrderSelect_->addItem(QStringLiteral("升序"), static_cast<int>(quesail::ChartSortOrder::Ascending));
    aRow->addWidget(sortOrderSelect_);

    addLbl(advancedBar_, aRow, QStringLiteral("Top-N"));
    topNSpin_ = new quesail::ui::NumberInput(advancedBar_);
    topNSpin_->setRange(5, 500);
    topNSpin_->setValue(25);
    topNSpin_->setMinimumWidth(76);
    topNSpin_->setMaximumWidth(92);
    aRow->addWidget(topNSpin_);

    groupOtherCheck_ = new QCheckBox(QStringLiteral("合并其他"), advancedBar_);
    aRow->addWidget(groupOtherCheck_);

    addLbl(advancedBar_, aRow, QStringLiteral("单位"));
    numberFormatSelect_ = new quesail::ui::Select(advancedBar_);
    numberFormatSelect_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    numberFormatSelect_->addItem(QStringLiteral("自动"), static_cast<int>(quesail::ChartNumberFormat::AutoCompact));
    numberFormatSelect_->addItem(QStringLiteral("万/亿"), static_cast<int>(quesail::ChartNumberFormat::CompactZh));
    numberFormatSelect_->addItem(QStringLiteral("K/M/B"), static_cast<int>(quesail::ChartNumberFormat::CompactEn));
    numberFormatSelect_->addItem(QStringLiteral("千分位"), static_cast<int>(quesail::ChartNumberFormat::Exact));
    numberFormatSelect_->addItem(QStringLiteral("百分比"), static_cast<int>(quesail::ChartNumberFormat::Percent));
    aRow->addWidget(numberFormatSelect_);

    dataLabelsCheck_ = new QCheckBox(QStringLiteral("标签"), advancedBar_);
    dataLabelsCheck_->setChecked(true);
    gridCheck_ = new QCheckBox(QStringLiteral("网格"), advancedBar_);
    gridCheck_->setChecked(true);
    smoothCheck_ = new QCheckBox(QStringLiteral("平滑"), advancedBar_);
    aRow->addWidget(dataLabelsCheck_);
    aRow->addWidget(gridCheck_);
    aRow->addWidget(smoothCheck_);

    aRow->addStretch(1);

    presetButton_ = new quesail::ui::Button(QStringLiteral("预设"), QStringLiteral("chartPresetsMenu"),
                                            quesail::ui::QuickActionIcon::Save, advancedBar_);
    presetMenu_ = new QMenu(presetButton_);
    presetButton_->setMenu(presetMenu_);
    presetButton_->setPopupMode(QToolButton::InstantPopup);
    aRow->addWidget(presetButton_);

    root->addWidget(advancedBar_);
    advancedBar_->hide();

    canvas_ = new ChartCanvas(this);
    canvas_->onCategoryClicked = [this](const QString &cat) { emit categoryClicked(cat); };
    root->addWidget(canvas_, 1);

    auto onChanged = [this] {
        updateContextualControls();
        rebuildSeries();
        emit specChanged(currentSpec());
    };
    connect(chartKindSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onChanged);
    connect(xColumnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onChanged);
    connect(yColumnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onChanged);
    connect(seriesColumnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onChanged);
    connect(y2ColumnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onChanged);
    connect(aggregationSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onChanged);
    connect(sortOrderSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onChanged);
    connect(numberFormatSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onChanged);
    connect(topNSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, onChanged);
    connect(groupOtherCheck_, &QCheckBox::toggled, this, onChanged);
    connect(dataLabelsCheck_, &QCheckBox::toggled, this, onChanged);
    connect(gridCheck_, &QCheckBox::toggled, this, onChanged);
    connect(smoothCheck_, &QCheckBox::toggled, this, onChanged);

    connect(recommendButton_, &QToolButton::clicked, this, [this] { applyRecommendation(); });
    connect(advancedToggleButton_, &QToolButton::toggled, this, [this](bool on) {
        advancedBar_->setVisible(on);
    });
    connect(pinButton_, &QToolButton::clicked, this, [this] {
        if (pinHandler_ && !result_.rows.isEmpty())
            pinHandler_(currentSpec(), result_);
    });
    connect(presetMenu_, &QMenu::aboutToShow, this, [this] { refreshPresetsMenu(); });

    updateContextualControls();
    updateExportState();
}

void ChartViewWidget::setResult(const quesail::QueryResult &result) {
    result_ = result;
    lastRecommendationReason_.clear();
    populateColumns();
    updateContextualControls();
    rebuildSeries();
}

void ChartViewWidget::clear() {
    result_ = {};
    series_ = {};
    lastRecommendationReason_.clear();
    {
        QSignalBlocker bx(xColumnSelect_);
        QSignalBlocker by(yColumnSelect_);
        QSignalBlocker bs(seriesColumnSelect_);
        QSignalBlocker by2(y2ColumnSelect_);
        xColumnSelect_->clear();
        yColumnSelect_->clear();
        seriesColumnSelect_->clear();
        y2ColumnSelect_->clear();
    }
    summaryLabel_->clear();
    canvas_->clear();
    updateExportState();
}

void ChartViewWidget::setCompactMode(bool compact) {
    compactMode_ = compact;
    primaryBar_->setVisible(!compact);
    if (compact)
        advancedBar_->hide();
    else
        advancedBar_->setVisible(advancedToggleButton_->isChecked());
}

void ChartViewWidget::setPinToDashboardHandler(
    std::function<void(const quesail::ChartSpec &, const quesail::QueryResult &)> handler) {
    pinHandler_ = std::move(handler);
    pinButton_->setVisible(static_cast<bool>(pinHandler_));
}

void ChartViewWidget::setPresetsPath(const QString &filePath) {
    presetsPath_ = filePath;
}

void ChartViewWidget::applyRecommendation() {
    if (result_.columns.isEmpty() || result_.rows.isEmpty())
        return;
    const auto rec = quesail::recommendChartSpec(result_);
    lastRecommendationReason_ = rec.reason;
    setSpec(rec.spec);
    emit specChanged(currentSpec());
}

void ChartViewWidget::populateColumns() {
    QSignalBlocker bx(xColumnSelect_);
    QSignalBlocker by(yColumnSelect_);
    QSignalBlocker bs(seriesColumnSelect_);
    QSignalBlocker by2(y2ColumnSelect_);
    xColumnSelect_->clear();
    yColumnSelect_->clear();
    seriesColumnSelect_->clear();
    y2ColumnSelect_->clear();

    seriesColumnSelect_->addItem(QStringLiteral("无"), -1);
    y2ColumnSelect_->addItem(QStringLiteral("无"), -1);

    const int cols = int(result_.columns.size());
    for (int i = 0; i < cols; ++i) {
        const QString &name = result_.columns.at(i);
        xColumnSelect_->addItem(name, i);
        yColumnSelect_->addItem(name, i);
        seriesColumnSelect_->addItem(name, i);
        y2ColumnSelect_->addItem(name, i);
    }

    if (cols == 0)
        return;

    int defaultY = -1;
    int defaultX = -1;
    for (int i = 0; i < cols; ++i) {
        const bool numeric = looksNumericColumn(result_, i);
        if (numeric && defaultY < 0)
            defaultY = i;
        if (!numeric && defaultX < 0)
            defaultX = i;
    }
    if (defaultX < 0) defaultX = 0;
    if (defaultY < 0) defaultY = cols > 1 ? (defaultX == 0 ? 1 : 0) : 0;
    if (defaultX == defaultY && cols > 1) defaultX = (defaultY == 0) ? 1 : 0;

    xColumnSelect_->setCurrentIndex(defaultX);
    yColumnSelect_->setCurrentIndex(defaultY);
    seriesColumnSelect_->setCurrentIndex(0);
    y2ColumnSelect_->setCurrentIndex(0);
}

quesail::ChartSpec ChartViewWidget::currentSpec() const {
    quesail::ChartSpec spec;
    spec.kind = static_cast<quesail::ChartKind>(chartKindSelect_->currentData().toInt());
    spec.aggregation = static_cast<quesail::ChartAggregation>(aggregationSelect_->currentData().toInt());
    spec.xColumn = xColumnSelect_->count() > 0 ? xColumnSelect_->currentData().toInt() : -1;
    spec.yColumn = yColumnSelect_->count() > 0 ? yColumnSelect_->currentData().toInt() : -1;
    spec.seriesColumn = seriesColumnSelect_->count() > 0 ? seriesColumnSelect_->currentData().toInt() : -1;
    spec.y2Column = y2ColumnSelect_->count() > 0 ? y2ColumnSelect_->currentData().toInt() : -1;
    spec.sortOrder = static_cast<quesail::ChartSortOrder>(sortOrderSelect_->currentData().toInt());
    spec.numberFormat = static_cast<quesail::ChartNumberFormat>(numberFormatSelect_->currentData().toInt());
    spec.maxCategories = topNSpin_->value();
    spec.groupOther = groupOtherCheck_->isChecked();
    spec.showDataLabels = dataLabelsCheck_->isChecked();
    spec.showGrid = gridCheck_->isChecked();
    spec.smoothLine = smoothCheck_->isChecked();
    return spec;
}

quesail::ChartSpec ChartViewWidget::spec() const {
    return currentSpec();
}

void ChartViewWidget::setExportContext(const quesail::ui::ExportContext &context, const QString &purpose) {
    exportConnection_ = context.connection;
    exportDatabase_ = context.database;
    exportSchema_ = context.schema;
    exportPurpose_ = purpose;
}

void ChartViewWidget::setSpec(const quesail::ChartSpec &spec) {
    {
        QSignalBlocker bk(chartKindSelect_);
        QSignalBlocker bx(xColumnSelect_);
        QSignalBlocker by(yColumnSelect_);
        QSignalBlocker bs(seriesColumnSelect_);
        QSignalBlocker by2(y2ColumnSelect_);
        QSignalBlocker ba(aggregationSelect_);
        QSignalBlocker bso(sortOrderSelect_);
        QSignalBlocker bf(numberFormatSelect_);
        QSignalBlocker bt(topNSpin_);
        QSignalBlocker bg(groupOtherCheck_);
        QSignalBlocker bl(dataLabelsCheck_);
        QSignalBlocker bgr(gridCheck_);
        QSignalBlocker bsm(smoothCheck_);

        const int kindIdx = chartKindSelect_->findData(static_cast<int>(spec.kind));
        if (kindIdx >= 0) chartKindSelect_->setCurrentIndex(kindIdx);
        if (spec.xColumn >= 0 && spec.xColumn < xColumnSelect_->count())
            xColumnSelect_->setCurrentIndex(spec.xColumn);
        if (spec.yColumn >= 0 && spec.yColumn < yColumnSelect_->count())
            yColumnSelect_->setCurrentIndex(spec.yColumn);
        const int serIdx = seriesColumnSelect_->findData(spec.seriesColumn);
        seriesColumnSelect_->setCurrentIndex(serIdx >= 0 ? serIdx : 0);
        const int y2Idx = y2ColumnSelect_->findData(spec.y2Column);
        y2ColumnSelect_->setCurrentIndex(y2Idx >= 0 ? y2Idx : 0);
        const int aggIdx = aggregationSelect_->findData(static_cast<int>(spec.aggregation));
        if (aggIdx >= 0) aggregationSelect_->setCurrentIndex(aggIdx);
        const int sortIdx = sortOrderSelect_->findData(static_cast<int>(spec.sortOrder));
        if (sortIdx >= 0) sortOrderSelect_->setCurrentIndex(sortIdx);
        const int fmtIdx = numberFormatSelect_->findData(static_cast<int>(spec.numberFormat));
        if (fmtIdx >= 0) numberFormatSelect_->setCurrentIndex(fmtIdx);
        topNSpin_->setValue(std::clamp(spec.maxCategories, topNSpin_->minimum(), topNSpin_->maximum()));
        groupOtherCheck_->setChecked(spec.groupOther);
        dataLabelsCheck_->setChecked(spec.showDataLabels);
        gridCheck_->setChecked(spec.showGrid);
        smoothCheck_->setChecked(spec.smoothLine);
    }
    updateContextualControls();
    rebuildSeries();
}

void ChartViewWidget::updateContextualControls() {
    const auto kind = static_cast<quesail::ChartKind>(chartKindSelect_->currentData().toInt());
    const bool isCombo = (kind == quesail::ChartKind::Combo);
    y2Label_->setVisible(isCombo);
    y2ColumnSelect_->setVisible(isCombo);
}

void ChartViewWidget::rebuildSeries() {
    const auto sp = currentSpec();
    series_ = quesail::buildChartSeries(result_, sp);
    canvas_->setData(series_, sp);
    if (series_.points.isEmpty()) {
        summaryLabel_->clear();
    } else if (!lastRecommendationReason_.isEmpty()) {
        summaryLabel_->setText(lastRecommendationReason_);
    } else {
        summaryLabel_->setText(series_.truncated
                                   ? quesail::trText(QStringLiteral("%1 项（已截断）")).arg(int(series_.points.size()))
                                   : quesail::trText(QStringLiteral("%1 项")).arg(int(series_.points.size())));
    }
    updateExportState();
}

void ChartViewWidget::refreshPresetsMenu() {
    presetMenu_->clear();
    presetMenu_->addAction(QStringLiteral("保存当前预设"), this, [this] { saveCurrentPreset(); });
    if (presetsPath_.isEmpty() || result_.columns.isEmpty())
        return;

    QVector<quesail::ChartPreset> presets;
    quesail::loadChartPresets(presetsPath_, presets, nullptr);
    const QString sig = quesail::chartPresetSignature(result_);
    bool addedSep = false;
    for (const auto &p : presets) {
        if (!p.signature.isEmpty() && p.signature != sig)
            continue;
        if (!addedSep) {
            presetMenu_->addSeparator();
            addedSep = true;
        }
        const quesail::ChartSpec sp = p.spec;
        presetMenu_->addAction(p.name, this, [this, sp] {
            lastRecommendationReason_.clear();
            setSpec(sp);
            emit specChanged(currentSpec());
        });
    }
}

void ChartViewWidget::saveCurrentPreset() {
    if (presetsPath_.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("图表预设"),
                                                QStringLiteral("当前视图未配置预设存储路径"));
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("保存图表预设"),
                                               QStringLiteral("预设名称"), QLineEdit::Normal,
                                               QStringLiteral("常用图表"), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;

    QVector<quesail::ChartPreset> presets;
    quesail::loadChartPresets(presetsPath_, presets, nullptr);
    quesail::ChartPreset entry;
    entry.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry.name = name;
    entry.signature = quesail::chartPresetSignature(result_);
    entry.spec = currentSpec();
    presets.push_back(std::move(entry));

    QString err;
    if (!quesail::saveChartPresets(presetsPath_, presets, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("保存预设失败"), err);
    }
}

void ChartViewWidget::updateExportState() {
    const bool hasPoints = !series_.points.isEmpty();
    exportButton_->setEnabled(hasPoints);
    recommendButton_->setEnabled(!result_.rows.isEmpty());
    pinButton_->setEnabled(hasPoints);
}

void ChartViewWidget::exportPng() {
    if (series_.points.isEmpty())
        return;
    quesail::ui::ExportContext ctx;
    ctx.connection = exportConnection_.isEmpty() ? QStringLiteral("Quesail") : exportConnection_;
    ctx.database = exportDatabase_.isEmpty() ? QStringLiteral("chart") : exportDatabase_;
    ctx.schema = exportSchema_;
    const QString purpose = exportPurpose_.isEmpty() ? QStringLiteral("chart") : exportPurpose_;
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出图表 PNG"), ctx, purpose, QStringLiteral("PNG 图片 (*.png)"));
    if (path.isEmpty())
        return;

    const int logicalW = std::max(960, canvas_->width());
    const int logicalH = std::max(540, canvas_->height());
    constexpr int scale = 2;
    QImage image(logicalW * scale, logicalH * scale, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(scale);
    const auto theme = quesail::ui::buildActiveChartTheme();
    image.fill(theme.bgSurface);

    QPainter painter(&image);
    quesail::ui::paintRichChart(painter, QRectF(0, 0, logicalW, logicalH), series_, currentSpec(), theme, nullptr);
    painter.end();

    if (!image.save(path, "PNG")) {
        quesail::ui::MessageDialog::warning(
            this, QStringLiteral("导出 PNG 失败"),
            quesail::trText(QStringLiteral("无法写入图片文件：\n%1")).arg(path));
    }
}

void ChartViewWidget::exportSvg() {
    if (series_.points.isEmpty())
        return;
    quesail::ui::ExportContext ctx;
    ctx.connection = exportConnection_.isEmpty() ? QStringLiteral("Quesail") : exportConnection_;
    ctx.database = exportDatabase_.isEmpty() ? QStringLiteral("chart") : exportDatabase_;
    ctx.schema = exportSchema_;
    const QString purpose = exportPurpose_.isEmpty() ? QStringLiteral("chart") : exportPurpose_;
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出图表 SVG"), ctx, purpose, QStringLiteral("SVG 矢量图 (*.svg)"));
    if (path.isEmpty())
        return;

    const int w = std::max(960, canvas_->width());
    const int h = std::max(540, canvas_->height());
    const auto coreTheme = quesail::ui::toCoreChartRenderTheme(quesail::ui::buildActiveChartTheme());
    const QByteArray svg = quesail::renderChartSvg(series_, currentSpec(), w, h, &coreTheme);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(svg) != svg.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(
            this, QStringLiteral("导出 SVG 失败"),
            quesail::trText(QStringLiteral("无法写入矢量文件：\n%1")).arg(file.errorString()));
    }
}

void ChartViewWidget::copyImageToClipboard() {
    if (series_.points.isEmpty())
        return;
    const int logicalW = std::max(960, canvas_->width());
    const int logicalH = std::max(540, canvas_->height());
    constexpr int scale = 2;
    QImage image(logicalW * scale, logicalH * scale, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(scale);
    const auto theme = quesail::ui::buildActiveChartTheme();
    image.fill(theme.bgSurface);

    QPainter painter(&image);
    quesail::ui::paintRichChart(painter, QRectF(0, 0, logicalW, logicalH), series_, currentSpec(), theme, nullptr);
    painter.end();

    QApplication::clipboard()->setImage(image);
}
