// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tikv_pd_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kIdRole = Qt::UserRole;
constexpr int kRawJsonRole = Qt::UserRole + 1;
constexpr int kStateRole = Qt::UserRole + 2;

enum TiKvTabIndex {
    kTabStores = 0,
    kTabRegions = 1,
    kTabHotRead = 2,
    kTabHotWrite = 3,
    kTabRules = 4,
    kTabHealth = 5
};

void autoFitBoundedColumns(QTableWidget *table) {
    if (!table || table->columnCount() <= 0) {
        return;
    }
    const QFontMetrics fm(table->font());
    const int sampleRows = std::min(table->rowCount(), 80);
    for (int col = 0; col < table->columnCount(); ++col) {
        int width = 80;
        if (const QTableWidgetItem *hdr = table->horizontalHeaderItem(col)) {
            width = std::max(width, fm.horizontalAdvance(hdr->text()) + 28);
        }
        for (int row = 0; row < sampleRows; ++row) {
            if (const QTableWidgetItem *item = table->item(row, col)) {
                width = std::max(width, fm.horizontalAdvance(item->text()) + 24);
            }
        }
        table->setColumnWidth(col, std::clamp(width, 72, 320));
    }
}

QFont monospaceDetailFont(QWidget *widget) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase fdb;
    QFont mono = fdb.systemFont(QFontDatabase::FixedFont);
#endif
    mono.setStyleHint(QFont::Monospace);
    const qreal baseSize = widget ? qreal(widget->font().pointSizeF()) : qreal(mono.pointSizeF());
    if (baseSize > 0.0) {
        mono.setPointSizeF(baseSize);
    }
    return adjustedFont(mono, 0.0);
}

void configureTable(QTableWidget *table) {
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setWordWrap(false);
}

QColor statusForegroundColor(const QString &status, const quesail::ThemeColorTokens &c) {
    const QString lower = status.trimmed().toLower();
    if (lower == QLatin1String("up") ||
        lower == QLatin1String("healthy") ||
        lower == QLatin1String("true") ||
        lower == QLatin1String("ok")) {
        const QColor ok(c.success);
        return ok.isValid() ? ok : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("offline") ||
        lower == QLatin1String("disconnected") ||
        lower == QLatin1String("pending")) {
        const QColor warn(c.warning);
        return warn.isValid() ? warn : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("tombstone") ||
        lower == QLatin1String("unhealthy") ||
        lower == QLatin1String("false") ||
        lower == QLatin1String("down")) {
        const QColor err(c.danger);
        return err.isValid() ? err : QColor(c.textPrimary);
    }
    const QColor sec(c.textSecondary);
    return sec.isValid() ? sec : QColor(c.textPrimary);
}

void applyStatusTint(QTableWidget *table, int statusColumn, const quesail::ThemeColorTokens &c) {
    if (!table) {
        return;
    }
    const int rows = table->rowCount();
    for (int r = 0; r < rows; ++r) {
        QTableWidgetItem *item = table->item(r, statusColumn);
        if (!item) {
            continue;
        }
        const QString raw = item->data(kStateRole).toString();
        const QColor fg = statusForegroundColor(raw.isEmpty() ? item->text() : raw, c);
        if (fg.isValid()) {
            item->setForeground(fg);
        }
    }
}

