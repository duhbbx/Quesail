#include "update_dialog.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QRunnable>
#include <QStandardPaths>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <utility>

namespace {

constexpr qint64 kMaxManifestDownloadBytes = 4 * 1024 * 1024;
constexpr int kManifestTimeoutMs = 10000;
constexpr auto kDefaultManifestUrl =
    "https://github.com/duhbbx/Quesail/releases/latest/download/quesail-manifest.json";

QString formatByteCount(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1));
    return QStringLiteral("%1 MB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 2));
}

} // namespace

UpdateDialog::UpdateDialog(const QString &currentVersion,
                           int dirtyTabCount,
                           int activeTaskCount,
                           QWidget *parent)
    : QDialog(parent),
      currentVersion_(currentVersion.trimmed()),
      platform_(quesail::currentUpdatePlatform()),
      arch_(quesail::currentUpdateArch()),
      dirtyTabCount_(qMax(0, dirtyTabCount)),
      activeTaskCount_(qMax(0, activeTaskCount)),
      cancel_(quesail::cancellation()) {
    workerPool_.setMaxThreadCount(1);

    setObjectName(QStringLiteral("updateDialog"));
    setWindowTitle(QStringLiteral("应用更新与校验"));
    setMinimumSize(700, 620);
    resize(780, 680);

    quesail::ui::applyTheme(this, quesail::ui::currentThemeMode());
    const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    // 1. Update source & channel card
    auto *sourceCard = new QFrame(this);
    quesail::ui::styleCardPanel(sourceCard);
    auto *sourceLayout = new QVBoxLayout(sourceCard);
    sourceLayout->setContentsMargins(14, 12, 14, 12);
    sourceLayout->setSpacing(10);

    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(8);
    platformInfoLabel_ = new QLabel(
        quesail::trText(QStringLiteral("当前版本：%1 · 目标平台：%2 / %3"))
            .arg(currentVersion_.isEmpty() ? QStringLiteral("未知") : currentVersion_, platform_, arch_),
        sourceCard);
    platformInfoLabel_->setObjectName(QStringLiteral("updatePlatformInfo"));
    platformInfoLabel_->setStyleSheet(
        QStringLiteral("font-weight:600; color:%1;").arg(palette.textPrimary));
    checkStatusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未检查"), QStringLiteral("info"), sourceCard);
    checkStatusBadge_->setObjectName(QStringLiteral("updateCheckStatusBadge"));
    headerRow->addWidget(platformInfoLabel_, 1);
    headerRow->addWidget(checkStatusBadge_);
    sourceLayout->addLayout(headerRow);

    auto *sourceForm = new QFormLayout;
    sourceForm->setContentsMargins(0, 0, 0, 0);
    sourceForm->setHorizontalSpacing(12);
    sourceForm->setVerticalSpacing(8);

    channelSelect_ = new quesail::ui::Select(sourceCard);
    channelSelect_->setObjectName(QStringLiteral("updateChannelSelect"));
    channelSelect_->addItem(quesail::updateChannelLabel(quesail::UpdateChannel::Stable),
                            static_cast<int>(quesail::UpdateChannel::Stable));
    channelSelect_->addItem(quesail::updateChannelLabel(quesail::UpdateChannel::Beta),
                            static_cast<int>(quesail::UpdateChannel::Beta));

    auto *urlRow = new QHBoxLayout;
    urlRow->setSpacing(8);
    manifestUrlInput_ = new quesail::ui::TextInput(sourceCard);
    manifestUrlInput_->setObjectName(QStringLiteral("updateManifestUrlInput"));
    manifestUrlInput_->setText(QString::fromLatin1(kDefaultManifestUrl));
    manifestUrlInput_->setPlaceholderText(QStringLiteral("输入更新清单 JSON 地址 (https://...)"));

    checkUpdatesBtn_ = new quesail::ui::Button(QStringLiteral("检查更新"),
                                               QStringLiteral("checkUpdatesButton"),
                                               quesail::ui::QuickActionIcon::Refresh,
                                               sourceCard);
    importManifestBtn_ = new quesail::ui::Button(QStringLiteral("导入本地清单"),
                                                 QStringLiteral("importLocalManifestButton"),
                                                 quesail::ui::QuickActionIcon::Import,
                                                 sourceCard);
    urlRow->addWidget(manifestUrlInput_, 1);
    urlRow->addWidget(checkUpdatesBtn_);
    urlRow->addWidget(importManifestBtn_);

    sourceForm->addRow(QStringLiteral("更新通道"), channelSelect_);
    sourceForm->addRow(QStringLiteral("清单来源"), urlRow);
    sourceLayout->addLayout(sourceForm);

    checkSummaryLabel_ = new QLabel(
        QStringLiteral("点击“检查更新”拉取远程清单，或通过“导入本地清单”加载离线签名清单。"),
        sourceCard);
    checkSummaryLabel_->setObjectName(QStringLiteral("updateCheckSummary"));
    checkSummaryLabel_->setWordWrap(true);
    checkSummaryLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    sourceLayout->addWidget(checkSummaryLabel_);

    root->addWidget(sourceCard);

    // 2. Release notes & matched artifact card
    auto *notesCard = new QFrame(this);
    quesail::ui::styleCardPanel(notesCard);
    auto *notesLayout = new QVBoxLayout(notesCard);
    notesLayout->setContentsMargins(14, 12, 14, 12);
    notesLayout->setSpacing(8);

    auto *notesTitleRow = new QHBoxLayout;
    auto *notesTitle = new QLabel(QStringLiteral("发布说明与匹配安装包"), notesCard);
    notesTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1;").arg(palette.textPrimary));
    artifactInfoLabel_ = new QLabel(QStringLiteral("尚未加载发布清单"), notesCard);
    artifactInfoLabel_->setObjectName(QStringLiteral("updateArtifactInfo"));
    artifactInfoLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    notesTitleRow->addWidget(notesTitle);
    notesTitleRow->addStretch();
    notesTitleRow->addWidget(artifactInfoLabel_);
    notesLayout->addLayout(notesTitleRow);

    releaseNotesView_ = new QTextBrowser(notesCard);
    releaseNotesView_->setObjectName(QStringLiteral("updateReleaseNotesView"));
    releaseNotesView_->setReadOnly(true);
    releaseNotesView_->setOpenExternalLinks(false);
    releaseNotesView_->setMinimumHeight(130);
    releaseNotesView_->setPlaceholderText(QStringLiteral("版本更新说明将在加载清单后显示在此处。"));
    notesLayout->addWidget(releaseNotesView_, 1);

    root->addWidget(notesCard, 1);

    // 3. SHA-256 & signature verification card
    auto *verifyCard = new QFrame(this);
    quesail::ui::styleCardPanel(verifyCard);
    auto *verifyLayout = new QVBoxLayout(verifyCard);
    verifyLayout->setContentsMargins(14, 12, 14, 12);
    verifyLayout->setSpacing(8);

    auto *verifyHeader = new QHBoxLayout;
    auto *verifyTitle = new QLabel(QStringLiteral("安装包 SHA-256 与签名校验"), verifyCard);
    verifyTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1;").arg(palette.textPrimary));
    verificationBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未校验"), QStringLiteral("info"), verifyCard);
    verificationBadge_->setObjectName(QStringLiteral("updateVerificationBadge"));
    verifyHeader->addWidget(verifyTitle);
    verifyHeader->addStretch();
    verifyHeader->addWidget(verificationBadge_);
    verifyLayout->addLayout(verifyHeader);

    auto *verifyForm = new QFormLayout;
    verifyForm->setContentsMargins(0, 0, 0, 0);
    verifyForm->setHorizontalSpacing(12);
    verifyForm->setVerticalSpacing(6);

    expectedSha256Input_ = new quesail::ui::TextInput(verifyCard);
    expectedSha256Input_->setObjectName(QStringLiteral("updateExpectedSha256Input"));
    expectedSha256Input_->setPlaceholderText(QStringLiteral("64 位十六进制 SHA-256 摘要"));

    expectedSignatureInput_ = new quesail::ui::TextInput(verifyCard);
    expectedSignatureInput_->setObjectName(QStringLiteral("updateExpectedSignatureInput"));
    expectedSignatureInput_->setPlaceholderText(QStringLiteral("可选：十六进制发布签名（至少 64 位）"));

    auto *pkgRow = new QHBoxLayout;
    pkgRow->setSpacing(8);
    packagePathInput_ = new quesail::ui::TextInput(verifyCard);
    packagePathInput_->setObjectName(QStringLiteral("updatePackagePathInput"));
    packagePathInput_->setReadOnly(true);
    packagePathInput_->setPlaceholderText(QStringLiteral("选择已下载的本地安装包进行离线校验"));
    verifyPackageBtn_ = new quesail::ui::Button(QStringLiteral("选择安装包并校验"),
                                                QStringLiteral("verifyUpdatePackageButton"),
                                                quesail::ui::QuickActionIcon::Check,
                                                verifyCard);
    pkgRow->addWidget(packagePathInput_, 1);
    pkgRow->addWidget(verifyPackageBtn_);

    verifyForm->addRow(QStringLiteral("期望 SHA-256"), expectedSha256Input_);
    verifyForm->addRow(QStringLiteral("发布签名"), expectedSignatureInput_);
    verifyForm->addRow(QStringLiteral("本地安装包"), pkgRow);
    verifyLayout->addLayout(verifyForm);

    verificationDetailLabel_ = new QLabel(QStringLiteral("等待选择安装包进行 SHA-256 校验。"), verifyCard);
    verificationDetailLabel_->setObjectName(QStringLiteral("updateVerificationDetail"));
    verificationDetailLabel_->setWordWrap(true);
    verificationDetailLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    verificationDetailLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    verifyLayout->addWidget(verificationDetailLabel_);

    root->addWidget(verifyCard);

    // 4. Pre-install safety check & install/rollback plan card
    auto *safetyCard = new QFrame(this);
    quesail::ui::styleCardPanel(safetyCard);
    auto *safetyLayout = new QVBoxLayout(safetyCard);
    safetyLayout->setContentsMargins(14, 12, 14, 12);
    safetyLayout->setSpacing(8);

    auto *safetyHeader = new QHBoxLayout;
    auto *safetyTitle = new QLabel(QStringLiteral("安装前工作区安全检查"), safetyCard);
    safetyTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1;").arg(palette.textPrimary));
    safetyBadge_ = quesail::ui::makeBadgeLabel(QString(), QStringLiteral("info"), safetyCard);
    safetyBadge_->setObjectName(QStringLiteral("updateSafetyBadge"));
    buildPlanBtn_ = new quesail::ui::Button(QStringLiteral("生成安装计划"),
                                            QStringLiteral("buildUpdateInstallPlanButton"),
                                            quesail::ui::QuickActionIcon::Protection,
                                            safetyCard);
    safetyHeader->addWidget(safetyTitle);
    safetyHeader->addWidget(safetyBadge_);
    safetyHeader->addStretch();
    safetyHeader->addWidget(buildPlanBtn_);
    safetyLayout->addLayout(safetyHeader);

    safetyDetailLabel_ = new QLabel(safetyCard);
    safetyDetailLabel_->setObjectName(QStringLiteral("updateSafetyDetail"));
    safetyDetailLabel_->setWordWrap(true);
    safetyDetailLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    safetyLayout->addWidget(safetyDetailLabel_);

    installPlanView_ = new QPlainTextEdit(safetyCard);
    installPlanView_->setObjectName(QStringLiteral("updateInstallPlanView"));
    installPlanView_->setReadOnly(true);
    installPlanView_->setMaximumHeight(92);
    installPlanView_->setPlaceholderText(QStringLiteral("完成安装包校验后可生成阶段化安装与回滚计划。"));
    safetyLayout->addWidget(installPlanView_);

    root->addWidget(safetyCard);

    // Footer
    auto *footer = new QHBoxLayout;
    footer->addStretch();
    closeBtn_ = new quesail::ui::PushButton(QStringLiteral("关闭"), this);
    closeBtn_->setObjectName(QStringLiteral("closeUpdateDialogButton"));
    closeBtn_->setProperty("primary", true);
    closeBtn_->setDefault(true);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(channelSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (!lastManifestBytes_.isEmpty())
            applyManifestBytes(lastManifestBytes_, lastManifestSource_);
    });
    connect(checkUpdatesBtn_, &QToolButton::clicked, this, &UpdateDialog::checkRemoteUpdates);
    connect(importManifestBtn_, &QToolButton::clicked, this, &UpdateDialog::importLocalManifest);
    connect(verifyPackageBtn_, &QToolButton::clicked, this, &UpdateDialog::selectAndVerifyPackage);
    connect(buildPlanBtn_, &QToolButton::clicked, this, &UpdateDialog::refreshInstallPlan);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);

    updateSafetyBadge();
}

