#include "server_ops_pane.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "database_job.hpp"

#include <QApplication>
#include <QClipboard>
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
        const auto &ed = quesail::activeThemeSpec().editor;
        static const QRegularExpression commentRe(QStringLiteral("#.*$"));
        if (mode_ == IniMode) {
            static const QRegularExpression sectionRe(QStringLiteral("^\\s*\\[[^\\]]+\\]"));
            static const QRegularExpression keyRe(QStringLiteral("^\\s*([A-Za-z0-9_.-]+)\\s*="));
            if (const auto m = sectionRe.match(text); m.hasMatch())
                setFormat(m.capturedStart(), m.capturedLength(), QColor(ed.identifierSchema));
            if (const auto m = keyRe.match(text); m.hasMatch())
                setFormat(m.capturedStart(1), m.capturedLength(1), QColor(ed.keyword));
            if (const auto m = commentRe.match(text); m.hasMatch())
                setFormat(m.capturedStart(), m.capturedLength(), QColor(ed.comment));
            return;
        }
        static const QRegularExpression stringRe(QStringLiteral("'[^']*'|\"[^\"]*\""));
        static const QRegularExpression keywordRe(QStringLiteral("\\b(?:server|location|upstream|http|events|listen|server_name|proxy_pass|root|index|include|ssl_certificate|ssl_certificate_key|error_page|access_log|error_log|return|rewrite)\\b"));
        static const QRegularExpression varRe(QStringLiteral("\\$[A-Za-z0-9_]+"));
        for (auto it = keywordRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(m.capturedStart(), m.capturedLength(), QColor(ed.keyword));
        }
        for (auto it = varRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(m.capturedStart(), m.capturedLength(), QColor(ed.variableName));
        }
        for (auto it = stringRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(m.capturedStart(), m.capturedLength(), QColor(ed.stringLiteral));
        }
        if (const auto m = commentRe.match(text); m.hasMatch())
            setFormat(m.capturedStart(), m.capturedLength(), QColor(ed.comment));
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
    grid->setSortingEnabled(true);
    grid->verticalHeader()->hide();
    grid->horizontalHeader()->setStretchLastSection(true);
    return grid;
}

QPlainTextEdit *createCodeEditor(const char *name, ConfSyntaxHighlighter::Mode mode, bool readOnly = false) {
    auto *edit = new quesail::ui::MultiLineInput;
    edit->setObjectName(QString::fromLatin1(name));
    edit->setReadOnly(readOnly);
    auto *highlighter = new ConfSyntaxHighlighter(mode, edit->document());
    quesail::ui::bindThemeRefresh(edit, [highlighter] { highlighter->rehighlight(); });
    return edit;
}

