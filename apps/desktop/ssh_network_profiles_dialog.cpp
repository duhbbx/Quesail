#include "ssh_network_profiles_dialog.hpp"
#include "background_job.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSignalBlocker>
#include <QSplitter>
#include <QThreadPool>
#include <QUuid>
#include <QVBoxLayout>

using namespace quesail;
using namespace quesail::ui;

namespace {

void updateThemedBadge(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    QString bg = c.bgSubtle;
    QString fg = c.textSecondary;
    QString border = c.border;
    if (kind == QLatin1String("danger") || kind == QLatin1String("prod")) {
        bg = c.badgeProdBg;
        fg = c.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("warning") || kind == QLatin1String("test")) {
        bg = c.badgeTestBg;
        fg = c.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("success") || kind == QLatin1String("dev")) {
        bg = c.badgeDevBg;
        fg = c.badgeDevFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = c.badgeStagingBg;
        fg = c.badgeStagingFg;
        border = fg;
    }
    badge->setText(text);
    badge->setProperty("badgeKind", kind);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:2px 9px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

QString scopeDisplayLabel(SshProfileScope scope) {
    return scope == SshProfileScope::WorkspaceProject
               ? quesail::trText(QStringLiteral("当前工作区项目"))
               : quesail::trText(QStringLiteral("全局共享"));
}

QString formatProfileListLabel(const SshNetworkProfile &profile) {
    const QString title = profile.name.trimmed().isEmpty()
                              ? quesail::trText(QStringLiteral("未命名 SSH 网络配置"))
                              : profile.name.trimmed();
    const QString endpoint = profile.sshHost.trimmed().isEmpty()
                                 ? quesail::trText(QStringLiteral("未填写主机"))
                                 : quesail::trText(QStringLiteral("%1@%2:%3"))
                                       .arg(profile.sshUser.trimmed().isEmpty()
                                                ? QStringLiteral("root")
                                                : profile.sshUser.trimmed(),
                                            profile.sshHost.trimmed())
                                       .arg(profile.sshPort);
    return quesail::trText(QStringLiteral("%1\n%2 · %3"))
        .arg(title, endpoint, scopeDisplayLabel(profile.scope));
}

QString diagnosisBadgeKind(SshTunnelFailureKind kind) {
    switch (kind) {
    case SshTunnelFailureKind::None:
        return QStringLiteral("info");
    case SshTunnelFailureKind::TcpForwardingDisabled:
    case SshTunnelFailureKind::TunnelModeConflict:
    case SshTunnelFailureKind::HostKeyMismatchOrUntrusted:
    case SshTunnelFailureKind::AuthenticationFailed:
        return QStringLiteral("danger");
    case SshTunnelFailureKind::ProxyCommandMissingOrFailed:
    case SshTunnelFailureKind::LocalPortAlreadyInUse:
    case SshTunnelFailureKind::AlgorithmNegotiationFailed:
    case SshTunnelFailureKind::TimeoutOrUnreachable:
        return QStringLiteral("warning");
    }
    return QStringLiteral("info");
}

} // namespace

SshNetworkProfilesDialog::SshNetworkProfilesDialog(const QString &storeFilePath, QWidget *parent)
    : QDialog(parent), storeFilePath_(storeFilePath) {
    setObjectName(QStringLiteral("sshNetworkProfilesDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("企业 SSH 网络配置与隧道诊断")));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(980, 760);
    setMinimumSize(820, 620);
    applyTheme(this);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    // Top header bar
    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(10);
    auto *headerTitle = new QLabel(quesail::trText(QStringLiteral("SSH 跳板网络配置与共享隧道中心")), this);
    headerTitle->setObjectName(QStringLiteral("sshNetProfilesHeaderTitle"));
    headerTitle->setTextFormat(Qt::PlainText);
    securityBadge_ = makeBadgeLabel(
        quesail::trText(QStringLiteral("零密文落盘 · 仅保存非敏感网络参数")),
        QStringLiteral("success"),
        this);
    securityBadge_->setObjectName(QStringLiteral("sshNetSecurityBadge"));
    statusBadge_ = makeBadgeLabel(
        quesail::trText(QStringLiteral("就绪")),
        QStringLiteral("info"),
        this);
    statusBadge_->setObjectName(QStringLiteral("sshNetStatusBadge"));
    headerRow->addWidget(headerTitle);
    headerRow->addWidget(securityBadge_);
    headerRow->addStretch();
    headerRow->addWidget(statusBadge_);
    root->addLayout(headerRow);

    // Middle splitter: Left profile list + Right editor form
    auto *mainSplit = new QSplitter(Qt::Horizontal, this);

    listCard_ = new QFrame(mainSplit);
    listCard_->setObjectName(QStringLiteral("sshNetListCard"));
    auto *listLayout = new QVBoxLayout(listCard_);
    listLayout->setContentsMargins(12, 10, 12, 12);
    listLayout->setSpacing(8);

    auto *listTitle = new QLabel(quesail::trText(QStringLiteral("已保存的网络配置")), listCard_);
    listTitle->setTextFormat(Qt::PlainText);
    listLayout->addWidget(listTitle);

    profileList_ = new QListWidget(listCard_);
    profileList_->setObjectName(QStringLiteral("sshNetworkProfilesList"));
    profileList_->setAlternatingRowColors(true);
    profileList_->setSpacing(3);
    listLayout->addWidget(profileList_, 1);

    auto *listActions = new QHBoxLayout;
    compactToolbarRow(listActions, 0, 0, 0);
    addButton_ = new Button(quesail::trText(QStringLiteral("新建")), QStringLiteral("sshNetAddBtn"), QuickActionIcon::Add, listCard_);
    duplicateButton_ = new Button(quesail::trText(QStringLiteral("复制")), QStringLiteral("sshNetDupBtn"), QuickActionIcon::Copy, listCard_);
    deleteButton_ = new Button(quesail::trText(QStringLiteral("删除")), QStringLiteral("sshNetDelBtn"), QuickActionIcon::Remove, listCard_);
    listActions->addWidget(addButton_);
    listActions->addWidget(duplicateButton_);
    listActions->addWidget(deleteButton_);
    listActions->addStretch();
    listLayout->addLayout(listActions);

    editorCard_ = new QFrame(mainSplit);
    editorCard_->setObjectName(QStringLiteral("sshNetEditorCard"));
    auto *editorLayout = new QVBoxLayout(editorCard_);
    editorLayout->setContentsMargins(14, 12, 14, 12);
    editorLayout->setSpacing(10);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(7);

    nameEdit_ = new TextInput(editorCard_);
    nameEdit_->setObjectName(QStringLiteral("sshNetNameEdit"));
    nameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如：生产跳板机 · 华东 VPC")));
    form->addRow(quesail::trText(QStringLiteral("配置名称")), nameEdit_);

    scopeSelect_ = new Select(editorCard_);
    scopeSelect_->setObjectName(QStringLiteral("sshNetScopeSelect"));
    scopeSelect_->addItem(quesail::trText(QStringLiteral("全局共享")), static_cast<int>(SshProfileScope::Global));
    scopeSelect_->addItem(quesail::trText(QStringLiteral("当前工作区项目")), static_cast<int>(SshProfileScope::WorkspaceProject));
    form->addRow(quesail::trText(QStringLiteral("作用域")), scopeSelect_);

    auto *hostPortRow = new QHBoxLayout;
    hostPortRow->setContentsMargins(0, 0, 0, 0);
    hostPortRow->setSpacing(8);
    sshHostEdit_ = new TextInput(editorCard_);
    sshHostEdit_->setObjectName(QStringLiteral("sshNetHostEdit"));
    sshHostEdit_->setPlaceholderText(QStringLiteral("bastion.example.internal"));
    sshPortSpin_ = new NumberInput(editorCard_);
    sshPortSpin_->setObjectName(QStringLiteral("sshNetPortSpin"));
    sshPortSpin_->setRange(1, 65535);
    sshPortSpin_->setValue(22);
    hostPortRow->addWidget(sshHostEdit_, 1);
    hostPortRow->addWidget(new QLabel(quesail::trText(QStringLiteral("端口")), editorCard_));
    hostPortRow->addWidget(sshPortSpin_);
    form->addRow(quesail::trText(QStringLiteral("SSH 主机与端口")), hostPortRow);

    sshUserEdit_ = new TextInput(editorCard_);
    sshUserEdit_->setObjectName(QStringLiteral("sshNetUserEdit"));
    sshUserEdit_->setPlaceholderText(QStringLiteral("ops_tunnel"));
    form->addRow(quesail::trText(QStringLiteral("SSH 用户名")), sshUserEdit_);

    authModeSelect_ = new Select(editorCard_);
    authModeSelect_->setObjectName(QStringLiteral("sshNetAuthModeSelect"));
    authModeSelect_->addItem(quesail::trText(QStringLiteral("公钥认证")), static_cast<int>(SshAuthentication::PublicKey));
    authModeSelect_->addItem(QStringLiteral("SSH Agent"), static_cast<int>(SshAuthentication::Agent));
    authModeSelect_->addItem(quesail::trText(QStringLiteral("密码认证（运行时输入）")), static_cast<int>(SshAuthentication::Password));
    authModeSelect_->addItem(quesail::trText(QStringLiteral("密码与公钥")), static_cast<int>(SshAuthentication::PasswordAndKey));
    form->addRow(quesail::trText(QStringLiteral("认证方式")), authModeSelect_);

    auto *keyRow = new QHBoxLayout;
    keyRow->setContentsMargins(0, 0, 0, 0);
    keyRow->setSpacing(8);
    privateKeyEdit_ = new TextInput(editorCard_);
    privateKeyEdit_->setObjectName(QStringLiteral("sshNetKeyPathEdit"));
    privateKeyEdit_->setPlaceholderText(quesail::trText(QStringLiteral("仅保存私钥文件路径（如 ~/.ssh/id_ed25519），不保存私钥口令")));
    browseKeyButton_ = new Button(quesail::trText(QStringLiteral("浏览")), QStringLiteral("sshNetBrowseKeyBtn"), QuickActionIcon::Folder, editorCard_);
    keyRow->addWidget(privateKeyEdit_, 1);
    keyRow->addWidget(browseKeyButton_);
    form->addRow(quesail::trText(QStringLiteral("私钥路径")), keyRow);

    jumpHostsEdit_ = new TextInput(editorCard_);
    jumpHostsEdit_->setObjectName(QStringLiteral("sshNetJumpHostsEdit"));
    jumpHostsEdit_->setPlaceholderText(QStringLiteral("user@hop1:22,hop2"));
    form->addRow(quesail::trText(QStringLiteral("多跳跳板机")), jumpHostsEdit_);

    proxyCommandEdit_ = new TextInput(editorCard_);
    proxyCommandEdit_->setObjectName(QStringLiteral("sshNetProxyCommandEdit"));
    proxyCommandEdit_->setPlaceholderText(QStringLiteral("nc -X connect -x proxy:8080 %h %p / cloudflared access ssh --hostname %h"));
    form->addRow(QStringLiteral("ProxyCommand"), proxyCommandEdit_);

    auto *tuningRow = new QHBoxLayout;
    tuningRow->setContentsMargins(0, 0, 0, 0);
    tuningRow->setSpacing(10);
    fixedLocalPortSpin_ = new NumberInput(editorCard_);
    fixedLocalPortSpin_->setObjectName(QStringLiteral("sshNetFixedLocalPortSpin"));
    fixedLocalPortSpin_->setRange(0, 65535);
    fixedLocalPortSpin_->setSpecialValueText(quesail::trText(QStringLiteral("0（自动）")));
    keepAliveSpin_ = new NumberInput(editorCard_);
    keepAliveSpin_->setObjectName(QStringLiteral("sshNetKeepAliveSpin"));
    keepAliveSpin_->setRange(0, 3600);
    keepAliveSpin_->setValue(15);
    connectTimeoutSpin_ = new NumberInput(editorCard_);
    connectTimeoutSpin_->setObjectName(QStringLiteral("sshNetConnectTimeoutSpin"));
    connectTimeoutSpin_->setRange(1, 300);
    connectTimeoutSpin_->setValue(15);
    tuningRow->addWidget(new QLabel(quesail::trText(QStringLiteral("固定本地端口（0=自动）")), editorCard_));
    tuningRow->addWidget(fixedLocalPortSpin_);
    tuningRow->addWidget(new QLabel(quesail::trText(QStringLiteral("保活间隔(秒)")), editorCard_));
    tuningRow->addWidget(keepAliveSpin_);
    tuningRow->addWidget(new QLabel(quesail::trText(QStringLiteral("超时(秒)")), editorCard_));
    tuningRow->addWidget(connectTimeoutSpin_);
    form->addRow(quesail::trText(QStringLiteral("端口与保活")), tuningRow);

    auto *flagsRow = new QHBoxLayout;
    flagsRow->setContentsMargins(0, 0, 0, 0);
    flagsRow->setSpacing(16);
    compressionCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用 SSH 传输压缩")), editorCard_);
    compressionCheck_->setObjectName(QStringLiteral("sshNetCompressionCheck"));
    bypassHostKeyCheck_ = new CheckBox(quesail::trText(QStringLiteral("跳过主机密钥校验")), editorCard_);
    bypassHostKeyCheck_->setObjectName(QStringLiteral("sshNetBypassHostKeyCheck"));
    flagsRow->addWidget(compressionCheck_);
    flagsRow->addWidget(bypassHostKeyCheck_);
    flagsRow->addStretch();
    form->addRow(quesail::trText(QStringLiteral("安全与传输")), flagsRow);

    editorLayout->addLayout(form);

    hostKeyWarningLabel_ = new QLabel(
        quesail::trText(QStringLiteral("高风险安全提示：已开启“跳过主机密钥校验”，连接时将不再验证服务端公钥指纹，存在中间人攻击风险，仅建议在受控隔离内网临时使用。")),
        editorCard_);
    hostKeyWarningLabel_->setObjectName(QStringLiteral("sshNetHostKeyWarningLabel"));
    hostKeyWarningLabel_->setWordWrap(true);
    hostKeyWarningLabel_->setTextFormat(Qt::PlainText);
    hostKeyWarningLabel_->setVisible(false);
    editorLayout->addWidget(hostKeyWarningLabel_);

    auto *saveRow = new QHBoxLayout;
    saveRow->addStretch();
    saveButton_ = new PushButton(quesail::trText(QStringLiteral("保存配置")), editorCard_);
    saveButton_->setObjectName(QStringLiteral("sshNetSaveBtn"));
    saveButton_->setProperty("primary", true);
    saveRow->addWidget(saveButton_);
    editorLayout->addLayout(saveRow);

    mainSplit->addWidget(listCard_);
    mainSplit->addWidget(editorCard_);
    mainSplit->setStretchFactor(0, 2);
    mainSplit->setStretchFactor(1, 5);
    root->addWidget(mainSplit, 3);

    // Lower diagnostic card
    diagCard_ = new QFrame(this);
    diagCard_->setObjectName(QStringLiteral("sshNetDiagnosticCard"));
    auto *diagLayout = new QVBoxLayout(diagCard_);
    diagLayout->setContentsMargins(14, 10, 14, 12);
    diagLayout->setSpacing(8);

    auto *diagHeaderRow = new QHBoxLayout;
    diagHeaderRow->setSpacing(10);
    auto *diagTitle = new QLabel(quesail::trText(QStringLiteral("SSH 隧道故障诊断与共享隧道池状态")), diagCard_);
    diagTitle->setTextFormat(Qt::PlainText);
    diagBadgeKind_ = QStringLiteral("info");
    diagResultBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("待诊断")), diagBadgeKind_, diagCard_);
    diagResultBadge_->setObjectName(QStringLiteral("sshNetDiagBadge"));
    poolStatsLabel_ = new QLabel(diagCard_);
    poolStatsLabel_->setObjectName(QStringLiteral("sshNetPoolStatsLabel"));
    poolStatsLabel_->setTextFormat(Qt::PlainText);
    diagHeaderRow->addWidget(diagTitle);
    diagHeaderRow->addWidget(diagResultBadge_);
    diagHeaderRow->addStretch();
    diagHeaderRow->addWidget(poolStatsLabel_);
    diagLayout->addLayout(diagHeaderRow);

    auto *diagInputRow = new QHBoxLayout;
    diagInputRow->setSpacing(10);
    diagInputEdit_ = new QPlainTextEdit(diagCard_);
    diagInputEdit_->setObjectName(QStringLiteral("sshNetDiagInputEdit"));
    diagInputEdit_->setPlaceholderText(quesail::trText(
        QStringLiteral("粘贴原始 SSH/隧道报错信息（例如：open failed: administratively prohibited 或 ProxyCommand failed）")));
    diagInputEdit_->setMaximumHeight(68);

    auto *diagActionCol = new QVBoxLayout;
    diagActionCol->setSpacing(6);
    shellSucceededCheck_ = new CheckBox(quesail::trText(QStringLiteral("shell 能登录但隧道不通")), diagCard_);
    shellSucceededCheck_->setObjectName(QStringLiteral("sshNetShellSucceededCheck"));
    diagnoseButton_ = new Button(quesail::trText(QStringLiteral("诊断 SSH 故障")), QStringLiteral("sshNetDiagnoseBtn"), QuickActionIcon::Run, diagCard_);
    diagActionCol->addWidget(shellSucceededCheck_);
    diagActionCol->addWidget(diagnoseButton_);
    diagActionCol->addStretch();

    diagInputRow->addWidget(diagInputEdit_, 1);
    diagInputRow->addLayout(diagActionCol);
    diagLayout->addLayout(diagInputRow);

    auto *diagOutSplit = new QHBoxLayout;
    diagOutSplit->setSpacing(10);

    diagOutputEdit_ = new QPlainTextEdit(diagCard_);
    diagOutputEdit_->setObjectName(QStringLiteral("sshNetDiagOutputEdit"));
    diagOutputEdit_->setReadOnly(true);
    diagOutputEdit_->setMaximumHeight(110);
    diagOutputEdit_->setPlaceholderText(quesail::trText(QStringLiteral("根因分析与排查步骤将显示在此处")));

    auto *cmdCol = new QVBoxLayout;
    cmdCol->setSpacing(6);
    diagCommandEdit_ = new QPlainTextEdit(diagCard_);
    diagCommandEdit_->setObjectName(QStringLiteral("sshNetDiagCommandEdit"));
    diagCommandEdit_->setReadOnly(true);
    diagCommandEdit_->setMaximumHeight(74);
    diagCommandEdit_->setPlaceholderText(quesail::trText(QStringLiteral("服务端检查/修复命令（如 sshd_config AllowTcpForwarding）")));
    copyRepairCmdButton_ = new Button(quesail::trText(QStringLiteral("复制排查命令")), QStringLiteral("sshNetCopyCmdBtn"), QuickActionIcon::Copy, diagCard_);
    cmdCol->addWidget(diagCommandEdit_);
    cmdCol->addWidget(copyRepairCmdButton_, 0, Qt::AlignRight);

    diagOutSplit->addWidget(diagOutputEdit_, 3);
    diagOutSplit->addLayout(cmdCol, 2);
    diagLayout->addLayout(diagOutSplit);

    root->addWidget(diagCard_, 2);

    // Footer close button
    auto *footerRow = new QHBoxLayout;
    footerRow->addStretch();
    closeButton_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    closeButton_->setObjectName(QStringLiteral("sshNetCloseBtn"));
    footerRow->addWidget(closeButton_);
    root->addLayout(footerRow);

    // Signal wiring
    connect(profileList_, &QListWidget::currentRowChanged, this, [this](int row) {
        currentIndex_ = row;
        loadSelectedProfileIntoForm();
    });
    connect(addButton_, &QToolButton::clicked, this, &SshNetworkProfilesDialog::addProfile);
    connect(duplicateButton_, &QToolButton::clicked, this, &SshNetworkProfilesDialog::duplicateSelectedProfile);
    connect(deleteButton_, &QToolButton::clicked, this, &SshNetworkProfilesDialog::deleteSelectedProfile);
    connect(browseKeyButton_, &QToolButton::clicked, this, &SshNetworkProfilesDialog::browsePrivateKey);
    connect(saveButton_, &QPushButton::clicked, this, &SshNetworkProfilesDialog::saveToDiskAsync);
    connect(diagnoseButton_, &QToolButton::clicked, this, &SshNetworkProfilesDialog::runDiagnostics);
    connect(copyRepairCmdButton_, &QToolButton::clicked, this, &SshNetworkProfilesDialog::copyServerCheckCommand);
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::accept);

