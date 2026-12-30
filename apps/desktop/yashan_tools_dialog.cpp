// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "yashan_tools_dialog.hpp"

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
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

constexpr Qt::Alignment kRight = Qt::AlignRight | Qt::AlignVCenter;
constexpr Qt::Alignment kLeft = Qt::AlignLeft | Qt::AlignVCenter;
constexpr Qt::Alignment kCenter = Qt::AlignCenter;

QTableWidgetItem *makeTextItem(const QString &text, Qt::Alignment align = kLeft) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

QLabel *makeSectionTitle(const QString &text, QWidget *parent, int deltaPx = 1) {
    auto *label = new QLabel(text, parent);
    applyRelativeFont(label, deltaPx, true);
    return label;
}

QVBoxLayout *makeCardLayout(QFrame *card, const QString &title = {}) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    if (!title.isEmpty())
        layout->addWidget(makeSectionTitle(title, card));
    return layout;
}

template <typename Fn>
PushButton *makeButton(QWidget *parent, const QString &text, Fn fn,
                       bool primary = false, const QString &name = {}) {
    auto *btn = new PushButton(text, parent);
    if (!name.isEmpty())
        btn->setObjectName(name);
    if (primary)
        btn->setProperty("primary", true);
    QObject::connect(btn, &PushButton::clicked, parent, fn);
    return btn;
}

TextInput *makeInput(QWidget *parent, const QString &placeholder,
                     const QString &text = {}, const QString &name = {}) {
    auto *edit = new TextInput(parent);
    if (!name.isEmpty())
        edit->setObjectName(name);
    edit->setPlaceholderText(placeholder);
    if (!text.isEmpty())
        edit->setText(text);
    return edit;
}

template <typename PreviewFn, typename LoadFn>
PushButton *addSimpleCardHeader(QVBoxLayout *cardLayout, QFrame *card, const QString &title,
                                const QString &previewName, const QString &loadText,
                                bool primary, PreviewFn previewFn, LoadFn loadFn,
                                QWidget *extraFilter = nullptr) {
    auto *header = new QHBoxLayout();
    header->setSpacing(8);
    header->addWidget(makeSectionTitle(title, card));
    header->addStretch(1);
    if (extraFilter)
        header->addWidget(extraFilter);
    auto *previewBtn = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    if (!previewName.isEmpty())
        previewBtn->setObjectName(previewName);
    QObject::connect(previewBtn, &PushButton::clicked, card, previewFn);
    auto *loadBtn = new PushButton(loadText, card);
    if (primary)
        loadBtn->setProperty("primary", true);
    QObject::connect(loadBtn, &PushButton::clicked, card, loadFn);
    header->addWidget(previewBtn);
    header->addWidget(loadBtn);
    cardLayout->addLayout(header);
    return loadBtn;
}

void setRowValues(QTableWidget *table, int row, const QStringList &values,
                  const QVector<Qt::Alignment> &aligns = {}) {
    for (int c = 0; c < int(values.size()); ++c) {
        table->setItem(row, c, makeTextItem(values.at(c),
                                            (c < int(aligns.size())) ? aligns.at(c) : kLeft));
    }
}

QString numText(qint64 value) {
    return QString::number(value);
}

QString formatBytes(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0");
    if (bytes >= 1024LL * 1024 * 1024)
        return QStringLiteral("%1 GB").arg(QString::number(double(bytes) / (1024.0 * 1024.0 * 1024.0), 'f', 2));
    if (bytes >= 1024LL * 1024)
        return QStringLiteral("%1 MB").arg(QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 1));
    if (bytes >= 1024LL)
        return QStringLiteral("%1 KB").arg(QString::number(double(bytes) / 1024.0, 'f', 1));
    return QStringLiteral("%1 B").arg(bytes);
}

QString connectionSubtitle(const ConnectionProfile &profile) {
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const int port = (profile.port > 0) ? profile.port : 1688;
    const QString user = profile.user.trimmed().isEmpty() ? QStringLiteral("sys") : profile.user.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("-") : profile.database.trimmed();
    const QString name = profile.name.trimmed().isEmpty() ? host : profile.name.trimmed();
    return QStringLiteral("%1  ·  %2@%3:%4  ·  %5").arg(name, user, host).arg(port).arg(db);
}

QString formatQueryResultSummary(const QueryResult &res) {
    if (res.cancelled)
        return trText(QStringLiteral("操作已取消"));
    if (!res.error.isEmpty())
        return trText(QStringLiteral("执行失败：%1")).arg(res.error);
    return trText(QStringLiteral("执行成功（影响行数：%1，返回行数：%2，耗时：%3 ms）"))
        .arg(res.affectedRows)
        .arg(int(res.rows.size()))
        .arg(res.elapsedMs);
}

void repolishWidget(QWidget *widget) {
    if (!widget)
        return;
    if (auto *st = widget->style()) {
        st->unpolish(widget);
        st->polish(widget);
    }
    widget->update();
}

} // namespace

YashanToolsDialog::YashanToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("yashanToolsDialog"));
    setWindowTitle(trText(QStringLiteral("YashanDB DBA 工具箱")));
    resize(1020, 700);
    setMinimumSize(860, 580);

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    refreshRpoChecklist();
    setStatusMessage(trText(QStringLiteral("就绪")));
}

YashanToolsDialog::~YashanToolsDialog() {
    if (activeCancel_)
        activeCancel_->store(true);
}

void YashanToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);
    root->addWidget(buildHeaderCard());

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    auto *topPane = new QWidget(splitter);
    auto *topLayout = new QHBoxLayout(topPane);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(10);

    sidebar_ = new CategoryList(topPane);
    sidebar_->setObjectName(QStringLiteral("yashanSidebar"));
    sidebar_->setFixedWidth(212);
    sidebar_->addItems(QStringList{
        trText(QStringLiteral("实例、主备与 YAC 集群")),
        trText(QStringLiteral("表空间与归档管理")),
        trText(QStringLiteral("会话锁等待与慢 SQL")),
        trText(QStringLiteral("热备份与 yasrman 向导"))
    });
    topLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(topPane);
    pages_->setObjectName(QStringLiteral("yashanPages"));
    pages_->addWidget(buildClusterPage());
    pages_->addWidget(buildStoragePage());
    pages_->addWidget(buildSessionsPage());
    pages_->addWidget(buildBackupPage());
    topLayout->addWidget(pages_, 1);
    attachClusterPagesToDbaDialog(sidebar_, pages_, profile_, [this](const QString &msg) { appendConsole(msg); });

    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    splitter->addWidget(topPane);
    splitter->addWidget(buildConsoleCard());
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{500, 140});

    root->addWidget(splitter, 1);
    root->addWidget(buildFooterBar());
}

