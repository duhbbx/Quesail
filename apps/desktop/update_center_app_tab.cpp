// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "update_center_app_tab.hpp"
#include "components.hpp"
#include "preferences_widgets.hpp"
#include "quesail/i18n.hpp"

#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QUrl>
#include <QVBoxLayout>

namespace {

QString formatSizeHuman(qint64 bytes) {
    if (bytes <= 0)
        return {};
    double value = double(bytes);
    const char *units[] = {"B", "KB", "MB", "GB"};
    int unit = 0;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    if (unit == 0)
        return QStringLiteral("%1 B").arg(bytes);
    return QStringLiteral("%1 %2").arg(QString::number(value, 'f', 1), QLatin1String(units[unit]));
}

QString installModeLabel(quesail::AppInstallMode mode) {
    switch (mode) {
    case quesail::AppInstallMode::MacAppBundle: return quesail::trText(QStringLiteral("macOS 应用包原地替换"));
    case quesail::AppInstallMode::WindowsInstaller: return quesail::trText(QStringLiteral("Windows 安装器静默覆盖"));
    case quesail::AppInstallMode::SystemPackage: return quesail::trText(QStringLiteral("系统包管理器升级"));
    case quesail::AppInstallMode::Portable: return quesail::trText(QStringLiteral("绿色便携版原地替换"));
    }
    return quesail::trText(QStringLiteral("绿色便携版原地替换"));
}

} // namespace

