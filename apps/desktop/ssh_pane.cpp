#include "ssh_pane.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "env_watermark_overlay.hpp"
#include "ssh_command_guard.hpp"
#include "ssh_terminal.hpp"
#include "ssh_terminal_themes.hpp"
#include "ssh_key_dialog.hpp"
#include "sftp_enhanced_dialogs.hpp"
#include "ssh_terminal_extras.hpp"
#include "ssh_pane_advanced_ops.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/ssh_session.hpp"
#include "quesail/local_store.hpp"
#include <algorithm>
#include <QClipboard>
#include <QCompleter>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QFileSystemModel>
#include <QFileSystemWatcher>
#include <QMimeData>
#include <QTreeView>
#include <QUrl>
#include <QMenu>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFontDatabase>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QSet>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QShortcut>
#include <QSplitter>
#include <QStandardPaths>
#include <QStringListModel>
#include <QThread>
#include <QTimer>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <map>
#include <limits>

Q_DECLARE_METATYPE(quesail::SftpDirectory)

namespace {
using quesail::ui::Button;
using quesail::ui::Select;
using quesail::ui::NumberInput;
using quesail::ui::TextInput;
using Icon = quesail::ui::QuickActionIcon;
using Profile = quesail::ConnectionProfile;
using Session = quesail::SshSession;

class Worker final : public QObject {
    Q_OBJECT
public:
    using FileOperation = std::function<void(Session&, const quesail::SftpProgress&)>;
    explicit Worker(Profile profile) : profile_(std::move(profile)) {}

    void connectShell(const QSize &size, const quesail::Cancellation &cancel, const QString &startupCommand) {
        try {
            session_ = quesail::openSshSession(profile_, cancel, [this](int index) { emit connecting(index); });
        } catch (const quesail::SshHostKeyError &error) {
            emit untrusted(error.publicKey, error.fingerprint, error.mismatch, error.hop);
            return;
        } catch (const std::exception &error) {
            emit connectFailed(QString::fromUtf8(error.what()));
            return;
        }
        emit connected(session_->serverBanner());
        try {
            session_->openShell(size.width(), size.height(), startupCommand);
            if (profile_.ssh.x11Forwarding) {
                emit x11Status(session_->x11ForwardingActive(), session_->x11StatusMessage());
            }
            auto* timer = new QTimer(this);
            connect(timer, &QTimer::timeout, this, [this, timer]{ pollShell(timer); });
            timer->start(18);
            emit shellReady();
        } catch (const std::exception &error) {
            emit shellEnded(QString::fromUtf8(error.what()));
        }
    }

    void send(QByteArray bytes) {
        try {
            if (session_) session_->sendShell(std::move(bytes));
        } catch (const std::exception &error) {
            emit sendFailed(QString::fromUtf8(error.what()));
        }
    }

    void resize(const QSize &size) {
        if (session_) session_->resizeShell(size.width(), size.height());
    }

    void acknowledge() { outputPending_ = false; }

    void files(const QString &directory, const FileOperation &operation, bool listAfterward) {
        try {
            if (!session_) session_ = quesail::openSshSession(profile_);
            if (!fileKeepAlive_ && quesail::effectiveSshSessionOptions(profile_).keepAliveSeconds>0) {
                fileKeepAlive_ = new QTimer(this);
                connect(fileKeepAlive_, &QTimer::timeout, this, [this] {
                    if (!session_) return;
                    try { session_->keepAlive(); }
                    catch (const std::exception &) { session_.reset(); }
                });
                fileKeepAlive_->start(1000);
            }
            QElapsedTimer timer;
            timer.start();
            if (operation) operation(*session_, [this, &timer](qint64 transferred) {
                if (timer.elapsed() < 125) return;
                emit progress(transferred);
                timer.restart();
            });
            if (listAfterward) emit directoryReady(session_->list(directory));
            emit jobDone({});
        } catch (const std::exception &error) {
            session_.reset();
            emit jobDone(QString::fromUtf8(error.what()));
        }
    }

    void startForward(const quesail::SshPortForwardRule &rule) {
        try {
            if (forwards_.size() >= 16) throw std::runtime_error("最多同时打开 16 个端口转发");
            auto handle = quesail::openSshPortForward(profile_, rule);
            const int listening = handle->localPort();
            const QString modeText = quesail::sshForwardModeLabel(rule.mode);
            const QString listenText = QStringLiteral("%1:%2")
                .arg(rule.bindHost.trimmed().isEmpty()
                         ? (rule.mode == quesail::SshForwardMode::Remote ? QStringLiteral("0.0.0.0") : QStringLiteral("127.0.0.1"))
                         : rule.bindHost.trimmed())
                .arg(listening);
            const QString targetText = rule.mode == quesail::SshForwardMode::Dynamic
                ? QStringLiteral("SOCKS5 动态代理")
                : QStringLiteral("%1:%2").arg(rule.targetHost).arg(rule.targetPort);
            const int id = nextForwardId_++;
            forwards_.emplace(id, std::move(handle));
            if (!forwardTimer_) {
                forwardTimer_ = new QTimer(this);
                connect(forwardTimer_, &QTimer::timeout, this, [this] {
                    for (auto it = forwards_.begin(); it != forwards_.end();) {
                        if (it->second->active()) { ++it; continue; }
                        const int fid = it->first;
                        const QString err = it->second->errorText();
                        it = forwards_.erase(it);
                        emit forwardClosed(fid, err.isEmpty() ? QStringLiteral("SSH 转发已断开") : err);
                    }
                    if (forwards_.empty()) forwardTimer_->stop();
                });
            }
            if (!forwardTimer_->isActive()) forwardTimer_->start(800);
            emit forwardOpened(id, modeText, listenText, targetText);
            emit jobDone({});
        } catch (const std::exception &error) {
            emit jobDone(QString::fromUtf8(error.what()));
        }
    }

    void stopForward(int id) {
        forwards_.erase(id);
        emit forwardClosed(id, {});
        emit jobDone({});
    }
    void probeTelemetry() {
        try {
            if (!session_) return;
            const auto res = session_->execCommand(quesail::linuxTelemetryProbeCommand(), {}, 64 * 1024);
            if (!res.stdoutText.isEmpty()) emit telemetryOutput(res.stdoutText);
        } catch (const std::exception &) {
        }
    }
    void runExec(const QString &command) {
        try {
            if (!session_) session_ = quesail::openSshSession(profile_);
            const auto res = session_->execCommand(command, {}, 64 * 1024);
            emit jobDone(res.exitStatus == 0 ? QString{} : (res.stderrText.isEmpty() ? QStringLiteral("远程命令执行失败") : res.stderrText.trimmed()));
        } catch (const std::exception &error) {
            emit jobDone(QString::fromUtf8(error.what()));
        }
    }
    void probeCompletion(const QString &command, const QString &prefix, const QString &kind) {
        try {
            if (!session_) session_ = quesail::openSshSession(profile_);
            const auto res = session_->execCommand(command, {}, 64 * 1024);
            if (!res.stdoutText.isEmpty()) emit completionReady(prefix, kind, res.stdoutText);
        } catch (const std::exception &) {}
    }

signals:
    void connecting(int index);
    void connected(const QString &banner);
    void x11Status(bool active, const QString &message);
    void connectFailed(const QString &error);
    void untrusted(const QString &key, const QString &fingerprint, bool mismatch, int hop);
    void shellReady();
    void shellOutput(const QByteArray &bytes);
    void shellEnded(const QString &message);
    void sendFailed(const QString &message);
    void directoryReady(const quesail::SftpDirectory &directory);
    void progress(qint64 bytes);
    void jobDone(const QString &error);
    void forwardOpened(int id, const QString &mode, const QString &listen, const QString &target);
    void forwardClosed(int id, const QString &error);
    void telemetryOutput(const QString &output);
    void completionReady(const QString &prefix, const QString &kind, const QString &output);

private:
    void pollShell(QTimer* timer) {
        if (outputPending_) return;
        try {
            const auto result = session_->pollShell();
            if (!result.bytes.isEmpty()) {
                outputPending_ = true;
                emit shellOutput(result.bytes);
            }
            if (result.finished) {
                timer->stop();
                session_.reset();
                emit shellEnded(quesail::trText(QString("Shell 已退出（状态 %1）")).arg(result.exitStatus));
            }
        } catch (const std::exception &error) {
            timer->stop();
            session_.reset();
            emit connectFailed(QString::fromUtf8(error.what()));
        }
    }

    Profile profile_;
    std::unique_ptr<Session> session_;
    std::map<int, std::unique_ptr<quesail::SshPortForwardHandle>> forwards_;
    int nextForwardId_ = 1;
    QTimer *forwardTimer_ = nullptr, *fileKeepAlive_ = nullptr;
    bool outputPending_ = false;
};

struct WorkerThread {
    QThread* thread = nullptr;
    Worker* worker = nullptr;

    Worker* start(const Profile& profile) {
        thread = new QThread;
        worker = new Worker(profile);
        worker->moveToThread(thread);
        QObject::connect(thread, &QThread::finished, worker, &QObject::deleteLater);
        QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();
        return worker;
    }

    void stop(QObject* receiver) {
        if (!worker) return;
        QObject::disconnect(worker, nullptr, receiver, nullptr);
        thread->quit();
        worker = nullptr;
        thread = nullptr;
    }
};

QString childPath(const QString &parent, const QString &name) {
    return parent.endsWith('/') ? parent + name : parent + '/' + name;
}

QString readName(QWidget* owner, const QString &title, const QString &initial = {}) {
    return quesail::ui::promptSftpItemName(owner, title, initial);
}

class LocalFilesView final : public QTreeView {
public:
    std::function<bool(QObject*)> acceptsRemote;
    std::function<void(const QModelIndex&)> downloadHere;
protected:
    void dragEnterEvent(QDragEnterEvent *event) override { acceptRemote(event); }
    void dragMoveEvent(QDragMoveEvent *event) override { acceptRemote(event); }
    void dropEvent(QDropEvent *event) override {
        if (!acceptRemote(event)) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        downloadHere(indexAt(event->position().toPoint()));
#else
        downloadHere(indexAt(event->pos()));
#endif
    }
private:
    bool acceptRemote(QDropEvent *event) {
        const bool accepted = acceptsRemote && acceptsRemote(event->source());
        if (accepted) event->acceptProposedAction();
        else event->ignore();
        return accepted;
    }
};

class LocalFileModel final : public QFileSystemModel {
public:
    using QFileSystemModel::QFileSystemModel;
    QVariant headerData(int section, Qt::Orientation direction, int role) const override {
        if (direction == Qt::Horizontal && role == Qt::DisplayRole) {
            if (section == 0) return quesail::trText(QStringLiteral("名称"));
            if (section == 1) return quesail::trText(QStringLiteral("大小"));
        }
        return QFileSystemModel::headerData(section, direction, role);
    }
};

class RemoteFilesView final : public QTreeWidget {
public:
    std::function<bool()> canTransfer;
    std::function<void(const QList<QUrl>&, QTreeWidgetItem*)> uploadHere;
protected:
    void startDrag(Qt::DropActions) override {
        if (!canTransfer || !canTransfer()) return;
        const auto items = selectedItems();
        if (items.isEmpty() || std::any_of(items.cbegin(), items.cend(), [](const auto *item) {
                return item->data(0, Qt::UserRole + 1).toBool();
            })) return;
        QDrag drag(this);
        auto *mime = new QMimeData;
        mime->setData("application/x-quesail-sftp-file", "file");
        drag.setMimeData(mime);
        drag.exec(Qt::CopyAction);
    }
    void dragEnterEvent(QDragEnterEvent *event) override { acceptFiles(event); }
    void dragMoveEvent(QDragMoveEvent *event) override { acceptFiles(event); }
    void dropEvent(QDropEvent *event) override {
        if (!acceptFiles(event)) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        uploadHere(event->mimeData()->urls(), itemAt(event->position().toPoint()));
#else
        uploadHere(event->mimeData()->urls(), itemAt(event->pos()));
#endif
    }
private:
    bool acceptFiles(QDropEvent *event) {
        const bool accepted = canTransfer && canTransfer() && event->mimeData()->hasUrls();
        if (accepted) { event->setDropAction(Qt::CopyAction); event->accept(); }
        else event->ignore();
        return accepted;
    }
};
}

