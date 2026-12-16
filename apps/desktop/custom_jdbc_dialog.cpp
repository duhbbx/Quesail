#include "custom_jdbc_dialog.hpp"
#include "background_job.hpp"
#include "components.hpp"
#include "database_action_form.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QThreadPool>
#include <QVBoxLayout>
#include <utility>

namespace {

constexpr qint64 kMaxManifestReadBytes = 4 * 1024 * 1024;

quesail::ui::TextInput *makeTextInput(const QString &objectName,
                                      const QString &placeholder = {},
                                      QWidget *parent = nullptr) {
    auto *edit = new quesail::ui::TextInput(parent);
    edit->setObjectName(objectName);
    edit->setProperty("databaseActionInput", true);
    if (!placeholder.isEmpty())
        edit->setPlaceholderText(placeholder);
    return edit;
}

QString formatVerificationReport(const quesail::OfflineDriverBundleManifest &manifest,
                                 const quesail::OfflineBundleVerification &result) {
    QStringList lines;
    lines << quesail::trText(QStringLiteral("离线包版本: %1")).arg(manifest.bundleVersion);
    lines << quesail::trText(QStringLiteral("目标平台: %1"))
                 .arg(manifest.platform.isEmpty() ? quesail::trText(QStringLiteral("通用")) : manifest.platform);
    lines << quesail::trText(QStringLiteral("清单条目总数: %1")).arg(manifest.entries.size());
    lines << quesail::trText(QStringLiteral("校验通过文件数: %1")).arg(result.verifiedFiles);
    lines << quesail::trText(QStringLiteral("缺失文件数: %1")).arg(result.missingFiles.size());
    lines << quesail::trText(QStringLiteral("SHA-256 / 大小异常数: %1")).arg(result.checksumMismatches.size());
    lines << quesail::trText(QStringLiteral("校验结论: %1"))
                 .arg(result.valid ? quesail::trText(QStringLiteral("全部通过"))
                                   : quesail::trText(QStringLiteral("校验失败")));

    if (!result.error.isEmpty()) {
        lines << QString();
        lines << quesail::trText(QStringLiteral("错误详情: %1")).arg(result.error);
    }
    if (!result.missingFiles.isEmpty()) {
        lines << QString();
        lines << quesail::trText(QStringLiteral("缺失文件列表:"));
        for (const QString &path : result.missingFiles)
            lines << QStringLiteral("  - ") + path;
    }
    if (!result.checksumMismatches.isEmpty()) {
        lines << QString();
        lines << quesail::trText(QStringLiteral("SHA-256 或大小校验异常列表:"));
        for (const QString &path : result.checksumMismatches)
            lines << QStringLiteral("  - ") + path;
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

CustomJdbcDialog::CustomJdbcDialog(const QString &registryFilePath, QWidget *parent)
    : QDialog(parent), registryFilePath_(registryFilePath.trimmed()) {
    setObjectName(QStringLiteral("customJdbcDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("自定义 JDBC 与离线驱动管理")));
    resize(920, 680);
    setMinimumSize(760, 560);

    namespace form = quesail::ui::databaseActionForm;
    auto *outer = form::layout(
        *this,
        windowTitle(),
        quesail::trText(QStringLiteral("管理多 JAR 隔离驱动、离线驱动包 SHA-256 校验与企业 HTTPS 下载镜像")),
        QStringLiteral("database"));

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("customJdbcTabs"));
    tabs_->addTab(buildDriversTab(), quesail::trText(QStringLiteral("自定义 JDBC 驱动")));
    tabs_->addTab(buildOfflineBundleTab(), quesail::trText(QStringLiteral("离线驱动包校验")));
    tabs_->addTab(buildMirrorsTab(), quesail::trText(QStringLiteral("企业镜像与源配置")));
    outer->addWidget(tabs_, 1);

    footerStatusLabel_ = form::message({}, "databaseActionHint");
    footerStatusLabel_->setObjectName(QStringLiteral("customJdbcFooterStatus"));
    outer->addWidget(footerStatusLabel_);

    auto *footer = form::footerBar(outer);
    footer->addStretch();
    saveBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("保存配置")), this);
    saveBtn_->setObjectName(QStringLiteral("saveCustomJdbcRegistry"));
    saveBtn_->setProperty("primary", true);
    saveBtn_->setAutoDefault(false);
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    closeBtn_->setObjectName(QStringLiteral("closeCustomJdbcDialog"));
    closeBtn_->setAutoDefault(false);
    footer->addWidget(saveBtn_);
    footer->addWidget(closeBtn_);

    connect(saveBtn_, &QPushButton::clicked, this, [this] { saveAllSettings(false); });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::reject);

    loadRegistryFromDisk();
}

CustomJdbcDialog::~CustomJdbcDialog() {
    if (verifyCancel_)
        verifyCancel_->store(true, std::memory_order_relaxed);
}

QWidget *CustomJdbcDialog::buildDriversTab() {
    namespace form = quesail::ui::databaseActionForm;
    auto *page = new QWidget(this);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(10, 10, 10, 10);
    pageLayout->setSpacing(10);

    auto *splitter = new QSplitter(Qt::Horizontal, page);
    splitter->setChildrenCollapsible(false);

    // Left: driver list + add/remove
    auto *leftCard = new QFrame(splitter);
    quesail::ui::styleCardPanel(leftCard);
    auto *leftLayout = new QVBoxLayout(leftCard);
    leftLayout->setContentsMargins(10, 10, 10, 10);
    leftLayout->setSpacing(8);

    auto *listTitle = new QLabel(quesail::trText(QStringLiteral("已注册自定义驱动")), leftCard);
    listTitle->setObjectName(QStringLiteral("databaseActionSection"));
    leftLayout->addWidget(listTitle);

    driverList_ = new QListWidget(leftCard);
    driverList_->setObjectName(QStringLiteral("customJdbcDriverList"));
    driverList_->setMinimumWidth(210);
    leftLayout->addWidget(driverList_, 1);

    auto *listActions = new QHBoxLayout;
    listActions->setSpacing(6);
    addDriverBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("添加驱动")),
                                            QStringLiteral("addCustomJdbcDriver"),
                                            quesail::ui::QuickActionIcon::NewTable,
                                            leftCard);
    removeDriverBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("删除驱动")),
                                               QStringLiteral("removeCustomJdbcDriver"),
                                               quesail::ui::QuickActionIcon::Remove,
                                               leftCard);
    listActions->addWidget(addDriverBtn_);
    listActions->addWidget(removeDriverBtn_);
    listActions->addStretch();
    leftLayout->addLayout(listActions);
    splitter->addWidget(leftCard);

    // Right: driver configuration form
    auto *scroll = new QScrollArea(splitter);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *rightContainer = new QWidget(scroll);
    auto *rightLayout = new QVBoxLayout(rightContainer);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(10);

    auto *basePanel = form::panel(rightLayout);
    basePanel->addWidget(quesail::ui::connectionForm::iconHeading(
        QStringLiteral("sliders-horizontal"), quesail::trText(QStringLiteral("驱动基本属性")), "databaseActionSection"));

    auto *formLayout = new QFormLayout;
    formLayout->setSpacing(8);
    idEdit_ = makeTextInput(QStringLiteral("customJdbcIdEdit"),
                            QStringLiteral("com.example.custom-db"),
                            rightContainer);
    nameEdit_ = makeTextInput(QStringLiteral("customJdbcNameEdit"),
                              quesail::trText(QStringLiteral("示例自定义数据库")),
                              rightContainer);
    driverClassEdit_ = makeTextInput(QStringLiteral("customJdbcClassEdit"),
                                     QStringLiteral("com.example.jdbc.Driver"),
                                     rightContainer);
    urlTemplateEdit_ = makeTextInput(QStringLiteral("customJdbcUrlTemplateEdit"),
                                     QStringLiteral("jdbc:custom://{host}:{port}/{database}"),
                                     rightContainer);

    auto *portAndVerRow = new QHBoxLayout;
    portAndVerRow->setSpacing(8);
    defaultPortSpin_ = new quesail::ui::NumberInput(rightContainer);
    defaultPortSpin_->setObjectName(QStringLiteral("customJdbcDefaultPort"));
    defaultPortSpin_->setRange(0, 65535);
    defaultPortSpin_->setSpecialValueText(quesail::trText(QStringLiteral("自动")));
    versionTagEdit_ = makeTextInput(QStringLiteral("customJdbcVersionTagEdit"),
                                    QStringLiteral("1.0.0"),
                                    rightContainer);
    portAndVerRow->addWidget(defaultPortSpin_);
    portAndVerRow->addWidget(new QLabel(quesail::trText(QStringLiteral("版本标签")), rightContainer));
    portAndVerRow->addWidget(versionTagEdit_, 1);

    isolatedProcessCheck_ = new quesail::ui::CheckBox(
        quesail::trText(QStringLiteral("使用独立隔离进程加载多 JAR 类路径（避免驱动依赖冲突）")),
        rightContainer);
    isolatedProcessCheck_->setObjectName(QStringLiteral("customJdbcIsolatedProcess"));
    isolatedProcessCheck_->setChecked(true);

    licenseNoteEdit_ = makeTextInput(QStringLiteral("customJdbcLicenseNoteEdit"),
                                     quesail::trText(QStringLiteral("可选：厂商许可证或驱动说明")),
                                     rightContainer);
    sampleSqlEdit_ = makeTextInput(QStringLiteral("customJdbcSampleSqlEdit"),
                                   QStringLiteral("SELECT 1"),
                                   rightContainer);

    formLayout->addRow(quesail::trText(QStringLiteral("驱动 ID")), idEdit_);
    formLayout->addRow(quesail::trText(QStringLiteral("显示名称")), nameEdit_);
    formLayout->addRow(quesail::trText(QStringLiteral("Driver Class")), driverClassEdit_);
    formLayout->addRow(quesail::trText(QStringLiteral("URL 模板")), urlTemplateEdit_);
    formLayout->addRow(quesail::trText(QStringLiteral("默认端口")), portAndVerRow);
    formLayout->addRow(quesail::trText(QStringLiteral("进程隔离")), isolatedProcessCheck_);
    formLayout->addRow(quesail::trText(QStringLiteral("许可证说明")), licenseNoteEdit_);
    formLayout->addRow(quesail::trText(QStringLiteral("探活 SQL")), sampleSqlEdit_);
    basePanel->addLayout(formLayout);

    // Multi-JAR panel
    auto *jarPanel = form::panel(rightLayout);
    jarPanel->addWidget(quesail::ui::connectionForm::iconHeading(
        QStringLiteral("database"), quesail::trText(QStringLiteral("多 JAR 依赖隔离列表")), "databaseActionSection"));
    jarList_ = new QListWidget(rightContainer);
    jarList_->setObjectName(QStringLiteral("customJdbcJarList"));
    jarList_->setMinimumHeight(105);
    jarPanel->addWidget(jarList_);

    auto *jarActions = new QHBoxLayout;
    jarActions->setSpacing(6);
    addJarBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("添加 JAR")),
                                         QStringLiteral("addCustomJdbcJar"),
                                         quesail::ui::QuickActionIcon::Open,
                                         rightContainer);
    removeJarBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("移除 JAR")),
                                            QStringLiteral("removeCustomJdbcJar"),
                                            quesail::ui::QuickActionIcon::Remove,
                                            rightContainer);
    jarActions->addWidget(addJarBtn_);
    jarActions->addWidget(removeJarBtn_);
    jarActions->addStretch();
    jarPanel->addLayout(jarActions);

    // URL Preview panel
    auto *previewPanel = form::panel(rightLayout);
    previewPanel->addWidget(quesail::ui::connectionForm::iconHeading(
        QStringLiteral("file-code"), quesail::trText(QStringLiteral("URL 模板预览测试")), "databaseActionSection"));

    auto *previewParamsRow = new QHBoxLayout;
    previewParamsRow->setSpacing(6);
    previewHostEdit_ = makeTextInput(QStringLiteral("customJdbcPreviewHost"), QStringLiteral("127.0.0.1"), rightContainer);
    previewHostEdit_->setText(QStringLiteral("127.0.0.1"));
    previewPortSpin_ = new quesail::ui::NumberInput(rightContainer);
    previewPortSpin_->setObjectName(QStringLiteral("customJdbcPreviewPort"));
    previewPortSpin_->setRange(0, 65535);
    previewPortSpin_->setValue(5432);
    previewDbEdit_ = makeTextInput(QStringLiteral("customJdbcPreviewDb"), QStringLiteral("demo_db"), rightContainer);
    previewDbEdit_->setText(QStringLiteral("demo_db"));
    previewSchemaEdit_ = makeTextInput(QStringLiteral("customJdbcPreviewSchema"), QStringLiteral("public"), rightContainer);
    previewSchemaEdit_->setText(QStringLiteral("public"));
    previewUrlBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("测试 URL 预览")),
                                             QStringLiteral("testCustomJdbcUrlPreview"),
                                             quesail::ui::QuickActionIcon::Refresh,
                                             rightContainer);

    previewParamsRow->addWidget(previewHostEdit_, 2);
    previewParamsRow->addWidget(previewPortSpin_, 1);
    previewParamsRow->addWidget(previewDbEdit_, 2);
    previewParamsRow->addWidget(previewSchemaEdit_, 2);
    previewParamsRow->addWidget(previewUrlBtn_);
    previewPanel->addLayout(previewParamsRow);

    urlPreviewOutput_ = makeTextInput(QStringLiteral("customJdbcUrlPreviewOutput"), {}, rightContainer);
    urlPreviewOutput_->setReadOnly(true);
    urlPreviewOutput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    previewPanel->addWidget(urlPreviewOutput_);

    rightLayout->addStretch(1);
    scroll->setWidget(rightContainer);
    splitter->addWidget(scroll);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 7);
    pageLayout->addWidget(splitter, 1);

    connect(driverList_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (updatingForm_)
            return;
        commitEditorToCurrentSpec();
        populateEditorFromSpec(row);
    });
    connect(addDriverBtn_, &QToolButton::clicked, this, &CustomJdbcDialog::addDriverSpec);
    connect(removeDriverBtn_, &QToolButton::clicked, this, &CustomJdbcDialog::removeCurrentDriverSpec);
    connect(addJarBtn_, &QToolButton::clicked, this, &CustomJdbcDialog::addJarFilesToCurrentSpec);
    connect(removeJarBtn_, &QToolButton::clicked, this, &CustomJdbcDialog::removeSelectedJarFromCurrentSpec);
    connect(previewUrlBtn_, &QToolButton::clicked, this, &CustomJdbcDialog::updateUrlPreview);

    for (auto *edit : {idEdit_, nameEdit_, driverClassEdit_, urlTemplateEdit_,
                       versionTagEdit_, licenseNoteEdit_, sampleSqlEdit_}) {
        connect(edit, &QLineEdit::textEdited, this, [this] {
            if (updatingForm_)
                return;
            commitEditorToCurrentSpec();
            updateUrlPreview();
        });
    }
    connect(defaultPortSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int port) {
        if (updatingForm_)
            return;
        if (port > 0)
            previewPortSpin_->setValue(port);
        commitEditorToCurrentSpec();
        updateUrlPreview();
    });
    connect(isolatedProcessCheck_, &QCheckBox::toggled, this, [this] {
        if (!updatingForm_)
            commitEditorToCurrentSpec();
    });

    return page;
}

