#include "main_window.hpp"
#include "application_settings.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "operation_monitor.hpp"
#include "popup_surface.hpp"
#include "search_highlights.hpp"
#include "table_auto_fit.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/agent_desktop.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/chrome_trace.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/compare_runtime.hpp"
#include "quesail/database.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/database_types.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/memory_diagnostics.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/session_sentinel.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "quesail/version.hpp"
#include "perf_status_badge.hpp"
#include "startup_timing.hpp"
#include "theme_style.hpp"
#include "ui_hang_watchdog.hpp"
#include "ui_i18n_filter.hpp"
#include "ui_perf_monitor.hpp"
#include "unclean_exit_banner.hpp"
#include "ui_preferences_cache.hpp"
#include "workspace_session_store.hpp"
#include <QAction>
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QTranslator>
#include <cstdio>
#include <exception>
#include <functional>
#include <typeinfo>
#ifdef QUESAIL_EMBEDDED_AGENT_CLI
#include "agent_cli.hpp"
#include <cstring>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdio>
#endif
#endif

namespace {
class QuesailApplication final : public QApplication {
public:
    using QApplication::QApplication;

    bool notify(QObject *receiver, QEvent *event) override {
        auto &perf = quesail::ui::UiPerfMonitor::instance();
        const bool traceSlow = perf.isSlowEventTracingEnabled() && !recordingSlowEvent_ && event != nullptr;
        const qint64 startUs = traceSlow ? quesail::chromeTraceNowUs() : 0;
        bool result = false;
        try {
            result = QApplication::notify(receiver, event);
        } catch (const std::exception &error) {
            const QString detail = QString::fromUtf8(error.what());
            quesail::recordUnhandledExceptionReport(
                QStringLiteral("QtEventLoop"), QString::fromUtf8(typeid(error).name()), detail);
            handleUncaughtException(detail);
            return false;
        } catch (...) {
            const QString detail = quesail::trText(QStringLiteral("未知内部异常"));
            quesail::recordUnhandledExceptionReport(
                QStringLiteral("QtEventLoop"), QStringLiteral("unknown_non_std_exception"), detail);
            handleUncaughtException(detail);
            return false;
        }
        if (traceSlow) {
            const qint64 elapsedUs = qMax<qint64>(0, quesail::chromeTraceNowUs() - startUs);
            if (elapsedUs >= perf.slowEventThresholdMs() * 1000) {
                recordingSlowEvent_ = true;
                const QString recvName = receiver ? receiver->objectName() : QString();
                const QString recvClass = (receiver && receiver->metaObject())
                                              ? QString::fromLatin1(receiver->metaObject()->className())
                                              : QString();
                perf.recordSlowEvent(int(event->type()), recvName, recvClass, startUs, elapsedUs);
                recordingSlowEvent_ = false;
            }
        }
        return result;
    }

    bool event(QEvent *ev) override {
        if (ev->type() == QEvent::FileOpen) {
            const QString path = static_cast<QFileOpenEvent *>(ev)->file();
            if (!path.isEmpty()) {
                if (fileOpenHandler_) {
                    auto handler = fileOpenHandler_;
                    QTimer::singleShot(0, this, [handler, path] { handler(path); });
                } else {
                    pendingOpenFiles_.append(path);
                }
            }
            return true;
        }
        return QApplication::event(ev);
    }

    QStringList takePendingOpenFiles() {
        QStringList out;
        out.swap(pendingOpenFiles_);
        return out;
    }

    void setFileOpenHandler(std::function<void(const QString &)> handler) {
        fileOpenHandler_ = std::move(handler);
    }

private:
    void handleUncaughtException(const QString &detail) {
        quesail::logMessage(quesail::LogLevel::Error, QStringLiteral("app"),
                            QStringLiteral("Uncaught exception in Qt event dispatch: %1").arg(detail));
        if (handlingException_)
            return;
        const QScopedValueRollback<bool> guard(handlingException_, true);
        if (QGuiApplication::platformName() == QLatin1String("offscreen") || showingDialog_)
            return;
        QTimer::singleShot(0, this, [this, detail] {
            if (showingDialog_)
                return;
            const QScopedValueRollback<bool> dialogGuard(showingDialog_, true);
            QWidget *parent = QApplication::activeWindow();
            quesail::ui::MessageDialog::warning(
                parent,
                quesail::trText(QStringLiteral("操作遇到异常")),
                quesail::trText(QStringLiteral("操作遇到未处理异常，已阻止程序闪退：\n%1")).arg(detail));
        });
    }

