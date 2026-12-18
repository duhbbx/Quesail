#include "health_recovery_pane.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractTableModel>
#include <QBrush>
#include <QColor>
#include <QEvent>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QThreadPool>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {

QPlainTextEdit *makeSqlBox(const QString &objectName, bool readOnly, QWidget *parent) {
    auto *edit = new QPlainTextEdit(parent);
    edit->setObjectName(objectName);
    edit->setReadOnly(readOnly);
    if (readOnly)
        edit->setProperty("sqlTextViewport", true);
    else
        edit->setProperty("multiLineInput", true);
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    edit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    return edit;
}

quesail::SqlPolicyAction nextPolicyAction(quesail::SqlPolicyAction action) {
    switch (action) {
    case quesail::SqlPolicyAction::Allow: return quesail::SqlPolicyAction::Warn;
    case quesail::SqlPolicyAction::Warn: return quesail::SqlPolicyAction::RequireRollbackPlan;
    case quesail::SqlPolicyAction::RequireRollbackPlan: return quesail::SqlPolicyAction::Block;
    case quesail::SqlPolicyAction::Block: return quesail::SqlPolicyAction::Allow;
    }
    return quesail::SqlPolicyAction::Warn;
}

void applyBadgeStyle(QLabel *label, const QString &bg, const QString &fg, const QString &border) {
    if (!label)
        return;
    label->setStyleSheet(QStringLiteral(
                             "QLabel { background:%1; color:%2; border:1px solid %3; "
                             "border-radius:9px; padding:2px 10px; font-size:12px; font-weight:600; }")
                             .arg(bg, fg, border));
}

QColor policyActionColor(quesail::SqlPolicyAction action, const quesail::ThemeColorTokens &c) {
    switch (action) {
    case quesail::SqlPolicyAction::Block: return QColor(c.danger);
    case quesail::SqlPolicyAction::RequireRollbackPlan: return QColor(c.badgeStagingFg);
    case quesail::SqlPolicyAction::Warn: return QColor(c.warning);
    case quesail::SqlPolicyAction::Allow: return QColor(c.success);
    }
    return QColor(c.textPrimary);
}

QColor severityColor(quesail::InspectionSeverity sev, const quesail::ThemeColorTokens &c) {
    switch (sev) {
    case quesail::InspectionSeverity::Critical: return QColor(c.danger);
    case quesail::InspectionSeverity::Warning: return QColor(c.warning);
    case quesail::InspectionSeverity::Info: return QColor(c.accent);
    case quesail::InspectionSeverity::Pass: return QColor(c.success);
    }
    return QColor(c.textPrimary);
}

} // namespace

class HealthRecoveryPane::PolicyRuleTableModel final : public QAbstractTableModel {
public:
    explicit PolicyRuleTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setRules(const QVector<quesail::SqlPolicyRule> &rules) {
        beginResetModel();
        rules_ = rules;
        endResetModel();
    }

    const QVector<quesail::SqlPolicyRule> &rules() const { return rules_; }

    void refreshTheme() {
        if (!rules_.isEmpty())
            emit dataChanged(index(0, 0), index(rules_.size() - 1, columnCount() - 1));
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : rules_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 6;
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        Qt::ItemFlags base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("启用"));
        case 1: return quesail::trText(QStringLiteral("规则标识"));
        case 2: return quesail::trText(QStringLiteral("规则说明"));
        case 3: return quesail::trText(QStringLiteral("生产环境"));
        case 4: return quesail::trText(QStringLiteral("预发环境"));
        case 5: return quesail::trText(QStringLiteral("开发/测试"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rules_.size())
            return {};
        const auto &rule = rules_.at(index.row());

        if (role == Qt::CheckStateRole && index.column() == 0)
            return rule.enabled ? Qt::Checked : Qt::Unchecked;

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return {};
            case 1: return rule.id;
            case 2: return rule.title;
            case 3: return quesail::sqlPolicyActionLabel(rule.productionAction);
            case 4: return quesail::sqlPolicyActionLabel(rule.stagingAction);
            case 5: return quesail::sqlPolicyActionLabel(rule.devAction);
            default: return {};
            }
        }

        if (role == Qt::ToolTipRole && index.column() >= 3 && index.column() <= 5)
            return quesail::trText(QStringLiteral("双击可切换该环境下的策略执行动作"));

        if (role == Qt::ForegroundRole && index.column() >= 3 && index.column() <= 5) {
            const auto &c = quesail::activeThemeSpec().colors;
            const auto action = index.column() == 3 ? rule.productionAction
                              : index.column() == 4 ? rule.stagingAction
                                                    : rule.devAction;
            return QBrush(policyActionColor(action, c));
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rules_.size())
            return false;
        if (role == Qt::CheckStateRole && index.column() == 0) {
            rules_[index.row()].enabled = (value.toInt() == Qt::Checked);
            emit dataChanged(index, index, {Qt::CheckStateRole});
            return true;
        }
        return false;
    }

    void cycleActionAt(const QModelIndex &index) {
        if (!index.isValid() || index.row() < 0 || index.row() >= rules_.size())
            return;
        auto &rule = rules_[index.row()];
        if (index.column() == 3)
            rule.productionAction = nextPolicyAction(rule.productionAction);
        else if (index.column() == 4)
            rule.stagingAction = nextPolicyAction(rule.stagingAction);
        else if (index.column() == 5)
            rule.devAction = nextPolicyAction(rule.devAction);
        else
            return;
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::ForegroundRole});
    }

private:
    QVector<quesail::SqlPolicyRule> rules_;
};

class HealthRecoveryPane::PolicyViolationTableModel final : public QAbstractTableModel {
public:
    explicit PolicyViolationTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setViolations(const QVector<quesail::SqlPolicyViolation> &violations) {
        beginResetModel();
        violations_ = violations;
        endResetModel();
    }

    void refreshTheme() {
        if (!violations_.isEmpty())
            emit dataChanged(index(0, 0), index(violations_.size() - 1, columnCount() - 1));
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : violations_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("行号"));
        case 1: return quesail::trText(QStringLiteral("规则"));
        case 2: return quesail::trText(QStringLiteral("动作"));
        case 3: return quesail::trText(QStringLiteral("原因"));
        case 4: return quesail::trText(QStringLiteral("语句摘要"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= violations_.size())
            return {};
        const auto &v = violations_.at(index.row());
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return v.line;
            case 1: return v.ruleId;
            case 2: return quesail::sqlPolicyActionLabel(v.action);
            case 3: return v.reason;
            case 4: return v.statementPreview;
            default: return {};
            }
        }
        if (role == Qt::ForegroundRole && index.column() == 2) {
            return QBrush(policyActionColor(v.action, quesail::activeThemeSpec().colors));
        }
        return {};
    }