QFrame *YashanToolsDialog::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *YashanToolsDialog::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *YashanToolsDialog::makeStyledTable(const QStringList &headers,
                                                 const QVector<int> &widths,
                                                 const QString &objectName,
                                                 QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setObjectName(objectName);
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
        if (widths.at(i) > 0)
            table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *YashanToolsDialog::buildHeaderCard() {
    auto *card = makeCard(this);
    auto *layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);

    auto *iconLabel = new QLabel(card);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    layout->addWidget(iconLabel);

    auto *textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(2);

    auto *title = new QLabel(trText(QStringLiteral("YashanDB DBA 工具箱")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(connectionSubtitle(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    layout->addLayout(textCol, 1);

    engineBadge_ = makeBadgeLabel(QStringLiteral("YashanDB"), QStringLiteral("info"), card);
    engineBadge_->setObjectName(QStringLiteral("yashanEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    layout->addWidget(engineBadge_);

    statusBadge_ = makeBadgeLabel(trText(QStringLiteral("就绪")), QStringLiteral("default"), card);
    statusBadge_->setObjectName(QStringLiteral("yashanStatusBadge"));
    statusBadge_->setProperty("i18nSkip", true);
    layout->addWidget(statusBadge_);

    refreshStatusBtn_ = new PushButton(trText(QStringLiteral("刷新状态")), card);
    refreshStatusBtn_->setObjectName(QStringLiteral("yashanRefreshStatusBtn"));
    connect(refreshStatusBtn_, &PushButton::clicked, this, [this] { onRefreshStatus(); });
    layout->addWidget(refreshStatusBtn_);
    return card;
}

// ---------------------------------------------------------------------------
// Page 0: Instance, Primary/Standby & YAC Cluster
// ---------------------------------------------------------------------------

QWidget *YashanToolsDialog::buildClusterPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *instCard = makeCard(container);
    auto *iLayout = makeCardLayout(instCard);
    instanceLoadBtn_ = addSimpleCardHeader(
        iLayout, instCard, trText(QStringLiteral("实例状态 (V$INSTANCE)")),
        QStringLiteral("yashanPreviewInstanceBtn"), trText(QStringLiteral("刷新实例")), true,
        [this] { previewInstanceStatusSql(); }, [this] { onLoadInstance(); });
    instanceTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("实例名")), trText(QStringLiteral("主机")),
                    trText(QStringLiteral("版本")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("库状态")), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("归档器")), trText(QStringLiteral("启动时间"))},
        QVector<int>{100, 120, 110, 74, 74, 110, 78, 145}, QStringLiteral("yashanInstanceTable"), instCard);
    instanceTable_->setMinimumHeight(96);
    iLayout->addWidget(instanceTable_);
    pageLayout->addWidget(instCard);

    auto *dbCard = makeCard(container);
    auto *dLayout = makeCardLayout(dbCard);
    databaseLoadBtn_ = addSimpleCardHeader(
        dLayout, dbCard, trText(QStringLiteral("数据库与主备角色 (V$DATABASE)")),
        QString{}, trText(QStringLiteral("刷新角色")), false,
        [this] {
            previewSqlText(trText(QStringLiteral("主备角色检查")), YashanDbaBuildDatabaseStatusSql(),
                           trText(QStringLiteral("已生成 V$DATABASE SQL 预览")));
        },
        [this] { onLoadDatabase(); });
    databaseTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("库名")), QStringLiteral("DBID"),
                    trText(QStringLiteral("打开模式")), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("保护模式")), trText(QStringLiteral("切换状态")),
                    trText(QStringLiteral("归档模式")), trText(QStringLiteral("创建时间"))},
        QVector<int>{90, 90, 100, 96, 130, 110, 96, 140}, QStringLiteral("yashanDatabaseTable"), dbCard);
    databaseTable_->setMinimumHeight(96);
    dLayout->addWidget(databaseTable_);
    pageLayout->addWidget(dbCard);

    auto *destCard = makeCard(container);
    auto *adLayout = makeCardLayout(destCard);
    archiveDestLoadBtn_ = addSimpleCardHeader(
        adLayout, destCard, trText(QStringLiteral("归档目标与同步延迟 (V$ARCHIVE_DEST)")),
        QString{}, trText(QStringLiteral("刷新归档目标")), false,
        [this] {
            previewSqlText(trText(QStringLiteral("查询归档目标")), YashanDbaBuildArchiveDestSql(),
                           trText(QStringLiteral("已生成 V$ARCHIVE_DEST SQL 预览")));
        },
        [this] { onLoadArchiveDests(); });
    archiveDestTable_ = makeStyledTable(
        QStringList{QStringLiteral("ID"), trText(QStringLiteral("名称")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("目标类型")), trText(QStringLiteral("路径/地址")),
                    trText(QStringLiteral("已应用序列")), trText(QStringLiteral("同步状态")),
                    trText(QStringLiteral("错误"))},
        QVector<int>{48, 100, 74, 86, 160, 90, 86, 140}, QStringLiteral("yashanArchiveDestTable"), destCard);
    archiveDestTable_->setMinimumHeight(110);
    adLayout->addWidget(archiveDestTable_);
    pageLayout->addWidget(destCard);

    auto *yacCard = makeCard(container);
    auto *yLayout = makeCardLayout(yacCard);
    auto *yHeader = new QHBoxLayout();
    yHeader->setSpacing(8);
    yHeader->addWidget(makeSectionTitle(trText(QStringLiteral("YAC 集群节点 (GV$INSTANCE / V$YAC_MEMBER)")), yacCard));
    yHeader->addStretch(1);
    yHeader->addWidget(makeButton(yacCard, trText(QStringLiteral("预览集群 SQL")), [this] {
        previewSqlText(trText(QStringLiteral("YAC 集群节点")),
                       YashanDbaBuildYacMembersSql() + QLatin1Char('\n') + YashanDbaBuildYacClusterViewSql(),
                       trText(QStringLiteral("已生成 YAC 节点查询预览")));
    }));
    yacGvLoadBtn_ = makeButton(yacCard, trText(QStringLiteral("查询 GV$INSTANCE")), [this] { onLoadYacNodes(false); });
    yacMemberLoadBtn_ = makeButton(yacCard, trText(QStringLiteral("查询 V$YAC_MEMBER")), [this] { onLoadYacNodes(true); });
    yHeader->addWidget(yacGvLoadBtn_);
    yHeader->addWidget(yacMemberLoadBtn_);
    yLayout->addLayout(yHeader);
    yacNodeTable_ = makeStyledTable(
        QStringList{QStringLiteral("INST_ID"), trText(QStringLiteral("实例名")), trText(QStringLiteral("主机")),
                    trText(QStringLiteral("节点角色")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("表决状态")), trText(QStringLiteral("加入时间"))},
        QVector<int>{72, 110, 130, 105, 84, 96, 150}, QStringLiteral("yashanYacNodeTable"), yacCard);
    yacNodeTable_->setMinimumHeight(110);
    yLayout->addWidget(yacNodeTable_);
    pageLayout->addWidget(yacCard);

    auto *swCard = makeCard(container);
    auto *swLayout = makeCardLayout(swCard, trText(QStringLiteral("主备切换与角色预检向导（仅生成预览）")));
    auto *swRow = new QHBoxLayout();
    swRow->setSpacing(10);
    switchoverTargetSelect_ = new Select(swCard);
    switchoverTargetSelect_->addItem(trText(QStringLiteral("切换为主库 (PRIMARY)")), true);
    switchoverTargetSelect_->addItem(trText(QStringLiteral("切换为备库 (STANDBY)")), false);
    switchoverVerifyCheck_ = new CheckBox(trText(QStringLiteral("仅执行预检 (VERIFY)")), swCard);
    switchoverVerifyCheck_->setChecked(true);
    swRow->addWidget(new QLabel(trText(QStringLiteral("目标角色")), swCard));
    swRow->addWidget(switchoverTargetSelect_, 1);
    swRow->addWidget(switchoverVerifyCheck_);
    swRow->addWidget(makeButton(swCard, trText(QStringLiteral("角色检查 SQL")), [this] {
        previewSqlText(trText(QStringLiteral("主备角色检查")), YashanDbaBuildRoleCheckSql(),
                       trText(QStringLiteral("已生成角色检查 SQL 预览")));
    }));
    swRow->addWidget(makeButton(swCard, trText(QStringLiteral("预览 SWITCHOVER")), [this] {
        previewSwitchoverSql(switchoverTargetSelect_->currentData().toBool(),
                             switchoverVerifyCheck_->isChecked());
    }, true, QStringLiteral("yashanPreviewSwitchoverBtn")));
    swLayout->addLayout(swRow);
    pageLayout->addWidget(swCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

// ---------------------------------------------------------------------------
// Page 1: Tablespaces, Datafiles & Archive Logs
// ---------------------------------------------------------------------------

QWidget *YashanToolsDialog::buildStoragePage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *tsCard = makeCard(container);
    auto *tsLayout = makeCardLayout(tsCard);
    tablespaceLoadBtn_ = addSimpleCardHeader(
        tsLayout, tsCard, trText(QStringLiteral("表空间概览 (DBA_TABLESPACES)")),
        QString{}, trText(QStringLiteral("刷新表空间")), true,
        [this] {
            previewSqlText(trText(QStringLiteral("查询表空间")), YashanDbaBuildTablespacesSql(),
                           trText(QStringLiteral("已生成 DBA_TABLESPACES SQL 预览")));
        },
        [this] { onLoadTablespaces(); });
    tablespaceTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("表空间名")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("块大小")),
                    trText(QStringLiteral("总容量")), trText(QStringLiteral("已用")),
                    trText(QStringLiteral("可用")), trText(QStringLiteral("自动扩展"))},
        QVector<int>{130, 90, 78, 70, 92, 92, 92, 82}, QStringLiteral("yashanTablespaceTable"), tsCard);
    tablespaceTable_->setMinimumHeight(130);
    tsLayout->addWidget(tablespaceTable_);
    pageLayout->addWidget(tsCard);

    auto *dfCard = makeCard(container);
    auto *dfLayout = makeCardLayout(dfCard);
    datafileFilterInput_ = makeInput(dfCard, trText(QStringLiteral("可选：按表空间过滤")));
    datafileFilterInput_->setMaximumWidth(180);
    datafileLoadBtn_ = addSimpleCardHeader(
        dfLayout, dfCard, trText(QStringLiteral("数据文件 (DBA_DATA_FILES)")),
        QString{}, trText(QStringLiteral("刷新文件")), false,
        [this] {
            try {
                previewSqlText(trText(QStringLiteral("查询数据文件")),
                               YashanDbaBuildDatafilesSql(datafileFilterInput_->text()),
                               trText(QStringLiteral("已生成 DBA_DATA_FILES SQL 预览")));
            } catch (const std::exception &e) {
                setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger"));
            }
        },
        [this] { onLoadDatafiles(); }, datafileFilterInput_);
    datafileTable_ = makeStyledTable(
        QStringList{QStringLiteral("FILE_ID"), trText(QStringLiteral("表空间")),
                    trText(QStringLiteral("文件路径")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("当前大小")), trText(QStringLiteral("最大容量")),
                    trText(QStringLiteral("自动扩展"))},
        QVector<int>{68, 110, 230, 78, 86, 92, 74}, QStringLiteral("yashanDatafileTable"), dfCard);
    datafileTable_->setMinimumHeight(120);
    connect(datafileTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = datafileTable_->currentRow();
        if (row >= 0 && row < int(datafileEntries_.size())) {
            const auto &f = datafileEntries_.at(row);
            dfTsNameInput_->setText(f.tablespaceName);
            dfPathInput_->setText(f.fileName);
        }
    });
    dfLayout->addWidget(datafileTable_);
    pageLayout->addWidget(dfCard);

    auto *ddlCard = makeCard(container);
    auto *ddlLayout = makeCardLayout(ddlCard, trText(QStringLiteral("创建表空间与数据文件扩容")));
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    tsNameInput_ = makeInput(ddlCard, trText(QStringLiteral("如 APP_DATA")), {}, QStringLiteral("yashanTsNameInput"));
    tsPathInput_ = makeInput(ddlCard, trText(QStringLiteral("如 /data/yasdb/app_data01.dbf")), {}, QStringLiteral("yashanTsPathInput"));
    auto *tsSizeRow = new QHBoxLayout();
    tsSizeRow->setSpacing(8);
    tsSizeInput_ = makeInput(ddlCard, QStringLiteral("256M"), QStringLiteral("256M"));
    tsNextInput_ = makeInput(ddlCard, QStringLiteral("64M"), QStringLiteral("64M"));
    tsMaxInput_ = makeInput(ddlCard, QStringLiteral("UNLIMITED"), QStringLiteral("UNLIMITED"));
    tsAutoExtendCheck_ = new CheckBox(trText(QStringLiteral("自动扩展")), ddlCard);
    tsAutoExtendCheck_->setChecked(true);
    tsTempCheck_ = new CheckBox(trText(QStringLiteral("临时表空间")), ddlCard);
    tsSizeRow->addWidget(new QLabel(trText(QStringLiteral("初始")), ddlCard));
    tsSizeRow->addWidget(tsSizeInput_);
    tsSizeRow->addWidget(new QLabel(trText(QStringLiteral("步长")), ddlCard));
    tsSizeRow->addWidget(tsNextInput_);
    tsSizeRow->addWidget(new QLabel(trText(QStringLiteral("上限")), ddlCard));
    tsSizeRow->addWidget(tsMaxInput_);
    tsSizeRow->addWidget(tsAutoExtendCheck_);
    tsSizeRow->addWidget(tsTempCheck_);
    form->addRow(trText(QStringLiteral("表空间名称")), tsNameInput_);
    form->addRow(trText(QStringLiteral("数据文件路径")), tsPathInput_);
    form->addRow(trText(QStringLiteral("容量配置")), tsSizeRow);
    ddlLayout->addLayout(form);

    auto *tsBtnRow = new QHBoxLayout();
    tsBtnRow->addStretch(1);
    tsBtnRow->addWidget(makeButton(ddlCard, trText(QStringLiteral("预览建表空间 SQL")),
                                   [this] { previewCreateTablespaceSql(); }, false,
                                   QStringLiteral("yashanPreviewCreateTsBtn")));
    tsCreateApplyBtn_ = makeButton(ddlCard, trText(QStringLiteral("执行创建")),
                                   [this] { onApplyCreateTablespace(); }, true);
    tsBtnRow->addWidget(tsCreateApplyBtn_);
    ddlLayout->addLayout(tsBtnRow);

    auto *dfForm = new QFormLayout();
    dfForm->setHorizontalSpacing(12);
    dfForm->setVerticalSpacing(8);
    dfTsNameInput_ = makeInput(ddlCard, trText(QStringLiteral("目标表空间名称")));
    dfPathInput_ = makeInput(ddlCard, trText(QStringLiteral("新增或 RESIZE 的数据文件路径")));
    dfSizeInput_ = makeInput(ddlCard, trText(QStringLiteral("如 1G、4G")), QStringLiteral("1G"));
    dfForm->addRow(trText(QStringLiteral("目标表空间")), dfTsNameInput_);
    dfForm->addRow(trText(QStringLiteral("文件路径")), dfPathInput_);
    dfForm->addRow(trText(QStringLiteral("大小")), dfSizeInput_);
    ddlLayout->addLayout(dfForm);

    auto *dfBtnRow = new QHBoxLayout();
    dfBtnRow->addStretch(1);
    dfBtnRow->addWidget(makeButton(ddlCard, trText(QStringLiteral("预览添加文件")), [this] { previewAddDatafileSql(); }));
    dfAddApplyBtn_ = makeButton(ddlCard, trText(QStringLiteral("添加数据文件")), [this] { onApplyAddDatafile(); });
    dfBtnRow->addWidget(dfAddApplyBtn_);
    dfBtnRow->addWidget(makeButton(ddlCard, trText(QStringLiteral("预览扩容 RESIZE")), [this] { previewResizeDatafileSql(); }));
    dfResizeApplyBtn_ = makeButton(ddlCard, trText(QStringLiteral("执行 RESIZE")), [this] { onApplyResizeDatafile(); });
    dfBtnRow->addWidget(dfResizeApplyBtn_);
    ddlLayout->addLayout(dfBtnRow);
    pageLayout->addWidget(ddlCard);

    auto *archCard = makeCard(container);
    auto *archLayout = makeCardLayout(archCard);
    archLogLimitSpin_ = new NumberInput(archCard);
    archLogLimitSpin_->setRange(10, 500);
    archLogLimitSpin_->setValue(100);
    archivedLogLoadBtn_ = addSimpleCardHeader(
        archLayout, archCard, trText(QStringLiteral("归档日志与维护 (V$ARCHIVED_LOG)")),
        QString{}, trText(QStringLiteral("刷新归档")), false,
        [this] {
            previewSqlText(trText(QStringLiteral("查询归档日志")),
                           YashanDbaBuildArchivedLogsSql(archLogLimitSpin_->value()),
                           trText(QStringLiteral("已生成 V$ARCHIVED_LOG SQL 预览")));
        },
        [this] { onLoadArchivedLogs(); }, archLogLimitSpin_);
    archivedLogTable_ = makeStyledTable(
        QStringList{QStringLiteral("SEQ#"), QStringLiteral("THREAD"), QStringLiteral("DEST"),
                    trText(QStringLiteral("归档文件")), trText(QStringLiteral("开始时间")),
                    trText(QStringLiteral("结束时间")), trText(QStringLiteral("已应用")),
                    trText(QStringLiteral("已删除"))},
        QVector<int>{68, 60, 50, 220, 138, 138, 62, 62}, QStringLiteral("yashanArchivedLogTable"), archCard);
    archivedLogTable_->setMinimumHeight(115);
    archLayout->addWidget(archivedLogTable_);

    auto *archOpRow = new QHBoxLayout();
    archOpRow->setSpacing(8);
    switchLogBtn_ = makeButton(archCard, trText(QStringLiteral("切换日志 (SWITCH)")), [this] { onSwitchLogfile(); });
    checkpointBtn_ = makeButton(archCard, trText(QStringLiteral("执行检查点")), [this] { onCheckpoint(); });
    archPurgeTimeInput_ = makeInput(archCard, QStringLiteral("YYYY-MM-DD HH:MM:SS"));
    archPurgeTimeInput_->setMaximumWidth(185);
    archOpRow->addWidget(switchLogBtn_);
    archOpRow->addWidget(checkpointBtn_);
    archOpRow->addStretch(1);
    archOpRow->addWidget(new QLabel(trText(QStringLiteral("清理截止")), archCard));
    archOpRow->addWidget(archPurgeTimeInput_);
    archOpRow->addWidget(makeButton(archCard, trText(QStringLiteral("预览清理归档")),
                                    [this] { previewPurgeArchivelogSql(); }));
    archLayout->addLayout(archOpRow);
    pageLayout->addWidget(archCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

// ---------------------------------------------------------------------------
// Page 2: Sessions, Lock Waits, Slow SQL & Safe Kill
// ---------------------------------------------------------------------------

QWidget *YashanToolsDialog::buildSessionsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *sessCard = makeCard(container);
    auto *sLayout = makeCardLayout(sessCard);
    auto *sessHeader = new QHBoxLayout();
    sessHeader->setSpacing(8);
    sessHeader->addWidget(makeSectionTitle(trText(QStringLiteral("会话列表 (V$SESSION)")), sessCard));
    sessHeader->addStretch(1);
    activeOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅活跃")), sessCard);
    activeOnlyCheck_->setChecked(true);
    sessionLimitSpin_ = new NumberInput(sessCard);
    sessionLimitSpin_->setRange(10, 500);
    sessionLimitSpin_->setValue(100);
    sessHeader->addWidget(activeOnlyCheck_);
    sessHeader->addWidget(sessionLimitSpin_);
    sessHeader->addWidget(makeButton(sessCard, trText(QStringLiteral("预览 SQL")), [this] {
        previewSqlText(trText(QStringLiteral("查询会话")),
                       YashanDbaBuildSessionsSql(activeOnlyCheck_->isChecked(), sessionLimitSpin_->value()),
                       trText(QStringLiteral("已生成 V$SESSION SQL 预览")));
    }));
    sessionLoadBtn_ = makeButton(sessCard, trText(QStringLiteral("刷新会话")), [this] { onLoadSessions(); }, true);
    sessHeader->addWidget(sessionLoadBtn_);
    sLayout->addLayout(sessHeader);
    sessionTable_ = makeStyledTable(
        QStringList{QStringLiteral("SID"), QStringLiteral("SERIAL#"), trText(QStringLiteral("用户")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("等待事件")),
                    trText(QStringLiteral("阻塞会话")), trText(QStringLiteral("等待(秒)")),
                    QStringLiteral("SQL_ID"), trText(QStringLiteral("来源机器"))},
        QVector<int>{60, 72, 92, 74, 150, 74, 68, 108, 130}, QStringLiteral("yashanSessionTable"), sessCard);
    sessionTable_->setMinimumHeight(135);
    connect(sessionTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = sessionTable_->currentRow();
        if (row >= 0 && row < int(sessionEntries_.size())) {
            const auto &s = sessionEntries_.at(row);
            setKillSessionFormValues(s.sid, s.serial, killImmediateCheck_->isChecked());
            if (!s.sqlId.isEmpty())
                sqlDetailIdInput_->setText(s.sqlId);
        }
    });
    sLayout->addWidget(sessionTable_);

    auto *killRow = new QHBoxLayout();
    killRow->setSpacing(8);
    killSidSpin_ = new NumberInput(sessCard);
    killSidSpin_->setRange(0, 9999999);
    killSidSpin_->setObjectName(QStringLiteral("yashanKillSidSpin"));
    killSerialSpin_ = new NumberInput(sessCard);
    killSerialSpin_->setRange(0, 9999999);
    killSerialSpin_->setObjectName(QStringLiteral("yashanKillSerialSpin"));
    killImmediateCheck_ = new CheckBox(QStringLiteral("IMMEDIATE"), sessCard);
    killImmediateCheck_->setChecked(true);
    killRow->addWidget(new QLabel(QStringLiteral("SID"), sessCard));
    killRow->addWidget(killSidSpin_);
    killRow->addWidget(new QLabel(QStringLiteral("SERIAL#"), sessCard));
    killRow->addWidget(killSerialSpin_);
    killRow->addWidget(killImmediateCheck_);
    killRow->addStretch(1);
    killRow->addWidget(makeButton(sessCard, trText(QStringLiteral("预览 KILL SQL")),
                                  [this] { previewKillSessionSql(); }, false,
                                  QStringLiteral("yashanPreviewKillBtn")));
    killApplyBtn_ = makeButton(sessCard, trText(QStringLiteral("终止会话")), [this] { onKillSession(); });
    killRow->addWidget(killApplyBtn_);
    sLayout->addLayout(killRow);
    pageLayout->addWidget(sessCard);

    auto *lockCard = makeCard(container);
    auto *lLayout = makeCardLayout(lockCard);
    lockLoadBtn_ = addSimpleCardHeader(
        lLayout, lockCard, trText(QStringLiteral("锁等待与阻塞链 (V$LOCK)")),
        QString{}, trText(QStringLiteral("刷新锁等待")), false,
        [this] {
            previewSqlText(trText(QStringLiteral("查询锁等待")), YashanDbaBuildLockWaitsSql(100),
                           trText(QStringLiteral("已生成锁等待链 SQL 预览")));
        },
        [this] { onLoadLockWaits(); });
    lockWaitTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("等待 SID")), trText(QStringLiteral("等待用户")),
                    trText(QStringLiteral("阻塞 SID")), trText(QStringLiteral("阻塞用户")),
                    trText(QStringLiteral("锁类型")), trText(QStringLiteral("持有/请求")),
                    trText(QStringLiteral("等待(秒)")), QStringLiteral("SQL")},
        QVector<int>{72, 90, 72, 90, 62, 78, 68, 220}, QStringLiteral("yashanLockWaitTable"), lockCard);
    lockWaitTable_->setMinimumHeight(115);
    lLayout->addWidget(lockWaitTable_);
    pageLayout->addWidget(lockCard);

    auto *sqlCard = makeCard(container);
    auto *sqLayout = makeCardLayout(sqlCard);
    auto *sqHeader = new QHBoxLayout();
    sqHeader->setSpacing(8);
    sqHeader->addWidget(makeSectionTitle(trText(QStringLiteral("慢 SQL 汇总 (V$SQLAREA / V$SQL)")), sqlCard));
    sqHeader->addStretch(1);
    slowSqlMinMsSpin_ = new NumberInput(sqlCard);
    slowSqlMinMsSpin_->setRange(0, 600000);
    slowSqlMinMsSpin_->setValue(500);
    slowSqlMinMsSpin_->setSuffix(QStringLiteral(" ms"));
    slowSqlLimitSpin_ = new NumberInput(sqlCard);
    slowSqlLimitSpin_->setRange(10, 500);
    slowSqlLimitSpin_->setValue(50);
    sqHeader->addWidget(new QLabel(trText(QStringLiteral("阈值")), sqlCard));
    sqHeader->addWidget(slowSqlMinMsSpin_);
    sqHeader->addWidget(slowSqlLimitSpin_);
    sqHeader->addWidget(makeButton(sqlCard, trText(QStringLiteral("预览 SQL")), [this] {
        previewSqlText(trText(QStringLiteral("查询慢 SQL")),
                       YashanDbaBuildSlowSqlAreaSql(slowSqlMinMsSpin_->value(), slowSqlLimitSpin_->value()),
                       trText(QStringLiteral("已生成 V$SQLAREA SQL 预览")));
    }));
    slowSqlLoadBtn_ = makeButton(sqlCard, trText(QStringLiteral("刷新慢 SQL")), [this] { onLoadSlowSql(); });
    sqHeader->addWidget(slowSqlLoadBtn_);
    sqLayout->addLayout(sqHeader);
    slowSqlTable_ = makeStyledTable(
        QStringList{QStringLiteral("SQL_ID"), trText(QStringLiteral("Schema")),
                    trText(QStringLiteral("执行次数")), trText(QStringLiteral("总耗时(ms)")),
                    trText(QStringLiteral("CPU(ms)")), trText(QStringLiteral("逻辑读")),
                    trText(QStringLiteral("物理读")), QStringLiteral("SQL")},
        QVector<int>{110, 88, 70, 84, 72, 76, 72, 220}, QStringLiteral("yashanSlowSqlTable"), sqlCard);
    slowSqlTable_->setMinimumHeight(125);
    connect(slowSqlTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = slowSqlTable_->currentRow();
        if (row >= 0 && row < int(slowSqlEntries_.size()))
            sqlDetailIdInput_->setText(slowSqlEntries_.at(row).sqlId);
    });
    sqLayout->addWidget(slowSqlTable_);

    auto *detailRow = new QHBoxLayout();
    detailRow->setSpacing(8);
    sqlDetailIdInput_ = makeInput(sqlCard, trText(QStringLiteral("输入 SQL_ID 查看 V$SQL 明细")));
    detailRow->addWidget(new QLabel(QStringLiteral("SQL_ID"), sqlCard));
    detailRow->addWidget(sqlDetailIdInput_, 1);
    detailRow->addWidget(makeButton(sqlCard, trText(QStringLiteral("预览 V$SQL 明细")), [this] { onPreviewSqlDetail(); }));
    sqLayout->addLayout(detailRow);
    pageLayout->addWidget(sqlCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

// ---------------------------------------------------------------------------
// Page 3: Hot Backup, Recovery & yasrman Wizard
// ---------------------------------------------------------------------------

QWidget *YashanToolsDialog::buildBackupPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    auto *rmanCard = makeCard(container);
    auto *rLayout = makeCardLayout(rmanCard, trText(QStringLiteral("yasrman 热备份与恢复命令行向导（已脱敏）")));
    auto *form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    yasrmanActionSelect_ = new Select(rmanCard);
    yasrmanActionSelect_->setObjectName(QStringLiteral("yashanYasrmanActionSelect"));
    const QVector<YashanDbaYasrmanAction> actions{
        YashanDbaYasrmanAction::FullBackup,
        YashanDbaYasrmanAction::IncrementalBackup,
        YashanDbaYasrmanAction::ArchivelogBackup,
        YashanDbaYasrmanAction::ValidateBackup,
        YashanDbaYasrmanAction::RestoreDatabase,
        YashanDbaYasrmanAction::RecoverDatabase,
        YashanDbaYasrmanAction::PurgeArchivelog
    };
    for (int i = 0; i < int(actions.size()); ++i)
        yasrmanActionSelect_->addItem(YashanDbaYasrmanActionLabel(actions.at(i)), int(actions.at(i)));

    yasrmanBackupPathInput_ = makeInput(rmanCard, trText(QStringLiteral("例如 /backup/yashan/full_20261224")),
                                        QStringLiteral("/backup/yashan/full"), QStringLiteral("yashanBackupPathInput"));
    yasrmanCatalogInput_ = makeInput(rmanCard, trText(QStringLiteral("可选：-D catalog 元数据目录")));
    yasrmanTagInput_ = makeInput(rmanCard, trText(QStringLiteral("可选：备份标签（如 daily_full）")));
    yasrmanUntilTimeInput_ = makeInput(rmanCard, trText(QStringLiteral("可选：PITR 截止时间 YYYY-MM-DD HH:MM:SS")));

    auto *paramRow = new QHBoxLayout();
    paramRow->setSpacing(10);
    yasrmanParallelSpin_ = new NumberInput(rmanCard);
    yasrmanParallelSpin_->setRange(1, 32);
    yasrmanParallelSpin_->setValue(4);
    yasrmanIncrLevelSpin_ = new NumberInput(rmanCard);
    yasrmanIncrLevelSpin_->setRange(0, 1);
    yasrmanIncrLevelSpin_->setValue(1);
    yasrmanCompSelect_ = new Select(rmanCard);
    yasrmanCompSelect_->addItem(trText(QStringLiteral("无压缩")), QString{});
    yasrmanCompSelect_->addItem(QStringLiteral("LZ4"), QStringLiteral("LZ4"));
    yasrmanCompSelect_->addItem(QStringLiteral("ZSTD"), QStringLiteral("ZSTD"));
    yasrmanCompSelect_->addItem(QStringLiteral("GZIP"), QStringLiteral("GZIP"));
    yasrmanRetentionSpin_ = new NumberInput(rmanCard);
    yasrmanRetentionSpin_->setRange(1, 3650);
    yasrmanRetentionSpin_->setValue(7);
    yasrmanRetentionSpin_->setSuffix(trText(QStringLiteral(" 天")));
    paramRow->addWidget(new QLabel(trText(QStringLiteral("并发")), rmanCard));
    paramRow->addWidget(yasrmanParallelSpin_);
    paramRow->addWidget(new QLabel(trText(QStringLiteral("增量级")), rmanCard));
    paramRow->addWidget(yasrmanIncrLevelSpin_);
    paramRow->addWidget(new QLabel(trText(QStringLiteral("压缩")), rmanCard));
    paramRow->addWidget(yasrmanCompSelect_);
    paramRow->addWidget(new QLabel(trText(QStringLiteral("保留")), rmanCard));
    paramRow->addWidget(yasrmanRetentionSpin_);

    auto *optRow = new QHBoxLayout();
    optRow->setSpacing(14);
    yasrmanDeleteInputCheck_ = new CheckBox(trText(QStringLiteral("备份归档后删除输入 (DELETE INPUT)")), rmanCard);
    yasrmanIncludePwdCheck_ = new CheckBox(trText(QStringLiteral("包含 <PASSWORD> 脱敏占位")), rmanCard);
    yasrmanIncludePwdCheck_->setChecked(true);
    optRow->addWidget(yasrmanDeleteInputCheck_);
    optRow->addWidget(yasrmanIncludePwdCheck_);
    optRow->addStretch(1);

    form->addRow(trText(QStringLiteral("操作类型")), yasrmanActionSelect_);
    form->addRow(trText(QStringLiteral("备份集路径")), yasrmanBackupPathInput_);
    form->addRow(trText(QStringLiteral("Catalog 目录")), yasrmanCatalogInput_);
    form->addRow(trText(QStringLiteral("备份标签")), yasrmanTagInput_);
    form->addRow(trText(QStringLiteral("恢复时间点")), yasrmanUntilTimeInput_);
    form->addRow(trText(QStringLiteral("高级参数")), paramRow);
    form->addRow(trText(QStringLiteral("选项")), optRow);
    rLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    auto *secHint = new QLabel(
        trText(QStringLiteral("安全提示：生成的 yasrman 命令绝不包含明文密码，请勿将口令写入脚本或日志。")),
        rmanCard);
    secHint->setProperty("muted", true);
    auto *previewBtn = makeButton(rmanCard, trText(QStringLiteral("生成 CLI 预览")),
                                  [this] { previewYasrmanCommand(); }, true,
                                  QStringLiteral("yashanPreviewYasrmanBtn"));
    auto *copyBtn = makeButton(rmanCard, trText(QStringLiteral("复制命令")), [this] {
        previewYasrmanCommand();
        if (auto *cb = QApplication::clipboard()) {
            const QString text = consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
            const int idx = text.lastIndexOf(QStringLiteral("yasrman "));
            if (idx >= 0)
                cb->setText(text.mid(idx).section(QLatin1Char('\n'), 0, 0));
        }
    });
    btnRow->addWidget(secHint, 1);
    btnRow->addWidget(previewBtn);
    btnRow->addWidget(copyBtn);
    rLayout->addLayout(btnRow);
    pageLayout->addWidget(rmanCard);

    auto *rpoCard = makeCard(container);
    auto *rpoLayout = makeCardLayout(rpoCard);
    auto *rpoHeader = new QHBoxLayout();
    rpoHeader->addWidget(makeSectionTitle(trText(QStringLiteral("归档保留与 RPO 检查清单")), rpoCard));
    rpoHeader->addStretch(1);
    rpoHeader->addWidget(makeButton(rpoCard, trText(QStringLiteral("重新评估")),
                                    [this] { refreshRpoChecklist(); }));
    rpoLayout->addLayout(rpoHeader);
    rpoChecklistTable_ = makeStyledTable(
        QStringList{trText(QStringLiteral("类别")), trText(QStringLiteral("检查项")),
                    trText(QStringLiteral("结果")), trText(QStringLiteral("说明"))},
        QVector<int>{100, 150, 74, 380}, QStringLiteral("yashanRpoChecklistTable"), rpoCard);
    rpoChecklistTable_->setMinimumHeight(140);
    rpoLayout->addWidget(rpoChecklistTable_);
    pageLayout->addWidget(rpoCard);
    pageLayout->addStretch(1);
    return wrapInScrollPage(container);
}