    bool handlingException_ = false;
    bool showingDialog_ = false;
    bool recordingSlowEvent_ = false;
    QStringList pendingOpenFiles_;
    std::function<void(const QString &)> fileOpenHandler_;
};
} // namespace

int main(int argc, char **argv) {
#ifdef QUESAIL_EMBEDDED_AGENT_CLI
    if (argc > 1 && std::strcmp(argv[1], "--quesail-cli") == 0) {
#ifdef _WIN32
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            auto rebindConsole = [](DWORD stdId, const char *device, const char *mode, FILE *stream) {
                HANDLE h = GetStdHandle(stdId);
                if (h != NULL && h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_CHAR) {
#ifdef _MSC_VER
#pragma warning(suppress: 4996)
#endif
                    std::freopen(device, mode, stream);
                }
            };
            rebindConsole(STD_INPUT_HANDLE, "CONIN$", "r", stdin);
            rebindConsole(STD_OUTPUT_HANDLE, "CONOUT$", "w", stdout);
            rebindConsole(STD_ERROR_HANDLE, "CONOUT$", "w", stderr);
        }
#endif
        return runAgentCliMain(argc, argv);
    }
#endif
    StartupTiming startup;
    QCoreApplication::setAttribute(Qt::AA_DontShowIconsInMenus, false);
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    QuesailApplication app(argc, argv);
    app.setStyle(new quesail::ui::ChromeStyle);
    quesail::ui::MenuPopupStyle menuPopupStyle;
    // installEventFilter 把 &menuPopupStyle 注册到应用对象上，意味着整个应用中所有被发送到 app 的事件，
    // 都会先经过 MenuPopupStyle::eventFilter() 处理一遍。
    // 因为 QApplication 是最顶层的对象，装在这里相当于全局事件过滤器——能捕获应用级别的所有事件（鼠标点击、键盘、焦点变化等）。
    // 这是一个典型的 Qt 全局事件过滤模式，常见于菜单/弹出层管理：
    // 通过监听全局事件（尤其是鼠标按下、点击、焦点切换），来判断用户是否点击了 popup 外部，从而自动关闭弹出菜单；
    // 或者统一拦截/调整某些事件，来应用一致的 popup 样式与行为（例如 macOS 上的阴影、圆角、定位）。
    app.installEventFilter(&menuPopupStyle);
    quesail::installDatagenRuntimeHooks();
    quesail::installCompareRuntimeHooks();
    quesail::ui::installUiAutoTranslator(&app);
    quesail::ui::installGlobalSearchHighlight(&app);
    quesail::ui::installGlobalTableAutoFit(&app);
    quesail::ui::UiPerfMonitor::instance().install(&app);
    QTimer::singleShot(400, &app, [] {
        const auto active = quesail::currentUiLanguage();
        if (active != quesail::UiLanguage::ZhCn)
            quesail::preloadUiLanguage(active);
    });
#ifdef Q_OS_MACOS
    quesail::ui::installNativeMouseSyncFilter(&app);
#endif
    startup.mark("qt_application");
    app.setApplicationName("Quesail");
    app.setOrganizationName("Quesail");
    app.setApplicationDisplayName("Quesail");
    app.setApplicationVersion(quesail::versionString());

// 在 Linux 系统上，告诉窗口系统（尤其是 Wayland）你的应用程序对应的是哪个桌面入口文件（.desktop 文件），
// 从而让任务栏、程序坞等能正确显示应用图标和关联窗口。
// 在 Linux 的 Wayland 显示协议下，应用程序的窗口需要一个 app_id 来让合成器（Compositor，类似 Windows 的桌面窗口管理器）识别它。
// Qt 的 Wayland 后端会直接读取这个属性，去掉 .desktop 后缀后作为 app_id 使用。
// 如果没有正确设置，Wayland 合成器就不知道窗口属于哪个应用，任务栏上可能只会显示一个通用的空白图标。
#ifdef Q_OS_LINUX
    app.setDesktopFileName(QStringLiteral("quesail"));
