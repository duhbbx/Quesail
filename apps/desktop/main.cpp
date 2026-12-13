#include "main_window.hpp"
#include "message_dialog.hpp"
#include "operation_monitor.hpp"
#include "popup_surface.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/agent_desktop.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/local_store.hpp"
#include "quesail/memory_diagnostics.hpp"
#include "quesail/pro_runtime.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/version.hpp"
#include "startup_timing.hpp"
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QIcon>
#include <QJsonDocument>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QTranslator>

int main(int argc, char **argv) {
    StartupTiming startup;
    QApplication app(argc, argv);
    quesail::ui::MenuPopupStyle menuPopupStyle;
    // installEventFilter 把 &menuPopupStyle 注册到应用对象上，意味着整个应用中所有被发送到 app 的事件，
    // 都会先经过 MenuPopupStyle::eventFilter() 处理一遍。
    // 因为 QApplication 是最顶层的对象，装在这里相当于全局事件过滤器——能捕获应用级别的所有事件（鼠标点击、键盘、焦点变化等）。
    // 这是一个典型的 Qt 全局事件过滤模式，常见于菜单/弹出层管理：
    // 通过监听全局事件（尤其是鼠标按下、点击、焦点切换），来判断用户是否点击了 popup 外部，从而自动关闭弹出菜单；
    // 或者统一拦截/调整某些事件，来应用一致的 popup 样式与行为（例如 macOS 上的阴影、圆角、定位）。
    app.installEventFilter(&menuPopupStyle);
    app.setStyleSheet(QStringLiteral("QMenu { %1 padding:5px; }")
                          .arg(quesail::ui::popupSurfaceStyle()));
    startup.mark("qt_application");
    app.setApplicationName("Quesail");
    app.setOrganizationName("Quesail");
    app.setApplicationDisplayName("Quesail");
    app.setApplicationVersion(quesail::versionString());

    // 设置多尺寸应用 icon（适配 Kylin/UKUI/X11 任务栏与窗口标题栏）
    QIcon applicationIcon;
    const QPixmap baseIcon(QStringLiteral(":/branding/quesail.png"));
    if (!baseIcon.isNull()) {
        for (const int sz : {16, 24, 32, 48, 64, 128, 256})
            applicationIcon.addPixmap(baseIcon.scaled(sz, sz, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        app.setWindowIcon(applicationIcon);
    }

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
    parser.addOption({"data-dir", "Local workspace directory", "path"});
    parser.addOption({"no-auto-connect",
                      "Restore the workspace without opening database "
                      "connections at startup"});
    parser.addOption(
        {"screenshot", "Save a screenshot of the workspace and exit", "path"});
    parser.process(app);
    if (parser.isSet("verify-app-icon"))
        return applicationIcon.isNull() ||
                       applicationIcon.pixmap(32, 32).isNull()
                   ? 2
                   : 0;

    const auto data = parser.isSet("data-dir")
                          ? parser.value("data-dir")
                          : quesail::defaultWorkspaceDirectory();

    QDir().mkpath(data);
    quesail::setJdbcSharedDirectory(data);
    quesail::ProRuntime::instance().setDefaultDataDirectory(data);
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

    const bool autoConnectOnStartup = !parser.isSet("no-auto-connect");
    OperationMonitor operations(data);

    MainWindow window(data, nullptr, &startup, autoConnectOnStartup, primaryInstance);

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
                    const auto result =
                        quesail::agentConnectionToolPermission(action) !=
                                quesail::AgentPermission::Disabled
                            ? window.runAgentConnectionAction(
                                  action, request.value("arguments").toObject())
                            : QJsonObject{
                                  {"opened", window.openAgentTarget(request)}};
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
                         if (primaryInstance)
                             startup.write(data);
                     });
  
    if (!applicationIcon.isNull())
        window.setWindowIcon(applicationIcon);
    window.show();
    startup.mark("window_show_returned");

    struct LicenseFileOpenFilter final : public QObject {
        MainWindow *win = nullptr;
        explicit LicenseFileOpenFilter(MainWindow *w) : win(w) {}
        bool eventFilter(QObject *obj, QEvent *ev) override {
            if (ev && ev->type() == QEvent::FileOpen && win) {
                auto *openEv = static_cast<QFileOpenEvent *>(ev);
                const QString path = openEv->file();
                if (path.endsWith(QStringLiteral(".qlic"), Qt::CaseInsensitive) && QFileInfo::exists(path)) {
                    QTimer::singleShot(0, win, [w = win, path] { w->openLicenseActivationDialog(path); });
                    return true;
                }
            }
            return QObject::eventFilter(obj, ev);
        }
    };
    LicenseFileOpenFilter licenseFileOpenFilter(&window);
    app.installEventFilter(&licenseFileOpenFilter);

    for (const QString &arg : parser.positionalArguments()) {
        if (arg.endsWith(QStringLiteral(".qlic"), Qt::CaseInsensitive) && QFileInfo::exists(arg)) {
            const QString absPath = QFileInfo(arg).absoluteFilePath();
            QTimer::singleShot(0, &window, [&window, absPath] {
                window.openLicenseActivationDialog(absPath);
            });
            break;
        }
    }
    if (primaryInstance)
        QTimer::singleShot(1500, &window, [&] { startup.write(data); });

    if (primaryInstance && !parser.isSet("screenshot")) {
        window.scheduleUpdateCheck();
        QTimer::singleShot(1000, &operations, &OperationMonitor::start);
    }
    if (parser.isSet("screenshot")) {
        const auto path = parser.value("screenshot");
        QTimer::singleShot(250, &app, [&window, &app, path] {
            app.exit(window.grab().save(path) ? 0 : 2);
        });
    }

    return app.exec();
}
