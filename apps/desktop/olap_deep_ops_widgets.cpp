// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "olap_deep_ops_widgets.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QProgressBar>
#include <QScopeGuard>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kMaxDisplayRows = 200;

QFont monospaceUiFont(int deltaPx = 0) {
    QFontDatabase db;
    QFont f = db.systemFont(QFontDatabase::FixedFont);
    if (deltaPx != 0)
        f = adjustedFont(f, deltaPx, 9.0);
    return f;
}

class NumericSortItem final : public QTableWidgetItem {
public:
    NumericSortItem(const QString &text, double sortValue, Qt::Alignment align = Qt::AlignRight | Qt::AlignVCenter)
        : QTableWidgetItem(text) {
        setTextAlignment(align);
        setData(Qt::UserRole, sortValue);
    }

    bool operator<(const QTableWidgetItem &other) const override {
        const QVariant a = data(Qt::UserRole);
        const QVariant b = other.data(Qt::UserRole);
        if (a.isValid() && b.isValid())
            return a.toDouble() < b.toDouble();
        return QTableWidgetItem::operator<(other);
    }
};

QStringList splitCommaKeys(const QString &raw) {
    QStringList out;
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString t = parts.at(i).trimmed();
        if (!t.isEmpty())
            out.append(t);
    }
    return out;
}

void applyBadgeStyle(QLabel *badge, const QString &levelKey) {
    if (!badge)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    QString fg = c.textSecondary;
    QString bg = c.bgSubtle;
    QString border = c.border;
    if (levelKey == QStringLiteral("critical") || levelKey == QStringLiteral("FAILED")) {
        fg = c.danger;
        bg = c.badgeProdBg.isEmpty() ? c.bgSubtle : c.badgeProdBg;
        border = c.danger;
    } else if (levelKey == QStringLiteral("warn") || levelKey == QStringLiteral("PENDING")) {
        fg = c.warning;
        bg = c.badgeStagingBg.isEmpty() ? c.bgSubtle : c.badgeStagingBg;
        border = c.warning;
    } else if (levelKey == QStringLiteral("ok") || levelKey == QStringLiteral("FINISHED")) {
        fg = c.success;
        bg = c.badgeTestBg.isEmpty() ? c.bgSubtle : c.badgeTestBg;
        border = c.success;
    } else if (levelKey == QStringLiteral("RUNNING")) {
        fg = c.accent;
        bg = c.accentSoft.isEmpty() ? c.bgSubtle : c.accentSoft;
        border = c.accentBorder.isEmpty() ? c.accent : c.accentBorder;
    }
    badge->setStyleSheet(
        QStringLiteral("QLabel { color: %1; background: %2; border: 1px solid %3; "
                       "border-radius: 9px; padding: 1px 8px; }")
            .arg(fg, bg, border));
}

void applyBarStyle(QProgressBar *bar, const QString &toneKey) {
    if (!bar)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    QString chunk = c.accent;
    if (toneKey == QStringLiteral("critical"))
        chunk = c.danger;
    else if (toneKey == QStringLiteral("warn"))
        chunk = c.warning;
    else if (toneKey == QStringLiteral("ok"))
        chunk = c.success;
    bar->setStyleSheet(
        QStringLiteral("QProgressBar { background: %1; border: 1px solid %2; border-radius: 4px; "
                       "text-align: center; color: %3; min-height: 14px; max-height: 16px; } "
                       "QProgressBar::chunk { background: %4; border-radius: 3px; }")
            .arg(c.bgSubtle, c.border, c.textPrimary, chunk));
}

QFrame *makeKpiCard(const QString &title, QLabel **valueOut, QWidget *parent, QVector<QFrame *> &cards) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards.append(card);
    auto *lay = new QVBoxLayout(card);
    lay->setContentsMargins(12, 10, 12, 10);
    lay->setSpacing(4);
    auto *titleLabel = new QLabel(title, card);
    titleLabel->setProperty("muted", true);
    applyRelativeFont(titleLabel, -1, false);
    lay->addWidget(titleLabel);

    auto *valLabel = new QLabel(QStringLiteral("0"), card);
    valLabel->setProperty("i18nSkip", true);
    applyRelativeFont(valLabel, 4, true);
    lay->addWidget(valLabel);
    if (valueOut)
        *valueOut = valLabel;
    return card;
}

void populateEngineOptions(Select *select, bool includeImpala) {
    if (!select)
        return;
    select->addItem(QStringLiteral("Trino"), static_cast<int>(DatabaseKind::Trino));
    select->addItem(QStringLiteral("Presto"), static_cast<int>(DatabaseKind::PrestoSql));
    select->addItem(QStringLiteral("SparkSQL"), static_cast<int>(DatabaseKind::SparkSql));
    select->addItem(QStringLiteral("Hive"), static_cast<int>(DatabaseKind::Hive));
    if (includeImpala)
        select->addItem(QStringLiteral("Impala"), static_cast<int>(DatabaseKind::Impala));
    select->addItem(QStringLiteral("Snowflake"), static_cast<int>(DatabaseKind::Snowflake));
    select->addItem(QStringLiteral("BigQuery"), static_cast<int>(DatabaseKind::BigQuery));
    select->addItem(QStringLiteral("Redshift"), static_cast<int>(DatabaseKind::Redshift));
    select->addItem(QStringLiteral("SAP HANA"), static_cast<int>(DatabaseKind::SapHana));
    select->addItem(QStringLiteral("DB2"), static_cast<int>(DatabaseKind::Db2));
}

void selectEngineByKind(Select *select, DatabaseKind kind) {
    if (!select)
        return;
    const int target = static_cast<int>(kind);
    for (int i = 0; i < select->count(); ++i) {
        if (select->itemData(i).toInt() == target) {
            select->setCurrentIndex(i);
            return;
        }
    }
}

