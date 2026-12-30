// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dameng_tools_dialog.hpp"
#include "dameng_tools_ops_page.hpp"
#include "dba_cluster_attach.hpp"

#include "select.hpp"
#include "theme_style.hpp"

#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QClipboard>
#include <QDateTime>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidgetItem>
#include <QMetaObject>
#include <QPointer>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <exception>

namespace quesail::ui {
namespace {

QWidget *wrapInScrollArea(QWidget *content, QWidget *parent) {
    auto *scroll = new QScrollArea(parent);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QLabel *createSectionTitle(const QString &text, QWidget *parent) {
    auto *label = new QLabel(quesail::trText(text), parent);
    applyRelativeFont(label, 1, true);
    return label;
}

QTableWidgetItem *makeTextCell(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setToolTip(text);
    return item;
}

QString formatConnectionSubtitle(const ConnectionProfile &profile) {
    QString hostPart = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    QString endpoint = profile.port > 0 ? QStringLiteral("%1:%2").arg(hostPart).arg(profile.port) : hostPart;
    QStringList parts;
    if (!profile.name.trimmed().isEmpty())
        parts.append(profile.name.trimmed());
    parts.append(endpoint);
    if (!profile.database.trimmed().isEmpty())
        parts.append(profile.database.trimmed());
    if (!profile.user.trimmed().isEmpty())
        parts.append(profile.user.trimmed());
    return parts.join(QStringLiteral("  ·  "));
}

QString formatQueryResultSummary(const QueryResult &result) {
    QStringList lines;
    if (!result.columns.isEmpty()) {
        lines.append(result.columns.join(QStringLiteral(" | ")));
        const int maxPreview = qMin(20, int(result.rows.size()));
        for (int r = 0; r < maxPreview; ++r) {
            const auto &row = result.rows.at(r);
            QStringList cells;
            cells.reserve(int(row.size()));
            for (int c = 0; c < int(row.size()); ++c) {
                cells.append(row.at(c).toString());
            }
            lines.append(cells.join(QStringLiteral(" | ")));
        }
        if (int(result.rows.size()) > maxPreview) {
            lines.append(quesail::trText(QStringLiteral("其余 %1 行已省略")).arg(int(result.rows.size()) - maxPreview));
        }
    } else {
        lines.append(quesail::trText(QStringLiteral("执行完成，影响行数：%1")).arg(result.affectedRows));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

DamengToolsDialog::DamengToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(quesail::trText(QStringLiteral("达梦 DM8 DBA 管理工具")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);

    QPointer<DamengToolsDialog> self(this);
    bindThemeRefresh(this, [self]() {
        if (!self.isNull())
            self->refreshThemeStyles();
    });

    setStatus(quesail::trText(QStringLiteral("就绪")), QStringLiteral("default"));
}

DamengToolsDialog::~DamengToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

QFrame *DamengToolsDialog::createCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

void DamengToolsDialog::refreshThemeStyles() {
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (QFrame *card = cards_.at(i)) {
            styleCardPanel(card);
            if (QStyle *st = card->style()) {
                st->unpolish(card);
                st->polish(card);
            }
            card->update();
        }
    }
    applyTheme(this);
    if (opsPage_) opsPage_->refreshThemeStyles();
}

void DamengToolsDialog::configureTable(QTableWidget *table,
                                       const QStringList &headers,
                                       const QVector<int> &widths) {
    table->setColumnCount(int(headers.size()));
    table->setHorizontalHeaderLabels(headers);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(30);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setMinimumHeight(140);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i) {
        table->setColumnWidth(i, widths.at(i));
    }
}

void DamengToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    root->addWidget(buildHeaderBanner(this));

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    // Top pane: 188px CategoryList sidebar + QStackedWidget
    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(10);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setObjectName(QStringLiteral("damengToolsSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItem(new QListWidgetItem(quesail::trText(QStringLiteral("三权分立与安全")), sidebar_));
    sidebar_->addItem(new QListWidgetItem(quesail::trText(QStringLiteral("DM8 专属对象")), sidebar_));
    sidebar_->addItem(new QListWidgetItem(quesail::trText(QStringLiteral("联机热备与导出")), sidebar_));
    sidebar_->addItem(new QListWidgetItem(quesail::trText(QStringLiteral("集群与锁诊断")), sidebar_));
    sidebar_->addItem(new QListWidgetItem(quesail::trText(QStringLiteral("作业、表空间与归档")), sidebar_));

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("damengToolsPages"));
    pages_->addWidget(buildSecurityPage(pages_));
    pages_->addWidget(buildEnterpriseObjectsPage(pages_));
    pages_->addWidget(buildBackupPage(pages_));
    pages_->addWidget(buildClusterDiagnosticsPage(pages_));
    opsPage_ = new DamengOpsPage(profile_, [this](const QString &msg) { appendLog(msg); }, pages_);
    pages_->addWidget(opsPage_);
    attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendLog(msg); });

    topLayout->addWidget(sidebar_);
    topLayout->addWidget(pages_, 1);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsolePane(splitter));
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{500, 140});

    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar(this));

    QObject::connect(sidebar_, &CategoryList::currentRowChanged, pages_, [this](int row) {
        if (row >= 0 && row < pages_->count())
            pages_->setCurrentIndex(row);
    });
    sidebar_->setCurrentRow(0);
}

QWidget *DamengToolsDialog::buildHeaderBanner(QWidget *parent) {
    QFrame *banner = createCard(parent);
    auto *layout = new QHBoxLayout(banner);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);

    auto *iconLabel = new QLabel(banner);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setScaledContents(true);
    iconLabel->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    layout->addWidget(iconLabel);

    auto *titleBox = new QVBoxLayout();
    titleBox->setContentsMargins(0, 0, 0, 0);
    titleBox->setSpacing(2);

    auto *titleLabel = new QLabel(quesail::trText(QStringLiteral("达梦 DM8 DBA 管理工具")), banner);
    applyRelativeFont(titleLabel, 3, true);
    titleBox->addWidget(titleLabel);

    auto *subtitleLabel = new QLabel(formatConnectionSubtitle(profile_), banner);
    subtitleLabel->setProperty("i18nSkip", true);
    subtitleLabel->setProperty("muted", true);
    titleBox->addWidget(subtitleLabel);

    layout->addLayout(titleBox, 1);

    const DamengSecurityRole initialRole = classifyDamengSecurityRole(profile_.user, {});
    roleBadge_ = makeBadgeLabel(damengSecurityRoleLabel(initialRole), QStringLiteral("default"), banner);
    roleBadge_->setObjectName(QStringLiteral("damengRoleBadge"));
    roleBadge_->setProperty("i18nSkip", true);
    layout->addWidget(roleBadge_);

    archiveBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("归档状态：待检测")), QStringLiteral("default"), banner);
    archiveBadge_->setObjectName(QStringLiteral("damengArchiveBadge"));
    archiveBadge_->setProperty("i18nSkip", true);
    layout->addWidget(archiveBadge_);

    refreshStatusBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新状态")), banner);
    QObject::connect(refreshStatusBtn_, &QPushButton::clicked, this, [this]() { runAsyncStatusRefresh(); });
    layout->addWidget(refreshStatusBtn_);

    return banner;
}

