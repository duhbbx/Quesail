// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "ssh_pane_advanced_ops.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/i18n.hpp"
#include "sftp_enhanced_dialogs.hpp"
#include "ssh_terminal.hpp"
#include "ssh_terminal_extras.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryFile>
#include <QThread>
#include <QVBoxLayout>
#include <stdexcept>

namespace quesail::ui {
namespace {

QString joinRemotePath(const QString &dir, const QString &fileName) {
    const QString cleaned = dir.trimmed().isEmpty() ? QStringLiteral("/") : dir.trimmed();
    return cleaned.endsWith(QLatin1Char('/')) ? cleaned + fileName : cleaned + QLatin1Char('/') + fileName;
}

class CrossServerWorker final : public QObject {
    Q_OBJECT
public:
    CrossServerWorker(ConnectionProfile sourceProfile,
                      QString sourcePath,
                      ConnectionProfile targetProfile,
                      QString targetPath,
                      Cancellation cancel)
        : sourceProfile_(std::move(sourceProfile)),
          sourcePath_(std::move(sourcePath)),
          targetProfile_(std::move(targetProfile)),
          targetPath_(std::move(targetPath)),
          cancel_(std::move(cancel)) {}

public slots:
    void run() {
        try {
            emit stageChanged(QStringLiteral("正在连接源服务器"));
            auto source = openSshSession(sourceProfile_, cancel_);
            if (cancel_ && cancel_->load()) {
                emit finished(false, QStringLiteral("传输已取消"));
                return;
            }
            emit stageChanged(QStringLiteral("正在连接目标服务器"));
            auto target = openSshSession(targetProfile_, cancel_);
            if (cancel_ && cancel_->load()) {
                emit finished(false, QStringLiteral("传输已取消"));
                return;
            }
            CrossServerSftpDialog::transferBetweenSessions(
                *source, *target, sourcePath_, targetPath_, cancel_,
                [this](qint64 bytes) { emit progressChanged(bytes); },
                [this](const QString &stage) { emit stageChanged(stage); });
            emit finished(true, quesail::trText(QStringLiteral("已传输到 %1")).arg(targetPath_));
        } catch (const std::exception &ex) {
            const bool cancelled = cancel_ && cancel_->load();
            emit finished(false, cancelled ? QStringLiteral("传输已取消") : QString::fromUtf8(ex.what()));
        }
    }

signals:
    void stageChanged(const QString &stage);
    void progressChanged(qint64 bytes);
    void finished(bool ok, const QString &message);

private:
    ConnectionProfile sourceProfile_;
    QString sourcePath_;
    ConnectionProfile targetProfile_;
    QString targetPath_;
    Cancellation cancel_;
};

} // namespace

std::optional<RemoteCompletionProbe> detectRemoteCompletionCommand(const QString &inputLine) {
    const QString line = inputLine;
    const QString trimmedLeft = line.trimmed();
    if (trimmedLeft.isEmpty())
        return std::nullopt;

    const bool trailingSpace = line.endsWith(QLatin1Char(' ')) || line.endsWith(QLatin1Char('\t'));
    const QStringList tokens = trimmedLeft.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (tokens.size() < 2)
        return std::nullopt;

    QString prefix;
    int cmdTokenCount = int(tokens.size());
    if (!trailingSpace && tokens.size() >= 3) {
        prefix = tokens.last();
        cmdTokenCount = int(tokens.size()) - 1;
    } else if (!trailingSpace && tokens.size() == 2) {
        return std::nullopt;
    }

    if (cmdTokenCount < 2)
        return std::nullopt;

    const QString cmd = tokens.at(0);
    const QString sub = tokens.at(1);

    if (cmd == QLatin1String("git") &&
        (sub == QLatin1String("checkout") || sub == QLatin1String("merge") || sub == QLatin1String("switch"))) {
        return RemoteCompletionProbe{
            QStringLiteral("git branch --format='%(refname:short)'"),
            prefix,
            QStringLiteral("git-branch"),
        };
    }

    if (cmd == QLatin1String("docker") &&
        (sub == QLatin1String("logs") || sub == QLatin1String("exec") ||
         sub == QLatin1String("restart") || sub == QLatin1String("stop"))) {
        return RemoteCompletionProbe{
            QStringLiteral("docker ps --format '{{.Names}}'"),
            prefix,
            QStringLiteral("docker-container"),
        };
    }

    if (cmd == QLatin1String("systemctl") &&
        (sub == QLatin1String("status") || sub == QLatin1String("restart") || sub == QLatin1String("stop"))) {
        return RemoteCompletionProbe{
            QStringLiteral("systemctl list-units --type=service --no-legend"),
            prefix,
            QStringLiteral("systemctl-service"),
        };
    }

    return std::nullopt;
}

QStringList parseRemoteCompletionOutput(const QString &kind,
                                        const QString &stdoutText,
                                        const QString &prefix,
                                        int maxItems) {
    QStringList out;
    QSet<QString> seen;
    const QStringList lines = stdoutText.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &rawLine : lines) {
        QString candidate = rawLine.trimmed();
        if (candidate.isEmpty())
            continue;
        if (kind == QLatin1String("systemctl-service")) {
            const QStringList cols = candidate.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
            if (cols.isEmpty())
                continue;
            candidate = cols.at(0);
            if (candidate == QLatin1String("●") && cols.size() > 1)
                candidate = cols.at(1);
        }
        if (!prefix.isEmpty() && !candidate.startsWith(prefix, Qt::CaseInsensitive))
            continue;
        if (seen.contains(candidate))
            continue;
        seen.insert(candidate);
        out.append(candidate);
        if (out.size() >= qMax(1, maxItems))
            break;
    }
    return out;
}

