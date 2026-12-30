// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_profile_widget.hpp"

#include "components.hpp"
#include "result_profile_charts.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QTableView>
#include <QTableWidget>
#include <QTextStream>
#include <QThreadPool>
#include <QToolButton>
#include <QVBoxLayout>
#include <cmath>

namespace quesail::ui {
namespace {

constexpr const char *kHeaderMiniBarSettingKey = "resultProfile/headerMiniBar";

QString fmtNum(double val) {
    if (!std::isfinite(val))
        return QStringLiteral("NaN");
    const double av = std::fabs(val);
    if (std::fabs(val - std::round(val)) < 1e-9 && av < 1e12)
        return QString::number(qint64(std::llround(val)));
    return QString::number(val, 'f', av >= 100.0 ? 1 : (av >= 1.0 ? 2 : 4));
}

QString fmtBytes(qint64 bytes) {
    if (bytes >= 1024LL * 1024LL)
        return QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 1) + QStringLiteral(" MB");
    if (bytes >= 1024LL)
        return QString::number(double(bytes) / 1024.0, 'f', 1) + QStringLiteral(" KB");
    return QString::number(bytes) + QStringLiteral(" B");
}

} // namespace

class ResultProfileTableModel final : public QAbstractTableModel {
public:
    enum Col {
        ColIndex = 0,
        ColName,
        ColType,
        ColFillRate,
        ColDistinct,
        ColSparkline,
        ColMin,
        ColMax,
        ColQuality,
        ColCount
    };

    explicit ResultProfileTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setColumns(const QVector<quesail::ColumnProfile> &cols) {
        beginResetModel();
        cols_ = cols;
        endResetModel();
    }

    const QVector<quesail::ColumnProfile> &columns() const { return cols_; }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(cols_.size());
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : ColCount;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case ColIndex: return QStringLiteral("#");
        case ColName: return quesail::trText(QStringLiteral("字段"));
        case ColType: return quesail::trText(QStringLiteral("类型"));
        case ColFillRate: return quesail::trText(QStringLiteral("填充率"));
        case ColDistinct: return quesail::trText(QStringLiteral("去重"));
        case ColSparkline: return quesail::trText(QStringLiteral("分布"));
        case ColMin: return quesail::trText(QStringLiteral("最小值"));
        case ColMax: return quesail::trText(QStringLiteral("最大值"));
        case ColQuality: return quesail::trText(QStringLiteral("质量"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= int(cols_.size()))
            return {};
        const auto &c = cols_.at(index.row());
        const int col = index.column();

        if (role == Qt::TextAlignmentRole) {
            if (col == ColIndex || col == ColDistinct || col == ColFillRate)
                return int(Qt::AlignRight | Qt::AlignVCenter);
            return int(Qt::AlignLeft | Qt::AlignVCenter);
        }

        if (role == Qt::UserRole) {
            switch (col) {
            case ColIndex: return c.columnIndex;
            case ColName: return c.columnName.toLower();
            case ColType: return (c.declaredType.isEmpty() ? c.inferredKindLabel : c.declaredType).toLower();
            case ColFillRate: return c.fillRatePercent;
            case ColDistinct: return c.distinctCount;
            case ColSparkline: return c.cardinalityPercent;
            case ColMin: return c.minText;
            case ColMax: return c.maxText;
            case ColQuality: return int(c.maxSeverity) * 100 + int(c.qualityFlags.size());
            default: return {};
            }
        }

        if (col == ColFillRate) {
            if (role == kProfileFillRole) return c.fillRatePercent;
            if (role == kProfileEmptyRatioRole)
                return c.totalRows > 0 ? double(c.emptyStringCount + c.whitespaceOnlyCount) / double(c.totalRows) : 0.0;
            if (role == kProfileNullRatioRole)
                return c.totalRows > 0 ? double(c.nullCount) / double(c.totalRows) : 0.0;
        }
        if (col == ColSparkline && role == kProfileSparklineRole) {
            QVariantList bars;
            if (!c.histogram.isEmpty()) {
                for (const auto &b : c.histogram) bars.push_back(double(b.count));
            } else if (!c.temporalBuckets.isEmpty()) {
                for (const auto &b : c.temporalBuckets) bars.push_back(double(b.count));
            } else if (!c.topValues.isEmpty()) {
                const int take = qMin(int(c.topValues.size()), 10);
                for (int i = 0; i < take; ++i) bars.push_back(double(c.topValues.at(i).count));
            }
            return bars;
        }
        if (col == ColQuality) {
            if (role == kProfileQualitySeverityRole) return int(c.maxSeverity);
            if (role == kProfileQualityBadgeTextRole) {
                if (c.qualityFlags.isEmpty())
                    return quesail::trText(QStringLiteral("正常"));
                if (c.qualityFlags.size() == 1)
                    return c.qualityFlags.first().label;
                return quesail::trText(QStringLiteral("%1 项")).arg(c.qualityFlags.size());
            }
        }

        if (role == Qt::ToolTipRole) {
            QStringList tips;
            tips << QStringLiteral("%1 (%2)").arg(c.columnName, c.declaredType.isEmpty() ? c.inferredKindLabel : c.declaredType);
            tips << quesail::trText(QStringLiteral("填充率 %1% · NULL %2 · 去重 %3 (%4)"))
                        .arg(QString::number(c.fillRatePercent, 'f', 1))
                        .arg(c.nullCount)
                        .arg(c.distinctCount)
                        .arg(c.cardinalityTag);
            for (const auto &f : c.qualityFlags)
                tips << QStringLiteral("• %1: %2").arg(f.label, f.detail);
            return tips.join(QLatin1Char('\n'));
        }

        if (role == Qt::DisplayRole) {
            switch (col) {
            case ColIndex: return c.columnIndex + 1;
            case ColName: return c.columnName;
            case ColType: return c.declaredType.isEmpty() ? c.inferredKindLabel : c.declaredType;
            case ColFillRate: return QString::number(c.fillRatePercent, 'f', 1) + QLatin1Char('%');
            case ColDistinct:
                return QString::number(c.distinctCount) + (c.distinctApproximate ? QStringLiteral("+") : QString());
            case ColSparkline: return QString();
            case ColMin: return c.minText.left(32);
            case ColMax: return c.maxText.left(32);
            case ColQuality:
                return c.qualityFlags.isEmpty() ? quesail::trText(QStringLiteral("正常")) : c.qualityFlags.first().label;
            default: return {};
            }
        }
        return {};
    }

private:
    QVector<quesail::ColumnProfile> cols_;
};

class ResultProfileFilterProxy final : public QSortFilterProxyModel {
public:
    explicit ResultProfileFilterProxy(QObject *parent = nullptr) : QSortFilterProxyModel(parent) {
        setSortRole(Qt::UserRole);
        setDynamicSortFilter(true);
    }