private:
    QVector<quesail::SqlPolicyViolation> violations_;
};

class HealthRecoveryPane::InspectionFindingTableModel final : public QAbstractTableModel {
public:
    explicit InspectionFindingTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setFindings(const QVector<quesail::InspectionFinding> &findings) {
        beginResetModel();
        findings_ = findings;
        endResetModel();
    }

    const quesail::InspectionFinding *findingAt(int row) const {
        if (row < 0 || row >= findings_.size())
            return nullptr;
        return &findings_.at(row);
    }

    void refreshTheme() {
        if (!findings_.isEmpty())
            emit dataChanged(index(0, 0), index(findings_.size() - 1, columnCount() - 1));
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : findings_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("级别"));
        case 1: return quesail::trText(QStringLiteral("分类"));
        case 2: return quesail::trText(QStringLiteral("检查项"));
        case 3: return quesail::trText(QStringLiteral("指标值"));
        case 4: return quesail::trText(QStringLiteral("结论摘要"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= findings_.size())
            return {};
        const auto &f = findings_.at(index.row());
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return quesail::inspectionSeverityLabel(f.severity);
            case 1: return quesail::inspectionCategoryLabel(f.category);
            case 2: return f.title;
            case 3: return f.metricValue;
            case 4: return f.detail;
            default: return {};
            }
        }
        if (role == Qt::ForegroundRole && index.column() == 0) {
            return QBrush(severityColor(f.severity, quesail::activeThemeSpec().colors));
        }
        return {};
    }

private:
    QVector<quesail::InspectionFinding> findings_;
};

HealthRecoveryPane::HealthRecoveryPane(
    const QVector<quesail::ConnectionProfile> *profiles,
    std::function<quesail::ConnectionProfile(QString)> resolveProfile,
    std::function<void(QString, QString, QString)> openQuery,
    std::function<void(QString, QString)> openAiPrompt,
    QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      resolveProfile_(std::move(resolveProfile)),
      openQuery_(std::move(openQuery)),
      openAiPrompt_(std::move(openAiPrompt)),
      ruleSet_(quesail::defaultEnterpriseSqlPolicyRuleSet()),
      inspectionCancel_(quesail::cancellation()) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("healthRecoveryPane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("healthRecoveryTabs"));

    auto *policyPage = new QWidget(tabs_);
    auto *inspectPage = new QWidget(tabs_);
    auto *recoveryPage = new QWidget(tabs_);

    buildPolicyTab(policyPage);
    buildInspectionTab(inspectPage);
    buildRecoveryTab(recoveryPage);

    tabs_->addTab(policyPage, quesail::trText(QStringLiteral("SQL 防呆与回滚演练")));
    tabs_->addTab(inspectPage, quesail::trText(QStringLiteral("自动健康巡检")));
    tabs_->addTab(recoveryPage, quesail::trText(QStringLiteral("精准闪回与恢复")));
    root->addWidget(tabs_, 1);

    populateConnections();
    applyThemeStyling();
    updateInspectionActionStates();
}

HealthRecoveryPane::~HealthRecoveryPane() {
    if (inspectionCancel_)
        inspectionCancel_->store(true);
}

void HealthRecoveryPane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange))
        applyThemeStyling();
}

void HealthRecoveryPane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateInspectionActionStates();
}

void HealthRecoveryPane::refreshConnections() {
    populateConnections();
}

QJsonObject HealthRecoveryPane::sessionState() const {
    QJsonObject state;
    state.insert(QStringLiteral("kind"), QStringLiteral("health_recovery"));
    state.insert(QStringLiteral("activeTab"), tabs_ ? tabs_->currentIndex() : 0);
    state.insert(QStringLiteral("policyEnv"), policyEnvSelect_ ? policyEnvSelect_->currentData().toString() : QString());
    state.insert(QStringLiteral("inspectProfileId"), selectedConnectionId(inspectConnSelect_));
    state.insert(QStringLiteral("recoveryProfileId"), selectedConnectionId(recoveryConnSelect_));
    return state;
}

