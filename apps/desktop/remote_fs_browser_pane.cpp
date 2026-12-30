// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "remote_fs_browser_pane.hpp"

#include "components.hpp"
#include "../src/core/object_storage_extended.hpp"
#include "quesail/i18n.hpp"
#include "quesail/object_storage.hpp"
#include "quesail/smb_client.hpp"
#include "quesail/sftp_storage_client.hpp"
#include "quesail/webhdfs_ftp_extended.hpp"

#include <QDateTime>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kRoleFullPath = Qt::UserRole;
constexpr int kRoleIsDir = Qt::UserRole + 1;
constexpr int kRoleName = Qt::UserRole + 2;

QString formatByteSize(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0)
        return QStringLiteral("%1 KB").arg(kb, 0, 'f', 1);
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QStringLiteral("%1 MB").arg(mb, 0, 'f', 1);
    const double gb = mb / 1024.0;
    return QStringLiteral("%1 GB").arg(gb, 0, 'f', 2);
}

template <typename Fn>
void runOnWorkerThread(Fn &&fn) {
    QThread *thread = QThread::create([task = std::forward<Fn>(fn)]() mutable {
        try {
            task();
        } catch (...) {
        }
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

} // namespace

RemoteFsBrowserPane::RemoteFsBrowserPane(const quesail::ConnectionProfile &profile,
                                         QWidget *parent)
    : QWidget(parent), profile_(profile) {
    if (profile_.driver == quesail::DatabaseKind::Smb) {
        protocol_ = Protocol::Smb;
        const auto spec = quesail::smbConnectionSpecFromProfile(profile_);
        currentPath_ = spec.path;
    } else if (profile_.driver == quesail::DatabaseKind::WebHdfs) {
        protocol_ = Protocol::WebHdfs;
        currentPath_ = normalizedPath(profile_.database);
    } else if (profile_.driver == quesail::DatabaseKind::Sftp) {
        protocol_ = Protocol::Sftp;
        const auto spec = quesail::sftpStorageSpecFromProfile(profile_);
        currentPath_ = normalizedPath(spec.rootPath);
    } else {
        protocol_ = Protocol::Ftp;
        currentPath_ = normalizedPath(profile_.database);
    }

    setupUi();

    if (!profile_.host.trimmed().isEmpty()) {
        QPointer<RemoteFsBrowserPane> self(this);
        QTimer::singleShot(0, this, [self] {
            if (!self)
                return;
            self->refreshCurrent();
        });
    } else {
        updateStatus(quesail::trText(QStringLiteral("请先配置远程主机地址")));
    }
}

void RemoteFsBrowserPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top bar: protocol badge, optional SMB share selector, path bar, navigation
    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(6);

    QString badgeText;
    if (protocol_ == Protocol::Smb) {
        badgeText = QStringLiteral("SMB / CIFS");
    } else if (protocol_ == Protocol::WebHdfs) {
        badgeText = QStringLiteral("WebHDFS");
    } else if (protocol_ == Protocol::Sftp) {
        badgeText = QStringLiteral("SFTP");
    } else {
        badgeText = profile_.tls ? QStringLiteral("FTPS") : QStringLiteral("FTP");
    }
    protocolBadge_ = makeBadgeLabel(badgeText, QStringLiteral("default"), this);
    protocolBadge_->setProperty("i18nSkip", true);
    topBar->addWidget(protocolBadge_);

    shareSelect_ = new Select(this);
    shareSelect_->setMinimumWidth(140);
    shareSelect_->setProperty("i18nSkip", true);
    if (protocol_ == Protocol::Smb) {
        const auto spec = quesail::smbConnectionSpecFromProfile(profile_);
        if (!spec.share.isEmpty())
            shareSelect_->addItem(spec.share);
    }
    topBar->addWidget(shareSelect_);
    if (protocol_ != Protocol::Smb)
        shareSelect_->hide();

    pathEdit_ = new TextInput(this);
    pathEdit_->setProperty("i18nSkip", true);
    pathEdit_->setPlaceholderText(protocol_ == Protocol::Smb
                                    ? quesail::trText(QStringLiteral("共享内相对路径"))
                                    : QStringLiteral("/"));
    pathEdit_->setText(currentPath_);
    topBar->addWidget(pathEdit_, 1);

    upBtn_ = new PushButton(quesail::trText(QStringLiteral("上级")), this);
    refreshBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    topBar->addWidget(upBtn_);
    topBar->addWidget(refreshBtn_);
    root->addLayout(topBar);

    // Action bar (no trailing ellipsis)
    auto *actionBar = new QHBoxLayout;
    actionBar->setSpacing(6);
    uploadBtn_ = new PushButton(quesail::trText(QStringLiteral("上传文件")), this);
    downloadBtn_ = new PushButton(quesail::trText(QStringLiteral("下载文件")), this);
    mkdirBtn_ = new PushButton(quesail::trText(QStringLiteral("新建目录")), this);
    renameBtn_ = new PushButton(quesail::trText(QStringLiteral("重命名")), this);
    deleteBtn_ = new PushButton(quesail::trText(QStringLiteral("删除")), this);
    actionBar->addWidget(uploadBtn_);
    actionBar->addWidget(downloadBtn_);
    actionBar->addWidget(mkdirBtn_);
    actionBar->addWidget(renameBtn_);
    actionBar->addWidget(deleteBtn_);
    actionBar->addStretch();
    root->addLayout(actionBar);

    // File listing table (no widget per cell)
    table_ = new QTableWidget(0, 6, this);
    table_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("权限/属性")),
        quesail::trText(QStringLiteral("属主/副本")),
        quesail::trText(QStringLiteral("修改时间"))
    });
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    root->addWidget(table_, 1);

    // Status bar
    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setProperty("i18nSkip", true);
    statusLabel_->setText(quesail::trText(QStringLiteral("就绪")));
    root->addWidget(statusLabel_);

    // Wire signals
    connect(pathEdit_, &QLineEdit::returnPressed, this, [this] {
        loadDirectoryAsync(normalizedPath(pathEdit_->text()));
    });
    connect(upBtn_, &QPushButton::clicked, this, &RemoteFsBrowserPane::goParentDirectory);
    connect(refreshBtn_, &QPushButton::clicked, this, &RemoteFsBrowserPane::refreshCurrent);
    connect(uploadBtn_, &QPushButton::clicked, this, &RemoteFsBrowserPane::uploadFile);
    connect(downloadBtn_, &QPushButton::clicked, this, &RemoteFsBrowserPane::downloadSelected);
    connect(mkdirBtn_, &QPushButton::clicked, this, &RemoteFsBrowserPane::createDirectory);
    connect(renameBtn_, &QPushButton::clicked, this, &RemoteFsBrowserPane::renameSelected);
    connect(deleteBtn_, &QPushButton::clicked, this, &RemoteFsBrowserPane::deleteSelected);

    connect(shareSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (protocol_ != Protocol::Smb || idx < 0 || !smbSharesLoaded_)
            return;
        currentPath_.clear();
        pathEdit_->setText(currentPath_);
        loadDirectoryAsync(currentPath_);
    });

    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row < 0)
            return;
        auto *item = table_->item(row, 0);
        if (!item)
            return;
        const bool isDir = item->data(kRoleIsDir).toBool();
        const QString fullPath = item->data(kRoleFullPath).toString();
        if (isDir) {
            loadDirectoryAsync(fullPath);
        } else {
            downloadSelected();
        }
    });
}