QWidget *YashanToolsDialog::buildConsoleCard() {
    auto *card = makeCard(this);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("执行日志与 SQL 预览")), card);
    applyRelativeFont(title, 0, true);
    header->addWidget(title);
    header->addStretch(1);

    header->addWidget(makeButton(card, trText(QStringLiteral("复制")), [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(consoleOutput_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制到剪贴板")));
    }));
    header->addWidget(makeButton(card, trText(QStringLiteral("清空")), [this] { consoleOutput_->clear(); }));
    layout->addLayout(header);

    consoleOutput_ = new MultiLineInput(card);
    consoleOutput_->setObjectName(QStringLiteral("yashanConsole"));
    consoleOutput_->setReadOnly(true);
    consoleOutput_->setProperty("i18nSkip", true);
    consoleOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(consoleOutput_, 1);
    return card;
}

QWidget *YashanToolsDialog::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("yashanStatusLabel"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = new PushButton(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    closeBtn_ = new PushButton(trText(QStringLiteral("关闭")), bar);
    connect(closeBtn_, &PushButton::clicked, this, &QDialog::close);
    layout->addWidget(closeBtn_);
    return bar;
}

void YashanToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    for (int i = 0; i < int(cards_.size()); ++i) {
        QFrame *card = cards_.at(i);
        if (!card)
            continue;
        styleCardPanel(card);
        repolishWidget(card);
    }
    repolishWidget(engineBadge_);
    repolishWidget(statusBadge_);
}

