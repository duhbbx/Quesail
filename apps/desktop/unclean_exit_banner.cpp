#include "unclean_exit_banner.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "perf_status_badge.hpp"
#include "quesail/diagnostic_bundle.hpp"
#include "quesail/i18n.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/version.hpp"
#include "theme_style.hpp"
#include "ui_perf_monitor.hpp"

#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QStatusBar>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

quesail::SessionSentinelInfo &storedSentinel() {
    static quesail::SessionSentinelInfo info;
    return info;
}

} // namespace

void setPendingSessionSentinelInfo(const quesail::SessionSentinelInfo &info) {
    storedSentinel() = info;
}

quesail::SessionSentinelInfo pendingSessionSentinelInfo() {
    return storedSentinel();
}

UncleanExitBanner::UncleanExitBanner(const quesail::SessionSentinelInfo &info,
                                     bool safeModeActive,
                                     QWidget *parent)
    : QFrame(parent), info_(info), safeModeActive_(safeModeActive) {
    setObjectName(QStringLiteral("uncleanExitBanner"));
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(12, 6, 12, 6);
    layout->setSpacing(8);

    const QString reason = quesail::previousExitKindDisplayName(info_.exitKind);
    QString msg;
    if (safeModeActive_) {
        msg = quesail::trText(QStringLiteral("已以安全模式启动（暂停自动连库与重型标签恢复）。上次退出原因：%1"))
                  .arg(reason);
    } else if (info_.safeModeRecommended) {
        msg = quesail::trText(QStringLiteral("检测到连续 %1 次异常退出（最近：%2）。已保存现场诊断信息，建议使用 --safe-mode 启动或导出诊断包。"))
                  .arg(info_.consecutiveQuickCrashes)
                  .arg(reason);
    } else {
        msg = quesail::trText(QStringLiteral("上次运行发生异常退出（%1），已自动保存现场诊断信息。"))
                  .arg(reason);
    }
    messageLabel_ = new QLabel(msg, this);
    messageLabel_->setObjectName(QStringLiteral("uncleanExitBannerMessage"));
    messageLabel_->setWordWrap(true);
    layout->addWidget(messageLabel_, 1);

    auto *exportBtn = new quesail::ui::Button(
        quesail::trText(QStringLiteral("导出诊断包")),
        QStringLiteral("uncleanExitExportBtn"),
        quesail::ui::QuickActionIcon::Export, this);
    auto *detailBtn = new quesail::ui::Button(
        quesail::trText(QStringLiteral("查看报告")),
        QStringLiteral("uncleanExitDetailBtn"),
        quesail::ui::QuickActionIcon::Info, this);
    auto *dismissBtn = new quesail::ui::Button(
        quesail::trText(QStringLiteral("忽略")),
        QStringLiteral("uncleanExitDismissBtn"),
        quesail::ui::QuickActionIcon::Close, this);

    connect(exportBtn, &QToolButton::clicked, this, [this] {
        if (onExportBundle_)
            onExportBundle_();
    });
    connect(detailBtn, &QToolButton::clicked, this, [this] {
        if (onViewDetails_)
            onViewDetails_();
    });
    connect(dismissBtn, &QToolButton::clicked, this, &QWidget::hide);

    layout->addWidget(exportBtn, 0);
    layout->addWidget(detailBtn, 0);
    layout->addWidget(dismissBtn, 0);
    applyThemeStyle();
}

void UncleanExitBanner::setHandlers(std::function<void()> onExportBundle,
                                    std::function<void()> onViewDetails) {
    onExportBundle_ = std::move(onExportBundle);
    onViewDetails_ = std::move(onViewDetails);
}

void UncleanExitBanner::changeEvent(QEvent *event) {
    QFrame::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        applyThemeStyle();
}

void UncleanExitBanner::applyThemeStyle() {
    const auto &spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;
    const bool severe = info_.safeModeRecommended || info_.exitKind == quesail::PreviousExitKind::NativeCrash;
    const QString bg = severe ? e.errorBg : e.warningBg;
    const QString border = severe ? c.danger : c.warning;
    const QString fg = severe ? e.errorText : c.textPrimary;
    const QString css = QStringLiteral(
        "QFrame#uncleanExitBanner { background:%1; border-bottom:1px solid %2; }"
        "QLabel#uncleanExitBannerMessage { color:%3; }")
        .arg(bg, border, fg);
    if (styleSheet() != css)
        setStyleSheet(css);
}

