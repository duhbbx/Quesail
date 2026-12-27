// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_sync_dialog.hpp"

#include "export_paths.hpp"
#include "object_storage_transfer.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QComboBox>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSslError>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <exception>

namespace quesail::ui {
namespace {

QString formatSyncBytes(qint64 b) {
    if (b < 0) return QStringLiteral("-");
    if (b < 1024) return QStringLiteral("%1 B").arg(b);
    if (b < 1024LL * 1024) return QStringLiteral("%1 KiB").arg(QString::number(b / 1024.0, 'f', 1));
    if (b < 1024LL * 1024 * 1024) return QStringLiteral("%1 MiB").arg(QString::number(b / (1024.0 * 1024.0), 'f', 2));
    return QStringLiteral("%1 GiB").arg(QString::number(b / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

bool matchesExclude(const QString &relPath, const QStringList &globs) {
    const QString fileName = QFileInfo(relPath).fileName();
    for (const QString &raw : globs) {
        const QString g = raw.trimmed();
        if (g.isEmpty()) continue;
        const QString pattern = QRegularExpression::wildcardToRegularExpression(g);
        const QRegularExpression rx(pattern, QRegularExpression::CaseInsensitiveOption);
        if (rx.match(relPath).hasMatch() || rx.match(fileName).hasMatch())
            return true;
    }
    return false;
}

QNetworkRequest makeSyncReq(const quesail::SignedS3Request &s) {
    QNetworkRequest req(s.url);
    req.setTransferTimeout(60000);
    for (auto it = s.headers.cbegin(); it != s.headers.cend(); ++it)
        req.setRawHeader(it.key(), it.value());
    return req;
}

void attachSyncSsl(QNetworkReply *r, bool ignore) {
    if (r && ignore) {
        QObject::connect(r, &QNetworkReply::sslErrors, r, [r](const QList<QSslError> &) {
            r->ignoreSslErrors();
        });
    }
}

QString syncActionText(SyncActionKind k) {
    switch (k) {
    case SyncActionKind::Upload: return quesail::trText(QStringLiteral("上传"));
    case SyncActionKind::Download: return quesail::trText(QStringLiteral("下载"));
    case SyncActionKind::Copy: return quesail::trText(QStringLiteral("迁移复制"));
    case SyncActionKind::Delete: return quesail::trText(QStringLiteral("清理删除"));
    case SyncActionKind::Skip: return quesail::trText(QStringLiteral("跳过"));
    }
    return {};
}

} // namespace

QVector<SyncDiffItem> computeObjectSyncDiff(const QVector<SyncEntrySnapshot> &source,
                                            const QVector<SyncEntrySnapshot> &target,
                                            SyncDirection direction,
                                            SyncPolicy policy,
                                            const QStringList &excludeGlobs) {
    QMap<QString, SyncEntrySnapshot> srcMap;
    for (const auto &s : source) {
        if (!matchesExclude(s.relativePath, excludeGlobs))
            srcMap.insert(s.relativePath, s);
    }
    QMap<QString, SyncEntrySnapshot> dstMap;
    for (const auto &t : target) {
        if (!matchesExclude(t.relativePath, excludeGlobs))
            dstMap.insert(t.relativePath, t);
    }

    const SyncActionKind addAct = (direction == SyncDirection::LocalToCloud) ? SyncActionKind::Upload
        : (direction == SyncDirection::CloudToLocal) ? SyncActionKind::Download
        : SyncActionKind::Copy;

    QVector<SyncDiffItem> diff;
    for (auto it = srcMap.cbegin(); it != srcMap.cend(); ++it) {
        const auto &s = it.value();
        SyncDiffItem item;
        item.relativePath = s.relativePath;
        item.sourceSize = s.size;
        item.sourceKeyOrPath = s.localPath.isEmpty() ? s.remoteKey : s.localPath;
        if (!dstMap.contains(it.key())) {
            item.action = addAct;
            item.reason = quesail::trText(QStringLiteral("目标不存在"));
        } else {
            const auto &t = dstMap.value(it.key());
            item.targetSize = t.size;
            item.targetKeyOrPath = t.localPath.isEmpty() ? t.remoteKey : t.localPath;
            const bool sameSize = (s.size == t.size);
            const bool sameEtag = (!s.etag.isEmpty() && !t.etag.isEmpty() && s.etag == t.etag);
            if (policy == SyncPolicy::AddOnly) {
                item.action = SyncActionKind::Skip;
                item.reason = quesail::trText(QStringLiteral("已存在（仅新增策略）"));
            } else if (sameSize && (sameEtag || s.etag.isEmpty() || t.etag.isEmpty())) {
                item.action = SyncActionKind::Skip;
                item.reason = quesail::trText(QStringLiteral("内容一致"));
            } else {
                item.action = addAct;
                item.reason = sameSize
                    ? quesail::trText(QStringLiteral("ETag 不同"))
                    : quesail::trText(QStringLiteral("大小变化"));
            }
        }
        diff.append(item);
    }

    if (policy == SyncPolicy::Mirror) {
        for (auto it = dstMap.cbegin(); it != dstMap.cend(); ++it) {
            if (!srcMap.contains(it.key())) {
                const auto &t = it.value();
                SyncDiffItem item;
                item.relativePath = t.relativePath;
                item.targetSize = t.size;
                item.targetKeyOrPath = t.localPath.isEmpty() ? t.remoteKey : t.localPath;
                item.action = SyncActionKind::Delete;
                item.reason = quesail::trText(QStringLiteral("源端已移除"));
                diff.append(item);
            }
        }
    }
    return diff;
}

ObjectStorageSyncDialog::ObjectStorageSyncDialog(const quesail::ObjectStorageProfile &sourceProfile,
                                                 const QString &bucket,
                                                 const QString &prefix,
                                                 const QVector<quesail::ObjectStorageProfile> &savedProfiles,
                                                 ObjectStorageTransferManager *transferManager,
                                                 QWidget *parent)
    : Dialog(parent),
      sourceProfile_(sourceProfile),
      sourceBucket_(bucket),
      sourcePrefix_(quesail::normalizeObjectStoragePrefix(prefix)),
      savedProfiles_(savedProfiles),
      transferManager_(transferManager),
      network_(new QNetworkAccessManager(this)) {
    setObjectName(QStringLiteral("objectStorageSyncDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("目录同步与跨云迁移")));
    setMinimumSize(780, 520);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(6);

    directionSelect_ = new Select(this);
    directionSelect_->addItem(quesail::trText(QStringLiteral("本地目录 → 云端")), int(SyncDirection::LocalToCloud));
    directionSelect_->addItem(quesail::trText(QStringLiteral("云端 → 本地目录")), int(SyncDirection::CloudToLocal));
    directionSelect_->addItem(quesail::trText(QStringLiteral("跨桶或跨云迁移")), int(SyncDirection::CloudToCloud));
    form->addRow(quesail::trText(QStringLiteral("同步方向")), directionSelect_);

    policySelect_ = new Select(this);
    policySelect_->addItem(quesail::trText(QStringLiteral("增量同步（新增与更新）")), int(SyncPolicy::Incremental));
    policySelect_->addItem(quesail::trText(QStringLiteral("镜像同步（含清理目标多余项）")), int(SyncPolicy::Mirror));
    policySelect_->addItem(quesail::trText(QStringLiteral("仅新增（跳过已有）")), int(SyncPolicy::AddOnly));
    form->addRow(quesail::trText(QStringLiteral("同步策略")), policySelect_);

    auto *dirRow = new QHBoxLayout;
    localDirEdit_ = new TextInput(this);
    localDirEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选择本地目录")));
    browseDirBtn_ = new PushButton(quesail::trText(QStringLiteral("浏览")), this);
    dirRow->addWidget(localDirEdit_, 1);
    dirRow->addWidget(browseDirBtn_);
    form->addRow(quesail::trText(QStringLiteral("本地目录")), dirRow);

    targetProfileSelect_ = new Select(this);
    targetProfileSelect_->addItem(quesail::trText(QStringLiteral("当前连接 (%1)").arg(sourceBucket_)), -1);
    for (int i = 0; i < int(savedProfiles_.size()); ++i)
        targetProfileSelect_->addItem(savedProfiles_.at(i).name, i);
    form->addRow(quesail::trText(QStringLiteral("目标连接")), targetProfileSelect_);

    targetBucketEdit_ = new TextInput(this);
    targetBucketEdit_->setText(sourceBucket_);
    form->addRow(quesail::trText(QStringLiteral("目标存储桶")), targetBucketEdit_);

    targetPrefixEdit_ = new TextInput(this);
    targetPrefixEdit_->setText(sourcePrefix_);
    form->addRow(quesail::trText(QStringLiteral("目标前缀")), targetPrefixEdit_);

    excludeEdit_ = new TextInput(this);
    excludeEdit_->setText(QStringLiteral(".git/*, node_modules/*, *.tmp, .DS_Store"));
    form->addRow(quesail::trText(QStringLiteral("排除规则")), excludeEdit_);
    root->addLayout(form);

    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("配置路径后点击扫描差异进行对比预览")), this);
    root->addWidget(summaryLabel_);

    diffTree_ = new QTreeWidget(this);
    diffTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("相对路径")),
        quesail::trText(QStringLiteral("动作")),
        quesail::trText(QStringLiteral("源大小")),
        quesail::trText(QStringLiteral("目标大小")),
        quesail::trText(QStringLiteral("说明"))
    });
    diffTree_->setRootIsDecorated(false);
    diffTree_->setAlternatingRowColors(true);
    diffTree_->header()->setStretchLastSection(true);
    diffTree_->setColumnWidth(0, 290);
    diffTree_->setColumnWidth(1, 90);
    diffTree_->setColumnWidth(2, 90);
    diffTree_->setColumnWidth(3, 90);
    root->addWidget(diffTree_, 1);

