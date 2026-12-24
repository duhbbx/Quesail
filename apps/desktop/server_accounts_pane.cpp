// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "server_accounts_pane.hpp"

#include "../../src/core/jdbc_catalog.hpp"
#include "account_paradigm_views.hpp"
#include "account_security_tools.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/informix.hpp"
#include "search_highlights.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonObject>
#include <QPointer>
#include <QPushButton>
#include <QRunnable>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QThreadPool>
#include <QTimer>
#include <QTreeView>
#include <algorithm>
#include <array>

using namespace quesail;
using namespace quesail::ui;
using A = AccountAction;
using S = AccountScope;
using P = PrincipalKind;

namespace {

QString principalKey(const ServerPrincipal &principal) {
    return QString::number(int(principal.kind)) + QChar(0) + principal.name + QChar(0) + principal.host;
}

QThreadPool *accountPool() {
    static auto *pool = [] {
        auto *app = QCoreApplication::instance();
        auto *worker = new QThreadPool(app);
        worker->setMaxThreadCount(4);
        QObject::connect(app, &QCoreApplication::aboutToQuit, worker, [worker] { worker->waitForDone(); });
        return worker;
    }();
    return pool;
}

QString actionTitle(A action, P kind = P::User) {
    switch (action) {
    case A::Create: return kind == P::Role ? QStringLiteral("新建角色") : QStringLiteral("新建用户");
    case A::Drop: return QStringLiteral("删除");
    case A::Rename: return QStringLiteral("重命名");
    case A::Password: return QStringLiteral("修改密码");
    case A::Enable: return QStringLiteral("允许登录");
    case A::Disable: return QStringLiteral("禁止登录");
    case A::Grant: return QStringLiteral("授权");
    case A::Revoke: return QStringLiteral("撤权");
    case A::Deny: return QStringLiteral("拒绝");
    }
    return {};
}

inline QLabel *plainLabel(const QString &t, const char *n = nullptr, QWidget *p = nullptr) { return accountPlainLabel(t, n, p); }
inline QComboBox *pickerField(const char *id, QWidget *p, const QString &ph = {}) { return accountPickerField(id, p, ph); }
constexpr auto monoDisplay = accountMonoDisplay;
constexpr auto createFixedBannerRow = createAccountBannerRow;
inline void setBannerText(QLabel *lbl, const QString &text,
                          AccountBannerTone tone = AccountBannerTone::Normal) {
    setAccountBannerText(lbl, text, tone);
}

} // namespace

