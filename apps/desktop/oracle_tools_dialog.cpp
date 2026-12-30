// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "oracle_tools_dialog.hpp"
#include "oracle_tools_ops_page.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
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
#include <memory>
#include <stdexcept>

namespace quesail::ui {
namespace {

QString formatConnectionSubtitle(const ConnectionProfile &profile) {
    QStringList parts;
    if (!profile.name.trimmed().isEmpty())
        parts.append(profile.name.trimmed());
    QString endpoint = profile.host.trimmed();
    if (!endpoint.isEmpty() && profile.port > 0)
        endpoint += QStringLiteral(":%1").arg(profile.port);
    if (!profile.database.trimmed().isEmpty()) {
        endpoint = endpoint.isEmpty()
                       ? profile.database.trimmed()
                       : QStringLiteral("%1/%2").arg(endpoint, profile.database.trimmed());
    }
    if (!endpoint.isEmpty())
        parts.append(endpoint);
    if (!profile.user.trimmed().isEmpty())
        parts.append(profile.user.trimmed());
    return parts.join(QStringLiteral("  ·  "));
}

QString deriveConnectIdentifier(const ConnectionProfile &profile) {
    const QString db = profile.database.trimmed();
    const QString host = profile.host.trimmed();
    if (!host.isEmpty() && profile.port > 0 && !db.isEmpty())
        return QStringLiteral("%1:%2/%3").arg(host).arg(profile.port).arg(db);
    if (!db.isEmpty())
        return db;
    return host;
}

QTableWidgetItem *makeTextItem(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    return item;
}

QTableWidgetItem *makeNumericItem(qint64 value) {
    auto *item = new QTableWidgetItem(QString::number(value));
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return item;
}

QTableWidgetItem *makeDoubleItem(double value) {
    auto *item = new QTableWidgetItem(QString::number(value, 'f', 2));
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return item;
}

QWidget *wrapScrollPage(QWidget *parent, QWidget **contentOut, QVBoxLayout **layoutOut) {
    auto *scroll = new QScrollArea(parent);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto *container = new QWidget(scroll);
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(2, 2, 8, 8);
    layout->setSpacing(12);
    scroll->setWidget(container);

    *contentOut = container;
    *layoutOut = layout;
    return scroll;
}

} // namespace

OracleToolsDialog::OracleToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("oracleToolsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("Oracle 深度运维工具")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    quesail::ui::applyTheme(this);
    refreshThemeStyles();

    QPointer<OracleToolsDialog> self(this);
    quesail::ui::bindThemeRefresh(this, [self] {
        if (self)
            self->refreshThemeStyles();
    });
}

OracleToolsDialog::~OracleToolsDialog() {
    cancelActiveTask();
    if (activeThread_) {
        activeThread_->wait(2000);
        if (activeThread_->isFinished()) {
            delete activeThread_;
            activeThread_ = nullptr;
        }
    }
}

void OracleToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    root->addWidget(buildHeaderBanner(this));

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(12);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setObjectName(QStringLiteral("oracleSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItems(QStringList{
        quesail::trText(QStringLiteral("CDB 与 PDB 管理")),
        quesail::trText(QStringLiteral("企业目录对象")),
        quesail::trText(QStringLiteral("回收站闪回")),
        quesail::trText(QStringLiteral("Top SQL 与数据泵")),
        quesail::trText(QStringLiteral("表空间、作业与 RMAN"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("oraclePages"));
    pages_->addWidget(buildCdbPage(pages_));
    pages_->addWidget(buildCatalogPage(pages_));
    pages_->addWidget(buildRecycleBinPage(pages_));
    pages_->addWidget(buildDiagnosticsPage(pages_));
    opsPage_ = new OracleOpsPage(profile_, [this](const QString &msg) { appendLog(msg); }, pages_);
    pages_->addWidget(opsPage_);
    attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendLog(msg); });
    topLayout->addWidget(pages_, 1);

    connect(sidebar_, &QListWidget::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard(splitter));
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{500, 140});

    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar(this));
}

QWidget *OracleToolsDialog::buildHeaderBanner(QWidget *parent) {
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("oracleHeaderCard"));
    quesail::ui::styleCardPanel(card);
    cards_.append(card);

    auto *layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);

    auto *iconLabel = new QLabel(card);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setScaledContents(true);
    iconLabel->setPixmap(quesail::ui::databaseIcon(profile_.driver).pixmap(28, 28));
    layout->addWidget(iconLabel, 0, Qt::AlignVCenter);

    auto *titleCol = new QVBoxLayout();
    titleCol->setSpacing(2);

    auto *title = new QLabel(quesail::trText(QStringLiteral("Oracle 深度运维工作台")), card);
    quesail::ui::applyRelativeFont(title, 3, true);
    titleCol->addWidget(title);

    auto *subtitle = new QLabel(formatConnectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    quesail::ui::applyRelativeFont(subtitle, -1, false);
    titleCol->addWidget(subtitle);

    layout->addLayout(titleCol, 1);

    cdbBadge_ = quesail::ui::makeBadgeLabel(quesail::trText(QStringLiteral("未检测")),
                                            QStringLiteral("default"),
                                            card);
    cdbBadge_->setObjectName(QStringLiteral("oracleCdbBadge"));
    layout->addWidget(cdbBadge_, 0, Qt::AlignVCenter);

    refreshStatusBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("oracleRefreshStatusBtn"));
    connect(refreshStatusBtn_, &QPushButton::clicked, this, [this] { refreshStatusOverview(); });
    layout->addWidget(refreshStatusBtn_, 0, Qt::AlignVCenter);

    return card;
}

QFrame *OracleToolsDialog::createCard(QWidget *parent, const QString &title, const QString &subtitle) {
    auto *card = new QFrame(parent);
    quesail::ui::styleCardPanel(card);
    cards_.append(card);

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(12);

    if (!title.isEmpty()) {
        auto *headerCol = new QVBoxLayout();
        headerCol->setSpacing(2);
        auto *titleLabel = new QLabel(title, card);
        quesail::ui::applyRelativeFont(titleLabel, 1, true);
        headerCol->addWidget(titleLabel);
        if (!subtitle.isEmpty()) {
            auto *subLabel = new QLabel(subtitle, card);
            subLabel->setProperty("muted", true);
            quesail::ui::applyRelativeFont(subLabel, -1, false);
            headerCol->addWidget(subLabel);
        }
        layout->addLayout(headerCol);
    }

    return card;
}

