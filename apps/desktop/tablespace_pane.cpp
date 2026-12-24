// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespace_pane.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QThread>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>

namespace {
using Action = quesail::TablespaceAction;
using Family = quesail::TablespaceFamily;
using Icon = quesail::ui::QuickActionIcon;

Icon iconForAction(Action action) {
    if (action == Action::Drop || action == Action::DropWithContents || action == Action::DropFile)
        return Icon::Remove;
    if (action == Action::Create || action == Action::AddFile)
        return Icon::Add;
    if (action == Action::ConfigureFileGrowth || action == Action::ResizeFile ||
        action == Action::SetLogging || action == Action::SetForceLogging ||
        action == Action::ConfigureDb2Growth || action == Action::SetDb2Prefetch ||
        action == Action::SetAutoExtendSize || action == Action::SetFileLimit)
        return Icon::Settings;
    if (action == Action::Encrypt || action == Action::Decrypt)
        return Icon::Protection;
    return Icon::Edit;
}

bool isDestructiveAction(Action action) {
    return action == Action::Drop || action == Action::DropWithContents || action == Action::DropFile;
}

bool isSpaceScopedAction(Action action) {
    return action != Action::Create &&
           action != Action::SetDatabaseDefault &&
           action != Action::SetDatabaseTemporaryDefault &&
           action != Action::MoveIndex;
}

QString hintForAction(Family family, quesail::DatabaseKind kind, Action action, bool temporary, bool relative) {
    if (action == Action::DropWithContents)
        return quesail::trText(QStringLiteral("Db2 会永久删除该表空间及其中的数据，关联对象可能被删除或失效。"));
    if (action == Action::Drop) {
        if (family == Family::MySql)
            return quesail::trText(QStringLiteral("只能删除空表空间。MySQL 会移除关联的数据文件。"));
        if (family == Family::Oracle)
            return quesail::trText(QStringLiteral("只能删除空表空间。由 Oracle 管理的关联文件可能同时被删除。"));
        if (family == Family::OceanBaseOracle || family == Family::OceanBaseMySql)
            return quesail::trText(QStringLiteral("只能删除没有对象的逻辑表空间。物理存储由 OceanBase 管理。"));
        if (family == Family::Dameng)
            return quesail::trText(QStringLiteral("只能删除空表空间。达梦会同时移除该表空间的数据文件。"));
        if (family == Family::YashanDb)
            return quesail::trText(QStringLiteral("只能删除空表空间。崖山默认保留关联文件。"));
        if (family == Family::SqlServer)
            return quesail::trText(QStringLiteral("只能删除空文件组，且不能删除 PRIMARY 或默认文件组。"));
        if (family == Family::Informix)
            return quesail::trText(QStringLiteral("只能删除不包含数据库对象的空 Dbspace。"));
        if (family == Family::Oscar)
            return quesail::trText(QStringLiteral("删除表空间时会同时移除其内容与数据文件，请确认不再需要。"));
        if (family == Family::XuguDb)
            return quesail::trText(QStringLiteral("只能删除空表空间。"));
        return quesail::trText(QStringLiteral("只能删除空表空间。PostgreSQL 会移除目录中的表空间数据结构。"));
    }
    if (action == Action::Create && family == Family::SqlServer)
        return quesail::trText(QStringLiteral("在当前数据库中新增用户文件组，创建后可继续添加数据文件。"));
    if (action == Action::AddFile && family == Family::SqlServer)
        return quesail::trText(QStringLiteral("请填写逻辑文件名与 SQL Server 服务器上不存在的新 .ndf 文件路径。"));
    if (action == Action::Create && family == Family::Informix)
        return quesail::trText(QStringLiteral("通过 sysadmin:task 创建 Dbspace，Chunk 文件路径须位于服务器可访问目录。"));
    if (action == Action::AddFile && family == Family::Informix)
        return quesail::trText(QStringLiteral("通过 sysadmin:task 为当前 Dbspace 追加新的 Chunk 文件。"));
    if (action == Action::Create && (family == Family::Oscar || family == Family::XuguDb))
        return quesail::trText(QStringLiteral("请填写数据库服务器上可写的新数据文件路径与初始大小。"));
    if (action == Action::Create && family == Family::PostgreSql) {
        if (quesail::usesGaussJdbc(kind) || kind == quesail::DatabaseKind::GBase8c) {
            return relative
                ? quesail::trText(QStringLiteral("相对目录位于各节点数据目录的 pg_location 下，最多两级。"))
                : quesail::trText(QStringLiteral("请填写数据库服务账户可读写的服务器目录。"));
        }
        return quesail::trText(QStringLiteral("请填写 PostgreSQL 服务器上已存在的空目录，该目录应由数据库服务账户拥有。"));
    }
    if (action == Action::Create && (family == Family::OceanBaseOracle || family == Family::OceanBaseMySql))
        return quesail::trText(QStringLiteral("创建当前租户的逻辑表空间。物理存储由 OceanBase 管理。"));
    if (action == Action::Create && family == Family::Oracle) {
        return temporary
            ? quesail::trText(QStringLiteral("文件路径留空时，由 Oracle 创建临时文件（需要 OMF）。"))
            : quesail::trText(QStringLiteral("文件路径留空时，由 Oracle 创建数据文件（需要 OMF）。"));
    }
    if (action == Action::Create && family == Family::MySql)
        return quesail::trText(QStringLiteral("请填写 MySQL 服务器上的新 .ibd 文件名，或已配置的外部目录路径。"));
    if (action == Action::Create && family == Family::Db2)
        return quesail::trText(QStringLiteral("由 Db2 的默认存储组自动分配容器。"));
    if ((action == Action::Create || action == Action::AddFile) && family == Family::Dameng)
        return quesail::trText(QStringLiteral("请填写达梦服务器上的新数据文件路径。初始大小由服务器按数据库页大小校验。"));
    if (action == Action::RenameFile)
        return quesail::trText(QStringLiteral("重命名后可对照服务器文件位置，再将表空间联机。"));
    if (action == Action::DropFile)
        return quesail::trText(QStringLiteral("只允许移除可删除的空数据文件，成功后同时删除服务器文件。"));
    if (action == Action::ResizeFile)
        return quesail::trText(QStringLiteral("缩小文件时，服务器会检查新大小能否容纳已分配的数据页。"));
    if (action == Action::Offline)
        return quesail::trText(QStringLiteral("脱机后，位于此表空间中的对象暂时不可用。"));
    if (action == Action::ReadOnly)
        return quesail::trText(QStringLiteral("此表空间中的现有对象仍可读取，写入会被数据库拒绝。"));
    if (action == Action::Encrypt || action == Action::Decrypt)
        return quesail::trText(QStringLiteral("数据库会重写表空间中的数据，耗时取决于数据量及服务器加密配置。"));
    return {};
}

QString formatMiB(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("-");
    return QString::number(double(bytes) / 1048576.0, 'f', bytes % 1048576 == 0 ? 0 : 1);
}

} // namespace

