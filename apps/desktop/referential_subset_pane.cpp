// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "referential_subset_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "scope_cascade_controller.hpp"
#include "select.hpp"
#include "theme_style.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/er_model.hpp"
#include "quesail/i18n.hpp"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QRandomGenerator>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QUuid>
#include <QVBoxLayout>

namespace {

constexpr int kMaskStrategyRole = Qt::UserRole + 10;
constexpr int kPlanKeyRole = Qt::UserRole + 11;

QString sampleValueForStrategy(quesail::SubsetMaskStrategy strategy) {
    switch (strategy) {
    case quesail::SubsetMaskStrategy::DeterministicPhone:
        return QStringLiteral("13800138000");
    case quesail::SubsetMaskStrategy::DeterministicIdCard:
        return QStringLiteral("110101199001011234");
    case quesail::SubsetMaskStrategy::DeterministicEmail:
        return QStringLiteral("demo@example.com");
    case quesail::SubsetMaskStrategy::DeterministicBankCard:
        return QStringLiteral("6222021234567890123");
    case quesail::SubsetMaskStrategy::DeterministicName:
        return QStringLiteral("张三");
    case quesail::SubsetMaskStrategy::DeterministicSecret:
        return QStringLiteral("demo_secret_token");
    case quesail::SubsetMaskStrategy::HashToken:
        return QStringLiteral("sample_ref_value");
    case quesail::SubsetMaskStrategy::None:
        break;
    }
    return QStringLiteral("sample_value");
}

QString formatTableDisplayName(const QString &schema, const QString &table) {
    return schema.isEmpty() ? table : (schema + QLatin1Char('.') + table);
}

QString generateRandomSaltHex() {
    QByteArray raw;
    raw.reserve(16);
    for (int i = 0; i < 4; ++i) {
        const quint32 word = QRandomGenerator::global()->generate();
        raw.append(static_cast<char>((word >> 24) & 0xFF));
        raw.append(static_cast<char>((word >> 16) & 0xFF));
        raw.append(static_cast<char>((word >> 8) & 0xFF));
        raw.append(static_cast<char>(word & 0xFF));
    }
    return QString::fromLatin1(raw.toHex());
}

class MaskStrategyDelegate final : public QStyledItemDelegate {
public:
    explicit MaskStrategyDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    QWidget *createEditor(QWidget *parent,
                          const QStyleOptionViewItem &,
                          const QModelIndex &) const override {
        auto *combo = new quesail::ui::Select(parent);
        const auto strategies = quesail::allSubsetMaskStrategies();
        for (const auto strategy : strategies) {
            combo->addItem(quesail::subsetMaskStrategyLabel(strategy),
                           quesail::subsetMaskStrategyKey(strategy));
        }
        return combo;
    }

    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo)
            return;
        const QString key = index.data(kMaskStrategyRole).toString();
        const int pos = combo->findData(key);
        combo->setCurrentIndex(pos >= 0 ? pos : 0);
    }

    void setModelData(QWidget *editor,
                      QAbstractItemModel *model,
                      const QModelIndex &index) const override {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo || !model)
            return;
        const QString key = combo->currentData().toString();
        const auto strategy = quesail::subsetMaskStrategyFromKey(key);
        model->setData(index, key, kMaskStrategyRole);
        model->setData(index, quesail::subsetMaskStrategyLabel(strategy), Qt::DisplayRole);
    }
};

} // namespace

ReferentialSubsetPane::ReferentialSubsetPane(
    const QVector<quesail::ConnectionProfile> &profiles,
    const QString &initialProfileId,
    const QString &initialDatabase,
    const QString &initialSchema,
    const QString &initialTable,
    QWidget *parent)
    : WorkspacePane(parent), profiles_(profiles), pendingInitialTable_(initialTable) {
    profileId = initialProfileId;
    database = initialDatabase;
    buildUi();
    populateProfiles(initialProfileId, initialDatabase, initialSchema, initialTable);
    regenerateSalt();
    applyThemeStyles();
    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    updateFkBadge(false, true, 0);
    updateActionStates();
}

ReferentialSubsetPane::~ReferentialSubsetPane() {
    if (activeCancel_)
        activeCancel_->store(true);
}

QJsonObject ReferentialSubsetPane::sessionState() const {
    QJsonObject state;
    state.insert(QStringLiteral("profileId"), sourceProfileSelect_
                                                  ? sourceProfileSelect_->currentData().toString()
                                                  : profileId);
    state.insert(QStringLiteral("database"), databaseInput_ ? databaseInput_->currentText().trimmed() : database);
    state.insert(QStringLiteral("schema"), schemaInput_ ? schemaInput_->currentText().trimmed() : QString());
    state.insert(QStringLiteral("seedTable"), seedTableSelect_ ? seedTableSelect_->currentText().trimmed() : QString());
    state.insert(QStringLiteral("seedWhere"), whereInput_ ? whereInput_->text().trimmed() : QString());
    state.insert(QStringLiteral("maxSeedRows"), maxSeedRowsSpin_ ? maxSeedRowsSpin_->value() : 1000);
    state.insert(QStringLiteral("maxRowsPerTable"), maxRowsPerTableSpin_ ? maxRowsPerTableSpin_->value() : 5000);
    state.insert(QStringLiteral("maxDepth"), maxDepthSpin_ ? maxDepthSpin_->value() : 4);
    state.insert(QStringLiteral("pullParents"), pullParentsCheck_ ? pullParentsCheck_->isChecked() : true);
    state.insert(QStringLiteral("pullChildren"), pullChildrenCheck_ ? pullChildrenCheck_->isChecked() : true);
    state.insert(QStringLiteral("outputMode"), int(currentOutputMode()));
    state.insert(QStringLiteral("outputPath"), outputPathInput_ ? outputPathInput_->text().trimmed() : QString());
    state.insert(QStringLiteral("targetProfileId"), targetProfileSelect_
                                                        ? targetProfileSelect_->currentData().toString()
                                                        : QString());
    return state;
}