QTableWidget *OracleToolsDialog::createStyledTable(QWidget *parent,
                                                   const QStringList &headers,
                                                   const QVector<int> &widths) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setHorizontalHeaderLabels(headers);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(30);
    table->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i) {
        table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *OracleToolsDialog::buildCdbPage(QWidget *parent) {
    QWidget *container = nullptr;
    QVBoxLayout *page = nullptr;
    QWidget *scroll = wrapScrollPage(parent, &container, &page);

    auto *statusCard = createCard(container,
                                  quesail::trText(QStringLiteral("多租户容器状态")),
                                  quesail::trText(QStringLiteral("查询 V$DATABASE 判断当前实例是否为 CDB 架构")));
    auto *statusLayout = qobject_cast<QVBoxLayout *>(statusCard->layout());
    auto *statusRow = new QHBoxLayout();
    cdbStatusSummary_ = new QLabel(quesail::trText(QStringLiteral("尚未查询多租户状态，点击“刷新状态”或“刷新 PDB”获取")), statusCard);
    cdbStatusSummary_->setProperty("i18nSkip", true);
    cdbStatusSummary_->setWordWrap(true);
    statusRow->addWidget(cdbStatusSummary_, 1);
    auto *refreshPdbsBtn = new PushButton(quesail::trText(QStringLiteral("刷新 PDB")), statusCard);
    refreshPdbsBtn->setObjectName(QStringLiteral("oracleRefreshPdbsBtn"));
    connect(refreshPdbsBtn, &QPushButton::clicked, this, [this] { refreshPdbs(); });
    statusRow->addWidget(refreshPdbsBtn);
    statusLayout->addLayout(statusRow);
    page->addWidget(statusCard);

    auto *pdbCard = createCard(container,
                               quesail::trText(QStringLiteral("V$PDBS 可插拔数据库")),
                               quesail::trText(QStringLiteral("查看各 PDB 的打开模式、限制状态、容量与恢复状态并执行容器控制")));
    auto *pdbLayout = qobject_cast<QVBoxLayout *>(pdbCard->layout());

    pdbTable_ = createStyledTable(
        pdbCard,
        QStringList{
            QStringLiteral("CON_ID"),
            quesail::trText(QStringLiteral("PDB 名称")),
            quesail::trText(QStringLiteral("打开模式")),
            quesail::trText(QStringLiteral("限制状态")),
            quesail::trText(QStringLiteral("大小(MB)")),
            quesail::trText(QStringLiteral("恢复状态"))
        },
        QVector<int>{76, 160, 130, 88, 96, 110});
    pdbTable_->setObjectName(QStringLiteral("oraclePdbTable"));
    pdbTable_->setMinimumHeight(210);
    pdbLayout->addWidget(pdbTable_);

    auto *actionRow = new QHBoxLayout();
    actionRow->setSpacing(8);
    auto *switchBtn = new PushButton(quesail::trText(QStringLiteral("切换容器")), pdbCard);
    connect(switchBtn, &QPushButton::clicked, this, [this] { switchContainer(); });
    actionRow->addWidget(switchBtn);

    auto *openRwBtn = new PushButton(QStringLiteral("OPEN READ WRITE"), pdbCard);
    openRwBtn->setProperty("primary", true);
    connect(openRwBtn, &QPushButton::clicked, this, [this] {
        runPdbAction(OraclePdbAction::OpenReadWrite, false);
    });
    actionRow->addWidget(openRwBtn);

    auto *openRoBtn = new PushButton(QStringLiteral("OPEN READ ONLY"), pdbCard);
    connect(openRoBtn, &QPushButton::clicked, this, [this] {
        runPdbAction(OraclePdbAction::OpenReadOnly, false);
    });
    actionRow->addWidget(openRoBtn);

    auto *closeBtn = new PushButton(QStringLiteral("CLOSE IMMEDIATE"), pdbCard);
    connect(closeBtn, &QPushButton::clicked, this, [this] {
        runPdbAction(OraclePdbAction::CloseImmediate, true);
    });
    actionRow->addWidget(closeBtn);

    auto *saveStateBtn = new PushButton(QStringLiteral("SAVE STATE"), pdbCard);
    connect(saveStateBtn, &QPushButton::clicked, this, [this] {
        runPdbAction(OraclePdbAction::SaveState, false);
    });
    actionRow->addWidget(saveStateBtn);
    actionRow->addStretch(1);

    pdbLayout->addLayout(actionRow);
    page->addWidget(pdbCard);
    page->addStretch(1);
    return scroll;
}

QWidget *OracleToolsDialog::buildCatalogPage(QWidget *parent) {
    QWidget *container = nullptr;
    QVBoxLayout *page = nullptr;
    QWidget *scroll = wrapScrollPage(parent, &container, &page);

    auto *filterCard = createCard(container,
                                  quesail::trText(QStringLiteral("对象范围过滤")),
                                  quesail::trText(QStringLiteral("留空查询当前用户可见的全部 Schema 对象")));
    auto *filterLayout = qobject_cast<QVBoxLayout *>(filterCard->layout());
    auto *filterRow = new QHBoxLayout();
    auto *ownerLabel = new QLabel(quesail::trText(QStringLiteral("Owner Schema")), filterCard);
    filterRow->addWidget(ownerLabel);
    catalogOwnerInput_ = new TextInput(filterCard);
    catalogOwnerInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选，例如 HR 或 SYS")));
    filterRow->addWidget(catalogOwnerInput_, 1);
    auto *refreshAllBtn = new PushButton(quesail::trText(QStringLiteral("刷新全部")), filterCard);
    connect(refreshAllBtn, &QPushButton::clicked, this, [this] {
        refreshDbLinks();
    });
    filterRow->addWidget(refreshAllBtn);
    filterLayout->addLayout(filterRow);
    page->addWidget(filterCard);

    // Card 1: DB Links
    auto *dbLinkCard = createCard(container,
                                  QStringLiteral("DB Links"),
                                  quesail::trText(QStringLiteral("创建 SQL 始终使用 <PASSWORD> 占位符，绝不在日志或脚本中写入明文密码")));
    auto *dbLinkLayout = qobject_cast<QVBoxLayout *>(dbLinkCard->layout());
    dbLinkTable_ = createStyledTable(
        dbLinkCard,
        QStringList{
            quesail::trText(QStringLiteral("所有者")),
            quesail::trText(QStringLiteral("名称")),
            quesail::trText(QStringLiteral("用户名")),
            quesail::trText(QStringLiteral("连接串")),
            quesail::trText(QStringLiteral("创建时间"))
        },
        QVector<int>{110, 150, 110, 190, 140});
    dbLinkTable_->setMinimumHeight(140);
    dbLinkLayout->addWidget(dbLinkTable_);

    auto *dlForm = new QHBoxLayout();
    dlForm->setSpacing(8);
    dbLinkNameInput_ = new TextInput(dbLinkCard);
    dbLinkNameInput_->setPlaceholderText(quesail::trText(QStringLiteral("Link 名称")));
    dbLinkUserInput_ = new TextInput(dbLinkCard);
    dbLinkUserInput_->setPlaceholderText(quesail::trText(QStringLiteral("远端用户名")));
    dbLinkConnectInput_ = new TextInput(dbLinkCard);
    dbLinkConnectInput_->setPlaceholderText(quesail::trText(QStringLiteral("TNS / EasyConnect")));
    dbLinkPublicCheck_ = new CheckBox(QStringLiteral("PUBLIC"), dbLinkCard);
    dlForm->addWidget(dbLinkNameInput_, 1);
    dlForm->addWidget(dbLinkUserInput_, 1);
    dlForm->addWidget(dbLinkConnectInput_, 2);
    dlForm->addWidget(dbLinkPublicCheck_);
    dbLinkLayout->addLayout(dlForm);

    auto *dlBtns = new QHBoxLayout();
    dlBtns->setSpacing(8);
    auto *previewDlBtn = new PushButton(quesail::trText(QStringLiteral("预览创建 SQL")), dbLinkCard);
    previewDlBtn->setProperty("primary", true);
    connect(previewDlBtn, &QPushButton::clicked, this, [this] { previewCreateDbLink(); });
    dlBtns->addWidget(previewDlBtn);
    auto *dropDlBtn = new PushButton(quesail::trText(QStringLiteral("删除 DB Link")), dbLinkCard);
    connect(dropDlBtn, &QPushButton::clicked, this, [this] { dropSelectedDbLink(); });
    dlBtns->addWidget(dropDlBtn);
    auto *refreshDlBtn = new PushButton(quesail::trText(QStringLiteral("刷新 DB Links")), dbLinkCard);
    connect(refreshDlBtn, &QPushButton::clicked, this, [this] { refreshDbLinks(); });
    dlBtns->addWidget(refreshDlBtn);
    dlBtns->addStretch(1);
    dbLinkLayout->addLayout(dlBtns);
    page->addWidget(dbLinkCard);

    // Card 2: Directories
    auto *dirCard = createCard(container,
                               QStringLiteral("Directories"),
                               quesail::trText(QStringLiteral("管理 Oracle 服务器端目录对象（常用于 Data Pump 导入导出）")));
    auto *dirLayout = qobject_cast<QVBoxLayout *>(dirCard->layout());
    dirTable_ = createStyledTable(
        dirCard,
        QStringList{
            quesail::trText(QStringLiteral("所有者")),
            quesail::trText(QStringLiteral("目录名")),
            quesail::trText(QStringLiteral("操作系统路径"))
        },
        QVector<int>{120, 180, 320});
    dirTable_->setMinimumHeight(140);
    dirLayout->addWidget(dirTable_);

    auto *dirForm = new QHBoxLayout();
    dirForm->setSpacing(8);
    dirNameInput_ = new TextInput(dirCard);
    dirNameInput_->setPlaceholderText(quesail::trText(QStringLiteral("目录名，如 DATA_PUMP_DIR")));
    dirPathInput_ = new TextInput(dirCard);
    dirPathInput_->setPlaceholderText(quesail::trText(QStringLiteral("服务器路径，如 /u01/app/oracle/dpdump")));
    dirForm->addWidget(dirNameInput_, 1);
    dirForm->addWidget(dirPathInput_, 2);
    dirLayout->addLayout(dirForm);

    auto *dirBtns = new QHBoxLayout();
    dirBtns->setSpacing(8);
    auto *createDirBtn = new PushButton(quesail::trText(QStringLiteral("创建目录")), dirCard);
    createDirBtn->setProperty("primary", true);
    connect(createDirBtn, &QPushButton::clicked, this, [this] { createDirectory(); });
    dirBtns->addWidget(createDirBtn);
    auto *dropDirBtn = new PushButton(quesail::trText(QStringLiteral("删除目录")), dirCard);
    connect(dropDirBtn, &QPushButton::clicked, this, [this] { dropSelectedDirectory(); });
    dirBtns->addWidget(dropDirBtn);
    auto *refreshDirBtn = new PushButton(quesail::trText(QStringLiteral("刷新目录")), dirCard);
    connect(refreshDirBtn, &QPushButton::clicked, this, [this] { refreshDirectories(); });
    dirBtns->addWidget(refreshDirBtn);
    dirBtns->addStretch(1);
    dirLayout->addLayout(dirBtns);
    page->addWidget(dirCard);

    // Card 3: Materialized View Logs
    auto *mviewCard = createCard(container,
                                 quesail::trText(QStringLiteral("物化视图日志")),
                                 quesail::trText(QStringLiteral("查看 ALL_MVIEW_LOGS 中的主表增量日志配置")));
    auto *mviewLayout = qobject_cast<QVBoxLayout *>(mviewCard->layout());
    mviewLogTable_ = createStyledTable(
        mviewCard,
        QStringList{
            quesail::trText(QStringLiteral("日志所有者")),
            quesail::trText(QStringLiteral("主表")),
            quesail::trText(QStringLiteral("日志表")),
            QStringLiteral("ROWID"),
            quesail::trText(QStringLiteral("主键")),
            quesail::trText(QStringLiteral("过滤列"))
        },
        QVector<int>{110, 140, 160, 72, 72, 90});
    mviewLogTable_->setMinimumHeight(130);
    mviewLayout->addWidget(mviewLogTable_);
    auto *mviewBtns = new QHBoxLayout();
    auto *refreshMviewBtn = new PushButton(quesail::trText(QStringLiteral("刷新日志")), mviewCard);
    connect(refreshMviewBtn, &QPushButton::clicked, this, [this] { refreshMviewLogs(); });
    mviewBtns->addWidget(refreshMviewBtn);
    mviewBtns->addStretch(1);
    mviewLayout->addLayout(mviewBtns);
    page->addWidget(mviewCard);

    page->addStretch(1);
    return scroll;
}

QWidget *OracleToolsDialog::buildRecycleBinPage(QWidget *parent) {
    QWidget *container = nullptr;
    QVBoxLayout *page = nullptr;
    QWidget *scroll = wrapScrollPage(parent, &container, &page);

    auto *binCard = createCard(container,
                               QStringLiteral("USER_RECYCLEBIN"),
                               quesail::trText(QStringLiteral("查看当前用户回收站中的已删除表与索引对象")));
    auto *binLayout = qobject_cast<QVBoxLayout *>(binCard->layout());

    auto *topRow = new QHBoxLayout();
    topRow->addStretch(1);
    auto *refreshBtn = new PushButton(quesail::trText(QStringLiteral("刷新回收站")), binCard);
    connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshRecycleBin(); });
    topRow->addWidget(refreshBtn);
    binLayout->addLayout(topRow);

    recycleTable_ = createStyledTable(
        binCard,
        QStringList{
            quesail::trText(QStringLiteral("回收站对象名")),
            quesail::trText(QStringLiteral("原始名称")),
            quesail::trText(QStringLiteral("类型")),
            quesail::trText(QStringLiteral("操作")),
            quesail::trText(QStringLiteral("删除时间")),
            quesail::trText(QStringLiteral("可恢复")),
            quesail::trText(QStringLiteral("占用块"))
        },
        QVector<int>{190, 130, 76, 68, 138, 68, 76});
    recycleTable_->setMinimumHeight(230);
    binLayout->addWidget(recycleTable_);
    page->addWidget(binCard);

    auto *actionCard = createCard(container,
                                  quesail::trText(QStringLiteral("闪回与清除操作")),
                                  quesail::trText(QStringLiteral("清除操作不可逆，执行前会弹出确认对话框展示实际 SQL")));
    auto *actionLayout = qobject_cast<QVBoxLayout *>(actionCard->layout());
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    renameToInput_ = new TextInput(actionCard);
    renameToInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选，恢复后重命名为新表名")));
    form->addRow(quesail::trText(QStringLiteral("恢复后重命名")), renameToInput_);
    dbaRecycleCheck_ = new CheckBox(quesail::trText(QStringLiteral("清空时针对 DBA_RECYCLEBIN（需 SYSDBA/DBA 权限）")), actionCard);
    form->addRow(QString(), dbaRecycleCheck_);
    actionLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *flashbackBtn = new PushButton(quesail::trText(QStringLiteral("闪回恢复")), actionCard);
    flashbackBtn->setProperty("primary", true);
    connect(flashbackBtn, &QPushButton::clicked, this, [this] { flashbackSelectedObject(); });
    btnRow->addWidget(flashbackBtn);

    auto *purgeObjBtn = new PushButton(quesail::trText(QStringLiteral("彻底清除对象")), actionCard);
    connect(purgeObjBtn, &QPushButton::clicked, this, [this] { purgeSelectedObject(); });
    btnRow->addWidget(purgeObjBtn);

    auto *purgeBinBtn = new PushButton(quesail::trText(QStringLiteral("清空回收站")), actionCard);
    connect(purgeBinBtn, &QPushButton::clicked, this, [this] { purgeEntireRecycleBin(); });
    btnRow->addWidget(purgeBinBtn);
    btnRow->addStretch(1);
    actionLayout->addLayout(btnRow);

    page->addWidget(actionCard);
    page->addStretch(1);
    return scroll;
}

