#include "connection_controller.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "database_job.hpp"
#include "export_paths.hpp"
#include "third_party_import_dialog.hpp"
#include "quesail/connection_archive.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/third_party_import.hpp"

#include <QFormLayout>
#include <QInputDialog>
#include <QFile>
#include <QFileDialog>
#include <QDir>
#include <QFileInfo>
#include <QListWidget>
#include <QPointer>
#include <QRegularExpression>
#include <QUrl>
#include <QUuid>
#include "message_dialog.hpp"
#include <QProgressDialog>
#include <QSet>
#include <algorithm>
#include <utility>

namespace {
using namespace quesail;
using namespace quesail::ui;

class ExportConnectionsDialog final : public Dialog {
public:
    ExportConnectionsDialog(const QVector<ConnectionProfile>& profiles,
                            const QVector<ConnectionGroup>& groups,
                            const QString& preferredId, QWidget* parent)
        : Dialog(parent) {
        setObjectName("exportConnectionsDialog");
        setWindowTitle("导出连接");
        resize(540, 500);
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel("选择要导出的连接", this));
        auto* list = new CategoryList(this);
        list->setObjectName("exportConnectionList");
        QHash<QString, QString> groupNames;
        for (const auto& group : groups) groupNames.insert(group.id, group.name);
        for (const auto& profile : profiles) {
            const auto group = groupNames.value(profile.groupId);
            const auto label = profile.name + " · " + databaseKindName(profile.driver);
            auto* item = new QListWidgetItem(group.isEmpty() ? label : group + " / " + label, list);
            item->setData(Qt::UserRole, profile.id);
            item->setCheckState(preferredId.isEmpty() || profile.id == preferredId ? Qt::Checked : Qt::Unchecked);
            if (item->checkState() == Qt::Checked) ids_.insert(profile.id);
        }
        layout->addWidget(list, 1);
        if (std::any_of(profiles.cbegin(), profiles.cend(), [](const auto &p) { return !p.ssh.jumpIds.isEmpty(); }))
            layout->addWidget(new QLabel("导出带跳板的 SSH 连接时会一并包含引用的跳板配置。", this));
        auto* include = new CheckBox("包含密码并加密备份", this);
        include->setObjectName("includeConnectionPasswords");
        layout->addWidget(include);
        auto* credentials = new QWidget(this);
        auto* fields = new QFormLayout(credentials);
        fields->setContentsMargins(0, 0, 0, 0);
        password_ = new TextInput(credentials);
        password_->setObjectName("connectionArchivePassword");
        password_->setEchoMode(QLineEdit::Password);
        password_->setMaxLength(1024);
        auto* confirm = new TextInput(credentials);
        confirm->setObjectName("confirmConnectionArchivePassword");
        confirm->setEchoMode(QLineEdit::Password);
        confirm->setMaxLength(1024);
        fields->addRow("备份口令", password_);
        fields->addRow("确认口令", confirm);
        auto* hint = new QLabel("导入时需要此口令。已保存和本次会话中可用的密码会一起加密。", credentials);
        hint->setWordWrap(true);
        fields->addRow(hint);
        layout->addWidget(credentials);
        credentials->hide();
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        auto* save = buttons->button(QDialogButtonBox::Save);
        save->setText("导出");
        save->setProperty("primary", true);
        buttons->button(QDialogButtonBox::Cancel)->setText("取消");
        layout->addWidget(buttons);
        const auto update = [this, include, confirm, save] {
            save->setEnabled(!ids_.isEmpty() && (!include->isChecked() ||
                             (!password_->text().isEmpty() && password_->text() == confirm->text())));
        };
        connect(list, &QListWidget::itemChanged, this, [this, update](QListWidgetItem* item) {
            const auto id = item->data(Qt::UserRole).toString();
            if (item->checkState() == Qt::Checked) ids_.insert(id);
            else ids_.remove(id);
            update();
        });
        connect(include, &CheckBox::toggled, this, [this, credentials, update](bool enabled) {
            includePasswords_ = enabled;
            credentials->setVisible(enabled);
            if (enabled) password_->setFocus();
            update();
        });
        connect(password_, &QLineEdit::textChanged, this, update);
        connect(confirm, &QLineEdit::textChanged, this, update);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        update();
    }

    const QSet<QString>& ids() const { return ids_; }
    QString password() const { return includePasswords_ ? password_->text() : QString{}; }

private:
    TextInput* password_;
    QSet<QString> ids_;
    bool includePasswords_ = false;
};