UpdateCenterAppTab::UpdateCenterAppTab(quesail::UpdateService *service,
                                       int dirtyTabCount,
                                       int activeTaskCount,
                                       QWidget *parent)
    : QWidget(parent),
      service_(service),
      dirtyTabCount_(dirtyTabCount),
      activeTaskCount_(activeTaskCount) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(12);

    // Header row
    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(8);
    auto *titleCol = new QVBoxLayout;
    titleCol->setSpacing(2);
    titleLabel_ = new QLabel(quesail::trText(QStringLiteral("Quesail 桌面端")), this);
    titleLabel_->setObjectName(QStringLiteral("updateAppTitle"));
    subtitleLabel_ = new QLabel(quesail::trText(QStringLiteral("后台自动静默下载更新包并校验完整性，点击即可完成更新。")), this);
    subtitleLabel_->setObjectName(QStringLiteral("updateAppSubtitle"));
    subtitleLabel_->setWordWrap(true);
    titleCol->addWidget(titleLabel_);
    titleCol->addWidget(subtitleLabel_);
    headerRow->addLayout(titleCol, 1);

    checkBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("检查更新")), this);
    checkBtn_->setObjectName(QStringLiteral("updateCenterAppCheckBtn"));
    openPageBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("打开发布页")), this);
    openPageBtn_->setObjectName(QStringLiteral("updateCenterAppOpenPageBtn"));
    headerRow->addWidget(checkBtn_);
    headerRow->addWidget(openPageBtn_);
    root->addLayout(headerRow);

    // Version & readiness card
    versionCard_ = new QFrame(this);
    versionCard_->setObjectName(QStringLiteral("updateAppVersionCard"));
    auto *cardLayout = new QVBoxLayout(versionCard_);
    cardLayout->setContentsMargins(16, 14, 16, 14);
    cardLayout->setSpacing(10);

    auto *topRow = new QHBoxLayout;
    topRow->setSpacing(10);
    statusBadge_ = new QLabel(versionCard_);
    statusBadge_->setObjectName(QStringLiteral("updateAppStatusBadge"));
    hostInfoLabel_ = new QLabel(versionCard_);
    hostInfoLabel_->setObjectName(QStringLiteral("updateAppHostInfo"));
    hostInfoLabel_->setProperty("i18nSkip", true);
    topRow->addWidget(statusBadge_);
    topRow->addWidget(hostInfoLabel_, 1);
    primaryBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("立即更新")), versionCard_);
    primaryBtn_->setObjectName(QStringLiteral("updateAppPrimaryBtn"));
    primaryBtn_->setProperty("primary", true);
    topRow->addWidget(primaryBtn_);
    cardLayout->addLayout(topRow);

    artifactLabel_ = new QLabel(versionCard_);
    artifactLabel_->setObjectName(QStringLiteral("updateAppArtifact"));
    artifactLabel_->setWordWrap(true);
    artifactLabel_->setProperty("i18nSkip", true);
    cardLayout->addWidget(artifactLabel_);

    progressBar_ = new QProgressBar(versionCard_);
    progressBar_->setObjectName(QStringLiteral("updateAppProgressBar"));
    progressBar_->setRange(0, 100);
    progressBar_->setTextVisible(false);
    progressBar_->setFixedHeight(4);
    progressBar_->hide();
    cardLayout->addWidget(progressBar_);

    progressLabel_ = new QLabel(versionCard_);
    progressLabel_->setObjectName(QStringLiteral("updateAppProgressLabel"));
    progressLabel_->hide();
    cardLayout->addWidget(progressLabel_);

    root->addWidget(versionCard_);

    // Workspace safety banner
    safetyCard_ = new QFrame(this);
    safetyCard_->setObjectName(QStringLiteral("updateAppSafetyCard"));
    auto *safetyLayout = new QHBoxLayout(safetyCard_);
    safetyLayout->setContentsMargins(14, 10, 14, 10);
    safetyLabel_ = new QLabel(safetyCard_);
    safetyLabel_->setWordWrap(true);
    safetyLayout->addWidget(safetyLabel_, 1);
    root->addWidget(safetyCard_);

    // Settings row: channel + auto silent download
    auto *prefsCard = new QFrame(this);
    prefsCard->setObjectName(QStringLiteral("updateAppPrefsCard"));
    auto *prefsLayout = new QVBoxLayout(prefsCard);
    prefsLayout->setContentsMargins(16, 12, 16, 12);
    prefsLayout->setSpacing(10);

    auto *channelRow = new QHBoxLayout;
    auto *channelLbl = new QLabel(quesail::trText(QStringLiteral("更新通道")), prefsCard);
    channelSelect_ = new quesail::ui::Select;
    channelSelect_->addItem(quesail::trText(QStringLiteral("稳定版")), int(quesail::UpdateChannel::Stable));
    channelSelect_->addItem(quesail::trText(QStringLiteral("测试版")), int(quesail::UpdateChannel::Beta));
    channelRow->addWidget(channelLbl);
    channelRow->addStretch(1);
    channelRow->addWidget(channelSelect_);
    prefsLayout->addLayout(channelRow);

    autoSilentSwitch_ = new quesail::ui::PreferenceSwitch(quesail::trText(QStringLiteral("后台自动静默下载更新包")));
    autoSilentSwitch_->setObjectName(QStringLiteral("updateAutoSilentSwitch"));
    prefsLayout->addWidget(autoSilentSwitch_);
    root->addWidget(prefsCard);

    // Offline verification entry
    auto *footerRow = new QHBoxLayout;
    footerRow->addStretch(1);
    offlineBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("离线更新与手动校验")), this);
    offlineBtn_->setObjectName(QStringLiteral("updateCenterOfflineBtn"));
    footerRow->addWidget(offlineBtn_);
    root->addLayout(footerRow);
    root->addStretch(1);

    connect(checkBtn_, &QPushButton::clicked, this, &UpdateCenterAppTab::checkRequested);
    connect(openPageBtn_, &QPushButton::clicked, this, &UpdateCenterAppTab::openDownloadPageRequested);
    connect(offlineBtn_, &QPushButton::clicked, this, &UpdateCenterAppTab::openOfflineVerifierRequested);
    connect(primaryBtn_, &QPushButton::clicked, this, [this] {
        if (!service_)
            return;
        const auto &app = service_->appItem();
        if (app.state == quesail::UpdateItemState::ReadyToApply && !app.stagedPath.isEmpty())
            emit restartAndUpdateRequested(app.stagedPath);
        else if (app.state == quesail::UpdateItemState::Downloading)
            service_->cancelDownload(app.id);
        else if (app.state == quesail::UpdateItemState::Available || app.state == quesail::UpdateItemState::Failed)
            service_->downloadItem(app.id);
        else
            emit checkRequested();
    });
    connect(channelSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (!service_ || idx < 0)
            return;
        const auto ch = static_cast<quesail::UpdateChannel>(channelSelect_->itemData(idx).toInt());
        service_->setChannel(ch);
    });
    connect(autoSilentSwitch_, &QCheckBox::toggled, this, [this](bool checked) {
        if (service_)
            service_->setAutoSilentDownload(checked);
    });

    applyTheme();
    refresh();
}

