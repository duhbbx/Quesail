// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "bi_dashboard_pane.hpp"
#include "bi_dashboard_dialogs.hpp"
#include "chart_painter.hpp"
#include "chart_view_widget.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_context.hpp"
#include "result_model.hpp"

#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMetaObject>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTableView>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>
#include <optional>
#include <utility>

namespace {

constexpr int kGridColumns = 12;

QString generateUuid() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString defaultDashboardStoragePath() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return QDir(base.isEmpty() ? QDir::homePath() : base).filePath(QStringLiteral("bi-dashboards.json"));
}

QString cardTypeBadgeLabel(quesail::BiCardType type, quesail::ChartKind chartKind) {
    if (type == quesail::BiCardType::Kpi) return QStringLiteral("KPI");
    if (type == quesail::BiCardType::Table) return quesail::trText(QStringLiteral("数据表"));
    if (type == quesail::BiCardType::Markdown) return quesail::trText(QStringLiteral("说明"));
    switch (chartKind) {
    case quesail::ChartKind::Bar: return quesail::trText(QStringLiteral("柱状图"));
    case quesail::ChartKind::HorizontalBar: return quesail::trText(QStringLiteral("条形图"));
    case quesail::ChartKind::StackedBar: return quesail::trText(QStringLiteral("堆叠图"));
    case quesail::ChartKind::Line: return quesail::trText(QStringLiteral("折线图"));
    case quesail::ChartKind::Area: return quesail::trText(QStringLiteral("面积图"));
    case quesail::ChartKind::Donut: return quesail::trText(QStringLiteral("环形图"));
    case quesail::ChartKind::Pie: return quesail::trText(QStringLiteral("饼图"));
    case quesail::ChartKind::Combo: return quesail::trText(QStringLiteral("组合图"));
    case quesail::ChartKind::Scatter: return quesail::trText(QStringLiteral("散点图"));
    case quesail::ChartKind::Kpi: return QStringLiteral("KPI");
    }
    return quesail::trText(QStringLiteral("图表"));
}

} // namespace

