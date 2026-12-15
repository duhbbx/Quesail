#include "ssh_key_dialog.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "database_action_form.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/ssh_session.hpp"
#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

namespace {
using namespace quesail::ui;
using Icon = QuickActionIcon;
constexpr auto entriesKey = "ssh/localKeyFiles";

QString fingerprint(const QString &path) {
    const QString resolved = quesail::expandLocalPath(path);
    if (!QFileInfo(resolved).isFile()) return {};
    QFile key(resolved + ".pub");
    if (!key.open(QIODevice::ReadOnly) || key.size() > 16384) return {};
    return quesail::sshPublicKeyFingerprint(key.read(16385));
}

bool looksLikePrivateKeyFile(const QString &path) {
    const QString resolved = quesail::expandLocalPath(path);
    const QFileInfo info(resolved);
    if (!info.isFile() || !info.isReadable() || info.size() <= 0 || info.size() > 1024 * 1024)
        return false;
    QFile file(resolved);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = file.read(128);
    return head.contains("-----BEGIN ") && head.contains("PRIVATE KEY-----");
}

bool shouldSkipSshDirectoryEntry(const QString &fileName) {
    if (fileName.endsWith(QLatin1String(".pub"), Qt::CaseInsensitive) ||
        fileName.endsWith(QLatin1String(".bak"), Qt::CaseInsensitive))
        return true;
    return fileName.startsWith(QLatin1String("known_hosts"), Qt::CaseInsensitive) ||
        fileName.startsWith(QLatin1String("config"), Qt::CaseInsensitive) ||
        fileName.startsWith(QLatin1String("authorized_keys"), Qt::CaseInsensitive) ||
        fileName.compare(QLatin1String("environment"), Qt::CaseInsensitive) == 0 ||
        fileName.compare(QLatin1String("rc"), Qt::CaseInsensitive) == 0;
}

class KeyDialog final : public Dialog {
public:
    KeyDialog(QWidget *parent, QString current, const QString &action)
        : Dialog(parent), current_(std::move(current)) {
        setWindowTitle("SSH 密钥管理");
        setObjectName("sshKeyManager");
        resize(700, 490);
        auto *layout = databaseActionForm::layout(*this, "SSH 密钥管理", "管理本机 OpenSSH 私钥、公钥指纹与钥匙串密码", "key-round");
        auto *panel = databaseActionForm::panel(layout, "databaseActionPanel", 1);
        auto *search = new TextInput;
        search->setProperty("databaseActionInput", true);
        search->setPlaceholderText("按文件名、路径或 SHA256 指纹查找");
        search->setAccessibleName("查找 SSH 密钥");
        panel->addWidget(search);
        keys_ = new QListWidget;
        keys_->setObjectName("sshLocalKeys");
        keys_->setAlternatingRowColors(true);
        keys_->setSpacing(3);
        panel->addWidget(keys_, 1);
        detail_ = databaseActionForm::message({});
        panel->addWidget(detail_);
        auto *tools = new QHBoxLayout;
        quesail::ui::compactToolbarRow(tools, 0, 0, 0);
        generate_ = add(tools, "生成 Ed25519", "sshGenerateKey", Icon::Add, [this] { generate(); });
        add(tools, "导入已有密钥", "sshImportKey", Icon::Import, [this] {
            const auto path = quesail::ui::chooseOpenFile(
                this, "选择已有私钥", QDir::home().filePath(".ssh"), {}, true);
            if (!path.isEmpty()) registerKey(path);
        });
        copy_ = add(tools, "复制公钥指纹", "sshCopyFingerprint", Icon::Copy, [this] {
            QApplication::clipboard()->setText(fingerprint(selected()));
        });
        tools->addStretch();
        panel->addLayout(tools);
        feedback_ = databaseActionForm::message({});
        layout->addWidget(feedback_);
        auto *footer = databaseActionForm::footerBar(layout);
#ifdef Q_OS_MACOS
        keychain_ = add(footer, "保存到钥匙串", "sshRememberKeyPassphrase", Icon::Key, [this] {
            bool accepted = false;
            auto phrase = QInputDialog::getText(this, "保存私钥密码",
                 "输入此私钥的解锁密码。", QLineEdit::Password, {}, &accepted);
            if (accepted && !phrase.isEmpty()) updateKeychain(std::move(phrase));
        });
        forget_ = add(footer, "清除钥匙串密码", "sshForgetKeyPassphrase", Icon::Remove, [this] {
            if (MessageDialog::question(this, "清除私钥密码", "从钥匙串移除此密钥的已存密码？",
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) updateKeychain({});
        });
#endif
        footer->addStretch();
        choose_ = add(footer, action.isEmpty() ? QStringLiteral("使用此密钥") : action,
                      "sshChooseKey", Icon::Check, [this] { if (!selected().isEmpty()) accept(); });
        choose_->setProperty("primary", true);
        add(footer, "关闭", "sshCloseKeyManager", Icon::Close, [this] { reject(); });
        connect(search, &QLineEdit::textChanged, this, [this](const QString &query) {
            for (int row = 0; row < keys_->count(); ++row)
                keys_->item(row)->setHidden(!keys_->item(row)->toolTip().contains(query, Qt::CaseInsensitive));
            updateActions();
        });
        connect(keys_, &QListWidget::currentItemChanged, this, [this] { updateActions(); });
        connect(keys_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) {
            if (!selected().isEmpty()) accept();
        });
        reload(current_);
    }

