// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespace_action_dialog.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QThread>
#include <QVBoxLayout>
#include <QVariantMap>
#include <algorithm>
#include <exception>

namespace quesail::ui {
namespace {

using Action = quesail::TablespaceAction;
using Family = quesail::TablespaceFamily;
using Icon = quesail::ui::QuickActionIcon;

bool isDestructive(Action action) {
    return action == Action::Drop || action == Action::DropWithContents || action == Action::DropFile;
}

bool isWarningAction(Action action) {
    return isDestructive(action) || action == Action::Offline || action == Action::ReadOnly;
}

QFont monoPreviewFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase db;
    QFont f = db.systemFont(QFontDatabase::FixedFont);
#endif
    f.setPixelSize(std::max(11, f.pixelSize() > 0 ? f.pixelSize() : 12));
    return f;
}

QString sanitizeFileBase(const QString &name) {
    QString out = name.trimmed().toLower();
    out.replace(QRegularExpression(QStringLiteral("[^a-z0-9_\\-]")), QStringLiteral("_"));
    if (out.isEmpty())
        out = QStringLiteral("new_tablespace");
    return out;
}

QColor withAlpha(const QString &hex, qreal alpha) {
    QColor c(hex);
    if (c.isValid())
        c.setAlphaF(std::clamp(alpha, qreal(0.0), qreal(1.0)));
    return c;
}

QString hintForAction(Family family, quesail::DatabaseKind kind, Action action, bool relative) {
    if (action == Action::Create) {
        if (family == Family::PostgreSql) {
            if (quesail::usesGaussJdbc(kind) || kind == quesail::DatabaseKind::GBase8c) {
                return relative
                    ? quesail::trText(QStringLiteral("相对目录位于各节点数据目录的 pg_location 下，最多两级。"))
                    : quesail::trText(QStringLiteral("请填写数据库服务账户可读写的服务器目录。"));
            }
            return quesail::trText(QStringLiteral("请填写 PostgreSQL 服务器上已存在的空目录，该目录应由数据库服务账户拥有。"));
        }
        if (family == Family::Oracle)
            return quesail::trText(QStringLiteral("文件路径留空时，需要服务器已配置 Oracle Managed Files (OMF)。"));
        if (family == Family::MySql)
            return quesail::trText(QStringLiteral("请填写新的 .ibd 文件名或外部目录中的完整路径。"));
        if (family == Family::Db2)
            return quesail::trText(QStringLiteral("由 Db2 的默认存储组自动分配容器。"));
        if (family == Family::OceanBaseOracle || family == Family::OceanBaseMySql)
            return quesail::trText(QStringLiteral("创建当前租户的逻辑表空间，物理存储由 OceanBase 自动管理。"));
        if (family == Family::Dameng)
            return quesail::trText(QStringLiteral("请填写达梦服务器上的新数据文件路径，初始大小按数据库页大小校验。"));
        if (family == Family::SqlServer)
            return quesail::trText(QStringLiteral("创建空文件组，创建完成后可在详情面板继续添加 .ndf 数据文件。"));
        if (family == Family::Informix)
            return quesail::trText(QStringLiteral("通过 sysadmin:task 创建 Dbspace 并关联首个 Chunk 文件。"));
        return {};
    }
    if (action == Action::DropWithContents)
        return quesail::trText(QStringLiteral("Db2 会永久删除该表空间及其中的数据，关联对象可能被删除或失效。"));
    if (action == Action::Drop) {
        if (family == Family::MySql)
            return quesail::trText(QStringLiteral("只能删除空表空间，MySQL 会移除关联的数据文件。"));
        if (family == Family::Oracle)
            return quesail::trText(QStringLiteral("只能删除空表空间，Oracle 管理的关联文件可能同时被删除。"));
        if (family == Family::OceanBaseOracle || family == Family::OceanBaseMySql)
            return quesail::trText(QStringLiteral("只能删除没有对象的逻辑表空间，物理存储由 OceanBase 管理。"));
        if (family == Family::Dameng)
            return quesail::trText(QStringLiteral("只能删除空表空间，达梦会同时移除数据文件。"));
        if (family == Family::YashanDb)
            return quesail::trText(QStringLiteral("只能删除空表空间，崖山默认保留关联文件。"));
        if (family == Family::SqlServer)
            return quesail::trText(QStringLiteral("只能删除空文件组，且不能删除 PRIMARY 或默认文件组。"));
        if (family == Family::Informix)
            return quesail::trText(QStringLiteral("只能删除不包含数据库对象的空 Dbspace。"));
        if (family == Family::Oscar)
            return quesail::trText(QStringLiteral("删除表空间时会同时移除其内容与数据文件，请确认不再需要。"));
        if (family == Family::XuguDb)
            return quesail::trText(QStringLiteral("只能删除空表空间。"));
        return quesail::trText(QStringLiteral("只能删除空表空间，PostgreSQL 会移除目录中的表空间数据结构。"));
    }
    if (action == Action::AddFile && family == Family::SqlServer)
        return quesail::trText(QStringLiteral("请填写逻辑文件名与 SQL Server 服务器上不存在的新 .ndf 文件路径。"));
    if (action == Action::AddFile && family == Family::Informix)
        return quesail::trText(QStringLiteral("通过 sysadmin:task 为当前 Dbspace 追加新的 Chunk 文件。"));
    if (action == Action::AddFile && family == Family::Dameng)
        return quesail::trText(QStringLiteral("请填写达梦服务器上的新数据文件路径，初始大小由服务器按页大小校验。"));
    if (action == Action::RenameFile)
        return quesail::trText(QStringLiteral("重命名后可对照服务器文件位置，再将表空间联机。"));
    if (action == Action::DropFile)
        return quesail::trText(QStringLiteral("只允许移除可删除的空数据文件，成功后同时删除服务器文件。"));
    if (action == Action::ResizeFile)
        return quesail::trText(QStringLiteral("缩小文件时，服务器会检查新大小能否容纳已分配的数据页。"));
    if (action == Action::Offline)
        return quesail::trText(QStringLiteral("脱机后，位于此表空间中的对象暂时不可用。"));
    if (action == Action::ReadOnly) {
        return family == Family::SqlServer
            ? quesail::trText(QStringLiteral("此文件组中的现有对象仍可读取，写入会被数据库拒绝。"))
            : quesail::trText(QStringLiteral("此表空间中的现有对象仍可读取，写入会被数据库拒绝。"));
    }
    if (action == Action::Encrypt || action == Action::Decrypt)
        return quesail::trText(QStringLiteral("数据库会重写表空间中的数据，耗时取决于数据量及服务器加密配置。"));
    if (action == Action::SetAutoExtendSize)
        return quesail::trText(QStringLiteral("步长按 4 MiB 调整，填 0 使用服务器默认步长。"));
    if (action == Action::ConfigureDb2Growth)
        return quesail::trText(QStringLiteral("留空使用当前设置或数据库默认值；关闭自动增长会清除原有增长量和上限。"));
    if (action == Action::SetDb2Prefetch)
        return quesail::trText(QStringLiteral("输入页数，或输入 AUTOMATIC 由数据库计算预取大小。"));
    if (action == Action::SetDatabaseDefault && family == Family::Oracle)
        return quesail::trText(QStringLiteral("Oracle 会调整用户的默认存储位置，已有对象仍保留在原表空间。"));
    if (action == Action::SetDatabaseTemporaryDefault)
        return quesail::trText(QStringLiteral("Oracle 会把使用原默认临时表空间的用户转到所选表空间。"));
    return {};
}

} // namespace