class SshPane::State {
public:
    State(SshPane* pane, QWidget* content, TrustHostKey trust, std::function<void()> status,
          RequestSplit split, SshViewMode viewMode)
        : pane_(pane), content_(content), trust_(std::move(trust)), statusChanged_(std::move(status)), viewMode_(viewMode) {
        qRegisterMetaType<quesail::SftpDirectory>();
        commandGuard_ = std::make_shared<quesail::ui::SshCommandGuard>();
        auto* root = new QVBoxLayout(content);
        root->setContentsMargins(4, 3, 4, 3);
        root->setSpacing(3);
        auto* header = new QHBoxLayout;
        header->setContentsMargins(2, 0, 2, 0);
        header->setSpacing(6);
        auto* icon = new QLabel;
        icon->setPixmap(quesail::ui::quickActionIcon(Icon::Terminal).pixmap(22, 22));
        header->addWidget(icon);
        auto* titles = new QVBoxLayout;
        titles->setSpacing(0);
        host_ = label("sshEndpoint");
        status_ = label("sshStatus");
        auto titleFont = host_->font();
        titleFont.setBold(true);
        host_->setFont(titleFont);
        titles->addWidget(host_);
        route_ = label("sshRoute");
        route_->setWordWrap(true);
        route_->hide();
        titles->addWidget(route_);
        titles->addWidget(status_);
        header->addLayout(titles, 1);
        reconnect_ = button(header, "重连", "sshReconnect", Icon::Refresh, [this] { reconnect(); });
        disconnect_ = button(header, "断开", "sshDisconnect", Icon::Disconnect, [this] { stop("已断开"); });
        if (split && !pane_->split_ && viewMode_ != SshViewMode::SftpOnly)
            button(header, "分屏", "sshSplit", Icon::Columns, [this, split] {
                QMenu menu(pane_);
                menu.addAction("左右分屏", pane_, [this, split] { split(pane_, Qt::Horizontal); });
                menu.addAction("上下分屏", pane_, [this, split] { split(pane_, Qt::Vertical); });
                menu.exec(QCursor::pos());
            });
        if (pane_->split_) button(header, "关闭分屏", "sshCloseSplit", Icon::Close, [this] { pane_->closeSplit(); });
        root->addLayout(header);

        tabs_ = new QTabWidget;
        tabs_->setObjectName("sshWorkspaceTabs");
        tabs_->setDocumentMode(true);
        notice_ = label("sshNotice");
        buildTerminal();
        buildFiles();
        buildForwards();
        if (viewMode_ == SshViewMode::TerminalOnly) {
            tabs_->setTabVisible(1, false);
            tabs_->setTabVisible(2, false);
            tabs_->setCurrentIndex(0);
            if (tabs_->tabBar()) tabs_->tabBar()->setVisible(false);
        } else if (viewMode_ == SshViewMode::SftpOnly) {
            tabs_->setTabVisible(0, false);
            tabs_->setTabVisible(2, false);
            tabs_->setCurrentIndex(1);
            if (tabs_->tabBar()) tabs_->tabBar()->setVisible(false);
            follow_->hide();
            showLocalDirectory(localDirectory_);
        }
        root->addWidget(tabs_, 1);
        notice_->setWordWrap(true);
        notice_->hide();
        root->addWidget(notice_);
        watermark_ = new quesail::ui::EnvWatermarkOverlay(content_);
        watermark_->setObjectName(QStringLiteral("sshProdWatermarkOverlay"));
        quesail::ui::bindThemeRefresh(pane_, [this] { applyHostEnvironmentStyle(); });
        QObject::connect(tabs_, &QTabWidget::currentChanged, pane_, [this](int tab) {
            if (tab != 1) return;
            if (localModel_->rootPath().isEmpty()) showLocalDirectory(localDirectory_);
            if (online_ && !busy_ && !followDirectory() && directory_.isEmpty()) list(".");
        });
        terminal_->resized = [this](int columns, int rows) {
            call(shell_, [size = QSize(columns, rows)](Worker* worker) { worker->resize(size); });
        };
        terminal_->directoryReported = [this](const QString &host, const QString &path) {
            if (!online_ || (!host.isEmpty() && host.compare(profile_.ssh.host, Qt::CaseInsensitive))) return;
            terminalDirectory_ = path;
            followDirectory();
        };
        editWatcher_ = new QFileSystemWatcher(pane_);
        for (auto signal : {&QFileSystemWatcher::fileChanged, &QFileSystemWatcher::directoryChanged})
            QObject::connect(editWatcher_, signal, pane_, [this] { if (autoSave_->isChecked()) editTimer_->start(400); });
        editTimer_ = new QTimer(pane_);
        editTimer_->setSingleShot(true);
        QObject::connect(editTimer_, &QTimer::timeout, pane_, [this] {
            if (edit_ && !editConflict_ && autoSave_->isChecked() && online_) {
                if (busy_) editTimer_->start(400);
                else saveRemoteEdit(false);
            }
        });
    }

    ~State() { release(); }