void HealthRecoveryPane::buildPolicyTab(QWidget *page) {
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(8);

    policyTopCard_ = new QFrame(page);
    policyTopCard_->setObjectName(QStringLiteral("policyTopCard"));
    auto *topLayout = new QHBoxLayout(policyTopCard_);
    topLayout->setContentsMargins(10, 8, 10, 8);
    topLayout->setSpacing(8);

    policyConnSelect_ = new quesail::ui::Select(policyTopCard_);
    policyConnSelect_->setObjectName(QStringLiteral("policyConnSelect"));
    policyConnSelect_->setProperty("elideCurrentText", true);
    policyConnSelect_->setMinimumWidth(180);
    policyConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    policyEnvSelect_ = new quesail::ui::Select(policyTopCard_);
    policyEnvSelect_->setObjectName(QStringLiteral("policyEnvSelect"));
    policyEnvSelect_->addItem(quesail::trText(QStringLiteral("生产 (Production)")),
                              quesail::connectionEnvironmentKey(quesail::ConnectionEnvironment::Production));
    policyEnvSelect_->addItem(quesail::trText(QStringLiteral("预发 (Staging)")),
                              quesail::connectionEnvironmentKey(quesail::ConnectionEnvironment::Staging));
    policyEnvSelect_->addItem(quesail::trText(QStringLiteral("开发 (Development)")),
                              quesail::connectionEnvironmentKey(quesail::ConnectionEnvironment::Development));
    policyEnvSelect_->addItem(quesail::trText(QStringLiteral("测试 (Testing)")),
                              quesail::connectionEnvironmentKey(quesail::ConnectionEnvironment::Testing));

    policySchemaInput_ = new quesail::ui::TextInput(policyTopCard_);
    policySchemaInput_->setObjectName(QStringLiteral("policySchemaInput"));
    policySchemaInput_->setPlaceholderText(quesail::trText(QStringLiteral("Schema (可选)")));
    policySchemaInput_->setMaximumWidth(150);

    auto *maxWriteLabel = new QLabel(quesail::trText(QStringLiteral("批量上限")), policyTopCard_);
    policyMaxWriteSpin_ = new quesail::ui::NumberInput(policyTopCard_);
    policyMaxWriteSpin_->setObjectName(QStringLiteral("policyMaxWriteSpin"));
    policyMaxWriteSpin_->setRange(1, 10000);
    policyMaxWriteSpin_->setValue(ruleSet_.maxWriteStatementsPerRun);

    evaluateBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("策略评估")), policyTopCard_);
    evaluateBtn_->setObjectName(QStringLiteral("evaluateSqlPolicyBtn"));
    evaluateBtn_->setProperty("primary", true);

    rollbackBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("生成回滚预案")),
                                           QStringLiteral("generateRollbackPlanBtn"),
                                           quesail::ui::QuickActionIcon::Undo, policyTopCard_);
    importRulesBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("导入规则")),
                                              QStringLiteral("importSqlPolicyBtn"),
                                              quesail::ui::QuickActionIcon::Import, policyTopCard_);
    exportRulesBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("导出规则")),
                                              QStringLiteral("exportSqlPolicyBtn"),
                                              quesail::ui::QuickActionIcon::Export, policyTopCard_);
    sendPolicyQueryBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("发送到查询")),
                                                  QStringLiteral("sendRollbackToQueryBtn"),
                                                  quesail::ui::QuickActionIcon::NewQuery, policyTopCard_);
    sendPolicyQueryBtn_->setEnabled(false);

    topLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("目标连接")), policyTopCard_));
    topLayout->addWidget(policyConnSelect_, 1);
    topLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("环境")), policyTopCard_));
    topLayout->addWidget(policyEnvSelect_);
    topLayout->addWidget(policySchemaInput_);
    topLayout->addWidget(maxWriteLabel);
    topLayout->addWidget(policyMaxWriteSpin_);
    topLayout->addWidget(evaluateBtn_);
    topLayout->addWidget(rollbackBtn_);
    topLayout->addWidget(importRulesBtn_);
    topLayout->addWidget(exportRulesBtn_);
    topLayout->addWidget(sendPolicyQueryBtn_);
    layout->addWidget(policyTopCard_);

    auto *statusBar = new QHBoxLayout;
    statusBar->setSpacing(8);
    policyStatusBadge_ = new QLabel(quesail::trText(QStringLiteral("待评估")), page);
    policyStatusBadge_->setTextFormat(Qt::PlainText);
    policySummaryLabel_ = new QLabel(quesail::trText(QStringLiteral("输入待变更 SQL 后点击「策略评估」或「生成回滚预案」")), page);
    policySummaryLabel_->setTextFormat(Qt::PlainText);
    policySummaryLabel_->setWordWrap(true);
    statusBar->addWidget(policyStatusBadge_);
    statusBar->addWidget(policySummaryLabel_, 1);
    layout->addLayout(statusBar);

    auto *mainSplit = new QSplitter(Qt::Vertical, page);
    mainSplit->setChildrenCollapsible(false);

    auto *topSplit = new QSplitter(Qt::Horizontal, mainSplit);
    topSplit->setChildrenCollapsible(false);

    policySqlInput_ = makeSqlBox(QStringLiteral("policySqlInput"), false, topSplit);
    policySqlInput_->setPlaceholderText(quesail::trText(QStringLiteral("在此粘贴待执行的 SQL 脚本（支持 DELETE / UPDATE / DROP / TRUNCATE / ALTER TABLE 等）")));
    topSplit->addWidget(policySqlInput_);

    policyRuleModel_ = new PolicyRuleTableModel(this);
    policyRuleModel_->setRules(ruleSet_.rules);
    policyRuleTable_ = new quesail::ui::ObjectGrid(topSplit);
    policyRuleTable_->setObjectName(QStringLiteral("policyRuleTable"));
    policyRuleTable_->setModel(policyRuleModel_);
    policyRuleTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    policyRuleTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    policyRuleTable_->setAlternatingRowColors(true);
    policyRuleTable_->verticalHeader()->hide();
    policyRuleTable_->horizontalHeader()->resizeSection(0, 48);
    policyRuleTable_->horizontalHeader()->resizeSection(1, 140);
    policyRuleTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    topSplit->addWidget(policyRuleTable_);
    topSplit->setStretchFactor(0, 5);
    topSplit->setStretchFactor(1, 6);
    mainSplit->addWidget(topSplit);

    auto *bottomSplit = new QSplitter(Qt::Horizontal, mainSplit);
    bottomSplit->setChildrenCollapsible(false);

    policyViolationModel_ = new PolicyViolationTableModel(this);
    policyViolationTable_ = new quesail::ui::ObjectGrid(bottomSplit);
    policyViolationTable_->setObjectName(QStringLiteral("policyViolationTable"));
    policyViolationTable_->setModel(policyViolationModel_);
    policyViolationTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    policyViolationTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    policyViolationTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    policyViolationTable_->setAlternatingRowColors(true);
    policyViolationTable_->verticalHeader()->hide();
    policyViolationTable_->horizontalHeader()->resizeSection(0, 54);
    policyViolationTable_->horizontalHeader()->resizeSection(1, 140);
    policyViolationTable_->horizontalHeader()->resizeSection(2, 95);
    policyViolationTable_->horizontalHeader()->setStretchLastSection(true);
    bottomSplit->addWidget(policyViolationTable_);

    rollbackPreviewEdit_ = makeSqlBox(QStringLiteral("policyRollbackPreview"), true, bottomSplit);
    rollbackPreviewEdit_->setPlaceholderText(quesail::trText(QStringLiteral("此处显示变更前快照备份 SQL、影响范围预览 SQL 与逆向回滚模板")));
    bottomSplit->addWidget(rollbackPreviewEdit_);
    bottomSplit->setStretchFactor(0, 5);
    bottomSplit->setStretchFactor(1, 6);
    mainSplit->addWidget(bottomSplit);
    mainSplit->setStretchFactor(0, 5);
    mainSplit->setStretchFactor(1, 5);
    layout->addWidget(mainSplit, 1);

    connect(policyMaxWriteSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int val) {
        ruleSet_.maxWriteStatementsPerRun = val;
    });
    connect(policyRuleTable_, &QTableView::doubleClicked, this, [this](const QModelIndex &idx) {
        policyRuleModel_->cycleActionAt(idx);
    });
    connect(evaluateBtn_, &QPushButton::clicked, this, &HealthRecoveryPane::evaluateCurrentPolicy);
    connect(rollbackBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::generateRollbackPreview);
    connect(importRulesBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::importPolicyJson);
    connect(exportRulesBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::exportPolicyJson);
    connect(sendPolicyQueryBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::sendRollbackToQuery);
}

