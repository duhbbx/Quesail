#include "server_ops_pane.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "database_job.hpp"

#include <QComboBox>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRegularExpression>
#include <QRunnable>
#include <QSplitter>
#include <QStandardItemModel>
#include <QSyntaxHighlighter>
#include <QTabWidget>
#include <QTextDocument>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

class ConfSyntaxHighlighter final : public QSyntaxHighlighter {
public:
    enum Mode { NginxMode, IniMode };
    ConfSyntaxHighlighter(Mode mode, QTextDocument *doc) : QSyntaxHighlighter(doc), mode_(mode) {}

protected:
    void highlightBlock(const QString &text) override {
        static const QRegularExpression commentRe(QStringLiteral("#.*$"));
        if (mode_ == IniMode) {
            static const QRegularExpression sectionRe(QStringLiteral("^\\s*\\[[^\\]]+\\]"));
            static const QRegularExpression keyRe(QStringLiteral("^\\s*([A-Za-z0-9_.-]+)\\s*="));
            if (const auto m = sectionRe.match(text); m.hasMatch())
                setFormat(m.capturedStart(), m.capturedLength(), QColor("#7c3aed"));
            if (const auto m = keyRe.match(text); m.hasMatch())
                setFormat(m.capturedStart(1), m.capturedLength(1), QColor("#1e5ea8"));
            if (const auto m = commentRe.match(text); m.hasMatch())
                setFormat(m.capturedStart(), m.capturedLength(), QColor("#7a8694"));
            return;
        }
        static const QRegularExpression stringRe(QStringLiteral("'[^']*'|\"[^\"]*\""));
        static const QRegularExpression keywordRe(QStringLiteral("\\b(?:server|location|upstream|http|events|listen|server_name|proxy_pass|root|index|include|ssl_certificate|ssl_certificate_key|error_page|access_log|error_log|return|rewrite)\\b"));
        static const QRegularExpression varRe(QStringLiteral("\\$[A-Za-z0-9_]+"));
        for (auto it = keywordRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(m.capturedStart(), m.capturedLength(), QColor("#1e5ea8"));
        }
        for (auto it = varRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(m.capturedStart(), m.capturedLength(), QColor("#9c4a1a"));
        }
        for (auto it = stringRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(m.capturedStart(), m.capturedLength(), QColor("#247867"));
        }
        if (const auto m = commentRe.match(text); m.hasMatch())
            setFormat(m.capturedStart(), m.capturedLength(), QColor("#7a8694"));
    }

private:
    Mode mode_;
};

QTableView *createOpsTable(QStandardItemModel *model, const char *name) {
    auto *grid = new quesail::ui::ObjectGrid;
    grid->setObjectName(QString::fromLatin1(name));
    grid->setModel(model);
    grid->setSelectionBehavior(QAbstractItemView::SelectRows);
    grid->setSelectionMode(QAbstractItemView::SingleSelection);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->verticalHeader()->hide();
    grid->horizontalHeader()->setStretchLastSection(true);
    return grid;
}

QPlainTextEdit *createCodeEditor(const char *name, ConfSyntaxHighlighter::Mode mode, bool readOnly = false) {
    auto *edit = new quesail::ui::MultiLineInput;
    edit->setObjectName(QString::fromLatin1(name));
    edit->setReadOnly(readOnly);
    new ConfSyntaxHighlighter(mode, edit->document());
    return edit;
}

} // namespace

ServerOpsPane::ServerOpsPane(QVector<quesail::ConnectionProfile> profiles,
                             ResolveProfile resolveProfile,
                             TrustHostKey trustHostKey,
                             QWidget *parent)
    : WorkspacePane(parent),
      resolveProfile_(std::move(resolveProfile)),
      trustHostKey_(std::move(trustHostKey)),
      cancel_(quesail::cancellation()) {
    initLayout(std::move(profiles), false, FocusSection::Monitor);
}

ServerOpsPane::ServerOpsPane(const quesail::ConnectionProfile &profile,
                             ResolveProfile resolveProfile,
                             TrustHostKey trustHostKey,
                             FocusSection section,
                             QWidget *parent)
    : WorkspacePane(parent),
      resolveProfile_(std::move(resolveProfile)),
      trustHostKey_(std::move(trustHostKey)),
      cancel_(quesail::cancellation()) {
    profileId = profile.id;
    initLayout(QVector<quesail::ConnectionProfile>{profile}, true, section);
    openForSection(section);
}