void showRemoteCompletionPopup(QWidget *anchor,
                               const QStringList &items,
                               const std::function<void(const QString &chosen)> &onPicked) {
    if (!anchor || items.isEmpty())
        return;
    auto *menu = new QMenu(anchor);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    for (const QString &item : items) {
        QAction *action = menu->addAction(item);
        QObject::connect(action, &QAction::triggered, anchor, [onPicked, item] {
            if (onPicked)
                onPicked(item);
        });
    }
    menu->popup(anchor->mapToGlobal(QPoint(0, qMin(anchor->height(), 28))));
}

qint64 copyBounded64K(QIODevice &in,
                      QIODevice &out,
                      const Cancellation &cancel,
                      const SftpProgress &progress) {
    QByteArray buffer;
    buffer.resize(kCrossServerSftpChunkBytes);
    qint64 total = 0;
    while (!in.atEnd()) {
        if (cancel && cancel->load())
            throw std::runtime_error("传输已取消");
        const qint64 n = in.read(buffer.data(), buffer.size());
        if (n < 0)
            throw std::runtime_error("读取数据流失败");
        if (n == 0)
            break;
        qint64 written = 0;
        while (written < n) {
            const qint64 w = out.write(buffer.constData() + written, n - written);
            if (w <= 0)
                throw std::runtime_error("写入数据流失败");
            written += w;
        }
        total += n;
        if (progress)
            progress(total);
    }
    return total;
}