    auto *footer = new QHBoxLayout;
    scanBtn_ = new PushButton(quesail::trText(QStringLiteral("扫描差异")), this);
    execBtn_ = new PushButton(quesail::trText(QStringLiteral("执行同步")), this);
    execBtn_->setProperty("primary", true);
    execBtn_->setEnabled(false);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addStretch(1);
    footer->addWidget(scanBtn_);
    footer->addWidget(execBtn_);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(directionSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &ObjectStorageSyncDialog::updateModeWidgets);
    connect(browseDirBtn_, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, quesail::trText(QStringLiteral("选择本地目录")),
                                                            quesail::ui::defaultOpenDirectory(this));
        if (!d.isEmpty()) localDirEdit_->setText(d);
    });
    connect(scanBtn_, &QPushButton::clicked, this, &ObjectStorageSyncDialog::scanDifferences);
    connect(execBtn_, &QPushButton::clicked, this, &ObjectStorageSyncDialog::executeSelected);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    updateModeWidgets();
}

void ObjectStorageSyncDialog::updateModeWidgets() {
    const auto dir = static_cast<SyncDirection>(directionSelect_->currentData().toInt());
    const bool isCross = (dir == SyncDirection::CloudToCloud);
    localDirEdit_->setEnabled(!isCross);
    browseDirBtn_->setEnabled(!isCross);
    targetProfileSelect_->setEnabled(isCross);
    targetBucketEdit_->setEnabled(isCross);
    targetPrefixEdit_->setEnabled(dir != SyncDirection::CloudToLocal);
}