void YashanToolsDialog::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int YashanToolsDialog::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

QString YashanToolsDialog::consoleText() const {
    return consoleOutput_ ? consoleOutput_->toPlainText() : QString{};
}

void YashanToolsDialog::setCreateTablespaceFormValues(const QString &name,
                                                      const QString &datafilePath,
                                                      const QString &sizeSpec,
                                                      bool autoExtend,
                                                      const QString &nextSize,
                                                      const QString &maxSize,
                                                      bool temporary) {
    if (tsNameInput_) tsNameInput_->setText(name);
    if (tsPathInput_) tsPathInput_->setText(datafilePath);
    if (tsSizeInput_) tsSizeInput_->setText(sizeSpec);
    if (tsAutoExtendCheck_) tsAutoExtendCheck_->setChecked(autoExtend);
    if (tsNextInput_) tsNextInput_->setText(nextSize);
    if (tsMaxInput_) tsMaxInput_->setText(maxSize);
    if (tsTempCheck_) tsTempCheck_->setChecked(temporary);
}

void YashanToolsDialog::setKillSessionFormValues(qint64 sid, qint64 serial, bool immediate) {
    if (killSidSpin_) killSidSpin_->setValue(int(std::max<qint64>(0, std::min<qint64>(sid, 9999999))));
    if (killSerialSpin_) killSerialSpin_->setValue(int(std::max<qint64>(0, std::min<qint64>(serial, 9999999))));
    if (killImmediateCheck_) killImmediateCheck_->setChecked(immediate);
}