QWidget *CustomJdbcDialog::buildOfflineBundleTab() {
    namespace form = quesail::ui::databaseActionForm;
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(10);

    auto *pickerPanel = form::panel(layout);
    pickerPanel->addWidget(quesail::ui::connectionForm::iconHeading(
        QStringLiteral("folder"), quesail::trText(QStringLiteral("离线驱动包目录与清单选择")), "databaseActionSection"));
    pickerPanel->addWidget(form::message(quesail::trText(
        QStringLiteral("选择包含离线 JRE 与 JDBC JAR 的本地目录及 manifest.json，在后台线程执行流式 SHA-256 完整性校验。"))));

    auto *dirRow = new QHBoxLayout;
    dirRow->setSpacing(6);
    bundleDirEdit_ = makeTextInput(QStringLiteral("offlineBundleDirEdit"),
                                   quesail::trText(QStringLiteral("选择离线驱动包根目录")),
                                   page);
    browseBundleDirBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("选择目录")),
                                                  QStringLiteral("browseOfflineBundleDir"),
                                                  quesail::ui::QuickActionIcon::Folder,
                                                  page);
    dirRow->addWidget(new QLabel(quesail::trText(QStringLiteral("离线包目录")), page));
    dirRow->addWidget(bundleDirEdit_, 1);
    dirRow->addWidget(browseBundleDirBtn_);
    pickerPanel->addLayout(dirRow);

    auto *manifestRow = new QHBoxLayout;
    manifestRow->setSpacing(6);
    manifestFileEdit_ = makeTextInput(QStringLiteral("offlineBundleManifestEdit"),
                                      quesail::trText(QStringLiteral("选择 manifest.json 清单文件")),
                                      page);
    browseManifestBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("选择清单")),
                                                 QStringLiteral("browseOfflineManifest"),
                                                 quesail::ui::QuickActionIcon::Open,
                                                 page);
    manifestRow->addWidget(new QLabel(quesail::trText(QStringLiteral("清单文件")), page));
    manifestRow->addWidget(manifestFileEdit_, 1);
    manifestRow->addWidget(browseManifestBtn_);
    pickerPanel->addLayout(manifestRow);

    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);
    verifyBundleBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("开始校验")),
                                               QStringLiteral("verifyOfflineBundle"),
                                               quesail::ui::QuickActionIcon::Check,
                                               page);
    verifySummaryLabel_ = form::message(quesail::trText(QStringLiteral("尚未执行校验")), "databaseActionHint");
    verifySummaryLabel_->setObjectName(QStringLiteral("offlineBundleSummary"));
    actionRow->addWidget(verifyBundleBtn_);
    actionRow->addWidget(verifySummaryLabel_, 1);
    pickerPanel->addLayout(actionRow);

    auto *resultPanel = form::panel(layout, "databaseActionPanel", 1);
    resultPanel->addWidget(quesail::ui::connectionForm::iconHeading(
        QStringLiteral("file-code"), quesail::trText(QStringLiteral("校验明细（通过数 / 缺失 / SHA-256 异常）")), "databaseActionSection"));
    verifyResultView_ = new quesail::ui::MultiLineInput(page);
    verifyResultView_->setObjectName(QStringLiteral("offlineBundleVerifyResult"));
    verifyResultView_->setProperty("databaseActionInput", true);
    verifyResultView_->setReadOnly(true);
    verifyResultView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    resultPanel->addWidget(verifyResultView_, 1);

    connect(browseBundleDirBtn_, &QToolButton::clicked, this, &CustomJdbcDialog::browseBundleDirectory);
    connect(browseManifestBtn_, &QToolButton::clicked, this, &CustomJdbcDialog::browseManifestFile);
    connect(verifyBundleBtn_, &QToolButton::clicked, this, &CustomJdbcDialog::startBundleVerification);

    return page;
}

