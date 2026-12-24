#include "mysql_accounts_pane.hpp"
#include "account_paradigm_views.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "search_highlights.hpp"
#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTreeView>

namespace {
using namespace quesail;
using namespace quesail::ui;

QLabel *plain(const QString &text = {}) {
    auto *label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

QLabel *heading(const QString &text, int size = 13) {
    auto *label = plain(text);
    auto font = label->font();
    font.setPointSize(size);
    font.setWeight(QFont::DemiBold);
    label->setFont(font);
    return label;
}

QStandardItem *item(const QString &text) {
    auto *result = new QStandardItem(text);
    result->setEditable(false);
    return result;
}

void grid(QTreeView *view, QStandardItemModel *model) {
    view->setModel(model);
    view->setRootIsDecorated(false);
    view->setItemsExpandable(false);
    view->setUniformRowHeights(true);
    view->setAlternatingRowColors(true);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->header()->setStretchLastSection(false);
}

QString state(MySqlAccountState value, const QString &yes, const QString &no) {
    return value == MySqlAccountState::Yes
               ? yes
               : (value == MySqlAccountState::No ? no : "未知");
}

QString actionLabel(MySqlAccountAction action) {
    switch (action) {
    case MySqlAccountAction::Create:
        return "新建用户";
    case MySqlAccountAction::RenameHost:
        return "修改主机";
    case MySqlAccountAction::SetPassword:
        return "修改密码";
    case MySqlAccountAction::Lock:
        return "锁定";
    case MySqlAccountAction::Unlock:
        return "解锁";
    case MySqlAccountAction::Drop:
        return "删除用户";
    case MySqlAccountAction::Grant:
        return "授权";
    case MySqlAccountAction::Revoke:
        return "撤权";
    }
    return {};
}

QPlainTextEdit *sqlDisplay(const QString &name) {
    auto *view = new QPlainTextEdit;
    view->setObjectName(name);
    view->setProperty("mysqlSqlDisplay", true);
    view->setReadOnly(true);
    view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    view->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    return view;
}
} // namespace

MySqlAccountsPane::MySqlAccountsPane(const quesail::ConnectionProfile &profile,
                                     Authenticate authenticate)
    : driver_(profile.driver),
      writable_(!profile.readOnly && !profile.http.enabled),
      authenticate_(std::move(authenticate)), worker_(new QObject) {
    using namespace quesail;
    using namespace quesail::ui;
    profileId = profile.id;
    kind = WorkspaceTabKind::Definition;
    setObjectName("mysqlAccountsWorkspace");
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 9);
    root->setSpacing(8);
    auto *header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(8);
    auto *driverIcon = new QLabel(this);
    driverIcon->setObjectName(QStringLiteral("mysqlAccountDriverIcon"));
    driverIcon->setFixedSize(20, 20);
    driverIcon->setAlignment(Qt::AlignCenter);
    driverIcon->setPixmap(databaseIcon(driver_).pixmap(20, 20));
    header->addWidget(driverIcon, 0, Qt::AlignVCenter);
    header->addWidget(heading("用户与权限", 17), 0, Qt::AlignVCenter);
    auto *familyBadge = new QLabel(quesail::trText(QStringLiteral("关系型 RBAC")), this);
    familyBadge->setObjectName(QStringLiteral("mysqlAccountFamilyBadge"));
    familyBadge->setProperty("i18nSkip", true);
    familyBadge->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    applyRelativeFont(familyBadge, -1, true);
    header->addWidget(familyBadge, 0, Qt::AlignVCenter);
    readOnlyBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("只读连接")), QStringLiteral("warning"), this);
    readOnlyBadge_->setObjectName(QStringLiteral("mysqlAccountReadOnlyBadge"));
    readOnlyBadge_->setToolTip(quesail::trText(QStringLiteral("当前连接已设为只读（或使用 HTTP 隧道），仅支持查看账号与现有授权。")));
    header->addWidget(readOnlyBadge_, 0, Qt::AlignVCenter);
    readOnlyBadge_->setVisible(!writable_);
    auto *sep = plain(QStringLiteral("·"));
    sep->setObjectName(QStringLiteral("muted"));
    header->addWidget(sep, 0, Qt::AlignVCenter);
    auto *connection =
        plain(profile.name + "  /  " + databaseKindName(driver_));
    connection->setObjectName("mysqlAccountsConnection");
    header->addWidget(connection, 0, Qt::AlignVCenter);
    auto applyBadgeStyle = [familyBadge] {
        const auto &c = quesail::activeThemeSpec().colors;
        familyBadge->setStyleSheet(QStringLiteral(
            "QLabel { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:2px 8px; }")
            .arg(c.accentSoft, c.accentText, c.accentBorder));
    };
    bindThemeRefresh(this, applyBadgeStyle);
    applyBadgeStyle();
    header->addStretch();
    refresh_ = new Button("刷新", "mysqlAccountsRefresh", QuickActionIcon::Refresh);
    create_ = new Button("新建用户", "mysqlAccountCreate", QuickActionIcon::Add);
    create_->setProperty("primary", true);
    setButtonIcon(create_, QuickActionIcon::Add, Qt::white);
    header->addWidget(refresh_);
    header->addWidget(create_);
    root->addLayout(header);

    auto *workspace = new QSplitter(Qt::Horizontal);
    workspace->setChildrenCollapsible(false);
    root->addWidget(workspace, 1);
    auto *left = new QWidget;
    auto *list = new QVBoxLayout(left);
    list->setContentsMargins(0, 0, 6, 0);
    auto *filters = new QHBoxLayout;
    accountFilter_ = new TextInput;
    accountFilter_->setObjectName("mysqlAccountSearch");
    accountFilter_->setPlaceholderText("搜索用户或主机");
    accountFilter_->setClearButtonEnabled(true);
    accountFilter_->addAction(quickActionIcon(QuickActionIcon::Search, false), QLineEdit::LeadingPosition);
    stateFilter_ = new Select;
    stateFilter_->setObjectName("mysqlAccountStatusFilter");
    stateFilter_->addItems({"全部状态", "已解锁", "已锁定", "状态未知"});
    filters->addWidget(accountFilter_, 1);
    filters->addWidget(stateFilter_);
    list->addLayout(filters);
    accounts_ = new QStandardItemModel(this);
    accounts_->setHorizontalHeaderLabels({quesail::trText(QStringLiteral("账号")),
                                          quesail::trText(QStringLiteral("状态"))});
    accountsView_ = new QTreeView;
    accountsView_->setObjectName("mysqlAccountList");
    grid(accountsView_, accounts_);
    accountsView_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    accountsView_->header()->setSectionResizeMode(
        1, QHeaderView::ResizeToContents);
    bindViewSearchHighlight(accountsView_, accountFilter_);
    list->addWidget(accountsView_, 1);
    accountCount_ = plain("尚未读取账号");
    list->addWidget(accountCount_);
    workspace->addWidget(left);

    auto *right = new QWidget;
    auto *details = new QVBoxLayout(right);
    details->setContentsMargins(7, 0, 0, 0);
    auto *identity = new QFrame;
    identity->setObjectName("mysqlAccountIdentity");
    auto *identityLayout = new QVBoxLayout(identity);
    identityLayout->setContentsMargins(12, 8, 12, 7);
    accountHeading_ = heading("选择一个账号", 16);
    accountHeading_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    identityLayout->addWidget(accountHeading_);
    accountFacts_ = plain();
    accountFacts_->setWordWrap(true);
    accountFacts_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    identityLayout->addWidget(accountFacts_);
    auto *tools = new OverflowStrip;
    tools->setMinimumHeight(33);
    QList<QToolButton *> actions;
    auto add = [&](MySqlAccountAction action, const QString &name, QuickActionIcon icon) {
        auto *button = new Button(actionLabel(action), name, icon);
        tools->row()->addWidget(button);
        actions << button;
        connect(button, &QToolButton::clicked, this,
                [this, action] { editAccount(action); });
        return button;
    };
    rename_ = add(MySqlAccountAction::RenameHost, "mysqlAccountRename", QuickActionIcon::Edit);
    password_ = add(MySqlAccountAction::SetPassword, "mysqlAccountPassword", QuickActionIcon::Key);
    lock_ = add(MySqlAccountAction::Lock, "mysqlAccountLock", QuickActionIcon::Disable);
    unlock_ = add(MySqlAccountAction::Unlock, "mysqlAccountUnlock", QuickActionIcon::Check);
    drop_ = add(MySqlAccountAction::Drop, "mysqlAccountDrop", QuickActionIcon::Remove);
    tools->row()->addStretch();
    tools->complete(actions);
    identityLayout->addWidget(tools);
    details->addWidget(identity);

    auto *sections = new QSplitter(Qt::Vertical);
    sections->setChildrenCollapsible(false);
    details->addWidget(sections, 1);
    auto *existing = new QWidget;
    auto *existingLayout = new QVBoxLayout(existing);
    existingLayout->setContentsMargins(0, 4, 0, 5);
    auto *existingHeader = new QHBoxLayout;
    existingHeader->setContentsMargins(0, 0, 0, 0);
    existingHeader->setSpacing(6);
    existingHeader->addWidget(heading("现有授权"));
    existingHeader->addStretch(1);
    grants_ = sqlDisplay("mysqlAccountGrantStatements");
    grants_->setPlaceholderText("选中账号后读取 SHOW GRANTS");
    auto *grantSearch = new AccountPermissionSearchBar(grants_, QStringLiteral("mysqlAccountGrantSearch"), existing);
    auto *copyGrants = new Button(quesail::trText(QStringLiteral("复制")), "mysqlAccountCopyGrants", QuickActionIcon::Copy, existing);
    connect(copyGrants, &QToolButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(grants_->toPlainText());
    });
    existingHeader->addWidget(grantSearch);
    existingHeader->addWidget(copyGrants);
    existingLayout->addLayout(existingHeader);
    existingLayout->addWidget(grants_, 1);
    sections->addWidget(existing);

    auto *permission = new QWidget;
    auto *permissionLayout = new QVBoxLayout(permission);
    permissionLayout->setContentsMargins(0, 6, 0, 0);
    auto *permissionHeader = new QHBoxLayout;
    permissionHeader->addWidget(heading("权限变更"));
    target_ = plain();
    target_->setObjectName("mysqlPrivilegeTarget");
    permissionHeader->addWidget(target_, 1);
    bindThemeRefresh(this, [this] {
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        setStyleSheet(QStringLiteral(
                          "QLabel#mysqlAccountsConnection, QLabel#mysqlPrivilegeTarget { color:%1; }"
                          "QFrame#mysqlAccountIdentity { background:%2; border:1px solid %3; border-radius:6px; }"
                          "QPlainTextEdit[mysqlSqlDisplay=\"true\"] { background:%4; color:%5; "
                          "border:1px solid %3; padding:7px; }"
                          "QToolButton#mysqlAccountDrop:enabled { color:%6; }")
                          .arg(c.textSecondary, c.bgSubtle, c.border, c.bgCanvas, c.textPrimary, c.danger));
        for (int row = 0; row < accounts_->rowCount(); ++row) {
            if (auto *name = accounts_->item(row, 0); name && name->data(Qt::UserRole + 11).toBool())
                name->setForeground(QColor(c.accentText));
            if (auto *flag = accounts_->item(row, 1); flag && flag->data(Qt::UserRole + 10).toBool())
                flag->setForeground(QColor(c.danger));
        }
        accountsView_->setPalette(buildThemePalette(spec));
        if (accountsView_->viewport())
            accountsView_->viewport()->update();
    });
    permissionLayout->addLayout(permissionHeader);

    auto *scopeRow = new QHBoxLayout;
    scope_ = new Select;
    scope_->setObjectName("mysqlPrivilegeScope");
    scope_->addItem("数据库", int(MySqlPrivilegeScope::Database));
    scope_->addItem("单表 / 视图", int(MySqlPrivilegeScope::Table));
    if (driver_ != quesail::DatabaseKind::PolarDbX)
        scope_->addItem("全局 (*.*)", int(MySqlPrivilegeScope::Global));
    database_ = new Select;
    database_->setObjectName("mysqlPrivilegeDatabase");
    database_->setEditable(true);
    database_->setInsertPolicy(QComboBox::NoInsert);
    database_->lineEdit()->setPlaceholderText("搜索并选择数据库");
    database_->completer()->setFilterMode(Qt::MatchContains);
    database_->completer()->setCaseSensitivity(Qt::CaseInsensitive);
    table_ = new Select;
    table_->setObjectName("mysqlPrivilegeTable");
    table_->setEditable(true);
    table_->setInsertPolicy(QComboBox::NoInsert);
    table_->lineEdit()->setPlaceholderText("搜索并选择表");
    table_->completer()->setFilterMode(Qt::MatchContains);
    table_->completer()->setCaseSensitivity(Qt::CaseInsensitive);
    scopeRow->addWidget(scope_);
    scopeRow->addWidget(database_, 2);
    scopeRow->addWidget(table_, 2);
    permissionLayout->addLayout(scopeRow);
    privileges_ = new QStandardItemModel(this);
    privileges_->setHorizontalHeaderLabels({"权限"});
    privilegesView_ = new QTreeView;
    privilegesView_->setObjectName("mysqlPrivilegeChecklist");
    grid(privilegesView_, privileges_);
    privilegesView_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    privilegesView_->setMinimumHeight(95);
    permissionLayout->addWidget(privilegesView_, 1);
    auto *footer = new QHBoxLayout;
    compactToolbarRow(footer, 0, 0, 0);
    grantOption_ = new CheckBox("允许继续授权（WITH GRANT OPTION）");
    grantOption_->setObjectName("mysqlPrivilegeGrantOption");
    grantOption_->setToolTip("仅在授权时生效。");
    footer->addWidget(grantOption_);
    footer->addStretch();
    revoke_ = new Button("撤权", "mysqlPrivilegeRevoke", QuickActionIcon::Remove);
    grant_ = new Button("授权", "mysqlPrivilegeGrant", QuickActionIcon::Protection);
    grant_->setProperty("primary", true);
    setButtonIcon(grant_, QuickActionIcon::Protection, Qt::white);
    footer->addWidget(revoke_);
    footer->addWidget(grant_);
    permissionLayout->addLayout(footer);
    sections->addWidget(permission);
    sections->setStretchFactor(0, 3);
    sections->setStretchFactor(1, 2);
    sections->setSizes({330, 280});
    workspace->addWidget(right);
    workspace->setStretchFactor(0, 0);
    workspace->setStretchFactor(1, 1);
    workspace->setSizes({300, 850});

    statusRow_ = createAccountBannerRow(status_, "mysqlAccountsStatus", "mysqlAccountsCopyStatus", this);
    setAccountBannerText(status_, quesail::trText(QStringLiteral("点击刷新读取服务器账号和数据库。")));
    root->addWidget(statusRow_);
    connect(refresh_, &QToolButton::clicked, this, &MySqlAccountsPane::refresh);
    connect(create_, &QToolButton::clicked, this,
            [this] { editAccount(MySqlAccountAction::Create); });
    connect(accountsView_->selectionModel(),
            &QItemSelectionModel::currentChanged, this,
            [this] { selectAccount(); });
    connect(accountFilter_, &QLineEdit::textChanged, this,
            [this] { rebuildAccounts(displayed_); });
    connect(stateFilter_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] { rebuildAccounts(displayed_); });
    connect(scope_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &MySqlAccountsPane::setupScope);
    connect(database_, &QComboBox::currentTextChanged, this, [this] {
        table_->clear();
        clearPrivilegeSelection();
        renderActions();
    });
    connect(database_, qOverload<int>(&QComboBox::activated), this,
            &MySqlAccountsPane::loadTables);
    connect(database_->lineEdit(), &QLineEdit::editingFinished, this, [this] {
        if (table_->count() == 0)
            loadTables();
    });
    connect(table_, &QComboBox::currentTextChanged, this,
            &MySqlAccountsPane::renderActions);
    connect(privileges_, &QStandardItemModel::itemChanged, this,
            &MySqlAccountsPane::renderActions);
    connect(grant_, &QToolButton::clicked, this,
            [this] { editPrivileges(MySqlAccountAction::Grant); });
    connect(revoke_, &QToolButton::clicked, this,
            [this] { editPrivileges(MySqlAccountAction::Revoke); });

    worker_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    thread_.start();
    setupScope();
}

