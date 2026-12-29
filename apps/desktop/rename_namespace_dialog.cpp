// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "rename_namespace_dialog.hpp"

#include "background_job.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QAbstractItemView>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QProgressBar>
#include <QScopedValueRollback>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextStream>
#include <QThread>
#include <QVBoxLayout>

namespace quesail::ui {

namespace {

bool isProductionProfile(const ConnectionProfile &profile) {
    return profile.environment == ConnectionEnvironment::Production;
}

QString styleBadgeLabel(const QString &fg, const QString &bg, const QString &border) {
    return QStringLiteral(
               "QLabel { color: %1; background: %2; border: 1px solid %3; "
               "border-radius: 4px; padding: 1px 7px; font-size: 11px; font-weight: 600; }")
        .arg(fg, bg, border);
}

QString styleBannerFrame(const QString &objectName,
                         const QString &bg,
                         const QString &border,
                         const QString &titleColor,
                         const QString &detailColor) {
    return QStringLiteral(
               "QFrame#%1 { background: %2; border: 1px solid %3; border-radius: 6px; }"
               "QFrame#%1 QLabel { background: transparent; border: none; color: %5; }"
               "QFrame#%1 QLabel#renameBannerTitle { color: %4; }")
        .arg(objectName, bg, border, titleColor, detailColor);
}

} // namespace

RenameNamespaceDialog::RenameNamespaceDialog(const ConnectionProfile &profile,
                                             const CatalogNode &node,
                                             QWidget *parent)
    : QDialog(parent),
      profile_(profile),
      node_(node),
      nsKind_(node.kind == QLatin1String("schema") ? NamespaceKind::Schema : NamespaceKind::Database),
      oldName_(node.kind == QLatin1String("schema")
                   ? (node.schema.trimmed().isEmpty() ? node.database.trimmed() : node.schema.trimmed())
                   : (node.database.trimmed().isEmpty() ? node.schema.trimmed() : node.database.trimmed())) {
    setObjectName(QStringLiteral("renameNamespaceDialog"));
    setWindowTitle(nsKind_ == NamespaceKind::Schema ? trText("重命名 Schema") : trText("重命名数据库"));
    resize(700, 660);
    setMinimumSize(620, 560);

    strategies_ = supportedNamespaceRenameStrategies(profile_.driver, nsKind_);
    preflightDebounce_.setSingleShot(true);
    preflightDebounce_.setInterval(300);
    connect(&preflightDebounce_, &QTimer::timeout, this, &RenameNamespaceDialog::runPreflight);

    buildUi();
    populateStrategies();
    updateContextualOptions();
    updatePreviewSqlLocal();
    applyThemeColors();
    updateActionAvailability();

    if (livePreflightEnabled_ && !oldName_.isEmpty())
        schedulePreflight();
}

RenameNamespaceDialog::~RenameNamespaceDialog() {
    if (preflightCancel_)
        preflightCancel_->store(true);
}

void RenameNamespaceDialog::setExecuteHandler(std::function<void(const NamespaceRenameRequest &)> handler) {
    executeHandler_ = std::move(handler);
}

void RenameNamespaceDialog::setCancelHandler(std::function<void()> handler) {
    cancelHandler_ = std::move(handler);
}

void RenameNamespaceDialog::setOpenSqlInEditorHandler(std::function<void(const QString &)> handler) {
    openSqlInEditorHandler_ = std::move(handler);
}

void RenameNamespaceDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    stack_ = new QStackedWidget(this);
    root->addWidget(stack_, 1);

    // ---- Page 0: Config & Preflight ----
    auto *configPage = new QWidget(stack_);
    auto *cfgLayout = new QVBoxLayout(configPage);
    cfgLayout->setContentsMargins(0, 0, 0, 0);
    cfgLayout->setSpacing(10);

    // Header row
    auto *headerRow = new QHBoxLayout();
    headerRow->setSpacing(8);
    auto *iconLabel = new QLabel(configPage);
    iconLabel->setPixmap(quickActionIcon(QuickActionIcon::Edit, false).pixmap(20, 20));
    headerRow->addWidget(iconLabel);

    oldNameLabel_ = new QLabel(oldName_, configPage);
    oldNameLabel_->setProperty("i18nSkip", true);
    applyRelativeFont(oldNameLabel_, 2, true);
    headerRow->addWidget(oldNameLabel_);

    titleBadge_ = new QLabel(
        QStringLiteral("%1 · %2").arg(databaseKindName(profile_.driver),
                                      nsKind_ == NamespaceKind::Schema ? trText("Schema") : trText("数据库")),
        configPage);
    titleBadge_->setProperty("i18nSkip", true);
    headerRow->addWidget(titleBadge_);

    if (profile_.environment != ConnectionEnvironment::Unspecified) {
        envBadge_ = new QLabel(connectionEnvironmentLabel(profile_.environment), configPage);
        headerRow->addWidget(envBadge_);
    }
    headerRow->addStretch(1);
    cfgLayout->addLayout(headerRow);

    // Form
    form_ = new QFormLayout();
    form_->setObjectName(QStringLiteral("renameNamespaceForm"));
    form_->setHorizontalSpacing(12);
    form_->setVerticalSpacing(8);
    form_->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form_->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form_->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto *newNameRow = new QHBoxLayout();
    newNameRow->setContentsMargins(0, 0, 0, 0);
    newNameRow->setSpacing(6);
    newNameInput_ = new TextInput(configPage);
    newNameInput_->setObjectName(QStringLiteral("renameNamespaceNewName"));
    newNameInput_->setText(oldName_);
    newNameInput_->setPlaceholderText(
        nsKind_ == NamespaceKind::Database &&
                (profile_.driver == DatabaseKind::SQLite || profile_.driver == DatabaseKind::DuckDb)
            ? trText("输入新的绝对文件路径")
            : trText("输入新的名称"));
    newNameRow->addWidget(newNameInput_, 1);
    browsePathBtn_ = new PushButton(trText("浏览"), configPage);
    browsePathBtn_->setObjectName(QStringLiteral("renameBrowsePathBtn"));
    newNameRow->addWidget(browsePathBtn_);
    form_->addRow(trText("新名称"), newNameRow);