    auto hookTextEdit = [this](QLineEdit *edit) {
        connect(edit, &QLineEdit::textChanged, this, [this](const QString &) {
            commitFormToSelectedProfile();
        });
    };
    hookTextEdit(nameEdit_);
    hookTextEdit(sshHostEdit_);
    hookTextEdit(sshUserEdit_);
    hookTextEdit(privateKeyEdit_);
    hookTextEdit(jumpHostsEdit_);
    hookTextEdit(proxyCommandEdit_);

    connect(scopeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        commitFormToSelectedProfile();
    });
    connect(authModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        commitFormToSelectedProfile();
    });
    connect(sshPortSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
        commitFormToSelectedProfile();
    });
    connect(fixedLocalPortSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
        commitFormToSelectedProfile();
    });
    connect(keepAliveSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
        commitFormToSelectedProfile();
    });
    connect(connectTimeoutSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
        commitFormToSelectedProfile();
    });
    connect(compressionCheck_, &QCheckBox::toggled, this, [this](bool) {
        commitFormToSelectedProfile();
    });
    connect(bypassHostKeyCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        hostKeyWarningLabel_->setVisible(checked);
        commitFormToSelectedProfile();
    });

    refreshThemeStyles();
    refreshPoolStatsLabel();
    setFormEnabled(false);
    loadFromDiskAsync();
}

