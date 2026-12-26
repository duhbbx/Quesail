// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespace_create_dialog.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "tablespace_pane_widgets.hpp"

#include <QApplication>
#include <QClipboard>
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
#include <QScopeGuard>
#include <QScrollArea>
#include <QStackedWidget>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>

namespace quesail::ui {
namespace {
using Family = quesail::TablespaceFamily;
using Action = quesail::TablespaceAction;
using Icon = quesail::ui::QuickActionIcon;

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

QWidget *makeFormRow(QWidget *parent, const QString &labelText, QWidget *field, int labelWidth = 108) {
    auto *row = new QWidget(parent);
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    auto *lbl = new QLabel(labelText, row);
    lbl->setFixedWidth(labelWidth);
    lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    layout->addWidget(lbl);
    layout->addWidget(field, 1);
    return row;
}

QString sanitizeFileBase(const QString &name) {
    QString base = name.trimmed().toLower();
    if (base.isEmpty())
        base = QStringLiteral("ts_data");
    QString cleaned;
    cleaned.reserve(base.size());
    for (const QChar ch : base) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-'))
            cleaned.append(ch);
        else
            cleaned.append(QLatin1Char('_'));
    }
    return cleaned;
}

} // namespace

TablespaceCreateDialog::TablespaceCreateDialog(quesail::ConnectionProfile profile,
                                               const quesail::CatalogNode &folderNode,
                                               const QStringList &existingNames,
                                               ProfileResolver profileResolver,
                                               QWidget *parent)
    : Dialog(parent),
      profile_(std::move(profile)),
      folderNode_(folderNode),
      family_(quesail::tablespaceFamily(profile_.driver)),
      meta_(quesail::tablespaceSurfaceMeta(profile_.driver)),
      profileResolver_(std::move(profileResolver)) {
    for (const QString &n : existingNames) {
        const QString trimmed = n.trimmed();
        if (!trimmed.isEmpty())
            existingNames_.append(trimmed);
    }

    setObjectName(QStringLiteral("tablespaceCreateDialog"));
    setWindowTitle(meta_.newActionLabel.isEmpty()
                       ? quesail::trText(QStringLiteral("新建表空间"))
                       : meta_.newActionLabel);
    setMinimumSize(640, 540);
    resize(680, 580);

    buildUi();
    applyTheme();
    goToStep(0);
}

TablespaceCreateDialog::~TablespaceCreateDialog() {
    if (cancel_)
        cancel_->store(true);
}

bool TablespaceCreateDialog::supportsCreateSizing() const {
    return family_ == Family::Oracle || family_ == Family::Dameng ||
           family_ == Family::YashanDb || family_ == Family::Informix ||
           family_ == Family::Oscar || family_ == Family::XuguDb;
}

bool TablespaceCreateDialog::supportsCreatePath() const {
    return family_ != Family::Db2 && family_ != Family::OceanBaseOracle &&
           family_ != Family::OceanBaseMySql && family_ != Family::Yugabyte &&
           family_ != Family::SqlServer;
}

bool TablespaceCreateDialog::hasCreateGrowth() const {
    return family_ == Family::Dameng || family_ == Family::Oscar || family_ == Family::XuguDb;
}

bool TablespaceCreateDialog::hasAdvancedOptions() const {
    return family_ == Family::Oracle ||
           quesail::usesGaussJdbc(profile_.driver) ||
           profile_.driver == quesail::DatabaseKind::GBase8c ||
           family_ == Family::GBase8a ||
           quesail::hasGaussDatabaseNode(profile_.driver) ||
           quesail::usesGaussWireCatalog(profile_.driver) ||
           profile_.driver == quesail::DatabaseKind::Cloudberry ||
           family_ == Family::Yugabyte;
}

int TablespaceCreateDialog::effectiveSizeMiB() const {
    if (!sizeSpin_ || !sizeUnitSelect_)
        return 64;
    const int raw = std::max(1, sizeSpin_->value());
    return (sizeUnitSelect_->currentIndex() == 1) ? std::min(67108864, raw * 1024) : raw;
}