QWidget *OracleToolsDialog::buildDiagnosticsPage(QWidget *parent) {
    QWidget *container = nullptr;
    QVBoxLayout *page = nullptr;
    QWidget *scroll = wrapScrollPage(parent, &container, &page);

    // Card 1: Top SQL (V$SQL)
    auto *topSqlCard = createCard(container,
                                  quesail::trText(QStringLiteral("V$SQL Top SQL 诊断")),
                                  quesail::trText(QStringLiteral("按耗时、CPU、逻辑读或物理读排行，支持调用 DBMS_XPLAN.DISPLAY_CURSOR")));
    auto *topSqlLayout = qobject_cast<QVBoxLayout *>(topSqlCard->layout());

    auto *ctlRow = new QHBoxLayout();
    ctlRow->setSpacing(8);
    ctlRow->addWidget(new QLabel(quesail::trText(QStringLiteral("排序指标")), topSqlCard));
    topSqlSortSelect_ = new Select(topSqlCard);
    topSqlSortSelect_->setSearchMode(Select::SearchMode::Never);
    topSqlSortSelect_->addItem(quesail::trText(QStringLiteral("耗时")), QStringLiteral("elapsed"));
    topSqlSortSelect_->addItem(QStringLiteral("CPU"), QStringLiteral("cpu"));
    topSqlSortSelect_->addItem(quesail::trText(QStringLiteral("逻辑读")), QStringLiteral("buffer_gets"));
    topSqlSortSelect_->addItem(quesail::trText(QStringLiteral("物理读")), QStringLiteral("disk_reads"));
    ctlRow->addWidget(topSqlSortSelect_);

    ctlRow->addWidget(new QLabel(quesail::trText(QStringLiteral("返回条数")), topSqlCard));
    topSqlLimitSpin_ = new NumberInput(topSqlCard);
    topSqlLimitSpin_->setRange(1, 200);
    topSqlLimitSpin_->setValue(50);
    ctlRow->addWidget(topSqlLimitSpin_);

    auto *refreshSqlBtn = new PushButton(quesail::trText(QStringLiteral("刷新 Top SQL")), topSqlCard);
    connect(refreshSqlBtn, &QPushButton::clicked, this, [this] { refreshTopSql(); });
    ctlRow->addWidget(refreshSqlBtn);
    ctlRow->addStretch(1);
    topSqlLayout->addLayout(ctlRow);

    topSqlTable_ = createStyledTable(
        topSqlCard,
        QStringList{
            QStringLiteral("SQL_ID"),
            quesail::trText(QStringLiteral("子游标")),
            quesail::trText(QStringLiteral("执行次数")),
            quesail::trText(QStringLiteral("耗时(ms)")),
            QStringLiteral("CPU(ms)"),
            quesail::trText(QStringLiteral("逻辑读")),
            quesail::trText(QStringLiteral("物理读")),
            QStringLiteral("Schema"),
            quesail::trText(QStringLiteral("SQL 摘要"))
        },
        QVector<int>{108, 60, 74, 86, 80, 82, 82, 92, 220});
    topSqlTable_->setMinimumHeight(180);
    topSqlLayout->addWidget(topSqlTable_);

    auto *xplanRow = new QHBoxLayout();
    auto *xplanBtn = new PushButton(quesail::trText(QStringLiteral("查看执行计划 (DBMS_XPLAN)")), topSqlCard);
    connect(xplanBtn, &QPushButton::clicked, this, [this] { showSelectedDisplayCursor(); });
    xplanRow->addWidget(xplanBtn);
    xplanRow->addStretch(1);
    topSqlLayout->addLayout(xplanRow);
    page->addWidget(topSqlCard);

    // Card 2: Data Pump Wizard
    auto *dpCard = createCard(container,
                              quesail::trText(QStringLiteral("Data Pump 向导 (expdp / impdp)")),
                              quesail::trText(QStringLiteral("离线生成安全的 .par 参数文件与脱敏命令行，不包含任何明文密码")));
    auto *dpLayout = qobject_cast<QVBoxLayout *>(dpCard->layout());

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    dpModeSelect_ = new Select(dpCard);
    dpModeSelect_->setObjectName(QStringLiteral("oracleDpModeSelect"));
    dpModeSelect_->setSearchMode(Select::SearchMode::Never);
    dpModeSelect_->addItem(quesail::trText(QStringLiteral("导出 (expdp)")), false);
    dpModeSelect_->addItem(quesail::trText(QStringLiteral("导入 (impdp)")), true);
    form->addRow(quesail::trText(QStringLiteral("任务模式")), dpModeSelect_);

    dpDirInput_ = new TextInput(dpCard);
    dpDirInput_->setObjectName(QStringLiteral("oracleDpDirInput"));
    dpDirInput_->setText(QStringLiteral("DATA_PUMP_DIR"));
    form->addRow(QStringLiteral("DIRECTORY"), dpDirInput_);

    dpDumpInput_ = new TextInput(dpCard);
    dpDumpInput_->setObjectName(QStringLiteral("oracleDpDumpInput"));
    dpDumpInput_->setText(QStringLiteral("export_%U.dmp"));
    form->addRow(QStringLiteral("DUMPFILE"), dpDumpInput_);

    dpLogInput_ = new TextInput(dpCard);
    dpLogInput_->setObjectName(QStringLiteral("oracleDpLogInput"));
    dpLogInput_->setText(QStringLiteral("export.log"));
    form->addRow(QStringLiteral("LOGFILE"), dpLogInput_);

    dpSchemasInput_ = new TextInput(dpCard);
    dpSchemasInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选，多个以逗号分隔，如 HR,OE")));
    form->addRow(QStringLiteral("SCHEMAS"), dpSchemasInput_);

    dpTablesInput_ = new TextInput(dpCard);
    dpTablesInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选，多个以逗号分隔，如 HR.EMPLOYEES")));
    form->addRow(QStringLiteral("TABLES"), dpTablesInput_);

    dpRemapSchemaInput_ = new TextInput(dpCard);
    dpRemapSchemaInput_->setPlaceholderText(quesail::trText(QStringLiteral("仅 impdp 使用，例如 HR:HR_DEV")));
    form->addRow(QStringLiteral("REMAP_SCHEMA"), dpRemapSchemaInput_);

    dpTableExistsSelect_ = new Select(dpCard);
    dpTableExistsSelect_->setSearchMode(Select::SearchMode::Never);
    dpTableExistsSelect_->addItem(quesail::trText(QStringLiteral("默认")), QString());
    dpTableExistsSelect_->addItem(QStringLiteral("SKIP"), QStringLiteral("SKIP"));
    dpTableExistsSelect_->addItem(QStringLiteral("APPEND"), QStringLiteral("APPEND"));
    dpTableExistsSelect_->addItem(QStringLiteral("TRUNCATE"), QStringLiteral("TRUNCATE"));
    dpTableExistsSelect_->addItem(QStringLiteral("REPLACE"), QStringLiteral("REPLACE"));
    form->addRow(QStringLiteral("TABLE_EXISTS_ACTION"), dpTableExistsSelect_);

    auto *parRow = new QHBoxLayout();
    parRow->setSpacing(12);
    dpParallelSpin_ = new NumberInput(dpCard);
    dpParallelSpin_->setRange(1, 64);
    dpParallelSpin_->setValue(2);
    parRow->addWidget(dpParallelSpin_);
    dpCompressCheck_ = new CheckBox(QStringLiteral("COMPRESSION=ALL"), dpCard);
    dpCompressCheck_->setChecked(true);
    parRow->addWidget(dpCompressCheck_);
    parRow->addStretch(1);
    form->addRow(QStringLiteral("PARALLEL"), parRow);

    dpParPathInput_ = new TextInput(dpCard);
    dpParPathInput_->setText(QStringLiteral("/tmp/quesail_datapump.par"));
    form->addRow(quesail::trText(QStringLiteral("参数文件路径")), dpParPathInput_);

    dpLayout->addLayout(form);

    auto syncModeControls = [this] {
        const bool isImport = dpModeSelect_->currentData().toBool();
        dpRemapSchemaInput_->setEnabled(isImport);
        dpTableExistsSelect_->setEnabled(isImport);
        dpCompressCheck_->setEnabled(!isImport);
    };
    connect(dpModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [syncModeControls](int) { syncModeControls(); });
    syncModeControls();

    auto *dpBtns = new QHBoxLayout();
    dpBtns->setSpacing(8);
    auto *genParBtn = new PushButton(quesail::trText(QStringLiteral("生成 .par 参数文件")), dpCard);
    genParBtn->setObjectName(QStringLiteral("oracleDpGenerateParBtn"));
    genParBtn->setProperty("primary", true);
    connect(genParBtn, &QPushButton::clicked, this, [this] { generateDataPumpParFile(); });
    dpBtns->addWidget(genParBtn);

    auto *genCmdBtn = new PushButton(quesail::trText(QStringLiteral("生成命令行")), dpCard);
    genCmdBtn->setObjectName(QStringLiteral("oracleDpGenerateCmdBtn"));
    connect(genCmdBtn, &QPushButton::clicked, this, [this] { generateDataPumpCommand(); });
    dpBtns->addWidget(genCmdBtn);
    dpBtns->addStretch(1);
    dpLayout->addLayout(dpBtns);

    page->addWidget(dpCard);
    page->addStretch(1);
    return scroll;
}