QWidget *DamengToolsDialog::buildSecurityPage(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(2, 0, 6, 4);
    layout->setSpacing(12);

    // Role separation overview card
    QFrame *roleCard = createCard(page);
    auto *roleLayout = new QVBoxLayout(roleCard);
    roleLayout->setContentsMargins(16, 16, 16, 16);
    roleLayout->setSpacing(10);
    roleLayout->addWidget(createSectionTitle(QStringLiteral("三权分立角色说明"), roleCard));

    auto *roleDesc = new QLabel(
        quesail::trText(QStringLiteral("达梦 DM8 通过系统管理员、安全管理员与审计管理员实现职责分离，建议按最小权限原则分配管理操作。")),
        roleCard);
    roleDesc->setWordWrap(true);
    roleDesc->setProperty("muted", true);
    roleLayout->addWidget(roleDesc);

    auto *badgeRow = new QHBoxLayout();
    badgeRow->setSpacing(8);
    sysDbaCapBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("SYSDBA：对象与备份运维")), QStringLiteral("test"), roleCard);
    sysSsoCapBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("SYSSSO：用户口令与安全策略")), QStringLiteral("staging"), roleCard);
    sysAuditorCapBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("SYSAUDITOR：审计规则与日志")), QStringLiteral("dev"), roleCard);
    badgeRow->addWidget(sysDbaCapBadge_);
    badgeRow->addWidget(sysSsoCapBadge_);
    badgeRow->addWidget(sysAuditorCapBadge_);
    badgeRow->addStretch(1);
    roleLayout->addLayout(badgeRow);
    layout->addWidget(roleCard);

    // Users & security policy table card
    QFrame *usersCard = createCard(page);
    auto *usersLayout = new QVBoxLayout(usersCard);
    usersLayout->setContentsMargins(16, 16, 16, 16);
    usersLayout->setSpacing(10);

    auto *usersHeader = new QHBoxLayout();
    usersHeader->addWidget(createSectionTitle(QStringLiteral("用户与安全策略列表"), usersCard));
    usersHeader->addStretch(1);
    auto *refreshUsersBtn = new PushButton(quesail::trText(QStringLiteral("刷新用户策略")), usersCard);
    QObject::connect(refreshUsersBtn, &QPushButton::clicked, this, [this]() { runAsyncUsersRefresh(); });
    usersHeader->addWidget(refreshUsersBtn);
    usersLayout->addLayout(usersHeader);

    usersTable_ = new QTableWidget(usersCard);
    configureTable(
        usersTable_,
        QStringList{
            quesail::trText(QStringLiteral("用户名")),
            quesail::trText(QStringLiteral("账户状态")),
            quesail::trText(QStringLiteral("默认表空间")),
            quesail::trText(QStringLiteral("安全策略")),
            quesail::trText(QStringLiteral("已授权角色")),
            quesail::trText(QStringLiteral("失败阈值")),
            quesail::trText(QStringLiteral("口令有效期(天)"))
        },
        QVector<int>{130, 100, 120, 120, 180, 80, 110});
    usersLayout->addWidget(usersTable_);
    layout->addWidget(usersCard);

    // Profile policy form card
    QFrame *policyCard = createCard(page);
    auto *policyLayout = new QVBoxLayout(policyCard);
    policyLayout->setContentsMargins(16, 16, 16, 16);
    policyLayout->setSpacing(12);
    policyLayout->addWidget(createSectionTitle(QStringLiteral("安全策略配置（PROFILE / USER LIMIT）"), policyCard));

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(8);

    policyTargetEdit_ = new TextInput(policyCard);
    policyTargetEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如：SEC_POLICY_01 或目标用户名")));
    form->addRow(quesail::trText(QStringLiteral("策略 / 用户名称")), policyTargetEdit_);

    auto *limitsRow1 = new QHBoxLayout();
    limitsRow1->setSpacing(12);
    failedAttemptsSpin_ = new NumberInput(policyCard);
    failedAttemptsSpin_->setRange(0, 1000);
    failedAttemptsSpin_->setValue(5);
    passwordLifeSpin_ = new NumberInput(policyCard);
    passwordLifeSpin_->setRange(0, 3650);
    passwordLifeSpin_->setValue(90);
    limitsRow1->addWidget(failedAttemptsSpin_);
    limitsRow1->addWidget(new QLabel(quesail::trText(QStringLiteral("口令有效期(天)")), policyCard));
    limitsRow1->addWidget(passwordLifeSpin_);
    limitsRow1->addStretch(1);
    form->addRow(quesail::trText(QStringLiteral("失败锁定阈值")), limitsRow1);

    auto *limitsRow2 = new QHBoxLayout();
    limitsRow2->setSpacing(12);
    passwordReuseSpin_ = new NumberInput(policyCard);
    passwordReuseSpin_->setRange(0, 3650);
    passwordReuseSpin_->setValue(30);
    passwordLockSpin_ = new NumberInput(policyCard);
    passwordLockSpin_->setRange(0, 3650);
    passwordLockSpin_->setValue(1);
    sessionPerUserSpin_ = new NumberInput(policyCard);
    sessionPerUserSpin_->setRange(0, 100000);
    sessionPerUserSpin_->setValue(0);
    limitsRow2->addWidget(passwordReuseSpin_);
    limitsRow2->addWidget(new QLabel(quesail::trText(QStringLiteral("锁定时间(分)")), policyCard));
    limitsRow2->addWidget(passwordLockSpin_);
    limitsRow2->addWidget(new QLabel(quesail::trText(QStringLiteral("最大会话数")), policyCard));
    limitsRow2->addWidget(sessionPerUserSpin_);
    limitsRow2->addStretch(1);
    form->addRow(quesail::trText(QStringLiteral("复用间隔(天)")), limitsRow2);

    policyLayout->addLayout(form);

    auto *policyHint = new QLabel(
        quesail::trText(QStringLiteral("数值为 0 表示 UNLIMITED。建议先预览 SQL 并确认当前会话具备 SYSSSO 权限后再执行。")),
        policyCard);
    policyHint->setProperty("muted", true);
    policyLayout->addWidget(policyHint);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *previewProfileBtn = new PushButton(quesail::trText(QStringLiteral("预览创建策略")), policyCard);
    auto *previewAlterBtn = new PushButton(quesail::trText(QStringLiteral("预览修改用户限制")), policyCard);
    auto *execPolicyBtn = new PushButton(quesail::trText(QStringLiteral("执行策略 SQL")), policyCard);
    execPolicyBtn->setProperty("primary", true);
    QObject::connect(previewProfileBtn, &QPushButton::clicked, this, [this]() { previewCreateProfile(); });
    QObject::connect(previewAlterBtn, &QPushButton::clicked, this, [this]() { previewAlterUserLimit(); });
    QObject::connect(execPolicyBtn, &QPushButton::clicked, this, [this]() { executeSecurityPolicySql(); });
    btnRow->addWidget(previewProfileBtn);
    btnRow->addWidget(previewAlterBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(execPolicyBtn);
    policyLayout->addLayout(btnRow);

    layout->addWidget(policyCard);
    layout->addStretch(1);
    return wrapInScrollArea(page, parent);
}