void ReferentialSubsetPane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // 1. Config Card
    configCard_ = new QFrame(this);
    auto *cfgLayout = new QGridLayout(configCard_);
    cfgLayout->setContentsMargins(10, 8, 10, 8);
    cfgLayout->setHorizontalSpacing(8);
    cfgLayout->setVerticalSpacing(6);

    sourceProfileSelect_ = new quesail::ui::Select(configCard_);
    databaseInput_ = new quesail::ui::Select(configCard_);
    databaseInput_->setObjectName(QStringLiteral("referentialSubsetDbInput"));
    databaseInput_->setEditable(true);
    databaseInput_->enableTextFilter();
    databaseInput_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    if (auto *le = databaseInput_->lineEdit()) {
        le->setPlaceholderText(quesail::trText(QStringLiteral("数据库名或路径")));
        le->setClearButtonEnabled(true);
    }
    schemaInput_ = new quesail::ui::Select(configCard_);
    schemaInput_->setObjectName(QStringLiteral("referentialSubsetSchemaInput"));
    schemaInput_->setEditable(true);
    schemaInput_->enableTextFilter();
    schemaInput_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    if (auto *le = schemaInput_->lineEdit()) {
        le->setPlaceholderText(quesail::trText(QStringLiteral("Schema（可空）")));
        le->setClearButtonEnabled(true);
    }
    seedTableSelect_ = new quesail::ui::Select(configCard_);
    seedTableSelect_->setEditable(false);
    seedTableSelect_->setMinimumWidth(160);

    auto *dbLabel = new QLabel(quesail::trText(QStringLiteral("数据库")), configCard_);
    auto *schemaLabel = new QLabel(quesail::trText(QStringLiteral("Schema")), configCard_);
    dbLabel->setObjectName(QStringLiteral("referentialSubsetDbLabel"));
    schemaLabel->setObjectName(QStringLiteral("referentialSubsetSchemaLabel"));
    cfgLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("源连接")), configCard_), 0, 0);
    cfgLayout->addWidget(sourceProfileSelect_, 0, 1);
    cfgLayout->addWidget(dbLabel, 0, 2);
    cfgLayout->addWidget(databaseInput_, 0, 3);
    cfgLayout->addWidget(schemaLabel, 0, 4);
    cfgLayout->addWidget(schemaInput_, 0, 5);
    cfgLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("种子表")), configCard_), 0, 6);
    cfgLayout->addWidget(seedTableSelect_, 0, 7);

    whereInput_ = new quesail::ui::TextInput(configCard_);
    whereInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如 id = 1 或 created_at >= '2026-01-01'")));
    maxSeedRowsSpin_ = new quesail::ui::NumberInput(configCard_);
    maxSeedRowsSpin_->setRange(1, 50000);
    maxSeedRowsSpin_->setValue(1000);
    maxRowsPerTableSpin_ = new quesail::ui::NumberInput(configCard_);
    maxRowsPerTableSpin_->setRange(1, 100000);
    maxRowsPerTableSpin_->setValue(5000);
    maxDepthSpin_ = new quesail::ui::NumberInput(configCard_);
    maxDepthSpin_->setRange(0, 10);
    maxDepthSpin_->setValue(4);
    pullParentsCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("拉取父表")), configCard_);
    pullParentsCheck_->setChecked(true);
    pullChildrenCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("拉取子表")), configCard_);
    pullChildrenCheck_->setChecked(true);

    cfgLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("WHERE")), configCard_), 1, 0);
    cfgLayout->addWidget(whereInput_, 1, 1, 1, 3);
    cfgLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("种子行上限")), configCard_), 1, 4);
    cfgLayout->addWidget(maxSeedRowsSpin_, 1, 5);
    cfgLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("单表上限")), configCard_), 1, 6);
    cfgLayout->addWidget(maxRowsPerTableSpin_, 1, 7);
    auto *depthRow = new QHBoxLayout();
    depthRow->setContentsMargins(0, 0, 0, 0);
    depthRow->setSpacing(6);
    depthRow->addWidget(new QLabel(quesail::trText(QStringLiteral("深度")), configCard_));
    depthRow->addWidget(maxDepthSpin_);
    depthRow->addWidget(pullParentsCheck_);
    depthRow->addWidget(pullChildrenCheck_);
    cfgLayout->addLayout(depthRow, 1, 8);

    saltInput_ = new quesail::ui::TextInput(configCard_);
    saltInput_->setPlaceholderText(quesail::trText(QStringLiteral("确定性脱敏盐值")));
    randomSaltBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("随机盐值")), QString(), configCard_);
    generatePlanBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("生成抽取计划")), QString(), configCard_);
    schemaStatusLabel_ = new QLabel(quesail::trText(QStringLiteral("请先读取表结构")), configCard_);

    cfgLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("脱敏盐值")), configCard_), 2, 0);
    cfgLayout->addWidget(saltInput_, 2, 1, 1, 3);
    cfgLayout->addWidget(randomSaltBtn_, 2, 4);
    cfgLayout->addWidget(generatePlanBtn_, 2, 5, 1, 2);
    cfgLayout->addWidget(schemaStatusLabel_, 2, 7, 1, 2);

    cfgLayout->setColumnStretch(1, 2);
    cfgLayout->setColumnStretch(3, 2);
    cfgLayout->setColumnStretch(8, 2);
    root->addWidget(configCard_);

    // 2. Middle Splitter: Plan Table + Mask Rules Table
    middleSplitter_ = new QSplitter(Qt::Horizontal, this);

    planCard_ = new QFrame(middleSplitter_);
    auto *planLayout = new QVBoxLayout(planCard_);
    planLayout->setContentsMargins(8, 6, 8, 6);
    planLayout->setSpacing(4);
    planLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("参照完整抽取计划")), planCard_));
    planTable_ = new QTableWidget(0, 6, planCard_);
    planTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("顺序")),
        quesail::trText(QStringLiteral("表名")),
        quesail::trText(QStringLiteral("方向")),
        quesail::trText(QStringLiteral("跳数")),
        quesail::trText(QStringLiteral("依赖说明")),
        quesail::trText(QStringLiteral("启用"))
    });
    planTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    planTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    planTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    planTable_->verticalHeader()->setVisible(false);
    planTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    planTable_->setAlternatingRowColors(true);
    planLayout->addWidget(planTable_, 1);
    middleSplitter_->addWidget(planCard_);

    maskCard_ = new QFrame(middleSplitter_);
    auto *maskLayout = new QVBoxLayout(maskCard_);
    maskLayout->setContentsMargins(8, 6, 8, 6);
    maskLayout->setSpacing(4);
    maskLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("一致性脱敏规则")), maskCard_));
    maskTable_ = new QTableWidget(0, 3, maskCard_);
    maskTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表.字段")),
        quesail::trText(QStringLiteral("脱敏策略")),
        quesail::trText(QStringLiteral("确定性预览示例"))
    });
    maskTable_->setItemDelegateForColumn(1, new MaskStrategyDelegate(maskTable_));
    maskTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    maskTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    maskTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    maskTable_->verticalHeader()->setVisible(false);
    maskTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    maskTable_->setAlternatingRowColors(true);
    maskLayout->addWidget(maskTable_, 1);
    middleSplitter_->addWidget(maskCard_);
    middleSplitter_->setSizes(QList<int>{560, 440});
    root->addWidget(middleSplitter_, 2);

    // 3. Output & Run Card
    outputCard_ = new QFrame(this);
    auto *outLayout = new QVBoxLayout(outputCard_);
    outLayout->setContentsMargins(10, 8, 10, 8);
    outLayout->setSpacing(6);

    auto *controlsRow = new QHBoxLayout();
    controlsRow->setContentsMargins(0, 0, 0, 0);
    controlsRow->setSpacing(8);

    outputModeSelect_ = new quesail::ui::Select(outputCard_);
    outputModeSelect_->addItem(quesail::trText(QStringLiteral("本地 SQLite 文件")), int(OutputMode::SqliteFile));
    outputModeSelect_->addItem(quesail::trText(QStringLiteral("导出 SQL 脚本")), int(OutputMode::SqlScript));
    outputModeSelect_->addItem(quesail::trText(QStringLiteral("写入目标连接")), int(OutputMode::TargetConnection));

    outputPathInput_ = new quesail::ui::TextInput(outputCard_);
    outputPathInput_->setPlaceholderText(quesail::trText(QStringLiteral("选择输出文件路径")));
    browseOutputBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("选择文件")), QString(), outputCard_);
    targetProfileSelect_ = new quesail::ui::Select(outputCard_);

    runBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("开始抽取")), QString(), outputCard_);
    runBtn_->setProperty("primary", true);
    cancelBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("取消")), QString(), outputCard_);
    openSqlBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("在编辑器打开 SQL")), QString(), outputCard_);

    controlsRow->addWidget(new QLabel(quesail::trText(QStringLiteral("输出模式")), outputCard_));
    controlsRow->addWidget(outputModeSelect_);
    controlsRow->addWidget(outputPathInput_, 1);
    controlsRow->addWidget(browseOutputBtn_);
    controlsRow->addWidget(targetProfileSelect_, 1);
    controlsRow->addWidget(runBtn_);
    controlsRow->addWidget(cancelBtn_);
    controlsRow->addWidget(openSqlBtn_);
    outLayout->addLayout(controlsRow);

    auto *statusRow = new QHBoxLayout();
    statusRow->setContentsMargins(0, 0, 0, 0);
    statusRow->setSpacing(10);
    progressLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), outputCard_);
    fkBadgeLabel_ = new QLabel(outputCard_);
    fkBadgeLabel_->setContentsMargins(8, 2, 8, 2);
    summaryLabel_ = new QLabel(outputCard_);
    statusRow->addWidget(progressLabel_, 1);
    statusRow->addWidget(fkBadgeLabel_);
    statusRow->addWidget(summaryLabel_);
    outLayout->addLayout(statusRow);

    resultTabs_ = new QTabWidget(outputCard_);
    statsTable_ = new QTableWidget(0, 4, resultTabs_);
    statsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表名")),
        quesail::trText(QStringLiteral("方向")),
        quesail::trText(QStringLiteral("抽取行数")),
        quesail::trText(QStringLiteral("脱敏单元格数"))
    });
    statsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    statsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    statsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    statsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    statsTable_->verticalHeader()->setVisible(false);
    statsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    statsTable_->setAlternatingRowColors(true);

    sqlPreview_ = new SqlReadOnlyView(resultTabs_);
    sqlPreview_->setDatabaseKind(quesail::DatabaseKind::SQLite);

    warningsView_ = new QPlainTextEdit(resultTabs_);
    warningsView_->setReadOnly(true);

    resultTabs_->addTab(statsTable_, quesail::trText(QStringLiteral("分表统计")));
    resultTabs_->addTab(sqlPreview_, quesail::trText(QStringLiteral("SQL 预览")));
    resultTabs_->addTab(warningsView_, quesail::trText(QStringLiteral("警告与违规")));
    outLayout->addWidget(resultTabs_, 1);

    root->addWidget(outputCard_, 2);

    // Connections
    connect(outputModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { onOutputModeChanged(); });
    connect(randomSaltBtn_, &QToolButton::clicked, this, [this] { regenerateSalt(); });
    connect(generatePlanBtn_, &QToolButton::clicked, this, [this] {
        if (loadedTables_.isEmpty())
            loadSchemaAsync(false);
        else
            generatePlan();
    });
    quesail::ui::ScopeCascadeBindings scopeBindings;
    scopeBindings.connection = sourceProfileSelect_;
    scopeBindings.database = databaseInput_;
    scopeBindings.databaseLabel = dbLabel;
    scopeBindings.schema = schemaInput_;
    scopeBindings.schemaLabel = schemaLabel;
    scopeBindings.table = seedTableSelect_;
    scopeBindings.allSchemasLabel = quesail::trText(QStringLiteral("Schema（可空）"));
    scopeBindings.autoLoadTables = true;
    scopeBindings.profileLookup = [this](const QString &pid) -> std::optional<quesail::ConnectionProfile> {
        bool found = false;
        auto p = findProfileById(pid, &found);
        return found ? std::optional<quesail::ConnectionProfile>(p) : std::nullopt;
    };
    scopeBindings.cachedNamespaces = [this](const QString &pid) {
        return cachedNamespaces_ ? cachedNamespaces_(pid) : QVector<quesail::CatalogNode>{};
    };
    scopeBindings.onStateChanged = [this](const quesail::ui::ScopeCascadeState &st) {
        if (!schemaStatusLabel_)
            return;
        if (!st.error.isEmpty())
            schemaStatusLabel_->setText(st.error);
        else if (st.needsCredentials)
            schemaStatusLabel_->setText(quesail::trText(QStringLiteral("连接需要验证后自动读取表结构")));
        else if (st.loading && !st.stageLabel.isEmpty())
            schemaStatusLabel_->setText(st.stageLabel);
    };
    scopeBindings.onScopeChanged = [this] { onSourceProfileChanged(); };
    scopeBindings.onTablesLoaded = [this](const QVector<quesail::CatalogNode> &) {
        const QString key = sourceProfileSelect_->currentData().toString() + QLatin1Char('|') +
                            databaseInput_->currentText().trimmed() + QLatin1Char('|') +
                            schemaInput_->currentText().trimmed();
        if (!busy_ && key != lastAutoSchemaKey_) {
            lastAutoSchemaKey_ = key;
            loadSchemaAsync(true);
        }
    };
    scopeCascade_ = new quesail::ui::ScopeCascadeController(std::move(scopeBindings), this);
    connect(browseOutputBtn_, &QToolButton::clicked, this, [this] { chooseOutputPath(); });
    connect(runBtn_, &QToolButton::clicked, this, [this] { startExtraction(); });
    connect(cancelBtn_, &QToolButton::clicked, this, [this] { cancelOperation(); });
    connect(openSqlBtn_, &QToolButton::clicked, this, [this] { openExportedSqlInEditor(); });
    connect(saltInput_, &QLineEdit::textChanged, this, [this](const QString &) { refreshMaskPreviews(); });
    connect(maskTable_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (updatingMaskTable_ || !item || item->column() != 1)
            return;
        refreshMaskPreviews();
    });

    onOutputModeChanged();
}

