#include "license_dialog.hpp"
#include "message_dialog.hpp"
#include "quesail/pro_runtime.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace {

void applyStatusBadgeStyle(QLabel *label, const QString &text, bool active) {
    if (!label)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    const QString bg = active ? p.badgeDevBg : p.bgSubtle;
    const QString fg = active ? p.badgeDevFg : p.textSecondary;
    label->setText(text);
    label->setStyleSheet(QStringLiteral(
        "background:%1; color:%2; border:1px solid %2; border-radius:6px; padding:3px 9px; font-weight:600;")
                             .arg(bg, fg));
}

} // namespace

LicenseDialog::LicenseDialog(QWidget *parent, const QString &storageDirOverride)
    : quesail::ui::Dialog(parent),
      storageDir_(storageDirOverride) {
    setObjectName(QStringLiteral("quesailLicenseDialog"));
    setWindowTitle(QStringLiteral("商业版许可证与离线/在线激活"));
    setMinimumWidth(640);
    resize(680, 520);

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
    topRow->addWidget(titleLbl);
    topRow->addSpacing(8);
    topRow->addWidget(editionBadge_);
    topRow->addStretch();

    detailsLabel_ = new QLabel(summaryCard);
    detailsLabel_->setObjectName(QStringLiteral("licenseDetailsLabel"));
    detailsLabel_->setWordWrap(true);
    detailsLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);

    sumLayout->addLayout(topRow);
    sumLayout->addWidget(detailsLabel_);
    root->addWidget(summaryCard);

    // 2. Machine Request Code Card
    auto *reqCard = new QFrame(this);
    quesail::ui::styleCardPanel(reqCard);
    auto *reqLayout = new QVBoxLayout(reqCard);
    reqLayout->setContentsMargins(14, 10, 14, 10);
    reqLayout->setSpacing(6);

    auto *reqHint = new QLabel(
        QStringLiteral("本机激活请求码（已绑定稳定硬件 UUID，离线激活时请将此请求码提交给授权签发平台）："),
        reqCard);
    reqHint->setWordWrap(true);
    auto *reqRow = new QHBoxLayout;
    requestCodeInput_ = new quesail::ui::TextInput(reqCard);
    requestCodeInput_->setObjectName(QStringLiteral("licenseRequestCodeInput"));
    requestCodeInput_->setReadOnly(true);
    copyRequestBtn_ = new quesail::ui::Button(QStringLiteral("复制请求码"),
                                              QStringLiteral("licenseCopyRequestBtn"),
                                              quesail::ui::QuickActionIcon::Copy,
                                              reqCard);
    reqRow->addWidget(requestCodeInput_, 1);
    reqRow->addWidget(copyRequestBtn_);

    reqLayout->addWidget(reqHint);
    reqLayout->addLayout(reqRow);
    root->addWidget(reqCard);

    // 3. Activation Tabs
    modeTabs_ = new QTabWidget(this);
    modeTabs_->setObjectName(QStringLiteral("licenseModeTabs"));

    auto *offlineTab = new QWidget(modeTabs_);
    auto *offlineLayout = new QVBoxLayout(offlineTab);
    offlineLayout->setContentsMargins(10, 10, 10, 10);
    offlineLayout->setSpacing(8);
    offlineLayout->addWidget(new QLabel(
        QStringLiteral("粘贴签发后的离线/在线激活凭据（QSL1....），或从本地导入 .qlic 授权文件："),
        offlineTab));
    offlineTokenEdit_ = new QPlainTextEdit(offlineTab);
    offlineTokenEdit_->setObjectName(QStringLiteral("licenseTokenEdit"));
    offlineTokenEdit_->setPlaceholderText(QStringLiteral("QSL1.<payload>.<ed25519_signature>"));
    offlineTokenEdit_->setMaximumHeight(110);

    auto *offlineBtnRow = new QHBoxLayout;
    importFileBtn_ = new quesail::ui::Button(QStringLiteral("导入授权文件"),
                                             QStringLiteral("licenseImportFileBtn"),
                                             quesail::ui::QuickActionIcon::Open,
                                             offlineTab);
    deactivateBtn_ = new quesail::ui::Button(QStringLiteral("生成解绑回执并注销"),
                                             QStringLiteral("licenseDeactivateBtn"),
                                             quesail::ui::QuickActionIcon::Remove,
                                             offlineTab);
    activateOfflineBtn_ = new quesail::ui::PushButton(QStringLiteral("激活凭据"), offlineTab);
    activateOfflineBtn_->setObjectName(QStringLiteral("licenseActivateOfflineBtn"));
    activateOfflineBtn_->setProperty("primary", true);

    offlineBtnRow->addWidget(importFileBtn_);
    offlineBtnRow->addWidget(deactivateBtn_);
    offlineBtnRow->addStretch();
    offlineBtnRow->addWidget(activateOfflineBtn_);

    offlineLayout->addWidget(offlineTokenEdit_, 1);
    offlineLayout->addLayout(offlineBtnRow);
    modeTabs_->addTab(offlineTab, QStringLiteral("离线凭据激活与解绑"));

    auto *onlineTab = new QWidget(modeTabs_);
    auto *onlineLayout = new QVBoxLayout(onlineTab);
    onlineLayout->setContentsMargins(10, 10, 10, 10);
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

    connect(copyRequestBtn_, &QToolButton::clicked, this, &LicenseDialog::copyMachineRequestCode);
    connect(importFileBtn_, &QToolButton::clicked, this, &LicenseDialog::browseLicenseFile);
    connect(activateOfflineBtn_, &QPushButton::clicked, this, &LicenseDialog::activateOfflineToken);
    connect(deactivateBtn_, &QToolButton::clicked, this, &LicenseDialog::deactivateCurrentLicense);
    connect(activateOnlineBtn_, &QPushButton::clicked, this, &LicenseDialog::requestOnlineActivation);
    connect(closeBtn, &QToolButton::clicked, this, &QDialog::accept);

    refreshStatus();
}

