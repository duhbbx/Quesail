#include "connection_controller.hpp"
#include "connection_dialog_scope.hpp"
#include "metadata_controller.hpp"
#include "scope_catalog_service.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include "quesail/i18n.hpp"
#include "connection_dialog.hpp"
#include "new_local_database_dialog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/credentials.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/ssh_session.hpp"
#include "quick_action_icons.hpp"
#include <QFile>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include "project_scope_controller.hpp"
#include "message_dialog.hpp"
#include <QScopeGuard>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <utility>

namespace {
bool unencryptedOpenSshKey(const QString &path) {
    QFile key(quesail::expandLocalPath(path));
    if (!QFileInfo(key).isFile() || !key.open(QIODevice::ReadOnly) ||
        key.readLine(64).trimmed() != "-----BEGIN OPENSSH PRIVATE KEY-----")
        return false;
    // The OpenSSH header is followed by a length-prefixed cipher name.
    auto encoded = key.readLine(96).trimmed();
    auto header = QByteArray::fromBase64(encoded.left(32));
    const bool unencrypted = header.startsWith(QByteArrayLiteral("openssh-key-v1\0\0\0\0\x04" "none"));
    encoded.fill('\0');
    header.fill('\0');
    return unencrypted;
}
}

ConnectionPasswordDialog::ConnectionPasswordDialog(const quesail::ConnectionProfile &profile,
                                                   bool allowRemember,
                                                   QWidget *parent)
    : ConnectionPasswordDialog(
          profile,
          PromptSpec{
              quesail::trText(QStringLiteral("连接密码")),
              quesail::databaseKindName(profile.driver),
              !profile.host.trimmed().isEmpty()
                  ? profile.host.trimmed()
                  : (!profile.http.url.trimmed().isEmpty() ? profile.http.url.trimmed() : QStringLiteral("-")),
              profile.port > 0 ? QString::number(profile.port) : QStringLiteral("-"),
              !profile.user.trimmed().isEmpty() ? profile.user.trimmed() : QStringLiteral("-"),
              quesail::trText(QStringLiteral("密码")),
              quesail::trText(QStringLiteral("请输入连接密码")),
              quesail::trText(QStringLiteral("记住密码")),
              profile.savePassword,
          },
          allowRemember,
          parent) {}

ConnectionPasswordDialog::ConnectionPasswordDialog(const quesail::ConnectionProfile &profile,
                                                   const PromptSpec &spec,
                                                   bool allowRemember,
                                                   QWidget *parent)
    : quesail::ui::Dialog(parent), allowRemember_(allowRemember) {
    setObjectName(QStringLiteral("connectionPasswordDialog"));
    setWindowTitle(spec.windowTitle.isEmpty() ? quesail::trText(QStringLiteral("连接密码")) : spec.windowTitle);
    setMinimumWidth(440);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(14);

    // Header: driver icon + connection name + driver/env subtitle
    auto *header = new QHBoxLayout;
    header->setSpacing(12);
    auto *iconLbl = new QLabel(this);
    iconLbl->setFixedSize(32, 32);
    iconLbl->setPixmap(quesail::ui::connectionListIcon(profile.driver).pixmap(32, 32));
    header->addWidget(iconLbl, 0, Qt::AlignTop);

    auto *titleCol = new QVBoxLayout;
    titleCol->setSpacing(3);
    auto *titleLbl = new QLabel(profile.name, this);
    titleLbl->setObjectName(QStringLiteral("connectionPasswordTitle"));
    titleLbl->setProperty("i18nSkip", true);
    titleLbl->setTextFormat(Qt::PlainText);
    titleLbl->setWordWrap(true);
    quesail::ui::applyRelativeFont(titleLbl, 3, true);
    titleCol->addWidget(titleLbl);

    auto *subRow = new QHBoxLayout;
    subRow->setSpacing(8);
    auto *driverLbl = new QLabel(spec.subtitle.isEmpty() ? quesail::databaseKindName(profile.driver) : spec.subtitle, this);
    driverLbl->setObjectName(QStringLiteral("muted"));
    driverLbl->setProperty("i18nSkip", true);
    subRow->addWidget(driverLbl);
    if (profile.environment != quesail::ConnectionEnvironment::Unspecified) {
        const QString envKind = profile.environment == quesail::ConnectionEnvironment::Production ? QStringLiteral("prod")
                              : profile.environment == quesail::ConnectionEnvironment::Staging    ? QStringLiteral("staging")
                              : profile.environment == quesail::ConnectionEnvironment::Testing    ? QStringLiteral("test")
                                                                                                  : QStringLiteral("dev");
        subRow->addWidget(quesail::ui::makeBadgeLabel(
            quesail::trText(quesail::connectionEnvironmentLabel(profile.environment)), envKind, this));
    }
    subRow->addStretch(1);
    titleCol->addLayout(subRow);
    header->addLayout(titleCol, 1);
    root->addLayout(header);

    // Connection metadata card (host / port / username)
    auto *infoCard = new QFrame(this);
    infoCard->setObjectName(QStringLiteral("connectionPasswordInfoCard"));
    quesail::ui::styleCardPanel(infoCard);
    auto *grid = new QGridLayout(infoCard);
    grid->setContentsMargins(14, 10, 14, 10);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(6);
    grid->setColumnStretch(0, 0);
    grid->setColumnStretch(1, 1);

    int infoRow = 0;
    auto makeRow = [&](const QString &labelText, const QString &valueText, const QString &objName) {
        auto *keyLbl = new QLabel(quesail::trText(labelText), infoCard);
        keyLbl->setObjectName(QStringLiteral("muted"));
        keyLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        auto *valLbl = new QLabel(valueText, infoCard);
        valLbl->setObjectName(objName);
        valLbl->setProperty("i18nSkip", true);
        valLbl->setTextFormat(Qt::PlainText);
        valLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        valLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        grid->addWidget(keyLbl, infoRow, 0, Qt::AlignLeft | Qt::AlignVCenter);
        grid->addWidget(valLbl, infoRow, 1, Qt::AlignLeft | Qt::AlignVCenter);
        ++infoRow;
    };
    const QString hostText = !spec.host.trimmed().isEmpty() ? spec.host.trimmed() : QStringLiteral("-");
    const QString portText = !spec.port.trimmed().isEmpty() ? spec.port.trimmed() : QStringLiteral("-");
    const QString userText = !spec.user.trimmed().isEmpty() ? spec.user.trimmed() : QStringLiteral("-");
    makeRow(QStringLiteral("主机"), hostText, QStringLiteral("connectionPasswordHost"));
    makeRow(QStringLiteral("端口"), portText, QStringLiteral("connectionPasswordPort"));
    makeRow(QStringLiteral("用户名"), userText, QStringLiteral("connectionPasswordUser"));
    root->addWidget(infoCard);

    // Password input
    auto *pwRow = new QHBoxLayout;
    pwRow->setSpacing(10);
    auto *pwLbl = new QLabel(spec.passwordLabel.isEmpty() ? quesail::trText(QStringLiteral("密码")) : spec.passwordLabel, this);
    pwLbl->setObjectName(QStringLiteral("connectionPasswordLabel"));
    pwLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    passwordInput_ = new quesail::ui::connectionForm::PasswordInput(this);
    passwordInput_->setObjectName(QStringLiteral("connectionPasswordInput"));
    passwordInput_->setPlaceholderText(spec.placeholder.isEmpty() ? quesail::trText(QStringLiteral("请输入连接密码")) : spec.placeholder);
    passwordInput_->setMinimumHeight(34);
    pwRow->addWidget(pwLbl, 0, Qt::AlignVCenter);
    pwRow->addWidget(passwordInput_, 1);
    root->addLayout(pwRow);

    // Remember password checkbox
    rememberCheck_ = new quesail::ui::CheckBox(
        spec.rememberLabel.isEmpty() ? quesail::trText(QStringLiteral("记住密码")) : spec.rememberLabel, this);
    rememberCheck_->setObjectName(QStringLiteral("connectionPasswordRemember"));
    rememberCheck_->setToolTip(quesail::trText(QStringLiteral("加密保存密码到本地工作区，并在连接设置中记住密码，下次连接无需再次输入")));
    rememberCheck_->setChecked(allowRemember && spec.defaultRemember);
    root->addWidget(rememberCheck_);
    rememberCheck_->setVisible(allowRemember);

    // Action buttons
    auto *footer = new QHBoxLayout;
    footer->setSpacing(8);
    footer->addStretch(1);
    auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), this);
    cancelBtn->setAutoDefault(false);
    auto *okBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("确定")), this);
    okBtn->setProperty("primary", true);
    okBtn->setDefault(true);
    footer->addWidget(cancelBtn);
    footer->addWidget(okBtn);
    root->addLayout(footer);

    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(okBtn, &QPushButton::clicked, this, &QDialog::accept);
    connect(passwordInput_, &QLineEdit::returnPressed, this, &QDialog::accept);

    quesail::ui::applyTheme(this, quesail::activeThemeSpec());
    passwordInput_->setFocus();
}