ServerAccountsPane::ServerAccountsPane(const Profile &profile, const QString &database, ProfileProvider authenticate)
    : previewProfile_(profile),
      authenticate_(std::move(authenticate)),
      engine_(isGenericJdbc(profile.driver) ? AccountEngine::Postgres : accountEngine(profile.driver)),
      spec_(accountSurfaceSpec(engine_, profile.driver, AccountRealm::Database)),
      writable_(!profile.readOnly && !profile.http.enabled),
      genericJdbc_(isGenericJdbc(profile.driver)) {
    profileId = profile.id;
    this->database = database;
    if (!database.isEmpty())
        previewProfile_.database = database;
    if (genericJdbc_)
        previewProfile_.driver = DatabaseKind::PostgreSQL;
    setObjectName(QStringLiteral("serverAccountsWorkspace"));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 8);
    layout->setSpacing(8);

    // Header row
    auto *heading = new QHBoxLayout;
    heading->setContentsMargins(0, 0, 0, 0);
    heading->setSpacing(8);
    driverIconLabel_ = new QLabel(this);
    driverIconLabel_->setObjectName(QStringLiteral("serverAccountDriverIcon"));
    driverIconLabel_->setFixedSize(20, 20);
    driverIconLabel_->setAlignment(Qt::AlignCenter);
    driverIconLabel_->setPixmap(databaseIcon(profile.driver).pixmap(20, 20));
    heading->addWidget(driverIconLabel_, 0, Qt::AlignVCenter);
    heading->addWidget(plainLabel(quesail::trText(QStringLiteral("用户与权限")), "workspaceTitle", this), 0, Qt::AlignVCenter);
    familyBadge_ = new QLabel(quesail::trText(spec_.familyBadgeKey), this);
    familyBadge_->setObjectName(QStringLiteral("serverAccountFamilyBadge"));
    familyBadge_->setProperty("i18nSkip", true);
    familyBadge_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    applyRelativeFont(familyBadge_, -1, true);
    heading->addWidget(familyBadge_, 0, Qt::AlignVCenter);
    readOnlyBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("只读连接")), QStringLiteral("warning"), this);
    readOnlyBadge_->setObjectName(QStringLiteral("serverAccountReadOnlyBadge"));
    readOnlyBadge_->setToolTip(quesail::trText(QStringLiteral("当前连接已设为只读（或使用 HTTP 隧道），仅支持查看账号与现有授权。")));
    heading->addWidget(readOnlyBadge_, 0, Qt::AlignVCenter);
    readOnlyBadge_->setVisible(!writable_);
    heading->addWidget(plainLabel(QStringLiteral("·"), "muted", this), 0, Qt::AlignVCenter);
    connectionLabel_ = plainLabel(profile.name + QStringLiteral("  /  ") + databaseKindName(profile.driver), "muted", this);
    connectionLabel_->setProperty("i18nSkip", true);
    heading->addWidget(connectionLabel_, 0, Qt::AlignVCenter);
    heading->addStretch(1);
    auto *actionsRow = new QHBoxLayout;
    actionsRow->setContentsMargins(0, 0, 0, 0);
    actionsRow->setSpacing(6);
    heading->addLayout(actionsRow);
    layout->addLayout(heading);

    description_ = plainLabel(spec_.descriptionText, "muted", this);
    description_->setWordWrap(true);
    layout->addWidget(description_);

    if (spec_.family == AccountModelFamily::FileOrExternalIam) {
        externalCard_ = new ExternalIamInfoCard(spec_, databaseKindName(profile.driver), this);
        layout->addWidget(externalCard_, 1);
        bindThemeRefresh(this, [this] { refreshThemeStyles(); });
        refreshThemeStyles();
        return;
    }

    if (spec_.showIgniteManagementBar) {
        auto *management = new QHBoxLayout;
        management->addWidget(plainLabel(quesail::trText(QStringLiteral("管理端口")), nullptr, this));
        managementPort_ = new NumberInput(this);
        managementPort_->setObjectName(QStringLiteral("ignite3ManagementPort"));
        managementPort_->setRange(1, 65535);
        managementPort_->setValue(10400);
        management->addWidget(managementPort_);
        managementTls_ = new CheckBox(QStringLiteral("HTTPS"), this);
        managementTls_->setObjectName(QStringLiteral("ignite3ManagementTls"));
        managementTls_->setChecked(true);
        management->addWidget(managementTls_);
        management->addStretch(1);
        layout->addLayout(management);
        connect(managementTls_, &QCheckBox::toggled, this, [this](bool tls) {
            if (managementPort_->value() == (tls ? 10300 : 10400))
                managementPort_->setValue(tls ? 10400 : 10300);
        });
    }

    if (spec_.showRealmSwitcher) {
        realmChoice_ = pickerField("serverAccountsRealm", this);
        realmChoice_->setMinimumContentsLength(8);
        realmChoice_->addItems(QStringList{quesail::trText(QStringLiteral("数据库级")),
                                           quesail::trText(QStringLiteral("实例级"))});
        actionsRow->addWidget(realmChoice_);
        connect(realmChoice_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
            setRealm(index == 1 ? AccountRealm::Instance : AccountRealm::Database, true);
        });
    }

    refresh_ = new Button(quesail::trText(QStringLiteral("刷新")), "serverAccountsRefresh", QuickActionIcon::Refresh, this);
    newUser_ = new Button(quesail::trText(spec_.createUserLabelKey), "serverAccountNewUser", QuickActionIcon::Add, this);
    newUser_->setProperty("primary", true);
    setButtonIcon(newUser_, QuickActionIcon::Add, Qt::white);
    newRole_ = new Button(quesail::trText(QStringLiteral("新建角色")), "serverAccountNewRole", QuickActionIcon::Protection, this);
    external_ = new Button(quesail::trText(spec_.externalActionLabelKey), "serverAccountExternalUser", QuickActionIcon::Settings, this);
    cloneBtn_ = new Button(quesail::trText(QStringLiteral("克隆权限")), "serverAccountClone", QuickActionIcon::Copy, this);
    diffBtn_ = new Button(quesail::trText(QStringLiteral("权限对比")), "serverAccountDiff", QuickActionIcon::Compare, this);
    rlsBtn_ = new Button(quesail::trText(QStringLiteral("行级安全")), "serverAccountPgRls", QuickActionIcon::Protection, this);

    actionsRow->addWidget(refresh_);
    if (spec_.supportsClonePermissions) actionsRow->addWidget(cloneBtn_); else cloneBtn_->hide();
    if (spec_.supportsPermissionDiff) actionsRow->addWidget(diffBtn_); else diffBtn_->hide();
    if (spec_.supportsPgRls) actionsRow->addWidget(rlsBtn_); else rlsBtn_->hide();
    actionsRow->addWidget(newRole_);
    actionsRow->addWidget(newUser_);
    actionsRow->addWidget(external_);
    external_->setVisible(spec_.showExternalButton);

    auto *workspace = new QSplitter(Qt::Horizontal, this);
    workspace->setChildrenCollapsible(false);
    workspace->setHandleWidth(6);
    layout->addWidget(workspace, 1);

    // Left panel card: principals list
    leftCard_ = new QWidget(workspace);
    leftCard_->setObjectName(QStringLiteral("serverAccountsLeftCard"));
    auto *leftLayout = new QVBoxLayout(leftCard_);
    leftLayout->setContentsMargins(8, 8, 8, 8);
    leftLayout->setSpacing(6);
    auto *filters = new QHBoxLayout;
    filter_ = new TextInput(leftCard_);
    filter_->setObjectName(QStringLiteral("serverAccountsFilter"));
    filter_->setPlaceholderText(quesail::trText(QStringLiteral("搜索名称或主机")));
    filter_->setClearButtonEnabled(true);
    filter_->addAction(quickActionIcon(QuickActionIcon::Search, false), QLineEdit::LeadingPosition);
    type_ = pickerField("serverAccountsKind", leftCard_);
    type_->addItems(QStringList{quesail::trText(QStringLiteral("全部")),
                                quesail::trText(spec_.principalUserKindLabelKey),
                                quesail::trText(QStringLiteral("角色"))});
    filters->addWidget(filter_, 1);
    filters->addWidget(type_);
    leftLayout->addLayout(filters);
    type_->setVisible(spec_.showTypeFilter);

    model_ = new QStandardItemModel(this);
    model_->setHorizontalHeaderLabels(QStringList{quesail::trText(QStringLiteral("账号")),
                                                  quesail::trText(QStringLiteral("类型"))});
    view_ = new QTreeView(leftCard_);
    view_->setObjectName(QStringLiteral("serverAccountsList"));
    view_->setModel(model_);
    bindViewSearchHighlight(view_, filter_);
    view_->setRootIsDecorated(false);
    view_->setUniformRowHeights(true);
    view_->setAlternatingRowColors(true);
    view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view_->setSelectionMode(QAbstractItemView::SingleSelection);
    view_->header()->setStretchLastSection(false);
    view_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    view_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    leftLayout->addWidget(view_, 1);
    workspace->addWidget(leftCard_);

    // Right panel: structured cards with zero-flicker fixed regions
    auto *right = new QWidget(workspace);
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(2, 0, 0, 0);
    rightLayout->setSpacing(8);

    // Card 1: Selected principal identity + stable lifecycle toolbar
    identityCard_ = new QWidget(right);
    identityCard_->setObjectName(QStringLiteral("serverAccountsIdentityCard"));
    auto *idLayout = new QVBoxLayout(identityCard_);
    idLayout->setContentsMargins(12, 8, 12, 8);
    idLayout->setSpacing(6);
    summary_ = plainLabel(quesail::trText(QStringLiteral("选择一个用户或角色")), "workspaceTitle", identityCard_);
    summary_->setWordWrap(true);
    idLayout->addWidget(summary_);

    auto *lifecycle = new OverflowStrip(identityCard_);
    rename_ = new Button(quesail::trText(QStringLiteral("重命名")), "serverAccountRename", QuickActionIcon::Edit, lifecycle);
    password_ = new Button(quesail::trText(spec_.passwordActionLabelKey), "serverAccountPassword", QuickActionIcon::Key, lifecycle);
    enable_ = new Button(quesail::trText(spec_.enableActionLabelKey), "serverAccountEnable", QuickActionIcon::Check, lifecycle);
    disable_ = new Button(quesail::trText(spec_.disableActionLabelKey), "serverAccountDisable", QuickActionIcon::Disable, lifecycle);
    drop_ = new Button(quesail::trText(QStringLiteral("删除")), "serverAccountDrop", QuickActionIcon::Remove, lifecycle);
    drop_->setProperty("danger", true);
    for (auto *button : {rename_, password_, enable_, disable_, drop_})
        lifecycle->row()->addWidget(button);
    lifecycle->row()->addStretch(1);
    lifecycle->complete({rename_, password_, enable_, disable_, drop_});
    idLayout->addWidget(lifecycle);
    rightLayout->addWidget(identityCard_);

    // Card 2: Existing roles & permissions
    permCard_ = new QWidget(right);
    permCard_->setObjectName(QStringLiteral("serverAccountsPermCard"));
    auto *existingLayout = new QVBoxLayout(permCard_);
    existingLayout->setContentsMargins(12, 8, 12, 6);
    existingLayout->setSpacing(4);
    auto *permHeader = new QHBoxLayout;
    permHeader->addWidget(plainLabel(quesail::trText(spec_.permissionsSectionTitleKey), nullptr, permCard_));
    permCountBadge_ = new QLabel(permCard_);
    permCountBadge_->setObjectName(QStringLiteral("serverAccountPermCountBadge"));
    permCountBadge_->setProperty("i18nSkip", true);
    permHeader->addWidget(permCountBadge_);
    permHeader->addStretch(1);
    auto *copyPermsBtn = new Button(quesail::trText(QStringLiteral("复制")), "serverAccountCopyPermissions", QuickActionIcon::Copy, permCard_);
    connect(copyPermsBtn, &QToolButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(permissions_->toPlainText());
    });
    permissions_ = monoDisplay("serverAccountPermissions", permCard_);
    permSearch_ = new AccountPermissionSearchBar(permissions_, QStringLiteral("serverAccountPermSearch"), permCard_);
    permHeader->addWidget(permSearch_);
    permHeader->addWidget(copyPermsBtn);
    existingLayout->addLayout(permHeader);
    existingLayout->addWidget(permissions_, 1);
    detailStatusRow_ = createFixedBannerRow(detailStatus_, "serverAccountDetailStatus", "serverAccountCopyDetailStatus", permCard_);
    existingLayout->addWidget(detailStatusRow_);
    rightLayout->addWidget(permCard_, 1);

    // Card 3: Paradigm-switched permission editor
    editorCard_ = new QWidget(right);
    editorCard_->setObjectName(QStringLiteral("serverAccountsEditorCard"));
    editor_ = editorCard_;
    auto *editorLayout = new QVBoxLayout(editorCard_);
    editorLayout->setContentsMargins(12, 8, 12, 8);
    editorLayout->setSpacing(6);
    auto *editorTitle = plainLabel(quesail::trText(QStringLiteral("权限变更")), nullptr, editorCard_);
    applyRelativeFont(editorTitle, 0, true);
    editorLayout->addWidget(editorTitle);

    editorStack_ = new CompactStackedWidget(editorCard_);
    editorStack_->setObjectName(QStringLiteral("serverAccountEditorStack"));

    // Page 0: Relational / Document RBAC editor with batch matrix
    auto *rbacPage = new QWidget(editorStack_);
    auto *rbacLayout = new QVBoxLayout(rbacPage);
    rbacLayout->setContentsMargins(0, 0, 0, 0);
    rbacLayout->setSpacing(8);

    auto *target = new QHBoxLayout;
    target->setContentsMargins(0, 0, 0, 0);
    target->setSpacing(8);
    scope_ = pickerField("serverAccountScope", rbacPage);
    scope_->setMinimumWidth(160);
    scope_->setMaximumWidth(230);
    schemaLabel_ = plainLabel(quesail::trText(QStringLiteral("架构")), "muted", rbacPage);
    schema_ = pickerField("serverAccountSchema", rbacPage, QStringLiteral("选择或输入架构 / 数据库"));
    schema_->setMinimumWidth(170);
    schema_->setMaximumWidth(260);
    objectLabel_ = plainLabel(quesail::trText(QStringLiteral("对象")), "muted", rbacPage);
    object_ = pickerField("serverAccountObject", rbacPage, QStringLiteral("选择或输入对象"));
    object_->setMinimumWidth(170);
    object_->setMaximumWidth(260);
    target->addWidget(plainLabel(quesail::trText(QStringLiteral("范围")), "muted", rbacPage));
    target->addWidget(scope_);
    target->addWidget(schemaLabel_);
    target->addWidget(schema_);
    target->addWidget(objectLabel_);
    target->addWidget(object_);
    target->addStretch(1);
    rbacLayout->addLayout(target);

    rbacModeStack_ = new CompactStackedWidget(rbacPage);
    rbacModeStack_->setObjectName(QStringLiteral("serverAccountRbacModeStack"));

    // Subpage 0: Role Membership
    auto *roleSubpage = new QWidget(rbacModeStack_);
    auto *roleRow = new QHBoxLayout(roleSubpage);
    roleRow->setContentsMargins(0, 0, 0, 0);
    roleRow->setSpacing(8);
    role_ = pickerField("serverAccountRole", roleSubpage, spec_.roleInputPlaceholderKey);
    role_->setMinimumWidth(220);
    role_->setMaximumWidth(340);
    qualifier_ = new TextInput(roleSubpage);
    qualifier_->setObjectName(QStringLiteral("serverAccountRoleScope"));
    qualifier_->setMinimumWidth(180);
    qualifier_->setMaximumWidth(260);
    qualifier_->setPlaceholderText(quesail::trText(spec_.roleQualifierPlaceholderKey));
    roleRow->addWidget(plainLabel(quesail::trText(QStringLiteral("角色")), "muted", roleSubpage));
    roleRow->addWidget(role_);
    roleRow->addWidget(qualifier_);
    roleRow->addStretch(1);
    rbacModeStack_->addWidget(roleSubpage);

    // Subpage 1: Batch Privilege Matrix (+ hidden single-select combo for legacy objectName compatibility)
    auto *privSubpage = new QWidget(rbacModeStack_);
    auto *privLayout = new QVBoxLayout(privSubpage);
    privLayout->setContentsMargins(0, 0, 0, 0);
    privLayout->setSpacing(4);
    privilege_ = pickerField("serverAccountPrivilege", privSubpage);
    privilege_->hide();
    batchMatrix_ = new AccountBatchMatrixWidget(privSubpage);
    privLayout->addWidget(batchMatrix_);
    rbacModeStack_->addWidget(privSubpage);

    rbacLayout->addWidget(rbacModeStack_);

    editorDivider_ = new QFrame(rbacPage);
    editorDivider_->setFrameShape(QFrame::HLine);
    editorDivider_->setFixedHeight(1);
    rbacLayout->addWidget(editorDivider_);

    auto *actionBar = new QHBoxLayout;
    actionBar->setContentsMargins(0, 0, 0, 0);
    actionBar->setSpacing(8);
    option_ = new CheckBox(quesail::trText(QStringLiteral("允许转授")), rbacPage);
    actionBar->addWidget(option_);
    actionBar->addStretch(1);
    deny_ = new Button(quesail::trText(QStringLiteral("拒绝")), "serverAccountDeny", QuickActionIcon::Disable, rbacPage);
    revoke_ = new Button(quesail::trText(QStringLiteral("撤权")), "serverAccountRevoke", QuickActionIcon::Remove, rbacPage);
    grant_ = new Button(quesail::trText(QStringLiteral("授权")), "serverAccountGrant", QuickActionIcon::Protection, rbacPage);
    grant_->setProperty("primary", true);
    setButtonIcon(grant_, QuickActionIcon::Protection, Qt::white);
    actionBar->addWidget(deny_);
    actionBar->addWidget(revoke_);
    actionBar->addWidget(grant_);
    rbacLayout->addLayout(actionBar);
    editorStack_->addWidget(rbacPage);

    // Page 1: Redis ACL builder
    redisBuilder_ = new RedisAclBuilderWidget(editorStack_);
    editorStack_->addWidget(redisBuilder_);
    connect(redisBuilder_, &RedisAclBuilderWidget::applyChangesRequested, this, [this](const QVector<Change> &changes) {
        confirmBatch(changes);
    });

    // Page 2: KV / Config ACL builder
    kvBuilder_ = new KvAclBuilderWidget(engine_, editorStack_);
    editorStack_->addWidget(kvBuilder_);
    connect(kvBuilder_, &KvAclBuilderWidget::applyChangeRequested, this, [this](const Change &change) {
        confirmBatch(QVector<Change>{change});
    });

    if (spec_.family == AccountModelFamily::RedisAcl)
        editorStack_->setCurrentWidget(redisBuilder_);
    else if (spec_.family == AccountModelFamily::KvConfigAcl)
        editorStack_->setCurrentWidget(kvBuilder_);
    else
        editorStack_->setCurrentWidget(rbacPage);

    editorLayout->addWidget(editorStack_);
    rightLayout->addWidget(editorCard_);
    editorCard_->setVisible(spec_.showPermissionEditor);

    workspace->addWidget(right);
    workspace->setSizes({300, 800});

    // Fixed-height bottom status bar (never toggles visibility -> zero vertical jump!)
    statusRow_ = createFixedBannerRow(status_, "serverAccountsStatus", "serverAccountsCopyStatus", this);
    layout->addWidget(statusRow_);

    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();

    if (managementPort_) {
        const auto invalidate = [this] {
            catalog_ = {};
            detailsCache_.clear();
            loaded_ = false;
            rebuild();
            setBannerText(status_, {});
        };
        connect(managementPort_, qOverload<int>(&QSpinBox::valueChanged), this, invalidate);
        connect(managementTls_, &QCheckBox::toggled, this, invalidate);
    }
    connect(refresh_, &QToolButton::clicked, this, &ServerAccountsPane::refresh);
    auto *search = new QTimer(this);
    search->setSingleShot(true);
    search->setInterval(160);
    connect(filter_, &QLineEdit::textChanged, search, qOverload<>(&QTimer::start));
    connect(search, &QTimer::timeout, this, [this, search] {
        if (busy_) search->start();
        else rebuild();
    });
    connect(type_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { rebuild(); });
    connect(view_->selectionModel(), &QItemSelectionModel::currentChanged, this, [this] {
        if (!updating_) selectPrincipal();
    });
    connect(scope_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!updating_) scopeChanged();
    });
    connect(schema_, qOverload<int>(&QComboBox::activated), this, [this] { loadObjects(); });
    if (schema_->lineEdit())
        connect(schema_->lineEdit(), &QLineEdit::editingFinished, this, [this] { loadObjects(); });
    connect(role_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int row) {
        if (row >= 0 && spec_.supportsRoleQualifier)
            qualifier_->setText(role_->itemData(row).toString());
    });
    connect(batchMatrix_, &AccountBatchMatrixWidget::selectionChanged, this, [this] {
        const auto selectedPrivs = batchMatrix_->selectedPrivileges();
        if (!selectedPrivs.isEmpty() && privilege_) {
            const QSignalBlocker block(privilege_);
            const int idx = privilege_->findText(selectedPrivs.first(), Qt::MatchFixedString);
            if (idx >= 0) privilege_->setCurrentIndex(idx);
        }
    });
    connect(newUser_, &QToolButton::clicked, this, [this] { principalAction(A::Create, P::User); });
    connect(newRole_, &QToolButton::clicked, this, [this] { principalAction(A::Create, P::Role); });
    connect(cloneBtn_, &QToolButton::clicked, this, &ServerAccountsPane::openCloneDialog);
    connect(diffBtn_, &QToolButton::clicked, this, &ServerAccountsPane::openDiffDialog);
    connect(rlsBtn_, &QToolButton::clicked, this, &ServerAccountsPane::openPgRlsDialog);
    connect(external_, &QToolButton::clicked, this, [this] {
        const bool ignite = spec_.isIgnite2;
        Dialog dialog(this);
        dialog.setWindowTitle(quesail::trText(ignite ? QStringLiteral("输入已知账号") : QStringLiteral("选择外部用户")));
        auto *form = new QFormLayout(&dialog);
        form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
        auto *name = new TextInput(&dialog);
        name->setPlaceholderText(quesail::trText(ignite ? QStringLiteral("区分大小写的用户名") : QStringLiteral("Db2 授权 ID")));
        form->addRow(quesail::trText(ignite ? QStringLiteral("用户名") : QStringLiteral("授权 ID")), name);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        if (dialog.exec() != QDialog::Accepted || name->text().trimmed().isEmpty())
            return;
        const auto key = name->text().trimmed();
        auto found = std::find_if(catalog_.principals.cbegin(), catalog_.principals.cend(), [&](const auto &p) {
            return p.kind == P::User && p.name == key;
        });
        if (found == catalog_.principals.cend()) {
            if (ignite && !ignite2Known_.contains(key))
                ignite2Known_ << key;
            catalog_.principals << Principal{key, {}, P::User,
                quesail::trText(ignite ? QStringLiteral("手动输入 · 待服务器核对") : QStringLiteral("外部用户")),
                ignite && key == QLatin1String("ignite")};
        }
        filter_->clear();
        type_->setCurrentIndex(0);
        rebuild(principalKey(Principal{key, {}, P::User, {}, false}));
    });
    for (auto pair : {std::pair{rename_, A::Rename}, {password_, A::Password}, {enable_, A::Enable},
                      {disable_, A::Disable}, {drop_, A::Drop}}) {
        connect(pair.first, &QToolButton::clicked, this, [this, action = pair.second] { principalAction(action); });
    }
    for (auto pair : {std::pair{grant_, A::Grant}, {revoke_, A::Revoke}, {deny_, A::Deny}}) {
        connect(pair.first, &QToolButton::clicked, this, [this, action = pair.second] { permissionAction(action); });
    }

    updateScope();
    updateActions();
}