QLabel *createPrivilegeHintLabel(const char *name, const QString &text) {
    auto *label = new QLabel(text);
    label->setObjectName(QString::fromLatin1(name));
    label->setWordWrap(true);
    quesail::ui::bindThemeRefresh(label, [label] {
        const auto &c = quesail::activeThemeSpec().colors;
        label->setStyleSheet(
            QStringLiteral("QLabel { color: %1; background: %2; border: 1px solid %3; border-radius: 4px; padding: 4px 8px; }")
                .arg(c.textSecondary, c.bgSubtle, c.borderSubtle));
    });
    return label;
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
        auto *serverSel = new Select;
        serverSel->setObjectName("serverOpsHostSelect");
        serverSel->setMinimumWidth(240);
        serverSel->setSearchMode(Select::SearchMode::Always);
        serverSelect_ = serverSel;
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
    statusLabel_ = new quesail::ui::SingleLineStatusLabel(dedicated ? QString{} : QStringLiteral("请选择一个已配置的 SSH 连接"));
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
        return quesail::sharedSshSessionPool().execCommand(profile, command, token);
    }, [this, done = std::move(done)](std::optional<quesail::SshExecResult> result, const QString &error) {
        stopBtn_->setEnabled(false);
        if (!result)
            quesail::ui::setStatusLabelText(statusLabel_, error, quesail::ui::StatusTone::Error);
        else
            quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QString("命令完成（退出码 %1）")).arg(result->exitStatus), result->exitStatus == 0 ? quesail::ui::StatusTone::Success : quesail::ui::StatusTone::Warning);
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
        return quesail::sharedSshSessionPool().readFile(profile, path, token);
    }, [this, path, done = std::move(done)](std::optional<quesail::SftpFileSnapshot> snap, const QString &error) {
        stopBtn_->setEnabled(false);
        quesail::ui::setStatusLabelText(statusLabel_, snap ? quesail::trText(QStringLiteral("已读取 %1")).arg(path) : error, snap ? quesail::ui::StatusTone::Success : quesail::ui::StatusTone::Error);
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
        quesail::sharedSshSessionPool().saveFile(profile, path, content, std::nullopt, nullptr, token);
        return true;
    }, [this, path, done = std::move(done)](std::optional<bool> ok, const QString &error) {
        stopBtn_->setEnabled(false);
        quesail::ui::setStatusLabelText(statusLabel_, ok ? quesail::trText(QStringLiteral("已保存 %1")).arg(path) : error, ok ? quesail::ui::StatusTone::Success : quesail::ui::StatusTone::Error);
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
    procFilterEdit_->setPlaceholderText("筛选进程（用户 / PID / 状态 / 命令）");
    auto *procRefresh = new Button("读取进程", "serverOpsReadProcs", Icon::Refresh);
    procRefresh->setProperty("primary", true);
    auto *procKill = new Button("终止进程", "serverOpsKillProc", Icon::Stop);
    auto *procForceKill = new Button("强制终止", "serverOpsForceKillProc", Icon::Erase);
    procBar->addWidget(procFilterEdit_, 1);
    procBar->addWidget(procRefresh);
    procBar->addWidget(procKill);
    procBar->addWidget(procForceKill);
    procLayout->addLayout(procBar);

    procLayout->addWidget(createPrivilegeHintLabel(
        "serverOpsProcPrivilegeHint",
        "仅能向当前 SSH 登录用户拥有权限的进程发送信号；结束系统进程需高权限（Quesail 不保存 sudo 密码）。"));

    procModel_ = new QStandardItemModel(this);
    procModel_->setHorizontalHeaderLabels({"用户", "PID", "CPU%", "内存%", "状态", "命令"});
    procGrid_ = createOpsTable(procModel_, "serverOpsProcGrid");
    procLayout->addWidget(procGrid_, 1);

    connect(procFilterEdit_, &QLineEdit::textChanged, this, &ServerOpsPane::filterProcessesModel);
    connect(procRefresh, &QToolButton::clicked, this, &ServerOpsPane::refreshProcesses);
    connect(procKill, &QToolButton::clicked, this, [this] { killSelectedProcess(15); });
    connect(procForceKill, &QToolButton::clicked, this, [this] { killSelectedProcess(9); });
    return procPanel;
}

void ServerOpsPane::killSelectedProcess(int signal) {
    if (!procGrid_ || !procModel_) return;
    const auto idx = procGrid_->currentIndex();
    if (!idx.isValid()) return;
    const QString owner = procModel_->index(idx.row(), 0).data().toString();
    const QString pid = procModel_->index(idx.row(), 1).data().toString();
    const QString command = procModel_->index(idx.row(), 5).data().toString();
    bool ok = false;
    const qint64 num = pid.toLongLong(&ok);
    if (!ok || num <= 1) return;
    const QString sigName = signal == 9 ? QStringLiteral("SIGKILL (-9)") : QStringLiteral("SIGTERM (-15)");
    const QString ownerWarn = owner == QStringLiteral("root")
        ? QStringLiteral("\n") + quesail::trText(QStringLiteral("该进程属于 root，非 root SSH 用户可能因权限不足而失败。"))
        : QString{};
    const QString prompt = quesail::trText(QString("确定发送 %1 给 PID %2（%3 · %4）？%5"))
                               .arg(sigName)
                               .arg(num)
                               .arg(owner, command.left(80), ownerWarn);
    if (QMessageBox::question(this, signal == 9 ? "强制终止进程" : "终止进程", prompt) != QMessageBox::Yes)
        return;
    runRemoteCommand(selectedServerId(), QString("kill -%1 %2").arg(signal).arg(num), [this](auto, const QString &) {
        refreshProcesses();
    });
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

    connect(unitFilterEdit_, &QLineEdit::textChanged, this, &ServerOpsPane::filterSystemdUnitsModel);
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
        filterProcessesModel();
    });
}

