#include "update_dialog.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QRunnable>
#include <QScreen>
#include <QScrollArea>
#include <QSizePolicy>
#include <QStandardPaths>
#include <QStyle>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace {

constexpr qint64 kMaxManifestDownloadBytes = 4 * 1024 * 1024;
constexpr qint64 kMaxPackageDownloadBytes = 512LL * 1024 * 1024;
constexpr int kManifestTimeoutMs = 10000;
constexpr int kPackageIdleTimeoutMs = 60000;
constexpr auto kDefaultManifestUrl =
    "https://github.com/duhbbx/Quesail/releases/latest/download/quesail-release-manifest.json";
constexpr auto kDefaultReleasesPageUrl =
    "https://github.com/duhbbx/Quesail/releases/latest";

QString splitReleaseNotesSummary(const QString &markdown) {
    QString normalized = markdown;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const QStringList lines = normalized.split(QLatin1Char('\n'));
    bool inFence = false;
    int highlightsIdx = -1;
    int nextSectionIdx = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines.at(i).trimmed();
        if (trimmed.startsWith(QStringLiteral("```"))) {
            inFence = !inFence;
            continue;
        }
        if (inFence)
            continue;
        if (trimmed.startsWith(QStringLiteral("## "))) {
            if (highlightsIdx < 0) {
                if (trimmed.contains(QStringLiteral("重点更新")) ||
                    trimmed.contains(QStringLiteral("Highlights"), Qt::CaseInsensitive)) {
                    highlightsIdx = i;
                }
            } else {
                nextSectionIdx = i;
                break;
            }
        }
    }
    if (highlightsIdx < 0 || nextSectionIdx < 0)
        return {};
    bool hasTail = false;
    for (int i = nextSectionIdx; i < lines.size(); ++i) {
        if (!lines.at(i).trimmed().isEmpty()) {
            hasTail = true;
            break;
        }
    }
    if (!hasTail)
        return {};
    return lines.mid(0, nextSectionIdx).join(QLatin1Char('\n')).trimmed();
}

QString formatByteCount(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1));
    return QStringLiteral("%1 MB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 2));
}

bool isHttpOrHttpsUrl(const QUrl &url) {
    return url.isValid() &&
           (url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0 ||
            url.scheme().compare(QLatin1String("http"), Qt::CaseInsensitive) == 0);
}