void RemoteFsBrowserPane::refreshCurrent() {
    if (busy_)
        return;
    if (protocol_ == Protocol::Smb && !smbSharesLoaded_) {
        loadSmbSharesAsync();
        return;
    }
    loadDirectoryAsync(normalizedPath(pathEdit_->text()));
}

void RemoteFsBrowserPane::loadSmbSharesAsync() {
    const auto spec = quesail::smbConnectionSpecFromProfile(profile_);
    setBusy(true, quesail::trText(QStringLiteral("正在读取 SMB 共享列表")));
    QPointer<RemoteFsBrowserPane> self(this);
    runOnWorkerThread([self, spec] {
        QString err;
        const auto shares = quesail::listSmbShares(spec, &err);
        QMetaObject::invokeMethod(self, [self, spec, shares, err] {
            if (!self)
                return;
            self->smbSharesLoaded_ = true;
            const QString previous = self->currentShare().isEmpty() ? spec.share : self->currentShare();
            self->shareSelect_->blockSignals(true);
            self->shareSelect_->clear();
            int selectIdx = -1;
            for (const auto &sh : shares) {
                if (sh.type.compare(QStringLiteral("IPC"), Qt::CaseInsensitive) == 0)
                    continue;
                if (sh.name == previous)
                    selectIdx = self->shareSelect_->count();
                self->shareSelect_->addItem(sh.name);
            }
            if (self->shareSelect_->count() == 0 && !previous.isEmpty()) {
                self->shareSelect_->addItem(previous);
                selectIdx = 0;
            }
            if (selectIdx >= 0)
                self->shareSelect_->setCurrentIndex(selectIdx);
            self->shareSelect_->blockSignals(false);

            if (!err.isEmpty() && self->shareSelect_->count() == 0) {
                self->setBusy(false);
                self->updateStatus(err, QStringLiteral("error"));
                return;
            }
            if (self->shareSelect_->count() == 0) {
                self->setBusy(false);
                self->updateStatus(quesail::trText(QStringLiteral("未发现可用共享目录")));
                return;
            }
            self->loadDirectoryAsync(self->normalizedPath(self->pathEdit_->text()));
        }, Qt::QueuedConnection);
    });
}