QWidget *OracleToolsDialog::buildConsoleCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    quesail::ui::styleCardPanel(card);
    cards_.append(card);

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(8);

    auto *headerRow = new QHBoxLayout();
    auto *label = new QLabel(quesail::trText(QStringLiteral("执行日志与 SQL 预览")), card);
    quesail::ui::applyRelativeFont(label, 0, true);
    headerRow->addWidget(label);
    headerRow->addStretch(1);

    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制")), card);
    connect(copyBtn, &QPushButton::clicked, this, [this] {
        if (console_ && !console_->toPlainText().isEmpty()) {
            QApplication::clipboard()->setText(console_->toPlainText());
            setStatus(quesail::trText(QStringLiteral("已复制到剪贴板")), QStringLiteral("success"));
        }
    });
    headerRow->addWidget(copyBtn);

    auto *clearBtn = new PushButton(quesail::trText(QStringLiteral("清空")), card);
    connect(clearBtn, &QPushButton::clicked, this, [this] {
        if (console_)
            console_->clear();
    });
    headerRow->addWidget(clearBtn);
    layout->addLayout(headerRow);

    console_ = new MultiLineInput(card);
    console_->setObjectName(QStringLiteral("oracleConsole"));
    console_->setReadOnly(true);
    console_->setProperty("i18nSkip", true);
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setStyleHint(QFont::Monospace);
    console_->setFont(mono);
    console_->setPlaceholderText(quesail::trText(QStringLiteral("SQL 预览、DBMS_XPLAN 执行计划、Data Pump .par 参数文件与操作日志将显示在这里")));
    layout->addWidget(console_, 1);

    return card;
}