    oracleUserRow_ = new QWidget(configPage);
    oracleUserRow_->setObjectName(QStringLiteral("renameOracleUserRow"));
    oracleUserRow_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *oracleLay = new QHBoxLayout(oracleUserRow_);
    oracleLay->setContentsMargins(0, 0, 0, 0);
    oracleLay->setSpacing(6);
    targetPasswordInput_ = new TextInput(oracleUserRow_);
    targetPasswordInput_->setObjectName(QStringLiteral("renameTargetPassword"));
    targetPasswordInput_->setEchoMode(QLineEdit::Password);
    targetPasswordInput_->setPlaceholderText(trText("新用户密码（选填，留空则假设目标用户已存在）"));
    oracleLay->addWidget(targetPasswordInput_, 1);
    targetTablespaceInput_ = new TextInput(oracleUserRow_);
    targetTablespaceInput_->setObjectName(QStringLiteral("renameTargetTablespace"));
    targetTablespaceInput_->setPlaceholderText(trText("默认表空间（选填）"));
    oracleLay->addWidget(targetTablespaceInput_, 1);
    form_->addRow(trText("目标用户配置"), oracleUserRow_);

    strategySelect_ = new Select(configPage);
    strategySelect_->setObjectName(QStringLiteral("renameNamespaceStrategy"));
    strategySelect_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    form_->addRow(trText("执行策略"), strategySelect_);

    strategyDescLabel_ = new QLabel(configPage);
    strategyDescLabel_->setObjectName(QStringLiteral("renameStrategyDesc"));
    strategyDescLabel_->setWordWrap(true);
    strategyDescLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    form_->addRow(QString(), strategyDescLabel_);

    lockWaitRow_ = new QWidget(configPage);
    lockWaitRow_->setObjectName(QStringLiteral("renameLockWaitRow"));
    lockWaitRow_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *lockLay = new QHBoxLayout(lockWaitRow_);
    lockLay->setContentsMargins(0, 0, 0, 0);
    lockWaitSpin_ = new QSpinBox(lockWaitRow_);
    lockWaitSpin_->setObjectName(QStringLiteral("renameLockWaitTimeout"));
    lockWaitSpin_->setRange(5, 300);
    lockWaitSpin_->setValue(15);
    lockWaitSpin_->setSuffix(QStringLiteral(" s"));
    lockLay->addWidget(lockWaitSpin_);
    lockLay->addStretch(1);
    form_->addRow(trText("锁等待超时"), lockWaitRow_);
    cfgLayout->addLayout(form_);

    // Preflight banner
    preflightBanner_ = new QFrame(configPage);
    preflightBanner_->setObjectName(QStringLiteral("renamePreflightBanner"));
    preflightBanner_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto *bannerLay = new QVBoxLayout(preflightBanner_);
    bannerLay->setContentsMargins(10, 8, 10, 8);
    bannerLay->setSpacing(3);
    preflightTitle_ = new QLabel(trText("等待输入新名称以执行预检"), preflightBanner_);
    preflightTitle_->setObjectName(QStringLiteral("renameBannerTitle"));
    QFont pfFont = preflightTitle_->font();
    pfFont.setBold(true);
    preflightTitle_->setFont(pfFont);
    bannerLay->addWidget(preflightTitle_);
    preflightDetail_ = new QLabel(preflightBanner_);
    preflightDetail_->setObjectName(QStringLiteral("renamePreflightDetail"));
    preflightDetail_->setWordWrap(true);
    preflightDetail_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    bannerLay->addWidget(preflightDetail_);
    preflightDetail_->setVisible(false);
    cfgLayout->addWidget(preflightBanner_);

    // Contextual checkboxes
    auto *optGrid = new QVBoxLayout();
    optGrid->setSpacing(4);
    chkTerminateSessions_ = new CheckBox(trText("执行前强制断开该数据库的活跃会话"), configPage);
    chkTerminateSessions_->setObjectName(QStringLiteral("renameTerminateSessions"));
    chkRewriteRefs_ = new CheckBox(trText("按词法重写视图、触发器、例程与事件中的旧命名空间限定符"), configPage);
    chkRewriteRefs_->setObjectName(QStringLiteral("renameRewriteRefs"));
    chkRewriteRefs_->setChecked(true);
    chkStripDefiner_ = new CheckBox(trText("移除重建对象的 DEFINER 子句（避免权限错误）"), configPage);
    chkStripDefiner_->setObjectName(QStringLiteral("renameStripDefiner"));
    chkStripDefiner_->setChecked(true);
    chkMigrateGrants_ = new CheckBox(trText("复制原数据库的账户授权至新数据库"), configPage);
    chkMigrateGrants_->setObjectName(QStringLiteral("renameMigrateGrants"));
    chkMigrateGrants_->setChecked(true);
    chkDropOld_ = new CheckBox(trText("校验全部通过后自动删除原命名空间（谨慎）"), configPage);
    chkDropOld_->setObjectName(QStringLiteral("renameDropOld"));
    chkDropOld_->setChecked(false);
    chkUpdateProfile_ = new CheckBox(trText("成功后自动同步连接配置与已打开查询标签"), configPage);
    chkUpdateProfile_->setObjectName(QStringLiteral("renameUpdateProfile"));
    chkUpdateProfile_->setChecked(true);

    for (auto *cb : {chkTerminateSessions_, chkRewriteRefs_, chkStripDefiner_,
                     chkMigrateGrants_, chkDropOld_, chkUpdateProfile_}) {
        optGrid->addWidget(cb);
    }
    cfgLayout->addLayout(optGrid);