void RemoteFsBrowserPane::loadDirectoryAsync(const QString &path) {
    const QString targetPath = normalizedPath(path);
    const Protocol proto = protocol_;
    const auto profileCopy = profile_;
    const QString share = currentShare();

    setBusy(true, quesail::trText(QStringLiteral("正在加载目录：%1")).arg(
                      targetPath.isEmpty() ? QStringLiteral("/") : targetPath));
    QPointer<RemoteFsBrowserPane> self(this);
    runOnWorkerThread([self, proto, profileCopy, share, targetPath] {
        QVector<DisplayEntry> items;
        QString err;

        if (proto == Protocol::Smb) {
            auto spec = quesail::smbConnectionSpecFromProfile(profileCopy);
            if (!share.isEmpty())
                spec.share = share;
            const auto entries = quesail::listSmbDirectory(spec, targetPath, &err);
            items.reserve(int(entries.size()));
            for (const auto &e : entries) {
                DisplayEntry de;
                de.name = e.name;
                de.fullPath = e.fullPath;
                de.isDirectory = e.isDirectory;
                de.sizeBytes = e.sizeBytes;
                de.permissions = e.attributes;
                de.ownerOrReplica = QStringLiteral("-");
                de.modifiedText = e.modifiedText;
                items.append(de);
            }
        } else if (proto == Protocol::WebHdfs) {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto entries = quesail::listWebHdfsDirectory(osProf, targetPath, &err);
            items.reserve(int(entries.size()));
            for (const auto &e : entries) {
                DisplayEntry de;
                de.name = e.pathSuffix;
                de.fullPath = e.fullPath;
                de.isDirectory = e.isDirectory;
                de.sizeBytes = e.length;
                de.permissions = e.permission;
                de.ownerOrReplica = e.isDirectory
                    ? (e.owner.isEmpty() ? QStringLiteral("-") : e.owner + QLatin1Char(':') + e.group)
                    : QStringLiteral("%1:%2 (x%3)").arg(e.owner, e.group).arg(e.replication);
                if (e.modificationTimeMs > 0) {
                    de.modifiedText = QDateTime::fromMSecsSinceEpoch(e.modificationTimeMs, Qt::UTC)
                                          .toLocalTime()
                                          .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                }
                items.append(de);
            }
        } else if (proto == Protocol::Sftp) {
            const auto spec = quesail::sftpStorageSpecFromProfile(profileCopy);
            const auto entries = quesail::listSftpStorageDirectory(spec, targetPath, &err);
            items.reserve(int(entries.size()));
            for (const auto &e : entries) {
                DisplayEntry de;
                de.name = e.name;
                de.fullPath = e.fullPath;
                de.isDirectory = e.isDirectory;
                de.sizeBytes = e.sizeBytes;
                de.permissions = e.permissions;
                de.ownerOrReplica = e.owner.isEmpty() ? QStringLiteral("-") : e.owner;
                de.modifiedText = e.modifiedText;
                items.append(de);
            }
        } else {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto entries = quesail::listFtpDirectory(osProf, targetPath, &err);
            items.reserve(int(entries.size()));
            for (const auto &e : entries) {
                DisplayEntry de;
                de.name = e.displayName;
                de.fullPath = e.key;
                de.isDirectory = e.folder;
                de.sizeBytes = e.size;
                de.permissions = e.storageClass.isEmpty() ? QStringLiteral("-") : e.storageClass;
                de.ownerOrReplica = QStringLiteral("-");
                de.modifiedText = e.lastModified;
                items.append(de);
            }
        }

        QMetaObject::invokeMethod(self, [self, targetPath, items, err] {
            if (!self)
                return;
            self->setBusy(false);
            if (!err.isEmpty()) {
                self->updateStatus(err, QStringLiteral("error"));
                return;
            }
            self->populateEntries(items, targetPath);
        }, Qt::QueuedConnection);
    });
}