#endif

    // QTranslator 是 Qt 的翻译加载器。注意它是在栈上创建的，同样要注意生命周期：
    // 它必须在 app.exec() 期间一直存活（通常写在 main() 里就没问题），否则翻译会失效甚至崩溃。
    QTranslator qtChinese;
    // 兼容 Qt5 / Qt6 获取翻译文件目录
    // TranslationsPath 是 Qt 安装目录下存放官方翻译文件（qtbase_zh_CN.qm 等）的路径
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const auto translationPath =
        QLibraryInfo::path(QLibraryInfo::TranslationsPath);
#else
    const auto translationPath =
        QLibraryInfo::location(QLibraryInfo::TranslationsPath);
#endif
    const auto appDirectory = QCoreApplication::applicationDirPath();
    if (qtChinese.load(
            "qtbase_zh_CN",
            QDir(appDirectory).filePath("../Resources/translations")) ||
        qtChinese.load("qtbase_zh_CN",
                       QDir(appDirectory).filePath("translations")) ||
        qtChinese.load("qtbase_zh_CN", translationPath))
        app.installTranslator(&qtChinese);
    startup.mark("translation");


    QCommandLineParser parser;
    parser.setApplicationDescription("Quesail — 跨平台数据库工作台");
    parser.addHelpOption();
    parser.addVersionOption();

    parser.addOption(
        {"verify-app-icon", "Validate the embedded application icon and exit"});
    parser.addOption(
        {"verify-drivers", "Verify required drivers are available and exit", "list"});
    parser.addOption({"data-dir", "Local workspace directory", "path"});
    parser.addOption({"project", "Open this window scoped to a specific project ID or name", "project"});
    parser.addOption({"no-auto-connect",
                      "Restore the workspace without opening database "
                      "connections at startup"});
    parser.addOption({"safe-mode",
                      "Start in safe mode without auto-connect or heavy tab restore"});
    parser.addOption(
        {"screenshot", "Save a screenshot of the workspace and exit", "path"});
    parser.addOption(
        {"screenshot-activate", "Expand and run/refresh the active tab before saving --screenshot"});
    parser.addPositionalArgument(
        QStringLiteral("files"),
        QStringLiteral("Files to open (.sql, .qmodel, .sqlite, .duckdb, .csv, etc.)"),
        QStringLiteral("[files...]"));
    parser.process(app);
    QIcon applicationIcon;
    auto ensureApplicationIcon = [&] {
        if (!applicationIcon.isNull())
            return;
        const QPixmap baseIcon(QStringLiteral(":/branding/quesail.png"));
        if (!baseIcon.isNull()) {
            for (const int sz : {16, 24, 32, 48, 64, 128, 256})
                applicationIcon.addPixmap(baseIcon.scaled(sz, sz, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            app.setWindowIcon(applicationIcon);
        }
    };
    if (parser.isSet("verify-app-icon")) {
        ensureApplicationIcon();
        return applicationIcon.isNull() ||
                       applicationIcon.pixmap(32, 32).isNull()
                   ? 2
                   : 0;
    }
#ifndef Q_OS_MACOS
    ensureApplicationIcon();
#endif
    if (parser.isSet("verify-drivers")) {
        const QStringList tokens =
            parser.value("verify-drivers").split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (tokens.isEmpty()) {
            std::fprintf(stderr, "--verify-drivers requires at least one driver token\n");
            return 2;
        }
        const auto available = quesail::availableDrivers();
        bool ok = true;
        for (const QString& rawToken : tokens) {
            const QString token = rawToken.trimmed().toLower();
            if (token == QLatin1String("ssh")) {
                const bool ready = quesail::sshAvailable();
                std::printf("driver[ssh]=%s\n", ready ? "OK" : "MISSING");
                ok = ok && ready;
                continue;
            }
            if (token == QLatin1String("jdbc")) {
                const bool ready = quesail::jdbcBridgeSupported();
                std::printf("driver[jdbc]=%s\n", ready ? "OK" : "MISSING");
                ok = ok && ready;
                continue;
            }
            const bool requireNative = token.endsWith(QLatin1String(":native"));
            QString key = requireNative ? token.left(token.size() - 7).trimmed() : token;
            if (key == QLatin1String("postgresql")) key = QStringLiteral("postgres");
            const auto kind = quesail::databaseKindFromKey(key);
            if (kind == quesail::DatabaseKind::Unknown) {
                std::fprintf(stderr, "Unknown driver key in --verify-drivers: %s\n",
                             qPrintable(token));
                ok = false;
                continue;
            }
            const bool ready =
                requireNative
                    ? quesail::hasNativeDriverCompiled(kind)
                    : (available.contains(kind) ||
                       (quesail::jdbcBridgeSupported() &&
                        quesail::managedPackageForDriver(kind).has_value()));
            std::printf("driver[%s]=%s\n", qPrintable(token), ready ? "OK" : "MISSING");
            ok = ok && ready;
        }
        return ok ? 0 : 2;
    }

    const auto data = parser.isSet("data-dir")
                          ? parser.value("data-dir")
                          : quesail::defaultWorkspaceDirectory();

    QDir().mkpath(data);
    const QString logsDir = QDir(data).filePath(QStringLiteral("logs"));
    quesail::configureAppLogger(logsDir);
    std::optional<ApplicationSettings> initialSettings;
    QString initialSettingsWarning;
    try {
        initialSettings = loadApplicationSettings(quesail::localStorePath(data));
        if (qEnvironmentVariableIsEmpty("QUESAIL_LOG_LEVEL"))
            quesail::setLogLevel(initialSettings->debugLogEnabled ? quesail::LogLevel::Debug : quesail::LogLevel::Info);
    } catch (const std::exception &error) {
        initialSettingsWarning = QString::fromUtf8(error.what());
    }
    quesail::installCrashHandler(logsDir, quesail::versionString());
    quesail::installGracefulShutdownSignals([](int) {
        quesail::recordCrashBreadcrumb(QStringLiteral("signal"), QStringLiteral("graceful_shutdown"));
    });
    const auto shutdownLogger = qScopeGuard([] {
        quesail::ui::UiHangWatchdog::instance().shutdown();
        quesail::shutdownAppLogger();
    });
    const bool safeMode = parser.isSet("safe-mode");
    const auto sentinelInfo = quesail::inspectAndBeginSessionSentinel(
        data, quesail::versionString(), QCoreApplication::applicationPid());
    quesail::ui::setPendingSessionSentinelInfo(sentinelInfo);
    if (initialSettings) {
        quesail::setOperationLoggingEnabled(initialSettings->perfLogEnabled);
        quesail::setOperationLogThresholdMs(initialSettings->perfLogThresholdMs);
        quesail::ui::UiHangWatchdog::instance().setEnabled(initialSettings->hangWatchdogEnabled);
        quesail::ui::UiHangWatchdog::instance().setSevereHangThresholdMs(initialSettings->hangCaptureThresholdMs);
    }
    quesail::ui::UiHangWatchdog::instance().install(&app, data);
    quesail::recordBreadcrumb(QStringLiteral("app"), QStringLiteral("startup"), safeMode ? QStringLiteral("safe_mode") : QStringLiteral("normal"));
    quesail::setJdbcSharedDirectory(data);
    QLockFile initLock(QDir(data).filePath("workspace-init.lock"));
    initLock.setStaleLockTime(10000);
    initLock.tryLock(10000);
    try {
        quesail::migrateLocalWorkspace(data);
        quesail::removeRetiredDemo(data);
    } catch (const std::exception &error) {
        quesail::ui::MessageDialog::warning(nullptr, "工作区迁移失败",
                                            QString::fromUtf8(error.what()));
        return 1;
    }
    initLock.unlock();

    QLockFile workspaceLock(QDir(data).filePath("harbor.lock"));
    workspaceLock.setStaleLockTime(0);
    const bool primaryInstance = workspaceLock.tryLock();

    QStringList initialOpenFiles;
    for (const QString &arg : parser.positionalArguments()) {
        const QFileInfo info(arg);
        const QString abs = info.absoluteFilePath();
        if (!abs.isEmpty() && info.exists() && info.isFile())
            initialOpenFiles.append(abs);
    }
    initialOpenFiles.append(app.takePendingOpenFiles());

    if (!primaryInstance && !initialOpenFiles.isEmpty() && !parser.isSet("screenshot")) {
        QLocalSocket socket;
        socket.connectToServer(quesail::agentDesktopServerName(quesail::localStorePath(data)));
        if (socket.waitForConnected(1500)) {
            QJsonArray pathArray;
            for (const QString &p : initialOpenFiles)
                pathArray.append(p);
            const QJsonObject payload{
                {QStringLiteral("action"), QStringLiteral("quesail_open_local_files")},
                {QStringLiteral("paths"), pathArray}};
            socket.write(QJsonDocument(payload).toJson(QJsonDocument::Compact) + '\n');
            if (socket.waitForBytesWritten(1500) && socket.waitForReadyRead(3000)) {
                const QJsonObject resp = QJsonDocument::fromJson(socket.readLine(64 * 1024)).object();
                if (resp.value(QStringLiteral("opened")).toBool())
                    return 0;
            }
        }
    }

    const QString instancesDir = QDir(data).filePath("instances");
    QDir().mkpath(instancesDir);
    QLockFile instanceLock(QDir(instancesDir).filePath(
        QStringLiteral("instance-%1.lock").arg(QCoreApplication::applicationPid())));
    instanceLock.setStaleLockTime(0);
    instanceLock.tryLock();

    if (primaryInstance && !parser.isSet("data-dir")) {
        QSettings settings;
        const auto migrated = QStringLiteral("branding/preferences-migrated");
        if (!settings.value(migrated, false).toBool()) {
            const auto previousBrand = quesail::previousProductName();
            QSettings previous(previousBrand, previousBrand);
            for (const auto &key : previous.allKeys())
                if (!settings.contains(key))
                    settings.setValue(key, previous.value(key));
            settings.setValue(migrated, true);
            settings.sync();
        }
    }
    startup.mark("workspace_path_and_lock");

    const bool autoConnectOnStartup = !parser.isSet("no-auto-connect") && !safeMode;
    if (parser.isSet("project"))
        app.setProperty("quesailLaunchProject", parser.value("project").trimmed());
    const bool showPerfBadge = initialSettings ? initialSettings->showStatusBarPerfBadge : false;
    if (safeMode && initialSettings)
        initialSettings->restoreWorkspace = false;
    OperationMonitor operations(data);

    MainWindow window(data, nullptr, &startup, autoConnectOnStartup, primaryInstance,
                      std::move(initialSettings), initialSettingsWarning);
    quesail::ui::installMainWindowObservability(
        &window, window.statusBar(), data, showPerfBadge, safeMode,
        [&window] {
            if (auto *act = window.findChild<QAction *>(QStringLiteral("menuMemoryMonitor")))
                act->trigger();
        });
    if (primaryInstance && !parser.isSet("screenshot")) {
        QTimer::singleShot(15000, &window, [data] { quesail::markSessionSentinelHealthyUptime(data); });
        auto *sentinelTimer = new QTimer(&window);
        sentinelTimer->setObjectName(QStringLiteral("sessionSentinelHeartbeatTimer"));
        sentinelTimer->setInterval(30000);
        QObject::connect(sentinelTimer, &QTimer::timeout, &window, [data] {
            const auto mem = quesail::readProcessMemory();
            quesail::updateSessionSentinelHeartbeat(
                data, mem.residentBytes, quesail::ui::UiHangWatchdog::instance().currentActivity());
        });
        sentinelTimer->start();
    }

    QLocalServer agentBridge;
    if (primaryInstance) {
        agentBridge.setSocketOptions(QLocalServer::UserAccessOption);
        const auto agentEndpoint =
            quesail::agentDesktopServerName(quesail::localStorePath(data));
        if (!agentBridge.listen(agentEndpoint)) {
            QLocalServer::removeServer(agentEndpoint);
            agentBridge.listen(agentEndpoint);
        }
        QObject::connect(&agentBridge, &QLocalServer::newConnection, &window, [&] {
            while (agentBridge.hasPendingConnections()) {
                auto *peer = agentBridge.nextPendingConnection();
                peer->setReadBufferSize(96 * 1024);
                QObject::connect(peer, &QLocalSocket::disconnected, peer,
                                 &QObject::deleteLater);
                const auto process = [peer, &window] {
                    if (peer->bytesAvailable() >= 96 * 1024) {
                        peer->abort();
                        return;
                    }
                    if (!peer->canReadLine())
                        return;
                    const auto request =
                        QJsonDocument::fromJson(peer->readLine(96 * 1024)).object();
                    const auto action = request.value("action").toString();
                    QJsonObject result;
                    if (action == QLatin1String("quesail_open_local_files")) {
                        QStringList localPaths;
                        const QJsonArray arr = request.value(QStringLiteral("paths")).toArray();
                        for (const QJsonValue &val : arr) {
                            if (val.isString())
                                localPaths.append(val.toString());
                            if (localPaths.size() >= 20)
                                break;
                        }
                        result = QJsonObject{{QStringLiteral("opened"), window.openExternalFiles(localPaths)}};
                    } else if (quesail::agentConnectionToolPermission(action) !=
                               quesail::AgentPermission::Disabled) {
                        result = window.runAgentConnectionAction(
                            action, request.value("arguments").toObject());
                    } else {
                        result = QJsonObject{{"opened", window.openAgentTarget(request)}};
                    }
                    peer->write(
                        QJsonDocument(result).toJson(QJsonDocument::Compact) +
                        '\n');
                    peer->disconnectFromServer();
                };
                QObject::connect(peer, &QLocalSocket::readyRead, peer, process);
                QTimer::singleShot(5000, peer,
                                   [peer] { peer->disconnectFromServer(); });
                if (peer->canReadLine())
                    process();
            }
        });
    }
    startup.mark("window_ready_to_show");
    // 这是应用 main() 函数末尾的启动编排（startup orchestration）：展示主窗口、埋点启动耗时、触发启动后的后台任务，
    // 并且支持一个无头截图模式（--screenshot）用于自动化测试/文档生成

    // 退出时写启动数据 + 显示窗口
    // aboutToQuit 时兜底写一次 startup.write(data)：保证无论应用怎么退出，启动耗时数据都会落盘。
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &window,
                     [&] {
                         QElapsedTimer quitTimer;
                         quitTimer.start();
                         flushWorkspaceWrites();
                         quesail::ui::UiPreferencesCache::instance().flushSync();
                         if (primaryInstance) {
                             startup.write(data);
                             quesail::markSessionSentinelCleanExit(data, quitTimer.elapsed(), QStringLiteral("normal_quit"));
                         }
                         quesail::recordOperationTiming(quesail::TimedOperation::ShutdownPhase, quitTimer.elapsed(), QStringLiteral("about_to_quit"));
                     });
  
    if (!applicationIcon.isNull())
        window.setWindowIcon(applicationIcon);
    window.setAcceptDrops(true);
    app.setFileOpenHandler([&window](const QString &path) {
        window.openExternalFiles(QStringList{path});
    });
    auto *inactiveTrimTimer = new QTimer(&window);
    inactiveTrimTimer->setObjectName(QStringLiteral("quesailInactiveTrimTimer"));
    inactiveTrimTimer->setSingleShot(true);
    inactiveTrimTimer->setInterval(5000);
    QObject::connect(inactiveTrimTimer, &QTimer::timeout, &window, [&app] {
        if (app.applicationState() != Qt::ApplicationActive) {
            quesail::ui::trimMacHiddenWindowResources();
            quesail::releaseUnusedProcessMemory();
        }
    });
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, &window,
                     [inactiveTrimTimer](Qt::ApplicationState state) {
                         if (state == Qt::ApplicationInactive || state == Qt::ApplicationHidden)
                             inactiveTrimTimer->start();
                         else if (state == Qt::ApplicationActive)
                             inactiveTrimTimer->stop();
                     });
    window.show();
    initialOpenFiles.append(app.takePendingOpenFiles());
    if (!initialOpenFiles.isEmpty()) {
        QTimer::singleShot(0, &window, [&window, initialOpenFiles] {
            window.openExternalFiles(initialOpenFiles);
        });
    }
    startup.mark("window_show_returned");
    quesail::ui::UiPerfMonitor::instance().setStartupReport(QString::fromUtf8(startup.report()));
    if (primaryInstance)
        QTimer::singleShot(1500, &window, [&] { startup.write(data); });

    if (primaryInstance && !parser.isSet("screenshot")) {
        window.scheduleUpdateCheck();
        QTimer::singleShot(1000, &operations, &OperationMonitor::start);
    }
    if (parser.isSet("screenshot")) {
        const auto path = parser.value("screenshot");
        const bool activate = parser.isSet("screenshot-activate") && parser.isSet("data-dir");
        if (activate)
            window.prepareDocumentationScreenshot();
        QTimer::singleShot(activate ? 1400 : 250, &app, [&window, &app, path] {
            app.exit(window.grab().save(path) ? 0 : 2);
        });
    }

    return app.exec();
}