QString sanitizeDownloadFileName(const QUrl &url) {
    QString name = QFileInfo(url.path()).fileName().trimmed();
    name.replace(QLatin1Char('/'), QLatin1Char('_'));
    name.replace(QLatin1Char('\\'), QLatin1Char('_'));
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String(".."))
        return QStringLiteral("quesail-update.bin");
    return name;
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
    setWindowTitle(QStringLiteral("应用更新"));
    setMinimumSize(680, 500);
    resize(760, 580);

    quesail::ui::applyTheme(this, quesail::ui::currentThemeMode());
    const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setObjectName(QStringLiteral("updateDialogScrollArea"));
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea_->viewport()->setAutoFillBackground(false);

    scrollContent_ = new QWidget(scrollArea_);
    auto *contentLayout = new QVBoxLayout(scrollContent_);
    contentLayout->setContentsMargins(0, 0, 4, 2);
    contentLayout->setSpacing(12);
    scrollArea_->setWidget(scrollContent_);
    root->addWidget(scrollArea_, 1);

    // 1. Top update summary & primary action card
    auto *sourceCard = new QFrame(scrollContent_);
    quesail::ui::styleCardPanel(sourceCard);
    sourceCard->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto *sourceLayout = new QVBoxLayout(sourceCard);
    sourceLayout->setContentsMargins(16, 14, 16, 14);
    sourceLayout->setSpacing(10);

    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(10);
    auto *versionTitle = new QLabel(
        quesail::trText(QStringLiteral("当前版本 %1"))
            .arg(currentVersion_.isEmpty() ? QStringLiteral("未知") : currentVersion_),
        sourceCard);
    versionTitle->setObjectName(QStringLiteral("updateCurrentVersionTitle"));
    versionTitle->setStyleSheet(
        QStringLiteral("font-size:15px; font-weight:600; color:%1;").arg(palette.textPrimary));
    platformInfoLabel_ = new QLabel(
        quesail::trText(QStringLiteral("平台 %1 / %2")).arg(platform_, arch_),
        sourceCard);
    platformInfoLabel_->setObjectName(QStringLiteral("updatePlatformInfo"));
    platformInfoLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    checkStatusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未检查"), QStringLiteral("info"), sourceCard);
    checkStatusBadge_->setObjectName(QStringLiteral("updateCheckStatusBadge"));
    headerRow->addWidget(versionTitle);
    headerRow->addWidget(platformInfoLabel_);
    headerRow->addStretch();
    headerRow->addWidget(checkStatusBadge_);
    sourceLayout->addLayout(headerRow);

    auto *controlsRow = new QHBoxLayout;
    controlsRow->setSpacing(10);
    auto *channelLabel = new QLabel(QStringLiteral("更新通道"), sourceCard);
    channelLabel->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    channelSelect_ = new quesail::ui::Select(sourceCard);
    channelSelect_->setObjectName(QStringLiteral("updateChannelSelect"));
    channelSelect_->setMinimumWidth(160);
    channelSelect_->addItem(quesail::updateChannelLabel(quesail::UpdateChannel::Stable),
                            static_cast<int>(quesail::UpdateChannel::Stable));
    channelSelect_->addItem(quesail::updateChannelLabel(quesail::UpdateChannel::Beta),
                            static_cast<int>(quesail::UpdateChannel::Beta));

    safetyBadge_ = quesail::ui::makeBadgeLabel(QString(), QStringLiteral("info"), sourceCard);
    safetyBadge_->setObjectName(QStringLiteral("updateSafetyBadge"));

    checkUpdatesBtn_ = new quesail::ui::PushButton(QStringLiteral("检查更新"), sourceCard);
    checkUpdatesBtn_->setObjectName(QStringLiteral("checkUpdatesButton"));
    checkUpdatesBtn_->setProperty("primary", true);

    controlsRow->addWidget(channelLabel);
    controlsRow->addWidget(channelSelect_);
    controlsRow->addWidget(safetyBadge_);
    controlsRow->addStretch();
    controlsRow->addWidget(checkUpdatesBtn_);
    sourceLayout->addLayout(controlsRow);

    checkSummaryLabel_ = new QLabel(
        QStringLiteral("点击“检查更新”查看是否有新版本，或在下方展开离线校验工具。"),
        sourceCard);
    checkSummaryLabel_->setObjectName(QStringLiteral("updateCheckSummary"));
    checkSummaryLabel_->setWordWrap(true);
    checkSummaryLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    checkSummaryLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    sourceLayout->addWidget(checkSummaryLabel_);

    safetyWarningBanner_ = new QFrame(sourceCard);
    safetyWarningBanner_->setObjectName(QStringLiteral("updateSafetyWarningBanner"));
    safetyWarningBanner_->setStyleSheet(
        QStringLiteral("QFrame#updateSafetyWarningBanner { background:%1; border:1px solid %2; border-radius:3px; }")
            .arg(palette.badgeProdBg, palette.badgeProdFg));
    auto *warningLayout = new QHBoxLayout(safetyWarningBanner_);
    warningLayout->setContentsMargins(10, 8, 10, 8);
    safetyDetailLabel_ = new QLabel(safetyWarningBanner_);
    safetyDetailLabel_->setObjectName(QStringLiteral("updateSafetyDetail"));
    safetyDetailLabel_->setWordWrap(true);
    safetyDetailLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    safetyDetailLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.badgeProdFg));
    warningLayout->addWidget(safetyDetailLabel_, 1);
    sourceLayout->addWidget(safetyWarningBanner_);

    contentLayout->addWidget(sourceCard);

    // 2. Release notes & direct download/install action card
    auto *notesCard = new QFrame(scrollContent_);
    quesail::ui::styleCardPanel(notesCard);
    notesCard->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    auto *notesLayout = new QVBoxLayout(notesCard);
    notesLayout->setContentsMargins(16, 14, 16, 14);
    notesLayout->setSpacing(10);

    auto *notesTitleRow = new QHBoxLayout;
    notesTitleRow->setSpacing(8);
    auto *notesTitle = new QLabel(QStringLiteral("版本更新说明"), notesCard);
    notesTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1;").arg(palette.textPrimary));
    toggleFullNotesButton_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("展开完整变更")),
        QStringLiteral("updateToggleFullNotes"),
        notesCard);
    toggleFullNotesButton_->setProperty("i18nKey", QStringLiteral("展开完整变更"));
    artifactInfoLabel_ = new QLabel(QStringLiteral("尚未加载发布清单"), notesCard);
    artifactInfoLabel_->setObjectName(QStringLiteral("updateArtifactInfo"));
    artifactInfoLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    notesTitleRow->addWidget(notesTitle);
    notesTitleRow->addWidget(toggleFullNotesButton_);
    toggleFullNotesButton_->setVisible(false);
    connect(toggleFullNotesButton_, &QToolButton::clicked, this, [this] {
        showFullReleaseNotes_ = !showFullReleaseNotes_;
        renderReleaseNotes();
    });
    notesTitleRow->addStretch();
    notesTitleRow->addWidget(artifactInfoLabel_);
    notesLayout->addLayout(notesTitleRow);

    releaseNotesView_ = new QTextBrowser(notesCard);
    releaseNotesView_->setObjectName(QStringLiteral("updateReleaseNotesView"));
    releaseNotesView_->setReadOnly(true);
    releaseNotesView_->setOpenExternalLinks(false);
    releaseNotesView_->setMinimumHeight(140);
    releaseNotesView_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    releaseNotesView_->setPlaceholderText(QStringLiteral("点击“检查更新”后，将在此显示新版本的更新说明。"));
    notesLayout->addWidget(releaseNotesView_, 1);

    downloadProgressBar_ = new QProgressBar(notesCard);
    downloadProgressBar_->setObjectName(QStringLiteral("updateDownloadProgressBar"));
    downloadProgressBar_->setRange(0, 100);
    downloadProgressBar_->setValue(0);
    downloadProgressBar_->setTextVisible(true);
    notesLayout->addWidget(downloadProgressBar_);
    downloadProgressBar_->setVisible(false);

    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);
    downloadStatusLabel_ = new QLabel(
        QStringLiteral("检测到匹配的安装包后，可直接在此下载并自动完成 SHA-256 校验。"),
        notesCard);
    downloadStatusLabel_->setObjectName(QStringLiteral("updateDownloadStatus"));
    downloadStatusLabel_->setWordWrap(true);
    downloadStatusLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    downloadStatusLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));

    downloadBtn_ = new quesail::ui::PushButton(QStringLiteral("下载并校验"), notesCard);
    downloadBtn_->setObjectName(QStringLiteral("downloadUpdateButton"));
    downloadBtn_->setEnabled(false);

    openDownloadPageBtn_ = new quesail::ui::PushButton(QStringLiteral("浏览器下载"), notesCard);
    openDownloadPageBtn_->setObjectName(QStringLiteral("openDownloadPageButton"));

    openInstallerBtn_ = new quesail::ui::PushButton(QStringLiteral("打开安装包"), notesCard);
    openInstallerBtn_->setObjectName(QStringLiteral("openInstallerButton"));
    openInstallerBtn_->setEnabled(false);

    actionRow->addWidget(downloadStatusLabel_, 1);
    actionRow->addWidget(downloadBtn_);
    actionRow->addWidget(openDownloadPageBtn_);
    actionRow->addWidget(openInstallerBtn_);
    notesLayout->addLayout(actionRow);

    contentLayout->addWidget(notesCard, 1);

    // 3. Collapsible offline & advanced verification section
    advancedPanel_ = new QFrame(scrollContent_);
    advancedPanel_->setObjectName(QStringLiteral("updateAdvancedPanel"));
    quesail::ui::styleCardPanel(advancedPanel_);
    advancedPanel_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto *advLayout = new QVBoxLayout(advancedPanel_);
    advLayout->setContentsMargins(16, 14, 16, 14);
    advLayout->setSpacing(10);

    auto *advGrid = new QGridLayout;
    advGrid->setContentsMargins(0, 0, 0, 0);
    advGrid->setHorizontalSpacing(12);
    advGrid->setVerticalSpacing(10);
    advGrid->setColumnStretch(0, 0);
    advGrid->setColumnStretch(1, 1);

    auto makeFieldLabel = [this, &palette](const QString &text) {
        auto *lbl = new QLabel(text, advancedPanel_);
        lbl->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
        lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        return lbl;
    };

    auto *urlRow = new QHBoxLayout;
    urlRow->setSpacing(8);
    manifestUrlInput_ = new quesail::ui::TextInput(advancedPanel_);
    manifestUrlInput_->setObjectName(QStringLiteral("updateManifestUrlInput"));
    manifestUrlInput_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    manifestUrlInput_->setText(QString::fromLatin1(kDefaultManifestUrl));
    manifestUrlInput_->setPlaceholderText(QStringLiteral("输入更新清单 JSON 地址 (https://)"));
    importManifestBtn_ = new quesail::ui::PushButton(QStringLiteral("导入本地清单"), advancedPanel_);
    importManifestBtn_->setObjectName(QStringLiteral("importLocalManifestButton"));
    urlRow->addWidget(manifestUrlInput_, 1);
    urlRow->addWidget(importManifestBtn_);

    expectedSha256Input_ = new quesail::ui::TextInput(advancedPanel_);
    expectedSha256Input_->setObjectName(QStringLiteral("updateExpectedSha256Input"));
    expectedSha256Input_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    expectedSha256Input_->setPlaceholderText(QStringLiteral("64 位十六进制 SHA-256 摘要"));

    expectedSignatureInput_ = new quesail::ui::TextInput(advancedPanel_);
    expectedSignatureInput_->setObjectName(QStringLiteral("updateExpectedSignatureInput"));
    expectedSignatureInput_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    expectedSignatureInput_->setPlaceholderText(QStringLiteral("可选：十六进制发布签名（至少 64 位）"));

    auto *pkgRow = new QHBoxLayout;
    pkgRow->setSpacing(8);
    packagePathInput_ = new quesail::ui::TextInput(advancedPanel_);
    packagePathInput_->setObjectName(QStringLiteral("updatePackagePathInput"));
    packagePathInput_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    packagePathInput_->setReadOnly(true);
    packagePathInput_->setPlaceholderText(QStringLiteral("选择已下载的本地安装包进行离线校验"));
    verifyPackageBtn_ = new quesail::ui::PushButton(QStringLiteral("选择安装包并校验"), advancedPanel_);
    verifyPackageBtn_->setObjectName(QStringLiteral("verifyUpdatePackageButton"));
    pkgRow->addWidget(packagePathInput_, 1);
    pkgRow->addWidget(verifyPackageBtn_);

    advGrid->addWidget(makeFieldLabel(QStringLiteral("清单来源")), 0, 0);
    advGrid->addLayout(urlRow, 0, 1);
    advGrid->addWidget(makeFieldLabel(QStringLiteral("期望 SHA-256")), 1, 0);
    advGrid->addWidget(expectedSha256Input_, 1, 1);
    advGrid->addWidget(makeFieldLabel(QStringLiteral("发布签名")), 2, 0);
    advGrid->addWidget(expectedSignatureInput_, 2, 1);
    advGrid->addWidget(makeFieldLabel(QStringLiteral("本地安装包")), 3, 0);
    advGrid->addLayout(pkgRow, 3, 1);
    advLayout->addLayout(advGrid);

    auto *verifyStatusRow = new QHBoxLayout;
    verifyStatusRow->setSpacing(8);
    verificationBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未校验"), QStringLiteral("info"), advancedPanel_);
    verificationBadge_->setObjectName(QStringLiteral("updateVerificationBadge"));
    verificationDetailLabel_ = new QLabel(QStringLiteral("等待选择或下载安装包进行 SHA-256 校验。"), advancedPanel_);
    verificationDetailLabel_->setObjectName(QStringLiteral("updateVerificationDetail"));
    verificationDetailLabel_->setWordWrap(true);
    verificationDetailLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    verificationDetailLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(palette.textSecondary));
    verifyStatusRow->addWidget(verificationBadge_);
    verifyStatusRow->addWidget(verificationDetailLabel_, 1);
    advLayout->addLayout(verifyStatusRow);

    auto *planHeader = new QHBoxLayout;
    planHeader->setSpacing(8);
    auto *planTitle = new QLabel(QStringLiteral("安装与回滚计划"), advancedPanel_);
    planTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1;").arg(palette.textPrimary));
    buildPlanBtn_ = new quesail::ui::PushButton(QStringLiteral("生成安装计划"), advancedPanel_);
    buildPlanBtn_->setObjectName(QStringLiteral("buildUpdateInstallPlanButton"));
    planHeader->addWidget(planTitle);
    planHeader->addStretch();
    planHeader->addWidget(buildPlanBtn_);
    advLayout->addLayout(planHeader);

    installPlanView_ = new QPlainTextEdit(advancedPanel_);
    installPlanView_->setObjectName(QStringLiteral("updateInstallPlanView"));
    installPlanView_->setReadOnly(true);
    installPlanView_->setMinimumHeight(80);
    installPlanView_->setMaximumHeight(110);
    installPlanView_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    installPlanView_->setPlaceholderText(QStringLiteral("完成安装包校验后可查看阶段化安装与回滚步骤。"));
    advLayout->addWidget(installPlanView_);

    contentLayout->addWidget(advancedPanel_);
    advancedPanel_->setVisible(false);

    // Footer
    auto *footer = new QHBoxLayout;
    advancedToggleBtn_ = new quesail::ui::PushButton(QStringLiteral("展开离线更新与高级校验"), this);
    advancedToggleBtn_->setObjectName(QStringLiteral("toggleAdvancedUpdateButton"));
    footer->addWidget(advancedToggleBtn_);
    footer->addStretch();
    closeBtn_ = new quesail::ui::PushButton(QStringLiteral("关闭"), this);
    closeBtn_->setObjectName(QStringLiteral("closeUpdateDialogButton"));
    closeBtn_->setDefault(true);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(channelSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (!lastManifestBytes_.isEmpty())
            applyManifestBytes(lastManifestBytes_, lastManifestSource_);
    });
    connect(checkUpdatesBtn_, &QPushButton::clicked, this, &UpdateDialog::checkRemoteUpdates);
    connect(downloadBtn_, &QPushButton::clicked, this, &UpdateDialog::downloadMatchedArtifact);
    connect(openDownloadPageBtn_, &QPushButton::clicked, this, &UpdateDialog::openDownloadPage);
    connect(openInstallerBtn_, &QPushButton::clicked, this, &UpdateDialog::openVerifiedInstaller);
    connect(advancedToggleBtn_, &QPushButton::clicked, this, &UpdateDialog::toggleAdvancedPanel);
    connect(importManifestBtn_, &QPushButton::clicked, this, &UpdateDialog::importLocalManifest);
    connect(verifyPackageBtn_, &QPushButton::clicked, this, &UpdateDialog::selectAndVerifyPackage);
    connect(buildPlanBtn_, &QPushButton::clicked, this, &UpdateDialog::refreshInstallPlan);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);

    updateSafetyBadge();
    updateActionButtons();
}