bool containsNeedle(const QString &needle, const QStringList &fields) {
    if (needle.isEmpty()) {
        return true;
    }
    for (int i = 0; i < int(fields.size()); ++i) {
        if (fields.at(i).contains(needle, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QTableWidgetItem *makeTextItem(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setToolTip(text);
    return item;
}

QTableWidgetItem *makeStatusItem(const QString &displayText,
                                 const QString &rawStatus,
                                 const quesail::ThemeColorTokens &c) {
    auto *item = makeTextItem(displayText);
    item->setData(kStateRole, rawStatus);
    const QColor fg = statusForegroundColor(rawStatus, c);
    if (fg.isValid()) {
        item->setForeground(fg);
    }
    return item;
}

QString formatTabCount(quesail::TiKvPdResourceKind kind, int visibleCount, int totalCount) {
    const QString label = quesail::tikvPdResourceDisplayName(kind);
    if (totalCount <= 0) {
        return label;
    }
    if (visibleCount != totalCount) {
        return QStringLiteral("%1 (%2/%3)")
            .arg(label, QString::number(visibleCount), QString::number(totalCount));
    }
    return QStringLiteral("%1 (%2)").arg(label, QString::number(totalCount));
}

QStringList hotTableHeaders() {
    return QStringList{
        quesail::trText(QStringLiteral("Store ID")),
        quesail::trText(QStringLiteral("Region ID")),
        quesail::trText(QStringLiteral("角色")),
        quesail::trText(QStringLiteral("流量字节")),
        quesail::trText(QStringLiteral("流量 Keys")),
        quesail::trText(QStringLiteral("查询流量")),
        quesail::trText(QStringLiteral("热度")),
        quesail::trText(QStringLiteral("更新时间"))
    };
}

} // namespace

TiKvPdWorkbenchPane::TiKvPdWorkbenchPane(const quesail::ConnectionProfile &profile,
                                         QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    bindThemeRefresh(this, [this]() { applyThemeVisuals(); });
    applyThemeVisuals();
}

TiKvPdWorkbenchPane::~TiKvPdWorkbenchPane() = default;

void TiKvPdWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(6);

    engineBadge_ = makeBadgeLabel(QStringLiteral("TiKV / PD"), QStringLiteral("default"), this);
    engineBadge_->setObjectName(QStringLiteral("tikvEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(engineBadge_->font(), -1.0));
    topBar->addWidget(engineBadge_);

    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("tikvFilterInput"));
    filterInput_->setClearButtonEnabled(true);
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索 Store、Region、热点、规则或成员")));
    topBar->addWidget(filterInput_, 1);

    refreshBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("tikvRefreshBtn"));
    topBar->addWidget(refreshBtn_);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("tikvStatusLabel"));
    statusLabel_->setProperty("i18nSkip", true);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    auto *mainSplit = new QSplitter(Qt::Vertical, this);
    mainSplit->setChildrenCollapsible(false);

    resourceTabs_ = new QTabWidget(mainSplit);
    resourceTabs_->setObjectName(QStringLiteral("tikvTabs"));

    storesTable_ = new QTableWidget(0, 9, resourceTabs_);
    storesTable_->setObjectName(QStringLiteral("tikvStoresTable"));
    storesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("Store ID")),
        quesail::trText(QStringLiteral("地址")),
        quesail::trText(QStringLiteral("版本")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("总容量")),
        quesail::trText(QStringLiteral("可用容量")),
        quesail::trText(QStringLiteral("Region 数")),
        quesail::trText(QStringLiteral("Leader 数")),
        quesail::trText(QStringLiteral("标签"))
    });
    configureTable(storesTable_);
    resourceTabs_->addTab(storesTable_, quesail::tikvPdResourceDisplayName(quesail::TiKvPdResourceKind::Stores));

    regionsTable_ = new QTableWidget(0, 7, resourceTabs_);
    regionsTable_->setObjectName(QStringLiteral("tikvRegionsTable"));
    regionsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("Region ID")),
        quesail::trText(QStringLiteral("起始 Key")),
        quesail::trText(QStringLiteral("结束 Key")),
        quesail::trText(QStringLiteral("Leader Store")),
        quesail::trText(QStringLiteral("估算大小 (MB)")),
        quesail::trText(QStringLiteral("估算 Keys")),
        quesail::trText(QStringLiteral("Peers"))
    });
    configureTable(regionsTable_);
    resourceTabs_->addTab(regionsTable_, quesail::tikvPdResourceDisplayName(quesail::TiKvPdResourceKind::Regions));

    hotReadTable_ = new QTableWidget(0, 8, resourceTabs_);
    hotReadTable_->setObjectName(QStringLiteral("tikvHotReadTable"));
    hotReadTable_->setHorizontalHeaderLabels(hotTableHeaders());
    configureTable(hotReadTable_);
    resourceTabs_->addTab(hotReadTable_, quesail::tikvPdResourceDisplayName(quesail::TiKvPdResourceKind::HotRead));

    hotWriteTable_ = new QTableWidget(0, 8, resourceTabs_);
    hotWriteTable_->setObjectName(QStringLiteral("tikvHotWriteTable"));
    hotWriteTable_->setHorizontalHeaderLabels(hotTableHeaders());
    configureTable(hotWriteTable_);
    resourceTabs_->addTab(hotWriteTable_, quesail::tikvPdResourceDisplayName(quesail::TiKvPdResourceKind::HotWrite));

    rulesTable_ = new QTableWidget(0, 7, resourceTabs_);
    rulesTable_->setObjectName(QStringLiteral("tikvRulesTable"));
    rulesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("Group ID")),
        quesail::trText(QStringLiteral("Rule ID")),
        quesail::trText(QStringLiteral("角色")),
        quesail::trText(QStringLiteral("副本数")),
        quesail::trText(QStringLiteral("起始 Key")),
        quesail::trText(QStringLiteral("结束 Key")),
        quesail::trText(QStringLiteral("约束"))
    });
    configureTable(rulesTable_);
    resourceTabs_->addTab(rulesTable_, quesail::tikvPdResourceDisplayName(quesail::TiKvPdResourceKind::Rules));

    healthTable_ = new QTableWidget(0, 4, resourceTabs_);
    healthTable_->setObjectName(QStringLiteral("tikvHealthTable"));
    healthTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("成员名称")),
        quesail::trText(QStringLiteral("Member ID")),
        quesail::trText(QStringLiteral("Client URLs")),
        quesail::trText(QStringLiteral("健康状态"))
    });
    configureTable(healthTable_);
    resourceTabs_->addTab(healthTable_, quesail::tikvPdResourceDisplayName(quesail::TiKvPdResourceKind::Health));

    mainSplit->addWidget(resourceTabs_);

    auto *detailContainer = new QWidget(mainSplit);
    auto *detailLayout = new QVBoxLayout(detailContainer);
    detailLayout->setContentsMargins(0, 4, 0, 0);
    detailLayout->setSpacing(4);

    detailHeader_ = new QLabel(quesail::trText(QStringLiteral("JSON 详情")), detailContainer);
    detailLayout->addWidget(detailHeader_);

    detailEdit_ = new QPlainTextEdit(detailContainer);
    detailEdit_->setObjectName(QStringLiteral("tikvDetailEdit"));
    detailEdit_->setReadOnly(true);
    detailEdit_->setProperty("i18nSkip", true);
    detailEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选中任意行查看原始 JSON 详情")));
    detailLayout->addWidget(detailEdit_, 1);

    mainSplit->addWidget(detailContainer);
    mainSplit->setStretchFactor(0, 3);
    mainSplit->setStretchFactor(1, 2);

    root->addWidget(mainSplit, 1);

    connect(filterInput_, &QLineEdit::textChanged, this, [this](const QString &) {
        applyFilter();
    });
    connect(refreshBtn_, &QPushButton::clicked, this, &TiKvPdWorkbenchPane::refreshAll);
    connect(resourceTabs_, &QTabWidget::currentChanged, this, [this](int) {
        updateDetailFromCurrentSelection();
    });

    auto hookTable = [this](QTableWidget *table) {
        connect(table, &QTableWidget::itemSelectionChanged, this, [this]() {
            updateDetailFromCurrentSelection();
        });
    };
    hookTable(storesTable_);
    hookTable(regionsTable_);
    hookTable(hotReadTable_);
    hookTable(hotWriteTable_);
    hookTable(rulesTable_);
    hookTable(healthTable_);
}

void TiKvPdWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeVisuals();
    }
}

void TiKvPdWorkbenchPane::applyThemeVisuals() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    if (detailEdit_) {
        QPalette pal = detailEdit_->palette();
        const QColor bg(spec.editor.background);
        const QColor fg(spec.editor.foreground);
        const QColor selBg(spec.editor.selectionBg);
        const QColor selFg(spec.editor.selectionFg);
        if (bg.isValid()) pal.setColor(QPalette::Base, bg);
        if (fg.isValid()) pal.setColor(QPalette::Text, fg);
        if (selBg.isValid()) pal.setColor(QPalette::Highlight, selBg);
        if (selFg.isValid()) pal.setColor(QPalette::HighlightedText, selFg);
        detailEdit_->setPalette(pal);
        detailEdit_->setFont(monospaceDetailFont(detailEdit_));
    }
    if (engineBadge_) {
        engineBadge_->setFont(adjustedFont(font(), -1.0));
    }
    if (detailHeader_) {
        detailHeader_->setFont(adjustedFont(font(), -1.0));
        QPalette headerPal = detailHeader_->palette();
        const QColor sec(spec.colors.textSecondary);
        if (sec.isValid()) headerPal.setColor(QPalette::WindowText, sec);
        detailHeader_->setPalette(headerPal);
    }
    recolorTableStates();
}