bool TablespaceCreateDialog::isNameDuplicate() const {
    if (!nameInput_)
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

QString TablespaceCreateDialog::suggestedPath() const {
    const QString base = sanitizeFileBase(nameInput_ ? nameInput_->text() : QString{});
    switch (family_) {
    case Family::MySql:
        return base + QStringLiteral(".ibd");
    case Family::MariaDb:
        return QStringLiteral("/var/lib/mysql/") + base + QStringLiteral(".ibd");
    case Family::PostgreSql:
        if (quesail::usesGaussJdbc(profile_.driver) || profile_.driver == quesail::DatabaseKind::GBase8c)
            return (relativeCheck_ && relativeCheck_->isChecked())
                ? (QStringLiteral("tablespaces/") + base)
                : (QStringLiteral("/var/lib/opengauss/tablespaces/") + base);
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

void TablespaceCreateDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(14);

    // Header
    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(10);
    auto *dbIcon = new QLabel(this);
    dbIcon->setPixmap(quesail::ui::databaseIcon(profile_.driver).pixmap(22, 22));
    auto *titleBox = new QVBoxLayout;
    titleBox->setSpacing(2);
    auto *titleLbl = new QLabel(windowTitle(), this);
    quesail::ui::applyRelativeFont(titleLbl, 2, true);
    const QString dbSuffix = (meta_.databaseScoped && !folderNode_.database.isEmpty())
        ? QStringLiteral(" / ") + folderNode_.database : QString{};
    auto *subLbl = new QLabel(profile_.name + dbSuffix, this);
    subLbl->setProperty("i18nSkip", true);
    subLbl->setObjectName(QStringLiteral("tablespaceWizardSubtitle"));
    titleBox->addWidget(titleLbl);
    titleBox->addWidget(subLbl);
    headerRow->addWidget(dbIcon, 0, Qt::AlignVCenter);
    headerRow->addLayout(titleBox, 1);
    root->addLayout(headerRow);

    // Stepper bar
    auto *stepperFrame = new QFrame(this);
    stepperFrame->setObjectName(QStringLiteral("tablespaceWizardStepper"));
    auto *stepperLayout = new QHBoxLayout(stepperFrame);
    stepperLayout->setContentsMargins(10, 8, 10, 8);
    stepperLayout->setSpacing(8);
    const QStringList stepTitles = QStringList{
        quesail::trText(QStringLiteral("1 基本信息")),
        quesail::trText(QStringLiteral("2 存储参数")),
        quesail::trText(QStringLiteral("3 数据文件")),
        quesail::trText(QStringLiteral("4 确认创建"))
    };
    for (int i = 0; i < 4; ++i) {
        stepBadges_[i] = new QLabel(stepTitles.at(i), stepperFrame);
        stepBadges_[i]->setAlignment(Qt::AlignCenter);
        stepBadges_[i]->setMinimumHeight(28);
        stepBadges_[i]->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        stepperLayout->addWidget(stepBadges_[i]);
        if (i < 3) {
            stepConnectors_[i] = new QLabel(QStringLiteral("›"), stepperFrame);
            stepConnectors_[i]->setAlignment(Qt::AlignCenter);
            stepConnectors_[i]->setFixedWidth(14);
            stepperLayout->addWidget(stepConnectors_[i]);
        }
    }
    root->addWidget(stepperFrame);

    // Stacked pages
    pages_ = new QStackedWidget(this);
    pages_->addWidget(buildStep1Basic(pages_));
    pages_->addWidget(buildStep2Storage(pages_));
    pages_->addWidget(buildStep3Files(pages_));
    pages_->addWidget(buildStep4Confirm(pages_));
    root->addWidget(pages_, 1);

    // Inline error alert banner
    errorBanner_ = new QFrame(this);
    errorBanner_->setObjectName(QStringLiteral("tablespaceWizardErrorBanner"));
    auto *errLayout = new QHBoxLayout(errorBanner_);
    errLayout->setContentsMargins(12, 8, 12, 8);
    errLayout->setSpacing(8);
    errorBannerLabel_ = new QLabel(errorBanner_);
    errorBannerLabel_->setWordWrap(true);
    errorBannerLabel_->setProperty("i18nSkip", true);
    errLayout->addWidget(errorBannerLabel_, 1);
    errorBanner_->setVisible(false);
    root->addWidget(errorBanner_);

    // Footer buttons
    auto *footer = new QHBoxLayout;
    footer->setSpacing(8);
    footerStatus_ = new QLabel(this);
    footerStatus_->setObjectName(QStringLiteral("tablespaceWizardFooterStatus"));
    cancelBtn_ = new PushButton(quesail::trText(QStringLiteral("取消")), this);
    prevBtn_ = new PushButton(quesail::trText(QStringLiteral("上一步")), this);
    prevBtn_->setObjectName(QStringLiteral("tablespaceWizardPrevBtn"));
    nextBtn_ = new PushButton(quesail::trText(QStringLiteral("下一步")), this);
    nextBtn_->setObjectName(QStringLiteral("tablespaceWizardNextBtn"));
    nextBtn_->setProperty("primary", true);
    createBtn_ = new PushButton(quesail::trText(QStringLiteral("创建表空间")), this);
    createBtn_->setObjectName(QStringLiteral("tablespaceWizardCreateBtn"));
    createBtn_->setProperty("primary", true);
    createBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false, QColor(quesail::activeThemeSpec().colors.accentText)));

    footer->addWidget(footerStatus_, 1);
    footer->addWidget(cancelBtn_);
    footer->addWidget(prevBtn_);
    footer->addWidget(nextBtn_);
    footer->addWidget(createBtn_);
    root->addLayout(footer);

    // Connections
    connect(cancelBtn_, &QPushButton::clicked, this, [this] {
        if (working_.load() && cancel_) {
            cancel_->store(true);
            return;
        }
        reject();
    });
    connect(prevBtn_, &QPushButton::clicked, this, [this] {
        goToStep(currentStep_ - 1);
    });
    connect(nextBtn_, &QPushButton::clicked, this, [this] {
        goToStep(currentStep_ + 1);
    });
    connect(createBtn_, &QPushButton::clicked, this, &TablespaceCreateDialog::submitCreate);

    connect(nameInput_, &QLineEdit::textChanged, this, [this] {
        clearInlineError();
        refreshValidation();
        if (currentStep_ == 3)
            refreshSummaryAndSql();
    });
    connect(locationInput_, &QLineEdit::textChanged, this, [this] {
        clearInlineError();
        refreshValidation();
    });
    connect(suggestPathBtn_, &QPushButton::clicked, this, [this] {
        locationInput_->setText(suggestedPath());
    });
    connect(typeSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        refreshValidation();
    });
    connect(ownerInput_, &QLineEdit::textChanged, this, [this] { refreshValidation(); });
    connect(encryptionSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { refreshValidation(); });
    connect(damengCacheSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { refreshValidation(); });
    connect(sizeSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshValidation(); });
    connect(sizeUnitSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { refreshValidation(); });
    connect(autoExtendCheck_, &QAbstractButton::toggled, this, [this](bool on) {
        growthStepSpin_->setEnabled(on);
        growthUnlimitedCheck_->setEnabled(on);
        growthLimitSpin_->setEnabled(on && !growthUnlimitedCheck_->isChecked());
        autoExtendOffHint_->setVisible(!on && hasCreateGrowth());
        refreshValidation();
    });
    connect(growthUnlimitedCheck_, &QAbstractButton::toggled, this, [this](bool unlimited) {
        growthLimitSpin_->setEnabled(autoExtendCheck_->isChecked() && !unlimited);
        refreshValidation();
    });
    connect(growthStepSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshValidation(); });
    connect(growthLimitSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { refreshValidation(); });
    connect(bigfileCheck_, &QAbstractButton::toggled, this, [this] { refreshValidation(); });
    connect(relativeCheck_, &QAbstractButton::toggled, this, [this] { refreshValidation(); });
    connect(maxSizeInput_, &QLineEdit::textChanged, this, [this] { refreshValidation(); });
    connect(segmentLocationsInput_, &QPlainTextEdit::textChanged, this, [this] { refreshValidation(); });
    connect(replicaInput_, &QPlainTextEdit::textChanged, this, [this] { refreshValidation(); });
    connect(readReplicaInput_, &QPlainTextEdit::textChanged, this, [this] { refreshValidation(); });

    connect(advancedToggleBtn_, &QPushButton::clicked, this, [this] {
        advancedExpanded_ = !advancedExpanded_;
        advancedPanel_->setVisible(advancedExpanded_);
        advancedToggleBtn_->setText(advancedExpanded_
            ? quesail::trText(QStringLiteral("收起高级选项"))
            : quesail::trText(QStringLiteral("展开高级选项")));
    });

    connect(copySqlBtn_, &QPushButton::clicked, this, [this] {
        if (lastGeneratedSql_.isEmpty())
            return;
        if (auto *cb = QApplication::clipboard())
            cb->setText(lastGeneratedSql_);
        footerStatus_->setText(quesail::trText(QStringLiteral("已复制 SQL")));
    });

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
}