UpdateDialog::~UpdateDialog() {
    cancelActiveWork();
    workerPool_.waitForDone();
}

quesail::UpdateChannel UpdateDialog::selectedChannel() const {
    return static_cast<quesail::UpdateChannel>(channelSelect_->currentData().toInt());
}

void UpdateDialog::cancelActiveWork() {
    if (cancel_)
        cancel_->store(true, std::memory_order_relaxed);
    if (activeReply_) {
        activeReply_->abort();
        activeReply_->deleteLater();
        activeReply_ = nullptr;
    }
}

void UpdateDialog::setBadgeStyle(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    QString bg = p.bgSubtle, fg = p.textSecondary, border = p.border;
    if (kind == QLatin1String("danger") || kind == QLatin1String("prod")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("warning") || kind == QLatin1String("test")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("success") || kind == QLatin1String("dev")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    badge->setText(text);
    badge->setProperty("badgeKind", kind);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

void UpdateDialog::updateSafetyBadge() {
    const bool hasDrafts = dirtyTabCount_ > 0;
    const bool hasTasks = activeTaskCount_ > 0;
    if (hasDrafts || hasTasks) {
        setBadgeStyle(safetyBadge_, QStringLiteral("安装已阻止"), QStringLiteral("danger"));
        safetyDetailLabel_->setText(
            quesail::trText(QStringLiteral("当前存在 %1 个未保存编辑器草稿、%2 个运行中后台任务；为防止数据丢失，安装更新已被阻止。"))
                .arg(dirtyTabCount_)
                .arg(activeTaskCount_));
    } else {
        setBadgeStyle(safetyBadge_, QStringLiteral("安全检查通过"), QStringLiteral("success"));
        safetyDetailLabel_->setText(
            QStringLiteral("当前无未保存编辑器草稿且无运行中后台任务，满足安全暂存与回滚前置条件。"));
    }
}

void UpdateDialog::checkRemoteUpdates() {
    const QString rawUrl = manifestUrlInput_->text().trimmed();
    const QUrl url(rawUrl);
    if (!url.isValid() || (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http"))) {
        quesail::ui::MessageDialog::warning(this,
                                            QStringLiteral("清单地址无效"),
                                            QStringLiteral("请输入合法的 HTTP 或 HTTPS 更新清单地址。"));
        return;
    }

    cancelActiveWork();
    cancel_ = quesail::cancellation();

    if (!network_)
        network_ = new QNetworkAccessManager(this);

    checkUpdatesBtn_->setEnabled(false);
    setBadgeStyle(checkStatusBadge_, QStringLiteral("检查中"), QStringLiteral("info"));
    checkSummaryLabel_->setText(quesail::trText(QStringLiteral("正在从 %1 获取更新清单")).arg(url.toString()));

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setRawHeader("Accept", "application/json");
    request.setRawHeader("User-Agent", "Quesail-AutoUpdater");

    QPointer<QNetworkReply> reply = network_->get(request);
    activeReply_ = reply;
    reply->setReadBufferSize(kMaxManifestDownloadBytes + 1);

    QPointer<UpdateDialog> self(this);
    const quesail::Cancellation cancelToken = cancel_;

    connect(reply, &QIODevice::readyRead, this, [reply] {
        if (reply && reply->bytesAvailable() > kMaxManifestDownloadBytes)
            reply->abort();
    });

    QTimer::singleShot(kManifestTimeoutMs, reply, [reply] {
        if (reply && reply->isRunning()) {
            reply->setProperty("updateManifestTimedOut", true);
            reply->abort();
        }
    });

    connect(reply, &QNetworkReply::finished, this, [self, reply, cancelToken, url] {
        if (!self)
            return;
        if (self->activeReply_ == reply)
            self->activeReply_ = nullptr;
        self->checkUpdatesBtn_->setEnabled(true);

        if (!reply)
            return;
        const bool timedOut = reply->property("updateManifestTimedOut").toBool();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString netErrText = reply->errorString();
        const qint64 available = reply->bytesAvailable();
        const QByteArray payload = (netErr == QNetworkReply::NoError && available <= kMaxManifestDownloadBytes)
                                       ? reply->readAll()
                                       : QByteArray();
        reply->deleteLater();

        if (cancelToken && cancelToken->load(std::memory_order_relaxed))
            return;

        if (timedOut) {
            self->checkResult_ = {};
            self->checkResult_.currentVersion = self->currentVersion_;
            self->checkResult_.error = QStringLiteral("请求更新清单超时，请检查网络连接或改用本地清单。");
            self->updateCheckBanner();
            return;
        }
        if (available > kMaxManifestDownloadBytes) {
            self->checkResult_ = {};
            self->checkResult_.currentVersion = self->currentVersion_;
            self->checkResult_.error = QStringLiteral("远程更新清单超出大小限制。");
            self->updateCheckBanner();
            return;
        }
        if (netErr != QNetworkReply::NoError || (httpStatus != 0 && httpStatus >= 400)) {
            self->checkResult_ = {};
            self->checkResult_.currentVersion = self->currentVersion_;
            self->checkResult_.error = httpStatus
                ? quesail::trText(QStringLiteral("获取更新清单失败（HTTP %1）：%2")).arg(httpStatus).arg(netErrText)
                : quesail::trText(QStringLiteral("无法连接更新服务器：%1")).arg(netErrText);
            self->updateCheckBanner();
            return;
        }

        self->applyManifestBytes(payload, url.toString());
    });
}

void UpdateDialog::importLocalManifest() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("导入本地更新清单"), quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("JSON 清单 (*.json);;所有文件 (*)"));
    if (path.isEmpty())
        return;

    cancelActiveWork();
    cancel_ = quesail::cancellation();
    importManifestBtn_->setEnabled(false);

    QPointer<UpdateDialog> self(this);
    const quesail::Cancellation cancelToken = cancel_;

    workerPool_.start(QRunnable::create([self, path, cancelToken] {
        QByteArray bytes;
        QString readErr;
        if (cancelToken && cancelToken->load(std::memory_order_relaxed))
            return;

        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            readErr = quesail::trText(QStringLiteral("无法读取本地清单：%1")).arg(file.errorString());
        } else if (file.size() > kMaxManifestDownloadBytes) {
            readErr = QStringLiteral("本地清单文件过大（超过 4 MB）。");
        } else {
            bytes = file.read(kMaxManifestDownloadBytes + 1);
            if (bytes.size() > kMaxManifestDownloadBytes)
                readErr = QStringLiteral("本地清单文件过大（超过 4 MB）。");
        }

        QMetaObject::invokeMethod(
            self.data(),
            [self, bytes, readErr, path, cancelToken] {
                if (!self)
                    return;
                self->importManifestBtn_->setEnabled(true);
                if (cancelToken && cancelToken->load(std::memory_order_relaxed))
                    return;
                if (!readErr.isEmpty()) {
                    self->checkResult_ = {};
                    self->checkResult_.currentVersion = self->currentVersion_;
                    self->checkResult_.error = readErr;
                    self->updateCheckBanner();
                    return;
                }
                self->applyManifestBytes(bytes, QFileInfo(path).fileName());
            },
            Qt::QueuedConnection);
    }));
}

