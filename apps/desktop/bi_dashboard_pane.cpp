#include "bi_dashboard_pane.hpp"
#include "quesail/i18n.hpp"
#include "chart_view_widget.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/query_context.hpp"

#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>
#include <optional>
#include <utility>

namespace {

QString generateUuid() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString defaultDashboardStoragePath() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return QDir(base.isEmpty() ? QDir::homePath() : base).filePath(QStringLiteral("bi_dashboards.json"));
}

class NewDashboardDialog final : public quesail::ui::Dialog {
public:
    explicit NewDashboardDialog(QWidget *parent = nullptr) : quesail::ui::Dialog(parent) {
        setWindowTitle(QStringLiteral("新建看板"));
        setMinimumWidth(420);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(18, 16, 18, 14);
        root->setSpacing(12);

        auto *form = new QFormLayout;
        form->setSpacing(8);
        nameInput_ = new quesail::ui::TextInput(this);
        nameInput_->setPlaceholderText(QStringLiteral("例如：核心业务指标看板"));
        descInput_ = new quesail::ui::TextInput(this);
        descInput_->setPlaceholderText(QStringLiteral("可选说明"));
        form->addRow(QStringLiteral("看板名称"), nameInput_);
        form->addRow(QStringLiteral("看板描述"), descInput_);
        root->addLayout(form);

        auto *buttons = new quesail::ui::FormButtons(this);
        connect(buttons, &QDialogButtonBox::accepted, this, [this] {
            if (nameInput_->text().trimmed().isEmpty()) {
                quesail::ui::MessageDialog::warning(this, QStringLiteral("提示"), QStringLiteral("请输入看板名称"));
                nameInput_->setFocus();
                return;
            }
            accept();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        root->addWidget(buttons);
    }

    QString dashboardName() const { return nameInput_->text().trimmed(); }
    QString dashboardDescription() const { return descInput_->text().trimmed(); }

private:
    quesail::ui::TextInput *nameInput_ = nullptr;
    quesail::ui::TextInput *descInput_ = nullptr;
};

class EditCardDialog final : public quesail::ui::Dialog {
public:
    EditCardDialog(const QVector<quesail::ConnectionProfile> &connections,
                   const quesail::BiDashboardCard *existing,
                   QWidget *parent = nullptr)
        : quesail::ui::Dialog(parent) {
        setWindowTitle(existing ? QStringLiteral("编辑图表卡片") : QStringLiteral("添加图表卡片"));
        setMinimumSize(560, 500);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(18, 16, 18, 14);
        root->setSpacing(12);

        auto *form = new QFormLayout;
        form->setSpacing(8);

        connectionSelect_ = new quesail::ui::Select(this);
        connectionSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
        for (const auto &profile : connections) {
            const QString label = profile.database.isEmpty()
                                      ? profile.name
                                      : QStringLiteral("%1 (%2)").arg(profile.name, profile.database);
            connectionSelect_->addItem(quesail::ui::connectionListIcon(profile.driver), label, profile.id);
        }
        if (connectionSelect_->count() == 0)
            connectionSelect_->addItem(QStringLiteral("暂无可用连接"), QString());
        form->addRow(QStringLiteral("数据源连接"), connectionSelect_);

        titleInput_ = new quesail::ui::TextInput(this);
        titleInput_->setPlaceholderText(QStringLiteral("例如：每日订单金额统计"));
        form->addRow(QStringLiteral("卡片标题"), titleInput_);

        schemaInput_ = new quesail::ui::TextInput(this);
        schemaInput_->setPlaceholderText(QStringLiteral("可选 Schema"));
        form->addRow(QStringLiteral("默认 Schema"), schemaInput_);

        auto *specRow = new QHBoxLayout;
        specRow->setSpacing(8);
        kindSelect_ = new quesail::ui::Select(this);
        kindSelect_->addItem(QStringLiteral("柱状图"), static_cast<int>(quesail::ChartKind::Bar));
        kindSelect_->addItem(QStringLiteral("折线图"), static_cast<int>(quesail::ChartKind::Line));
        kindSelect_->addItem(QStringLiteral("面积图"), static_cast<int>(quesail::ChartKind::Area));
        kindSelect_->addItem(QStringLiteral("饼图"), static_cast<int>(quesail::ChartKind::Pie));
        kindSelect_->addItem(QStringLiteral("散点图"), static_cast<int>(quesail::ChartKind::Scatter));

        aggSelect_ = new quesail::ui::Select(this);
        aggSelect_->addItem(QStringLiteral("原始值"), static_cast<int>(quesail::ChartAggregation::Raw));
        aggSelect_->addItem(QStringLiteral("求和"), static_cast<int>(quesail::ChartAggregation::Sum));
        aggSelect_->addItem(QStringLiteral("计数"), static_cast<int>(quesail::ChartAggregation::Count));
        aggSelect_->addItem(QStringLiteral("均值"), static_cast<int>(quesail::ChartAggregation::Avg));
        aggSelect_->addItem(QStringLiteral("最小值"), static_cast<int>(quesail::ChartAggregation::Min));
        aggSelect_->addItem(QStringLiteral("最大值"), static_cast<int>(quesail::ChartAggregation::Max));
        aggSelect_->setCurrentIndex(1);

        specRow->addWidget(kindSelect_, 1);
        specRow->addWidget(aggSelect_, 1);
        form->addRow(QStringLiteral("图表与聚合"), specRow);

        auto *axisRow = new QHBoxLayout;
        axisRow->setSpacing(8);
        xColInput_ = new quesail::ui::NumberInput(this);
        xColInput_->setRange(0, 255);
        xColInput_->setValue(0);
        yColInput_ = new quesail::ui::NumberInput(this);
        yColInput_->setRange(0, 255);
        yColInput_->setValue(1);
        maxCatInput_ = new quesail::ui::NumberInput(this);
        maxCatInput_->setRange(5, 500);
        maxCatInput_->setValue(25);

        axisRow->addWidget(new QLabel(QStringLiteral("X 列索引"), this));
        axisRow->addWidget(xColInput_);
        axisRow->addWidget(new QLabel(QStringLiteral("Y 列索引"), this));
        axisRow->addWidget(yColInput_);
        axisRow->addWidget(new QLabel(QStringLiteral("Top-N"), this));
        axisRow->addWidget(maxCatInput_);
        axisRow->addStretch();
        form->addRow(QStringLiteral("列映射"), axisRow);

        auto *layoutRow = new QHBoxLayout;
        layoutRow->setSpacing(8);
        colSpanSelect_ = new quesail::ui::Select(this);
        colSpanSelect_->addItem(QStringLiteral("半行 (1 列)"), 1);
        colSpanSelect_->addItem(QStringLiteral("整行 (2 列)"), 2);

        refreshInput_ = new quesail::ui::NumberInput(this);
        refreshInput_->setRange(0, 86400);
        refreshInput_->setSuffix(QStringLiteral(" 秒"));
        refreshInput_->setSpecialValueText(QStringLiteral("手动刷新"));

        layoutRow->addWidget(colSpanSelect_);
        layoutRow->addWidget(new QLabel(QStringLiteral("自动刷新"), this));
        layoutRow->addWidget(refreshInput_);
        layoutRow->addStretch();
        form->addRow(QStringLiteral("布局与刷新"), layoutRow);

        root->addLayout(form);

        auto *sqlLabel = new QLabel(QStringLiteral("查询 SQL"), this);
        sqlLabel->setObjectName(QStringLiteral("sectionTitle"));
        root->addWidget(sqlLabel);

        sqlEdit_ = new QPlainTextEdit(this);
        sqlEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        sqlEdit_->setTabStopDistance(sqlEdit_->fontMetrics().horizontalAdvance(QLatin1Char(' ')) * 4);
        sqlEdit_->setPlaceholderText(QStringLiteral("SELECT category, SUM(amount) AS total FROM sales GROUP BY category"));
        sqlEdit_->setMinimumHeight(140);
        root->addWidget(sqlEdit_, 1);

        if (existing) {
            const int connIdx = connectionSelect_->findData(existing->connectionId);
            if (connIdx >= 0)
                connectionSelect_->setCurrentIndex(connIdx);
            titleInput_->setText(existing->title);
            schemaInput_->setText(existing->schema);
            const int kindIdx = kindSelect_->findData(static_cast<int>(existing->spec.kind));
            if (kindIdx >= 0)
                kindSelect_->setCurrentIndex(kindIdx);
            const int aggIdx = aggSelect_->findData(static_cast<int>(existing->spec.aggregation));
            if (aggIdx >= 0)
                aggSelect_->setCurrentIndex(aggIdx);
            xColInput_->setValue(std::max(0, existing->spec.xColumn));
            yColInput_->setValue(std::max(0, existing->spec.yColumn));
            maxCatInput_->setValue(std::clamp(existing->spec.maxCategories, 5, 500));
            const int spanIdx = colSpanSelect_->findData(std::clamp(existing->colSpan, 1, 2));
            if (spanIdx >= 0)
                colSpanSelect_->setCurrentIndex(spanIdx);
            refreshInput_->setValue(std::max(0, existing->refreshSeconds));
            sqlEdit_->setPlainText(existing->sql);
        }

        auto *buttons = new quesail::ui::FormButtons(this);
        connect(buttons, &QDialogButtonBox::accepted, this, [this] {
            if (sqlEdit_->toPlainText().trimmed().isEmpty()) {
                quesail::ui::MessageDialog::warning(this, QStringLiteral("提示"), QStringLiteral("请输入查询 SQL"));
                sqlEdit_->setFocus();
                return;
            }
            accept();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        root->addWidget(buttons);
    }

    quesail::BiDashboardCard cardData(const QString &existingId) const {
        quesail::BiDashboardCard card;
        card.id = existingId.isEmpty() ? generateUuid() : existingId;
        card.title = titleInput_->text().trimmed();
        if (card.title.isEmpty())
            card.title = QStringLiteral("未命名图表");
        card.connectionId = connectionSelect_->currentData().toString();
        card.schema = schemaInput_->text().trimmed();
        card.sql = sqlEdit_->toPlainText().trimmed();
        card.spec.kind = static_cast<quesail::ChartKind>(kindSelect_->currentData().toInt());
        card.spec.aggregation = static_cast<quesail::ChartAggregation>(aggSelect_->currentData().toInt());
        card.spec.xColumn = xColInput_->value();
        card.spec.yColumn = yColInput_->value();
        card.spec.maxCategories = maxCatInput_->value();
        card.spec.title = card.title;
        card.colSpan = colSpanSelect_->currentData().toInt();
        card.refreshSeconds = refreshInput_->value();
        return card;
    }

private:
    quesail::ui::Select *connectionSelect_ = nullptr;
    quesail::ui::TextInput *titleInput_ = nullptr;
    quesail::ui::TextInput *schemaInput_ = nullptr;
    quesail::ui::Select *kindSelect_ = nullptr;
    quesail::ui::Select *aggSelect_ = nullptr;
    quesail::ui::NumberInput *xColInput_ = nullptr;
    quesail::ui::NumberInput *yColInput_ = nullptr;
    quesail::ui::NumberInput *maxCatInput_ = nullptr;
    quesail::ui::Select *colSpanSelect_ = nullptr;
    quesail::ui::NumberInput *refreshInput_ = nullptr;
    QPlainTextEdit *sqlEdit_ = nullptr;
};

} // namespace

BiDashboardPane::BiDashboardPane(const QString &storagePath, QWidget *parent)
    : WorkspacePane(parent),
      storagePath_(storagePath.isEmpty() ? defaultDashboardStoragePath() : storagePath) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("biDashboardPane"));

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // Top toolbar
    auto *toolbar = new QWidget(this);
    toolbar->setObjectName(QStringLiteral("queryViewToolbar"));
    toolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *toolbarRow = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(toolbarRow, 5, 5, 10);
    toolbarRow->setSpacing(6);

    auto *switcherLabel = new QLabel(QStringLiteral("看板"), toolbar);
    switcherLabel->setObjectName(QStringLiteral("muted"));
    toolbarRow->addWidget(switcherLabel);

    dashboardSelect_ = new quesail::ui::Select(toolbar);
    dashboardSelect_->setMinimumWidth(180);
    dashboardSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    toolbarRow->addWidget(dashboardSelect_);

    newDashboardButton_ = new quesail::ui::Button(
        QStringLiteral("新建看板"), QStringLiteral("newBiDashboard"),
        quesail::ui::QuickActionIcon::Bi, toolbar);
    addCardButton_ = new quesail::ui::Button(
        QStringLiteral("添加图表卡片"), QStringLiteral("addBiCard"),
        quesail::ui::QuickActionIcon::Add, toolbar);
    refreshAllButton_ = new quesail::ui::Button(
        QStringLiteral("全部刷新"), QStringLiteral("refreshAllBiCards"),
        quesail::ui::QuickActionIcon::Refresh, toolbar);
    exportHtmlButton_ = new quesail::ui::Button(
        QStringLiteral("导出 HTML 报表"), QStringLiteral("exportBiDashboardHtml"),
        quesail::ui::QuickActionIcon::Export, toolbar);

    toolbarRow->addWidget(newDashboardButton_);
    toolbarRow->addWidget(addCardButton_);
    toolbarRow->addWidget(refreshAllButton_);
    toolbarRow->addWidget(exportHtmlButton_);
    toolbarRow->addStretch(1);

    statusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("就绪"), QStringLiteral("dev"), toolbar);
    toolbarRow->addWidget(statusBadge_);
    rootLayout->addWidget(toolbar);