UpdateDialog::~UpdateDialog() {
    cancelActiveWork();
    workerPool_.waitForDone();
}

quesail::UpdateChannel UpdateDialog::selectedChannel() const {
    return static_cast<quesail::UpdateChannel>(channelSelect_->currentData().toInt());
}

void UpdateDialog::loadManifestBytes(const QByteArray &bytes, const QString &sourceLabel) {
    applyManifestBytes(bytes, sourceLabel);
}

void UpdateDialog::cleanupActiveDownload(bool removePartFile) {
    if (downloadIdleTimer_) {
        downloadIdleTimer_->stop();
        downloadIdleTimer_->deleteLater();
        downloadIdleTimer_ = nullptr;
    }
    if (downloadFile_) {
        if (downloadFile_->isOpen())
            downloadFile_->close();
        delete downloadFile_;
        downloadFile_ = nullptr;
    }
    if (removePartFile && !downloadPartPath_.isEmpty()) {
        QFile::remove(downloadPartPath_);
    }
    downloadPartPath_.clear();
    downloadFinalPath_.clear();
    downloadedBytes_ = 0;
    downloadExceededLimit_ = false;
    downloadTimedOut_ = false;
}

void UpdateDialog::cancelActiveWork() {
    if (cancel_)
        cancel_->store(true, std::memory_order_relaxed);
    if (activeReply_) {
        QNetworkReply *reply = activeReply_;
        activeReply_ = nullptr;
        reply->abort();
        reply->deleteLater();
    }
    if (activeDownloadReply_) {
        QNetworkReply *reply = activeDownloadReply_;
        activeDownloadReply_ = nullptr;
        reply->abort();
        reply->deleteLater();
    }
    cleanupActiveDownload(true);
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
                                        "border-radius:2px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

void UpdateDialog::updateSafetyBadge() {
    const bool hasDrafts = dirtyTabCount_ > 0;
    const bool hasTasks = activeTaskCount_ > 0;
    if (hasDrafts || hasTasks) {
        const QString msg =
            quesail::trText(QStringLiteral("当前有 %1 个未保存编辑器草稿、%2 个运行中后台任务；为防止数据丢失，安装前请先保存或等待任务结束。"))
                .arg(dirtyTabCount_)
                .arg(activeTaskCount_);
        setBadgeStyle(safetyBadge_, QStringLiteral("安装已阻止"), QStringLiteral("danger"));
        safetyBadge_->setToolTip(msg);
        safetyDetailLabel_->setText(msg);
        safetyWarningBanner_->setVisible(true);
    } else {
        const QString msg =
            QStringLiteral("当前无未保存编辑器草稿且无运行中后台任务，可以安全下载并打开安装包。");
        setBadgeStyle(safetyBadge_, QStringLiteral("工作区就绪"), QStringLiteral("success"));
        safetyBadge_->setToolTip(msg);
        safetyDetailLabel_->setText(msg);
        safetyWarningBanner_->setVisible(false);
    }
}

void UpdateDialog::updateActionButtons() {
    const bool downloading = (activeDownloadReply_ != nullptr);
    const bool hasDownloadUrl =
        checkResult_.matchedArtifact.has_value() &&
        isHttpOrHttpsUrl(QUrl(checkResult_.matchedArtifact->downloadUrl.trimmed()));

    if (downloading) {
        downloadBtn_->setText(QStringLiteral("取消下载"));
        downloadBtn_->setEnabled(true);
    } else {
        downloadBtn_->setText(QStringLiteral("下载并校验"));
        downloadBtn_->setEnabled(hasDownloadUrl);
    }

    const bool canOpenInstaller =
        !downloading &&
        verificationResult_.sha256Valid &&
        !selectedPackagePath_.isEmpty() &&
        QFileInfo::exists(selectedPackagePath_);
    openInstallerBtn_->setEnabled(canOpenInstaller);
    openInstallerBtn_->setProperty("primary", canOpenInstaller);
    if (openInstallerBtn_->style()) {
        openInstallerBtn_->style()->unpolish(openInstallerBtn_);
        openInstallerBtn_->style()->polish(openInstallerBtn_);
    }
}

void UpdateDialog::toggleAdvancedPanel() {
    const bool expand = advancedPanel_->isHidden();
    if (expand) {
        collapsedHeight_ = height();
        advancedPanel_->setVisible(true);
        advancedToggleBtn_->setText(QStringLiteral("收起离线更新与高级校验"));
        scrollContent_->adjustSize();
        const int targetH = collapsedHeight_ + advancedPanel_->sizeHint().height() + 20;
        QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen();
        const int maxH = scr ? static_cast<int>(scr->availableGeometry().height() * 0.88) : 840;
        resize(width(), qMin(targetH, maxH));
        QTimer::singleShot(0, this, [this] {
            if (scrollArea_ && advancedPanel_ && advancedPanel_->isVisible())
                scrollArea_->ensureWidgetVisible(advancedPanel_, 0, 12);
        });
    } else {
        advancedPanel_->setVisible(false);
        advancedToggleBtn_->setText(QStringLiteral("展开离线更新与高级校验"));
        if (collapsedHeight_ >= minimumHeight())
            resize(width(), collapsedHeight_);
    }
}

void UpdateDialog::checkRemoteUpdates() {
    const QString rawUrl = manifestUrlInput_->text().trimmed();
    const QUrl url(rawUrl);
    if (!isHttpOrHttpsUrl(url)) {
        quesail::ui::MessageDialog::warning(this,
                                            QStringLiteral("清单地址无效"),
                                            QStringLiteral("请输入合法的 HTTP 或 HTTPS 更新清单地址。"));
        return;
    }

    cancelActiveWork();
    cancel_ = quesail::cancellation();
    updateActionButtons();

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
            self->checkResult_.error = QStringLiteral("请求更新清单超时，请检查网络连接或展开下方离线工具导入本地清单。");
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
    updateActionButtons();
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
        if (checkResult_.manifest.releaseNotes != fullReleaseNotes_) {
            fullReleaseNotes_ = checkResult_.manifest.releaseNotes;
            summaryReleaseNotes_ = splitReleaseNotesSummary(fullReleaseNotes_);
            showFullReleaseNotes_ = false;
        }
        renderReleaseNotes();
    } else if (!checkResult_.latestVersion.isEmpty()) {
        fullReleaseNotes_.clear();
        summaryReleaseNotes_.clear();
        renderedReleaseNotes_.clear();
        showFullReleaseNotes_ = false;
        if (toggleFullNotesButton_)
            toggleFullNotesButton_->setVisible(false);
        releaseNotesView_->setPlainText(
            quesail::trText(QStringLiteral("版本 %1（%2）未附带发布说明。"))
                .arg(checkResult_.latestVersion, checkResult_.manifest.publishedAtIso));
    } else {
        fullReleaseNotes_.clear();
        summaryReleaseNotes_.clear();
        renderedReleaseNotes_.clear();
        showFullReleaseNotes_ = false;
        if (toggleFullNotesButton_)
            toggleFullNotesButton_->setVisible(false);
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
        if (isHttpOrHttpsUrl(QUrl(art.downloadUrl.trimmed()))) {
            downloadStatusLabel_->setText(
                quesail::trText(QStringLiteral("已匹配 %1 安装包（%2），可点击“下载并校验”直接获取。"))
                    .arg(art.format.toUpper(), formatByteCount(art.byteSize)));
        } else {
            downloadStatusLabel_->setText(QStringLiteral("当前清单未提供直接下载地址，可点击“浏览器下载”。"));
        }
    } else {
        artifactInfoLabel_->setText(QStringLiteral("未匹配当前平台安装包"));
        if (!checkResult_.latestVersion.isEmpty()) {
            downloadStatusLabel_->setText(QStringLiteral("清单中未找到本机平台安装包，可点击“浏览器下载”查看全部构建。"));
        }
    }
    updateActionButtons();
}