QWidget *TablespaceCreateDialog::buildStep1Basic(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 4);
    layout->setSpacing(12);

    auto *nameWrap = new QWidget(page);
    auto *nameVBox = new QVBoxLayout(nameWrap);
    nameVBox->setContentsMargins(0, 0, 0, 0);
    nameVBox->setSpacing(4);
    nameInput_ = new TextInput(nameWrap);
    nameInput_->setObjectName(QStringLiteral("tablespaceWizardName"));
    nameInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如：app_data_ts")));
    nameFeedback_ = new QLabel(nameWrap);
    quesail::ui::applyRelativeFont(nameFeedback_, -1, false);
    nameVBox->addWidget(nameInput_);
    nameVBox->addWidget(nameFeedback_);
    layout->addWidget(makeFormRow(page, meta_.entityLabel + QStringLiteral(" *"), nameWrap));

    typeSelect_ = new Select(page);
    typeSelect_->setObjectName(QStringLiteral("tablespaceWizardType"));
    typeSelect_->addItems(family_ == Family::Db2
                              ? QStringList{quesail::trText(QStringLiteral("常规")),
                                            quesail::trText(QStringLiteral("大型")),
                                            quesail::trText(QStringLiteral("用户临时"))}
                              : family_ == Family::Informix
                                    ? QStringList{quesail::trText(QStringLiteral("普通 Dbspace")),
                                                  quesail::trText(QStringLiteral("临时 Dbspace"))}
                                    : QStringList{quesail::trText(QStringLiteral("永久")),
                                                  quesail::trText(QStringLiteral("临时"))});
    typeRow_ = makeFormRow(page, quesail::trText(QStringLiteral("表空间类型")), typeSelect_);
    typeRow_->setVisible(family_ == Family::Oracle || family_ == Family::Db2 ||
                         family_ == Family::YashanDb || family_ == Family::Informix ||
                         family_ == Family::Oscar);
    layout->addWidget(typeRow_);

    ownerInput_ = new TextInput(page);
    ownerInput_->setObjectName(QStringLiteral("tablespaceWizardOwner"));
    ownerInput_->setPlaceholderText(quesail::trText(QStringLiteral("留空则使用当前连接用户")));
    ownerRow_ = makeFormRow(page, quesail::trText(QStringLiteral("所有者")), ownerInput_);
    layout->addWidget(ownerRow_);
    ownerRow_->setVisible(family_ == Family::PostgreSql);

    encryptionSelect_ = new Select(page);
    encryptionSelect_->setObjectName(QStringLiteral("tablespaceWizardEncryption"));
    encryptionSelect_->addItem(quesail::trText(QStringLiteral("不加密")), QString{});
    for (const QString &alg : QStringList{QStringLiteral("AES-256"), QStringLiteral("AES-128"),
                                          QStringLiteral("AES-192"), QStringLiteral("SM4-CBC")}) {
        encryptionSelect_->addItem(alg, alg);
    }
    encryptionRow_ = makeFormRow(page, quesail::trText(QStringLiteral("加密算法")), encryptionSelect_);
    layout->addWidget(encryptionRow_);
    encryptionRow_->setVisible(family_ == Family::OceanBaseOracle || family_ == Family::OceanBaseMySql);

    damengCacheSelect_ = new Select(page);
    damengCacheSelect_->setObjectName(QStringLiteral("tablespaceWizardDamengCache"));
    damengCacheSelect_->addItem(quesail::trText(QStringLiteral("使用服务器默认")), QString{});
    damengCacheSelect_->addItem(QStringLiteral("NORMAL"), QStringLiteral("NORMAL"));
    damengCacheSelect_->addItem(QStringLiteral("KEEP"), QStringLiteral("KEEP"));
    damengCacheRow_ = makeFormRow(page, quesail::trText(QStringLiteral("缓冲策略")), damengCacheSelect_);
    layout->addWidget(damengCacheRow_);
    damengCacheRow_->setVisible(family_ == Family::Dameng);

    basicHintLabel_ = new QLabel(page);
    basicHintLabel_->setWordWrap(true);
    if (family_ == Family::OceanBaseOracle || family_ == Family::OceanBaseMySql)
        basicHintLabel_->setText(quesail::trText(QStringLiteral("创建当前租户的逻辑表空间，物理存储由 OceanBase 自动管理。")));
    else if (family_ == Family::Db2)
        basicHintLabel_->setText(quesail::trText(QStringLiteral("将使用 Db2 默认存储组自动分配容器。")));
    else if (family_ == Family::SqlServer)
        basicHintLabel_->setText(quesail::trText(QStringLiteral("将在当前数据库中新增用户文件组，创建后可继续追加数据文件。")));
    else
        basicHintLabel_->setText(quesail::trText(QStringLiteral("建议采用字母、数字与下划线组合命名，便于跨工具和脚本维护。")));
    layout->addWidget(basicHintLabel_);
    layout->addStretch(1);
    return page;
}