QString ConnectionPasswordDialog::password() const {
    return passwordInput_ ? passwordInput_->text() : QString{};
}

bool ConnectionPasswordDialog::rememberPassword() const {
    return allowRemember_ && rememberCheck_ && !rememberCheck_->isHidden() && rememberCheck_->isChecked();
}

ConnectionController::ConnectionController(
    quesail::QueryService &service, const quesail::ProfileStore &store,
    QVector<quesail::ConnectionProfile> &profiles, QString storePath,
    WorkspaceAccess workspace, QWidget *owner)
    : QObject(owner), service_(service), store_(store), profiles_(profiles),
      storePath_(std::move(storePath)), workspace_(std::move(workspace)), owner_(owner) {}

void ConnectionController::create(const QString &groupId) {
    open(Mode::Create, {}, groupId);
}

void ConnectionController::createFromDraft(const quesail::ConnectionProfile &draft) {
    if (service_.busy() || dialog_ || archiveBusy_) return;
    quesail::ConnectionProfile safeDraft = draft;
    safeDraft.id.clear();
    safeDraft.password.clear();
    safeDraft.savePassword = false;
    safeDraft.credentialSource = quesail::CredentialSource::Prompt;
    runDialog(safeDraft, false, {});
}

void ConnectionController::createLocalDatabase(const QString &groupId) {
    if (service_.busy() || dialog_ || archiveBusy_)
        return;
    const auto persistProfile = [this](NewLocalDatabaseDialog *dlg) -> bool {
        auto profile = dlg->createdProfile();
        profile.id = QUuid::createUuid().toString(QUuid::Id128);
        profile.credentialStorePath = storePath_;
        const QString base = profile.name;
        int suffix = 2;
        while (std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &other) {
            return other.name.compare(profile.name, Qt::CaseInsensitive) == 0;
        }))
            profile.name = base + QLatin1Char(' ') + QString::number(suffix++);
        quesail::WorkspaceProfiles updated{profiles_, workspace_.groups()};
        updated.connections.push_back(profile);
        try {
            store_.saveWorkspace(updated);
        } catch (const std::exception &error) {
            quesail::ui::MessageDialog::warning(dlg, quesail::trText(QStringLiteral("无法保存")),
                                                QString::fromUtf8(error.what()));
            return false;
        }
        profiles_ = std::move(updated.connections);
        emit connectionSaved(profile.id, false, false);
        const int imported = dlg->importedTables().size();
        emit statusChanged(
            imported > 0
                ? quesail::trText(QStringLiteral("本地数据库已创建并导入 %1 张表，双击连接即可打开。")).arg(imported)
                : quesail::trText(QStringLiteral("本地数据库已创建并保存为连接，双击即可打开。")));
        return true;
    };

    QPointer<NewLocalDatabaseDialog> dlg(new NewLocalDatabaseDialog(workspace_.groups(), groupId, owner_));
    auto cleanup = qScopeGuard([&] {
        if (dlg) dlg->deleteLater();
    });
    for (;;) {
        const int rc = dlg->exec();
        if (rc == NewLocalDatabaseDialog::ManageDrivers && workspace_.openDrivers) {
            const auto kind = dlg->selectedDriver();
            const QPointer<NewLocalDatabaseDialog> kept = dlg;
            cleanup.dismiss();
            workspace_.openDrivers(kind, [this, kept, persistProfile](QString jar) {
                if (!kept) return;
                QTimer::singleShot(0, this, [this, kept, persistProfile, jar = std::move(jar)] {
                    if (!kept) return;
                    QPointer<NewLocalDatabaseDialog> local = kept;
                    const auto doneGuard = qScopeGuard([&] { if (local) local->deleteLater(); });
                    local->resumeAfterDriverManagement(jar);
                    if (local->exec() == QDialog::Accepted)
                        persistProfile(local.data());
                });
            }, true);
            return;
        }
        if (rc != QDialog::Accepted)
            return;
        if (persistProfile(dlg.data()))
            return;
    }
}