QWidget *DamengToolsDialog::buildEnterpriseObjectsPage(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(2, 0, 6, 4);
    layout->setSpacing(12);

    // DB Links card
    QFrame *linkCard = createCard(page);
    auto *linkLayout = new QVBoxLayout(linkCard);
    linkLayout->setContentsMargins(16, 16, 16, 16);
    linkLayout->setSpacing(10);

    auto *linkHeader = new QHBoxLayout();
    linkHeader->addWidget(createSectionTitle(QStringLiteral("DB Links 数据库链接"), linkCard));
    linkHeader->addStretch(1);
    dbLinkSchemaFilter_ = new TextInput(linkCard);
    dbLinkSchemaFilter_->setPlaceholderText(quesail::trText(QStringLiteral("按 Owner 筛选")));
    dbLinkSchemaFilter_->setFixedWidth(160);
    auto *refreshLinksBtn = new PushButton(quesail::trText(QStringLiteral("刷新 DB Links")), linkCard);
    QObject::connect(refreshLinksBtn, &QPushButton::clicked, this, [this]() { runAsyncDbLinksRefresh(); });
    linkHeader->addWidget(dbLinkSchemaFilter_);
    linkHeader->addWidget(refreshLinksBtn);
    linkLayout->addLayout(linkHeader);

    dbLinksTable_ = new QTableWidget(linkCard);
    configureTable(
        dbLinksTable_,
        QStringList{
            quesail::trText(QStringLiteral("所有者")),
            quesail::trText(QStringLiteral("链接名")),
            quesail::trText(QStringLiteral("远端用户")),
            quesail::trText(QStringLiteral("远端地址")),
            quesail::trText(QStringLiteral("创建时间"))
        },
        QVector<int>{120, 150, 120, 220, 140});
    linkLayout->addWidget(dbLinksTable_);

    auto *linkForm = new QFormLayout();
    linkForm->setHorizontalSpacing(14);
    linkForm->setVerticalSpacing(8);
    auto *linkRow = new QHBoxLayout();
    linkRow->setSpacing(8);
    dbLinkNameEdit_ = new TextInput(linkCard);
    dbLinkNameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("链接名称")));
    dbLinkUserEdit_ = new TextInput(linkCard);
    dbLinkUserEdit_->setPlaceholderText(quesail::trText(QStringLiteral("远端用户名")));
    dbLinkHostEdit_ = new TextInput(linkCard);
    dbLinkHostEdit_->setPlaceholderText(QStringLiteral("127.0.0.1:5236"));
    dbLinkPublicCheck_ = new CheckBox(quesail::trText(QStringLiteral("PUBLIC 共享")), linkCard);
    linkRow->addWidget(dbLinkNameEdit_);
    linkRow->addWidget(dbLinkUserEdit_);
    linkRow->addWidget(dbLinkHostEdit_, 1);
    linkRow->addWidget(dbLinkPublicCheck_);
    linkForm->addRow(quesail::trText(QStringLiteral("新建 / 删除")), linkRow);
    linkLayout->addLayout(linkForm);

    auto *linkNote = new QLabel(
        quesail::trText(QStringLiteral("出于安全考虑，生成的 CREATE LINK 语句使用 <PASSWORD> 占位符，不会写入真实口令。")),
        linkCard);
    linkNote->setProperty("muted", true);
    linkLayout->addWidget(linkNote);

    auto *linkBtnRow = new QHBoxLayout();
    linkBtnRow->setSpacing(8);
    auto *previewCreateLinkBtn = new PushButton(quesail::trText(QStringLiteral("预览创建")), linkCard);
    auto *previewDropLinkBtn = new PushButton(quesail::trText(QStringLiteral("预览删除")), linkCard);
    QObject::connect(previewCreateLinkBtn, &QPushButton::clicked, this, [this]() { previewCreateDbLink(); });
    QObject::connect(previewDropLinkBtn, &QPushButton::clicked, this, [this]() { previewDropDbLink(); });
    linkBtnRow->addWidget(previewCreateLinkBtn);
    linkBtnRow->addWidget(previewDropLinkBtn);
    linkBtnRow->addStretch(1);
    linkLayout->addLayout(linkBtnRow);
    layout->addWidget(linkCard);

    // Directories card
    QFrame *dirCard = createCard(page);
    auto *dirLayout = new QVBoxLayout(dirCard);
    dirLayout->setContentsMargins(16, 16, 16, 16);
    dirLayout->setSpacing(10);

    auto *dirHeader = new QHBoxLayout();
    dirHeader->addWidget(createSectionTitle(QStringLiteral("Directories 目录对象"), dirCard));
    dirHeader->addStretch(1);
    auto *refreshDirBtn = new PushButton(quesail::trText(QStringLiteral("刷新目录")), dirCard);
    QObject::connect(refreshDirBtn, &QPushButton::clicked, this, [this]() { runAsyncDirectoriesRefresh(); });
    dirHeader->addWidget(refreshDirBtn);
    dirLayout->addLayout(dirHeader);

    directoriesTable_ = new QTableWidget(dirCard);
    configureTable(
        directoriesTable_,
        QStringList{
            quesail::trText(QStringLiteral("所有者")),
            quesail::trText(QStringLiteral("目录名")),
            quesail::trText(QStringLiteral("服务器路径"))
        },
        QVector<int>{130, 180, 420});
    dirLayout->addWidget(directoriesTable_);

    auto *dirRow = new QHBoxLayout();
    dirRow->setSpacing(8);
    directoryNameEdit_ = new TextInput(dirCard);
    directoryNameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("目录对象名，例如 DM_DUMP_DIR")));
    directoryPathEdit_ = new TextInput(dirCard);
    directoryPathEdit_->setPlaceholderText(quesail::trText(QStringLiteral("服务器目录路径，例如 /dmdata/dump")));
    dirRow->addWidget(directoryNameEdit_);
    dirRow->addWidget(directoryPathEdit_, 1);
    dirLayout->addLayout(dirRow);

    auto *dirBtnRow = new QHBoxLayout();
    dirBtnRow->setSpacing(8);
    auto *previewCreateDirBtn = new PushButton(quesail::trText(QStringLiteral("预览创建")), dirCard);
    auto *previewDropDirBtn = new PushButton(quesail::trText(QStringLiteral("预览删除")), dirCard);
    auto *execObjBtn = new PushButton(quesail::trText(QStringLiteral("执行对象 SQL")), dirCard);
    execObjBtn->setProperty("primary", true);
    QObject::connect(previewCreateDirBtn, &QPushButton::clicked, this, [this]() { previewCreateDirectory(); });
    QObject::connect(previewDropDirBtn, &QPushButton::clicked, this, [this]() { previewDropDirectory(); });
    QObject::connect(execObjBtn, &QPushButton::clicked, this, [this]() {
        if (lastObjectSql_.trimmed().isEmpty()) {
            setStatus(quesail::trText(QStringLiteral("请先预览要执行的目录或链接 SQL")), QStringLiteral("warning"));
            return;
        }
        runAsyncSqlExecution(lastObjectSql_, quesail::trText(QStringLiteral("执行 DM8 对象 DDL")));
    });
    dirBtnRow->addWidget(previewCreateDirBtn);
    dirBtnRow->addWidget(previewDropDirBtn);
    dirBtnRow->addStretch(1);
    dirBtnRow->addWidget(execObjBtn);
    dirLayout->addLayout(dirBtnRow);
    layout->addWidget(dirCard);

    // External tables card
    QFrame *extCard = createCard(page);
    auto *extLayout = new QVBoxLayout(extCard);
    extLayout->setContentsMargins(16, 16, 16, 16);
    extLayout->setSpacing(10);

    auto *extHeader = new QHBoxLayout();
    extHeader->addWidget(createSectionTitle(QStringLiteral("External Tables 外部表"), extCard));
    extHeader->addStretch(1);
    externalSchemaFilter_ = new TextInput(extCard);
    externalSchemaFilter_->setPlaceholderText(quesail::trText(QStringLiteral("按 Owner 筛选")));
    externalSchemaFilter_->setFixedWidth(160);
    auto *refreshExtBtn = new PushButton(quesail::trText(QStringLiteral("刷新外部表")), extCard);
    QObject::connect(refreshExtBtn, &QPushButton::clicked, this, [this]() { runAsyncExternalTablesRefresh(); });
    extHeader->addWidget(externalSchemaFilter_);
    extHeader->addWidget(refreshExtBtn);
    extLayout->addLayout(extHeader);

    externalTablesTable_ = new QTableWidget(extCard);
    configureTable(
        externalTablesTable_,
        QStringList{
            quesail::trText(QStringLiteral("所有者")),
            quesail::trText(QStringLiteral("表名")),
            quesail::trText(QStringLiteral("类型")),
            quesail::trText(QStringLiteral("默认目录")),
            quesail::trText(QStringLiteral("数据文件位置"))
        },
        QVector<int>{120, 160, 130, 140, 200});
    extLayout->addWidget(externalTablesTable_);
    layout->addWidget(extCard);

    layout->addStretch(1);
    return wrapInScrollArea(page, parent);
}