void ServerOpsPane::initLayout(QVector<quesail::ConnectionProfile> profiles, bool dedicated, FocusSection section) {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;

    focusedSection_ = section;
    dedicatedMode_ = dedicated;
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName("serverOpsPane");

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    if (dedicated && !profiles.isEmpty()) {
        const auto &profile = profiles.first();
        serverPromptLabel_ = new QLabel(QStringLiteral("%1 (%2@%3:%4)")
                                            .arg(profile.name, profile.ssh.user, profile.ssh.host)
                                            .arg(profile.ssh.port));
        topRow->addWidget(serverPromptLabel_);
    } else {
        serverPromptLabel_ = new QLabel("目标 SSH 主机");
        topRow->addWidget(serverPromptLabel_);
        serverSelect_ = new Select;
        serverSelect_->setObjectName("serverOpsHostSelect");
        serverSelect_->setMinimumWidth(240);
        topRow->addWidget(serverSelect_);

        auto *refreshBtn = new Button("刷新进程与服务", "serverOpsRefresh", Icon::Refresh);
        refreshBtn->setProperty("primary", true);
        topRow->addWidget(refreshBtn);
        connect(refreshBtn, &QToolButton::clicked, this, [this] {
            refreshProcesses();
            refreshSystemdUnits();
        });
    }
    stopBtn_ = new Button("停止操作", "serverOpsStop", Icon::Stop);
    stopBtn_->setEnabled(false);
    topRow->addWidget(stopBtn_);
    topRow->addStretch();
    statusLabel_ = new QLabel(dedicated ? QString{} : QStringLiteral("请选择一个已配置的 SSH 连接"));
    statusLabel_->setObjectName("serverOpsStatus");
    topRow->addWidget(statusLabel_);
    root->addLayout(topRow);

    if (dedicated) {
        switch (section) {
        case FocusSection::Processes:
            root->addWidget(buildProcessesTab(), 1);
            break;
        case FocusSection::Systemd:
            root->addWidget(buildSystemdTab(), 1);
            break;
        case FocusSection::Nginx:
            root->addWidget(buildNginxTab(), 1);
            break;
        case FocusSection::Frp:
            root->addWidget(buildFrpTab(), 1);
            break;
        case FocusSection::Docker:
            root->addWidget(buildDockerTab(), 1);
            break;
        case FocusSection::Dns:
            root->addWidget(buildDnsTab(), 1);
            break;
        case FocusSection::Firewall:
            root->addWidget(buildFirewallTab(), 1);
            break;
        case FocusSection::Python:
            root->addWidget(buildPythonTab(), 1);
            break;
        case FocusSection::Updates:
            root->addWidget(buildUpdatesTab(), 1);
            break;
        case FocusSection::FileSearch:
            root->addWidget(buildFileSearchTab(), 1);
            break;
        }
    } else {
        tabs_ = new QTabWidget;
        tabs_->setObjectName("serverOpsTabs");
        tabs_->addTab(buildProcessesTab(), "进程监控");
        tabs_->addTab(buildSystemdTab(), "Systemd 服务");
        tabs_->addTab(buildNginxTab(), "Nginx 配置");
        tabs_->addTab(buildFrpTab(), "FRP 内网穿透");
        tabs_->addTab(buildDockerTab(), "Docker 容器");
        tabs_->addTab(buildDnsTab(), "DNS 配置");
        tabs_->addTab(buildFirewallTab(), "防火墙管理");
        tabs_->addTab(buildPythonTab(), "Python 环境");
        tabs_->addTab(buildUpdatesTab(), "系统更新");
        tabs_->addTab(buildFileSearchTab(), "文件搜索");
        tabs_->addTab(buildClusterTab(), "集群批量命令");
        root->addWidget(tabs_, 1);
    }

    connect(stopBtn_, &QToolButton::clicked, this, &ServerOpsPane::cancelOperations);
    setSshProfiles(std::move(profiles), profileId);
}

ServerOpsPane::~ServerOpsPane() {
    cancelOperations();
}

void ServerOpsPane::openForSection(FocusSection section) {
    focusedSection_ = section;
    auto scheduleInitialLoad = [this](FocusSection target) {
        switch (target) {
        case FocusSection::Processes:
            QTimer::singleShot(0, this, [this] { refreshProcesses(); });
            break;
        case FocusSection::Systemd:
            QTimer::singleShot(0, this, [this] { refreshSystemdUnits(); });
            break;
        case FocusSection::Docker:
            QTimer::singleShot(0, this, [this] { refreshDockerContainers(); });
            break;
        case FocusSection::Dns:
            QTimer::singleShot(0, this, [this] { refreshDns(); });
            break;
        case FocusSection::Firewall:
            QTimer::singleShot(0, this, [this] { refreshFirewall(); });
            break;
        case FocusSection::Python:
            QTimer::singleShot(0, this, [this] { refreshPython(); });
            break;
        case FocusSection::Updates:
            QTimer::singleShot(0, this, [this] { refreshUpdates(); });
            break;
        case FocusSection::Nginx:
        case FocusSection::Frp:
        case FocusSection::FileSearch:
            break;
        }
    };
    if (dedicatedMode_) {
        scheduleInitialLoad(section);
        return;
    }
    if (!tabs_) return;
    switch (section) {
    case FocusSection::Processes:
        tabs_->setCurrentIndex(0);
        break;
    case FocusSection::Systemd:
        tabs_->setCurrentIndex(1);
        break;
    case FocusSection::Nginx:
        tabs_->setCurrentIndex(2);
        break;
    case FocusSection::Frp:
        tabs_->setCurrentIndex(3);
        break;
    case FocusSection::Docker:
        tabs_->setCurrentIndex(4);
        break;
    case FocusSection::Dns:
        tabs_->setCurrentIndex(5);
        break;
    case FocusSection::Firewall:
        tabs_->setCurrentIndex(6);
        break;
    case FocusSection::Python:
        tabs_->setCurrentIndex(7);
        break;
    case FocusSection::Updates:
        tabs_->setCurrentIndex(8);
        break;
    case FocusSection::FileSearch:
        tabs_->setCurrentIndex(9);
        break;
    }
    scheduleInitialLoad(section);
}

QJsonObject ServerOpsPane::sessionState() const {
    return {{QStringLiteral("kind"), QStringLiteral("serverOps")},
            {QStringLiteral("profileId"), profileId},
            {QStringLiteral("section"), int(focusedSection_)},
            {QStringLiteral("dedicated"), dedicatedMode_}};
}

void ServerOpsPane::setSshProfiles(QVector<quesail::ConnectionProfile> profiles, const QString &preferredId) {
    sshProfiles_.clear();
    if (serverSelect_) serverSelect_->clear();
    if (clusterHostList_) clusterHostList_->clear();
    for (const auto &p : profiles) {
        if (p.driver != quesail::DatabaseKind::Ssh) continue;
        sshProfiles_.append(p);
        const QString label = QString("%1 (%2@%3:%4)").arg(p.name, p.ssh.user, p.ssh.host).arg(p.ssh.port);
        if (serverSelect_) serverSelect_->addItem(label, p.id);
        if (clusterHostList_) {
            auto *item = new QListWidgetItem(label);
            item->setData(Qt::UserRole, p.id);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Checked);
            clusterHostList_->addItem(item);
        }
    }
    if (serverSelect_ && !preferredId.isEmpty()) {
        const int idx = serverSelect_->findData(preferredId);
        if (idx >= 0) serverSelect_->setCurrentIndex(idx);
    }
    if (sshProfiles_.isEmpty())
        statusLabel_->setText("尚未配置 SSH 连接，请先新建 SSH 连接");
    else if (!dedicatedMode_)
        statusLabel_->setText(quesail::trText(QString("已加载 %1 台 SSH 主机")).arg(sshProfiles_.size()));
}

void ServerOpsPane::cancelOperations() {
    if (cancel_) cancel_->store(true);
    stopBtn_->setEnabled(false);
}

QString ServerOpsPane::selectedServerId() const {
    return !profileId.isEmpty() ? profileId
        : (serverSelect_ ? serverSelect_->currentData().toString() : QString{});
}