void showSshShellIntegrationDialog(QWidget *parent) {
    Dialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("SFTP 跟随终端"));
    dialog.resize(660, 340);
    auto *layout = new QVBoxLayout(&dialog);
    auto *description = new QLabel(
        QStringLiteral("启用「跟随终端目录」。如果远程 Shell 未发送 OSC 7，可在当前 Bash 或 Zsh 中运行以下脚本。脚本需要 Python 3，只对本次会话生效。"),
        &dialog);
    description->setObjectName(QStringLiteral("sftpShellIntegrationHelp"));
    description->setWordWrap(true);
    layout->addWidget(description);
    auto *script = new MultiLineInput(&dialog);
    script->setReadOnly(true);
    script->setPlainText(sshOsc7ShellIntegrationScript());
    layout->addWidget(script, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto *copy = buttons->addButton(QStringLiteral("复制脚本"), QDialogButtonBox::ActionRole);
    QObject::connect(copy, &QPushButton::clicked, script, [script] {
        QApplication::clipboard()->setText(script->toPlainText());
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

QString promptSftpItemName(QWidget *owner, const QString &title, const QString &initial) {
    bool accepted = false;
    const QString name = QInputDialog::getText(owner, title, QStringLiteral("名称"), QLineEdit::Normal, initial, &accepted);
    if (!accepted)
        return {};
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..") ||
        name.contains(QLatin1Char('/')) || name.contains(QChar(0))) {
        QMessageBox::warning(owner, title, QStringLiteral("请输入单个文件或目录名称。"));
        return {};
    }
    return name;
}

bool confirmSshOperation(QWidget *owner, const QString &title, const QString &details) {
    QMessageBox confirmation(QMessageBox::Question, title, details,
                             QMessageBox::Ok | QMessageBox::Cancel, owner);
    confirmation.setTextFormat(Qt::PlainText);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    return confirmation.exec() == QMessageBox::Ok;
}

bool isReadableUtf8Text(const QByteArray &data) {
    return !data.contains('\0') && QString::fromUtf8(data).toUtf8() == data;
}

bool showSftpConflictForDraft(QWidget *owner,
                              const QString &title,
                              const QString &localPath,
                              const QByteArray &baseContent,
                              const QByteArray &remoteContent) {
    QFile draft(localPath);
    const QByteArray local = draft.open(QIODevice::ReadOnly) ? draft.read(2 * 1024 * 1024) : QByteArray{};
    return showSftpEditConflictDialog(owner, title, baseContent, remoteContent, local);
}

void showSftpSyncWorkflowDialog(QWidget *owner,
                                const QString &localDir,
                                const QString &remoteDir,
                                const QVector<SftpSyncFileEntry> &remoteEntries,
                                const std::function<void(const QVector<SftpSyncItem> &)> &onExecute) {
    const auto localEntries = scanLocalDirectoryForSync(localDir);
    auto run = [onExecute](const QVector<SftpSyncItem> &selected, SftpSyncDirection) {
        if (onExecute)
            onExecute(selected);
    };
    SftpSyncDialog(localDir, remoteDir, localEntries, remoteEntries, run, owner).exec();
}

SshTerminalZmodemBridge::SshTerminalZmodemBridge(SshTerminal *terminal,
                                                 std::function<void(const QByteArray &)> sendRaw,
                                                 std::function<void(const QString &)> notify,
                                                 QObject *parent)
    : QObject(parent ? parent : terminal),
      terminal_(terminal),
      sendRaw_(std::move(sendRaw)),
      notify_(std::move(notify)) {}

SshTerminalZmodemBridge::~SshTerminalZmodemBridge() {
    cancel();
}

bool SshTerminalZmodemBridge::isActive() const {
    return session_ && !session_->isFinished();
}

void SshTerminalZmodemBridge::cancel() {
    if (session_ && !session_->isFinished())
        session_->abort();
    if (terminal_)
        terminal_->setZmodemActive(false);
    outputFile_.reset();
    session_.reset();
}

void SshTerminalZmodemBridge::finishSession(const QString &message) {
    if (outputFile_) {
        outputFile_->close();
        outputFile_.reset();
    }
    if (terminal_)
        terminal_->setZmodemActive(false);
    session_.reset();
    if (notify_ && !message.isEmpty())
        notify_(message);
}

void SshTerminalZmodemBridge::handleTrigger(ZmodemTrigger trigger, const QByteArray &initialBytes) {
    if (!terminal_ || isActive())
        return;

    if (trigger == ZmodemTrigger::ReceiveFromRemote) {
        const QString targetDir = QFileDialog::getExistingDirectory(
            terminal_, QStringLiteral("选择 ZMODEM 保存目录"), defaultOpenDirectory(terminal_));
        if (targetDir.isEmpty()) {
            if (sendRaw_)
                sendRaw_(zmodemAbortSequence());
            if (notify_)
                notify_(QStringLiteral("已取消 ZMODEM 接收"));
            return;
        }
        session_ = std::make_unique<SshZmodemSession>();
        session_->sendBytes = sendRaw_;
        session_->onFileStarted = [this, targetDir](const QString &fileName, qint64 expectedSize) {
            const QString safeName = QFileInfo(fileName).fileName();
            outputPath_ = QDir(targetDir).filePath(safeName.isEmpty() ? QStringLiteral("download.bin") : safeName);
            auto file = std::make_unique<QFile>(outputPath_);
            if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                if (notify_)
                    notify_(quesail::trText(QStringLiteral("无法写入 ZMODEM 文件：%1")).arg(outputPath_));
                cancel();
                return;
            }
            outputFile_ = std::move(file);
            if (notify_) {
                notify_(expectedSize >= 0
                            ? quesail::trText(QStringLiteral("正在通过 ZMODEM 接收 %1 (%2 字节)")).arg(safeName).arg(expectedSize)
                            : quesail::trText(QStringLiteral("正在通过 ZMODEM 接收 %1")).arg(safeName));
            }
        };
        session_->onFileChunk = [this](const QByteArray &chunk) {
            if (!outputFile_)
                return false;
            return outputFile_->write(chunk) == chunk.size();
        };
        session_->onFileFinished = [this](const QString &fileName, qint64 totalBytes) {
            if (outputFile_) {
                outputFile_->close();
                outputFile_.reset();
            }
            if (notify_)
                notify_(quesail::trText(QStringLiteral("ZMODEM 已接收 %1 (%2 字节)")).arg(fileName).arg(totalBytes));
        };
        session_->onProgress = [this](qint64 done, qint64 total) {
            if (!notify_)
                return;
            notify_(total > 0
                        ? quesail::trText(QStringLiteral("ZMODEM 接收进度 %1 / %2 字节")).arg(done).arg(total)
                        : quesail::trText(QStringLiteral("ZMODEM 已接收 %1 字节")).arg(done));
        };
        session_->onError = [this](const QString &err) { finishSession(err); };
        session_->onCompleted = [this] {
            finishSession(outputPath_.isEmpty()
                              ? QStringLiteral("ZMODEM 接收完成")
                              : quesail::trText(QStringLiteral("ZMODEM 接收完成：%1")).arg(outputPath_));
        };
        terminal_->setZmodemActive(true);
        session_->startReceive();
        session_->feed(initialBytes);
        return;
    }

    if (trigger == ZmodemTrigger::SendToRemote) {
        const QString filePath = QFileDialog::getOpenFileName(
            terminal_, QStringLiteral("选择 ZMODEM 发送文件"), defaultOpenDirectory(terminal_));
        if (filePath.isEmpty()) {
            if (sendRaw_)
                sendRaw_(zmodemAbortSequence());
            if (notify_)
                notify_(QStringLiteral("已取消 ZMODEM 发送"));
            return;
        }
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly) || file.size() > 64LL * 1024 * 1024) {
            if (sendRaw_)
                sendRaw_(zmodemAbortSequence());
            if (notify_)
                notify_(QStringLiteral("无法读取文件或文件超过 64 MiB"));
            return;
        }
        const QByteArray payload = file.readAll();
        session_ = std::make_unique<SshZmodemSession>();
        session_->sendBytes = sendRaw_;
        session_->onProgress = [this](qint64 done, qint64 total) {
            if (notify_)
                notify_(quesail::trText(QStringLiteral("ZMODEM 发送进度 %1 / %2 字节")).arg(done).arg(total));
        };
        session_->onError = [this](const QString &err) { finishSession(err); };
        session_->onCompleted = [this, name = QFileInfo(filePath).fileName()] {
            finishSession(quesail::trText(QStringLiteral("ZMODEM 发送完成：%1")).arg(name));
        };
        terminal_->setZmodemActive(true);
        if (!session_->startSend(QFileInfo(filePath).fileName(), payload)) {
            finishSession(session_ ? session_->lastError() : QStringLiteral("ZMODEM 发送失败"));
            return;
        }
        session_->feed(initialBytes);
    }
}