void HealthRecoveryPane::buildInspectionTab(QWidget *page) {
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(8);

    inspectTopCard_ = new QFrame(page);
    inspectTopCard_->setObjectName(QStringLiteral("inspectTopCard"));
    auto *topLayout = new QHBoxLayout(inspectTopCard_);
    topLayout->setContentsMargins(10, 8, 10, 8);
    topLayout->setSpacing(8);

    inspectConnSelect_ = new quesail::ui::Select(inspectTopCard_);
    inspectConnSelect_->setObjectName(QStringLiteral("inspectConnSelect"));
    inspectConnSelect_->setProperty("elideCurrentText", true);
    inspectConnSelect_->setMinimumWidth(220);
    inspectConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    inspectStartBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("开始巡检")), inspectTopCard_);
    inspectStartBtn_->setObjectName(QStringLiteral("inspectStartBtn"));
    inspectStartBtn_->setProperty("primary", true);

    inspectCancelBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("取消巡检")),
                                                QStringLiteral("inspectCancelBtn"),
                                                quesail::ui::QuickActionIcon::Stop, inspectTopCard_);
    exportMdBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("导出 Markdown")),
                                           QStringLiteral("inspectExportMdBtn"),
                                           quesail::ui::QuickActionIcon::Export, inspectTopCard_);
    exportHtmlBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("导出 HTML")),
                                             QStringLiteral("inspectExportHtmlBtn"),
                                             quesail::ui::QuickActionIcon::Document, inspectTopCard_);
    aiPromptBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("AI 根因追问")),
                                           QStringLiteral("inspectAiPromptBtn"),
                                           quesail::ui::QuickActionIcon::Search, inspectTopCard_);

    topLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("巡检连接")), inspectTopCard_));
    topLayout->addWidget(inspectConnSelect_, 1);
    topLayout->addWidget(inspectStartBtn_);
    topLayout->addWidget(inspectCancelBtn_);
    topLayout->addWidget(exportMdBtn_);
    topLayout->addWidget(exportHtmlBtn_);
    topLayout->addWidget(aiPromptBtn_);
    layout->addWidget(inspectTopCard_);

    auto *summaryBar = new QHBoxLayout;
    summaryBar->setSpacing(8);
    healthScoreBadge_ = new QLabel(quesail::trText(QStringLiteral("未巡检")), page);
    healthScoreBadge_->setTextFormat(Qt::PlainText);
    inspectSummaryLabel_ = new QLabel(quesail::trText(QStringLiteral("请选择数据库连接后开始只读健康巡检")), page);
    inspectSummaryLabel_->setTextFormat(Qt::PlainText);
    inspectSummaryLabel_->setWordWrap(true);
    summaryBar->addWidget(healthScoreBadge_);
    summaryBar->addWidget(inspectSummaryLabel_, 1);
    layout->addLayout(summaryBar);

    auto *split = new QSplitter(Qt::Vertical, page);
    split->setChildrenCollapsible(false);

    findingModel_ = new InspectionFindingTableModel(this);
    findingTable_ = new quesail::ui::ObjectGrid(split);
    findingTable_->setObjectName(QStringLiteral("inspectFindingTable"));
    findingTable_->setModel(findingModel_);
    findingTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    findingTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    findingTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    findingTable_->setAlternatingRowColors(true);
    findingTable_->verticalHeader()->hide();
    findingTable_->horizontalHeader()->resizeSection(0, 72);
    findingTable_->horizontalHeader()->resizeSection(1, 100);
    findingTable_->horizontalHeader()->resizeSection(2, 230);
    findingTable_->horizontalHeader()->resizeSection(3, 130);
    findingTable_->horizontalHeader()->setStretchLastSection(true);
    split->addWidget(findingTable_);

    findingDetailEdit_ = makeSqlBox(QStringLiteral("inspectFindingDetail"), true, split);
    findingDetailEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选中巡检项后在此查看详细说明与优化建议")));
    split->addWidget(findingDetailEdit_);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 1);
    layout->addWidget(split, 1);

    connect(inspectStartBtn_, &QPushButton::clicked, this, &HealthRecoveryPane::startHealthInspection);
    connect(inspectCancelBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::cancelHealthInspection);
    connect(exportMdBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::exportInspectionMarkdown);
    connect(exportHtmlBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::exportInspectionHtml);
    connect(aiPromptBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::triggerAiRootCauseAnalysis);
    connect(findingTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &, const QModelIndex &) { updateInspectionDetail(); });
}