void addTreeNodesRecursive(QTreeWidgetItem *parentItem,
                           QTreeWidget *tree,
                           const QVector<DistPlanNode> &nodes,
                           int &count) {
    for (int i = 0; i < int(nodes.size()); ++i) {
        const DistPlanNode &n = nodes.at(i);
        ++count;
        const QString rowsStr = n.estimatedRows >= 0 ? QString::number(n.estimatedRows) : QStringLiteral("-");
        const QString bytesStr = n.estimatedBytes >= 0 ? formatOlapBytes(n.estimatedBytes) : QStringLiteral("-");
        const QString distStr = n.distribution.isEmpty() ? QStringLiteral("-") : n.distribution;
        const QStringList cols = QStringList{n.operatorName, rowsStr, bytesStr, distStr, n.detail};
        QTreeWidgetItem *item = parentItem ? new QTreeWidgetItem(parentItem, cols)
                                           : new QTreeWidgetItem(tree, cols);
        item->setExpanded(true);
        if (!n.children.isEmpty())
            addTreeNodesRecursive(item, tree, n.children, count);
    }
}

} // namespace

// ===========================================================================
// 1. OlapPartitionSkewWidget
// ===========================================================================

OlapPartitionSkewWidget::OlapPartitionSkewWidget(DatabaseKind kind, QWidget *parent)
    : QWidget(parent), kind_(kind) {
    setObjectName(QStringLiteral("olapPartitionSkewWidget"));
    buildUi();
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void OlapPartitionSkewWidget::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    // 4 KPI Cards
    auto *kpiRow = new QHBoxLayout();
    kpiRow->setSpacing(10);
    kpiRow->addWidget(makeKpiCard(trText(QStringLiteral("分区数")), &kpiCountVal_, this, cards_), 1);
    kpiRow->addWidget(makeKpiCard(trText(QStringLiteral("总容量")), &kpiBytesVal_, this, cards_), 1);
    kpiRow->addWidget(makeKpiCard(trText(QStringLiteral("最大倾斜比")), &kpiSkewVal_, this, cards_), 1);
    kpiRow->addWidget(makeKpiCard(trText(QStringLiteral("异常分区数")), &kpiWarnVal_, this, cards_), 1);
    root->addLayout(kpiRow);

    // Filter bar
    auto *bar = new QHBoxLayout();
    bar->setSpacing(8);
    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("olapSkewFilterInput"));
    filterInput_->setPlaceholderText(trText(QStringLiteral("按表名或分区筛选")));
    bar->addWidget(filterInput_, 1);

    onlyAnomaliesCheck_ = new CheckBox(trText(QStringLiteral("仅看异常")), this);
    onlyAnomaliesCheck_->setObjectName(QStringLiteral("olapSkewOnlyAnomaliesCheck"));
    bar->addWidget(onlyAnomaliesCheck_);

    copySqlBtn_ = new PushButton(trText(QStringLiteral("复制诊断 SQL")), this);
    copySqlBtn_->setObjectName(QStringLiteral("olapSkewCopySqlBtn"));
    bar->addWidget(copySqlBtn_);
    root->addLayout(bar);

    // Table
    table_ = new QTableWidget(0, 9, this);
    table_->setObjectName(QStringLiteral("olapSkewTable"));
    table_->setHorizontalHeaderLabels(QStringList{
        trText(QStringLiteral("表名")),
        trText(QStringLiteral("分区")),
        trText(QStringLiteral("行数")),
        trText(QStringLiteral("容量")),
        trText(QStringLiteral("容量占比")),
        trText(QStringLiteral("分片 / Tablet")),
        trText(QStringLiteral("倾斜比")),
        trText(QStringLiteral("健康等级")),
        trText(QStringLiteral("建议"))
    });
    table_->setAlternatingRowColors(true);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setShowGrid(false);
    table_->setSortingEnabled(true);
    table_->verticalHeader()->setVisible(false);
    table_->verticalHeader()->setDefaultSectionSize(30);
    table_->horizontalHeader()->setStretchLastSection(true);
    const QVector<int> widths{130, 120, 90, 90, 120, 95, 76, 80, 0};
    for (int i = 0; i < int(widths.size()); ++i) {
        if (widths.at(i) > 0)
            table_->setColumnWidth(i, widths.at(i));
    }
    root->addWidget(table_, 1);

    connect(filterInput_, &TextInput::textChanged, this, [this] { rebuildTable(); });
    connect(onlyAnomaliesCheck_, &CheckBox::toggled, this, [this] { rebuildTable(); });
    connect(copySqlBtn_, &PushButton::clicked, this, [this] {
        const QString sql = (kind_ == DatabaseKind::ClickHouse)
                                ? buildClickHousePartsHealthSql()
                                : buildDorisPartitionsHealthSql(QString());
        if (auto *cb = QApplication::clipboard())
            cb->setText(sql);
        emit copySqlRequested(sql);
    });
}

void OlapPartitionSkewWidget::setDatabaseKind(DatabaseKind kind) {
    kind_ = kind;
}

void OlapPartitionSkewWidget::setPartitionData(const QVector<OlapPartitionHealth> &raw) {
    analyzed_ = analyzeOlapPartitionSkew(raw);
    updateKpis();
    rebuildTable();
}

void OlapPartitionSkewWidget::setOnlyAnomalies(bool enabled) {
    if (onlyAnomaliesCheck_)
        onlyAnomaliesCheck_->setChecked(enabled);
}

int OlapPartitionSkewWidget::visibleRowCount() const {
    return table_ ? table_->rowCount() : 0;
}

int OlapPartitionSkewWidget::totalPartitionCount() const {
    return int(analyzed_.size());
}