QPointer<QProgressDialog> showArchiveProgress(QWidget* owner, const QString& label) {
    auto* progress = new QProgressDialog(label, QString{}, 0, 0, owner);
    progress->setAttribute(Qt::WA_DeleteOnClose);
    progress->setWindowModality(Qt::WindowModal);
    progress->setCancelButton(nullptr);
    progress->setWindowFlag(Qt::WindowCloseButtonHint, false);
    progress->setMinimumDuration(0);
    progress->show();
    return progress;
}
}

void ConnectionController::exportConnections(const QString& preferredId) {
    if (archiveBusy_) {
        emit statusChanged(QStringLiteral("正在处理连接备份，请稍候"));
        return;
    }
    if (profiles_.isEmpty()) {
        emit statusChanged("没有可以导出的连接");
        return;
    }
    const auto groups = workspace_.groups();
    ExportConnectionsDialog dialog(profiles_, groups, preferredId, owner_);
    if (dialog.exec() != QDialog::Accepted) return;
    WorkspaceProfiles backup;
    QSet<QString> groupIds;
    auto exportedIds = dialog.ids();
    for (int remaining = profiles_.size(); remaining > 0; --remaining) {
        const auto size = exportedIds.size();
        for (const auto &profile : std::as_const(profiles_))
            if (exportedIds.contains(profile.id))
                for (const auto &id : profile.ssh.jumpIds) exportedIds.insert(id);
        if (exportedIds.size() == size) break;
    }
    for (const auto& profile : std::as_const(profiles_)) {
        if (!exportedIds.contains(profile.id)) continue;
        auto entry = profile;
        if (!dialog.ids().contains(profile.id)) {
            entry.credentialSource = CredentialSource::Prompt;
            entry.savePassword = entry.ssh.savePassword = entry.ssh.savePassphrase = entry.http.savePassword =
                entry.ssl.saveDamengKeystorePassword = false;
            entry.password.clear();
            entry.ssh.password.clear();
            entry.ssh.passphrase.clear();
            entry.http.password.clear();
            entry.http.proxyPassword.clear();
            entry.ssl.damengKeystorePassword.clear();
        }
        backup.connections.push_back(std::move(entry));
        groupIds.insert(profile.groupId);
    }
    if (backup.connections.isEmpty()) return;
    const bool all = backup.connections.size() == profiles_.size();
    QSet<QString> exportedGroupIds;
    for (const auto& group : groups)
        if (all || groupIds.contains(group.id)) {
            backup.groups.push_back(group);
            exportedGroupIds.insert(group.id);
        }
    for (auto& profile : backup.connections)
        if (!exportedGroupIds.contains(profile.groupId)) profile.groupId.clear();
    const auto password = dialog.password();
    const auto context = backup.connections.size() == 1 ? exportContext(backup.connections.front()) : ExportContext{};
    const auto path = chooseExportFile(owner_, "保存连接备份", context, "连接备份",
                                       password.isEmpty() ? "Quesail 连接 (*.json)"
                                                          : "Quesail 加密连接 (*.ndconn)");
    if (path.isEmpty()) return;
    archiveBusy_ = true;
    const auto exportedCount = backup.connections.size();
    const auto progress = showArchiveProgress(owner_, QStringLiteral("正在导出连接…"));
    runDatabaseJob(
        this,
        [path, backup = std::move(backup), password]() {
            exportConnectionArchive(path, backup, password);
            return true;
        },
        [this, progress, exportedCount](std::optional<bool> ok, const QString& error) {
            archiveBusy_ = false;
            if (progress) progress->close();
            if (ok.value_or(false)) {
                emit statusChanged(quesail::trText(QString("已导出 %1 个连接")).arg(exportedCount));
            } else {
                quesail::ui::MessageDialog::warning(owner_, "导出连接失败", error);
            }
        });
}