TablespacePane::TablespacePane(quesail::ConnectionProfile profile,
                               const quesail::CatalogNode &initialNode,
                               std::optional<Action> initialAction,
                               ProfileResolver profileResolver,
                               MutatedCallback onMutated,
                               QWidget *parent)
    : WorkspacePane(parent),
      profile_(std::move(profile)),
      activeNode_(initialNode),
      profileResolver_(std::move(profileResolver)),
      onMutated_(std::move(onMutated)),
      family_(quesail::tablespaceFamily(profile_.driver)),
      meta_(quesail::tablespaceSurfaceMeta(profile_.driver)) {
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = !initialNode.database.isEmpty() ? initialNode.database : profile_.database;
    setObjectName(QStringLiteral("tablespacePane"));

    folderNode_.kind = meta_.folderKind;
    folderNode_.database = !initialNode.database.isEmpty() ? initialNode.database : profile_.database;
    folderNode_.schema = initialNode.schema;
    if (initialNode.kind == meta_.itemKind)
        spaces_.append(initialNode);

    buildUi();
    applyThemeStyles();
    focusNode(initialNode, initialAction);
}

TablespacePane::~TablespacePane() {
    if (cancel_)
        cancel_->store(true);
}

QJsonObject TablespacePane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("tablespacePane")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("database"), database},
        {QStringLiteral("tablespace"), activeNode_.object}
    };
}

void TablespacePane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyThemeStyles();
}