void SshNetworkProfilesDialog::setSharedTunnelPool(SshSharedTunnelPool *pool) {
    tunnelPool_ = pool;
    refreshPoolStatsLabel();
}

void SshNetworkProfilesDialog::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange))
        refreshThemeStyles();
}

void SshNetworkProfilesDialog::refreshThemeStyles() {
    styleCardPanel(listCard_, currentThemeMode());
    styleCardPanel(editorCard_, currentThemeMode());
    styleCardPanel(diagCard_, currentThemeMode());

    const auto &c = quesail::activeThemeSpec().colors;
    if (hostKeyWarningLabel_) {
        hostKeyWarningLabel_->setStyleSheet(
            QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %2; "
                           "border-radius:6px; padding:6px 10px; font-size:12px; }")
                .arg(c.badgeProdBg, c.badgeProdFg));
    }
    if (poolStatsLabel_) {
        poolStatsLabel_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; background:transparent; border:0; font-size:12px; }")
                .arg(c.textSecondary));
    }
    updateThemedBadge(securityBadge_, securityBadge_->text(), QStringLiteral("success"));
    updateThemedBadge(statusBadge_, statusBadge_->text(),
                      statusBadge_->property("badgeKind").toString());
    updateThemedBadge(diagResultBadge_, diagResultBadge_->text(), diagBadgeKind_);
}