QWidget *DamengToolsDialog::buildBackupPage(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(2, 0, 6, 4);
    layout->setSpacing(12);

    // Hot backup card
    QFrame *backupCard = createCard(page);
    auto *backupLayout = new QVBoxLayout(backupCard);
    backupLayout->setContentsMargins(16, 16, 16, 16);
    backupLayout->setSpacing(12);
    backupLayout->addWidget(createSectionTitle(QStringLiteral("联机热备（BACKUP DATABASE）"), backupCard));

    auto *backupForm = new QFormLayout();
    backupForm->setHorizontalSpacing(14);
    backupForm->setVerticalSpacing(8);

    backupModeSelect_ = new Select(backupCard);
    backupModeSelect_->addItem(quesail::trText(QStringLiteral("全量备份（FULL）")), true);
    backupModeSelect_->addItem(quesail::trText(QStringLiteral("增量备份（INCREMENTAL）")), false);
    backupForm->addRow(quesail::trText(QStringLiteral("备份类型")), backupModeSelect_);

    backupDirEdit_ = new TextInput(backupCard);
    backupDirEdit_->setText(QStringLiteral("/dmdata/backups/full_01"));
    backupForm->addRow(quesail::trText(QStringLiteral("备份集目录")), backupDirEdit_);

    baseBackupDirEdit_ = new TextInput(backupCard);
    baseBackupDirEdit_->setPlaceholderText(quesail::trText(QStringLiteral("增量备份时填写基备份集目录")));
    baseBackupDirEdit_->setEnabled(false);
    backupForm->addRow(quesail::trText(QStringLiteral("基备份集目录")), baseBackupDirEdit_);

    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(12);
    compressLevelSpin_ = new NumberInput(backupCard);
    compressLevelSpin_->setRange(0, 9);
    compressLevelSpin_->setValue(1);
    backupParallelSpin_ = new NumberInput(backupCard);
    backupParallelSpin_->setRange(1, 64);
    backupParallelSpin_->setValue(2);
    optRow->addWidget(compressLevelSpin_);
    optRow->addWidget(new QLabel(quesail::trText(QStringLiteral("并行度")), backupCard));
    optRow->addWidget(backupParallelSpin_);
    optRow->addStretch(1);
    backupForm->addRow(quesail::trText(QStringLiteral("压缩级别(0-9)")), optRow);

    auto *checkRow = new QHBoxLayout();
    checkRow->setSpacing(16);
    withArchiveCheck_ = new CheckBox(quesail::trText(QStringLiteral("同时备份归档日志")), backupCard);
    withArchiveCheck_->setChecked(true);
    verifyBackupCheck_ = new CheckBox(quesail::trText(QStringLiteral("完成后执行 SF_BAKSET_CHECK 校验")), backupCard);
    verifyBackupCheck_->setChecked(true);
    checkRow->addWidget(withArchiveCheck_);
    checkRow->addWidget(verifyBackupCheck_);
    checkRow->addStretch(1);
    backupForm->addRow(quesail::trText(QStringLiteral("附加选项")), checkRow);

    backupLayout->addLayout(backupForm);

    QObject::connect(backupModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const bool isFull = backupModeSelect_->itemData(idx).toBool();
        baseBackupDirEdit_->setEnabled(!isFull);
    });

    auto *backupBtnRow = new QHBoxLayout();
    backupBtnRow->setSpacing(8);
    auto *checkArchBtn = new PushButton(quesail::trText(QStringLiteral("检查归档模式")), backupCard);
    auto *previewBackupBtn = new PushButton(quesail::trText(QStringLiteral("预览备份 SQL")), backupCard);
    previewBackupBtn->setObjectName(QStringLiteral("damengPreviewBackupButton"));
    auto *execBackupBtn = new PushButton(quesail::trText(QStringLiteral("执行热备")), backupCard);
    execBackupBtn->setProperty("primary", true);
    QObject::connect(checkArchBtn, &QPushButton::clicked, this, [this]() { runAsyncArchiveCheck(); });
    QObject::connect(previewBackupBtn, &QPushButton::clicked, this, [this]() { previewHotBackup(); });
    QObject::connect(execBackupBtn, &QPushButton::clicked, this, [this]() { executeHotBackup(); });
    backupBtnRow->addWidget(checkArchBtn);
    backupBtnRow->addWidget(previewBackupBtn);
    backupBtnRow->addStretch(1);
    backupBtnRow->addWidget(execBackupBtn);
    backupLayout->addLayout(backupBtnRow);
    layout->addWidget(backupCard);

    // dexp / dimp wizard card
    QFrame *expCard = createCard(page);
    auto *expLayout = new QVBoxLayout(expCard);
    expLayout->setContentsMargins(16, 16, 16, 16);
    expLayout->setSpacing(12);
    expLayout->addWidget(createSectionTitle(QStringLiteral("逻辑导出 / 导入向导（dexp / dimp）"), expCard));

    auto *expForm = new QFormLayout();
    expForm->setHorizontalSpacing(14);
    expForm->setVerticalSpacing(8);

    exportDirEdit_ = new TextInput(expCard);
    exportDirEdit_->setText(QStringLiteral("/dmdata/dump"));
    expForm->addRow(quesail::trText(QStringLiteral("目录路径")), exportDirEdit_);

    auto *filesRow = new QHBoxLayout();
    filesRow->setSpacing(8);
    dumpFileEdit_ = new TextInput(expCard);
    dumpFileEdit_->setText(QStringLiteral("export.dmp"));
    logFileEdit_ = new TextInput(expCard);
    logFileEdit_->setText(QStringLiteral("export.log"));
    filesRow->addWidget(dumpFileEdit_, 1);
    filesRow->addWidget(new QLabel(quesail::trText(QStringLiteral("日志文件")), expCard));
    filesRow->addWidget(logFileEdit_, 1);
    expForm->addRow(quesail::trText(QStringLiteral("转储文件")), filesRow);

    exportSchemasEdit_ = new TextInput(expCard);
    exportSchemasEdit_->setPlaceholderText(quesail::trText(QStringLiteral("多个模式用逗号分隔，例如 APP,REPORT")));
    expForm->addRow(quesail::trText(QStringLiteral("模式列表")), exportSchemasEdit_);

    exportTablesEdit_ = new TextInput(expCard);
    exportTablesEdit_->setPlaceholderText(quesail::trText(QStringLiteral("多个表用逗号分隔，例如 APP.T1,APP.T2")));
    expForm->addRow(quesail::trText(QStringLiteral("表列表")), exportTablesEdit_);

    auto *expOptRow = new QHBoxLayout();
    expOptRow->setSpacing(12);
    exportDataCheck_ = new CheckBox(quesail::trText(QStringLiteral("包含表数据")), expCard);
    exportDataCheck_->setChecked(true);
    exportParallelCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用并行")), expCard);
    exportThreadsSpin_ = new NumberInput(expCard);
    exportThreadsSpin_->setRange(1, 64);
    exportThreadsSpin_->setValue(2);
    exportThreadsSpin_->setEnabled(false);
    QObject::connect(exportParallelCheck_, &QCheckBox::toggled, exportThreadsSpin_, &QWidget::setEnabled);
    expOptRow->addWidget(exportDataCheck_);
    expOptRow->addWidget(exportParallelCheck_);
    expOptRow->addWidget(exportThreadsSpin_);
    expOptRow->addStretch(1);
    expForm->addRow(quesail::trText(QStringLiteral("导出选项")), expOptRow);
    expLayout->addLayout(expForm);

    auto *expNote = new QLabel(
        quesail::trText(QStringLiteral("生成命令中的密码已脱敏为 \"<PASSWORD>\" 占位符，请在目标终端手动替换后执行。")),
        expCard);
    expNote->setProperty("muted", true);
    expLayout->addWidget(expNote);

    auto *expBtnRow = new QHBoxLayout();
    expBtnRow->setSpacing(8);
    auto *genDexpBtn = new PushButton(quesail::trText(QStringLiteral("生成 dexp 命令")), expCard);
    genDexpBtn->setObjectName(QStringLiteral("damengGenDexpButton"));
    auto *genDimpBtn = new PushButton(quesail::trText(QStringLiteral("生成 dimp 命令")), expCard);
    genDimpBtn->setObjectName(QStringLiteral("damengGenDimpButton"));
    QObject::connect(genDexpBtn, &QPushButton::clicked, this, [this]() { previewDexpCommand(); });
    QObject::connect(genDimpBtn, &QPushButton::clicked, this, [this]() { previewDimpCommand(); });
    expBtnRow->addWidget(genDexpBtn);
    expBtnRow->addWidget(genDimpBtn);
    expBtnRow->addStretch(1);
    expLayout->addLayout(expBtnRow);
    layout->addWidget(expCard);

    layout->addStretch(1);
    return wrapInScrollArea(page, parent);
}