void TablespacePane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    // Header toolbar
    auto *header = new QHBoxLayout;
    header->setSpacing(8);
    iconLabel_ = new QLabel(this);
    iconLabel_->setPixmap(quesail::ui::databaseIcon(profile_.driver).pixmap(20, 20));
    titleLabel_ = new QLabel(QStringLiteral("%1 · %2").arg(meta_.paneTitlePrefix, profile_.name), this);
    quesail::ui::applyRelativeFont(titleLabel_, 1, true);

    spaceSelect_ = new quesail::ui::Select(this);
    spaceSelect_->setObjectName(QStringLiteral("tablespacePaneSelector"));
    spaceSelect_->setMinimumWidth(190);
    spaceSelect_->setProperty("i18nSkip", true);

    newSpaceBtn_ = new quesail::ui::PushButton(
        meta_.newActionLabel.isEmpty() ? quesail::trText(QStringLiteral("新建表空间")) : meta_.newActionLabel, this);
    newSpaceBtn_->setObjectName(QStringLiteral("tablespacePaneNewBtn"));
    newSpaceBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false));
    newSpaceBtn_->setVisible(!meta_.readOnlySurface && !meta_.newActionLabel.isEmpty());

    refreshBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("tablespacePaneRefreshBtn"));
    refreshBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Refresh, false));

    header->addWidget(iconLabel_);
    header->addWidget(titleLabel_);
    header->addStretch(1);
    header->addWidget(new QLabel(meta_.entityLabel, this));
    header->addWidget(spaceSelect_);
    header->addWidget(newSpaceBtn_);
    header->addWidget(refreshBtn_);
    root->addLayout(header);

    // Main vertical splitter: overview (top) + action workbench (bottom)
    auto *vSplit = new QSplitter(Qt::Vertical, this);
    vSplit->setChildrenCollapsible(false);

    // Upper overview: Properties + Datafiles side-by-side
    auto *overviewSplit = new QSplitter(Qt::Horizontal, vSplit);
    overviewSplit->setChildrenCollapsible(false);

    auto *propsCard = new QFrame(overviewSplit);
    auto *propsLayout = new QVBoxLayout(propsCard);
    propsLayout->setContentsMargins(8, 8, 8, 8);
    propsLayout->setSpacing(6);
    propsLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("属性概览")), propsCard));
    propsTree_ = new QTreeWidget(propsCard);
    propsTree_->setObjectName(QStringLiteral("tablespacePropsTree"));
    propsTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("属性")),
        quesail::trText(QStringLiteral("值"))
    });
    propsTree_->setRootIsDecorated(false);
    propsTree_->setAlternatingRowColors(true);
    propsTree_->header()->setStretchLastSection(true);
    propsTree_->setColumnWidth(0, 140);
    propsTree_->setProperty("i18nSkip", true);
    propsLayout->addWidget(propsTree_, 1);

    auto *filesCard = new QFrame(overviewSplit);
    auto *filesLayout = new QVBoxLayout(filesCard);
    filesLayout->setContentsMargins(8, 8, 8, 8);
    filesLayout->setSpacing(6);
    filesLayout->addWidget(new QLabel(meta_.filesSectionTitle, filesCard));
    filesTree_ = new QTreeWidget(filesCard);
    filesTree_->setObjectName(QStringLiteral("tablespaceFilesTree"));
    filesTree_->setHeaderLabels(QStringList{
        meta_.readOnlySurface ? quesail::trText(QStringLiteral("磁盘 / 路径")) : quesail::trText(QStringLiteral("文件路径")),
        quesail::trText(QStringLiteral("大小 (MiB)")),
        meta_.readOnlySurface ? quesail::trText(QStringLiteral("状态与容量")) : quesail::trText(QStringLiteral("自动扩展")),
        quesail::trText(QStringLiteral("步长")),
        quesail::trText(QStringLiteral("上限 (MiB)"))
    });
    filesTree_->setRootIsDecorated(false);
    filesTree_->setAlternatingRowColors(true);
    filesTree_->header()->setStretchLastSection(true);
    filesTree_->setColumnWidth(0, 260);
    filesTree_->setProperty("i18nSkip", true);
    filesLayout->addWidget(filesTree_, 1);

    overviewSplit->setStretchFactor(0, 2);
    overviewSplit->setStretchFactor(1, 3);
    vSplit->addWidget(overviewSplit);

    // Lower workbench: left action list + right form & SQL preview
    auto *workSplit = new QSplitter(Qt::Horizontal, vSplit);
    workSplit->setChildrenCollapsible(false);

    auto *leftBox = new QFrame(workSplit);
    auto *leftLayout = new QVBoxLayout(leftBox);
    leftLayout->setContentsMargins(8, 8, 8, 8);
    leftLayout->setSpacing(6);
    leftLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("管理操作")), leftBox));
    actionList_ = new QListWidget(leftBox);
    actionList_->setObjectName(QStringLiteral("tablespaceActionList"));
    actionList_->setMinimumWidth(185);
    actionList_->setMaximumWidth(260);
    actionList_->setSpacing(2);
    leftLayout->addWidget(actionList_, 1);

    auto *rightScroll = new QScrollArea(workSplit);
    rightScroll->setWidgetResizable(true);
    rightScroll->setFrameShape(QFrame::NoFrame);
    auto *rightBox = new QWidget(rightScroll);
    auto *rightLayout = new QVBoxLayout(rightBox);
    rightLayout->setContentsMargins(10, 8, 10, 8);
    rightLayout->setSpacing(8);

    actionTitle_ = new QLabel(rightBox);
    QFont actFont = actionTitle_->font();
    actFont.setBold(true);
    actionTitle_->setFont(actFont);
    actionHint_ = new QLabel(rightBox);
    actionHint_->setWordWrap(true);
    rightLayout->addWidget(actionTitle_);
    rightLayout->addWidget(actionHint_);

    form_ = new QFormLayout;
    form_->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form_->setHorizontalSpacing(12);
    form_->setVerticalSpacing(8);

    nameInput_ = new quesail::ui::TextInput(rightBox);
    nameInput_->setObjectName(QStringLiteral("tablespaceName"));
    form_->addRow(meta_.entityLabel, nameInput_);

    ownerInput_ = new quesail::ui::TextInput(rightBox);
    ownerInput_->setObjectName(QStringLiteral("tablespaceOwner"));
    form_->addRow(quesail::trText(QStringLiteral("所有者")), ownerInput_);

    typeSelect_ = new quesail::ui::Select(rightBox);
    typeSelect_->setObjectName(QStringLiteral("tablespaceType"));
    typeSelect_->addItems(family_ == Family::Db2
                              ? QStringList{quesail::trText(QStringLiteral("常规")),
                                            quesail::trText(QStringLiteral("大型")),
                                            quesail::trText(QStringLiteral("用户临时"))}
                              : family_ == Family::Informix
                                    ? QStringList{quesail::trText(QStringLiteral("普通 Dbspace")),
                                                  quesail::trText(QStringLiteral("临时 Dbspace"))}
                                    : QStringList{quesail::trText(QStringLiteral("永久")),
                                                  quesail::trText(QStringLiteral("临时"))});
    form_->addRow(quesail::trText(QStringLiteral("类型")), typeSelect_);

    bigfileCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("使用单个大文件")), rightBox);
    bigfileCheck_->setObjectName(QStringLiteral("tablespaceBigfile"));
    form_->addRow(quesail::trText(QStringLiteral("大文件模式")), bigfileCheck_);

    logicalFileNameInput_ = new quesail::ui::TextInput(rightBox);
    logicalFileNameInput_->setObjectName(QStringLiteral("tablespaceLogicalFileName"));
    form_->addRow(quesail::trText(QStringLiteral("逻辑文件名")), logicalFileNameInput_);

    locationInput_ = new quesail::ui::TextInput(rightBox);
    locationInput_->setObjectName(QStringLiteral("tablespaceLocation"));
    form_->addRow((family_ == Family::PostgreSql || family_ == Family::GBase8a)
                      ? quesail::trText(QStringLiteral("服务器目录"))
                      : family_ == Family::Informix
                            ? quesail::trText(QStringLiteral("Chunk 路径"))
                            : quesail::trText(QStringLiteral("数据文件")),
                  locationInput_);

    newFilePathInput_ = new quesail::ui::TextInput(rightBox);
    newFilePathInput_->setObjectName(QStringLiteral("tablespaceNewFilePath"));
    form_->addRow(quesail::trText(QStringLiteral("新服务器路径")), newFilePathInput_);

    segmentLocationsInput_ = new quesail::ui::MultiLineInput(rightBox);
    segmentLocationsInput_->setObjectName(QStringLiteral("tablespaceSegmentLocations"));
    segmentLocationsInput_->setMaximumHeight(68);
    form_->addRow(quesail::trText(QStringLiteral("分段目录")), segmentLocationsInput_);

    encryptionSelect_ = new quesail::ui::Select(rightBox);
    encryptionSelect_->setObjectName(QStringLiteral("tablespaceEncryption"));
    encryptionSelect_->addItem(quesail::trText(QStringLiteral("不加密")), QString{});
    for (const QString &alg : QStringList{QStringLiteral("AES-256"), QStringLiteral("AES-128"),
                                          QStringLiteral("AES-192"), QStringLiteral("SM4-CBC")}) {
        encryptionSelect_->addItem(alg, alg);
    }
    form_->addRow(quesail::trText(QStringLiteral("加密算法")), encryptionSelect_);

    relativeCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("使用相对目录")), rightBox);
    relativeCheck_->setObjectName(QStringLiteral("tablespaceRelativeLocation"));
    form_->addRow(QString{}, relativeCheck_);

    fileSelect_ = new quesail::ui::Select(rightBox);
    fileSelect_->setObjectName(QStringLiteral("tablespaceDataFile"));
    fileSelect_->setProperty("i18nSkip", true);
    form_->addRow(quesail::trText(QStringLiteral("目标数据文件")), fileSelect_);

    sizeSpin_ = new quesail::ui::NumberInput(rightBox);
    sizeSpin_->setObjectName(QStringLiteral("tablespaceSize"));
    sizeSpin_->setRange(1, 67108864);
    sizeSpin_->setValue(64);
    sizeSpin_->setSuffix(QStringLiteral(" MiB"));
    form_->addRow(quesail::trText(QStringLiteral("大小")), sizeSpin_);

    fileLimitSpin_ = new quesail::ui::NumberInput(rightBox);
    fileLimitSpin_->setObjectName(QStringLiteral("tablespaceFileLimit"));
    fileLimitSpin_->setRange(64, 8191);
    fileLimitSpin_->setValue(64);
    form_->addRow(quesail::trText(QStringLiteral("文件数量上限")), fileLimitSpin_);

    autoExtendCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("启用自动扩展")), rightBox);
    autoExtendCheck_->setObjectName(QStringLiteral("tablespaceAutoExtend"));
    form_->addRow(quesail::trText(QStringLiteral("自动扩展")), autoExtendCheck_);

    growthStepSpin_ = new quesail::ui::NumberInput(rightBox);
    growthStepSpin_->setObjectName(QStringLiteral("tablespaceGrowthStep"));
    growthStepSpin_->setRange(1, 2048 * 1024);
    growthStepSpin_->setValue(family_ == Family::Dameng ? 1 : 1024);
    growthStepSpin_->setSuffix(family_ == Family::Dameng ? QStringLiteral(" MiB") : QStringLiteral(" KiB"));
    form_->addRow(quesail::trText(QStringLiteral("扩展步长")), growthStepSpin_);

    growthUnlimitedCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("不限最大文件大小")), rightBox);
    growthUnlimitedCheck_->setObjectName(QStringLiteral("tablespaceGrowthUnlimited"));
    form_->addRow(QString{}, growthUnlimitedCheck_);

    growthLimitSpin_ = new quesail::ui::NumberInput(rightBox);
    growthLimitSpin_->setObjectName(QStringLiteral("tablespaceGrowthLimit"));
    growthLimitSpin_->setRange(1, 67108864);
    growthLimitSpin_->setValue(256);
    growthLimitSpin_->setSuffix(QStringLiteral(" MiB"));
    form_->addRow(quesail::trText(QStringLiteral("最大文件大小")), growthLimitSpin_);

    damengCacheSelect_ = new quesail::ui::Select(rightBox);
    damengCacheSelect_->setObjectName(QStringLiteral("tablespaceDamengCache"));
    damengCacheSelect_->addItem(quesail::trText(QStringLiteral("使用服务器默认")), QString{});
    damengCacheSelect_->addItem(QStringLiteral("NORMAL"), QStringLiteral("NORMAL"));
    damengCacheSelect_->addItem(QStringLiteral("KEEP"), QStringLiteral("KEEP"));
    form_->addRow(quesail::trText(QStringLiteral("缓冲策略")), damengCacheSelect_);

    loggingCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("启用")), rightBox);
    loggingCheck_->setObjectName(QStringLiteral("tablespaceLoggingEnabled"));
    form_->addRow(quesail::trText(QStringLiteral("日志设置")), loggingCheck_);

    commentInput_ = new quesail::ui::MultiLineInput(rightBox);
    commentInput_->setObjectName(QStringLiteral("tablespaceComment"));
    commentInput_->setMaximumHeight(72);
    form_->addRow(quesail::trText(QStringLiteral("注释")), commentInput_);

    maxSizeInput_ = new quesail::ui::TextInput(rightBox);
    maxSizeInput_->setObjectName(QStringLiteral("tablespaceMaxSize"));
    form_->addRow(quesail::trText(QStringLiteral("容量上限")), maxSizeInput_);

    db2ResizeSelect_ = new quesail::ui::Select(rightBox);
    db2ResizeSelect_->setObjectName(QStringLiteral("db2TablespaceAutoResize"));
    db2ResizeSelect_->addItems(QStringList{
        quesail::trText(QStringLiteral("请选择")),
        quesail::trText(QStringLiteral("开启")),
        quesail::trText(QStringLiteral("关闭"))
    });
    form_->addRow(quesail::trText(QStringLiteral("自动增长")), db2ResizeSelect_);

    db2IncreaseInput_ = new quesail::ui::TextInput(rightBox);
    db2IncreaseInput_->setObjectName(QStringLiteral("db2TablespaceIncrease"));
    form_->addRow(quesail::trText(QStringLiteral("每次增长")), db2IncreaseInput_);

    plannerOptionSelect_ = new quesail::ui::Select(rightBox);
    plannerOptionSelect_->setObjectName(QStringLiteral("tablespacePlannerOption"));
    plannerOptionSelect_->addItems(quesail::tablespacePlannerOptions(profile_.driver));
    form_->addRow(quesail::trText(QStringLiteral("规划参数")), plannerOptionSelect_);

    plannerValueInput_ = new quesail::ui::TextInput(rightBox);
    plannerValueInput_->setObjectName(QStringLiteral("tablespacePlannerCost"));
    form_->addRow(quesail::trText(QStringLiteral("参数值")), plannerValueInput_);

    replicaInput_ = new quesail::ui::MultiLineInput(rightBox);
    replicaInput_->setObjectName(QStringLiteral("tablespaceReplicaPlacement"));
    replicaInput_->setMaximumHeight(72);
    form_->addRow(quesail::trText(QStringLiteral("主副本放置")), replicaInput_);

    readReplicaInput_ = new quesail::ui::MultiLineInput(rightBox);
    readReplicaInput_->setObjectName(QStringLiteral("tablespaceReadReplicaPlacement"));
    readReplicaInput_->setMaximumHeight(72);
    form_->addRow(quesail::trText(QStringLiteral("只读副本放置")), readReplicaInput_);

    confirmInput_ = new quesail::ui::TextInput(rightBox);
    confirmInput_->setObjectName(QStringLiteral("confirmNamespaceDrop"));
    confirmInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入完整表空间名称或文件路径以确认")));
    form_->addRow(quesail::trText(QStringLiteral("确认名称")), confirmInput_);

    rightLayout->addLayout(form_);

    rightLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("SQL 预览")), rightBox));
    sqlPreview_ = new QPlainTextEdit(rightBox);
    sqlPreview_->setObjectName(QStringLiteral("tablespaceSqlPreview"));
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setMinimumHeight(88);
    sqlPreview_->setMaximumHeight(160);
    sqlPreview_->setProperty("i18nSkip", true);
    rightLayout->addWidget(sqlPreview_);

    rightScroll->setWidget(rightBox);
    workSplit->addWidget(leftBox);
    workSplit->addWidget(rightScroll);
    workSplit->setStretchFactor(0, 1);
    workSplit->setStretchFactor(1, 3);
    vSplit->addWidget(workSplit);

    vSplit->setStretchFactor(0, 2);
    vSplit->setStretchFactor(1, 3);
    root->addWidget(vSplit, 1);

    // Footer bar
    auto *footer = new QHBoxLayout;
    footer->setSpacing(8);
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("tablespacePaneStatus"));
    statusLabel_->setWordWrap(true);
    copySqlBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制 SQL")), this);
    copySqlBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Copy, false));
    stopBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("停止")), this);
    stopBtn_->setEnabled(false);
    executeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行")), this);
    executeBtn_->setObjectName(QStringLiteral("tablespacePaneExecuteBtn"));
    executeBtn_->setEnabled(false);
    executeBtn_->setVisible(!meta_.readOnlySurface);
    stopBtn_->setVisible(!meta_.readOnlySurface);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(copySqlBtn_);
    footer->addWidget(stopBtn_);
    footer->addWidget(executeBtn_);
    root->addLayout(footer);

    // Signal wiring
    connect(newSpaceBtn_, &QPushButton::clicked, this, [this] {
        focusNode(folderNode_, Action::Create);
    });
    connect(refreshBtn_, &QPushButton::clicked, this, &TablespacePane::refresh);
    connect(spaceSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx < 0 || idx >= int(spaces_.size()))
            return;
        const quesail::CatalogNode chosen = spaces_.at(idx);
        createMode_ = false;
        activeNode_ = chosen;
        details_ = {};
        populateActionList(std::nullopt);
        loadDetailsAsync();
    });
    connect(actionList_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0)
            return;
        auto *item = actionList_->item(row);
        if (!item)
            return;
        selectAction(static_cast<Action>(item->data(Qt::UserRole).toInt()));
    });
    connect(filesTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *cur, QTreeWidgetItem *) {
        if (!cur)
            return;
        const QString id = cur->data(0, Qt::UserRole).toString();
        if (id.isEmpty())
            return;
        for (int i = 0; i < fileSelect_->count(); ++i) {
            if (fileSelect_->itemData(i).toMap().value(QStringLiteral("identity")).toString() == id) {
                fileSelect_->setCurrentIndex(i);
                break;
            }
        }
    });

    auto onChanged = [this] { rebuildPreview(); };
    for (QLineEdit *edit : {static_cast<QLineEdit *>(nameInput_), static_cast<QLineEdit *>(ownerInput_),
                            static_cast<QLineEdit *>(logicalFileNameInput_),
                            static_cast<QLineEdit *>(locationInput_), static_cast<QLineEdit *>(newFilePathInput_),
                            static_cast<QLineEdit *>(maxSizeInput_), static_cast<QLineEdit *>(db2IncreaseInput_),
                            static_cast<QLineEdit *>(plannerValueInput_), static_cast<QLineEdit *>(confirmInput_)}) {
        connect(edit, &QLineEdit::textChanged, this, onChanged);
    }
    for (QPlainTextEdit *edit : {static_cast<QPlainTextEdit *>(segmentLocationsInput_),
                                 static_cast<QPlainTextEdit *>(commentInput_),
                                 static_cast<QPlainTextEdit *>(replicaInput_),
                                 static_cast<QPlainTextEdit *>(readReplicaInput_)}) {
        connect(edit, &QPlainTextEdit::textChanged, this, onChanged);
    }
    for (QComboBox *combo : {static_cast<QComboBox *>(typeSelect_), static_cast<QComboBox *>(encryptionSelect_),
                             static_cast<QComboBox *>(fileSelect_), static_cast<QComboBox *>(damengCacheSelect_),
                             static_cast<QComboBox *>(db2ResizeSelect_), static_cast<QComboBox *>(plannerOptionSelect_)}) {
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, onChanged);
    }
    for (QAbstractButton *chk : {static_cast<QAbstractButton *>(bigfileCheck_),
                                 static_cast<QAbstractButton *>(relativeCheck_),
                                 static_cast<QAbstractButton *>(autoExtendCheck_),
                                 static_cast<QAbstractButton *>(growthUnlimitedCheck_),
                                 static_cast<QAbstractButton *>(loggingCheck_)}) {
        connect(chk, &QAbstractButton::toggled, this, onChanged);
    }
    for (auto *spin : {sizeSpin_, fileLimitSpin_, growthStepSpin_, growthLimitSpin_}) {
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, onChanged);
    }

    connect(copySqlBtn_, &QPushButton::clicked, this, [this] {
        if (lastGeneratedSql_.isEmpty())
            return;
        if (auto *cb = QApplication::clipboard())
            cb->setText(lastGeneratedSql_);
        setStatus(quesail::trText(QStringLiteral("已复制 SQL")), false, true);
    });
    connect(stopBtn_, &QPushButton::clicked, this, [this] {
        if (cancel_)
            cancel_->store(true);
        setStatus(quesail::trText(QStringLiteral("正在停止")));
    });
    connect(executeBtn_, &QPushButton::clicked, this, &TablespacePane::executeCurrentAction);
}