double OlapPartitionSkewWidget::maxSkewRatio() const {
    double maxR = 0.0;
    for (int i = 0; i < int(analyzed_.size()); ++i)
        maxR = std::max(maxR, analyzed_.at(i).skewRatio);
    return maxR;
}

int OlapPartitionSkewWidget::warningPartitionCount() const {
    int count = 0;
    for (int i = 0; i < int(analyzed_.size()); ++i) {
        if (analyzed_.at(i).warningLevel != OlapHealthLevel::Ok)
            ++count;
    }
    return count;
}

void OlapPartitionSkewWidget::updateKpis() {
    qint64 totalBytes = 0;
    double maxR = 0.0;
    int warnCnt = 0;
    for (int i = 0; i < int(analyzed_.size()); ++i) {
        const auto &p = analyzed_.at(i);
        totalBytes += std::max<qint64>(0, p.bytes);
        maxR = std::max(maxR, p.skewRatio);
        if (p.warningLevel != OlapHealthLevel::Ok)
            ++warnCnt;
    }
    if (kpiCountVal_)
        kpiCountVal_->setText(QString::number(int(analyzed_.size())));
    if (kpiBytesVal_)
        kpiBytesVal_->setText(formatOlapBytes(totalBytes));
    if (kpiSkewVal_)
        kpiSkewVal_->setText(QStringLiteral("%1x").arg(QString::number(maxR, 'f', 2)));
    if (kpiWarnVal_)
        kpiWarnVal_->setText(QString::number(warnCnt));
}

void OlapPartitionSkewWidget::rebuildTable() {
    if (!table_)
        return;

    const QString needle = filterInput_ ? filterInput_->text().trimmed().toLower() : QString();
    const bool anomaliesOnly = onlyAnomaliesCheck_ && onlyAnomaliesCheck_->isChecked();

    qint64 maxBytes = 0;
    qint64 maxRows = 0;
    for (int i = 0; i < int(analyzed_.size()); ++i) {
        maxBytes = std::max(maxBytes, analyzed_.at(i).bytes);
        maxRows = std::max(maxRows, analyzed_.at(i).rows);
    }

    QVector<OlapPartitionHealth> filtered;
    for (int i = 0; i < int(analyzed_.size()); ++i) {
        const auto &p = analyzed_.at(i);
        if (anomaliesOnly && p.warningLevel == OlapHealthLevel::Ok)
            continue;
        if (!needle.isEmpty()
            && !p.table.toLower().contains(needle)
            && !p.partition.toLower().contains(needle)) {
            continue;
        }
        filtered.append(p);
        if (int(filtered.size()) >= kMaxDisplayRows)
            break;
    }

    const bool wasSorting = table_->isSortingEnabled();
    table_->setSortingEnabled(false);
    table_->setRowCount(int(filtered.size()));

    for (int r = 0; r < int(filtered.size()); ++r) {
        const auto &p = filtered.at(r);
        table_->setItem(r, 0, new QTableWidgetItem(p.table));
        table_->setItem(r, 1, new QTableWidgetItem(p.partition));
        table_->setItem(r, 2, new NumericSortItem(QString::number(p.rows), double(p.rows)));
        table_->setItem(r, 3, new NumericSortItem(formatOlapBytes(p.bytes), double(p.bytes)));

        const double denom = (maxBytes > 0) ? double(maxBytes) : double(std::max<qint64>(1, maxRows));
        const double numer = (maxBytes > 0) ? double(std::max<qint64>(0, p.bytes))
                                            : double(std::max<qint64>(0, p.rows));
        const int pct = std::max(0, std::min(100, int((numer * 100.0) / denom)));
        const QString tone = (p.warningLevel == OlapHealthLevel::Critical)
                                 ? QStringLiteral("critical")
                                 : (p.warningLevel == OlapHealthLevel::Warn ? QStringLiteral("warn")
                                                                            : QStringLiteral("ok"));

        auto *barHost = new QWidget(table_);
        auto *barLay = new QHBoxLayout(barHost);
        barLay->setContentsMargins(6, 4, 6, 4);
        auto *bar = new QProgressBar(barHost);
        bar->setRange(0, 100);
        bar->setValue(pct);
        bar->setFormat(QStringLiteral("%1%").arg(pct));
        bar->setProperty("toneKey", tone);
        applyBarStyle(bar, tone);
        barLay->addWidget(bar);
        table_->setCellWidget(r, 4, barHost);
        table_->setItem(r, 4, new NumericSortItem(QString(), double(pct)));

        table_->setItem(r, 5, new NumericSortItem(QString::number(p.partsOrTablets), double(p.partsOrTablets)));
        table_->setItem(r, 6, new NumericSortItem(QStringLiteral("%1x").arg(QString::number(p.skewRatio, 'f', 2)), p.skewRatio));

        auto *badgeHost = new QWidget(table_);
        auto *badgeLay = new QHBoxLayout(badgeHost);
        badgeLay->setContentsMargins(4, 2, 4, 2);
        badgeLay->setAlignment(Qt::AlignCenter);
        auto *badge = new QLabel(olapHealthLevelLabel(p.warningLevel), badgeHost);
        badge->setProperty("toneKey", tone);
        badge->setAlignment(Qt::AlignCenter);
        applyBadgeStyle(badge, tone);
        badgeLay->addWidget(badge);
        table_->setCellWidget(r, 7, badgeHost);
        table_->setItem(r, 7, new NumericSortItem(QString(), double(static_cast<int>(p.warningLevel))));

        table_->setItem(r, 8, new QTableWidgetItem(p.recommendation));
    }

    table_->setSortingEnabled(wasSorting);
}