void ObjectStorageSyncDialog::scanDifferences() {
    const auto dir = static_cast<SyncDirection>(directionSelect_->currentData().toInt());
    sourceEntries_.clear();
    targetEntries_.clear();
    diffItems_.clear();
    diffTree_->clear();
    srcDone_ = false;
    dstDone_ = false;
    execBtn_->setEnabled(false);
    activeLocalDir_ = localDirEdit_->text().trimmed();

    if (dir != SyncDirection::CloudToCloud && activeLocalDir_.isEmpty()) {
        summaryLabel_->setText(quesail::trText(QStringLiteral("请先选择本地目录")));
        return;
    }

    summaryLabel_->setText(quesail::trText(QStringLiteral("正在扫描源端与目标端差异")));

    auto scanLocal = [this](QVector<SyncEntrySnapshot> *out) {
        QDir base(activeLocalDir_);
        QDirIterator it(activeLocalDir_, QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString fp = it.next();
            const QString rel = QDir::fromNativeSeparators(base.relativeFilePath(fp));
            if (rel.isEmpty() || rel.startsWith(QLatin1String(".."))) continue;
            SyncEntrySnapshot snap;
            snap.relativePath = rel;
            snap.size = QFileInfo(fp).size();
            snap.localPath = fp;
            out->append(snap);
        }
    };

    const QString dstPrefix = quesail::normalizeObjectStoragePrefix(targetPrefixEdit_->text());
    if (dir == SyncDirection::LocalToCloud) {
        scanLocal(&sourceEntries_);
        finishScanSide(true);
        listRemoteRecursive(sourceProfile_, sourceBucket_, dstPrefix, {}, &targetEntries_, false);
    } else if (dir == SyncDirection::CloudToLocal) {
        listRemoteRecursive(sourceProfile_, sourceBucket_, sourcePrefix_, {}, &sourceEntries_, true);
        scanLocal(&targetEntries_);
        finishScanSide(false);
    } else {
        const int profIdx = targetProfileSelect_->currentData().toInt();
        const auto dstProf = (profIdx >= 0 && profIdx < int(savedProfiles_.size())) ? savedProfiles_.at(profIdx) : sourceProfile_;
        const QString dstBucket = targetBucketEdit_->text().trimmed();
        listRemoteRecursive(sourceProfile_, sourceBucket_, sourcePrefix_, {}, &sourceEntries_, true);
        listRemoteRecursive(dstProf, dstBucket, dstPrefix, {}, &targetEntries_, false);
    }
}

