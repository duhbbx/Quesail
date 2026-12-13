#include "license_dialog.hpp"
#include "message_dialog.hpp"
#include "quesail/pro_runtime.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHostInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMimeData>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace {

enum class BadgeTone { Active, Error, Warning, Neutral };

void applyBadgeStyle(QLabel *label, const QString &text, BadgeTone tone) {
    if (!label)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    switch (tone) {
    case BadgeTone::Active:
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        break;
    case BadgeTone::Error:
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        break;
    case BadgeTone::Warning:
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        break;
    case BadgeTone::Neutral:
        break;
    }
    label->setText(text);
    label->setStyleSheet(QStringLiteral(
        "background:%1; color:%2; border:1px solid %2; border-radius:6px; padding:3px 9px; font-weight:600;")
                             .arg(bg, fg));
}

QString featureLabelText(const QString &key) {
    if (key == QStringLiteral("doc_export_unlimited"))
        return QStringLiteral("无限页 PDF/Word 导出（去水印）");
    if (key == QStringLiteral("migration_unlimited"))
        return QStringLiteral("无限规模跨库迁移");
    if (key == QStringLiteral("collab"))
        return QStringLiteral("团队协作与工作区同步");
    return key;
}

QString formatFeatureList(const QStringList &features) {
    if (features.isEmpty())
        return QStringLiteral("无");
    QStringList out;
    out.reserve(features.size());
    for (const QString &f : features)
        out.append(featureLabelText(f));
    return out.join(QStringLiteral(" · "));
}

bool writeUtf8FileAtomic(const QString &path, const QByteArray &data, QString *errorOut) {
    const QFileInfo info(path);
    if (info.dir().exists() || QDir().mkpath(info.absolutePath())) {
        QSaveFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut)
                *errorOut = QStringLiteral("无法写入文件：%1（%2）").arg(path, f.errorString());
            return false;
        }
        if (f.write(data) != data.size() || !f.commit()) {
            if (errorOut)
                *errorOut = QStringLiteral("保存文件失败：%1（%2）").arg(path, f.errorString());
            return false;
        }
        return true;
    }
    if (errorOut)
        *errorOut = QStringLiteral("无法创建目标目录：%1").arg(info.absolutePath());
    return false;
}

QString defaultExportDirectory() {
    const QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (!docs.isEmpty())
        return docs;
    return QDir::homePath();
}

} // namespace