void OlapPartitionSkewWidget::styleCellWidgets() {
    if (!table_)
        return;
    for (int r = 0; r < table_->rowCount(); ++r) {
        if (QWidget *barHost = table_->cellWidget(r, 4)) {
            if (auto *bar = barHost->findChild<QProgressBar *>())
                applyBarStyle(bar, bar->property("toneKey").toString());
        }
        if (QWidget *badgeHost = table_->cellWidget(r, 7)) {
            if (auto *badge = badgeHost->findChild<QLabel *>())
                applyBadgeStyle(badge, badge->property("toneKey").toString());
        }
    }
}

void OlapPartitionSkewWidget::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    for (int i = 0; i < int(cards_.size()); ++i)
        styleCardPanel(cards_.at(i));
    styleCellWidgets();
}

// ===========================================================================
// 2. OlapLoadJobMonitorWidget
// ===========================================================================

OlapLoadJobMonitorWidget::OlapLoadJobMonitorWidget(DatabaseKind kind, QWidget *parent)
    : QWidget(parent), kind_(kind) {
    setObjectName(QStringLiteral("olapLoadJobMonitorWidget"));
    buildUi();
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void OlapLoadJobMonitorWidget::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    auto *bar = new QHBoxLayout();
    bar->setSpacing(8);

    stateFilter_ = new Select(this);
    stateFilter_->setObjectName(QStringLiteral("olapLoadStateFilter"));
    stateFilter_->addItem(trText(QStringLiteral("全部")), QStringLiteral("ALL"));
    stateFilter_->addItem(trText(QStringLiteral("运行中")), QStringLiteral("RUNNING"));
    stateFilter_->addItem(trText(QStringLiteral("失败")), QStringLiteral("FAILED"));
    stateFilter_->addItem(trText(QStringLiteral("完成")), QStringLiteral("FINISHED"));
    stateFilter_->setMinimumWidth(100);
    bar->addWidget(stateFilter_);

    searchInput_ = new TextInput(this);
    searchInput_->setObjectName(QStringLiteral("olapLoadSearchInput"));
    searchInput_->setPlaceholderText(trText(QStringLiteral("按作业 ID、标签或表名筛选")));
    bar->addWidget(searchInput_, 1);

    autoRefreshCheck_ = new CheckBox(trText(QStringLiteral("自动刷新")), this);
    autoRefreshCheck_->setObjectName(QStringLiteral("olapLoadAutoRefreshCheck"));
    bar->addWidget(autoRefreshCheck_);

    intervalSpin_ = new NumberInput(this);
    intervalSpin_->setObjectName(QStringLiteral("olapLoadIntervalSpin"));
    intervalSpin_->setRange(2, 300);
    intervalSpin_->setValue(10);
    intervalSpin_->setSuffix(trText(QStringLiteral(" 秒")));
    bar->addWidget(intervalSpin_);

    refreshBtn_ = new PushButton(trText(QStringLiteral("立即刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("olapLoadRefreshBtn"));
    bar->addWidget(refreshBtn_);
    root->addLayout(bar);

    refreshTimer_ = new QTimer(this);
    refreshTimer_->setInterval(10000);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    table_ = new QTableWidget(0, 7, splitter);
    table_->setObjectName(QStringLiteral("olapLoadJobTable"));
    table_->setHorizontalHeaderLabels(QStringList{
        trText(QStringLiteral("作业 ID")),
        trText(QStringLiteral("标签 / 命令")),
        trText(QStringLiteral("目标表")),
        trText(QStringLiteral("状态")),
        trText(QStringLiteral("进度")),
        trText(QStringLiteral("已加载行数")),
        trText(QStringLiteral("创建时间"))
    });
    table_->setAlternatingRowColors(true);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setShowGrid(false);
    table_->verticalHeader()->setVisible(false);
    table_->verticalHeader()->setDefaultSectionSize(30);
    table_->horizontalHeader()->setStretchLastSection(true);
    const QVector<int> widths{130, 180, 140, 88, 120, 100, 0};
    for (int i = 0; i < int(widths.size()); ++i) {
        if (widths.at(i) > 0)
            table_->setColumnWidth(i, widths.at(i));
    }
    splitter->addWidget(table_);

    auto *detailCard = new QFrame(splitter);
    styleCardPanel(detailCard);
    cards_.append(detailCard);
    auto *detailLay = new QVBoxLayout(detailCard);
    detailLay->setContentsMargins(12, 10, 12, 10);
    detailLay->setSpacing(6);

    auto *detailHeader = new QHBoxLayout();
    auto *detailTitle = new QLabel(trText(QStringLiteral("作业详情与错误信息")), detailCard);
    applyRelativeFont(detailTitle, 0, true);
    detailHeader->addWidget(detailTitle);
    detailHeader->addStretch(1);
    copyDetailBtn_ = new PushButton(trText(QStringLiteral("复制错误详情")), detailCard);
    copyDetailBtn_->setObjectName(QStringLiteral("olapLoadCopyDetailBtn"));
    detailHeader->addWidget(copyDetailBtn_);
    detailLay->addLayout(detailHeader);

    detailOutput_ = new MultiLineInput(detailCard);
    detailOutput_->setObjectName(QStringLiteral("olapLoadDetailOutput"));
    detailOutput_->setReadOnly(true);
    detailOutput_->setFont(monospaceUiFont(-1));
    detailOutput_->setMinimumHeight(80);
    detailLay->addWidget(detailOutput_, 1);
    splitter->addWidget(detailCard);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    root->addWidget(splitter, 1);

    connect(stateFilter_, QOverload<int>::of(&Select::currentIndexChanged), this, [this] { rebuildTable(); });
    connect(searchInput_, &TextInput::textChanged, this, [this] { rebuildTable(); });
    connect(table_, &QTableWidget::itemSelectionChanged, this, [this] { updateDetailPane(); });
    connect(refreshBtn_, &PushButton::clicked, this, [this] { emit refreshRequested(); });
    connect(refreshTimer_, &QTimer::timeout, this, [this] { emit refreshRequested(); });
    connect(autoRefreshCheck_, &CheckBox::toggled, this, [this](bool on) {
        if (!refreshTimer_)
            return;
        refreshTimer_->setInterval(intervalSpin_->value() * 1000);
        if (on)
            refreshTimer_->start();
        else
            refreshTimer_->stop();
    });
    connect(intervalSpin_, QOverload<int>::of(&NumberInput::valueChanged), this, [this](int secs) {
        if (refreshTimer_)
            refreshTimer_->setInterval(std::max(2, secs) * 1000);
    });
    connect(copyDetailBtn_, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(detailOutput_ ? detailOutput_->toPlainText() : QString());
    });
}

void OlapLoadJobMonitorWidget::setDatabaseKind(DatabaseKind kind) {
    kind_ = kind;
}

void OlapLoadJobMonitorWidget::setJobs(const QVector<OlapLoadJobEntry> &jobs) {
    allJobs_ = jobs;
    rebuildTable();
}

void OlapLoadJobMonitorWidget::loadJobsFromResult(const QVector<QString> &cols,
                                                  const QVector<QVector<QString>> &rows) {
    setJobs(parseOlapLoadJobs(kind_, cols, rows));
}

void OlapLoadJobMonitorWidget::setAutoRefreshEnabled(bool enabled, int intervalSeconds) {
    if (intervalSpin_)
        intervalSpin_->setValue(std::max(2, std::min(300, intervalSeconds)));
    if (autoRefreshCheck_)
        autoRefreshCheck_->setChecked(enabled);
}

bool OlapLoadJobMonitorWidget::isAutoRefreshEnabled() const {
    return autoRefreshCheck_ && autoRefreshCheck_->isChecked();
}

int OlapLoadJobMonitorWidget::visibleRowCount() const {
    return table_ ? table_->rowCount() : 0;
}

void OlapLoadJobMonitorWidget::rebuildTable() {
    if (!table_)
        return;

    const QString stateWant = stateFilter_ ? stateFilter_->currentData().toString() : QStringLiteral("ALL");
    const QString needle = searchInput_ ? searchInput_->text().trimmed().toLower() : QString();

    visibleJobs_.clear();
    for (int i = 0; i < int(allJobs_.size()); ++i) {
        const auto &j = allJobs_.at(i);
        const QString bucket = normalizeOlapJobState(j.state);
        if (stateWant != QStringLiteral("ALL") && bucket != stateWant)
            continue;
        if (!needle.isEmpty()
            && !j.jobId.toLower().contains(needle)
            && !j.label.toLower().contains(needle)
            && !j.table.toLower().contains(needle)) {
            continue;
        }
        visibleJobs_.append(j);
        if (int(visibleJobs_.size()) >= kMaxDisplayRows)
            break;
    }

    table_->setRowCount(int(visibleJobs_.size()));
    for (int r = 0; r < int(visibleJobs_.size()); ++r) {
        const auto &j = visibleJobs_.at(r);
        const QString bucket = normalizeOlapJobState(j.state);
        table_->setItem(r, 0, new QTableWidgetItem(j.jobId));
        table_->setItem(r, 1, new QTableWidgetItem(j.label));
        table_->setItem(r, 2, new QTableWidgetItem(j.table));

        auto *badgeHost = new QWidget(table_);
        auto *badgeLay = new QHBoxLayout(badgeHost);
        badgeLay->setContentsMargins(4, 2, 4, 2);
        badgeLay->setAlignment(Qt::AlignCenter);
        auto *badge = new QLabel(j.state.isEmpty() ? bucket : j.state, badgeHost);
        badge->setProperty("i18nSkip", true);
        badge->setProperty("toneKey", bucket);
        badge->setAlignment(Qt::AlignCenter);
        applyBadgeStyle(badge, bucket);
        badgeLay->addWidget(badge);
        table_->setCellWidget(r, 3, badgeHost);

        const int pct = std::max(0, std::min(100, int(j.progress)));
        const QString barTone = (bucket == QStringLiteral("FAILED"))
                                    ? QStringLiteral("critical")
                                    : (bucket == QStringLiteral("FINISHED") ? QStringLiteral("ok")
                                                                            : QStringLiteral("running"));
        auto *barHost = new QWidget(table_);
        auto *barLay = new QHBoxLayout(barHost);
        barLay->setContentsMargins(6, 4, 6, 4);
        auto *bar = new QProgressBar(barHost);
        bar->setRange(0, 100);
        bar->setValue(pct);
        bar->setFormat(QStringLiteral("%1%").arg(pct));
        bar->setProperty("toneKey", barTone);
        applyBarStyle(bar, barTone);
        barLay->addWidget(bar);
        table_->setCellWidget(r, 4, barHost);

        table_->setItem(r, 5, new NumericSortItem(QString::number(j.loadedRows), double(j.loadedRows)));
        table_->setItem(r, 6, new QTableWidgetItem(j.createdAt));
    }

    if (!visibleJobs_.isEmpty())
        table_->selectRow(0);
    else if (detailOutput_)
        detailOutput_->clear();
}

void OlapLoadJobMonitorWidget::updateDetailPane() {
    if (!table_ || !detailOutput_)
        return;
    const int row = table_->currentRow();
    if (row < 0 || row >= int(visibleJobs_.size())) {
        detailOutput_->clear();
        return;
    }
    const auto &j = visibleJobs_.at(row);
    QStringList lines;
    lines.append(QStringLiteral("Job ID: %1").arg(j.jobId));
    lines.append(QStringLiteral("Table: %1").arg(j.table));
    lines.append(QStringLiteral("State: %1 (%2%)").arg(j.state, QString::number(j.progress, 'f', 1)));
    lines.append(QStringLiteral("Label: %1").arg(j.label));
    if (!j.errorMsg.isEmpty()) {
        lines.append(QString());
        lines.append(j.errorMsg);
    }
    detailOutput_->setPlainText(lines.join(QLatin1Char('\n')));
}

void OlapLoadJobMonitorWidget::styleCellWidgets() {
    if (!table_)
        return;
    for (int r = 0; r < table_->rowCount(); ++r) {
        if (QWidget *badgeHost = table_->cellWidget(r, 3)) {
            if (auto *badge = badgeHost->findChild<QLabel *>())
                applyBadgeStyle(badge, badge->property("toneKey").toString());
        }
        if (QWidget *barHost = table_->cellWidget(r, 4)) {
            if (auto *bar = barHost->findChild<QProgressBar *>())
                applyBarStyle(bar, bar->property("toneKey").toString());
        }
    }
}

void OlapLoadJobMonitorWidget::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    for (int i = 0; i < int(cards_.size()); ++i)
        styleCardPanel(cards_.at(i));
    styleCellWidgets();
}

// ===========================================================================
// 3. DistributedPlanViewerWidget
// ===========================================================================

DistributedPlanViewerWidget::DistributedPlanViewerWidget(DatabaseKind initialKind, QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("distributedPlanViewerWidget"));
    buildUi();
    setEngine(initialKind);
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void DistributedPlanViewerWidget::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    auto *bar = new QHBoxLayout();
    bar->setSpacing(8);
    bar->addWidget(new QLabel(trText(QStringLiteral("执行引擎")), this));

    engineSelect_ = new Select(this);
    engineSelect_->setObjectName(QStringLiteral("distPlanEngineSelect"));
    populateEngineOptions(engineSelect_, false);
    engineSelect_->setMinimumWidth(130);
    bar->addWidget(engineSelect_);

    parseBtn_ = new PushButton(trText(QStringLiteral("解析计划")), this);
    parseBtn_->setObjectName(QStringLiteral("distPlanParseBtn"));
    parseBtn_->setProperty("primary", true);
    bar->addWidget(parseBtn_);

    clearBtn_ = new PushButton(trText(QStringLiteral("清空")), this);
    clearBtn_->setObjectName(QStringLiteral("distPlanClearBtn"));
    bar->addWidget(clearBtn_);

    summaryLabel_ = new QLabel(trText(QStringLiteral("未解析")), this);
    summaryLabel_->setProperty("muted", true);
    summaryLabel_->setProperty("i18nSkip", true);
    bar->addStretch(1);
    bar->addWidget(summaryLabel_);
    root->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    auto *leftCard = new QFrame(splitter);
    styleCardPanel(leftCard);
    cards_.append(leftCard);
    auto *leftLay = new QVBoxLayout(leftCard);
    leftLay->setContentsMargins(10, 10, 10, 10);
    leftLay->setSpacing(6);
    auto *leftTitle = new QLabel(trText(QStringLiteral("原始 EXPLAIN 文本 / JSON")), leftCard);
    applyRelativeFont(leftTitle, 0, true);
    leftLay->addWidget(leftTitle);

    rawInput_ = new MultiLineInput(leftCard);
    rawInput_->setObjectName(QStringLiteral("distPlanRawInput"));
    rawInput_->setFont(monospaceUiFont(-1));
    rawInput_->setPlaceholderText(trText(QStringLiteral("粘贴 Trino/Presto JSON 或 SparkSQL/Hive/Cloud DW 文本执行计划")));
    leftLay->addWidget(rawInput_, 1);
    splitter->addWidget(leftCard);

    auto *rightCard = new QFrame(splitter);
    styleCardPanel(rightCard);
    cards_.append(rightCard);
    auto *rightLay = new QVBoxLayout(rightCard);
    rightLay->setContentsMargins(10, 10, 10, 10);
    rightLay->setSpacing(6);
    auto *rightTitle = new QLabel(trText(QStringLiteral("归一化执行计划树")), rightCard);
    applyRelativeFont(rightTitle, 0, true);
    rightLay->addWidget(rightTitle);

    planTree_ = new QTreeWidget(rightCard);
    planTree_->setObjectName(QStringLiteral("distPlanTree"));
    planTree_->setHeaderLabels(QStringList{
        trText(QStringLiteral("算子 / 阶段")),
        trText(QStringLiteral("预估行数")),
        trText(QStringLiteral("预估容量")),
        trText(QStringLiteral("分布策略")),
        trText(QStringLiteral("详情"))
    });
    planTree_->setAlternatingRowColors(true);
    planTree_->setUniformRowHeights(true);
    planTree_->setColumnWidth(0, 210);
    planTree_->setColumnWidth(1, 90);
    planTree_->setColumnWidth(2, 90);
    planTree_->setColumnWidth(3, 110);
    planTree_->header()->setStretchLastSection(true);
    rightLay->addWidget(planTree_, 1);
    splitter->addWidget(rightCard);

    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    root->addWidget(splitter, 1);

    connect(parseBtn_, &PushButton::clicked, this, [this] { parseCurrentPlan(); });
    connect(clearBtn_, &PushButton::clicked, this, [this] {
        if (rawInput_)
            rawInput_->clear();
        if (planTree_)
            planTree_->clear();
        lastNodeCount_ = 0;
        if (summaryLabel_)
            summaryLabel_->setText(trText(QStringLiteral("已清空")));
    });
}