void ReferentialSubsetPane::applyThemeStyles() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto mode = spec.isDark ? quesail::ui::ThemeMode::Dark : quesail::ui::ThemeMode::Light;
    if (configCard_)
        quesail::ui::styleCardPanel(configCard_, mode);
    if (planCard_)
        quesail::ui::styleFlatPanel(planCard_, mode);
    if (maskCard_)
        quesail::ui::styleFlatPanel(maskCard_, mode);
    if (outputCard_)
        quesail::ui::styleCardPanel(outputCard_, mode);
    if (sqlPreview_)
        sqlPreview_->refreshTheme();
    if (schemaStatusLabel_) {
        QPalette pal = schemaStatusLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(spec.colors.textSecondary));
        schemaStatusLabel_->setPalette(pal);
    }
    if (summaryLabel_) {
        QPalette pal = summaryLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(spec.colors.textSecondary));
        summaryLabel_->setPalette(pal);
    }
    updateFkBadge(hasExecuted_, lastReport_.fkCheckPassed, lastReport_.fkViolations.size());
}

void ReferentialSubsetPane::populateProfiles(const QString &initialProfileId,
                                             const QString &initialDatabase,
                                             const QString &initialSchema,
                                             const QString &initialTable) {
    QSignalBlocker b1(sourceProfileSelect_);
    QSignalBlocker b2(targetProfileSelect_);
    sourceProfileSelect_->clear();
    targetProfileSelect_->clear();

    int initialSourceIdx = -1;
    for (int i = 0; i < profiles_.size(); ++i) {
        const auto &p = profiles_.at(i);
        const QString label = p.name.isEmpty() ? p.database : p.name;
        sourceProfileSelect_->addItem(label, p.id);
        targetProfileSelect_->addItem(label, p.id);
        if (!initialProfileId.isEmpty() && p.id == initialProfileId)
            initialSourceIdx = i;
    }

    if (initialSourceIdx >= 0)
        sourceProfileSelect_->setCurrentIndex(initialSourceIdx);
    else if (sourceProfileSelect_->count() > 0)
        sourceProfileSelect_->setCurrentIndex(0);

    onSourceProfileChanged();
    if (!initialDatabase.isEmpty() && databaseInput_->lineEdit())
        databaseInput_->lineEdit()->setText(initialDatabase);
    if (!initialSchema.isEmpty() && schemaInput_->lineEdit())
        schemaInput_->lineEdit()->setText(initialSchema);
    if (!initialTable.isEmpty()) {
        seedTableSelect_->addItem(initialTable);
        seedTableSelect_->setCurrentText(initialTable);
    }
    if (scopeCascade_)
        scopeCascade_->onConnectionChanged(initialDatabase, initialSchema, initialTable, false);
}