TablespaceActionDialog::TablespaceActionDialog(quesail::ConnectionProfile profile,
                                               const quesail::CatalogNode &targetNode,
                                               Action action,
                                               const QStringList &existingNames,
                                               const QVariantList &dataFiles,
                                               const QString &initialFileIdentity,
                                               ProfileResolver profileResolver,
                                               QWidget *parent)
    : Dialog(parent),
      profile_(std::move(profile)),
      targetNode_(targetNode),
      action_(action),
      family_(quesail::tablespaceFamily(profile_.driver)),
      meta_(quesail::tablespaceSurfaceMeta(profile_.driver)),
      existingNames_(existingNames),
      dataFiles_(dataFiles),
      profileResolver_(std::move(profileResolver)) {
    setObjectName(QStringLiteral("tablespaceActionDialog"));
    setWindowTitle(quesail::tablespaceActionName(action_, profile_.driver));
    setModal(true);
    setMinimumWidth(580);
    resize(600, action_ == Action::Create ? 420 : 370);

    buildUi();
    populateDataFiles(initialFileIdentity);
    configureFieldsForAction();
    applyTheme();
    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    refreshValidationAndSql();
    syncFormHeight(false);
}

TablespaceActionDialog::~TablespaceActionDialog() {
    if (cancel_)
        cancel_->store(true);
}

void TablespaceActionDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void TablespaceActionDialog::reject() {
    if (!working_.load())
        Dialog::reject();
}

bool TablespaceActionDialog::supportsCreateSizing() const {
    return family_ == Family::Oracle || family_ == Family::Dameng ||
           family_ == Family::YashanDb || family_ == Family::Informix ||
           family_ == Family::Oscar || family_ == Family::XuguDb;
}

bool TablespaceActionDialog::supportsCreatePath() const {
    return family_ != Family::Db2 && family_ != Family::OceanBaseOracle &&
           family_ != Family::OceanBaseMySql && family_ != Family::Yugabyte &&
           family_ != Family::SqlServer;
}

bool TablespaceActionDialog::hasCreateGrowth() const {
    return family_ == Family::Dameng || family_ == Family::Oscar || family_ == Family::XuguDb;
}

bool TablespaceActionDialog::hasAdvancedOptions() const {
    return family_ == Family::Oracle ||
           quesail::usesGaussJdbc(profile_.driver) ||
           profile_.driver == quesail::DatabaseKind::GBase8c ||
           family_ == Family::GBase8a ||
           quesail::hasGaussDatabaseNode(profile_.driver) ||
           quesail::usesGaussWireCatalog(profile_.driver) ||
           profile_.driver == quesail::DatabaseKind::Cloudberry ||
           family_ == Family::Yugabyte;
}

int TablespaceActionDialog::effectiveSizeMiB() const {
    if (!sizeSpin_)
        return 64;
    const int raw = std::max(1, sizeSpin_->value());
    if (action_ == Action::Create && supportsCreateSizing() &&
        sizeUnitSelect_ && sizeUnitSelect_->currentIndex() == 1)
        return std::min(67108864, raw * 1024);
    return raw;
}