BiDashboardPane::BiDashboardPane(const QString &storagePath, QWidget *parent)
    : WorkspacePane(parent),
      storagePath_(storagePath.isEmpty() ? defaultDashboardStoragePath() : storagePath) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("biDashboardPane"));

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // ─── Primary edit toolbar ───────────────────────────────────────
    toolbar_ = new QWidget(this);
    toolbar_->setObjectName(QStringLiteral("queryViewToolbar"));
    toolbar_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *toolbarRow = new QHBoxLayout(toolbar_);
    quesail::ui::compactToolbarRow(toolbarRow, 6, 6, 10);
    toolbarRow->setSpacing(6);

    auto *switcherLabel = new QLabel(QStringLiteral("看板"), toolbar_);
    switcherLabel->setObjectName(QStringLiteral("muted"));
    toolbarRow->addWidget(switcherLabel);

    dashboardSelect_ = new quesail::ui::Select(toolbar_);
    dashboardSelect_->setMinimumWidth(180);
    dashboardSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    toolbarRow->addWidget(dashboardSelect_);

    newDashboardButton_ = new quesail::ui::Button(
        QStringLiteral("新建看板"), QStringLiteral("newBiDashboard"),
        quesail::ui::QuickActionIcon::Bi, toolbar_);
    settingsButton_ = new quesail::ui::Button(
        QStringLiteral("看板设置"), QStringLiteral("biDashboardSettings"),
        quesail::ui::QuickActionIcon::Settings, toolbar_);
    addCardButton_ = new quesail::ui::Button(
        QStringLiteral("添加卡片"), QStringLiteral("addBiCard"),
        quesail::ui::QuickActionIcon::Add, toolbar_);
    templatesButton_ = new quesail::ui::Button(
        QStringLiteral("模板与 AI"), QStringLiteral("biTemplates"),
        quesail::ui::QuickActionIcon::Bi, toolbar_);
    refreshAllButton_ = new quesail::ui::Button(
        QStringLiteral("全部刷新"), QStringLiteral("refreshAllBiCards"),
        quesail::ui::QuickActionIcon::Refresh, toolbar_);
    pauseRefreshButton_ = new quesail::ui::Button(
        QStringLiteral("暂停刷新"), QStringLiteral("pauseBiRefresh"),
        quesail::ui::QuickActionIcon::Pause, toolbar_);
    presentButton_ = new quesail::ui::Button(
        QStringLiteral("演示模式"), QStringLiteral("biPresentationMode"),
        quesail::ui::QuickActionIcon::Run, toolbar_);

    exportButton_ = new quesail::ui::Button(
        QStringLiteral("导出"), QStringLiteral("exportBiDashboardMenu"),
        quesail::ui::QuickActionIcon::Export, toolbar_);
    exportMenu_ = new QMenu(exportButton_);
    exportMenu_->addAction(QStringLiteral("导出 HTML 报表"), this, &BiDashboardPane::exportHtmlReport);
    exportMenu_->addAction(QStringLiteral("导出长图 PNG"), this, &BiDashboardPane::exportPngSnapshot);
    exportButton_->setMenu(exportMenu_);
    exportButton_->setPopupMode(QToolButton::InstantPopup);

    toolbarRow->addWidget(newDashboardButton_);
    toolbarRow->addWidget(settingsButton_);
    toolbarRow->addWidget(addCardButton_);
    toolbarRow->addWidget(templatesButton_);
    toolbarRow->addWidget(refreshAllButton_);
    toolbarRow->addWidget(pauseRefreshButton_);
    toolbarRow->addWidget(presentButton_);
    toolbarRow->addWidget(exportButton_);
    toolbarRow->addStretch(1);

    statusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("就绪"), QStringLiteral("dev"), toolbar_);
    toolbarRow->addWidget(statusBadge_);
    rootLayout->addWidget(toolbar_);

    // ─── Presentation mode minimal exit bar ─────────────────────────
    presentationBar_ = new QWidget(this);
    presentationBar_->setObjectName(QStringLiteral("biPresentationBar"));
    auto *pBarRow = new QHBoxLayout(presentationBar_);
    pBarRow->setContentsMargins(16, 8, 16, 8);
    presentationTitle_ = new QLabel(presentationBar_);
    presentationTitle_->setObjectName(QStringLiteral("sectionTitle"));
    auto *exitPresentBtn = new quesail::ui::Button(
        QStringLiteral("退出演示"), QStringLiteral("exitBiPresentation"),
        quesail::ui::QuickActionIcon::Stop, presentationBar_);
    pBarRow->addWidget(presentationTitle_);
    pBarRow->addStretch(1);
    pBarRow->addWidget(exitPresentBtn);
    rootLayout->addWidget(presentationBar_);
    presentationBar_->hide();

    // ─── Scrollable canvas body ─────────────────────────────────────
    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);

    auto *canvasContainer = new QWidget(scrollArea_);
    canvasContainer->setObjectName(QStringLiteral("biCanvasContainer"));
    auto *canvasLayout = new QVBoxLayout(canvasContainer);
    canvasLayout->setContentsMargins(16, 14, 16, 18);
    canvasLayout->setSpacing(12);

    // Executive Hero Header
    heroBanner_ = new QFrame(canvasContainer);
    heroBanner_->setObjectName(QStringLiteral("biHeroBanner"));
    auto *heroLay = new QHBoxLayout(heroBanner_);
    heroLay->setContentsMargins(18, 14, 18, 14);
    heroLay->setSpacing(14);
    auto *heroTextCol = new QVBoxLayout;
    heroTextCol->setSpacing(3);
    heroTitle_ = new QLabel(heroBanner_);
    QFont hf = quesail::ui::adjustedFont(heroTitle_->font(), 5.0, 16.0);
    hf.setWeight(QFont::Bold);
    heroTitle_->setFont(hf);
    heroDesc_ = new QLabel(heroBanner_);
    heroDesc_->setObjectName(QStringLiteral("muted"));
    heroTextCol->addWidget(heroTitle_);
    heroTextCol->addWidget(heroDesc_);
    heroLay->addLayout(heroTextCol, 1);
    heroMeta_ = new QLabel(heroBanner_);
    heroMeta_->setObjectName(QStringLiteral("muted"));
    heroLay->addWidget(heroMeta_);
    canvasLayout->addWidget(heroBanner_);

    // Global Parameter Filter Bar
    filterBar_ = new QFrame(canvasContainer);
    filterBar_->setObjectName(QStringLiteral("biFilterBar"));
    filterRow_ = new QHBoxLayout(filterBar_);
    filterRow_->setContentsMargins(14, 8, 14, 8);
    filterRow_->setSpacing(10);
    canvasLayout->addWidget(filterBar_);
    filterBar_->hide();

    // 12-column responsive grid host
    gridHost_ = new QWidget(canvasContainer);
    gridLayout_ = new QGridLayout(gridHost_);
    gridLayout_->setContentsMargins(0, 0, 0, 0);
    gridLayout_->setSpacing(14);
    for (int c = 0; c < kGridColumns; ++c)
        gridLayout_->setColumnStretch(c, 1);
    canvasLayout->addWidget(gridHost_, 1);

    scrollArea_->setWidget(canvasContainer);
    rootLayout->addWidget(scrollArea_, 1);

    connect(dashboardSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0)
            selectDashboardById(dashboardSelect_->itemData(idx).toString());
    });
    connect(newDashboardButton_, &QToolButton::clicked, this, &BiDashboardPane::createNewDashboard);
    connect(settingsButton_, &QToolButton::clicked, this, &BiDashboardPane::editDashboardSettings);
    connect(addCardButton_, &QToolButton::clicked, this, [this] { addCard(quesail::BiCardType::Chart); });
    connect(templatesButton_, &QToolButton::clicked, this, &BiDashboardPane::openTemplatesDialog);
    connect(refreshAllButton_, &QToolButton::clicked, this, &BiDashboardPane::refreshAllCards);
    connect(pauseRefreshButton_, &QToolButton::clicked, this, &BiDashboardPane::togglePauseRefresh);
    connect(presentButton_, &QToolButton::clicked, this, [this] { setPresentationMode(true); });
    connect(exitPresentBtn, &QToolButton::clicked, this, [this] { setPresentationMode(false); });

    autoRefreshTimer_ = new QTimer(this);
    autoRefreshTimer_->setInterval(1000);
    connect(autoRefreshTimer_, &QTimer::timeout, this, &BiDashboardPane::onAutoRefreshTick);
    autoRefreshTimer_->start();

    applyHeroThemeStyles();
    loadInitialDashboards();
}

BiDashboardPane::~BiDashboardPane() {
    if (autoRefreshTimer_)
        autoRefreshTimer_->stop();
    for (const auto &cancel : std::as_const(cardCancellations_)) {
        if (cancel)
            cancel->store(true);
    }
    for (auto &worker : workers_) {
        if (worker.cancel)
            worker.cancel->store(true);
        if (worker.thread.joinable())
            worker.thread.join();
    }
    workers_.clear();
}

void BiDashboardPane::changeEvent(QEvent *event) {
    if (event && (event->type() == QEvent::PaletteChange ||
                  event->type() == QEvent::StyleChange ||
                  event->type() == QEvent::ApplicationPaletteChange)) {
        applyHeroThemeStyles();
    }
    WorkspacePane::changeEvent(event);
}

void BiDashboardPane::applyHeroThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    if (heroBanner_) {
        heroBanner_->setStyleSheet(
            QStringLiteral("QFrame#biHeroBanner { background:%1; border:1px solid %2; border-radius:4px; }")
                .arg(c.bgSurface, c.border));
    }
    if (filterBar_) {
        filterBar_->setStyleSheet(
            QStringLiteral("QFrame#biFilterBar { background:%1; border:1px solid %2; border-radius:4px; }")
                .arg(c.bgSubtle, c.border));
    }
    if (presentationBar_) {
        presentationBar_->setStyleSheet(
            QStringLiteral("QWidget#biPresentationBar { background:%1; border-bottom:1px solid %2; }")
                .arg(c.bgToolbar, c.borderToolbar));
    }
    if (heroTitle_) {
        heroTitle_->setStyleSheet(QStringLiteral("color:%1;").arg(c.textPrimary));
    }
}