void TablespacePane::applyThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    actionHint_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
}

void TablespacePane::updateHeaderTitle() {
    const QString dbSuffix = (meta_.databaseScoped && !folderNode_.database.isEmpty())
        ? QStringLiteral(" / ") + folderNode_.database : QString{};
    if (createMode_ || activeNode_.object.isEmpty())
        titleLabel_->setText(QStringLiteral("%1 · %2%3").arg(meta_.paneTitlePrefix, profile_.name, dbSuffix));
    else
        titleLabel_->setText(QStringLiteral("%1 · %2%3 / %4").arg(meta_.paneTitlePrefix, profile_.name, dbSuffix, activeNode_.object));
}

void TablespacePane::focusNode(const quesail::CatalogNode &node, std::optional<Action> initialAction) {
    if (!node.database.isEmpty()) {
        folderNode_.database = node.database;
        database = node.database;
    }
    if (!node.schema.isEmpty())
        folderNode_.schema = node.schema;

    createMode_ = !meta_.readOnlySurface &&
                  ((initialAction && *initialAction == Action::Create) || node.kind == meta_.folderKind);
    if (createMode_) {
        activeNode_ = folderNode_;
    } else if (node.kind == meta_.itemKind) {
        activeNode_ = node;
        bool found = false;
        for (const auto &s : spaces_) {
            if (s.object == node.object) {
                found = true;
                break;
            }
        }
        if (!found)
            spaces_.prepend(node);
    } else {
        activeNode_ = folderNode_;
    }

    updateHeaderTitle();
    populateSpacesCombo();
    populateActionList(createMode_ ? std::optional<Action>(Action::Create) : initialAction);
    loadSpacesAsync();
    if (!createMode_ && activeNode_.kind == meta_.itemKind)
        loadDetailsAsync();
}