void UpdateCenterAppTab::refresh() {
    if (!service_)
        return;
    const auto &item = service_->appItem();

    {
        QSignalBlocker b1(channelSelect_);
        channelSelect_->setCurrentIndex(service_->channel() == quesail::UpdateChannel::Beta ? 1 : 0);
        QSignalBlocker b2(autoSilentSwitch_);
        autoSilentSwitch_->setChecked(service_->autoSilentDownload());
    }

    QString hostText = QStringLiteral("%1 · %2").arg(service_->platform(), service_->arch());
    if (!service_->linuxGlibcVersion().isEmpty())
        hostText += QStringLiteral(" · glibc %1").arg(service_->linuxGlibcVersion());
    hostText += QStringLiteral(" · ") + installModeLabel(service_->installMode());
    hostInfoLabel_->setText(hostText);

    const QString fileName = QUrl(item.downloadUrl).fileName();
    if (!fileName.isEmpty()) {
        QString detail = QStringLiteral("%1 → %2 · %3")
                             .arg(item.currentVersion, item.latestVersion, fileName);
        if (item.byteSize > 0)
            detail += QStringLiteral(" (%1)").arg(formatSizeHuman(item.byteSize));
        artifactLabel_->setText(detail);
        artifactLabel_->show();
    } else {
        artifactLabel_->setText(quesail::trText(QString("当前版本：%1")).arg(item.currentVersion));
        artifactLabel_->show();
    }

    using S = quesail::UpdateItemState;
    progressBar_->hide();
    progressLabel_->hide();
    progressLabel_->setProperty("isError", false);
    primaryBtn_->setEnabled(true);
    checkBtn_->setEnabled(!service_->isChecking());

    if (item.state == S::ReadyToApply) {
        statusBadge_->setText(quesail::trText(QString("已就绪 %1")).arg(item.latestVersion));
        statusBadge_->setProperty("stateKind", QStringLiteral("ready"));
        primaryBtn_->setText(quesail::trText(QStringLiteral("立即重启并更新")));
    } else if (item.state == S::Downloading) {
        statusBadge_->setText(quesail::trText(QStringLiteral("后台下载中")));
        statusBadge_->setProperty("stateKind", QStringLiteral("info"));
        primaryBtn_->setText(quesail::trText(QStringLiteral("取消下载")));
        const qint64 total = item.totalBytes > 0 ? item.totalBytes : item.byteSize;
        if (total > 0) {
            progressBar_->setRange(0, 100);
            progressBar_->setValue(qBound(0, int((item.downloadedBytes * 100) / total), 100));
            progressLabel_->setText(quesail::trText(QString("已静默下载 %1 / %2"))
                                        .arg(formatSizeHuman(item.downloadedBytes), formatSizeHuman(total)));
        } else {
            progressBar_->setRange(0, 0);
            progressLabel_->setText(quesail::trText(QString("已静默下载 %1")).arg(formatSizeHuman(item.downloadedBytes)));
        }
        progressBar_->show();
        progressLabel_->show();
    } else if (item.state == S::Verifying) {
        statusBadge_->setText(quesail::trText(QStringLiteral("正在校验")));
        statusBadge_->setProperty("stateKind", QStringLiteral("info"));
        primaryBtn_->setText(quesail::trText(QStringLiteral("校验中")));
        primaryBtn_->setEnabled(false);
    } else if (item.state == S::Available) {
        statusBadge_->setText(quesail::trText(QString("发现新版本 %1")).arg(item.latestVersion));
        statusBadge_->setProperty("stateKind", QStringLiteral("warn"));
        primaryBtn_->setText(quesail::trText(QStringLiteral("下载更新")));
    } else if (item.state == S::Failed) {
        statusBadge_->setText(quesail::trText(QStringLiteral("更新失败")));
        statusBadge_->setProperty("stateKind", QStringLiteral("error"));
        primaryBtn_->setText(quesail::trText(QStringLiteral("重试下载")));
        if (!item.errorMessage.isEmpty()) {
            progressLabel_->setText(item.errorMessage);
            progressLabel_->setProperty("isError", true);
            progressLabel_->show();
        }
    } else {
        statusBadge_->setText(quesail::trText(QStringLiteral("已是最新")));
        statusBadge_->setProperty("stateKind", QStringLiteral("ok"));
        primaryBtn_->setText(quesail::trText(QStringLiteral("检查更新")));
    }

    if (dirtyTabCount_ > 0 || activeTaskCount_ > 0) {
        safetyLabel_->setText(
            quesail::trText(QString("当前有 %1 个未保存标签页、%2 个运行中任务；重启更新前会自动保存查询现场。"))
                .arg(dirtyTabCount_).arg(activeTaskCount_));
        safetyCard_->show();
    } else {
        safetyCard_->hide();
    }

    applyTheme();
}