bool exportDiagnosticBundleWithDialog(QWidget *parent,
                                      const QString &dataDir,
                                      const QString &appVersion,
                                      const QString &workspaceSummaryJson) {
    const QString defaultName = QStringLiteral("quesail-diagnostics-%1.zip")
        .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString initialPath = QDir(quesail::ui::defaultOpenDirectory(parent)).filePath(defaultName);
    const QString outPath = QFileDialog::getSaveFileName(
        parent,
        quesail::trText(QStringLiteral("导出脱敏诊断包")),
        initialPath,
        quesail::trText(QStringLiteral("ZIP 压缩包 (*.zip)")));
    if (outPath.isEmpty())
        return false;

    quesail::DiagnosticBundleRequest req;
    req.dataDirectory = dataDir;
    req.outputZipPath = outPath;
    req.appVersion = appVersion.isEmpty() ? quesail::versionString() : appVersion;
    req.uiSmoothnessReport = UiPerfMonitor::instance().formatSummaryReport();
    req.startupReport = UiPerfMonitor::instance().snapshot().startupReport;
    req.workspaceSummaryJson = workspaceSummaryJson;

    const auto res = quesail::exportDiagnosticBundle(req);
    if (!res.ok) {
        quesail::ui::MessageDialog::warning(
            parent,
            quesail::trText(QStringLiteral("导出诊断包失败")),
            res.error.isEmpty() ? quesail::trText(QStringLiteral("无法生成诊断包。")) : res.error);
        return false;
    }
    quesail::ui::MessageDialog::information(
        parent,
        quesail::trText(QStringLiteral("已导出诊断包")),
        quesail::trText(QStringLiteral("已生成脱敏诊断包（包含 %1 个文件）：\n%2"))
            .arg(int(res.includedEntries.size()))
            .arg(res.outputPath));
    return true;
}

PerfStatusBadge *installMainWindowObservability(QMainWindow *window,
                                                QStatusBar *statusBar,
                                                const QString &dataDir,
                                                bool showBadge,
                                                bool safeModeActive,
                                                std::function<void()> openPerfCenter,
                                                std::function<QString()> workspaceSummaryProvider) {
    if (!window)
        return nullptr;
    PerfStatusBadge *badge = nullptr;
    if (statusBar) {
        badge = new PerfStatusBadge(statusBar);
        badge->setOpenMonitorHandler(openPerfCenter);
        statusBar->addPermanentWidget(badge);
        badge->setBadgeVisiblePreference(showBadge);
    }

    if (auto *tabs = window->findChild<QTabWidget *>(QStringLiteral("queryTabs"))) {
        QObject::connect(tabs, &QTabWidget::currentChanged, window, [tabs](int idx) {
            if (idx < 0 || idx >= tabs->count())
                return;
            const QWidget *w = tabs->widget(idx);
            const QString cls = w ? QString::fromLatin1(w->metaObject()->className()) : QStringLiteral("unknown");
            quesail::recordBreadcrumb(QStringLiteral("ui"), QStringLiteral("switch_tab"),
                                      QStringLiteral("idx=%1 type=%2").arg(idx).arg(cls));
        });
    }
    const auto sentinel = pendingSessionSentinelInfo();
    const bool showBanner = (sentinel.hadPreviousUncleanExit || safeModeActive) &&
                            QGuiApplication::platformName() != QLatin1String("offscreen");
    if (showBanner && window->centralWidget()) {
        if (auto *rootLayout = qobject_cast<QVBoxLayout *>(window->centralWidget()->layout())) {
            auto *banner = new UncleanExitBanner(sentinel, safeModeActive, window->centralWidget());
            banner->setHandlers(
                [window, dataDir, workspaceSummaryProvider] {
                    const QString ws = workspaceSummaryProvider ? workspaceSummaryProvider() : QString();
                    exportDiagnosticBundleWithDialog(window, dataDir, quesail::versionString(), ws);
                },
                openPerfCenter);
            rootLayout->insertWidget(0, banner);
        }
    }
    return badge;
}

} // namespace quesail::ui