void DistributedPlanViewerWidget::setEngine(DatabaseKind kind) {
    selectEngineByKind(engineSelect_, kind);
}

DatabaseKind DistributedPlanViewerWidget::selectedEngine() const {
    if (!engineSelect_)
        return DatabaseKind::Trino;
    return static_cast<DatabaseKind>(engineSelect_->currentData().toInt());
}

void DistributedPlanViewerWidget::setRawPlan(const QString &raw) {
    if (rawInput_)
        rawInput_->setPlainText(raw);
}

void DistributedPlanViewerWidget::parseCurrentPlan() {
    if (!planTree_)
        return;
    planTree_->clear();
    lastNodeCount_ = 0;
    const QString raw = rawInput_ ? rawInput_->toPlainText() : QString();
    const QVector<DistPlanNode> roots = parseDistributedExplainPlan(selectedEngine(), raw);
    populateNodes(roots, lastNodeCount_);
    if (summaryLabel_) {
        summaryLabel_->setText(
            trText(QStringLiteral("已解析 %1 个算子节点")).arg(lastNodeCount_));
    }
}

void DistributedPlanViewerWidget::populateNodes(const QVector<DistPlanNode> &nodes, int &count) {
    addTreeNodesRecursive(nullptr, planTree_, nodes, count);
}