QWidget *CustomJdbcDialog::buildMirrorsTab() {
    namespace form = quesail::ui::databaseActionForm;
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(10);

    auto *cfgPanel = form::panel(layout);
    cfgPanel->addWidget(quesail::ui::connectionForm::iconHeading(
        QStringLiteral("sliders-horizontal"), quesail::trText(QStringLiteral("企业内网与区域下载镜像配置")), "databaseActionSection"));
    cfgPanel->addWidget(form::message(quesail::trText(
        QStringLiteral("镜像地址必须使用 HTTPS 协议（仅 localhost / 127.0.0.1 / [::1] 环回测试地址允许 HTTP），且不能包含账号凭据或查询参数。"))));

    allowCustomMirrorsCheck_ = new quesail::ui::CheckBox(
        quesail::trText(QStringLiteral("启用企业自定义下载镜像改写")), page);
    allowCustomMirrorsCheck_->setObjectName(QStringLiteral("allowCustomDriverMirrors"));
    cfgPanel->addWidget(allowCustomMirrorsCheck_);

    auto *mirrorForm = new QFormLayout;
    mirrorForm->setSpacing(8);
    releaseMirrorEdit_ = makeTextInput(QStringLiteral("releaseMirrorBaseUrlEdit"),
                                       QStringLiteral("https://mirror.example.com/quesail/releases/"),
                                       page);
    mavenMirrorEdit_ = makeTextInput(QStringLiteral("mavenMirrorBaseUrlEdit"),
                                     QStringLiteral("https://maven.aliyun.com/repository/central/"),
                                     page);
    verifyTlsCheck_ = new quesail::ui::CheckBox(
        quesail::trText(QStringLiteral("严格校验证书链（TLS Verify）")), page);
    verifyTlsCheck_->setObjectName(QStringLiteral("mirrorVerifyTls"));
    verifyTlsCheck_->setChecked(true);

    mirrorForm->addRow(quesail::trText(QStringLiteral("GitHub Release 镜像根 URL")), releaseMirrorEdit_);
    mirrorForm->addRow(quesail::trText(QStringLiteral("Maven 镜像根 URL")), mavenMirrorEdit_);
    mirrorForm->addRow(quesail::trText(QStringLiteral("TLS 安全校验")), verifyTlsCheck_);
    cfgPanel->addLayout(mirrorForm);

    auto *btnRow = new QHBoxLayout;
    btnRow->setSpacing(8);
    validateMirrorBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("校验镜像地址")),
                                                 QStringLiteral("validateMirrorConfig"),
                                                 quesail::ui::QuickActionIcon::Check,
                                                 page);
    saveMirrorBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("保存镜像配置")),
                                             QStringLiteral("saveMirrorConfig"),
                                             quesail::ui::QuickActionIcon::Save,
                                             page);
    mirrorStatusLabel_ = form::message({}, "databaseActionHint");
    mirrorStatusLabel_->setObjectName(QStringLiteral("mirrorValidationStatus"));
    btnRow->addWidget(validateMirrorBtn_);
    btnRow->addWidget(saveMirrorBtn_);
    btnRow->addWidget(mirrorStatusLabel_, 1);
    cfgPanel->addLayout(btnRow);

    auto *previewPanel = form::panel(layout, "databaseActionPanel", 1);
    previewPanel->addWidget(quesail::ui::connectionForm::iconHeading(
        QStringLiteral("file-code"), quesail::trText(QStringLiteral("镜像地址改写预览")), "databaseActionSection"));
    mirrorPreviewView_ = new quesail::ui::MultiLineInput(page);
    mirrorPreviewView_->setObjectName(QStringLiteral("mirrorRewritePreview"));
    mirrorPreviewView_->setProperty("databaseActionInput", true);
    mirrorPreviewView_->setReadOnly(true);
    mirrorPreviewView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    previewPanel->addWidget(mirrorPreviewView_, 1);

    connect(allowCustomMirrorsCheck_, &QCheckBox::toggled, this, [this] { updateMirrorPreview(); });
    connect(verifyTlsCheck_, &QCheckBox::toggled, this, [this] { updateMirrorPreview(); });
    connect(releaseMirrorEdit_, &QLineEdit::textEdited, this, [this] { updateMirrorPreview(); });
    connect(mavenMirrorEdit_, &QLineEdit::textEdited, this, [this] { updateMirrorPreview(); });
    connect(validateMirrorBtn_, &QToolButton::clicked, this, [this] {
        updateMirrorPreview();
        QString err;
        const bool ok = quesail::validateDriverMirrorConfig(mirrorConfig_, &err);
        mirrorStatusLabel_->setText(
            ok ? quesail::trText(QStringLiteral("镜像地址符合 HTTPS / 环回安全规范")) : err);
    });
    connect(saveMirrorBtn_, &QToolButton::clicked, this, [this] { saveAllSettings(false); });

    return page;
}