QJsonObject BiDashboardPane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("biDashboard")},
        {QStringLiteral("dashboardId"), currentDashboardId_},
    };
}

void BiDashboardPane::setDashboards(const QVector<quesail::BiDashboard> &dashboards) {
    dashboards_ = dashboards;
    if (dashboards_.isEmpty()) {
        quesail::BiDashboard fallback;
        fallback.id = generateUuid();
        fallback.name = QStringLiteral("默认看板");
        dashboards_.push_back(std::move(fallback));
    }
    currentDashboardId_ = dashboards_.first().id;
    populateDashboardSelect();
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
}

void BiDashboardPane::reloadFromDiskAndSelect(const QString &dashboardId) {
    QVector<quesail::BiDashboard> loaded;
    QString err;
    if (!quesail::loadBiDashboards(storagePath_, loaded, &err))
        return;
    if (!loaded.isEmpty())
        dashboards_ = std::move(loaded);
    if (!dashboardId.isEmpty())
        currentDashboardId_ = dashboardId;
    populateDashboardSelect();
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
    refreshAllCards();
}

void BiDashboardPane::setPresentationMode(bool enabled) {
    presentationMode_ = enabled;
    toolbar_->setVisible(!enabled);
    presentationBar_->setVisible(enabled);
    if (const auto *dash = activeDashboard())
        presentationTitle_->setText(dash->name);
    for (auto it = cardWidgets_.cbegin(); it != cardWidgets_.cend(); ++it) {
        const auto &ref = it.value();
        if (ref.moveUpButton) ref.moveUpButton->setVisible(!enabled);
        if (ref.moveDownButton) ref.moveDownButton->setVisible(!enabled);
        if (ref.openSqlButton) ref.openSqlButton->setVisible(!enabled);
        if (ref.editButton) ref.editButton->setVisible(!enabled);
        if (ref.refreshButton) ref.refreshButton->setVisible(!enabled);
        if (ref.removeButton) ref.removeButton->setVisible(!enabled);
    }
}

void BiDashboardPane::loadInitialDashboards() {
    QString err;
    QVector<quesail::BiDashboard> loaded;
    if (!quesail::loadBiDashboards(storagePath_, loaded, &err)) {
        setCardBadge(statusBadge_, QStringLiteral("配置读取失败"), QStringLiteral("warning"));
    }
    if (loaded.isEmpty()) {
        quesail::BiDashboard def;
        def.id = generateUuid();
        def.name = QStringLiteral("默认看板");
        def.description = QStringLiteral("多卡片 SQL 图表与 KPI 分析看板");
        loaded.push_back(std::move(def));
    }
    dashboards_ = std::move(loaded);
    currentDashboardId_ = dashboards_.first().id;
    populateDashboardSelect();
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
}

void BiDashboardPane::saveDashboardsToDisk() {
    QString err;
    if (!quesail::saveBiDashboards(storagePath_, dashboards_, &err)) {
        setCardBadge(statusBadge_, QStringLiteral("保存失败"), QStringLiteral("danger"));
        quesail::ui::MessageDialog::warning(this, QStringLiteral("保存看板失败"), err);
    }
}

void BiDashboardPane::populateDashboardSelect() {
    QSignalBlocker blocker(dashboardSelect_);
    dashboardSelect_->clear();
    int activeIdx = 0;
    for (int i = 0; i < int(dashboards_.size()); ++i) {
        const auto &d = dashboards_.at(i);
        dashboardSelect_->addItem(d.name.isEmpty() ? QStringLiteral("未命名看板") : d.name, d.id);
        if (d.id == currentDashboardId_)
            activeIdx = i;
    }
    if (dashboardSelect_->count() > 0)
        dashboardSelect_->setCurrentIndex(activeIdx);
}

void BiDashboardPane::selectDashboardById(const QString &dashboardId) {
    if (dashboardId == currentDashboardId_)
        return;
    currentDashboardId_ = dashboardId;
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
}

quesail::BiDashboard *BiDashboardPane::activeDashboard() {
    for (auto &d : dashboards_) {
        if (d.id == currentDashboardId_)
            return &d;
    }
    return dashboards_.isEmpty() ? nullptr : &dashboards_.first();
}

const quesail::BiDashboard *BiDashboardPane::activeDashboard() const {
    for (const auto &d : dashboards_) {
        if (d.id == currentDashboardId_)
            return &d;
    }
    return dashboards_.isEmpty() ? nullptr : &dashboards_.first();
}

quesail::BiDashboardCard *BiDashboardPane::findCard(const QString &cardId) {
    auto *dash = activeDashboard();
    if (!dash)
        return nullptr;
    for (auto &card : dash->cards) {
        if (card.id == cardId)
            return &card;
    }
    return nullptr;
}

QString BiDashboardPane::connectionDisplayName(const QString &connectionId) const {
    if (connectionId.isEmpty())
        return QStringLiteral("未绑定连接");
    if (connectionsProvider) {
        for (const auto &p : connectionsProvider()) {
            if (p.id == connectionId)
                return p.name.isEmpty() ? p.database : p.name;
        }
    }
    return QStringLiteral("未知连接");
}

