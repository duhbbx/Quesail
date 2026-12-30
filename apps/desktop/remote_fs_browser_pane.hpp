// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QWidget>

class QLabel;
class QTableWidget;

namespace quesail::ui {

class PushButton;
class Select;
class SingleLineStatusLabel;
class TextInput;

class RemoteFsBrowserPane final : public QWidget {
    Q_OBJECT
public:
    explicit RemoteFsBrowserPane(const quesail::ConnectionProfile &profile,
                                 QWidget *parent = nullptr);
    void refreshCurrent();

private:
    enum class Protocol { Smb, WebHdfs, Ftp, Sftp };

    struct DisplayEntry {
        QString name;
        QString fullPath;
        bool isDirectory = false;
        qint64 sizeBytes = 0;
        QString permissions;
        QString ownerOrReplica;
        QString modifiedText;
    };

    void setupUi();
    void loadSmbSharesAsync();
    void loadDirectoryAsync(const QString &path);
    void populateEntries(const QVector<DisplayEntry> &entries, const QString &path);
    void goParentDirectory();
    void uploadFile();
    void downloadSelected();
    void createDirectory();
    void renameSelected();
    void deleteSelected();
    bool selectedEntry(QString *fullPathOut, QString *nameOut, bool *isDirOut) const;
    QString currentShare() const;
    QString normalizedPath(const QString &rawPath) const;
    QString parentPathOf(const QString &path) const;
    void setBusy(bool busy, const QString &statusText = {});
    void updateStatus(const QString &text, const QString &tone = {});

    quesail::ConnectionProfile profile_;
    Protocol protocol_ = Protocol::Ftp;
    QString currentPath_;
    bool smbSharesLoaded_ = false;
    bool busy_ = false;

    QLabel *protocolBadge_ = nullptr;
    Select *shareSelect_ = nullptr;
    TextInput *pathEdit_ = nullptr;
    PushButton *upBtn_ = nullptr;
    PushButton *refreshBtn_ = nullptr;
    PushButton *uploadBtn_ = nullptr;
    PushButton *downloadBtn_ = nullptr;
    PushButton *mkdirBtn_ = nullptr;
    PushButton *renameBtn_ = nullptr;
    PushButton *deleteBtn_ = nullptr;
    QTableWidget *table_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
};

} // namespace quesail::ui