ServerAccountsPane::~ServerAccountsPane() {
    if (cancel_)
        cancel_->store(true);
}

void ServerAccountsPane::refreshThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    const QString cardCss = QStringLiteral("QWidget#%1 { background:%2; border:1px solid %3; border-radius:8px; }");
    for (auto *card : {leftCard_, identityCard_, permCard_, editorCard_})
        if (card) card->setStyleSheet(cardCss.arg(card->objectName(), c.bgSurface, c.borderSubtle));
    if (editorDivider_) editorDivider_->setStyleSheet(QStringLiteral("background:%1; border:none;").arg(c.borderSubtle));
    if (driverIconLabel_) driverIconLabel_->setPixmap(databaseIcon(previewProfile_.driver).pixmap(20, 20));
    if (newUser_) setButtonIcon(newUser_, QuickActionIcon::Add, Qt::white);
    if (grant_) setButtonIcon(grant_, QuickActionIcon::Protection, Qt::white);
    if (familyBadge_)
        familyBadge_->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:2px 8px; }")
            .arg(c.accentSoft, c.accentText, c.accentBorder));
    if (permCountBadge_)
        permCountBadge_->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0px 6px; }")
            .arg(c.bgSubtle, c.textSecondary, c.borderSubtle));
    if (permissions_) {
        QPalette pal = permissions_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        permissions_->setPalette(pal);
    }
    if (model_ && view_) {
        for (int row = 0; row < model_->rowCount(); ++row) {
            if (auto *nameItem = model_->item(row, 0); nameItem && nameItem->data(Qt::UserRole + 11).toBool())
                nameItem->setForeground(QColor(c.accentText));
            if (auto *kindItem = model_->item(row, 1); kindItem && kindItem->data(Qt::UserRole + 10).toBool())
                kindItem->setForeground(QColor(c.accentText));
        }
        view_->setPalette(quesail::ui::buildThemePalette(spec));
        if (view_->viewport())
            view_->viewport()->update();
    }
    if (redisBuilder_) redisBuilder_->refreshThemeStyles();
    if (kvBuilder_) kvBuilder_->refreshThemeStyles();
    if (externalCard_) externalCard_->refreshThemeStyles();
}