void BiDashboardPane::rebuildHeroAndFilterBar() {
    auto *dash = activeDashboard();
    if (!dash)
        return;

    heroTitle_->setText(dash->name.isEmpty() ? QStringLiteral("未命名看板") : dash->name);
    heroDesc_->setText(dash->description.isEmpty()
                           ? quesail::trText(QStringLiteral("支持 KPI 指标卡、多系列图表、数据表与全局筛选参数"))
                           : dash->description);
    const QString timeStr = lastRefreshAllMs_ > 0
                                ? QDateTime::fromMSecsSinceEpoch(lastRefreshAllMs_).toString(QStringLiteral("HH:mm:ss"))
                                : QStringLiteral("--");
    heroMeta_->setText(quesail::trText(QStringLiteral("%1 张卡片 · 上次刷新 %2"))
                           .arg(int(dash->cards.size()))
                           .arg(timeStr));
    presentationTitle_->setText(heroTitle_->text());
    pauseRefreshButton_->setText(dash->autoRefreshPaused ? QStringLiteral("恢复刷新") : QStringLiteral("暂停刷新"));

    // Rebuild parameter filter bar
    while (QLayoutItem *it = filterRow_->takeAt(0)) {
        if (QWidget *w = it->widget())
            w->deleteLater();
        delete it;
    }
    if (dash->params.isEmpty()) {
        filterBar_->hide();
        return;
    }

    auto *filterIconLbl = new QLabel(QStringLiteral("全局筛选"), filterBar_);
    filterIconLbl->setObjectName(QStringLiteral("sectionTitle"));
    filterRow_->addWidget(filterIconLbl);

    for (int i = 0; i < int(dash->params.size()); ++i) {
        const auto &p = dash->params.at(i);
        auto *lbl = new QLabel(p.label.isEmpty() ? p.name : p.label, filterBar_);
        lbl->setObjectName(QStringLiteral("muted"));
        filterRow_->addWidget(lbl);

        const QString val = p.currentValue.isEmpty() ? p.defaultValue : p.currentValue;
        if (!p.options.isEmpty()) {
            auto *sel = new quesail::ui::Select(filterBar_);
            sel->setMinimumWidth(110);
            for (const QString &opt : p.options)
                sel->addItem(opt, opt);
            const int found = sel->findData(val);
            if (found >= 0) sel->setCurrentIndex(found);
            connect(sel, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, i, sel] {
                if (auto *d = activeDashboard(); d && i < int(d->params.size())) {
                    d->params[i].currentValue = sel->currentData().toString();
                    saveDashboardsToDisk();
                }
            });
            filterRow_->addWidget(sel);
        } else {
            auto *inp = new quesail::ui::TextInput(filterBar_);
            inp->setMinimumWidth(110);
            inp->setMaximumWidth(180);
            inp->setText(val);
            connect(inp, &QLineEdit::editingFinished, this, [this, i, inp] {
                if (auto *d = activeDashboard(); d && i < int(d->params.size())) {
                    d->params[i].currentValue = inp->text().trimmed();
                    saveDashboardsToDisk();
                }
            });
            filterRow_->addWidget(inp);
        }
    }
    filterRow_->addStretch(1);
    auto *applyBtn = new quesail::ui::Button(QStringLiteral("应用筛选"), QStringLiteral("applyBiFilters"),
                                             quesail::ui::QuickActionIcon::Refresh, filterBar_);
    connect(applyBtn, &QToolButton::clicked, this, &BiDashboardPane::refreshAllCards);
    filterRow_->addWidget(applyBtn);
    filterBar_->show();
}