QWidget *OracleToolsDialog::buildFooterBar(QWidget *parent) {
    auto *bar = new QWidget(parent);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), bar);
    statusLabel_->setObjectName(QStringLiteral("oracleStatusLabel"));
    layout->addWidget(statusLabel_, 1);

    cancelBtn_ = new PushButton(quesail::trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &QPushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), bar);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn_);

    return bar;
}

void OracleToolsDialog::refreshThemeStyles() {
    for (int i = 0; i < int(cards_.size()); ++i) {
        if (cards_.at(i))
            quesail::ui::styleCardPanel(cards_.at(i));
    }
    if (cdbBadge_) {
        if (!statusLoaded_) {
            cdbBadge_->setText(quesail::trText(QStringLiteral("未检测")));
            cdbBadge_->setProperty("badgeKind", QStringLiteral("default"));
        } else if (cdbInfo_.isCdb) {
            cdbBadge_->setText(QStringLiteral("CDB"));
            cdbBadge_->setProperty("badgeKind", QStringLiteral("success"));
        } else {
            cdbBadge_->setText(quesail::trText(QStringLiteral("非 CDB")));
            cdbBadge_->setProperty("badgeKind", QStringLiteral("warning"));
        }
        cdbBadge_->style()->unpolish(cdbBadge_);
        cdbBadge_->style()->polish(cdbBadge_);
    }
    if (opsPage_) opsPage_->refreshThemeStyles();
}

void OracleToolsDialog::appendLog(const QString &text) {
    if (!console_)
        return;
    console_->appendPlainText(text);
}

void OracleToolsDialog::setStatus(const QString &text, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(text);
    quesail::ui::setStatusLabelTone(statusLabel_, tone);
}

void OracleToolsDialog::setBusy(bool busy, const QString &statusText) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    if (refreshStatusBtn_)
        refreshStatusBtn_->setEnabled(!busy);
    if (!statusText.isEmpty())
        setStatus(statusText, busy ? QStringLiteral("info") : QString());
}

void OracleToolsDialog::cancelActiveTask() {
    if (opsPage_) opsPage_->cancelActiveTask();
    if (activeCancel_)
        activeCancel_->store(true);
    if (busy_)
        setStatus(quesail::trText(QStringLiteral("正在取消当前任务")), QStringLiteral("warning"));
}

void OracleToolsDialog::startAsyncTask(const QString &title,
                                       std::function<void(const Cancellation &)> work,
                                       std::function<void()> onSuccess) {
    if (busy_) {
        setStatus(quesail::trText(QStringLiteral("已有任务正在执行，请稍候或先取消")), QStringLiteral("warning"));
        return;
    }
    if (activeThread_) {
        if (activeThread_->isFinished()) {
            delete activeThread_;
            activeThread_ = nullptr;
        } else {
            return;
        }
    }

    activeCancel_ = cancellation();
    const Cancellation token = activeCancel_;
    setBusy(true, quesail::trText(QStringLiteral("正在执行：%1")).arg(title));

    QPointer<OracleToolsDialog> self(this);
    auto *thread = QThread::create([self, token, title, work = std::move(work), onSuccess = std::move(onSuccess)]() mutable {
        QString errorText;
        bool cancelled = false;
        try {
            if (token->load()) {
                cancelled = true;
            } else {
                work(token);
                if (token->load())
                    cancelled = true;
            }
        } catch (const std::exception &e) {
            errorText = QString::fromUtf8(e.what());
        } catch (...) {
            errorText = quesail::trText(QStringLiteral("执行任务时发生未知异常"));
        }

        if (!self)
            return;
        QMetaObject::invokeMethod(
            self.data(),
            [self, title, errorText, cancelled, onSuccess = std::move(onSuccess)]() mutable {
                if (!self)
                    return;
                if (self->activeThread_) {
                    self->activeThread_->wait(200);
                    self->activeThread_->deleteLater();
                    self->activeThread_ = nullptr;
                }
                self->activeCancel_.reset();
                self->setBusy(false);
                if (cancelled) {
                    self->setStatus(quesail::trText(QStringLiteral("任务已取消：%1")).arg(title),
                                    QStringLiteral("warning"));
                    return;
                }
                if (!errorText.isEmpty()) {
                    self->appendLog(quesail::trText(QStringLiteral("[错误] %1：%2")).arg(title, errorText));
                    self->setStatus(quesail::trText(QStringLiteral("失败：%1")).arg(errorText),
                                    QStringLiteral("error"));
                    return;
                }
                if (onSuccess)
                    onSuccess();
                self->setStatus(quesail::trText(QStringLiteral("完成：%1")).arg(title),
                                QStringLiteral("success"));
            },
            Qt::QueuedConnection);
    });
    activeThread_ = thread;
    thread->start();
}