void ConnectionController::view(const QString &id) {
    if (dialog_) {
        if (dialog_->isVisible()) dialog_->raise();
        return;
    }
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &profile) { return profile.id == id; });
    if (found == profiles_.cend())
        return;
    auto snapshot = *found;
    snapshot.credentialStorePath = storePath_;
    if (quesail::hasRememberedSecrets(snapshot) && !snapshot.secretsLoaded) {
        try {
            quesail::loadConnectionSecrets(snapshot);
        } catch (const std::exception &error) {
            emit statusChanged(QString::fromUtf8(error.what()));
        }
    }
    ConnectionDialog preview(snapshot, true, workspace_.groups(), service_, owner_, false, true);
    dialog_ = &preview;
    preview.setSshDefaults(sshDefaults_);
    preview.configureSshRoutes(profiles_, snapshot.id,
        [this](auto &profile, bool credentials) { return resolveSshRoute(profile, credentials); },
        [this](const auto &hopId, const auto &key) { return trustSshHop(hopId, key); });
    preview.exec();
    dialog_.clear();
}

void ConnectionController::edit(const QString &id) {
    open(Mode::Edit, id);
}

void ConnectionController::duplicate(const QString &id) {
    open(Mode::Duplicate, id);
}

void ConnectionController::prepareDuplicate(quesail::ConnectionProfile &profile) const {
    const auto base = quesail::trText(QStringLiteral("%1 副本")).arg(profile.name);
    auto name = base;
    int suffix = 2;
    while (std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &other) {
        return other.name.compare(name, Qt::CaseInsensitive) == 0;
    }))
        name = base + ' ' + QString::number(suffix++);

    profile.id.clear();
    profile.name = name;
    profile.password.clear();
    profile.savePassword = false;
    profile.credentialSource = quesail::CredentialSource::Prompt;
    profile.ssh.password.clear();
    profile.ssh.passphrase.clear();
    profile.http.password.clear();
    profile.http.proxyPassword.clear();
    profile.ssl.damengKeystorePassword.clear();
    profile.ssl.saveDamengKeystorePassword = false;
    profile.ssh.savePassword = false;
    profile.ssh.savePassphrase = false;
    profile.ssh.runStartupCommand = false;
    profile.http.savePassword = false;
    profile.serverVersion.clear();
    profile.detectedVersion = quesail::DatabaseVersion::Unknown;
}

void ConnectionController::open(Mode mode, const QString &id, const QString &groupId) {
    if (dialog_) {
        if (dialog_->isVisible()) dialog_->raise();
        else emit statusChanged("请在驱动与运行时标签中返回当前连接设置");
        return;
    }
    if (service_.operationBusy() || service_.catalogBusy()) {
        quesail::ui::MessageDialog::information(owner_, "编辑连接",
            "当前正在读取或保存数据库对象，请等待完成或停止该操作后再编辑连接。");
        return;
    }
    if (workspace_.closingTabs()) {
        emit statusChanged("正在关闭标签并准备连接设置，请稍候");
        return;
    }

    const bool editing = mode == Mode::Edit;
    quesail::ConnectionProfile original;
    if (mode == Mode::Create) {
        original.groupId = groupId;
        if (workspace_.activeProjectId) {
            const QString activeProj = workspace_.activeProjectId();
            if (!activeProj.isEmpty()) {
                original.scope = quesail::ConnectionScope::Project;
                original.projectId = activeProj;
            }
        }
    } else {
        auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                  [&](const auto &profile) { return profile.id == id; });
        if (found == profiles_.cend())
            return;
        original = *found;
        if (editing && !workspace_.prepareEdit(id))
            return;
    }
    if (mode == Mode::Duplicate)
        prepareDuplicate(original);
    original.credentialStorePath = storePath_;
    if (editing && quesail::hasRememberedSecrets(original) && !original.secretsLoaded) {
        try {
            quesail::loadConnectionSecrets(original);
        } catch (const std::exception &error) {
            emit statusChanged(QString::fromUtf8(error.what()));
        }
    }

    dialog_ = new ConnectionDialog(original, editing, workspace_.groups(), service_,
                                   owner_, mode == Mode::Create);
    if (workspace_.projects) {
        const QString activeProj = workspace_.activeProjectId ? workspace_.activeProjectId() : QString{};
        ConnectionDialogScopeAccess::setProjects(*dialog_, workspace_.projects(), activeProj);
    }
    dialog_->setSshDefaults(sshDefaults_);
    dialog_->configureSshRoutes(profiles_, original.id,
        [this](auto &profile, bool credentials) { return resolveSshRoute(profile, credentials); },
        [this](const auto &id, const auto &key) { return trustSshHop(id, key); });
    runDialog(original, editing, id);
}