void SshNetworkProfilesDialog::loadFromDiskAsync() {
    if (storeFilePath_.trimmed().isEmpty()) {
        updateThemedBadge(statusBadge_, quesail::trText(QStringLiteral("未绑定存储路径")), QStringLiteral("warning"));
        return;
    }
    busyIo_ = true;
    saveButton_->setEnabled(false);
    updateThemedBadge(statusBadge_, quesail::trText(QStringLiteral("正在加载配置")), QStringLiteral("info"));

    const QString path = storeFilePath_;
    QPointer<SshNetworkProfilesDialog> self(this);
    startGuardedRunnable(QThreadPool::globalInstance(), "ssh-net-profiles-load", [self, path]() {
        QVector<SshNetworkProfile> loaded;
        QString err;
        const bool ok = loadSshNetworkProfiles(path, loaded, &err);
        postToGui(self, [self, ok, loaded = std::move(loaded), err]() {
            if (!self)
                return;
            self->applyLoadedProfiles(loaded, ok ? QString{} : err);
        });
    });
}

void SshNetworkProfilesDialog::applyLoadedProfiles(const QVector<SshNetworkProfile> &loaded, const QString &error) {
    busyIo_ = false;
    saveButton_->setEnabled(true);
    profiles_ = loaded;
    if (!error.isEmpty()) {
        updateThemedBadge(statusBadge_,
                          quesail::trText(QStringLiteral("加载失败：%1")).arg(error),
                          QStringLiteral("danger"));
    } else {
        updateThemedBadge(statusBadge_,
                          quesail::trText(QStringLiteral("已加载 %1 项")).arg(profiles_.size()),
                          QStringLiteral("success"));
    }
    refreshProfileList();
}