void BiDashboardPane::rebuildCardsGrid() {
    cardWidgets_.clear();
    while (QLayoutItem *item = gridLayout_->takeAt(0)) {
        if (QWidget *w = item->widget())
            w->deleteLater();
        delete item;
    }

    const auto &tc = quesail::activeThemeSpec().colors;
    const auto *dash = activeDashboard();
    if (!dash || dash->cards.isEmpty()) {
        auto *emptyFrame = new QFrame(gridHost_);
        quesail::ui::styleCardPanel(emptyFrame);
        auto *emptyLayout = new QVBoxLayout(emptyFrame);
        emptyLayout->setContentsMargins(32, 56, 32, 56);
        emptyLayout->setSpacing(12);

        auto *title = new QLabel(QStringLiteral("开始构建你的 BI 数据看板"), emptyFrame);
        QFont tf = quesail::ui::adjustedFont(title->font(), 3.0, 14.0);
        tf.setWeight(QFont::DemiBold);
        title->setFont(tf);
        title->setAlignment(Qt::AlignCenter);

        auto *hint = new QLabel(
            QStringLiteral("支持 12 列灵活栅格、KPI 指标卡、10 种现代图表、数据表与全局参数筛选"), emptyFrame);
        hint->setObjectName(QStringLiteral("muted"));
        hint->setAlignment(Qt::AlignCenter);

        auto *ctaRow = new QHBoxLayout;
        ctaRow->setSpacing(10);
        ctaRow->addStretch(1);
        auto *ctaChart = new quesail::ui::PushButton(QStringLiteral("添加图表卡片"), emptyFrame);
        ctaChart->setProperty("primary", true);
        auto *ctaKpi = new quesail::ui::PushButton(QStringLiteral("添加 KPI 指标卡"), emptyFrame);
        auto *ctaTpl = new quesail::ui::PushButton(QStringLiteral("使用模板快速创建"), emptyFrame);
        ctaRow->addWidget(ctaChart);
        ctaRow->addWidget(ctaKpi);
        ctaRow->addWidget(ctaTpl);
        ctaRow->addStretch(1);

        connect(ctaChart, &QPushButton::clicked, this, [this] { addCard(quesail::BiCardType::Chart); });
        connect(ctaKpi, &QPushButton::clicked, this, [this] { addCard(quesail::BiCardType::Kpi); });
        connect(ctaTpl, &QPushButton::clicked, this, &BiDashboardPane::openTemplatesDialog);

        emptyLayout->addWidget(title);
        emptyLayout->addWidget(hint);
        emptyLayout->addSpacing(6);
        emptyLayout->addLayout(ctaRow);
        gridLayout_->addWidget(emptyFrame, 0, 0, 1, kGridColumns);
        gridLayout_->setRowStretch(1, 1);
        updatePaneStatus();
        return;
    }

    int row = 0;
    int col = 0;
    const int cardCount = int(dash->cards.size());
    for (int idx = 0; idx < cardCount; ++idx) {
        const auto &card = dash->cards.at(idx);
        const int span = std::clamp(card.colSpan, 3, kGridColumns);
        if (col > 0 && col + span > kGridColumns) {
            ++row;
            col = 0;
        }

        auto *cardFrame = new QFrame(gridHost_);
        quesail::ui::styleCardPanel(cardFrame);
        cardFrame->setMinimumHeight(std::clamp(card.heightPx, 180, 900));

        auto *cardLayout = new QVBoxLayout(cardFrame);
        cardLayout->setContentsMargins(0, 0, 0, 0);
        cardLayout->setSpacing(0);

        auto *header = new QWidget(cardFrame);
        header->setObjectName(QStringLiteral("resultHeader"));
        header->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *headerRow = new QHBoxLayout(header);
        headerRow->setContentsMargins(12, 7, 10, 7);
        headerRow->setSpacing(6);

        auto *typeBadge = quesail::ui::makeBadgeLabel(
            cardTypeBadgeLabel(card.cardType, card.spec.kind), QStringLiteral("staging"), header);
        headerRow->addWidget(typeBadge);

        auto *titleLbl = new QLabel(card.title.isEmpty() ? QStringLiteral("未命名图表") : card.title, header);
        titleLbl->setObjectName(QStringLiteral("sectionTitle"));
        headerRow->addWidget(titleLbl);

        const QString connLabel = card.cardType == quesail::BiCardType::Markdown
                                      ? QStringLiteral("Markdown")
                                      : connectionDisplayName(card.connectionId);
        auto *badge = quesail::ui::makeBadgeLabel(connLabel, QStringLiteral("dev"), header);
        headerRow->addWidget(badge);
        headerRow->addStretch(1);

        auto *upBtn = new quesail::ui::Button(QStringLiteral("上移"), QStringLiteral("moveBiCardUp"),
                                              quesail::ui::QuickActionIcon::Up, header);
        upBtn->setEnabled(idx > 0);
        auto *downBtn = new quesail::ui::Button(QStringLiteral("下移"), QStringLiteral("moveBiCardDown"),
                                                quesail::ui::QuickActionIcon::Down, header);
        downBtn->setEnabled(idx + 1 < cardCount);
        auto *sqlBtn = new quesail::ui::Button(QStringLiteral("打开 SQL"), QStringLiteral("openBiCardSql"),
                                               quesail::ui::QuickActionIcon::Format, header);
        auto *editBtn = new quesail::ui::Button(QStringLiteral("编辑"), QStringLiteral("editBiCard"),
                                                quesail::ui::QuickActionIcon::Edit, header);
        auto *refreshBtn = new quesail::ui::Button(QStringLiteral("刷新"), QStringLiteral("refreshBiCard"),
                                                   quesail::ui::QuickActionIcon::Refresh, header);
        auto *removeBtn = new quesail::ui::Button(QStringLiteral("移除"), QStringLiteral("removeBiCard"),
                                                  quesail::ui::QuickActionIcon::Remove, header);

        if (card.cardType == quesail::BiCardType::Markdown) {
            sqlBtn->setEnabled(false);
            refreshBtn->setEnabled(false);
        }

        headerRow->addWidget(upBtn);
        headerRow->addWidget(downBtn);
        headerRow->addWidget(sqlBtn);
        headerRow->addWidget(editBtn);
        headerRow->addWidget(refreshBtn);
        headerRow->addWidget(removeBtn);
        if (presentationMode_) {
            upBtn->hide();
            downBtn->hide();
            sqlBtn->hide();
            editBtn->hide();
            refreshBtn->hide();
            removeBtn->hide();
        }
        cardLayout->addWidget(header);

        auto *errorLbl = new QLabel(cardFrame);
        errorLbl->setObjectName(QStringLiteral("biCardErrorLabel"));
        errorLbl->setTextFormat(Qt::PlainText);
        errorLbl->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        errorLbl->setWordWrap(true);
        errorLbl->setStyleSheet(QStringLiteral("QLabel { color:%1; padding:6px 12px; }").arg(tc.danger));
        cardLayout->addWidget(errorLbl);
        errorLbl->hide();

        CardWidgetRef ref;
        ref.frame = cardFrame;
        ref.header = header;
        ref.typeBadge = typeBadge;
        ref.titleLabel = titleLbl;
        ref.statusBadge = badge;
        ref.errorLabel = errorLbl;
        ref.moveUpButton = upBtn;
        ref.moveDownButton = downBtn;
        ref.openSqlButton = sqlBtn;
        ref.editButton = editBtn;
        ref.refreshButton = refreshBtn;
        ref.removeButton = removeBtn;

        const QString cardId = card.id;
        if (card.cardType == quesail::BiCardType::Markdown) {
            auto *mdLbl = new QLabel(cardFrame);
            mdLbl->setTextFormat(Qt::MarkdownText);
            mdLbl->setWordWrap(true);
            mdLbl->setAlignment(Qt::AlignTop | Qt::AlignLeft);
            mdLbl->setMargin(14);
            mdLbl->setText(card.markdownContent);
            cardLayout->addWidget(mdLbl, 1);
            ref.markdownView = mdLbl;
        } else if (card.cardType == quesail::BiCardType::Table) {
            auto *tv = new QTableView(cardFrame);
            auto *model = new ResultModel(tv);
            tv->setModel(model);
            tv->setEditTriggers(QAbstractItemView::NoEditTriggers);
            tv->setAlternatingRowColors(true);
            tv->setShowGrid(false);
            tv->verticalHeader()->hide();
            tv->horizontalHeader()->setStretchLastSection(true);
            cardLayout->addWidget(tv, 1);
            ref.tableView = tv;
            ref.tableModel = model;
            if (cardResults_.contains(cardId))
                model->setResult(cardResults_.value(cardId));
        } else {
            auto *chartView = new ChartViewWidget(cardFrame);
            chartView->setCompactMode(true);
            cardLayout->addWidget(chartView, 1);
            ref.chartView = chartView;
            if (cardResults_.contains(cardId)) {
                const auto &cached = cardResults_.value(cardId);
                chartView->setResult(cached);
                quesail::ChartSpec sp = card.spec;
                if (card.cardType == quesail::BiCardType::Kpi)
                    sp.kind = quesail::ChartKind::Kpi;
                chartView->setSpec(sp);
                setCardBadge(badge, quesail::trText(QStringLiteral("%1 · %2 行")).arg(connLabel).arg(int(cached.rows.size())),
                             cached.truncated ? QStringLiteral("warning") : QStringLiteral("dev"));
            }
        }

        cardWidgets_.insert(cardId, ref);
        connect(upBtn, &QToolButton::clicked, this, [this, cardId] { moveCard(cardId, -1); });
        connect(downBtn, &QToolButton::clicked, this, [this, cardId] { moveCard(cardId, 1); });
        connect(sqlBtn, &QToolButton::clicked, this, [this, cardId] { openCardSqlInQuery(cardId); });
        connect(editBtn, &QToolButton::clicked, this, [this, cardId] { editCard(cardId); });
        connect(refreshBtn, &QToolButton::clicked, this, [this, cardId] { refreshCard(cardId); });
        connect(removeBtn, &QToolButton::clicked, this, [this, cardId] { removeCard(cardId); });

        gridLayout_->addWidget(cardFrame, row, col, 1, span);
        col += span;
        if (col >= kGridColumns) {
            ++row;
            col = 0;
        }
    }

    gridLayout_->setRowStretch(row + 1, 1);
    updatePaneStatus();
}