void HealthRecoveryPane::buildRecoveryTab(QWidget *page) {
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(8);

    recoveryTopCard_ = new QFrame(page);
    recoveryTopCard_->setObjectName(QStringLiteral("recoveryTopCard"));
    auto *grid = new QGridLayout(recoveryTopCard_);
    grid->setContentsMargins(10, 8, 10, 8);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(6);

    recoveryConnSelect_ = new quesail::ui::Select(recoveryTopCard_);
    recoveryConnSelect_->setObjectName(QStringLiteral("recoveryConnSelect"));
    recoveryConnSelect_->setProperty("elideCurrentText", true);
    recoveryConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    recoveryModeSelect_ = new quesail::ui::Select(recoveryTopCard_);
    recoveryModeSelect_->setObjectName(QStringLiteral("recoveryModeSelect"));

    recoverySchemaInput_ = new quesail::ui::TextInput(recoveryTopCard_);
    recoverySchemaInput_->setObjectName(QStringLiteral("recoverySchemaInput"));
    recoverySchemaInput_->setPlaceholderText(quesail::trText(QStringLiteral("Schema / 数据库 (可选)")));

    recoveryTableInput_ = new quesail::ui::TextInput(recoveryTopCard_);
    recoveryTableInput_->setObjectName(QStringLiteral("recoveryTableInput"));
    recoveryTableInput_->setPlaceholderText(quesail::trText(QStringLiteral("目标表名")));

    recoveryTimestampInput_ = new quesail::ui::TextInput(recoveryTopCard_);
    recoveryTimestampInput_->setObjectName(QStringLiteral("recoveryTimestampInput"));
    recoveryTimestampInput_->setPlaceholderText(QStringLiteral("2026-01-01 12:00:00"));

    recoveryStopTimestampInput_ = new quesail::ui::TextInput(recoveryTopCard_);
    recoveryStopTimestampInput_->setObjectName(QStringLiteral("recoveryStopTimestampInput"));
    recoveryStopTimestampInput_->setPlaceholderText(QStringLiteral("2026-01-01 12:30:00"));

    recoveryScnInput_ = new quesail::ui::TextInput(recoveryTopCard_);
    recoveryScnInput_->setObjectName(QStringLiteral("recoveryScnInput"));
    recoveryScnInput_->setPlaceholderText(quesail::trText(QStringLiteral("SCN 或 XID (纯数字)")));

    recoveryBinlogInput_ = new quesail::ui::TextInput(recoveryTopCard_);
    recoveryBinlogInput_->setObjectName(QStringLiteral("recoveryBinlogInput"));
    recoveryBinlogInput_->setPlaceholderText(QStringLiteral("mysql-bin.000012, mysql-bin.000013"));

    recoveryGenerateBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成恢复脚本")), recoveryTopCard_);
    recoveryGenerateBtn_->setObjectName(QStringLiteral("recoveryGenerateBtn"));
    recoveryGenerateBtn_->setProperty("primary", true);

    recoverySendQueryBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("发送到查询")),
                                                    QStringLiteral("recoverySendQueryBtn"),
                                                    quesail::ui::QuickActionIcon::NewQuery, recoveryTopCard_);
    recoverySendQueryBtn_->setEnabled(false);

    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("连接/引擎")), recoveryTopCard_), 0, 0);
    grid->addWidget(recoveryConnSelect_, 0, 1);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("恢复模式")), recoveryTopCard_), 0, 2);
    grid->addWidget(recoveryModeSelect_, 0, 3);
    grid->addWidget(recoveryGenerateBtn_, 0, 4);
    grid->addWidget(recoverySendQueryBtn_, 0, 5);

    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("Schema")), recoveryTopCard_), 1, 0);
    grid->addWidget(recoverySchemaInput_, 1, 1);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("表名")), recoveryTopCard_), 1, 2);
    grid->addWidget(recoveryTableInput_, 1, 3);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("SCN / XID")), recoveryTopCard_), 1, 4);
    grid->addWidget(recoveryScnInput_, 1, 5);

    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("目标时间")), recoveryTopCard_), 2, 0);
    grid->addWidget(recoveryTimestampInput_, 2, 1);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("截止时间")), recoveryTopCard_), 2, 2);
    grid->addWidget(recoveryStopTimestampInput_, 2, 3);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("Binlog 文件")), recoveryTopCard_), 2, 4);
    grid->addWidget(recoveryBinlogInput_, 2, 5);

    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);
    grid->setColumnStretch(5, 1);
    layout->addWidget(recoveryTopCard_);

    recoveryStatusLabel_ = new QLabel(quesail::trText(QStringLiteral("配置恢复目标参数后点击「生成恢复脚本」")), page);
    recoveryStatusLabel_->setTextFormat(Qt::PlainText);
    recoveryStatusLabel_->setWordWrap(true);
    layout->addWidget(recoveryStatusLabel_);

    auto *scriptGrid = new QGridLayout;
    scriptGrid->setSpacing(8);

    auto makeSection = [&](const QString &title, const QString &objName, QPlainTextEdit **editOut) {
        auto *box = new QWidget(page);
        auto *vbox = new QVBoxLayout(box);
        vbox->setContentsMargins(0, 0, 0, 0);
        vbox->setSpacing(4);
        auto *lbl = new QLabel(title, box);
        lbl->setTextFormat(Qt::PlainText);
        vbox->addWidget(lbl);
        auto *edit = makeSqlBox(objName, true, box);
        vbox->addWidget(edit, 1);
        *editOut = edit;
        return box;
    };

    scriptGrid->addWidget(makeSection(quesail::trText(QStringLiteral("1. 前置状态检查 SQL")),
                                      QStringLiteral("recoveryPreflightEdit"), &recoveryPreflightEdit_), 0, 0);
    scriptGrid->addWidget(makeSection(quesail::trText(QStringLiteral("2. 影响数据预览 SQL / 命令")),
                                      QStringLiteral("recoveryPreviewEdit"), &recoveryPreviewEdit_), 0, 1);
    scriptGrid->addWidget(makeSection(quesail::trText(QStringLiteral("3. 恢复执行脚本")),
                                      QStringLiteral("recoveryScriptEdit"), &recoveryScriptEdit_), 1, 0);
    scriptGrid->addWidget(makeSection(quesail::trText(QStringLiteral("4. 恢复后数据校验 SQL")),
                                      QStringLiteral("recoveryVerifyEdit"), &recoveryVerifyEdit_), 1, 1);

    layout->addLayout(scriptGrid, 1);

    connect(recoveryConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { onRecoveryConnectionChanged(); });
    connect(recoveryGenerateBtn_, &QPushButton::clicked, this, &HealthRecoveryPane::generateRecoveryScript);
    connect(recoverySendQueryBtn_, &QToolButton::clicked, this, &HealthRecoveryPane::sendRecoveryToQuery);
}

void HealthRecoveryPane::populateConnections() {
    const QString prevPolicyId = selectedConnectionId(policyConnSelect_);
    const QString prevInspectId = selectedConnectionId(inspectConnSelect_);
    const QString prevRecoveryId = selectedConnectionId(recoveryConnSelect_);

    const QSignalBlocker b1(policyConnSelect_);
    const QSignalBlocker b2(inspectConnSelect_);
    const QSignalBlocker b3(recoveryConnSelect_);

    policyConnSelect_->clear();
    inspectConnSelect_->clear();
    recoveryConnSelect_->clear();

    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (quesail::isNonDatabaseConnection(p.driver) || quesail::isCommandDatabase(p.driver))
                continue;
            const QString endpoint = quesail::isFileDatabase(p.driver)
                ? p.database
                : QStringLiteral("%1:%2").arg(p.host).arg(p.port);
            const QString label = QStringLiteral("%1 (%2 · %3)")
                                      .arg(p.name, quesail::databaseKindName(p.driver), endpoint);
            const QIcon icon = quesail::ui::connectionListIcon(p.driver);
            policyConnSelect_->addItem(icon, label, p.id);
            inspectConnSelect_->addItem(icon, label, p.id);
            recoveryConnSelect_->addItem(icon, label, p.id);
        }
    }

    // Also allow dialect-only script rehearsal / recovery generation when no profiles exist.
    if (policyConnSelect_->count() == 0) {
        for (quesail::DatabaseKind k : {quesail::DatabaseKind::MySQL, quesail::DatabaseKind::PostgreSQL,
                                       quesail::DatabaseKind::Oracle, quesail::DatabaseKind::SQLServer,
                                       quesail::DatabaseKind::SQLite}) {
            const QString key = QStringLiteral("__dialect:%1").arg(quesail::databaseKindKey(k));
            policyConnSelect_->addItem(quesail::ui::connectionListIcon(k), quesail::databaseKindName(k), key);
        }
    }
    if (recoveryConnSelect_->count() == 0) {
        for (quesail::DatabaseKind k : {quesail::DatabaseKind::Oracle, quesail::DatabaseKind::MySQL,
                                       quesail::DatabaseKind::PostgreSQL, quesail::DatabaseKind::Dameng,
                                       quesail::DatabaseKind::Kingbase, quesail::DatabaseKind::OpenGauss}) {
            const QString key = QStringLiteral("__dialect:%1").arg(quesail::databaseKindKey(k));
            recoveryConnSelect_->addItem(quesail::ui::connectionListIcon(k), quesail::databaseKindName(k), key);
        }
    }

    auto restoreSelection = [](quesail::ui::Select *sel, const QString &id) {
        if (!sel || id.isEmpty())
            return;
        const int idx = sel->findData(id);
        if (idx >= 0)
            sel->setCurrentIndex(idx);
    };
    restoreSelection(policyConnSelect_, prevPolicyId);
    restoreSelection(inspectConnSelect_, prevInspectId);
    restoreSelection(recoveryConnSelect_, prevRecoveryId);

    onRecoveryConnectionChanged();
}