void ReferentialSubsetPane::setCachedNamespacesProvider(
    std::function<QVector<quesail::CatalogNode>(const QString &)> fn) {
    cachedNamespaces_ = std::move(fn);
    if (scopeCascade_)
        scopeCascade_->onConnectionChanged({}, {}, {}, true);
}

void ReferentialSubsetPane::onSourceProfileChanged() {
    bool found = false;
    const auto p = findProfileById(sourceProfileSelect_->currentData().toString(), &found);
    if (found) {
        profileId = p.id;
        database = databaseInput_->currentText().trimmed().isEmpty() ? p.database : databaseInput_->currentText().trimmed();
    }
    loadedTables_.clear();
    currentPlan_ = {};
    currentMaskRules_.clear();
    planTable_->setRowCount(0);
    maskTable_->setRowCount(0);
    lastAutoSchemaKey_.clear();
    schemaStatusLabel_->setText(quesail::trText(QStringLiteral("正在准备表结构")));
    updateActionStates();
}

void ReferentialSubsetPane::onOutputModeChanged() {
    const OutputMode mode = currentOutputMode();
    const bool isFile = (mode == OutputMode::SqliteFile || mode == OutputMode::SqlScript);
    outputPathInput_->setEnabled(isFile);
    browseOutputBtn_->setEnabled(isFile);
    outputPathInput_->setVisible(isFile);
    browseOutputBtn_->setVisible(isFile);
    targetProfileSelect_->setVisible(!isFile);
    targetProfileSelect_->setEnabled(!isFile);
    if (mode == OutputMode::SqliteFile)
        outputPathInput_->setPlaceholderText(quesail::trText(QStringLiteral("输出 SQLite 文件路径（.db / .sqlite）")));
    else if (mode == OutputMode::SqlScript)
        outputPathInput_->setPlaceholderText(quesail::trText(QStringLiteral("输出 SQL 脚本文件路径（.sql）")));
}