void ConnectionController::runDialog(const quesail::ConnectionProfile &original, bool editing,
                                     const QString &id) {
    auto* dialog = dialog_.data();
    bool suspended = false;
    const auto cleanup = qScopeGuard([this, &suspended] {
        if (!suspended && dialog_) {
            dialog_->deleteLater();
            dialog_.clear();
        }
    });
    for (;;) {
        const int result = dialog->exec();
        if (result == ConnectionDialog::ManageDrivers && workspace_.openDrivers) {
            suspended = true;
            const QPointer<ConnectionDialog> draft = dialog;
            workspace_.openDrivers(dialog->driverKind(), [this, draft, original, editing, id](QString jar) {
                if (!draft) return;
                QTimer::singleShot(0, this, [this, draft, original, editing, id, jar = std::move(jar)] {
                    if (!draft || draft != dialog_) return;
                    draft->resumeAfterDriverManagement(jar);
                    runDialog(original, editing, id);
                });
            }, dialog->autoDownloadDriver());
            return;
        }
        if (result != QDialog::Accepted) return;
        auto profile = dialog->profile();
        profile.id = editing ? id : QUuid::createUuid().toString(QUuid::Id128);
        profile.credentialStorePath = storePath_;
        if ((profile.driver == quesail::DatabaseKind::Ssh ||
             (profile.ssh.enabled && !profile.ssh.jumpIds.isEmpty())) &&
            !resolveSshRoute(profile, false)) continue;
        profile.sshJumps.clear();
        if (editing && (profile.driver != original.driver || profile.host != original.host ||
                        profile.port != original.port || profile.database != original.database ||
                        profile.user != original.user)) {
            profile.serverVersion.clear();
            profile.detectedVersion = quesail::DatabaseVersion::Unknown;
        }
        const bool nameTaken = std::any_of(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &other) {
                return other.id != profile.id && other.name.compare(profile.name, Qt::CaseInsensitive) == 0;
            });
        if (nameTaken) {
            quesail::ui::MessageDialog::information(dialog, "连接名称重复", "已有同名连接，请使用其他名称。");
            continue;
        }

        quesail::WorkspaceProfiles updated{profiles_, workspace_.groups()};
        if (editing) {
            auto found = std::find_if(updated.connections.begin(), updated.connections.end(),
                                      [&](const auto &entry) { return entry.id == id; });
            if (found == updated.connections.end())
                return;
            *found = profile;
        } else {
            updated.connections.push_back(profile);
        }
        try {
            store_.saveWorkspace(updated);
        } catch (const std::exception &error) {
            quesail::ui::MessageDialog::warning(dialog, "无法保存", QString::fromUtf8(error.what()));
            continue;
        }
        profiles_ = std::move(updated.connections);
        quesail::sharedSshSessionPool().invalidateProfile(profile.id);

        auto comparable = profile;
        comparable.name = original.name;
        comparable.groupId = original.groupId;
        comparable.scope = original.scope;
        comparable.projectId = original.projectId;
        comparable.notes = original.notes;
        const bool endpointChanged = editing && comparable != original;
        emit connectionSaved(profile.id, editing, endpointChanged);
        emit statusChanged(endpointChanged ? "连接已更新，旧会话已关闭；对象页需重新读取。"
                           : editing ? "连接已更新" : "连接已保存，双击即可打开。");
        return;
    }
}

std::optional<quesail::ConnectionProfile> ConnectionController::authenticatedProfile(const QString &id) {
    const auto profile = std::find_if(profiles_.begin(), profiles_.end(),
        [&](const auto &entry) { return entry.id == id; });
    if (profile == profiles_.end()) return {};
    if (profile->driver != quesail::DatabaseKind::Ssh) {
        auto authenticated = *profile;
        if (authenticated.ssh.enabled && !authenticated.ssh.jumpIds.isEmpty() &&
            !resolveSshRoute(authenticated, true)) {
            return {};
        }
        if (!promptPassword(authenticated, false)) return {};
        const bool credentialsChanged =
            profile->password != authenticated.password ||
            profile->secretsLoaded != authenticated.secretsLoaded ||
            profile->ssh.password != authenticated.ssh.password ||
            profile->ssh.passphrase != authenticated.ssh.passphrase ||
            profile->http.password != authenticated.http.password ||
            profile->proxy.password != authenticated.proxy.password ||
            profile->ssl.damengKeystorePassword != authenticated.ssl.damengKeystorePassword ||
            profile->redis.sentinelPassword != authenticated.redis.sentinelPassword;
        // Keep unlocked credentials in memory for this session only (never persisted unless saved explicitly).
        profile->password = authenticated.password;
        profile->secretsLoaded = authenticated.secretsLoaded;
        profile->ssh.password = authenticated.ssh.password;
        profile->ssh.passphrase = authenticated.ssh.passphrase;
        profile->http.password = authenticated.http.password;
        profile->proxy.password = authenticated.proxy.password;
        profile->ssl.damengKeystorePassword = authenticated.ssl.damengKeystorePassword;
        profile->redis.sentinelPassword = authenticated.redis.sentinelPassword;
        if (quesail::isRedisFamily(authenticated.driver) &&
            sshEnvironment(authenticated) == quesail::SshEnvironment::Production)
            authenticated.readOnly = true;
        if (const auto *pc = ProjectScopeController::findOn(owner_);
            pc && pc->isEffectivelyReadOnly(authenticated))
            authenticated.readOnly = true;
        if (credentialsChanged)
            quesail::ui::ScopeCatalogService::instance().notifyProfileAuthenticated(profile->id);
        return authenticated;
    }
    auto ssh = *profile;
    if (!resolveSshRoute(ssh, true) || !promptPassword(ssh, false)) return {};
    const bool credentialsChanged =
        profile->secretsLoaded != ssh.secretsLoaded ||
        profile->ssh.password != ssh.ssh.password ||
        profile->ssh.passphrase != ssh.ssh.passphrase ||
        profile->proxy.password != ssh.proxy.password;
    profile->secretsLoaded = ssh.secretsLoaded;
    profile->ssh.password = ssh.ssh.password;
    profile->ssh.passphrase = ssh.ssh.passphrase;
    profile->proxy.password = ssh.proxy.password;
    ssh.ssh.environment = sshEnvironment(ssh);
    if (credentialsChanged)
        quesail::ui::ScopeCatalogService::instance().notifyProfileAuthenticated(ssh.id);
    return ssh;
}