void CustomJdbcDialog::loadRegistryFromDisk() {
    QVector<quesail::CustomJdbcDriverSpec> loadedSpecs;
    quesail::DriverMirrorConfig loadedMirror;
    QString err;
    if (!registryFilePath_.isEmpty() &&
        !quesail::loadCustomJdbcRegistry(registryFilePath_, loadedSpecs, loadedMirror, &err)) {
        footerStatusLabel_->setText(err);
    }
    specs_ = std::move(loadedSpecs);
    mirrorConfig_ = loadedMirror;

    {
        const QSignalBlocker b1(allowCustomMirrorsCheck_);
        const QSignalBlocker b2(releaseMirrorEdit_);
        const QSignalBlocker b3(mavenMirrorEdit_);
        const QSignalBlocker b4(verifyTlsCheck_);
        allowCustomMirrorsCheck_->setChecked(mirrorConfig_.allowCustomMirrors);
        releaseMirrorEdit_->setText(mirrorConfig_.releaseMirrorBaseUrl);
        mavenMirrorEdit_->setText(mirrorConfig_.mavenMirrorBaseUrl);
        verifyTlsCheck_->setChecked(mirrorConfig_.verifyTls);
    }
    updateMirrorPreview();
    refreshDriverList(specs_.isEmpty() ? -1 : 0);
}