void TablespacePane::refresh() {
    loadSpacesAsync();
    if (!createMode_ && activeNode_.kind == meta_.itemKind)
        loadDetailsAsync();
}

void TablespacePane::populateSpacesCombo() {
    const QSignalBlocker blocker(spaceSelect_);
    spaceSelect_->clear();
    int matchIdx = -1;
    for (int i = 0; i < int(spaces_.size()); ++i) {
        spaceSelect_->addItem(spaces_.at(i).object, spaces_.at(i).object);
        if (!createMode_ && spaces_.at(i).object == activeNode_.object)
            matchIdx = i;
    }
    if (matchIdx >= 0)
        spaceSelect_->setCurrentIndex(matchIdx);
    spaceSelect_->setEnabled(!spaces_.isEmpty());
}

void TablespacePane::populateActionList(std::optional<Action> preferredAction) {
    const QSignalBlocker blocker(actionList_);
    actionList_->clear();
    QVector<Action> actions;
    if (meta_.readOnlySurface) {
        form_->parentWidget()->setVisible(true);
        for (int i = 0; i < form_->rowCount(); ++i) {
            if (auto *li = form_->itemAt(i, QFormLayout::LabelRole); li && li->widget()) li->widget()->setVisible(false);
            if (auto *fi = form_->itemAt(i, QFormLayout::FieldRole); fi && fi->widget()) fi->widget()->setVisible(false);
        }
        actionTitle_->setText(quesail::trText(QStringLiteral("只读概览")));
        actionHint_->setText(quesail::trText(QStringLiteral("当前引擎的存储策略由服务端配置管理，此处仅提供策略卷与关联磁盘的只读查看。")));
        actionHint_->setVisible(true);
        sqlPreview_->setPlainText(details_.sql);
        lastGeneratedSql_ = details_.sql;
        copySqlBtn_->setEnabled(!details_.sql.isEmpty());
        executeBtn_->setEnabled(false);
        return;
    }
    if (createMode_) {
        actions.append(Action::Create);
    } else {
        const auto available = quesail::tablespaceActions(profile_, activeNode_);
        for (const Action a : available) {
            if (isSpaceScopedAction(a) || (family_ == Family::SqlServer && a == Action::SetDatabaseDefault))
                actions.append(a);
        }
        if (actions.isEmpty() && quesail::tablespaceActions(profile_, folderNode_).contains(Action::Create))
            actions.append(Action::Create);
    }

    int targetRow = 0;
    for (int i = 0; i < int(actions.size()); ++i) {
        const Action a = actions.at(i);
        auto *item = new QListWidgetItem(
            quesail::ui::quickActionIcon(iconForAction(a), false),
            quesail::tablespaceActionName(a),
            actionList_);
        item->setData(Qt::UserRole, static_cast<int>(a));
        if (preferredAction && *preferredAction == a)
            targetRow = i;
    }
    if (actionList_->count() > 0) {
        actionList_->setCurrentRow(targetRow);
        const Action chosen = static_cast<Action>(actionList_->item(targetRow)->data(Qt::UserRole).toInt());
        selectAction(chosen);
    } else {
        actionTitle_->setText(quesail::trText(QStringLiteral("当前表空间无可管理操作")));
        actionHint_->clear();
        sqlPreview_->clear();
        executeBtn_->setEnabled(false);
    }
}

void TablespacePane::setRowVisible(QWidget *fieldWidget, bool visible) {
    if (!form_ || !fieldWidget)
        return;
    fieldWidget->setVisible(visible);
    if (QWidget *label = form_->labelForField(fieldWidget))
        label->setVisible(visible);
}

void TablespacePane::selectAction(Action action) {
    activeAction_ = action;
    actionTitle_->setText(quesail::tablespaceActionName(action));
    configureFormForAction();
    rebuildPreview();
}