LicenseDialog::LicenseDialog(QWidget *parent, const QString &storageDirOverride)
    : quesail::ui::Dialog(parent),
      storageDir_(storageDirOverride.trimmed().isEmpty()
                      ? quesail::ProRuntime::defaultLicenseStorageDir()
                      : storageDirOverride.trimmed()) {
    setObjectName(QStringLiteral("quesailLicenseDialog"));
    setWindowTitle(QStringLiteral("商业版许可证与激活文件向导"));
    setAcceptDrops(true);
    setMinimumWidth(680);
    resize(730, 620);

    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 14);
    root->setSpacing(12);

    // 1. Current License Summary Card
    auto *summaryCard = new QFrame(this);
    quesail::ui::styleCardPanel(summaryCard);
    auto *sumLayout = new QVBoxLayout(summaryCard);
    sumLayout->setContentsMargins(14, 12, 14, 12);
    sumLayout->setSpacing(8);

    auto *topRow = new QHBoxLayout;
    auto *titleLbl = new QLabel(QStringLiteral("当前授权状态"), summaryCard);
    titleLbl->setStyleSheet(QStringLiteral("font-weight:700; font-size:14px;"));
    editionBadge_ = new QLabel(summaryCard);
    editionBadge_->setObjectName(QStringLiteral("licenseEditionBadge"));

    exportBackupBtn_ = new quesail::ui::Button(QStringLiteral("导出授权备份"),
                                               QStringLiteral("licenseExportBackupBtn"),
                                               quesail::ui::QuickActionIcon::Export,
                                               summaryCard);
    deactivateBtn_ = new quesail::ui::Button(QStringLiteral("注销并生成解绑回执"),
                                             QStringLiteral("licenseDeactivateBtn"),
                                             quesail::ui::QuickActionIcon::Remove,
                                             summaryCard);

    topRow->addWidget(titleLbl);
    topRow->addSpacing(8);
    topRow->addWidget(editionBadge_);
    topRow->addStretch();
    topRow->addWidget(exportBackupBtn_);
    topRow->addWidget(deactivateBtn_);

    detailsLabel_ = new QLabel(summaryCard);
    detailsLabel_->setObjectName(QStringLiteral("licenseDetailsLabel"));
    detailsLabel_->setWordWrap(true);
    detailsLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);

    sumLayout->addLayout(topRow);
    sumLayout->addWidget(detailsLabel_);
    root->addWidget(summaryCard);

    // 2. Step 1: Activation Request File (.qreq) Card
    auto *reqCard = new QFrame(this);
    quesail::ui::styleCardPanel(reqCard);
    auto *reqLayout = new QVBoxLayout(reqCard);
    reqLayout->setContentsMargins(14, 10, 14, 10);
    reqLayout->setSpacing(6);

    auto *reqTitle = new QLabel(
        QStringLiteral("步骤 1 · 导出本机激活请求文件（.qreq）并发送给授权管理员签发"),
        reqCard);
    reqTitle->setStyleSheet(QStringLiteral("font-weight:700; font-size:13px;"));
    auto *reqHint = new QLabel(
        QStringLiteral("请求文件包含当前设备的硬件指纹与平台信息（不包含任何数据库或密码数据）。签发后你将收到一个 .qlic 激活文件。"),
        reqCard);
    reqHint->setWordWrap(true);
    reqHint->setStyleSheet(QStringLiteral("color:%1;").arg(p.textSecondary));

    auto *reqRow = new QHBoxLayout;
    reqRow->setSpacing(6);
    requestCodeInput_ = new quesail::ui::TextInput(reqCard);
    requestCodeInput_->setObjectName(QStringLiteral("licenseRequestCodeInput"));
    requestCodeInput_->setReadOnly(true);
    exportRequestBtn_ = new quesail::ui::Button(QStringLiteral("导出请求文件"),
                                                QStringLiteral("licenseExportRequestBtn"),
                                                quesail::ui::QuickActionIcon::Export,
                                                reqCard);
    copyRequestBtn_ = new quesail::ui::Button(QStringLiteral("复制请求码"),
                                              QStringLiteral("licenseCopyRequestBtn"),
                                              quesail::ui::QuickActionIcon::Copy,
                                              reqCard);
    revealRequestBtn_ = new quesail::ui::Button(QStringLiteral("打开所在目录"),
                                                QStringLiteral("licenseRevealRequestBtn"),
                                                quesail::ui::QuickActionIcon::Folder,
                                                reqCard);
    revealRequestBtn_->setVisible(false);

    reqRow->addWidget(requestCodeInput_, 1);
    reqRow->addWidget(exportRequestBtn_);
    reqRow->addWidget(copyRequestBtn_);
    reqRow->addWidget(revealRequestBtn_);

    exportedReqHint_ = new QLabel(reqCard);
    exportedReqHint_->setObjectName(QStringLiteral("licenseExportedReqHint"));
    exportedReqHint_->setWordWrap(true);
    exportedReqHint_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    exportedReqHint_->setStyleSheet(QStringLiteral("color:%1; font-size:12px;").arg(p.textSecondary));
    exportedReqHint_->setVisible(false);

    reqLayout->addWidget(reqTitle);
    reqLayout->addWidget(reqHint);
    reqLayout->addLayout(reqRow);
    reqLayout->addWidget(exportedReqHint_);
    root->addWidget(reqCard);

    // 3. Activation Tabs
    modeTabs_ = new QTabWidget(this);
    modeTabs_->setObjectName(QStringLiteral("licenseModeTabs"));

    auto *offlineTab = new QWidget(modeTabs_);
    auto *offlineLayout = new QVBoxLayout(offlineTab);
    offlineLayout->setContentsMargins(12, 12, 12, 10);
    offlineLayout->setSpacing(8);

    auto *step2Title = new QLabel(
        QStringLiteral("步骤 2 · 导入或拖放 .qlic 激活文件，预检核对无误后点击「立即激活」"),
        offlineTab);
    step2Title->setStyleSheet(QStringLiteral("font-weight:700; font-size:13px;"));
    offlineLayout->addWidget(step2Title);

    dropZone_ = new QFrame(offlineTab);
    dropZone_->setObjectName(QStringLiteral("licenseDropZone"));
    dropZone_->setStyleSheet(QStringLiteral(
        "QFrame#licenseDropZone { background:%1; border:1px dashed %2; border-radius:8px; }")
                                 .arg(p.bgSubtle, p.borderFocus));
    auto *dropLayout = new QHBoxLayout(dropZone_);
    dropLayout->setContentsMargins(12, 8, 12, 8);
    dropLayout->setSpacing(8);

    dropZoneLabel_ = new QLabel(
        QStringLiteral("将收到的 .qlic 激活文件拖放到此处，或点击右侧按钮选择文件"),
        dropZone_);
    dropZoneLabel_->setObjectName(QStringLiteral("licenseDropZoneLabel"));
    dropZoneLabel_->setWordWrap(true);

    importFileBtn_ = new quesail::ui::Button(QStringLiteral("选择激活文件"),
                                             QStringLiteral("licenseImportFileBtn"),
                                             quesail::ui::QuickActionIcon::Open,
                                             dropZone_);
    clearSelectionBtn_ = new quesail::ui::Button(QStringLiteral("清除已选"),
                                                 QStringLiteral("licenseClearSelectionBtn"),
                                                 quesail::ui::QuickActionIcon::Close,
                                                 dropZone_);
    clearSelectionBtn_->setVisible(false);

    dropLayout->addWidget(dropZoneLabel_, 1);
    dropLayout->addWidget(importFileBtn_);
    dropLayout->addWidget(clearSelectionBtn_);
    offlineLayout->addWidget(dropZone_);

    // Live inspection preview card
    previewCard_ = new QFrame(offlineTab);
    previewCard_->setObjectName(QStringLiteral("licensePreviewCard"));
    quesail::ui::styleCardPanel(previewCard_);
    auto *prevLayout = new QVBoxLayout(previewCard_);
    prevLayout->setContentsMargins(12, 8, 12, 8);
    prevLayout->setSpacing(4);
    auto *prevHeader = new QHBoxLayout;
    auto *prevTitle = new QLabel(QStringLiteral("激活文件预检详情"), previewCard_);
    prevTitle->setStyleSheet(QStringLiteral("font-weight:600; font-size:12px;"));
    previewBadge_ = new QLabel(previewCard_);
    previewBadge_->setObjectName(QStringLiteral("licensePreviewBadge"));
    prevHeader->addWidget(prevTitle);
    prevHeader->addSpacing(8);
    prevHeader->addWidget(previewBadge_);
    prevHeader->addStretch();
    previewDetailsLabel_ = new QLabel(previewCard_);
    previewDetailsLabel_->setObjectName(QStringLiteral("licensePreviewDetails"));
    previewDetailsLabel_->setWordWrap(true);
    previewDetailsLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    prevLayout->addLayout(prevHeader);
    prevLayout->addWidget(previewDetailsLabel_);
    previewCard_->setVisible(false);
    offlineLayout->addWidget(previewCard_);

    auto *pasteLabel = new QLabel(
        QStringLiteral("或者直接粘贴签发后的离线凭据文本（支持 QSL1.<payload>.<signature>、带 # 注释的文件内容或 JSON 授权正文）："),
        offlineTab);
    pasteLabel->setWordWrap(true);
    pasteLabel->setStyleSheet(QStringLiteral("color:%1; font-size:12px;").arg(p.textSecondary));
    offlineLayout->addWidget(pasteLabel);

    offlineTokenEdit_ = new QPlainTextEdit(offlineTab);
    offlineTokenEdit_->setObjectName(QStringLiteral("licenseTokenEdit"));
    offlineTokenEdit_->setPlaceholderText(QStringLiteral("QSL1.<payload>.<ed25519_signature>"));
    offlineTokenEdit_->setMinimumHeight(74);
    offlineTokenEdit_->setMaximumHeight(110);

    auto *offlineBtnRow = new QHBoxLayout;
    activateOfflineBtn_ = new quesail::ui::PushButton(QStringLiteral("立即激活"), offlineTab);
    activateOfflineBtn_->setObjectName(QStringLiteral("licenseActivateOfflineBtn"));
    activateOfflineBtn_->setProperty("primary", true);

    offlineBtnRow->addStretch();
    offlineBtnRow->addWidget(activateOfflineBtn_);

    offlineLayout->addWidget(offlineTokenEdit_, 1);
    offlineLayout->addLayout(offlineBtnRow);
    modeTabs_->addTab(offlineTab, QStringLiteral("离线激活文件 (.qlic) 与凭据"));

    auto *onlineTab = new QWidget(modeTabs_);
    auto *onlineLayout = new QVBoxLayout(onlineTab);
    onlineLayout->setContentsMargins(12, 12, 12, 10);
    onlineLayout->setSpacing(8);
    onlineLayout->addWidget(new QLabel(QStringLiteral("授权服务器激活接口："), onlineTab));
    onlineServerInput_ = new quesail::ui::TextInput(onlineTab);
    onlineServerInput_->setObjectName(QStringLiteral("licenseOnlineServerInput"));
    onlineServerInput_->setPlaceholderText(QStringLiteral("https://license.quesail.com/api/v1/activate"));
    onlineLayout->addWidget(onlineServerInput_);
    onlineLayout->addWidget(new QLabel(QStringLiteral("订单激活码（License Key）："), onlineTab));
    onlineKeyInput_ = new quesail::ui::TextInput(onlineTab);
    onlineKeyInput_->setObjectName(QStringLiteral("licenseOnlineKeyInput"));
    onlineKeyInput_->setPlaceholderText(QStringLiteral("QKEY-XXXX-XXXX-XXXX"));
    onlineLayout->addWidget(onlineKeyInput_);

    auto *onlineBtnRow = new QHBoxLayout;
    activateOnlineBtn_ = new quesail::ui::PushButton(QStringLiteral("联网验证并激活"), onlineTab);
    activateOnlineBtn_->setObjectName(QStringLiteral("licenseActivateOnlineBtn"));
    activateOnlineBtn_->setProperty("primary", true);
    onlineBtnRow->addStretch();
    onlineBtnRow->addWidget(activateOnlineBtn_);
    onlineLayout->addStretch();
    onlineLayout->addLayout(onlineBtnRow);
    modeTabs_->addTab(onlineTab, QStringLiteral("在线密钥激活"));

    root->addWidget(modeTabs_, 1);

    auto *bottomRow = new QHBoxLayout;
    auto *closeBtn = new quesail::ui::Button(QStringLiteral("关闭"),
                                             QStringLiteral("licenseCloseBtn"),
                                             quesail::ui::QuickActionIcon::Close,
                                             this);
    bottomRow->addStretch();
    bottomRow->addWidget(closeBtn);
    root->addLayout(bottomRow);

    connect(exportRequestBtn_, &QToolButton::clicked, this, &LicenseDialog::exportRequestFile);
    connect(copyRequestBtn_, &QToolButton::clicked, this, &LicenseDialog::copyMachineRequestCode);
    connect(revealRequestBtn_, &QToolButton::clicked, this, &LicenseDialog::revealExportedRequestFile);
    connect(importFileBtn_, &QToolButton::clicked, this, &LicenseDialog::browseLicenseFile);
    connect(clearSelectionBtn_, &QToolButton::clicked, this, &LicenseDialog::clearSelectedLicenseFile);
    connect(offlineTokenEdit_, &QPlainTextEdit::textChanged, this, [this] {
        pendingLicenseFilePath_.clear();
        dropZoneLabel_->setText(QStringLiteral("将收到的 .qlic 激活文件拖放到此处，或点击右侧按钮选择文件"));
        clearSelectionBtn_->setVisible(false);
        updatePreviewForInput(offlineTokenEdit_->toPlainText().trimmed());
    });
    connect(activateOfflineBtn_, &QPushButton::clicked, this, &LicenseDialog::activateOfflineToken);
    connect(exportBackupBtn_, &QToolButton::clicked, this, &LicenseDialog::exportActiveLicenseBackup);
    connect(deactivateBtn_, &QToolButton::clicked, this, &LicenseDialog::deactivateCurrentLicense);
    connect(activateOnlineBtn_, &QPushButton::clicked, this, &LicenseDialog::requestOnlineActivation);
    connect(closeBtn, &QToolButton::clicked, this, &QDialog::accept);

    refreshStatus();
}

