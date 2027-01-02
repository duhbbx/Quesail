// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "about_settings_page.hpp"
#include "unclean_exit_banner.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "preferences_widgets.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/i18n.hpp"
#include "quesail/version.hpp"
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QSaveFile>
#include <QSysInfo>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace {

using Icon = quesail::ui::QuickActionIcon;

constexpr qint64 kMaxSettingsBundleBytes = 512 * 1024;
constexpr auto kProjectRepoUrl = "https://github.com/duhbbx/Quesail";
constexpr auto kProjectDocsUrl = "https://github.com/duhbbx/Quesail/tree/main/docs";
constexpr auto kProjectReleasesUrl = "https://github.com/duhbbx/Quesail/releases";
constexpr auto kProjectIssuesUrl = "https://github.com/duhbbx/Quesail/issues";

struct SupportInfoSnapshot {
    QString version;
    QString qtVersion;
    QString runtime;
    QString os;
    QString arch;
};

SupportInfoSnapshot collectSupportInfo() {
    SupportInfoSnapshot info;
    info.version = QCoreApplication::applicationVersion();
    if (info.version.isEmpty())
        info.version = quesail::versionString();
    if (!info.version.startsWith(QLatin1Char('v')))
        info.version.prepend(QLatin1Char('v'));
    info.qtVersion = QString::fromLatin1(qVersion());
    info.runtime = quesail::trText(QStringLiteral("桌面端"));
    info.os = QSysInfo::prettyProductName();
#ifdef Q_OS_MACOS
    const QString prodVer = QSysInfo::productVersion();
    if (!prodVer.isEmpty() && prodVer != QLatin1String("unknown"))
        info.os = QStringLiteral("macOS ") + prodVer;
#endif
    info.arch = QSysInfo::currentCpuArchitecture();
    if (info.arch == QLatin1String("arm64"))
        info.arch = QStringLiteral("aarch64");
    return info;
}

QString formatSupportInfoClipboard(const SupportInfoSnapshot &info) {
    return QStringLiteral(
               "Quesail Version: %1\n"
               "Qt Version: %2\n"
               "Runtime: Desktop\n"
               "Operating System: %3\n"
               "Architecture: %4")
        .arg(info.version, info.qtVersion, info.os, info.arch);
}

QString formatByteSize(qint64 bytes) {
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1));
    return QStringLiteral("%1 MB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 2));
}

QPushButton *makeCardButton(const QString &text, const char *objectName,
                            Icon icon, QWidget *parent, bool withIcon = true) {
    auto *btn = new QPushButton(parent);
    btn->setObjectName(QString::fromLatin1(objectName));
    btn->setProperty("aboutCardBtn", true);
    btn->setText(quesail::trText(text));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setAutoDefault(false);
    btn->setDefault(false);
    if (withIcon) {
        btn->setIcon(quesail::ui::quickActionIcon(icon, false));
        btn->setIconSize(QSize(14, 14));
    }
    return btn;
}

void showTimedFeedback(QLabel *label, QTimer *timer, const QString &message) {
    if (!label || !timer)
        return;
    label->setText(message);
    label->show();
    timer->start();
}

QFrame *makeInfoTile(const QString &labelText, const QString &valueText,
                     const char *valueObjectName, bool skipI18n, QWidget *parent) {
    auto *tile = new QFrame(parent);
    tile->setObjectName(QStringLiteral("aboutInfoTile"));
    auto *lay = new QVBoxLayout(tile);
    lay->setContentsMargins(12, 10, 12, 10);
    lay->setSpacing(4);
    auto *lbl = new QLabel(quesail::trText(labelText), tile);
    lbl->setObjectName(QStringLiteral("aboutTileLabel"));
    auto *val = new QLabel(valueText, tile);
    val->setObjectName(QString::fromLatin1(valueObjectName));
    val->setProperty("aboutTileValueRole", true);
    val->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (skipI18n)
        val->setProperty("i18nSkip", true);
    lay->addWidget(lbl);
    lay->addWidget(val);
    return tile;
}

