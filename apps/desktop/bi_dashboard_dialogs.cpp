// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "bi_dashboard_dialogs.hpp"
#include "chart_view_widget.hpp"
#include "message_dialog.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QThread>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <memory>

namespace quesail::ui {
namespace {

constexpr int kCardLabelMinWidth = 72;

QString newUuid() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

void configureFormLayout(QFormLayout *form) {
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
}

QLabel *makeFieldLabel(const QString &text, QWidget *parent, bool inlineGap = false) {
    auto *label = new QLabel(text, parent);
    label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    if (inlineGap)
        label->setContentsMargins(10, 0, 0, 0);
    else
        label->setMinimumWidth(kCardLabelMinWidth);
    return label;
}

QFrame *makeCardSection(QWidget *parent, const QString &title, QVBoxLayout **outBody,
                        QWidget *headerTrailing = nullptr) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    auto *body = new QVBoxLayout(card);
    body->setContentsMargins(14, 12, 14, 12);
    body->setSpacing(10);

    auto *header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(8);
    auto *titleLabel = new QLabel(title, card);
    titleLabel->setObjectName(QStringLiteral("sectionTitle"));
    header->addWidget(titleLabel);
    header->addStretch(1);
    if (headerTrailing) {
        headerTrailing->setParent(card);
        header->addWidget(headerTrailing);
    }
    body->addLayout(header);

    if (outBody)
        *outBody = body;
    return card;
}

void populateChartKinds(Select *sel) {
    sel->addItem(QStringLiteral("柱状图"), static_cast<int>(ChartKind::Bar));
    sel->addItem(QStringLiteral("横向条形图"), static_cast<int>(ChartKind::HorizontalBar));
    sel->addItem(QStringLiteral("堆叠柱状图"), static_cast<int>(ChartKind::StackedBar));
    sel->addItem(QStringLiteral("折线图"), static_cast<int>(ChartKind::Line));
    sel->addItem(QStringLiteral("面积图"), static_cast<int>(ChartKind::Area));
    sel->addItem(QStringLiteral("环形图"), static_cast<int>(ChartKind::Donut));
    sel->addItem(QStringLiteral("饼图"), static_cast<int>(ChartKind::Pie));
    sel->addItem(QStringLiteral("组合图"), static_cast<int>(ChartKind::Combo));
    sel->addItem(QStringLiteral("散点图"), static_cast<int>(ChartKind::Scatter));
    sel->addItem(QStringLiteral("KPI 指标卡"), static_cast<int>(ChartKind::Kpi));
}

} // namespace

// ─── DashboardSettingsDialog ────────────────────────────────────────