void RemoteFsBrowserPane::populateEntries(const QVector<DisplayEntry> &entries, const QString &path) {
    currentPath_ = path;
    pathEdit_->setText(path);

    table_->setRowCount(int(entries.size()));
    const QString dirLabel = quesail::trText(QStringLiteral("目录"));
    const QString fileLabel = quesail::trText(QStringLiteral("文件"));

    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        auto *nameItem = new QTableWidgetItem(e.name);
        nameItem->setData(kRoleFullPath, e.fullPath);
        nameItem->setData(kRoleIsDir, e.isDirectory);
        nameItem->setData(kRoleName, e.name);

        auto *typeItem = new QTableWidgetItem(e.isDirectory ? dirLabel : fileLabel);
        auto *sizeItem = new QTableWidgetItem(e.isDirectory ? QStringLiteral("-") : formatByteSize(e.sizeBytes));
        sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto *permItem = new QTableWidgetItem(e.permissions.isEmpty() ? QStringLiteral("-") : e.permissions);
        auto *ownerItem = new QTableWidgetItem(e.ownerOrReplica.isEmpty() ? QStringLiteral("-") : e.ownerOrReplica);
        auto *modItem = new QTableWidgetItem(e.modifiedText);

        table_->setItem(r, 0, nameItem);
        table_->setItem(r, 1, typeItem);
        table_->setItem(r, 2, sizeItem);
        table_->setItem(r, 3, permItem);
        table_->setItem(r, 4, ownerItem);
        table_->setItem(r, 5, modItem);
    }

    updateStatus(quesail::trText(QStringLiteral("共 %1 项")).arg(int(entries.size())));
}

void RemoteFsBrowserPane::goParentDirectory() {
    loadDirectoryAsync(parentPathOf(currentPath_));
}