LicenseDialog::~LicenseDialog() {
    if (activeReply_)
        activeReply_->abort();
}

void LicenseDialog::dragEnterEvent(QDragEnterEvent *event) {
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        for (const QUrl &url : event->mimeData()->urls()) {
            if (url.isLocalFile()) {
                const QFileInfo fi(url.toLocalFile());
                if (fi.isFile()) {
                    event->acceptProposedAction();
                    return;
                }
            }
        }
    }
    quesail::ui::Dialog::dragEnterEvent(event);
}

void LicenseDialog::dropEvent(QDropEvent *event) {
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        for (const QUrl &url : event->mimeData()->urls()) {
            if (url.isLocalFile()) {
                const QString path = url.toLocalFile();
                if (QFileInfo(path).isFile()) {
                    loadLicenseFile(path);
                    event->acceptProposedAction();
                    return;
                }
            }
        }
    }
    quesail::ui::Dialog::dropEvent(event);
}

void LicenseDialog::refreshStatus() {
    auto &rt = quesail::ProRuntime::instance();
    QString reqErr;
    const QString reqCode = rt.machineRequestCode(&reqErr);
    requestCodeInput_->setText(reqCode.isEmpty() ? reqErr : reqCode);
    copyRequestBtn_->setEnabled(!reqCode.isEmpty());
    exportRequestBtn_->setEnabled(!reqCode.isEmpty());

    const auto st = rt.licenseStatus(storageDir_);
    if (!st.loaded) {
        currentLicenseId_.clear();
        applyBadgeStyle(editionBadge_, QStringLiteral("核心授权组件未加载"), BadgeTone::Warning);
        detailsLabel_->setText(st.errorMessage);
        exportBackupBtn_->setEnabled(false);
        deactivateBtn_->setEnabled(false);
        return;
    }

    if (st.active) {
        currentLicenseId_ = st.licenseId;
        applyBadgeStyle(editionBadge_,
                        QStringLiteral("商业版 (%1)").arg(st.plan.toUpper()),
                        BadgeTone::Active);
        const QString expiry = QDateTime::fromSecsSinceEpoch(st.expiresAt).toString(QStringLiteral("yyyy-MM-dd"));
        detailsLabel_->setText(
            QStringLiteral("授权对象：%1 · 凭据编号：%2 · 模式：%3 · 席位上限：%4\n"
                           "有效期至：%5（剩余 %6 天） · 已解锁权限：%7")
                .arg(st.customer.isEmpty() ? QStringLiteral("商业用户") : st.customer,
                     st.licenseId,
                     st.mode,
                     QString::number(st.maxSeats),
                     expiry,
                     QString::number(st.remainingDays),
                     formatFeatureList(st.features)));
        exportBackupBtn_->setEnabled(QFile::exists(QDir(storageDir_).filePath(QStringLiteral("license.qlic"))));
        deactivateBtn_->setEnabled(true);
    } else {
        currentLicenseId_.clear();
        applyBadgeStyle(editionBadge_, QStringLiteral("社区版（免费额度）"), BadgeTone::Neutral);
        QString summary = QStringLiteral(
            "免费版额度：PDF/Word 导出 100 页内无水印 · 迁移评估报告 50 页内无水印 · 单次迁移上限 100 张表 / 500 MB；"
            "团队协作与超限能力需激活商业版。");
        if (!st.errorMessage.trimmed().isEmpty())
            summary += QStringLiteral("\n当前状态提示：%1").arg(st.errorMessage.trimmed());
        detailsLabel_->setText(summary);
        exportBackupBtn_->setEnabled(false);
        deactivateBtn_->setEnabled(false);
    }
}

