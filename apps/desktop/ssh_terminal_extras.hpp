// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/sftp_sync_ops.hpp"
#include "quesail/ssh_session.hpp"
#include "ssh_command_guard.hpp"

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QHBoxLayout;
class QLabel;
class QTreeWidget;

namespace quesail::ui {

QVector<SftpSyncFileEntry> scanLocalDirectoryForSync(const QString &localDir, int maxEntries = 5000);
void executeSftpSyncPlan(SshSession &session,
                         const QString &localRoot,
                         const QString &remoteRoot,
                         const QVector<SftpSyncItem> &items,
                         const Cancellation &cancel,
                         const SftpProgress &progress = {});
QString sshOsc7ShellIntegrationScript();
QString formatTelemetryRate(double bytesPerSec);
bool confirmSshGuardedCommandDialog(QWidget *parent,
                                    const SshGuardEvaluation &eval,
                                    const QString &command,
                                    bool isProd,
                                    QString *noticeOut = nullptr);

class SshBroadcastBar final : public QWidget {
    Q_OBJECT
public:
    explicit SshBroadcastBar(QWidget *parent = nullptr);

    void setSessions(const QVector<QPair<QString, QString>> &sessions);
    void setHasProductionTarget(bool hasProd);
    bool isSyncInputEnabled() const;
    void setSyncInputEnabled(bool enabled);
    QStringList selectedTargetIds() const;
    void triggerBroadcast(const QString &command);

signals:
    void syncInputToggled(bool enabled);
    void broadcastCommandRequested(const QString &command, const QStringList &targetIds);

private:
    void applyTheme();
    void rebuildTargetCheckboxes();
    void updateAllToggleState();

    QVector<QPair<QString, QString>> sessions_;
    QVector<CheckBox *> targetBoxes_;
    bool hasProd_ = false;
    bool applyingTheme_ = false;

    CheckBox *syncToggle_ = nullptr;
    CheckBox *allToggle_ = nullptr;
    QWidget *targetsHost_ = nullptr;
    QHBoxLayout *targetsLayout_ = nullptr;
    TextInput *commandInput_ = nullptr;
    Button *sendBtn_ = nullptr;
    QLabel *safetyHint_ = nullptr;
};

class SshSnippetsDrawer final : public QWidget {
    Q_OBJECT
public:
    explicit SshSnippetsDrawer(QWidget *parent = nullptr);

    void setStorePath(const QString &storePath);
    void reload();
    void setSnippets(const QVector<SshSnippetEntry> &entries);
    QVector<SshSnippetEntry> snippets() const { return entries_; }
    void setFilterText(const QString &text);
    void upsertSnippet(const SshSnippetEntry &entry);
    void deleteSnippetById(const QString &id);
    int visibleSnippetCount() const;

signals:
    void commandRequested(const QString &command);

private:
    void applyTheme();
    void rebuildTree();
    void editSelected(bool createNew);
    SshSnippetEntry currentEntry(bool *ok) const;

    QString storePath_;
    QVector<SshSnippetEntry> entries_;
    bool applyingTheme_ = false;

    TextInput *searchInput_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    Button *sendBtn_ = nullptr;
    Button *editBtn_ = nullptr;
    Button *deleteBtn_ = nullptr;
};

class SshTelemetryStatusBar final : public QWidget {
    Q_OBJECT
public:
    explicit SshTelemetryStatusBar(QWidget *parent = nullptr);

    void updateSnapshot(const ServerTelemetrySnapshot &snapshot);
    void setOffline(const QString &message = {});
    void clear();

    bool isCpuHigh() const { return cpuHigh_; }
    bool isMemHigh() const { return memHigh_; }
    bool isDiskHigh() const { return diskHigh_; }
    QString cpuText() const;
    QString memText() const;
    QString diskText() const;
    QString loadText() const;
    QString netText() const;

private:
    void applyTheme();
    void updateMetricStyles();

    bool hasSnapshot_ = false;
    bool cpuHigh_ = false;
    bool memHigh_ = false;
    bool diskHigh_ = false;
    bool applyingTheme_ = false;
    ServerTelemetrySnapshot lastSnapshot_;

    QLabel *cpuLabel_ = nullptr;
    QLabel *memLabel_ = nullptr;
    QLabel *diskLabel_ = nullptr;
    QLabel *loadLabel_ = nullptr;
    QLabel *netLabel_ = nullptr;
};

} // namespace quesail::ui