    // Production confirmation box
    prodConfirmBox_ = new QFrame(configPage);
    prodConfirmBox_->setObjectName(QStringLiteral("renameProdConfirmBox"));
    prodConfirmBox_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto *prodLay = new QVBoxLayout(prodConfirmBox_);
    prodLay->setContentsMargins(10, 8, 10, 8);
    prodLay->setSpacing(4);
    prodConfirmHint_ = new QLabel(
        trText("当前为生产环境，请输入原名称「%1」以确认执行。").arg(oldName_), prodConfirmBox_);
    prodConfirmHint_->setObjectName(QStringLiteral("renameBannerTitle"));
    prodConfirmHint_->setWordWrap(true);
    prodConfirmHint_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    prodLay->addWidget(prodConfirmHint_);
    prodConfirmInput_ = new TextInput(prodConfirmBox_);
    prodConfirmInput_->setObjectName(QStringLiteral("renameProdConfirmInput"));
    prodConfirmInput_->setPlaceholderText(oldName_);
    prodLay->addWidget(prodConfirmInput_);
    cfgLayout->addWidget(prodConfirmBox_);
    prodConfirmBox_->setVisible(isProductionProfile(profile_));

    // Preview tabs
    previewTabs_ = new QTabWidget(configPage);
    previewTabs_->setMinimumHeight(140);
    sqlPreview_ = new SqlReadOnlyView(previewTabs_);
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setDatabaseKind(profile_.driver);
    sqlPreview_->setProperty("i18nSkip", true);
    previewTabs_->addTab(sqlPreview_->withActions(true), trText("SQL 预览"));

    rewritePreview_ = new SqlReadOnlyView(previewTabs_);
    rewritePreview_->setReadOnly(true);
    rewritePreview_->setDatabaseKind(profile_.driver);
    rewritePreview_->setProperty("i18nSkip", true);
    previewTabs_->addTab(rewritePreview_->withActions(true), trText("引用重写预览"));

    grantPreview_ = new SqlReadOnlyView(previewTabs_);
    grantPreview_->setReadOnly(true);
    grantPreview_->setDatabaseKind(profile_.driver);
    grantPreview_->setProperty("i18nSkip", true);
    previewTabs_->addTab(grantPreview_->withActions(true), trText("权限迁移 SQL"));
    cfgLayout->addWidget(previewTabs_, 1);

    // Footer buttons for Page 0
    auto *cfgBtns = new QHBoxLayout();
    recheckBtn_ = new PushButton(trText("重新预检"), configPage);
    cfgBtns->addWidget(recheckBtn_);
    exportPlanBtn_ = new PushButton(trText("导出变更单"), configPage);
    exportPlanBtn_->setObjectName(QStringLiteral("renameExportPlanBtn"));
    cfgBtns->addWidget(exportPlanBtn_);
    cfgBtns->addStretch(1);
    cancelConfigBtn_ = new PushButton(trText("取消"), configPage);
    cfgBtns->addWidget(cancelConfigBtn_);
    startBtn_ = new PushButton(trText("开始重命名"), configPage);
    startBtn_->setProperty("primary", true);
    cfgBtns->addWidget(startBtn_);
    cfgLayout->addLayout(cfgBtns);

    stack_->addWidget(configPage);

    // ---- Page 1: Execution Progress & Verification Report ----
    auto *execPage = new QWidget(stack_);
    auto *execLayout = new QVBoxLayout(execPage);
    execLayout->setContentsMargins(0, 0, 0, 0);
    execLayout->setSpacing(10);

    execStatusLabel_ = new QLabel(trText("正在准备执行重命名"), execPage);
    QFont stFont = execStatusLabel_->font();
    stFont.setBold(true);
    execStatusLabel_->setFont(stFont);
    execStatusLabel_->setWordWrap(true);
    execLayout->addWidget(execStatusLabel_);

    execProgress_ = new QProgressBar(execPage);
    execProgress_->setRange(0, 100);
    execProgress_->setValue(0);
    execLayout->addWidget(execProgress_);

    execErrorBanner_ = new QFrame(execPage);
    execErrorBanner_->setObjectName(QStringLiteral("renameExecErrorBanner"));
    execErrorBanner_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    auto *execErrLay = new QVBoxLayout(execErrorBanner_);
    execErrLay->setContentsMargins(10, 8, 10, 8);
    execErrLay->setSpacing(3);
    execErrorTitle_ = new QLabel(trText("重命名失败"), execErrorBanner_);
    execErrorTitle_->setObjectName(QStringLiteral("renameBannerTitle"));
    QFont errFont = execErrorTitle_->font();
    errFont.setBold(true);
    execErrorTitle_->setFont(errFont);
    execErrLay->addWidget(execErrorTitle_);
    execErrorDetail_ = new QLabel(execErrorBanner_);
    execErrorDetail_->setObjectName(QStringLiteral("renameExecErrorDetail"));
    execErrorDetail_->setWordWrap(true);
    execErrorDetail_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    execErrorDetail_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    execErrLay->addWidget(execErrorDetail_);
    execLayout->addWidget(execErrorBanner_);
    execErrorBanner_->setVisible(false);

    reportTable_ = new QTableWidget(0, 4, execPage);
    reportTable_->setHorizontalHeaderLabels(
        QStringList{trText("阶段"), trText("对象"), trText("状态"), trText("说明")});
    reportTable_->horizontalHeader()->setStretchLastSection(true);
    reportTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    reportTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    reportTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    reportTable_->verticalHeader()->setVisible(false);
    reportTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    reportTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    reportTable_->setWordWrap(true);
    reportTable_->setTextElideMode(Qt::ElideNone);
    execLayout->addWidget(reportTable_, 1);