QJsonObject ServerAccountsPane::sessionState() const {
    QJsonObject state{{"kind", "serverAccounts"}, {"profileId", profileId}, {"database", database},
        {"filter", filter_ ? filter_->text() : QString()},
        {"type", type_ ? type_->currentIndex() : 0},
        {"realm", int(realm_)}};
    if (managementPort_) {
        state["managementPort"] = managementPort_->value();
        state["managementTls"] = managementTls_->isChecked();
    }
    return state;
}

void ServerAccountsPane::restoreState(const QJsonObject &state) {
    if (!filter_)
        return;
    if (realmChoice_ && state["realm"].toInt() == int(AccountRealm::Instance)) {
        const QSignalBlocker block(realmChoice_);
        realmChoice_->setCurrentIndex(1);
        setRealm(AccountRealm::Instance, false);
    }
    if (managementPort_) {
        managementTls_->setChecked(state["managementTls"].toBool(true));
        managementPort_->setValue(qBound(1, state["managementPort"].toInt(10400), 65535));
    }
    filter_->setText(state["filter"].toString());
    type_->setCurrentIndex(!spec_.showTypeFilter ? 0 : qBound(0, state["type"].toInt(), 2));
}

void ServerAccountsPane::setRealm(AccountRealm realm, bool load) {
    if (realm == realm_ || busy_)
        return;
    realm_ = realm;
    engine_ = accountEngine(previewProfile_.driver, realm_);
    spec_ = accountSurfaceSpec(engine_, previewProfile_.driver, realm_);
    previewProfile_.database = (realm == AccountRealm::Instance) ? QStringLiteral("master") : database;
    catalog_ = {};
    detailsCache_.clear();
    loaded_ = false;
    displayedKey_.clear();
    objectDirectory_.clear();
    if (schema_) schema_->clear();
    if (object_) object_->clear();
    if (role_) role_->clear();
    newUser_->setText(quesail::trText(spec_.createUserLabelKey));
    type_->setItemText(1, quesail::trText(spec_.principalUserKindLabelKey));
    description_->setText(spec_.descriptionText);
    if (familyBadge_)
        familyBadge_->setText(quesail::trText(spec_.familyBadgeKey));
    if (driverIconLabel_)
        driverIconLabel_->setPixmap(databaseIcon(previewProfile_.driver).pixmap(20, 20));
    connectionLabel_->setText(previewProfile_.name + QStringLiteral("  /  SQL Server"));
    setBannerText(status_, {});
    rebuild();
    if (load)
        refresh();
}

void ServerAccountsPane::dispatch(Read read, Done done, bool softDetailRead) {
    if (!softDetailRead && busy_)
        return;
    const auto profile = authenticate_();
    if (!profile) {
        setBannerText(status_, quesail::trText(QStringLiteral("连接未授权。")), AccountBannerTone::Warning);
        return;
    }
    auto target = *profile;
    const bool generic = genericJdbc_ && isGenericJdbc(target.driver);
    if ((genericJdbc_ && !generic) || (!generic && target.driver != previewProfile_.driver)) {
        setBannerText(status_, quesail::trText(QStringLiteral("连接类型已变更，请重新打开用户与权限工作台。")), AccountBannerTone::Warning);
        return;
    }
    if (managementPort_) {
        target.port = managementPort_->value();
        target.tls = managementTls_->isChecked();
    }
    if (realm_ == AccountRealm::Instance)
        target.database = QStringLiteral("master");
    if (usesInformixObjectCatalog(target.driver))
        target = informixObjectProfile(target, {});
    target.advanced.initialSql.clear();
    target.advanced.connectTimeout = qBound(1, target.advanced.connectTimeout, 12);
    target.advanced.readTimeout = qBound(1, target.advanced.readTimeout ? target.advanced.readTimeout : 15, 25);
    writable_ = !target.readOnly && !target.http.enabled;
    auto token = cancellation();
    if (!softDetailRead) {
        cancel_ = token;
        busy_ = true;
        setBannerText(status_, {});
        updateActions();
    } else {
        detailBusy_ = true;
    }
    accountPool()->start(QRunnable::create(
        [guard = QPointer<ServerAccountsPane>(this), app = QCoreApplication::instance(),
         token, read = std::move(read), done = std::move(done), target = std::move(target),
         generic, softDetailRead, expectedDatabase = database]() mutable {
            Result result;
            try {
                auto db = target.driver == DatabaseKind::Ignite3
                    ? connectIgnite3AccountManagement(target)
                    : connectDatabase(target);
                if (generic) {
                    const auto metadata = readGenericJdbcNames(*db, token);
                    CatalogNode scope;
                    scope.kind = expectedDatabase.isEmpty() ? QStringLiteral("connection") : QStringLiteral("schema");
                    scope.database = expectedDatabase;
                    if (!genericJdbcPostgresScope(metadata, scope))
                        throw std::runtime_error("用户与权限工作台需要同一 PostgreSQL 12+ JDBC Catalog。");
                    target.readOnly = target.readOnly || !genericJdbcPostgresScope(metadata, scope, true);
                    const auto path = db->execute(QStringLiteral("SET search_path = pg_catalog"), {}, token);
                    if (path.cancelled || token->load())
                        throw std::runtime_error("操作已停止。");
                    if (!path.error.isEmpty())
                        throw std::runtime_error(path.error.toStdString());
                    target.driver = DatabaseKind::PostgreSQL;
                    target.database = metadata.catalog;
                }
                result = read(*db, target, token);
            } catch (const std::exception &error) {
                result.error = QString::fromUtf8(error.what()).left(4096);
            } catch (...) {
                result.error = quesail::trText(QStringLiteral("操作失败，发生未知错误。"));
            }
            QMetaObject::invokeMethod(app, [guard, done, result = std::move(result), generic,
                                            softDetailRead, readOnly = target.readOnly,
                                            activeCatalog = target.database] {
                if (!guard)
                    return;
                if (softDetailRead) {
                    guard->detailBusy_ = false;
                } else {
                    guard->busy_ = false;
                    if (generic && result.error.isEmpty()) {
                        guard->writable_ = !readOnly;
                        guard->database = activeCatalog;
                    }
                    setBannerText(guard->status_, result.error.isEmpty() ? result.notice : result.error,
                                  result.error.isEmpty() ? inferAccountNoticeTone(result.notice) : AccountBannerTone::Error);
                }
                if (result.error.isEmpty() && done)
                    done(result);
                if (!softDetailRead)
                    guard->updateActions();
            }, Qt::QueuedConnection);
        }));
}