void ServerOpsPane::filterProcessesModel() {
    if (!procModel_ || !procFilterEdit_) return;
    procModel_->removeRows(0, procModel_->rowCount());
    const QString filter = procFilterEdit_->text().trimmed();
    for (const auto &p : processes_) {
        if (!filter.isEmpty() &&
            !p.user.contains(filter, Qt::CaseInsensitive) &&
            !p.pid.contains(filter, Qt::CaseInsensitive) &&
            !p.stat.contains(filter, Qt::CaseInsensitive) &&
            !p.command.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        procModel_->appendRow({new QStandardItem(p.user), new QStandardItem(p.pid),
                               new QStandardItem(p.cpu), new QStandardItem(p.mem),
                               new QStandardItem(p.stat), new QStandardItem(p.command)});
    }
}

void ServerOpsPane::refreshSystemdUnits() {
    runRemoteCommand(selectedServerId(),
                     "systemctl list-units --type=service --all --no-pager --no-legend",
                     [this](std::optional<quesail::SshExecResult> res, const QString &) {
        if (!res) return;
        units_ = quesail::parseSystemdUnitsOutput(res->stdoutText);
        filterSystemdUnitsModel();
    });
}

void ServerOpsPane::filterSystemdUnitsModel() {
    if (!unitModel_ || !unitFilterEdit_) return;
    unitModel_->removeRows(0, unitModel_->rowCount());
    const QString filter = unitFilterEdit_->text().trimmed();
    for (const auto &u : units_) {
        if (!filter.isEmpty() && !u.unit.contains(filter, Qt::CaseInsensitive) &&
            !u.description.contains(filter, Qt::CaseInsensitive) &&
            !u.active.contains(filter, Qt::CaseInsensitive))
            continue;
        unitModel_->appendRow({new QStandardItem(u.unit), new QStandardItem(u.load),
                               new QStandardItem(u.active), new QStandardItem(u.sub),
                               new QStandardItem(u.description)});
    }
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
    dnsFilterEdit_ = new TextInput;
    dnsFilterEdit_->setObjectName("serverOpsDnsFilter");
    dnsFilterEdit_->setPlaceholderText("筛选 DNS 记录（来源 / 指令 / 值）");
    dnsLookupEdit_ = new TextInput;
    dnsLookupEdit_->setObjectName("serverOpsDnsDomain");
    dnsLookupEdit_->setPlaceholderText("域名解析测试，例如 example.com");
    auto *dnsTestBtn = new Button("测试 DNS 解析", "serverOpsDnsLookup", Icon::Search);
    bar->addWidget(refreshBtn);
    bar->addWidget(dnsFilterEdit_, 1);
    bar->addWidget(dnsLookupEdit_, 1);
    bar->addWidget(dnsTestBtn);
    layout->addLayout(bar);

    auto *split = new QSplitter(Qt::Vertical);
    dnsModel_ = new QStandardItemModel(this);
    dnsModel_->setHorizontalHeaderLabels({"来源", "指令", "值", "作用域/备注"});
    dnsGrid_ = createOpsTable(dnsModel_, "serverOpsDnsGrid");
    dnsView_ = new MultiLineInput;
    dnsView_->setObjectName("serverOpsDnsView");
    dnsView_->setReadOnly(true);
    split->addWidget(dnsGrid_);
    split->addWidget(dnsView_);
    split->setSizes({240, 180});
    layout->addWidget(split, 1);

    auto runLookup = [this] {
        if (!dnsLookupEdit_) return;
        const QString host = dnsLookupEdit_->text().trimmed();
        if (host.isEmpty()) return;
        const QString cmd = QString("getent ahosts %1 || nslookup %1 || dig +short %1").arg(quesail::posixShellQuote(host));
        runRemoteCommand(selectedServerId(), cmd, [this](std::optional<quesail::SshExecResult> res, const QString &) {
            if (!res || !dnsView_) return;
            dnsView_->appendPlainText(quesail::trText(QStringLiteral("\n--- DNS 查询 ---\n%1%2")).arg(res->stdoutText, res->stderrText));
        });
    };
    connect(dnsFilterEdit_, &QLineEdit::textChanged, this, &ServerOpsPane::filterDnsModel);
    connect(refreshBtn, &QToolButton::clicked, this, &ServerOpsPane::refreshDns);
    connect(dnsTestBtn, &QToolButton::clicked, this, runLookup);
    connect(dnsLookupEdit_, &QLineEdit::returnPressed, this, runLookup);
    return page;
}

QWidget *ServerOpsPane::buildFirewallTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    auto *refreshBtn = new Button("读取防火墙规则", "serverOpsFirewallRefresh", Icon::Refresh);
    refreshBtn->setProperty("primary", true);
    firewallFilterEdit_ = new TextInput;
    firewallFilterEdit_->setObjectName("serverOpsFirewallFilter");
    firewallFilterEdit_->setPlaceholderText("筛选防火墙规则（区域/链 / 端口 / 动作 / 来源）");
    firewallStatusLabel_ = new quesail::ui::SingleLineStatusLabel("尚未读取");
    firewallStatusLabel_->setObjectName("serverOpsFirewallStatus");
    bar->addWidget(refreshBtn);
    bar->addWidget(firewallFilterEdit_, 1);
    bar->addWidget(firewallStatusLabel_);
    layout->addLayout(bar);

    firewallPrivilegeLabel_ = createPrivilegeHintLabel(
        "serverOpsFirewallPrivilegeHint",
        "只读探测 ufw / firewalld / nftables / iptables / macOS 防火墙；修改规则需确认并在终端使用高权限账号（Quesail 不保存 sudo 密码）。");
    layout->addWidget(firewallPrivilegeLabel_);

    auto *split = new QSplitter(Qt::Vertical);
    firewallModel_ = new QStandardItemModel(this);
    firewallModel_->setHorizontalHeaderLabels({"引擎", "区域/链", "目标/规则", "动作", "来源", "详情"});
    firewallGrid_ = createOpsTable(firewallModel_, "serverOpsFirewallGrid");
    firewallView_ = new MultiLineInput;
    firewallView_->setObjectName("serverOpsFirewallView");
    firewallView_->setReadOnly(true);
    split->addWidget(firewallGrid_);
    split->addWidget(firewallView_);
    split->setSizes({260, 170});
    layout->addWidget(split, 1);

    connect(firewallFilterEdit_, &QLineEdit::textChanged, this, &ServerOpsPane::filterFirewallModel);
    connect(refreshBtn, &QToolButton::clicked, this, &ServerOpsPane::refreshFirewall);
    return page;
}