    // Scrollable 2-column grid body
    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);

    gridHost_ = new QWidget(scrollArea_);
    gridLayout_ = new QGridLayout(gridHost_);
    gridLayout_->setContentsMargins(14, 14, 14, 14);
    gridLayout_->setSpacing(14);
    gridLayout_->setColumnStretch(0, 1);
    gridLayout_->setColumnStretch(1, 1);
    scrollArea_->setWidget(gridHost_);
    rootLayout->addWidget(scrollArea_, 1);

    connect(dashboardSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx < 0)
            return;
        selectDashboardById(dashboardSelect_->itemData(idx).toString());
    });
    connect(newDashboardButton_, &QToolButton::clicked, this, &BiDashboardPane::createNewDashboard);
    connect(addCardButton_, &QToolButton::clicked, this, &BiDashboardPane::addCard);
    connect(refreshAllButton_, &QToolButton::clicked, this, &BiDashboardPane::refreshAllCards);
    connect(exportHtmlButton_, &QToolButton::clicked, this, &BiDashboardPane::exportHtmlReport);

    autoRefreshTimer_ = new QTimer(this);
    autoRefreshTimer_->setInterval(1000);
    connect(autoRefreshTimer_, &QTimer::timeout, this, &BiDashboardPane::onAutoRefreshTick);
    autoRefreshTimer_->start();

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
    rebuildCardsGrid();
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
        def.description = QStringLiteral("多卡片 SQL 图表看板");
        loaded.push_back(std::move(def));
    }
    dashboards_ = std::move(loaded);
    currentDashboardId_ = dashboards_.first().id;
    populateDashboardSelect();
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
    for (int i = 0; i < dashboards_.size(); ++i) {
        const auto &d = dashboards_.at(i);
        const QString title = d.name.isEmpty() ? QStringLiteral("未命名看板") : d.name;
        dashboardSelect_->addItem(title, d.id);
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
        const auto profiles = connectionsProvider();
        for (const auto &p : profiles) {
            if (p.id == connectionId)
                return p.name.isEmpty() ? p.database : p.name;
        }
    }
    return QStringLiteral("未知连接");
}