    void setCriteria(const QString &query, const QString &qualityKey) {
        query_ = query.trimmed().toLower();
        qualityKey_ = qualityKey;
        invalidateFilter();
    }

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &) const override {
        const auto *tm = static_cast<const ResultProfileTableModel *>(sourceModel());
        if (!tm || sourceRow < 0 || sourceRow >= int(tm->columns().size()))
            return false;
        const auto &c = tm->columns().at(sourceRow);
        if (!query_.isEmpty()) {
            const bool nameMatch = c.columnName.toLower().contains(query_);
            const bool typeMatch = c.declaredType.toLower().contains(query_) ||
                                   c.inferredKindLabel.toLower().contains(query_);
            if (!nameMatch && !typeMatch)
                return false;
        }
        if (qualityKey_ == QLatin1String("high_null"))
            return c.nullRatePercent > 50.0;
        if (qualityKey_ == QLatin1String("outliers"))
            return (c.lowOutlierCount + c.highOutlierCount) > 0;
        if (qualityKey_ == QLatin1String("empty_ws"))
            return (c.emptyStringCount + c.whitespaceOnlyCount + c.leadingTrailingSpaceCount + c.invisibleCharCount) > 0;
        if (qualityKey_ == QLatin1String("const_empty"))
            return c.nonNullCount == 0 || c.distinctCount <= 1;
        if (qualityKey_ == QLatin1String("high_card"))
            return c.cardinalityPercent >= 80.0 && c.nonNullCount > 1;
        return true;
    }

private:
    QString query_;
    QString qualityKey_ = QStringLiteral("all");
};

ResultProfileWidget::ResultProfileWidget(Config config, QWidget *parent)
    : QWidget(parent), config_(std::move(config)) {
    setObjectName(QStringLiteral("resultProfileWidget"));
    QSettings settings;
    headerMiniBarEnabled_ = settings.value(QLatin1String(kHeaderMiniBarSettingKey), false).toBool();
    buildUi();
    updateScopeOptions();
    refreshThemeStyles();
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
}

ResultProfileWidget::~ResultProfileWidget() {
    cancelRunning();
}

void ResultProfileWidget::setConfig(Config config) {
    config_ = std::move(config);
    updateScopeOptions();
}