void ServerAccountsPane::refresh() {
    if (!refresh_)
        return;
    const auto preferred = selected() ? principalKey(*selected()) : QString();
    dispatch([realm = realm_](auto &db, const auto &p, const auto &cancel) {
        Result out;
        out.catalog = readServerAccounts(db, p, cancel, realm);
        return out;
    }, [this, preferred](const Result &out) {
        detailsCache_.clear();
        installCatalog(*out.catalog, preferred);
    });
}

void ServerAccountsPane::installCatalog(const Catalog &catalog, const QString &preferred) {
    displayedKey_.clear();
    catalog_ = catalog;
    if (spec_.isIgnite2Known) {
        for (const auto &name : ignite2Known_) {
            if (std::none_of(catalog_.principals.cbegin(), catalog_.principals.cend(),
                             [&name](const Principal &principal) { return principal.name == name; })) {
                catalog_.principals << Principal{name, {}, P::User,
                    quesail::trText(QStringLiteral("本工作台记录 · 待服务器核对")),
                    name == QLatin1String("ignite")};
            }
        }
    }
    if (!catalog.database.isEmpty()) {
        previewProfile_.database = catalog.database;
        connectionLabel_->setText(previewProfile_.name + QStringLiteral("  /  ") +
                                  databaseKindName(previewProfile_.driver) + QStringLiteral("  /  ") +
                                  catalog.database);
    }
    loaded_ = true;
    rebuild(preferred);
    if (!busy_)
        setBannerText(status_, catalog_.notice, inferAccountNoticeTone(catalog_.notice));
}

const ServerAccountsPane::Principal *ServerAccountsPane::selected() const {
    if (!view_ || !model_)
        return nullptr;
    const auto index = view_->currentIndex();
    if (!index.isValid())
        return nullptr;
    const auto row = model_->index(index.row(), 0).data(Qt::UserRole);
    if (!row.isValid())
        return nullptr;
    const int i = row.toInt();
    return i >= 0 && i < int(catalog_.principals.size()) ? &catalog_.principals.at(i) : nullptr;
}

void ServerAccountsPane::rebuild(const QString &preferred) {
    if (!model_ || !view_)
        return;
    const auto current = preferred.isEmpty() && selected() ? principalKey(*selected()) : preferred;
    updating_ = true;
    model_->removeRows(0, model_->rowCount());
    int select = -1;
    const auto &accent = quesail::activeThemeSpec().colors.accentText;
    for (int i = 0; i < int(catalog_.principals.size()); ++i) {
        const auto &p = catalog_.principals.at(i);
        const auto name = principalLabel(p);
        if (!name.contains(filter_->text(), Qt::CaseInsensitive))
            continue;
        if (type_->currentIndex() != 0 && (type_->currentIndex() == 2) != (p.kind == P::Role))
            continue;
        const auto displayName = p.current
            ? name + QStringLiteral(" (") + quesail::trText(QStringLiteral("当前")) + QStringLiteral(")")
            : name;
        auto *item = new QStandardItem(
            quickActionIcon(p.kind == P::Role ? QuickActionIcon::Protection : QuickActionIcon::Users, false),
            displayName);
        item->setData(i, Qt::UserRole);
        if (p.current) {
            auto f = item->font();
            f.setWeight(QFont::DemiBold);
            item->setFont(f);
            item->setData(true, Qt::UserRole + 11);
            item->setForeground(QColor(accent));
            item->setToolTip(quesail::trText(QStringLiteral("当前连接使用的账号")));
        }
        auto *kindItem = new QStandardItem(quesail::trText(
            p.kind == P::Role ? QStringLiteral("角色") : spec_.principalUserKindLabelKey));
        if (p.kind == P::Role) {
            kindItem->setData(true, Qt::UserRole + 10);
            kindItem->setForeground(QColor(accent));
        }
        model_->appendRow({item, kindItem});
        if (principalKey(p) == current)
            select = model_->rowCount() - 1;
    }
    if (model_->rowCount())
        view_->setCurrentIndex(model_->index(qMax(0, select), 0));
    updating_ = false;
    selectPrincipal(!busy_);
}

void ServerAccountsPane::applyDetailsToView(const QString &key, const Details &details) {
    displayedKey_ = key;
    if (permissions_)
        permissions_->setPlainText(details.permissions.join(QLatin1Char('\n')));
    if (permCountBadge_) {
        const int count = int(details.permissions.size());
        permCountBadge_->setText(quesail::trText(QStringLiteral("%1 条")).arg(count));
    }
    setBannerText(detailStatus_,
                  details.permissions.isEmpty() && details.notice.isEmpty()
                      ? quesail::trText(QStringLiteral("该账号在当前可见范围内没有直接授权。"))
                      : details.notice,
                  inferAccountNoticeTone(details.notice));
}

void ServerAccountsPane::selectPrincipal(bool read) {
    const auto *p = selected();
    const auto key = p ? principalKey(*p) : QString();
    if (key == displayedKey_ && !key.isEmpty())
        return;
    displayedKey_.clear();
    if (p) {
        QString header = principalLabel(*p);
        if (p->current)
            header += QStringLiteral("  ·  ") + quesail::trText(QStringLiteral("当前账号"));
        if (!p->status.isEmpty())
            header += QStringLiteral("  ·  ") + p->status;
        summary_->setText(header);
    } else {
        summary_->setText(quesail::trText(QStringLiteral("选择一个用户或角色")));
        if (permissions_) permissions_->clear();
        if (permCountBadge_) permCountBadge_->clear();
    }
    setBannerText(detailStatus_, {});

    const auto previous = scope_->currentData();
    {
        const QSignalBlocker blocked(scope_);
        scope_->clear();
        if (p) {
            for (const auto choice : accountScopes(engine_, p->kind))
                scope_->addItem(quesail::trText(accountScopeLabel(engine_, choice)), int(choice));
        }
        const auto index = scope_->findData(previous);
        if (index >= 0)
            scope_->setCurrentIndex(index);
    }
    {
        const QSignalBlocker blocked(role_);
        const auto current = role_->currentText();
        role_->clear();
        for (const auto &entry : catalog_.principals) {
            if (entry.kind == P::Role || spec_.includeUsersInRolePicker)
                role_->addItem(entry.name, entry.host);
        }
        role_->setCurrentIndex(-1);
        role_->setEditText(current);
    }

    updateScope();
    updateActions();

    if (!p || !read)
        return;
    if (spec_.isIgnite3Details) {
        Details d;
        d.permissions = QStringList{quesail::trText(QStringLiteral("认证提供方 · %1\n认证方式 · Basic")).arg(p->host)};
        applyDetailsToView(key, d);
        return;
    }
    if (spec_.readDetailsFromCatalogStatus) {
        Details d;
        d.permissions = QStringList{p->status};
        applyDetailsToView(key, d);
        return;
    }
    // Zero-flicker cache hit: render immediately without blanking!
    if (detailsCache_.contains(key)) {
        applyDetailsToView(key, detailsCache_.value(key));
        return;
    }
    const quint64 seq = ++detailRequestSeq_;
    setBannerText(detailStatus_, quesail::trText(QStringLiteral("正在读取授权明细")));
    dispatch([principal = *p, realm = realm_](auto &db, const auto &profile, const auto &cancel) {
        Result out;
        out.details = readServerAccountDetails(db, profile, principal, cancel, realm);
        return out;
    }, [this, key, seq](const Result &out) {
        if (!out.details)
            return;
        detailsCache_.insert(key, *out.details);
        if (seq == detailRequestSeq_) {
            applyDetailsToView(key, *out.details);
            setBannerText(status_, catalog_.notice, inferAccountNoticeTone(catalog_.notice));
        }
    }, true);
}