void OracleToolsDialog::refreshStatusOverview() {
    const ConnectionProfile profile = profile_;
    auto infoOut = std::make_shared<OracleCdbInfo>();
    auto pdbsOut = std::make_shared<QVector<OraclePdbEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("刷新 CDB/PDB 状态")),
        [profile, infoOut, pdbsOut](const Cancellation &cancel) {
            *infoOut = fetchOracleCdbInfo(profile, cancel);
            if (infoOut->isCdb && !cancel->load()) {
                *pdbsOut = fetchOraclePdbs(profile, cancel);
            }
        },
        [this, infoOut, pdbsOut] {
            statusLoaded_ = true;
            cdbInfo_ = *infoOut;
            refreshThemeStyles();
            const QString archText = cdbInfo_.isCdb
                                         ? quesail::trText(QStringLiteral("CDB 多租户实例"))
                                         : quesail::trText(QStringLiteral("非 CDB 传统实例"));
            cdbStatusSummary_->setText(
                quesail::trText(QStringLiteral("架构：%1  |  实例名：%2  |  打开模式：%3"))
                    .arg(archText, cdbInfo_.name, cdbInfo_.openMode));

            pdbs_ = *pdbsOut;
            pdbTable_->setRowCount(int(pdbs_.size()));
            for (int i = 0; i < int(pdbs_.size()); ++i) {
                const auto &e = pdbs_.at(i);
                pdbTable_->setItem(i, 0, makeNumericItem(e.conId));
                pdbTable_->setItem(i, 1, makeTextItem(e.name));
                pdbTable_->setItem(i, 2, makeTextItem(e.openMode));
                pdbTable_->setItem(i, 3, makeTextItem(e.restricted));
                pdbTable_->setItem(i, 4, makeNumericItem(e.totalSizeMb));
                pdbTable_->setItem(i, 5, makeTextItem(e.recoveryStatus));
            }
            appendLog(quesail::trText(QStringLiteral("已刷新实例状态：%1（PDB 数量：%2）"))
                          .arg(cdbInfo_.name)
                          .arg(int(pdbs_.size())));
        });
}

void OracleToolsDialog::refreshPdbs() {
    const ConnectionProfile profile = profile_;
    auto pdbsOut = std::make_shared<QVector<OraclePdbEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("刷新 V$PDBS")),
        [profile, pdbsOut](const Cancellation &cancel) {
            *pdbsOut = fetchOraclePdbs(profile, cancel);
        },
        [this, pdbsOut] {
            pdbs_ = *pdbsOut;
            pdbTable_->setRowCount(int(pdbs_.size()));
            for (int i = 0; i < int(pdbs_.size()); ++i) {
                const auto &e = pdbs_.at(i);
                pdbTable_->setItem(i, 0, makeNumericItem(e.conId));
                pdbTable_->setItem(i, 1, makeTextItem(e.name));
                pdbTable_->setItem(i, 2, makeTextItem(e.openMode));
                pdbTable_->setItem(i, 3, makeTextItem(e.restricted));
                pdbTable_->setItem(i, 4, makeNumericItem(e.totalSizeMb));
                pdbTable_->setItem(i, 5, makeTextItem(e.recoveryStatus));
            }
            appendLog(quesail::trText(QStringLiteral("已加载 %1 个 PDB 条目")).arg(int(pdbs_.size())));
        });
}