LicenseDialog::~LicenseDialog() {
    if (activeReply_)
        activeReply_->abort();
}

void LicenseDialog::refreshStatus() {
    auto &rt = quesail::ProRuntime::instance();
    QString reqErr;
    const QString reqCode = rt.machineRequestCode(&reqErr);
    requestCodeInput_->setText(reqCode.isEmpty() ? reqErr : reqCode);
    copyRequestBtn_->setEnabled(!reqCode.isEmpty());

    const auto st = rt.licenseStatus(storageDir_);
    if (!st.loaded) {
        applyStatusBadgeStyle(editionBadge_, QStringLiteral("核心授权组件未加载"), false);
        detailsLabel_->setText(st.errorMessage);
        deactivateBtn_->setEnabled(false);
        return;
    }

    if (st.active) {
        applyStatusBadgeStyle(editionBadge_,
                              QStringLiteral("商业版 (%1)").arg(st.plan.toUpper()),
                              true);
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
                     st.features.join(QStringLiteral(", "))));
        deactivateBtn_->setEnabled(true);
    } else {
        applyStatusBadgeStyle(editionBadge_, QStringLiteral("社区版（免费额度）"), false);
        QString summary = QStringLiteral(
            "免费版额度：PDF/Word 导出 100 页内无水印 · 迁移评估报告 50 页内无水印 · 单次迁移上限 100 张表 / 500 MB；"
            "团队协作与超限能力需激活商业版。");
        if (!st.errorMessage.trimmed().isEmpty())
            summary += QStringLiteral("\n当前状态提示：%1").arg(st.errorMessage.trimmed());
        detailsLabel_->setText(summary);
        deactivateBtn_->setEnabled(false);
    }
}

void LicenseDialog::copyMachineRequestCode() {
    const QString text = requestCodeInput_->text().trimmed();
    if (!text.isEmpty()) {
        QApplication::clipboard()->setText(text);
        quesail::ui::MessageDialog::information(this, QStringLiteral("已复制请求码"),
                                                QStringLiteral("已复制本机激活请求码，可粘贴至授权签发服务生成离线 .qlic 凭据。"));
    }
}

void LicenseDialog::browseLicenseFile() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 Quesail 授权文件"), {}, QStringLiteral("Quesail License (*.qlic);;All Files (*)"));
    if (path.isEmpty())
        return;
    offlineTokenEdit_->setPlainText(path);
}

void LicenseDialog::activateOfflineToken() {
    const QString input = offlineTokenEdit_->toPlainText().trimmed();
    if (input.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("激活失败"),
                                            QStringLiteral("请先粘贴激活凭据文本或导入 .qlic 授权文件。"));
        return;
    }
    QString err;
    const auto st = quesail::ProRuntime::instance().activateLicense(input, storageDir_, &err);
    refreshStatus();
    if (!st.active) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("激活失败"),
                                            err.isEmpty() ? st.errorMessage : err);
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("激活成功"),
                                            QStringLiteral("商业版授权已生效（方案：%1，剩余 %2 天）。")
                                                .arg(st.plan, QString::number(st.remainingDays)));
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
                QStringLiteral("请求授权服务失败：%1（若设备无外网，请改用离线凭据激活）。").arg(reply->errorString()));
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
        quesail::ui::MessageDialog::information(this, QStringLiteral("在线激活成功"),
                                                QStringLiteral("已从授权服务获取并激活商业版凭据。"));
    });
}

void LicenseDialog::deactivateCurrentLicense() {
    QString receipt;
    QString err;
    if (!quesail::ProRuntime::instance().deactivateLicense(&receipt, storageDir_, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("注销失败"), err);
        return;
    }
    offlineTokenEdit_->clear();
    refreshStatus();
    QApplication::clipboard()->setText(receipt);
    quesail::ui::MessageDialog::information(
        this, QStringLiteral("已注销并生成离线解绑回执"),
        QStringLiteral("本机授权已注销并清除，解绑回执已复制到剪贴板（可用于在授权门户释放席位）：\n\n%1")
            .arg(receipt));
}