bool LicenseDialog::exportRequestFileToPath(const QString &filePath, QString *errorOut) {
    auto &rt = quesail::ProRuntime::instance();
    QString reqErr;
    const QString reqCode = rt.machineRequestCode(&reqErr);
    if (reqCode.isEmpty()) {
        if (errorOut)
            *errorOut = reqErr.isEmpty() ? QStringLiteral("无法生成本机激活请求码。") : reqErr;
        return false;
    }
    const auto st = rt.licenseStatus(storageDir_);

    QJsonObject obj;
    obj.insert(QStringLiteral("format"), QStringLiteral("quesail-activation-request"));
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("request_code"), reqCode);
    if (!st.machineFingerprint.isEmpty())
        obj.insert(QStringLiteral("machine_fingerprint"), st.machineFingerprint);
    obj.insert(QStringLiteral("hostname"), QHostInfo::localHostName());
    obj.insert(QStringLiteral("platform"),
               QStringLiteral("%1 (%2)").arg(QSysInfo::prettyProductName(), QSysInfo::currentCpuArchitecture()));
    obj.insert(QStringLiteral("app_version"), QCoreApplication::applicationVersion());
    obj.insert(QStringLiteral("created_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));

    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return writeUtf8FileAtomic(filePath, payload, errorOut);
}

void LicenseDialog::exportRequestFile() {
    const QString host = QHostInfo::localHostName().replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    const QString suggestedName = QStringLiteral("quesail-%1-%2.qreq")
                                      .arg(host.isEmpty() ? QStringLiteral("device") : host,
                                           QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd")));
    const QString defaultPath = QDir(defaultExportDirectory()).filePath(suggestedName);
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("保存激活请求文件"),
        defaultPath,
        QStringLiteral("Quesail 激活请求文件 (*.qreq);;All Files (*)"));
    if (path.isEmpty())
        return;

    QString err;
    if (!exportRequestFileToPath(path, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"), err);
        return;
    }
    lastExportedRequestPath_ = path;
    revealRequestBtn_->setVisible(true);
    exportedReqHint_->setText(
        QStringLiteral("已生成激活请求文件：%1（请将该文件发送给授权管理员或签发平台，收到 .qlic 激活文件后在下方导入）")
            .arg(path));
    exportedReqHint_->setVisible(true);
    quesail::ui::MessageDialog::information(
        this,
        QStringLiteral("激活请求文件已导出"),
        QStringLiteral("已保存到：\n%1\n\n请将该 .qreq 文件发送给授权管理员。收到管理员返回的 .qlic 激活文件后，在本窗口步骤 2 中导入即可完成激活。")
            .arg(path));
}

void LicenseDialog::revealExportedRequestFile() {
    if (lastExportedRequestPath_.isEmpty())
        return;
    const QFileInfo fi(lastExportedRequestPath_);
    QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
}

void LicenseDialog::copyMachineRequestCode() {
    const QString text = requestCodeInput_->text().trimmed();
    if (!text.isEmpty()) {
        QApplication::clipboard()->setText(text);
        quesail::ui::MessageDialog::information(
            this,
            QStringLiteral("已复制请求码"),
            QStringLiteral("已复制本机激活请求码，可粘贴至授权签发服务或与管理员沟通以获取 .qlic 激活文件。"));
    }
}

void LicenseDialog::browseLicenseFile() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("选择 Quesail 激活文件"),
        defaultExportDirectory(),
        QStringLiteral("Quesail 激活文件 (*.qlic *.txt *.json);;All Files (*)"));
    if (path.isEmpty())
        return;
    loadLicenseFile(path);
}