    void start(Profile profile, bool allowStartup = true, bool connectNow = true) {
        stop({});
        profile_ = std::move(profile);
        if (bookmarksRateBar_) bookmarksRateBar_->setStoreContext(profile_.credentialStorePath, profile_.id);
        if (snippetsDrawer_) snippetsDrawer_->setStorePath(profile_.credentialStorePath);
        const auto environment = quesail::sshEnvironmentLabel(profile_.ssh.environment);
        host_->setText(endpoint(profile_.ssh) + (environment.isEmpty() ? QString{} : QString("  [%1]").arg(environment)));
        applyHostEnvironmentStyle();
        const quesail::SshEnvironment effectiveSshEnv = effectiveSshEnvironment();
        terminal_->setSshEnvironment(effectiveSshEnv);
        if (watermark_) {
            const bool isProd = profile_.environment == quesail::ConnectionEnvironment::Production ||
                                profile_.ssh.environment == quesail::SshEnvironment::Production;
            const QString connLabel = !profile_.name.trimmed().isEmpty()
                ? profile_.name.trimmed()
                : endpoint(profile_.ssh);
            watermark_->configure(isProd ? quesail::ConnectionEnvironment::Production
                                         : quesail::ConnectionEnvironment::Unspecified,
                                  connLabel,
                                  profile_.ssh.user);
        }
        {
            const QSignalBlocker block(autoSave_);
            autoSave_->setChecked(profile_.ssh.environment != quesail::SshEnvironment::Production &&
                                 QSettings().value(autoSaveKey(), false).toBool());
        }
        QStringList hops{QStringLiteral("本机")};
        for (const auto &hop : std::as_const(profile_.sshJumps)) hops << endpoint(hop);
        hops << endpoint(profile_.ssh);
        route_->setText(hops.join("  →  "));
        route_->setVisible(!profile_.sshJumps.isEmpty());
        terminal_->reset();
        setNotice({});
        if (!connectNow) {
            status_->setText("布局已恢复 · 点击重连以连接");
            updateActions();
            return;
        }
        status_->setText("正在连接…");
        waiting_ = true;
        updateActions();
        auto* worker = shell_.start(profile_);
        const auto generation = generation_;
        QObject::connect(worker, &Worker::connecting, pane_, [this, generation](int index) {
            if (generation != generation_ || profile_.sshJumps.isEmpty()) return;
            status_->setText(index < profile_.sshJumps.size() ? quesail::trText(QString("正在验证第 %1 跳 · %2"))
                .arg(index + 1).arg(endpoint(profile_.sshJumps.at(index))) : QStringLiteral("正在验证目标主机…"));
        });
        QObject::connect(worker, &Worker::connected, pane_, [this, generation](const QString &banner) {
            if (generation != generation_) return;
            waiting_ = false;
            online_ = true;
            authenticated_ = true;
            status_->setText(banner.isEmpty() ? QStringLiteral("已连接") : quesail::trText(QString("已连接 · %1")).arg(banner));
            statusChanged_();
            wireFiles();
            updateActions();
            if (tabs_->currentIndex() == 1 && !followDirectory()) list(".");
        });
        QObject::connect(worker, &Worker::x11Status, pane_, [this, generation](bool active, const QString &message) {
            if (generation != generation_) return;
            status_->setText(quesail::trText(active ? QStringLiteral("%1 · X11 已启用") : QStringLiteral("%1 · X11 未启用"))
                                 .arg(status_->text()));
            if (!message.isEmpty()) status_->setToolTip(message);
        });
        QObject::connect(worker, &Worker::untrusted, pane_, [this, generation, allowStartup](const QString &key, const QString &fingerprint, bool mismatch, int hop) {
            if (generation != generation_) return;
            const auto &options = hop >= 0 ? profile_.sshJumps.at(hop) : profile_.ssh;
            const auto stage = hop >= 0 ? quesail::trText(QString("第 %1 跳")).arg(hop + 1) : quesail::trText(QStringLiteral("目标主机"));
            const auto details = QString("%1 · %2\n%3").arg(stage, endpoint(options), fingerprint);
            stop("尚未连接");
            if (mismatch) {
                setNotice(quesail::trText(QStringLiteral("SSH 主机密钥发生变化。请核实指纹后，在连接设置中重新测试。\n%1")).arg(details));
                return;
            }
            if (QMessageBox::question(pane_, quesail::trText(QStringLiteral("核对 SSH 主机密钥")),
                    quesail::trText(QStringLiteral("%1\n\n请通过可信渠道核对指纹。是否信任此主机并继续连接？")).arg(details),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            const QString targetHopId = hop >= 0
                ? (!options.hopProfileId.isEmpty() ? options.hopProfileId : profile_.ssh.jumpIds.value(hop))
                : profile_.id;
            if (trust_(targetHopId, key)) {
                auto trusted = profile_;
                if (hop >= 0) trusted.sshJumps[hop].hostKey = key;
                else trusted.ssh.hostKey = key;
                start(std::move(trusted), allowStartup);
            }
        });
        QObject::connect(worker, &Worker::connectFailed, pane_, [this, generation](const QString &error) {
            if (generation != generation_) return;
            stop("连接已断开");
            setNotice(error);
        });
        QObject::connect(worker, &Worker::shellReady, pane_, [this, generation] {
            if (generation != generation_) return;
            terminal_->setSender([this](QByteArray bytes) {
                call(shell_, [bytes = std::move(bytes)](Worker* worker) { worker->send(bytes); });
            });
            if (tabs_->currentIndex() == 0) terminal_->setFocus(Qt::OtherFocusReason);
        });
        QObject::connect(worker, &Worker::shellOutput, pane_, [this, generation](const QByteArray &bytes) {
            if (generation != generation_) return;
            terminal_->output(bytes);
            call(shell_, [](Worker* worker) { worker->acknowledge(); });
        });
        QObject::connect(worker, &Worker::sendFailed, pane_, [this, generation](const QString &error) {
            if (generation == generation_) setNotice(error);
        });
        QObject::connect(worker, &Worker::shellEnded, pane_, [this, generation](const QString &message) {
            if (generation != generation_) return;
            terminal_->setSender({});
            setNotice(message);
        });
        connectionCancel_ = quesail::cancellation();
        const auto startup = (allowStartup && viewMode_ != SshViewMode::SftpOnly && profile_.ssh.runStartupCommand)
            ? profile_.ssh.startupCommand
            : QString{};
        call(shell_, [size = terminal_->cells(), cancel = connectionCancel_, startup](Worker* worker) {
            worker->connectShell(size, cancel, startup);
        });
    }

    void stop(const QString &status) {
        const bool notify = online_;
        release();
        online_ = waiting_ = busy_ = false;
        terminal_->setSender({});
        status_->setText(status);
        directory_.clear();
        terminalDirectory_.clear();
        followedDirectory_.clear();
        remotePath_->clear();
        filesTree_->clear();
        {
            const QSignalBlocker block(folders_);
            folders_->clear();
        }
        forwardsTree_->clear();
        updateActions();
        if (notify) statusChanged_();
        if (telemetryTimer_) telemetryTimer_->stop();
        if (telemetryBar_) telemetryBar_->clear();
        prevTelemetry_ = {};
        hasPrevTelemetry_ = false;
    }

    bool active() const { return online_ || waiting_; }
    bool connected() const { return online_; }
    void reconnect(bool startup = false) {
        auto profile = resolveProfile && !authenticated_ ? resolveProfile() : std::optional{profile_};
        if (!profile) return;
        if (startup) {
            if (profile->ssh.startupCommand.trimmed().isEmpty()) {
                setNotice("这个连接尚未保存登录命令。");
                return;
            }
            const auto scope = quesail::sshEnvironmentLabel(profile->ssh.environment);
            if (!confirmTransfer("重连并执行登录命令",
                    quesail::trText(QString("%1  %2\n将重新打开 SSH 会话并执行以下命令。\n\n%3"))
                        .arg(scope, endpoint(profile->ssh), profile->ssh.startupCommand))) return;
            profile->ssh.runStartupCommand = true;
        }
        start(std::move(*profile), startup);
    }
    ResolveProfile resolveProfile;
    QJsonObject view() const {
        const QString mode = viewMode_ == SshViewMode::TerminalOnly ? QStringLiteral("terminal")
            : viewMode_ == SshViewMode::SftpOnly ? QStringLiteral("sftp")
                                                 : QStringLiteral("all");
        return {{"profileId", profile_.id}, {"view", tabs_->currentIndex()},
                {"followTerminal", follow_->isChecked()}, {"viewMode", mode},
                {"terminalTheme", terminal_->terminalThemeId()},
                {"semanticPreset", terminal_->semanticHighlightPreset()}};
    }
    void restoreView(const QJsonObject &state) {
        follow_->setChecked(viewMode_ == SshViewMode::LegacyAll && state["followTerminal"].toBool());
        if (const QString themeId = state["terminalTheme"].toString(); !themeId.isEmpty() && terminalThemeSelect_) {
            const int idx = terminalThemeSelect_->findData(themeId);
            if (idx >= 0)
                terminalThemeSelect_->setCurrentIndex(idx);
        }
        if (const QString presetId = state["semanticPreset"].toString(); !presetId.isEmpty() && semanticPresetSelect_) {
            const int idx = semanticPresetSelect_->findData(presetId);
            if (idx >= 0)
                semanticPresetSelect_->setCurrentIndex(idx);
        }
        if (viewMode_ == SshViewMode::TerminalOnly)
            tabs_->setCurrentIndex(0);
        else if (viewMode_ == SshViewMode::SftpOnly)
            tabs_->setCurrentIndex(1);
        else
            tabs_->setCurrentIndex(qBound(0, state["view"].toInt(), tabs_->count() - 1));
    }
    bool usesProfile(const QString &id) const { return profile_.id == id || profile_.ssh.jumpIds.contains(id); }
    quesail::SshEnvironment profileEnvironment() const { return profile_.ssh.environment; }
    quesail::ui::EnvWatermarkOverlay *watermarkOverlay() const { return watermark_; }
    void focusTerminal() {
        if (viewMode_ == SshViewMode::SftpOnly) return;
        tabs_->setCurrentIndex(0);
        terminal_->setFocus(Qt::ShortcutFocusReason);
    }
    void setCursorAppearance(SshCursorStyle style, bool blinking) { terminal_->setCursorAppearance(style, blinking); }

private:
    static QString endpoint(const quesail::SshConnectionOptions &options) {
        return QString("%1@%2:%3").arg(options.user, options.host).arg(options.port);
    }

    void showKeys() {
        const bool deploy = online_;
        const auto path = chooseSshKey(pane_, profile_.ssh.keyFile, deploy ? QStringLiteral("部署到当前主机")
                                                                         : QStringLiteral("复制私钥路径"));
        if (path.isEmpty()) return;
        if (!deploy) { QApplication::clipboard()->setText(path); return; }
        if (!online_) { setNotice("请重新连接后再部署公钥。"); return; }
        if (busy_) { setNotice("请等当前 SFTP 操作完成后再部署公钥。"); return; }
        const QString resolvedKey = quesail::expandLocalPath(path);
        QFile publicKey(resolvedKey + ".pub");
        if (!publicKey.open(QIODevice::ReadOnly) || publicKey.size() > 16384) {
            setNotice("无法读取所选密钥的配对公钥。");
            return;
        }
        const auto key = publicKey.read(16385);
        const auto fingerprint = quesail::sshPublicKeyFingerprint(key);
        if (fingerprint.isEmpty()) { setNotice("所选公钥无效。"); return; }
        if (!confirmTransfer("部署 SSH 公钥", quesail::trText(QString("向 %1 的 ~/.ssh/authorized_keys 追加以下公钥，并尝试以此密钥登录。\n\n%2"))
                .arg(host_->text(), fingerprint))) return;
        auto verification = profile_;
        verification.ssh.authentication = quesail::SshAuthentication::PublicKey;
        verification.ssh.password.clear();
        verification.ssh.passphrase = profile_.ssh.keyFile == path ? profile_.ssh.passphrase : QString{};
        verification.ssh.keyFile = resolvedKey;
        if (verification.ssh.passphrase.isEmpty() && !quesail::hasSshKeychainPassphrase(resolvedKey)) {
            bool accepted = false;
            verification.ssh.passphrase = QInputDialog::getText(pane_, "验证新密钥",
                "请输入私钥密码。未加密的私钥可留空。", QLineEdit::Password, {}, &accepted);
            if (!accepted) return;
        }
        const auto result = std::make_shared<QString>();
        fileJob(directory_, [result, key, verification](Session &session, const auto &) {
            const bool deployed = session.authorizePublicKey(key);
            const auto status = deployed ? QStringLiteral("公钥已写入") : QStringLiteral("服务端已存在此公钥");
            try {
                quesail::openSshSession(verification);
                *result = quesail::trText(QStringLiteral("%1 · 公钥登录验证成功")).arg(status);
            } catch (const std::exception &e) {
                *result = quesail::trText(QStringLiteral("%1 · 登录验证失败：%2")).arg(status, QString::fromUtf8(e.what()));
            }
        }, false, [this, result](const QString &error) {
            if (error.isEmpty()) setNotice(*result);
        });
    }

    void showCommands() {
        quesail::ui::Dialog dialog(pane_);
        dialog.setWindowTitle("SSH 命令");
        dialog.resize(590, 410);
        auto *layout = new QVBoxLayout(&dialog);
        auto *scope = label("sshCommandTarget");
        scope->setText(host_->text());
        layout->addWidget(scope);
        auto *lists = new QTabWidget;
        auto *snippets = new QListWidget;
        snippets->setObjectName("sshCommandSnippets");
        auto *history = new QListWidget;
        lists->addTab(snippets, "命令片段");
        lists->addTab(history, "本地历史");
        layout->addWidget(lists, 1);
        auto *input = new TextInput;
        input->setObjectName("sshCommandInput");
        input->setAccessibleName("SSH 命令内容");
        input->setPlaceholderText("输入一行 Shell 命令");
        input->setMaxLength(4096);
        input->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        layout->addWidget(input);
        auto *remember = new quesail::ui::CheckBox("记录通过此窗口执行的命令");
        remember->setToolTip("请勿在命令中保存密码、令牌等凭据。终端输入和输出不会进入历史。");
        layout->addWidget(remember);
        auto *error = label("sshCommandFeedback");
        error->setWordWrap(true);
        layout->addWidget(error);
        const auto storageKey = "ssh-commands/" + profile_.id;
        const auto storagePath = profile_.credentialStorePath;
        try {
            if (!storagePath.isEmpty()) {
                const auto json = QJsonDocument::fromJson(quesail::LocalStore(storagePath).document(storageKey)
                                                              .value_or(QByteArray{})).object();
                remember->setChecked(json["remember"].toBool());
                for (const auto &value : json["snippets"].toArray()) snippets->addItem(value.toString());
                for (const auto &value : json["history"].toArray()) history->addItem(value.toString());
            }
        } catch (const std::exception &e) {
            error->setText(QString::fromUtf8(e.what()));
            dialog.exec();
            return;
        }
        auto *suggestions = new QStringListModel(input);
        auto *completer = new QCompleter(suggestions, input);
        completer->setCompletionMode(QCompleter::PopupCompletion);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        input->setCompleter(completer);
        quesail::ui::stylePopupList(*completer->popup());
        const auto suggest = [&] {
            QStringList commands;
            for (const auto *list : {snippets, history})
                for (int row = 0; row < list->count(); ++row) commands << list->item(row)->text();
            commands.removeDuplicates();
            suggestions->setStringList(commands);
        };
        suggest();
        const auto save = [&] {
            suggest();
            if (storagePath.isEmpty()) return;
            const auto entries = [](QListWidget *list) {
                QJsonArray result;
                for (int row = 0; row < list->count(); ++row) result.append(list->item(row)->text());
                return result;
            };
            try {
                const QJsonObject json{{"remember", remember->isChecked()}, {"snippets", entries(snippets)},
                                       {"history", entries(history)}};
                quesail::LocalStore(storagePath).putDocument(storageKey, QJsonDocument(json).toJson(QJsonDocument::Compact));
            } catch (const std::exception &e) {
                error->setText(QString::fromUtf8(e.what()));
            }
        };
        for (auto *list : {snippets, history})
            QObject::connect(list, &QListWidget::currentTextChanged, input, &QLineEdit::setText);
        QObject::connect(remember, &QCheckBox::toggled, &dialog, save);
        auto *manage = new QHBoxLayout;
        const auto action = [&](QHBoxLayout *row, const QString &text, const QString &name, Icon icon, auto run) {
            auto *control = new Button(text, name, icon);
            row->addWidget(control);
            QObject::connect(control, &Button::clicked, &dialog, run);
            return control;
        };
        action(manage, "保存片段", "sshSaveCommand", Icon::Document, [&] {
            const auto command = input->text().trimmed();
            if (command.isEmpty() || !snippets->findItems(command, Qt::MatchExactly).isEmpty()) return;
            if (snippets->count() >= 100) { error->setText("最多保存 100 个命令片段。"); return; }
            snippets->addItem(command);
            save();
        })->setEnabled(!storagePath.isEmpty());
        action(manage, "删除所选", "sshDeleteCommand", Icon::Remove, [&] {
            auto *list = lists->currentIndex() == 0 ? snippets : history;
            delete list->takeItem(list->currentRow());
            save();
        });
        action(manage, "清空历史", "sshClearHistory", Icon::Remove, [&] {
            if (QMessageBox::question(&dialog, "清空命令历史", "清除此连接的所有本地命令历史？",
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            history->clear();
            save();
        });
        manage->addStretch();
        bool startupRequested = false;
        if (!profile_.ssh.startupCommand.isEmpty())
            action(manage, "重连并执行登录命令", "sshRunStartup", Icon::Refresh, [&] {
                startupRequested = true;
                dialog.accept();
            })->setEnabled(!busy_ && !waiting_);
        layout->addLayout(manage);
        auto *footer = new QHBoxLayout;
        footer->addStretch();
        const auto send = [&](bool execute) {
            const auto command = input->text();
            if (execute && !confirmTransfer("执行 SSH 命令",
                    quesail::trText(QString("将命令发送到 %1 的当前终端。请确认 Shell 已就绪。\n\n%2")).arg(host_->text(), command))) return;
            if (!terminal_->insertCommand(command, execute)) {
                error->setText("请连接终端并输入一行有效的命令。");
                return;
            }
            if (execute && remember->isChecked()) {
                for (auto *previous : history->findItems(command, Qt::MatchExactly))
                    delete history->takeItem(history->row(previous));
                history->insertItem(0, command);
                while (history->count() > 100) delete history->takeItem(history->count() - 1);
                save();
            }
            dialog.accept();
            QTimer::singleShot(0, pane_, [this] { focusTerminal(); });
        };
        action(footer, "插入终端", "sshInsertCommand", Icon::Terminal, [&] { send(false); })->setEnabled(online_);
        action(footer, "执行", "sshRunCommand", Icon::Terminal, [&] { send(true); })->setEnabled(online_);
        action(footer, "关闭", "sshCloseCommands", Icon::Close, [&] { dialog.reject(); });
        layout->addLayout(footer);
        dialog.exec();
        if (startupRequested) reconnect(true);
    }

    void buildTerminal() {
        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(0, 2, 0, 0);
        layout->setSpacing(3);
        auto *actions = new QHBoxLayout;
        quesail::ui::compactToolbarRow(actions, 0, 0, 0);
        button(actions, "命令", "sshCommands", Icon::Terminal, [this] { showCommands(); });
        button(actions, "密钥", "sshKeys", Icon::Key, [this] { showKeys(); });
        button(actions, "广播", "sshToggleBroadcast", Icon::Message, [this] {
            broadcastBar_->setVisible(!broadcastBar_->isVisible());
            if (broadcastBar_->isVisible()) refreshBroadcastTargets();
        });
        button(actions, "片段", "sshToggleSnippets", Icon::Document, [this] {
            snippetsDrawer_->setVisible(!snippetsDrawer_->isVisible());
        });
        button(actions, "补全", "sshRemoteComplete", Icon::Search, [this] { requestRemoteCompletion(); });

        auto *themeLabel = label("sshTerminalThemeLabel");
        themeLabel->setText(QStringLiteral("配色"));
        terminalThemeSelect_ = new Select(page);
        terminalThemeSelect_->setObjectName(QStringLiteral("sshTerminalThemeSelect"));
        for (const auto &theme : quesail::ui::availableSshTerminalThemes())
            terminalThemeSelect_->addItem(theme.name, theme.id);

        auto *semanticLabel = label("sshSemanticPresetLabel");
        semanticLabel->setText(QStringLiteral("语义高亮"));
        semanticPresetSelect_ = new Select(page);
        semanticPresetSelect_->setObjectName(QStringLiteral("sshSemanticHighlightSelect"));
        semanticPresetSelect_->addItem(QStringLiteral("关闭高亮"), QStringLiteral("none"));
        for (const auto &preset : quesail::ui::availableSshSemanticPresets())
            semanticPresetSelect_->addItem(preset.name, preset.id);

        actions->addStretch();
        actions->addWidget(themeLabel);
        actions->addWidget(terminalThemeSelect_);
        actions->addWidget(semanticLabel);
        actions->addWidget(semanticPresetSelect_);
        button(actions, "查找", "sshSearchTerminal", Icon::Search, [this] {
            if (terminal_->searchRequested) terminal_->searchRequested();
        });
        layout->addLayout(actions);
        auto *searchBar = new QWidget(page);
        auto *row = new QHBoxLayout(searchBar);
        row->setContentsMargins(0, 0, 0, 0);
        auto *query = new TextInput;
        query->setObjectName("sshTerminalSearch");
        query->setPlaceholderText("查找终端输出");
        query->setMaxLength(256);
        row->addWidget(query, 1);
        auto *regex = new quesail::ui::CheckBox("正则");
        auto *matchCase = new quesail::ui::CheckBox("区分大小写");
        row->addWidget(regex);
        row->addWidget(matchCase);
        auto *count = label("sshSearchCount");
        row->addWidget(count);
        terminal_ = new SshTerminal(page);
        terminal_->setCommandGuard(commandGuard_);
        terminal_->confirmGuardedCommand = [this](const quesail::ui::SshGuardEvaluation &eval,
                                                  const QString &command) {
            return handleGuardedCommandPrompt(eval, command);
        };
        terminal_->commandGuardNoticed = [this](const quesail::ui::SshGuardEvaluation &eval,
                                                const QString &) {
            if (notice_ && !eval.summary.isEmpty()) {
                notice_->setText(quesail::trText(QStringLiteral("高危命令提醒：%1")).arg(eval.summary));
            }
        };
        zmodemBridge_ = new quesail::ui::SshTerminalZmodemBridge(
            terminal_, [this](const QByteArray &raw) { call(shell_, [raw](Worker *w) { w->send(raw); }); },
            [this](const QString &msg) { setNotice(msg); }, pane_);
        terminal_->zmodemTriggered = [this](quesail::ZmodemTrigger t, const QByteArray &b) { zmodemBridge_->handleTrigger(t, b); };
        terminal_->zmodemDataReceived = [this](const QByteArray &b) { zmodemBridge_->handleIncomingBytes(b); };

        const QString defaultTheme = quesail::activeThemeSpec().isDark
            ? QStringLiteral("quesail-dark")
            : QStringLiteral("quesail-light");
        const QString savedTheme = QSettings().value(QStringLiteral("ssh/terminalTheme"), defaultTheme).toString();
        const int themeIdx = terminalThemeSelect_->findData(savedTheme);
        terminalThemeSelect_->setCurrentIndex(themeIdx >= 0 ? themeIdx : 0);
        terminal_->setTerminalTheme(terminalThemeSelect_->currentData().toString());
        QObject::connect(terminalThemeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), pane_,
                         [this](int idx) {
                             if (idx < 0)
                                 return;
                             const QString id = terminalThemeSelect_->itemData(idx).toString();
                             QSettings().setValue(QStringLiteral("ssh/terminalTheme"), id);
                             terminal_->setTerminalTheme(id);
                         });

        const QString savedPreset =
            QSettings().value(QStringLiteral("ssh/semanticHighlightPreset"), QStringLiteral("general-ops")).toString();
        const int presetIdx = semanticPresetSelect_->findData(savedPreset);
        semanticPresetSelect_->setCurrentIndex(presetIdx >= 0 ? presetIdx : 0);
        terminal_->setSemanticHighlightPreset(semanticPresetSelect_->currentData().toString());
        QObject::connect(semanticPresetSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), pane_,
                         [this](int idx) {
                             if (idx < 0)
                                 return;
                             const QString id = semanticPresetSelect_->itemData(idx).toString();
                             QSettings().setValue(QStringLiteral("ssh/semanticHighlightPreset"), id);
                             terminal_->setSemanticHighlightPreset(id);
                         });
        auto find = [this, count](bool previous) {
            const auto matches = terminal_->findNext(previous);
            count->setText(matches >= 1000 ? QStringLiteral("1000+ 项") : quesail::trText(QString("%1 项")).arg(matches));
        };
        auto update = [this, query, regex, matchCase, find] {
            terminal_->setSearch(query->text(), regex->isChecked(), matchCase->isChecked());
            find(false);
        };
        button(row, "上一个", "sshFindPrevious", Icon::Up, [find] { find(true); });
        button(row, "下一个", "sshFindNext", Icon::Search, [find] { find(false); });
        button(row, "关闭查找", "sshCloseSearch", Icon::Close, [this, searchBar] {
            searchBar->hide(); terminal_->setSearch({}, false, false); terminal_->setFocus();
        });
        terminal_->searchRequested = [searchBar, query, update] {
            searchBar->show(); query->setFocus(); query->selectAll(); update();
        };
        QObject::connect(query, &QLineEdit::textChanged, pane_, update);
        QObject::connect(query, &QLineEdit::returnPressed, pane_, [find] { find(false); });
        QObject::connect(regex, &QCheckBox::toggled, pane_, update);
        QObject::connect(matchCase, &QCheckBox::toggled, pane_, update);
        searchBar->hide();
        layout->addWidget(searchBar);
        broadcastBar_ = new quesail::ui::SshBroadcastBar(page);
        broadcastBar_->hide();
        QObject::connect(broadcastBar_, &quesail::ui::SshBroadcastBar::broadcastCommandRequested,
                         pane_, [this](const QString &cmd, const QStringList &ids) { broadcastToSessions(cmd, ids); });
        layout->addWidget(broadcastBar_);
        auto *termSplit = new QSplitter(Qt::Horizontal, page);
        termSplit->setChildrenCollapsible(false);
        termSplit->addWidget(terminal_);
        snippetsDrawer_ = new quesail::ui::SshSnippetsDrawer(termSplit);
        snippetsDrawer_->hide();
        QObject::connect(snippetsDrawer_, &quesail::ui::SshSnippetsDrawer::commandRequested,
                         pane_, [this](const QString &cmd) {
                             if (online_) terminal_->insertCommand(cmd, false);
                         });
        termSplit->addWidget(snippetsDrawer_);
        termSplit->setStretchFactor(0, 1);
        termSplit->setSizes({760, 260});
        layout->addWidget(termSplit, 1);
        telemetryBar_ = new quesail::ui::SshTelemetryStatusBar(page);
        layout->addWidget(telemetryBar_);
        telemetryTimer_ = new QTimer(pane_);
        telemetryTimer_->setInterval(5000);
        QObject::connect(telemetryTimer_, &QTimer::timeout, pane_, [this] {
            if (online_ && !busy_ && tabs_->currentIndex() == 0 && viewMode_ != SshViewMode::SftpOnly)
                call(files_, [](Worker *w) { w->probeTelemetry(); });
        });
        tabs_->addTab(page, quesail::ui::quickActionIcon(Icon::Terminal, false), "终端");
    }
    static QLabel* label(const QString &name) {
        auto* result = new QLabel;
        result->setObjectName(name);
        result->setTextFormat(Qt::PlainText);
        return result;
    }

    Button* button(QHBoxLayout* row, const QString &text, const QString &name, Icon icon,
                   const std::function<void()> &action) {
        auto* widget = new Button(text, name, icon);
        row->addWidget(widget);
        QObject::connect(widget, &Button::clicked, pane_, action);
        return widget;
    }

    static QTreeWidget* tree(const QString &name, const QStringList &headers) {
        auto* result = new QTreeWidget;
        configureTree(result, name, headers);
        return result;
    }

    static void configureTree(QTreeWidget *result, const QString &name, const QStringList &headers) {
        result->setObjectName(name);
        result->setHeaderLabels(headers);
        result->setUniformRowHeights(true);
        result->setRootIsDecorated(false);
        result->setAlternatingRowColors(true);
        result->setSelectionMode(QAbstractItemView::SingleSelection);
        result->header()->setStretchLastSection(false);
        result->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        for (int i = 1; i < headers.size(); ++i)
            { result->header()->setSectionResizeMode(i, QHeaderView::Interactive); result->header()->resizeSection(i, 96); }
    }

    void buildFiles() {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(0, 6, 0, 0);
        auto* split = new QSplitter(Qt::Horizontal);
        split->setObjectName("sftpDualPane");
        split->setChildrenCollapsible(false);
        buildLocalFiles(split);
        auto* remotePane = new QWidget(split);
        auto* remoteLayout = new QVBoxLayout(remotePane);
        remoteLayout->setContentsMargins(4, 0, 0, 0);
        remoteLayout->addWidget(new QLabel("远程文件", remotePane));
        auto* location = new QHBoxLayout;
        up_ = button(location, "上一级", "sftpParent", Icon::Up, [this] { list(childPath(directory_, "..")); });
        remotePath_ = new TextInput;
        remotePath_->setObjectName("sftpPath");
        remotePath_->setAccessibleName("远程目录");
        remotePath_->setPlaceholderText("远程目录");
        location->addWidget(remotePath_, 1);
        refresh_ = button(location, "刷新", "sftpRefresh", Icon::Refresh, [this] { list(remotePath_->text()); });
        QObject::connect(remotePath_, &QLineEdit::returnPressed, pane_, [this] { list(remotePath_->text()); });
        remoteLayout->addLayout(location);
        bookmarksRateBar_ = new quesail::ui::SftpBookmarksRateBar(remotePane);
        bookmarksRateBar_->setCurrentRemotePathProvider([this] { return directory_; });
        QObject::connect(bookmarksRateBar_, &quesail::ui::SftpBookmarksRateBar::bookmarkJumpRequested,
                         pane_, [this](const QString &p) { if (online_ && !busy_) list(p); });
        QObject::connect(bookmarksRateBar_, &quesail::ui::SftpBookmarksRateBar::rateLimitChanged,
                         pane_, [this](qint64 bps) { rateLimitBytesPerSec_ = bps; });
        remoteLayout->addWidget(bookmarksRateBar_);
        follow_ = new quesail::ui::CheckBox("跟随终端目录");
        follow_->setObjectName("sftpFollowTerminal");
        follow_->setToolTip("接收当前 SSH 终端的 OSC 7 目录通知。可在帮助中查看 Bash 和 Zsh 设置。");
        QObject::connect(follow_, &QCheckBox::toggled, pane_, [this] {
            followedDirectory_.clear();
            followDirectory();
        });
        auto *integration = new QHBoxLayout;
        quesail::ui::compactToolbarRow(integration, 0, 0, 0);
        integration->addWidget(follow_);
        autoSave_ = new quesail::ui::CheckBox("自动上传编辑");
        autoSave_->setObjectName("sftpAutoSaveEdits");
        autoSave_->setToolTip("本地编辑器保存后自动上传。发现远端变化时暂停并保留本地文件。");
        integration->addWidget(autoSave_);
        QObject::connect(autoSave_, &QCheckBox::toggled, pane_, [this](bool enabled) {
            QSettings().setValue(autoSaveKey(), enabled);
            if (enabled && edit_) editTimer_->start(400);
        });
        integration->addStretch();
        editButton_ = button(integration, "远程编辑", "sftpRemoteEdit", Icon::Edit, [this] { showEditMenu(); });
        button(integration, "Shell 集成", "sftpShellIntegration", Icon::Terminal, [this] { showShellIntegration(); });
        remoteLayout->addLayout(integration);
        auto* tools = new QHBoxLayout;
        quesail::ui::compactToolbarRow(tools, 0, 0, 0);
        upload_ = button(tools, "上传", "sftpUpload", Icon::Import, [this]{ upload(); });
        download_ = button(tools, "下载", "sftpDownload", Icon::Export, [this]{ download(); });
        const QKeySequence uploadKey("Ctrl+Shift+U"), downloadKey("Ctrl+Shift+D");
        upload_->setToolTip(quesail::trText(QStringLiteral("上传 · %1")).arg(uploadKey.toString(QKeySequence::NativeText)));
        download_->setToolTip(quesail::trText(QStringLiteral("下载 · %1")).arg(downloadKey.toString(QKeySequence::NativeText)));
        auto *uploadShortcut = new QShortcut(uploadKey, page);
        auto *downloadShortcut = new QShortcut(downloadKey, page);
        uploadShortcut->setContext(Qt::WidgetWithChildrenShortcut);
        downloadShortcut->setContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(uploadShortcut, &QShortcut::activated, upload_, &QToolButton::click);
        QObject::connect(downloadShortcut, &QShortcut::activated, download_, &QToolButton::click);
        mkdir_ = button(tools, "新建目录", "sftpMkdir", Icon::NewFolder, [this]{
            const auto name = readName(pane_, "新建远程目录");
            if (name.isEmpty()) return;
            fileJob(directory_, [path = childPath(directory_, name)](Session &session, const auto&) {
                session.mkdir(path);
            }, true);
        });
        rename_ = button(tools, "重命名", "sftpRename", Icon::Edit, [this]{ rename(); });
        remove_ = button(tools, "删除", "sftpRemove", Icon::Remove, [this]{ remove(); });
        button(tools, "同步对比", "sftpSyncDiff", Icon::Compare, [this]{ showSyncDialog(); });
        button(tools, "跨服传输", "sftpCrossServer", Icon::Export, [this]{ showCrossServerDialog(); });
        tools->addStretch();
        cancel_ = button(tools, "暂停传输", "sftpCancel", Icon::Stop, [this] { if (transfer_) transfer_->store(true); });
        retry_ = button(tools, "继续传输", "sftpResume", Icon::Refresh, [this] { resumeTransfer(); });
        remoteLayout->addLayout(tools);
        auto* remoteSplit = new QSplitter(Qt::Horizontal);
        remoteSplit->setChildrenCollapsible(false);
        folders_ = tree("sftpDirectoryTree", {"远程目录"});
        folders_->setAccessibleName("SFTP 远程目录树");
        folders_->setRootIsDecorated(true);
        folders_->setMinimumWidth(140);
        folders_->setIndentation(12);
        filesTree_ = new RemoteFilesView;
        configureTree(filesTree_, "sftpFiles", {"名称", "大小", "修改时间"});
        filesTree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        filesTree_->setDragEnabled(true);
        filesTree_->setAcceptDrops(true);
        filesTree_->setDragDropMode(QAbstractItemView::DragDrop);
        filesTree_->setDefaultDropAction(Qt::CopyAction);
        filesTree_->canTransfer = [this] { return online_ && !busy_ && !directory_.isEmpty(); };
        filesTree_->uploadHere = [this](const QList<QUrl> &urls, QTreeWidgetItem *item) {
            QStringList paths;
            for (const auto &url : urls) {
                if (!url.isLocalFile()) { setNotice("请拖入本地文件。"); return; }
                paths << url.toLocalFile();
            }
            const auto target = item && item->data(0, Qt::UserRole + 1).toBool()
                ? childPath(directory_, item->data(0, Qt::UserRole).toString()) : directory_;
            uploadFiles(paths, target);
        };
        localFiles_->acceptsRemote = [this](QObject *source) { return source == filesTree_ && filesTree_->canTransfer(); };
        localFiles_->downloadHere = [this](const QModelIndex &index) {
            downloadFiles(index.isValid() && localModel_->isDir(index) ? localModel_->filePath(index) : localDirectory_);
        };
        remoteSplit->addWidget(folders_);
        remoteSplit->addWidget(filesTree_);
        remoteSplit->setStretchFactor(1, 1);
        remoteSplit->setSizes({145, 375});
        remoteLayout->addWidget(remoteSplit, 1);
        split->setStretchFactor(1, 1);
        split->setSizes({300, 680});
        layout->addWidget(split, 1);
        QObject::connect(folders_, &QTreeWidget::currentItemChanged, pane_, [this](QTreeWidgetItem* item) {
            if (!item) return;
            const auto path = item->data(0, Qt::UserRole).toString();
            if (path != directory_) list(path);
        });
        QObject::connect(folders_, &QTreeWidget::itemExpanded, pane_, [this](QTreeWidgetItem* item) {
            const auto path = item->data(0, Qt::UserRole).toString();
            if (path != directory_ && !item->data(0, Qt::UserRole + 1).toBool()) list(path);
        });
        QObject::connect(filesTree_, &QTreeWidget::itemSelectionChanged, pane_, [this]{ updateActions(); });
        QObject::connect(filesTree_, &QTreeWidget::itemActivated, pane_, [this](QTreeWidgetItem* item){
            if (item->data(0, Qt::UserRole + 1).toBool() || item->data(0, Qt::UserRole + 2).toBool())
                list(childPath(directory_, item->data(0, Qt::UserRole).toString()));
            else openRemoteEdit();
        });
        filesTree_->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(filesTree_, &QWidget::customContextMenuRequested, pane_, [this](const QPoint &point) {
            auto *item = filesTree_->itemAt(point);
            if (!item) return;
            if (!item->isSelected()) filesTree_->setCurrentItem(item);
            quesail::ui::ContextMenu menu(filesTree_);
            menu.addAction("下载到本地目录", download_, &QToolButton::click)->setEnabled(download_->isEnabled());
            menu.addAction("另存为", pane_, [this] { downloadAs(); })
                ->setEnabled(download_->isEnabled() && filesTree_->selectedItems().size() == 1);
            menu.addAction("用本地编辑器打开", pane_, [this] { openRemoteEdit(); })->setEnabled(canEditRemote());
            menu.addAction("在线预览", pane_, [this] { previewRemoteFile(); })->setEnabled(canEditRemote());
            menu.addAction("权限", pane_, [this] { changePermissions(); })
                ->setEnabled(filesTree_->canTransfer() && filesTree_->selectedItems().size() == 1 &&
                             !item->data(0, Qt::UserRole + 2).toBool() && item->data(0, Qt::UserRole + 4).toInt() >= 0);
            menu.addAction("重命名", rename_, &QToolButton::click)->setEnabled(rename_->isEnabled());
            menu.addAction("删除", remove_, &QToolButton::click)->setEnabled(remove_->isEnabled());
            menu.execAt(filesTree_->viewport()->mapToGlobal(point), filesTree_);
        });
        localFiles_->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(localFiles_, &QWidget::customContextMenuRequested, pane_, [this](const QPoint &point) {
            const auto index = localFiles_->indexAt(point);
            if (!index.isValid() || localModel_->isDir(index)) return;
            auto *selection = localFiles_->selectionModel();
            if (!selection->isSelected(index))
                selection->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            quesail::ui::ContextMenu menu(localFiles_);
            menu.addAction("上传到远程目录", upload_, &QToolButton::click)->setEnabled(upload_->isEnabled());
            menu.execAt(localFiles_->viewport()->mapToGlobal(point), localFiles_);
        });
        tabs_->addTab(page, quesail::ui::quickActionIcon(Icon::Folder, false), "SFTP 文件");
    }

    void buildLocalFiles(QSplitter *split) {
        auto *panel = new QWidget(split);
        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(0, 0, 4, 0);
        layout->addWidget(new QLabel("本地文件", panel));
        auto *row = new QHBoxLayout;
        button(row, "上一级", "sftpLocalParent", Icon::Up, [this] {
            QDir directory(localDirectory_);
            if (directory.cdUp()) showLocalDirectory(directory.absolutePath());
        });
        localPath_ = new TextInput;
        localPath_->setObjectName("sftpLocalPath");
        localPath_->setAccessibleName("本地目录");
        row->addWidget(localPath_, 1);
        button(row, "选择目录", "sftpChooseLocalDirectory", Icon::Folder, [this] {
            const auto path = QFileDialog::getExistingDirectory(
                pane_, "选择本地目录", quesail::ui::defaultOpenDirectory(pane_, localDirectory_));
            if (!path.isEmpty()) showLocalDirectory(path);
        });
        layout->addLayout(row);
        localFiles_ = new LocalFilesView;
        localFiles_->setObjectName("sftpLocalFiles");
        localFiles_->setAccessibleName("SFTP 本地文件列表");
        localFiles_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        localFiles_->setRootIsDecorated(false);
        localFiles_->setUniformRowHeights(true);
        localFiles_->setAlternatingRowColors(true);
        localFiles_->setDragEnabled(true);
        localFiles_->setAcceptDrops(true);
        localFiles_->setDragDropMode(QAbstractItemView::DragDrop);
        localFiles_->setDefaultDropAction(Qt::CopyAction);
        localModel_ = new LocalFileModel(localFiles_);
        localModel_->setReadOnly(true);
        localModel_->setFilter(QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot);
        localFiles_->setModel(localModel_);
        localFiles_->hideColumn(2);
        localFiles_->hideColumn(3);
        localFiles_->header()->setStretchLastSection(false);
        localFiles_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        localFiles_->header()->setSectionResizeMode(1, QHeaderView::Interactive); localFiles_->header()->resizeSection(1, 90);
        layout->addWidget(localFiles_, 1);
        QObject::connect(localPath_, &QLineEdit::returnPressed, pane_, [this] { showLocalDirectory(localPath_->text()); });
        QObject::connect(localFiles_, &QTreeView::activated, pane_, [this](const QModelIndex &item) {
            if (localModel_->isDir(item)) showLocalDirectory(localModel_->filePath(item));
        });
        localDirectory_ = QDir::homePath();
        localPath_->setText(localDirectory_);
    }

    void showLocalDirectory(const QString &path) {
        const QFileInfo directory(path);
        if (!directory.isDir()) {
            setNotice("请选择可用的本地目录。");
            return;
        }
        localDirectory_ = directory.absoluteFilePath();
        localFiles_->setRootIndex(localModel_->setRootPath(localDirectory_));
        localPath_->setText(localDirectory_);
    }

    static QTreeWidgetItem* newDirectory(const QString &name, const QString &path) {
        auto* item = new QTreeWidgetItem({name});
        item->setData(0, Qt::UserRole, path);
        item->setIcon(0, quesail::ui::quickActionIcon(Icon::Folder, false));
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        return item;
    }

    QTreeWidgetItem* directoryItem(const QString &path) {
        auto* item = folders_->topLevelItem(0);
        if (!item) {
            item = newDirectory("/", "/");
            folders_->addTopLevelItem(item);
        }
        QString absolute = "/";
        for (const auto &segment : path.split('/', Qt::SkipEmptyParts)) {
            absolute = childPath(absolute, segment);
            QTreeWidgetItem* child = nullptr;
            for (int i = 0; i < item->childCount(); ++i)
                if (item->child(i)->data(0, Qt::UserRole).toString() == absolute) {
                    child = item->child(i);
                    break;
                }
            if (!child) {
                child = newDirectory(segment, absolute);
                item->addChild(child);
            }
            item->setExpanded(true);
            item = child;
        }
        return item;
    }

    void updateDirectoryTree(const quesail::SftpDirectory &result) {
        const QSignalBlocker block(folders_);
        auto* item = directoryItem(result.path);
        QSet<QString> names;
        for (const auto &entry : result.entries)
            if (entry.directory) names.insert(entry.name);
        for (int i = item->childCount() - 1; i >= 0; --i) {
            const auto name = item->child(i)->text(0);
            if (!names.remove(name) && !result.truncated) delete item->takeChild(i);
        }
        for (const auto &name : names)
            item->addChild(newDirectory(name, childPath(result.path, name)));
        item->sortChildren(0, Qt::AscendingOrder);
        item->setData(0, Qt::UserRole + 1, true);
        item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicatorWhenChildless);
        item->setExpanded(true);
        folders_->setCurrentItem(item);
        folders_->scrollToItem(item);
    }

    void buildForwards() {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        auto* tools = new QHBoxLayout;
        quesail::ui::compactToolbarRow(tools, 0, 0, 0);
        addForward_ = button(tools, "添加端口转发", "sshAddForward", Icon::Add, [this]{ addForward(); });
        stopForward_ = button(tools, "停止转发", "sshStopForward", Icon::Stop, [this] {
            auto* item = forwardsTree_->currentItem();
            if (!online_ || busy_ || !item) return;
            const int id = item->data(0, Qt::UserRole).toInt();
            setBusy(true);
            call(files_, [id](Worker* worker){ worker->stopForward(id); });
        });
        tools->addStretch();
        layout->addLayout(tools);
        forwardsTree_ = tree("sshForwards", {"类型", "监听地址", "目标/说明"});
        layout->addWidget(forwardsTree_, 1);
        QObject::connect(forwardsTree_, &QTreeWidget::itemSelectionChanged, pane_, [this]{ updateActions(); });
        auto* description = label("sshForwardHint");
        description->setText("支持本地转发 (-L)、远程转发 (-R) 与动态 SOCKS5 代理 (-D)。");
        description->setWordWrap(true);
        layout->addWidget(description);
        tabs_->addTab(page, quesail::ui::quickActionIcon(Icon::Network, false), "端口转发");
    }

    void addForward() {
        if (!online_ || busy_) return;
        quesail::ui::Dialog dialog(pane_);
        dialog.setWindowTitle("添加 SSH 端口转发");
        auto* layout = new QVBoxLayout(&dialog);
        auto* form = new QFormLayout;
        auto* mode = new Select;
        mode->addItem(quesail::sshForwardModeLabel(quesail::SshForwardMode::Local), int(quesail::SshForwardMode::Local));
        mode->addItem(quesail::sshForwardModeLabel(quesail::SshForwardMode::Remote), int(quesail::SshForwardMode::Remote));
        mode->addItem(quesail::sshForwardModeLabel(quesail::SshForwardMode::Dynamic), int(quesail::SshForwardMode::Dynamic));
        auto* bindHost = new TextInput;
        bindHost->setText("127.0.0.1");
        auto* local = new NumberInput;
        local->setRange(0, 65535);
        local->setSpecialValueText("自动分配");
        auto* host = new TextInput;
        host->setText("127.0.0.1");
        auto* remote = new NumberInput;
        remote->setRange(1, 65535);
        remote->setValue(5432);
        form->addRow("转发模式", mode);
        form->addRow("绑定地址", bindHost);
        form->addRow("监听端口", local);
        form->addRow("目标主机", host);
        form->addRow("目标端口", remote);
        auto toggleDynamic = [=] {
            const bool isDyn = static_cast<quesail::SshForwardMode>(mode->currentData().toInt()) == quesail::SshForwardMode::Dynamic;
            host->setEnabled(!isDyn);
            remote->setEnabled(!isDyn);
        };
        QObject::connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, toggleDynamic);
        toggleDynamic();
        layout->addLayout(form);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Ok)->setText("启动转发");
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            const auto m = static_cast<quesail::SshForwardMode>(mode->currentData().toInt());
            if (m != quesail::SshForwardMode::Dynamic && host->text().trimmed().isEmpty()) { host->setFocus(); return; }
            dialog.accept();
        });
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        if (dialog.exec() != QDialog::Accepted || !online_ || busy_) return;
        quesail::SshPortForwardRule rule;
        rule.mode = static_cast<quesail::SshForwardMode>(mode->currentData().toInt());
        rule.bindHost = bindHost->text().trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : bindHost->text().trimmed();
        rule.bindPort = local->value();
        rule.targetHost = host->text().trimmed();
        rule.targetPort = remote->value();
        rule.autoStart = true;
        setBusy(true);
        call(files_, [rule](Worker* worker) {
            worker->startForward(rule);
        });
    }

    void wireFiles() {
        auto* worker = files_.start(profile_);
        const auto generation = generation_;
        QObject::connect(worker, &Worker::directoryReady, pane_, [this, generation](const quesail::SftpDirectory &result){
            if (generation != generation_) return;
            directory_ = result.path;
            remotePath_->setText(directory_);
            updateDirectoryTree(result);
            filesTree_->clear();
            auto entries = result.entries;
            std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
                if (a.directory != b.directory) return a.directory;
                return a.name.localeAwareCompare(b.name) < 0;
            });
            for (const auto &entry : entries) {
                const auto size = entry.size < 0 || entry.directory ? QString{} : QLocale().formattedDataSize(entry.size);
                auto* item = new QTreeWidgetItem(filesTree_, {entry.name, size,
                    entry.modified.isValid() ? QLocale().toString(entry.modified, QLocale::ShortFormat) : QString{}});
                item->setIcon(0, quesail::ui::quickActionIcon(entry.directory ? Icon::Folder :
                                                            entry.symlink ? Icon::Link : Icon::Document, false));
                item->setData(0, Qt::UserRole, entry.name);
                item->setData(0, Qt::UserRole + 1, entry.directory);
                item->setData(0, Qt::UserRole + 2, entry.symlink);
                item->setData(0, Qt::UserRole + 3, entry.size);
                item->setData(0, Qt::UserRole + 4, entry.permissions);
                item->setTextAlignment(1, Qt::AlignVCenter | Qt::AlignRight);
            }
            if (result.truncated) setNotice("此目录只显示前 10,000 项。");
        });
        QObject::connect(worker, &Worker::jobDone, pane_, [this, generation](const QString &message) {
            if (generation != generation_) return;
            const bool paused = transfer_ && transfer_->load() && !message.isEmpty();
            if (!message.isEmpty()) {
                setNotice(paused ? QStringLiteral("传输已暂停，可继续传输。") : message);
                if (!directory_.isEmpty()) {
                    const QSignalBlocker block(folders_);
                    folders_->setCurrentItem(directoryItem(directory_));
                }
            }
            else if (transfer_) setNotice("传输完成");
            transfer_.reset();
            setBusy(false);
            if (auto finished = std::exchange(fileCompleted_, {})) finished(message);
            followDirectory();
        });
        QObject::connect(worker, &Worker::progress, pane_, [this, generation](qint64 bytes) {
            if (generation != generation_) return;
            const auto transferred = QLocale().formattedDataSize(bytes);
            const auto interval = transferClock_.restart();
            const auto rate = interval > 0 && previousTransferBytes_ >= 0 && bytes > previousTransferBytes_
                ? QString(" · %1/s").arg(QLocale().formattedDataSize(qint64((bytes - previousTransferBytes_) * (1000.0 / interval))))
                : QString{};
            previousTransferBytes_ = bytes;
            setNotice((transferTotal_ > 0
                ? quesail::trText(QStringLiteral("已传输 %1 / %2")).arg(transferred, QLocale().formattedDataSize(transferTotal_))
                : quesail::trText(QStringLiteral("已传输 %1")).arg(transferred)) + rate);
        });
        QObject::connect(worker, &Worker::forwardOpened, pane_, [this, generation](int id, const QString &mode, const QString &listen, const QString &target) {
            if (generation != generation_) return;
            auto* item = new QTreeWidgetItem(forwardsTree_, {mode, listen, target});
            item->setData(0, Qt::UserRole, id);
            forwardsTree_->setCurrentItem(item);
        });
        QObject::connect(worker, &Worker::forwardClosed, pane_, [this, generation](int id, const QString &error) {
            if (generation != generation_) return;
            for (int row = 0; row < forwardsTree_->topLevelItemCount(); ++row)
                if (forwardsTree_->topLevelItem(row)->data(0, Qt::UserRole).toInt() == id) {
                    delete forwardsTree_->takeTopLevelItem(row);
                    break;
                }
            if (!error.isEmpty()) setNotice(error);
            updateActions();
        });
        QObject::connect(worker, &Worker::telemetryOutput, pane_, [this, generation](const QString &output) {
            if (generation != generation_ || !telemetryBar_) return;
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            const double elapsed = hasPrevTelemetry_ ? qMax(0.1, (nowMs - prevTelemetry_.timestampMs) / 1000.0) : 0.0;
            auto snap = quesail::parseLinuxTelemetryOutput(output, hasPrevTelemetry_ ? &prevTelemetry_ : nullptr, elapsed);
            snap.timestampMs = nowMs;
            if (snap.valid) { prevTelemetry_ = snap; hasPrevTelemetry_ = true; telemetryBar_->updateSnapshot(snap); }
        });
        QObject::connect(worker, &Worker::completionReady, pane_, [this, generation](const QString &prefix, const QString &kind, const QString &output) {
            if (generation != generation_) return;
            const auto items = quesail::ui::parseRemoteCompletionOutput(kind, output, prefix);
            quesail::ui::showRemoteCompletionPopup(terminal_, items, [this, prefix](const QString &chosen) {
                terminal_->insertCommand(chosen.mid(int(prefix.size())), false);
            });
        });
        if (telemetryTimer_ && viewMode_ != SshViewMode::SftpOnly) telemetryTimer_->start();
        for (const auto &rule : std::as_const(profile_.ssh.portForwards)) {
            if (rule.autoStart) {
                call(files_, [rule](Worker *w) { w->startForward(rule); });
            }
        }
    }

    template <typename Function>
    static void call(WorkerThread &thread, Function function) {
        if (!thread.worker) return;
        QMetaObject::invokeMethod(thread.worker, [worker = thread.worker, function = std::move(function)] {
            function(worker);
        }, Qt::QueuedConnection);
    }

    void fileJob(const QString &directory, Worker::FileOperation operation, bool listAfterward,
                 std::function<void(const QString &)> finished = {}) {
        if (!online_ || busy_) return;
        fileCompleted_ = std::move(finished);
        setBusy(true);
        call(files_, [directory, operation = std::move(operation), listAfterward](Worker* worker) {
            worker->files(directory, operation, listAfterward);
        });
    }

    void list(const QString &path) { fileJob(path.isEmpty() ? QStringLiteral(".") : path, {}, true); }

    bool followDirectory() {
        if (!online_ || busy_ || tabs_->currentIndex() != 1 || !follow_->isChecked() ||
            terminalDirectory_.isEmpty() || terminalDirectory_ == followedDirectory_) return false;
        followedDirectory_ = terminalDirectory_;
        if (directory_ != followedDirectory_) list(followedDirectory_);
        return true;
    }

    void showShellIntegration() { quesail::ui::showSshShellIntegrationDialog(pane_); }
    void requestRemoteCompletion() {
        if (!online_) return;
        const QString line = quesail::ui::SshCommandGuard::extractCommandFromPromptLine(terminal_->textCursor().block().text());
        if (const auto probe = quesail::ui::detectRemoteCompletionCommand(line))
            call(files_, [probe = *probe](Worker *w) { w->probeCompletion(probe.command, probe.prefix, probe.kind); });
    }
    void showCrossServerDialog() {
        QVector<Profile> profiles;
        for (auto *s : pane_->sessions()) profiles.append(s->state_->profile_);
        const auto *it = filesTree_->currentItem();
        const QString src = (it && !it->data(0, Qt::UserRole + 1).toBool()) ? childPath(directory_, it->data(0, Qt::UserRole).toString()) : QString{};
        quesail::ui::CrossServerSftpDialog(profiles, profile_.id, src, pane_).exec();
    }

    QString autoSaveKey() const {
        return "ssh/autoSave/" + QString::fromLatin1(QCryptographicHash::hash(
            (profile_.credentialStorePath + '\n' + profile_.id).toUtf8(), QCryptographicHash::Sha256).toHex());
    }

    struct RemoteEdit {
        QString remote, local, endpoint, hostKey;
        quesail::SftpFileSnapshot base;
    };

    bool canEditRemote() const {
        const auto items = filesTree_->selectedItems();
        if (!filesTree_->canTransfer() || items.size() != 1) return false;
        const auto *item = items.first();
        const auto size = item->data(0, Qt::UserRole + 3).toLongLong();
        return !item->data(0, Qt::UserRole + 1).toBool() && !item->data(0, Qt::UserRole + 2).toBool() &&
               size >= 0 && size <= 2 * 1024 * 1024;
    }

    static bool readableText(const QByteArray &data) { return quesail::ui::isReadableUtf8Text(data); }

    void openRemoteEdit() {
        if (!canEditRemote()) return;
        const auto name = filesTree_->selectedItems().first()->data(0, Qt::UserRole).toString();
        if (name.isEmpty() || name == "." || name == ".." || name.contains('/') ||
            name.contains('\\') || name.contains(':')) {
            setNotice("此文件名无法安全保存到本机。");
            return;
        }
        const auto remote = childPath(directory_, name);
        if (edit_ && edit_->remote == remote && edit_->endpoint == endpoint(profile_.ssh) &&
            edit_->hostKey == profile_.ssh.hostKey) {
            openLocalDraft();
            return;
        }
        if (edit_ && !confirmTransfer("打开另一个远程文件",
                quesail::trText(QStringLiteral("当前编辑文件保留在本机，接下来将跟踪新文件。\n%1")).arg(edit_->local))) return;
        const auto result = std::make_shared<quesail::SftpFileSnapshot>();
        fileJob(directory_, [result, remote](Session &session, const auto&) {
            *result = session.readFile(remote);
        }, false, [this, result, remote, name](const QString &error) {
            if (!error.isEmpty()) return;
            if (!readableText(result->content)) { setNotice("请选择 UTF-8 文本文件。"); return; }
            QTemporaryDir draft(QDir::temp().filePath("quesail-sftp-edit-XXXXXX"));
            const auto path = draft.filePath(name);
            QSaveFile file(path);
            if (!draft.isValid() || !file.open(QIODevice::WriteOnly) ||
                !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
                file.write(result->content) != result->content.size() || !file.commit()) {
                setNotice(quesail::trText(QStringLiteral("无法创建私有编辑文件：%1")).arg(file.errorString()));
                return;
            }
            draft.setAutoRemove(false);
            edit_ = RemoteEdit{remote, path, endpoint(profile_.ssh), profile_.ssh.hostKey, std::move(*result)};
            editConflict_.reset();
            const auto oldPaths = editWatcher_->files() + editWatcher_->directories();
            if (!oldPaths.isEmpty()) editWatcher_->removePaths(oldPaths);
            editWatcher_->addPaths({draft.path(), path});
            updateActions();
            openLocalDraft();
        });
    }

    void openLocalDraft() {
        if (!edit_) return;
        const bool opened = QDesktopServices::openUrl(QUrl::fromLocalFile(edit_->local));
        setNotice((opened ? QStringLiteral("本地编辑文件 · ") : QStringLiteral("无法打开默认编辑器 · ")) + edit_->local);
    }

    void showEditMenu() {
        QMenu menu(pane_);
        menu.addAction("打开所选文件", pane_, [this] { openRemoteEdit(); })->setEnabled(canEditRemote());
        if (edit_) {
            menu.addSeparator();
            menu.addAction("重新打开本地编辑文件", pane_, [this] { openLocalDraft(); });
            menu.addAction("复制本地编辑路径", pane_, [this] { QApplication::clipboard()->setText(edit_->local); });
            menu.addAction("上传编辑", pane_, [this] { saveRemoteEdit(true); })->setEnabled(online_ && !busy_);
            menu.addAction("另存远程副本", pane_, [this] { saveRemoteEdit(true, true); })->setEnabled(online_ && !busy_);
            if (editConflict_)
                menu.addAction("查看版本差异", pane_, [this] { showEditConflict(); });
        }
        menu.exec(editButton_->mapToGlobal(QPoint(0, editButton_->height())));
    }

    void saveRemoteEdit(bool manual, bool saveAs = false) {
        if (!edit_ || !online_ || busy_) return;
        if (edit_->endpoint != endpoint(profile_.ssh) || edit_->hostKey != profile_.ssh.hostKey) {
            setNotice("SSH 目标或主机密钥已变化。编辑文件保留在本机。");
            return;
        }
        QFile draft(edit_->local);
        if (QFileInfo(draft).isSymLink() || !draft.open(QIODevice::ReadOnly) || draft.size() > 2 * 1024 * 1024) {
            setNotice("无法读取编辑文件，或文件超过 2 MiB。");
            return;
        }
        if (!editWatcher_->files().contains(edit_->local)) editWatcher_->addPath(edit_->local);
        const auto data = draft.read(2 * 1024 * 1024 + 1);
        if (data.size() > 2 * 1024 * 1024 || draft.error() != QFileDevice::NoError || !readableText(data)) {
            setNotice("编辑文件必须是 2 MiB 以内的 UTF-8 文本。");
            return;
        }
        if (!saveAs && data == edit_->base.content) {
            if (manual) setNotice("本地文件没有修改。");
            return;
        }
        auto remote = edit_->remote;
        auto expected = std::optional{edit_->base};
        if (saveAs) {
            const auto name = readName(pane_, "另存远程副本");
            if (name.isEmpty()) return;
            remote = childPath(remote.left(remote.lastIndexOf('/') + 1), name);
            expected.reset();
        }
        const bool production = profile_.ssh.environment == quesail::SshEnvironment::Production;
        if (manual || production) {
            if (!confirmTransfer("上传编辑文件", quesail::trText(QString("将本地文件写入 %1\n%2")).arg(host_->text(), remote))) return;
        }
        struct Result { std::optional<quesail::SftpFileSnapshot> conflict; quesail::SftpFileSnapshot saved; };
        const auto result = std::make_shared<Result>();
        fileJob(directory_, [result, remote, data, expected](Session &session, const auto&) {
            result->conflict = session.saveFile(remote, data, expected, &result->saved);
        }, !directory_.isEmpty(), [this, result, saveAs, manual](const QString &error) {
            if (!error.isEmpty() || !edit_) return;
            if (result->conflict) {
                editConflict_ = std::move(*result->conflict);
                setNotice("远程文件已变化，已保留本地编辑。可在「远程编辑」查看差异或另存。");
                if (manual) showEditConflict();
                return;
            }
            if (!saveAs) {
                edit_->base = std::move(result->saved);
                editConflict_.reset();
            }
            setNotice(saveAs ? "已另存远程副本" : "已上传编辑");
        });
    }

    void showEditConflict() {
        if (!edit_ || !editConflict_) return;
        if (quesail::ui::showSftpConflictForDraft(pane_, host_->text() + " · " + edit_->remote,
                                                   edit_->local, edit_->base.content, editConflict_->content))
            saveRemoteEdit(true, true);
    }

    void changePermissions() {
        const auto items = filesTree_->selectedItems();
        if (!filesTree_->canTransfer() || items.isEmpty()) return;
        const auto *first = items.first();
        const int current = first->data(0, Qt::UserRole + 4).toInt();
        if (current < 0 || first->data(0, Qt::UserRole + 2).toBool()) return;
        QStringList remotes;
        for (const auto *it : items) remotes << childPath(directory_, it->data(0, Qt::UserRole).toString());
        quesail::ui::SftpChmodDialog dialog(remotes, current, {}, {}, pane_);
        if (dialog.exec() != QDialog::Accepted) return;
        const auto spec = dialog.spec();
        const int nextMode = quesail::computeOctalModeInt(spec);
        if (spec.recursive || !spec.owner.isEmpty() || !spec.group.isEmpty() || remotes.size() > 1) {
            const auto cmd = dialog.generatedCommands().join(QStringLiteral(" && "));
            if (cmd.isEmpty()) return;
            setBusy(true);
            call(files_, [cmd](Worker *w) { w->runExec(cmd); });
            return;
        }
        if (nextMode == current) return;
        fileJob(directory_, [remote = remotes.first(), current, nextMode](Session &session, const auto&) {
            session.setPermissions(remote, current, nextMode);
        }, true);
    }
    void showSyncDialog() {
        if (!online_ || directory_.isEmpty()) return;
        QVector<quesail::SftpSyncFileEntry> remoteEntries;
        for (int i = 0; i < filesTree_->topLevelItemCount(); ++i) {
            const auto *it = filesTree_->topLevelItem(i);
            remoteEntries.append({it->data(0, Qt::UserRole).toString(), it->data(0, Qt::UserRole + 3).toLongLong(), 0, it->data(0, Qt::UserRole + 1).toBool()});
        }
        quesail::ui::showSftpSyncWorkflowDialog(pane_, localDirectory_, directory_, remoteEntries, [this](const QVector<quesail::SftpSyncItem> &selected) {
            if (selected.isEmpty() || !online_ || busy_) return;
            transfer_ = quesail::cancellation();
            fileJob(directory_, [loc = localDirectory_, rem = directory_, selected, c = transfer_](Session &s, const auto &p) { quesail::ui::executeSftpSyncPlan(s, loc, rem, selected, c, p); }, true);
        });
    }
    void previewRemoteFile() {
        if (!canEditRemote()) return;
        const auto name = filesTree_->selectedItems().first()->data(0, Qt::UserRole).toString();
        const auto remote = childPath(directory_, name);
        const auto result = std::make_shared<quesail::SftpFileSnapshot>();
        fileJob(directory_, [result, remote](Session &session, const auto&) { *result = session.readFile(remote); },
                false, [this, result, remote](const QString &error) {
                    if (!error.isEmpty()) return;
                    quesail::ui::SftpPreviewDialog dlg(remote, result->content, [this, remote, base = result](const QByteArray &edited) {
                        fileJob(directory_, [remote, edited, expected = *base](Session &s, const auto&) { s.saveFile(remote, edited, expected, nullptr); }, false);
                    }, pane_);
                    dlg.exec();
                });
    }
    void refreshBroadcastTargets() {
        if (!broadcastBar_) return;
        QVector<QPair<QString, QString>> list;
        bool hasProd = false;
        for (auto *s : pane_->sessions()) {
            list.append({QString::number(s->sessionNumber()), s->tabTitle(endpoint(s->state_->profile_.ssh))});
            hasProd |= s->state_->effectiveSshEnvironment() == quesail::SshEnvironment::Production;
        }
        broadcastBar_->setSessions(list);
        broadcastBar_->setHasProductionTarget(hasProd);
    }
    void broadcastToSessions(const QString &cmd, const QStringList &targetIds) {
        for (auto *s : pane_->sessions()) {
            if (targetIds.contains(QString::number(s->sessionNumber())) && s->state_->online_)
                s->state_->terminal_->insertCommand(cmd, true);
        }
    }

    void upload() {
        QStringList paths;
        for (const auto &item : localFiles_->selectionModel()->selectedRows()) paths << localModel_->filePath(item);
        if (paths.isEmpty()) {
            paths = QFileDialog::getOpenFileNames(
                pane_, "选择要上传的文件", quesail::ui::defaultOpenDirectory(pane_, localDirectory_));
        }
        uploadFiles(paths, directory_);
    }

    bool confirmTransfer(const QString &title, const QString &details) {
        return quesail::ui::confirmSshOperation(pane_, title, details);
    }

    struct TransferFile { QString source, destination; qint64 size; bool overwrite = false; };

    void uploadFiles(const QStringList &paths, const QString &directory) {
        if (paths.isEmpty() || !filesTree_->canTransfer() || directory.isEmpty()) return;
        if (paths.size() > 200) { setNotice("单批最多传输 200 个文件。"); return; }
        QVector<TransferFile> files;
        QSet<QString> names;
        for (const auto &path : paths) {
            const QFileInfo file(path);
            if (!file.isFile() || names.contains(file.fileName())) {
                setNotice("请选择名称各异的普通本地文件。"); return;
            }
            names.insert(file.fileName());
            files.append({file.absoluteFilePath(), childPath(directory, file.fileName()), file.size()});
        }
        if (!confirmTransfer("上传文件", quesail::trText(QString("将 %1 个文件上传到\n%2\n%3\n\n遇到同名文件时停止。"))
                .arg(files.size()).arg(host_->text(), directory))) return;
        runTransfer(std::move(files), true);
    }

    void download() { downloadFiles(localDirectory_); }

    void downloadAs() {
        if (!filesTree_->canTransfer() || filesTree_->selectedItems().size() != 1) return;
        const auto *item = filesTree_->selectedItems().first();
        const auto name = item->data(0, Qt::UserRole).toString();
        const auto source = childPath(directory_, name);
        const auto size = item->data(0, Qt::UserRole + 3).toLongLong();
        const auto target = QFileDialog::getSaveFileName(
            pane_, "另存远程文件",
            quesail::ui::defaultSaveFilePath(
                pane_, name.trimmed().isEmpty() ? QStringLiteral("remote-file") : name.trimmed(), localDirectory_));
        if (!target.isEmpty()) runTransfer({{source, target, size, QFileInfo::exists(target)}}, false);
    }

    void downloadFiles(const QString &directory) {
        if (!filesTree_->canTransfer() || !QFileInfo(directory).isDir()) return;
        QVector<TransferFile> files;
        const auto items = filesTree_->selectedItems();
        if (items.size() > 200) { setNotice("单批最多传输 200 个文件。"); return; }
        bool overwrite = false;
        for (const auto *item : items) {
            const auto name = item->data(0, Qt::UserRole).toString();
            if (item->data(0, Qt::UserRole + 1).toBool() ||
                name.isEmpty() || name == "." || name == ".." || name.contains('/') || name.contains('\\') || name.contains(':')) {
                setNotice("请选择可保存到本机的普通文件。"); return;
            }
            const auto target = QDir(directory).filePath(name);
            const QFileInfo existing(target);
            if (existing.isSymLink() || (existing.exists() && !existing.isFile())) {
                setNotice("本地目标已被目录或链接占用。"); return;
            }
            overwrite |= existing.exists();
            files.append({childPath(directory_, name), target, item->data(0, Qt::UserRole + 3).toLongLong(), existing.exists()});
        }
        if (files.isEmpty() || !confirmTransfer("下载文件", quesail::trText(QString("从 %1 下载 %2 个文件到\n%3%4"))
                .arg(host_->text()).arg(files.size()).arg(directory,
                    overwrite ? QStringLiteral("\n\n现有同名文件将被覆盖。") : QString{}))) return;
        runTransfer(std::move(files), false);
    }

    void resumeTransfer() {
        if (!online_ || busy_ || pendingTransfer_.isEmpty()) return;
        if (pendingEndpoint_ != endpoint(profile_.ssh) || pendingHostKey_ != profile_.ssh.hostKey) {
            setNotice("连接目标已变化。请切回原连接后继续传输。");
            return;
        }
        const int completed = completedTransfers_ ? completedTransfers_->load() : 0;
        if (completed) pendingTransfer_.remove(0, completed);
        completedTransfers_.reset();
        if (pendingTransfer_.isEmpty()) { updateActions(); return; }
        QMenu menu(pane_);
        auto *resume = menu.addAction("校验暂存数据并继续");
        auto *restart = menu.addAction("从头重新传输");
        const auto *selected = menu.exec(retry_->mapToGlobal(QPoint(0, retry_->height())));
        if (!selected) return;
        if (selected == restart && !confirmTransfer("重新传输", "检查源和目标后，丢弃这些任务已有的暂存数据并从头传输。")) return;
        if (selected == resume || selected == restart) runTransfer(pendingTransfer_, pendingUpload_, selected == restart);
    }

    void runTransfer(QVector<TransferFile> files, bool upload, bool restart = false) {
        if (!online_ || busy_ || files.isEmpty()) return;
        pendingTransfer_ = files;
        pendingUpload_ = upload;
        pendingEndpoint_ = endpoint(profile_.ssh);
        pendingHostKey_ = profile_.ssh.hostKey;
        transferTotal_ = 0;
        for (const auto &file : std::as_const(files)) {
            if (file.size < 0 || file.size > std::numeric_limits<qint64>::max() - transferTotal_) { transferTotal_ = -1; break; }
            transferTotal_ += file.size;
        }
        transfer_ = quesail::cancellation();
        transferClock_.start();
        previousTransferBytes_ = -1;
        completedTransfers_ = std::make_shared<std::atomic<int>>(0);
        const auto base = profile_.credentialStorePath.isEmpty() ?
            QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) :
            QFileInfo(profile_.credentialStorePath).absolutePath();
        const auto checkpoints = QDir(base).filePath("sftp-transfers");
        fileJob(directory_, [files = std::move(files), upload, restart, checkpoints, cancel = transfer_,
                             completedTransfers = completedTransfers_, maxBps = rateLimitBytesPerSec_](Session &session, const auto &progress) {
            qint64 completed = 0;
            QElapsedTimer rateClock;
            rateClock.start();
            for (const auto &file : files) {
                qint64 transferred = 0;
                auto update = [&](qint64 bytes) {
                    transferred = bytes;
                    if (maxBps > 0 && rateClock.elapsed() > 0) {
                        const qint64 expectedMs = ((completed + bytes) * 1000) / maxBps;
                        const qint64 sleepMs = qMin<qint64>(expectedMs - rateClock.elapsed(), 500);
                        if (sleepMs > 5 && (!cancel || !cancel->load())) QThread::msleep(static_cast<unsigned long>(sleepMs));
                    }
                    progress(completed + bytes);
                };
                try {
                    session.transferFile(upload, upload ? file.source : file.destination,
                                         upload ? file.destination : file.source, file.overwrite,
                                         checkpoints, restart, cancel, update);
                } catch (const std::exception &error) {
                    throw std::runtime_error(QString("%1：%2").arg(file.destination, QString::fromUtf8(error.what())).toStdString());
                }
                completed += transferred;
                ++*completedTransfers;
            }
        }, upload && !directory_.isEmpty(), [this](const QString &) {
            pendingTransfer_.remove(0, completedTransfers_->load());
            completedTransfers_.reset();
            updateActions();
        });
    }

    void rename() {
        auto* item = filesTree_->currentItem();
        if (!item) return;
        const auto name = item->data(0, Qt::UserRole).toString();
        const auto path = directory_;
        const auto target = readName(pane_, "重命名远程项目", name);
        if (target.isEmpty() || target == name) return;
        fileJob(path, [from = childPath(path, name), to = childPath(path, target)](Session &session, const auto&) {
            session.rename(from, to);
        }, true);
    }

    void remove() {
        auto* item = filesTree_->currentItem();
        if (!item) return;
        const auto name = item->data(0, Qt::UserRole).toString();
        const auto directory = item->data(0, Qt::UserRole + 1).toBool();
        const auto path = directory_;
        QMessageBox confirmation(QMessageBox::Warning, "删除远程项目",
            quesail::trText(QString("确定删除 %1？")).arg(childPath(path, name)),
            QMessageBox::Yes | QMessageBox::Cancel, pane_);
        confirmation.setTextFormat(Qt::PlainText);
        confirmation.setDefaultButton(QMessageBox::Cancel);
        if (confirmation.exec() != QMessageBox::Yes) return;
        fileJob(path, [remote = childPath(path, name), directory](Session &session, const auto&) {
            session.remove(remote, directory);
        }, true);
    }

    void setNotice(const QString &text) {
        if (!notice_) return;
        notice_->setText(text);
        notice_->setVisible(!text.trimmed().isEmpty());
    }

    void setBusy(bool busy) {
        busy_ = busy;
        if (busy_) setNotice(transfer_ ? QStringLiteral("正在传输…") : QStringLiteral("正在处理…"));
        else if (notice_->text() == "正在处理…") setNotice({});
        updateActions();
    }

    void updateActions() {
        const bool ready = online_ && !busy_;
        const bool listing = ready && !directory_.isEmpty();
        const auto* item = filesTree_->currentItem();
        const auto files = filesTree_->selectedItems();
        reconnect_->setEnabled(!waiting_);
        disconnect_->setEnabled(waiting_ || online_);
        remotePath_->setEnabled(ready);
        folders_->setEnabled(ready);
        refresh_->setEnabled(ready);
        up_->setEnabled(listing && directory_ != "/");
        upload_->setEnabled(listing);
        download_->setEnabled(listing && !files.isEmpty() && std::all_of(files.cbegin(), files.cend(), [](const auto *file) {
            return !file->data(0, Qt::UserRole + 1).toBool();
        }));
        mkdir_->setEnabled(listing);
        rename_->setEnabled(listing && item && files.size() == 1);
        remove_->setEnabled(listing && item && files.size() == 1);
        cancel_->setVisible(bool(transfer_));
        retry_->setVisible(!pendingTransfer_.isEmpty() && !transfer_);
        retry_->setEnabled(ready);
        editButton_->setEnabled(canEditRemote() || bool(edit_));
        autoSave_->setEnabled(profile_.ssh.environment != quesail::SshEnvironment::Production);
        addForward_->setEnabled(ready);
        stopForward_->setEnabled(ready && forwardsTree_->currentItem());
    }

    void release() {
        ++generation_;
        if (zmodemBridge_) zmodemBridge_->cancel();
        if (connectionCancel_) connectionCancel_->store(true);
        if (transfer_) transfer_->store(true);
        transfer_.reset();
        fileCompleted_ = {};
        shell_.stop(pane_);
        files_.stop(pane_);
    }

    quesail::SshEnvironment effectiveSshEnvironment() const {
        if (profile_.ssh.environment != quesail::SshEnvironment::Inherit)
            return profile_.ssh.environment;
        switch (profile_.environment) {
        case quesail::ConnectionEnvironment::Production:
            return quesail::SshEnvironment::Production;
        case quesail::ConnectionEnvironment::Testing:
        case quesail::ConnectionEnvironment::Staging:
            return quesail::SshEnvironment::Test;
        case quesail::ConnectionEnvironment::Development:
            return quesail::SshEnvironment::Development;
        case quesail::ConnectionEnvironment::Unspecified:
            break;
        }
        return quesail::SshEnvironment::Inherit;
    }

    void applyHostEnvironmentStyle() {
        if (!host_) return;
        if (profile_.environment == quesail::ConnectionEnvironment::Production ||
            profile_.ssh.environment == quesail::SshEnvironment::Production) {
            host_->setStyleSheet(QStringLiteral("color:%1;").arg(quesail::activeThemeSpec().colors.badgeProdFg));
        } else {
            host_->setStyleSheet({});
        }
    }

    bool handleGuardedCommandPrompt(const quesail::ui::SshGuardEvaluation &eval,
                                    const QString &command) {
        QString notice;
        const bool ok = quesail::ui::confirmSshGuardedCommandDialog(
            pane_, eval, command, effectiveSshEnvironment() == quesail::SshEnvironment::Production, &notice);
        if (notice_ && !notice.isEmpty()) notice_->setText(notice);
        return ok;
    }

    SshPane* pane_;
    QWidget* content_ = nullptr;
    TrustHostKey trust_;
    std::function<void()> statusChanged_;
    SshViewMode viewMode_;
    Profile profile_;
    WorkerThread shell_, files_;
    int generation_ = 0;
    bool online_ = false, waiting_ = false, busy_ = false, authenticated_ = false;
    quesail::Cancellation transfer_, connectionCancel_;
    qint64 transferTotal_ = 0;
    qint64 previousTransferBytes_ = -1;
    QElapsedTimer transferClock_;
    QString directory_;
    QString localDirectory_;
    QString terminalDirectory_, followedDirectory_;
    std::function<void(const QString &)> fileCompleted_;
    std::optional<RemoteEdit> edit_;
    std::optional<quesail::SftpFileSnapshot> editConflict_;
    QFileSystemWatcher *editWatcher_;
    QTimer *editTimer_;
    QVector<TransferFile> pendingTransfer_;
    std::shared_ptr<std::atomic<int>> completedTransfers_;
    bool pendingUpload_ = false;
    QString pendingEndpoint_, pendingHostKey_;
    QTabWidget* tabs_;
    SshTerminal* terminal_;
    quesail::ui::SshTerminalZmodemBridge *zmodemBridge_ = nullptr;
    quesail::ui::EnvWatermarkOverlay *watermark_ = nullptr;
    std::shared_ptr<quesail::ui::SshCommandGuard> commandGuard_;
    Select *terminalThemeSelect_ = nullptr;
    Select *semanticPresetSelect_ = nullptr;
    QLabel *host_, *status_, *notice_, *route_;
    TextInput *remotePath_, *localPath_;
    LocalFilesView *localFiles_;
    QFileSystemModel *localModel_;
    RemoteFilesView *filesTree_;
    QTreeWidget *folders_, *forwardsTree_;
    quesail::ui::CheckBox *follow_, *autoSave_;
    Button *reconnect_, *disconnect_, *up_, *refresh_, *upload_, *download_, *mkdir_, *rename_, *remove_,
           *cancel_, *retry_, *editButton_, *addForward_, *stopForward_;
    quesail::ui::SshBroadcastBar *broadcastBar_ = nullptr;
    quesail::ui::SshSnippetsDrawer *snippetsDrawer_ = nullptr;
    quesail::ui::SshTelemetryStatusBar *telemetryBar_ = nullptr;
    quesail::ui::SftpBookmarksRateBar *bookmarksRateBar_ = nullptr;
    QTimer *telemetryTimer_ = nullptr;
    quesail::ServerTelemetrySnapshot prevTelemetry_;
    bool hasPrevTelemetry_ = false;
    qint64 rateLimitBytesPerSec_ = 0;
};