void ResultProfileWidget::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 4, 6, 6);
    root->setSpacing(4);

    // Toolbar
    auto *toolbar = new QWidget(this);
    toolbar->setObjectName(QStringLiteral("resultProfileToolbar"));
    auto *tb = new QHBoxLayout(toolbar);
    tb->setContentsMargins(0, 0, 0, 0);
    tb->setSpacing(4);

    scopeSelect_ = new Select(toolbar);
    scopeSelect_->setObjectName(QStringLiteral("resultProfileScopeSelect"));
    scopeSelect_->setMinimumWidth(148);
    tb->addWidget(scopeSelect_);

    searchInput_ = new TextInput(toolbar);
    searchInput_->setObjectName(QStringLiteral("resultProfileSearchInput"));
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索字段名或类型")));
    searchInput_->setClearButtonEnabled(true);
    searchInput_->setMinimumWidth(140);
    tb->addWidget(searchInput_, 1);

    if (config_.allowHeaderMiniBarToggle) {
        miniBarBtn_ = new Button(quesail::trText(QStringLiteral("表头微条")),
                                 QStringLiteral("resultProfileMiniBarToggle"),
                                 QuickActionIcon::Columns, toolbar);
        miniBarBtn_->setCheckable(true);
        miniBarBtn_->setChecked(headerMiniBarEnabled_);
        miniBarBtn_->setToolTip(quesail::trText(QStringLiteral("在表格列头底部显示微型填充率与质量状态条")));
        tb->addWidget(miniBarBtn_);
        connect(miniBarBtn_, &QToolButton::toggled, this, [this](bool on) {
            setHeaderMiniBarEnabled(on);
        });
    }

    autoRefreshBtn_ = new Button(quesail::trText(QStringLiteral("自动刷新")),
                                 QStringLiteral("resultProfileAutoRefresh"),
                                 QuickActionIcon::Refresh, toolbar);
    autoRefreshBtn_->setCheckable(true);
    autoRefreshBtn_->setToolTip(quesail::trText(QStringLiteral("结果集更新后自动重新统计")));
    tb->addWidget(autoRefreshBtn_);
    connect(autoRefreshBtn_, &QToolButton::toggled, this, [this](bool on) {
        autoRefresh_ = on;
        if (on && stale_)
            refreshNow();
    });

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")),
                             QStringLiteral("resultProfileRefreshBtn"),
                             QuickActionIcon::Refresh, toolbar);
    tb->addWidget(refreshBtn_);
    connect(refreshBtn_, &QToolButton::clicked, this, [this] { refreshNow(); });

    stopBtn_ = new Button(quesail::trText(QStringLiteral("停止")),
                          QStringLiteral("resultProfileStopBtn"),
                          QuickActionIcon::Stop, toolbar);
    stopBtn_->hide();
    tb->addWidget(stopBtn_);
    connect(stopBtn_, &QToolButton::clicked, this, [this] { cancelRunning(); });

    exportBtn_ = new Button(quesail::trText(QStringLiteral("导出")),
                            QStringLiteral("resultProfileExportBtn"),
                            QuickActionIcon::Export, toolbar);
    exportBtn_->setPopupMode(QToolButton::InstantPopup);
    auto *exportMenu = new ContextMenu(exportBtn_);
    addIconAction(*exportMenu, QuickActionIcon::Document, quesail::trText(QStringLiteral("导出 Markdown 报告")), this, [this] { triggerExport(QStringLiteral("md")); });
    addIconAction(*exportMenu, QuickActionIcon::Tables, quesail::trText(QStringLiteral("导出 CSV 汇总")), this, [this] { triggerExport(QStringLiteral("csv")); });
    addIconAction(*exportMenu, QuickActionIcon::Outline, quesail::trText(QStringLiteral("导出 JSON")), this, [this] { triggerExport(QStringLiteral("json")); });
    exportMenu->addSeparator();
    addIconAction(*exportMenu, QuickActionIcon::Copy, quesail::trText(QStringLiteral("复制摘要")), this, [this] { copySummary(); });
    exportBtn_->setMenu(exportMenu);
    tb->addWidget(exportBtn_);

    aiBtn_ = new Button(quesail::trText(QStringLiteral("AI 诊断")),
                        QStringLiteral("resultProfileAiBtn"),
                        QuickActionIcon::Debug, toolbar);
    aiBtn_->setToolTip(quesail::trText(QStringLiteral("将结构化剖析摘要发送给 AI 助手，获取数据质量与建索引建议")));
    tb->addWidget(aiBtn_);
    connect(aiBtn_, &QToolButton::clicked, this, [this] { sendToAi(); });

    if (config_.showLayoutToggle) {
        splitToggleBtn_ = new Button(quesail::trText(QStringLiteral("分屏")),
                                     QStringLiteral("resultProfileSplitToggle"),
                                     QuickActionIcon::LayoutBeside, toolbar);
        splitToggleBtn_->setCheckable(true);
        splitToggleBtn_->setChecked(true);
        splitToggleBtn_->setToolTip(quesail::trText(QStringLiteral("在网格与剖析分屏 / 剖析全宽之间切换")));
        tb->addWidget(splitToggleBtn_);
        connect(splitToggleBtn_, &QToolButton::toggled, this, &ResultProfileWidget::splitModeToggled);
    }

    if (config_.showCloseButton) {
        closeBtn_ = new Button(quesail::trText(QStringLiteral("关闭")),
                               QStringLiteral("resultProfileCloseBtn"),
                               QuickActionIcon::Close, toolbar);
        tb->addWidget(closeBtn_);
        connect(closeBtn_, &QToolButton::clicked, this, &ResultProfileWidget::closeRequested);
    }
    root->addWidget(toolbar);

    // Quality filter pills
    pillBar_ = new QWidget(this);
    pillBar_->setObjectName(QStringLiteral("resultProfilePillBar"));
    auto *pb = new QHBoxLayout(pillBar_);
    pb->setContentsMargins(0, 0, 0, 0);
    pb->setSpacing(4);
    const QList<QPair<QString, QString>> pills = {
        {QStringLiteral("all"), quesail::trText(QStringLiteral("全部"))},
        {QStringLiteral("high_null"), quesail::trText(QStringLiteral("高空值"))},
        {QStringLiteral("outliers"), quesail::trText(QStringLiteral("异常值"))},
        {QStringLiteral("empty_ws"), quesail::trText(QStringLiteral("空串/空白"))},
        {QStringLiteral("const_empty"), quesail::trText(QStringLiteral("常量/全空"))},
        {QStringLiteral("high_card"), quesail::trText(QStringLiteral("高基数"))},
    };
    for (const auto &pair : pills) {
        auto *btn = new QToolButton(pillBar_);
        btn->setObjectName(QStringLiteral("resultProfilePill_%1").arg(pair.first));
        btn->setText(pair.second);
        btn->setCheckable(true);
        btn->setAutoExclusive(true);
        if (pair.first == QLatin1String("all"))
            btn->setChecked(true);
        btn->setProperty("filterKey", pair.first);
        connect(btn, &QToolButton::clicked, this, [this, key = pair.first] {
            setQualityFilter(key);
        });
        pb->addWidget(btn);
        qualityPills_.push_back({pair.first, btn});
    }
    pb->addStretch();
    statusLabel_ = new QLabel(pillBar_);
    statusLabel_->setObjectName(QStringLiteral("resultProfileStatusLabel"));
    statusLabel_->setTextFormat(Qt::PlainText);
    pb->addWidget(statusLabel_);
    root->addWidget(pillBar_);

    // Stale banner
    staleBanner_ = new QWidget(this);
    staleBanner_->setObjectName(QStringLiteral("resultProfileStaleBanner"));
    auto *sb = new QHBoxLayout(staleBanner_);
    sb->setContentsMargins(8, 3, 8, 3);
    sb->setSpacing(8);
    staleLabel_ = new QLabel(quesail::trText(QStringLiteral("结果集已更新，当前剖析统计可能已过期")), staleBanner_);
    sb->addWidget(staleLabel_, 1);
    staleRefreshBtn_ = new Button(quesail::trText(QStringLiteral("立即刷新")),
                                  QStringLiteral("resultProfileStaleRefresh"),
                                  QuickActionIcon::Refresh, staleBanner_);
    connect(staleRefreshBtn_, &QToolButton::clicked, this, [this] { refreshNow(); });
    sb->addWidget(staleRefreshBtn_);
    staleBanner_->hide();
    root->addWidget(staleBanner_);

    // KPI bar
    kpiBar_ = new QWidget(this);
    kpiBar_->setObjectName(QStringLiteral("resultProfileKpiBar"));
    auto *kb = new QHBoxLayout(kpiBar_);
    kb->setContentsMargins(8, 4, 8, 4);
    kb->setSpacing(14);
    auto makeKpi = [&](const char *name) {
        auto *lbl = new QLabel(kpiBar_);
        lbl->setObjectName(QLatin1String(name));
        lbl->setTextFormat(Qt::PlainText);
        kb->addWidget(lbl);
        return lbl;
    };
    kpiRows_ = makeKpi("resultProfileKpiRows");
    kpiCols_ = makeKpi("resultProfileKpiCols");
    kpiFill_ = makeKpi("resultProfileKpiFill");
    kpiAlerts_ = makeKpi("resultProfileKpiAlerts");
    kpiTime_ = makeKpi("resultProfileKpiTime");
    kb->addStretch();
    root->addWidget(kpiBar_);

    // Main master-detail splitter
    splitter_ = new QSplitter(Qt::Horizontal, this);
    splitter_->setObjectName(QStringLiteral("resultProfileSplitter"));
    splitter_->setChildrenCollapsible(false);

    overviewTable_ = new QTableView(splitter_);
    overviewTable_->setObjectName(QStringLiteral("resultProfileOverviewTable"));
    overviewTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    overviewTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    overviewTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    overviewTable_->setAlternatingRowColors(true);
    overviewTable_->setSortingEnabled(true);
    overviewTable_->verticalHeader()->setVisible(false);
    overviewTable_->verticalHeader()->setDefaultSectionSize(28);
    overviewTable_->horizontalHeader()->setStretchLastSection(false);
    overviewTable_->horizontalHeader()->setHighlightSections(false);

    tableModel_ = new ResultProfileTableModel(overviewTable_);
    proxyModel_ = new ResultProfileFilterProxy(overviewTable_);
    proxyModel_->setSourceModel(tableModel_);
    overviewTable_->setModel(proxyModel_);
    auto *delegate = new ResultProfileOverviewDelegate(overviewTable_);
    delegate->setSemanticColumns(ResultProfileTableModel::ColFillRate,
                                 ResultProfileTableModel::ColSparkline,
                                 ResultProfileTableModel::ColQuality);
    overviewTable_->setItemDelegate(delegate);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColIndex, 36);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColName, 140);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColType, 92);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColFillRate, 130);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColDistinct, 72);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColSparkline, 86);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColMin, 96);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColMax, 96);
    overviewTable_->setColumnWidth(ResultProfileTableModel::ColQuality, 84);
    splitter_->addWidget(overviewTable_);

    // Right Detail ScrollArea
    auto *scroll = new QScrollArea(splitter_);
    scroll->setObjectName(QStringLiteral("resultProfileDetailScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    detailPanel_ = new QWidget(scroll);
    detailPanel_->setObjectName(QStringLiteral("resultProfileDetailPanel"));
    auto *dl = new QVBoxLayout(detailPanel_);
    dl->setContentsMargins(10, 8, 10, 8);
    dl->setSpacing(6);

    detailTitle_ = new QLabel(quesail::trText(QStringLiteral("请选择左侧字段查看详情")), detailPanel_);
    detailTitle_->setObjectName(QStringLiteral("resultProfileDetailTitle"));
    detailTitle_->setProperty("i18nSkip", true);
    applyRelativeFont(detailTitle_, 2, true);
    dl->addWidget(detailTitle_);

    detailMeta_ = new QLabel(detailPanel_);
    detailMeta_->setObjectName(QStringLiteral("resultProfileDetailMeta"));
    detailMeta_->setWordWrap(true);
    dl->addWidget(detailMeta_);

    detailFlags_ = new QLabel(detailPanel_);
    detailFlags_->setObjectName(QStringLiteral("resultProfileDetailFlags"));
    detailFlags_->setWordWrap(true);
    detailFlags_->hide();
    dl->addWidget(detailFlags_);

    detailMetrics_ = new QLabel(detailPanel_);
    detailMetrics_->setObjectName(QStringLiteral("resultProfileDetailMetrics"));
    detailMetrics_->setTextFormat(Qt::PlainText);
    detailMetrics_->setWordWrap(true);
    detailMetrics_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    dl->addWidget(detailMetrics_);

    // Chart mode toggle row
    auto *chartHdr = new QHBoxLayout;
    chartHdr->setSpacing(4);
    auto *chartLbl = new QLabel(quesail::trText(QStringLiteral("值分布")), detailPanel_);
    applyRelativeFont(chartLbl, 0, true);
    chartHdr->addWidget(chartLbl);
    chartHdr->addStretch();
    modeHistBtn_ = new QToolButton(detailPanel_);
    modeHistBtn_->setText(quesail::trText(QStringLiteral("直方图")));
    modeHistBtn_->setCheckable(true);
    modeHistBtn_->setAutoExclusive(true);
    modeHistBtn_->setChecked(true);
    modeTopBtn_ = new QToolButton(detailPanel_);
    modeTopBtn_->setText(quesail::trText(QStringLiteral("Top 值")));
    modeTopBtn_->setCheckable(true);
    modeTopBtn_->setAutoExclusive(true);
    chartHdr->addWidget(modeHistBtn_);
    chartHdr->addWidget(modeTopBtn_);
    dl->addLayout(chartHdr);

    distCanvas_ = new ResultProfileDistributionCanvas(detailPanel_);
    dl->addWidget(distCanvas_);

    topTable_ = new QTableWidget(0, 3, detailPanel_);
    topTable_->setObjectName(QStringLiteral("resultProfileTopValuesTable"));
    topTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("值")),
        quesail::trText(QStringLiteral("数量")),
        quesail::trText(QStringLiteral("占比"))
    });
    topTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    topTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    topTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    topTable_->verticalHeader()->setVisible(false);
    topTable_->horizontalHeader()->setStretchLastSection(true);
    topTable_->setColumnWidth(0, 180);
    topTable_->setColumnWidth(1, 70);
    topTable_->setMinimumHeight(140);
    dl->addWidget(topTable_, 1);

    // Quick actions row
    auto *actRow = new QHBoxLayout;
    actRow->setSpacing(4);
    actFilterVal_ = new Button(quesail::trText(QStringLiteral("按值筛选")),
                               QStringLiteral("resultProfileFilterValBtn"),
                               QuickActionIcon::Filter, detailPanel_);
    actFilterNull_ = new Button(quesail::trText(QStringLiteral("筛 NULL")),
                                QStringLiteral("resultProfileFilterNullBtn"),
                                QuickActionIcon::Filter, detailPanel_);
    actFilterEmpty_ = new Button(quesail::trText(QStringLiteral("筛空串")),
                                 QStringLiteral("resultProfileFilterEmptyBtn"),
                                 QuickActionIcon::Filter, detailPanel_);
    actFilterOutlier_ = new Button(quesail::trText(QStringLiteral("筛异常值")),
                                   QStringLiteral("resultProfileFilterOutlierBtn"),
                                   QuickActionIcon::Filter, detailPanel_);
    actLocateCol_ = new Button(quesail::trText(QStringLiteral("定位列")),
                               QStringLiteral("resultProfileLocateColBtn"),
                               QuickActionIcon::Locate, detailPanel_);
    actExactTop_ = new Button(quesail::trText(QStringLiteral("精确 Top-N")),
                              QStringLiteral("resultProfileExactTopBtn"),
                              QuickActionIcon::Database, detailPanel_);
    actSqlBtn_ = new Button(quesail::trText(QStringLiteral("分析 SQL")),
                            QStringLiteral("resultProfileSqlBtn"),
                            QuickActionIcon::Copy, detailPanel_);
    actSqlBtn_->setPopupMode(QToolButton::InstantPopup);
    auto *sqlMenu = new ContextMenu(actSqlBtn_);
    addIconAction(*sqlMenu, QuickActionIcon::Copy, quesail::trText(QStringLiteral("复制分析 SQL")), this, [this] { openGeneratedAnalysisSql(true); });
    addIconAction(*sqlMenu, QuickActionIcon::NewQuery, quesail::trText(QStringLiteral("在查询编辑器打开")), this, [this] { openGeneratedAnalysisSql(false); });
    actSqlBtn_->setMenu(sqlMenu);

    for (auto *b : {static_cast<QWidget *>(actFilterVal_), static_cast<QWidget *>(actFilterNull_),
                    static_cast<QWidget *>(actFilterEmpty_), static_cast<QWidget *>(actFilterOutlier_),
                    static_cast<QWidget *>(actLocateCol_), static_cast<QWidget *>(actExactTop_),
                    static_cast<QWidget *>(actSqlBtn_)}) {
        actRow->addWidget(b);
    }
    actRow->addStretch();
    dl->addLayout(actRow);

    scroll->setWidget(detailPanel_);
    splitter_->addWidget(scroll);
    splitter_->setStretchFactor(0, 3);
    splitter_->setStretchFactor(1, 2);
    root->addWidget(splitter_, 1);

    // Connections
    connect(scopeSelect_, QOverload<int>::of(&QComboBox::activated), this, [this] {
        refreshNow();
    });
    connect(searchInput_, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (proxyModel_)
            proxyModel_->setCriteria(text, currentQualityFilter_);
    });
    connect(overviewTable_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &cur, const QModelIndex &) {
                if (!cur.isValid() || !proxyModel_) return;
                const QModelIndex src = proxyModel_->mapToSource(cur);
                if (src.isValid() && src.row() >= 0 && src.row() < int(report_.columns.size()))
                    updateDetailPanel(report_.columns.at(src.row()).columnIndex);
            });
    connect(overviewTable_, &QTableView::doubleClicked, this, [this](const QModelIndex &idx) {
        if (!idx.isValid() || !proxyModel_) return;
        const QModelIndex src = proxyModel_->mapToSource(idx);
        if (src.isValid() && src.row() >= 0 && src.row() < int(report_.columns.size()) && config_.onLocateColumn)
            config_.onLocateColumn(report_.columns.at(src.row()).columnIndex);
    });
    connect(modeHistBtn_, &QToolButton::clicked, this, [this] {
        chartPrefersTopValues_ = false;
        if (const auto *c = currentColumnProfile())
            distCanvas_->setColumnProfile(*c, ResultProfileDistributionCanvas::Mode::Histogram);
    });
    connect(modeTopBtn_, &QToolButton::clicked, this, [this] {
        chartPrefersTopValues_ = true;
        if (const auto *c = currentColumnProfile())
            distCanvas_->setColumnProfile(*c, ResultProfileDistributionCanvas::Mode::TopValues);
    });
    connect(distCanvas_, &ResultProfileDistributionCanvas::barClicked, this, [this](int barIndex) {
        const auto *c = currentColumnProfile();
        if (!c || !config_.onFilterColumn) return;
        if (distCanvas_->activeMode() == ResultProfileDistributionCanvas::Mode::TopValues &&
            barIndex >= 0 && barIndex < int(c->topValues.size())) {
            const auto &tv = c->topValues.at(barIndex);
            config_.onFilterColumn(c->columnIndex,
                                   tv.isNull ? ResultModel::FilterOperator::IsNull : ResultModel::FilterOperator::Equals,
                                   tv.isNull ? QString() : tv.displayValue);
        }
    });
    connect(topTable_, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        emitFilterForSelectedTopValue();
    });
    connect(actFilterVal_, &QToolButton::clicked, this, [this] { emitFilterForSelectedTopValue(); });
    connect(actFilterNull_, &QToolButton::clicked, this, [this] {
        if (const auto *c = currentColumnProfile(); c && config_.onFilterColumn)
            config_.onFilterColumn(c->columnIndex, ResultModel::FilterOperator::IsNull, QString());
    });
    connect(actFilterEmpty_, &QToolButton::clicked, this, [this] {
        if (const auto *c = currentColumnProfile(); c && config_.onFilterColumn)
            config_.onFilterColumn(c->columnIndex, ResultModel::FilterOperator::Equals, QString());
    });
    connect(actFilterOutlier_, &QToolButton::clicked, this, [this] {
        if (const auto *c = currentColumnProfile(); c && config_.onFilterColumn && c->hasQuantiles) {
            if (c->highOutlierCount >= c->lowOutlierCount)
                config_.onFilterColumn(c->columnIndex, ResultModel::FilterOperator::Greater, fmtNum(c->outlierUpperFence));
            else
                config_.onFilterColumn(c->columnIndex, ResultModel::FilterOperator::Less, fmtNum(c->outlierLowerFence));
        }
    });
    connect(actLocateCol_, &QToolButton::clicked, this, [this] {
        if (const auto *c = currentColumnProfile(); c && config_.onLocateColumn)
            config_.onLocateColumn(c->columnIndex);
    });
    connect(actExactTop_, &QToolButton::clicked, this, [this] { fetchExactTopValuesForCurrentColumn(); });

    updateKpiBar();
    updateQualityPillCounts();
}