quesail::SshEnvironment ConnectionController::sshEnvironment(const quesail::ConnectionProfile &profile) const {
    using Environment = quesail::SshEnvironment;
    if (profile.ssh.environment != Environment::Inherit) return profile.ssh.environment;
    for (const auto &group : workspace_.groups()) {
        if (group.id != profile.groupId) continue;
        const auto name = group.name.trimmed().toLower();
        if (QStringList{"prod", "production", "生产", "生产环境", "正式环境"}.contains(name)) return Environment::Production;
        if (QStringList{"test", "qa", "staging", "测试", "测试环境", "预发", "预发环境"}.contains(name)) return Environment::Test;
        if (QStringList{"dev", "development", "开发", "开发环境"}.contains(name)) return Environment::Development;
    }
    return Environment::Inherit;
}

bool ConnectionController::resolveSshRoute(quesail::ConnectionProfile &target, bool credentials) {
    target.sshJumps.clear();
    if (credentials && !target.ssh.sessionOptions) target.ssh.sessionOptions = sshDefaults_;
    if (target.ssh.jumpIds.isEmpty()) return true;

    const auto endpoint = [](const auto &ssh) {
        return ssh.host.trimmed().toCaseFolded() + '\n' + QString::number(ssh.port);
    };
    const auto showError = [&](const QString &error) {
        quesail::ui::MessageDialog::warning(dialog_ && dialog_->isVisible() ? dialog_.data() : owner_,
                                            "SSH 跳板配置", error);
    };

    QSet<QString> seenEndpoints{endpoint(target.ssh)};
    QSet<QString> visitingIds;
    QSet<QString> addedIds;
    if (!target.id.isEmpty()) visitingIds.insert(target.id);
    QHash<QString, quesail::SshInlineJumpHop> inlineMap;
    for (const auto &hop : target.ssh.inlineJumps)
        inlineMap.insert(hop.id, hop);
    QVector<quesail::ConnectionProfile> hops;

    std::function<bool(const QString &)> expand = [&](const QString &id) -> bool {
        if (addedIds.contains(id)) return true;
        if (visitingIds.contains(id)) {
            showError(QStringLiteral("检测到 SSH 跳板链路循环引用，请调整跳板顺序。"));
            return false;
        }
        if (const auto inlineIt = inlineMap.constFind(id); inlineIt != inlineMap.cend()) {
            const auto &hop = inlineIt.value();
            const QString ep = endpoint(hop);
            const QString label = hop.name.trimmed().isEmpty()
                ? QStringLiteral("%1@%2:%3").arg(hop.user, hop.host).arg(hop.port)
                : hop.name.trimmed();
            if (seenEndpoints.contains(ep)) {
                showError(quesail::trText(QStringLiteral("第 %1 跳 %2 与链路中的主机重复。")).arg(hops.size() + 1).arg(label));
                return false;
            }
            if (hops.size() >= quesail::maxSshJumpHosts) {
                showError(quesail::trText(QStringLiteral("SSH 跳板链路最多支持 %1 跳。")).arg(quesail::maxSshJumpHosts));
                return false;
            }
            quesail::ConnectionProfile hopProfile;
            hopProfile.id = hop.id;
            hopProfile.name = label;
            hopProfile.driver = quesail::DatabaseKind::Ssh;
            hopProfile.host = hopProfile.ssh.host = hop.host;
            hopProfile.port = hopProfile.ssh.port = hop.port;
            hopProfile.user = hopProfile.ssh.user = hop.user;
            hopProfile.ssh.enabled = true;
            hopProfile.ssh.authentication = hop.authentication;
            hopProfile.ssh.keyFile = hop.keyFile;
            hopProfile.ssh.knownHostsFile = hop.knownHostsFile;
            hopProfile.ssh.hostKey = hop.hostKey;
            hopProfile.ssh.password = hop.password;
            hopProfile.ssh.passphrase = hop.passphrase;
            seenEndpoints.insert(ep);
            addedIds.insert(id);
            hops.append(std::move(hopProfile));
            return true;
        }
        const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
            return p.id == id && p.driver == quesail::DatabaseKind::Ssh;
        });
        if (entry == profiles_.cend()) {
            showError(quesail::trText(QStringLiteral("第 %1 跳连接已移除，请重新选择跳板。")).arg(hops.size() + 1));
            return false;
        }
        visitingIds.insert(id);
        for (const auto &parentHopId : entry->ssh.jumpIds) {
            if (!expand(parentHopId)) return false;
        }
        visitingIds.remove(id);

        const QString ep = endpoint(entry->ssh);
        if (seenEndpoints.contains(ep)) {
            showError(quesail::trText(QStringLiteral("第 %1 跳 %2 与链路中的主机重复。")).arg(hops.size() + 1).arg(entry->name));
            return false;
        }
        if (hops.size() >= quesail::maxSshJumpHosts) {
            showError(quesail::trText(QStringLiteral("SSH 跳板链路最多支持 %1 跳。")).arg(quesail::maxSshJumpHosts));
            return false;
        }
        seenEndpoints.insert(ep);
        addedIds.insert(id);
        hops.append(*entry);
        return true;
    };

    for (const auto &id : target.ssh.jumpIds) {
        if (!expand(id)) return false;
    }

    for (auto &hop : hops) {
        if (hop.credentialStorePath.isEmpty()) hop.credentialStorePath = storePath_;
        if (credentials && !promptPassword(hop)) return false;
        auto ssh = hop.ssh;
        ssh.jumpIds.clear();
        ssh.hopProfileId = hop.id;
        if (credentials && !ssh.sessionOptions) ssh.sessionOptions = sshDefaults_;
        if (!credentials) {
            ssh.password.clear();
            ssh.passphrase.clear();
        }
        target.sshJumps.append(std::move(ssh));
    }
    return true;
}