void CustomJdbcDialog::refreshDriverList(int selectRow) {
    const QSignalBlocker blocker(driverList_);
    driverList_->clear();
    for (const quesail::CustomJdbcDriverSpec &spec : specs_) {
        const QString title = spec.name.trimmed().isEmpty()
            ? spec.id.trimmed()
            : quesail::trText(QStringLiteral("%1 (%2)")).arg(spec.name.trimmed(), spec.id.trimmed());
        driverList_->addItem(title);
    }

    if (specs_.isEmpty()) {
        currentDriverRow_ = -1;
        populateEditorFromSpec(-1);
        return;
    }

    const int target = (selectRow >= 0 && selectRow < specs_.size()) ? selectRow : 0;
    driverList_->setCurrentRow(target);
    populateEditorFromSpec(target);
}

void CustomJdbcDialog::populateEditorFromSpec(int row) {
    updatingForm_ = true;
    currentDriverRow_ = (row >= 0 && row < specs_.size()) ? row : -1;
    const bool hasSelection = currentDriverRow_ >= 0;

    for (auto *w : {static_cast<QWidget *>(idEdit_),
                    static_cast<QWidget *>(nameEdit_),
                    static_cast<QWidget *>(driverClassEdit_),
                    static_cast<QWidget *>(urlTemplateEdit_),
                    static_cast<QWidget *>(defaultPortSpin_),
                    static_cast<QWidget *>(versionTagEdit_),
                    static_cast<QWidget *>(isolatedProcessCheck_),
                    static_cast<QWidget *>(licenseNoteEdit_),
                    static_cast<QWidget *>(sampleSqlEdit_),
                    static_cast<QWidget *>(jarList_),
                    static_cast<QWidget *>(addJarBtn_),
                    static_cast<QWidget *>(removeJarBtn_),
                    static_cast<QWidget *>(removeDriverBtn_),
                    static_cast<QWidget *>(previewUrlBtn_)}) {
        if (w)
            w->setEnabled(hasSelection);
    }

    if (!hasSelection) {
        idEdit_->clear();
        nameEdit_->clear();
        driverClassEdit_->clear();
        urlTemplateEdit_->clear();
        defaultPortSpin_->setValue(0);
        versionTagEdit_->clear();
        isolatedProcessCheck_->setChecked(true);
        licenseNoteEdit_->clear();
        sampleSqlEdit_->setText(QStringLiteral("SELECT 1"));
        jarList_->clear();
        urlPreviewOutput_->clear();
        updatingForm_ = false;
        return;
    }

    const quesail::CustomJdbcDriverSpec &spec = specs_.at(currentDriverRow_);
    idEdit_->setText(spec.id);
    nameEdit_->setText(spec.name);
    driverClassEdit_->setText(spec.driverClass);
    urlTemplateEdit_->setText(spec.urlTemplate);
    defaultPortSpin_->setValue(spec.defaultPort);
    versionTagEdit_->setText(spec.versionTag);
    isolatedProcessCheck_->setChecked(spec.isolatedProcess);
    licenseNoteEdit_->setText(spec.licenseNote);
    sampleSqlEdit_->setText(spec.sampleTestSql);
    if (spec.defaultPort > 0)
        previewPortSpin_->setValue(spec.defaultPort);
    refreshJarList(spec);
    updatingForm_ = false;
    updateUrlPreview();
}