void UpdateDialog::applyManifestBytes(const QByteArray &bytes, const QString &sourceLabel) {
    lastManifestBytes_ = bytes;
    lastManifestSource_ = sourceLabel;
    checkResult_ = quesail::evaluateUpdateAvailability(
        currentVersion_, selectedChannel(), platform_, arch_, bytes);
    updateCheckBanner();
}

void UpdateDialog::updateCheckBanner() {
    if (!checkResult_.error.isEmpty()) {
        setBadgeStyle(checkStatusBadge_, QStringLiteral("检查失败"), QStringLiteral("danger"));
        checkSummaryLabel_->setText(checkResult_.error);
    } else if (checkResult_.hasUpdate) {
        setBadgeStyle(checkStatusBadge_,
                      quesail::trText(QStringLiteral("发现新版本 %1")).arg(checkResult_.latestVersion),
                      QStringLiteral("warning"));
        checkSummaryLabel_->setText(
            quesail::trText(QStringLiteral("发现可用更新：%1 -> %2（通道：%3，来源：%4）"))
                .arg(checkResult_.currentVersion,
                     checkResult_.latestVersion,
                     quesail::updateChannelLabel(checkResult_.manifest.channel),
                     lastManifestSource_.isEmpty() ? QStringLiteral("清单") : lastManifestSource_));
    } else if (!checkResult_.latestVersion.isEmpty()) {
        setBadgeStyle(checkStatusBadge_, QStringLiteral("已是最新"), QStringLiteral("success"));
        const bool channelMismatch =
            selectedChannel() == quesail::UpdateChannel::Stable &&
            checkResult_.manifest.channel == quesail::UpdateChannel::Beta;
        checkSummaryLabel_->setText(
            channelMismatch
                ? quesail::trText(QStringLiteral("清单版本 %1 属于测试版通道，当前稳定版通道不推送测试版本。"))
                      .arg(checkResult_.latestVersion)
                : quesail::trText(QStringLiteral("当前版本 %1 已是最新版本（清单版本 %2）。"))
                      .arg(checkResult_.currentVersion, checkResult_.latestVersion));
    } else {
        setBadgeStyle(checkStatusBadge_, QStringLiteral("未检查"), QStringLiteral("info"));
    }

    if (!checkResult_.manifest.releaseNotes.trimmed().isEmpty()) {
        releaseNotesView_->setMarkdown(checkResult_.manifest.releaseNotes);
    } else if (!checkResult_.latestVersion.isEmpty()) {
        releaseNotesView_->setPlainText(
            quesail::trText(QStringLiteral("版本 %1（%2）未附带发布说明。"))
                .arg(checkResult_.latestVersion, checkResult_.manifest.publishedAtIso));
    } else {
        releaseNotesView_->clear();
    }

    if (checkResult_.matchedArtifact.has_value()) {
        const auto &art = *checkResult_.matchedArtifact;
        artifactInfoLabel_->setText(
            QStringLiteral("%1 / %2 · %3 · %4")
                .arg(art.platform, art.arch, art.format.toUpper(), formatByteCount(art.byteSize)));
        if (!art.sha256Hex.isEmpty())
            expectedSha256Input_->setText(art.sha256Hex);
        if (!art.signatureHex.isEmpty())
            expectedSignatureInput_->setText(art.signatureHex);
    } else {
        artifactInfoLabel_->setText(QStringLiteral("未匹配当前平台安装包"));
    }
}