void ReferentialSubsetPane::loadSchemaAsync(bool silent) {
    bool found = false;
    quesail::ConnectionProfile scoped = findProfileById(sourceProfileSelect_->currentData().toString(), &found);
    if (!found) {
        if (!silent)
            quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("读取表结构")),
                                                quesail::trText(QStringLiteral("请选择有效的源连接")));
        return;
    }
    if (silent && !quesail::tryPrepareSilentCredentials(scoped)) {
        schemaStatusLabel_->setText(quesail::trText(QStringLiteral("连接需要验证后自动读取表结构")));
        return;
    }
    const QString dbName = databaseInput_->currentText().trimmed();
    if (!dbName.isEmpty())
        scoped.database = dbName;
    const QString schemaName = schemaInput_->currentText().trimmed();

    if (!quesail::er::supportsReverse(scoped.driver)) {
        if (!silent)
            quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("读取表结构")),
                                                quesail::trText(QStringLiteral("当前数据库驱动不支持反向读取表结构")));
        else
            schemaStatusLabel_->setText(quesail::trText(QStringLiteral("当前数据库驱动不支持反向读取表结构")));
        return;
    }

    setBusyState(true);
    progressLabel_->setText(quesail::trText(QStringLiteral("正在读取表结构")));
    auto cancel = quesail::cancellation();
    activeCancel_ = cancel;
    QPointer<ReferentialSubsetPane> guard(this);

    auto *thread = quesail::ui::createGuardedThread(
        "referential-subset-schema",
        [guard, scoped, schemaName, cancel]() {
            auto db = quesail::connectDatabase(scoped);
            if (!db) {
                quesail::ui::postToGui(guard, [guard]() {
                    guard->setBusyState(false);
                    guard->progressLabel_->setText(quesail::trText(QStringLiteral("连接源数据库失败")));
                });
                return;
            }
            quesail::er::ImportOptions opts;
            opts.schema = schemaName;
            opts.includeViews = false;
            const auto res = quesail::er::reverse(*db, scoped, opts, cancel);
            QVector<quesail::TableDefinition> defs;
            defs.reserve(res.project.entities.size());
            for (const auto &ent : res.project.entities) {
                if (!ent.removed)
                    defs.append(ent.table);
            }
            const QStringList notices = res.notices;
            quesail::ui::postToGui(guard, [guard, defs, notices]() {
                guard->setBusyState(false);
                guard->loadedTables_ = defs;
                const QString prevSeed = guard->pendingInitialTable_.isEmpty()
                                             ? guard->seedTableSelect_->currentText()
                                             : guard->pendingInitialTable_;
                guard->pendingInitialTable_.clear();

                guard->seedTableSelect_->clear();
                for (const auto &def : defs) {
                    const QString tName = def.node.object.isEmpty() ? def.node.name : def.node.object;
                    const QString display = formatTableDisplayName(def.node.schema, tName);
                    guard->seedTableSelect_->addItem(display, QStringList{def.node.schema, tName});
                }
                if (!prevSeed.isEmpty()) {
                    for (int i = 0; i < guard->seedTableSelect_->count(); ++i) {
                        const QStringList meta = guard->seedTableSelect_->itemData(i).toStringList();
                        if (guard->seedTableSelect_->itemText(i).compare(prevSeed, Qt::CaseInsensitive) == 0 ||
                            (meta.size() == 2 && meta.at(1).compare(prevSeed, Qt::CaseInsensitive) == 0)) {
                            guard->seedTableSelect_->setCurrentIndex(i);
                            break;
                        }
                    }
                }
                guard->schemaStatusLabel_->setText(
                    quesail::trText(QStringLiteral("已读取 %1 张表")).arg(defs.size()));
                guard->progressLabel_->setText(quesail::trText(QStringLiteral("表结构读取完成")));
                if (!notices.isEmpty())
                    guard->warningsView_->setPlainText(notices.join(QLatin1Char('\n')));
                if (!defs.isEmpty())
                    guard->generatePlan();
                guard->updateActionStates();
            });
        },
        [guard, silent](const QString &error) {
            quesail::ui::postToGui(guard, [guard, silent, error]() {
                guard->setBusyState(false);
                guard->progressLabel_->setText(quesail::trText(QStringLiteral("读取表结构失败")));
                guard->warningsView_->setPlainText(error);
                if (!silent)
                    quesail::ui::MessageDialog::warning(guard, quesail::trText(QStringLiteral("读取表结构失败")), error);
            });
        });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void ReferentialSubsetPane::generatePlan() {
    if (loadedTables_.isEmpty()) {
        schemaStatusLabel_->setText(quesail::trText(QStringLiteral("请先读取表结构")));
        return;
    }
    quesail::SubsetExtractionConfig cfg = buildConfigFromUi();
    cfg.disabledTables.clear();
    currentPlan_ = quesail::planReferentialSubset(loadedTables_, cfg);
    currentMaskRules_ = currentPlan_.autoDetectedMasks;
    populatePlanTable();
    populateMaskRulesTable();

    if (!currentPlan_.warnings.isEmpty()) {
        warningsView_->setPlainText(currentPlan_.warnings.join(QLatin1Char('\n')));
    } else {
        warningsView_->clear();
    }
    schemaStatusLabel_->setText(
        quesail::trText(QStringLiteral("计划包含 %1 张表，自动识别 %2 个脱敏字段"))
            .arg(currentPlan_.orderedEntries.size())
            .arg(currentMaskRules_.size()));
    updateActionStates();
}