namespace {
struct SshConfigSection {
    QStringList hosts;
    QHash<QString, QString> options;
};

bool matchesSshHost(const QStringList &patterns, const QString &alias) {
    bool matched = false;
    for (auto pattern : patterns) {
        const bool exclude = pattern.startsWith('!');
        if (exclude) pattern.remove(0, 1);
        bool matches = pattern.compare(alias, Qt::CaseInsensitive) == 0 || pattern == "*";
        if (!matches && (pattern.contains('*') || pattern.contains('?'))) {
            auto regex = QRegularExpression::escape(pattern);
            regex.replace("\\*", ".*").replace("\\?", ".");
            matches = QRegularExpression("^" + regex + "$", QRegularExpression::CaseInsensitiveOption).match(alias).hasMatch();
        }
        if (!matches) continue;
        if (exclude) return false;
        matched = true;
    }
    return matched;
}

QString expandOpenSshIncludes(const QByteArray &data, const QString &baseDir, QStringList &issues,
                                int depth, int &filesUsed, qint64 &bytesUsed, QSet<QString> &visited) {
    static const QRegularExpression directive(R"(^\s*([a-zA-Z]+)\s*=?\s*(.*)$)");
    static const QRegularExpression token(R"cfg("([^"\r\n]*)"|([^\s#"]+)|(#.*))cfg");
    constexpr int maxIncludeDepth = 4;
    constexpr int maxIncludedFiles = 64;
    constexpr qint64 maxTotalBytes = 2 * 1024 * 1024;
    QStringList outLines;
    const QString effectiveBase = baseDir.isEmpty() ? QDir::home().filePath(".ssh") : baseDir;
    for (const auto &line : QString::fromUtf8(data).split('\n')) {
        const auto match = directive.match(line);
        if (match.hasMatch() && match.captured(1).compare("include", Qt::CaseInsensitive) == 0) {
            if (depth >= maxIncludeDepth) {
                issues << "OpenSSH Include 嵌套层级超过上限，已忽略深层引用。";
                continue;
            }
            QStringList patterns;
            auto words = token.globalMatch(match.captured(2));
            while (words.hasNext()) {
                const auto word = words.next();
                if (!word.captured(3).isEmpty()) break;
                patterns.append(word.capturedStart(1) >= 0 ? word.captured(1) : word.captured(2));
            }
            for (auto pattern : patterns) {
                if (pattern.startsWith("~/")) pattern.replace(0, 1, QDir::homePath());
                QFileInfo patInfo(pattern);
                const QString fullPat = patInfo.isAbsolute() ? pattern : QDir(effectiveBase).filePath(pattern);
                const QFileInfo resolved(fullPat);
                QDir dir = resolved.dir();
                const QString nameFilter = resolved.fileName();
                QFileInfoList entries;
                if (nameFilter.contains('*') || nameFilter.contains('?')) {
                    if (dir.exists())
                        entries = dir.entryInfoList({nameFilter}, QDir::Files | QDir::Readable, QDir::Name);
                } else if (resolved.isFile() && resolved.isReadable()) {
                    entries.append(resolved);
                }
                for (const auto &entry : entries) {
                    const QString canonical = entry.canonicalFilePath();
                    if (canonical.isEmpty() || visited.contains(canonical)) continue;
                    if (filesUsed >= maxIncludedFiles) {
                        issues << "OpenSSH Include 文件数量超过上限（64），部分配置未展开。";
                        break;
                    }
                    QFile incFile(canonical);
                    if (!incFile.open(QIODevice::ReadOnly)) {
                        issues << quesail::trText(QString("无法读取 OpenSSH Include 文件：%1")).arg(entry.fileName());
                        continue;
                    }
                    const qint64 sz = incFile.size();
                    if (sz > 256 * 1024 || bytesUsed + sz > maxTotalBytes) {
                        issues << quesail::trText(QString("OpenSSH Include 文件过大，已跳过：%1")).arg(entry.fileName());
                        continue;
                    }
                    visited.insert(canonical);
                    ++filesUsed;
                    bytesUsed += sz;
                    outLines << expandOpenSshIncludes(incFile.readAll(), entry.absolutePath(), issues,
                                                      depth + 1, filesUsed, bytesUsed, visited);
                }
            }
            continue;
        }
        outLines << line;
    }
    return outLines.join('\n');
}

WorkspaceProfiles readOpenSshProfiles(const QByteArray &data, const QString &baseDir, QStringList &issues) {
    static const QRegularExpression directive(R"(^\s*([a-zA-Z]+)\s*=?\s*(.*)$)");
    static const QRegularExpression token(R"cfg("([^"\r\n]*)"|([^\s#"]+)|(#.*))cfg");
    int filesUsed = 0;
    qint64 bytesUsed = data.size();
    QSet<QString> visited;
    const QString expanded = expandOpenSshIncludes(data, baseDir, issues, 0, filesUsed, bytesUsed, visited);
    QVector<SshConfigSection> sections{{{"*"}, {}}};
    QStringList aliases;
    bool matchedSection = true;
    bool conditional = false;
    for (const auto &line : expanded.split('\n')) {
        const auto match = directive.match(line);
        if (!match.hasMatch()) continue;
        const auto key = match.captured(1).toLower();
        QStringList values;
        auto words = token.globalMatch(match.captured(2));
        while (words.hasNext()) {
            const auto word = words.next();
            if (!word.captured(3).isEmpty()) break;
            values.append(word.capturedStart(1) >= 0 ? word.captured(1) : word.captured(2));
        }
        if (key == "match") { conditional = true; matchedSection = false; continue; }
        if (key == "host") {
            matchedSection = true;
            sections.append({values, {}});
            for (const auto &alias : values)
                if (!alias.startsWith('!') && !alias.contains('*') && !alias.contains('?') && !aliases.contains(alias, Qt::CaseInsensitive))
                    aliases.append(alias);
            if (aliases.size() > 1024 || sections.size() > 2048) {
                issues << "此文件的 Host 条目过多，请拆分后导入。";
                return {};
            }
            continue;
        }
        if (matchedSection && !values.isEmpty() && !sections.last().options.contains(key))
            sections.last().options.insert(key, values.first());
    }
    if (conditional) issues << "Match 条件段需要手工核对，导入预览仅使用常规 Host 配置。";
    WorkspaceProfiles result;
    QHash<QString, QString> routes;
    for (const auto &alias : aliases) {
        QHash<QString, QString> values;
        for (const auto &section : sections)
            if (matchesSshHost(section.hosts, alias))
                for (auto option = section.options.cbegin(); option != section.options.cend(); ++option)
                    if (!values.contains(option.key())) values.insert(option.key(), option.value());
        if (values.contains("proxycommand") && values.value("proxycommand") != "none") {
            issues << quesail::trText(QStringLiteral("%1 使用 ProxyCommand，请手工配置。")).arg(alias);
            continue;
        }
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Ssh;
        profile.name = alias;
        profile.id = QUuid::createUuid().toString(QUuid::Id128);
        profile.ssh.enabled = true;
        auto host = values.value("hostname", alias);
        profile.host = profile.ssh.host = host.replace("%h", alias);
        if (profile.host.startsWith('[') && profile.host.endsWith(']'))
            profile.host = profile.ssh.host = profile.host.mid(1, profile.host.size() - 2);
        profile.user = profile.ssh.user = values.value("user", qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME")));
        bool portOk = false;
        profile.port = profile.ssh.port = values.value("port", "22").toInt(&portOk);
        if (profile.host.isEmpty() || profile.host.contains('%') || profile.user.isEmpty() || !portOk ||
            profile.port < 1 || profile.port > 65535) {
            issues << quesail::trText(QStringLiteral("%1 的地址、用户或端口需要手工配置。")).arg(alias);
            continue;
        }
        profile.tls = false;
        profile.ssh.authentication = SshAuthentication::Agent;
        auto path = values.value("identityfile");
        if (path.startsWith("~/")) path.replace(0, 1, QDir::homePath());
        if (!path.isEmpty() && path != "none") {
            path.replace("%d", QDir::homePath()).replace("%n", alias).replace("%h", profile.host)
                .replace("%r", profile.user).replace("%p", QString::number(profile.port));
            if (QFileInfo(path).isAbsolute() && QFileInfo(path).isReadable() && QFileInfo(path).isFile()) {
                profile.ssh.keyFile = path;
                profile.ssh.authentication = SshAuthentication::PublicKey;
            } else issues << quesail::trText(QStringLiteral("%1 的私钥文件不可用，导入设置为 SSH Agent。")).arg(alias);
        }
        const auto route = values.value("proxyjump");
        if (!route.isEmpty() && route != "none") routes.insert(profile.id, route);
        result.connections.append(std::move(profile));
    }
    for (int index = 0; index < result.connections.size(); ++index) {
        const auto route = routes.value(result.connections.at(index).id);
        if (route.isEmpty()) continue;
        const auto destinations = route.split(',');
        auto target = result.connections.at(index);
        QSet<QString> endpoints{target.ssh.host.toCaseFolded() + ':' + QString::number(target.port)};
        bool valid = destinations.size() <= maxSshJumpHosts;
        QVector<ConnectionProfile> newHops;
        for (const auto &destination : destinations) {
            if (!valid) break;
            const auto uri = QUrl(destination.startsWith("ssh://") ? destination : "ssh://" + destination, QUrl::StrictMode);
            const auto entry = std::find_if(result.connections.cbegin(), result.connections.cend(), [&](const auto &p) {
                return p.name.compare(uri.host(), Qt::CaseInsensitive) == 0;
            });
            if (!uri.isValid() || uri.host().isEmpty() || !uri.password().isEmpty() || !uri.path().isEmpty()) { valid = false; break; }
            ConnectionProfile hop;
            if (entry != result.connections.cend()) hop = *entry;
            else {
                hop.driver = DatabaseKind::Ssh;
                hop.name = destination;
                hop.host = hop.ssh.host = uri.host();
                hop.user = hop.ssh.user = target.user;
                hop.port = hop.ssh.port = 22;
                hop.ssh.enabled = true;
                hop.ssh.authentication = SshAuthentication::Agent;
                hop.tls = false;
            }
            if (!uri.userName().isEmpty()) hop.user = hop.ssh.user = uri.userName();
            hop.port = hop.ssh.port = uri.port(hop.port);
            const auto endpoint = hop.ssh.host.toCaseFolded() + ':' + QString::number(hop.port);
            if (hop.port < 1 || hop.port > 65535 || endpoints.contains(endpoint)) { valid = false; break; }
            endpoints.insert(endpoint);
            if (entry == result.connections.cend() || entry->user != hop.user || entry->port != hop.port) {
                hop.id = QUuid::createUuid().toString(QUuid::Id128);
                hop.name = destination;
                hop.ssh.jumpIds.clear();
                newHops.append(hop);
            }
            target.ssh.jumpIds << hop.id;
        }
        if (!valid) {
            issues << quesail::trText(QStringLiteral("%1 的 ProxyJump 链路无效，请手工配置。")).arg(target.name);
            // Keep a missing reference if another imported entry used this alias as a hop.
            result.connections[index].ssh.jumpIds = QStringList{QStringLiteral("invalid")};
            continue;
        }
        result.connections[index] = std::move(target);
        result.connections += newHops;
    }
    // An invalid route must never turn into a direct connection during import.
    result.connections.erase(std::remove_if(result.connections.begin(), result.connections.end(), [](const auto &profile) {
        return profile.ssh.jumpIds == QStringList{QStringLiteral("invalid")};
    }), result.connections.end());
    return result;
}
}

quesail::WorkspaceProfiles parseOpenSshConfigData(const QByteArray &data, const QString &baseDir, QStringList &issues) {
    return readOpenSshProfiles(data, baseDir, issues);
}

void ConnectionController::importOpenSshConfig() {
    const QString sshConfig = QDir::home().filePath(QStringLiteral(".ssh/config"));
    const QString initialPath = (QFileInfo(sshConfig).isFile() &&
                                 quesail::ui::isAccessibleDirectory(QFileInfo(sshConfig).absolutePath()))
                                    ? sshConfig
                                    : quesail::ui::defaultOpenDirectory(owner_, QDir::home().filePath(QStringLiteral(".ssh")));
    const auto path = quesail::ui::chooseOpenFile(owner_, "导入 OpenSSH 配置", initialPath, {}, true);
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024) {
        quesail::ui::MessageDialog::warning(owner_, "无法导入 SSH 配置", "请选择可读取且小于 256 KiB 的配置文件。");
        return;
    }
    QStringList issues;
    auto imported = readOpenSshProfiles(file.readAll(), QFileInfo(path).absolutePath(), issues);
    if (imported.connections.isEmpty()) {
        quesail::ui::MessageDialog::information(owner_, "导入 SSH 配置", issues.isEmpty() ? "没有可导入的 Host 条目。" : issues.join('\n'));
        return;
    }
    const auto groups = workspace_.groups();
    auto updated = mergeConnectionArchive({profiles_, groups}, std::move(imported), storePath_);
    const auto count = updated.connections.size() - profiles_.size();
    quesail::ui::Dialog preview(owner_);
    preview.setObjectName("openSshImportPreview");
    preview.setWindowTitle("预览 OpenSSH 导入");
    preview.resize(580, 480);
    auto *layout = new QVBoxLayout(&preview);
    layout->addWidget(new QLabel(quesail::trText(QString("将新增 %1 个 SSH 连接。同名连接会添加编号。")).arg(count), &preview));
    auto *list = new QListWidget(&preview);
    for (qsizetype index = profiles_.size(); index < updated.connections.size(); ++index) {
        const auto &entry = updated.connections.at(index);
        new QListWidgetItem(QString("%1   %2@%3:%4   %5")
            .arg(entry.name, entry.user, entry.host).arg(entry.port)
            .arg(entry.ssh.jumpIds.isEmpty() ? QStringLiteral("直连") : quesail::trText(QString("%1 层跳板")).arg(entry.ssh.jumpIds.size())), list);
    }
    for (const auto &issue : issues) new QListWidgetItem(issue, list);
    layout->addWidget(list, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &preview);
    buttons->button(QDialogButtonBox::Ok)->setText("导入连接");
    connect(buttons, &QDialogButtonBox::accepted, &preview, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &preview, &QDialog::reject);
    layout->addWidget(buttons);
    if (preview.exec() != QDialog::Accepted) return;
    try {
        store_.saveWorkspace(updated);
        profiles_ = std::move(updated.connections);
        emit connectionsImported(std::move(updated.groups));
        emit statusChanged(quesail::trText(QString("已导入 %1 个 SSH 连接")).arg(count));
    } catch (const std::exception &error) {
        quesail::ui::MessageDialog::warning(owner_, "导入 SSH 配置失败", QString::fromUtf8(error.what()));
    }
}

void ConnectionController::importConnections() {
    if (archiveBusy_) {
        emit statusChanged(QStringLiteral("正在处理连接备份，请稍候"));
        return;
    }
    const auto path = QFileDialog::getOpenFileName(owner_, "导入连接", quesail::ui::defaultOpenDirectory(owner_),
                                                   "Quesail 连接 (*.json *.ndconn)");
    if (path.isEmpty()) return;
    try {
        const auto bytes = readConnectionArchiveFile(path);
        QString password;
        if (connectionArchiveIsEncrypted(bytes)) {
            bool accepted = false;
            password = QInputDialog::getText(owner_, "解锁连接备份", "备份口令", QLineEdit::Password,
                                             {}, &accepted);
            if (!accepted) return;
        }
        archiveBusy_ = true;
        const auto progress = showArchiveProgress(owner_, QStringLiteral("正在读取连接备份…"));
        runDatabaseJob(
            this,
            [bytes, password]() {
                return decodeConnectionArchive(bytes, password);
            },
            [this, progress](std::optional<WorkspaceProfiles> imported, const QString& error) {
                archiveBusy_ = false;
                if (progress) progress->close();
                if (!imported) {
                    quesail::ui::MessageDialog::warning(owner_, "导入连接失败", error);
                    return;
                }
                const auto count = imported->connections.size();
                if (!count && imported->groups.isEmpty()) {
                    emit statusChanged("备份中没有连接或分组");
                    return;
                }
                try {
                    auto updated = mergeConnectionArchive({profiles_, workspace_.groups()},
                                                          std::move(*imported), storePath_);
                    store_.saveWorkspace(updated);
                    profiles_ = std::move(updated.connections);
                    emit connectionsImported(std::move(updated.groups));
                    emit statusChanged(quesail::trText(QString("已导入 %1 个连接")).arg(count));
                } catch (const std::exception& saveError) {
                    quesail::ui::MessageDialog::warning(owner_, "导入连接失败", QString::fromUtf8(saveError.what()));
                }
            });
    } catch (const std::exception& error) {
        archiveBusy_ = false;
        quesail::ui::MessageDialog::warning(owner_, "导入连接失败", QString::fromUtf8(error.what()));
    }
}

void ConnectionController::importThirdPartyConnections() {
    const WorkspaceProfiles existing{profiles_, workspace_.groups()};
    ThirdPartyImportDialog dialog(existing, owner_);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto plan = dialog.selectedPlan();
    int selectedCount = 0;
    for (const auto &item : plan.items)
        if (item.selected)
            ++selectedCount;
    if (selectedCount == 0) {
        emit statusChanged(QStringLiteral("未选择可导入的连接"));
        return;
    }
    try {
        auto updated = applyThirdPartyImport(existing, plan, dialog.conflictPolicy());
        store_.saveWorkspace(updated);
        profiles_ = std::move(updated.connections);
        emit connectionsImported(std::move(updated.groups));
        emit statusChanged(quesail::trText(QStringLiteral("已从第三方客户端导入 %1 个连接")).arg(selectedCount));
    } catch (const std::exception &error) {
        quesail::ui::MessageDialog::warning(owner_, QStringLiteral("导入第三方连接失败"),
                                            QString::fromUtf8(error.what()));
    }
}