void UpdateDialog::selectAndVerifyPackage() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择安装包文件"), quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("安装包与归档 (*.*)"));
    if (path.isEmpty())
        return;

    selectedPackagePath_ = path;
    packagePathInput_->setText(path);

    const QString expectedSha = expectedSha256Input_->text().trimmed();
    const QString signatureHex = expectedSignatureInput_->text().trimmed();

    cancelActiveWork();
    cancel_ = quesail::cancellation();

    verifyPackageBtn_->setEnabled(false);
    updateVerificationBadge(true);

    QPointer<UpdateDialog> self(this);
    const quesail::Cancellation cancelToken = cancel_;

    workerPool_.start(QRunnable::create([self, path, expectedSha, signatureHex, cancelToken] {
        const quesail::UpdateVerificationResult res =
            quesail::verifyFileSha256Cancellable(path, expectedSha, signatureHex, cancelToken);

        QMetaObject::invokeMethod(
            self.data(),
            [self, res, cancelToken] {
                if (!self)
                    return;
                self->verifyPackageBtn_->setEnabled(true);
                if (cancelToken && cancelToken->load(std::memory_order_relaxed))
                    return;
                self->verificationResult_ = res;
                self->updateVerificationBadge(false);
                self->refreshInstallPlan();
            },
            Qt::QueuedConnection);
    }));
}