void LicenseDialog::clearSelectedLicenseFile() {
    pendingLicenseFilePath_.clear();
    dropZoneLabel_->setText(QStringLiteral("将收到的 .qlic 激活文件拖放到此处，或点击右侧按钮选择文件"));
    clearSelectionBtn_->setVisible(false);
    updatePreviewForInput(offlineTokenEdit_->toPlainText().trimmed());
}

bool LicenseDialog::loadLicenseFile(const QString &filePath) {
    const QString cleaned = filePath.trimmed();
    if (cleaned.isEmpty())
        return false;
    pendingLicenseFilePath_ = cleaned;
    const QFileInfo fi(cleaned);
    dropZoneLabel_->setText(QStringLiteral("已选择激活文件：%1\n路径：%2").arg(fi.fileName(), cleaned));
    clearSelectionBtn_->setVisible(true);
    {
        const QSignalBlocker blocker(offlineTokenEdit_);
        offlineTokenEdit_->clear();
    }
    if (modeTabs_)
        modeTabs_->setCurrentIndex(0);
    updatePreviewForInput(cleaned);
    return !previewCard_->isHidden();
}

void LicenseDialog::updatePreviewForInput(const QString &tokenOrPath) {
    const QString trimmed = tokenOrPath.trimmed();
    if (trimmed.isEmpty()) {
        previewCard_->setVisible(false);
        return;
    }

    QString err;
    const auto st = quesail::ProRuntime::instance().inspectLicense(trimmed, storageDir_, &err);
    previewCard_->setVisible(true);

    if (!st.loaded) {
        applyBadgeStyle(previewBadge_, QStringLiteral("无法预检（组件未加载）"), BadgeTone::Warning);
        previewDetailsLabel_->setText(st.errorMessage);
        return;
    }

    if (st.active) {
        applyBadgeStyle(previewBadge_, QStringLiteral("校验通过 · 匹配当前设备"), BadgeTone::Active);
    } else {
        applyBadgeStyle(previewBadge_, QStringLiteral("校验未通过"), BadgeTone::Error);
    }

    QStringList lines;
    if (!st.licenseId.isEmpty()) {
        const QString expiry = st.expiresAt > 0
                                   ? QDateTime::fromSecsSinceEpoch(st.expiresAt).toString(QStringLiteral("yyyy-MM-dd"))
                                   : QStringLiteral("-");
        lines << QStringLiteral("授权对象：%1 · 方案：%2 · 凭据编号：%3 · 席位：%4")
                     .arg(st.customer.isEmpty() ? QStringLiteral("商业用户") : st.customer,
                          st.plan.toUpper(),
                          st.licenseId,
                          QString::number(st.maxSeats));
        lines << QStringLiteral("授权模式：%1 · 有效期至：%2（剩余 %3 天） · 权限：%4")
                     .arg(st.mode,
                          expiry,
                          QString::number(st.remainingDays),
                          formatFeatureList(st.features));
    }
    if (!st.active) {
        const QString reason = err.isEmpty() ? st.errorMessage : err;
        lines << QStringLiteral("失败原因：%1").arg(reason);
    }
    previewDetailsLabel_->setText(lines.join(QLatin1Char('\n')));
}