bool ConnectionController::trustSshHop(const QString &id, const QString &key) {
    auto updated = quesail::WorkspaceProfiles{profiles_, workspace_.groups()};
    const auto entry = std::find_if(updated.connections.begin(), updated.connections.end(), [&](const auto &p) {
        return p.id == id && p.driver == quesail::DatabaseKind::Ssh;
    });
    if (entry == updated.connections.end()) {
        if (!quesail::isSshInlineJumpId(id))
            return false;
        bool updatedInline = false;
        for (auto &conn : updated.connections) {
            for (auto &hop : conn.ssh.inlineJumps) {
                if (hop.id == id) {
                    hop.hostKey = key;
                    updatedInline = true;
                }
            }
        }
        if (!updatedInline)
            return false;
    } else {
        entry->ssh.hostKey = key;
    }
    try {
        store_.saveWorkspace(updated);
    } catch (const std::exception &error) {
        quesail::ui::MessageDialog::warning(owner_, "无法保存 SSH 指纹", QString::fromUtf8(error.what()));
        return false;
    }
    profiles_ = std::move(updated.connections);
    return true;
}

bool ConnectionController::persistRememberedPassword(quesail::ConnectionProfile &p) {
    return persistRememberedSecret(p, RememberedSecretKind::DatabasePassword);
}

bool ConnectionController::persistRememberedSecret(quesail::ConnectionProfile &p, RememberedSecretKind kind) {
    const QString profileId = p.id;
    const QString profileName = p.name;
    if (profileId.isEmpty() || !quesail::localSecretStoreAvailable() ||
        !storePath_.endsWith(QLatin1String(".sqlite")))
        return false;

    auto live = std::find_if(profiles_.begin(), profiles_.end(),
                             [&](const auto &entry) { return entry.id == profileId; });
    if (live == profiles_.end())
        return false;

    quesail::ConnectionProfile target = *live;
    if (!p.password.isEmpty()) target.password = p.password;
    if (!p.ssh.password.isEmpty()) target.ssh.password = p.ssh.password;
    if (!p.ssh.passphrase.isEmpty()) target.ssh.passphrase = p.ssh.passphrase;
    if (!p.http.password.isEmpty()) target.http.password = p.http.password;
    if (!p.http.proxyPassword.isEmpty()) target.http.proxyPassword = p.http.proxyPassword;
    if (!p.proxy.password.isEmpty()) target.proxy.password = p.proxy.password;
    if (!p.ssl.damengKeystorePassword.isEmpty()) target.ssl.damengKeystorePassword = p.ssl.damengKeystorePassword;

    const auto applySecretField = [&](quesail::ConnectionProfile &dst, const quesail::ConnectionProfile &src) -> bool {
        if (kind == RememberedSecretKind::DatabasePassword) {
            if (src.password.isEmpty()) return false;
            dst.savePassword = true;
            dst.password = src.password;
            return true;
        }
        if (kind == RememberedSecretKind::SshPassword) {
            if (src.ssh.password.isEmpty()) return false;
            dst.ssh.savePassword = true;
            dst.ssh.password = src.ssh.password;
            return true;
        }
        if (kind == RememberedSecretKind::SshPassphrase) {
            if (src.ssh.passphrase.isEmpty()) return false;
            dst.ssh.savePassphrase = true;
            dst.ssh.passphrase = src.ssh.passphrase;
            return true;
        }
        if (kind == RememberedSecretKind::HttpPassword) {
            if (src.http.password.isEmpty()) return false;
            dst.http.savePassword = true;
            dst.http.password = src.http.password;
            return true;
        }
        if (kind == RememberedSecretKind::ProxyPassword) {
            if (src.proxy.password.isEmpty()) return false;
            dst.proxy.savePassword = true;
            dst.proxy.password = src.proxy.password;
            return true;
        }
        if (kind == RememberedSecretKind::DamengKeystorePassword) {
            if (src.ssl.damengKeystorePassword.isEmpty()) return false;
            dst.ssl.saveDamengKeystorePassword = true;
            dst.ssl.damengKeystorePassword = src.ssl.damengKeystorePassword;
            return true;
        }
        return false;
    };
    const bool hasValue = applySecretField(target, target);
    if (!hasValue)
        return false;

    target.credentialSource = quesail::CredentialSource::LocalEncrypted;
    target.secretsLoaded = target.secretsLoaded || p.secretsLoaded;
    target.credentialStorePath = storePath_;

    try {
        if (!store_.saveProfileCredentials(target))
            return false;
    } catch (const std::exception &error) {
        quesail::ui::MessageDialog::warning(
            owner_, quesail::trText(QStringLiteral("无法保存密码")), QString::fromUtf8(error.what()));
        return false;
    }

    auto applyFlags = [&](quesail::ConnectionProfile &dst) {
        dst.credentialSource = quesail::CredentialSource::LocalEncrypted;
        dst.credentialStorePath = storePath_;
        applySecretField(dst, target);
        if (target.secretsLoaded)
            dst.secretsLoaded = true;
    };
    applyFlags(*live);
    if (&p != &(*live))
        applyFlags(p);
    emit credentialsPersisted(profileId);
    quesail::ui::ScopeCatalogService::instance().notifyProfileAuthenticated(profileId);
    emit statusChanged(quesail::trText(QStringLiteral("已加密保存「%1」的密码，下次连接无需再次输入")).arg(profileName));
    return true;
}