std::optional<quesail::ConnectionProfile> ServerOpsPane::prepareProfile(const QString &profileId, QString *errorOut) {
    if (profileId.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("请先选择 SSH 主机");
        return std::nullopt;
    }
    if (resolveProfile_) {
        if (auto resolved = resolveProfile_(profileId))
            return resolved;
        if (errorOut) *errorOut = QStringLiteral("未提供 SSH 登录凭据或已取消");
        return std::nullopt;
    }
    for (const auto &p : sshProfiles_)
        if (p.id == profileId) return p;
    if (errorOut) *errorOut = QStringLiteral("找不到目标 SSH 配置");
    return std::nullopt;
}

void ServerOpsPane::runRemoteCommand(const QString &profileId, const QString &command, ExecDone done) {
    QString err;
    auto profile = prepareProfile(profileId, &err);
    if (!profile) {
        statusLabel_->setText(err);
        if (done) done(std::nullopt, err);
        return;
    }
    cancel_ = quesail::cancellation();
    stopBtn_->setEnabled(true);
    statusLabel_->setText("正在执行远程命令…");
    auto token = cancel_;
    runDatabaseJob(this, [profile = *profile, command, token] {
        auto session = quesail::openSshSession(profile, token);
        return session->execCommand(command, token);
    }, [this, done = std::move(done)](std::optional<quesail::SshExecResult> result, const QString &error) {
        stopBtn_->setEnabled(false);
        if (!result)
            statusLabel_->setText(error);
        else
            statusLabel_->setText(quesail::trText(QString("命令完成（退出码 %1）")).arg(result->exitStatus));
        if (done) done(std::move(result), error);
    });
}

void ServerOpsPane::readRemoteFile(const QString &profileId, const QString &path,
                                   std::function<void(std::optional<quesail::SftpFileSnapshot>, QString)> done) {
    QString err;
    auto profile = prepareProfile(profileId, &err);
    if (!profile) {
        statusLabel_->setText(err);
        if (done) done(std::nullopt, err);
        return;
    }
    cancel_ = quesail::cancellation();
    stopBtn_->setEnabled(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在读取远程文件 %1")).arg(path));
    auto token = cancel_;
    runDatabaseJob(this, [profile = *profile, path, token] {
        auto session = quesail::openSshSession(profile, token);
        return session->readFile(path);
    }, [this, path, done = std::move(done)](std::optional<quesail::SftpFileSnapshot> snap, const QString &error) {
        stopBtn_->setEnabled(false);
        statusLabel_->setText(snap ? quesail::trText(QStringLiteral("已读取 %1")).arg(path) : error);
        if (done) done(std::move(snap), error);
    });
}

void ServerOpsPane::writeRemoteFile(const QString &profileId, const QString &path, const QByteArray &content,
                                    std::function<void(bool, QString)> done) {
    QString err;
    auto profile = prepareProfile(profileId, &err);
    if (!profile) {
        statusLabel_->setText(err);
        if (done) done(false, err);
        return;
    }
    cancel_ = quesail::cancellation();
    stopBtn_->setEnabled(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在写入远程文件 %1")).arg(path));
    auto token = cancel_;
    runDatabaseJob(this, [profile = *profile, path, content, token] {
        auto session = quesail::openSshSession(profile, token);
        session->saveFile(path, content, std::nullopt, nullptr);
        return true;
    }, [this, path, done = std::move(done)](std::optional<bool> ok, const QString &error) {
        stopBtn_->setEnabled(false);
        statusLabel_->setText(ok ? quesail::trText(QStringLiteral("已保存 %1")).arg(path) : error);
        if (done) done(ok.value_or(false), error);
    });
}

QWidget *ServerOpsPane::buildProcessesTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *procPanel = new QWidget;
    auto *procLayout = new QVBoxLayout(procPanel);
    auto *procBar = new QHBoxLayout;
    compactToolbarRow(procBar, 0, 0, 0);
    procFilterEdit_ = new TextInput;
    procFilterEdit_->setObjectName("serverOpsProcFilter");
    procFilterEdit_->setPlaceholderText("筛选进程（PID / 命令）");
    auto *procRefresh = new Button("读取进程", "serverOpsReadProcs", Icon::Refresh);
    procRefresh->setProperty("primary", true);
    auto *procKill = new Button("终止进程", "serverOpsKillProc", Icon::Stop);
    procBar->addWidget(procFilterEdit_, 1);
    procBar->addWidget(procRefresh);
    procBar->addWidget(procKill);
    procLayout->addLayout(procBar);

    procModel_ = new QStandardItemModel(this);
    procModel_->setHorizontalHeaderLabels({"用户", "PID", "CPU%", "内存%", "状态", "命令"});
    procGrid_ = createOpsTable(procModel_, "serverOpsProcGrid");
    procLayout->addWidget(procGrid_, 1);

    connect(procRefresh, &QToolButton::clicked, this, &ServerOpsPane::refreshProcesses);
    connect(procKill, &QToolButton::clicked, this, [this] {
        if (!procGrid_ || !procModel_) return;
        const auto idx = procGrid_->currentIndex();
        if (!idx.isValid()) return;
        const QString pid = procModel_->index(idx.row(), 1).data().toString();
        bool ok = false;
        const qint64 num = pid.toLongLong(&ok);
        if (!ok || num <= 1) return;
        if (QMessageBox::question(this, "终止进程", quesail::trText(QString("确定发送 SIGTERM 给 PID %1 ？")).arg(num)) != QMessageBox::Yes)
            return;
        runRemoteCommand(selectedServerId(), QString("kill -15 %1").arg(num), [this](auto, const QString &) {
            refreshProcesses();
        });
    });
    return procPanel;
}

QWidget *ServerOpsPane::buildSystemdTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *sysPanel = new QWidget;
    auto *sysLayout = new QVBoxLayout(sysPanel);
    auto *sysBar = new QHBoxLayout;
    compactToolbarRow(sysBar, 0, 0, 0);
    unitFilterEdit_ = new TextInput;
    unitFilterEdit_->setObjectName("serverOpsUnitFilter");
    unitFilterEdit_->setPlaceholderText("筛选 Systemd 服务");
    auto *unitRead = new Button("读取服务", "serverOpsReadUnits", Icon::Refresh);
    auto *unitStart = new Button("启动", "serverOpsUnitStart", Icon::Run);
    auto *unitStop = new Button("停止", "serverOpsUnitStop", Icon::Stop);
    auto *unitRestart = new Button("重启", "serverOpsUnitRestart", Icon::Refresh);
    auto *unitCat = new Button("查看单元文件", "serverOpsUnitCat", Icon::Document);
    for (QWidget *w : std::initializer_list<QWidget *>{unitFilterEdit_, unitRead, unitStart, unitStop, unitRestart, unitCat})
        sysBar->addWidget(w, w == unitFilterEdit_ ? 1 : 0);
    sysLayout->addLayout(sysBar);

    unitModel_ = new QStandardItemModel(this);
    unitModel_->setHorizontalHeaderLabels({"Unit", "Load", "Active", "Sub", "描述"});
    unitGrid_ = createOpsTable(unitModel_, "serverOpsUnitGrid");
    sysLayout->addWidget(unitGrid_, 1);

    auto *unitSyntaxBar = new QHBoxLayout;
    unitSyntaxBar->addWidget(new QLabel("Systemd Unit 内容与语法检查"));
    unitSyntaxBar->addStretch();
    auto *checkUnitBtn = new Button("校验 Unit 语法", "serverOpsValidateSystemd", Icon::Check);
    unitSyntaxBar->addWidget(checkUnitBtn);
    sysLayout->addLayout(unitSyntaxBar);

    systemdEditor_ = createCodeEditor("serverOpsSystemdEditor", ConfSyntaxHighlighter::IniMode, false);
    systemdEditor_->setPlainText("[Unit]\nDescription=Example Service\n\n[Service]\nExecStart=/usr/bin/python3 -m http.server 8000\nRestart=on-failure\n\n[Install]\nWantedBy=multi-user.target\n");
    sysLayout->addWidget(systemdEditor_, 1);
    systemdDiagLabel_ = new QLabel("点击“校验 Unit 语法”检查配置");
    systemdDiagLabel_->setObjectName("serverOpsSystemdDiag");
    systemdDiagLabel_->setWordWrap(true);
    sysLayout->addWidget(systemdDiagLabel_);

    connect(unitRead, &QToolButton::clicked, this, &ServerOpsPane::refreshSystemdUnits);
    connect(unitStart, &QToolButton::clicked, this, [this] { runSystemdAction("start"); });
    connect(unitStop, &QToolButton::clicked, this, [this] { runSystemdAction("stop"); });
    connect(unitRestart, &QToolButton::clicked, this, [this] { runSystemdAction("restart"); });
    connect(unitCat, &QToolButton::clicked, this, &ServerOpsPane::loadSelectedSystemdUnitFile);
    connect(checkUnitBtn, &QToolButton::clicked, this, [this] {
        const auto sum = quesail::parseSystemdUnit(systemdEditor_->toPlainText());
        if (sum.diagnostics.isEmpty()) {
            systemdDiagLabel_->setText(quesail::trText(QString("Systemd 语法有效 · 节：[%1] · ExecStart=%2"))
                                           .arg(sum.sections.join(", "), sum.execStart));
        } else {
            QStringList msgs;
            for (const auto &d : sum.diagnostics)
                msgs << quesail::trText(QString("第 %1 行 [%2] %3")).arg(d.line).arg(d.severity, d.message);
            systemdDiagLabel_->setText(msgs.join(" | "));
        }
    });
    return sysPanel;
}