void YashanToolsDialog::setYasrmanFormValues(YashanDbaYasrmanAction action,
                                             const QString &backupPath,
                                             const QString &catalogPath,
                                             const QString &tag,
                                             int parallel,
                                             const QString &compression,
                                             int retentionDays,
                                             const QString &untilTime,
                                             bool includePasswordPlaceholder) {
    if (yasrmanActionSelect_) {
        const int idx = yasrmanActionSelect_->findData(int(action));
        if (idx >= 0) yasrmanActionSelect_->setCurrentIndex(idx);
    }
    if (yasrmanBackupPathInput_) yasrmanBackupPathInput_->setText(backupPath);
    if (yasrmanCatalogInput_) yasrmanCatalogInput_->setText(catalogPath);
    if (yasrmanTagInput_) yasrmanTagInput_->setText(tag);
    if (yasrmanParallelSpin_) yasrmanParallelSpin_->setValue(parallel);
    if (yasrmanCompSelect_) {
        const int idx = yasrmanCompSelect_->findData(compression.trimmed().toUpper());
        if (idx >= 0) yasrmanCompSelect_->setCurrentIndex(idx);
    }
    if (yasrmanRetentionSpin_) yasrmanRetentionSpin_->setValue(retentionDays);
    if (yasrmanUntilTimeInput_) yasrmanUntilTimeInput_->setText(untilTime);
    if (yasrmanIncludePwdCheck_) yasrmanIncludePwdCheck_->setChecked(includePasswordPlaceholder);
}