DashboardSettingsDialog::DashboardSettingsDialog(const BiDashboard *existing, QWidget *parent)
    : Dialog(parent) {
    setWindowTitle(existing ? QStringLiteral("看板设置") : QStringLiteral("新建看板"));
    setMinimumSize(560, 440);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(12);

    auto *basicCard = new QFrame(this);
    styleCardPanel(basicCard);
    auto *form = new QFormLayout(basicCard);
    form->setContentsMargins(14, 12, 14, 12);
    configureFormLayout(form);
    nameInput_ = new TextInput(basicCard);
    nameInput_->setPlaceholderText(QStringLiteral("例如：核心业务指标看板"));
    descInput_ = new TextInput(basicCard);
    descInput_->setPlaceholderText(QStringLiteral("可选说明"));
    autoRefreshInput_ = new NumberInput(basicCard);
    autoRefreshInput_->setRange(0, 86400);
    autoRefreshInput_->setMinimumWidth(150);
    autoRefreshInput_->setSuffix(QStringLiteral(" 秒"));
    autoRefreshInput_->setSpecialValueText(QStringLiteral("不自动刷新"));
    auto *refreshRow = new QHBoxLayout;
    refreshRow->setContentsMargins(0, 0, 0, 0);
    refreshRow->addWidget(autoRefreshInput_);
    refreshRow->addStretch(1);
    form->addRow(QStringLiteral("看板名称"), nameInput_);
    form->addRow(QStringLiteral("看板描述"), descInput_);
    form->addRow(QStringLiteral("默认刷新间隔"), refreshRow);
    root->addWidget(basicCard);

    auto *paramHeader = new QHBoxLayout;
    auto *paramTitle = new QLabel(QStringLiteral("全局筛选参数"), this);
    paramTitle->setObjectName(QStringLiteral("sectionTitle"));
    auto *paramHint = new QLabel(QStringLiteral("在 SQL 中用 {{变量名}} 引用"), this);
    paramHint->setObjectName(QStringLiteral("muted"));
    auto *addParamBtn = new Button(QStringLiteral("添加参数"), QStringLiteral("addBiParam"),
                                   QuickActionIcon::Add, this);
    auto *delParamBtn = new Button(QStringLiteral("移除选中"), QStringLiteral("removeBiParam"),
                                   QuickActionIcon::Remove, this);
    paramHeader->addWidget(paramTitle);
    paramHeader->addWidget(paramHint);
    paramHeader->addStretch(1);
    paramHeader->addWidget(addParamBtn);
    paramHeader->addWidget(delParamBtn);
    root->addLayout(paramHeader);

    paramsTable_ = new QTableWidget(0, 4, this);
    paramsTable_->setHorizontalHeaderLabels(
        QStringList{QStringLiteral("变量名"), QStringLiteral("显示标签"),
                    QStringLiteral("默认值"), QStringLiteral("候选项（逗号分隔）")});
    paramsTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    paramsTable_->horizontalHeader()->setStretchLastSection(true);
    paramsTable_->verticalHeader()->hide();
    paramsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    paramsTable_->setMinimumHeight(140);
    root->addWidget(paramsTable_, 1);

    if (existing) {
        nameInput_->setText(existing->name);
        descInput_->setText(existing->description);
        autoRefreshInput_->setValue(std::max(0, existing->autoRefreshSeconds));
        for (const auto &p : existing->params)
            addParamRow(p);
    }

    connect(addParamBtn, &QToolButton::clicked, this, [this] { addParamRow(); });
    connect(delParamBtn, &QToolButton::clicked, this, [this] {
        const int row = paramsTable_->currentRow();
        if (row >= 0)
            paramsTable_->removeRow(row);
    });

    auto *footer = new QHBoxLayout;
    if (existing) {
        auto *deleteBtn = new PushButton(QStringLiteral("删除看板"), this);
        connect(deleteBtn, &QPushButton::clicked, this, [this] {
            if (MessageDialog::question(this, QStringLiteral("删除看板"),
                                        QStringLiteral("确定删除当前看板及其全部卡片吗？"))) {
                deleteRequested_ = true;
                accept();
            }
        });
        footer->addWidget(deleteBtn);
    }
    footer->addStretch(1);
    auto *buttons = new FormButtons(this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (nameInput_->text().trimmed().isEmpty()) {
            MessageDialog::warning(this, QStringLiteral("提示"), QStringLiteral("请输入看板名称"));
            nameInput_->setFocus();
            return;
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    footer->addWidget(buttons);
    root->addLayout(footer);
}

void DashboardSettingsDialog::addParamRow(const BiDashboardParam &p) {
    const int row = paramsTable_->rowCount();
    paramsTable_->insertRow(row);
    paramsTable_->setItem(row, 0, new QTableWidgetItem(p.name));
    paramsTable_->setItem(row, 1, new QTableWidgetItem(p.label));
    paramsTable_->setItem(row, 2, new QTableWidgetItem(p.defaultValue));
    paramsTable_->setItem(row, 3, new QTableWidgetItem(p.options.join(QStringLiteral(","))));
}

QString DashboardSettingsDialog::dashboardName() const { return nameInput_->text().trimmed(); }
QString DashboardSettingsDialog::dashboardDescription() const { return descInput_->text().trimmed(); }
int DashboardSettingsDialog::autoRefreshSeconds() const { return autoRefreshInput_->value(); }

QVector<BiDashboardParam> DashboardSettingsDialog::params() const {
    QVector<BiDashboardParam> out;
    for (int r = 0; r < paramsTable_->rowCount(); ++r) {
        auto cellText = [&](int col) {
            const auto *it = paramsTable_->item(r, col);
            return it ? it->text().trimmed() : QString();
        };
        const QString name = cellText(0);
        if (name.isEmpty())
            continue;
        BiDashboardParam p;
        p.name = name;
        p.label = cellText(1).isEmpty() ? name : cellText(1);
        p.defaultValue = cellText(2);
        const QString rawOpts = cellText(3);
        if (!rawOpts.isEmpty()) {
            for (const QString &part : rawOpts.split(QLatin1Char(','))) {
                const QString trimmed = part.trimmed();
                if (!trimmed.isEmpty())
                    p.options.push_back(trimmed);
            }
        }
        out.push_back(std::move(p));
    }
    return out;
}

// ─── EditBiCardDialog ───────────────────────────────────────────────

EditBiCardDialog::EditBiCardDialog(const QVector<ConnectionProfile> &connections,
                                   const QVector<BiDashboardParam> &activeParams,
                                   const BiDashboardCard *existing,
                                   BiCardType defaultType,
                                   QWidget *parent,
                                   BiNamespaceProviders namespaceProviders)
    : Dialog(parent),
      connections_(connections),
      namespaceProviders_(std::move(namespaceProviders)),
      cancel_(std::make_shared<std::atomic_bool>(false)) {
    setWindowTitle(existing ? QStringLiteral("编辑看板卡片") : QStringLiteral("添加看板卡片"));
    setMinimumSize(680, 580);
    resize(720, 640);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(10);

    // Section 1: Basic information
    QVBoxLayout *basicBody = nullptr;
    auto *basicCard = makeCardSection(this, QStringLiteral("基本信息"), &basicBody);
    auto *basicGrid = new QGridLayout;
    basicGrid->setContentsMargins(0, 0, 0, 0);
    basicGrid->setHorizontalSpacing(10);
    basicGrid->setVerticalSpacing(8);

    titleInput_ = new TextInput(basicCard);
    titleInput_->setPlaceholderText(QStringLiteral("例如：每日订单金额统计"));
    basicGrid->addWidget(makeFieldLabel(QStringLiteral("卡片标题"), basicCard), 0, 0);
    basicGrid->addWidget(titleInput_, 0, 1, 1, 5);

    cardTypeSelect_ = new Select(basicCard);
    cardTypeSelect_->addItem(QStringLiteral("图表卡片"), static_cast<int>(BiCardType::Chart));
    cardTypeSelect_->addItem(QStringLiteral("KPI 指标卡"), static_cast<int>(BiCardType::Kpi));
    cardTypeSelect_->addItem(QStringLiteral("数据表卡片"), static_cast<int>(BiCardType::Table));
    cardTypeSelect_->addItem(QStringLiteral("Markdown 说明卡"), static_cast<int>(BiCardType::Markdown));
    cardTypeSelect_->setCurrentIndex(cardTypeSelect_->findData(static_cast<int>(defaultType)));

    colSpanSelect_ = new Select(basicCard);
    colSpanSelect_->addItem(QStringLiteral("1/4 宽 (3 列)"), 3);
    colSpanSelect_->addItem(QStringLiteral("1/3 宽 (4 列)"), 4);
    colSpanSelect_->addItem(QStringLiteral("1/2 宽 (6 列)"), 6);
    colSpanSelect_->addItem(QStringLiteral("2/3 宽 (8 列)"), 8);
    colSpanSelect_->addItem(QStringLiteral("整行 (12 列)"), 12);
    colSpanSelect_->setCurrentIndex(colSpanSelect_->findData(defaultType == BiCardType::Kpi ? 4 : 6));

    heightSelect_ = new Select(basicCard);
    heightSelect_->addItem(QStringLiteral("紧凑 (210px)"), 210);
    heightSelect_->addItem(QStringLiteral("标准 (360px)"), 360);
    heightSelect_->addItem(QStringLiteral("宽敞 (480px)"), 480);
    heightSelect_->setCurrentIndex(heightSelect_->findData(defaultType == BiCardType::Kpi ? 210 : 360));

    basicGrid->addWidget(makeFieldLabel(QStringLiteral("卡片类型"), basicCard), 1, 0);
    basicGrid->addWidget(cardTypeSelect_, 1, 1);
    basicGrid->addWidget(makeFieldLabel(QStringLiteral("卡片宽度"), basicCard, true), 1, 2);
    basicGrid->addWidget(colSpanSelect_, 1, 3);
    basicGrid->addWidget(makeFieldLabel(QStringLiteral("卡片高度"), basicCard, true), 1, 4);
    basicGrid->addWidget(heightSelect_, 1, 5);

    refreshInput_ = new NumberInput(basicCard);
    refreshInput_->setRange(0, 86400);
    refreshInput_->setMinimumWidth(140);
    refreshInput_->setSuffix(QStringLiteral(" 秒"));
    refreshInput_->setSpecialValueText(QStringLiteral("跟随看板"));
    auto *refreshRow = new QHBoxLayout;
    refreshRow->setContentsMargins(0, 0, 0, 0);
    refreshRow->addWidget(refreshInput_);
    refreshRow->addStretch(1);
    basicGrid->addWidget(makeFieldLabel(QStringLiteral("自动刷新"), basicCard), 2, 0);
    basicGrid->addLayout(refreshRow, 2, 1, 1, 5);

    basicGrid->setColumnStretch(1, 1);
    basicGrid->setColumnStretch(3, 1);
    basicGrid->setColumnStretch(5, 1);
    basicBody->addLayout(basicGrid);
    root->addWidget(basicCard);

    // Section 2: Chart options
    QVBoxLayout *chartBody = nullptr;
    auto *chartCard = makeCardSection(this, QStringLiteral("图表配置"), &chartBody);
    chartOptionsGroup_ = chartCard;
    auto *chartGrid = new QGridLayout;
    chartGrid->setContentsMargins(0, 0, 0, 0);
    chartGrid->setHorizontalSpacing(10);
    chartGrid->setVerticalSpacing(8);

    kindSelect_ = new Select(chartCard);
    populateChartKinds(kindSelect_);
    aggSelect_ = new Select(chartCard);
    aggSelect_->addItem(QStringLiteral("原始值"), static_cast<int>(ChartAggregation::Raw));
    aggSelect_->addItem(QStringLiteral("求和"), static_cast<int>(ChartAggregation::Sum));
    aggSelect_->addItem(QStringLiteral("计数"), static_cast<int>(ChartAggregation::Count));
    aggSelect_->addItem(QStringLiteral("均值"), static_cast<int>(ChartAggregation::Avg));
    aggSelect_->addItem(QStringLiteral("最小值"), static_cast<int>(ChartAggregation::Min));
    aggSelect_->addItem(QStringLiteral("最大值"), static_cast<int>(ChartAggregation::Max));
    aggSelect_->setCurrentIndex(1);

    sortSelect_ = new Select(chartCard);
    sortSelect_->addItem(QStringLiteral("原序"), static_cast<int>(ChartSortOrder::Original));
    sortSelect_->addItem(QStringLiteral("降序"), static_cast<int>(ChartSortOrder::Descending));
    sortSelect_->addItem(QStringLiteral("升序"), static_cast<int>(ChartSortOrder::Ascending));
    formatSelect_ = new Select(chartCard);
    formatSelect_->addItem(QStringLiteral("自动"), static_cast<int>(ChartNumberFormat::AutoCompact));
    formatSelect_->addItem(QStringLiteral("万/亿"), static_cast<int>(ChartNumberFormat::CompactZh));
    formatSelect_->addItem(QStringLiteral("K/M/B"), static_cast<int>(ChartNumberFormat::CompactEn));
    formatSelect_->addItem(QStringLiteral("千分位"), static_cast<int>(ChartNumberFormat::Exact));
    formatSelect_->addItem(QStringLiteral("百分比"), static_cast<int>(ChartNumberFormat::Percent));

    chartGrid->addWidget(makeFieldLabel(QStringLiteral("图表类型"), chartCard), 0, 0);
    chartGrid->addWidget(kindSelect_, 0, 1);
    chartGrid->addWidget(makeFieldLabel(QStringLiteral("聚合方式"), chartCard, true), 0, 2);
    chartGrid->addWidget(aggSelect_, 0, 3);

    chartGrid->addWidget(makeFieldLabel(QStringLiteral("排序方式"), chartCard), 1, 0);
    chartGrid->addWidget(sortSelect_, 1, 1);
    chartGrid->addWidget(makeFieldLabel(QStringLiteral("数值格式"), chartCard, true), 1, 2);
    chartGrid->addWidget(formatSelect_, 1, 3);

    auto *mappingGrid = new QGridLayout;
    mappingGrid->setContentsMargins(0, 0, 0, 0);
    mappingGrid->setHorizontalSpacing(8);
    mappingGrid->setVerticalSpacing(3);

    auto makeMappingCaption = [&](const QString &text) {
        auto *cap = new QLabel(text, chartCard);
        cap->setObjectName(QStringLiteral("muted"));
        return cap;
    };
    auto setupMappingSpin = [&](NumberInput *spin) {
        spin->setMinimumWidth(76);
        spin->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        return spin;
    };

    xColInput_ = setupMappingSpin(new NumberInput(chartCard));
    xColInput_->setRange(0, 255);
    yColInput_ = setupMappingSpin(new NumberInput(chartCard));
    yColInput_->setRange(0, 255);
    yColInput_->setValue(1);
    seriesColInput_ = setupMappingSpin(new NumberInput(chartCard));
    seriesColInput_->setRange(-1, 255);
    seriesColInput_->setValue(-1);
    seriesColInput_->setSpecialValueText(QStringLiteral("无"));
    y2ColInput_ = setupMappingSpin(new NumberInput(chartCard));
    y2ColInput_->setRange(-1, 255);
    y2ColInput_->setValue(-1);
    y2ColInput_->setSpecialValueText(QStringLiteral("无"));
    maxCatInput_ = setupMappingSpin(new NumberInput(chartCard));
    maxCatInput_->setRange(5, 500);
    maxCatInput_->setValue(25);

    const QStringList mappingLabels{QStringLiteral("X 列"), QStringLiteral("Y 列"),
                                    QStringLiteral("系列列"), QStringLiteral("副轴列"),
                                    QStringLiteral("Top-N")};
    NumberInput *mappingInputs[] = {xColInput_, yColInput_, seriesColInput_, y2ColInput_, maxCatInput_};
    for (int i = 0; i < 5; ++i) {
        mappingGrid->addWidget(makeMappingCaption(mappingLabels.at(i)), 0, i);
        mappingGrid->addWidget(mappingInputs[i], 1, i);
        mappingGrid->setColumnStretch(i, 1);
    }
    chartGrid->addWidget(makeFieldLabel(QStringLiteral("列映射"), chartCard), 2, 0, Qt::AlignLeft | Qt::AlignBottom);
    chartGrid->addLayout(mappingGrid, 2, 1, 1, 3);

    auto *optionsRow = new QHBoxLayout;
    optionsRow->setContentsMargins(0, 2, 0, 0);
    optionsRow->setSpacing(16);
    groupOtherCheck_ = new QCheckBox(QStringLiteral("合并其他"), chartCard);
    labelsCheck_ = new QCheckBox(QStringLiteral("显示标签"), chartCard);
    labelsCheck_->setChecked(true);
    gridCheck_ = new QCheckBox(QStringLiteral("显示网格"), chartCard);
    gridCheck_->setChecked(true);
    smoothCheck_ = new QCheckBox(QStringLiteral("平滑曲线"), chartCard);
    optionsRow->addWidget(groupOtherCheck_);
    optionsRow->addWidget(labelsCheck_);
    optionsRow->addWidget(gridCheck_);
    optionsRow->addWidget(smoothCheck_);
    optionsRow->addStretch(1);
    chartGrid->addWidget(makeFieldLabel(QStringLiteral("显示选项"), chartCard), 3, 0);
    chartGrid->addLayout(optionsRow, 3, 1, 1, 3);

    chartGrid->setColumnStretch(1, 1);
    chartGrid->setColumnStretch(3, 1);
    chartBody->addLayout(chartGrid);
    root->addWidget(chartCard);

    // Section 3: SQL data source
    paramsHint_ = new QLabel(this);
    paramsHint_->setObjectName(QStringLiteral("muted"));
    if (!activeParams.isEmpty()) {
        QStringList vars;
        for (const auto &p : activeParams)
            vars.push_back(QStringLiteral("{{%1}}").arg(p.name));
        paramsHint_->setText(trText(QStringLiteral("可用全局参数：%1")).arg(vars.join(QStringLiteral("  "))));
        paramsHint_->setVisible(true);
    } else {
        paramsHint_->setVisible(false);
    }

    QVBoxLayout *sqlBody = nullptr;
    auto *sqlCard = makeCardSection(this, QStringLiteral("数据源与 SQL"), &sqlBody, paramsHint_);
    sqlGroup_ = sqlCard;

    auto *sourceGrid = new QGridLayout;
    sourceGrid->setContentsMargins(0, 0, 0, 0);
    sourceGrid->setHorizontalSpacing(10);
    sourceGrid->setVerticalSpacing(8);

    connectionSelect_ = new Select(sqlCard);
    connectionSelect_->setSearchMode(Select::SearchMode::Always);
    for (const auto &profile : connections) {
        const QString lbl = profile.database.isEmpty()
                                ? profile.name
                                : QStringLiteral("%1 (%2)").arg(profile.name, profile.database);
        connectionSelect_->addItem(connectionListIcon(profile.driver), lbl, profile.id);
    }
    if (connectionSelect_->count() == 0)
        connectionSelect_->addItem(QStringLiteral("暂无可用连接"), QString());

    databaseSelect_ = new Select(sqlCard);
    databaseSelect_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    databaseSelect_->setMinimumContentsLength(0);
    databaseSelect_->enableInlineFilter(true);
    if (auto *edit = databaseSelect_->lineEdit())
        edit->setPlaceholderText(QStringLiteral("可选数据库"));

    schemaSelect_ = new Select(sqlCard);
    schemaSelect_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    schemaSelect_->setMinimumContentsLength(0);
    schemaSelect_->enableInlineFilter(true);
    if (auto *edit = schemaSelect_->lineEdit())
        edit->setPlaceholderText(QStringLiteral("可选 Schema"));

    sourceGrid->addWidget(makeFieldLabel(QStringLiteral("数据源"), sqlCard), 0, 0);
    sourceGrid->addWidget(connectionSelect_, 0, 1, 1, 3);
    sourceGrid->addWidget(makeFieldLabel(QStringLiteral("数据库"), sqlCard), 1, 0);
    sourceGrid->addWidget(databaseSelect_, 1, 1);
    sourceGrid->addWidget(makeFieldLabel(QStringLiteral("Schema"), sqlCard, true), 1, 2);
    sourceGrid->addWidget(schemaSelect_, 1, 3);
    sourceGrid->setColumnStretch(1, 1);
    sourceGrid->setColumnStretch(3, 1);
    sqlBody->addLayout(sourceGrid);

    sqlEdit_ = new QPlainTextEdit(sqlCard);
    sqlEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlEdit_->setPlaceholderText(QStringLiteral("SELECT category, SUM(amount) AS total FROM sales GROUP BY category"));
    sqlEdit_->setMinimumHeight(140);
    sqlBody->addWidget(sqlEdit_, 1);
    root->addWidget(sqlCard, 1);

    // Alternative Section 3: Markdown editor
    QVBoxLayout *mdBody = nullptr;
    auto *mdCard = makeCardSection(this, QStringLiteral("Markdown 内容"), &mdBody);
    mdGroup_ = mdCard;
    mdEdit_ = new QPlainTextEdit(mdCard);
    mdEdit_->setPlaceholderText(QStringLiteral("## 数据口径说明\n- 统计周期：近 30 天"));
    mdEdit_->setMinimumHeight(160);
    mdBody->addWidget(mdEdit_, 1);
    root->addWidget(mdCard, 1);

    if (existing) {
        const int typeIdx = cardTypeSelect_->findData(static_cast<int>(existing->cardType));
        if (typeIdx >= 0) cardTypeSelect_->setCurrentIndex(typeIdx);
        titleInput_->setText(existing->title);
        const int spanIdx = colSpanSelect_->findData(std::clamp(existing->colSpan, 3, 12));
        if (spanIdx >= 0) colSpanSelect_->setCurrentIndex(spanIdx);
        const int hIdx = heightSelect_->findData(existing->heightPx);
        if (hIdx >= 0) heightSelect_->setCurrentIndex(hIdx);
        refreshInput_->setValue(std::max(0, existing->refreshSeconds));

        const int connIdx = connectionSelect_->findData(existing->connectionId);
        if (connIdx >= 0) connectionSelect_->setCurrentIndex(connIdx);
        sqlEdit_->setPlainText(existing->sql);
        mdEdit_->setPlainText(existing->markdownContent);

        const auto &sp = existing->spec;
        kindSelect_->setCurrentIndex(std::max(0, kindSelect_->findData(static_cast<int>(sp.kind))));
        aggSelect_->setCurrentIndex(std::max(0, aggSelect_->findData(static_cast<int>(sp.aggregation))));
        sortSelect_->setCurrentIndex(std::max(0, sortSelect_->findData(static_cast<int>(sp.sortOrder))));
        formatSelect_->setCurrentIndex(std::max(0, formatSelect_->findData(static_cast<int>(sp.numberFormat))));
        xColInput_->setValue(std::max(0, sp.xColumn));
        yColInput_->setValue(std::max(0, sp.yColumn));
        seriesColInput_->setValue(sp.seriesColumn);
        y2ColInput_->setValue(sp.y2Column);
        maxCatInput_->setValue(std::clamp(sp.maxCategories, 5, 500));
        groupOtherCheck_->setChecked(sp.groupOther);
        labelsCheck_->setChecked(sp.showDataLabels);
        gridCheck_->setChecked(sp.showGrid);
        smoothCheck_->setChecked(sp.smoothLine);
    }

    const QString initialDb = existing
                                  ? existing->database
                                  : (selectedProfile() ? selectedProfile()->database : QString{});
    const QString initialSchema = existing ? existing->schema : QString{};
    refreshDatabasesForCurrentConnection(initialDb, true);
    refreshSchemasForCurrentDatabase(initialSchema, true);

    connect(connectionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        lastSchemaFetchKey_.clear();
        const QString defaultDb = selectedProfile() ? selectedProfile()->database : QString{};
        refreshDatabasesForCurrentConnection(defaultDb, true);
        refreshSchemasForCurrentDatabase(QString{}, true);
    });
    connect(databaseSelect_, QOverload<int>::of(&QComboBox::activated), this, [this](int) {
        refreshSchemasForCurrentDatabase(schemaSelect_->currentText().trimmed(), true);
    });
    if (auto *dbEdit = databaseSelect_->lineEdit()) {
        connect(dbEdit, &QLineEdit::editingFinished, this, [this] {
            refreshSchemasForCurrentDatabase(schemaSelect_->currentText().trimmed(), true);
        });
    }

    connect(cardTypeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { updateTypeVisibility(); });
    updateTypeVisibility();

    auto *buttons = new FormButtons(this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        const auto type = static_cast<BiCardType>(cardTypeSelect_->currentData().toInt());
        if (type == BiCardType::Markdown) {
            if (mdEdit_->toPlainText().trimmed().isEmpty()) {
                MessageDialog::warning(this, QStringLiteral("提示"), QStringLiteral("请输入说明内容"));
                mdEdit_->setFocus();
                return;
            }
        } else if (sqlEdit_->toPlainText().trimmed().isEmpty()) {
            MessageDialog::warning(this, QStringLiteral("提示"), QStringLiteral("请输入查询 SQL"));
            sqlEdit_->setFocus();
            return;
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

EditBiCardDialog::~EditBiCardDialog() {
    if (cancel_)
        cancel_->store(true);
}

const ConnectionProfile *EditBiCardDialog::selectedProfile() const {
    if (!connectionSelect_)
        return nullptr;
    const QString id = connectionSelect_->currentData().toString();
    if (id.isEmpty())
        return nullptr;
    for (int i = 0; i < int(connections_.size()); ++i) {
        if (connections_.at(i).id == id)
            return &connections_.at(i);
    }
    return nullptr;
}

void EditBiCardDialog::mergeComboItems(Select *combo, const QStringList &items, const QString &preserveText) {
    if (!combo)
        return;
    QStringList merged;
    merged.reserve(combo->count() + int(items.size()) + 1);
    for (int i = 0; i < combo->count(); ++i)
        merged << combo->itemText(i).trimmed();
    for (const QString &item : items)
        merged << item.trimmed();
    merged.removeAll(QString{});
    merged.removeDuplicates();
    merged.sort(Qt::CaseInsensitive);

    const QSignalBlocker blocker(combo);
    combo->clear();
    for (const QString &name : merged)
        combo->addItem(name, name);
    const QString keep = preserveText.trimmed();
    if (keep.isEmpty()) {
        combo->setCurrentIndex(-1);
        combo->setEditText(QString{});
        return;
    }
    const int idx = combo->findData(keep);
    if (idx >= 0) {
        combo->setCurrentIndex(idx);
    } else {
        combo->setCurrentIndex(-1);
        combo->setEditText(keep);
    }
}

void EditBiCardDialog::refreshDatabasesForCurrentConnection(const QString &preferredDatabase, bool fetchLive) {
    if (!databaseSelect_)
        return;
    const ConnectionProfile *profile = selectedProfile();
    QStringList cached;
    if (profile) {
        if (namespaceProviders_.cachedDatabases)
            cached = namespaceProviders_.cachedDatabases(profile->id);
        if (!profile->database.trimmed().isEmpty())
            cached << profile->database.trimmed();
    }
    if (!preferredDatabase.trimmed().isEmpty())
        cached << preferredDatabase.trimmed();
    cached.removeAll(QString{});
    cached.removeDuplicates();
    cached.sort(Qt::CaseInsensitive);

    {
        const QSignalBlocker blocker(databaseSelect_);
        databaseSelect_->clear();
    }
    mergeComboItems(databaseSelect_, cached, preferredDatabase);

    const quint64 gen = ++dbLoadGen_;
    if (!fetchLive || !profile || !namespaceProviders_.silentProfile || quesail::isFileDatabase(profile->driver))
        return;
    const auto authOpt = namespaceProviders_.silentProfile(profile->id);
    if (!authOpt)
        return;

    ConnectionProfile profileCopy = *authOpt;
    QPointer<EditBiCardDialog> guard(this);
    QObject *dispatchTarget = QCoreApplication::instance();
    const auto cancel = cancel_;
    auto *worker = QThread::create([guard, dispatchTarget, gen, profileCopy, cancel]() {
        QStringList liveDbs;
        QStringList liveSchemas;
        try {
            if (!cancel || !cancel->load()) {
                auto db = quesail::connectDatabase(profileCopy);
                if (db) {
                    CatalogNode rootNode;
                    rootNode.kind = QStringLiteral("connection");
                    const auto res = quesail::loadCatalog(*db, profileCopy, rootNode, cancel);
                    const bool schemaAtConn = quesail::usesSchemaAtConnection(profileCopy.driver);
                    for (const auto &n : res.nodes) {
                        if (n.kind == QLatin1String("database") || n.kind == QLatin1String("nebulaSpace") ||
                            n.kind == QLatin1String("nacosNamespace")) {
                            if (!n.database.trimmed().isEmpty())
                                liveDbs << n.database.trimmed();
                        } else if (schemaAtConn && n.kind == QLatin1String("schema") &&
                                   !n.schema.trimmed().isEmpty()) {
                            liveSchemas << n.schema.trimmed();
                        }
                    }
                }
            }
        } catch (...) {
        }
        if ((liveDbs.isEmpty() && liveSchemas.isEmpty()) || (cancel && cancel->load()) || !dispatchTarget)
            return;
        QMetaObject::invokeMethod(
            dispatchTarget,
            [guard, gen, liveDbs = std::move(liveDbs), liveSchemas = std::move(liveSchemas)]() {
                if (!guard || guard->dbLoadGen_ != gen)
                    return;
                if (!liveDbs.isEmpty())
                    guard->mergeComboItems(guard->databaseSelect_, liveDbs,
                                           guard->databaseSelect_->currentText());
                if (!liveSchemas.isEmpty())
                    guard->mergeComboItems(guard->schemaSelect_, liveSchemas,
                                           guard->schemaSelect_->currentText());
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void EditBiCardDialog::refreshSchemasForCurrentDatabase(const QString &preferredSchema, bool fetchLive) {
    if (!schemaSelect_)
        return;
    const ConnectionProfile *profile = selectedProfile();
    const QString dbName = databaseSelect_ ? databaseSelect_->currentText().trimmed() : QString{};
    QStringList cached;
    if (profile && namespaceProviders_.cachedSchemas)
        cached = namespaceProviders_.cachedSchemas(profile->id, dbName);
    if (!preferredSchema.trimmed().isEmpty())
        cached << preferredSchema.trimmed();
    cached.removeAll(QString{});
    cached.removeDuplicates();
    cached.sort(Qt::CaseInsensitive);

    {
        const QSignalBlocker blocker(schemaSelect_);
        schemaSelect_->clear();
    }
    mergeComboItems(schemaSelect_, cached, preferredSchema);

    if (!fetchLive || !profile || !namespaceProviders_.silentProfile || quesail::isFileDatabase(profile->driver))
        return;
    const bool schemaAtConn = quesail::usesSchemaAtConnection(profile->driver);
    if (dbName.isEmpty() && !schemaAtConn)
        return;
    const QString fetchKey = profile->id + QChar(0x1f) + dbName;
    if (fetchKey == lastSchemaFetchKey_)
        return;
    lastSchemaFetchKey_ = fetchKey;

    const auto authOpt = namespaceProviders_.silentProfile(profile->id);
    if (!authOpt)
        return;

    const quint64 gen = ++schemaLoadGen_;
    ConnectionProfile profileCopy = *authOpt;
    if (!dbName.isEmpty() && profileCopy.driver != quesail::DatabaseKind::Kyuubi &&
        profileCopy.driver != quesail::DatabaseKind::BigQuery &&
        !quesail::isFileDatabase(profileCopy.driver) &&
        !quesail::usesOracleSql(profileCopy.driver)) {
        profileCopy.database = dbName;
    }
    QPointer<EditBiCardDialog> guard(this);
    QObject *dispatchTarget = QCoreApplication::instance();
    const auto cancel = cancel_;
    auto *worker = QThread::create([guard, dispatchTarget, gen, profileCopy, dbName, cancel]() {
        QStringList liveSchemas;
        try {
            if (!cancel || !cancel->load()) {
                auto db = quesail::connectDatabase(profileCopy);
                if (db) {
                    CatalogNode target;
                    if (dbName.isEmpty()) {
                        target.kind = QStringLiteral("connection");
                    } else {
                        target.kind = QStringLiteral("database");
                        target.database = dbName;
                        target.name = dbName;
                    }
                    const auto res = quesail::loadCatalog(*db, profileCopy, target, cancel);
                    for (const auto &n : res.nodes) {
                        if (n.kind == QLatin1String("schema") && !n.schema.trimmed().isEmpty())
                            liveSchemas << n.schema.trimmed();
                    }
                }
            }
        } catch (...) {
        }
        if (liveSchemas.isEmpty() || (cancel && cancel->load()) || !dispatchTarget)
            return;
        QMetaObject::invokeMethod(
            dispatchTarget,
            [guard, gen, liveSchemas = std::move(liveSchemas)]() {
                if (!guard || guard->schemaLoadGen_ != gen)
                    return;
                guard->mergeComboItems(guard->schemaSelect_, liveSchemas,
                                       guard->schemaSelect_->currentText());
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void EditBiCardDialog::updateTypeVisibility() {
    const auto type = static_cast<BiCardType>(cardTypeSelect_->currentData().toInt());
    const bool isMd = (type == BiCardType::Markdown);
    const bool isChartOrKpi = (type == BiCardType::Chart || type == BiCardType::Kpi);
    sqlGroup_->setVisible(!isMd);
    mdGroup_->setVisible(isMd);
    chartOptionsGroup_->setVisible(isChartOrKpi);
    if (type == BiCardType::Kpi) {
        const int kpiIdx = kindSelect_->findData(static_cast<int>(ChartKind::Kpi));
        if (kpiIdx >= 0) kindSelect_->setCurrentIndex(kpiIdx);
    }
}

BiDashboardCard EditBiCardDialog::cardData(const QString &existingId) const {
    BiDashboardCard card;
    card.id = existingId.isEmpty() ? newUuid() : existingId;
    card.cardType = static_cast<BiCardType>(cardTypeSelect_->currentData().toInt());
    card.title = titleInput_->text().trimmed();
    if (card.title.isEmpty()) {
        card.title = card.cardType == BiCardType::Kpi ? QStringLiteral("KPI 指标")
                   : card.cardType == BiCardType::Table ? QStringLiteral("数据表")
                   : card.cardType == BiCardType::Markdown ? QStringLiteral("说明卡片")
                   : QStringLiteral("未命名图表");
    }
    card.colSpan = colSpanSelect_->currentData().toInt();
    card.heightPx = heightSelect_->currentData().toInt();
    card.refreshSeconds = refreshInput_->value();
    card.connectionId = connectionSelect_->currentData().toString();
    card.database = databaseSelect_->currentText().trimmed();
    card.schema = schemaSelect_->currentText().trimmed();
    card.sql = sqlEdit_->toPlainText().trimmed();
    card.markdownContent = mdEdit_->toPlainText();
    card.spec.kind = card.cardType == BiCardType::Kpi
                         ? ChartKind::Kpi
                         : static_cast<ChartKind>(kindSelect_->currentData().toInt());
    card.spec.aggregation = static_cast<ChartAggregation>(aggSelect_->currentData().toInt());
    card.spec.sortOrder = static_cast<ChartSortOrder>(sortSelect_->currentData().toInt());
    card.spec.numberFormat = static_cast<ChartNumberFormat>(formatSelect_->currentData().toInt());
    card.spec.xColumn = xColInput_->value();
    card.spec.yColumn = yColInput_->value();
    card.spec.seriesColumn = seriesColInput_->value();
    card.spec.y2Column = y2ColInput_->value();
    card.spec.maxCategories = maxCatInput_->value();
    card.spec.groupOther = groupOtherCheck_->isChecked();
    card.spec.showDataLabels = labelsCheck_->isChecked();
    card.spec.showGrid = gridCheck_->isChecked();
    card.spec.smoothLine = smoothCheck_->isChecked();
    card.spec.title = card.title;
    return card;
}

// ─── PinToBiDialog & workflow ───────────────────────────────────────

namespace {

class PinToBiDialog final : public Dialog {
public:
    PinToBiDialog(const QVector<BiDashboard> &dashboards,
                  const PinToBiRequest &req,
                  QWidget *parent)
        : Dialog(parent) {
        setWindowTitle(QStringLiteral("固定到 BI 看板"));
        setMinimumWidth(460);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(18, 16, 18, 14);
        root->setSpacing(10);

        auto *form = new QFormLayout;
        configureFormLayout(form);

        dashboardSelect_ = new Select(this);
        for (const auto &d : dashboards)
            dashboardSelect_->addItem(d.name.isEmpty() ? QStringLiteral("默认看板") : d.name, d.id);
        dashboardSelect_->addItem(QStringLiteral("新建看板"), QStringLiteral("__new__"));
        form->addRow(QStringLiteral("目标看板"), dashboardSelect_);

        newDashName_ = new TextInput(this);
        newDashName_->setPlaceholderText(QStringLiteral("例如：销售分析看板"));
        newDashLabel_ = new QLabel(QStringLiteral("新看板名称"), this);
        form->addRow(newDashLabel_, newDashName_);

        titleInput_ = new TextInput(this);
        titleInput_->setText(req.defaultTitle.isEmpty() ? QStringLiteral("查询图表") : req.defaultTitle);
        form->addRow(QStringLiteral("卡片标题"), titleInput_);

        typeSelect_ = new Select(this);
        typeSelect_->addItem(QStringLiteral("图表卡片"), static_cast<int>(BiCardType::Chart));
        typeSelect_->addItem(QStringLiteral("KPI 指标卡"), static_cast<int>(BiCardType::Kpi));
        if (req.spec.kind == ChartKind::Kpi)
            typeSelect_->setCurrentIndex(1);
        form->addRow(QStringLiteral("卡片类型"), typeSelect_);

        spanSelect_ = new Select(this);
        spanSelect_->addItem(QStringLiteral("1/3 宽 (4 列)"), 4);
        spanSelect_->addItem(QStringLiteral("1/2 宽 (6 列)"), 6);
        spanSelect_->addItem(QStringLiteral("整行 (12 列)"), 12);
        spanSelect_->setCurrentIndex(req.spec.kind == ChartKind::Kpi ? 0 : 1);
        form->addRow(QStringLiteral("卡片宽度"), spanSelect_);

        root->addLayout(form);

        auto syncNew = [this] {
            const bool isNew = dashboardSelect_->currentData().toString() == QLatin1String("__new__");
            newDashLabel_->setVisible(isNew);
            newDashName_->setVisible(isNew);
        };
        connect(dashboardSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, syncNew);
        syncNew();

        auto *footer = new QHBoxLayout;
        footer->addStretch(1);
        auto *cancelBtn = new PushButton(QStringLiteral("取消"), this);
        auto *saveBtn = new PushButton(QStringLiteral("仅保存"), this);
        auto *saveOpenBtn = new PushButton(QStringLiteral("保存并打开看板"), this);
        saveOpenBtn->setProperty("primary", true);
        saveOpenBtn->setDefault(true);
        footer->addWidget(cancelBtn);
        footer->addWidget(saveBtn);
        footer->addWidget(saveOpenBtn);
        root->addLayout(footer);

        connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
        connect(saveBtn, &QPushButton::clicked, this, [this] {
            openAfter_ = false;
            accept();
        });
        connect(saveOpenBtn, &QPushButton::clicked, this, [this] {
            openAfter_ = true;
            accept();
        });
    }

    QString targetDashboardId() const { return dashboardSelect_->currentData().toString(); }
    QString newDashboardName() const { return newDashName_->text().trimmed(); }
    QString cardTitle() const { return titleInput_->text().trimmed(); }
    BiCardType cardType() const { return static_cast<BiCardType>(typeSelect_->currentData().toInt()); }
    int colSpan() const { return spanSelect_->currentData().toInt(); }
    bool openAfterSave() const { return openAfter_; }

private:
    Select *dashboardSelect_ = nullptr;
    QLabel *newDashLabel_ = nullptr;
    TextInput *newDashName_ = nullptr;
    TextInput *titleInput_ = nullptr;
    Select *typeSelect_ = nullptr;
    Select *spanSelect_ = nullptr;
    bool openAfter_ = true;
};

} // namespace

PinToBiResult pinChartToDashboardWorkflow(QWidget *parent, const PinToBiRequest &req) {
    PinToBiResult res;
    if (req.storagePath.trimmed().isEmpty())
        return res;

    QVector<BiDashboard> dashboards;
    QString err;
    loadBiDashboards(req.storagePath, dashboards, &err);

    PinToBiDialog dlg(dashboards, req, parent);
    if (dlg.exec() != QDialog::Accepted)
        return res;

    QString targetId = dlg.targetDashboardId();
    BiDashboard *target = nullptr;
    if (targetId == QLatin1String("__new__")) {
        BiDashboard created;
        created.id = newUuid();
        created.name = dlg.newDashboardName().isEmpty() ? QStringLiteral("新建 BI 看板") : dlg.newDashboardName();
        dashboards.push_back(created);
        targetId = created.id;
        target = &dashboards.last();
    } else {
        for (auto &d : dashboards) {
            if (d.id == targetId) {
                target = &d;
                break;
            }
        }
    }
    if (!target)
        return res;

    BiDashboardCard card;
    card.id = newUuid();
    card.cardType = dlg.cardType();
    card.title = dlg.cardTitle().isEmpty() ? QStringLiteral("查询图表") : dlg.cardTitle();
    card.connectionId = req.connectionId;
    card.database = req.database;
    card.schema = req.schema;
    card.sql = req.sql;
    card.spec = req.spec;
    if (card.cardType == BiCardType::Kpi)
        card.spec.kind = ChartKind::Kpi;
    card.spec.title = card.title;
    card.colSpan = dlg.colSpan();
    card.heightPx = card.cardType == BiCardType::Kpi ? 210 : 360;
    target->cards.push_back(std::move(card));

    if (!saveBiDashboards(req.storagePath, dashboards, &err)) {
        MessageDialog::warning(parent, QStringLiteral("保存看板失败"), err);
        return res;
    }

    res.saved = true;
    res.openDashboard = dlg.openAfterSave();
    res.dashboardId = targetId;
    return res;
}

void bindChartViewBiWorkflow(QWidget *host,
                             ChartViewWidget *chartView,
                             const QString &dataDirectory,
                             std::function<PinToBiRequest(const ChartSpec &, const QueryResult &)> requestBuilder,
                             std::function<void(const QString &dashboardId, bool openDashboard)> onPinned,
                             std::function<void(const QString &category)> onCategoryClicked) {
    if (!chartView)
        return;
    chartView->setPresetsPath(dataDirectory + QStringLiteral("/chart-presets.json"));
    if (requestBuilder) {
        chartView->setPinToDashboardHandler(
            [host, dataDirectory, requestBuilder = std::move(requestBuilder), onPinned = std::move(onPinned)]
            (const ChartSpec &sp, const QueryResult &res) {
                PinToBiRequest req = requestBuilder(sp, res);
                if (req.storagePath.isEmpty())
                    req.storagePath = dataDirectory + QStringLiteral("/bi-dashboards.json");
                const auto outcome = pinChartToDashboardWorkflow(host, req);
                if (outcome.saved && onPinned)
                    onPinned(outcome.dashboardId, outcome.openDashboard);
            });
    }
    if (onCategoryClicked) {
        QObject::connect(chartView, &ChartViewWidget::categoryClicked, host, std::move(onCategoryClicked));
    }
}

// ─── BiTemplateDialog ───────────────────────────────────────────────

BiTemplateDialog::BiTemplateDialog(const QVector<ConnectionProfile> &connections,
                                   bool hasAiHandler,
                                   QWidget *parent)
    : Dialog(parent) {
    setWindowTitle(QStringLiteral("模板与 AI 生成看板"));
    setMinimumSize(520, 380);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    configureFormLayout(form);

    nameInput_ = new TextInput(this);
    nameInput_->setText(QStringLiteral("核心业务总览"));
    form->addRow(QStringLiteral("看板名称"), nameInput_);

    connectionSelect_ = new Select(this);
    connectionSelect_->setSearchMode(Select::SearchMode::Always);
    for (const auto &p : connections) {
        const QString lbl = p.database.isEmpty() ? p.name : QStringLiteral("%1 (%2)").arg(p.name, p.database);
        connectionSelect_->addItem(connectionListIcon(p.driver), lbl, p.id);
    }
    if (connectionSelect_->count() == 0)
        connectionSelect_->addItem(QStringLiteral("暂无可用连接"), QString());
    form->addRow(QStringLiteral("默认连接"), connectionSelect_);

    templateSelect_ = new Select(this);
    templateSelect_->addItem(QStringLiteral("核心业务总览（KPI + 趋势 + 排行 + 构成）"), 0);
    templateSelect_->addItem(QStringLiteral("运营监控面板（KPI + 组合图 + 明细表 + 说明）"), 1);
    templateSelect_->addItem(QStringLiteral("空白自由看板"), 2);
    form->addRow(QStringLiteral("选择模板"), templateSelect_);
    root->addLayout(form);

    auto *aiTitle = new QLabel(QStringLiteral("或用自然语言让 AI 规划看板"), this);
    aiTitle->setObjectName(QStringLiteral("sectionTitle"));
    root->addWidget(aiTitle);

    aiPromptEdit_ = new QPlainTextEdit(this);
    aiPromptEdit_->setPlaceholderText(QStringLiteral("例如：基于 orders 表生成本月GMV、订单量、客单价、每日趋势和地区排行看板"));
    aiPromptEdit_->setMinimumHeight(90);
    root->addWidget(aiPromptEdit_, 1);

    auto *footer = new QHBoxLayout;
    if (hasAiHandler) {
        auto *aiBtn = new PushButton(QStringLiteral("发送给 AI 助手"), this);
        connect(aiBtn, &QPushButton::clicked, this, [this] {
            if (aiPromptEdit_->toPlainText().trimmed().isEmpty()) {
                MessageDialog::warning(this, QStringLiteral("提示"), QStringLiteral("请输入看板需求描述"));
                aiPromptEdit_->setFocus();
                return;
            }
            useAiPrompt_ = true;
            accept();
        });
        footer->addWidget(aiBtn);
    }
    footer->addStretch(1);
    auto *buttons = new FormButtons(this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        useAiPrompt_ = false;
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    footer->addWidget(buttons);
    root->addLayout(footer);
}

QString BiTemplateDialog::aiPrompt() const {
    return aiPromptEdit_->toPlainText().trimmed();
}

BiDashboard BiTemplateDialog::buildDashboard() const {
    BiDashboard d;
    d.id = newUuid();
    d.name = nameInput_->text().trimmed().isEmpty() ? QStringLiteral("新建看板") : nameInput_->text().trimmed();
    d.gridVersion = 2;
    const QString connId = connectionSelect_->currentData().toString();
    const int tpl = templateSelect_->currentData().toInt();

    auto makeCard = [&](const QString &title, BiCardType type, int span, int h,
                        ChartKind kind, const QString &sqlOrMd) {
        BiDashboardCard c;
        c.id = newUuid();
        c.title = title;
        c.cardType = type;
        c.colSpan = span;
        c.heightPx = h;
        c.connectionId = connId;
        c.spec.kind = kind;
        c.spec.title = title;
        c.spec.aggregation = ChartAggregation::Raw;
        c.spec.xColumn = 0;
        c.spec.yColumn = 1;
        if (type == BiCardType::Markdown)
            c.markdownContent = sqlOrMd;
        else
            c.sql = sqlOrMd;
        return c;
    };

    if (tpl == 0) {
        d.description = QStringLiteral("由模板生成，请按需替换各卡片中的表名与字段");
        d.params.push_back({QStringLiteral("days"), QStringLiteral("近 N 天"), QStringLiteral("30"), QStringLiteral("30"),
                            QStringList{QStringLiteral("7"), QStringLiteral("30"), QStringLiteral("90")}});
        d.cards.push_back(makeCard(QStringLiteral("核心指标 A"), BiCardType::Kpi, 4, 210, ChartKind::Kpi,
                                   QStringLiteral("SELECT 'This Month' AS period, 1284500 AS value")));
        d.cards.push_back(makeCard(QStringLiteral("核心指标 B"), BiCardType::Kpi, 4, 210, ChartKind::Kpi,
                                   QStringLiteral("SELECT 'This Month' AS period, 3420 AS value")));
        d.cards.push_back(makeCard(QStringLiteral("核心指标 C"), BiCardType::Kpi, 4, 210, ChartKind::Kpi,
                                   QStringLiteral("SELECT 'This Month' AS period, 375.6 AS value")));
        d.cards.push_back(makeCard(QStringLiteral("趋势分析"), BiCardType::Chart, 12, 340, ChartKind::Area,
                                   QStringLiteral("SELECT '2026-01' AS month, 120000 AS amount UNION ALL SELECT '2026-02', 185000 UNION ALL SELECT '2026-03', 240000")));
        d.cards.push_back(makeCard(QStringLiteral("分类排行 Top-N"), BiCardType::Chart, 7, 340, ChartKind::HorizontalBar,
                                   QStringLiteral("SELECT 'Group A' AS category, 540 AS total UNION ALL SELECT 'Group B', 390 UNION ALL SELECT 'Group C', 210")));
        d.cards.push_back(makeCard(QStringLiteral("构成占比"), BiCardType::Chart, 5, 340, ChartKind::Donut,
                                   QStringLiteral("SELECT 'Online' AS channel, 68 AS share UNION ALL SELECT 'Offline', 32")));
    } else if (tpl == 1) {
        d.description = QStringLiteral("运营监控示例看板，支持参数筛选与明细对照");
        d.cards.push_back(makeCard(QStringLiteral("实时吞吐"), BiCardType::Kpi, 6, 210, ChartKind::Kpi,
                                   QStringLiteral("SELECT 'Current' AS label, 1842 AS qps")));
        d.cards.push_back(makeCard(QStringLiteral("成功率 (%)"), BiCardType::Kpi, 6, 210, ChartKind::Kpi,
                                   QStringLiteral("SELECT 'Current' AS label, 99.6 AS rate")));
        d.cards.push_back(makeCard(QStringLiteral("量价组合趋势"), BiCardType::Chart, 8, 360, ChartKind::Combo,
                                   QStringLiteral("SELECT '01' AS d, 100 AS volume, 22 AS avg_price UNION ALL SELECT '02', 140, 26 UNION ALL SELECT '03', 130, 29")));
        d.cards.push_back(makeCard(QStringLiteral("说明"), BiCardType::Markdown, 4, 360, ChartKind::Bar,
                                   QStringLiteral("## 监控口径\n- 双击编辑 SQL 替换为业务表\n- 点击右上角「演示模式」可全屏展示")));
        d.cards.push_back(makeCard(QStringLiteral("明细数据"), BiCardType::Table, 12, 320, ChartKind::Bar,
                                   QStringLiteral("SELECT 'Sample' AS name, 100 AS metric")));
    }
    return d;
}

} // namespace quesail::ui
