// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sftp_sync_ops.hpp"
#include "quesail/ssh_session.hpp"
#include "quesail/types.hpp"
#include "../../src/core/ssh_zmodem.hpp"

#include <QDialog>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>
#include <optional>

class QIODevice;
class QLabel;
class QProgressBar;
class QThread;
class QWidget;
class SshTerminal;

namespace quesail::ui {

class Button;
class PushButton;
class Select;
class TextInput;

inline constexpr int kCrossServerSftpChunkBytes = 64 * 1024;

struct RemoteCompletionProbe {
    QString command;
    QString prefix;
    QString kind; // "git-branch" | "docker-container" | "systemctl-service"
};

/// Parses the current shell input line and returns a bounded remote completion probe if supported.
std::optional<RemoteCompletionProbe> detectRemoteCompletionCommand(const QString &inputLine);

/// Parses probe stdout into deduplicated, prefix-filtered completion candidates.
QStringList parseRemoteCompletionOutput(const QString &kind,
                                        const QString &stdoutText,
                                        const QString &prefix,
                                        int maxItems = 100);

/// Shows a themed popup completion list near `anchor`.
void showRemoteCompletionPopup(QWidget *anchor,
                               const QStringList &items,
                               const std::function<void(const QString &chosen)> &onPicked);

/// Copies bytes between devices using a bounded 64 KiB buffer with cancellation and progress.
qint64 copyBounded64K(QIODevice &in,
                      QIODevice &out,
                      const Cancellation &cancel,
                      const SftpProgress &progress = {});

/// Shows the OSC 7 shell integration help dialog (extracted from ssh_pane.cpp).
void showSshShellIntegrationDialog(QWidget *parent);

/// Prompts for a single safe file or directory name (extracted from ssh_pane.cpp).
QString promptSftpItemName(QWidget *owner, const QString &title, const QString &initial = {});

/// Prompts for confirmation before executing an SSH/SFTP operation (extracted from ssh_pane.cpp).
bool confirmSshOperation(QWidget *owner, const QString &title, const QString &details);

/// Checks whether a buffer is valid UTF-8 text without embedded NUL bytes (extracted from ssh_pane.cpp).
bool isReadableUtf8Text(const QByteArray &data);

/// Opens the SFTP edit conflict dialog by reading the local draft file (extracted from ssh_pane.cpp).
bool showSftpConflictForDraft(QWidget *owner,
                              const QString &title,
                              const QString &localPath,
                              const QByteArray &baseContent,
                              const QByteArray &remoteContent);

/// Runs the SFTP directory sync dialog for the given local/remote directories.
void showSftpSyncWorkflowDialog(QWidget *owner,
                                const QString &localDir,
                                const QString &remoteDir,
                                const QVector<SftpSyncFileEntry> &remoteEntries,
                                const std::function<void(const QVector<SftpSyncItem> &)> &onExecute);

/// Handles ZMODEM session lifecycle attached to an SshTerminal.
class SshTerminalZmodemBridge final : public QObject {
    Q_OBJECT
public:
    explicit SshTerminalZmodemBridge(SshTerminal *terminal,
                                     std::function<void(const QByteArray &)> sendRaw,
                                     std::function<void(const QString &)> notify,
                                     QObject *parent = nullptr);
    ~SshTerminalZmodemBridge() override;

    bool isActive() const;
    void cancel();
    void handleTrigger(ZmodemTrigger trigger, const QByteArray &initialBytes);
    void handleIncomingBytes(const QByteArray &bytes);

private:
    void finishSession(const QString &message);

    SshTerminal *terminal_ = nullptr;
    std::function<void(const QByteArray &)> sendRaw_;
    std::function<void(const QString &)> notify_;
    std::unique_ptr<SshZmodemSession> session_;
    std::unique_ptr<QIODevice> outputFile_;
    QString outputPath_;
};

/// Dialog that streams a file from one SSH profile to another using a private 64 KiB relay (no `scp -3`).
class CrossServerSftpDialog final : public QDialog {
    Q_OBJECT
public:
    using ProfileListProvider = std::function<QVector<ConnectionProfile>()>;

    explicit CrossServerSftpDialog(const QVector<ConnectionProfile> &profiles,
                                   const QString &defaultSourceProfileId = {},
                                   const QString &defaultSourcePath = {},
                                   QWidget *parent = nullptr);
    ~CrossServerSftpDialog() override;

    static void transferBetweenSessions(SshSession &source,
                                        SshSession &target,
                                        const QString &sourcePath,
                                        const QString &targetPath,
                                        const Cancellation &cancel,
                                        const SftpProgress &progress = {},
                                        const std::function<void(const QString &stage)> &stageCallback = {});

private:
    void populateProfiles();
    void startTransfer();
    void cancelTransfer();
    void stopWorker();

    QVector<ConnectionProfile> profiles_;
    QString defaultSourceProfileId_;

    Select *sourceProfileSelect_ = nullptr;
    TextInput *sourcePathInput_ = nullptr;
    Select *targetProfileSelect_ = nullptr;
    TextInput *targetDirInput_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    PushButton *startButton_ = nullptr;
    PushButton *cancelButton_ = nullptr;
    PushButton *closeButton_ = nullptr;

    QThread *workerThread_ = nullptr;
    Cancellation cancel_;
    bool running_ = false;
};

} // namespace quesail::ui