QWidget *DamengToolsDialog::buildClusterDiagnosticsPage(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(2, 0, 6, 4);
    layout->setSpacing(12);

    // Cluster / Archive status card
    QFrame *clusterCard = createCard(page);
    auto *clusterLayout = new QVBoxLayout(clusterCard);
    clusterLayout->setContentsMargins(16, 16, 16, 16);
    clusterLayout->setSpacing(10);
    auto *clusterHeader = new QHBoxLayout();
    clusterHeader->addWidget(createSectionTitle(QStringLiteral("DMDataWatch 集群与归档状态"), clusterCard));
    clusterHeader->addStretch(1);
    auto *refreshClusterBtn = new PushButton(quesail::trText(QStringLiteral("刷新集群状态")), clusterCard);
    QObject::connect(refreshClusterBtn, &QPushButton::clicked, this, [this]() { runAsyncClusterRefresh(); });
    clusterHeader->addWidget(refreshClusterBtn);
    clusterLayout->addLayout(clusterHeader);

    clusterTable_ = new QTableWidget(clusterCard);
    configureTable(
        clusterTable_,
        QStringList{
            quesail::trText(QStringLiteral("实例名")),
            quesail::trText(QStringLiteral("状态")),
            quesail::trText(QStringLiteral("模式")),
            quesail::trText(QStringLiteral("主机")),
            quesail::trText(QStringLiteral("归档状态")),
            quesail::trText(QStringLiteral("RLOG LSN"))
        },
        QVector<int>{130, 90, 100, 150, 100, 140});
    clusterLayout->addWidget(clusterTable_);
    layout->addWidget(clusterCard);

    // V$TRXWAIT lock wait chain card
    QFrame *waitCard = createCard(page);
    auto *waitLayout = new QVBoxLayout(waitCard);
    waitLayout->setContentsMargins(16, 16, 16, 16);
    waitLayout->setSpacing(10);
    auto *waitHeader = new QHBoxLayout();
    waitHeader->addWidget(createSectionTitle(QStringLiteral("V$TRXWAIT 锁等待链"), waitCard));
    waitHeader->addStretch(1);
    auto *refreshWaitBtn = new PushButton(quesail::trText(QStringLiteral("刷新锁等待")), waitCard);
    QObject::connect(refreshWaitBtn, &QPushButton::clicked, this, [this]() { runAsyncTrxWaitRefresh(); });
    waitHeader->addWidget(refreshWaitBtn);
    waitLayout->addLayout(waitHeader);

    trxWaitTable_ = new QTableWidget(waitCard);
    configureTable(
        trxWaitTable_,
        QStringList{
            quesail::trText(QStringLiteral("等待事务")),
            quesail::trText(QStringLiteral("阻塞事务")),
            quesail::trText(QStringLiteral("等待会话")),
            quesail::trText(QStringLiteral("阻塞会话")),
            quesail::trText(QStringLiteral("等待耗时(ms)")),
            quesail::trText(QStringLiteral("关联 SQL"))
        },
        QVector<int>{110, 110, 110, 110, 100, 220});
    waitLayout->addWidget(trxWaitTable_);
    layout->addWidget(waitCard);

    // V$SQL_HISTORY slow SQL card
    QFrame *slowCard = createCard(page);
    auto *slowLayout = new QVBoxLayout(slowCard);
    slowLayout->setContentsMargins(16, 16, 16, 16);
    slowLayout->setSpacing(10);
    auto *slowHeader = new QHBoxLayout();
    slowHeader->addWidget(createSectionTitle(QStringLiteral("V$SQL_HISTORY 慢 SQL 分析"), slowCard));
    slowHeader->addStretch(1);
    slowHeader->addWidget(new QLabel(quesail::trText(QStringLiteral("最小耗时(ms)")), slowCard));
    slowSqlMinMsSpin_ = new NumberInput(slowCard);
    slowSqlMinMsSpin_->setRange(0, 3600000);
    slowSqlMinMsSpin_->setValue(100);
    slowHeader->addWidget(slowSqlMinMsSpin_);
    slowHeader->addWidget(new QLabel(quesail::trText(QStringLiteral("条数")), slowCard));
    slowSqlLimitSpin_ = new NumberInput(slowCard);
    slowSqlLimitSpin_->setRange(1, 500);
    slowSqlLimitSpin_->setValue(50);
    slowHeader->addWidget(slowSqlLimitSpin_);
    auto *refreshSlowBtn = new PushButton(quesail::trText(QStringLiteral("刷新慢 SQL")), slowCard);
    QObject::connect(refreshSlowBtn, &QPushButton::clicked, this, [this]() { runAsyncSqlHistoryRefresh(); });
    slowHeader->addWidget(refreshSlowBtn);
    slowLayout->addLayout(slowHeader);

    slowSqlTable_ = new QTableWidget(slowCard);
    configureTable(
        slowSqlTable_,
        QStringList{
            quesail::trText(QStringLiteral("会话 ID")),
            quesail::trText(QStringLiteral("耗时(ms)")),
            quesail::trText(QStringLiteral("逻辑读")),
            quesail::trText(QStringLiteral("开始时间")),
            quesail::trText(QStringLiteral("SQL 文本"))
        },
        QVector<int>{110, 90, 90, 150, 300});
    slowLayout->addWidget(slowSqlTable_);
    layout->addWidget(slowCard);

    layout->addStretch(1);
    return wrapInScrollArea(page, parent);
}