void CustomJdbcDialog::commitEditorToCurrentSpec() {
    if (currentDriverRow_ < 0 || currentDriverRow_ >= specs_.size())
        return;
    quesail::CustomJdbcDriverSpec &spec = specs_[currentDriverRow_];
    spec.id = idEdit_->text().trimmed();
    spec.name = nameEdit_->text().trimmed();
    spec.driverClass = driverClassEdit_->text().trimmed();
    spec.urlTemplate = urlTemplateEdit_->text().trimmed();
    spec.defaultPort = defaultPortSpin_->value();
    spec.versionTag = versionTagEdit_->text().trimmed();
    spec.isolatedProcess = isolatedProcessCheck_->isChecked();
    spec.licenseNote = licenseNoteEdit_->text().trimmed();
    const QString sql = sampleSqlEdit_->text().trimmed();
    spec.sampleTestSql = sql.isEmpty() ? QStringLiteral("SELECT 1") : sql;

    if (auto *item = driverList_->item(currentDriverRow_)) {
        const QString title = spec.name.isEmpty()
            ? (spec.id.isEmpty() ? quesail::trText(QStringLiteral("未命名驱动")) : spec.id)
            : quesail::trText(QStringLiteral("%1 (%2)")).arg(spec.name, spec.id);
        item->setText(title);
    }
}

void CustomJdbcDialog::addDriverSpec() {
    commitEditorToCurrentSpec();

    quesail::CustomJdbcDriverSpec next;
    const int idx = specs_.size() + 1;
    next.id = QStringLiteral("custom-jdbc-%1").arg(idx);
    next.name = quesail::trText(QStringLiteral("自定义 JDBC 驱动 %1")).arg(idx);
    next.driverClass = QStringLiteral("com.example.jdbc.Driver");
    next.urlTemplate = QStringLiteral("jdbc:custom://{host}:{port}/{database}");
    next.defaultPort = 5432;
    next.versionTag = QStringLiteral("1.0.0");
    next.isolatedProcess = true;
    next.sampleTestSql = QStringLiteral("SELECT 1");

    specs_.append(next);
    refreshDriverList(specs_.size() - 1);
    idEdit_->setFocus();
}

void CustomJdbcDialog::removeCurrentDriverSpec() {
    if (currentDriverRow_ < 0 || currentDriverRow_ >= specs_.size())
        return;
    const int row = currentDriverRow_;
    specs_.removeAt(row);
    const int nextRow = specs_.isEmpty() ? -1 : qMin(row, specs_.size() - 1);
    refreshDriverList(nextRow);
}

void CustomJdbcDialog::refreshJarList(const quesail::CustomJdbcDriverSpec &spec) {
    jarList_->clear();
    for (const QString &jarPath : spec.jarPaths) {
        const QString sha = spec.jarSha256Map.value(jarPath);
        const QString label = sha.isEmpty()
            ? jarPath
            : quesail::trText(QStringLiteral("%1  [SHA-256: %2]")).arg(jarPath, sha.left(12));
        auto *item = new QListWidgetItem(label, jarList_);
        item->setData(Qt::UserRole, jarPath);
        item->setToolTip(jarPath);
    }
}