void BiDashboardPane::rebuildCardsGrid() {
    cardWidgets_.clear();
    while (QLayoutItem *item = gridLayout_->takeAt(0)) {
        if (QWidget *w = item->widget())
            w->deleteLater();
        delete item;
    }

    const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    const auto *dash = activeDashboard();
    if (!dash || dash->cards.isEmpty()) {
        auto *emptyFrame = new QFrame(gridHost_);
        quesail::ui::styleCardPanel(emptyFrame);
        auto *emptyLayout = new QVBoxLayout(emptyFrame);
        emptyLayout->setContentsMargins(24, 48, 24, 48);
        emptyLayout->setSpacing(8);

        auto *title = new QLabel(QStringLiteral("当前看板暂无图表卡片"), emptyFrame);
        title->setObjectName(QStringLiteral("sectionTitle"));
        title->setAlignment(Qt::AlignCenter);

        auto *hint = new QLabel(QStringLiteral("点击上方工具栏的“添加图表卡片”配置 SQL 与图表映射"), emptyFrame);
        hint->setObjectName(QStringLiteral("muted"));
        hint->setAlignment(Qt::AlignCenter);

        emptyLayout->addWidget(title);
        emptyLayout->addWidget(hint);
        gridLayout_->addWidget(emptyFrame, 0, 0, 1, 2);
        gridLayout_->setRowStretch(1, 1);
        updatePaneStatus();
        return;
    }

    int row = 0;
    int col = 0;
    for (const auto &card : dash->cards) {
        const int span = std::clamp(card.colSpan, 1, 2);
        if (span == 2 && col != 0) {
            ++row;
            col = 0;
        }

        auto *cardFrame = new QFrame(gridHost_);
        quesail::ui::styleCardPanel(cardFrame);
        cardFrame->setMinimumHeight(360);

        auto *cardLayout = new QVBoxLayout(cardFrame);
        cardLayout->setContentsMargins(0, 0, 0, 0);
        cardLayout->setSpacing(0);

        auto *header = new QWidget(cardFrame);
        header->setObjectName(QStringLiteral("resultHeader"));
        header->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *headerRow = new QHBoxLayout(header);
        headerRow->setContentsMargins(12, 8, 10, 8);
        headerRow->setSpacing(8);

        auto *titleLbl = new QLabel(card.title.isEmpty() ? QStringLiteral("未命名图表") : card.title, header);
        titleLbl->setObjectName(QStringLiteral("sectionTitle"));
        headerRow->addWidget(titleLbl);

        const QString connLabel = connectionDisplayName(card.connectionId);
        auto *badge = quesail::ui::makeBadgeLabel(connLabel, QStringLiteral("staging"), header);
        headerRow->addWidget(badge);
        headerRow->addStretch(1);

        auto *editBtn = new quesail::ui::Button(
            QStringLiteral("编辑"), QStringLiteral("editBiCard"),
            quesail::ui::QuickActionIcon::Edit, header);
        auto *refreshBtn = new quesail::ui::Button(
            QStringLiteral("刷新"), QStringLiteral("refreshBiCard"),
            quesail::ui::QuickActionIcon::Refresh, header);
        auto *removeBtn = new quesail::ui::Button(
            QStringLiteral("移除"), QStringLiteral("removeBiCard"),
            quesail::ui::QuickActionIcon::Remove, header);

        headerRow->addWidget(editBtn);
        headerRow->addWidget(refreshBtn);
        headerRow->addWidget(removeBtn);
        cardLayout->addWidget(header);

        auto *errorLbl = new QLabel(cardFrame);
        errorLbl->setObjectName(QStringLiteral("biCardErrorLabel"));
        errorLbl->setTextFormat(Qt::PlainText);
        errorLbl->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        errorLbl->setWordWrap(true);
        errorLbl->setStyleSheet(QStringLiteral("QLabel { color:%1; padding:6px 12px; }").arg(palette.danger));
        errorLbl->hide();
        cardLayout->addWidget(errorLbl);

        auto *chartView = new ChartViewWidget(cardFrame);
        chartView->setMinimumHeight(290);
        cardLayout->addWidget(chartView, 1);

        CardWidgetRef ref;
        ref.frame = cardFrame;
        ref.titleLabel = titleLbl;
        ref.statusBadge = badge;
        ref.errorLabel = errorLbl;
        ref.editButton = editBtn;
        ref.refreshButton = refreshBtn;
        ref.removeButton = removeBtn;
        ref.chartView = chartView;
        cardWidgets_.insert(card.id, ref);

        if (cardResults_.contains(card.id)) {
            const auto &cached = cardResults_.value(card.id);
            chartView->setResult(cached);
            applySpecToChartWidget(chartView, card.spec);
            setCardBadge(badge, quesail::trText(QStringLiteral("%1 · %2 行")).arg(connLabel).arg(cached.rows.size()),
                         cached.truncated ? QStringLiteral("warning") : QStringLiteral("dev"));
        }

        const QString cardId = card.id;
        connect(editBtn, &QToolButton::clicked, this, [this, cardId] { editCard(cardId); });
        connect(refreshBtn, &QToolButton::clicked, this, [this, cardId] { refreshCard(cardId); });
        connect(removeBtn, &QToolButton::clicked, this, [this, cardId] { removeCard(cardId); });

        gridLayout_->addWidget(cardFrame, row, col, 1, span);
        col += span;
        if (col >= 2) {
            ++row;
            col = 0;
        }
    }

    gridLayout_->setRowStretch(row + 1, 1);
    updatePaneStatus();
}