void SshNetworkProfilesDialog::saveToDiskAsync() {
    if (busyIo_)
        return;
    commitFormToSelectedProfile();
    if (storeFilePath_.trimmed().isEmpty()) {
        updateThemedBadge(statusBadge_, quesail::trText(QStringLiteral("未指定配置文件路径")), QStringLiteral("danger"));
        return;
    }

    busyIo_ = true;
    saveButton_->setEnabled(false);
    updateThemedBadge(statusBadge_, quesail::trText(QStringLiteral("正在安全写入")), QStringLiteral("info"));

    const QString path = storeFilePath_;
    const QVector<SshNetworkProfile> snapshot = profiles_;
    QPointer<SshNetworkProfilesDialog> self(this);
    startGuardedRunnable(QThreadPool::globalInstance(), "ssh-net-profiles-save", [self, path, snapshot]() {
        QString err;
        const bool ok = saveSshNetworkProfiles(path, snapshot, &err);
        postToGui(self, [self, ok, err]() {
            if (!self)
                return;
            self->onSaveCompleted(ok, err);
        });
    });
}

void SshNetworkProfilesDialog::onSaveCompleted(bool ok, const QString &error) {
    busyIo_ = false;
    saveButton_->setEnabled(true);
    if (ok) {
        updateThemedBadge(statusBadge_,
                          quesail::trText(QStringLiteral("已保存 %1 项（无密文）")).arg(profiles_.size()),
                          QStringLiteral("success"));
    } else {
        updateThemedBadge(statusBadge_,
                          quesail::trText(QStringLiteral("保存失败：%1")).arg(error),
                          QStringLiteral("danger"));
    }
}