void ServerAccountsPane::updateActions() {
    const auto *p = selected();
    const bool canWrite = writable_ && loaded_ && !busy_;
    refresh_->setEnabled(!busy_);
    if (managementPort_) {
        managementPort_->setEnabled(!busy_);
        managementTls_->setEnabled(!busy_);
    }
    if (realmChoice_)
        realmChoice_->setEnabled(!busy_);
    // Zero-flicker: never disable list/filter on background loads
    external_->setEnabled(loaded_ && !busy_);
    if (cloneBtn_)
        cloneBtn_->setEnabled(loaded_ && p != nullptr && !busy_);
    if (diffBtn_)
        diffBtn_->setEnabled(loaded_ && int(catalog_.principals.size()) >= 2 && !busy_);
    if (rlsBtn_)
        rlsBtn_->setEnabled(loaded_ && !busy_);

    for (auto pair : {std::pair{newUser_, P::User}, {newRole_, P::Role}}) {
        const bool available = accountActionAvailable(engine_, A::Create, Principal{{}, {}, pair.second, {}, false}, previewProfile_.driver);
        pair.first->setVisible(available);
        pair.first->setEnabled(canWrite && available && (!spec_.isIgnite3 || !catalog_.providers.isEmpty()));
    }
    for (auto pair : {std::pair{rename_, A::Rename}, {password_, A::Password}, {enable_, A::Enable},
                      {disable_, A::Disable}, {drop_, A::Drop}}) {
        const Principal probe = p ? *p : Principal{{}, {}, P::User, {}, false};
        const bool available = accountActionAvailable(engine_, pair.second, probe, previewProfile_.driver);
        pair.first->setProperty("overflowExcluded", !available);
        pair.first->setVisible(available);
        pair.first->setEnabled(canWrite && p != nullptr && accountActionAvailable(engine_, pair.second, *p, previewProfile_.driver));
    }
    password_->setText(quesail::trText(spec_.passwordActionLabelKey));
    const bool canGrant = canWrite && p && !p->fixed && scope_->count() > 0;
    for (auto *button : {grant_, revoke_, deny_})
        button->setEnabled(canGrant);
    if (redisBuilder_)
        redisBuilder_->setPrincipal(p ? *p : Principal{}, canWrite && p && !p->fixed);
    if (kvBuilder_)
        kvBuilder_->setPrincipal(p ? *p : Principal{}, canWrite && p && !p->fixed);
    if (readOnlyBadge_) readOnlyBadge_->setVisible(!writable_);
    if (!writable_ && loaded_ && !busy_ && status_->text().isEmpty())
        setBannerText(status_, quesail::trText(QStringLiteral("当前连接为只读，或使用 HTTP 隧道。")), AccountBannerTone::Warning);
}

void ServerAccountsPane::updateScope() {
    if (!scope_ || !rbacModeStack_)
        return;
    const auto choice = S(scope_->currentData().toInt());
    const bool membership = (choice == S::Membership);
    const auto *p = selected();

    rbacModeStack_->setCurrentIndex(membership ? 0 : 1);
    if (qualifier_) {
        qualifier_->setVisible(membership && spec_.supportsRoleQualifier);
        qualifier_->setPlaceholderText(quesail::trText(spec_.roleQualifierPlaceholderKey));
    }
    const bool usesSchema = accountScopeUsesSchema(engine_, choice);
    const bool usesObject = spec_.isRedis || accountScopeUsesObject(choice);
    schema_->setVisible(usesSchema);
    if (schemaLabel_) schemaLabel_->setVisible(usesSchema);
    object_->setVisible(usesObject);
    if (objectLabel_) objectLabel_->setVisible(usesObject);
    if (object_->lineEdit())
        object_->lineEdit()->setPlaceholderText(quesail::trText(accountScopeObjectPlaceholderKey(choice)));

    const QStringList privs = accountPrivileges(engine_, choice);
    {
        const QSignalBlocker blocker(privilege_);
        privilege_->clear();
        privilege_->addItems(privs);
    }
    if (batchMatrix_ && !membership)
        batchMatrix_->setPrivileges(privs);

    const bool delegation = accountDelegationAllowedForPrincipal(
        engine_, choice, p ? p->kind : P::User);
    option_->setText(quesail::trText(accountGrantOptionLabelKey(engine_, choice)));
    option_->setVisible(delegation);
    if (!delegation)
        option_->setChecked(false);
    deny_->setVisible(spec_.supportsDenyAction && !membership);
    revoke_->setText(quesail::trText(accountRevokeButtonLabelKey(engine_, choice)));
}

void ServerAccountsPane::scopeChanged() {
    updateScope();
    const auto choice = S(scope_->currentData().toInt());
    if (accountScopeUsesSchema(engine_, choice) && schema_->count() == 0) {
        dispatch([](auto &db, const auto &p, const auto &cancel) {
            Result out;
            out.choices = serverAccountSchemas(db, p, cancel);
            return out;
        }, [this](const Result &out) {
            const auto text = schema_->currentText();
            schema_->addItems(out.choices);
            schema_->setEditText(text);
        }, true);
    } else if (accountScopeUsesObject(choice)) {
        loadObjects();
    }
}

void ServerAccountsPane::loadObjects() {
    const auto choice = S(scope_->currentData().toInt());
    const auto schema = schema_->currentText();
    if (!accountScopeUsesObject(choice) || (schema.isEmpty() && !spec_.objectLoadAllowsEmptySchema))
        return;
    const auto directory = QString::number(int(choice)) + QChar(0) + schema;
    if (objectDirectory_ == directory)
        return;
    const auto draft = object_->currentText();
    const auto reusable = objectDirectory_.isEmpty() ? draft : QString();
    dispatch([choice, schema](auto &db, const auto &p, const auto &cancel) {
        Result out;
        out.choices = serverAccountObjects(db, p, choice, schema, cancel);
        return out;
    }, [this, directory, reusable](const Result &out) {
        objectDirectory_ = directory;
        const QSignalBlocker blocker(object_);
        object_->clear();
        object_->addItems(out.choices);
        object_->setCurrentIndex(-1);
        object_->setEditText(reusable);
    }, true);
}