void YashanToolsDialog::appendConsole(const QString &text) {
    if (!consoleOutput_)
        return;
    if (!consoleOutput_->toPlainText().isEmpty())
        consoleOutput_->appendPlainText(QString{});
    consoleOutput_->appendPlainText(text);
}

void YashanToolsDialog::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void YashanToolsDialog::setHeaderBadge(const QString &text, const QString &kind) {
    if (!statusBadge_)
        return;
    statusBadge_->setText(text);
    statusBadge_->setProperty("badgeKind", kind);
    repolishWidget(statusBadge_);
}

void YashanToolsDialog::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const actionButtons[] = {
        refreshStatusBtn_, instanceLoadBtn_, databaseLoadBtn_, archiveDestLoadBtn_,
        yacGvLoadBtn_, yacMemberLoadBtn_, tablespaceLoadBtn_, datafileLoadBtn_,
        archivedLogLoadBtn_, tsCreateApplyBtn_, dfAddApplyBtn_, dfResizeApplyBtn_,
        switchLogBtn_, checkpointBtn_, sessionLoadBtn_, lockLoadBtn_,
        slowSqlLoadBtn_, killApplyBtn_
    };
    for (PushButton *btn : actionButtons) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (busy) {
        setHeaderBadge(trText(QStringLiteral("执行中")), QStringLiteral("warning"));
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void YashanToolsDialog::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消任务")), QStringLiteral("warning"));
    }
}