void BiDashboardPane::createNewDashboard() {
    quesail::ui::DashboardSettingsDialog dlg(nullptr, this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    quesail::BiDashboard created;
    created.id = generateUuid();
    created.name = dlg.dashboardName();
    created.description = dlg.dashboardDescription();
    created.autoRefreshSeconds = dlg.autoRefreshSeconds();
    created.params = dlg.params();
    dashboards_.push_back(created);
    currentDashboardId_ = created.id;

    populateDashboardSelect();
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
    saveDashboardsToDisk();
}

void BiDashboardPane::editDashboardSettings() {
    auto *dash = activeDashboard();
    if (!dash)
        return;
    quesail::ui::DashboardSettingsDialog dlg(dash, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    if (dlg.deleteRequested()) {
        const QString removeId = dash->id;
        for (int i = 0; i < int(dashboards_.size()); ++i) {
            if (dashboards_.at(i).id == removeId) {
                dashboards_.removeAt(i);
                break;
            }
        }
        if (dashboards_.isEmpty()) {
            quesail::BiDashboard def;
            def.id = generateUuid();
            def.name = QStringLiteral("默认看板");
            dashboards_.push_back(std::move(def));
        }
        currentDashboardId_ = dashboards_.first().id;
    } else {
        dash->name = dlg.dashboardName();
        dash->description = dlg.dashboardDescription();
        dash->autoRefreshSeconds = dlg.autoRefreshSeconds();
        dash->params = dlg.params();
    }
    populateDashboardSelect();
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
    saveDashboardsToDisk();
}

void BiDashboardPane::openTemplatesDialog() {
    const auto profiles = connectionsProvider ? connectionsProvider() : QVector<quesail::ConnectionProfile>{};
    quesail::ui::BiTemplateDialog dlg(profiles, static_cast<bool>(aiPromptHandler), this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    if (dlg.useAiPrompt() && aiPromptHandler) {
        aiPromptHandler(dlg.aiPrompt());
        return;
    }
    auto created = dlg.buildDashboard();
    currentDashboardId_ = created.id;
    dashboards_.push_back(std::move(created));
    populateDashboardSelect();
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
    saveDashboardsToDisk();
    refreshAllCards();
}

void BiDashboardPane::addCard(quesail::BiCardType defaultType) {
    auto *dash = activeDashboard();
    if (!dash)
        return;
    const auto profiles = connectionsProvider ? connectionsProvider() : QVector<quesail::ConnectionProfile>{};
    const quesail::ui::BiNamespaceProviders nsProviders{cachedDatabasesProvider, cachedSchemasProvider,
                                                        silentProfileProvider};
    quesail::ui::EditBiCardDialog dlg(profiles, dash->params, nullptr, defaultType, this, nsProviders);
    if (dlg.exec() != QDialog::Accepted)
        return;

    const auto card = dlg.cardData({});
    dash->cards.push_back(card);
    saveDashboardsToDisk();
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
    if (card.cardType != quesail::BiCardType::Markdown)
        refreshCard(card.id);
}

void BiDashboardPane::editCard(const QString &cardId) {
    auto *dash = activeDashboard();
    auto *card = findCard(cardId);
    if (!dash || !card)
        return;
    const auto profiles = connectionsProvider ? connectionsProvider() : QVector<quesail::ConnectionProfile>{};
    const quesail::ui::BiNamespaceProviders nsProviders{cachedDatabasesProvider, cachedSchemasProvider,
                                                        silentProfileProvider};
    quesail::ui::EditBiCardDialog dlg(profiles, dash->params, card, card->cardType, this, nsProviders);
    if (dlg.exec() != QDialog::Accepted)
        return;

    *card = dlg.cardData(cardId);
    saveDashboardsToDisk();
    rebuildCardsGrid();
    if (card->cardType != quesail::BiCardType::Markdown)
        refreshCard(cardId);
}

void BiDashboardPane::moveCard(const QString &cardId, int delta) {
    auto *dash = activeDashboard();
    if (!dash)
        return;
    for (int i = 0; i < int(dash->cards.size()); ++i) {
        if (dash->cards.at(i).id == cardId) {
            const int target = i + delta;
            if (target >= 0 && target < int(dash->cards.size())) {
                dash->cards.swapItemsAt(i, target);
                saveDashboardsToDisk();
                rebuildCardsGrid();
            }
            break;
        }
    }
}

void BiDashboardPane::openCardSqlInQuery(const QString &cardId) {
    const auto *card = findCard(cardId);
    const auto *dash = activeDashboard();
    if (!card || !dash || card->cardType == quesail::BiCardType::Markdown || !openSqlInQueryHandler)
        return;
    const QString resolvedSql = quesail::substituteBiDashboardParams(card->sql, dash->params);
    openSqlInQueryHandler(card->connectionId, card->database, card->schema, resolvedSql, card->title);
}

void BiDashboardPane::removeCard(const QString &cardId) {
    auto *dash = activeDashboard();
    if (!dash)
        return;
    if (const auto cancel = cardCancellations_.take(cardId))
        cancel->store(true);
    cardResults_.remove(cardId);
    cardLastRefreshMs_.remove(cardId);
    for (int i = 0; i < int(dash->cards.size()); ++i) {
        if (dash->cards.at(i).id == cardId) {
            dash->cards.removeAt(i);
            break;
        }
    }
    saveDashboardsToDisk();
    rebuildHeroAndFilterBar();
    rebuildCardsGrid();
}

void BiDashboardPane::refreshAllCards() {
    const auto *dash = activeDashboard();
    if (!dash)
        return;
    lastRefreshAllMs_ = QDateTime::currentMSecsSinceEpoch();
    for (const auto &card : dash->cards) {
        if (card.cardType != quesail::BiCardType::Markdown)
            refreshCard(card.id);
    }
    rebuildHeroAndFilterBar();
}

void BiDashboardPane::refreshCard(const QString &cardId) {
    const auto *dash = activeDashboard();
    const auto *card = findCard(cardId);
    if (!dash || !card || card->cardType == quesail::BiCardType::Markdown)
        return;

    reapFinishedWorkers();
    std::optional<quesail::ConnectionProfile> matchedProfile;
    if (authenticatedProfileProvider)
        matchedProfile = authenticatedProfileProvider(card->connectionId);
    if (!matchedProfile.has_value()) {
        const auto profiles = connectionsProvider ? connectionsProvider() : QVector<quesail::ConnectionProfile>{};
        for (const auto &p : profiles) {
            if (p.id == card->connectionId) {
                matchedProfile = p;
                break;
            }
        }
    }
    if (!matchedProfile.has_value()) {
        if (cardWidgets_.contains(cardId)) {
            const auto &ref = cardWidgets_.value(cardId);
            setCardBadge(ref.statusBadge, QStringLiteral("连接不可用"), QStringLiteral("danger"));
            if (ref.errorLabel) {
                ref.errorLabel->setText(QStringLiteral("找不到配置的数据源连接，请编辑卡片重新选择连接"));
                ref.errorLabel->show();
            }
        }
        return;
    }

    if (const auto prevCancel = cardCancellations_.value(cardId))
        prevCancel->store(true);

    const auto cancel = quesail::cancellation();
    cardCancellations_.insert(cardId, cancel);
    const quint64 generation = cardGenerations_.value(cardId, 0) + 1;
    cardGenerations_.insert(cardId, generation);

    if (cardWidgets_.contains(cardId)) {
        const auto &ref = cardWidgets_.value(cardId);
        setCardBadge(ref.statusBadge, QStringLiteral("查询中"), QStringLiteral("staging"));
        if (ref.errorLabel)
            ref.errorLabel->hide();
    }
    updatePaneStatus();

    quesail::ConnectionProfile profileCopy = *matchedProfile;
    const QString database = card->database.trimmed();
    if (!database.isEmpty() && profileCopy.driver != quesail::DatabaseKind::Kyuubi &&
        profileCopy.driver != quesail::DatabaseKind::BigQuery &&
        !quesail::isFileDatabase(profileCopy.driver) &&
        !quesail::usesOracleSql(profileCopy.driver)) {
        profileCopy.database = database;
    }
    const QString schema = card->schema.trimmed();
    const QString sql = quesail::substituteBiDashboardParams(card->sql, dash->params);
    QPointer<BiDashboardPane> guard(this);
    QObject *dispatchTarget = QCoreApplication::instance();
    auto finished = std::make_shared<std::atomic_bool>(false);

    std::thread worker([guard, dispatchTarget, cardId, generation, profileCopy, schema, sql, cancel, finished]() mutable {
        quesail::QueryResult result;
        QString errorMsg;
        try {
            if (cancel && cancel->load()) {
                result.cancelled = true;
            } else {
                auto db = quesail::connectDatabase(profileCopy);
                if (!db) {
                    errorMsg = QStringLiteral("无法建立数据库连接");
                } else {
                    if (!schema.isEmpty())
                        quesail::applyQuerySchema(*db, profileCopy, schema, cancel);
                    const quesail::QueryLimits limits{5000, 16 * 1024 * 1024, 65536};
                    result = db->execute(sql, limits, cancel);
                    errorMsg = result.error;
                }
            }
        } catch (const std::exception &ex) {
            errorMsg = QString::fromUtf8(ex.what());
        } catch (...) {
            errorMsg = QStringLiteral("执行卡片查询时发生未知错误");
        }
        finished->store(true);
        if (dispatchTarget) {
            QMetaObject::invokeMethod(
                dispatchTarget,
                [guard, cardId, generation, result = std::move(result), errorMsg]() mutable {
                    if (!guard)
                        return;
                    guard->onCardQueryFinished(cardId, generation, result, errorMsg);
                },
                Qt::QueuedConnection);
        }
    });

    workers_.push_back(WorkerHandle{cancel, finished, std::move(worker)});
}

void BiDashboardPane::onCardQueryFinished(const QString &cardId, quint64 generation,
                                          const quesail::QueryResult &result, const QString &error) {
    if (cardGenerations_.value(cardId) != generation)
        return;
    cardCancellations_.remove(cardId);
    cardLastRefreshMs_.insert(cardId, QDateTime::currentMSecsSinceEpoch());
    reapFinishedWorkers();

    if (!cardWidgets_.contains(cardId)) {
        updatePaneStatus();
        return;
    }

    const auto ref = cardWidgets_.value(cardId);
    const auto *card = findCard(cardId);
    const QString connName = card ? connectionDisplayName(card->connectionId) : QString();

    if (result.cancelled) {
        setCardBadge(ref.statusBadge, QStringLiteral("已取消"), QStringLiteral("warning"));
        updatePaneStatus();
        return;
    }
    if (!error.isEmpty()) {
        if (ref.chartView) ref.chartView->clear();
        if (ref.tableModel) ref.tableModel->setResult({});
        setCardBadge(ref.statusBadge, QStringLiteral("执行失败"), QStringLiteral("danger"));
        if (ref.errorLabel) {
            ref.errorLabel->setText(error);
            ref.errorLabel->show();
        }
        updatePaneStatus();
        return;
    }

    cardResults_.insert(cardId, result);
    if (ref.errorLabel) ref.errorLabel->hide();
    if (ref.tableModel) {
        ref.tableModel->setResult(result);
    } else if (ref.chartView) {
        ref.chartView->setResult(result);
        if (card) {
            quesail::ChartSpec sp = card->spec;
            if (card->cardType == quesail::BiCardType::Kpi)
                sp.kind = quesail::ChartKind::Kpi;
            ref.chartView->setSpec(sp);
        }
    }

    const QString badgeText = connName.isEmpty()
                                  ? quesail::trText(QStringLiteral("%1 行")).arg(int(result.rows.size()))
                                  : quesail::trText(QStringLiteral("%1 · %2 行")).arg(connName).arg(int(result.rows.size()));
    setCardBadge(ref.statusBadge, badgeText,
                 result.truncated ? QStringLiteral("warning") : QStringLiteral("dev"));
    updatePaneStatus();
}

void BiDashboardPane::togglePauseRefresh() {
    auto *dash = activeDashboard();
    if (!dash)
        return;
    dash->autoRefreshPaused = !dash->autoRefreshPaused;
    saveDashboardsToDisk();
    pauseRefreshButton_->setText(dash->autoRefreshPaused ? QStringLiteral("恢复刷新") : QStringLiteral("暂停刷新"));
    updatePaneStatus();
}

void BiDashboardPane::exportHtmlReport() {
    const auto *dash = activeDashboard();
    if (!dash)
        return;

    quesail::ui::ExportContext ctx;
    ctx.connection = QStringLiteral("Quesail");
    ctx.database = dash->name.isEmpty() ? QStringLiteral("dashboard") : dash->name;
    const QString filePath = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出 HTML 报表"), ctx, QStringLiteral("bi_report"),
        QStringLiteral("HTML 网页 (*.html *.htm)"));
    if (filePath.isEmpty())
        return;

    const auto coreTheme = quesail::ui::toCoreChartRenderTheme(quesail::ui::buildActiveChartTheme());
    QVector<QPair<QString, QByteArray>> cardSvgs;
    cardSvgs.reserve(int(dash->cards.size()));
    for (const auto &card : dash->cards) {
        if (card.cardType == quesail::BiCardType::Table || card.cardType == quesail::BiCardType::Markdown)
            continue;
        quesail::ChartSpec spec = card.spec;
        if (card.cardType == quesail::BiCardType::Kpi)
            spec.kind = quesail::ChartKind::Kpi;
        if (spec.title.isEmpty())
            spec.title = card.title;
        const auto result = cardResults_.value(card.id);
        const auto series = quesail::buildChartSeries(result, spec);
        const int svgH = card.cardType == quesail::BiCardType::Kpi ? 260 : 480;
        const QByteArray svg = quesail::renderChartSvg(series, spec, 900, svgH, &coreTheme);
        cardSvgs.push_back({card.id, svg});
    }

    const bool dark = quesail::activeThemeSpec().isDark;
    const QByteArray html = quesail::exportBiDashboardHtml(*dash, cardSvgs, dark, &coreTheme, &cardResults_);

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(html) != html.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(
            this, QStringLiteral("导出 HTML 报表失败"),
            quesail::trText(QStringLiteral("无法写入报表文件：\n%1")).arg(file.errorString()));
        return;
    }
    setCardBadge(statusBadge_, QStringLiteral("已导出报表"), QStringLiteral("dev"));
}

void BiDashboardPane::exportPngSnapshot() {
    const auto *dash = activeDashboard();
    if (!dash || !scrollArea_ || !scrollArea_->widget())
        return;
    quesail::ui::ExportContext ctx;
    ctx.connection = QStringLiteral("Quesail");
    ctx.database = dash->name.isEmpty() ? QStringLiteral("dashboard") : dash->name;
    const QString filePath = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出长图 PNG"), ctx, QStringLiteral("bi_snapshot"),
        QStringLiteral("PNG 图片 (*.png)"));
    if (filePath.isEmpty())
        return;
    const QPixmap pm = scrollArea_->widget()->grab();
    if (!pm.save(filePath, "PNG")) {
        quesail::ui::MessageDialog::warning(
            this, QStringLiteral("导出 PNG 失败"),
            quesail::trText(QStringLiteral("无法写入图片文件：\n%1")).arg(filePath));
        return;
    }
    setCardBadge(statusBadge_, QStringLiteral("已导出报表"), QStringLiteral("dev"));
}