void ServerAccountsPane::principalAction(A action, P kind) {
    Change change;
    change.action = action;
    change.realm = realm_;
    if (action == A::Create) {
        if (spec_.isIgnite3 && catalog_.providers.isEmpty())
            return;
        change.principal.kind = kind;
    } else if (selected()) {
        change.principal = *selected();
    } else {
        return;
    }

    if (action == A::Create || action == A::Rename || (action == A::Password && !spec_.isWeaviate)) {
        Dialog dialog(this);
        dialog.setWindowTitle(quesail::trText(
            spec_.isSqlServerInstance && action == A::Create && kind == P::User
                ? QStringLiteral("新建登录")
                : actionTitle(action, change.principal.kind)));
        auto *form = new QFormLayout(&dialog);
        form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
        auto *name = new TextInput(&dialog);
        auto *extra = new TextInput(&dialog);
        auto *secret = new TextInput(&dialog);
        auto *again = new TextInput(&dialog);
        secret->setEchoMode(QLineEdit::Password);
        again->setEchoMode(QLineEdit::Password);
        auto *message = plainLabel({}, "muted", &dialog);
        message->setWordWrap(true);
        if (action != A::Password)
            form->addRow(quesail::trText(action == A::Rename ? QStringLiteral("新名称") : QStringLiteral("名称")), name);
        const bool user = (change.principal.kind == P::User);
        if (action == A::Create && user && spec_.supportsHostOnCreate) {
            extra->setText(QStringLiteral("%"));
            form->addRow(QStringLiteral("Host"), extra);
        }
        if (action == A::Create && user && spec_.isSqlServerDb) {
            extra->setPlaceholderText(quesail::trText(QStringLiteral("现有服务器登录名（选填）")));
            form->addRow(quesail::trText(QStringLiteral("关联登录")), extra);
            message->setText(quesail::trText(QStringLiteral("填写登录名可关联现有登录。仅填写密码会创建包含用户，两项均留空则创建 WITHOUT LOGIN 用户。")));
        }
        const bool usesPassword = action == A::Password || (action == A::Create && user && spec_.usesPasswordOnCreate);
        QComboBox *provider = nullptr;
        if (spec_.isIgnite3 && action == A::Create) {
            provider = new Select(&dialog);
            provider->addItems(catalog_.providers);
            form->addRow(quesail::trText(QStringLiteral("认证提供方")), provider);
        }
        QComboBox *etcdInitialRole = nullptr;
        if (spec_.isEtcdV2 && action == A::Create && user) {
            etcdInitialRole = new Select(&dialog);
            etcdInitialRole->addItem(quesail::trText(QStringLiteral("请选择角色")));
            for (const auto &principal : catalog_.principals)
                if (principal.kind == P::Role) etcdInitialRole->addItem(principal.name, principal.name);
            form->addRow(quesail::trText(QStringLiteral("初始角色")), etcdInitialRole);
            message->setText(quesail::trText(QStringLiteral("etcd v2 使用初始角色区分新建用户和修改密码。")));
        }
        QComboBox *nacosMember = nullptr;
        if (spec_.isNacos && action == A::Create && !user) {
            nacosMember = new Select(&dialog);
            nacosMember->addItem(quesail::trText(QStringLiteral("请选择用户")));
            for (const auto &principal : catalog_.principals)
                if (principal.kind == P::User) nacosMember->addItem(principal.name, principal.name);
            form->addRow(quesail::trText(QStringLiteral("初始成员")), nacosMember);
            message->setText(quesail::trText(QStringLiteral("Nacos 通过为用户分配角色来创建新角色。")));
        }
        if (action == A::Create && user && spec_.isWeaviate)
            message->setText(quesail::trText(QStringLiteral("服务器会生成 API 密钥，创建成功后可复制。")));
        if (action == A::Create && user && spec_.isDremio)
            message->setText(quesail::trText(QStringLiteral("创建账号后，从账号菜单单独设置密码。")));
        if (action == A::Create && user && spec_.isInformix)
            message->setText(quesail::trText(QStringLiteral("填写现有认证用户名称。Quesail 将授予当前数据库的 CONNECT 权限。")));
        if (usesPassword) {
            form->addRow(quesail::trText(QStringLiteral("密码")), secret);
            form->addRow(quesail::trText(QStringLiteral("确认密码")), again);
        }
        TextInput *oldPassword = nullptr;
        if (action == A::Password && spec_.requiresOldPasswordOnChange) {
            oldPassword = new TextInput(&dialog);
            oldPassword->setEchoMode(QLineEdit::Password);
            form->insertRow(0, quesail::trText(QStringLiteral("原密码")), oldPassword);
        }
        QSpinBox *permanentSpace = nullptr;
        if (action == A::Create && user && spec_.usesPermanentSpaceOnCreate) {
            permanentSpace = new QSpinBox(&dialog);
            permanentSpace->setRange(0, 1048576);
            permanentSpace->setSuffix(QStringLiteral(" MiB"));
            form->addRow(quesail::trText(QStringLiteral("用户持久空间")), permanentSpace);
        }
        QComboBox *dataSpace = nullptr, *indexSpace = nullptr, *quotaMode = nullptr;
        QSpinBox *quotaValue = nullptr;
        if (action == A::Create && user && spec_.supportsTablespaceQuotaOnCreate) {
            dataSpace = new Select(&dialog);
            indexSpace = new Select(&dialog);
            dataSpace->setObjectName(QStringLiteral("damengAccountDefaultTablespace"));
            indexSpace->setObjectName(spec_.isYashanTablespace || spec_.roleTablespaces
                ? QStringLiteral("accountTemporaryTablespace")
                : QStringLiteral("damengAccountDefaultIndexTablespace"));
            for (auto *combo : {dataSpace, indexSpace}) {
                combo->addItem(quesail::trText(QStringLiteral("服务器默认")));
                combo->setEnabled(false);
            }
            form->addRow(quesail::trText(QStringLiteral("默认数据表空间")), dataSpace);
            form->addRow(quesail::trText(spec_.isYashanTablespace || spec_.roleTablespaces
                ? QStringLiteral("默认临时表空间")
                : QStringLiteral("默认索引表空间")), indexSpace);
            if (!spec_.roleTablespaces || spec_.hasPermanentQuota) {
                quotaMode = new Select(&dialog);
                quotaMode->setObjectName(QStringLiteral("damengAccountQuotaMode"));
                quotaMode->addItem(quesail::trText(QStringLiteral("服务器默认")), 0);
                if (!spec_.hasPermanentQuota) {
                    quotaMode->addItem(quesail::trText(QStringLiteral("禁止分配")), 1);
                    quotaMode->addItem(quesail::trText(QStringLiteral("不限")), 2);
                }
                quotaMode->addItem(quesail::trText(QStringLiteral("固定配额")), 3);
                form->addRow(quesail::trText(spec_.hasPermanentQuota
                    ? QStringLiteral("用户持久空间配额")
                    : QStringLiteral("表空间配额")), quotaMode);
                quotaValue = new QSpinBox(&dialog);
                quotaValue->setObjectName(QStringLiteral("damengAccountQuotaSize"));
                quotaValue->setRange(1, 1048576);
                quotaValue->setValue(64);
                quotaValue->setSuffix(QStringLiteral(" MiB"));
                quotaValue->setEnabled(false);
                form->addRow(quesail::trText(QStringLiteral("配额大小")), quotaValue);
                connect(quotaMode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
                        [quotaValue, quotaMode](int) { quotaValue->setEnabled(quotaMode->currentData().toInt() == 3); });
            }
            message->setText(quesail::trText(QStringLiteral("正在读取表空间…")));
            dispatch([](Database &db, const Profile &profile, const Cancellation &token) {
                Result result;
                try { result.tablespaces = accountTablespaces(db, profile, token); }
                catch (const std::exception &error) { result.notice = QString::fromUtf8(error.what()); }
                return result;
            }, [target = QPointer<QDialog>(&dialog), dataSpace, indexSpace, message,
                roleTs = spec_.roleTablespaces, yashan = spec_.isYashanTablespace](const Result &result) {
                if (!target) return;
                message->setText(roleTs && result.notice.isEmpty() && !result.tablespaces.data.isEmpty()
                    ? quesail::trText(QStringLiteral("选择表空间时同时授予新用户在该表空间创建对象的权限。"))
                    : result.notice);
                const auto fill = [](QComboBox *combo, const QStringList &items) {
                    for (const auto &space : items) combo->addItem(space, space);
                    combo->setEnabled(!items.isEmpty());
                };
                fill(dataSpace, result.tablespaces.data);
                fill(indexSpace, yashan || roleTs ? result.tablespaces.temporary : result.tablespaces.index);
            }, true);
        }
        form->addRow(message);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        form->addRow(buttons);
        // Hide unused pre-created inputs (preserves exact QLineEdit counts checked by UiTest)
        if (action == A::Password) { name->hide(); extra->hide(); }
        else if (action == A::Rename) { extra->hide(); secret->hide(); again->hide(); }
        else if (!user) { extra->hide(); secret->hide(); again->hide(); }
        else {
            if (!spec_.supportsHostOnCreate && !spec_.isSqlServerDb) extra->hide();
            if (!usesPassword) { secret->hide(); again->hide(); }
        }
        if (action != A::Password)
            name->setFocus();
        else if (oldPassword)
            oldPassword->setFocus();
        else if (usesPassword)
            secret->setFocus();
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            if (dataSpace && detailBusy_) {
                message->setText(quesail::trText(QStringLiteral("请等待表空间目录读取完成。")));
                return;
            }
            if (action != A::Password && name->text().trimmed().isEmpty()) {
                message->setText(quesail::trText(QStringLiteral("请输入名称。"))); return;
            }
            if (etcdInitialRole && etcdInitialRole->currentData().toString().isEmpty()) {
                message->setText(quesail::trText(QStringLiteral("请选择一个已有角色。"))); return;
            }
            if (nacosMember && nacosMember->currentData().toString().isEmpty()) {
                message->setText(quesail::trText(QStringLiteral("请选择一个已有用户。"))); return;
            }
            if (usesPassword && (secret->text() != again->text() ||
                (secret->text().isEmpty() && !(action == A::Create && spec_.isSqlServerDb)))) {
                message->setText(quesail::trText(QStringLiteral("请输入一致的密码。"))); return;
            }
            if (oldPassword && oldPassword->text().isEmpty()) {
                message->setText(quesail::trText(QStringLiteral("请输入原密码。"))); return;
            }
            if (spec_.isSqlServerDb && !secret->text().isEmpty() && !extra->text().trimmed().isEmpty()) {
                message->setText(quesail::trText(QStringLiteral("请选择关联登录或包含用户密码中的一项。"))); return;
            }
            if (dataSpace) {
                change.defaultTablespace = dataSpace->currentData().toString();
                if (spec_.isYashanTablespace || spec_.roleTablespaces)
                    change.temporaryTablespace = indexSpace->currentData().toString();
                else
                    change.defaultIndexTablespace = indexSpace->currentData().toString();
                if (spec_.isYashanTablespace && quotaMode && quotaMode->currentIndex() != 0 &&
                    change.defaultTablespace.isEmpty()) {
                    message->setText(quesail::trText(QStringLiteral("设置配额前请选择默认数据表空间。")));
                    return;
                }
                switch (quotaMode ? quotaMode->currentData().toInt() : 0) {
                case 1: change.tablespaceQuotaMiB = 0; break;
                case 2: change.tablespaceQuotaMiB = -1; break;
                case 3:
                    if (!spec_.hasPermanentQuota && change.defaultTablespace.isEmpty()) {
                        message->setText(quesail::trText(QStringLiteral("固定配额需要选择默认数据表空间。")));
                        return;
                    }
                    change.tablespaceQuotaMiB = quotaValue->value();
                    break;
                default: change.tablespaceQuotaMiB.reset();
                }
            }
            if (permanentSpace)
                change.permanentSpaceMiB = permanentSpace->value();
            dialog.accept();
        });
        if (dialog.exec() != QDialog::Accepted)
            return;
        if (action == A::Create) {
            change.principal.name = name->text().trimmed();
            if (spec_.supportsHostOnCreate && user) change.principal.host = extra->text().trimmed();
            if (spec_.isSqlServerDb) change.extra = extra->text().trimmed();
        } else if (action == A::Rename) {
            change.extra = name->text().trimmed();
        }
        change.password = secret->text();
        if (provider) change.principal.host = provider->currentText();
        if (etcdInitialRole) change.extra = etcdInitialRole->currentData().toString();
        if (nacosMember) change.extra = nacosMember->currentData().toString();
        if (oldPassword) change.currentPassword = oldPassword->text();
    }
    confirmBatch(QVector<Change>{std::move(change)});
}