void LicenseDialog::activateOfflineToken() {
    const QString input = !pendingLicenseFilePath_.isEmpty()
                              ? pendingLicenseFilePath_
                              : offlineTokenEdit_->toPlainText().trimmed();
    if (input.isEmpty()) {
        quesail::ui::MessageDialog::warning(
            this,
            QStringLiteral("激活失败"),
            QStringLiteral("请先选择或拖放 .qlic 激活文件，或粘贴激活凭据文本。"));
        return;
    }

    QString err;
    const auto st = quesail::ProRuntime::instance().activateLicense(input, storageDir_, &err);
    refreshStatus();
    if (!st.active) {
        updatePreviewForInput(input);
        quesail::ui::MessageDialog::warning(this, QStringLiteral("激活失败"),
                                            err.isEmpty() ? st.errorMessage : err);
        return;
    }

    pendingLicenseFilePath_.clear();
    dropZoneLabel_->setText(QStringLiteral("将收到的 .qlic 激活文件拖放到此处，或点击右侧按钮选择文件"));
    clearSelectionBtn_->setVisible(false);
    {
        const QSignalBlocker blocker(offlineTokenEdit_);
        offlineTokenEdit_->clear();
    }
    previewCard_->setVisible(false);
    emit licenseStatusChanged(true, st.plan);

    quesail::ui::MessageDialog::information(
        this,
        QStringLiteral("激活成功"),
        QStringLiteral("商业版授权已生效（方案：%1，授权对象：%2，剩余 %3 天）。")
            .arg(st.plan.toUpper(),
                 st.customer.isEmpty() ? QStringLiteral("商业用户") : st.customer,
                 QString::number(st.remainingDays)));
}