void UpdateDialog::renderReleaseNotes() {
    if (!releaseNotesView_)
        return;
    const bool hasDetails =
        !summaryReleaseNotes_.isEmpty() && summaryReleaseNotes_ != fullReleaseNotes_;
    if (toggleFullNotesButton_) {
        toggleFullNotesButton_->setVisible(hasDetails);
        const QString key = showFullReleaseNotes_
                                ? QStringLiteral("收起详细变更")
                                : QStringLiteral("展开完整变更");
        toggleFullNotesButton_->setProperty("i18nKey", key);
        toggleFullNotesButton_->setText(quesail::trText(key));
    }
    const QString targetText =
        (hasDetails && !showFullReleaseNotes_) ? summaryReleaseNotes_ : fullReleaseNotes_;
    if (targetText == renderedReleaseNotes_)
        return;
    renderedReleaseNotes_ = targetText;
    releaseNotesView_->document()->setMarkdown(
        targetText,
        QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub | QTextDocument::MarkdownNoHTML));
    releaseNotesView_->moveCursor(QTextCursor::Start);
}

void UpdateDialog::downloadMatchedArtifact() {
    if (activeDownloadReply_) {
        QNetworkReply *reply = activeDownloadReply_;
        activeDownloadReply_ = nullptr;
        reply->abort();
        reply->deleteLater();
        cleanupActiveDownload(true);
        downloadProgressBar_->setVisible(false);
        downloadStatusLabel_->setText(QStringLiteral("已取消安装包下载。"));
        updateActionButtons();
        return;
    }

    if (!checkResult_.matchedArtifact.has_value())
        return;
    const QUrl url(checkResult_.matchedArtifact->downloadUrl.trimmed());
    if (!isHttpOrHttpsUrl(url)) {
        quesail::ui::MessageDialog::warning(this,
                                            QStringLiteral("下载地址无效"),
                                            QStringLiteral("当前安装包未提供有效的 HTTP 或 HTTPS 下载地址。"));
        return;
    }

    cancelActiveWork();
    cancel_ = quesail::cancellation();

    const QString updateDirPath =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/quesail-updates");
    QDir updateDir(updateDirPath);
    if (!updateDir.exists() && !updateDir.mkpath(QStringLiteral("."))) {
        quesail::ui::MessageDialog::warning(this,
                                            QStringLiteral("无法创建下载目录"),
                                            quesail::trText(QStringLiteral("无法创建临时目录：%1")).arg(updateDirPath));
        return;
    }

    const QString fileName = sanitizeDownloadFileName(url);
    downloadFinalPath_ = updateDir.filePath(fileName);
    downloadPartPath_ = downloadFinalPath_ + QStringLiteral(".part");
    QFile::remove(downloadPartPath_);

    downloadFile_ = new QFile(downloadPartPath_, this);
    if (!downloadFile_->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString err = downloadFile_->errorString();
        cleanupActiveDownload(true);
        downloadStatusLabel_->setText(
            quesail::trText(QStringLiteral("无法写入下载文件：%1")).arg(err));
        updateActionButtons();
        return;
    }

    if (!network_)
        network_ = new QNetworkAccessManager(this);

    downloadedBytes_ = 0;
    downloadExceededLimit_ = false;
    downloadTimedOut_ = false;
    downloadProgressBar_->setRange(0, 0);
    downloadProgressBar_->setVisible(true);
    downloadStatusLabel_->setText(quesail::trText(QStringLiteral("正在下载 %1")).arg(fileName));

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setRawHeader("User-Agent", "Quesail-AutoUpdater");

    QPointer<QNetworkReply> reply = network_->get(request);
    activeDownloadReply_ = reply;
    updateActionButtons();

    QPointer<UpdateDialog> self(this);
    const quesail::Cancellation cancelToken = cancel_;

    downloadIdleTimer_ = new QTimer(this);
    downloadIdleTimer_->setSingleShot(true);
    downloadIdleTimer_->setInterval(kPackageIdleTimeoutMs);
    connect(downloadIdleTimer_, &QTimer::timeout, this, [self, reply] {
        if (!self || !reply || self->activeDownloadReply_ != reply)
            return;
        self->downloadTimedOut_ = true;
        reply->abort();
    });
    downloadIdleTimer_->start();

    connect(reply, &QIODevice::readyRead, this, [self, reply] {
        if (!self || !reply || self->activeDownloadReply_ != reply || !self->downloadFile_)
            return;
        if (self->downloadIdleTimer_)
            self->downloadIdleTimer_->start();
        const QByteArray chunk = reply->readAll();
        if (chunk.isEmpty())
            return;
        if (self->downloadedBytes_ + chunk.size() > kMaxPackageDownloadBytes) {
            self->downloadExceededLimit_ = true;
            reply->abort();
            return;
        }
        self->downloadFile_->write(chunk);
        self->downloadedBytes_ += chunk.size();
    });

    connect(reply, &QNetworkReply::downloadProgress, this, [self, reply, fileName](qint64 received, qint64 total) {
        if (!self || !reply || self->activeDownloadReply_ != reply)
            return;
        if (total > 0) {
            self->downloadProgressBar_->setRange(0, 100);
            const int percent = static_cast<int>(qBound(qint64(0), (received * 100) / total, qint64(100)));
            self->downloadProgressBar_->setValue(percent);
            self->downloadStatusLabel_->setText(
                quesail::trText(QStringLiteral("正在下载 %1（%2 / %3）"))
                    .arg(fileName, formatByteCount(received), formatByteCount(total)));
        } else {
            self->downloadProgressBar_->setRange(0, 0);
            self->downloadStatusLabel_->setText(
                quesail::trText(QStringLiteral("正在下载 %1（已接收 %2）"))
                    .arg(fileName, formatByteCount(received)));
        }
    });

    connect(reply, &QNetworkReply::finished, this, [self, reply, cancelToken, fileName] {
        if (!self)
            return;
        if (self->activeDownloadReply_ != reply) {
            reply->deleteLater();
            return;
        }
        self->activeDownloadReply_ = nullptr;

        const bool timedOut = self->downloadTimedOut_;
        const bool exceededLimit = self->downloadExceededLimit_;
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString netErrText = reply->errorString();
        const QString partPath = self->downloadPartPath_;
        const QString finalPath = self->downloadFinalPath_;

        if (self->downloadFile_ && netErr == QNetworkReply::NoError && !timedOut && !exceededLimit) {
            const QByteArray remaining = reply->readAll();
            if (!remaining.isEmpty()) {
                if (self->downloadedBytes_ + remaining.size() > kMaxPackageDownloadBytes) {
                    self->downloadExceededLimit_ = true;
                } else {
                    self->downloadFile_->write(remaining);
                    self->downloadedBytes_ += remaining.size();
                }
            }
            self->downloadFile_->flush();
        }
        const bool finalExceeded = self->downloadExceededLimit_;
        reply->deleteLater();

        if (cancelToken && cancelToken->load(std::memory_order_relaxed)) {
            self->cleanupActiveDownload(true);
            self->downloadProgressBar_->setVisible(false);
            self->updateActionButtons();
            return;
        }

        if (timedOut || finalExceeded || netErr != QNetworkReply::NoError || (httpStatus != 0 && httpStatus >= 400)) {
            self->cleanupActiveDownload(true);
            self->downloadProgressBar_->setVisible(false);
            if (timedOut) {
                self->downloadStatusLabel_->setText(QStringLiteral("下载超时，请重试或改用浏览器下载。"));
            } else if (finalExceeded) {
                self->downloadStatusLabel_->setText(QStringLiteral("安装包超过 512 MB 限制，已终止下载。"));
            } else {
                self->downloadStatusLabel_->setText(
                    httpStatus
                        ? quesail::trText(QStringLiteral("下载失败（HTTP %1）：%2")).arg(httpStatus).arg(netErrText)
                        : quesail::trText(QStringLiteral("下载失败：%1")).arg(netErrText));
            }
            self->updateActionButtons();
            return;
        }

        self->cleanupActiveDownload(false);
        QFile::remove(finalPath);
        if (!QFile::rename(partPath, finalPath)) {
            QFile::remove(partPath);
            self->downloadProgressBar_->setVisible(false);
            self->downloadStatusLabel_->setText(QStringLiteral("无法保存下载完成的安装包。"));
            self->updateActionButtons();
            return;
        }

        self->downloadProgressBar_->setRange(0, 100);
        self->downloadProgressBar_->setValue(100);
        self->downloadStatusLabel_->setText(
            quesail::trText(QStringLiteral("已下载 %1，正在自动校验 SHA-256")).arg(fileName));
        self->startPackageVerification(finalPath);
    });
}