void ServerAccountsPane::permissionAction(A action) {
    if (!selected())
        return;
    const auto choice = S(scope_->currentData().toInt());
    const bool membership = (choice == S::Membership);
    const QStringList selectedPrivs = (!membership && batchMatrix_)
        ? batchMatrix_->selectedPrivileges()
        : QStringList{};

    QVector<Change> batch;
    if (!membership && !selectedPrivs.isEmpty()) {
        for (const QString &priv : selectedPrivs) {
            Change change;
            change.action = action;
            change.realm = realm_;
            change.principal = *selected();
            change.scope = choice;
            change.privilege = priv;
            change.schema = schema_->currentText().trimmed();
            change.object = object_->currentText();
            if (choice != S::EtcdKey && choice != S::EtcdPrefix)
                change.object = change.object.trimmed();
            change.option = (action == A::Grant && option_->isVisible() && option_->isChecked());
            batch.push_back(std::move(change));
        }
    } else {
        Change change;
        change.action = action;
        change.realm = realm_;
        change.principal = *selected();
        change.scope = choice;
        change.privilege = privilege_->currentText();
        change.schema = schema_->currentText().trimmed();
        change.object = membership ? role_->currentText() : object_->currentText();
        if (choice != S::EtcdKey && choice != S::EtcdPrefix)
            change.object = change.object.trimmed();
        if (membership)
            change.extra = qualifier_->text().trimmed();
        change.option = (action == A::Grant && option_->isVisible() && option_->isChecked());
        batch.push_back(std::move(change));
    }
    confirmBatch(std::move(batch));
}

void ServerAccountsPane::confirmBatch(QVector<Change> changes) {
    if (changes.isEmpty())
        return;
    QString command;
    try {
        command = buildBatchAccountChangePreview(previewProfile_, changes);
    } catch (const std::exception &error) {
        setBannerText(status_, QString::fromUtf8(error.what()), AccountBannerTone::Error);
        return;
    }

    const Change &first = changes.first();
    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("serverAccountPreview"));
    const QString operationTitle = (spec_.isWeaviate && first.action == A::Password)
        ? quesail::trText(QStringLiteral("轮换 API 密钥"))
        : quesail::trText(actionTitle(first.action, first.principal.kind));
    dialog.setWindowTitle(changes.size() > 1
        ? quesail::trText(QStringLiteral("%1（共 %2 项）")).arg(operationTitle).arg(int(changes.size()))
        : operationTitle);
    dialog.resize(600, changes.size() > 1 ? 320 : 260);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(plainLabel(
        operationTitle + QStringLiteral("  ") + principalLabel(first.principal) +
        (previewProfile_.database.isEmpty() ? QString{} : QStringLiteral("  /  ") + previewProfile_.database),
        nullptr, &dialog));
    auto *preview = monoDisplay("serverAccountCommand", &dialog);
    preview->setPlainText(command);
    layout->addWidget(preview, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("确认%1")).arg(operationTitle));
    buttons->button(QDialogButtonBox::Ok)->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    auto principal = first.principal;
    if (first.action == A::Rename)
        principal.name = first.extra;
    if (spec_.lowercaseOnRename)
        principal.name = principal.name.toLower();
    const auto preferred = principalKey(principal);
    const auto completedAction = first.action;
    for (auto &c : changes)
        c.expectedDatabase = catalog_.database;

    dispatch([changes = std::move(changes), generic = genericJdbc_](auto &db, const auto &p, const auto &cancel) mutable {
        Result out;
        if (generic) {
            CatalogNode scope;
            scope.kind = QStringLiteral("schema");
            scope.database = changes.first().expectedDatabase;
            requireGenericJdbcPostgresScope(db, scope, cancel, true);
        }
        for (auto &change : changes) {
            try {
                applyServerAccountChange(db, p, change, cancel, &out.issuedCredential);
            } catch (const std::exception &) {
                if (generic && !change.password.isEmpty())
                    throw std::runtime_error("PostgreSQL 账号变更失败。请核对权限、密码策略和服务器状态。");
                throw;
            }
            change.password.clear();
            change.currentPassword.clear();
        }
        try {
            out.catalog = readServerAccounts(db, p, cancel, changes.first().realm);
        } catch (const std::exception &error) {
            out.notice = quesail::trText(QStringLiteral("变更已执行，无法重新读取账号目录。 %1"))
                .arg(QString::fromUtf8(error.what()).left(300));
        }
        return out;
    }, [this, preferred, principal, completedAction](const Result &out) {
        if (spec_.isIgnite2Known) {
            if (completedAction == A::Drop) ignite2Known_.removeAll(principal.name);
            else if (!ignite2Known_.contains(principal.name)) ignite2Known_ << principal.name;
        }
        detailsCache_.clear();
        if (out.catalog)
            installCatalog(*out.catalog, preferred);
        if (!out.issuedCredential.isEmpty()) {
            Dialog credDlg(this);
            credDlg.setWindowTitle(quesail::trText(QStringLiteral("Weaviate API 密钥")));
            credDlg.resize(520, 130);
            auto *form = new QFormLayout(&credDlg);
            auto *key = new TextInput(&credDlg);
            key->setReadOnly(true);
            key->setText(out.issuedCredential);
            form->addRow(quesail::trText(QStringLiteral("API 密钥")), key);
            form->addRow(plainLabel(quesail::trText(QStringLiteral("请复制并保存密钥，服务器只返回这一次。")), nullptr, &credDlg));
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &credDlg);
            connect(buttons, &QDialogButtonBox::rejected, &credDlg, &QDialog::reject);
            form->addRow(buttons);
            key->selectAll();
            credDlg.exec();
        }
    });
}

void ServerAccountsPane::openCloneDialog() {
    const auto *p = selected();
    if (!p)
        return;
    const QString key = principalKey(*p);
    const QStringList lines = detailsCache_.contains(key)
        ? detailsCache_.value(key).permissions
        : (permissions_ ? permissions_->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts) : QStringList{});
    openClonePermissionsDialog(this, previewProfile_, *p, catalog_.principals, lines);
}

void ServerAccountsPane::openDiffDialog() {
    const auto *p = selected();
    if (!p && catalog_.principals.isEmpty())
        return;
    QHash<QString, QStringList> cached;
    for (auto it = detailsCache_.cbegin(); it != detailsCache_.cend(); ++it)
        cached.insert(it.key(), it.value().permissions);
    const Principal cur = p ? *p : catalog_.principals.first();
    openAccountPermissionDiffDialog(
        this, cur, catalog_.principals, cached,
        [this](const Principal &target, std::function<void(const QStringList &)> cb) {
            const QString key = principalKey(target);
            dispatch([target, realm = realm_](auto &db, const auto &prof, const auto &cancel) {
                Result out;
                out.details = readServerAccountDetails(db, prof, target, cancel, realm);
                return out;
            }, [this, key, cb](const Result &out) {
                if (!out.details) return;
                detailsCache_.insert(key, *out.details);
                cb(out.details->permissions);
            }, true);
        });
}

void ServerAccountsPane::openPgRlsDialog() {
    QStringList initialSchemas;
    if (schema_) {
        for (int i = 0; i < schema_->count(); ++i)
            initialSchemas << schema_->itemText(i);
    }
    openPgRlsManagerDialog(
        this,
        previewProfile_.database,
        initialSchemas,
        [this](const QString &schemaName, std::function<void(const QStringList &)> cb) {
            dispatch([schemaName](auto &db, const auto &prof, const auto &cancel) {
                Result out;
                out.choices = serverAccountObjects(db, prof, AccountScope::Relation, schemaName, cancel);
                return out;
            }, [cb](const Result &out) { cb(out.choices); }, true);
        },
        [this](const QString &sql, std::function<void(const QueryResult &)> done) {
            dispatch([sql](auto &db, const auto &, const auto &cancel) {
                Result out;
                out.queryResult = db.execute(sql, {}, cancel);
                return out;
            }, [done](const Result &out) { done(out.queryResult); }, true);
        });
}