void ServerOpsPane::refreshProcesses() {
    runRemoteCommand(selectedServerId(), "ps aux", [this](std::optional<quesail::SshExecResult> res, const QString &) {
        if (!res) return;
        processes_ = quesail::parsePsAuxOutput(res->stdoutText);
        procModel_->removeRows(0, procModel_->rowCount());
        const QString filter = procFilterEdit_->text().trimmed();
        for (const auto &p : processes_) {
            if (!filter.isEmpty() && !p.command.contains(filter, Qt::CaseInsensitive) && !p.pid.contains(filter))
                continue;
            procModel_->appendRow({new QStandardItem(p.user), new QStandardItem(p.pid),
                                   new QStandardItem(p.cpu), new QStandardItem(p.mem),
                                   new QStandardItem(p.stat), new QStandardItem(p.command)});
        }
    });
}

void ServerOpsPane::refreshSystemdUnits() {
    runRemoteCommand(selectedServerId(),
                     "systemctl list-units --type=service --all --no-pager --no-legend",
                     [this](std::optional<quesail::SshExecResult> res, const QString &) {
        if (!res) return;
        units_ = quesail::parseSystemdUnitsOutput(res->stdoutText);
        unitModel_->removeRows(0, unitModel_->rowCount());
        const QString filter = unitFilterEdit_->text().trimmed();
        for (const auto &u : units_) {
            if (!filter.isEmpty() && !u.unit.contains(filter, Qt::CaseInsensitive) &&
                !u.description.contains(filter, Qt::CaseInsensitive))
                continue;
            unitModel_->appendRow({new QStandardItem(u.unit), new QStandardItem(u.load),
                                   new QStandardItem(u.active), new QStandardItem(u.sub),
                                   new QStandardItem(u.description)});
        }
    });
}