void OracleToolsDialog::runPdbAction(OraclePdbAction action, bool requireConfirm) {
    const int row = pdbTable_->currentRow();
    if (row < 0 || row >= int(pdbs_.size())) {
        setStatus(quesail::trText(QStringLiteral("请先在 V$PDBS 列表中选择一个 PDB")), QStringLiteral("warning"));
        return;
    }
    const QString pdbName = pdbs_.at(row).name;
    QString sql;
    try {
        sql = buildOraclePdbActionSql(pdbName, action);
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    if (requireConfirm) {
        const auto ans = QMessageBox::question(
            this,
            quesail::trText(QStringLiteral("确认 PDB 操作")),
            quesail::trText(QStringLiteral("即将执行以下高风险语句，是否继续？\n\n%1")).arg(sql),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (ans != QMessageBox::Yes)
            return;
    }
    appendLog(quesail::trText(QStringLiteral("-- 执行 PDB 操作\n%1;")).arg(sql));
    const ConnectionProfile profile = profile_;
    startAsyncTask(
        quesail::trText(QStringLiteral("PDB 操作：%1")).arg(pdbName),
        [profile, sql](const Cancellation &cancel) {
            executeOracleDbaSql(profile, sql, cancel);
        },
        [this] { refreshPdbs(); });
}

void OracleToolsDialog::switchContainer() {
    const int row = pdbTable_->currentRow();
    if (row < 0 || row >= int(pdbs_.size())) {
        setStatus(quesail::trText(QStringLiteral("请先选择一个目标容器 PDB")), QStringLiteral("warning"));
        return;
    }
    try {
        const QString sql = buildOracleSetContainerSql(pdbs_.at(row).name);
        appendLog(quesail::trText(QStringLiteral("-- 切换容器 SQL 预览（会话级语句，请在查询窗口执行）\n%1;")).arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成切换容器 SQL：%1")).arg(pdbs_.at(row).name),
                  QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
    }
}

void OracleToolsDialog::refreshDbLinks() {
    const ConnectionProfile profile = profile_;
    const QString owner = catalogOwnerInput_ ? catalogOwnerInput_->text().trimmed() : QString();
    auto linksOut = std::make_shared<QVector<OracleDbLinkEntry>>();
    auto dirsOut = std::make_shared<QVector<OracleDirectoryEntry>>();
    auto mviewsOut = std::make_shared<QVector<OracleMviewLogEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("刷新企业目录对象")),
        [profile, owner, linksOut, dirsOut, mviewsOut](const Cancellation &cancel) {
            *linksOut = fetchOracleDbLinks(profile, owner, cancel);
            if (!cancel->load())
                *dirsOut = fetchOracleDirectories(profile, owner, cancel);
            if (!cancel->load())
                *mviewsOut = fetchOracleMviewLogs(profile, owner, cancel);
        },
        [this, linksOut, dirsOut, mviewsOut] {
            dbLinks_ = *linksOut;
            dbLinkTable_->setRowCount(int(dbLinks_.size()));
            for (int i = 0; i < int(dbLinks_.size()); ++i) {
                const auto &e = dbLinks_.at(i);
                dbLinkTable_->setItem(i, 0, makeTextItem(e.owner));
                dbLinkTable_->setItem(i, 1, makeTextItem(e.name));
                dbLinkTable_->setItem(i, 2, makeTextItem(e.username));
                dbLinkTable_->setItem(i, 3, makeTextItem(e.host));
                dbLinkTable_->setItem(i, 4, makeTextItem(e.created));
            }
            directories_ = *dirsOut;
            dirTable_->setRowCount(int(directories_.size()));
            for (int i = 0; i < int(directories_.size()); ++i) {
                const auto &e = directories_.at(i);
                dirTable_->setItem(i, 0, makeTextItem(e.owner));
                dirTable_->setItem(i, 1, makeTextItem(e.name));
                dirTable_->setItem(i, 2, makeTextItem(e.path));
            }
            mviewLogs_ = *mviewsOut;
            mviewLogTable_->setRowCount(int(mviewLogs_.size()));
            for (int i = 0; i < int(mviewLogs_.size()); ++i) {
                const auto &e = mviewLogs_.at(i);
                mviewLogTable_->setItem(i, 0, makeTextItem(e.logOwner));
                mviewLogTable_->setItem(i, 1, makeTextItem(e.master));
                mviewLogTable_->setItem(i, 2, makeTextItem(e.logTable));
                mviewLogTable_->setItem(i, 3, makeTextItem(e.rowIds));
                mviewLogTable_->setItem(i, 4, makeTextItem(e.primaryKey));
                mviewLogTable_->setItem(i, 5, makeTextItem(e.filterColumns));
            }
            appendLog(quesail::trText(QStringLiteral("已刷新：DB Links %1 个，Directories %2 个，物化视图日志 %3 个"))
                          .arg(int(dbLinks_.size()))
                          .arg(int(directories_.size()))
                          .arg(int(mviewLogs_.size())));
        });
}

void OracleToolsDialog::previewCreateDbLink() {
    try {
        const QString sql = buildOracleCreateDbLinkSql(dbLinkNameInput_->text(),
                                                       dbLinkUserInput_->text(),
                                                       dbLinkConnectInput_->text(),
                                                       dbLinkPublicCheck_->isChecked());
        appendLog(quesail::trText(QStringLiteral("-- 创建 DB Link SQL 预览（请将 <PASSWORD> 替换为真实密码后在安全会话执行）\n%1;"))
                      .arg(sql));
        setStatus(quesail::trText(QStringLiteral("已生成创建 DB Link SQL 预览")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
    }
}

void OracleToolsDialog::dropSelectedDbLink() {
    const int row = dbLinkTable_->currentRow();
    if (row < 0 || row >= int(dbLinks_.size())) {
        setStatus(quesail::trText(QStringLiteral("请先选择一个 DB Link")), QStringLiteral("warning"));
        return;
    }
    const auto &entry = dbLinks_.at(row);
    const bool isPublic = entry.owner.compare(QStringLiteral("PUBLIC"), Qt::CaseInsensitive) == 0;
    QString sql;
    try {
        sql = buildOracleDropDbLinkSql(entry.name, isPublic);
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    const auto ans = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认删除 DB Link")),
        quesail::trText(QStringLiteral("即将删除 DB Link，是否执行以下 SQL？\n\n%1")).arg(sql),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;
    appendLog(sql + QLatin1Char(';'));
    const ConnectionProfile profile = profile_;
    startAsyncTask(
        quesail::trText(QStringLiteral("删除 DB Link：%1")).arg(entry.name),
        [profile, sql](const Cancellation &cancel) { executeOracleDbaSql(profile, sql, cancel); },
        [this] { refreshDbLinks(); });
}

void OracleToolsDialog::refreshDirectories() {
    const ConnectionProfile profile = profile_;
    const QString owner = catalogOwnerInput_ ? catalogOwnerInput_->text().trimmed() : QString();
    auto dirsOut = std::make_shared<QVector<OracleDirectoryEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("刷新 Directories")),
        [profile, owner, dirsOut](const Cancellation &cancel) {
            *dirsOut = fetchOracleDirectories(profile, owner, cancel);
        },
        [this, dirsOut] {
            directories_ = *dirsOut;
            dirTable_->setRowCount(int(directories_.size()));
            for (int i = 0; i < int(directories_.size()); ++i) {
                const auto &e = directories_.at(i);
                dirTable_->setItem(i, 0, makeTextItem(e.owner));
                dirTable_->setItem(i, 1, makeTextItem(e.name));
                dirTable_->setItem(i, 2, makeTextItem(e.path));
            }
            appendLog(quesail::trText(QStringLiteral("已加载 %1 个 Directory")).arg(int(directories_.size())));
        });
}

void OracleToolsDialog::createDirectory() {
    QString sql;
    try {
        sql = buildOracleCreateDirectorySql(dirNameInput_->text(), dirPathInput_->text());
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    appendLog(sql + QLatin1Char(';'));
    const ConnectionProfile profile = profile_;
    startAsyncTask(
        quesail::trText(QStringLiteral("创建 Directory")),
        [profile, sql](const Cancellation &cancel) { executeOracleDbaSql(profile, sql, cancel); },
        [this] { refreshDirectories(); });
}

void OracleToolsDialog::dropSelectedDirectory() {
    const int row = dirTable_->currentRow();
    if (row < 0 || row >= int(directories_.size())) {
        setStatus(quesail::trText(QStringLiteral("请先选择一个 Directory")), QStringLiteral("warning"));
        return;
    }
    const auto &entry = directories_.at(row);
    QString sql;
    try {
        sql = buildOracleDropDirectorySql(entry.name);
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    const auto ans = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认删除 Directory")),
        quesail::trText(QStringLiteral("即将删除目录对象，是否执行以下 SQL？\n\n%1")).arg(sql),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;
    appendLog(sql + QLatin1Char(';'));
    const ConnectionProfile profile = profile_;
    startAsyncTask(
        quesail::trText(QStringLiteral("删除 Directory：%1")).arg(entry.name),
        [profile, sql](const Cancellation &cancel) { executeOracleDbaSql(profile, sql, cancel); },
        [this] { refreshDirectories(); });
}

void OracleToolsDialog::refreshMviewLogs() {
    const ConnectionProfile profile = profile_;
    const QString owner = catalogOwnerInput_ ? catalogOwnerInput_->text().trimmed() : QString();
    auto logsOut = std::make_shared<QVector<OracleMviewLogEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("刷新物化视图日志")),
        [profile, owner, logsOut](const Cancellation &cancel) {
            *logsOut = fetchOracleMviewLogs(profile, owner, cancel);
        },
        [this, logsOut] {
            mviewLogs_ = *logsOut;
            mviewLogTable_->setRowCount(int(mviewLogs_.size()));
            for (int i = 0; i < int(mviewLogs_.size()); ++i) {
                const auto &e = mviewLogs_.at(i);
                mviewLogTable_->setItem(i, 0, makeTextItem(e.logOwner));
                mviewLogTable_->setItem(i, 1, makeTextItem(e.master));
                mviewLogTable_->setItem(i, 2, makeTextItem(e.logTable));
                mviewLogTable_->setItem(i, 3, makeTextItem(e.rowIds));
                mviewLogTable_->setItem(i, 4, makeTextItem(e.primaryKey));
                mviewLogTable_->setItem(i, 5, makeTextItem(e.filterColumns));
            }
            appendLog(quesail::trText(QStringLiteral("已加载 %1 条物化视图日志")).arg(int(mviewLogs_.size())));
        });
}

void OracleToolsDialog::refreshRecycleBin() {
    const ConnectionProfile profile = profile_;
    auto out = std::make_shared<QVector<OracleRecycleBinEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("刷新回收站")),
        [profile, out](const Cancellation &cancel) { *out = fetchOracleRecycleBin(profile, cancel); },
        [this, out] {
            recycleEntries_ = *out;
            recycleTable_->setRowCount(int(recycleEntries_.size()));
            for (int i = 0; i < int(recycleEntries_.size()); ++i) {
                const auto &e = recycleEntries_.at(i);
                recycleTable_->setItem(i, 0, makeTextItem(e.objectName));
                recycleTable_->setItem(i, 1, makeTextItem(e.originalName));
                recycleTable_->setItem(i, 2, makeTextItem(e.type));
                recycleTable_->setItem(i, 3, makeTextItem(e.operation));
                recycleTable_->setItem(i, 4, makeTextItem(e.dropTime));
                recycleTable_->setItem(i, 5, makeTextItem(e.canUndrop));
                recycleTable_->setItem(i, 6, makeNumericItem(e.spaceBlocks));
            }
            appendLog(quesail::trText(QStringLiteral("回收站中共有 %1 个对象")).arg(int(recycleEntries_.size())));
        });
}