void ObjectStorageSyncDialog::listRemoteRecursive(const quesail::ObjectStorageProfile &profile,
                                                  const QString &bucket,
                                                  const QString &prefix,
                                                  const QString &token,
                                                  QVector<SyncEntrySnapshot> *out,
                                                  bool isSource) {
    try {
        QMap<QString, QString> query{
            {QStringLiteral("list-type"), QStringLiteral("2")},
            {QStringLiteral("max-keys"), QStringLiteral("1000")}
        };
        if (!prefix.isEmpty()) query.insert(QStringLiteral("prefix"), prefix);
        if (!token.isEmpty()) query.insert(QStringLiteral("continuation-token"), token);
        const auto s = quesail::signS3Request(profile, "GET", bucket, {}, query);
        auto *reply = network_->get(makeSyncReq(s));
        attachSyncSsl(reply, profile.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply, profile, bucket, prefix, out, isSource] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (code >= 400) {
                finishScanSide(isSource);
                return;
            }
            const auto list = quesail::parseS3ListObjectsV2Xml(body);
            for (const auto &e : list.entries) {
                if (e.folder || e.key.endsWith('/')) continue;
                SyncEntrySnapshot snap;
                snap.relativePath = (!prefix.isEmpty() && e.key.startsWith(prefix)) ? e.key.mid(int(prefix.size())) : e.key;
                snap.size = e.size;
                snap.etag = e.etag;
                snap.remoteKey = e.key;
                out->append(snap);
            }
            if (list.truncated && !list.nextContinuationToken.isEmpty())
                listRemoteRecursive(profile, bucket, prefix, list.nextContinuationToken, out, isSource);
            else
                finishScanSide(isSource);
        });
    } catch (const std::exception &) {
        finishScanSide(isSource);
    }
}

void ObjectStorageSyncDialog::finishScanSide(bool isSource) {
    if (isSource) srcDone_ = true;
    else dstDone_ = true;
    if (srcDone_ && dstDone_)
        populateDiffTree();
}

void ObjectStorageSyncDialog::populateDiffTree() {
    const auto dir = static_cast<SyncDirection>(directionSelect_->currentData().toInt());
    const auto policy = static_cast<SyncPolicy>(policySelect_->currentData().toInt());
    const QStringList excludes = excludeEdit_->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
    diffItems_ = computeObjectSyncDiff(sourceEntries_, targetEntries_, dir, policy, excludes);

    diffTree_->clear();
    int actionable = 0;
    const auto &c = quesail::activeThemeSpec().colors;
    for (const auto &d : diffItems_) {
        auto *item = new QTreeWidgetItem(diffTree_, QStringList{
            d.relativePath, syncActionText(d.action),
            d.sourceSize > 0 ? formatSyncBytes(d.sourceSize) : QStringLiteral("-"),
            d.targetSize > 0 ? formatSyncBytes(d.targetSize) : QStringLiteral("-"),
            d.reason
        });
        const bool check = (d.action != SyncActionKind::Skip);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, check ? Qt::Checked : Qt::Unchecked);
        if (check) ++actionable;
        const QString col = (d.action == SyncActionKind::Delete) ? c.danger
            : (d.action == SyncActionKind::Skip) ? c.textMuted : c.accentText;
        item->setForeground(1, QColor(col));
    }
    summaryLabel_->setText(quesail::trText(QStringLiteral("共对比 %1 项，需执行 %2 项"))
                               .arg(diffItems_.size()).arg(actionable));
    execBtn_->setEnabled(actionable > 0);
}