void ReferentialSubsetPane::populatePlanTable() {
    planTable_->setRowCount(currentPlan_.orderedEntries.size());
    for (int i = 0; i < currentPlan_.orderedEntries.size(); ++i) {
        const auto &e = currentPlan_.orderedEntries.at(i);
        const QString display = formatTableDisplayName(e.schema, e.table);
        QStringList deps;
        if (!e.parentRefs.isEmpty())
            deps.append(quesail::trText(QStringLiteral("父：%1")).arg(e.parentRefs.join(QStringLiteral("; "))));
        if (!e.childRefs.isEmpty())
            deps.append(quesail::trText(QStringLiteral("子：%1")).arg(e.childRefs.join(QStringLiteral("; "))));

        auto *orderItem = new QTableWidgetItem(QString::number(e.estimatedOrder));
        orderItem->setFlags(orderItem->flags() & ~Qt::ItemIsEditable);
        auto *nameItem = new QTableWidgetItem(display);
        nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
        auto *dirItem = new QTableWidgetItem(quesail::subsetDirectionLabel(e.direction));
        dirItem->setFlags(dirItem->flags() & ~Qt::ItemIsEditable);
        auto *hopItem = new QTableWidgetItem(QString::number(e.hopDepth));
        hopItem->setFlags(hopItem->flags() & ~Qt::ItemIsEditable);
        auto *depItem = new QTableWidgetItem(deps.join(QStringLiteral(" | ")));
        depItem->setFlags(depItem->flags() & ~Qt::ItemIsEditable);
        auto *enableItem = new QTableWidgetItem();
        enableItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        enableItem->setCheckState(e.enabled ? Qt::Checked : Qt::Unchecked);
        enableItem->setData(kPlanKeyRole, display.toLower());

        planTable_->setItem(i, 0, orderItem);
        planTable_->setItem(i, 1, nameItem);
        planTable_->setItem(i, 2, dirItem);
        planTable_->setItem(i, 3, hopItem);
        planTable_->setItem(i, 4, depItem);
        planTable_->setItem(i, 5, enableItem);
    }
}

void ReferentialSubsetPane::populateMaskRulesTable() {
    updatingMaskTable_ = true;
    maskTable_->setRowCount(currentMaskRules_.size());
    for (int i = 0; i < currentMaskRules_.size(); ++i) {
        const auto &rule = currentMaskRules_.at(i);
        const QString colLabel = formatTableDisplayName(rule.schema, rule.table)
                                 + QLatin1Char('.') + rule.column;
        auto *colItem = new QTableWidgetItem(colLabel);
        colItem->setFlags(colItem->flags() & ~Qt::ItemIsEditable);
        colItem->setData(Qt::UserRole, QStringList{rule.schema, rule.table, rule.column});

        auto *strategyItem = new QTableWidgetItem(quesail::subsetMaskStrategyLabel(rule.strategy));
        strategyItem->setData(kMaskStrategyRole, quesail::subsetMaskStrategyKey(rule.strategy));

        auto *previewItem = new QTableWidgetItem();
        previewItem->setFlags(previewItem->flags() & ~Qt::ItemIsEditable);

        maskTable_->setItem(i, 0, colItem);
        maskTable_->setItem(i, 1, strategyItem);
        maskTable_->setItem(i, 2, previewItem);
    }
    updatingMaskTable_ = false;
    refreshMaskPreviews();
}

void ReferentialSubsetPane::refreshMaskPreviews() {
    if (!maskTable_)
        return;
    const QString salt = saltInput_ ? saltInput_->text() : QString();
    updatingMaskTable_ = true;
    for (int i = 0; i < maskTable_->rowCount(); ++i) {
        auto *strategyItem = maskTable_->item(i, 1);
        auto *previewItem = maskTable_->item(i, 2);
        if (!strategyItem || !previewItem)
            continue;
        const auto strategy = quesail::subsetMaskStrategyFromKey(
            strategyItem->data(kMaskStrategyRole).toString());
        if (strategy == quesail::SubsetMaskStrategy::None) {
            previewItem->setText(quesail::trText(QStringLiteral("（保持原值）")));
        } else {
            const QVariant sample(sampleValueForStrategy(strategy));
            previewItem->setText(quesail::deterministicMaskValue(sample, strategy, salt).toString());
        }
    }
    updatingMaskTable_ = false;
}