void CustomJdbcDialog::addJarFilesToCurrentSpec() {
    if (currentDriverRow_ < 0 || currentDriverRow_ >= specs_.size())
        return;
    const QStringList selected = QFileDialog::getOpenFileNames(
        this,
        quesail::trText(QStringLiteral("选择 JDBC 驱动及依赖 JAR 文件")),
        QString(),
        quesail::trText(QStringLiteral("Java 归档文件 (*.jar)")));
    if (selected.isEmpty())
        return;

    quesail::CustomJdbcDriverSpec &spec = specs_[currentDriverRow_];
    QStringList newlyAdded;
    for (const QString &rawPath : selected) {
        const QString clean = QDir::cleanPath(rawPath.trimmed());
        if (!clean.isEmpty() && !spec.jarPaths.contains(clean)) {
            spec.jarPaths.append(clean);
            newlyAdded.append(clean);
        }
    }
    refreshJarList(spec);
    if (newlyAdded.isEmpty())
        return;

    const QString targetDriverId = spec.id;
    QPointer<CustomJdbcDialog> self(this);
    quesail::ui::startGuardedRunnable(
        QThreadPool::globalInstance(),
        "custom-jdbc-jar-hash",
        [self, targetDriverId, newlyAdded]() {
            QMap<QString, QString> hashes;
            for (const QString &path : newlyAdded) {
                QString err;
                const QString hex = quesail::computeFileSha256Hex(path, quesail::cancellation(), &err);
                if (!hex.isEmpty())
                    hashes.insert(path, hex);
            }
            quesail::ui::postToGui(self, [self, targetDriverId, hashes]() {
                if (!self)
                    return;
                for (int i = 0; i < self->specs_.size(); ++i) {
                    if (self->specs_.at(i).id == targetDriverId) {
                        for (auto it = hashes.constBegin(); it != hashes.constEnd(); ++it)
                            self->specs_[i].jarSha256Map.insert(it.key(), it.value());
                        if (self->currentDriverRow_ == i)
                            self->refreshJarList(self->specs_.at(i));
                        break;
                    }
                }
            });
        });
}

void CustomJdbcDialog::removeSelectedJarFromCurrentSpec() {
    if (currentDriverRow_ < 0 || currentDriverRow_ >= specs_.size())
        return;
    auto *item = jarList_->currentItem();
    if (!item)
        return;
    const QString jarPath = item->data(Qt::UserRole).toString();
    quesail::CustomJdbcDriverSpec &spec = specs_[currentDriverRow_];
    spec.jarPaths.removeAll(jarPath);
    spec.jarSha256Map.remove(jarPath);
    refreshJarList(spec);
}

void CustomJdbcDialog::updateUrlPreview() {
    const QString expanded = quesail::expandCustomJdbcUrl(
        urlTemplateEdit_->text(),
        previewHostEdit_->text(),
        previewPortSpin_->value(),
        previewDbEdit_->text(),
        previewSchemaEdit_->text());
    urlPreviewOutput_->setText(expanded);
}

void CustomJdbcDialog::browseBundleDirectory() {
    const QString dir = QFileDialog::getExistingDirectory(
        this,
        quesail::trText(QStringLiteral("选择离线驱动包目录")),
        bundleDirEdit_->text().trimmed());
    if (dir.isEmpty())
        return;
    bundleDirEdit_->setText(dir);
    if (manifestFileEdit_->text().trimmed().isEmpty()) {
        const QString candidate = QDir(dir).filePath(QStringLiteral("manifest.json"));
        if (QFileInfo::exists(candidate))
            manifestFileEdit_->setText(candidate);
    }
}

void CustomJdbcDialog::browseManifestFile() {
    const QString file = QFileDialog::getOpenFileName(
        this,
        quesail::trText(QStringLiteral("选择离线驱动包清单")),
        bundleDirEdit_->text().trimmed(),
        quesail::trText(QStringLiteral("JSON 清单 (*.json)")));
    if (!file.isEmpty())
        manifestFileEdit_->setText(file);
}

void CustomJdbcDialog::setVerifyBusy(bool busy, const QString &statusText) {
    verifyBusy_ = busy;
    verifyBundleBtn_->setEnabled(!busy);
    browseBundleDirBtn_->setEnabled(!busy);
    browseManifestBtn_->setEnabled(!busy);
    if (!statusText.isEmpty())
        verifySummaryLabel_->setText(statusText);
}