QWidget *DamengToolsDialog::buildConsolePane(QWidget *parent) {
    QFrame *consoleCard = createCard(parent);
    auto *layout = new QVBoxLayout(consoleCard);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    header->addWidget(createSectionTitle(QStringLiteral("执行日志与 SQL 预览"), consoleCard));
    header->addStretch(1);
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制")), consoleCard);
    auto *clearBtn = new PushButton(quesail::trText(QStringLiteral("清空")), consoleCard);
    QObject::connect(copyBtn, &QPushButton::clicked, this, [this]() {
        if (QClipboard *cb = QGuiApplication::clipboard()) {
            cb->setText(console_->toPlainText());
            setStatus(quesail::trText(QStringLiteral("已复制到剪贴板")), QStringLiteral("success"));
        }
    });
    QObject::connect(clearBtn, &QPushButton::clicked, this, [this]() {
        console_->clear();
    });
    header->addWidget(copyBtn);
    header->addWidget(clearBtn);
    layout->addLayout(header);

    console_ = new MultiLineInput(consoleCard);
    console_->setObjectName(QStringLiteral("damengToolsConsole"));
    console_->setReadOnly(true);
    console_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    console_->setProperty("i18nSkip", true);
    layout->addWidget(console_, 1);

    return consoleCard;
}

QWidget *DamengToolsDialog::buildFooterBar(QWidget *parent) {
    auto *footer = new QWidget(parent);
    auto *layout = new QHBoxLayout(footer);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    statusLabel_ = new SingleLineStatusLabel(footer);
    statusLabel_->setObjectName(QStringLiteral("damengToolsStatusLabel"));
    layout->addWidget(statusLabel_, 1);

    cancelBtn_ = new PushButton(quesail::trText(QStringLiteral("取消任务")), footer);
    cancelBtn_->setEnabled(false);
    QObject::connect(cancelBtn_, &QPushButton::clicked, this, [this]() { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), footer);
    QObject::connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn);

    return footer;
}

void DamengToolsDialog::appendLog(const QString &text) {
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    console_->appendPlainText(QStringLiteral("[%1] %2").arg(stamp, text));
}

void DamengToolsDialog::setStatus(const QString &message, const QString &tone) {
    statusLabel_->setText(message);
    setStatusLabelTone(statusLabel_, tone);
}

void DamengToolsDialog::setBusy(bool busy, const QString &message) {
    cancelBtn_->setEnabled(busy);
    refreshStatusBtn_->setEnabled(!busy);
    if (!message.isEmpty())
        setStatus(message, busy ? QStringLiteral("default") : QStringLiteral("success"));
}

Cancellation DamengToolsDialog::beginTask(const QString &label) {
    Cancellation token = cancellation();
    activeCancel_ = token;
    ++activeTasks_;
    setBusy(true, label);
    return token;
}