void BiDashboardPane::setCardBadge(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto &p = quesail::activeThemeSpec().colors;
    QString bg = p.bgSubtle, fg = p.textSecondary, border = p.border;
    if (kind == QLatin1String("danger")) {
        bg = p.badgeProdBg; fg = p.badgeProdFg; border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg; fg = p.badgeStagingFg; border = fg;
    } else if (kind == QLatin1String("warning")) {
        bg = p.badgeTestBg; fg = p.badgeTestFg; border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg; fg = p.badgeDevFg; border = fg;
    }
    badge->setText(text);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:3px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

void BiDashboardPane::updatePaneStatus() {
    const int activeWorkers = int(cardCancellations_.size());
    const auto *dash = activeDashboard();
    const int cardCount = dash ? int(dash->cards.size()) : 0;
    if (activeWorkers > 0) {
        setCardBadge(statusBadge_, quesail::trText(QStringLiteral("正在刷新 %1 项")).arg(activeWorkers),
                     QStringLiteral("staging"));
    } else if (dash && dash->autoRefreshPaused) {
        setCardBadge(statusBadge_, QStringLiteral("已暂停"), QStringLiteral("warning"));
    } else {
        setCardBadge(statusBadge_, quesail::trText(QStringLiteral("%1 张卡片")).arg(cardCount),
                     QStringLiteral("dev"));
    }
}

void BiDashboardPane::reapFinishedWorkers() {
    for (auto it = workers_.begin(); it != workers_.end();) {
        if (it->finished && it->finished->load()) {
            if (it->thread.joinable())
                it->thread.join();
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }
}

void BiDashboardPane::onAutoRefreshTick() {
    const auto *dash = activeDashboard();
    if (!dash || dash->autoRefreshPaused)
        return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (const auto &card : dash->cards) {
        if (card.cardType == quesail::BiCardType::Markdown)
            continue;
        const int intervalSec = card.refreshSeconds > 0 ? card.refreshSeconds : dash->autoRefreshSeconds;
        if (intervalSec <= 0 || cardCancellations_.contains(card.id))
            continue;
        const qint64 lastMs = cardLastRefreshMs_.value(card.id, 0);
        if (lastMs == 0 || (nowMs - lastMs) >= static_cast<qint64>(intervalSec) * 1000)
            refreshCard(card.id);
    }
}