void OracleToolsDialog::flashbackSelectedObject() {
    const int row = recycleTable_->currentRow();
    if (row < 0 || row >= int(recycleEntries_.size())) {
        setStatus(quesail::trText(QStringLiteral("请先选择一个回收站对象")), QStringLiteral("warning"));
        return;
    }
    const auto &entry = recycleEntries_.at(row);
    QString sql;
    try {
        sql = buildOracleFlashbackDropSql(entry.objectName, renameToInput_->text());
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    appendLog(sql + QLatin1Char(';'));
    const ConnectionProfile profile = profile_;
    startAsyncTask(
        quesail::trText(QStringLiteral("闪回恢复：%1")).arg(entry.originalName),
        [profile, sql](const Cancellation &cancel) { executeOracleDbaSql(profile, sql, cancel); },
        [this] { refreshRecycleBin(); });
}

void OracleToolsDialog::purgeSelectedObject() {
    const int row = recycleTable_->currentRow();
    if (row < 0 || row >= int(recycleEntries_.size())) {
        setStatus(quesail::trText(QStringLiteral("请先选择一个回收站对象")), QStringLiteral("warning"));
        return;
    }
    const auto &entry = recycleEntries_.at(row);
    QString sql;
    try {
        sql = buildOraclePurgeObjectSql(entry.objectName, entry.type);
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    const auto ans = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认彻底清除对象")),
        quesail::trText(QStringLiteral("此操作不可逆，是否执行以下 SQL？\n\n%1")).arg(sql),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;
    appendLog(sql + QLatin1Char(';'));
    const ConnectionProfile profile = profile_;
    startAsyncTask(
        quesail::trText(QStringLiteral("清除对象：%1")).arg(entry.originalName),
        [profile, sql](const Cancellation &cancel) { executeOracleDbaSql(profile, sql, cancel); },
        [this] { refreshRecycleBin(); });
}

void OracleToolsDialog::purgeEntireRecycleBin() {
    const QString sql = buildOraclePurgeRecycleBinSql(dbaRecycleCheck_->isChecked());
    const auto ans = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认清空回收站")),
        quesail::trText(QStringLiteral("清空回收站不可逆，是否执行以下 SQL？\n\n%1")).arg(sql),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;
    appendLog(sql + QLatin1Char(';'));
    const ConnectionProfile profile = profile_;
    startAsyncTask(
        quesail::trText(QStringLiteral("清空回收站")),
        [profile, sql](const Cancellation &cancel) { executeOracleDbaSql(profile, sql, cancel); },
        [this] { refreshRecycleBin(); });
}

void OracleToolsDialog::refreshTopSql() {
    const ConnectionProfile profile = profile_;
    const int limit = topSqlLimitSpin_->value();
    const QString sortBy = topSqlSortSelect_->currentData().toString();
    auto out = std::make_shared<QVector<OracleTopSqlEntry>>();
    startAsyncTask(
        quesail::trText(QStringLiteral("刷新 Top SQL")),
        [profile, limit, sortBy, out](const Cancellation &cancel) {
            *out = fetchOracleTopSql(profile, limit, sortBy, cancel);
        },
        [this, out] {
            topSqlEntries_ = *out;
            topSqlTable_->setRowCount(int(topSqlEntries_.size()));
            for (int i = 0; i < int(topSqlEntries_.size()); ++i) {
                const auto &e = topSqlEntries_.at(i);
                topSqlTable_->setItem(i, 0, makeTextItem(e.sqlId));
                topSqlTable_->setItem(i, 1, makeNumericItem(e.childNumber));
                topSqlTable_->setItem(i, 2, makeNumericItem(e.executions));
                topSqlTable_->setItem(i, 3, makeDoubleItem(e.elapsedMs));
                topSqlTable_->setItem(i, 4, makeDoubleItem(e.cpuMs));
                topSqlTable_->setItem(i, 5, makeNumericItem(e.bufferGets));
                topSqlTable_->setItem(i, 6, makeNumericItem(e.diskReads));
                topSqlTable_->setItem(i, 7, makeTextItem(e.parsingSchema));
                topSqlTable_->setItem(i, 8, makeTextItem(e.sqlText));
            }
            appendLog(quesail::trText(QStringLiteral("已加载 %1 条 Top SQL")).arg(int(topSqlEntries_.size())));
        });
}

void OracleToolsDialog::showSelectedDisplayCursor() {
    const int row = topSqlTable_->currentRow();
    if (row < 0 || row >= int(topSqlEntries_.size())) {
        setStatus(quesail::trText(QStringLiteral("请先在 Top SQL 列表中选择一条语句")), QStringLiteral("warning"));
        return;
    }
    const auto &entry = topSqlEntries_.at(row);
    const ConnectionProfile profile = profile_;
    auto planOut = std::make_shared<QString>();
    QString previewSql;
    try {
        previewSql = buildOracleDisplayCursorSql(entry.sqlId, entry.childNumber);
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
        return;
    }
    appendLog(quesail::trText(QStringLiteral("-- 执行计划查询\n%1;")).arg(previewSql));
    startAsyncTask(
        quesail::trText(QStringLiteral("获取执行计划：%1")).arg(entry.sqlId),
        [profile, sqlId = entry.sqlId, child = entry.childNumber, planOut](const Cancellation &cancel) {
            *planOut = fetchOracleDisplayCursor(profile, sqlId, child, QStringLiteral("ALLSTATS LAST"), cancel);
        },
        [this, sqlId = entry.sqlId, planOut] {
            appendLog(quesail::trText(QStringLiteral("=== DBMS_XPLAN (%1) ===\n%2")).arg(sqlId, *planOut));
        });
}

OracleDataPumpOptions OracleToolsDialog::collectDataPumpOptions() const {
    OracleDataPumpOptions opt;
    opt.isImport = dpModeSelect_->currentData().toBool();
    opt.directory = dpDirInput_->text();
    opt.dumpFile = dpDumpInput_->text();
    opt.logFile = dpLogInput_->text();
    opt.schemas = dpSchemasInput_->text();
    opt.tables = dpTablesInput_->text();
    opt.remapSchema = dpRemapSchemaInput_->text();
    opt.tableExistsAction = dpTableExistsSelect_->currentData().toString();
    opt.parallel = dpParallelSpin_->value();
    opt.compressionAll = dpCompressCheck_->isChecked();
    opt.connectIdentifier = deriveConnectIdentifier(profile_);
    opt.username = profile_.user;
    return opt;
}

void OracleToolsDialog::generateDataPumpParFile() {
    try {
        const QString par = buildOracleDataPumpParFile(collectDataPumpOptions());
        console_->setPlainText(par);
        setStatus(quesail::trText(QStringLiteral("已生成 Data Pump .par 参数文件（不含明文密码）")),
                  QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
    }
}

void OracleToolsDialog::generateDataPumpCommand() {
    try {
        const OracleDataPumpOptions opt = collectDataPumpOptions();
        const QString cmd = buildOracleDataPumpCommand(opt, dpParPathInput_->text());
        appendLog(quesail::trText(QStringLiteral("# 交互式提示输入密码，命令行不含明文凭证\n%1")).arg(cmd));
        setStatus(quesail::trText(QStringLiteral("已生成 Data Pump 脱敏命令行")), QStringLiteral("success"));
    } catch (const std::exception &e) {
        setStatus(QString::fromUtf8(e.what()), QStringLiteral("error"));
    }
}

} // namespace quesail::ui