void TablespacePane::configureFormForAction() {
    const Action a = activeAction_;
    const bool isCreate = (a == Action::Create);
    const bool isDrop = isDestructiveAction(a);
    const bool isDropFile = (a == Action::DropFile);
    const bool isRenameFile = (a == Action::RenameFile);
    const bool isResizeFile = (a == Action::ResizeFile);
    const bool isCfgGrowth = (a == Action::ConfigureFileGrowth);
    const bool selectFile = isCfgGrowth || isResizeFile || isDropFile || isRenameFile;
    const bool damengGrowth = (family_ == Family::Dameng) && (isCreate || a == Action::AddFile);
    const bool extCreateGrowth = (family_ == Family::Oscar || family_ == Family::XuguDb) && isCreate;
    const bool hasGrowth = isCfgGrowth || damengGrowth || extCreateGrowth;
    const bool setLogging = (a == Action::SetLogging || a == Action::SetForceLogging);

    setRowVisible(nameInput_, isCreate || a == Action::Rename);
    if (isCreate) {
        nameInput_->clear();
    } else if (a == Action::Rename) {
        nameInput_->setText(activeNode_.object);
    }
    setRowVisible(ownerInput_, a == Action::SetOwner || (isCreate && family_ == Family::PostgreSql));
    if (a == Action::SetOwner)
        ownerInput_->setText(activeNode_.tableProperties.value(QStringLiteral("owner")).toString());

    setRowVisible(typeSelect_, isCreate && (family_ == Family::Oracle || family_ == Family::Db2 ||
                                            family_ == Family::YashanDb || family_ == Family::Informix ||
                                            family_ == Family::Oscar));
    setRowVisible(bigfileCheck_, isCreate && family_ == Family::Oracle);

    setRowVisible(logicalFileNameInput_, family_ == Family::SqlServer && a == Action::AddFile);
    if (family_ == Family::SqlServer && a == Action::AddFile)
        logicalFileNameInput_->clear();

    const bool showLocation = (isCreate && family_ != Family::Db2 && family_ != Family::OceanBaseOracle &&
                               family_ != Family::OceanBaseMySql && family_ != Family::Yugabyte &&
                               family_ != Family::SqlServer) ||
                              a == Action::AddFile;
    setRowVisible(locationInput_, showLocation);
    if (isCreate)
        locationInput_->clear();

    setRowVisible(newFilePathInput_, isRenameFile);
    setRowVisible(segmentLocationsInput_, isCreate && profile_.driver == quesail::DatabaseKind::Cloudberry);
    setRowVisible(encryptionSelect_, (family_ == Family::OceanBaseOracle || family_ == Family::OceanBaseMySql) &&
                                         (isCreate || a == Action::Encrypt));
    setRowVisible(relativeCheck_, isCreate && (quesail::usesGaussJdbc(profile_.driver) ||
                                               profile_.driver == quesail::DatabaseKind::GBase8c));
    setRowVisible(fileSelect_, selectFile);

    const bool showSize = (isCreate && (family_ == Family::Oracle || family_ == Family::Dameng ||
                                        family_ == Family::YashanDb || family_ == Family::Informix ||
                                        family_ == Family::Oscar || family_ == Family::XuguDb)) ||
                          a == Action::AddFile || isResizeFile || a == Action::Shrink || a == Action::SetAutoExtendSize;
    setRowVisible(sizeSpin_, showSize);
    setRowVisible(fileLimitSpin_, a == Action::SetFileLimit);
    setRowVisible(autoExtendCheck_, hasGrowth);
    setRowVisible(growthStepSpin_, hasGrowth);
    setRowVisible(growthUnlimitedCheck_, hasGrowth && (family_ == Family::Dameng || family_ == Family::SqlServer ||
                                                       family_ == Family::Oscar || family_ == Family::XuguDb));
    setRowVisible(growthLimitSpin_, hasGrowth);
    if (damengGrowth) {
        autoExtendCheck_->setChecked(true);
        growthUnlimitedCheck_->setChecked(true);
    }
    setRowVisible(damengCacheSelect_, isCreate && family_ == Family::Dameng);

    setRowVisible(loggingCheck_, setLogging);
    if (setLogging) {
        oldLogging_ = (a == Action::SetLogging)
                          ? (activeNode_.tableProperties.value(QStringLiteral("logging")).toString() == QLatin1String("LOGGING"))
                          : (activeNode_.tableProperties.value(QStringLiteral("forceLogging")).toString() == QLatin1String("YES"));
        loggingCheck_->setChecked(oldLogging_);
    }

    setRowVisible(commentInput_, a == Action::SetComment);
    if (a == Action::SetComment)
        commentInput_->setPlainText(activeNode_.comment);

    const bool showMaxSize = (a == Action::ResizeMaxSize) ||
                             (a == Action::ConfigureDb2Growth) ||
                             (isCreate && (family_ == Family::GBase8a ||
                                           quesail::hasGaussDatabaseNode(profile_.driver) ||
                                           quesail::usesGaussWireCatalog(profile_.driver)));
    setRowVisible(maxSizeInput_, showMaxSize);
    setRowVisible(db2ResizeSelect_, a == Action::ConfigureDb2Growth);
    setRowVisible(db2IncreaseInput_, a == Action::ConfigureDb2Growth);
    setRowVisible(plannerOptionSelect_, a == Action::SetPlannerCost);
    setRowVisible(plannerValueInput_, a == Action::SetPlannerCost || a == Action::SetDb2Prefetch);
    setRowVisible(replicaInput_, family_ == Family::Yugabyte && (isCreate || a == Action::SetReplicaPlacement));
    setRowVisible(readReplicaInput_, family_ == Family::Yugabyte && (isCreate || a == Action::SetReadReplicaPlacement));

    setRowVisible(confirmInput_, isDrop);
    confirmInput_->clear();
    confirmInput_->setPlaceholderText(isDropFile
                                        ? (family_ == Family::SqlServer
                                               ? quesail::trText(QStringLiteral("输入完整逻辑文件名"))
                                               : quesail::trText(QStringLiteral("输入完整服务器文件路径")))
                                        : (family_ == Family::SqlServer
                                               ? quesail::trText(QStringLiteral("输入完整文件组名称"))
                                               : quesail::trText(QStringLiteral("输入完整表空间名称"))));

    executeBtn_->setText(quesail::tablespaceActionName(a));
}

QString TablespacePane::currentFileIdentity() const {
    return fileSelect_->currentData().toMap().value(QStringLiteral("identity")).toString();
}