void RemoteFsBrowserPane::uploadFile() {
    const QString localPath = QFileDialog::getOpenFileName(
        this, quesail::trText(QStringLiteral("选择要上传的文件")));
    if (localPath.isEmpty())
        return;
    const QString fileName = QFileInfo(localPath).fileName();
    QString remotePath;
    if (protocol_ == Protocol::Smb) {
        remotePath = currentPath_.isEmpty()
            ? quesail::sanitizeSmbPath(fileName)
            : quesail::sanitizeSmbPath(currentPath_ + QLatin1Char('/') + fileName);
    } else {
        QString base = normalizedPath(currentPath_);
        if (!base.endsWith(QLatin1Char('/')))
            base.append(QLatin1Char('/'));
        remotePath = base + fileName;
    }

    const Protocol proto = protocol_;
    const auto profileCopy = profile_;
    const QString share = currentShare();
    setBusy(true, quesail::trText(QStringLiteral("正在上传：%1")).arg(fileName));
    QPointer<RemoteFsBrowserPane> self(this);
    runOnWorkerThread([self, proto, profileCopy, share, localPath, remotePath] {
        bool ok = false;
        QString msg, err;
        if (proto == Protocol::Smb) {
            auto spec = quesail::smbConnectionSpecFromProfile(profileCopy);
            if (!share.isEmpty())
                spec.share = share;
            const auto r = quesail::uploadSmbFile(spec, localPath, remotePath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::WebHdfs) {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto r = quesail::webHdfsUpload(osProf, localPath, remotePath, true);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::Sftp) {
            const auto spec = quesail::sftpStorageSpecFromProfile(profileCopy);
            const auto r = quesail::uploadSftpStorageFile(spec, localPath, remotePath);
            ok = r.ok; msg = r.message; err = r.error;
        } else {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto r = quesail::ftpUploadFile(osProf, localPath, remotePath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        }
        QMetaObject::invokeMethod(self, [self, ok, msg, err] {
            if (!self)
                return;
            self->setBusy(false);
            if (!ok) {
                self->updateStatus(err, QStringLiteral("error"));
                return;
            }
            self->updateStatus(msg, QStringLiteral("success"));
            self->loadDirectoryAsync(self->currentPath_);
        }, Qt::QueuedConnection);
    });
}

void RemoteFsBrowserPane::downloadSelected() {
    QString remotePath, name;
    bool isDir = false;
    if (!selectedEntry(&remotePath, &name, &isDir)) {
        updateStatus(quesail::trText(QStringLiteral("请先选择要下载的文件")));
        return;
    }
    if (isDir) {
        updateStatus(quesail::trText(QStringLiteral("暂不支持直接下载目录")));
        return;
    }
    const QString localPath = QFileDialog::getSaveFileName(
        this, quesail::trText(QStringLiteral("保存文件")), name);
    if (localPath.isEmpty())
        return;

    const Protocol proto = protocol_;
    const auto profileCopy = profile_;
    const QString share = currentShare();
    setBusy(true, quesail::trText(QStringLiteral("正在下载：%1")).arg(name));
    QPointer<RemoteFsBrowserPane> self(this);
    runOnWorkerThread([self, proto, profileCopy, share, remotePath, localPath] {
        bool ok = false;
        QString msg, err;
        if (proto == Protocol::Smb) {
            auto spec = quesail::smbConnectionSpecFromProfile(profileCopy);
            if (!share.isEmpty())
                spec.share = share;
            const auto r = quesail::downloadSmbFile(spec, remotePath, localPath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::WebHdfs) {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto r = quesail::webHdfsDownload(osProf, remotePath, localPath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::Sftp) {
            const auto spec = quesail::sftpStorageSpecFromProfile(profileCopy);
            const auto r = quesail::downloadSftpStorageFile(spec, remotePath, localPath);
            ok = r.ok; msg = r.message; err = r.error;
        } else {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto r = quesail::ftpDownloadFile(osProf, remotePath, localPath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        }
        QMetaObject::invokeMethod(self, [self, ok, msg, err] {
            if (!self)
                return;
            self->setBusy(false);
            self->updateStatus(ok ? msg : err, ok ? QStringLiteral("success") : QStringLiteral("error"));
        }, Qt::QueuedConnection);
    });
}

void RemoteFsBrowserPane::createDirectory() {
    bool accepted = false;
    const QString dirName = QInputDialog::getText(
        this,
        quesail::trText(QStringLiteral("新建目录")),
        quesail::trText(QStringLiteral("目录名称")),
        QLineEdit::Normal,
        {},
        &accepted).trimmed();
    if (!accepted || dirName.isEmpty())
        return;

    QString targetPath;
    if (protocol_ == Protocol::Smb) {
        targetPath = currentPath_.isEmpty()
            ? quesail::sanitizeSmbPath(dirName)
            : quesail::sanitizeSmbPath(currentPath_ + QLatin1Char('/') + dirName);
    } else {
        QString base = normalizedPath(currentPath_);
        if (!base.endsWith(QLatin1Char('/')))
            base.append(QLatin1Char('/'));
        targetPath = base + dirName;
    }

    const Protocol proto = protocol_;
    const auto profileCopy = profile_;
    const QString share = currentShare();
    setBusy(true, quesail::trText(QStringLiteral("正在创建目录：%1")).arg(dirName));
    QPointer<RemoteFsBrowserPane> self(this);
    runOnWorkerThread([self, proto, profileCopy, share, targetPath] {
        bool ok = false;
        QString msg, err;
        if (proto == Protocol::Smb) {
            auto spec = quesail::smbConnectionSpecFromProfile(profileCopy);
            if (!share.isEmpty())
                spec.share = share;
            const auto r = quesail::mkdirSmb(spec, targetPath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::WebHdfs) {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto r = quesail::webHdfsMkdirs(osProf, targetPath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::Sftp) {
            const auto spec = quesail::sftpStorageSpecFromProfile(profileCopy);
            const auto r = quesail::mkdirSftpStorage(spec, targetPath);
            ok = r.ok; msg = r.message; err = r.error;
        } else {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            ok = quesail::makeFtpDirectory(osProf, targetPath, &err);
            if (ok)
                msg = quesail::trText(QStringLiteral("已创建目录：%1")).arg(targetPath);
        }
        QMetaObject::invokeMethod(self, [self, ok, msg, err] {
            if (!self)
                return;
            self->setBusy(false);
            if (!ok) {
                self->updateStatus(err, QStringLiteral("error"));
                return;
            }
            self->updateStatus(msg, QStringLiteral("success"));
            self->loadDirectoryAsync(self->currentPath_);
        }, Qt::QueuedConnection);
    });
}

void RemoteFsBrowserPane::renameSelected() {
    QString oldPath, oldName;
    bool isDir = false;
    if (!selectedEntry(&oldPath, &oldName, &isDir)) {
        updateStatus(quesail::trText(QStringLiteral("请先选择要重命名的条目")));
        return;
    }
    bool accepted = false;
    const QString newName = QInputDialog::getText(
        this,
        quesail::trText(QStringLiteral("重命名")),
        quesail::trText(QStringLiteral("新名称")),
        QLineEdit::Normal,
        oldName,
        &accepted).trimmed();
    if (!accepted || newName.isEmpty() || newName == oldName)
        return;

    QString newPath;
    if (protocol_ == Protocol::Smb) {
        const QString parent = parentPathOf(oldPath);
        newPath = parent.isEmpty()
            ? quesail::sanitizeSmbPath(newName)
            : quesail::sanitizeSmbPath(parent + QLatin1Char('/') + newName);
    } else {
        QString parent = parentPathOf(oldPath);
        if (!parent.endsWith(QLatin1Char('/')))
            parent.append(QLatin1Char('/'));
        newPath = parent + newName;
    }

    const Protocol proto = protocol_;
    const auto profileCopy = profile_;
    const QString share = currentShare();
    setBusy(true, quesail::trText(QStringLiteral("正在重命名：%1")).arg(oldName));
    QPointer<RemoteFsBrowserPane> self(this);
    runOnWorkerThread([self, proto, profileCopy, share, oldPath, newPath] {
        bool ok = false;
        QString msg, err;
        if (proto == Protocol::Smb) {
            auto spec = quesail::smbConnectionSpecFromProfile(profileCopy);
            if (!share.isEmpty())
                spec.share = share;
            const auto r = quesail::renameSmbEntry(spec, oldPath, newPath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::WebHdfs) {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto r = quesail::webHdfsRename(osProf, oldPath, newPath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::Sftp) {
            const auto spec = quesail::sftpStorageSpecFromProfile(profileCopy);
            const auto r = quesail::renameSftpStorageEntry(spec, oldPath, newPath);
            ok = r.ok; msg = r.message; err = r.error;
        } else {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto r = quesail::ftpRenameEntry(osProf, oldPath, newPath);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        }
        QMetaObject::invokeMethod(self, [self, ok, msg, err] {
            if (!self)
                return;
            self->setBusy(false);
            if (!ok) {
                self->updateStatus(err, QStringLiteral("error"));
                return;
            }
            self->updateStatus(msg, QStringLiteral("success"));
            self->loadDirectoryAsync(self->currentPath_);
        }, Qt::QueuedConnection);
    });
}

void RemoteFsBrowserPane::deleteSelected() {
    QString fullPath, name;
    bool isDir = false;
    if (!selectedEntry(&fullPath, &name, &isDir)) {
        updateStatus(quesail::trText(QStringLiteral("请先选择要删除的条目")));
        return;
    }
    const QString prompt = isDir
        ? quesail::trText(QStringLiteral("确定删除目录“%1”？")).arg(name)
        : quesail::trText(QStringLiteral("确定删除文件“%1”？")).arg(name);
    if (QMessageBox::question(this, quesail::trText(QStringLiteral("确认删除")), prompt) != QMessageBox::Yes)
        return;

    const Protocol proto = protocol_;
    const auto profileCopy = profile_;
    const QString share = currentShare();
    setBusy(true, quesail::trText(QStringLiteral("正在删除：%1")).arg(name));
    QPointer<RemoteFsBrowserPane> self(this);
    runOnWorkerThread([self, proto, profileCopy, share, fullPath, isDir] {
        bool ok = false;
        QString msg, err;
        if (proto == Protocol::Smb) {
            auto spec = quesail::smbConnectionSpecFromProfile(profileCopy);
            if (!share.isEmpty())
                spec.share = share;
            const auto r = quesail::deleteSmbEntry(spec, fullPath, isDir);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::WebHdfs) {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            const auto r = quesail::webHdfsDelete(osProf, fullPath, true);
            ok = r.ok;
            msg = r.message;
            err = r.error;
        } else if (proto == Protocol::Sftp) {
            const auto spec = quesail::sftpStorageSpecFromProfile(profileCopy);
            const auto r = quesail::deleteSftpStorageEntry(spec, fullPath, isDir);
            ok = r.ok; msg = r.message; err = r.error;
        } else {
            const auto osProf = quesail::objectStorageProfileFromConnection(profileCopy);
            ok = quesail::deleteFtpEntry(osProf, fullPath, isDir, &err);
            if (ok)
                msg = quesail::trText(QStringLiteral("已删除：%1")).arg(fullPath);
        }
        QMetaObject::invokeMethod(self, [self, ok, msg, err] {
            if (!self)
                return;
            self->setBusy(false);
            if (!ok) {
                self->updateStatus(err, QStringLiteral("error"));
                return;
            }
            self->updateStatus(msg, QStringLiteral("success"));
            self->loadDirectoryAsync(self->currentPath_);
        }, Qt::QueuedConnection);
    });
}

bool RemoteFsBrowserPane::selectedEntry(QString *fullPathOut, QString *nameOut, bool *isDirOut) const {
    const int row = table_->currentRow();
    if (row < 0)
        return false;
    auto *item = table_->item(row, 0);
    if (!item)
        return false;
    if (fullPathOut)
        *fullPathOut = item->data(kRoleFullPath).toString();
    if (nameOut)
        *nameOut = item->data(kRoleName).toString();
    if (isDirOut)
        *isDirOut = item->data(kRoleIsDir).toBool();
    return true;
}

QString RemoteFsBrowserPane::currentShare() const {
    return shareSelect_ ? shareSelect_->currentText().trimmed() : QString{};
}

QString RemoteFsBrowserPane::normalizedPath(const QString &rawPath) const {
    if (protocol_ == Protocol::Smb)
        return quesail::sanitizeSmbPath(rawPath);
    QString p = rawPath.trimmed();
    if (p.isEmpty())
        return QStringLiteral("/");
    if (!p.startsWith(QLatin1Char('/')))
        p.prepend(QLatin1Char('/'));
    while (p.size() > 1 && p.endsWith(QLatin1Char('/')))
        p.chop(1);
    return p;
}

QString RemoteFsBrowserPane::parentPathOf(const QString &path) const {
    if (protocol_ == Protocol::Smb) {
        const QString clean = quesail::sanitizeSmbPath(path);
        const int slash = clean.lastIndexOf(QLatin1Char('/'));
        return slash > 0 ? clean.left(slash) : QString{};
    }
    QString clean = normalizedPath(path);
    if (clean == QLatin1String("/"))
        return clean;
    const int slash = clean.lastIndexOf(QLatin1Char('/'));
    return slash <= 0 ? QStringLiteral("/") : clean.left(slash);
}

void RemoteFsBrowserPane::setBusy(bool busy, const QString &statusText) {
    busy_ = busy;
    upBtn_->setEnabled(!busy);
    refreshBtn_->setEnabled(!busy);
    uploadBtn_->setEnabled(!busy);
    downloadBtn_->setEnabled(!busy);
    mkdirBtn_->setEnabled(!busy);
    renameBtn_->setEnabled(!busy);
    deleteBtn_->setEnabled(!busy);
    pathEdit_->setEnabled(!busy);
    shareSelect_->setEnabled(!busy);
    if (!statusText.isEmpty())
        updateStatus(statusText);
}

void RemoteFsBrowserPane::updateStatus(const QString &text, const QString &tone) {
    if (!statusLabel_)
        return;
    setStatusLabelTone(statusLabel_, tone);
    statusLabel_->setText(text);
}

} // namespace quesail::ui