    auto *execBtns = new QHBoxLayout();
    copyRollbackBtn_ = new PushButton(trText("复制 SQL"), execPage);
    copyRollbackBtn_->setObjectName(QStringLiteral("renameCopyRollbackBtn"));
    copyRollbackBtn_->setEnabled(false);
    execBtns->addWidget(copyRollbackBtn_);
    openRollbackInEditorBtn_ = new PushButton(trText("在查询编辑器打开"), execPage);
    openRollbackInEditorBtn_->setObjectName(QStringLiteral("renameOpenRollbackBtn"));
    openRollbackInEditorBtn_->setEnabled(false);
    execBtns->addWidget(openRollbackInEditorBtn_);
    exportRollbackBtn_ = new PushButton(trText("导出回滚或失败 SQL"), execPage);
    exportRollbackBtn_->setEnabled(false);
    execBtns->addWidget(exportRollbackBtn_);
    execBtns->addStretch(1);
    stopBtn_ = new PushButton(trText("停止"), execPage);
    stopBtn_->setObjectName(QStringLiteral("renameStopBtn"));
    execBtns->addWidget(stopBtn_);
    closeBtn_ = new PushButton(trText("关闭"), execPage);
    closeBtn_->setObjectName(QStringLiteral("renameCloseBtn"));
    closeBtn_->setEnabled(false);
    execBtns->addWidget(closeBtn_);
    execLayout->addLayout(execBtns);

    stack_->addWidget(execPage);

    // Wire signals
    connect(newNameInput_, &QLineEdit::textChanged, this, [this] {
        updatePreviewSqlLocal();
    updateActionAvailability();
        schedulePreflight();
    });
    connect(strategySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        updateContextualOptions();
        updatePreviewSqlLocal();
        schedulePreflight();
    });
    for (auto *cb : {chkTerminateSessions_, chkRewriteRefs_, chkStripDefiner_,
                     chkMigrateGrants_, chkDropOld_, chkUpdateProfile_}) {
        connect(cb, &QCheckBox::toggled, this, [this] {
            updatePreviewSqlLocal();
            if (livePreflightEnabled_)
                schedulePreflight();
        });
    }
    connect(prodConfirmInput_, &QLineEdit::textChanged, this, [this] {
    updateActionAvailability();
    });
    connect(recheckBtn_, &QPushButton::clicked, this, [this] {
        runPreflight();
    });
    connect(exportPlanBtn_, &QPushButton::clicked, this, &RenameNamespaceDialog::onExportChangePlanClicked);
    connect(cancelConfigBtn_, &QPushButton::clicked, this, &QDialog::reject);
    connect(startBtn_, &QPushButton::clicked, this, &RenameNamespaceDialog::onStartClicked);
    connect(stopBtn_, &QPushButton::clicked, this, [this] {
        if (cancelHandler_)
            cancelHandler_();
        stopBtn_->setEnabled(false);
    });
    connect(browsePathBtn_, &QPushButton::clicked, this, &RenameNamespaceDialog::onBrowseLocalFileClicked);
    connect(copyRollbackBtn_, &QPushButton::clicked, this, &RenameNamespaceDialog::onCopyRollbackClicked);
    connect(openRollbackInEditorBtn_, &QPushButton::clicked, this, &RenameNamespaceDialog::onOpenRollbackInEditorClicked);
    connect(exportRollbackBtn_, &QPushButton::clicked, this, &RenameNamespaceDialog::onExportRollbackClicked);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);
}

void RenameNamespaceDialog::setFormRowVisible(QWidget *field, bool visible) {
    if (!field)
        return;
    field->setVisible(visible);
    if (form_) {
        if (QWidget *label = form_->labelForField(field))
            label->setVisible(visible);
        form_->invalidate();
    }
}

void RenameNamespaceDialog::setPreflightDetailText(const QString &text) {
    if (!preflightDetail_)
        return;
    preflightDetail_->setText(text);
    preflightDetail_->setVisible(!text.trimmed().isEmpty());
    if (preflightBanner_ && preflightBanner_->layout())
        preflightBanner_->layout()->invalidate();
    if (isVisible() && layout())
        layout()->activate();
}

void RenameNamespaceDialog::populateStrategies() {
    strategySelect_->clear();
    for (const auto st : strategies_) {
        strategySelect_->addItem(namespaceRenameStrategyLabel(st), int(st));
    }
    const bool showStrategy = strategies_.size() > 1;
    if (!strategies_.isEmpty()) {
        strategyDescLabel_->setText(namespaceRenameStrategyDescription(strategies_.front()));
    } else {
        strategyDescLabel_->clear();
    }
    setFormRowVisible(strategySelect_, showStrategy);
    setFormRowVisible(strategyDescLabel_, showStrategy && !strategyDescLabel_->text().trimmed().isEmpty());
}

NamespaceRenameStrategy RenameNamespaceDialog::selectedStrategy() const {
    if (strategies_.isEmpty())
        return NamespaceRenameStrategy::Unsupported;
    const int idx = strategySelect_->currentIndex();
    if (idx >= 0 && idx < int(strategies_.size()))
        return strategies_[idx];
    return strategies_.front();
}