void HealthRecoveryPane::applyThemeStyling() {
    quesail::ui::styleCardPanel(policyTopCard_);
    quesail::ui::styleCardPanel(inspectTopCard_);
    quesail::ui::styleCardPanel(recoveryTopCard_);

    const auto &c = quesail::activeThemeSpec().colors;
    if (policyStatusBadge_->property("policyAction").isNull())
        applyBadgeStyle(policyStatusBadge_, c.bgSubtle, c.textSecondary, c.border);

    updateHealthScoreBadge();

    if (policyRuleModel_)
        policyRuleModel_->refreshTheme();
    if (policyViolationModel_)
        policyViolationModel_->refreshTheme();
    if (findingModel_)
        findingModel_->refreshTheme();
}

QString HealthRecoveryPane::selectedConnectionId(const quesail::ui::Select *select) const {
    if (!select)
        return {};
    return select->currentData().toString();
}

quesail::DatabaseKind HealthRecoveryPane::driverForConnection(const QString &profileId,
                                                              quesail::DatabaseKind fallback) const {
    if (profileId.startsWith(QLatin1String("__dialect:"))) {
        const quesail::DatabaseKind parsed =
            quesail::databaseKindFromKey(profileId.mid(QStringLiteral("__dialect:").size()));
        return parsed == quesail::DatabaseKind::Unknown ? fallback : parsed;
    }
    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (p.id == profileId)
                return p.driver;
        }
    }
    return fallback;
}

void HealthRecoveryPane::evaluateCurrentPolicy() {
    ruleSet_.rules = policyRuleModel_->rules();
    ruleSet_.maxWriteStatementsPerRun = policyMaxWriteSpin_->value();

    const QString profileId = selectedConnectionId(policyConnSelect_);
    const quesail::DatabaseKind kind = driverForConnection(profileId, quesail::DatabaseKind::MySQL);
    const quesail::ConnectionEnvironment env =
        quesail::connectionEnvironmentFromKey(policyEnvSelect_->currentData().toString());
    const QString sql = policySqlInput_->toPlainText();

    const quesail::SqlPolicyEvaluation eval = quesail::evaluateSqlPolicy(kind, env, sql, ruleSet_);
    policyViolationModel_->setViolations(eval.violations);
    policySummaryLabel_->setText(eval.summary);
    updatePolicyStatusBadge(eval);

    generateRollbackPreview();
}

void HealthRecoveryPane::updatePolicyStatusBadge(const quesail::SqlPolicyEvaluation &eval) {
    const auto &c = quesail::activeThemeSpec().colors;
    policyStatusBadge_->setProperty("policyAction", static_cast<int>(eval.effectiveAction));
    policyStatusBadge_->setText(quesail::sqlPolicyActionLabel(eval.effectiveAction));
    switch (eval.effectiveAction) {
    case quesail::SqlPolicyAction::Block:
        applyBadgeStyle(policyStatusBadge_, c.badgeProdBg, c.badgeProdFg, c.badgeProdFg);
        break;
    case quesail::SqlPolicyAction::RequireRollbackPlan:
        applyBadgeStyle(policyStatusBadge_, c.badgeStagingBg, c.badgeStagingFg, c.badgeStagingFg);
        break;
    case quesail::SqlPolicyAction::Warn:
        applyBadgeStyle(policyStatusBadge_, c.badgeTestBg, c.badgeTestFg, c.badgeTestFg);
        break;
    case quesail::SqlPolicyAction::Allow:
        applyBadgeStyle(policyStatusBadge_, c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
        break;
    }
}

void HealthRecoveryPane::generateRollbackPreview() {
    const QString profileId = selectedConnectionId(policyConnSelect_);
    const quesail::DatabaseKind kind = driverForConnection(profileId, quesail::DatabaseKind::MySQL);
    const QString schema = policySchemaInput_->text().trimmed();
    const QString sql = policySqlInput_->toPlainText();

    currentRollbackPlan_ = quesail::buildPreChangeRollbackPlan(kind, schema, sql);

    QStringList sections;
    if (!currentRollbackPlan_.warnings.isEmpty()) {
        for (const QString &w : currentRollbackPlan_.warnings)
            sections.append(QStringLiteral("-- [!] %1").arg(w));
        sections.append(QString());
    }

    if (currentRollbackPlan_.supported) {
        sections.append(QStringLiteral("-- === 1. %1 ===")
                            .arg(quesail::trText(QStringLiteral("影响范围只读预览"))));
        sections.append(currentRollbackPlan_.affectedPreviewSql);
        sections.append(QString());
        sections.append(QStringLiteral("-- === 2. %1 ===")
                            .arg(quesail::trText(QStringLiteral("变更前快照备份 SQL"))));
        sections.append(currentRollbackPlan_.snapshotBackupSql);
        sections.append(QString());
        sections.append(QStringLiteral("-- === 3. %1 ===")
                            .arg(quesail::trText(QStringLiteral("事后回滚模板 SQL"))));
        sections.append(currentRollbackPlan_.rollbackSql);
    }

    rollbackPreviewEdit_->setPlainText(sections.join(QLatin1Char('\n')));
    sendPolicyQueryBtn_->setEnabled(currentRollbackPlan_.supported && static_cast<bool>(openQuery_));
}

void HealthRecoveryPane::importPolicyJson() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        quesail::trText(QStringLiteral("导入 SQL 防呆策略 JSON")),
        QString(),
        quesail::trText(QStringLiteral("JSON 文件 (*.json);;所有文件 (*)")));
    if (path.isEmpty())
        return;

    quesail::SqlPolicyRuleSet imported;
    QString error;
    if (!quesail::loadSqlPolicyRuleSetFile(path, imported, &error)) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导入策略失败")), error);
        return;
    }

    ruleSet_ = std::move(imported);
    {
        const QSignalBlocker blocker(policyMaxWriteSpin_);
        policyMaxWriteSpin_->setValue(ruleSet_.maxWriteStatementsPerRun);
    }
    policyRuleModel_->setRules(ruleSet_.rules);
    policySummaryLabel_->setText(
        quesail::trText(QStringLiteral("已导入策略「%1」（共 %2 条规则）"))
            .arg(ruleSet_.name)
            .arg(ruleSet_.rules.size()));
}