bool ConnectionController::updateSavedDatabasePassword(const QString &profileId,
                                                       const QString &newPassword,
                                                       bool *externalSourceNoticeOut) {
    if (externalSourceNoticeOut)
        *externalSourceNoticeOut = false;
    auto live = std::find_if(profiles_.begin(), profiles_.end(),
                             [&](const auto &entry) { return entry.id == profileId; });
    if (live == profiles_.end())
        return false;
    live->password = newPassword;
    live->secretsLoaded = true;
    const bool isExternal = live->credentialSource == quesail::CredentialSource::LocalDocker ||
                            live->credentialSource == quesail::CredentialSource::SystemStore;
    if (isExternal) {
        if (externalSourceNoticeOut)
            *externalSourceNoticeOut = true;
        return true;
    }
    if (live->savePassword || live->credentialSource == quesail::CredentialSource::LocalEncrypted) {
        if (live->credentialStorePath.isEmpty())
            live->credentialStorePath = storePath_;
        try {
            if (!store_.saveProfileCredentials(*live))
                return false;
        } catch (const std::exception &error) {
            quesail::ui::MessageDialog::warning(
                owner_, quesail::trText(QStringLiteral("无法保存密码")), QString::fromUtf8(error.what()));
            return false;
        }
        emit credentialsPersisted(profileId);
        quesail::ui::ScopeCatalogService::instance().notifyProfileAuthenticated(profileId);
    }
    return true;
}

bool ConnectionController::promptPassword(quesail::ConnectionProfile &p, bool notifyOnUnlock) {
    quesail::useSessionCredentialsOnly(p);
    if (p.credentialStorePath.isEmpty())
        p.credentialStorePath = storePath_;
    if (quesail::hasRememberedSecrets(p) && !p.secretsLoaded) {
        try {
            quesail::loadConnectionSecrets(p);
        } catch (const std::exception &e) {
            emit statusChanged(QString::fromUtf8(e.what()));
        }
    }
    const bool canRemember = !p.id.isEmpty() && quesail::localSecretStoreAvailable() &&
        storePath_.endsWith(QLatin1String(".sqlite")) &&
        std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &e) { return e.id == p.id; });
    if (p.ssh.enabled && p.ssh.password.isEmpty() &&
        (p.ssh.authentication == quesail::SshAuthentication::Password ||
         p.ssh.authentication == quesail::SshAuthentication::PasswordAndKey)) {
        ConnectionPasswordDialog::PromptSpec spec{
            quesail::trText(QStringLiteral("SSH 密码")),
            quesail::trText(QStringLiteral("SSH 隧道 / 主机认证")),
            p.ssh.host,
            p.ssh.port > 0 ? QString::number(p.ssh.port) : QStringLiteral("22"),
            p.ssh.user,
            quesail::trText(QStringLiteral("密码")),
            quesail::trText(QStringLiteral("请输入 SSH 登录密码")),
            quesail::trText(QStringLiteral("记住密码")),
            p.ssh.savePassword,
        };
        ConnectionPasswordDialog dialog(p, spec, canRemember, owner_);
        if (dialog.exec() != QDialog::Accepted)
            return false;
        p.ssh.password = dialog.password();
        if (canRemember && dialog.rememberPassword() && !p.ssh.password.isEmpty())
            persistRememberedSecret(p, RememberedSecretKind::SshPassword);
    }
    if (p.ssh.enabled && p.ssh.passphrase.isEmpty() &&
        (p.ssh.authentication == quesail::SshAuthentication::PublicKey ||
         p.ssh.authentication == quesail::SshAuthentication::PasswordAndKey) &&
        !unencryptedOpenSshKey(p.ssh.keyFile) && !quesail::hasSshKeychainPassphrase(quesail::expandLocalPath(p.ssh.keyFile))) {
        ConnectionPasswordDialog::PromptSpec spec{
            quesail::trText(QStringLiteral("SSH 私钥密码")),
            quesail::trText(QStringLiteral("私钥未加密时可留空")),
            p.ssh.host,
            p.ssh.port > 0 ? QString::number(p.ssh.port) : QStringLiteral("22"),
            p.ssh.user,
            quesail::trText(QStringLiteral("私钥密码")),
            quesail::trText(QStringLiteral("请输入私钥密码")),
            quesail::trText(QStringLiteral("记住私钥密码")),
            p.ssh.savePassphrase,
        };
        ConnectionPasswordDialog dialog(p, spec, canRemember, owner_);
        if (dialog.exec() != QDialog::Accepted)
            return false;
        p.ssh.passphrase = dialog.password();
        if (canRemember && dialog.rememberPassword() && !p.ssh.passphrase.isEmpty())
            persistRememberedSecret(p, RememberedSecretKind::SshPassphrase);
    }
    if (p.http.enabled && p.http.authentication && p.http.password.isEmpty()) {
        ConnectionPasswordDialog::PromptSpec spec{
            quesail::trText(QStringLiteral("HTTP 验证")),
            quesail::trText(QStringLiteral("HTTP 隧道认证")),
            p.http.url,
            QStringLiteral("-"),
            p.http.user,
            quesail::trText(QStringLiteral("密码")),
            quesail::trText(QStringLiteral("请输入 HTTP 隧道密码")),
            quesail::trText(QStringLiteral("记住密码")),
            p.http.savePassword,
        };
        ConnectionPasswordDialog dialog(p, spec, canRemember, owner_);
        if (dialog.exec() != QDialog::Accepted)
            return false;
        p.http.password = dialog.password();
        if (canRemember && dialog.rememberPassword() && !p.http.password.isEmpty())
            persistRememberedSecret(p, RememberedSecretKind::HttpPassword);
    }
    if (p.proxy.type != quesail::ConnectionProxyType::None &&
        !p.proxy.user.trimmed().isEmpty() && p.proxy.password.isEmpty()) {
        ConnectionPasswordDialog::PromptSpec spec{
            quesail::trText(QStringLiteral("网络代理密码")),
            quesail::trText(QStringLiteral("代理认证")),
            p.proxy.host,
            p.proxy.port > 0 ? QString::number(p.proxy.port) : QStringLiteral("-"),
            p.proxy.user,
            quesail::trText(QStringLiteral("密码")),
            quesail::trText(QStringLiteral("请输入网络代理密码")),
            quesail::trText(QStringLiteral("记住代理密码")),
            p.proxy.savePassword,
        };
        ConnectionPasswordDialog dialog(p, spec, canRemember, owner_);
        if (dialog.exec() != QDialog::Accepted)
            return false;
        p.proxy.password = dialog.password();
        if (canRemember && dialog.rememberPassword() && !p.proxy.password.isEmpty())
            persistRememberedSecret(p, RememberedSecretKind::ProxyPassword);
    }
    if (p.driver == quesail::DatabaseKind::Dameng && p.tls && p.ssl.damengKeystorePassword.isEmpty()) {
        ConnectionPasswordDialog::PromptSpec spec{
            quesail::trText(QStringLiteral("达梦 SSL 密钥库")),
            quesail::trText(QStringLiteral("留空使用默认密码")),
            p.host,
            p.port > 0 ? QString::number(p.port) : QStringLiteral("-"),
            p.user,
            quesail::trText(QStringLiteral("密钥库密码")),
            quesail::trText(QStringLiteral("请输入 .keystore 密码")),
            quesail::trText(QStringLiteral("记住密钥库密码")),
            p.ssl.saveDamengKeystorePassword,
        };
        ConnectionPasswordDialog dialog(p, spec, canRemember, owner_);
        if (dialog.exec() != QDialog::Accepted)
            return false;
        const QString entered = dialog.password();
        p.ssl.damengKeystorePassword = entered.isEmpty() ? QStringLiteral("changeit") : entered;
        if (canRemember && dialog.rememberPassword() && !p.ssl.damengKeystorePassword.isEmpty())
            persistRememberedSecret(p, RememberedSecretKind::DamengKeystorePassword);
    }
    if (quesail::isRedisFamily(p.driver) && p.redis.mode == quesail::RedisMode::Sentinel &&
        p.redis.sentinelAuthentication && p.redis.sentinelPassword.isEmpty()) {
        bool accepted = false;
        const auto password = QInputDialog::getText(owner_, "Sentinel 密码",
            p.name, QLineEdit::Password, {}, &accepted);
        if (!accepted || password.isEmpty()) return false;
        p.redis.sentinelPassword = password;
    }
    if (p.driver == quesail::DatabaseKind::Ssh || p.driver == quesail::DatabaseKind::SQLite ||
        quesail::isCommProtocol(p.driver) || quesail::isApiDebugProtocol(p.driver) ||
        quesail::isRemoteDesktop(p.driver) || p.driver == quesail::DatabaseKind::DataFiles || p.driver == quesail::DatabaseKind::LanceDb ||
        quesail::isLocalKvDatabase(p.driver) ||
        p.driver == quesail::DatabaseKind::Kubernetes || p.driver == quesail::DatabaseKind::Docker ||
        (p.driver == quesail::DatabaseKind::Ldap && p.user.trimmed().isEmpty()) ||
        p.credentialSource == quesail::CredentialSource::Passwordless ||
        quesail::usesExternalDatabaseAuth(p) ||
        !p.password.isEmpty())
        return true;
    ConnectionPasswordDialog dialog(p, canRemember, owner_);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    p.password = dialog.password();
    if (canRemember && dialog.rememberPassword() && !p.password.isEmpty())
        persistRememberedPassword(p);
    if (notifyOnUnlock && !p.id.isEmpty())
        quesail::ui::ScopeCatalogService::instance().notifyProfileAuthenticated(p.id);
    return true;
}