void SshTerminalZmodemBridge::handleIncomingBytes(const QByteArray &bytes) {
    if (!session_)
        return;
    session_->feed(bytes);
}

CrossServerSftpDialog::CrossServerSftpDialog(const QVector<ConnectionProfile> &profiles,
                                             const QString &defaultSourceProfileId,
                                             const QString &defaultSourcePath,
                                             QWidget *parent)
    : QDialog(parent),
      profiles_(profiles),
      defaultSourceProfileId_(defaultSourceProfileId) {
    setWindowTitle(QStringLiteral("跨服务器 SFTP 流式传输"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(560, 290);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *hint = new QLabel(
        QStringLiteral("通过本地 64 KiB 有界缓冲在两台 SSH 主机之间中继传输，无需配置服务器间 scp -3 互信。"),
        this);
    hint->setWordWrap(true);
    root->addWidget(hint);

    auto *form = new QFormLayout;
    form->setSpacing(8);
    sourceProfileSelect_ = new Select(this);
    sourcePathInput_ = new TextInput(this);
    sourcePathInput_->setPlaceholderText(QStringLiteral("/path/to/source/file"));
    sourcePathInput_->setText(defaultSourcePath);

    targetProfileSelect_ = new Select(this);
    targetDirInput_ = new TextInput(this);
    targetDirInput_->setPlaceholderText(QStringLiteral("/path/to/target/directory"));

    form->addRow(QStringLiteral("源主机"), sourceProfileSelect_);
    form->addRow(QStringLiteral("源文件路径"), sourcePathInput_);
    form->addRow(QStringLiteral("目标主机"), targetProfileSelect_);
    form->addRow(QStringLiteral("目标目录"), targetDirInput_);
    root->addLayout(form);

    progressBar_ = new QProgressBar(this);
    progressBar_->setRange(0, 0);
    progressBar_->hide();
    root->addWidget(progressBar_);

    statusLabel_ = new QLabel(this);
    statusLabel_->setWordWrap(true);
    root->addWidget(statusLabel_);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch(1);
    startButton_ = new PushButton(QStringLiteral("开始传输"), this);
    startButton_->setProperty("primary", true);
    cancelButton_ = new PushButton(QStringLiteral("取消传输"), this);
    cancelButton_->hide();
    closeButton_ = new PushButton(QStringLiteral("关闭"), this);
    buttons->addWidget(cancelButton_);
    buttons->addWidget(closeButton_);
    buttons->addWidget(startButton_);
    root->addLayout(buttons);

    populateProfiles();

    connect(startButton_, &QPushButton::clicked, this, &CrossServerSftpDialog::startTransfer);
    connect(cancelButton_, &QPushButton::clicked, this, &CrossServerSftpDialog::cancelTransfer);
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::reject);
}

CrossServerSftpDialog::~CrossServerSftpDialog() {
    cancelTransfer();
    stopWorker();
}

void CrossServerSftpDialog::populateProfiles() {
    sourceProfileSelect_->clear();
    targetProfileSelect_->clear();
    int defaultSrcIdx = 0;
    for (int i = 0; i < int(profiles_.size()); ++i) {
        const auto &p = profiles_.at(i);
        const QString label = !p.name.trimmed().isEmpty()
                                  ? p.name.trimmed()
                                  : QStringLiteral("%1@%2:%3").arg(p.ssh.user, p.ssh.host).arg(p.ssh.port);
        sourceProfileSelect_->addItem(label, i);
        targetProfileSelect_->addItem(label, i);
        if (!defaultSourceProfileId_.isEmpty() && p.id == defaultSourceProfileId_)
            defaultSrcIdx = i;
    }
    if (!profiles_.isEmpty()) {
        sourceProfileSelect_->setCurrentIndex(defaultSrcIdx);
        targetProfileSelect_->setCurrentIndex(profiles_.size() > 1 ? (defaultSrcIdx == 0 ? 1 : 0) : 0);
    }
    startButton_->setEnabled(!profiles_.isEmpty());
}

void CrossServerSftpDialog::transferBetweenSessions(SshSession &source,
                                                    SshSession &target,
                                                    const QString &sourcePath,
                                                    const QString &targetPath,
                                                    const Cancellation &cancel,
                                                    const SftpProgress &progress,
                                                    const std::function<void(const QString &stage)> &stageCallback) {
    QTemporaryFile relay(QDir::temp().filePath(QStringLiteral("quesail-xserver-XXXXXX")));
    relay.setAutoRemove(true);
    if (!relay.open())
        throw std::runtime_error("无法创建本地临时中继文件");
    const QString localRelay = relay.fileName();
    relay.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    relay.close();

    if (stageCallback)
        stageCallback(QStringLiteral("正在从源服务器拉取数据"));
    source.download(sourcePath, localRelay, cancel, progress, true);
    if (cancel && cancel->load())
        throw std::runtime_error("传输已取消");

    if (stageCallback)
        stageCallback(QStringLiteral("正在向目标服务器写入数据"));
    target.upload(localRelay, targetPath, cancel, progress);
}

void CrossServerSftpDialog::startTransfer() {
    if (running_ || profiles_.isEmpty())
        return;
    const int srcIdx = sourceProfileSelect_->currentData().toInt();
    const int dstIdx = targetProfileSelect_->currentData().toInt();
    if (srcIdx < 0 || srcIdx >= int(profiles_.size()) || dstIdx < 0 || dstIdx >= int(profiles_.size()))
        return;
    const QString srcPath = sourcePathInput_->text().trimmed();
    const QString dstDir = targetDirInput_->text().trimmed();
    if (srcPath.isEmpty() || dstDir.isEmpty()) {
        statusLabel_->setText(QStringLiteral("请填写源文件路径和目标目录"));
        return;
    }
    const QString fileName = QFileInfo(srcPath).fileName();
    if (fileName.isEmpty() || fileName == QLatin1String(".") || fileName == QLatin1String("..")) {
        statusLabel_->setText(QStringLiteral("源文件路径无效"));
        return;
    }

    const QString dstPath = joinRemotePath(dstDir, fileName);
    cancel_ = cancellation();
    running_ = true;
    startButton_->setEnabled(false);
    closeButton_->setEnabled(false);
    cancelButton_->show();
    progressBar_->show();
    statusLabel_->setText(QStringLiteral("正在准备跨服务器传输"));

    workerThread_ = new QThread(this);
    auto *worker = new CrossServerWorker(profiles_.at(srcIdx), srcPath, profiles_.at(dstIdx), dstPath, cancel_);
    worker->moveToThread(workerThread_);
    connect(workerThread_, &QThread::started, worker, &CrossServerWorker::run);
    connect(workerThread_, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &CrossServerWorker::stageChanged, this, [this](const QString &stage) {
        statusLabel_->setText(stage);
    });
    connect(worker, &CrossServerWorker::progressChanged, this, [this](qint64 bytes) {
        statusLabel_->setText(quesail::trText(QStringLiteral("已传输 %1 字节")).arg(bytes));
    });
    connect(worker, &CrossServerWorker::finished, this, [this](bool ok, const QString &message) {
        running_ = false;
        progressBar_->hide();
        cancelButton_->hide();
        startButton_->setEnabled(true);
        closeButton_->setEnabled(true);
        statusLabel_->setText(ok ? quesail::trText(QStringLiteral("传输完成：%1")).arg(message) : message);
        stopWorker();
    });
    workerThread_->start();
}

void CrossServerSftpDialog::cancelTransfer() {
    if (cancel_)
        cancel_->store(true);
}

void CrossServerSftpDialog::stopWorker() {
    if (!workerThread_)
        return;
    workerThread_->quit();
    workerThread_->wait(2000);
    workerThread_->deleteLater();
    workerThread_ = nullptr;
}

} // namespace quesail::ui

#include "ssh_pane_advanced_ops.moc"