quesail::TablespaceRequest TablespacePane::buildRequest(bool *growthChangedOut) const {
    quesail::TablespaceRequest req;
    const Action a = activeAction_;
    req.action = a;
    req.name = nameInput_->text().trimmed();
    req.owner = ownerInput_->text().trimmed();
    req.logicalFileName = logicalFileNameInput_->text().trimmed();
    req.location = locationInput_->text().trimmed();
    req.newFilePath = newFilePathInput_->text().trimmed();
    req.segmentLocations = segmentLocationsInput_->toPlainText();
    req.encryption = encryptionSelect_->currentData().toString();
    req.comment = commentInput_->toPlainText();
    req.plannerOption = plannerOptionSelect_->currentText();
    req.plannerValue = plannerValueInput_->text();
    req.maxSize = maxSizeInput_->text();
    req.replicaPlacement = replicaInput_->toPlainText();
    req.readReplicaPlacement = readReplicaInput_->toPlainText();
    req.confirmation = confirmInput_->text();
    req.enableSetting = loggingCheck_->isChecked();
    req.sizeMiB = sizeSpin_->value();
    req.fileLimit = fileLimitSpin_->value();
    req.bigfile = bigfileCheck_->isChecked();
    req.relative = relativeCheck_->isChecked();
    req.damengCache = damengCacheSelect_->currentData().toString();
    req.temporary = (family_ == Family::Oracle || family_ == Family::YashanDb ||
                     family_ == Family::Informix || family_ == Family::Oscar) &&
                    typeSelect_->currentIndex() == 1;
    if (family_ == Family::Db2 && a == Action::Create) {
        using T = quesail::Db2TablespaceType;
        req.db2Type = typeSelect_->currentIndex() == 1 ? T::Large
                    : typeSelect_->currentIndex() == 2 ? T::UserTemporary
                                                       : T::Regular;
    }
    if (a == Action::ConfigureDb2Growth) {
        req.autoExtend = (db2ResizeSelect_->currentIndex() == 1);
        req.db2IncreaseSize = req.autoExtend ? db2IncreaseInput_->text() : QString{};
        if (!req.autoExtend)
            req.maxSize.clear();
    }

    const int stepUnitKiB = (family_ == Family::Dameng) ? 1024 : 1;
    const bool hasGrowth = (a == Action::ConfigureFileGrowth) ||
                           ((family_ == Family::Dameng) && (a == Action::Create || a == Action::AddFile)) ||
                           ((family_ == Family::Oscar || family_ == Family::XuguDb) && a == Action::Create);
    if (hasGrowth) {
        req.growthExplicit = true;
        req.autoExtend = autoExtendCheck_->isChecked();
        req.growthUnlimited = growthUnlimitedCheck_->isChecked();
        req.growthStepKiB = growthStepSpin_->value() * stepUnitKiB;
        req.growthLimitMiB = growthLimitSpin_->value();
    }

    bool growthChanged = true;
    const bool selectFile = (a == Action::ConfigureFileGrowth || a == Action::ResizeFile ||
                             a == Action::DropFile || a == Action::RenameFile);
    if (selectFile) {
        const auto info = fileSelect_->currentData().toMap();
        req.location = info.value(QStringLiteral("path")).toString();
        req.fileIdentity = info.value(QStringLiteral("identity")).toString();
        if (a == Action::ConfigureFileGrowth) {
            const bool wasUnlimited = (family_ == Family::Dameng) &&
                                      info.value(QStringLiteral("autoExtend")).toBool() &&
                                      info.value(QStringLiteral("limitBytes")).toLongLong() <= 0;
            growthChanged = req.autoExtend != info.value(QStringLiteral("autoExtend")).toBool() ||
                            (req.autoExtend &&
                             (req.growthStepKiB != info.value(QStringLiteral("stepKiB")).toInt() ||
                              req.growthUnlimited != wasUnlimited ||
                              (!req.growthUnlimited &&
                               qint64(req.growthLimitMiB) * 1048576 != info.value(QStringLiteral("limitBytes")).toLongLong())));
        } else if (a == Action::ResizeFile) {
            growthChanged = qint64(req.sizeMiB) * 1048576 != info.value(QStringLiteral("sizeBytes")).toLongLong();
        }
    }
    if (growthChangedOut)
        *growthChangedOut = growthChanged;
    return req;
}

void TablespacePane::rebuildPreview() {
    if (meta_.readOnlySurface) {
        sqlPreview_->setPlainText(details_.sql);
        lastGeneratedSql_ = details_.sql;
        copySqlBtn_->setEnabled(!details_.sql.isEmpty());
        executeBtn_->setEnabled(false);
        return;
    }
    bool growthChanged = true;
    const auto req = buildRequest(&growthChanged);
    const Action a = req.action;
    const quesail::CatalogNode &sqlNode = (a == Action::Create) ? folderNode_ : activeNode_;

    const QString hint = hintForAction(family_, profile_.driver, a, req.temporary, req.relative);
    actionHint_->setText(hint);
    actionHint_->setVisible(!hint.isEmpty());

    const bool hasGrowth = (a == Action::ConfigureFileGrowth) ||
                           ((family_ == Family::Dameng) && (a == Action::Create || a == Action::AddFile)) ||
                           ((family_ == Family::Oscar || family_ == Family::XuguDb) && a == Action::Create);
    if (hasGrowth) {
        growthStepSpin_->setEnabled(req.autoExtend);
        growthUnlimitedCheck_->setEnabled(req.autoExtend);
        growthLimitSpin_->setEnabled(req.autoExtend && !req.growthUnlimited);
    }

    sqlValid_ = false;
    lastGeneratedSql_.clear();
    if (a == Action::ConfigureDb2Growth && db2ResizeSelect_->currentIndex() == 0) {
        sqlPreview_->clear();
        executeBtn_->setEnabled(false);
        return;
    }

    try {
        const QString sql = quesail::tablespaceSql(profile_, sqlNode, req) + QLatin1Char(';');
        lastGeneratedSql_ = sql;
        sqlPreview_->setPlainText(sql);
        const bool isDrop = isDestructiveAction(a);
        const QString expectedConfirm = (a == Action::DropFile)
            ? (family_ == Family::SqlServer ? req.fileIdentity : req.location)
            : activeNode_.object;
        const bool confirmOk = !isDrop || (!expectedConfirm.isEmpty() && req.confirmation == expectedConfirm);
        const bool changed = (a != Action::Rename || req.name != activeNode_.object) &&
                             (a != Action::SetOwner || req.owner != activeNode_.tableProperties.value(QStringLiteral("owner")).toString()) &&
                             (a != Action::SetComment || req.comment != activeNode_.comment) &&
                             growthChanged;
        sqlValid_ = confirmOk && changed;
        if (!working_.load()) {
            executeBtn_->setEnabled(sqlValid_ && !profile_.readOnly);
            copySqlBtn_->setEnabled(!sql.isEmpty());
            if (isDrop && !confirmOk) {
                setStatus(quesail::trText(QStringLiteral("请先输入完整名称或路径以确认删除")));
            } else if (profile_.readOnly) {
                setStatus(quesail::trText(QStringLiteral("只读连接仅支持查看与预览 SQL")));
            } else {
                setStatus(quesail::trText(QStringLiteral("SQL 已就绪")));
            }
        }
    } catch (const std::exception &ex) {
        sqlPreview_->clear();
        sqlPreview_->setPlaceholderText(QString::fromUtf8(ex.what()));
        if (!working_.load()) {
            executeBtn_->setEnabled(false);
            copySqlBtn_->setEnabled(false);
            setStatus(QString::fromUtf8(ex.what()), true);
        }
    }
}

void TablespacePane::setStatus(const QString &message, bool isError, bool isSuccess) {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString color = isError ? c.danger : isSuccess ? c.success : c.textMuted;
    statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
    statusLabel_->setText(message);
}