void ReferentialSubsetPane::chooseOutputPath() {
    const OutputMode mode = currentOutputMode();
    if (mode == OutputMode::SqliteFile) {
        const QString path = QFileDialog::getSaveFileName(
            this, quesail::trText(QStringLiteral("选择目标 SQLite 文件")),
            outputPathInput_->text(),
            QStringLiteral("SQLite (*.db *.sqlite *.sqlite3);;All Files (*)"));
        if (!path.isEmpty())
            outputPathInput_->setText(path);
    } else if (mode == OutputMode::SqlScript) {
        const QString path = QFileDialog::getSaveFileName(
            this, quesail::trText(QStringLiteral("选择导出 SQL 文件")),
            outputPathInput_->text(),
            QStringLiteral("SQL (*.sql);;All Files (*)"));
        if (!path.isEmpty())
            outputPathInput_->setText(path);
    }
}

void ReferentialSubsetPane::regenerateSalt() {
    if (saltInput_)
        saltInput_->setText(generateRandomSaltHex());
}

void ReferentialSubsetPane::startExtraction() {
    if (loadedTables_.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("开始抽取")),
                                            quesail::trText(QStringLiteral("请先读取表结构并生成抽取计划")));
        return;
    }

    bool found = false;
    quesail::ConnectionProfile sourceProfile = findProfileById(
        sourceProfileSelect_->currentData().toString(), &found);
    if (!found) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("开始抽取")),
                                            quesail::trText(QStringLiteral("请选择有效的源连接")));
        return;
    }
    const QString dbName = databaseInput_->currentText().trimmed();
    if (!dbName.isEmpty())
        sourceProfile.database = dbName;

    quesail::SubsetExtractionConfig cfg = buildConfigFromUi();
    const OutputMode mode = currentOutputMode();
    if (mode == OutputMode::SqliteFile) {
        cfg.targetSqlitePath = outputPathInput_->text().trimmed();
        if (cfg.targetSqlitePath.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("开始抽取")),
                                                quesail::trText(QStringLiteral("请指定目标 SQLite 文件路径")));
            return;
        }
    } else if (mode == OutputMode::SqlScript) {
        cfg.exportSqlPath = outputPathInput_->text().trimmed();
        if (cfg.exportSqlPath.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("开始抽取")),
                                                quesail::trText(QStringLiteral("请指定导出 SQL 脚本路径")));
            return;
        }
    } else if (mode == OutputMode::TargetConnection) {
        bool targetFound = false;
        const auto targetProf = findProfileById(targetProfileSelect_->currentData().toString(), &targetFound);
        if (!targetFound) {
            quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("开始抽取")),
                                                quesail::trText(QStringLiteral("请选择有效的目标连接")));
            return;
        }
        cfg.targetProfile = targetProf;
    }

    const QVector<quesail::TableDefinition> tablesCopy = loadedTables_;
    auto cancel = quesail::cancellation();
    activeCancel_ = cancel;
    setBusyState(true);
    progressLabel_->setText(quesail::trText(QStringLiteral("正在准备抽取")));
    QPointer<ReferentialSubsetPane> guard(this);

    auto *thread = quesail::ui::createGuardedThread(
        "referential-subset-run",
        [guard, sourceProfile, tablesCopy, cfg, cancel]() {
            auto db = quesail::connectDatabase(sourceProfile);
            if (!db) {
                quesail::SubsetExecutionReport errReport;
                errReport.error = quesail::trText(QStringLiteral("连接源数据库失败"));
                quesail::ui::postToGui(guard, [guard, errReport]() {
                    guard->setBusyState(false);
                    guard->applyExecutionReport(errReport);
                });
                return;
            }
            const auto report = quesail::runReferentialSubset(
                *db, sourceProfile, tablesCopy, cfg, cancel,
                [guard](int step, int total, const QString &message) {
                    quesail::ui::postToGui(guard, [guard, step, total, message]() {
                        guard->progressLabel_->setText(
                            quesail::trText(QStringLiteral("[%1/%2] %3")).arg(step).arg(total).arg(message));
                    });
                });
            quesail::ui::postToGui(guard, [guard, report]() {
                guard->setBusyState(false);
                guard->applyExecutionReport(report);
            });
        },
        [guard](const QString &error) {
            quesail::ui::postToGui(guard, [guard, error]() {
                guard->setBusyState(false);
                quesail::SubsetExecutionReport errReport;
                errReport.error = error;
                guard->applyExecutionReport(errReport);
            });
        });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void ReferentialSubsetPane::cancelOperation() {
    if (activeCancel_) {
        activeCancel_->store(true);
        progressLabel_->setText(quesail::trText(QStringLiteral("正在取消")));
    }
}

void ReferentialSubsetPane::openExportedSqlInEditor() {
    if (lastReport_.exportedSql.isEmpty())
        return;
    emit openSqlInEditor(lastReport_.exportedSql,
                         sourceProfileSelect_->currentData().toString(),
                         databaseInput_->currentText().trimmed(),
                         schemaInput_->currentText().trimmed());
}

void ReferentialSubsetPane::applyExecutionReport(const quesail::SubsetExecutionReport &report) {
    lastReport_ = report;
    hasExecuted_ = true;

    statsTable_->setRowCount(report.tableStats.size());
    for (int i = 0; i < report.tableStats.size(); ++i) {
        const auto &st = report.tableStats.at(i);
        statsTable_->setItem(i, 0, new QTableWidgetItem(formatTableDisplayName(st.schema, st.table)));
        statsTable_->setItem(i, 1, new QTableWidgetItem(quesail::subsetDirectionLabel(st.direction)));
        statsTable_->setItem(i, 2, new QTableWidgetItem(QString::number(st.extractedRows)));
        statsTable_->setItem(i, 3, new QTableWidgetItem(QString::number(st.maskedCells)));
    }

    sqlPreview_->setSourceSql(report.exportedSql);

    QStringList messages;
    if (!report.error.isEmpty())
        messages.append(quesail::trText(QStringLiteral("错误：%1")).arg(report.error));
    messages.append(report.warnings);
    messages.append(report.fkViolations);
    warningsView_->setPlainText(messages.join(QLatin1Char('\n')));

    if (report.cancelled) {
        progressLabel_->setText(quesail::trText(QStringLiteral("已取消")));
    } else if (!report.error.isEmpty()) {
        progressLabel_->setText(quesail::trText(QStringLiteral("抽取失败：%1")).arg(report.error));
    } else {
        progressLabel_->setText(quesail::trText(QStringLiteral("抽取完成")));
    }

    summaryLabel_->setText(
        quesail::trText(QStringLiteral("共 %1 行 | 脱敏 %2 单元格 | 耗时 %3 ms"))
            .arg(report.totalRowsExtracted)
            .arg(report.maskedCells)
            .arg(report.elapsedMs));
    updateFkBadge(!report.error.isEmpty() ? false : true, report.fkCheckPassed, report.fkViolations.size());
    updateActionStates();
}