QWidget *TablespaceCreateDialog::buildStep2Storage(QWidget *parent) {
    auto *scroll = new QScrollArea(parent);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *page = new QWidget(scroll);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 4);
    layout->setSpacing(12);

    autoStorageInfoCard_ = new QFrame(page);
    autoStorageInfoCard_->setObjectName(QStringLiteral("tablespaceWizardInfoCard"));
    auto *infoLayout = new QVBoxLayout(autoStorageInfoCard_);
    infoLayout->setContentsMargins(12, 10, 12, 10);
    auto *infoLbl = new QLabel(quesail::trText(QStringLiteral("当前数据库在创建时由服务端按默认策略分配存储容量，可直接进入下一步或展开高级选项。")), autoStorageInfoCard_);
    infoLbl->setWordWrap(true);
    infoLayout->addWidget(infoLbl);
    autoStorageInfoCard_->setVisible(!supportsCreateSizing());
    layout->addWidget(autoStorageInfoCard_);

    sizingGroup_ = new QWidget(page);
    auto *sizingLayout = new QVBoxLayout(sizingGroup_);
    sizingLayout->setContentsMargins(0, 0, 0, 0);
    sizingLayout->setSpacing(12);

    auto *sizeRowField = new QWidget(sizingGroup_);
    auto *sizeHBox = new QHBoxLayout(sizeRowField);
    sizeHBox->setContentsMargins(0, 0, 0, 0);
    sizeHBox->setSpacing(8);
    sizeSpin_ = new NumberInput(sizeRowField);
    sizeSpin_->setObjectName(QStringLiteral("tablespaceWizardSize"));
    sizeSpin_->setRange(1, 67108864);
    sizeSpin_->setValue(128);
    sizeUnitSelect_ = new Select(sizeRowField);
    sizeUnitSelect_->setObjectName(QStringLiteral("tablespaceWizardSizeUnit"));
    sizeUnitSelect_->addItems(QStringList{QStringLiteral("MB"), QStringLiteral("GB")});
    sizeUnitSelect_->setFixedWidth(84);
    sizeHBox->addWidget(sizeSpin_, 1);
    sizeHBox->addWidget(sizeUnitSelect_);
    sizingLayout->addWidget(makeFormRow(sizingGroup_, quesail::trText(QStringLiteral("初始大小")), sizeRowField));

    growthGroup_ = new QWidget(sizingGroup_);
    auto *growthLayout = new QVBoxLayout(growthGroup_);
    growthLayout->setContentsMargins(0, 0, 0, 0);
    growthLayout->setSpacing(10);

    autoExtendCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用自动扩展")), growthGroup_);
    autoExtendCheck_->setObjectName(QStringLiteral("tablespaceWizardAutoExtend"));
    autoExtendCheck_->setChecked(true);
    growthLayout->addWidget(makeFormRow(growthGroup_, quesail::trText(QStringLiteral("自动扩展")), autoExtendCheck_));

    autoExtendOffHint_ = new QLabel(quesail::trText(QStringLiteral("表空间写满后将无法写入")), growthGroup_);
    autoExtendOffHint_->setObjectName(QStringLiteral("tablespaceWizardWarnHint"));
    autoExtendOffHint_->setVisible(false);
    growthLayout->addWidget(autoExtendOffHint_);

    growthStepSpin_ = new NumberInput(growthGroup_);
    growthStepSpin_->setObjectName(QStringLiteral("tablespaceWizardGrowthStep"));
    growthStepSpin_->setRange(1, 2048 * 1024);
    growthStepSpin_->setValue(family_ == Family::Dameng ? 16 : 1024);
    growthStepSpin_->setSuffix(family_ == Family::Dameng ? QStringLiteral(" MiB") : QStringLiteral(" KiB"));
    growthLayout->addWidget(makeFormRow(growthGroup_, quesail::trText(QStringLiteral("扩展步长")), growthStepSpin_));

    growthUnlimitedCheck_ = new CheckBox(quesail::trText(QStringLiteral("不限最大文件大小")), growthGroup_);
    growthUnlimitedCheck_->setObjectName(QStringLiteral("tablespaceWizardGrowthUnlimited"));
    growthUnlimitedCheck_->setChecked(true);
    growthLayout->addWidget(makeFormRow(growthGroup_, QString{}, growthUnlimitedCheck_));

    growthLimitSpin_ = new NumberInput(growthGroup_);
    growthLimitSpin_->setObjectName(QStringLiteral("tablespaceWizardGrowthLimit"));
    growthLimitSpin_->setRange(1, 67108864);
    growthLimitSpin_->setValue(1024);
    growthLimitSpin_->setSuffix(QStringLiteral(" MiB"));
    growthLimitSpin_->setEnabled(false);
    growthLayout->addWidget(makeFormRow(growthGroup_, quesail::trText(QStringLiteral("最大大小")), growthLimitSpin_));

    growthGroup_->setVisible(hasCreateGrowth());
    sizingLayout->addWidget(growthGroup_);
    sizingGroup_->setVisible(supportsCreateSizing());
    layout->addWidget(sizingGroup_);

    // Collapsible advanced options
    advancedToggleBtn_ = new PushButton(quesail::trText(QStringLiteral("展开高级选项")), page);
    advancedToggleBtn_->setObjectName(QStringLiteral("tablespaceWizardAdvancedToggle"));
    advancedToggleBtn_->setVisible(hasAdvancedOptions());
    layout->addWidget(advancedToggleBtn_, 0, Qt::AlignLeft);

    advancedPanel_ = new QFrame(page);
    advancedPanel_->setObjectName(QStringLiteral("tablespaceWizardAdvancedPanel"));
    auto *advLayout = new QVBoxLayout(advancedPanel_);
    advLayout->setContentsMargins(12, 10, 12, 10);
    advLayout->setSpacing(10);

    bigfileCheck_ = new CheckBox(quesail::trText(QStringLiteral("使用单个大文件")), advancedPanel_);
    bigfileRow_ = makeFormRow(advancedPanel_, quesail::trText(QStringLiteral("大文件模式")), bigfileCheck_);
    advLayout->addWidget(bigfileRow_);
    bigfileRow_->setVisible(family_ == Family::Oracle);

    relativeCheck_ = new CheckBox(quesail::trText(QStringLiteral("使用相对目录")), advancedPanel_);
    relativeRow_ = makeFormRow(advancedPanel_, quesail::trText(QStringLiteral("目录模式")), relativeCheck_);
    advLayout->addWidget(relativeRow_);
    relativeRow_->setVisible(quesail::usesGaussJdbc(profile_.driver) ||
                             profile_.driver == quesail::DatabaseKind::GBase8c);

    maxSizeInput_ = new TextInput(advancedPanel_);
    maxSizeRow_ = makeFormRow(advancedPanel_, quesail::trText(QStringLiteral("容量上限")), maxSizeInput_);
    maxSizeRow_->setVisible(family_ == Family::GBase8a ||
                            quesail::hasGaussDatabaseNode(profile_.driver) ||
                            quesail::usesGaussWireCatalog(profile_.driver));
    advLayout->addWidget(maxSizeRow_);

    segmentLocationsInput_ = new MultiLineInput(advancedPanel_);
    segmentLocationsInput_->setMaximumHeight(64);
    segmentLocationsRow_ = makeFormRow(advancedPanel_, quesail::trText(QStringLiteral("分段目录")), segmentLocationsInput_);
    advLayout->addWidget(segmentLocationsRow_);
    segmentLocationsRow_->setVisible(profile_.driver == quesail::DatabaseKind::Cloudberry);

    replicaInput_ = new MultiLineInput(advancedPanel_);
    replicaInput_->setMaximumHeight(64);
    replicaRow_ = makeFormRow(advancedPanel_, quesail::trText(QStringLiteral("主副本放置")), replicaInput_);
    advLayout->addWidget(replicaRow_);
    replicaRow_->setVisible(family_ == Family::Yugabyte);

    readReplicaInput_ = new MultiLineInput(advancedPanel_);
    readReplicaInput_->setMaximumHeight(64);
    readReplicaRow_ = makeFormRow(advancedPanel_, quesail::trText(QStringLiteral("只读副本放置")), readReplicaInput_);
    advLayout->addWidget(readReplicaRow_);
    readReplicaRow_->setVisible(family_ == Family::Yugabyte);

    advancedPanel_->setVisible(false);
    layout->addWidget(advancedPanel_);
    layout->addStretch(1);

    scroll->setWidget(page);
    return scroll;
}