void HealthRecoveryPane::exportPolicyJson() {
    ruleSet_.rules = policyRuleModel_->rules();
    ruleSet_.maxWriteStatementsPerRun = policyMaxWriteSpin_->value();

    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出 SQL 防呆策略 JSON")),
        QStringLiteral("quesail-sql-policy.json"),
        quesail::trText(QStringLiteral("JSON 文件 (*.json)")));
    if (path.isEmpty())
        return;

    QString error;
    if (!quesail::saveSqlPolicyRuleSetFile(path, ruleSet_, &error)) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导出策略失败")), error);
        return;
    }

    policySummaryLabel_->setText(quesail::trText(QStringLiteral("策略规则已导出至 %1")).arg(path));
}

void HealthRecoveryPane::sendRollbackToQuery() {
    if (!openQuery_)
        return;
    const QString profileId = selectedConnectionId(policyConnSelect_);
    if (profileId.startsWith(QLatin1String("__dialect:"))) {
        quesail::ui::MessageDialog::information(
            this, quesail::trText(QStringLiteral("提示")),
            quesail::trText(QStringLiteral("请先配置并选择一个有效的数据库连接后再发送到查询页。")));
        return;
    }

    QString dbName;
    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (p.id == profileId) {
                dbName = p.database;
                break;
            }
        }
    }
    const QString script = rollbackPreviewEdit_->toPlainText().trimmed();
    if (!script.isEmpty())
        openQuery_(profileId, dbName, script);
}

void HealthRecoveryPane::startHealthInspection() {
    if (inspectionRunning_ || externalBusy_)
        return;

    const QString profileId = selectedConnectionId(inspectConnSelect_);
    if (profileId.isEmpty() || profileId.startsWith(QLatin1String("__dialect:"))) {
        quesail::ui::MessageDialog::information(
            this, quesail::trText(QStringLiteral("提示")),
            quesail::trText(QStringLiteral("请先选择一个数据库连接")));
        return;
    }

    quesail::ConnectionProfile profile;
    if (resolveProfile_) {
        profile = resolveProfile_(profileId);
    } else if (profiles_) {
        for (const auto &p : *profiles_) {
            if (p.id == profileId) {
                profile = p;
                break;
            }
        }
    }
    if (profile.id.isEmpty()) {
        inspectSummaryLabel_->setText(quesail::trText(QStringLiteral("未获取到有效连接配置或凭证已取消")));
        return;
    }

    if (inspectionCancel_)
        inspectionCancel_->store(true);
    inspectionCancel_ = quesail::cancellation();
    const quesail::Cancellation cancel = inspectionCancel_;
    const quint64 gen = ++inspectionGen_;

    inspectionRunning_ = true;
    inspectSummaryLabel_->setText(quesail::trText(QStringLiteral("正在执行只读健康巡检，请稍候")));
    updateInspectionActionStates();

    QPointer<HealthRecoveryPane> self(this);
    quesail::ui::startGuardedRunnable(
        QThreadPool::globalInstance(),
        "health_inspection",
        [self, profile, cancel, gen]() mutable {
            const quesail::HealthInspectionReport report =
                quesail::runDatabaseHealthInspection(profile, cancel);
            quesail::ui::postToGui(self, [self, report, gen]() {
                if (!self)
                    return;
                self->applyInspectionReport(report, gen);
            });
        });
}

void HealthRecoveryPane::cancelHealthInspection() {
    if (inspectionCancel_)
        inspectionCancel_->store(true);
    inspectSummaryLabel_->setText(quesail::trText(QStringLiteral("正在取消健康巡检")));
}

void HealthRecoveryPane::applyInspectionReport(const quesail::HealthInspectionReport &report,
                                               quint64 generation) {
    if (generation != inspectionGen_)
        return;

    inspectionRunning_ = false;
    currentReport_ = report;
    findingModel_->setFindings(report.findings);
    inspectSummaryLabel_->setText(report.summary);
    updateHealthScoreBadge();
    updateInspectionDetail();
    updateInspectionActionStates();
}