void ServerOpsPane::runSystemdAction(const QString &action) {
    const auto idx = unitGrid_->currentIndex();
    if (!idx.isValid()) return;
    const QString unit = unitModel_->index(idx.row(), 0).data().toString();
    try {
        const QString cmd = quesail::systemdActionCommand(unit, action);
        runRemoteCommand(selectedServerId(), cmd, [this](auto, const QString &) {
            refreshSystemdUnits();
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

void ServerOpsPane::loadSelectedSystemdUnitFile() {
    const auto idx = unitGrid_->currentIndex();
    if (!idx.isValid()) return;
    const QString unit = unitModel_->index(idx.row(), 0).data().toString();
    runRemoteCommand(selectedServerId(), "systemctl cat " + quesail::posixShellQuote(unit) + " --no-pager",
                     [this](std::optional<quesail::SshExecResult> res, const QString &) {
        if (!res) return;
        systemdEditor_->setPlainText(res->stdoutText);
        const auto sum = quesail::parseSystemdUnit(res->stdoutText);
        systemdDiagLabel_->setText(sum.diagnostics.isEmpty()
            ? quesail::trText(QString("已加载单元文件 · %1")).arg(sum.description)
            : sum.diagnostics.first().message);
    });
}

QWidget *ServerOpsPane::buildNginxTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *ngPanel = new QWidget;
    auto *ngLayout = new QVBoxLayout(ngPanel);
    auto *ngBar = new QHBoxLayout;
    compactToolbarRow(ngBar, 0, 0, 0);
    nginxPathEdit_ = new TextInput;
    nginxPathEdit_->setObjectName("serverOpsNginxPath");
    nginxPathEdit_->setText("/etc/nginx/nginx.conf");
    auto *ngLoad = new Button("读取配置", "serverOpsNginxLoad", Icon::Open);
    auto *ngParse = new Button("语法校验", "serverOpsNginxValidate", Icon::Check);
    auto *ngSave = new Button("保存配置", "serverOpsNginxSave", Icon::Save);
    auto *ngTest = new Button("测试 (nginx -t)", "serverOpsNginxTest", Icon::Run);
    auto *ngReload = new Button("重载", "serverOpsNginxReload", Icon::Refresh);
    ngBar->addWidget(new QLabel("Nginx 路径"));
    ngBar->addWidget(nginxPathEdit_, 1);
    for (auto *b : {ngLoad, ngParse, ngSave, ngTest, ngReload})
        ngBar->addWidget(b);
    ngLayout->addLayout(ngBar);

    nginxEditor_ = createCodeEditor("serverOpsNginxEditor", ConfSyntaxHighlighter::NginxMode);
    nginxEditor_->setPlainText("server {\n    listen 80;\n    server_name example.com;\n    location / {\n        proxy_pass http://127.0.0.1:8080;\n    }\n}\n");
    ngLayout->addWidget(nginxEditor_, 1);
    nginxDiagLabel_ = new QLabel("支持离线括号/分号语法分析及远端 nginx -t 验证");
    nginxDiagLabel_->setObjectName("serverOpsNginxDiag");
    nginxDiagLabel_->setWordWrap(true);
    ngLayout->addWidget(nginxDiagLabel_);

    connect(ngParse, &QToolButton::clicked, this, &ServerOpsPane::validateNginxLocal);
    connect(ngLoad, &QToolButton::clicked, this, [this] {
        readRemoteFile(selectedServerId(), nginxPathEdit_->text().trimmed(),
                       [this](std::optional<quesail::SftpFileSnapshot> snap, const QString &) {
            if (!snap) return;
            nginxEditor_->setPlainText(QString::fromUtf8(snap->content));
            validateNginxLocal();
        });
    });
    connect(ngSave, &QToolButton::clicked, this, [this] {
        validateNginxLocal();
        writeRemoteFile(selectedServerId(), nginxPathEdit_->text().trimmed(),
                        nginxEditor_->toPlainText().toUtf8(), nullptr);
    });
    connect(ngTest, &QToolButton::clicked, this, [this] {
        runRemoteCommand(selectedServerId(), "nginx -t", [this](std::optional<quesail::SshExecResult> res, const QString &) {
            if (!res) return;
            nginxDiagLabel_->setText(res->exitStatus == 0
                ? quesail::trText(QStringLiteral("nginx -t 通过：%1")).arg((res->stderrText + res->stdoutText).simplified())
                : quesail::trText(QStringLiteral("nginx -t 失败：%1")).arg((res->stderrText + res->stdoutText).simplified()));
        });
    });
    connect(ngReload, &QToolButton::clicked, this, [this] {
        runRemoteCommand(selectedServerId(), "nginx -s reload || systemctl reload nginx", nullptr);
    });
    return ngPanel;
}

QWidget *ServerOpsPane::buildFrpTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *frpPanel = new QWidget;
    auto *frpLayout = new QVBoxLayout(frpPanel);
    auto *frpBar = new QHBoxLayout;
    compactToolbarRow(frpBar, 0, 0, 0);
    frpPathEdit_ = new TextInput;
    frpPathEdit_->setObjectName("serverOpsFrpPath");
    frpPathEdit_->setText("/etc/frp/frpc.toml");
    auto *frpLoad = new Button("读取配置", "serverOpsFrpLoad", Icon::Open);
    auto *frpParse = new Button("解析语法", "serverOpsFrpValidate", Icon::Check);
    auto *frpSave = new Button("保存配置", "serverOpsFrpSave", Icon::Save);
    auto *frpStatus = new Button("状态检查", "serverOpsFrpStatus", Icon::Refresh);
    frpBar->addWidget(new QLabel("frps/frpc 路径"));
    frpBar->addWidget(frpPathEdit_, 1);
    for (auto *b : {frpLoad, frpParse, frpSave, frpStatus})
        frpBar->addWidget(b);
    frpLayout->addLayout(frpBar);

    frpEditor_ = createCodeEditor("serverOpsFrpEditor", ConfSyntaxHighlighter::IniMode);
    frpEditor_->setPlainText("serverAddr = \"127.0.0.1\"\nserverPort = 7000\n\n[[proxies]]\nname = \"web\"\ntype = \"tcp\"\nlocalPort = 8080\nremotePort = 6000\n");
    frpLayout->addWidget(frpEditor_, 1);
    frpDiagLabel_ = new QLabel("兼容 frps / frpc TOML 与 INI 格式语法校验");
    frpDiagLabel_->setObjectName("serverOpsFrpDiag");
    frpDiagLabel_->setWordWrap(true);
    frpLayout->addWidget(frpDiagLabel_);

    connect(frpParse, &QToolButton::clicked, this, &ServerOpsPane::validateFrpLocal);
    connect(frpLoad, &QToolButton::clicked, this, [this] {
        readRemoteFile(selectedServerId(), frpPathEdit_->text().trimmed(),
                       [this](std::optional<quesail::SftpFileSnapshot> snap, const QString &) {
            if (!snap) return;
            frpEditor_->setPlainText(QString::fromUtf8(snap->content));
            validateFrpLocal();
        });
    });
    connect(frpSave, &QToolButton::clicked, this, [this] {
        validateFrpLocal();
        writeRemoteFile(selectedServerId(), frpPathEdit_->text().trimmed(),
                        frpEditor_->toPlainText().toUtf8(), nullptr);
    });
    connect(frpStatus, &QToolButton::clicked, this, [this] {
        runRemoteCommand(selectedServerId(),
                         "systemctl status frps frpc --no-pager 2>&1 || ps aux | grep -E 'frp[sc]' | grep -v grep",
                         [this](std::optional<quesail::SshExecResult> res, const QString &) {
            if (!res) return;
            frpDiagLabel_->setText((res->stdoutText + res->stderrText).trimmed().left(240));
        });
    });
    return frpPanel;
}

void ServerOpsPane::validateNginxLocal() {
    const auto sum = quesail::parseNginxConfig(nginxEditor_->toPlainText());
    if (sum.diagnostics.isEmpty()) {
        nginxDiagLabel_->setText(quesail::trText(QString("Nginx 语法通过 · listen=%1 · server_name=%2 · upstream=%3"))
                                     .arg(sum.listens.join(", "), sum.servers.join(", "), sum.upstreams.join(", ")));
    } else {
        QStringList errs;
        for (const auto &d : sum.diagnostics)
            errs << quesail::trText(QString("第 %1 行：%2")).arg(d.line).arg(d.message);
        nginxDiagLabel_->setText(errs.join(" | "));
    }
}

void ServerOpsPane::validateFrpLocal() {
    const auto sum = quesail::parseFrpConfig(frpEditor_->toPlainText());
    if (sum.diagnostics.isEmpty()) {
        frpDiagLabel_->setText(quesail::trText(QString("FRP(%1) 解析通过 · 地址=%2 · 端口=%3 · 代理=%4"))
                                   .arg(sum.format, sum.serverAddr).arg(sum.bindOrServerPort).arg(sum.proxies.join(", ")));
    } else {
        QStringList errs;
        for (const auto &d : sum.diagnostics)
            errs << quesail::trText(QString("第 %1 行：%2")).arg(d.line).arg(d.message);
        frpDiagLabel_->setText(errs.join(" | "));
    }
}

QWidget *ServerOpsPane::buildDockerTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    auto *refreshBtn = new Button("读取 Docker 容器", "serverOpsDockerRefresh", Icon::Refresh);
    auto *startBtn = new Button("启动容器", "serverOpsDockerStart", Icon::Run);
    auto *stopBtn = new Button("停止容器", "serverOpsDockerStop", Icon::Stop);
    auto *restartBtn = new Button("重启容器", "serverOpsDockerRestart", Icon::Refresh);
    auto *logsBtn = new Button("查看日志", "serverOpsDockerLogs", Icon::Document);
    for (auto *b : {refreshBtn, startBtn, stopBtn, restartBtn, logsBtn})
        bar->addWidget(b);
    bar->addStretch();
    layout->addLayout(bar);

    dockerModel_ = new QStandardItemModel(this);
    dockerModel_->setHorizontalHeaderLabels({"容器 ID", "名称", "镜像", "状态", "端口映射"});
    dockerGrid_ = createOpsTable(dockerModel_, "serverOpsDockerGrid");
    layout->addWidget(dockerGrid_, 1);

    dockerLogView_ = new MultiLineInput;
    dockerLogView_->setObjectName("serverOpsDockerLogsView");
    dockerLogView_->setReadOnly(true);
    dockerLogView_->setMaximumHeight(180);
    layout->addWidget(dockerLogView_);

    connect(refreshBtn, &QToolButton::clicked, this, &ServerOpsPane::refreshDockerContainers);
    connect(startBtn, &QToolButton::clicked, this, [this] { runDockerAction("start"); });
    connect(stopBtn, &QToolButton::clicked, this, [this] { runDockerAction("stop"); });
    connect(restartBtn, &QToolButton::clicked, this, [this] { runDockerAction("restart"); });
    connect(logsBtn, &QToolButton::clicked, this, [this] {
        const auto idx = dockerGrid_->currentIndex();
        if (!idx.isValid()) return;
        const QString cid = dockerModel_->index(idx.row(), 0).data().toString();
        runRemoteCommand(selectedServerId(), "docker logs --tail 200 " + quesail::posixShellQuote(cid),
                         [this](std::optional<quesail::SshExecResult> res, const QString &) {
            if (!res) return;
            dockerLogView_->setPlainText(res->stdoutText + res->stderrText);
        });
    });
    return page;
}

void ServerOpsPane::refreshDockerContainers() {
    runRemoteCommand(selectedServerId(),
                     "docker ps -a --format '{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\\t{{.Ports}}'",
                     [this](std::optional<quesail::SshExecResult> res, const QString &) {
        if (!res) return;
        containers_ = quesail::parseDockerPsOutput(res->stdoutText);
        dockerModel_->removeRows(0, dockerModel_->rowCount());
        for (const auto &c : containers_) {
            dockerModel_->appendRow({new QStandardItem(c.id), new QStandardItem(c.name),
                                     new QStandardItem(c.image), new QStandardItem(c.status),
                                     new QStandardItem(c.ports)});
        }
    });
}

void ServerOpsPane::runDockerAction(const QString &action) {
    const auto idx = dockerGrid_->currentIndex();
    if (!idx.isValid()) return;
    const QString cid = dockerModel_->index(idx.row(), 0).data().toString();
    try {
        runRemoteCommand(selectedServerId(), quesail::dockerActionCommand(cid, action),
                         [this](auto, const QString &) { refreshDockerContainers(); });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

QWidget *ServerOpsPane::buildDnsTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    auto *refreshBtn = new Button("读取 DNS 配置", "serverOpsDnsRefresh", Icon::Refresh);
    refreshBtn->setProperty("primary", true);
    dnsLookupEdit_ = new TextInput;
    dnsLookupEdit_->setObjectName("serverOpsDnsDomain");
    dnsLookupEdit_->setPlaceholderText("域名解析测试，例如 example.com");
    auto *dnsTestBtn = new Button("测试 DNS 解析", "serverOpsDnsLookup", Icon::Search);
    bar->addWidget(refreshBtn);
    bar->addSpacing(8);
    bar->addWidget(dnsLookupEdit_, 1);
    bar->addWidget(dnsTestBtn);
    layout->addLayout(bar);

    dnsView_ = new MultiLineInput;
    dnsView_->setObjectName("serverOpsDnsView");
    dnsView_->setReadOnly(true);
    layout->addWidget(dnsView_, 1);

    auto runLookup = [this] {
        if (!dnsLookupEdit_) return;
        const QString host = dnsLookupEdit_->text().trimmed();
        if (host.isEmpty()) return;
        const QString cmd = QString("getent ahosts %1 || nslookup %1").arg(quesail::posixShellQuote(host));
        runRemoteCommand(selectedServerId(), cmd, [this](std::optional<quesail::SshExecResult> res, const QString &) {
            if (!res || !dnsView_) return;
            dnsView_->appendPlainText(quesail::trText(QStringLiteral("\n--- DNS 查询 ---\n%1%2")).arg(res->stdoutText, res->stderrText));
        });
    };
    connect(refreshBtn, &QToolButton::clicked, this, &ServerOpsPane::refreshDns);
    connect(dnsTestBtn, &QToolButton::clicked, this, runLookup);
    connect(dnsLookupEdit_, &QLineEdit::returnPressed, this, runLookup);
    return page;
}

namespace {
QWidget *buildSimpleInspectTab(const QString &buttonLabel,
                               const char *buttonName,
                               QPlainTextEdit *&viewOut,
                               const char *viewName,
                               ServerOpsPane *owner,
                               void (ServerOpsPane::*slot)()) {
    using namespace quesail::ui;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    auto *refreshBtn = new Button(buttonLabel, buttonName, QuickActionIcon::Refresh);
    refreshBtn->setProperty("primary", true);
    bar->addWidget(refreshBtn);
    bar->addStretch();
    layout->addLayout(bar);

    viewOut = new MultiLineInput;
    viewOut->setObjectName(QString::fromLatin1(viewName));
    viewOut->setReadOnly(true);
    layout->addWidget(viewOut, 1);

    QObject::connect(refreshBtn, &QToolButton::clicked, owner, slot);
    return page;
}
} // namespace

QWidget *ServerOpsPane::buildFirewallTab() {
    return buildSimpleInspectTab("读取防火墙规则", "serverOpsFirewallRefresh",
                                 firewallView_, "serverOpsFirewallView",
                                 this, &ServerOpsPane::refreshFirewall);
}

QWidget *ServerOpsPane::buildPythonTab() {
    return buildSimpleInspectTab("读取 Python 环境", "serverOpsPythonRefresh",
                                 pythonView_, "serverOpsPythonView",
                                 this, &ServerOpsPane::refreshPython);
}

QWidget *ServerOpsPane::buildUpdatesTab() {
    return buildSimpleInspectTab("检查系统更新", "serverOpsUpdatesRefresh",
                                 updatesView_, "serverOpsUpdatesView",
                                 this, &ServerOpsPane::refreshUpdates);
}

void ServerOpsPane::refreshDns() {
    runRemoteCommand(selectedServerId(), QStringLiteral("cat /etc/resolv.conf 2>&1"),
                     [this](std::optional<quesail::SshExecResult> res, const QString &) {
        if (!res || !dnsView_) return;
        const auto entries = quesail::parseResolvConf(res->stdoutText);
        QString summary = res->stdoutText;
        if (!entries.isEmpty()) {
            QStringList lines{quesail::trText(QString("解析到 %1 条指令：")).arg(entries.size())};
            for (const auto &pair : entries)
                lines << pair.first + QStringLiteral(" = ") + pair.second;
            summary = quesail::trText(QStringLiteral("%1\n\n--- 原始内容 ---\n%2")).arg(lines.join('\n'), res->stdoutText);
        }
        dnsView_->setPlainText(summary);
    });
}

void ServerOpsPane::refreshFirewall() {
    runRemoteCommand(selectedServerId(),
                     QStringLiteral("ufw status verbose 2>/dev/null || firewall-cmd --list-all 2>/dev/null || iptables -L -n 2>&1"),
                     [this](std::optional<quesail::SshExecResult> fw, const QString &) {
        if (fw && firewallView_)
            firewallView_->setPlainText(fw->stdoutText + fw->stderrText);
    });
}

void ServerOpsPane::refreshPython() {
    runRemoteCommand(selectedServerId(),
                     QStringLiteral("which python3 python pip3 pyenv conda 2>/dev/null; python3 --version 2>&1; pyenv versions 2>/dev/null; conda info --envs 2>/dev/null; pip3 list 2>/dev/null | head -n 50"),
                     [this](std::optional<quesail::SshExecResult> py, const QString &) {
        if (py && pythonView_)
            pythonView_->setPlainText(py->stdoutText + py->stderrText);
    });
}

void ServerOpsPane::refreshUpdates() {
    runRemoteCommand(selectedServerId(),
                     QStringLiteral("apt list --upgradable 2>/dev/null | head -n 80 || dnf check-update -q 2>/dev/null || checkupdates 2>/dev/null || echo '未检测到可查询的包管理器'"),
                     [this](std::optional<quesail::SshExecResult> up, const QString &) {
        if (up && updatesView_)
            updatesView_->setPlainText(up->stdoutText + up->stderrText);
    });
}

QWidget *ServerOpsPane::buildFileSearchTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    searchRootEdit_ = new TextInput;
    searchRootEdit_->setObjectName("serverOpsSearchRoot");
    searchRootEdit_->setText("/etc");
    searchGlobEdit_ = new TextInput;
    searchGlobEdit_->setObjectName("serverOpsSearchGlob");
    searchGlobEdit_->setText("*.conf");
    searchTextEdit_ = new TextInput;
    searchTextEdit_->setObjectName("serverOpsSearchContent");
    searchTextEdit_->setPlaceholderText("可选：文件内容关键词");
    auto *searchBtn = new Button("搜索文件", "serverOpsRunFileSearch", Icon::Search);
    searchBtn->setProperty("primary", true);
    bar->addWidget(new QLabel("目录"));
    bar->addWidget(searchRootEdit_, 1);
    bar->addWidget(new QLabel("文件名模式"));
    bar->addWidget(searchGlobEdit_, 1);
    bar->addWidget(new QLabel("内容包含"));
    bar->addWidget(searchTextEdit_, 1);
    bar->addWidget(searchBtn);
    layout->addLayout(bar);

    auto *split = new QSplitter(Qt::Horizontal);
    searchResultsList_ = new QListWidget;
    searchResultsList_->setObjectName("serverOpsSearchResults");
    searchPreviewEdit_ = new MultiLineInput;
    searchPreviewEdit_->setObjectName("serverOpsSearchPreview");
    searchPreviewEdit_->setReadOnly(true);
    split->addWidget(searchResultsList_);
    split->addWidget(searchPreviewEdit_);
    split->setSizes({320, 620});
    layout->addWidget(split, 1);

    connect(searchBtn, &QToolButton::clicked, this, &ServerOpsPane::runFileSearch);
    connect(searchResultsList_, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        if (!item) return;
        readRemoteFile(selectedServerId(), item->text(),
                       [this](std::optional<quesail::SftpFileSnapshot> snap, const QString &) {
            if (!snap) return;
            searchPreviewEdit_->setPlainText(QString::fromUtf8(snap->content.left(128 * 1024)));
        });
    });
    return page;
}