void BiDashboardPane::createNewDashboard() {
    NewDashboardDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    quesail::BiDashboard created;
    created.id = generateUuid();
    created.name = dlg.dashboardName();
    created.description = dlg.dashboardDescription();
    dashboards_.push_back(created);
    currentDashboardId_ = created.id;

    populateDashboardSelect();
    rebuildCardsGrid();
    saveDashboardsToDisk();
}

void BiDashboardPane::addCard() {
    auto *dash = activeDashboard();
    if (!dash)
        return;

    const QVector<quesail::ConnectionProfile> profiles =
        connectionsProvider ? connectionsProvider() : QVector<quesail::ConnectionProfile>{};

    EditCardDialog dlg(profiles, nullptr, this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    const auto card = dlg.cardData({});
    dash->cards.push_back(card);
    saveDashboardsToDisk();
    rebuildCardsGrid();
    refreshCard(card.id);
}

void BiDashboardPane::editCard(const QString &cardId) {
    auto *card = findCard(cardId);
    if (!card)
        return;

    const QVector<quesail::ConnectionProfile> profiles =
        connectionsProvider ? connectionsProvider() : QVector<quesail::ConnectionProfile>{};

    EditCardDialog dlg(profiles, card, this);
    if (dlg.exec() != QDialog::Accepted)
        return;

    *card = dlg.cardData(cardId);
    saveDashboardsToDisk();
    rebuildCardsGrid();
    refreshCard(cardId);
}

void BiDashboardPane::removeCard(const QString &cardId) {
    auto *dash = activeDashboard();
    if (!dash)
        return;

    if (const auto cancel = cardCancellations_.take(cardId))
        cancel->store(true);
    cardResults_.remove(cardId);
    cardLastRefreshMs_.remove(cardId);

    for (int i = 0; i < dash->cards.size(); ++i) {
        if (dash->cards.at(i).id == cardId) {
            dash->cards.removeAt(i);
            break;
        }
    }
    saveDashboardsToDisk();
    rebuildCardsGrid();
}

void BiDashboardPane::refreshAllCards() {
    const auto *dash = activeDashboard();
    if (!dash)
        return;
    for (const auto &card : dash->cards)
        refreshCard(card.id);
}

void BiDashboardPane::refreshCard(const QString &cardId) {
    const auto *card = findCard(cardId);
    if (!card)
        return;

    reapFinishedWorkers();

    const QVector<quesail::ConnectionProfile> profiles =
        connectionsProvider ? connectionsProvider() : QVector<quesail::ConnectionProfile>{};

    std::optional<quesail::ConnectionProfile> matchedProfile;
    for (const auto &p : profiles) {
        if (p.id == card->connectionId) {
            matchedProfile = p;
            break;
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

    const quesail::ConnectionProfile profileCopy = *matchedProfile;
    const QString schema = card->schema;
    const QString sql = card->sql;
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
        if (ref.chartView)
            ref.chartView->clear();
        setCardBadge(ref.statusBadge, QStringLiteral("执行失败"), QStringLiteral("danger"));
        if (ref.errorLabel) {
            ref.errorLabel->setText(error);
            ref.errorLabel->show();
        }
        updatePaneStatus();
        return;
    }

    cardResults_.insert(cardId, result);
    if (ref.errorLabel)
        ref.errorLabel->hide();
    if (ref.chartView) {
        ref.chartView->setResult(result);
        if (card)
            applySpecToChartWidget(ref.chartView, card->spec);
    }

    const QString badgeText = connName.isEmpty()
                                  ? quesail::trText(QStringLiteral("%1 行")).arg(result.rows.size())
                                  : quesail::trText(QStringLiteral("%1 · %2 行")).arg(connName).arg(result.rows.size());
    setCardBadge(ref.statusBadge, badgeText,
                 result.truncated ? QStringLiteral("warning") : QStringLiteral("dev"));
    updatePaneStatus();
}

void BiDashboardPane::applySpecToChartWidget(ChartViewWidget *chartView, const quesail::ChartSpec &spec) {
    if (!chartView)
        return;
    const auto combos = chartView->findChildren<QComboBox *>();
    if (combos.size() >= 4) {
        auto *kindCombo = combos.at(0);
        auto *xCombo = combos.at(1);
        auto *yCombo = combos.at(2);
        auto *aggCombo = combos.at(3);

        const int kindIdx = kindCombo->findData(static_cast<int>(spec.kind));
        if (kindIdx >= 0)
            kindCombo->setCurrentIndex(kindIdx);
        if (spec.xColumn >= 0 && spec.xColumn < xCombo->count())
            xCombo->setCurrentIndex(spec.xColumn);
        if (spec.yColumn >= 0 && spec.yColumn < yCombo->count())
            yCombo->setCurrentIndex(spec.yColumn);
        const int aggIdx = aggCombo->findData(static_cast<int>(spec.aggregation));
        if (aggIdx >= 0)
            aggCombo->setCurrentIndex(aggIdx);
    }
    if (auto *topN = chartView->findChild<QSpinBox *>()) {
        topN->setValue(std::clamp(spec.maxCategories, topN->minimum(), topN->maximum()));
    }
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

    QVector<QPair<QString, QByteArray>> cardSvgs;
    cardSvgs.reserve(dash->cards.size());
    for (const auto &card : dash->cards) {
        quesail::ChartSpec spec = card.spec;
        if (spec.title.isEmpty())
            spec.title = card.title;
        const auto result = cardResults_.value(card.id);
        const auto series = quesail::buildChartSeries(result, spec);
        const QByteArray svg = quesail::renderChartSvg(series, spec, 900, 500);
        cardSvgs.push_back({card.id, svg});
    }

    const bool dark = quesail::ui::currentThemeMode() == quesail::ui::ThemeMode::Dark;
    const QByteArray html = quesail::exportBiDashboardHtml(*dash, cardSvgs, dark);

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(html) != html.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(
            this, QStringLiteral("导出 HTML 报表失败"),
            quesail::trText(QStringLiteral("无法写入报表文件：\n%1")).arg(file.errorString()));
        return;
    }

    setCardBadge(statusBadge_, QStringLiteral("已导出报表"), QStringLiteral("dev"));
}

void BiDashboardPane::setCardBadge(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    QString bg = p.bgSubtle, fg = p.textSecondary, border = p.border;
    if (kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    badge->setText(text);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

void BiDashboardPane::updatePaneStatus() {
    const int activeWorkers = cardCancellations_.size();
    const auto *dash = activeDashboard();
    const int cardCount = dash ? dash->cards.size() : 0;
    if (activeWorkers > 0) {
        setCardBadge(statusBadge_, quesail::trText(QStringLiteral("正在刷新 %1 项")).arg(activeWorkers), QStringLiteral("staging"));
    } else {
        setCardBadge(statusBadge_, quesail::trText(QStringLiteral("%1 张卡片")).arg(cardCount), QStringLiteral("dev"));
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
    if (!dash)
        return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (const auto &card : dash->cards) {
        if (card.refreshSeconds <= 0)
            continue;
        if (cardCancellations_.contains(card.id))
            continue;
        const qint64 lastMs = cardLastRefreshMs_.value(card.id, 0);
        if (lastMs == 0 || (nowMs - lastMs) >= static_cast<qint64>(card.refreshSeconds) * 1000) {
            refreshCard(card.id);
        }
    }
}