void ReferentialSubsetPane::setBusyState(bool busy) {
    busy_ = busy;
    setBusy(busy);
    updateActionStates();
}

void ReferentialSubsetPane::updateActionStates() {
    if (scopeCascade_)
        scopeCascade_->setLocked(busy_);
    generatePlanBtn_->setEnabled(!busy_ && !loadedTables_.isEmpty());
    runBtn_->setEnabled(!busy_ && !loadedTables_.isEmpty() && seedTableSelect_->count() > 0);
    cancelBtn_->setEnabled(busy_);
    openSqlBtn_->setEnabled(!busy_ && !lastReport_.exportedSql.isEmpty());
}

void ReferentialSubsetPane::updateFkBadge(bool hasRun, bool passed, int violationCount) {
    if (!fkBadgeLabel_)
        return;
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    QPalette pal = fkBadgeLabel_->palette();
    fkBadgeLabel_->setAutoFillBackground(true);
    if (!hasRun) {
        fkBadgeLabel_->setText(quesail::trText(QStringLiteral("未执行外键校验")));
        pal.setColor(QPalette::Window, QColor(spec.colors.bgSubtle));
        pal.setColor(QPalette::WindowText, QColor(spec.colors.textSecondary));
    } else if (passed) {
        fkBadgeLabel_->setText(quesail::trText(QStringLiteral("外键完整性校验通过")));
        pal.setColor(QPalette::Window, QColor(spec.colors.badgeDevBg));
        pal.setColor(QPalette::WindowText, QColor(spec.colors.success));
    } else {
        fkBadgeLabel_->setText(quesail::trText(QStringLiteral("发现 %1 处违规")).arg(violationCount));
        pal.setColor(QPalette::Window, QColor(spec.colors.badgeProdBg));
        pal.setColor(QPalette::WindowText, QColor(spec.colors.danger));
    }
    fkBadgeLabel_->setPalette(pal);
}

quesail::ConnectionProfile ReferentialSubsetPane::findProfileById(const QString &id, bool *found) const {
    for (const auto &p : profiles_) {
        if (p.id == id) {
            if (found)
                *found = true;
            return p;
        }
    }
    if (found)
        *found = false;
    return {};
}

quesail::SubsetExtractionConfig ReferentialSubsetPane::buildConfigFromUi() const {
    quesail::SubsetExtractionConfig cfg;
    const QStringList seedMeta = seedTableSelect_->currentData().toStringList();
    if (seedMeta.size() == 2) {
        cfg.seedSchema = seedMeta.at(0);
        cfg.seedTable = seedMeta.at(1);
    } else {
        cfg.seedSchema = schemaInput_->currentText().trimmed();
        cfg.seedTable = seedTableSelect_->currentText().trimmed();
    }
    cfg.seedWhere = whereInput_->text().trimmed();
    cfg.maxSeedRows = maxSeedRowsSpin_->value();
    cfg.maxRowsPerTable = maxRowsPerTableSpin_->value();
    cfg.maxDepth = maxDepthSpin_->value();
    cfg.pullParents = pullParentsCheck_->isChecked();
    cfg.pullChildren = pullChildrenCheck_->isChecked();
    cfg.deterministicSalt = saltInput_->text();
    cfg.maskRules = collectMaskRules();
    cfg.disabledTables = collectDisabledTables();
    return cfg;
}

QStringList ReferentialSubsetPane::collectDisabledTables() const {
    QStringList disabled;
    if (!planTable_)
        return disabled;
    for (int i = 0; i < planTable_->rowCount(); ++i) {
        auto *item = planTable_->item(i, 5);
        if (item && item->checkState() != Qt::Checked) {
            const QString key = item->data(kPlanKeyRole).toString();
            if (!key.isEmpty())
                disabled.append(key);
        }
    }
    return disabled;
}

QVector<quesail::SubsetColumnMaskRule> ReferentialSubsetPane::collectMaskRules() const {
    QVector<quesail::SubsetColumnMaskRule> rules;
    if (!maskTable_)
        return rules;
    for (int i = 0; i < maskTable_->rowCount(); ++i) {
        auto *colItem = maskTable_->item(i, 0);
        auto *strategyItem = maskTable_->item(i, 1);
        if (!colItem || !strategyItem)
            continue;
        const QStringList parts = colItem->data(Qt::UserRole).toStringList();
        if (parts.size() != 3)
            continue;
        quesail::SubsetColumnMaskRule rule;
        rule.schema = parts.at(0);
        rule.table = parts.at(1);
        rule.column = parts.at(2);
        rule.strategy = quesail::subsetMaskStrategyFromKey(
            strategyItem->data(kMaskStrategyRole).toString());
        rules.append(rule);
    }
    return rules;
}

ReferentialSubsetPane::OutputMode ReferentialSubsetPane::currentOutputMode() const {
    if (!outputModeSelect_)
        return OutputMode::SqliteFile;
    const int raw = outputModeSelect_->currentData().toInt();
    if (raw == int(OutputMode::SqlScript))
        return OutputMode::SqlScript;
    if (raw == int(OutputMode::TargetConnection))
        return OutputMode::TargetConnection;
    return OutputMode::SqliteFile;
}