void ServerOpsPane::runFileSearch() {
    try {
        const QString cmd = quesail::serverFileSearchCommand(
            searchRootEdit_->text(), searchGlobEdit_->text(), searchTextEdit_->text());
        runRemoteCommand(selectedServerId(), cmd, [this](std::optional<quesail::SshExecResult> res, const QString &) {
            if (!res) return;
            searchResultsList_->clear();
            for (const QString &path : res->stdoutText.split('\n', Qt::SkipEmptyParts))
                searchResultsList_->addItem(path.trimmed());
            statusLabel_->setText(quesail::trText(QString("找到 %1 个匹配文件")).arg(searchResultsList_->count()));
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

QWidget *ServerOpsPane::buildClusterTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *cmdBar = new QHBoxLayout;
    compactToolbarRow(cmdBar, 0, 0, 0);
    clusterCommandEdit_ = new TextInput;
    clusterCommandEdit_->setObjectName("serverOpsClusterCommand");
    clusterCommandEdit_->setPlaceholderText("输入要在选中服务器上同时执行的 Shell 命令，例如 uname -a && uptime");
    auto *execBtn = new Button("多机同时执行", "serverOpsClusterRun", Icon::Run);
    execBtn->setProperty("primary", true);
    cmdBar->addWidget(new QLabel("集群命令"));
    cmdBar->addWidget(clusterCommandEdit_, 1);
    cmdBar->addWidget(execBtn);
    layout->addLayout(cmdBar);

    auto *split = new QSplitter(Qt::Horizontal);
    clusterHostList_ = new QListWidget;
    clusterHostList_->setObjectName("serverOpsClusterHosts");
    split->addWidget(clusterHostList_);

    auto *rightSplit = new QSplitter(Qt::Vertical);
    clusterResultModel_ = new QStandardItemModel(this);
    clusterResultModel_->setHorizontalHeaderLabels({"主机", "退出码", "耗时", "输出摘要"});
    clusterResultGrid_ = createOpsTable(clusterResultModel_, "serverOpsClusterGrid");
    clusterOutputView_ = new MultiLineInput;
    clusterOutputView_->setObjectName("serverOpsClusterOutput");
    clusterOutputView_->setReadOnly(true);
    rightSplit->addWidget(clusterResultGrid_);
    rightSplit->addWidget(clusterOutputView_);
    rightSplit->setSizes({200, 220});
    split->addWidget(rightSplit);
    split->setSizes({260, 680});
    layout->addWidget(split, 1);

    connect(execBtn, &QToolButton::clicked, this, &ServerOpsPane::runClusterCommand);
    connect(clusterResultGrid_, &QTableView::clicked, this, [this](const QModelIndex &idx) {
        if (!idx.isValid()) return;
        clusterOutputView_->setPlainText(clusterResultModel_->index(idx.row(), 0).data(Qt::UserRole).toString());
    });
    return page;
}

void ServerOpsPane::runClusterCommand() {
    const QString cmd = clusterCommandEdit_->text().trimmed();
    if (cmd.isEmpty()) {
        statusLabel_->setText("请输入集群执行命令");
        return;
    }
    QVector<quesail::ConnectionProfile> targets;
    for (int i = 0; i < clusterHostList_->count(); ++i) {
        auto *item = clusterHostList_->item(i);
        if (item->checkState() != Qt::Checked) continue;
        const QString id = item->data(Qt::UserRole).toString();
        QString err;
        if (auto p = prepareProfile(id, &err))
            targets.append(*p);
    }
    if (targets.isEmpty()) {
        statusLabel_->setText("请至少勾选一台 SSH 服务器");
        return;
    }

    clusterResultModel_->removeRows(0, clusterResultModel_->rowCount());
    clusterOutputView_->clear();
    cancel_ = quesail::cancellation();
    stopBtn_->setEnabled(true);
    statusLabel_->setText(quesail::trText(QString("正在对 %1 台主机并发执行命令…")).arg(targets.size()));

    auto remaining = std::make_shared<std::atomic_int>(int(targets.size()));
    const auto token = cancel_;
    QPointer<ServerOpsPane> self(this);

    for (const auto &profile : targets) {
        runDatabaseJob(this, [profile, cmd, token]() -> QPair<quesail::SshExecResult, qint64> {
            QElapsedTimer timer;
            timer.start();
            auto session = quesail::openSshSession(profile, token);
            auto res = session->execCommand(cmd, token);
            return {res, timer.elapsed()};
        }, [self, remaining, name = profile.name](std::optional<QPair<quesail::SshExecResult, qint64>> out, const QString &error) {
            if (!self) return;
            if (!out) {
                auto *hostItem = new QStandardItem(name);
                hostItem->setData(error, Qt::UserRole);
                self->clusterResultModel_->appendRow({hostItem, new QStandardItem("-"),
                                                      new QStandardItem("-"), new QStandardItem(error)});
            } else {
                const auto &res = out->first;
                const QString fullText = res.stdoutText + (res.stderrText.isEmpty() ? QString{} : "\n[stderr]\n" + res.stderrText);
                auto *hostItem = new QStandardItem(name);
                hostItem->setData(fullText, Qt::UserRole);
                self->clusterResultModel_->appendRow({
                    hostItem,
                    new QStandardItem(QString::number(res.exitStatus)),
                    new QStandardItem(QString("%1 ms").arg(out->second)),
                    new QStandardItem(fullText.simplified().left(120))
                });
            }
            if (remaining->fetch_sub(1) == 1) {
                self->stopBtn_->setEnabled(false);
                self->statusLabel_->setText("多机集群命令全部执行完成");
            }
        });
    }
}