QWidget *TablespaceCreateDialog::buildStep3Files(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 4);
    layout->setSpacing(12);

    autoFilesInfoCard_ = new QFrame(page);
    autoFilesInfoCard_->setObjectName(QStringLiteral("tablespaceWizardInfoCard"));
    auto *autoLayout = new QVBoxLayout(autoFilesInfoCard_);
    autoLayout->setContentsMargins(12, 10, 12, 10);
    auto *autoLbl = new QLabel(quesail::trText(QStringLiteral("当前数据库自动管理底层数据文件或容器，无需手动指定路径，可直接进入下一步确认并创建。")), autoFilesInfoCard_);
    autoLbl->setWordWrap(true);
    autoLayout->addWidget(autoLbl);
    autoFilesInfoCard_->setVisible(!supportsCreatePath());
    layout->addWidget(autoFilesInfoCard_);

    filePathGroup_ = new QWidget(page);
    auto *pathGroupLayout = new QVBoxLayout(filePathGroup_);
    pathGroupLayout->setContentsMargins(0, 0, 0, 0);
    pathGroupLayout->setSpacing(10);

    auto *pathFieldWrap = new QWidget(filePathGroup_);
    auto *pathHBox = new QHBoxLayout(pathFieldWrap);
    pathHBox->setContentsMargins(0, 0, 0, 0);
    pathHBox->setSpacing(8);
    locationInput_ = new TextInput(pathFieldWrap);
    locationInput_->setObjectName(QStringLiteral("tablespaceWizardPath"));
    locationInput_->setPlaceholderText(suggestedPath());
    suggestPathBtn_ = new PushButton(quesail::trText(QStringLiteral("填充推荐路径")), pathFieldWrap);
    suggestPathBtn_->setObjectName(QStringLiteral("tablespaceWizardSuggestPathBtn"));
    pathHBox->addWidget(locationInput_, 1);
    pathHBox->addWidget(suggestPathBtn_);
    pathGroupLayout->addWidget(makeFormRow(
        filePathGroup_,
        (family_ == Family::PostgreSql || family_ == Family::GBase8a)
            ? quesail::trText(QStringLiteral("服务器目录"))
            : family_ == Family::Informix
                  ? quesail::trText(QStringLiteral("Chunk 路径"))
                  : quesail::trText(QStringLiteral("数据文件路径")),
        pathFieldWrap));

    pathHintLabel_ = new QLabel(filePathGroup_);
    pathHintLabel_->setWordWrap(true);
    if (family_ == Family::MySql)
        pathHintLabel_->setText(quesail::trText(QStringLiteral("请填写 MySQL 服务器上的新 .ibd 文件名，或已配置的外部目录路径。")));
    else if (family_ == Family::Oracle)
        pathHintLabel_->setText(quesail::trText(QStringLiteral("留空时将由 Oracle 自动创建文件（需要启用 OMF）。")));
    else if (family_ == Family::PostgreSql)
        pathHintLabel_->setText(quesail::trText(QStringLiteral("请填写数据库服务器上已存在的空目录，并确保服务账户拥有读写权限。")));
    else if (family_ == Family::Dameng)
        pathHintLabel_->setText(quesail::trText(QStringLiteral("请填写达梦服务器上的新数据文件路径，初始大小将按数据库页大小校验。")));
    else
        pathHintLabel_->setText(quesail::trText(QStringLiteral("请确认目标路径在数据库服务器上存在且服务账户可写入。")));
    pathGroupLayout->addWidget(pathHintLabel_);
    filePathGroup_->setVisible(supportsCreatePath());
    layout->addWidget(filePathGroup_);

    fileSummaryCard_ = new QFrame(page);
    fileSummaryCard_->setObjectName(QStringLiteral("tablespaceWizardInfoCard"));
    auto *sumLayout = new QVBoxLayout(fileSummaryCard_);
    sumLayout->setContentsMargins(12, 10, 12, 10);
    fileSummaryLabel_ = new QLabel(fileSummaryCard_);
    fileSummaryLabel_->setWordWrap(true);
    fileSummaryLabel_->setProperty("i18nSkip", true);
    sumLayout->addWidget(fileSummaryLabel_);
    layout->addWidget(fileSummaryCard_);

    layout->addStretch(1);
    return page;
}