MySqlAccountsPane::~MySqlAccountsPane() {
    if (cancel_)
        cancel_->store(true);
    thread_.quit();
    thread_.wait();
}

QJsonObject MySqlAccountsPane::sessionState() const {
    return {{"kind", "mysqlAccounts"},
            {"profileId", profileId},
            {"filter", accountFilter_->text()},
            {"statusFilter", stateFilter_->currentIndex()}};
}

void MySqlAccountsPane::restoreState(const QJsonObject &state) {
    accountFilter_->setText(state["filter"].toString());
    stateFilter_->setCurrentIndex(qBound(0, state["statusFilter"].toInt(), 3));
}

void MySqlAccountsPane::schedule(Task task) {
    if (busy_)
        return;
    auto profile = authenticate_();
    if (!profile) {
        setAccountBannerText(status_, quesail::trText(QStringLiteral("连接未授权。")), AccountBannerTone::Warning);
        return;
    }
    writable_ = !profile->readOnly && !profile->http.enabled;
    profile->database.clear();
    profile->advanced.initialSql.clear();
    profile->advanced.connectTimeout =
        qBound(1, profile->advanced.connectTimeout, 10);
    profile->advanced.readTimeout = qBound(
        1, profile->advanced.readTimeout ? profile->advanced.readTimeout : 15,
        20);
    cancel_ = quesail::cancellation();
    busy_ = true;
    setAccountBannerText(status_, quesail::trText(QStringLiteral("正在与服务器通信…")));
    renderActions();
    QPointer<MySqlAccountsPane> guard(this);
    QMetaObject::invokeMethod(
        worker_,
        [guard, profile = std::move(*profile), cancel = cancel_,
         task = std::move(task)]() mutable {
            Completion done;
            QString error;
            try {
                auto db = quesail::connectDatabase(profile);
                done = task(*db, profile, cancel);
            } catch (const std::exception &e) {
                error = QString::fromUtf8(e.what()).left(4096);
            } catch (...) {
                error = quesail::trText(QStringLiteral("操作失败，发生未知错误。"));
            }
            if (!guard)
                return;
            QMetaObject::invokeMethod(
                guard,
                [guard, error, done = std::move(done)] {
                    if (!guard)
                        return;
                    guard->busy_ = false;
                    if (!error.isEmpty())
                        setAccountBannerText(guard->status_, error, AccountBannerTone::Error);
                    else if (done)
                        done();
                    guard->renderActions();
                },
                Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

void MySqlAccountsPane::refresh() {
    const auto key = displayed_;
    schedule([this, key](auto &db, const auto &profile, const auto &cancel) {
        auto result =
            quesail::readMySqlAccountCatalog(db, profile.driver, cancel);
        return [this, key, result = std::move(result)] {
            installCatalog(result, key);
        };
    });
}

void MySqlAccountsPane::installCatalog(MySqlAccountCatalog catalog,
                                       const MySqlAccountKey &preferred) {
    catalog_ = std::move(catalog);
    loaded_ = true;
    const auto database = database_->currentText();
    {
        QSignalBlocker guard(database_);
        database_->clear();
        database_->addItems(catalog_.databases);
        database_->setCurrentIndex(catalog_.databases.indexOf(database));
    }
    table_->clear();
    rebuildAccounts(preferred, true);
    selectAccount(true);
    if (currentTarget().scope == MySqlPrivilegeScope::Table &&
        table_->count() == 0 && !busy_)
        loadTables();
}

const MySqlAccount *MySqlAccountsPane::selected() const {
    const auto index = accountsView_->currentIndex();
    if (!index.isValid())
        return nullptr;
    const auto stored = accounts_->index(index.row(), 0).data(Qt::UserRole);
    const int row = stored.isValid() ? stored.toInt() : -1;
    return row >= 0 && row < catalog_.accounts.size() ? &catalog_.accounts[row]
                                                      : nullptr;
}

void MySqlAccountsPane::rebuildAccounts(const MySqlAccountKey &preferred,
                                        bool chooseFirst) {
    {
        QSignalBlocker guard(accountsView_->selectionModel());
        accounts_->removeRows(0, accounts_->rowCount());
        const auto filter = accountFilter_->text().trimmed();
        const int state = stateFilter_->currentIndex();
        QModelIndex preferredIndex;
        for (int i = 0; i < catalog_.accounts.size(); ++i) {
            const auto &account = catalog_.accounts.at(i);
            const auto identity = mySqlAccountLabel(account.key);
            if (!identity.contains(filter, Qt::CaseInsensitive) ||
                (state == 1 && account.locked != MySqlAccountState::No) ||
                (state == 2 && account.locked != MySqlAccountState::Yes) ||
                (state == 3 && account.locked != MySqlAccountState::Unknown))
                continue;
            const auto displayIdentity = account.current
                ? identity + QStringLiteral(" (") + quesail::trText(QStringLiteral("当前")) + QStringLiteral(")")
                : identity;
            auto *name = item(displayIdentity);
            name->setIcon(quickActionIcon(account.locked == MySqlAccountState::Yes
                ? QuickActionIcon::Disable : QuickActionIcon::Users, false));
            name->setData(i, Qt::UserRole);
            if (account.current) {
                auto f = name->font();
                f.setWeight(QFont::DemiBold);
                name->setFont(f);
                name->setData(true, Qt::UserRole + 11);
                name->setForeground(QColor(quesail::activeThemeSpec().colors.accentText));
                name->setToolTip(account.plugin.isEmpty()
                    ? quesail::trText(QStringLiteral("当前连接使用的账号"))
                    : account.plugin + QStringLiteral(" · ") + quesail::trText(QStringLiteral("当前连接使用的账号")));
            } else {
                name->setToolTip(account.plugin);
            }
            auto *flag = item(::state(account.locked, quesail::trText(QStringLiteral("已锁定")),
                                        quesail::trText(QStringLiteral("已解锁"))));
            if (account.locked == MySqlAccountState::Yes) {
                flag->setData(true, Qt::UserRole + 10);
                flag->setForeground(QColor(quesail::activeThemeSpec().colors.danger));
            }
            accounts_->appendRow({name, flag});
            if (account.key == preferred)
                preferredIndex = name->index();
        }
        if (!preferredIndex.isValid() && chooseFirst)
            preferredIndex = accounts_->index(0, 0);
        accountsView_->setCurrentIndex(preferredIndex);
    }
    accountCount_->setText(loaded_ ? quesail::trText(QString("显示 %1 / %2 个账号"))
                                         .arg(accounts_->rowCount())
                                         .arg(catalog_.accounts.size())
                                   : "尚未读取账号");
    if (!chooseFirst)
        selectAccount();
}

void MySqlAccountsPane::selectAccount(bool fetch) {
    const auto *account = selected();
    if (!account) {
        displayed_ = {};
        grants_->clear();
        accountHeading_->setText("选择一个账号");
        accountFacts_->clear();
        if (loaded_)
            setAccountBannerText(status_, catalog_.notice.isEmpty()
                                              ? quesail::trText(QStringLiteral("请选择要查看的账号。"))
                                              : catalog_.notice,
                                 inferAccountNoticeTone(catalog_.notice));
        renderActions();
        return;
    }
    const auto key = account->key;
    const bool changed = !(key == displayed_);
    displayed_ = key;
    if (changed)
        clearPrivilegeSelection();
    accountHeading_->setText(mySqlAccountLabel(key));
    accountFacts_->setText(
        quesail::trText(QStringLiteral("认证  %1      锁定  %2      密码过期标记  %3      密码更新  %4"))
            .arg(account->plugin.isEmpty() ? quesail::trText(QStringLiteral("未知")) : account->plugin,
                 quesail::trText(state(account->locked, "已锁定", "已解锁")),
                 quesail::trText(state(account->passwordExpired, "已标记过期", "未标记过期")),
                 account->passwordChanged.isEmpty() ? quesail::trText(QStringLiteral("未知"))
                                                  : account->passwordChanged));
    if (changed || fetch) {
        grants_->clear();
        schedule([this, key](auto &db, const auto &, const auto &cancel) {
            auto grants = quesail::readMySqlAccountGrants(db, key, cancel);
            return [this, key, grants = std::move(grants)] {
                if (key == displayed_) {
                    grants_->setPlainText(grants.join("\n"));
                    if (catalog_.notice.isEmpty())
                        setAccountBannerText(status_, quesail::trText(QString("已读取 %1 条授权记录。")).arg(grants.size()));
                    else
                        setAccountBannerText(status_, catalog_.notice, inferAccountNoticeTone(catalog_.notice));
                }
                if (currentTarget().scope == MySqlPrivilegeScope::Table &&
                    table_->count() == 0)
                    loadTables();
            };
        });
    }
    renderActions();
}

MySqlPrivilegeTarget MySqlAccountsPane::currentTarget() const {
    return {static_cast<MySqlPrivilegeScope>(scope_->currentData().toInt()),
            database_->currentText(), table_->currentText()};
}

QStringList MySqlAccountsPane::checkedPrivileges() const {
    QStringList result;
    for (int i = 0; i < privileges_->rowCount(); ++i)
        if (privileges_->item(i)->checkState() == Qt::Checked)
            result << privileges_->item(i)->text();
    return result;
}

void MySqlAccountsPane::clearPrivilegeSelection() {
    const QSignalBlocker blocked(privileges_);
    for (int i = 0; i < privileges_->rowCount(); ++i)
        privileges_->item(i)->setCheckState(Qt::Unchecked);
    grantOption_->setChecked(false);
}

void MySqlAccountsPane::setupScope() {
    const auto scope = currentTarget().scope;
    privileges_->removeRows(0, privileges_->rowCount());
    for (const auto &name : mySqlScopePrivileges(scope,driver_)) {
        auto *privilege = item(name);
        privilege->setCheckable(true);
        privileges_->appendRow(privilege);
    }
    database_->setVisible(scope != MySqlPrivilegeScope::Global);
    table_->setVisible(scope == MySqlPrivilegeScope::Table);
    renderActions();
    if (scope == MySqlPrivilegeScope::Table && table_->count() == 0)
        loadTables();
}

void MySqlAccountsPane::loadTables() {
    auto chosen = currentTarget();
    if (busy_ || chosen.scope != MySqlPrivilegeScope::Table ||
        !catalog_.databases.contains(chosen.database) || table_->count() > 0)
        return;
    schedule([this, database = chosen.database](auto &db, const auto &,
                                                const auto &cancel) {
        auto tables = readMySqlPrivilegeTables(db, database, cancel);
        return [this, database, tables = std::move(tables)] {
            if (database_->currentText() == database) {
                table_->clear();
                table_->addItems(tables);
                table_->setCurrentIndex(-1);
                setAccountBannerText(status_, tables.isEmpty()
                                                  ? quesail::trText(QStringLiteral("该数据库没有可见的表或视图。"))
                                                  : quesail::trText(QStringLiteral("请选择表或视图。")));
            }
        };
    });
}

void MySqlAccountsPane::renderActions() {
    const auto *account = selected();
    const bool canWrite = !busy_ && writable_;
    const auto chosen = currentTarget();
    const bool global = chosen.scope == MySqlPrivilegeScope::Global;
    const bool table = chosen.scope == MySqlPrivilegeScope::Table;
    const bool validTarget =
        global ||
        (catalog_.databases.contains(chosen.database) &&
         (!table ||
          (table_->findText(chosen.table, Qt::MatchFixedString |
                                              Qt::MatchCaseSensitive) >= 0)));
    const bool canEdit =
        canWrite && account && validTarget && !checkedPrivileges().isEmpty();
    const auto scopeText =
        global ? QString("*.*")
               : (!chosen.database.isEmpty()
                      ? chosen.database + "." + (table ? chosen.table : "*")
                      : QString{});
    target_->setText(scopeText);
    refresh_->setEnabled(!busy_);
    create_->setEnabled(canWrite);
    accountsView_->setEnabled(!busy_);
    accountFilter_->setEnabled(!busy_);
    stateFilter_->setEnabled(!busy_);
    rename_->setEnabled(canWrite && account && driver_ != quesail::DatabaseKind::PolarDbX);
    password_->setEnabled(canWrite && account);
    drop_->setEnabled(canWrite && account);
    lock_->setEnabled(canWrite && account && catalog_.accountLocking &&
                      account->locked != MySqlAccountState::Yes);
    unlock_->setEnabled(canWrite && account && catalog_.accountLocking &&
                        account->locked != MySqlAccountState::No);
    for (auto *control : {scope_, database_, table_})
        control->setEnabled(canWrite && account);
    privilegesView_->setEnabled(canWrite && account);
    grantOption_->setEnabled(canWrite && account);
    grant_->setEnabled(canEdit);
    revoke_->setEnabled(canEdit);
    if (readOnlyBadge_)
        readOnlyBadge_->setVisible(!writable_);
    if (!writable_ && loaded_ && !busy_ && status_->text().trimmed().isEmpty())
        setAccountBannerText(status_, quesail::trText(QStringLiteral("当前连接为只读，或使用 HTTP 隧道。")),
                             AccountBannerTone::Warning);
}

void MySqlAccountsPane::editAccount(MySqlAccountAction action) {
    if (busy_ || !writable_)
        return;
    MySqlAccountChange change;
    change.action = action;
    if (const auto *account = selected())
        change.key = account->key;
    else if (action != MySqlAccountAction::Create)
        return;

    if (action == MySqlAccountAction::Create ||
        action == MySqlAccountAction::RenameHost ||
        action == MySqlAccountAction::SetPassword) {
        Dialog dialog(this);
        dialog.setWindowTitle(actionLabel(action));
        auto *form = new QFormLayout(&dialog);
        TextInput *username = nullptr, *host = nullptr, *secret = nullptr,
                  *repeat = nullptr, *defaultTablespace = nullptr;
        if (action == MySqlAccountAction::Create) {
            username = new TextInput;
            username->setMaxLength(128);
            form->addRow("用户名", username);
        } else {
            form->addRow("账号", plain(mySqlAccountLabel(change.key)));
        }
        if (action != MySqlAccountAction::SetPassword) {
            host = new TextInput;
            host->setMaxLength(255);
            host->setText(action == MySqlAccountAction::Create
                              ? "localhost"
                              : change.key.host);
            form->addRow("主机", host);
        }
        if (action != MySqlAccountAction::RenameHost) {
            secret = new TextInput;
            repeat = new TextInput;
            for (auto *input : {secret, repeat}) {
                input->setEchoMode(QLineEdit::Password);
                input->setMaxLength(1024);
            }
            form->addRow("密码", secret);
            form->addRow("确认密码", repeat);
        }
        if (action == MySqlAccountAction::Create && catalog_.defaultTablespace) {
            defaultTablespace = new TextInput;
            defaultTablespace->setMaxLength(64);
            defaultTablespace->setPlaceholderText("留空以继承租户默认值");
            form->addRow("默认表空间", defaultTablespace);
        }
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok |
                                             QDialogButtonBox::Cancel);
        auto *next = buttons->button(QDialogButtonBox::Ok);
        next->setText("预览变更");
        auto validate = [=] {
            next->setEnabled(
                (!username || !username->text().trimmed().isEmpty()) &&
                (!host || (!host->text().trimmed().isEmpty() &&
                           (action != MySqlAccountAction::RenameHost ||
                            host->text().trimmed() != change.key.host))) &&
                (!secret || (!secret->text().isEmpty() &&
                             secret->text() == repeat->text())));
        };
        for (auto *input : {username, host, secret, repeat})
            if (input)
                connect(input, &QLineEdit::textChanged, &dialog, validate);
        validate();
        connect(buttons, &QDialogButtonBox::accepted, &dialog,
                &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog,
                &QDialog::reject);
        form->addRow(buttons);
        if (dialog.exec() != QDialog::Accepted)
            return;
        if (username)
            change.key = {username->text().trimmed(), host->text().trimmed()};
        if (action == MySqlAccountAction::RenameHost)
            change.newHost = host->text().trimmed();
        if (secret)
            change.password = secret->text();
        if (defaultTablespace)
            change.defaultTablespace = defaultTablespace->text().trimmed();
    }
    confirmChange(std::move(change));
}

void MySqlAccountsPane::editPrivileges(MySqlAccountAction action) {
    if (busy_ || !writable_ || !selected())
        return;
    MySqlAccountChange change;
    change.action = action;
    change.key = selected()->key;
    change.privilegesOn = currentTarget();
    change.privileges = checkedPrivileges();
    change.grantOption =
        action == MySqlAccountAction::Grant && grantOption_->isChecked();
    confirmChange(std::move(change));
}

void MySqlAccountsPane::confirmChange(MySqlAccountChange change) {
    QString sql;
    try {
        sql = quesail::previewMySqlAccountChange(driver_, change,
                                                 catalog_.partialRevokes);
    } catch (const std::exception &e) {
        setAccountBannerText(status_, QString::fromUtf8(e.what()), AccountBannerTone::Error);
        return;
    }
    Dialog dialog(this);
    dialog.setObjectName("mysqlAccountChangePreview");
    dialog.setWindowTitle(actionLabel(change.action));
    dialog.resize(560, 240);
    auto *box = new QVBoxLayout(&dialog);
    box->addWidget(plain(actionLabel(change.action) + "  " +
                         mySqlAccountLabel(change.key)));
    auto *preview = sqlDisplay("mysqlAccountChangeSql");
    preview->setPlainText(sql + ";");
    box->addWidget(preview, 1);
    if (change.action == MySqlAccountAction::Grant)
        box->addWidget(plain("授权会追加所选权限。"));
    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)
        ->setText(quesail::trText(QStringLiteral("确认%1")).arg(actionLabel(change.action)));
    buttons->button(QDialogButtonBox::Ok)->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    box->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    schedule([this, change = std::move(change)](auto &db, const auto &profile,
                                                const auto &cancel) mutable {
        applyMySqlAccountChange(db, profile, change, cancel);
        change.password.clear();
        auto key = change.key;
        if (change.action == MySqlAccountAction::RenameHost)
            key.host = change.newHost;
        const auto action = change.action;
        try {
            auto newCatalog =
                readMySqlAccountCatalog(db, profile.driver, cancel);
            return Completion(
                [this, key, action, newCatalog = std::move(newCatalog)] {
                    if (action == MySqlAccountAction::Create ||
                        action == MySqlAccountAction::RenameHost) {
                        QSignalBlocker text(accountFilter_);
                        QSignalBlocker state(stateFilter_);
                        accountFilter_->clear();
                        stateFilter_->setCurrentIndex(0);
                    }
                    for (int i = 0; i < privileges_->rowCount(); ++i)
                        privileges_->item(i)->setCheckState(Qt::Unchecked);
                    grantOption_->setChecked(false);
                    installCatalog(newCatalog, key);
                });
        } catch (...) {
            return Completion([this] {
                setAccountBannerText(status_, quesail::trText(QStringLiteral("变更已执行，未能重新读取账号目录。请刷新。")),
                                     AccountBannerTone::Warning);
            });
        }
    });
}