bool LicenseDialog::exportActiveLicenseBackupToPath(const QString &filePath, QString *errorOut) {
    const QString activePath = QDir(storageDir_).filePath(QStringLiteral("license.qlic"));
    QFile in(activePath);
    if (!in.open(QIODevice::ReadOnly)) {
        if (errorOut)
            *errorOut = QStringLiteral("当前未找到已激活的本地授权文件。");
        return false;
    }
    const QString token = QString::fromUtf8(in.readAll()).trimmed();
    in.close();
    if (token.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("本地授权凭据内容为空。");
        return false;
    }
    const auto st = quesail::ProRuntime::instance().licenseStatus(storageDir_);
    QString content;
    content += QStringLiteral("# Quesail Commercial License Backup\n");
    if (!st.licenseId.isEmpty()) {
        content += QStringLiteral("# License-ID: %1\n").arg(st.licenseId);
        content += QStringLiteral("# Customer: %1\n").arg(st.customer);
        content += QStringLiteral("# Plan: %1\n").arg(st.plan);
        content += QStringLiteral("# Exported-UTC: %1\n").arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    }
    content += token + QLatin1Char('\n');
    return writeUtf8FileAtomic(filePath, content.toUtf8(), errorOut);
}

void LicenseDialog::exportActiveLicenseBackup() {
    const QString baseName = currentLicenseId_.isEmpty()
                                 ? QStringLiteral("quesail-license-backup.qlic")
                                 : QStringLiteral("%1.qlic").arg(currentLicenseId_);
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("导出当前授权文件备份"),
        QDir(defaultExportDirectory()).filePath(baseName),
        QStringLiteral("Quesail License (*.qlic);;All Files (*)"));
    if (path.isEmpty())
        return;

    QString err;
    if (!exportActiveLicenseBackupToPath(path, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出备份失败"), err);
        return;
    }
    quesail::ui::MessageDialog::information(
        this,
        QStringLiteral("导出成功"),
        QStringLiteral("当前商业版授权备份已保存至：\n%1").arg(path));
}