void HealthRecoveryPane::updateHealthScoreBadge() {
    const auto &c = quesail::activeThemeSpec().colors;
    if (currentReport_.capturedAtUtcIso.isEmpty() && currentReport_.findings.isEmpty()) {
        healthScoreBadge_->setText(quesail::trText(QStringLiteral("未巡检")));
        applyBadgeStyle(healthScoreBadge_, c.bgSubtle, c.textSecondary, c.border);
        return;
    }

    if (currentReport_.cancelled) {
        healthScoreBadge_->setText(quesail::trText(QStringLiteral("已取消")));
        applyBadgeStyle(healthScoreBadge_, c.bgSubtle, c.textMuted, c.border);
        return;
    }

    healthScoreBadge_->setText(
        quesail::trText(QStringLiteral("评分 %1")).arg(currentReport_.score));
    if (currentReport_.score >= 85)
        applyBadgeStyle(healthScoreBadge_, c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
    else if (currentReport_.score >= 60)
        applyBadgeStyle(healthScoreBadge_, c.badgeTestBg, c.badgeTestFg, c.badgeTestFg);
    else
        applyBadgeStyle(healthScoreBadge_, c.badgeProdBg, c.badgeProdFg, c.badgeProdFg);
}

void HealthRecoveryPane::updateInspectionDetail() {
    const QModelIndex idx = findingTable_->currentIndex();
    const auto *f = findingModel_->findingAt(idx.row());
    if (!f) {
        findingDetailEdit_->clear();
        return;
    }
    const QString text = quesail::trText(QStringLiteral("[%1 · %2] %3\n指标值: %4\n\n详情:\n%5\n\n优化建议:\n%6"))
                             .arg(quesail::inspectionSeverityLabel(f->severity),
                                  quesail::inspectionCategoryLabel(f->category),
                                  f->title,
                                  f->metricValue,
                                  f->detail,
                                  f->recommendation);
    findingDetailEdit_->setPlainText(text);
}

void HealthRecoveryPane::exportInspectionMarkdown() {
    if (currentReport_.findings.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出健康巡检报告 (Markdown)")),
        QStringLiteral("quesail-health-report.md"),
        quesail::trText(QStringLiteral("Markdown 文件 (*.md)")));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    const QByteArray bytes = quesail::formatHealthInspectionMarkdown(currentReport_).toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    inspectSummaryLabel_->setText(quesail::trText(QStringLiteral("Markdown 巡检报告已导出至 %1")).arg(path));
}

void HealthRecoveryPane::exportInspectionHtml() {
    if (currentReport_.findings.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出健康巡检报告 (HTML)")),
        QStringLiteral("quesail-health-report.html"),
        quesail::trText(QStringLiteral("HTML 文件 (*.html *.htm)")));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    const QByteArray bytes = quesail::formatHealthInspectionHtml(currentReport_).toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    inspectSummaryLabel_->setText(quesail::trText(QStringLiteral("HTML 巡检报告已导出至 %1")).arg(path));
}

void HealthRecoveryPane::triggerAiRootCauseAnalysis() {
    if (!openAiPrompt_ || currentReport_.findings.isEmpty())
        return;
    const QString prompt = quesail::buildHealthInspectionAiPrompt(currentReport_);
    openAiPrompt_(currentReport_.connectionId, prompt);
}

void HealthRecoveryPane::updateInspectionActionStates() {
    const bool hasConn = inspectConnSelect_ && inspectConnSelect_->count() > 0 &&
                         !selectedConnectionId(inspectConnSelect_).startsWith(QLatin1String("__dialect:"));
    const bool hasFindings = !currentReport_.findings.isEmpty();

    if (inspectStartBtn_)
        inspectStartBtn_->setEnabled(hasConn && !inspectionRunning_ && !externalBusy_);
    if (inspectCancelBtn_)
        inspectCancelBtn_->setEnabled(inspectionRunning_);
    if (exportMdBtn_)
        exportMdBtn_->setEnabled(hasFindings && !inspectionRunning_);
    if (exportHtmlBtn_)
        exportHtmlBtn_->setEnabled(hasFindings && !inspectionRunning_);
    if (aiPromptBtn_)
        aiPromptBtn_->setEnabled(hasFindings && !inspectionRunning_ && static_cast<bool>(openAiPrompt_));
}

void HealthRecoveryPane::onRecoveryConnectionChanged() {
    if (!recoveryModeSelect_)
        return;
    const QString profileId = selectedConnectionId(recoveryConnSelect_);
    const quesail::DatabaseKind driver = driverForConnection(profileId, quesail::DatabaseKind::Oracle);
    const QVector<quesail::RecoveryMode> modes = quesail::supportedRecoveryModes(driver);

    const QSignalBlocker blocker(recoveryModeSelect_);
    recoveryModeSelect_->clear();
    for (const quesail::RecoveryMode m : modes)
        recoveryModeSelect_->addItem(quesail::recoveryModeLabel(m), static_cast<int>(m));

    if (recoveryModeSelect_->count() == 0) {
        recoveryStatusLabel_->setText(
            quesail::trText(QStringLiteral("%1 暂未提供内置闪回/PITR恢复向导模板"))
                .arg(quesail::databaseKindName(driver)));
    } else {
        recoveryStatusLabel_->setText(
            quesail::trText(QStringLiteral("当前引擎 %1 支持 %2 种恢复向导模式"))
                .arg(quesail::databaseKindName(driver))
                .arg(recoveryModeSelect_->count()));
    }
}

void HealthRecoveryPane::generateRecoveryScript() {
    if (recoveryModeSelect_->count() == 0) {
        quesail::ui::MessageDialog::information(
            this, quesail::trText(QStringLiteral("提示")),
            quesail::trText(QStringLiteral("当前所选数据库引擎暂不支持内置恢复向导")));
        return;
    }

    quesail::RecoveryPlanRequest req;
    req.driver = driverForConnection(selectedConnectionId(recoveryConnSelect_), quesail::DatabaseKind::Oracle);
    req.mode = static_cast<quesail::RecoveryMode>(recoveryModeSelect_->currentData().toInt());
    req.schema = recoverySchemaInput_->text().trimmed();
    req.tableName = recoveryTableInput_->text().trimmed();
    req.timestampIso = recoveryTimestampInput_->text().trimmed();
    req.stopTimestampIso = recoveryStopTimestampInput_->text().trimmed();
    req.scn = recoveryScnInput_->text().trimmed();
    req.binlogFiles = recoveryBinlogInput_->text().trimmed();

    currentRecoveryPlan_ = quesail::buildRecoveryPlan(req);
    if (!currentRecoveryPlan_.supported) {
        recoveryStatusLabel_->setText(currentRecoveryPlan_.error);
        recoveryPreflightEdit_->clear();
        recoveryPreviewEdit_->clear();
        recoveryScriptEdit_->clear();
        recoveryVerifyEdit_->clear();
        recoverySendQueryBtn_->setEnabled(false);
        return;
    }

    QString statusText = currentRecoveryPlan_.title;
    if (!currentRecoveryPlan_.warnings.isEmpty()) {
        statusText = quesail::trText(QStringLiteral("%1 | 注意: %2"))
                         .arg(currentRecoveryPlan_.title, currentRecoveryPlan_.warnings.join(QStringLiteral("；")));
    }
    recoveryStatusLabel_->setText(statusText);
    recoveryPreflightEdit_->setPlainText(currentRecoveryPlan_.preflightSql);
    recoveryPreviewEdit_->setPlainText(currentRecoveryPlan_.previewSql);
    recoveryScriptEdit_->setPlainText(currentRecoveryPlan_.recoveryScript);
    recoveryVerifyEdit_->setPlainText(currentRecoveryPlan_.verificationSql);
    recoverySendQueryBtn_->setEnabled(static_cast<bool>(openQuery_));
}

void HealthRecoveryPane::sendRecoveryToQuery() {
    if (!openQuery_ || !currentRecoveryPlan_.supported)
        return;
    const QString profileId = selectedConnectionId(recoveryConnSelect_);
    if (profileId.startsWith(QLatin1String("__dialect:"))) {
        quesail::ui::MessageDialog::information(
            this, quesail::trText(QStringLiteral("提示")),
            quesail::trText(QStringLiteral("请先选择一个实际的数据库连接后再发送到查询页")));
        return;
    }

    QString dbName;
    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (p.id == profileId) {
                dbName = p.database;
                break;
            }
        }
    }

    const QString combined = QStringLiteral(
                                 "-- %1\n\n"
                                 "-- [1] %2\n%3\n\n"
                                 "-- [2] %4\n%5\n\n"
                                 "-- [3] %6\n%7\n\n"
                                 "-- [4] %8\n%9\n")
                                 .arg(currentRecoveryPlan_.title,
                                      quesail::trText(QStringLiteral("前置检查")),
                                      currentRecoveryPlan_.preflightSql,
                                      quesail::trText(QStringLiteral("影响数据预览")),
                                      currentRecoveryPlan_.previewSql,
                                      quesail::trText(QStringLiteral("恢复执行脚本")),
                                      currentRecoveryPlan_.recoveryScript,
                                      quesail::trText(QStringLiteral("恢复后校验")),
                                      currentRecoveryPlan_.verificationSql);
    openQuery_(profileId, dbName, combined);
}