    QString selected() const {
        const auto *item = keys_->currentItem();
        return item && !item->isHidden() ? item->data(Qt::UserRole).toString() : QString{};
    }

private:
    Button *add(QHBoxLayout *row, const QString &name, const QString &objectName, Icon icon,
                const std::function<void()> &callback) {
        auto *button = new Button(name, objectName, icon);
        row->addWidget(button);
        connect(button, &Button::clicked, this, callback);
        return button;
    }

    void reload(const QString &path) {
        const QString expandedTarget = quesail::expandLocalPath(path);
        const QString canonicalTarget = QFileInfo(expandedTarget).canonicalFilePath();
        QStringList candidates;
        const QString expandedCurrent = quesail::expandLocalPath(current_);
        if (!expandedCurrent.isEmpty())
            candidates << expandedCurrent;
        candidates << QSettings().value(entriesKey).toStringList();
        candidates << discoverSshPrivateKeys(QDir::home().filePath(".ssh"));

        QSet<QString> seen;
        keys_->clear();
        for (const auto &rawEntry : std::as_const(candidates)) {
            const QString expanded = quesail::expandLocalPath(rawEntry);
            const QString canonical = QFileInfo(expanded).canonicalFilePath();
            if (canonical.isEmpty() || seen.contains(canonical))
                continue;
            const auto id = fingerprint(canonical);
            if (id.isEmpty() && !looksLikePrivateKeyFile(canonical))
                continue;
            seen.insert(canonical);
            const auto shortName = QFileInfo(canonical).fileName();
            const QString subtitle = !id.isEmpty() ? id : quesail::trText(QStringLiteral("未检测到同名 .pub 公钥"));
            auto *item = new QListWidgetItem(shortName + "\n" + subtitle, keys_);
            item->setToolTip(canonical + '\n' + subtitle);
            item->setData(Qt::UserRole, canonical);
            if (canonical == canonicalTarget || canonical == expandedTarget)
                keys_->setCurrentItem(item);
        }
        if (!keys_->currentItem()) keys_->setCurrentRow(0);
        updateActions();
        if (keys_->count() == 0) feedback_->setText("生成新密钥，或导入本机 OpenSSH / PEM 私钥文件。");
    }

    void updateActions() {
        const auto key = selected();
        detail_->setText(key);
        choose_->setEnabled(!key.isEmpty());
        copy_->setEnabled(!key.isEmpty() && !fingerprint(key).isEmpty());
#ifdef Q_OS_MACOS
        keychain_->setEnabled(!key.isEmpty() && !keychainBusy_);
        forget_->setEnabled(!keychainBusy_ && quesail::hasSshKeychainPassphrase(key));
#endif
    }

    void registerKey(const QString &path) {
        const auto canonical = QFileInfo(quesail::expandLocalPath(path)).canonicalFilePath();
        if (canonical.isEmpty() || (fingerprint(canonical).isEmpty() && !looksLikePrivateKeyFile(canonical))) {
            feedback_->setText("请选择有效的 OpenSSH / PEM 私钥文件。");
            return;
        }
        QSettings settings;
        auto entries = settings.value(entriesKey).toStringList();
        entries.removeAll(canonical);
        entries.prepend(canonical);
        settings.setValue(entriesKey, entries);
        feedback_->setText("密钥已加入本机列表。");
        reload(canonical);
    }