void RenameNamespaceDialog::updateContextualOptions() {
    const auto st = selectedStrategy();
    strategyDescLabel_->setText(namespaceRenameStrategyDescription(st));

    const bool isPgDb = (nsKind_ == NamespaceKind::Database &&
                         (usesPostgresCompatibleSql(profile_.driver) ||
                          isDistributedPostgres(profile_.driver) ||
                          usesPostgresCatalogDdl(profile_.driver) ||
                          profile_.driver == DatabaseKind::Doltgres));
    const bool isSqlServerDb = (nsKind_ == NamespaceKind::Database &&
                                profile_.driver == DatabaseKind::SQLServer);
    const bool isMysqlDb = (nsKind_ == NamespaceKind::Database && isMySqlFamily(profile_.driver));
    const bool isLocalFile = (st == NamespaceRenameStrategy::LocalFileRename);
    const bool isOracleUserSchema = (nsKind_ == NamespaceKind::Schema &&
                                     (usesOracleSql(profile_.driver) || profile_.driver == DatabaseKind::Dameng));
    const bool isSqlServerSchema = (nsKind_ == NamespaceKind::Schema && profile_.driver == DatabaseKind::SQLServer);

    if (browsePathBtn_)
        browsePathBtn_->setVisible(isLocalFile);
    const bool showStrategy = strategies_.size() > 1;
    setFormRowVisible(strategySelect_, showStrategy);
    setFormRowVisible(strategyDescLabel_, showStrategy && !strategyDescLabel_->text().trimmed().isEmpty());
    setFormRowVisible(oracleUserRow_, isOracleUserSchema && st == NamespaceRenameStrategy::CloneVerifyDrop);
    setFormRowVisible(lockWaitRow_, st == NamespaceRenameStrategy::MysqlFastMove);

    chkTerminateSessions_->setVisible(st == NamespaceRenameStrategy::NativeDdl && (isPgDb || isSqlServerDb));
    chkRewriteRefs_->setVisible(st == NamespaceRenameStrategy::MysqlFastMove ||
                                st == NamespaceRenameStrategy::SqlServerSchemaTransfer);
    chkStripDefiner_->setVisible(isMysqlDb &&
                                 (st == NamespaceRenameStrategy::MysqlFastMove ||
                                  st == NamespaceRenameStrategy::CloneVerifyDrop));
    chkMigrateGrants_->setVisible((isMysqlDb &&
                                   (st == NamespaceRenameStrategy::MysqlFastMove ||
                                    st == NamespaceRenameStrategy::CloneVerifyDrop)) ||
                                  (isSqlServerSchema && st == NamespaceRenameStrategy::SqlServerSchemaTransfer));
    chkDropOld_->setVisible(st == NamespaceRenameStrategy::MysqlFastMove ||
                            st == NamespaceRenameStrategy::SqlServerSchemaTransfer ||
                            st == NamespaceRenameStrategy::CloneVerifyDrop);
    chkUpdateProfile_->setVisible(nsKind_ == NamespaceKind::Database);

    previewTabs_->setTabVisible(1, st == NamespaceRenameStrategy::MysqlFastMove ||
                                       st == NamespaceRenameStrategy::SqlServerSchemaTransfer);
    previewTabs_->setTabVisible(2, isMysqlDb || isSqlServerSchema);
    if (isVisible() && layout())
        layout()->activate();
}

void RenameNamespaceDialog::updatePreviewSqlLocal() {
    const auto st = selectedStrategy();
    const QString newName = newNameInput_->text().trimmed();
    QString preview;
    if (st == NamespaceRenameStrategy::NativeDdl) {
        const auto p = buildNativeNamespaceRenameSql(
            profile_.driver, nsKind_, oldName_, newName, chkTerminateSessions_->isChecked());
        if (p.supported) {
            preview = p.statements.join(QLatin1Char('\n'));
            if (!p.warning.isEmpty())
                preview += QStringLiteral("\n\n-- ") + p.warning;
        } else {
            preview = QStringLiteral("-- ") + p.error;
        }
    } else if (st == NamespaceRenameStrategy::LocalFileRename) {
        preview = trText("-- 文件重命名：%1 → %2\n-- 同时自动处理 -wal / -shm / -journal / .wal 伴生文件。")
                      .arg(oldName_, newName);
    } else if (st == NamespaceRenameStrategy::MysqlFastMove) {
        preview = trText("CREATE DATABASE `%1`;\n-- 备份并移除触发器\nRENAME TABLE `%2`.`<table>` TO `%1`.`<table>`;\n-- 重建视图、例程、触发器与事件")
                      .arg(newName, oldName_);
        if (chkDropOld_->isChecked())
            preview += QStringLiteral("\nDROP DATABASE `%1`;").arg(oldName_);
    } else if (st == NamespaceRenameStrategy::SqlServerSchemaTransfer) {
        preview = trText("CREATE SCHEMA [%1];\nALTER SCHEMA [%1] TRANSFER [%2].<object>;")
                      .arg(newName, oldName_);
        if (chkDropOld_->isChecked())
            preview += QStringLiteral("\nDROP SCHEMA [%1];").arg(oldName_);
    } else if (st == NamespaceRenameStrategy::CloneVerifyDrop) {
        preview = trText("-- 克隆 %1 → %2 并逐表核验行数").arg(oldName_, newName);
        if (chkDropOld_->isChecked()) {
            if (supportsNamespaceDrop(profile_.driver, nsKind_)) {
                try {
                    preview += QStringLiteral("\n") + dropNamespaceSql(profile_, nsKind_, oldName_, true);
                } catch (const std::exception &) {
                }
            } else {
                preview += QStringLiteral("\n-- %1: %2").arg(trText("清理原库"), oldName_);
            }
        }
    }
    sqlPreview_->setSourceSql(preview);
}

void RenameNamespaceDialog::updateActionAvailability() {
    const QString newName = newNameInput_->text().trimmed();
    const bool validBasic = !newName.isEmpty() && newName != oldName_ && !strategies_.isEmpty();
    const bool prodOk = !isProductionProfile(profile_) || prodConfirmInput_->text().trimmed() == oldName_;
    startBtn_->setEnabled(validBasic && prodOk && !lastPreflightBlocked_ && !executionRunning_);
    recheckBtn_->setEnabled(validBasic && !preflightRunning_ && !executionRunning_);
}

NamespaceRenameRequest RenameNamespaceDialog::renameRequest() const {
    NamespaceRenameRequest req;
    req.profile = profile_;
    req.kind = nsKind_;
    req.oldName = oldName_;
    req.newName = newNameInput_->text().trimmed();
    req.strategy = selectedStrategy();
    req.terminateSessions = chkTerminateSessions_->isChecked();
    req.rewriteReferences = chkRewriteRefs_->isChecked();
    req.stripDefiner = chkStripDefiner_->isChecked();
    req.migrateGrants = chkMigrateGrants_->isChecked();
    req.dropOldAfterVerify = chkDropOld_->isChecked();
    req.updateProfileReference = chkUpdateProfile_->isChecked();
    if (lockWaitSpin_)
        req.lockWaitTimeoutSeconds = lockWaitSpin_->value();
    if (targetPasswordInput_ && oracleUserRow_ && !oracleUserRow_->isHidden())
        req.targetUserPassword = targetPasswordInput_->text();
    if (targetTablespaceInput_ && oracleUserRow_ && !oracleUserRow_->isHidden())
        req.targetDefaultTablespace = targetTablespaceInput_->text().trimmed();
    return req;
}