void ResultProfileWidget::refreshThemeStyles() {
    if (property("_quesailRefreshingTheme").toBool())
        return;
    setProperty("_quesailRefreshingTheme", true);
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "#resultProfileKpiBar, #resultProfileStaleBanner {"
        "  background: %1; border: 1px solid %2; border-radius: 3px; }"
        "#resultProfileDetailPanel { background: %3; }"
        "#resultProfileStatusLabel { color: %4; }"
        "#resultProfileDetailMeta { color: %5; }"
        "#resultProfileDetailFlags { color: %6; }")
                      .arg(c.bgSubtle, c.borderSubtle, c.bgSurface, c.textMuted, c.textSecondary, c.warning));
    setProperty("_quesailRefreshingTheme", false);
    if (distCanvas_)
        distCanvas_->update();
    if (overviewTable_ && overviewTable_->viewport())
        overviewTable_->viewport()->update();
}

void ResultProfileWidget::updateScopeOptions() {
    if (!scopeSelect_)
        return;
    const QSignalBlocker b(scopeSelect_);
    const int prevData = scopeSelect_->currentData().toInt();
    scopeSelect_->clear();
    scopeSelect_->addItem(quesail::trText(QStringLiteral("当前筛选视图")), int(ScopeMode::FilteredCache));
    if (config_.supportsFullCacheScope)
        scopeSelect_->addItem(quesail::trText(QStringLiteral("完整缓存结果")), int(ScopeMode::FullCache));
    const bool hasServer = config_.serverTargetProvider && config_.serverTargetProvider().has_value() &&
                           supportsServerSideDatasetProfiling(config_.serverTargetProvider()->driver);
    if (hasServer)
        scopeSelect_->addItem(quesail::trText(QStringLiteral("服务端精确统计")), int(ScopeMode::ServerExact));
    const int idx = scopeSelect_->findData(prevData);
    scopeSelect_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void ResultProfileWidget::setScopeMode(ScopeMode mode) {
    if (!scopeSelect_) return;
    const int idx = scopeSelect_->findData(int(mode));
    if (idx >= 0) {
        scopeSelect_->setCurrentIndex(idx);
        refreshNow();
    }
}

void ResultProfileWidget::setHeaderMiniBarEnabled(bool enabled) {
    headerMiniBarEnabled_ = enabled;
    if (miniBarBtn_ && miniBarBtn_->isChecked() != enabled) {
        const QSignalBlocker b(miniBarBtn_);
        miniBarBtn_->setChecked(enabled);
    }
    QSettings settings;
    settings.setValue(QLatin1String(kHeaderMiniBarSettingKey), enabled);
    if (config_.onHeaderMiniBarToggled)
        config_.onHeaderMiniBarToggled(enabled);
    if (enabled && !report_.columns.isEmpty() && config_.onReportReady)
        config_.onReportReady(report_);
}

void ResultProfileWidget::setQualityFilter(const QString &filterKey) {
    currentQualityFilter_ = filterKey.isEmpty() ? QStringLiteral("all") : filterKey;
    for (const auto &p : qualityPills_) {
        if (p.second && p.second->isChecked() != (p.first == currentQualityFilter_)) {
            const QSignalBlocker b(p.second);
            p.second->setChecked(p.first == currentQualityFilter_);
        }
    }
    if (proxyModel_)
        proxyModel_->setCriteria(searchInput_ ? searchInput_->text() : QString(), currentQualityFilter_);
}

void ResultProfileWidget::markStale() {
    stale_ = true;
    updateScopeOptions();
    if (autoRefresh_ && isVisible()) {
        refreshNow();
        return;
    }
    if (staleBanner_ && !report_.columns.isEmpty())
        staleBanner_->setVisible(true);
}

void ResultProfileWidget::cancelRunning() {
    gen_->fetch_add(1);
    if (activeCancel_) {
        activeCancel_->store(true);
        activeCancel_.reset();
    }
    if (activeServerCancel_) {
        auto fn = std::move(activeServerCancel_);
        activeServerCancel_ = nullptr;
        fn();
    }
    setBusyState(false, quesail::trText(QStringLiteral("已取消")));
}

void ResultProfileWidget::setBusyState(bool busy, const QString &status) {
    busy_ = busy;
    if (refreshBtn_) refreshBtn_->setEnabled(!busy);
    if (stopBtn_) stopBtn_->setVisible(busy);
    if (scopeSelect_) scopeSelect_->setEnabled(!busy);
    if (statusLabel_) statusLabel_->setText(status);
}

void ResultProfileWidget::refreshNow() {
    cancelRunning();
    stale_ = false;
    if (staleBanner_) staleBanner_->hide();
    updateScopeOptions();

    const auto mode = scopeSelect_
        ? static_cast<ScopeMode>(scopeSelect_->currentData().toInt())
        : ScopeMode::FilteredCache;
    if (mode == ScopeMode::ServerExact && config_.serverTargetProvider) {
        if (const auto target = config_.serverTargetProvider()) {
            startServerProfiling(*target);
            return;
        }
    }
    startClientProfiling(mode);
}

void ResultProfileWidget::startClientProfiling(ScopeMode scope) {
    if (!config_.dataProvider) {
        setBusyState(false, quesail::trText(QStringLiteral("无可用数据来源")));
        return;
    }
    quesail::QueryResult snapshot = config_.dataProvider(scope);
    if (snapshot.title.isEmpty())
        snapshot.title = config_.title;
    const quint64 myGen = gen_->fetch_add(1) + 1;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    activeCancel_ = cancel;
    setBusyState(true, quesail::trText(QStringLiteral("正在统计 %1 行…")).arg(snapshot.rows.size()));

    const QPointer<ResultProfileWidget> self(this);
    const auto genPtr = gen_;
    QThreadPool::globalInstance()->start([self, genPtr, myGen, cancel, snapshot = std::move(snapshot)] {
        quesail::DatasetProfileOptions opts;
        quesail::DatasetProfileReport rep = quesail::computeDatasetProfile(snapshot, opts, cancel);
        if (!self || genPtr->load() != myGen)
            return;
        QMetaObject::invokeMethod(self.data(), [self, myGen, genPtr, rep = std::move(rep)]() mutable {
            if (!self || genPtr->load() != myGen)
                return;
            self->activeCancel_.reset();
            self->finishReport(std::move(rep));
        }, Qt::QueuedConnection);
    });
}

void ResultProfileWidget::startServerProfiling(const quesail::ServerProfileTarget &target) {
    const auto host = findResultProfileWindowHost(this);
    std::optional<quesail::ConnectionProfile> prof = config_.profileProvider ? config_.profileProvider() : std::nullopt;
    if (!host || !host->executeSql || !prof) {
        setBusyState(false, quesail::trText(QStringLiteral("无法连接服务端统计通道，已回退到客户端统计")));
        startClientProfiling(ScopeMode::FullCache);
        return;
    }
    activeServerTarget_ = target;
    activeServerPlan_ = quesail::buildServerProfilePlan(target, 10);
    if (!activeServerPlan_.supported || activeServerPlan_.batches.isEmpty()) {
        setBusyState(false, activeServerPlan_.error);
        return;
    }
    // Seed report structure from current target columns so partial updates show nicely
    report_ = quesail::DatasetProfileReport{};
    report_.title = target.tableName.isEmpty() ? config_.title : target.tableName;
    report_.columnCount = int(target.columns.size());
    report_.serverExact = true;
    report_.scopeLabel = quesail::trText(QStringLiteral("服务端精确统计中…"));
    for (int i = 0; i < int(target.columns.size()); ++i) {
        quesail::ColumnProfile cp;
        cp.columnIndex = i;
        cp.columnName = target.columns.at(i);
        if (i < int(target.columnTypes.size()))
            cp.declaredType = target.columnTypes.at(i);
        cp.inferredKindLabel = quesail::trText(QStringLiteral("查询中"));
        report_.columns.push_back(cp);
    }
    setBusyState(true, quesail::trText(QStringLiteral("服务端统计批次 1/%1…")).arg(activeServerPlan_.batches.size()));
    runNextServerBatch(0);
}

void ResultProfileWidget::runNextServerBatch(int batchIdx) {
    if (batchIdx >= int(activeServerPlan_.batches.size())) {
        finishReport(std::move(report_));
        return;
    }
    const auto host = findResultProfileWindowHost(this);
    const auto prof = config_.profileProvider ? config_.profileProvider() : std::nullopt;
    if (!host || !host->executeSql || !prof || !activeServerTarget_) {
        setBusyState(false, quesail::trText(QStringLiteral("服务端连接已断开")));
        return;
    }
    const auto &batch = activeServerPlan_.batches.at(batchIdx);
    report_.executedSqls.push_back(batch.sql);
    const quint64 myGen = gen_->load();
    const auto genPtr = gen_;
    const QPointer<ResultProfileWidget> self(this);
    setBusyState(true, quesail::trText(QStringLiteral("服务端统计批次 %1/%2…"))
                           .arg(batchIdx + 1)
                           .arg(activeServerPlan_.batches.size()));
    activeServerCancel_ = host->executeSql(
        *prof,
        activeServerTarget_->database,
        activeServerTarget_->schema,
        batch.sql,
        [self, genPtr, myGen, batchIdx](const quesail::QueryResult &res, const QString &err) {
            if (!self || genPtr->load() != myGen)
                return;
            self->activeServerCancel_ = nullptr;
            if (!err.isEmpty()) {
                self->setBusyState(false, quesail::trText(QStringLiteral("服务端统计失败: %1")).arg(err));
                return;
            }
            if (batchIdx < int(self->activeServerPlan_.batches.size()))
                quesail::mergeServerProfileBatchResult(self->report_, self->activeServerPlan_.batches.at(batchIdx), res);
            self->runNextServerBatch(batchIdx + 1);
        });
}

void ResultProfileWidget::finishReport(quesail::DatasetProfileReport report) {
    report_ = std::move(report);
    if (report_.cancelled) {
        setBusyState(false, quesail::trText(QStringLiteral("已取消")));
        return;
    }
    tableModel_->setColumns(report_.columns);
    updateKpiBar();
    updateQualityPillCounts();
    setBusyState(false, report_.scopeLabel);
    if (config_.onReportReady)
        config_.onReportReady(report_);
    emit reportReady(report_);

    if (pendingFocusColumn_ >= 0) {
        const int target = pendingFocusColumn_;
        pendingFocusColumn_ = -1;
        focusColumn(target);
    } else if (!report_.columns.isEmpty()) {
        const int keep = (selectedColumnIndex_ >= 0 && selectedColumnIndex_ < int(report_.columns.size()))
            ? selectedColumnIndex_ : 0;
        focusColumn(keep);
    } else {
        distCanvas_->clear();
        topTable_->setRowCount(0);
    }
}

void ResultProfileWidget::focusColumn(int columnIndex) {
    if (report_.columns.isEmpty()) {
        pendingFocusColumn_ = columnIndex;
        return;
    }
    for (int r = 0; r < int(report_.columns.size()); ++r) {
        if (report_.columns.at(r).columnIndex == columnIndex) {
            const QModelIndex srcIdx = tableModel_->index(r, ResultProfileTableModel::ColName);
            const QModelIndex proxyIdx = proxyModel_->mapFromSource(srcIdx);
            if (proxyIdx.isValid()) {
                overviewTable_->setCurrentIndex(proxyIdx);
                overviewTable_->scrollTo(proxyIdx);
            }
            updateDetailPanel(columnIndex);
            return;
        }
    }
}

void ResultProfileWidget::updateKpiBar() {
    if (!kpiRows_) return;
    kpiRows_->setText(quesail::trText(QStringLiteral("行数: %1%2"))
                          .arg(report_.totalRows)
                          .arg(report_.truncated ? quesail::trText(QStringLiteral(" (截断)")) : QString()));
    kpiCols_->setText(quesail::trText(QStringLiteral("字段: %1")).arg(report_.columnCount));
    kpiFill_->setText(quesail::trText(QStringLiteral("平均填充率: %1%")).arg(QString::number(report_.avgFillRatePercent, 'f', 1)));
    kpiAlerts_->setText(quesail::trText(QStringLiteral("质量提示: %1")).arg(report_.alertColumnCount));
    kpiTime_->setText(quesail::trText(QStringLiteral("耗时: %1 ms")).arg(report_.elapsedMs));
}

void ResultProfileWidget::updateQualityPillCounts() {
    int highNull = 0, outliers = 0, emptyWs = 0, constEmpty = 0, highCard = 0;
    for (const auto &c : report_.columns) {
        if (c.nullRatePercent > 50.0) ++highNull;
        if (c.lowOutlierCount + c.highOutlierCount > 0) ++outliers;
        if (c.emptyStringCount + c.whitespaceOnlyCount + c.leadingTrailingSpaceCount + c.invisibleCharCount > 0) ++emptyWs;
        if (c.nonNullCount == 0 || c.distinctCount <= 1) ++constEmpty;
        if (c.cardinalityPercent >= 80.0 && c.nonNullCount > 1) ++highCard;
    }
    const auto countFor = [&](const QString &k) {
        if (k == QLatin1String("all")) return int(report_.columns.size());
        if (k == QLatin1String("high_null")) return highNull;
        if (k == QLatin1String("outliers")) return outliers;
        if (k == QLatin1String("empty_ws")) return emptyWs;
        if (k == QLatin1String("const_empty")) return constEmpty;
        if (k == QLatin1String("high_card")) return highCard;
        return 0;
    };
    const auto labelFor = [](const QString &k) {
        if (k == QLatin1String("all")) return quesail::trText(QStringLiteral("全部"));
        if (k == QLatin1String("high_null")) return quesail::trText(QStringLiteral("高空值"));
        if (k == QLatin1String("outliers")) return quesail::trText(QStringLiteral("异常值"));
        if (k == QLatin1String("empty_ws")) return quesail::trText(QStringLiteral("空串/空白"));
        if (k == QLatin1String("const_empty")) return quesail::trText(QStringLiteral("常量/全空"));
        if (k == QLatin1String("high_card")) return quesail::trText(QStringLiteral("高基数"));
        return k;
    };
    for (const auto &p : qualityPills_) {
        if (p.second)
            p.second->setText(QStringLiteral("%1 (%2)").arg(labelFor(p.first)).arg(countFor(p.first)));
    }
}

const quesail::ColumnProfile *ResultProfileWidget::currentColumnProfile() const {
    for (const auto &c : report_.columns) {
        if (c.columnIndex == selectedColumnIndex_)
            return &c;
    }
    return nullptr;
}

void ResultProfileWidget::updateDetailPanel(int sourceColumnIndex) {
    selectedColumnIndex_ = sourceColumnIndex;
    const auto *c = currentColumnProfile();
    if (!c)
        return;

    detailTitle_->setText(c->columnName);
    const QString typeStr = c->declaredType.isEmpty()
        ? c->inferredKindLabel
        : QStringLiteral("%1 · %2").arg(c->declaredType, c->inferredKindLabel);
    detailMeta_->setText(QStringLiteral("%1  |  %2").arg(typeStr, c->cardinalityTag));

    if (!c->qualityFlags.isEmpty()) {
        QStringList fl;
        for (const auto &f : c->qualityFlags)
            fl << QStringLiteral("• %1: %2").arg(f.label, f.detail);
        detailFlags_->setText(fl.join(QLatin1Char('\n')));
        detailFlags_->setVisible(true);
    } else {
        detailFlags_->hide();
    }

    QStringList lines;
    lines << quesail::trText(QStringLiteral("完整性: 有效 %1 · 空串/空白 %2 · NULL %3 (%4%)"))
                 .arg(c->validNonEmptyCount)
                 .arg(c->emptyStringCount + c->whitespaceOnlyCount)
                 .arg(c->nullCount)
                 .arg(QString::number(c->nullRatePercent, 'f', 1));
    lines << quesail::trText(QStringLiteral("基数: 去重 %1%2 (%3%) · 唯一 %4 · 重复 %5"))
                 .arg(c->distinctCount)
                 .arg(c->distinctApproximate ? QStringLiteral("+") : QString())
                 .arg(QString::number(c->cardinalityPercent, 'f', 1))
                 .arg(c->uniqueOnceCount)
                 .arg(c->duplicateCount);

    if (c->hasNumeric) {
        lines << quesail::trText(QStringLiteral("数值: Min %1 · Max %2 · Mean %3 · SD %4"))
                     .arg(fmtNum(c->minNum), fmtNum(c->maxNum), fmtNum(c->mean), fmtNum(c->stdDev));
        if (c->hasQuantiles) {
            lines << quesail::trText(QStringLiteral("分位: P05 %1 · Q1 %2 · P50 %3 · Q3 %4 · P95 %5"))
                         .arg(fmtNum(c->p05), fmtNum(c->q1), fmtNum(c->median), fmtNum(c->q3), fmtNum(c->p95));
        }
        if (c->hasNumericZeroNegStats) {
            lines << quesail::trText(QStringLiteral("符号: 零值 %1 · 负值 %2 · 正值 %3"))
                         .arg(c->zeroCount).arg(c->negativeCount).arg(c->positiveCount);
        }
        if (c->lowOutlierCount + c->highOutlierCount > 0 || c->zScoreOutlierCount > 0) {
            lines << quesail::trText(QStringLiteral("异常值: IQR %1 (低 %2 / 高 %3) · |z|>3: %4"))
                         .arg(c->lowOutlierCount + c->highOutlierCount)
                         .arg(c->lowOutlierCount).arg(c->highOutlierCount)
                         .arg(c->zScoreOutlierCount);
        }
    }
    if (c->hasTextLength) {
        lines << quesail::trText(QStringLiteral("长度: 最短 %1 · 平均 %2 · 最长 %3 字符"))
                     .arg(c->minLength)
                     .arg(QString::number(c->avgLength, 'f', 1))
                     .arg(c->maxLength);
    }
    if (!c->semanticPatterns.isEmpty()) {
        QStringList pats;
        for (int i = 0; i < qMin(int(c->semanticPatterns.size()), 4); ++i) {
            const auto &pm = c->semanticPatterns.at(i);
            pats << QStringLiteral("%1 %2%").arg(pm.label, QString::number(pm.percent, 'f', 0));
        }
        lines << quesail::trText(QStringLiteral("格式识别: %1")).arg(pats.join(QStringLiteral(" · ")));
    }
    if (c->hasTemporal) {
        lines << quesail::trText(QStringLiteral("时间范围: %1 → %2（跨度 %3）"))
                     .arg(c->minTemporalText, c->maxTemporalText, c->temporalSpanText);
    }
    if (c->inferredKind == quesail::ColumnProfileKind::Boolean) {
        lines << quesail::trText(QStringLiteral("布尔: true %1 · false %2")).arg(c->trueCount).arg(c->falseCount);
    }
    if (c->hasBinaryLength) {
        lines << quesail::trText(QStringLiteral("字节长度: 最小 %1 · 平均 %2 · 最大 %3"))
                     .arg(fmtBytes(c->minByteLength),
                          fmtBytes(qint64(c->avgByteLength)),
                          fmtBytes(c->maxByteLength));
    }
    detailMetrics_->setText(lines.join(QLatin1Char('\n')));

    // Distribution canvas
    const bool hasHist = !c->histogram.isEmpty() || !c->temporalBuckets.isEmpty();
    modeHistBtn_->setEnabled(hasHist);
    auto mode = ResultProfileDistributionCanvas::Mode::TopValues;
    if (hasHist && !chartPrefersTopValues_) {
        mode = !c->histogram.isEmpty()
            ? ResultProfileDistributionCanvas::Mode::Histogram
            : ResultProfileDistributionCanvas::Mode::Temporal;
        modeHistBtn_->setChecked(true);
    } else {
        modeTopBtn_->setChecked(true);
    }
    distCanvas_->setColumnProfile(*c, mode);
    populateTopValuesTable(*c);

    const bool canFilter = bool(config_.onFilterColumn);
    actFilterVal_->setEnabled(canFilter && !c->topValues.isEmpty());
    actFilterNull_->setEnabled(canFilter && c->nullCount > 0);
    actFilterEmpty_->setEnabled(canFilter && c->emptyStringCount > 0);
    actFilterOutlier_->setEnabled(canFilter && c->hasQuantiles && (c->lowOutlierCount + c->highOutlierCount) > 0);
    actLocateCol_->setEnabled(bool(config_.onLocateColumn));
    const bool canServer = config_.serverTargetProvider && config_.serverTargetProvider().has_value() &&
                           supportsServerSideDatasetProfiling(config_.serverTargetProvider()->driver);
    actExactTop_->setEnabled(canServer && !busy_);
    actSqlBtn_->setEnabled(canServer);
}

void ResultProfileWidget::populateTopValuesTable(const quesail::ColumnProfile &col) {
    QSignalBlocker b(topTable_);
    topTable_->setRowCount(int(col.topValues.size()));
    for (int i = 0; i < int(col.topValues.size()); ++i) {
        const auto &tv = col.topValues.at(i);
        auto *valItem = new QTableWidgetItem(tv.displayValue);
        valItem->setData(Qt::UserRole, tv.isNull);
        if (tv.isNull) {
            QFont f = valItem->font();
            f.setItalic(true);
            valItem->setFont(f);
        }
        auto *cntItem = new QTableWidgetItem(QString::number(tv.count));
        cntItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto *pctItem = new QTableWidgetItem(QString::number(tv.percent, 'f', 1) + QLatin1Char('%'));
        pctItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        topTable_->setItem(i, 0, valItem);
        topTable_->setItem(i, 1, cntItem);
        topTable_->setItem(i, 2, pctItem);
    }
}

void ResultProfileWidget::emitFilterForSelectedTopValue() {
    const auto *c = currentColumnProfile();
    if (!c || !config_.onFilterColumn || !topTable_)
        return;
    const int row = topTable_->currentRow();
    if (row < 0 || row >= int(c->topValues.size()))
        return;
    const auto &tv = c->topValues.at(row);
    config_.onFilterColumn(c->columnIndex,
                           tv.isNull ? ResultModel::FilterOperator::IsNull : ResultModel::FilterOperator::Equals,
                           tv.isNull ? QString() : tv.displayValue);
}

void ResultProfileWidget::fetchExactTopValuesForCurrentColumn() {
    const auto *c = currentColumnProfile();
    const auto host = findResultProfileWindowHost(this);
    const auto prof = config_.profileProvider ? config_.profileProvider() : std::nullopt;
    const auto target = config_.serverTargetProvider ? config_.serverTargetProvider() : std::nullopt;
    if (!c || !host || !host->executeSql || !prof || !target)
        return;
    const QString sql = quesail::buildServerColumnTopValuesSql(*target, c->columnIndex, 20);
    if (sql.isEmpty())
        return;
    const int colIdx = c->columnIndex;
    const qint64 totalRows = report_.totalRows;
    const QPointer<ResultProfileWidget> self(this);
    setBusyState(true, quesail::trText(QStringLiteral("正在查询 %1 的精确 Top-N…")).arg(c->columnName));
    activeServerCancel_ = host->executeSql(
        *prof, target->database, target->schema, sql,
        [self, colIdx, totalRows](const quesail::QueryResult &res, const QString &err) {
            if (!self) return;
            self->activeServerCancel_ = nullptr;
            if (!err.isEmpty()) {
                self->setBusyState(false, quesail::trText(QStringLiteral("Top-N 查询失败: %1")).arg(err));
                return;
            }
            const auto tops = quesail::parseServerColumnTopValuesResult(res, totalRows);
            for (auto &col : self->report_.columns) {
                if (col.columnIndex == colIdx) {
                    col.topValues = tops;
                    col.sourceIsServerExact = true;
                    break;
                }
            }
            self->setBusyState(false, quesail::trText(QStringLiteral("已获取服务端精确 Top-N")));
            self->updateDetailPanel(colIdx);
        });
}

void ResultProfileWidget::openGeneratedAnalysisSql(bool copyOnly) {
    const auto *c = currentColumnProfile();
    const auto target = config_.serverTargetProvider ? config_.serverTargetProvider() : std::nullopt;
    if (!c || !target)
        return;
    const QString sql = quesail::buildColumnAnalysisSql(*target, *c);
    if (sql.isEmpty())
        return;
    if (copyOnly) {
        QApplication::clipboard()->setText(sql);
        if (statusLabel_) statusLabel_->setText(quesail::trText(QStringLiteral("已复制分析 SQL")));
        return;
    }
    if (config_.onOpenSql) {
        config_.onOpenSql(sql);
        return;
    }
    if (const auto host = findResultProfileWindowHost(this); host && host->openSqlInEditor)
        host->openSqlInEditor(sql, config_.profileProvider && config_.profileProvider() ? config_.profileProvider()->id : QString(), target->database, target->schema);
}

void ResultProfileWidget::sendToAi() {
    if (report_.columns.isEmpty())
        return;
    QString hint = report_.title;
    if (config_.serverTargetProvider) {
        if (const auto t = config_.serverTargetProvider()) {
            if (!t->tableName.isEmpty())
                hint = t->tableName;
            else if (!t->sourceSelectSql.isEmpty())
                hint = t->sourceSelectSql;
        }
    }
    const QString prompt = quesail::buildDatasetProfileAiPrompt(report_, hint);
    if (config_.onSendToAi) {
        config_.onSendToAi(prompt);
        return;
    }
    if (const auto host = findResultProfileWindowHost(this); host && host->sendPromptToAi)
        host->sendPromptToAi(prompt);
}

void ResultProfileWidget::triggerExport(const QString &format) {
    if (report_.columns.isEmpty())
        return;
    QString ext = QStringLiteral("md");
    QString filter = quesail::trText(QStringLiteral("Markdown 文件 (*.md)"));
    QString content;
    if (format == QLatin1String("csv")) {
        ext = QStringLiteral("csv");
        filter = quesail::trText(QStringLiteral("CSV 文件 (*.csv)"));
        content = quesail::exportDatasetProfileCsv(report_);
    } else if (format == QLatin1String("json")) {
        ext = QStringLiteral("json");
        filter = quesail::trText(QStringLiteral("JSON 文件 (*.json)"));
        content = quesail::exportDatasetProfileJson(report_);
    } else {
        content = quesail::exportDatasetProfileMarkdown(report_);
    }
    const QString base = report_.title.isEmpty() ? QStringLiteral("data_profile") : report_.title;
    const QString path = QFileDialog::getSaveFileName(this, quesail::trText(QStringLiteral("导出数据剖析报告")),
                                                      base + QLatin1Char('.') + ext, filter);
    if (path.isEmpty())
        return;
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QTextStream ts(&f);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        ts.setCodec("UTF-8");
#endif
        ts << content;
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已导出剖析报告")));
    }
}

void ResultProfileWidget::copySummary() {
    if (report_.columns.isEmpty())
        return;
    QApplication::clipboard()->setText(quesail::exportDatasetProfileMarkdown(report_));
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制 Markdown 摘要")));
}

void ResultProfileWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        refreshThemeStyles();
}

} // namespace quesail::ui