SshPane::SshPane(Profile profile, int sessionNumber, TrustHostKey trust,
                 std::function<void()> onStatus, RequestSplit split, bool child, QWidget* parent,
                 bool connectNow, ResolveProfile resolveProfile, SshViewMode viewMode)
    : WorkspacePane(parent), sessionNumber_(sessionNumber), splitter_(new QSplitter(this)), split_(child), viewMode_(viewMode) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    splitter_->setObjectName("sshSessionSplitter");
    splitter_->setChildrenCollapsible(false);
    layout->addWidget(splitter_);
    if (!split_) {
        auto *switchPane = new QShortcut(QKeySequence("Ctrl+Shift+L"), this);
        switchPane->setContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(switchPane, &QShortcut::activated, this, [this] {
            const auto group = sessions();
            if (group.size() < 2) return;
            auto *focused = QApplication::focusWidget();
            int current = 0;
            for (int index = 1; index < group.size(); ++index)
                if (group.at(index)->isAncestorOf(focused)) { current = index; break; }
            group.at((current + 1) % group.size())->state_->focusTerminal();
        });
    }
    auto *content = new QWidget(splitter_);
    state_ = std::make_unique<State>(this, content, std::move(trust), std::move(onStatus), std::move(split), viewMode);
    setObjectName("sshWorkspace");
    kind = quesail::WorkspaceTabKind::Ssh;
    profileId = profile.id;
    state_->resolveProfile = std::move(resolveProfile);
    state_->start(std::move(profile), connectNow, connectNow);
}