void RenameNamespaceDialog::schedulePreflight() {
    if (!livePreflightEnabled_)
        return;
    const QString newName = newNameInput_->text().trimmed();
    if (newName.isEmpty() || newName == oldName_) {
        lastPreflightBlocked_ = false;
        bannerTone_ = BannerTone::Neutral;
        applyPreflightBannerStyle();
        preflightTitle_->setText(trText("请输入不同于原名称的新名称"));
        setPreflightDetailText(QString());
        updateActionAvailability();
        return;
    }
    preflightDebounce_.start();
}

void RenameNamespaceDialog::runPreflight() {
    if (!livePreflightEnabled_)
        return;
    const auto req = renameRequest();
    if (req.newName.isEmpty() || req.newName == req.oldName)
        return;

    if (preflightCancel_)
        preflightCancel_->store(true);
    auto cancel = std::make_shared<std::atomic_bool>(false);
    preflightCancel_ = cancel;
    const quint64 gen = ++preflightGen_;
    preflightRunning_ = true;
    bannerTone_ = BannerTone::Neutral;
    applyPreflightBannerStyle();
    preflightTitle_->setText(trText("正在执行预检"));
    setPreflightDetailText(QString());
    updateActionAvailability();

    QPointer<RenameNamespaceDialog> guard(this);
    auto *thread = createGuardedThread(
        "rename-namespace-preflight",
        [guard, gen, req, cancel] {
            const auto result = inspectNamespaceRenamePreflight(req, cancel);
            if (!guard || cancel->load())
                return;
            QMetaObject::invokeMethod(guard, [guard, gen, result] {
                if (!guard || gen != guard->preflightGen_)
                    return;
                guard->preflightRunning_ = false;
                guard->applyPreflightResult(result);
            }, Qt::QueuedConnection);
        },
        [guard, gen](const QString &err) {
            if (!guard)
                return;
            QMetaObject::invokeMethod(guard, [guard, gen, err] {
                if (!guard || gen != guard->preflightGen_)
                    return;
                guard->preflightRunning_ = false;
                guard->bannerTone_ = BannerTone::Danger;
                guard->applyPreflightBannerStyle();
                guard->preflightTitle_->setText(trText("预检失败"));
                guard->setPreflightDetailText(err);
                guard->updateActionAvailability();
            }, Qt::QueuedConnection);
        });
    thread->start();
}

void RenameNamespaceDialog::applyPreflightResult(const NamespaceRenamePreflight &result) {
    lastPreflight_ = result;
    lastPreflightBlocked_ = result.blocked;

    if (result.blocked) {
        bannerTone_ = BannerTone::Danger;
        applyPreflightBannerStyle();
        preflightTitle_->setText(trText("预检阻止执行"));
        setPreflightDetailText(result.blockers.join(QLatin1Char('\n')));
    } else if (!result.warnings.isEmpty()) {
        bannerTone_ = BannerTone::Warning;
        applyPreflightBannerStyle();
        preflightTitle_->setText(trText("预检通过（含风险提示）"));
        setPreflightDetailText(result.warnings.join(QLatin1Char('\n')));
    } else {
        bannerTone_ = BannerTone::Success;
        applyPreflightBannerStyle();
        preflightTitle_->setText(trText("预检通过"));
        QStringList stats;
        if (result.tableCount > 0)
            stats.push_back(trText("表 %1").arg(result.tableCount));
        if (result.viewCount > 0)
            stats.push_back(trText("视图 %1").arg(result.viewCount));
        if (result.routineCount > 0)
            stats.push_back(trText("例程 %1").arg(result.routineCount));
        if (result.triggerCount > 0)
            stats.push_back(trText("触发器 %1").arg(result.triggerCount));
        if (result.activeSessions > 0)
            stats.push_back(trText("活跃会话 %1").arg(result.activeSessions));
        setPreflightDetailText(stats.isEmpty() ? trText("未发现阻塞或冲突。") : stats.join(QStringLiteral(" · ")));
    }

    if (!result.previewSqls.isEmpty())
        sqlPreview_->setSourceSql(result.previewSqls.join(QLatin1Char('\n')));

    if (!result.rewrites.isEmpty()) {
        QStringList rwText;
        for (const auto &rw : result.rewrites)
            rwText.push_back(formatNamespaceRewriteDiff(rw));
        rewritePreview_->setSourceSql(rwText.join(QStringLiteral("\n\n")));
        previewTabs_->setTabVisible(1, true);
    } else {
        rewritePreview_->setSourceSql(trText("-- 未检测到需要重写的跨命名空间引用。"));
    }

    QStringList grantSections;
    if (!result.grantSqls.isEmpty()) {
        grantSections.push_back(result.grantSqls.join(QLatin1Char('\n')));
    } else {
        grantSections.push_back(trText("-- 未检测到待迁移的库级授权。"));
    }
    if (!result.revokeSqls.isEmpty()) {
        QStringList revLines;
        revLines.push_back(trText("-- 可选：观察期结束后回收原库授权（默认注释不执行）"));
        for (const QString &rv : result.revokeSqls)
            revLines.push_back(QStringLiteral("-- ") + rv);
        grantSections.push_back(revLines.join(QLatin1Char('\n')));
    }
    if (!result.crossDbFkRepairSqls.isEmpty()) {
        grantSections.push_back(trText("-- 跨库外键修复参考 SQL") + QLatin1Char('\n') +
                                result.crossDbFkRepairSqls.join(QLatin1Char('\n')));
    }
    if (!result.postRenameHints.isEmpty()) {
        grantSections.push_back(result.postRenameHints.join(QStringLiteral("\n\n")));
    }
    grantPreview_->setSourceSql(grantSections.join(QStringLiteral("\n\n")));
    if (!result.crossDbFkRepairSqls.isEmpty() || !result.postRenameHints.isEmpty())
        previewTabs_->setTabVisible(2, true);

    if (result.isDefaultUserSchema) {
        chkDropOld_->setChecked(false);
        chkDropOld_->setEnabled(false);
    } else {
        chkDropOld_->setEnabled(true);
    }

    updateActionAvailability();
}