int DistributedPlanViewerWidget::parsedNodeCount() const {
    return lastNodeCount_;
}

void DistributedPlanViewerWidget::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    for (int i = 0; i < int(cards_.size()); ++i)
        styleCardPanel(cards_.at(i));
}

// ===========================================================================
// 4. LakehouseDdlDecompilerWidget
// ===========================================================================

LakehouseDdlDecompilerWidget::LakehouseDdlDecompilerWidget(DatabaseKind initialKind, QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("lakehouseDdlDecompilerWidget"));
    buildUi();
    selectEngineByKind(engineSelect_, initialKind);
    regenerateDdl();
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void LakehouseDdlDecompilerWidget::buildUi() {
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    auto *formCard = new QFrame(this);
    styleCardPanel(formCard);
    cards_.append(formCard);
    auto *formLay = new QFormLayout(formCard);
    formLay->setContentsMargins(14, 12, 14, 12);
    formLay->setSpacing(8);

    engineSelect_ = new Select(formCard);
    engineSelect_->setObjectName(QStringLiteral("ddlEngineSelect"));
    populateEngineOptions(engineSelect_, true);
    formLay->addRow(trText(QStringLiteral("目标方言")), engineSelect_);

    catalogInput_ = new TextInput(formCard);
    catalogInput_->setObjectName(QStringLiteral("ddlCatalogInput"));
    catalogInput_->setPlaceholderText(trText(QStringLiteral("可选，如 hive / main")));
    formLay->addRow(QStringLiteral("Catalog"), catalogInput_);

    schemaInput_ = new TextInput(formCard);
    schemaInput_->setObjectName(QStringLiteral("ddlSchemaInput"));
    schemaInput_->setText(QStringLiteral("analytics"));
    formLay->addRow(QStringLiteral("Schema"), schemaInput_);

    tableInput_ = new TextInput(formCard);
    tableInput_->setObjectName(QStringLiteral("ddlTableInput"));
    tableInput_->setText(QStringLiteral("events"));
    formLay->addRow(trText(QStringLiteral("表名")), tableInput_);

    formatSelect_ = new Select(formCard);
    formatSelect_->setObjectName(QStringLiteral("ddlFormatSelect"));
    formatSelect_->addItems(QStringList{
        QStringLiteral("PARQUET"), QStringLiteral("ICEBERG"), QStringLiteral("ORC"),
        QStringLiteral("DELTA"), QStringLiteral("AVRO"), QStringLiteral("JSON"), QStringLiteral("CSV")
    });
    formLay->addRow(trText(QStringLiteral("存储格式")), formatSelect_);

    partitionKeysInput_ = new TextInput(formCard);
    partitionKeysInput_->setObjectName(QStringLiteral("ddlPartitionKeysInput"));
    partitionKeysInput_->setText(QStringLiteral("dt"));
    partitionKeysInput_->setPlaceholderText(trText(QStringLiteral("逗号分隔，如 dt, region")));
    formLay->addRow(trText(QStringLiteral("分区键")), partitionKeysInput_);

    bucketKeysInput_ = new TextInput(formCard);
    bucketKeysInput_->setObjectName(QStringLiteral("ddlBucketKeysInput"));
    bucketKeysInput_->setPlaceholderText(trText(QStringLiteral("逗号分隔，如 user_id")));
    formLay->addRow(trText(QStringLiteral("分桶 / 聚簇键")), bucketKeysInput_);

    bucketCountSpin_ = new NumberInput(formCard);
    bucketCountSpin_->setObjectName(QStringLiteral("ddlBucketCountSpin"));
    bucketCountSpin_->setRange(0, 4096);
    bucketCountSpin_->setValue(0);
    formLay->addRow(trText(QStringLiteral("分桶数")), bucketCountSpin_);

    locationInput_ = new TextInput(formCard);
    locationInput_->setObjectName(QStringLiteral("ddlLocationInput"));
    locationInput_->setPlaceholderText(QStringLiteral("s3://bucket/warehouse/events/"));
    formLay->addRow(trText(QStringLiteral("存储位置")), locationInput_);

    columnsInput_ = new MultiLineInput(formCard);
    columnsInput_->setObjectName(QStringLiteral("ddlColumnsInput"));
    columnsInput_->setFont(monospaceUiFont(-1));
    columnsInput_->setPlainText(QStringLiteral("event_id BIGINT\nuser_id BIGINT\namount DECIMAL(18,2)\ndt DATE"));
    columnsInput_->setMinimumHeight(90);
    formLay->addRow(trText(QStringLiteral("列定义")), columnsInput_);

    root->addWidget(formCard, 2);

    auto *outCard = new QFrame(this);
    styleCardPanel(outCard);
    cards_.append(outCard);
    auto *outLay = new QVBoxLayout(outCard);
    outLay->setContentsMargins(14, 12, 14, 12);
    outLay->setSpacing(8);

    auto *outHead = new QHBoxLayout();
    auto *outTitle = new QLabel(trText(QStringLiteral("生成的方言 DDL")), outCard);
    applyRelativeFont(outTitle, 0, true);
    outHead->addWidget(outTitle);
    outHead->addStretch(1);
    copyBtn_ = new PushButton(trText(QStringLiteral("复制 DDL")), outCard);
    copyBtn_->setObjectName(QStringLiteral("ddlCopyBtn"));
    copyBtn_->setProperty("primary", true);
    outHead->addWidget(copyBtn_);
    outLay->addLayout(outHead);

    ddlOutput_ = new MultiLineInput(outCard);
    ddlOutput_->setObjectName(QStringLiteral("ddlPreviewOutput"));
    ddlOutput_->setReadOnly(true);
    ddlOutput_->setFont(monospaceUiFont(0));
    outLay->addWidget(ddlOutput_, 1);

    root->addWidget(outCard, 3);

    auto trigger = [this] {
        if (!updatingForm_)
            regenerateDdl();
    };
    connect(engineSelect_, QOverload<int>::of(&Select::currentIndexChanged), this, trigger);
    connect(formatSelect_, QOverload<int>::of(&Select::currentIndexChanged), this, trigger);
    connect(catalogInput_, &TextInput::textChanged, this, trigger);
    connect(schemaInput_, &TextInput::textChanged, this, trigger);
    connect(tableInput_, &TextInput::textChanged, this, trigger);
    connect(partitionKeysInput_, &TextInput::textChanged, this, trigger);
    connect(bucketKeysInput_, &TextInput::textChanged, this, trigger);
    connect(bucketCountSpin_, QOverload<int>::of(&NumberInput::valueChanged), this, trigger);
    connect(locationInput_, &TextInput::textChanged, this, trigger);
    connect(columnsInput_, &MultiLineInput::textChanged, this, trigger);
    connect(copyBtn_, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(generatedDdl());
    });
}