void SshNetworkProfilesDialog::refreshProfileList(const QString &selectId) {
    const QSignalBlocker blocker(profileList_);
    profileList_->clear();

    int targetRow = profiles_.isEmpty() ? -1 : 0;
    for (int i = 0; i < profiles_.size(); ++i) {
        const SshNetworkProfile &p = profiles_.at(i);
        auto *item = new QListWidgetItem(formatProfileListLabel(p), profileList_);
        item->setData(Qt::UserRole, p.id);
        item->setToolTip(p.sshHost);
        if (!selectId.isEmpty() && p.id == selectId)
            targetRow = i;
    }

    currentIndex_ = targetRow;
    if (targetRow >= 0 && targetRow < profileList_->count())
        profileList_->setCurrentRow(targetRow);
    loadSelectedProfileIntoForm();
}

void SshNetworkProfilesDialog::setFormEnabled(bool enabled) {
    nameEdit_->setEnabled(enabled);
    scopeSelect_->setEnabled(enabled);
    sshHostEdit_->setEnabled(enabled);
    sshPortSpin_->setEnabled(enabled);
    sshUserEdit_->setEnabled(enabled);
    authModeSelect_->setEnabled(enabled);
    privateKeyEdit_->setEnabled(enabled);
    browseKeyButton_->setEnabled(enabled);
    jumpHostsEdit_->setEnabled(enabled);
    proxyCommandEdit_->setEnabled(enabled);
    fixedLocalPortSpin_->setEnabled(enabled);
    compressionCheck_->setEnabled(enabled);
    keepAliveSpin_->setEnabled(enabled);
    connectTimeoutSpin_->setEnabled(enabled);
    bypassHostKeyCheck_->setEnabled(enabled);
    duplicateButton_->setEnabled(enabled);
    deleteButton_->setEnabled(enabled);
}