QWidget *TablespaceCreateDialog::buildStep4Confirm(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 4);
    layout->setSpacing(10);

    summaryCard_ = new QFrame(page);
    summaryCard_->setObjectName(QStringLiteral("tablespaceWizardSummaryCard"));
    auto *sumLayout = new QVBoxLayout(summaryCard_);
    sumLayout->setContentsMargins(14, 12, 14, 12);
    sumLayout->setSpacing(6);

    summaryBasicLabel_ = new QLabel(summaryCard_);
    summaryBasicLabel_->setWordWrap(true);
    summaryBasicLabel_->setProperty("i18nSkip", true);
    summaryStorageLabel_ = new QLabel(summaryCard_);
    summaryStorageLabel_->setWordWrap(true);
    summaryStorageLabel_->setProperty("i18nSkip", true);
    summaryFilesLabel_ = new QLabel(summaryCard_);
    summaryFilesLabel_->setWordWrap(true);
    summaryFilesLabel_->setProperty("i18nSkip", true);

    sumLayout->addWidget(summaryBasicLabel_);
    sumLayout->addWidget(summaryStorageLabel_);
    sumLayout->addWidget(summaryFilesLabel_);
    layout->addWidget(summaryCard_);

    auto *previewHeader = new QHBoxLayout;
    previewHeader->addWidget(new QLabel(quesail::trText(QStringLiteral("SQL 预览")), page));
    previewHeader->addStretch(1);
    copySqlBtn_ = new PushButton(quesail::trText(QStringLiteral("复制 SQL")), page);
    copySqlBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Copy, false));
    previewHeader->addWidget(copySqlBtn_);
    layout->addLayout(previewHeader);

    sqlPreview_ = new QPlainTextEdit(page);
    sqlPreview_->setObjectName(QStringLiteral("tablespaceWizardSqlPreview"));
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setFont(monoPreviewFont());
    sqlPreview_->setMinimumHeight(130);
    sqlPreview_->setProperty("i18nSkip", true);
    layout->addWidget(sqlPreview_, 1);
    return page;
}

void TablespaceCreateDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;

    if (auto *sub = findChild<QLabel *>(QStringLiteral("tablespaceWizardSubtitle")))
        sub->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));

    if (auto *stepper = findChild<QFrame *>(QStringLiteral("tablespaceWizardStepper")))
        stepper->setStyleSheet(QStringLiteral(
            "QFrame#tablespaceWizardStepper { background-color: %1; border: 1px solid %2; border-radius: 8px; }")
            .arg(c.bgSubtle, c.borderSubtle));

    for (QFrame *card : {autoStorageInfoCard_, autoFilesInfoCard_, fileSummaryCard_, summaryCard_, advancedPanel_}) {
        if (!card)
            continue;
        card->setStyleSheet(QStringLiteral(
            "QFrame { background-color: %1; border: 1px solid %2; border-radius: 8px; } QLabel { border: none; background: transparent; }")
            .arg(c.bgSurface, c.borderSubtle));
    }

    if (basicHintLabel_)
        basicHintLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    if (pathHintLabel_)
        pathHintLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    if (autoExtendOffHint_)
        autoExtendOffHint_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.warning));
    if (footerStatus_)
        footerStatus_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));

    if (errorBanner_) {
        QColor dangerBg(c.danger);
        dangerBg.setAlphaF(0.12);
        QColor dangerBorder(c.danger);
        dangerBorder.setAlphaF(0.45);
        errorBanner_->setStyleSheet(QStringLiteral(
            "QFrame#tablespaceWizardErrorBanner { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(dangerBg.name(QColor::HexArgb), dangerBorder.name(QColor::HexArgb)));
        errorBannerLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; border: none; }").arg(c.danger));
    }

    if (sqlPreview_) {
        sqlPreview_->setStyleSheet(QStringLiteral(
            "QPlainTextEdit { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 8px; }")
            .arg(e.background, e.foreground, c.borderSubtle));
    }

    if (createBtn_)
        createBtn_->setIcon(quesail::ui::quickActionIcon(Icon::Add, false, QColor(c.accentText)));

    updateStepper();
    refreshValidation();
}

void TablespaceCreateDialog::updateStepper() {
    const auto &c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < 4; ++i) {
        if (!stepBadges_[i])
            continue;
        if (i == currentStep_) {
            stepBadges_[i]->setStyleSheet(QStringLiteral(
                "QLabel { background-color: %1; color: %2; border-radius: 6px; font-weight: 600; padding: 2px 8px; }")
                .arg(c.accent, c.accentText));
        } else if (i < currentStep_) {
            QColor softSuccess(c.success);
            softSuccess.setAlphaF(0.14);
            stepBadges_[i]->setStyleSheet(QStringLiteral(
                "QLabel { background-color: %1; color: %2; border-radius: 6px; font-weight: 500; padding: 2px 8px; }")
                .arg(softSuccess.name(QColor::HexArgb), c.success));
        } else {
            stepBadges_[i]->setStyleSheet(QStringLiteral(
                "QLabel { background: transparent; color: %1; border-radius: 6px; padding: 2px 8px; }")
                .arg(c.textMuted));
        }
    }
    for (int i = 0; i < 3; ++i) {
        if (stepConnectors_[i])
            stepConnectors_[i]->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(c.textMuted));
    }
}

void TablespaceCreateDialog::goToStep(int step) {
    currentStep_ = std::clamp(step, 0, 3);
    pages_->setCurrentIndex(currentStep_);
    if (locationInput_ && currentStep_ == 2)
        locationInput_->setPlaceholderText(suggestedPath());
    updateStepper();
    updateNavigation();
    refreshValidation();
    if (currentStep_ == 3)
        refreshSummaryAndSql();
}

void TablespaceCreateDialog::updateNavigation() {
    prevBtn_->setVisible(currentStep_ > 0);
    nextBtn_->setVisible(currentStep_ < 3);
    createBtn_->setVisible(currentStep_ == 3);
}

quesail::TablespaceRequest TablespaceCreateDialog::buildRequest() const {
    quesail::TablespaceRequest req;
    req.action = Action::Create;
    req.name = nameInput_->text().trimmed();
    req.owner = ownerInput_->text().trimmed();
    req.location = locationInput_->text().trimmed();
    req.segmentLocations = segmentLocationsInput_->toPlainText();
    req.encryption = encryptionSelect_->currentData().toString();
    req.maxSize = maxSizeInput_->text().trimmed();
    req.replicaPlacement = replicaInput_->toPlainText();
    req.readReplicaPlacement = readReplicaInput_->toPlainText();
    req.bigfile = bigfileCheck_->isChecked();
    req.relative = relativeCheck_->isChecked();
    req.damengCache = damengCacheSelect_->currentData().toString();
    req.sizeMiB = effectiveSizeMiB();
    req.temporary = (family_ == Family::Oracle || family_ == Family::YashanDb ||
                     family_ == Family::Informix || family_ == Family::Oscar) &&
                    typeSelect_->currentIndex() == 1;
    if (family_ == Family::Db2) {
        using T = quesail::Db2TablespaceType;
        req.db2Type = typeSelect_->currentIndex() == 1 ? T::Large
                    : typeSelect_->currentIndex() == 2 ? T::UserTemporary
                                                       : T::Regular;
    }
    if (hasCreateGrowth()) {
        req.growthExplicit = true;
        req.autoExtend = autoExtendCheck_->isChecked();
        req.growthUnlimited = growthUnlimitedCheck_->isChecked();
        const int stepUnitKiB = (family_ == Family::Dameng) ? 1024 : 1;
        req.growthStepKiB = growthStepSpin_->value() * stepUnitKiB;
        req.growthLimitMiB = growthLimitSpin_->value();
    }
    return req;
}