void UpdateDialog::updateVerificationBadge(bool busy) {
    if (busy) {
        setBadgeStyle(verificationBadge_, QStringLiteral("正在校验"), QStringLiteral("info"));
        verificationDetailLabel_->setText(QStringLiteral("正在后台线程计算安装包 SHA-256 摘要"));
        return;
    }

    if (verificationResult_.sha256Valid) {
        const QString sigNote = verificationResult_.signatureFormatValid
                                    ? QStringLiteral("签名格式有效")
                                    : (expectedSignatureInput_->text().trimmed().isEmpty()
                                           ? QStringLiteral("未提供签名")
                                           : QStringLiteral("签名格式无效"));
        const bool allGood = expectedSignatureInput_->text().trimmed().isEmpty() ||
                             verificationResult_.signatureFormatValid;
        setBadgeStyle(verificationBadge_,
                      allGood ? QStringLiteral("校验通过") : QStringLiteral("摘要通过 / 签名异常"),
                      allGood ? QStringLiteral("success") : QStringLiteral("warning"));
        verificationDetailLabel_->setText(
            quesail::trText(QStringLiteral("SHA-256 匹配：%1（大小：%2，%3）"))
                .arg(verificationResult_.actualSha256Hex,
                     formatByteCount(verificationResult_.actualBytes),
                     sigNote));
    } else {
        setBadgeStyle(verificationBadge_, QStringLiteral("校验失败"), QStringLiteral("danger"));
        verificationDetailLabel_->setText(
            verificationResult_.error.isEmpty()
                ? QStringLiteral("SHA-256 校验未通过。")
                : verificationResult_.error);
    }
}

void UpdateDialog::refreshInstallPlan() {
    const QString targetPath = QCoreApplication::applicationFilePath().isEmpty()
                                   ? QDir::homePath() + QStringLiteral("/Quesail")
                                   : QCoreApplication::applicationFilePath();
    const QString backupRoot =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/quesail-update-backup");

    installPlan_ = quesail::planUpdateInstall(
        selectedPackagePath_,
        targetPath,
        backupRoot,
        dirtyTabCount_ > 0,
        activeTaskCount_ > 0);

    if (!installPlan_.ready) {
        installPlanView_->setPlainText(
            quesail::trText(QStringLiteral("暂存安装已阻止：\n%1")).arg(installPlan_.error));
        return;
    }

    QStringList lines = installPlan_.steps;
    if (!verificationResult_.sha256Valid)
        lines.prepend(QStringLiteral("提示：当前安装包尚未通过 SHA-256 校验，请勿直接部署。"));
    installPlanView_->setPlainText(lines.join(QLatin1Char('\n')));
}