void YashanToolsDialog::startWorker(
    const QString &taskLabel,
    std::function<void(const Cancellation &, QPointer<YashanToolsDialog>)> task) {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有后台任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    QPointer<YashanToolsDialog> self(this);
    setBusy(true, taskLabel);

    QThread *thread = QThread::create([cancel, self, task = std::move(task)] {
        try {
            task(cancel, self);
        } catch (const std::exception &e) {
            const QString err = QString::fromUtf8(e.what());
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self.isNull())
                        return;
                    self->finishWorkerWithError(trText(QStringLiteral("任务异常：%1")).arg(err));
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull())
                        return;
                    self->finishWorkerWithError(trText(QStringLiteral("任务执行发生未知异常")));
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void YashanToolsDialog::finishWorkerWithError(const QString &error) {
    appendConsole(error);
    setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
    setStatusMessage(error, QStringLiteral("danger"));
    setBusy(false);
}

void YashanToolsDialog::runSqlAction(const QString &taskLabel,
                                     const QString &sql,
                                     const QString &okBadge) {
    appendConsole(sql);
    const ConnectionProfile prof = profile_;
    startWorker(taskLabel, [prof, sql, okBadge](const Cancellation &cancel, QPointer<YashanToolsDialog> self) {
        const QueryResult res = YashanDbaExecuteSql(prof, sql, cancel);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, okBadge] {
            if (self.isNull())
                return;
            const QString summary = formatQueryResultSummary(res);
            self->appendConsole(summary);
            if (res.cancelled) {
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(summary);
            } else if (!res.error.isEmpty()) {
                self->setHeaderBadge(trText(QStringLiteral("失败")), QStringLiteral("danger"));
                self->setStatusMessage(summary, QStringLiteral("danger"));
            } else {
                self->setHeaderBadge(okBadge, QStringLiteral("success"));
                self->setStatusMessage(summary);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void YashanToolsDialog::runFetchSql(const QString &taskLabel,
                                    const QString &sqlComment,
                                    const QString &sql,
                                    int maxRows,
                                    std::function<void(const QueryResult &)> onSuccess) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(sqlComment, sql));
    const ConnectionProfile prof = profile_;
    const int boundedRows = std::max(1, std::min(maxRows, 500));
    const QueryLimits limits{boundedRows, 4 * 1024 * 1024, 32768};
    startWorker(taskLabel, [prof, sql, limits, onSuccess = std::move(onSuccess)](
                               const Cancellation &cancel, QPointer<YashanToolsDialog> self) mutable {
        const QueryResult res = YashanDbaExecuteSql(prof, sql, cancel, limits);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, onSuccess = std::move(onSuccess)]() mutable {
            if (self.isNull())
                return;
            if (res.cancelled) {
                const QString msg = trText(QStringLiteral("操作已取消"));
                self->appendConsole(msg);
                self->setHeaderBadge(trText(QStringLiteral("已取消")), QStringLiteral("default"));
                self->setStatusMessage(msg);
            } else if (!res.error.isEmpty()) {
                self->finishWorkerWithError(res.error);
                return;
            } else if (onSuccess) {
                onSuccess(res);
            }
            self->setBusy(false);
        }, Qt::QueuedConnection);
    });
}

void YashanToolsDialog::previewSqlText(const QString &comment, const QString &sql, const QString &statusMsg) {
    appendConsole(QStringLiteral("-- %1\n%2").arg(comment, sql));
    setStatusMessage(statusMsg);
}

// ---------------------------------------------------------------------------
// Previews
// ---------------------------------------------------------------------------

void YashanToolsDialog::previewInstanceStatusSql() {
    previewSqlText(trText(QStringLiteral("实例状态")), YashanDbaBuildInstanceStatusSql(), trText(QStringLiteral("已生成 V$INSTANCE SQL 预览")));
}

void YashanToolsDialog::previewSwitchoverSql(bool toPrimary, bool verifyOnly) {
    previewSqlText(trText(QStringLiteral("主备切换预览")), YashanDbaBuildSwitchoverPreviewSql(toPrimary, verifyOnly), trText(QStringLiteral("已生成主备切换 SQL 预览（请谨慎人工执行）")));
}

void YashanToolsDialog::previewCreateTablespaceSql() {
    try {
        const YashanDbaCreateTablespaceOptions opts{tsNameInput_->text(), tsPathInput_->text(), tsSizeInput_->text(), tsAutoExtendCheck_->isChecked(), tsNextInput_->text(), tsMaxInput_->text(), tsTempCheck_->isChecked(), QStringLiteral("LOCAL"), {}};
        previewSqlText(trText(QStringLiteral("创建表空间")), YashanDbaBuildCreateTablespaceSql(opts), trText(QStringLiteral("已生成创建表空间 SQL 预览")));
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void YashanToolsDialog::previewAddDatafileSql() {
    try {
        const YashanDbaAddDatafileOptions opts{dfTsNameInput_->text(), dfPathInput_->text(), dfSizeInput_->text(), tsAutoExtendCheck_->isChecked(), tsNextInput_->text(), tsMaxInput_->text()};
        previewSqlText(trText(QStringLiteral("添加数据文件")), YashanDbaBuildAddDatafileSql(opts), trText(QStringLiteral("已生成添加数据文件 SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void YashanToolsDialog::previewResizeDatafileSql() {
    try {
        const YashanDbaResizeDatafileOptions opts{dfPathInput_->text(), dfSizeInput_->text()};
        previewSqlText(trText(QStringLiteral("数据文件扩容")), YashanDbaBuildResizeDatafileSql(opts), trText(QStringLiteral("已生成 RESIZE SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void YashanToolsDialog::previewPurgeArchivelogSql() {
    try {
        previewSqlText(trText(QStringLiteral("清理历史归档")), YashanDbaBuildPurgeArchivelogSql(archPurgeTimeInput_->text()), trText(QStringLiteral("已生成归档清理 SQL 预览（请先确认备份完成）")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void YashanToolsDialog::previewKillSessionSql() {
    try {
        previewSqlText(trText(QStringLiteral("终止会话")), YashanDbaBuildKillSessionSql(killSidSpin_->value(), killSerialSpin_->value(), killImmediateCheck_->isChecked()), trText(QStringLiteral("已生成 KILL SESSION SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void YashanToolsDialog::previewYasrmanCommand() {
    try {
        YashanDbaYasrmanOptions opts;
        opts.action = static_cast<YashanDbaYasrmanAction>(yasrmanActionSelect_->currentData().toInt());
        opts.host = profile_.host;
        opts.port = (profile_.port > 0) ? profile_.port : 1688;
        opts.user = profile_.user;
        opts.backupPath = yasrmanBackupPathInput_->text();
        opts.catalogPath = yasrmanCatalogInput_->text();
        opts.tag = yasrmanTagInput_->text();
        opts.parallel = yasrmanParallelSpin_->value();
        opts.incrementalLevel = yasrmanIncrLevelSpin_->value();
        opts.compression = yasrmanCompSelect_->currentData().toString();
        opts.retentionDays = yasrmanRetentionSpin_->value();
        opts.untilTime = yasrmanUntilTimeInput_->text();
        opts.deleteInputArchivelog = yasrmanDeleteInputCheck_->isChecked();
        opts.includePasswordPlaceholder = yasrmanIncludePwdCheck_->isChecked();
        previewSqlText(trText(QStringLiteral("yasrman 命令行预览（已脱敏）")), YashanDbaBuildYasrmanCommand(opts), trText(QStringLiteral("已生成脱敏 yasrman CLI 命令")));
        refreshRpoChecklist();
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        appendConsole(trText(QStringLiteral("参数校验失败：%1")).arg(msg));
        setStatusMessage(msg, QStringLiteral("danger"));
    }
}

void YashanToolsDialog::refreshRpoChecklist() {
    populateRpoChecklistTable(YashanDbaEvaluateRpoChecklist(lastDbInfo_, lastArchiveDests_, lastArchivedLogs_, yasrmanRetentionSpin_ ? yasrmanRetentionSpin_->value() : 7));
}

void YashanToolsDialog::onRefreshStatus() { onLoadInstance(); }

void YashanToolsDialog::onLoadInstance() {
    runFetchSql(trText(QStringLiteral("正在读取实例状态")), QStringLiteral("V$INSTANCE"), YashanDbaBuildInstanceStatusSql(), 50,
        [this](const QueryResult &res) { const auto rows = YashanDbaParseInstanceInfo(res); populateInstanceTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条实例状态")).arg(int(rows.size()))); });
}
void YashanToolsDialog::onLoadDatabase() {
    runFetchSql(trText(QStringLiteral("正在读取数据库与主备角色")), QStringLiteral("V$DATABASE"), YashanDbaBuildDatabaseStatusSql(), 10,
        [this](const QueryResult &res) { const auto rows = YashanDbaParseDatabaseInfo(res); if (!rows.isEmpty()) lastDbInfo_ = rows.at(0); populateDatabaseTable(rows); refreshRpoChecklist(); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已更新数据库角色信息"))); });
}
void YashanToolsDialog::onLoadArchiveDests() {
    runFetchSql(trText(QStringLiteral("正在读取归档目标")), QStringLiteral("V$ARCHIVE_DEST"), YashanDbaBuildArchiveDestSql(), 50,
        [this](const QueryResult &res) { lastArchiveDests_ = YashanDbaParseArchiveDests(res); populateArchiveDestTable(lastArchiveDests_); refreshRpoChecklist(); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个归档目标")).arg(int(lastArchiveDests_.size()))); });
}
void YashanToolsDialog::onLoadYacNodes(bool useYacView) {
    runFetchSql(trText(QStringLiteral("正在读取 YAC 集群节点")), useYacView ? QStringLiteral("V$YAC_MEMBER") : QStringLiteral("GV$INSTANCE"),
        useYacView ? YashanDbaBuildYacClusterViewSql() : YashanDbaBuildYacMembersSql(), 100,
        [this](const QueryResult &res) { const auto rows = YashanDbaParseYacNodes(res); populateYacNodeTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个集群节点")).arg(int(rows.size()))); });
}
void YashanToolsDialog::onLoadTablespaces() {
    runFetchSql(trText(QStringLiteral("正在读取表空间")), QStringLiteral("DBA_TABLESPACES"), YashanDbaBuildTablespacesSql(), 200,
        [this](const QueryResult &res) { const auto rows = YashanDbaParseTablespaces(res); populateTablespaceTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个表空间")).arg(int(rows.size()))); });
}
void YashanToolsDialog::onLoadDatafiles() {
    try {
        runFetchSql(trText(QStringLiteral("正在读取数据文件")), QStringLiteral("DBA_DATA_FILES"), YashanDbaBuildDatafilesSql(datafileFilterInput_->text()), 200,
            [this](const QueryResult &res) { datafileEntries_ = YashanDbaParseDatafiles(res); populateDatafileTable(datafileEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 个数据文件")).arg(int(datafileEntries_.size()))); });
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void YashanToolsDialog::onLoadArchivedLogs() {
    const int limit = archLogLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在读取归档日志")), QStringLiteral("V$ARCHIVED_LOG"), YashanDbaBuildArchivedLogsSql(limit), std::max(100, limit),
        [this](const QueryResult &res) { lastArchivedLogs_ = YashanDbaParseArchivedLogs(res); populateArchivedLogTable(lastArchivedLogs_); refreshRpoChecklist(); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条归档日志")).arg(int(lastArchivedLogs_.size()))); });
}
void YashanToolsDialog::onApplyCreateTablespace() {
    try {
        const YashanDbaCreateTablespaceOptions opts{tsNameInput_->text(), tsPathInput_->text(), tsSizeInput_->text(), tsAutoExtendCheck_->isChecked(), tsNextInput_->text(), tsMaxInput_->text(), tsTempCheck_->isChecked(), QStringLiteral("LOCAL"), {}};
        runSqlAction(trText(QStringLiteral("正在创建表空间")), YashanDbaBuildCreateTablespaceSql(opts), trText(QStringLiteral("完成")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void YashanToolsDialog::onApplyAddDatafile() {
    try {
        const YashanDbaAddDatafileOptions opts{dfTsNameInput_->text(), dfPathInput_->text(), dfSizeInput_->text(), tsAutoExtendCheck_->isChecked(), tsNextInput_->text(), tsMaxInput_->text()};
        runSqlAction(trText(QStringLiteral("正在添加数据文件")), YashanDbaBuildAddDatafileSql(opts), trText(QStringLiteral("完成")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void YashanToolsDialog::onApplyResizeDatafile() {
    try {
        const YashanDbaResizeDatafileOptions opts{dfPathInput_->text(), dfSizeInput_->text()};
        runSqlAction(trText(QStringLiteral("正在调整数据文件大小")), YashanDbaBuildResizeDatafileSql(opts), trText(QStringLiteral("完成")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void YashanToolsDialog::onSwitchLogfile() { runSqlAction(trText(QStringLiteral("正在切换日志文件")), YashanDbaBuildSwitchLogfileSql(), trText(QStringLiteral("完成"))); }
void YashanToolsDialog::onCheckpoint() { runSqlAction(trText(QStringLiteral("正在执行检查点")), YashanDbaBuildCheckpointSql(), trText(QStringLiteral("完成"))); }
void YashanToolsDialog::onLoadSessions() {
    const int limit = sessionLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在读取会话列表")), QStringLiteral("V$SESSION"), YashanDbaBuildSessionsSql(activeOnlyCheck_->isChecked(), limit), std::max(100, limit),
        [this](const QueryResult &res) { sessionEntries_ = YashanDbaParseSessions(res); populateSessionTable(sessionEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条会话")).arg(int(sessionEntries_.size()))); });
}
void YashanToolsDialog::onLoadLockWaits() {
    runFetchSql(trText(QStringLiteral("正在读取锁等待链")), QStringLiteral("V$LOCK"), YashanDbaBuildLockWaitsSql(100), 100,
        [this](const QueryResult &res) { const auto rows = YashanDbaParseLockWaits(res); populateLockWaitTable(rows); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条锁等待记录")).arg(int(rows.size()))); });
}
void YashanToolsDialog::onLoadSlowSql() {
    const int limit = slowSqlLimitSpin_->value();
    runFetchSql(trText(QStringLiteral("正在读取慢 SQL")), QStringLiteral("V$SQLAREA"), YashanDbaBuildSlowSqlAreaSql(slowSqlMinMsSpin_->value(), limit), std::max(100, limit),
        [this](const QueryResult &res) { slowSqlEntries_ = YashanDbaParseSlowSql(res); populateSlowSqlTable(slowSqlEntries_); setHeaderBadge(trText(QStringLiteral("在线")), QStringLiteral("success")); setStatusMessage(trText(QStringLiteral("已加载 %1 条慢 SQL")).arg(int(slowSqlEntries_.size()))); });
}
void YashanToolsDialog::onPreviewSqlDetail() {
    try {
        previewSqlText(trText(QStringLiteral("SQL 明细查询")), YashanDbaBuildSqlDetailSql(sqlDetailIdInput_->text()), trText(QStringLiteral("已生成 V$SQL 明细 SQL 预览")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}
void YashanToolsDialog::onKillSession() {
    try {
        const qint64 sid = killSidSpin_->value();
        const qint64 serial = killSerialSpin_->value();
        const QString sql = YashanDbaBuildKillSessionSql(sid, serial, killImmediateCheck_->isChecked());
        if (QMessageBox::question(this, trText(QStringLiteral("确认终止会话")),
                trText(QStringLiteral("确定要执行以下语句终止会话 %1,%2 吗？\n\n%3")).arg(sid).arg(serial).arg(sql),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        runSqlAction(trText(QStringLiteral("正在终止会话")), sql, trText(QStringLiteral("完成")));
    } catch (const std::exception &e) { setStatusMessage(QString::fromUtf8(e.what()), QStringLiteral("danger")); }
}

void YashanToolsDialog::populateInstanceTable(const QVector<YashanDbaInstanceInfo> &rows) {
    instanceTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kLeft, kLeft, kCenter, kCenter, kCenter, kCenter, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &i = rows.at(r); setRowValues(instanceTable_, r, QStringList{i.instanceName, i.hostName, i.version, i.status, i.databaseStatus, i.instanceRole, i.archiver, i.startupTime}, aligns); }
}
void YashanToolsDialog::populateDatabaseTable(const QVector<YashanDbaDatabaseInfo> &rows) {
    databaseTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kRight, kCenter, kCenter, kCenter, kCenter, kCenter, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &d = rows.at(r); setRowValues(databaseTable_, r, QStringList{d.name, d.dbid, d.openMode, d.databaseRole, d.protectionMode, d.switchoverStatus, d.logMode, d.created}, aligns); }
}
void YashanToolsDialog::populateArchiveDestTable(const QVector<YashanDbaArchiveDestInfo> &rows) {
    archiveDestTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kLeft, kCenter, kCenter, kLeft, kRight, kCenter, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &d = rows.at(r); setRowValues(archiveDestTable_, r, QStringList{numText(d.destId), d.destName, d.status, d.target, d.destination, numText(d.appliedSeq), d.syncStatus, d.error}, aligns); }
}
void YashanToolsDialog::populateYacNodeTable(const QVector<YashanDbaYacNodeInfo> &rows) {
    yacNodeTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kLeft, kLeft, kCenter, kCenter, kCenter, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &n = rows.at(r); setRowValues(yacNodeTable_, r, QStringList{numText(n.instId), n.instanceName, n.hostName, n.nodeRole, n.status, n.votingStatus, n.joinTime}, aligns); }
}
void YashanToolsDialog::populateTablespaceTable(const QVector<YashanDbaTablespaceInfo> &rows) {
    tablespaceTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kCenter, kCenter, kRight, kRight, kRight, kRight, kCenter};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &t = rows.at(r); setRowValues(tablespaceTable_, r, QStringList{t.name, t.contents, t.status, numText(t.blockSize), formatBytes(t.totalBytes), formatBytes(t.usedBytes), formatBytes(t.freeBytes), t.autoExtend}, aligns); }
}
void YashanToolsDialog::populateDatafileTable(const QVector<YashanDbaDatafileInfo> &rows) {
    datafileTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kLeft, kLeft, kCenter, kRight, kRight, kCenter};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &f = rows.at(r); setRowValues(datafileTable_, r, QStringList{numText(f.fileId), f.tablespaceName, f.fileName, f.status, formatBytes(f.bytes), formatBytes(f.maxBytes), f.autoExtensible}, aligns); }
}
void YashanToolsDialog::populateArchivedLogTable(const QVector<YashanDbaArchivedLogInfo> &rows) {
    archivedLogTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kRight, kRight, kLeft, kLeft, kLeft, kCenter, kCenter};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &l = rows.at(r); setRowValues(archivedLogTable_, r, QStringList{numText(l.sequence), numText(l.threadId), numText(l.destId), l.name, l.firstTime, l.nextTime, l.applied, l.deleted}, aligns); }
}
void YashanToolsDialog::populateSessionTable(const QVector<YashanDbaSessionInfo> &rows) {
    sessionTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kRight, kLeft, kCenter, kLeft, kRight, kRight, kLeft, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &s = rows.at(r); setRowValues(sessionTable_, r, QStringList{numText(s.sid), numText(s.serial), s.username, s.status, s.event, s.blockingSession > 0 ? numText(s.blockingSession) : QString{}, numText(s.secondsInWait), s.sqlId, s.machine}, aligns); }
}
void YashanToolsDialog::populateLockWaitTable(const QVector<YashanDbaLockWaitInfo> &rows) {
    lockWaitTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kRight, kLeft, kRight, kLeft, kCenter, kCenter, kRight, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &w = rows.at(r); setRowValues(lockWaitTable_, r, QStringList{numText(w.waitingSid), w.waitingUser, numText(w.blockingSid), w.blockingUser, w.lockType, QStringLiteral("%1/%2").arg(w.lockMode, w.requestMode), numText(w.waitSeconds), w.sqlText.simplified().left(180)}, aligns); }
}
void YashanToolsDialog::populateSlowSqlTable(const QVector<YashanDbaSlowSqlInfo> &rows) {
    slowSqlTable_->setRowCount(int(rows.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kLeft, kRight, kRight, kRight, kRight, kRight, kLeft};
    for (int r = 0; r < int(rows.size()); ++r) { const auto &q = rows.at(r); setRowValues(slowSqlTable_, r, QStringList{q.sqlId, q.parsingSchema, numText(q.executions), numText(q.elapsedMs), numText(q.cpuMs), numText(q.bufferGets), numText(q.diskReads), q.sqlText.simplified().left(180)}, aligns); }
}
void YashanToolsDialog::populateRpoChecklistTable(const QVector<YashanDbaRpoCheckItem> &items) {
    if (!rpoChecklistTable_) return;
    rpoChecklistTable_->setRowCount(int(items.size()));
    const QVector<Qt::Alignment> aligns{kLeft, kLeft, kCenter, kLeft};
    for (int r = 0; r < int(items.size()); ++r) { const auto &item = items.at(r); setRowValues(rpoChecklistTable_, r, QStringList{item.category, item.checkName, item.status, item.detail}, aligns); }
}

} // namespace quesail::ui