void UpdateDialog::openDownloadPage() {
    QUrl target(QString::fromLatin1(kDefaultReleasesPageUrl));
    if (checkResult_.matchedArtifact.has_value()) {
        const QUrl artifactUrl(checkResult_.matchedArtifact->downloadUrl.trimmed());
        if (isHttpOrHttpsUrl(artifactUrl))
            target = artifactUrl;
    }
    QDesktopServices::openUrl(target);
}

void UpdateDialog::openVerifiedInstaller() {
    if (dirtyTabCount_ > 0 || activeTaskCount_ > 0) {
        quesail::ui::MessageDialog::warning(
            this,
            QStringLiteral("暂无法打开安装包"),
            quesail::trText(QStringLiteral("当前仍有 %1 个未保存编辑器草稿、%2 个运行中后台任务，请先保存或等待任务完成后再安装。"))
                .arg(dirtyTabCount_)
                .arg(activeTaskCount_));
        return;
    }
    if (!verificationResult_.sha256Valid || selectedPackagePath_.isEmpty() || !QFileInfo::exists(selectedPackagePath_)) {
        quesail::ui::MessageDialog::warning(
            this,
            QStringLiteral("安装包尚未校验"),
            QStringLiteral("请先下载或选择本地安装包，并等待 SHA-256 校验通过后再打开。"));
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(selectedPackagePath_));
}