void ObjectStorageSyncDialog::executeSelected() {
    const auto dir = static_cast<SyncDirection>(directionSelect_->currentData().toInt());
    const QString dstPrefix = quesail::normalizeObjectStoragePrefix(targetPrefixEdit_->text());
    const int profIdx = targetProfileSelect_->currentData().toInt();
    const auto dstProf = (profIdx >= 0 && profIdx < int(savedProfiles_.size())) ? savedProfiles_.at(profIdx) : sourceProfile_;
    const QString dstBucket = targetBucketEdit_->text().trimmed();

    int queued = 0;
    for (int i = 0; i < int(diffItems_.size()) && i < diffTree_->topLevelItemCount(); ++i) {
        if (diffTree_->topLevelItem(i)->checkState(0) != Qt::Checked) continue;
        const auto &d = diffItems_.at(i);
        if (d.action == SyncActionKind::Upload && transferManager_) {
            transferManager_->enqueueUpload(sourceProfile_, sourceBucket_, dstPrefix + d.relativePath, d.sourceKeyOrPath);
            ++queued;
        } else if (d.action == SyncActionKind::Download && transferManager_) {
            transferManager_->enqueueDownload(sourceProfile_, sourceBucket_, d.sourceKeyOrPath,
                                              QDir(activeLocalDir_).filePath(d.relativePath));
            ++queued;
        } else if (d.action == SyncActionKind::Copy) {
            runCrossCloudCopy(d, sourceProfile_, sourceBucket_, dstProf, dstBucket);
            ++queued;
        } else if (d.action == SyncActionKind::Delete) {
            if (dir == SyncDirection::CloudToLocal) {
                QFile::remove(d.targetKeyOrPath);
                ++queued;
            } else {
                try {
                    const auto &delProf = (dir == SyncDirection::CloudToCloud) ? dstProf : sourceProfile_;
                    const QString &delBucket = (dir == SyncDirection::CloudToCloud) ? dstBucket : sourceBucket_;
                    const auto s = quesail::signS3Request(delProf, "DELETE", delBucket, d.targetKeyOrPath);
                    auto *r = network_->deleteResource(makeSyncReq(s));
                    attachSyncSsl(r, delProf.ignoreSslErrors);
                    connect(r, &QNetworkReply::finished, r, &QObject::deleteLater);
                    ++queued;
                } catch (const std::exception &) {}
            }
        }
    }
    summaryLabel_->setText(quesail::trText(QStringLiteral("已下发 %1 个同步任务")).arg(queued));
    emit syncQueued(queued);
    accept();
}

void ObjectStorageSyncDialog::runCrossCloudCopy(const SyncDiffItem &item,
                                                const quesail::ObjectStorageProfile &srcProf,
                                                const QString &srcBucket,
                                                const quesail::ObjectStorageProfile &dstProf,
                                                const QString &dstBucket) {
    const QString dstPrefix = quesail::normalizeObjectStoragePrefix(targetPrefixEdit_->text());
    const QString dstKey = dstPrefix + item.relativePath;
    if (srcProf.endpoint == dstProf.endpoint && srcProf.accessKeyId == dstProf.accessKeyId) {
        try {
            QMap<QByteArray, QByteArray> extra;
            extra.insert(QByteArrayLiteral("x-amz-copy-source"), quesail::buildS3CopySourceHeader(srcBucket, item.sourceKeyOrPath));
            const auto s = quesail::signS3Request(dstProf, "PUT", dstBucket, dstKey, {}, {}, {}, {}, extra);
            auto *r = network_->put(makeSyncReq(s), QByteArray{});
            attachSyncSsl(r, dstProf.ignoreSslErrors);
            connect(r, &QNetworkReply::finished, r, &QObject::deleteLater);
        } catch (const std::exception &) {}
    } else {
        // Cross-endpoint relay: GET source -> PUT destination
        try {
            const auto g = quesail::signS3Request(srcProf, "GET", srcBucket, item.sourceKeyOrPath);
            auto *gr = network_->get(makeSyncReq(g));
            attachSyncSsl(gr, srcProf.ignoreSslErrors);
            connect(gr, &QNetworkReply::finished, this, [this, gr, dstProf, dstBucket, dstKey] {
                const QByteArray payload = gr->readAll();
                const QByteArray ct = gr->rawHeader("Content-Type");
                const int code = gr->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                gr->deleteLater();
                if (code >= 400) return;
                try {
                    const auto p = quesail::signS3Request(dstProf, "PUT", dstBucket, dstKey, {}, payload,
                                                          ct.isEmpty() ? quesail::guessObjectContentType(dstKey) : ct);
                    auto *pr = network_->put(makeSyncReq(p), payload);
                    attachSyncSsl(pr, dstProf.ignoreSslErrors);
                    connect(pr, &QNetworkReply::finished, pr, &QObject::deleteLater);
                } catch (const std::exception &) {}
            });
        } catch (const std::exception &) {}
    }
}

} // namespace quesail::ui