void CustomJdbcDialog::startBundleVerification() {
    if (verifyBusy_)
        return;
    const QString bundleDir = bundleDirEdit_->text().trimmed();
    const QString manifestPath = manifestFileEdit_->text().trimmed();
    if (bundleDir.isEmpty() || manifestPath.isEmpty()) {
        quesail::ui::MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("参数不完整")),
            quesail::trText(QStringLiteral("请先选择离线驱动包目录和 manifest.json 清单文件。")));
        return;
    }

    if (verifyCancel_)
        verifyCancel_->store(true, std::memory_order_relaxed);
    verifyCancel_ = quesail::cancellation();
    const quesail::Cancellation cancel = verifyCancel_;

    setVerifyBusy(true, quesail::trText(QStringLiteral("正在后台执行 SHA-256 校验")));
    verifyResultView_->clear();

    QPointer<CustomJdbcDialog> self(this);
    quesail::ui::startGuardedRunnable(
        QThreadPool::globalInstance(),
        "custom-jdbc-bundle-verify",
        [self, bundleDir, manifestPath, cancel]() {
            QString parseError;
            quesail::OfflineDriverBundleManifest manifest;
            quesail::OfflineBundleVerification verification;

            const QFileInfo mfInfo(manifestPath);
            if (!mfInfo.exists() || !mfInfo.isFile() || mfInfo.size() > kMaxManifestReadBytes) {
                verification.valid = false;
                verification.error = quesail::trText(QStringLiteral("清单文件不存在、不可读或超过 4 MiB 上限。"));
            } else {
                QFile mfFile(manifestPath);
                if (!mfFile.open(QIODevice::ReadOnly)) {
                    verification.valid = false;
                    verification.error = quesail::trText(QStringLiteral("无法读取清单文件：%1")).arg(mfFile.errorString());
                } else {
                    manifest = quesail::parseOfflineDriverBundleManifest(mfFile.readAll(), &parseError);
                    if (!parseError.isEmpty()) {
                        verification.valid = false;
                        verification.error = parseError;
                    } else {
                        verification = quesail::verifyOfflineDriverBundle(bundleDir, manifest, cancel);
                    }
                }
            }

            quesail::ui::postToGui(self, [self, manifest, verification]() {
                if (!self)
                    return;
                const QString summary = verification.valid
                    ? quesail::trText(QStringLiteral("校验通过：共 %1 个文件"))
                          .arg(verification.verifiedFiles)
                    : quesail::trText(QStringLiteral("校验失败：通过 %1，缺失 %2，异常 %3"))
                          .arg(verification.verifiedFiles)
                          .arg(verification.missingFiles.size())
                          .arg(verification.checksumMismatches.size());
                self->setVerifyBusy(false, summary);
                self->verifyResultView_->setPlainText(formatVerificationReport(manifest, verification));
            });
        });
}

void CustomJdbcDialog::updateMirrorPreview() {
    mirrorConfig_.allowCustomMirrors = allowCustomMirrorsCheck_->isChecked();
    mirrorConfig_.releaseMirrorBaseUrl = releaseMirrorEdit_->text().trimmed();
    mirrorConfig_.mavenMirrorBaseUrl = mavenMirrorEdit_->text().trimmed();
    mirrorConfig_.verifyTls = verifyTlsCheck_->isChecked();

    QString err;
    const bool valid = quesail::validateDriverMirrorConfig(mirrorConfig_, &err);
    mirrorStatusLabel_->setText(
        valid ? quesail::trText(QStringLiteral("镜像配置校验通过")) : err);

    const QString sampleRelease = QStringLiteral(
        "https://github.com/duhbbx/Quesail/releases/download/v0.61.0/Quesail-0.61.0-JRE-macos-arm64.tar.gz");
    const QString sampleMaven = QStringLiteral(
        "https://repo.maven.apache.org/maven2/com/oracle/database/jdbc/ojdbc11/23.26.4.0.0/ojdbc11-23.26.4.0.0.jar");

    QStringList lines;
    lines << quesail::trText(QStringLiteral("1. GitHub Release 示例:"));
    lines << quesail::trText(QStringLiteral("   原始: %1")).arg(sampleRelease);
    lines << quesail::trText(QStringLiteral("   解析: %1"))
                 .arg(quesail::resolveMirroredAssetUrl(sampleRelease, mirrorConfig_));
    lines << QString();
    lines << quesail::trText(QStringLiteral("2. Maven Central 示例:"));
    lines << quesail::trText(QStringLiteral("   原始: %1")).arg(sampleMaven);
    lines << quesail::trText(QStringLiteral("   解析: %1"))
                 .arg(quesail::resolveMirroredAssetUrl(sampleMaven, mirrorConfig_));
    mirrorPreviewView_->setPlainText(lines.join(QLatin1Char('\n')));
}

bool CustomJdbcDialog::saveAllSettings(bool closeAfterSave) {
    commitEditorToCurrentSpec();
    mirrorConfig_.allowCustomMirrors = allowCustomMirrorsCheck_->isChecked();
    mirrorConfig_.releaseMirrorBaseUrl = releaseMirrorEdit_->text().trimmed();
    mirrorConfig_.mavenMirrorBaseUrl = mavenMirrorEdit_->text().trimmed();
    mirrorConfig_.verifyTls = verifyTlsCheck_->isChecked();

    QString err;
    if (!quesail::saveCustomJdbcRegistry(registryFilePath_, specs_, mirrorConfig_, &err)) {
        footerStatusLabel_->setText(err);
        quesail::ui::MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("保存自定义 JDBC 配置失败")),
            err);
        return false;
    }

    footerStatusLabel_->setText(quesail::trText(QStringLiteral("已保存 %1 个自定义驱动及镜像配置"))
                                    .arg(specs_.size()));
    mirrorStatusLabel_->setText(quesail::trText(QStringLiteral("镜像配置已校验并保存")));
    if (closeAfterSave)
        accept();
    return true;
}