void UpdateDialog::selectAndVerifyPackage() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择安装包文件"), quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("安装包与归档 (*.*)"));
    if (path.isEmpty())
        return;
    startPackageVerification(path);
}

void UpdateDialog::startPackageVerification(const QString &path) {
    selectedPackagePath_ = path;
    packagePathInput_->setText(path);

    const QString expectedSha = expectedSha256Input_->text().trimmed();
    const QString signatureHex = expectedSignatureInput_->text().trimmed();

    cancelActiveWork();
    cancel_ = quesail::cancellation();

    verifyPackageBtn_->setEnabled(false);
    updateVerificationBadge(true);
    updateActionButtons();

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
                self->downloadProgressBar_->setVisible(false);
                self->updateVerificationBadge(false);
                self->refreshInstallPlan();
                self->updateActionButtons();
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
        downloadStatusLabel_->setText(
            allGood
                ? QStringLiteral("安装包已通过校验，可点击“打开安装包”继续安装。")
                : QStringLiteral("SHA-256 已匹配，但签名格式异常；建议展开离线工具核对后再安装。"));
    } else {
        setBadgeStyle(verificationBadge_, QStringLiteral("校验失败"), QStringLiteral("danger"));
        const QString err = verificationResult_.error.isEmpty()
                                ? QStringLiteral("SHA-256 校验未通过。")
                                : verificationResult_.error;
        verificationDetailLabel_->setText(err);
        downloadStatusLabel_->setText(err);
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