LakehouseTableMeta LakehouseDdlDecompilerWidget::collectMeta() const {
    LakehouseTableMeta meta;
    meta.catalog = catalogInput_ ? catalogInput_->text().trimmed() : QString();
    meta.schema = schemaInput_ ? schemaInput_->text().trimmed() : QString();
    meta.table = tableInput_ ? tableInput_->text().trimmed() : QStringLiteral("tbl");
    meta.format = formatSelect_ ? formatSelect_->currentText().trimmed() : QStringLiteral("PARQUET");
    meta.partitionKeys = partitionKeysInput_ ? splitCommaKeys(partitionKeysInput_->text()) : QStringList{};
    meta.bucketKeys = bucketKeysInput_ ? splitCommaKeys(bucketKeysInput_->text()) : QStringList{};
    meta.buckets = bucketCountSpin_ ? bucketCountSpin_->value() : 0;
    meta.location = locationInput_ ? locationInput_->text().trimmed() : QString();

    if (columnsInput_) {
        const QStringList lines = columnsInput_->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (int i = 0; i < int(lines.size()); ++i) {
            const QString t = lines.at(i).trimmed();
            if (t.isEmpty())
                continue;
            const int sp = t.indexOf(QLatin1Char(' '));
            LakehouseColumnMeta col;
            if (sp > 0) {
                col.name = t.left(sp).trimmed();
                col.dataType = t.mid(sp + 1).trimmed();
            } else {
                col.name = t;
                col.dataType = QStringLiteral("STRING");
            }
            meta.columns.append(col);
        }
    }
    return meta;
}