QWidget *ServerOpsPane::buildPythonTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    auto *refreshBtn = new Button("读取 Python 环境", "serverOpsPythonRefresh", Icon::Refresh);
    refreshBtn->setProperty("primary", true);
    pythonFilterEdit_ = new TextInput;
    pythonFilterEdit_->setObjectName("serverOpsPythonFilter");
    pythonFilterEdit_->setPlaceholderText("筛选解释器、虚拟环境或已安装包");
    bar->addWidget(refreshBtn);
    bar->addWidget(pythonFilterEdit_, 1);
    layout->addLayout(bar);

    auto *split = new QSplitter(Qt::Vertical);
    pythonEnvModel_ = new QStandardItemModel(this);
    pythonEnvModel_->setHorizontalHeaderLabels({"环境", "类型", "版本", "路径", "状态"});
    pythonEnvGrid_ = createOpsTable(pythonEnvModel_, "serverOpsPythonEnvGrid");

    pythonPkgModel_ = new QStandardItemModel(this);
    pythonPkgModel_->setHorizontalHeaderLabels({"已安装包", "版本"});
    pythonPkgGrid_ = createOpsTable(pythonPkgModel_, "serverOpsPythonPkgGrid");

    pythonView_ = new MultiLineInput;
    pythonView_->setObjectName("serverOpsPythonView");
    pythonView_->setReadOnly(true);

    split->addWidget(pythonEnvGrid_);
    split->addWidget(pythonPkgGrid_);
    split->addWidget(pythonView_);
    split->setSizes({170, 210, 130});
    layout->addWidget(split, 1);

    connect(pythonFilterEdit_, &QLineEdit::textChanged, this, &ServerOpsPane::filterPythonModels);
    connect(refreshBtn, &QToolButton::clicked, this, &ServerOpsPane::refreshPython);
    return page;
}