SshPane::~SshPane() = default;
QJsonObject SshPane::sessionState() const {
    auto state = state_->view();
    state["kind"] = "ssh";
    state["orientation"] = int(splitter_->orientation());
    QJsonArray sizes, children;
    for (int size : splitter_->sizes()) sizes.append(size);
    for (int index = 1; index < splitter_->count(); ++index)
        if (auto *child = dynamic_cast<SshPane*>(splitter_->widget(index)))
            children.append(child->state_->view());
    state["children"] = children;
    state["sizes"] = sizes;
    return state;
}

void SshPane::restoreView(const QJsonObject &state) {
    state_->restoreView(state);
    const auto sizes = state["sizes"].toArray();
    if (sizes.size() != splitter_->count()) return;
    QList<int> widths;
    for (const auto &size : sizes) widths << qBound(1, size.toInt(1), 16384);
    splitter_->setSizes(widths);
}
void SshPane::disconnectHost() { for (auto *session : sessions()) session->disconnectSession(); }
void SshPane::disconnectSession() { state_->stop("已断开"); }
void SshPane::reconnectHost() { state_->reconnect(); }
void SshPane::setCursorAppearance(SshCursorStyle style, bool blinking) { state_->setCursorAppearance(style, blinking); }
bool SshPane::connected() const { return state_->connected(); }
bool SshPane::active() const { return state_->active(); }
bool SshPane::usesProfile(const QString &id) const { return state_->usesProfile(id); }
void SshPane::showTab(int index) { state_->restoreView(QJsonObject{{"view", index}}); }
quesail::ui::EnvWatermarkOverlay *SshPane::watermarkOverlay() const { return state_->watermarkOverlay(); }
QList<SshPane*> SshPane::sessions() {
    QList<SshPane*> result{this};
    for (int index = 1; index < splitter_->count(); ++index)
        if (auto *child = dynamic_cast<SshPane*>(splitter_->widget(index))) result.append(child);
    return result;
}
void SshPane::addSplit(SshPane *pane, Qt::Orientation orientation) {
    splitter_->setOrientation(orientation);
    splitter_->addWidget(pane);
    QList<int> sizes;
    for (int index = 0; index < splitter_->count(); ++index) sizes << 1;
    splitter_->setSizes(sizes);
}
void SshPane::closeSplit() {
    if (!split_) return;
    disconnectHost();
    hide();
    setParent(nullptr);
    deleteLater();
}
QString SshPane::tabTitle(const QString &profileName) const {
    if (viewMode_ == SshViewMode::SftpOnly) {
        const auto base = quesail::trText(QStringLiteral("%1 · SFTP 文件")).arg(profileName);
        const auto environment = quesail::sshEnvironmentLabel(state_->profileEnvironment());
        return environment.isEmpty() ? base : QString("[%1] %2").arg(environment, base);
    }
    const auto title = sessionNumber_ == 1 ? profileName : QString("%1 (%2)").arg(profileName).arg(sessionNumber_);
    const auto environment = quesail::sshEnvironmentLabel(state_->profileEnvironment());
    return environment.isEmpty() ? title : QString("[%1] %2").arg(environment, title);
}

#include "ssh_pane.moc"