void LakehouseDdlDecompilerWidget::regenerateDdl() {
    if (!ddlOutput_ || !engineSelect_)
        return;
    const DatabaseKind kind = static_cast<DatabaseKind>(engineSelect_->currentData().toInt());
    ddlOutput_->setPlainText(decompileLakehouseTableDdl(kind, collectMeta()));
}

void LakehouseDdlDecompilerWidget::setTableMeta(DatabaseKind kind, const LakehouseTableMeta &meta) {
    updatingForm_ = true;
    selectEngineByKind(engineSelect_, kind);
    if (catalogInput_)
        catalogInput_->setText(meta.catalog);
    if (schemaInput_)
        schemaInput_->setText(meta.schema);
    if (tableInput_)
        tableInput_->setText(meta.table);
    if (formatSelect_) {
        const int idx = formatSelect_->findText(meta.format.trimmed().toUpper(), Qt::MatchFixedString);
        if (idx >= 0)
            formatSelect_->setCurrentIndex(idx);
    }
    if (partitionKeysInput_)
        partitionKeysInput_->setText(meta.partitionKeys.join(QStringLiteral(", ")));
    if (bucketKeysInput_)
        bucketKeysInput_->setText(meta.bucketKeys.join(QStringLiteral(", ")));
    if (bucketCountSpin_)
        bucketCountSpin_->setValue(std::max(0, meta.buckets));
    if (locationInput_)
        locationInput_->setText(meta.location);
    if (columnsInput_) {
        QStringList lines;
        for (int i = 0; i < int(meta.columns.size()); ++i) {
            const auto &c = meta.columns.at(i);
            lines.append(c.name + QLatin1Char(' ') + c.dataType);
        }
        columnsInput_->setPlainText(lines.join(QLatin1Char('\n')));
    }
    updatingForm_ = false;
    regenerateDdl();
}

QString LakehouseDdlDecompilerWidget::generatedDdl() const {
    return ddlOutput_ ? ddlOutput_->toPlainText() : QString();
}

void LakehouseDdlDecompilerWidget::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    for (int i = 0; i < int(cards_.size()); ++i)
        styleCardPanel(cards_.at(i));
}

} // namespace quesail::ui