void DamengToolsDialog::cancelActiveTask() {
    if (opsPage_) opsPage_->cancelActiveTask();
    if (activeCancel_) {
        activeCancel_->store(true);
        appendLog(quesail::trText(QStringLiteral("已发送取消信号")));
        setStatus(quesail::trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

DamengProfilePolicy DamengToolsDialog::currentProfilePolicy() const {
    DamengProfilePolicy policy;
    policy.name = policyTargetEdit_->text().trimmed();
    policy.failedLoginAttempts = failedAttemptsSpin_->value();
    policy.passwordLifeTime = passwordLifeSpin_->value();
    policy.passwordReuseTime = passwordReuseSpin_->value();
    policy.passwordLockTime = passwordLockSpin_->value();
    policy.sessionPerUser = sessionPerUserSpin_->value();
    return policy;
}

DamengBackupOptions DamengToolsDialog::currentBackupOptions() const {
    DamengBackupOptions opt;
    opt.full = backupModeSelect_->currentData().toBool();
    opt.backupSetDir = backupDirEdit_->text().trimmed();
    opt.baseBackupSetDir = baseBackupDirEdit_->text().trimmed();
    opt.compressLevel = compressLevelSpin_->value();
    opt.parallel = backupParallelSpin_->value();
    opt.withArchiveLog = withArchiveCheck_->isChecked();
    opt.verifyCheck = verifyBackupCheck_->isChecked();
    return opt;
}

DamengLogicalExportOptions DamengToolsDialog::currentExportOptions() const {
    DamengLogicalExportOptions opt;
    opt.host = profile_.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile_.host.trimmed();
    opt.port = profile_.port > 0 ? profile_.port : 5236;
    opt.user = profile_.user.trimmed().isEmpty() ? QStringLiteral("SYSDBA") : profile_.user.trimmed();
    opt.directory = exportDirEdit_->text().trimmed();
    opt.dumpFile = dumpFileEdit_->text().trimmed();
    opt.logFile = logFileEdit_->text().trimmed();
    opt.schemas = exportSchemasEdit_->text().trimmed();
    opt.tables = exportTablesEdit_->text().trimmed();
    opt.withData = exportDataCheck_->isChecked();
    opt.parallel = exportParallelCheck_->isChecked();
    opt.parallelThreads = exportThreadsSpin_->value();
    return opt;
}

void DamengToolsDialog::previewCreateProfile() {
    try {
        const QString sql = buildDamengCreateProfileSql(currentProfilePolicy());
        lastSecuritySql_ = sql;
        appendLog(quesail::trText(QStringLiteral("预览创建安全策略 SQL:\n%1")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成 CREATE PROFILE 预览")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::previewAlterUserLimit() {
    try {
        const DamengProfilePolicy policy = currentProfilePolicy();
        const QString sql = buildDamengAlterUserLimitSql(policy.name, policy);
        lastSecuritySql_ = sql;
        appendLog(quesail::trText(QStringLiteral("预览修改用户限制 SQL:\n%1")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成 ALTER USER LIMIT 预览")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::executeSecurityPolicySql() {
    if (lastSecuritySql_.trimmed().isEmpty()) {
        previewCreateProfile();
    }
    if (!lastSecuritySql_.trimmed().isEmpty()) {
        runAsyncSqlExecution(lastSecuritySql_, quesail::trText(QStringLiteral("执行安全策略 SQL")));
    }
}

void DamengToolsDialog::previewCreateDbLink() {
    try {
        const QString sql = buildDamengCreateDbLinkSql(
            dbLinkNameEdit_->text(),
            dbLinkUserEdit_->text(),
            dbLinkHostEdit_->text(),
            dbLinkPublicCheck_->isChecked());
        lastObjectSql_ = sql;
        appendLog(quesail::trText(QStringLiteral("预览创建 DB Link SQL:\n%1")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成 CREATE LINK 预览（口令已占位脱敏）")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::previewDropDbLink() {
    try {
        const QString sql = buildDamengDropDbLinkSql(dbLinkNameEdit_->text(), dbLinkPublicCheck_->isChecked());
        lastObjectSql_ = sql;
        appendLog(quesail::trText(QStringLiteral("预览删除 DB Link SQL:\n%1")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成 DROP LINK 预览")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::previewCreateDirectory() {
    try {
        const QString sql = buildDamengCreateDirectorySql(directoryNameEdit_->text(), directoryPathEdit_->text());
        lastObjectSql_ = sql;
        appendLog(quesail::trText(QStringLiteral("预览创建目录 SQL:\n%1")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成 CREATE DIRECTORY 预览")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::previewDropDirectory() {
    try {
        const QString sql = buildDamengDropDirectorySql(directoryNameEdit_->text());
        lastObjectSql_ = sql;
        appendLog(quesail::trText(QStringLiteral("预览删除目录 SQL:\n%1")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成 DROP DIRECTORY 预览")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::previewHotBackup() {
    try {
        const QString sql = buildDamengHotBackupSql(currentBackupOptions());
        appendLog(quesail::trText(QStringLiteral("预览联机热备 SQL:\n%1")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成联机热备 SQL 预览")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::executeHotBackup() {
    try {
        const QString sql = buildDamengHotBackupSql(currentBackupOptions());
        appendLog(quesail::trText(QStringLiteral("开始执行联机热备:\n%1")).arg(sql));
        runAsyncSqlExecution(sql, quesail::trText(QStringLiteral("执行联机热备")));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::previewDexpCommand() {
    try {
        const QString cmd = buildDamengDexpCommand(currentExportOptions());
        appendLog(quesail::trText(QStringLiteral("dexp 逻辑导出命令:\n%1")).arg(cmd));
        setStatus(quesail::trText(QStringLiteral("已生成 dexp 命令（密码已脱敏）")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::previewDimpCommand() {
    try {
        const QString cmd = buildDamengDimpCommand(currentExportOptions());
        appendLog(quesail::trText(QStringLiteral("dimp 逻辑导入命令:\n%1")).arg(cmd));
        setStatus(quesail::trText(QStringLiteral("已生成 dimp 命令（密码已脱敏）")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("danger"));
        appendLog(QString::fromUtf8(e.what()));
    }
}

void DamengToolsDialog::runAsyncStatusRefresh() {
    const Cancellation cancel = beginTask(quesail::trText(QStringLiteral("正在检测会话角色与归档状态")));
    const ConnectionProfile profile = profile_;
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, cancel]() {
        DamengServerStatus status;
        QString err;
        try {
            status = fetchDamengServerStatus(profile, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("检测服务器状态时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, status, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(quesail::trText(QStringLiteral("状态刷新失败：%1")).arg(err));
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->roleBadge_->setText(damengSecurityRoleLabel(status.role));
            auto polishBadge = [](QLabel *badge, const QString &kind) {
                if (!badge)
                    return;
                badge->setProperty("badgeKind", kind);
                if (QStyle *st = badge->style()) {
                    st->unpolish(badge);
                    st->polish(badge);
                }
            };
            polishBadge(self->sysDbaCapBadge_,
                        status.role == DamengSecurityRole::SysDba ? QStringLiteral("test") : QStringLiteral("default"));
            polishBadge(self->sysSsoCapBadge_,
                        status.role == DamengSecurityRole::SysSso ? QStringLiteral("staging") : QStringLiteral("default"));
            polishBadge(self->sysAuditorCapBadge_,
                        status.role == DamengSecurityRole::SysAuditor ? QStringLiteral("dev") : QStringLiteral("default"));
            const QString archText = status.archiveMode.isEmpty()
                                         ? quesail::trText(QStringLiteral("归档状态：未知"))
                                         : quesail::trText(QStringLiteral("归档模式：%1")).arg(status.archiveMode);
            self->archiveBadge_->setText(archText);
            const bool archOn = status.archiveMode.compare(QStringLiteral("Y"), Qt::CaseInsensitive) == 0;
            polishBadge(self->archiveBadge_, archOn ? QStringLiteral("success") : QStringLiteral("warning"));
            self->appendLog(quesail::trText(QStringLiteral("状态已更新：%1，%2"))
                                .arg(damengSecurityRoleLabel(status.role), archText));
            self->setBusy(self->activeTasks_ > 0, quesail::trText(QStringLiteral("状态已刷新")));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengToolsDialog::runAsyncUsersRefresh() {
    const Cancellation cancel = beginTask(quesail::trText(QStringLiteral("正在读取用户与安全策略")));
    const ConnectionProfile profile = profile_;
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, cancel]() {
        QVector<DamengUserSecurityEntry> rows;
        QString err;
        try {
            rows = fetchDamengUsersSecurity(profile, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取用户策略时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, rows, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(err);
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->usersTable_->setRowCount(int(rows.size()));
            for (int r = 0; r < int(rows.size()); ++r) {
                const auto &e = rows.at(r);
                self->usersTable_->setItem(r, 0, makeTextCell(e.username));
                self->usersTable_->setItem(r, 1, makeTextCell(e.accountStatus));
                self->usersTable_->setItem(r, 2, makeTextCell(e.defaultTablespace));
                self->usersTable_->setItem(r, 3, makeTextCell(e.profileName));
                self->usersTable_->setItem(r, 4, makeTextCell(e.rolesSummary));
                self->usersTable_->setItem(r, 5, makeTextCell(QString::number(e.failedLoginAttempts)));
                self->usersTable_->setItem(r, 6, makeTextCell(QString::number(e.passwordLifeTime)));
            }
            self->setBusy(self->activeTasks_ > 0,
                          quesail::trText(QStringLiteral("已加载 %1 条用户安全策略")).arg(int(rows.size())));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengToolsDialog::runAsyncDbLinksRefresh() {
    const Cancellation cancel = beginTask(quesail::trText(QStringLiteral("正在读取 DB Links")));
    const ConnectionProfile profile = profile_;
    const QString schema = dbLinkSchemaFilter_->text().trimmed();
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, schema, cancel]() {
        QVector<DamengDbLinkEntry> rows;
        QString err;
        try {
            rows = fetchDamengDbLinks(profile, schema, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取 DB Links 时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, rows, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(err);
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->dbLinksTable_->setRowCount(int(rows.size()));
            for (int r = 0; r < int(rows.size()); ++r) {
                const auto &e = rows.at(r);
                self->dbLinksTable_->setItem(r, 0, makeTextCell(e.owner));
                self->dbLinksTable_->setItem(r, 1, makeTextCell(e.name));
                self->dbLinksTable_->setItem(r, 2, makeTextCell(e.username));
                self->dbLinksTable_->setItem(r, 3, makeTextCell(e.host));
                self->dbLinksTable_->setItem(r, 4, makeTextCell(e.created));
            }
            self->setBusy(self->activeTasks_ > 0,
                          quesail::trText(QStringLiteral("已加载 %1 条 DB Link")).arg(int(rows.size())));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengToolsDialog::runAsyncDirectoriesRefresh() {
    const Cancellation cancel = beginTask(quesail::trText(QStringLiteral("正在读取目录对象")));
    const ConnectionProfile profile = profile_;
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, cancel]() {
        QVector<DamengDirectoryEntry> rows;
        QString err;
        try {
            rows = fetchDamengDirectories(profile, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取目录对象时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, rows, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(err);
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->directoriesTable_->setRowCount(int(rows.size()));
            for (int r = 0; r < int(rows.size()); ++r) {
                const auto &e = rows.at(r);
                self->directoriesTable_->setItem(r, 0, makeTextCell(e.owner));
                self->directoriesTable_->setItem(r, 1, makeTextCell(e.name));
                self->directoriesTable_->setItem(r, 2, makeTextCell(e.path));
            }
            self->setBusy(self->activeTasks_ > 0,
                          quesail::trText(QStringLiteral("已加载 %1 个目录对象")).arg(int(rows.size())));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengToolsDialog::runAsyncExternalTablesRefresh() {
    const Cancellation cancel = beginTask(quesail::trText(QStringLiteral("正在读取外部表")));
    const ConnectionProfile profile = profile_;
    const QString schema = externalSchemaFilter_->text().trimmed();
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, schema, cancel]() {
        QVector<DamengExternalTableEntry> rows;
        QString err;
        try {
            rows = fetchDamengExternalTables(profile, schema, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取外部表时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, rows, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(err);
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->externalTablesTable_->setRowCount(int(rows.size()));
            for (int r = 0; r < int(rows.size()); ++r) {
                const auto &e = rows.at(r);
                self->externalTablesTable_->setItem(r, 0, makeTextCell(e.owner));
                self->externalTablesTable_->setItem(r, 1, makeTextCell(e.tableName));
                self->externalTablesTable_->setItem(r, 2, makeTextCell(e.typeName));
                self->externalTablesTable_->setItem(r, 3, makeTextCell(e.defaultDirectory));
                self->externalTablesTable_->setItem(r, 4, makeTextCell(e.location));
            }
            self->setBusy(self->activeTasks_ > 0,
                          quesail::trText(QStringLiteral("已加载 %1 张外部表")).arg(int(rows.size())));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengToolsDialog::runAsyncClusterRefresh() {
    const Cancellation cancel = beginTask(quesail::trText(QStringLiteral("正在读取集群与归档状态")));
    const ConnectionProfile profile = profile_;
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, cancel]() {
        QVector<DamengClusterNodeStatus> rows;
        QString err;
        try {
            rows = fetchDamengClusterStatus(profile, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取集群状态时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, rows, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(err);
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->clusterTable_->setRowCount(int(rows.size()));
            for (int r = 0; r < int(rows.size()); ++r) {
                const auto &e = rows.at(r);
                self->clusterTable_->setItem(r, 0, makeTextCell(e.instanceName));
                self->clusterTable_->setItem(r, 1, makeTextCell(e.status));
                self->clusterTable_->setItem(r, 2, makeTextCell(e.mode));
                self->clusterTable_->setItem(r, 3, makeTextCell(e.hostName));
                self->clusterTable_->setItem(r, 4, makeTextCell(e.archStatus));
                self->clusterTable_->setItem(r, 5, makeTextCell(e.rlogLsn));
            }
            self->setBusy(self->activeTasks_ > 0,
                          quesail::trText(QStringLiteral("已加载 %1 条集群状态记录")).arg(int(rows.size())));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengToolsDialog::runAsyncTrxWaitRefresh() {
    const Cancellation cancel = beginTask(quesail::trText(QStringLiteral("正在查询 V$TRXWAIT 锁等待链")));
    const ConnectionProfile profile = profile_;
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, cancel]() {
        QVector<DamengTrxWaitEntry> rows;
        QString err;
        try {
            rows = fetchDamengTrxWaits(profile, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("查询锁等待链时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, rows, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(err);
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->trxWaitTable_->setRowCount(int(rows.size()));
            for (int r = 0; r < int(rows.size()); ++r) {
                const auto &e = rows.at(r);
                self->trxWaitTable_->setItem(r, 0, makeTextCell(e.waitingTrxId));
                self->trxWaitTable_->setItem(r, 1, makeTextCell(e.blockingTrxId));
                self->trxWaitTable_->setItem(r, 2, makeTextCell(e.waitingSession));
                self->trxWaitTable_->setItem(r, 3, makeTextCell(e.blockingSession));
                self->trxWaitTable_->setItem(r, 4, makeTextCell(QString::number(e.waitTimeMs)));
                self->trxWaitTable_->setItem(r, 5, makeTextCell(e.sqlText));
            }
            self->setBusy(self->activeTasks_ > 0,
                          quesail::trText(QStringLiteral("已加载 %1 条锁等待记录")).arg(int(rows.size())));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengToolsDialog::runAsyncSqlHistoryRefresh() {
    const Cancellation cancel = beginTask(quesail::trText(QStringLiteral("正在查询 V$SQL_HISTORY 慢 SQL")));
    const ConnectionProfile profile = profile_;
    const int limit = slowSqlLimitSpin_->value();
    const qint64 minMs = slowSqlMinMsSpin_->value();
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, limit, minMs, cancel]() {
        QVector<DamengSlowSqlEntry> rows;
        QString err;
        try {
            rows = fetchDamengSqlHistory(profile, limit, minMs, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("查询慢 SQL 时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, rows, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(err);
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->slowSqlTable_->setRowCount(int(rows.size()));
            for (int r = 0; r < int(rows.size()); ++r) {
                const auto &e = rows.at(r);
                self->slowSqlTable_->setItem(r, 0, makeTextCell(e.sessionId));
                self->slowSqlTable_->setItem(r, 1, makeTextCell(QString::number(e.execTimeMs)));
                self->slowSqlTable_->setItem(r, 2, makeTextCell(QString::number(e.logicalReads)));
                self->slowSqlTable_->setItem(r, 3, makeTextCell(e.startTime));
                self->slowSqlTable_->setItem(r, 4, makeTextCell(e.sqlText));
            }
            self->setBusy(self->activeTasks_ > 0,
                          quesail::trText(QStringLiteral("已加载 %1 条慢 SQL")).arg(int(rows.size())));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DamengToolsDialog::runAsyncArchiveCheck() {
    runAsyncSqlExecution(buildDamengArchiveModeSql(), quesail::trText(QStringLiteral("检查归档模式")));
}

void DamengToolsDialog::runAsyncSqlExecution(const QString &sql, const QString &actionLabel) {
    const Cancellation cancel = beginTask(actionLabel);
    const ConnectionProfile profile = profile_;
    QPointer<DamengToolsDialog> self(this);
    QThread *thread = QThread::create([self, profile, sql, actionLabel, cancel]() {
        QueryResult result;
        QString err;
        try {
            result = executeDamengDbaSql(profile, sql, cancel);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("执行 SQL 时发生未知错误"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self, [self, result, actionLabel, err]() {
            if (self.isNull())
                return;
            self->activeTasks_ = qMax(0, self->activeTasks_ - 1);
            if (!err.isEmpty()) {
                self->appendLog(quesail::trText(QStringLiteral("%1 失败：%2")).arg(actionLabel, err));
                self->setBusy(self->activeTasks_ > 0);
                self->setStatus(err, QStringLiteral("danger"));
                return;
            }
            self->appendLog(quesail::trText(QStringLiteral("%1 完成:\n%2"))
                                .arg(actionLabel, formatQueryResultSummary(result)));
            self->setBusy(self->activeTasks_ > 0, quesail::trText(QStringLiteral("%1 已完成")).arg(actionLabel));
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

} // namespace quesail::ui