QWidget *ServerOpsPane::buildUpdatesTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    auto *refreshBtn = new Button("检查系统更新", "serverOpsUpdatesRefresh", Icon::Refresh);
    refreshBtn->setProperty("primary", true);
    updatesFilterEdit_ = new TextInput;
    updatesFilterEdit_->setObjectName("serverOpsUpdatesFilter");
    updatesFilterEdit_->setPlaceholderText("筛选可更新软件包或仓库来源");
    updatesDistroLabel_ = new QLabel("支持 Debian/Ubuntu、RHEL/Rocky/Fedora、Arch、macOS");
    updatesDistroLabel_->setObjectName("serverOpsUpdatesDistro");
    bar->addWidget(refreshBtn);
    bar->addWidget(updatesFilterEdit_, 1);
    bar->addWidget(updatesDistroLabel_);
    layout->addLayout(bar);

    updatesPrivilegeLabel_ = createPrivilegeHintLabel(
        "serverOpsUpdatesPrivilegeHint",
        "仅执行只读更新检查；实际升级系统组件需由管理员在 SSH 终端手动确认并提权执行（Quesail 不保存 sudo 密码）。");
    layout->addWidget(updatesPrivilegeLabel_);

    auto *split = new QSplitter(Qt::Vertical);
    updatesModel_ = new QStandardItemModel(this);
    updatesModel_->setHorizontalHeaderLabels({"软件包", "当前版本", "可更新版本", "来源", "包管理器"});
    updatesGrid_ = createOpsTable(updatesModel_, "serverOpsUpdatesGrid");
    updatesView_ = new MultiLineInput;
    updatesView_->setObjectName("serverOpsUpdatesView");
    updatesView_->setReadOnly(true);
    split->addWidget(updatesGrid_);
    split->addWidget(updatesView_);
    split->setSizes({260, 170});
    layout->addWidget(split, 1);

    connect(updatesFilterEdit_, &QLineEdit::textChanged, this, &ServerOpsPane::filterUpdatesModel);
    connect(refreshBtn, &QToolButton::clicked, this, &ServerOpsPane::refreshUpdates);
    return page;
}

void ServerOpsPane::refreshDns() {
    runRemoteCommand(selectedServerId(), quesail::serverDnsInspectCommand(),
                     [this](std::optional<quesail::SshExecResult> res, const QString &) {
        if (!res) return;
        dnsEntries_ = quesail::parseDnsInspectOutput(res->stdoutText + res->stderrText);
        filterDnsModel();
        if (dnsView_) dnsView_->setPlainText(res->stdoutText + res->stderrText);
    });
}