bool TablespaceActionDialog::isNameDuplicate() const {
    if (action_ != Action::Create || !nameInput_)
        return false;
    const QString name = nameInput_->text().trimmed();
    if (name.isEmpty())
        return false;
    for (const QString &existing : existingNames_) {
        if (existing.compare(name, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

QString TablespaceActionDialog::suggestedPath() const {
    const QString base = sanitizeFileBase(nameInput_ ? nameInput_->text() : targetNode_.object);
    switch (family_) {
    case Family::MySql:
        return base + QStringLiteral(".ibd");
    case Family::MariaDb:
        return QStringLiteral("/var/lib/mysql/") + base + QStringLiteral(".ibd");
    case Family::PostgreSql:
        if (quesail::usesGaussJdbc(profile_.driver) || profile_.driver == quesail::DatabaseKind::GBase8c) {
            return (relativeCheck_ && relativeCheck_->isChecked())
                ? (QStringLiteral("tablespaces/") + base)
                : (QStringLiteral("/var/lib/opengauss/tablespaces/") + base);
        }
        return QStringLiteral("/var/lib/postgresql/tablespaces/") + base;
    case Family::Oracle:
    case Family::YashanDb:
        return QStringLiteral("/u01/app/oracle/oradata/") + base + QStringLiteral("01.dbf");
    case Family::Dameng:
        return QStringLiteral("/opt/dmdbms/data/DAMENG/") + base.toUpper() + QStringLiteral("01.DBF");
    case Family::Informix:
        return QStringLiteral("/opt/informix/chunks/") + base + QStringLiteral(".chk");
    case Family::Oscar:
    case Family::XuguDb:
        return QStringLiteral("/data/tablespaces/") + base + QStringLiteral(".dbf");
    default:
        return base + QStringLiteral(".dbf");
    }
}

void TablespaceActionDialog::setAdvancedExpanded(bool expanded) {
    advancedExpanded_ = expanded;
    if (advancedPanel_)
        advancedPanel_->setVisible(action_ == Action::Create && hasAdvancedOptions() && advancedExpanded_);
    if (advancedToggleBtn_) {
        advancedToggleBtn_->setText(advancedExpanded_
                                        ? quesail::trText(QStringLiteral("高级选项 ▾"))
                                        : quesail::trText(QStringLiteral("高级选项 ▸")));
    }
    if (errorBanner_ && errorBanner_->isVisible() && heightBeforeError_ > 0)
        heightBeforeError_ = 0;
    syncFormHeight(!expanded);
}

void TablespaceActionDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(10);

    // Header
    auto *headRow = new QHBoxLayout;
    headRow->setSpacing(8);
    titleLabel_ = new QLabel(windowTitle(), this);
    quesail::ui::applyRelativeFont(titleLabel_, 2, true);
    targetBadge_ = new QLabel(this);
    targetBadge_->setProperty("i18nSkip", true);
    targetBadge_->setVisible(action_ != Action::Create && !targetNode_.object.isEmpty());
    if (!targetNode_.object.isEmpty())
        targetBadge_->setText(targetNode_.object);
    headRow->addWidget(titleLabel_);
    headRow->addWidget(targetBadge_);
    headRow->addStretch(1);
    root->addLayout(headRow);

    hintLabel_ = new QLabel(this);
    hintLabel_->setWordWrap(true);
    hintLabel_->setVisible(false);
    root->addWidget(hintLabel_);

    // Scrollable adaptive form
    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("tablespaceActionFormScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *body = new QWidget(scroll);
    body->setObjectName(QStringLiteral("tablespaceActionFormBody"));
    formScroll_ = scroll;
    formBody_ = body;
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 2, 0, 2);
    bodyLayout->setSpacing(8);

    form_ = new QFormLayout;
    form_->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form_->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form_->setHorizontalSpacing(14);
    form_->setVerticalSpacing(8);

    nameBox_ = new QWidget(body);
    auto *nameBoxLayout = new QVBoxLayout(nameBox_);
    nameBoxLayout->setContentsMargins(0, 0, 0, 0);
    nameBoxLayout->setSpacing(3);
    nameInput_ = new TextInput(nameBox_);
    nameInput_->setObjectName(QStringLiteral("tablespaceActionName"));
    nameFeedback_ = new QLabel(nameBox_);
    nameFeedback_->setWordWrap(true);
    nameFeedback_->setVisible(false);
    nameBoxLayout->addWidget(nameInput_);
    nameBoxLayout->addWidget(nameFeedback_);
    form_->addRow(meta_.entityLabel, nameBox_);

    typeSelect_ = new Select(body);
    typeSelect_->setObjectName(QStringLiteral("tablespaceActionType"));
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

    ownerInput_ = new TextInput(body);
    ownerInput_->setObjectName(QStringLiteral("tablespaceActionOwner"));
    ownerInput_->setPlaceholderText(quesail::trText(QStringLiteral("留空使用当前登录角色")));
    form_->addRow(quesail::trText(QStringLiteral("所有者")), ownerInput_);

    encryptionSelect_ = new Select(body);
    encryptionSelect_->setObjectName(QStringLiteral("tablespaceActionEncryption"));
    encryptionSelect_->addItem(quesail::trText(QStringLiteral("不加密")), QString{});
    for (const QString &alg : QStringList{QStringLiteral("AES-256"), QStringLiteral("AES-128"),
                                          QStringLiteral("AES-192"), QStringLiteral("SM4-CBC")}) {
        encryptionSelect_->addItem(alg, alg);
    }
    form_->addRow(quesail::trText(QStringLiteral("加密算法")), encryptionSelect_);

    damengCacheSelect_ = new Select(body);
    damengCacheSelect_->setObjectName(QStringLiteral("tablespaceActionDamengCache"));
    damengCacheSelect_->addItem(quesail::trText(QStringLiteral("使用服务器默认")), QString{});
    damengCacheSelect_->addItem(QStringLiteral("NORMAL"), QStringLiteral("NORMAL"));
    damengCacheSelect_->addItem(QStringLiteral("KEEP"), QStringLiteral("KEEP"));
    form_->addRow(quesail::trText(QStringLiteral("缓冲策略")), damengCacheSelect_);

    fileSelect_ = new Select(body);
    fileSelect_->setObjectName(QStringLiteral("tablespaceActionFileSelect"));
    fileSelect_->setProperty("i18nSkip", true);
    form_->addRow(quesail::trText(QStringLiteral("目标文件")), fileSelect_);

    logicalFileNameInput_ = new TextInput(body);
    logicalFileNameInput_->setObjectName(QStringLiteral("tablespaceActionLogicalFile"));
    form_->addRow(quesail::trText(QStringLiteral("逻辑文件名")), logicalFileNameInput_);

    pathBox_ = new QWidget(body);
    auto *pathLayout = new QHBoxLayout(pathBox_);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(6);
    locationInput_ = new TextInput(pathBox_);
    locationInput_->setObjectName(QStringLiteral("tablespaceActionPath"));
    suggestPathBtn_ = new PushButton(quesail::trText(QStringLiteral("建议路径")), pathBox_);
    suggestPathBtn_->setObjectName(QStringLiteral("tablespaceActionSuggestPathBtn"));
    pathLayout->addWidget(locationInput_, 1);
    pathLayout->addWidget(suggestPathBtn_);
    form_->addRow((family_ == Family::PostgreSql || family_ == Family::GBase8a)
                      ? quesail::trText(QStringLiteral("服务器目录"))
                      : family_ == Family::Informix
                            ? quesail::trText(QStringLiteral("Chunk 路径"))
                            : quesail::trText(QStringLiteral("数据文件路径")),
                  pathBox_);

    newFilePathInput_ = new TextInput(body);
    newFilePathInput_->setObjectName(QStringLiteral("tablespaceActionNewFilePath"));
    form_->addRow(quesail::trText(QStringLiteral("新服务器路径")), newFilePathInput_);

    sizeBox_ = new QWidget(body);
    auto *sizeLayout = new QHBoxLayout(sizeBox_);
    sizeLayout->setContentsMargins(0, 0, 0, 0);
    sizeLayout->setSpacing(6);
    sizeSpin_ = new NumberInput(sizeBox_);
    sizeSpin_->setObjectName(QStringLiteral("tablespaceActionSize"));
    sizeSpin_->setRange(1, 67108864);
    sizeSpin_->setValue(action_ == Action::Create ? 100 : 64);
    sizeUnitSelect_ = new Select(sizeBox_);
    sizeUnitSelect_->setObjectName(QStringLiteral("tablespaceActionSizeUnit"));
    sizeUnitSelect_->addItems(QStringList{QStringLiteral("MiB"), QStringLiteral("GiB")});
    sizeUnitSelect_->setFixedWidth(78);
    sizeLayout->addWidget(sizeSpin_, 1);
    sizeLayout->addWidget(sizeUnitSelect_);
    form_->addRow(action_ == Action::Create
                      ? quesail::trText(QStringLiteral("初始大小"))
                      : quesail::trText(QStringLiteral("大小")),
                  sizeBox_);

    fileLimitSpin_ = new NumberInput(body);
    fileLimitSpin_->setObjectName(QStringLiteral("tablespaceActionFileLimit"));
    fileLimitSpin_->setRange(64, 8191);
    fileLimitSpin_->setValue(64);
    form_->addRow(quesail::trText(QStringLiteral("文件数量上限")), fileLimitSpin_);

    autoExtendCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用自动扩展")), body);
    autoExtendCheck_->setObjectName(QStringLiteral("tablespaceActionAutoExtend"));
    autoExtendCheck_->setChecked(true);
    form_->addRow(quesail::trText(QStringLiteral("自动扩展")), autoExtendCheck_);

    growthStepSpin_ = new NumberInput(body);
    growthStepSpin_->setObjectName(QStringLiteral("tablespaceActionGrowthStep"));
    growthStepSpin_->setRange(1, 2048 * 1024);
    growthStepSpin_->setValue(family_ == Family::Dameng ? 1 : 1024);
    growthStepSpin_->setSuffix(family_ == Family::Dameng ? QStringLiteral(" MiB") : QStringLiteral(" KiB"));
    form_->addRow(quesail::trText(QStringLiteral("扩展步长")), growthStepSpin_);

    growthUnlimitedCheck_ = new CheckBox(quesail::trText(QStringLiteral("不限最大文件大小")), body);
    growthUnlimitedCheck_->setObjectName(QStringLiteral("tablespaceActionGrowthUnlimited"));
    growthUnlimitedCheck_->setChecked(true);
    form_->addRow(QString{}, growthUnlimitedCheck_);

    growthLimitSpin_ = new NumberInput(body);
    growthLimitSpin_->setObjectName(QStringLiteral("tablespaceActionGrowthLimit"));
    growthLimitSpin_->setRange(1, 67108864);
    growthLimitSpin_->setValue(256);
    growthLimitSpin_->setSuffix(QStringLiteral(" MiB"));
    form_->addRow(quesail::trText(QStringLiteral("最大文件大小")), growthLimitSpin_);

    loggingCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用")), body);
    loggingCheck_->setObjectName(QStringLiteral("tablespaceActionLogging"));
    form_->addRow(quesail::trText(QStringLiteral("日志设置")), loggingCheck_);

    commentInput_ = new MultiLineInput(body);
    commentInput_->setObjectName(QStringLiteral("tablespaceActionComment"));
    commentInput_->setMaximumHeight(68);
    form_->addRow(quesail::trText(QStringLiteral("注释")), commentInput_);

    maxSizeInput_ = new TextInput(body);
    maxSizeInput_->setObjectName(QStringLiteral("tablespaceActionMaxSize"));
    form_->addRow(quesail::trText(QStringLiteral("容量上限")), maxSizeInput_);

    db2ResizeSelect_ = new Select(body);
    db2ResizeSelect_->setObjectName(QStringLiteral("tablespaceActionDb2AutoResize"));
    db2ResizeSelect_->addItems(QStringList{
        quesail::trText(QStringLiteral("请选择")),
        quesail::trText(QStringLiteral("开启")),
        quesail::trText(QStringLiteral("关闭"))
    });
    form_->addRow(quesail::trText(QStringLiteral("自动增长")), db2ResizeSelect_);

    db2IncreaseInput_ = new TextInput(body);
    db2IncreaseInput_->setObjectName(QStringLiteral("tablespaceActionDb2Increase"));
    form_->addRow(quesail::trText(QStringLiteral("每次增长")), db2IncreaseInput_);

    plannerOptionSelect_ = new Select(body);
    plannerOptionSelect_->setObjectName(QStringLiteral("tablespaceActionPlannerOption"));
    plannerOptionSelect_->addItems(quesail::tablespacePlannerOptions(profile_.driver));
    form_->addRow(quesail::trText(QStringLiteral("规划参数")), plannerOptionSelect_);

    plannerValueInput_ = new TextInput(body);
    plannerValueInput_->setObjectName(QStringLiteral("tablespaceActionPlannerValue"));
    form_->addRow(quesail::trText(QStringLiteral("参数值")), plannerValueInput_);

    replicaInput_ = new MultiLineInput(body);
    replicaInput_->setObjectName(QStringLiteral("tablespaceActionReplica"));
    replicaInput_->setMaximumHeight(68);
    form_->addRow(quesail::trText(QStringLiteral("主副本放置")), replicaInput_);

    readReplicaInput_ = new MultiLineInput(body);
    readReplicaInput_->setObjectName(QStringLiteral("tablespaceActionReadReplica"));
    readReplicaInput_->setMaximumHeight(68);
    form_->addRow(quesail::trText(QStringLiteral("只读副本放置")), readReplicaInput_);

    confirmInput_ = new TextInput(body);
    confirmInput_->setObjectName(QStringLiteral("tablespaceActionConfirm"));
    form_->addRow(quesail::trText(QStringLiteral("确认名称")), confirmInput_);

    bodyLayout->addLayout(form_);

    // Collapsible advanced options (Create only)
    advancedToggleBtn_ = new PushButton(quesail::trText(QStringLiteral("高级选项 ▸")), body);
    advancedToggleBtn_->setObjectName(QStringLiteral("tablespaceActionAdvancedBtn"));
    advancedToggleBtn_->setFlat(true);
    bodyLayout->addWidget(advancedToggleBtn_, 0, Qt::AlignLeft);

    advancedPanel_ = new QFrame(body);
    advancedPanel_->setObjectName(QStringLiteral("tablespaceActionAdvancedPanel"));
    advancedForm_ = new QFormLayout(advancedPanel_);
    advancedForm_->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    advancedForm_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    advancedForm_->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    advancedForm_->setContentsMargins(10, 8, 10, 8);
    advancedForm_->setHorizontalSpacing(14);
    advancedForm_->setVerticalSpacing(7);

    bigfileCheck_ = new CheckBox(quesail::trText(QStringLiteral("使用单个大文件 (BIGFILE)")), advancedPanel_);
    bigfileCheck_->setObjectName(QStringLiteral("tablespaceActionBigfile"));
    advancedForm_->addRow(quesail::trText(QStringLiteral("大文件模式")), bigfileCheck_);

    relativeCheck_ = new CheckBox(quesail::trText(QStringLiteral("使用相对目录 (pg_location)")), advancedPanel_);
    relativeCheck_->setObjectName(QStringLiteral("tablespaceActionRelative"));
    advancedForm_->addRow(quesail::trText(QStringLiteral("目录模式")), relativeCheck_);

    advMaxSizeInput_ = new TextInput(advancedPanel_);
    advMaxSizeInput_->setObjectName(QStringLiteral("tablespaceActionAdvMaxSize"));
    advancedForm_->addRow(quesail::trText(QStringLiteral("容量上限")), advMaxSizeInput_);

    segmentLocationsInput_ = new MultiLineInput(advancedPanel_);
    segmentLocationsInput_->setObjectName(QStringLiteral("tablespaceActionSegmentLocations"));
    segmentLocationsInput_->setMaximumHeight(56);
    advancedForm_->addRow(quesail::trText(QStringLiteral("分段目录")), segmentLocationsInput_);

    advReplicaInput_ = new MultiLineInput(advancedPanel_);
    advReplicaInput_->setObjectName(QStringLiteral("tablespaceActionAdvReplica"));
    advReplicaInput_->setMaximumHeight(56);
    advancedForm_->addRow(quesail::trText(QStringLiteral("主副本放置")), advReplicaInput_);

    advReadReplicaInput_ = new MultiLineInput(advancedPanel_);
    advReadReplicaInput_->setObjectName(QStringLiteral("tablespaceActionAdvReadReplica"));
    advReadReplicaInput_->setMaximumHeight(56);
    advancedForm_->addRow(quesail::trText(QStringLiteral("只读副本放置")), advReadReplicaInput_);

    advancedPanel_->setVisible(false);
    bodyLayout->addWidget(advancedPanel_);
    bodyLayout->addStretch(1);

    scroll->setWidget(body);
    root->addWidget(scroll, 1);

    // Expand fields horizontally across the dialog width
    for (QWidget *w : {nameBox_, static_cast<QWidget *>(nameInput_), static_cast<QWidget *>(typeSelect_),
                       static_cast<QWidget *>(ownerInput_), static_cast<QWidget *>(encryptionSelect_),
                       static_cast<QWidget *>(damengCacheSelect_), static_cast<QWidget *>(fileSelect_),
                       static_cast<QWidget *>(logicalFileNameInput_), pathBox_, static_cast<QWidget *>(locationInput_),
                       static_cast<QWidget *>(newFilePathInput_), sizeBox_, static_cast<QWidget *>(fileLimitSpin_),
                       static_cast<QWidget *>(growthStepSpin_), static_cast<QWidget *>(growthLimitSpin_),
                       static_cast<QWidget *>(commentInput_), static_cast<QWidget *>(maxSizeInput_),
                       static_cast<QWidget *>(db2ResizeSelect_), static_cast<QWidget *>(db2IncreaseInput_),
                       static_cast<QWidget *>(plannerOptionSelect_), static_cast<QWidget *>(plannerValueInput_),
                       static_cast<QWidget *>(replicaInput_), static_cast<QWidget *>(readReplicaInput_),
                       static_cast<QWidget *>(confirmInput_), static_cast<QWidget *>(advMaxSizeInput_),
                       static_cast<QWidget *>(segmentLocationsInput_), static_cast<QWidget *>(advReplicaInput_),
                       static_cast<QWidget *>(advReadReplicaInput_)}) {
        if (w) {
            QSizePolicy sp = w->sizePolicy();
            sp.setHorizontalPolicy(QSizePolicy::Expanding);
            w->setSizePolicy(sp);
        }
    }

    // SQL preview header & box
    auto *sqlHeader = new QHBoxLayout;
    auto *sqlLabel = new QLabel(quesail::trText(QStringLiteral("SQL 预览")), this);
    copySqlBtn_ = new PushButton(quesail::trText(QStringLiteral("复制 SQL")), this);
    copySqlBtn_->setObjectName(QStringLiteral("tablespaceActionCopySqlBtn"));
    copySqlBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Copy, false));
    sqlHeader->addWidget(sqlLabel);
    sqlHeader->addStretch(1);
    sqlHeader->addWidget(copySqlBtn_);
    root->addLayout(sqlHeader);

    sqlPreview_ = new QPlainTextEdit(this);
    sqlPreview_->setObjectName(QStringLiteral("tablespaceSqlPreview"));
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setFont(monoPreviewFont());
    sqlPreview_->setMinimumHeight(64);
    sqlPreview_->setMaximumHeight(92);
    sqlPreview_->setProperty("i18nSkip", true);
    root->addWidget(sqlPreview_);

    // Inline error banner
    errorBanner_ = new QFrame(this);
    errorBanner_->setObjectName(QStringLiteral("tablespaceActionErrorBanner"));
    auto *errLayout = new QHBoxLayout(errorBanner_);
    errLayout->setContentsMargins(10, 6, 10, 6);
    errorBannerLabel_ = new QLabel(errorBanner_);
    errorBannerLabel_->setWordWrap(true);
    errorBannerLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    errorBannerLabel_->setProperty("i18nSkip", true);
    errLayout->addWidget(errorBannerLabel_, 1);
    errorBanner_->setVisible(false);
    root->addWidget(errorBanner_);

    // Footer
    auto *footer = new QHBoxLayout;
    footer->setSpacing(8);
    statusLabel_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setWordWrap(true);
    stopBtn_ = new PushButton(quesail::trText(QStringLiteral("停止")), this);
    stopBtn_->setVisible(false);
    cancelBtn_ = new PushButton(quesail::trText(QStringLiteral("取消")), this);
    executeBtn_ = new PushButton(quesail::tablespaceActionName(action_, profile_.driver), this);
    executeBtn_->setObjectName(QStringLiteral("tablespaceActionExecuteBtn"));
    if (isDestructive(action_))
        executeBtn_->setProperty("destructive", true);
    else
        executeBtn_->setProperty("primary", true);
    executeBtn_->setEnabled(false);

    footer->addWidget(statusLabel_, 1);
    footer->addWidget(stopBtn_);
    footer->addWidget(cancelBtn_);
    footer->addWidget(executeBtn_);
    root->addLayout(footer);

    // Wire signals
    connect(advancedToggleBtn_, &QPushButton::clicked, this, [this] {
        setAdvancedExpanded(!advancedExpanded_);
    });
    connect(suggestPathBtn_, &QPushButton::clicked, this, [this] {
        locationInput_->setText(suggestedPath());
    });
    connect(copySqlBtn_, &QPushButton::clicked, this, [this] {
        if (lastGeneratedSql_.isEmpty())
            return;
        if (auto *cb = QApplication::clipboard())
            cb->setText(lastGeneratedSql_);
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制 SQL")));
    });
    connect(stopBtn_, &QPushButton::clicked, this, [this] {
        if (cancel_)
            cancel_->store(true);
        statusLabel_->setText(quesail::trText(QStringLiteral("正在停止")));
    });
    connect(cancelBtn_, &QPushButton::clicked, this, &TablespaceActionDialog::reject);
    connect(executeBtn_, &QPushButton::clicked, this, &TablespaceActionDialog::submitAction);
    connect(fileSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        syncControlsFromSelectedFile();
        refreshValidationAndSql();
    });

    auto onChanged = [this] {
        userInteracted_ = true;
        refreshValidationAndSql();
    };
    for (QLineEdit *edit : {static_cast<QLineEdit *>(nameInput_), static_cast<QLineEdit *>(ownerInput_),
                            static_cast<QLineEdit *>(logicalFileNameInput_),
                            static_cast<QLineEdit *>(locationInput_), static_cast<QLineEdit *>(newFilePathInput_),
                            static_cast<QLineEdit *>(maxSizeInput_), static_cast<QLineEdit *>(advMaxSizeInput_),
                            static_cast<QLineEdit *>(db2IncreaseInput_), static_cast<QLineEdit *>(plannerValueInput_),
                            static_cast<QLineEdit *>(confirmInput_)}) {
        connect(edit, &QLineEdit::textChanged, this, onChanged);
    }
    for (QPlainTextEdit *edit : {static_cast<QPlainTextEdit *>(commentInput_),
                                 static_cast<QPlainTextEdit *>(replicaInput_),
                                 static_cast<QPlainTextEdit *>(readReplicaInput_),
                                 static_cast<QPlainTextEdit *>(segmentLocationsInput_),
                                 static_cast<QPlainTextEdit *>(advReplicaInput_),
                                 static_cast<QPlainTextEdit *>(advReadReplicaInput_)}) {
        connect(edit, &QPlainTextEdit::textChanged, this, onChanged);
    }
    for (QComboBox *combo : {static_cast<QComboBox *>(typeSelect_), static_cast<QComboBox *>(encryptionSelect_),
                             static_cast<QComboBox *>(damengCacheSelect_), static_cast<QComboBox *>(sizeUnitSelect_),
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
    for (auto *spin : {sizeSpin_, fileLimitSpin_, growthStepSpin_, growthLimitSpin_})
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, onChanged);
}

void TablespaceActionDialog::setRowVisible(QWidget *fieldWidget, bool visible) {
    if (!fieldWidget)
        return;
    fieldWidget->setVisible(visible);
    if (form_) {
        if (QWidget *label = form_->labelForField(fieldWidget))
            label->setVisible(visible);
    }
    if (advancedForm_) {
        if (QWidget *label = advancedForm_->labelForField(fieldWidget))
            label->setVisible(visible);
    }
}

void TablespaceActionDialog::populateDataFiles(const QString &initialFileIdentity) {
    const QSignalBlocker blocker(fileSelect_);
    fileSelect_->clear();
    int restoreIdx = 0;
    for (int i = 0; i < int(dataFiles_.size()); ++i) {
        const QVariantMap info = dataFiles_.at(i).toMap();
        const QString path = info.value(QStringLiteral("path")).toString();
        const QString logical = info.value(QStringLiteral("logicalName")).toString();
        const QString display = logical.isEmpty() ? path : logical + QStringLiteral(" — ") + path;
        const QString id = info.value(QStringLiteral("identity")).toString();
        fileSelect_->addItem(display, info);
        if (!initialFileIdentity.isEmpty() && id == initialFileIdentity)
            restoreIdx = i;
    }
    if (fileSelect_->count() > 0)
        fileSelect_->setCurrentIndex(restoreIdx);
    fileSelect_->setEnabled(fileSelect_->count() > 0);
}

void TablespaceActionDialog::syncControlsFromSelectedFile() {
    if (fileSelect_->count() == 0)
        return;
    const QVariantMap info = fileSelect_->currentData().toMap();
    const QSignalBlocker b1(sizeSpin_);
    const QSignalBlocker b2(autoExtendCheck_);
    const QSignalBlocker b3(growthStepSpin_);
    const QSignalBlocker b4(growthUnlimitedCheck_);
    const QSignalBlocker b5(growthLimitSpin_);

    if (action_ == Action::ResizeFile) {
        const qint64 szBytes = info.value(QStringLiteral("sizeBytes")).toLongLong();
        if (szBytes > 0) {
            const int mib = std::max(1, int(szBytes / 1048576));
            sizeSpin_->setValue(mib);
        }
    } else if (action_ == Action::ConfigureFileGrowth) {
        const bool ae = info.value(QStringLiteral("autoExtend")).toBool();
        const int stepKiB = info.value(QStringLiteral("stepKiB")).toInt();
        const qint64 limitBytes = info.value(QStringLiteral("limitBytes")).toLongLong();
        autoExtendCheck_->setChecked(ae);
        const int stepUnitKiB = (family_ == Family::Dameng) ? 1024 : 1;
        if (stepKiB > 0)
            growthStepSpin_->setValue(std::max(1, stepKiB / stepUnitKiB));
        const bool unlimited = ae && limitBytes <= 0;
        growthUnlimitedCheck_->setChecked(unlimited);
        if (limitBytes > 0)
            growthLimitSpin_->setValue(std::max(1, int(limitBytes / 1048576)));
    }
}

void TablespaceActionDialog::configureFieldsForAction() {
    const Action a = action_;
    const bool isCreate = (a == Action::Create);
    const bool isDrop = isDestructive(a);
    const bool isDropFile = (a == Action::DropFile);
    const bool isRenameFile = (a == Action::RenameFile);
    const bool isResizeFile = (a == Action::ResizeFile);
    const bool isCfgGrowth = (a == Action::ConfigureFileGrowth);
    const bool selectFile = isCfgGrowth || isResizeFile || isDropFile || isRenameFile;
    const bool damengAddGrowth = (family_ == Family::Dameng) && (a == Action::AddFile);
    const bool hasGrowth = isCfgGrowth || damengAddGrowth || (isCreate && hasCreateGrowth());
    const bool setLogging = (a == Action::SetLogging || a == Action::SetForceLogging);

    setRowVisible(nameBox_, isCreate || a == Action::Rename);
    if (a == Action::Rename)
        nameInput_->setText(targetNode_.object);

    setRowVisible(typeSelect_, isCreate && (family_ == Family::Oracle || family_ == Family::Dameng ||
                                            family_ == Family::YashanDb || family_ == Family::Db2 ||
                                            family_ == Family::Informix));
    setRowVisible(ownerInput_, (isCreate && (family_ == Family::PostgreSql || family_ == Family::Yugabyte)) ||
                                   a == Action::SetOwner);
    if (a == Action::SetOwner)
        ownerInput_->setText(targetNode_.tableProperties.value(QStringLiteral("owner")).toString());

    setRowVisible(encryptionSelect_,
                  (isCreate && (family_ == Family::MySql || family_ == Family::OceanBaseOracle ||
                                family_ == Family::OceanBaseMySql)) ||
                      (a == Action::Encrypt && (family_ == Family::OceanBaseOracle || family_ == Family::OceanBaseMySql)));
    setRowVisible(damengCacheSelect_, isCreate && family_ == Family::Dameng);

    setRowVisible(fileSelect_, selectFile);
    setRowVisible(logicalFileNameInput_, family_ == Family::SqlServer && a == Action::AddFile);
    const bool showPath = (isCreate && supportsCreatePath()) || a == Action::AddFile;
    setRowVisible(pathBox_, showPath);
    suggestPathBtn_->setVisible(isCreate && supportsCreatePath());
    setRowVisible(newFilePathInput_, isRenameFile);

    const bool showSize = (isCreate && supportsCreateSizing()) ||
                          a == Action::AddFile || isResizeFile || a == Action::Shrink ||
                          a == Action::SetAutoExtendSize;
    setRowVisible(sizeBox_, showSize);
    sizeUnitSelect_->setVisible(isCreate && supportsCreateSizing());
    if (a == Action::SetAutoExtendSize)
        sizeSpin_->setRange(0, 67108864);
    else
        sizeSpin_->setRange(1, 67108864);

    setRowVisible(fileLimitSpin_, a == Action::SetFileLimit);
    setRowVisible(autoExtendCheck_, hasGrowth);
    setRowVisible(growthStepSpin_, hasGrowth);
    setRowVisible(growthUnlimitedCheck_, hasGrowth && (family_ == Family::Dameng || family_ == Family::SqlServer ||
                                                       family_ == Family::Oscar || family_ == Family::XuguDb ||
                                                       isCreate));
    setRowVisible(growthLimitSpin_, hasGrowth);
    if (damengAddGrowth || (isCreate && hasCreateGrowth())) {
        autoExtendCheck_->setChecked(true);
        growthUnlimitedCheck_->setChecked(true);
    }

    setRowVisible(loggingCheck_, setLogging);
    if (setLogging) {
        oldLogging_ = (a == Action::SetLogging)
                          ? (targetNode_.tableProperties.value(QStringLiteral("logging")).toString() == QLatin1String("LOGGING"))
                          : (targetNode_.tableProperties.value(QStringLiteral("forceLogging")).toString() == QLatin1String("YES"));
        loggingCheck_->setChecked(oldLogging_);
    }

    setRowVisible(commentInput_, a == Action::SetComment);
    if (a == Action::SetComment)
        commentInput_->setPlainText(targetNode_.comment);

    setRowVisible(maxSizeInput_, a == Action::ResizeMaxSize || a == Action::ConfigureDb2Growth);
    setRowVisible(db2ResizeSelect_, a == Action::ConfigureDb2Growth);
    setRowVisible(db2IncreaseInput_, a == Action::ConfigureDb2Growth);
    setRowVisible(plannerOptionSelect_, a == Action::SetPlannerCost);
    setRowVisible(plannerValueInput_, a == Action::SetPlannerCost || a == Action::SetDb2Prefetch);
    setRowVisible(replicaInput_, family_ == Family::Yugabyte && a == Action::SetReplicaPlacement);
    setRowVisible(readReplicaInput_, family_ == Family::Yugabyte && a == Action::SetReadReplicaPlacement);

    setRowVisible(confirmInput_, isDrop);
    confirmInput_->clear();
    confirmInput_->setPlaceholderText(isDropFile
                                        ? (family_ == Family::SqlServer
                                               ? quesail::trText(QStringLiteral("输入完整逻辑文件名"))
                                               : quesail::trText(QStringLiteral("输入完整服务器文件路径")))
                                        : (family_ == Family::SqlServer
                                               ? quesail::trText(QStringLiteral("输入完整文件组名称"))
                                               : quesail::trText(QStringLiteral("输入完整表空间名称"))));

    // Advanced collapsible options (Create only)
    const bool showAdv = isCreate && hasAdvancedOptions();
    advancedToggleBtn_->setVisible(showAdv);
    setRowVisible(bigfileCheck_, showAdv && family_ == Family::Oracle);
    setRowVisible(relativeCheck_, showAdv && (quesail::usesGaussJdbc(profile_.driver) ||
                                              profile_.driver == quesail::DatabaseKind::GBase8c));
    setRowVisible(advMaxSizeInput_, showAdv && (family_ == Family::GBase8a ||
                                                quesail::hasGaussDatabaseNode(profile_.driver) ||
                                                quesail::usesGaussWireCatalog(profile_.driver)));
    setRowVisible(segmentLocationsInput_, showAdv && profile_.driver == quesail::DatabaseKind::Cloudberry);
    setRowVisible(advReplicaInput_, showAdv && family_ == Family::Yugabyte);
    setRowVisible(advReadReplicaInput_, showAdv && family_ == Family::Yugabyte);
    setAdvancedExpanded(false);

    if (selectFile)
        syncControlsFromSelectedFile();
}

QString TablespaceActionDialog::currentFileIdentity() const {
    return fileSelect_->currentData().toMap().value(QStringLiteral("identity")).toString();
}

quesail::TablespaceRequest TablespaceActionDialog::buildRequest(bool *growthChangedOut) const {
    quesail::TablespaceRequest req;
    const Action a = action_;
    const bool isCreate = (a == Action::Create);
    req.action = a;
    req.name = nameInput_->text().trimmed();
    req.owner = ownerInput_->text().trimmed();
    req.logicalFileName = logicalFileNameInput_->text().trimmed();
    req.location = locationInput_->text().trimmed();
    req.newFilePath = newFilePathInput_->text().trimmed();
    req.encryption = encryptionSelect_->currentData().toString();
    req.damengCache = damengCacheSelect_->currentData().toString();
    req.comment = commentInput_->toPlainText();
    req.plannerOption = plannerOptionSelect_->currentText();
    req.plannerValue = plannerValueInput_->text();
    req.confirmation = confirmInput_->text();
    req.enableSetting = loggingCheck_->isChecked();
    req.sizeMiB = effectiveSizeMiB();
    req.fileLimit = fileLimitSpin_->value();

    if (isCreate) {
        req.bigfile = bigfileCheck_->isChecked();
        req.relative = relativeCheck_->isChecked();
        req.maxSize = advMaxSizeInput_->text().trimmed();
        req.segmentLocations = segmentLocationsInput_->toPlainText();
        req.replicaPlacement = advReplicaInput_->toPlainText();
        req.readReplicaPlacement = advReadReplicaInput_->toPlainText();
        req.temporary = (family_ == Family::Oracle || family_ == Family::YashanDb ||
                         family_ == Family::Informix || family_ == Family::Oscar) &&
                        typeSelect_->currentIndex() == 1;
        if (family_ == Family::Db2) {
            using T = quesail::Db2TablespaceType;
            req.db2Type = typeSelect_->currentIndex() == 1 ? T::Large
                        : typeSelect_->currentIndex() == 2 ? T::UserTemporary
                                                           : T::Regular;
        }
    } else {
        req.maxSize = maxSizeInput_->text();
        req.replicaPlacement = replicaInput_->toPlainText();
        req.readReplicaPlacement = readReplicaInput_->toPlainText();
    }

    if (a == Action::ConfigureDb2Growth) {
        req.autoExtend = (db2ResizeSelect_->currentIndex() == 1);
        req.db2IncreaseSize = req.autoExtend ? db2IncreaseInput_->text() : QString{};
        if (!req.autoExtend)
            req.maxSize.clear();
    }

    const int stepUnitKiB = (family_ == Family::Dameng) ? 1024 : 1;
    const bool hasGrowth = (a == Action::ConfigureFileGrowth) ||
                           ((family_ == Family::Dameng) && (a == Action::AddFile)) ||
                           (isCreate && hasCreateGrowth());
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
        const QVariantMap info = fileSelect_->currentData().toMap();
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

void TablespaceActionDialog::refreshValidationAndSql() {
    bool growthChanged = true;
    const auto req = buildRequest(&growthChanged);
    const Action a = req.action;
    const bool isCreate = (a == Action::Create);

    const QString hint = hintForAction(family_, profile_.driver, a, req.relative);
    hintLabel_->setText(hint);
    hintLabel_->setVisible(!hint.isEmpty());

    const bool hasGrowth = (a == Action::ConfigureFileGrowth) ||
                           ((family_ == Family::Dameng) && (a == Action::AddFile)) ||
                           (isCreate && hasCreateGrowth());
    if (hasGrowth) {
        growthStepSpin_->setEnabled(req.autoExtend);
        growthUnlimitedCheck_->setEnabled(req.autoExtend);
        growthLimitSpin_->setEnabled(req.autoExtend && !req.growthUnlimited);
    }

    const bool dup = isNameDuplicate();
    const bool prevDupVisible = nameFeedback_->isVisible();
    if (dup) {
        nameFeedback_->setText(quesail::trText(QStringLiteral("已存在同名对象，请更换名称")));
        nameFeedback_->setVisible(true);
    } else {
        nameFeedback_->setVisible(false);
    }
    if (prevDupVisible != nameFeedback_->isVisible())
        syncFormHeight(!nameFeedback_->isVisible());

    sqlValid_ = false;
    lastGeneratedSql_.clear();
    if (a == Action::ConfigureDb2Growth && db2ResizeSelect_->currentIndex() == 0) {
        sqlPreview_->clear();
        executeBtn_->setEnabled(false);
        copySqlBtn_->setEnabled(false);
        return;
    }

    try {
        const QString sql = quesail::tablespaceSql(profile_, targetNode_, req) + QLatin1Char(';');
        lastGeneratedSql_ = sql;
        sqlPreview_->setPlainText(sql);
        const bool isDrop = isDestructive(a);
        const QString expectedConfirm = (a == Action::DropFile)
            ? (family_ == Family::SqlServer ? req.fileIdentity : req.location)
            : targetNode_.object;
        const bool confirmOk = !isDrop || (!expectedConfirm.isEmpty() && req.confirmation == expectedConfirm);
        const bool changed = (a != Action::Rename || req.name != targetNode_.object) &&
                             (a != Action::SetOwner || req.owner != targetNode_.tableProperties.value(QStringLiteral("owner")).toString()) &&
                             (a != Action::SetComment || req.comment != targetNode_.comment) &&
                             growthChanged;
        sqlValid_ = !dup && confirmOk && changed;
        if (!working_.load()) {
            executeBtn_->setEnabled(sqlValid_ && !profile_.readOnly);
            copySqlBtn_->setEnabled(!sql.isEmpty());
            if (dup)
                statusLabel_->setText(quesail::trText(QStringLiteral("名称重复")));
            else if (isDrop && !confirmOk)
                statusLabel_->setText(quesail::trText(QStringLiteral("请输入完整名称或路径以确认删除")));
            else if (profile_.readOnly)
                statusLabel_->setText(quesail::trText(QStringLiteral("只读连接仅支持预览 SQL")));
            else
                statusLabel_->setText(quesail::trText(QStringLiteral("SQL 已就绪")));
        }
    } catch (const std::exception &ex) {
        const QString msg = QString::fromUtf8(ex.what());
        sqlPreview_->clear();
        sqlPreview_->setPlaceholderText(msg);
        if (!working_.load()) {
            executeBtn_->setEnabled(false);
            copySqlBtn_->setEnabled(false);
            statusLabel_->setText(userInteracted_ ? msg : quesail::trText(QStringLiteral("请填写必填参数以生成 SQL")));
        }
    }
}

void TablespaceActionDialog::submitAction() {
    if (working_.load() || !sqlValid_ || profile_.readOnly)
        return;
    const auto resolved = profileResolver_
        ? profileResolver_(targetNode_)
        : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved)
        return;

    clearInlineError();
    const quesail::TablespaceRequest req = buildRequest();
    const quesail::CatalogNode nodeCopy = targetNode_;
    const QString resultName = (req.action == Action::Create || req.action == Action::Rename)
        ? req.name
        : nodeCopy.object;

    cancel_ = quesail::cancellation();
    const auto taskCancel = cancel_;
    setWorking(true, quesail::trText(QStringLiteral("正在执行：%1")).arg(quesail::tablespaceActionName(req.action, profile_.driver)));

    QPointer<TablespaceActionDialog> self(this);
    auto *th = QThread::create([self, prof = *resolved, nodeCopy, req, resultName, taskCancel] {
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
        QMetaObject::invokeMethod(self.data(), [self, resultName, req, err] {
            if (!self)
                return;
            self->setWorking(false);
            if (!err.isEmpty()) {
                self->showInlineError(err);
                quesail::ui::setStatusLabelText(self->statusLabel_, quesail::trText(QStringLiteral("执行失败")), quesail::ui::StatusTone::Error);
                return;
            }
            emit self->applied(resultName, req.action);
            self->accept();
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void TablespaceActionDialog::setWorking(bool working, const QString &message) {
    working_.store(working);
    executeBtn_->setEnabled(!working && sqlValid_ && !profile_.readOnly);
    cancelBtn_->setEnabled(!working);
    stopBtn_->setVisible(working);
    stopBtn_->setEnabled(working);
    if (!message.isEmpty())
        statusLabel_->setText(message);
}

void TablespaceActionDialog::syncFormHeight(bool allowShrink) {
    if (!formScroll_ || !formBody_)
        return;
    if (auto *bl = formBody_->layout())
        bl->activate();
    const int desiredFormH = std::clamp(formBody_->sizeHint().height() + 8, 56, 280);
    formScroll_->setMinimumHeight(desiredFormH);
    if (auto *rl = layout())
        rl->activate();
    constexpr int maxDialogH = 720;
    const int minBaseH = (action_ == Action::Create) ? 420 : 370;
    const int neededH = std::min(maxDialogH, sizeHint().height());
    if (neededH > height()) {
        resize(width(), neededH);
    } else if (allowShrink) {
        const int targetH = std::max(minBaseH, neededH);
        if (targetH < height())
            resize(width(), targetH);
    }
}

void TablespaceActionDialog::showInlineError(const QString &message) {
    if (!message.isEmpty()) {
        if (!errorBanner_->isVisible())
            heightBeforeError_ = height();
        errorBannerLabel_->setText(message);
        errorBanner_->setVisible(true);
        syncFormHeight(false);
        const int spacing = layout() ? layout()->spacing() : 10;
        const int bannerExtra = errorBanner_->sizeHint().height() + spacing;
        const int targetH = std::min(720, std::max(sizeHint().height(), heightBeforeError_ + bannerExtra));
        if (targetH > height())
            resize(width(), targetH);
    } else {
        errorBannerLabel_->clear();
        errorBanner_->setVisible(false);
        syncFormHeight(true);
        if (heightBeforeError_ > 0) {
            const int restored = std::max(sizeHint().height(), heightBeforeError_);
            if (restored < height())
                resize(width(), restored);
            heightBeforeError_ = 0;
        }
    }
}

void TablespaceActionDialog::clearInlineError() {
    showInlineError({});
}

void TablespaceActionDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto &c = quesail::activeThemeSpec().colors;
    const auto &ed = quesail::activeThemeSpec().editor;

    if (titleLabel_)
        titleLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.textPrimary));
    if (targetBadge_) {
        targetBadge_->setStyleSheet(QStringLiteral(
            "color: %1; background: %2; border: 1px solid %3; border-radius: 2px; padding: 1px 8px;")
            .arg(c.textSecondary, c.bgSubtle, c.borderSubtle));
    }
    if (hintLabel_) {
        hintLabel_->setStyleSheet(isWarningAction(action_)
            ? QStringLiteral("color: %1; background: %2; border: 1px solid %3; border-radius: 3px; padding: 6px 9px;")
                .arg(c.danger, withAlpha(c.danger, 0.08).name(QColor::HexArgb), withAlpha(c.danger, 0.30).name(QColor::HexArgb))
            : QStringLiteral("color: %1;").arg(c.textSecondary));
    }
    if (nameFeedback_)
        nameFeedback_->setStyleSheet(QStringLiteral("color: %1;").arg(c.danger));
    if (advancedPanel_) {
        advancedPanel_->setStyleSheet(QStringLiteral(
            "QFrame#tablespaceActionAdvancedPanel { background: %1; border: 1px solid %2; border-radius: 3px; }")
            .arg(c.bgSubtle, c.borderSubtle));
    }
    if (sqlPreview_) {
        sqlPreview_->setStyleSheet(QStringLiteral(
            "QPlainTextEdit { background: %1; color: %2; border: 1px solid %3; border-radius: 3px; padding: 6px 8px; }")
            .arg(ed.background, ed.foreground, c.borderSubtle));
    }
    if (errorBanner_) {
        errorBanner_->setStyleSheet(QStringLiteral(
            "QFrame#tablespaceActionErrorBanner { background: %1; border: 1px solid %2; border-radius: 3px; }")
            .arg(withAlpha(c.danger, 0.10).name(QColor::HexArgb), withAlpha(c.danger, 0.40).name(QColor::HexArgb)));
    }
    if (errorBannerLabel_)
        errorBannerLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.danger));
    if (statusLabel_)
        statusLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(c.textSecondary));
    applyingTheme_ = false;
}

} // namespace quesail::ui