bool LicenseDialog::saveDeactivationReceiptToPath(const QString &filePath,
                                                  const QString &receiptCode,
                                                  const QString &licenseId,
                                                  QString *errorOut) {
    if (receiptCode.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("解绑回执内容为空。");
        return false;
    }
    const auto st = quesail::ProRuntime::instance().licenseStatus(storageDir_);
    QJsonObject obj;
    obj.insert(QStringLiteral("format"), QStringLiteral("quesail-deactivation-receipt"));
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("receipt_code"), receiptCode.trimmed());
    if (!licenseId.trimmed().isEmpty())
        obj.insert(QStringLiteral("license_id"), licenseId.trimmed());
    if (!st.machineFingerprint.isEmpty())
        obj.insert(QStringLiteral("machine_fingerprint"), st.machineFingerprint);
    obj.insert(QStringLiteral("hostname"), QHostInfo::localHostName());
    obj.insert(QStringLiteral("deactivated_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    return writeUtf8FileAtomic(filePath, QJsonDocument(obj).toJson(QJsonDocument::Indented), errorOut);
}

void LicenseDialog::requestOnlineActivation() {
    const QString urlStr = onlineServerInput_->text().trimmed();
    const QString key = onlineKeyInput_->text().trimmed();
    if (urlStr.isEmpty() || key.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("信息不完整"),
                                            QStringLiteral("请填写授权服务器激活地址与订单激活码。"));
        return;
    }
    const QUrl url(urlStr);
    if (!url.isValid() || url.scheme().isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("地址无效"),
                                            QStringLiteral("请输入合法的 HTTPS/HTTP 授权服务器地址。"));
        return;
    }
    if (!netManager_)
        netManager_ = new QNetworkAccessManager(this);
    if (activeReply_) {
        activeReply_->abort();
        activeReply_.clear();
    }

    const QString reqCode = requestCodeInput_->text().trimmed();
    QJsonObject body;
    body.insert(QStringLiteral("licenseKey"), key);
    body.insert(QStringLiteral("requestCode"), reqCode);

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(15000);
    activateOnlineBtn_->setEnabled(false);

    activeReply_ = netManager_->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(activeReply_, &QNetworkReply::finished, this, [this] {
        QNetworkReply *reply = activeReply_;
        activeReply_.clear();
        activateOnlineBtn_->setEnabled(true);
        if (!reply)
            return;
        reply->deleteLater();

        if (reply->error() != QNetworkReply::NoError) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("联网激活失败"),
                QStringLiteral("请求授权服务失败：%1（若设备无外网，请导出 .qreq 文件改用离线 .qlic 激活）。").arg(reply->errorString()));
            return;
        }
        const QByteArray resp = reply->readAll();
        QString token;
        const QJsonDocument doc = QJsonDocument::fromJson(resp);
        if (doc.isObject()) {
            const auto o = doc.object();
            token = o.value(QStringLiteral("token")).toString();
            if (token.isEmpty())
                token = o.value(QStringLiteral("license")).toString();
        } else {
            token = QString::fromUtf8(resp).trimmed();
        }
        QString err;
        const auto st = quesail::ProRuntime::instance().activateLicense(token, storageDir_, &err);
        refreshStatus();
        if (!st.active) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("在线凭据校验失败"),
                                                err.isEmpty() ? st.errorMessage : err);
            return;
        }
        emit licenseStatusChanged(true, st.plan);
        quesail::ui::MessageDialog::information(this, QStringLiteral("在线激活成功"),
                                                QStringLiteral("已从授权服务获取并激活商业版凭据。"));
    });
}

void LicenseDialog::deactivateCurrentLicense() {
    if (quesail::ui::MessageDialog::question(
            this,
            QStringLiteral("确认注销本机授权"),
            QStringLiteral("注销后本机将恢复为社区版（且当前凭据编号在本机不可重复激活），同时生成可用于换机释放席位的离线解绑回执。是否继续？")) !=
        QMessageBox::Yes) {
        return;
    }

    const QString prevLicId = currentLicenseId_;
    QString receipt;
    QString err;
    if (!quesail::ProRuntime::instance().deactivateLicense(&receipt, storageDir_, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("注销失败"), err);
        return;
    }
    clearSelectedLicenseFile();
    {
        const QSignalBlocker blocker(offlineTokenEdit_);
        offlineTokenEdit_->clear();
    }
    previewCard_->setVisible(false);
    refreshStatus();
    emit licenseStatusChanged(false, QStringLiteral("community"));

    QApplication::clipboard()->setText(receipt);

    quesail::ui::MessageDialog msg(
        QMessageBox::Information,
        QStringLiteral("已注销并生成离线解绑回执"),
        QStringLiteral("本机授权已注销并清除，解绑回执已复制到剪贴板。建议将回执保存为 .qdeact 文件发送给授权管理员释放席位。"),
        QMessageBox::Ok,
        this);
    QPushButton *saveBtn = msg.addButton(QStringLiteral("保存回执文件"), QMessageBox::ActionRole);
    msg.setDetailedText(receipt);
    msg.exec();

    if (msg.clickedButton() == saveBtn) {
        const QString defaultName = prevLicId.isEmpty()
                                        ? QStringLiteral("quesail-deactivation.qdeact")
                                        : QStringLiteral("%1-deactivation.qdeact").arg(prevLicId);
        const QString savePath = QFileDialog::getSaveFileName(
            this,
            QStringLiteral("保存离线解绑回执文件"),
            QDir(defaultExportDirectory()).filePath(defaultName),
            QStringLiteral("Quesail 解绑回执 (*.qdeact);;All Files (*)"));
        if (!savePath.isEmpty()) {
            QString saveErr;
            if (!saveDeactivationReceiptToPath(savePath, receipt, prevLicId, &saveErr)) {
                quesail::ui::MessageDialog::warning(this, QStringLiteral("保存回执失败"), saveErr);
            }
        }
    }
}