void TiKvPdWorkbenchPane::recolorTableStates() {
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    applyStatusTint(storesTable_, 3, c);
    applyStatusTint(healthTable_, 3, c);
}

void TiKvPdWorkbenchPane::setStatus(const QString &message, const QString &tone) {
    if (statusLabel_) {
        statusLabel_->setText(message);
        setStatusLabelTone(statusLabel_, tone.isEmpty() ? QStringLiteral("normal") : tone);
    }
}

void TiKvPdWorkbenchPane::refreshAll() {
    const quint64 gen = ++snapshotGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatus(quesail::trText(QStringLiteral("正在加载 TiKV / PD 集群状态")), QStringLiteral("muted"));

    QPointer<TiKvPdWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "tikv_pd",
        [self, profile, gen]() {
            QString err;
            const quesail::TiKvPdSnapshot snap = quesail::fetchTiKvPdSnapshot(profile, &err);
            postToGui(self, [self, gen, snap, err]() {
                if (!self || gen != self->snapshotGen_) {
                    return;
                }
                const bool hasAnyData = !snap.stores.isEmpty() || !snap.regions.isEmpty() ||
                                        !snap.hotReads.isEmpty() || !snap.hotWrites.isEmpty() ||
                                        !snap.rules.isEmpty() || !snap.healthMembers.isEmpty();
                if (!err.isEmpty() && !hasAnyData) {
                    self->snapshot_ = quesail::TiKvPdSnapshot{};
                    self->applyFilter();
                    self->setStatus(err, QStringLiteral("error"));
                    return;
                }
                self->snapshot_ = snap;
                if (self->engineBadge_) {
                    self->engineBadge_->setText(
                        snap.version.isEmpty()
                            ? QStringLiteral("TiKV / PD")
                            : QStringLiteral("TiKV / PD %1").arg(snap.version));
                }
                self->applyFilter();
                if (!err.isEmpty()) {
                    self->setStatus(err, QStringLiteral("warning"));
                } else if (snap.truncated) {
                    self->setStatus(quesail::trText(QStringLiteral("已加载集群状态（部分列表已截断）")),
                                    QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("Stores %1 · Regions %2 · 读热点 %3 · 写热点 %4 · 规则 %5 · 成员 %6"))
                            .arg(int(snap.stores.size()))
                            .arg(int(snap.regions.size()))
                            .arg(int(snap.hotReads.size()))
                            .arg(int(snap.hotWrites.size()))
                            .arg(int(snap.rules.size()))
                            .arg(int(snap.healthMembers.size())),
                        QStringLiteral("success"));
                }
            });
        },
        [self, gen](const QString &errMsg) {
            postToGui(self, [self, gen, errMsg]() {
                if (!self || gen != self->snapshotGen_) {
                    return;
                }
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void TiKvPdWorkbenchPane::applyFilter() {
    const QString needle = filterInput_ ? filterInput_->text().trimmed() : QString{};
    populateStoresTable(needle);
    populateRegionsTable(needle);
    populateHotTable(hotReadTable_, snapshot_.hotReads, visibleHotReads_, needle);
    populateHotTable(hotWriteTable_, snapshot_.hotWrites, visibleHotWrites_, needle);
    populateRulesTable(needle);
    populateHealthTable(needle);
    updateTabLabels();
    updateDetailFromCurrentSelection();
}

void TiKvPdWorkbenchPane::populateStoresTable(const QString &needle) {
    visibleStores_.clear();
    if (!storesTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < int(snapshot_.stores.size()); ++i) {
        const auto &st = snapshot_.stores.at(i);
        if (containsNeedle(needle, QStringList{st.id, st.address, st.version, st.state,
                                               st.capacity, st.available, st.labels})) {
            visibleStores_.append(st);
        }
    }
    storesTable_->setRowCount(int(visibleStores_.size()));
    for (int row = 0; row < int(visibleStores_.size()); ++row) {
        const auto &st = visibleStores_.at(row);
        auto *idItem = makeTextItem(st.id);
        idItem->setData(kIdRole, st.id);
        idItem->setData(kRawJsonRole, st.rawJson);
        storesTable_->setItem(row, 0, idItem);
        storesTable_->setItem(row, 1, makeTextItem(st.address));
        storesTable_->setItem(row, 2, makeTextItem(st.version));
        storesTable_->setItem(row, 3, makeStatusItem(st.state, st.state, c));
        storesTable_->setItem(row, 4, makeTextItem(st.capacity));
        storesTable_->setItem(row, 5, makeTextItem(st.available));
        storesTable_->setItem(row, 6, makeTextItem(QString::number(st.regionCount)));
        storesTable_->setItem(row, 7, makeTextItem(QString::number(st.leaderCount)));
        storesTable_->setItem(row, 8, makeTextItem(st.labels));
    }
    autoFitBoundedColumns(storesTable_);
    if (storesTable_->rowCount() > 0 && storesTable_->currentRow() < 0) {
        storesTable_->selectRow(0);
    }
}

void TiKvPdWorkbenchPane::populateRegionsTable(const QString &needle) {
    visibleRegions_.clear();
    if (!regionsTable_) {
        return;
    }
    for (int i = 0; i < int(snapshot_.regions.size()); ++i) {
        const auto &r = snapshot_.regions.at(i);
        if (containsNeedle(needle, QStringList{r.id, r.startKey, r.endKey, r.leaderStoreId, r.peers})) {
            visibleRegions_.append(r);
        }
    }
    regionsTable_->setRowCount(int(visibleRegions_.size()));
    for (int row = 0; row < int(visibleRegions_.size()); ++row) {
        const auto &r = visibleRegions_.at(row);
        auto *idItem = makeTextItem(r.id);
        idItem->setData(kIdRole, r.id);
        idItem->setData(kRawJsonRole, r.rawJson);
        regionsTable_->setItem(row, 0, idItem);
        regionsTable_->setItem(row, 1, makeTextItem(r.startKey));
        regionsTable_->setItem(row, 2, makeTextItem(r.endKey));
        regionsTable_->setItem(row, 3, makeTextItem(r.leaderStoreId));
        regionsTable_->setItem(row, 4, makeTextItem(QString::number(r.approximateSizeMb)));
        regionsTable_->setItem(row, 5, makeTextItem(QString::number(r.approximateKeys)));
        regionsTable_->setItem(row, 6, makeTextItem(r.peers));
    }
    autoFitBoundedColumns(regionsTable_);
    if (regionsTable_->rowCount() > 0 && regionsTable_->currentRow() < 0) {
        regionsTable_->selectRow(0);
    }
}

void TiKvPdWorkbenchPane::populateHotTable(QTableWidget *table,
                                           const QVector<quesail::TiKvPdHotStat> &source,
                                           QVector<quesail::TiKvPdHotStat> &visibleOut,
                                           const QString &needle) {
    visibleOut.clear();
    if (!table) {
        return;
    }
    for (int i = 0; i < int(source.size()); ++i) {
        const auto &h = source.at(i);
        if (containsNeedle(needle, QStringList{h.storeId, h.regionId, h.role, h.lastUpdateTime})) {
            visibleOut.append(h);
        }
    }
    table->setRowCount(int(visibleOut.size()));
    for (int row = 0; row < int(visibleOut.size()); ++row) {
        const auto &h = visibleOut.at(row);
        auto *storeItem = makeTextItem(h.storeId);
        storeItem->setData(kIdRole, h.storeId);
        storeItem->setData(kRawJsonRole, h.rawJson);
        table->setItem(row, 0, storeItem);
        table->setItem(row, 1, makeTextItem(h.regionId));
        table->setItem(row, 2, makeTextItem(h.role));
        table->setItem(row, 3, makeTextItem(QString::number(h.flowBytes)));
        table->setItem(row, 4, makeTextItem(QString::number(h.flowKeys)));
        table->setItem(row, 5, makeTextItem(QString::number(h.flowQuery)));
        table->setItem(row, 6, makeTextItem(QString::number(h.hotDegree)));
        table->setItem(row, 7, makeTextItem(h.lastUpdateTime));
    }
    autoFitBoundedColumns(table);
    if (table->rowCount() > 0 && table->currentRow() < 0) {
        table->selectRow(0);
    }
}

void TiKvPdWorkbenchPane::populateRulesTable(const QString &needle) {
    visibleRules_.clear();
    if (!rulesTable_) {
        return;
    }
    for (int i = 0; i < int(snapshot_.rules.size()); ++i) {
        const auto &rule = snapshot_.rules.at(i);
        if (containsNeedle(needle, QStringList{rule.groupId, rule.id, rule.role,
                                               rule.startKey, rule.endKey, rule.constraints})) {
            visibleRules_.append(rule);
        }
    }
    rulesTable_->setRowCount(int(visibleRules_.size()));
    for (int row = 0; row < int(visibleRules_.size()); ++row) {
        const auto &rule = visibleRules_.at(row);
        auto *groupItem = makeTextItem(rule.groupId);
        groupItem->setData(kIdRole, rule.id);
        groupItem->setData(kRawJsonRole, rule.rawJson);
        rulesTable_->setItem(row, 0, groupItem);
        rulesTable_->setItem(row, 1, makeTextItem(rule.id));
        rulesTable_->setItem(row, 2, makeTextItem(rule.role));
        rulesTable_->setItem(row, 3, makeTextItem(QString::number(rule.count)));
        rulesTable_->setItem(row, 4, makeTextItem(rule.startKey));
        rulesTable_->setItem(row, 5, makeTextItem(rule.endKey));
        rulesTable_->setItem(row, 6, makeTextItem(rule.constraints));
    }
    autoFitBoundedColumns(rulesTable_);
    if (rulesTable_->rowCount() > 0 && rulesTable_->currentRow() < 0) {
        rulesTable_->selectRow(0);
    }
}

void TiKvPdWorkbenchPane::populateHealthTable(const QString &needle) {
    visibleHealth_.clear();
    if (!healthTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < int(snapshot_.healthMembers.size()); ++i) {
        const auto &m = snapshot_.healthMembers.at(i);
        const QString statusKey = m.healthy ? QStringLiteral("healthy") : QStringLiteral("unhealthy");
        if (containsNeedle(needle, QStringList{m.name, m.memberId, m.clientUrls, statusKey})) {
            visibleHealth_.append(m);
        }
    }
    healthTable_->setRowCount(int(visibleHealth_.size()));
    for (int row = 0; row < int(visibleHealth_.size()); ++row) {
        const auto &m = visibleHealth_.at(row);
        auto *nameItem = makeTextItem(m.name);
        nameItem->setData(kIdRole, m.memberId);
        nameItem->setData(kRawJsonRole, m.rawJson);
        healthTable_->setItem(row, 0, nameItem);
        healthTable_->setItem(row, 1, makeTextItem(m.memberId));
        healthTable_->setItem(row, 2, makeTextItem(m.clientUrls));
        const QString displayText = m.healthy ? quesail::trText(QStringLiteral("健康"))
                                              : quesail::trText(QStringLiteral("异常"));
        const QString rawState = m.healthy ? QStringLiteral("healthy") : QStringLiteral("unhealthy");
        healthTable_->setItem(row, 3, makeStatusItem(displayText, rawState, c));
    }
    autoFitBoundedColumns(healthTable_);
    if (healthTable_->rowCount() > 0 && healthTable_->currentRow() < 0) {
        healthTable_->selectRow(0);
    }
}

void TiKvPdWorkbenchPane::updateTabLabels() {
    if (!resourceTabs_) {
        return;
    }
    resourceTabs_->setTabText(kTabStores,
                              formatTabCount(quesail::TiKvPdResourceKind::Stores,
                                             int(visibleStores_.size()), int(snapshot_.stores.size())));
    resourceTabs_->setTabText(kTabRegions,
                              formatTabCount(quesail::TiKvPdResourceKind::Regions,
                                             int(visibleRegions_.size()), int(snapshot_.regions.size())));
    resourceTabs_->setTabText(kTabHotRead,
                              formatTabCount(quesail::TiKvPdResourceKind::HotRead,
                                             int(visibleHotReads_.size()), int(snapshot_.hotReads.size())));
    resourceTabs_->setTabText(kTabHotWrite,
                              formatTabCount(quesail::TiKvPdResourceKind::HotWrite,
                                             int(visibleHotWrites_.size()), int(snapshot_.hotWrites.size())));
    resourceTabs_->setTabText(kTabRules,
                              formatTabCount(quesail::TiKvPdResourceKind::Rules,
                                             int(visibleRules_.size()), int(snapshot_.rules.size())));
    resourceTabs_->setTabText(kTabHealth,
                              formatTabCount(quesail::TiKvPdResourceKind::Health,
                                             int(visibleHealth_.size()), int(snapshot_.healthMembers.size())));
}

QString TiKvPdWorkbenchPane::activeSelectedRawJson() const {
    if (!resourceTabs_) {
        return {};
    }
    QTableWidget *table = nullptr;
    switch (resourceTabs_->currentIndex()) {
    case kTabStores: table = storesTable_; break;
    case kTabRegions: table = regionsTable_; break;
    case kTabHotRead: table = hotReadTable_; break;
    case kTabHotWrite: table = hotWriteTable_; break;
    case kTabRules: table = rulesTable_; break;
    case kTabHealth: table = healthTable_; break;
    default: break;
    }
    if (!table) {
        return {};
    }
    const int row = table->currentRow();
    if (row < 0) {
        return {};
    }
    QTableWidgetItem *item = table->item(row, 0);
    return item ? item->data(kRawJsonRole).toString() : QString{};
}

void TiKvPdWorkbenchPane::updateDetailFromCurrentSelection() {
    if (!detailEdit_) {
        return;
    }
    const QString raw = activeSelectedRawJson();
    if (raw.isEmpty()) {
        detailEdit_->clear();
        return;
    }
    detailEdit_->setPlainText(quesail::formatTiKvPdPrettyJson(raw));
}

} // namespace quesail::ui