void RenameNamespaceDialog::onStartClicked() {
    const auto req = renameRequest();
    if (req.newName.isEmpty() || req.newName == req.oldName)
        return;

    executionRunning_ = true;
    reportTable_->setRowCount(0);
    if (execErrorDetail_)
        execErrorDetail_->clear();
    if (execErrorBanner_)
        execErrorBanner_->setVisible(false);
    execProgress_->setValue(5);
    execStatusLabel_->setText(trText("正在执行：%1 → %2").arg(req.oldName, req.newName));
    stopBtn_->setEnabled(true);
    closeBtn_->setEnabled(false);
    exportRollbackBtn_->setEnabled(false);
    stack_->setCurrentIndex(1);

    if (executeHandler_) {
        executeHandler_(req);
    }
}

void RenameNamespaceDialog::applyTaskProgress(const TaskProgress &progress) {
    if (progress.percentOverride >= 0)
        execProgress_->setValue(progress.percentOverride);
    else if (progress.total > 0)
        execProgress_->setValue(int((progress.done * 100) / progress.total));
    if (!progress.phase.isEmpty())
        execStatusLabel_->setText(progress.phase);
}

void RenameNamespaceDialog::applyRenameReport(const NamespaceRenameReport &report) {
    lastReport_ = report;
    executionRunning_ = false;
    execProgress_->setValue(report.succeeded ? 100 : execProgress_->value());
    execStatusLabel_->setText(report.summary);
    stopBtn_->setEnabled(false);
    closeBtn_->setEnabled(true);
    const bool hasExport = !report.failedSqlExport.trimmed().isEmpty();
    exportRollbackBtn_->setEnabled(hasExport);
    if (copyRollbackBtn_)
        copyRollbackBtn_->setEnabled(hasExport);
    if (openRollbackInEditorBtn_)
        openRollbackInEditorBtn_->setEnabled(hasExport && bool(openSqlInEditorHandler_));

    reportTable_->setRowCount(int(report.steps.size()));
    const auto &c = activeThemeSpec().colors;
    for (int i = 0; i < int(report.steps.size()); ++i) {
        const auto &step = report.steps[i];
        reportTable_->setItem(i, 0, new QTableWidgetItem(step.stage));
        reportTable_->setItem(i, 1, new QTableWidgetItem(step.objectName));
        const QString statusStr = step.succeeded
            ? (step.warning ? trText("警告") : trText("成功"))
            : trText("失败");
        auto *stItem = new QTableWidgetItem(statusStr);
        stItem->setForeground(QColor(step.succeeded ? (step.warning ? c.warning : c.success)
                                                    : c.danger));
        reportTable_->setItem(i, 2, stItem);
        auto *msgItem = new QTableWidgetItem(step.message);
        msgItem->setToolTip(step.message);
        reportTable_->setItem(i, 3, msgItem);
    }
    if (report.steps.size() <= 200)
        reportTable_->resizeRowsToContents(); // perf-allow: bounded rename report steps (<= 200 rows)

    if (execErrorBanner_ && execErrorDetail_) {
        if (!report.succeeded && !report.cancelled) {
            QStringList errLines;
            for (const auto &step : report.steps) {
                if (step.succeeded)
                    continue;
                const QString msg = step.message.trimmed();
                if (msg.isEmpty())
                    continue;
                if (!step.stage.trimmed().isEmpty() && !step.objectName.trimmed().isEmpty()) {
                    errLines.push_back(QStringLiteral("[%1] %2: %3")
                                           .arg(step.stage.trimmed(), step.objectName.trimmed(), msg));
                } else if (!step.stage.trimmed().isEmpty()) {
                    errLines.push_back(QStringLiteral("[%1] %2").arg(step.stage.trimmed(), msg));
                } else {
                    errLines.push_back(msg);
                }
            }
            if (errLines.isEmpty() && !report.summary.trimmed().isEmpty())
                errLines.push_back(report.summary.trimmed());
            execErrorDetail_->setText(errLines.join(QLatin1Char('\n')));
            execErrorBanner_->setVisible(!execErrorDetail_->text().trimmed().isEmpty());
        } else {
            execErrorDetail_->clear();
            execErrorBanner_->setVisible(false);
        }
    }
    if (isVisible() && layout())
        layout()->activate();
}

void RenameNamespaceDialog::resetToConfigPage() {
    executionRunning_ = false;
    stack_->setCurrentIndex(0);
    updateActionAvailability();
}

void RenameNamespaceDialog::showRestoredReport(const NamespaceRenameReport &report) {
    stack_->setCurrentIndex(1);
    applyRenameReport(report);
}

void RenameNamespaceDialog::onCopyRollbackClicked() {
    if (lastReport_.failedSqlExport.trimmed().isEmpty())
        return;
    QApplication::clipboard()->setText(lastReport_.failedSqlExport);
    execStatusLabel_->setText(trText("已复制回滚或失败 SQL 至剪贴板。"));
}

void RenameNamespaceDialog::onOpenRollbackInEditorClicked() {
    if (lastReport_.failedSqlExport.trimmed().isEmpty() || !openSqlInEditorHandler_)
        return;
    openSqlInEditorHandler_(lastReport_.failedSqlExport);
}

void RenameNamespaceDialog::onBrowseLocalFileClicked() {
    const QString filter = (profile_.driver == DatabaseKind::DuckDb)
        ? trText("DuckDB 数据库 (*.duckdb *.db);;所有文件 (*)")
        : trText("SQLite 数据库 (*.db *.sqlite *.sqlite3);;所有文件 (*)");
    const QString path = QFileDialog::getSaveFileName(
        this, trText("选择新的数据库文件路径"), newNameInput_->text().trimmed(), filter,
        nullptr, QFileDialog::DontConfirmOverwrite);
    if (!path.isEmpty())
        newNameInput_->setText(path);
}