void SshNetworkProfilesDialog::loadSelectedProfileIntoForm() {
    updatingForm_ = true;
    const bool valid = currentIndex_ >= 0 && currentIndex_ < profiles_.size();
    setFormEnabled(valid);

    const QSignalBlocker b1(nameEdit_);
    const QSignalBlocker b2(scopeSelect_);
    const QSignalBlocker b3(sshHostEdit_);
    const QSignalBlocker b4(sshPortSpin_);
    const QSignalBlocker b5(sshUserEdit_);
    const QSignalBlocker b6(authModeSelect_);
    const QSignalBlocker b7(privateKeyEdit_);
    const QSignalBlocker b8(jumpHostsEdit_);
    const QSignalBlocker b9(proxyCommandEdit_);
    const QSignalBlocker b10(fixedLocalPortSpin_);
    const QSignalBlocker b11(compressionCheck_);
    const QSignalBlocker b12(keepAliveSpin_);
    const QSignalBlocker b13(connectTimeoutSpin_);
    const QSignalBlocker b14(bypassHostKeyCheck_);

    if (!valid) {
        nameEdit_->clear();
        sshHostEdit_->clear();
        sshPortSpin_->setValue(22);
        sshUserEdit_->clear();
        privateKeyEdit_->clear();
        jumpHostsEdit_->clear();
        proxyCommandEdit_->clear();
        fixedLocalPortSpin_->setValue(0);
        compressionCheck_->setChecked(false);
        keepAliveSpin_->setValue(15);
        connectTimeoutSpin_->setValue(15);
        bypassHostKeyCheck_->setChecked(false);
        hostKeyWarningLabel_->setVisible(false);
        updatingForm_ = false;
        return;
    }

    const SshNetworkProfile &p = profiles_.at(currentIndex_);
    nameEdit_->setText(p.name);
    const int scopeIdx = scopeSelect_->findData(static_cast<int>(p.scope));
    scopeSelect_->setCurrentIndex(scopeIdx >= 0 ? scopeIdx : 0);
    sshHostEdit_->setText(p.sshHost);
    sshPortSpin_->setValue(qBound(1, p.sshPort, 65535));
    sshUserEdit_->setText(p.sshUser);
    const int authIdx = authModeSelect_->findData(static_cast<int>(p.authMode));
    authModeSelect_->setCurrentIndex(authIdx >= 0 ? authIdx : 0);
    privateKeyEdit_->setText(p.privateKeyPath);
    jumpHostsEdit_->setText(p.jumpHosts);
    proxyCommandEdit_->setText(p.proxyCommand);
    fixedLocalPortSpin_->setValue(static_cast<int>(p.fixedLocalPort));
    compressionCheck_->setChecked(p.useCompression);
    keepAliveSpin_->setValue(qBound(0, p.keepAliveIntervalSec, 3600));
    connectTimeoutSpin_->setValue(qBound(1, p.connectTimeoutSec, 300));
    bypassHostKeyCheck_->setChecked(p.bypassHostKeyVerification);
    hostKeyWarningLabel_->setVisible(p.bypassHostKeyVerification);
    updatingForm_ = false;
}

void SshNetworkProfilesDialog::commitFormToSelectedProfile() {
    if (updatingForm_ || currentIndex_ < 0 || currentIndex_ >= profiles_.size())
        return;

    SshNetworkProfile &p = profiles_[currentIndex_];
    p.name = nameEdit_->text().trimmed();
    p.scope = static_cast<SshProfileScope>(scopeSelect_->currentData().toInt());
    p.sshHost = sshHostEdit_->text().trimmed();
    p.sshPort = sshPortSpin_->value();
    p.sshUser = sshUserEdit_->text().trimmed();
    p.authMode = static_cast<SshAuthentication>(authModeSelect_->currentData().toInt());
    p.privateKeyPath = privateKeyEdit_->text().trimmed();
    p.jumpHosts = jumpHostsEdit_->text().trimmed();
    p.proxyCommand = proxyCommandEdit_->text().trimmed();
    p.fixedLocalPort = static_cast<quint16>(fixedLocalPortSpin_->value());
    p.useCompression = compressionCheck_->isChecked();
    p.keepAliveIntervalSec = keepAliveSpin_->value();
    p.connectTimeoutSec = connectTimeoutSpin_->value();
    p.bypassHostKeyVerification = bypassHostKeyCheck_->isChecked();
    p.updatedAtUtcIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    if (auto *item = profileList_->item(currentIndex_))
        item->setText(formatProfileListLabel(p));
}