void TablespacePane::setWorking(bool working, const QString &message) {
    working_.store(working);
    spaceSelect_->setEnabled(!working && !spaces_.isEmpty());
    newSpaceBtn_->setEnabled(!working);
    refreshBtn_->setEnabled(!working);
    actionList_->setEnabled(!working);
    stopBtn_->setEnabled(working);
    executeBtn_->setEnabled(!working && sqlValid_ && !profile_.readOnly);
    if (!message.isEmpty())
        setStatus(message);
}

void TablespacePane::populateDetailsViews(const quesail::CatalogObjectDetails &details) {
    propsTree_->clear();
    for (const auto &prop : details.properties) {
        new QTreeWidgetItem(propsTree_, QStringList{prop.first, prop.second});
    }
    if (propsTree_->topLevelItemCount() == 0 && !activeNode_.object.isEmpty()) {
        new QTreeWidgetItem(propsTree_, QStringList{quesail::trText(QStringLiteral("名称")), activeNode_.object});
        if (!activeNode_.detail.isEmpty())
            new QTreeWidgetItem(propsTree_, QStringList{quesail::trText(QStringLiteral("类型")), activeNode_.detail});
    }

    filesTree_->clear();
    const QSignalBlocker blocker(fileSelect_);
    const QString prevId = currentFileIdentity();
    fileSelect_->clear();
    const auto files = details.settings.value(QStringLiteral("files")).toList();
    int restoreIdx = 0;
    for (int i = 0; i < int(files.size()); ++i) {
        const auto info = files.at(i).toMap();
        const QString path = info.value(QStringLiteral("path")).toString();
        const QString logical = info.value(QStringLiteral("logicalName")).toString();
        const QString displayPath = logical.isEmpty() ? path : logical + QStringLiteral(" — ") + path;
        const QString id = info.value(QStringLiteral("identity")).toString();
        const bool ae = info.value(QStringLiteral("autoExtend")).toBool();
        const qint64 sizeBytes = info.value(QStringLiteral("sizeBytes")).toLongLong();
        const int stepKiB = info.value(QStringLiteral("stepKiB")).toInt();
        const qint64 limitBytes = info.value(QStringLiteral("limitBytes")).toLongLong();
        const QString statusText = info.value(QStringLiteral("statusText")).toString();
        auto *row = new QTreeWidgetItem(filesTree_, QStringList{
            displayPath,
            formatMiB(sizeBytes),
            !statusText.isEmpty() ? statusText
                                  : (ae ? quesail::trText(QStringLiteral("是")) : quesail::trText(QStringLiteral("否"))),
            ae && stepKiB > 0 ? QStringLiteral("%1 KiB").arg(stepKiB) : QStringLiteral("-"),
            ae ? (limitBytes > 0 ? formatMiB(limitBytes) : quesail::trText(QStringLiteral("不限"))) : QStringLiteral("-")
        });
        row->setData(0, Qt::UserRole, id);
        fileSelect_->addItem(displayPath, info);
        if (!prevId.isEmpty() && prevId == id)
            restoreIdx = i;
    }
    if (fileSelect_->count() > 0)
        fileSelect_->setCurrentIndex(restoreIdx);
    fileSelect_->setEnabled(fileSelect_->count() > 0);
}

void TablespacePane::loadSpacesAsync() {
    if (profile_.http.enabled)
        return;
    const auto resolved = profileResolver_ ? profileResolver_(folderNode_) : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved)
        return;
    const auto cancel = quesail::cancellation();
    QPointer<TablespacePane> self(this);
    auto *th = QThread::create([self, prof = *resolved, cancel] {
        QVector<quesail::CatalogNode> list;
        QString err;
        try {
            auto db = quesail::connectDatabase(prof);
            const auto res = quesail::loadTablespaces(*db, prof, cancel);
            list = res.nodes;
            err = res.error;
        } catch (const std::exception &ex) {
            err = QString::fromUtf8(ex.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取表空间列表失败"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, list = std::move(list), err] {
            if (!self)
                return;
            if (err.isEmpty() && !list.isEmpty()) {
                self->spaces_ = list;
                self->populateSpacesCombo();
                if (self->meta_.readOnlySurface && self->activeNode_.object.isEmpty()) {
                    self->activeNode_ = list.first();
                    self->updateHeaderTitle();
                    self->populateSpacesCombo();
                    self->loadDetailsAsync();
                }
            }
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void TablespacePane::loadDetailsAsync() {
    if (profile_.http.enabled || activeNode_.object.isEmpty())
        return;
    const auto resolved = profileResolver_ ? profileResolver_(activeNode_) : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved)
        return;
    const quesail::CatalogNode nodeCopy = activeNode_;
    const auto cancel = quesail::cancellation();
    QPointer<TablespacePane> self(this);
    auto *th = QThread::create([self, prof = *resolved, nodeCopy, cancel] {
        quesail::CatalogObjectDetails details;
        QString err;
        try {
            auto db = quesail::connectDatabase(prof);
            details = quesail::readTablespaceDetails(*db, prof, nodeCopy, cancel);
            err = details.error;
        } catch (const std::exception &ex) {
            err = QString::fromUtf8(ex.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("读取表空间详情失败"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, nodeCopy, details = std::move(details), err] {
            if (!self || self->activeNode_.object != nodeCopy.object)
                return;
            self->details_ = details;
            self->populateDetailsViews(details);
            self->rebuildPreview();
            if (!err.isEmpty())
                self->setStatus(err, true);
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void TablespacePane::executeCurrentAction() {
    if (working_.load() || !sqlValid_ || profile_.readOnly)
        return;
    const auto resolved = profileResolver_ ? profileResolver_(activeNode_) : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved)
        return;
    const quesail::TablespaceRequest req = buildRequest();
    const quesail::CatalogNode nodeCopy = (req.action == Action::Create) ? folderNode_ : activeNode_;

    cancel_ = quesail::cancellation();
    const auto taskCancel = cancel_;
    const QString actionLabel = quesail::tablespaceActionName(req.action);
    setWorking(true, quesail::trText(QStringLiteral("正在执行：%1")).arg(actionLabel));

    QPointer<TablespacePane> self(this);
    auto *th = QThread::create([self, prof = *resolved, nodeCopy, req, taskCancel] {
        quesail::CatalogObjectChangeResult result;
        QString err;
        try {
            result = quesail::applyTablespace(prof, nodeCopy, req, taskCancel);
            err = result.error;
        } catch (const std::exception &ex) {
            err = QString::fromUtf8(ex.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("发生未知错误"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, nodeCopy, req, result, err] {
            if (!self)
                return;
            self->setWorking(false);
            if (!err.isEmpty()) {
                self->setStatus(err, true);
                return;
            }
            self->setStatus(quesail::trText(QStringLiteral("%1 已完成")).arg(quesail::tablespaceActionName(req.action)),
                            false, true);
            if (self->onMutated_)
                self->onMutated_(nodeCopy, req.action);
            if (req.action == Action::Drop || req.action == Action::DropWithContents) {
                self->createMode_ = true;
                self->activeNode_ = self->folderNode_;
                self->propsTree_->clear();
                self->filesTree_->clear();
                self->populateActionList(Action::Create);
            } else if (req.action == Action::Rename && !req.name.isEmpty()) {
                self->activeNode_.object = req.name;
                self->activeNode_.name = req.name;
            }
            self->refresh();
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}