void RenameNamespaceDialog::onExportChangePlanClicked() {
    const auto req = renameRequest();
    if (req.newName.isEmpty() || req.newName == req.oldName)
        return;
    const QString planSql = buildNamespaceRenameChangePlanSql(req, lastPreflight_);
    const QString suggested = QStringLiteral("rename-plan-%1-to-%2.sql").arg(oldName_, req.newName);
    const QString path = QFileDialog::getSaveFileName(
        this, trText("导出变更单"), suggested, trText("SQL 文件 (*.sql);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        MessageDialog::warning(this, trText("导出失败"), file.errorString());
        return;
    }
    QTextStream out(&file);
    out << planSql;
}

void RenameNamespaceDialog::onExportRollbackClicked() {
    if (lastReport_.failedSqlExport.trimmed().isEmpty())
        return;
    const QString suggested = QStringLiteral("rename-rollback-%1-%2.sql").arg(oldName_, lastReport_.newName);
    const QString path = QFileDialog::getSaveFileName(
        this, trText("导出回滚或失败 SQL"), suggested, trText("SQL 文件 (*.sql);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        MessageDialog::warning(this, trText("导出失败"), file.errorString());
        return;
    }
    QTextStream out(&file);
    out << lastReport_.failedSqlExport << '\n';
}

void RenameNamespaceDialog::applyPreflightBannerStyle() {
    if (!preflightBanner_)
        return;
    const auto &c = activeThemeSpec().colors;
    QString bg = c.bgSubtle;
    QString border = c.border;
    QString titleColor = c.textPrimary;
    QString detailColor = c.textSecondary;
    switch (bannerTone_) {
    case BannerTone::Success:
        bg = c.badgeDevBg;
        border = c.success;
        titleColor = c.badgeDevFg;
        detailColor = c.textPrimary;
        break;
    case BannerTone::Warning:
        bg = c.badgeStagingBg;
        border = c.warning;
        titleColor = c.badgeStagingFg;
        detailColor = c.textPrimary;
        break;
    case BannerTone::Danger:
        bg = c.badgeProdBg;
        border = c.danger;
        titleColor = c.badgeProdFg;
        detailColor = c.textPrimary;
        break;
    case BannerTone::Neutral:
        break;
    }
    const QString css = styleBannerFrame(
        QStringLiteral("renamePreflightBanner"), bg, border, titleColor, detailColor);
    if (preflightBanner_->styleSheet() != css)
        preflightBanner_->setStyleSheet(css);
}

void RenameNamespaceDialog::applyThemeColors() {
    if (applyingTheme_)
        return;
    QScopedValueRollback<bool> guard(applyingTheme_, true);
    const auto &c = activeThemeSpec().colors;
    titleBadge_->setStyleSheet(styleBadgeLabel(c.accent, c.accentSoft, c.border));
    if (envBadge_) {
        const bool isProd = isProductionProfile(profile_);
        envBadge_->setStyleSheet(styleBadgeLabel(
            isProd ? c.badgeProdFg : c.badgeStagingFg,
            isProd ? c.badgeProdBg : c.badgeStagingBg,
            isProd ? c.danger : c.warning));
    }
    strategyDescLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; font-size: 12px; }").arg(c.textMuted));
    const QString prodCss = styleBannerFrame(
        QStringLiteral("renameProdConfirmBox"), c.badgeProdBg, c.danger, c.badgeProdFg, c.textPrimary);
    if (prodConfirmBox_->styleSheet() != prodCss)
        prodConfirmBox_->setStyleSheet(prodCss);
    if (execErrorBanner_) {
        const QString errCss = styleBannerFrame(
            QStringLiteral("renameExecErrorBanner"), c.badgeProdBg, c.danger, c.badgeProdFg, c.textPrimary);
        if (execErrorBanner_->styleSheet() != errCss)
            execErrorBanner_->setStyleSheet(errCss);
    }
    applyPreflightBannerStyle();
    if (sqlPreview_)
        sqlPreview_->refreshTheme();
    if (rewritePreview_)
        rewritePreview_->refreshTheme();
    if (grantPreview_)
        grantPreview_->refreshTheme();
}

void RenameNamespaceDialog::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        applyThemeColors();
}

bool migrateTableSettingsNamespaceKeys(QJsonObject &tableSettings,
                                       const QString &profileId,
                                       NamespaceKind kind,
                                       const QString &oldName,
                                       const QString &newName) {
    if (profileId.isEmpty() || oldName.isEmpty() || newName.isEmpty() || oldName == newName)
        return false;
    const QString prefix = profileId + QChar(0x1f);
    QVector<QPair<QString, QString>> renames;
    for (auto it = tableSettings.constBegin(); it != tableSettings.constEnd(); ++it) {
        const QString key = it.key();
        if (!key.startsWith(prefix))
            continue;
        const QStringList parts = key.split(QChar(0x1f));
        if (parts.size() != 3)
            continue;
        QString db = parts[1];
        QString schema = parts[2];
        bool changed = false;
        if (kind == NamespaceKind::Database && db.compare(oldName, Qt::CaseInsensitive) == 0) {
            db = newName;
            changed = true;
        } else if (kind == NamespaceKind::Schema && schema.compare(oldName, Qt::CaseInsensitive) == 0) {
            schema = newName;
            changed = true;
        }
        if (changed) {
            const QString newKey = parts[0] + QChar(0x1f) + db + QChar(0x1f) + schema;
            renames.push_back({key, newKey});
        }
    }
    if (renames.isEmpty())
        return false;
    for (const auto &pair : renames) {
        if (!tableSettings.contains(pair.second))
            tableSettings.insert(pair.second, tableSettings.value(pair.first));
        tableSettings.remove(pair.first);
    }
    return true;
}

} // namespace quesail::ui