void UpdateCenterAppTab::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString kind = statusBadge_->property("stateKind").toString();
    QString badgeBg = c.bgSubtle;
    QString badgeFg = c.textSecondary;
    if (kind == QLatin1String("ready") || kind == QLatin1String("ok")) {
        badgeBg = c.badgeDevBg;
        badgeFg = c.badgeDevFg;
    } else if (kind == QLatin1String("warn")) {
        badgeBg = c.badgeStagingBg;
        badgeFg = c.badgeStagingFg;
    } else if (kind == QLatin1String("error")) {
        badgeBg = c.badgeProdBg;
        badgeFg = c.badgeProdFg;
    } else if (kind == QLatin1String("info")) {
        badgeBg = c.accentSoft;
        badgeFg = c.accent;
    }

    const bool isError = progressLabel_->property("isError").toBool();
    setStyleSheet(QStringLiteral(
        "QLabel#updateAppTitle { font-size: 15px; font-weight: 700; color: %1; }"
        "QLabel#updateAppSubtitle, QLabel#updateAppHostInfo, QLabel#updateAppArtifact { font-size: 12px; color: %8; }"
        "QFrame#updateAppVersionCard, QFrame#updateAppPrefsCard { background: %2; border: 1px solid %3; border-radius: 8px; }"
        "QFrame#updateAppSafetyCard { background: %4; border: 1px solid %5; border-radius: 8px; }"
        "QLabel#updateAppStatusBadge { background: %6; color: %7; border-radius: 10px; padding: 3px 10px; font-size: 12px; font-weight: 600; }"
        "QLabel#updateAppProgressLabel { color: %11; font-size: 12px; }"
        "QProgressBar#updateAppProgressBar { background: %9; border: none; border-radius: 2px; min-height: 4px; max-height: 4px; }"
        "QProgressBar#updateAppProgressBar::chunk { background: %10; border-radius: 2px; }")
                      .arg(c.textPrimary, c.bgSurface, c.borderSubtle, c.badgeStagingBg, c.warning,
                           badgeBg, badgeFg, c.textSecondary, c.bgSubtle, c.accent,
                           isError ? c.danger : c.textSecondary));
}