void TablespaceCreateDialog::refreshValidation() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString name = nameInput_->text().trimmed();
    const bool dup = isNameDuplicate();
    bool step0Ok = false;

    if (name.isEmpty()) {
        nameFeedback_->setText(quesail::trText(QStringLiteral("请输入表空间名称")));
        nameFeedback_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    } else if (dup) {
        nameFeedback_->setText(quesail::trText(QStringLiteral("✗ 名称已存在，请更换其他名称")));
        nameFeedback_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.danger));
    } else {
        nameFeedback_->setText(quesail::trText(QStringLiteral("✓ 名称可用")));
        nameFeedback_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.success));
        step0Ok = true;
    }

    if (fileSummaryLabel_) {
        if (!supportsCreatePath()) {
            fileSummaryLabel_->setText(quesail::trText(QStringLiteral("由数据库自动管理存储文件。")));
        } else {
            const QString path = locationInput_->text().trimmed();
            const QString sizeText = supportsCreateSizing()
                ? formatStorageBytes(qint64(effectiveSizeMiB()) * 1048576)
                : quesail::trText(QStringLiteral("服务器默认"));
            fileSummaryLabel_->setText(path.isEmpty()
                ? quesail::trText(QStringLiteral("文件路径留空 · 初始大小：%1")).arg(sizeText)
                : quesail::trText(QStringLiteral("共 1 个数据文件 · 初始大小：%1\n%2")).arg(sizeText, path));
        }
    }

    if (currentStep_ == 0)
        nextBtn_->setEnabled(!working_.load() && step0Ok);
    else if (currentStep_ == 1)
        nextBtn_->setEnabled(!working_.load());
    else if (currentStep_ == 2)
        nextBtn_->setEnabled(!working_.load());
    else
        refreshSummaryAndSql();
}

void TablespaceCreateDialog::refreshSummaryAndSql() {
    const auto req = buildRequest();
    const QString typeStr = typeRow_->isVisible() ? typeSelect_->currentText() : quesail::trText(QStringLiteral("默认"));
    summaryBasicLabel_->setText(quesail::trText(QStringLiteral("基本信息：%1  ·  %2  ·  类型：%3"))
                                    .arg(profile_.name, req.name.isEmpty() ? QStringLiteral("-") : req.name, typeStr));

    if (supportsCreateSizing()) {
        QString storageStr = quesail::trText(QStringLiteral("存储参数：初始 %1"))
                                 .arg(formatStorageBytes(qint64(req.sizeMiB) * 1048576));
        if (hasCreateGrowth()) {
            storageStr += req.autoExtend
                ? quesail::trText(QStringLiteral(" · 自动扩展（%1）"))
                      .arg(req.growthUnlimited ? quesail::trText(QStringLiteral("最大不限"))
                                               : formatStorageBytes(qint64(req.growthLimitMiB) * 1048576))
                : quesail::trText(QStringLiteral(" · 不自动扩展"));
        }
        summaryStorageLabel_->setText(storageStr);
    } else {
        summaryStorageLabel_->setText(quesail::trText(QStringLiteral("存储参数：由数据库服务端默认策略管理")));
    }

    if (supportsCreatePath()) {
        summaryFilesLabel_->setText(quesail::trText(QStringLiteral("数据文件：%1"))
                                        .arg(req.location.isEmpty() ? quesail::trText(QStringLiteral("由服务器默认创建")) : req.location));
    } else {
        summaryFilesLabel_->setText(quesail::trText(QStringLiteral("数据文件：自动分配")));
    }

    sqlValid_ = false;
    lastGeneratedSql_.clear();
    if (isNameDuplicate()) {
        sqlPreview_->clear();
        sqlPreview_->setPlaceholderText(quesail::trText(QStringLiteral("表空间名称已存在，请返回第一步修改。")));
        copySqlBtn_->setEnabled(false);
        createBtn_->setEnabled(false);
        return;
    }

    try {
        const QString sql = quesail::tablespaceSql(profile_, folderNode_, req) + QLatin1Char(';');
        lastGeneratedSql_ = sql;
        sqlPreview_->setPlainText(sql);
        sqlValid_ = true;
        copySqlBtn_->setEnabled(!sql.isEmpty());
        createBtn_->setEnabled(!working_.load() && !profile_.readOnly);
        clearInlineError();
    } catch (const std::exception &ex) {
        const QString msg = QString::fromUtf8(ex.what());
        sqlPreview_->clear();
        sqlPreview_->setPlaceholderText(msg);
        copySqlBtn_->setEnabled(false);
        createBtn_->setEnabled(false);
        showInlineError(msg);
    }
}

void TablespaceCreateDialog::showInlineError(const QString &message) {
    errorBannerLabel_->setText(message);
    errorBanner_->setVisible(!message.isEmpty());
}

void TablespaceCreateDialog::clearInlineError() {
    errorBannerLabel_->clear();
    errorBanner_->setVisible(false);
}

void TablespaceCreateDialog::setWorking(bool working, const QString &message) {
    working_.store(working);
    prevBtn_->setEnabled(!working);
    nextBtn_->setEnabled(!working);
    createBtn_->setEnabled(!working && sqlValid_ && !profile_.readOnly);
    cancelBtn_->setText(working ? quesail::trText(QStringLiteral("停止"))
                                : quesail::trText(QStringLiteral("取消")));
    footerStatus_->setText(message);
}

void TablespaceCreateDialog::submitCreate() {
    if (working_.load() || !sqlValid_ || profile_.readOnly)
        return;
    const auto resolved = profileResolver_
        ? profileResolver_(folderNode_)
        : std::optional<quesail::ConnectionProfile>(profile_);
    if (!resolved) {
        showInlineError(quesail::trText(QStringLiteral("无法获取当前连接配置")));
        return;
    }
    const quesail::TablespaceRequest req = buildRequest();
    const quesail::CatalogNode nodeCopy = folderNode_;
    cancel_ = quesail::cancellation();
    const auto taskCancel = cancel_;
    clearInlineError();
    setWorking(true, quesail::trText(QStringLiteral("正在创建表空间")));

    QPointer<TablespaceCreateDialog> self(this);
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
        QMetaObject::invokeMethod(self.data(), [self, req, err] {
            if (!self)
                return;
            self->setWorking(false);
            if (!err.isEmpty()) {
                self->showInlineError(err);
                return;
            }
            emit self->created(req.name);
            self->accept();
        }, Qt::QueuedConnection);
    });
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void TablespaceCreateDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

} // namespace quesail::ui