class ResourceLinkCard final : public QFrame {
public:
    ResourceLinkCard(const char *objectName, Icon icon, const QString &title,
                     const QString &subtitle, const QString &url, QWidget *parent)
        : QFrame(parent), url_(url) {
        setObjectName(QString::fromLatin1(objectName));
        setProperty("aboutResourceCard", true);
        setAttribute(Qt::WA_StyledBackground);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setMinimumHeight(74);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        setToolTip(url);
        setAccessibleName(quesail::trText(title));

        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(16, 14, 16, 14);
        lay->setSpacing(6);

        auto *top = new QHBoxLayout;
        top->setContentsMargins(0, 0, 0, 0);
        top->setSpacing(8);
        auto *iconLabel = new QLabel(this);
        iconLabel->setPixmap(quesail::ui::quickActionIcon(icon, false).pixmap(18, 18));
        iconLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto *titleLabel = new QLabel(quesail::trText(title), this);
        titleLabel->setObjectName(QStringLiteral("aboutResourceTitle"));
        titleLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto *arrowLabel = new QLabel(QStringLiteral("\u2197"), this);
        arrowLabel->setObjectName(QStringLiteral("aboutResourceArrow"));
        arrowLabel->setProperty("i18nSkip", true);
        arrowLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
        top->addWidget(iconLabel, 0, Qt::AlignVCenter);
        top->addWidget(titleLabel, 1, Qt::AlignVCenter);
        top->addWidget(arrowLabel, 0, Qt::AlignVCenter);

        auto *urlLabel = new QLabel(subtitle, this);
        urlLabel->setObjectName(QStringLiteral("aboutResourceUrl"));
        urlLabel->setProperty("i18nSkip", true);
        urlLabel->setAttribute(Qt::WA_TransparentForMouseEvents);

        lay->addLayout(top);
        lay->addWidget(urlLabel);
    }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && rect().contains(event->pos()))
            QDesktopServices::openUrl(QUrl(url_));
        QFrame::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space) {
            QDesktopServices::openUrl(QUrl(url_));
            event->accept();
            return;
        }
        QFrame::keyPressEvent(event);
    }

private:
    QString url_;
};

QFrame *makeResourceCard(const char *objectName, Icon icon,
                         const QString &title, const QString &subtitle,
                         const QString &url, QWidget *parent) {
    return new ResourceLinkCard(objectName, icon, title, subtitle, url, parent);
}

} // namespace