void SshNetworkProfilesDialog::addProfile() {
    SshNetworkProfile created;
    created.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    created.name = quesail::trText(QStringLiteral("SSH 网络配置 %1")).arg(profiles_.size() + 1);
    created.sshPort = 22;
    created.authMode = SshAuthentication::PublicKey;
    created.keepAliveIntervalSec = 15;
    created.connectTimeoutSec = 15;
    created.scope = SshProfileScope::Global;
    created.updatedAtUtcIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    profiles_.push_back(created);
    refreshProfileList(created.id);
    nameEdit_->setFocus();
}

void SshNetworkProfilesDialog::duplicateSelectedProfile() {
    if (currentIndex_ < 0 || currentIndex_ >= profiles_.size())
        return;
    commitFormToSelectedProfile();
    SshNetworkProfile copy = profiles_.at(currentIndex_);
    copy.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString baseName = copy.name.isEmpty()
                                 ? quesail::trText(QStringLiteral("SSH 网络配置"))
                                 : copy.name;
    copy.name = quesail::trText(QStringLiteral("%1（副本）")).arg(baseName);
    copy.updatedAtUtcIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    profiles_.push_back(copy);
    refreshProfileList(copy.id);
}

void SshNetworkProfilesDialog::deleteSelectedProfile() {
    if (currentIndex_ < 0 || currentIndex_ >= profiles_.size())
        return;
    profiles_.removeAt(currentIndex_);
    const QString nextId = (currentIndex_ < profiles_.size())
                               ? profiles_.at(currentIndex_).id
                               : (!profiles_.isEmpty() ? profiles_.last().id : QString{});
    refreshProfileList(nextId);
}

void SshNetworkProfilesDialog::browsePrivateKey() {
    const QString path = chooseOpenFile(
        this,
        quesail::trText(QStringLiteral("选择 SSH 私钥文件")),
        QDir::home().filePath(QStringLiteral(".ssh")),
        {},
        true);
    if (!path.isEmpty())
        privateKeyEdit_->setText(path);
}

void SshNetworkProfilesDialog::runDiagnostics() {
    const int port = fixedLocalPortSpin_->isEnabled() ? fixedLocalPortSpin_->value() : 0;
    const SshTunnelFailureDiagnosis diag = diagnoseSshTunnelFailure(
        diagInputEdit_->toPlainText(),
        shellSucceededCheck_->isChecked(),
        port);

    diagBadgeKind_ = diagnosisBadgeKind(diag.kind);
    if (diag.kind == SshTunnelFailureKind::None) {
        updateThemedBadge(diagResultBadge_, quesail::trText(QStringLiteral("请输入报错或勾选状态")), diagBadgeKind_);
        diagOutputEdit_->clear();
        diagCommandEdit_->clear();
        return;
    }

    updateThemedBadge(diagResultBadge_, diag.title, diagBadgeKind_);
    QStringList lines;
    lines << quesail::trText(QStringLiteral("诊断结论：%1")).arg(diag.title);
    lines << quesail::trText(QStringLiteral("根因分析：%1")).arg(diag.rootCause);
    if (!diag.actionSteps.isEmpty()) {
        lines << quesail::trText(QStringLiteral("建议排查步骤："));
        for (int i = 0; i < diag.actionSteps.size(); ++i) {
            lines << quesail::trText(QStringLiteral("%1. %2")).arg(i + 1).arg(diag.actionSteps.at(i));
        }
    }
    diagOutputEdit_->setPlainText(lines.join(QLatin1Char('\n')));
    diagCommandEdit_->setPlainText(diag.serverCheckCommand);
    refreshPoolStatsLabel();
}

void SshNetworkProfilesDialog::copyServerCheckCommand() {
    const QString cmd = diagCommandEdit_->toPlainText().trimmed();
    if (cmd.isEmpty())
        return;
    if (QClipboard *clipboard = QApplication::clipboard())
        clipboard->setText(cmd);
    updateThemedBadge(statusBadge_, quesail::trText(QStringLiteral("已复制排查命令")), QStringLiteral("info"));
}

void SshNetworkProfilesDialog::refreshPoolStatsLabel() {
    if (!poolStatsLabel_)
        return;
    const int active = tunnelPool_ ? tunnelPool_->activeTunnelCount() : 0;
    const quint64 total = tunnelPool_ ? tunnelPool_->totalAcquireCount() : 0;
    const quint64 hits = tunnelPool_ ? tunnelPool_->reusedHitCount() : 0;
    poolStatsLabel_->setText(
        quesail::trText(QStringLiteral("共享隧道池：活跃 %1 · 累计获取 %2 · 复用命中 %3"))
            .arg(active)
            .arg(total)
            .arg(hits));
}