bool ConnectionController::prepareSilentCredentials(quesail::ConnectionProfile &p) {
    if (!quesail::tryPrepareSilentCredentials(p, storePath_))
        return false;
    if (p.ssh.enabled && p.ssh.passphrase.isEmpty() &&
        (p.ssh.authentication == quesail::SshAuthentication::PublicKey ||
         p.ssh.authentication == quesail::SshAuthentication::PasswordAndKey) &&
        !unencryptedOpenSshKey(p.ssh.keyFile) &&
        !quesail::hasSshKeychainPassphrase(quesail::expandLocalPath(p.ssh.keyFile)))
        return false;
    return true;
}

void ConnectionController::attachMetadataController(MetadataController &metadata) {
    QPointer<MetadataController> guard(&metadata);
    metadata.setCredentialPreparer([this](quesail::ConnectionProfile &profile, bool interactive) -> bool {
        auto it = std::find_if(profiles_.begin(), profiles_.end(),
                               [&](const auto &entry) { return entry.id == profile.id; });
        if (it == profiles_.end())
            return false;
        const QString requestedDb = profile.database;
        if (!interactive) {
            if (it->ssh.enabled && !it->ssh.jumpIds.isEmpty())
                return false;
            auto candidate = *it;
            if (!prepareSilentCredentials(candidate))
                return false;
            it->password = candidate.password;
            it->secretsLoaded = candidate.secretsLoaded;
            it->ssh.password = candidate.ssh.password;
            it->ssh.passphrase = candidate.ssh.passphrase;
            it->http.password = candidate.http.password;
            it->proxy.password = candidate.proxy.password;
            it->ssl.damengKeystorePassword = candidate.ssl.damengKeystorePassword;
            it->redis.sentinelPassword = candidate.redis.sentinelPassword;
            profile = candidate;
            if (!requestedDb.isEmpty())
                profile.database = requestedDb;
            return true;
        }
        if (it->ssh.enabled && !it->ssh.jumpIds.isEmpty()) {
            auto auth = authenticatedProfile(it->id);
            if (!auth)
                return false;
            profile = std::move(*auth);
            if (!requestedDb.isEmpty())
                profile.database = requestedDb;
            return true;
        }
        if (!promptPassword(*it))
            return false;
        profile = *it;
        if (!requestedDb.isEmpty())
            profile.database = requestedDb;
        return true;
    });
    connect(this, &ConnectionController::credentialsPersisted, this, [guard](const QString &id) {
        if (guard) guard->clearAuthState(id);
    });
    connect(this, &ConnectionController::connectionSaved, this, [guard](const QString &id) {
        if (guard) guard->clearAuthState(id);
    });
    metadata.setExplicitSyncCallback([this](const QString &scope, bool ok, int count, const QString &error) {
        emit statusChanged(ok ? quesail::trText(QStringLiteral("元数据同步完成：%1（共 %2 个对象）")).arg(scope).arg(count)
                              : quesail::trText(QStringLiteral("元数据同步未完成：%1")).arg(error));
    });
}