AboutSettingsPageHandle createAboutSettingsPage(const AboutSettingsHooks &hooks) {
    AboutSettingsPageHandle handle;
    auto *page = new QWidget;
    page->setObjectName(QStringLiteral("settingsPage"));
    auto *root = new QVBoxLayout(page);
    root->setContentsMargins(2, 4, 10, 14);
    root->setSpacing(14);

    const auto ensureLoggerConfigured = [dataDir = hooks.dataDirectory] {
        if (quesail::activeLogFilePath().isEmpty() && !dataDir.isEmpty())
            quesail::configureAppLogger(QDir(dataDir).filePath(QStringLiteral("logs")));
    };

    // 1. 支持信息卡片
    auto *supportCard = new QFrame(page);
    supportCard->setObjectName(QStringLiteral("aboutInfoCard"));
    supportCard->setProperty("preferenceTitle", QStringLiteral("支持信息"));
    supportCard->setProperty("preferenceDetail",
                             QStringLiteral("Quesail 版本 运行环境 操作系统 系统架构 复制支持信息 关于我们 about version system info"));
    auto *supportLay = new QVBoxLayout(supportCard);
    supportLay->setContentsMargins(18, 16, 18, 16);
    supportLay->setSpacing(14);

    auto *supportHeader = new QHBoxLayout;
    supportHeader->setSpacing(12);
    auto *supportText = new QVBoxLayout;
    supportText->setSpacing(3);
    auto *supportTitle = new QLabel(quesail::trText(QStringLiteral("支持信息")), supportCard);
    supportTitle->setObjectName(QStringLiteral("aboutCardTitle"));
    auto *supportDesc = new QLabel(quesail::trText(QStringLiteral("提交 Issue 或寻求帮助时，可复制这些环境信息。")), supportCard);
    supportDesc->setObjectName(QStringLiteral("aboutCardDesc"));
    supportDesc->setWordWrap(true);
    supportText->addWidget(supportTitle);
    supportText->addWidget(supportDesc);

    auto *supportFeedback = new QLabel(supportCard);
    supportFeedback->setObjectName(QStringLiteral("aboutSupportFeedback"));
    supportFeedback->hide();
    auto *supportTimer = new QTimer(supportCard);
    supportTimer->setSingleShot(true);
    supportTimer->setInterval(3000);
    QObject::connect(supportTimer, &QTimer::timeout, supportFeedback, [supportFeedback] {
        supportFeedback->clear();
        supportFeedback->hide();
    });

    auto *copySupportBtn = makeCardButton(QStringLiteral("复制支持信息"), "aboutCopySupportInfo",
                                          Icon::Copy, supportCard);
    supportHeader->addLayout(supportText, 1);
    supportHeader->addWidget(supportFeedback, 0, Qt::AlignVCenter);
    supportHeader->addWidget(copySupportBtn, 0, Qt::AlignVCenter);
    supportLay->addLayout(supportHeader);

    const SupportInfoSnapshot info = collectSupportInfo();
    auto *tilesRow = new QHBoxLayout;
    tilesRow->setSpacing(10);
    tilesRow->addWidget(makeInfoTile(QStringLiteral("Quesail 版本"), info.version, "aboutVersionValue", true, supportCard), 1);
    tilesRow->addWidget(makeInfoTile(QStringLiteral("运行环境"), info.runtime, "aboutRuntimeValue", false, supportCard), 1);
    tilesRow->addWidget(makeInfoTile(QStringLiteral("操作系统"), info.os, "aboutOsValue", true, supportCard), 1);
    tilesRow->addWidget(makeInfoTile(QStringLiteral("系统架构"), info.arch, "aboutArchValue", true, supportCard), 1);
    supportLay->addLayout(tilesRow);

    QObject::connect(copySupportBtn, &QPushButton::clicked, supportCard,
                     [supportFeedback, supportTimer] {
                         QApplication::clipboard()->setText(formatSupportInfoClipboard(collectSupportInfo()));
                         showTimedFeedback(supportFeedback, supportTimer,
                                           quesail::trText(QStringLiteral("已复制支持信息")));
                     });
    supportCard->setFocusProxy(copySupportBtn);
    root->addWidget(supportCard);

    // 2. 配置导入与导出卡片
    auto *configCard = new QFrame(page);
    configCard->setObjectName(QStringLiteral("aboutActionCard"));
    configCard->setProperty("preferenceTitle", QStringLiteral("配置导入与导出"));
    configCard->setProperty("preferenceDetail",
                            QStringLiteral("导出 导入 配置备份 恢复配置 JSON export import settings backup"));
    auto *configOuter = new QVBoxLayout(configCard);
    configOuter->setContentsMargins(18, 16, 18, 16);
    configOuter->setSpacing(8);

    auto *configRow = new QHBoxLayout;
    configRow->setSpacing(12);
    auto *configText = new QVBoxLayout;
    configText->setSpacing(3);
    auto *configTitle = new QLabel(quesail::trText(QStringLiteral("配置导入与导出")), configCard);
    configTitle->setObjectName(QStringLiteral("aboutCardTitle"));
    auto *configDesc = new QLabel(quesail::trText(QStringLiteral("导出应用设置到文件进行配置备份，或从备份文件恢复配置。")), configCard);
    configDesc->setObjectName(QStringLiteral("aboutCardDesc"));
    configDesc->setWordWrap(true);
    configText->addWidget(configTitle);
    configText->addWidget(configDesc);

    auto *exportBtn = makeCardButton(QStringLiteral("导出"), "aboutExportSettings", Icon::Export, configCard);
    auto *importBtn = makeCardButton(QStringLiteral("导入"), "aboutImportSettings", Icon::Import, configCard);
    configRow->addLayout(configText, 1);
    configRow->addWidget(exportBtn, 0, Qt::AlignVCenter);
    configRow->addWidget(importBtn, 0, Qt::AlignVCenter);
    configOuter->addLayout(configRow);

    auto *configFeedback = new QLabel(configCard);
    configFeedback->setObjectName(QStringLiteral("aboutConfigFeedback"));
    configFeedback->hide();
    configOuter->addWidget(configFeedback);
    auto *configTimer = new QTimer(configCard);
    configTimer->setSingleShot(true);
    configTimer->setInterval(3500);
    QObject::connect(configTimer, &QTimer::timeout, configFeedback, [configFeedback] {
        configFeedback->clear();
        configFeedback->hide();
    });

    QObject::connect(exportBtn, &QPushButton::clicked, configCard,
                     [configCard, configFeedback, configTimer, getSettings = hooks.currentSettings] {
                         if (!getSettings)
                             return;
                         const QString defaultName = QStringLiteral("quesail-settings-%1.json")
                                                         .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
                         const QString initialPath = QDir(quesail::ui::defaultOpenDirectory(configCard)).filePath(defaultName);
                         const QString path = QFileDialog::getSaveFileName(
                             configCard, quesail::trText(QStringLiteral("导出应用配置")),
                             initialPath, quesail::trText(QStringLiteral("JSON 配置文件 (*.json)")));
                         if (path.isEmpty())
                             return;
                         const QByteArray payload = exportSanitizedSettingsBundle(getSettings());
                         QSaveFile file(path);
                         if (!file.open(QIODevice::WriteOnly) || file.write(payload) != payload.size() || !file.commit()) {
                             quesail::ui::MessageDialog::warning(
                                 configCard, quesail::trText(QStringLiteral("导出配置失败")),
                                 file.errorString().isEmpty()
                                     ? quesail::trText(QStringLiteral("无法写入目标文件。"))
                                     : file.errorString());
                             return;
                         }
                         showTimedFeedback(configFeedback, configTimer,
                                           quesail::trText(QStringLiteral("已导出配置备份")));
                     });

    QObject::connect(importBtn, &QPushButton::clicked, configCard,
                     [configCard, configFeedback, configTimer,
                      getSettings = hooks.currentSettings, onImported = hooks.onSettingsImported] {
                         if (!getSettings || !onImported)
                             return;
                         const QString path = QFileDialog::getOpenFileName(
                             configCard, quesail::trText(QStringLiteral("导入应用配置")),
                             quesail::ui::defaultOpenDirectory(configCard),
                             quesail::trText(QStringLiteral("JSON 配置文件 (*.json)")));
                         if (path.isEmpty())
                             return;
                         QFile file(path);
                         if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxSettingsBundleBytes) {
                             quesail::ui::MessageDialog::warning(
                                 configCard, quesail::trText(QStringLiteral("导入配置失败")),
                                 quesail::trText(QStringLiteral("无法读取配置文件或文件超过 512 KiB。")));
                             return;
                         }
                         const QByteArray bytes = file.read(kMaxSettingsBundleBytes + 1);
                         if (bytes.size() > kMaxSettingsBundleBytes || file.error() != QFileDevice::NoError) {
                             quesail::ui::MessageDialog::warning(
                                 configCard, quesail::trText(QStringLiteral("导入配置失败")),
                                 quesail::trText(QStringLiteral("配置文件读取不完整。")));
                             return;
                         }
                         ApplicationSettings next = getSettings();
                         QString err;
                         if (!importSanitizedSettingsBundle(bytes, next, &err)) {
                             quesail::ui::MessageDialog::warning(
                                 configCard, quesail::trText(QStringLiteral("导入配置失败")),
                                 err.isEmpty() ? quesail::trText(QStringLiteral("配置文件格式无效。")) : err);
                             return;
                         }
                         onImported(next);
                         showTimedFeedback(configFeedback, configTimer,
                                           quesail::trText(QStringLiteral("已导入配置并应用")));
                     });
    configCard->setFocusProxy(exportBtn);
    root->addWidget(configCard);

    // 3. 调试日志卡片
    auto *logCard = new QFrame(page);
    logCard->setObjectName(QStringLiteral("aboutActionCard"));
    logCard->setProperty("preferenceTitle", QStringLiteral("启用调试日志"));
    logCard->setProperty("preferenceDetail",
                         QStringLiteral("调试日志 诊断日志 清空日志 复制日志 下载日志 debug log diagnostics"));
    auto *logOuter = new QVBoxLayout(logCard);
    logOuter->setContentsMargins(18, 16, 18, 14);
    logOuter->setSpacing(12);

    auto *logHeader = new QHBoxLayout;
    logHeader->setSpacing(12);
    auto *logText = new QVBoxLayout;
    logText->setSpacing(3);
    auto *logTitle = new QLabel(quesail::trText(QStringLiteral("启用调试日志")), logCard);
    logTitle->setObjectName(QStringLiteral("aboutCardTitle"));
    auto *logDesc = new QLabel(quesail::trText(QStringLiteral("开启后在本机记录更详细的用户侧诊断日志，反馈问题时可临时开启；默认关闭。")), logCard);
    logDesc->setObjectName(QStringLiteral("aboutCardDesc"));
    logDesc->setWordWrap(true);
    logText->addWidget(logTitle);
    logText->addWidget(logDesc);

    auto *debugSwitch = new quesail::ui::PreferenceSwitch;
    debugSwitch->setObjectName(QStringLiteral("settingsDebugLogEnabled"));
    debugSwitch->setAccessibleName(quesail::trText(QStringLiteral("启用调试日志")));
    logHeader->addLayout(logText, 1);
    logHeader->addWidget(debugSwitch, 0, Qt::AlignVCenter);
    logOuter->addLayout(logHeader);

    auto *logDivider = new QFrame(logCard);
    logDivider->setObjectName(QStringLiteral("aboutCardDivider"));
    logDivider->setFixedHeight(1);
    logOuter->addWidget(logDivider);

    auto *logFooter = new QHBoxLayout;
    logFooter->setSpacing(8);
    auto *logStatus = new QLabel(logCard);
    logStatus->setObjectName(QStringLiteral("aboutLogStatus"));
    auto *clearLogBtn = makeCardButton(QStringLiteral("清空日志"), "aboutClearLogs", Icon::Erase, logCard, false);
    auto *copyLogBtn = makeCardButton(QStringLiteral("复制日志"), "aboutCopyLogs", Icon::Copy, logCard, false);
    auto *downloadLogBtn = makeCardButton(QStringLiteral("下载日志"), "aboutDownloadLogs", Icon::SaveAs, logCard, false);
    auto *exportBundleBtn = makeCardButton(QStringLiteral("导出诊断包"), "aboutExportDiagnosticBundle", Icon::Export, logCard, false);
    logFooter->addWidget(logStatus, 1, Qt::AlignVCenter);
    logFooter->addWidget(clearLogBtn, 0, Qt::AlignVCenter);
    logFooter->addWidget(copyLogBtn, 0, Qt::AlignVCenter);
    logFooter->addWidget(downloadLogBtn, 0, Qt::AlignVCenter);
    logFooter->addWidget(exportBundleBtn, 0, Qt::AlignVCenter);
    logOuter->addLayout(logFooter);
    QObject::connect(exportBundleBtn, &QPushButton::clicked, logCard,
                     [logCard, logStatus, dataDir = hooks.dataDirectory] {
                         if (quesail::ui::exportDiagnosticBundleWithDialog(logCard, dataDir, quesail::versionString()))
                             logStatus->setText(quesail::trText(QStringLiteral("已导出脱敏诊断包")));
                     });

    const auto refreshLogStatus = [logStatus, ensureLoggerConfigured] {
        ensureLoggerConfigured();
        const qint64 bytes = quesail::appLogTotalBytes();
        if (bytes <= 0)
            logStatus->setText(quesail::trText(QStringLiteral("当前暂无日志")));
        else
            logStatus->setText(quesail::trText(QStringLiteral("当前日志大小：%1")).arg(formatByteSize(bytes)));
    };

    QObject::connect(debugSwitch, &QAbstractButton::toggled, logCard,
                     [onToggled = hooks.onDebugLogToggled](bool checked) {
                         if (onToggled)
                             onToggled(checked);
                     });
    QObject::connect(clearLogBtn, &QPushButton::clicked, logCard,
                     [logStatus, ensureLoggerConfigured] {
                         ensureLoggerConfigured();
                         if (quesail::clearAppLogFiles())
                             logStatus->setText(quesail::trText(QStringLiteral("已清空本地调试日志")));
                         else
                             logStatus->setText(quesail::trText(QStringLiteral("当前暂无可清空的日志")));
                     });
    QObject::connect(copyLogBtn, &QPushButton::clicked, logCard,
                     [logStatus, ensureLoggerConfigured] {
                         ensureLoggerConfigured();
                         const QString text = quesail::readRecentAppLogText();
                         if (text.isEmpty()) {
                             logStatus->setText(quesail::trText(QStringLiteral("当前暂无可复制的日志")));
                             return;
                         }
                         QApplication::clipboard()->setText(text);
                         logStatus->setText(quesail::trText(QStringLiteral("已复制调试日志")));
                     });
    QObject::connect(downloadLogBtn, &QPushButton::clicked, logCard,
                     [logCard, logStatus, ensureLoggerConfigured] {
                         ensureLoggerConfigured();
                         const QString header = formatSupportInfoClipboard(collectSupportInfo()) +
                                                QStringLiteral("\n\n=== Quesail Diagnostic Log ===\n");
                         const QString body = quesail::readRecentAppLogText();
                         const QByteArray payload = (header + body).toUtf8();
                         const QString defaultName = QStringLiteral("quesail-debug-log-%1.log")
                                                         .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
                         const QString initialPath = QDir(quesail::ui::defaultOpenDirectory(logCard)).filePath(defaultName);
                         const QString path = QFileDialog::getSaveFileName(
                             logCard, quesail::trText(QStringLiteral("下载调试日志")),
                             initialPath, quesail::trText(QStringLiteral("日志文件 (*.log *.txt)")));
                         if (path.isEmpty())
                             return;
                         QSaveFile file(path);
                         if (!file.open(QIODevice::WriteOnly) || file.write(payload) != payload.size() || !file.commit()) {
                             quesail::ui::MessageDialog::warning(
                                 logCard, quesail::trText(QStringLiteral("下载日志失败")),
                                 file.errorString().isEmpty()
                                     ? quesail::trText(QStringLiteral("无法写入日志文件。"))
                                     : file.errorString());
                             return;
                         }
                         logStatus->setText(quesail::trText(QStringLiteral("已保存调试日志")));
                     });
    logCard->setFocusProxy(debugSwitch);
    root->addWidget(logCard);

    // 4. 资源链接 2x2 卡片网格
    auto *gridHost = new QWidget(page);
    gridHost->setObjectName(QStringLiteral("aboutResourceGrid"));
    gridHost->setProperty("preferenceTitle", QStringLiteral("开源仓库与文档"));
    gridHost->setProperty("preferenceDetail",
                          QStringLiteral("GitHub 开源仓库 官方文档 版本发布 问题反馈 Issue docs releases"));
    auto *grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 2, 0, 0);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(12);
    auto *repoCard = makeResourceCard("aboutLinkRepo", Icon::GitHub,
                                      QStringLiteral("开源仓库"), QStringLiteral("github.com/duhbbx/Quesail"),
                                      QString::fromLatin1(kProjectRepoUrl), gridHost);
    auto *docsCard = makeResourceCard("aboutLinkDocs", Icon::Document,
                                      QStringLiteral("官方文档"), QStringLiteral("github.com/duhbbx/Quesail/docs"),
                                      QString::fromLatin1(kProjectDocsUrl), gridHost);
    auto *releasesCard = makeResourceCard("aboutLinkReleases", Icon::Refresh,
                                          QStringLiteral("版本发布"), QStringLiteral("github.com/duhbbx/Quesail/releases"),
                                          QString::fromLatin1(kProjectReleasesUrl), gridHost);
    auto *issuesCard = makeResourceCard("aboutLinkIssues", Icon::Message,
                                        QStringLiteral("问题反馈"), QStringLiteral("github.com/duhbbx/Quesail/issues"),
                                        QString::fromLatin1(kProjectIssuesUrl), gridHost);
    grid->addWidget(repoCard, 0, 0);
    grid->addWidget(docsCard, 0, 1);
    grid->addWidget(releasesCard, 1, 0);
    grid->addWidget(issuesCard, 1, 1);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);
    gridHost->setFocusProxy(repoCard);
    root->addWidget(gridHost);

    root->addStretch(1);
    refreshLogStatus();

    handle.scrollArea = quesail::ui::preferenceScroll(page);
    handle.debugLogSwitch = debugSwitch;
    handle.refresh = refreshLogStatus;
    return handle;
}