void ServerOpsPane::filterDnsModel() {
    if (!dnsModel_ || !dnsFilterEdit_) return;
    dnsModel_->removeRows(0, dnsModel_->rowCount());
    const QString filter = dnsFilterEdit_->text().trimmed();
    for (const auto &entry : dnsEntries_) {
        if (!filter.isEmpty() &&
            !entry.source.contains(filter, Qt::CaseInsensitive) &&
            !entry.directive.contains(filter, Qt::CaseInsensitive) &&
            !entry.value.contains(filter, Qt::CaseInsensitive) &&
            !entry.detail.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        dnsModel_->appendRow({new QStandardItem(entry.source), new QStandardItem(entry.directive),
                              new QStandardItem(entry.value), new QStandardItem(entry.detail)});
    }
}

void ServerOpsPane::refreshFirewall() {
    runRemoteCommand(selectedServerId(), quesail::serverFirewallInspectCommand(),
                     [this](std::optional<quesail::SshExecResult> fw, const QString &) {
        if (!fw) return;
        const QString combined = fw->stdoutText + fw->stderrText;
        firewallInspect_ = quesail::parseFirewallInspectOutput(combined);
        if (firewallStatusLabel_) {
            firewallStatusLabel_->setText(quesail::trText(QString("引擎：%1 · 状态：%2"))
                                              .arg(firewallInspect_.backend, firewallInspect_.status));
        }
        if (firewallPrivilegeLabel_ && firewallInspect_.requiresPrivilege && !firewallInspect_.privilegeHint.isEmpty())
            firewallPrivilegeLabel_->setText(firewallInspect_.privilegeHint);
        filterFirewallModel();
        if (firewallView_) firewallView_->setPlainText(combined);
    });
}

void ServerOpsPane::filterFirewallModel() {
    if (!firewallModel_ || !firewallFilterEdit_) return;
    firewallModel_->removeRows(0, firewallModel_->rowCount());
    const QString filter = firewallFilterEdit_->text().trimmed();
    for (const auto &rule : firewallInspect_.rules) {
        if (!filter.isEmpty() &&
            !rule.backend.contains(filter, Qt::CaseInsensitive) &&
            !rule.scope.contains(filter, Qt::CaseInsensitive) &&
            !rule.target.contains(filter, Qt::CaseInsensitive) &&
            !rule.action.contains(filter, Qt::CaseInsensitive) &&
            !rule.source.contains(filter, Qt::CaseInsensitive) &&
            !rule.detail.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        firewallModel_->appendRow({new QStandardItem(rule.backend), new QStandardItem(rule.scope),
                                   new QStandardItem(rule.target), new QStandardItem(rule.action),
                                   new QStandardItem(rule.source), new QStandardItem(rule.detail)});
    }
}

void ServerOpsPane::refreshPython() {
    runRemoteCommand(selectedServerId(), quesail::serverPythonInspectCommand(),
                     [this](std::optional<quesail::SshExecResult> py, const QString &) {
        if (!py) return;
        const QString combined = py->stdoutText + py->stderrText;
        pythonInspect_ = quesail::parsePythonInspectOutput(combined);
        filterPythonModels();
        if (pythonView_) pythonView_->setPlainText(combined);
    });
}

void ServerOpsPane::filterPythonModels() {
    if (!pythonFilterEdit_) return;
    const QString filter = pythonFilterEdit_->text().trimmed();
    if (pythonEnvModel_) {
        pythonEnvModel_->removeRows(0, pythonEnvModel_->rowCount());
        for (const auto &env : pythonInspect_.environments) {
            if (!filter.isEmpty() &&
                !env.name.contains(filter, Qt::CaseInsensitive) &&
                !env.kind.contains(filter, Qt::CaseInsensitive) &&
                !env.version.contains(filter, Qt::CaseInsensitive) &&
                !env.path.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
            pythonEnvModel_->appendRow({
                new QStandardItem(env.name),
                new QStandardItem(env.kind),
                new QStandardItem(env.version),
                new QStandardItem(env.path),
                new QStandardItem(env.active ? quesail::trText(QStringLiteral("当前激活"))
                                             : quesail::trText(QStringLiteral("可用")))
            });
        }
    }
    if (pythonPkgModel_) {
        pythonPkgModel_->removeRows(0, pythonPkgModel_->rowCount());
        for (const auto &pkg : pythonInspect_.packages) {
            if (!filter.isEmpty() &&
                !pkg.name.contains(filter, Qt::CaseInsensitive) &&
                !pkg.version.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
            pythonPkgModel_->appendRow({new QStandardItem(pkg.name), new QStandardItem(pkg.version)});
        }
    }
}

void ServerOpsPane::refreshUpdates() {
    runRemoteCommand(selectedServerId(), quesail::serverUpdatesInspectCommand(),
                     [this](std::optional<quesail::SshExecResult> up, const QString &) {
        if (!up) return;
        const QString combined = up->stdoutText + up->stderrText;
        updatesInspect_ = quesail::parseSystemUpdatesOutput(combined);
        if (updatesDistroLabel_) {
            const QString distroText = updatesInspect_.distro.isEmpty() ? QStringLiteral("未知发行版") : updatesInspect_.distro;
            const QString mgrText = updatesInspect_.manager.isEmpty() ? QStringLiteral("-") : updatesInspect_.manager;
            updatesDistroLabel_->setText(quesail::trText(QString("系统：%1 · 包管理器：%2")).arg(distroText, mgrText));
        }
        if (updatesPrivilegeLabel_ && updatesInspect_.requiresPrivilege && !updatesInspect_.privilegeHint.isEmpty())
            updatesPrivilegeLabel_->setText(updatesInspect_.privilegeHint);
        filterUpdatesModel();
        if (updatesView_) updatesView_->setPlainText(combined);
    });
}

void ServerOpsPane::filterUpdatesModel() {
    if (!updatesModel_ || !updatesFilterEdit_) return;
    updatesModel_->removeRows(0, updatesModel_->rowCount());
    const QString filter = updatesFilterEdit_->text().trimmed();
    for (const auto &u : updatesInspect_.updates) {
        if (!filter.isEmpty() &&
            !u.package.contains(filter, Qt::CaseInsensitive) &&
            !u.currentVersion.contains(filter, Qt::CaseInsensitive) &&
            !u.candidateVersion.contains(filter, Qt::CaseInsensitive) &&
            !u.source.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        updatesModel_->appendRow({
            new QStandardItem(u.package),
            new QStandardItem(u.currentVersion),
            new QStandardItem(u.candidateVersion),
            new QStandardItem(u.source),
            new QStandardItem(u.manager)
        });
    }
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

    auto *filterBar = new QHBoxLayout;
    compactToolbarRow(filterBar, 0, 0, 0);
    searchResultFilterEdit_ = new TextInput;
    searchResultFilterEdit_->setObjectName("serverOpsSearchResultFilter");
    searchResultFilterEdit_->setPlaceholderText("按路径或文件名快速筛选结果");
    auto *copyPathBtn = new Button("复制路径", "serverOpsSearchCopyPath", Icon::Copy);
    auto *searchHint = new QLabel("最多显示 200 条匹配路径；无权访问目录会自动跳过");
    searchHint->setObjectName("serverOpsSearchHint");
    filterBar->addWidget(searchResultFilterEdit_, 1);
    filterBar->addWidget(copyPathBtn);
    filterBar->addWidget(searchHint);
    layout->addLayout(filterBar);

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

    connect(searchResultFilterEdit_, &QLineEdit::textChanged, this, &ServerOpsPane::filterFileSearchResults);
    connect(copyPathBtn, &QToolButton::clicked, this, [this] {
        if (!searchResultsList_ || !searchResultsList_->currentItem()) return;
        QApplication::clipboard()->setText(searchResultsList_->currentItem()->text());
        statusLabel_->setText(QStringLiteral("已复制文件路径"));
    });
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
            searchEntries_ = quesail::parseServerFileSearchOutput(res->stdoutText);
            filterFileSearchResults();
            statusLabel_->setText(quesail::trText(QString("找到 %1 个匹配文件")).arg(searchEntries_.size()));
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

void ServerOpsPane::filterFileSearchResults() {
    if (!searchResultsList_) return;
    searchResultsList_->clear();
    const QString filter = searchResultFilterEdit_ ? searchResultFilterEdit_->text().trimmed() : QString{};
    for (const auto &entry : searchEntries_) {
        if (!filter.isEmpty() && !entry.path.contains(filter, Qt::CaseInsensitive))
            continue;
        auto *item = new QListWidgetItem(entry.path);
        item->setToolTip(entry.directory);
        searchResultsList_->addItem(item);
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
            auto res = quesail::sharedSshSessionPool().execCommand(profile, cmd, token);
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