    void generate() {
        const auto binary = QStandardPaths::findExecutable("ssh-keygen");
        if (binary.isEmpty()) {
            feedback_->setText("请安装 OpenSSH 客户端，或导入已有密钥。");
            return;
        }
        if (MessageDialog::question(this, "生成 Ed25519 密钥",
                "生成一对本机密钥，私钥存于 Quesail 的私有目录。此方式生成的私钥未设口令。继续？",
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        const auto root = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("ssh-keys");
        if (!QDir().mkpath(root) || QFileInfo(root).isSymLink() ||
            !QFile::setPermissions(root, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) {
            feedback_->setText("无法创建私有密钥目录。");
            return;
        }
        auto temporary = std::make_shared<QTemporaryDir>(QDir(root).filePath("ed25519-XXXXXX"));
        if (!temporary->isValid()) { feedback_->setText("无法创建密钥子目录。"); return; }
        const auto path = temporary->filePath("id_ed25519");
        auto *process = new QProcess(this);
        generate_->setEnabled(false);
        feedback_->setText("正在生成 Ed25519 密钥…");
        connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            feedback_->setText("无法启动 ssh-keygen。");
            generate_->setEnabled(true);
            process->deleteLater();
        });
        connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, path, temporary, process](int code, QProcess::ExitStatus status) {
            generate_->setEnabled(true);
            if (code == 0 && status == QProcess::NormalExit && !fingerprint(path).isEmpty() &&
                QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
                temporary->setAutoRemove(false);
                registerKey(path);
            } else feedback_->setText("未能生成密钥，请检查本机目录权限和 OpenSSH 安装。");
            process->deleteLater();
        });
        process->start(binary, {"-q", "-t", "ed25519", "-C", "Quesail", "-N", QString{}, "-f", path});
        process->closeWriteChannel();
    }

#ifdef Q_OS_MACOS
    void updateKeychain(QString phrase) {
        const auto path = quesail::expandLocalPath(selected());
        if (path.isEmpty()) return;
        auto result = std::make_shared<QString>();
        const auto saving = !phrase.isEmpty();
        auto *thread = QThread::create([path, phrase = std::move(phrase), result] () mutable {
            try { quesail::setSshKeychainPassphrase(path, phrase); }
            catch (const std::exception &e) { *result = QString::fromUtf8(e.what()); }
            catch (...) { *result = quesail::trText(QStringLiteral("未知内部异常")); }
            phrase.fill(QChar(0));
        });
        keychainBusy_ = true;
        updateActions();
        connect(thread, &QThread::finished, this, [this, result, saving] {
            keychainBusy_ = false;
            feedback_->setText(result->isEmpty() ? (saving ? "私钥密码已保存到钥匙串。" : "已移除钥匙串密码。") : *result);
            updateActions();
        });
        connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();
    }
    Button *keychain_ = nullptr, *forget_ = nullptr;
    bool keychainBusy_ = false;
#endif
    QString current_;
    QListWidget *keys_;
    QLabel *detail_, *feedback_;
    Button *generate_, *choose_, *copy_;
};
}

QStringList discoverSshPrivateKeys(const QString &sshDirectory) {
    const QString resolvedDir = quesail::expandLocalPath(sshDirectory);
    if (resolvedDir.isEmpty())
        return {};
    const QDir dir(resolvedDir);
    if (!dir.exists())
        return {};

    QSet<QString> seen;
    QStringList discovered;
    const auto tryAdd = [&](const QFileInfo &info) {
        if (discovered.size() >= 32 || !info.isFile() || !info.isReadable())
            return;
        if (shouldSkipSshDirectoryEntry(info.fileName()))
            return;
        const QString canonical = info.canonicalFilePath();
        if (canonical.isEmpty() || seen.contains(canonical))
            return;
        if (fingerprint(canonical).isEmpty() && !looksLikePrivateKeyFile(canonical))
            return;
        seen.insert(canonical);
        discovered.append(canonical);
    };

    const QStringList preferredNames{
        QStringLiteral("id_ed25519"),
        QStringLiteral("id_ed25519_sk"),
        QStringLiteral("id_ecdsa"),
        QStringLiteral("id_ecdsa_sk"),
        QStringLiteral("id_rsa"),
        QStringLiteral("id_dsa"),
    };
    for (const auto &name : preferredNames)
        tryAdd(QFileInfo(dir.filePath(name)));

    const auto entries = dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::Readable, QDir::Name);
    for (const auto &entry : entries)
        tryAdd(entry);
    return discovered;
}

QString chooseSshKey(QWidget *parent, const QString &current, const QString &action) {
    KeyDialog dialog(parent, current, action);
    return dialog.exec() == QDialog::Accepted ? dialog.selected() : QString{};
}
