// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_transfer.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProgressBar>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSslError>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>

namespace quesail::ui {
namespace {

QString formatTransferBytes(qint64 bytes) {
    if (bytes < 0) return QStringLiteral("-");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024) return QStringLiteral("%1 KiB").arg(QString::number(bytes / 1024.0, 'f', 1));
    if (bytes < 1024LL * 1024 * 1024) return QStringLiteral("%1 MiB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 2));
    return QStringLiteral("%1 GiB").arg(QString::number(bytes / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

QString formatSpeedEta(double bps, int etaSec) {
    if (bps <= 1.0) return {};
    const QString speed = formatTransferBytes(static_cast<qint64>(bps)) + QStringLiteral("/s");
    if (etaSec >= 0 && etaSec < 864000) {
        if (etaSec < 60)
            return QStringLiteral("%1 · %2s").arg(speed).arg(etaSec);
        return QStringLiteral("%1 · %2m%3s").arg(speed).arg(etaSec / 60).arg(etaSec % 60);
    }
    return speed;
}

QNetworkRequest makeSignedNetworkRequest(const quesail::SignedS3Request &signedReq) {
    QNetworkRequest req(signedReq.url);
    req.setTransferTimeout(120000);
    for (auto it = signedReq.headers.cbegin(); it != signedReq.headers.cend(); ++it)
        req.setRawHeader(it.key(), it.value());
    return req;
}

QNetworkRequest makeWebDavRequest(const quesail::ObjectStorageProfile &prof,
                                  const QString &bucket,
                                  const QString &objectKey,
                                  const QByteArray &contentType = {}) {
    QString path = bucket.trimmed();
    if (!objectKey.isEmpty()) {
        if (!path.isEmpty() && !path.endsWith('/')) path += QLatin1Char('/');
        path += objectKey;
    }
    QNetworkRequest req(quesail::buildWebDavUrl(prof, path));
    req.setTransferTimeout(120000);
    const QByteArray auth = quesail::webDavAuthHeader(prof);
    if (!auth.isEmpty()) req.setRawHeader("Authorization", auth);
    if (!contentType.isEmpty()) req.setRawHeader("Content-Type", contentType);
    return req;
}

QString normalizedHexEtag(const QByteArray &raw) {
    QString e = QString::fromUtf8(raw).trimmed();
    if (e.startsWith('"') && e.endsWith('"') && e.size() >= 2)
        e = e.mid(1, int(e.size()) - 2);
    return e.toLower();
}

bool isSimpleMd5Hex(const QString &etag) {
    static const QRegularExpression rx(QStringLiteral("^[0-9a-f]{32}$"));
    return rx.match(etag).hasMatch();
}

QString computeFileMd5Hex(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Md5);
    while (!f.atEnd())
        hash.addData(f.read(64 * 1024));
    return QString::fromLatin1(hash.result().toHex());
}

QString transferStatusText(const ObjectStorageTransferItem &item) {
    switch (item.status) {
    case ObjectStorageTransferStatus::Queued:
        return quesail::trText(QStringLiteral("排队中"));
    case ObjectStorageTransferStatus::Running: {
        QString base = (item.multipart && item.partsTotal > 0)
            ? quesail::trText(QStringLiteral("分片 %1/%2")).arg(item.partsDone).arg(item.partsTotal)
            : quesail::trText(QStringLiteral("传输中"));
        const QString spd = formatSpeedEta(item.bytesPerSecond, item.etaSeconds);
        return spd.isEmpty() ? base : QStringLiteral("%1 · %2").arg(base, spd);
    }
    case ObjectStorageTransferStatus::Paused:
        return quesail::trText(QStringLiteral("已暂停"));
    case ObjectStorageTransferStatus::Succeeded:
        return item.checksumVerified
            ? quesail::trText(QStringLiteral("已完成 · 已校验"))
            : quesail::trText(QStringLiteral("已完成"));
    case ObjectStorageTransferStatus::Failed:
        return item.error.isEmpty() ? quesail::trText(QStringLiteral("失败")) : item.error;
    case ObjectStorageTransferStatus::Cancelled:
        return quesail::trText(QStringLiteral("已取消"));
    }
    return {};
}

} // namespace

ObjectStorageTransferManager::ObjectStorageTransferManager(QObject *parent)
    : QObject(parent), network_(new QNetworkAccessManager(this)) {}

ObjectStorageTransferManager::~ObjectStorageTransferManager() {
    destroying_ = true;
    const QSignalBlocker blocker(this);
    cancelAll();
}

void ObjectStorageTransferManager::setConcurrencyLimit(int limit) {
    concurrencyLimit_ = std::max(1, limit);
}

void ObjectStorageTransferManager::setPartConcurrency(int limit) {
    partConcurrency_ = std::clamp(limit, 1, 16);
}

void ObjectStorageTransferManager::setBandwidthLimitBytesPerSec(qint64 bytesPerSec) {
    bandwidthLimitBytesPerSec_ = std::max<qint64>(0, bytesPerSec);
}

void ObjectStorageTransferManager::setMultipartThresholdBytes(qint64 thresholdBytes) {
    multipartThresholdBytes_ = std::max<qint64>(1024, thresholdBytes);
}

void ObjectStorageTransferManager::setMultipartPartSizeBytes(qint64 partSizeBytes) {
    multipartPartSizeBytes_ = std::max<qint64>(1024, partSizeBytes);
}

int ObjectStorageTransferManager::findIndex(const QString &id) const {
    for (int i = 0; i < int(items_.size()); ++i) {
        if (items_.at(i).id == id) return i;
    }
    return -1;
}

int ObjectStorageTransferManager::activeCount() const {
    int count = 0;
    for (const auto &item : items_) {
        if (item.status == ObjectStorageTransferStatus::Queued ||
            item.status == ObjectStorageTransferStatus::Running)
            ++count;
    }
    return count;
}

QVector<ObjectStorageTransferItem> ObjectStorageTransferManager::items() const {
    return items_;
}

void ObjectStorageTransferManager::configureReplySsl(QNetworkReply *reply, bool ignoreSslErrors) {
    if (reply && ignoreSslErrors) {
        connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }
}

void ObjectStorageTransferManager::applyReadThrottle(QNetworkReply *reply) {
    if (!reply || bandwidthLimitBytesPerSec_ <= 0) return;
    const qint64 bufSize = std::clamp<qint64>(bandwidthLimitBytesPerSec_ / 4, 4096, 1024 * 1024);
    reply->setReadBufferSize(bufSize);
}

void ObjectStorageTransferManager::updateSpeedMetrics(const QString &id, qint64 currentBytes) {
    const int i = findIndex(id);
    if (i < 0 || !active_.contains(id)) return;
    auto &task = active_[id];
    items_[i].transferredBytes = currentBytes;
    const qint64 nowMs = task.speedTimer.elapsed();
    const qint64 dt = nowMs - task.lastSampleMs;
    if (dt >= 250) {
        const double inst = (currentBytes - task.lastSampleBytes) * 1000.0 / double(dt);
        items_[i].bytesPerSecond = (items_[i].bytesPerSecond <= 1.0)
            ? std::max(0.0, inst)
            : (items_[i].bytesPerSecond * 0.65 + std::max(0.0, inst) * 0.35);
        task.lastSampleBytes = currentBytes;
        task.lastSampleMs = nowMs;
        if (items_[i].totalBytes > currentBytes && items_[i].bytesPerSecond > 1.0) {
            items_[i].etaSeconds = int((items_[i].totalBytes - currentBytes) / items_[i].bytesPerSecond);
        } else {
            items_[i].etaSeconds = 0;
        }
    }
}

QString ObjectStorageTransferManager::enqueueUpload(const quesail::ObjectStorageProfile &profile,
                                                    const QString &bucket,
                                                    const QString &objectKey,
                                                    const QString &localPath,
                                                    const QByteArray &contentType) {
    const QFileInfo fi(localPath);
    ObjectStorageTransferItem item;
    item.id = QUuid::createUuid().toString(QUuid::Id128);
    item.kind = ObjectStorageTransferKind::Upload;
    item.bucket = bucket.trimmed();
    item.objectKey = objectKey;
    item.localPath = localPath;
    item.contentType = contentType.isEmpty() ? quesail::guessObjectContentType(objectKey) : contentType;
    item.totalBytes = fi.exists() ? fi.size() : 0;
    item.partConcurrency = partConcurrency_;
    const bool isWebDav = (profile.provider == quesail::ObjectStorageProvider::WebDav);
    item.multipart = (!isWebDav && item.totalBytes >= multipartThresholdBytes_);
    if (item.multipart)
        item.partsTotal = int((item.totalBytes + multipartPartSizeBytes_ - 1) / multipartPartSizeBytes_);
    items_.prepend(item);
    profiles_.insert(item.id, profile);
    emit itemsChanged();
    pumpQueue();
    return item.id;
}

int ObjectStorageTransferManager::enqueueUploadFolder(const quesail::ObjectStorageProfile &profile,
                                                      const QString &bucket,
                                                      const QString &basePrefix,
                                                      const QString &localDirPath) {
    const QDir baseDir(localDirPath);
    if (!baseDir.exists()) return 0;
    const QString normPrefix = quesail::normalizeObjectStoragePrefix(basePrefix);
    int queued = 0;
    QDirIterator it(localDirPath, QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString filePath = it.next();
        const QString rel = QDir::fromNativeSeparators(baseDir.relativeFilePath(filePath));
        if (rel.isEmpty() || rel.startsWith(QLatin1String(".."))) continue;
        enqueueUpload(profile, bucket, normPrefix + rel, filePath);
        ++queued;
    }
    return queued;
}

QString ObjectStorageTransferManager::enqueueDownload(const quesail::ObjectStorageProfile &profile,
                                                      const QString &bucket,
                                                      const QString &objectKey,
                                                      const QString &localPath,
                                                      const QString &versionId) {
    ObjectStorageTransferItem item;
    item.id = QUuid::createUuid().toString(QUuid::Id128);
    item.kind = ObjectStorageTransferKind::Download;
    item.bucket = bucket.trimmed();
    item.objectKey = objectKey;
    item.localPath = localPath;
    item.versionId = versionId.trimmed();
    items_.prepend(item);
    profiles_.insert(item.id, profile);
    emit itemsChanged();
    pumpQueue();
    return item.id;
}

void ObjectStorageTransferManager::pauseItem(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0) return;
    if (items_.at(idx).status == ObjectStorageTransferStatus::Queued) {
        items_[idx].status = ObjectStorageTransferStatus::Paused;
        emit itemsChanged();
        return;
    }
    auto it = active_.find(id);
    if (it == active_.end()) return;
    it->pauseRequested = true;
    // Save multipart progress so resuming skips finished parts
    if (!items_.at(idx).uploadId.isEmpty() && !it->completedPartEtags.isEmpty())
        pausedPartEtags_.insert(id, it->completedPartEtags);
    const auto partPtrs = it->partReplies.values();
    it->partReplies.clear();
    if (it->reply) it->reply->abort();
    for (auto ptr : partPtrs) {
        if (ptr) ptr->abort();
    }
    if (it->file) {
        it->file->flush();
        it->file->close();
        it->file->deleteLater();
        it->file = nullptr;
    }
    active_.erase(it);
    items_[idx].status = ObjectStorageTransferStatus::Paused;
    items_[idx].bytesPerSecond = 0.0;
    items_[idx].etaSeconds = -1;
    emit itemsChanged();
    pumpQueue();
}

void ObjectStorageTransferManager::resumeItem(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0) return;
    if (items_.at(idx).status != ObjectStorageTransferStatus::Paused) return;
    items_[idx].status = ObjectStorageTransferStatus::Queued;
    items_[idx].error.clear();
    emit itemsChanged();
    pumpQueue();
}

void ObjectStorageTransferManager::cancelItem(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0) return;
    const auto st = items_.at(idx).status;
    if (st == ObjectStorageTransferStatus::Queued || st == ObjectStorageTransferStatus::Paused) {
        if (!items_.at(idx).uploadId.isEmpty())
            abortMultipartUpload(profiles_.value(id), items_.at(idx).bucket, items_.at(idx).objectKey, items_.at(idx).uploadId);
        pausedPartEtags_.remove(id);
        QFile::remove(items_.at(idx).localPath + QStringLiteral(".quesail.part"));
        finishItem(id, ObjectStorageTransferStatus::Cancelled, {}, true);
        return;
    }
    auto it = active_.find(id);
    if (it != active_.end()) {
        it->cancelRequested = true;
        if (!items_.at(idx).uploadId.isEmpty())
            abortMultipartUpload(it->profile, items_.at(idx).bucket, items_.at(idx).objectKey, items_.at(idx).uploadId);
        const auto partPtrs = it->partReplies.values();
        it->partReplies.clear();
        if (it->reply) it->reply->abort();
        for (auto ptr : partPtrs) {
            if (ptr) ptr->abort();
        }
        pausedPartEtags_.remove(id);
        finishItem(id, ObjectStorageTransferStatus::Cancelled, {}, true);
    }
}

void ObjectStorageTransferManager::retryItem(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0) return;
    auto &item = items_[idx];
    if (item.status != ObjectStorageTransferStatus::Failed &&
        item.status != ObjectStorageTransferStatus::Cancelled)
        return;
    item.status = ObjectStorageTransferStatus::Queued;
    item.error.clear();
    item.transferredBytes = 0;
    item.uploadId.clear();
    item.partsDone = 0;
    item.bytesPerSecond = 0.0;
    item.etaSeconds = -1;
    item.checksumVerified = false;
    pausedPartEtags_.remove(id);
    emit itemsChanged();
    pumpQueue();
}

void ObjectStorageTransferManager::cancelAll() {
    const QStringList ids = active_.keys();
    for (const QString &id : ids)
        cancelItem(id);
    for (auto &item : items_) {
        if (item.status == ObjectStorageTransferStatus::Queued ||
            item.status == ObjectStorageTransferStatus::Paused) {
            if (!item.uploadId.isEmpty())
                abortMultipartUpload(profiles_.value(item.id), item.bucket, item.objectKey, item.uploadId);
            item.status = ObjectStorageTransferStatus::Cancelled;
            emit transferFinished(item.id, false, item.bucket, item.objectKey, {});
        }
    }
    pausedPartEtags_.clear();
    emit itemsChanged();
}

void ObjectStorageTransferManager::clearFinished() {
    QVector<ObjectStorageTransferItem> kept;
    for (const auto &item : items_) {
        if (item.status == ObjectStorageTransferStatus::Queued ||
            item.status == ObjectStorageTransferStatus::Running ||
            item.status == ObjectStorageTransferStatus::Paused) {
            kept.append(item);
        } else {
            profiles_.remove(item.id);
            pausedPartEtags_.remove(item.id);
        }
    }
    items_ = kept;
    emit itemsChanged();
}

void ObjectStorageTransferManager::pumpQueue() {
    if (destroying_) return;
    while (int(active_.size()) < concurrencyLimit_) {
        int nextIdx = -1;
        for (int i = int(items_.size()) - 1; i >= 0; --i) {
            if (items_.at(i).status == ObjectStorageTransferStatus::Queued) {
                nextIdx = i;
                break;
            }
        }
        if (nextIdx < 0) break;
        if (items_.at(nextIdx).kind == ObjectStorageTransferKind::Upload)
            startUpload(nextIdx);
        else
            startDownload(nextIdx);
    }
}

void ObjectStorageTransferManager::startUpload(int idx) {
    const QString id = items_.at(idx).id;
    items_[idx].status = ObjectStorageTransferStatus::Running;
    ActiveTask task;
    task.profile = profiles_.value(id);
    task.speedTimer.start();
    active_.insert(id, task);
    emit itemsChanged();

    if (task.profile.provider == quesail::ObjectStorageProvider::WebDav) {
        startWebDavUpload(id);
    } else if (items_.at(idx).multipart) {
        if (!items_.at(idx).uploadId.isEmpty() && pausedPartEtags_.contains(id)) {
            auto &t = active_[id];
            t.completedPartEtags = pausedPartEtags_.take(id);
            t.totalParts = items_.at(idx).partsTotal;
            t.nextPartNumber = 1;
            auto *file = new QFile(items_.at(idx).localPath, this);
            if (!file->open(QIODevice::ReadOnly)) {
                file->deleteLater();
                finishItem(id, ObjectStorageTransferStatus::Failed, quesail::trText(QStringLiteral("无法读取本地文件")));
                return;
            }
            t.file = file;
            pumpMultipartParts(id);
        } else {
            startMultipartInitiate(id);
        }
    } else {
        startSinglePut(id);
    }
}

void ObjectStorageTransferManager::startWebDavUpload(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0 || !active_.contains(id)) return;
    const auto item = items_.at(idx);
    auto *file = new QFile(item.localPath, this);
    if (!file->open(QIODevice::ReadOnly)) {
        file->deleteLater();
        finishItem(id, ObjectStorageTransferStatus::Failed, quesail::trText(QStringLiteral("无法读取本地文件")));
        return;
    }
    const QByteArray payload = file->readAll();
    file->close();
    file->deleteLater();
    const auto prof = active_.value(id).profile;
    auto *reply = network_->put(makeWebDavRequest(prof, item.bucket, item.objectKey, item.contentType), payload);
    configureReplySsl(reply, prof.ignoreSslErrors);
    active_[id].reply = reply;
    connect(reply, &QNetworkReply::uploadProgress, this, [this, id](qint64 sent, qint64 total) {
        const int i = findIndex(id);
        if (i >= 0 && total > 0) items_[i].totalBytes = total;
        updateSpeedMetrics(id, sent);
        emit itemsChanged();
    });
    connect(reply, &QNetworkReply::finished, this, [this, id, reply] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();
        if (!active_.contains(id)) return;
        if (active_.value(id).pauseRequested || active_.value(id).cancelRequested) return;
        if (err != QNetworkReply::NoError || status >= 400) {
            finishItem(id, ObjectStorageTransferStatus::Failed,
                       status > 0 ? QStringLiteral("HTTP %1: %2").arg(status).arg(errStr) : errStr);
            return;
        }
        const int i = findIndex(id);
        if (i >= 0) items_[i].transferredBytes = items_[i].totalBytes;
        finishItem(id, ObjectStorageTransferStatus::Succeeded);
    });
}

void ObjectStorageTransferManager::startSinglePut(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0 || !active_.contains(id)) return;
    const auto item = items_.at(idx);
    auto *file = new QFile(item.localPath, this);
    if (!file->open(QIODevice::ReadOnly)) {
        file->deleteLater();
        finishItem(id, ObjectStorageTransferStatus::Failed, quesail::trText(QStringLiteral("无法读取本地文件")));
        return;
    }
    const QByteArray payload = file->readAll();
    file->close();
    file->deleteLater();
    const QString localMd5 = QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Md5).toHex());
    try {
        const auto prof = active_.value(id).profile;
        const auto signedReq = quesail::signS3Request(prof, "PUT", item.bucket, item.objectKey,
                                                      {}, payload, item.contentType);
        auto *reply = network_->put(makeSignedNetworkRequest(signedReq), payload);
        configureReplySsl(reply, prof.ignoreSslErrors);
        active_[id].reply = reply;
        connect(reply, &QNetworkReply::uploadProgress, this, [this, id](qint64 sent, qint64 total) {
            const int i = findIndex(id);
            if (i >= 0 && total > 0) items_[i].totalBytes = total;
            updateSpeedMetrics(id, sent);
            emit itemsChanged();
        });
        connect(reply, &QNetworkReply::finished, this, [this, id, reply, localMd5] {
            const auto body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            const QString etag = normalizedHexEtag(reply->rawHeader("ETag"));
            reply->deleteLater();
            if (!active_.contains(id)) return;
            if (active_.value(id).pauseRequested || active_.value(id).cancelRequested) return;
            if (err != QNetworkReply::NoError || status >= 400) {
                const QString detail = quesail::parseS3ErrorXml(body).friendlySummary();
                finishItem(id, ObjectStorageTransferStatus::Failed, detail.isEmpty() ? errStr : detail);
                return;
            }
            const int i = findIndex(id);
            if (i >= 0) {
                items_[i].transferredBytes = items_[i].totalBytes;
                items_[i].checksumVerified = (isSimpleMd5Hex(etag) && etag == localMd5);
            }
            finishItem(id, ObjectStorageTransferStatus::Succeeded);
        });
    } catch (const std::exception &ex) {
        finishItem(id, ObjectStorageTransferStatus::Failed, QString::fromUtf8(ex.what()));
    }
}

void ObjectStorageTransferManager::startMultipartInitiate(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0 || !active_.contains(id)) return;
    const auto item = items_.at(idx);
    try {
        const auto prof = active_.value(id).profile;
        QMap<QString, QString> query;
        query.insert(QStringLiteral("uploads"), QString{});
        const auto signedReq = quesail::signS3Request(prof, "POST", item.bucket, item.objectKey,
                                                      query, {}, item.contentType);
        auto *reply = network_->post(makeSignedNetworkRequest(signedReq), QByteArray{});
        configureReplySsl(reply, prof.ignoreSslErrors);
        active_[id].reply = reply;
        connect(reply, &QNetworkReply::finished, this, [this, id, reply] {
            const auto body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (!active_.contains(id)) return;
            if (active_.value(id).pauseRequested || active_.value(id).cancelRequested) return;
            if (err != QNetworkReply::NoError || status >= 400) {
                const QString detail = quesail::parseS3ErrorXml(body).friendlySummary();
                finishItem(id, ObjectStorageTransferStatus::Failed, detail.isEmpty() ? errStr : detail);
                return;
            }
            const QString uploadId = quesail::parseS3InitiateMultipartXml(body);
            if (uploadId.isEmpty()) {
                finishItem(id, ObjectStorageTransferStatus::Failed, quesail::trText(QStringLiteral("分片初始化未返回 UploadId")));
                return;
            }
            const int i = findIndex(id);
            if (i < 0) return;
            items_[i].uploadId = uploadId;
            auto *file = new QFile(items_.at(i).localPath, this);
            if (!file->open(QIODevice::ReadOnly)) {
                file->deleteLater();
                abortMultipartUpload(active_.value(id).profile, items_.at(i).bucket, items_.at(i).objectKey, uploadId);
                finishItem(id, ObjectStorageTransferStatus::Failed, quesail::trText(QStringLiteral("无法读取本地文件")));
                return;
            }
            auto &task = active_[id];
            task.file = file;
            task.totalParts = items_.at(i).partsTotal;
            task.nextPartNumber = 1;
            pumpMultipartParts(id);
        });
    } catch (const std::exception &ex) {
        finishItem(id, ObjectStorageTransferStatus::Failed, QString::fromUtf8(ex.what()));
    }
}

void ObjectStorageTransferManager::pumpMultipartParts(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0 || !active_.contains(id)) return;
    auto &task = active_[id];
    const auto item = items_.at(idx);
    if (task.pauseRequested || task.cancelRequested || task.completing) return;

    if (int(task.completedPartEtags.size()) >= task.totalParts) {
        completeMultipartUpload(id);
        return;
    }

    while (int(task.partReplies.size()) < partConcurrency_ && task.nextPartNumber <= task.totalParts) {
        const int partNum = task.nextPartNumber++;
        if (task.completedPartEtags.contains(partNum)) continue;
        const qint64 offset = qint64(partNum - 1) * multipartPartSizeBytes_;
        if (!task.file || offset >= item.totalBytes) continue;
        task.file->seek(offset);
        const QByteArray chunk = task.file->read(multipartPartSizeBytes_);
        if (chunk.isEmpty()) continue;

        try {
            QMap<QString, QString> query;
            query.insert(QStringLiteral("partNumber"), QString::number(partNum));
            query.insert(QStringLiteral("uploadId"), item.uploadId);
            const auto signedReq = quesail::signS3Request(task.profile, "PUT", item.bucket, item.objectKey,
                                                          query, chunk, QByteArrayLiteral("application/octet-stream"));
            auto *reply = network_->put(makeSignedNetworkRequest(signedReq), chunk);
            configureReplySsl(reply, task.profile.ignoreSslErrors);
            task.partReplies.insert(partNum, reply);
            task.partProgressBytes.insert(partNum, 0);

            connect(reply, &QNetworkReply::uploadProgress, this, [this, id, partNum](qint64 sent, qint64) {
                if (!active_.contains(id)) return;
                auto &t = active_[id];
                t.partProgressBytes[partNum] = sent;
                qint64 totalSent = qint64(t.completedPartEtags.size()) * multipartPartSizeBytes_;
                for (auto it = t.partProgressBytes.cbegin(); it != t.partProgressBytes.cend(); ++it)
                    totalSent += it.value();
                const int i = findIndex(id);
                if (i >= 0) totalSent = std::min(totalSent, items_.at(i).totalBytes);
                updateSpeedMetrics(id, totalSent);
                emit itemsChanged();
            });
            connect(reply, &QNetworkReply::finished, this, [this, id, reply, partNum] {
                const auto body = reply->readAll();
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const auto err = reply->error();
                const QString errStr = reply->errorString();
                const QString etag = QString::fromUtf8(reply->rawHeader("ETag")).trimmed();
                reply->deleteLater();
                if (!active_.contains(id)) return;
                auto &t = active_[id];
                t.partReplies.remove(partNum);
                t.partProgressBytes.remove(partNum);
                if (t.pauseRequested || t.cancelRequested) return;
                const int i = findIndex(id);
                if (i < 0) return;
                if (err != QNetworkReply::NoError || status >= 400) {
                    t.cancelRequested = true;
                    for (auto ptr : t.partReplies.values()) {
                        if (ptr) ptr->abort();
                    }
                    t.partReplies.clear();
                    abortMultipartUpload(t.profile, items_.at(i).bucket, items_.at(i).objectKey, items_.at(i).uploadId);
                    const QString detail = quesail::parseS3ErrorXml(body).friendlySummary();
                    finishItem(id, ObjectStorageTransferStatus::Failed, detail.isEmpty() ? errStr : detail);
                    return;
                }
                t.completedPartEtags.insert(partNum, etag);
                items_[i].partsDone = int(t.completedPartEtags.size());
                const qint64 est = std::min(items_.at(i).totalBytes, qint64(items_[i].partsDone) * multipartPartSizeBytes_);
                updateSpeedMetrics(id, est);
                emit itemsChanged();
                pumpMultipartParts(id);
            });
        } catch (const std::exception &ex) {
            abortMultipartUpload(task.profile, item.bucket, item.objectKey, item.uploadId);
            finishItem(id, ObjectStorageTransferStatus::Failed, QString::fromUtf8(ex.what()));
            return;
        }
    }
}

void ObjectStorageTransferManager::completeMultipartUpload(const QString &id) {
    const int idx = findIndex(id);
    if (idx < 0 || !active_.contains(id)) return;
    auto &task = active_[id];
    task.completing = true;
    const auto item = items_.at(idx);
    QVector<quesail::S3MultipartPart> parts;
    parts.reserve(int(task.completedPartEtags.size()));
    for (auto it = task.completedPartEtags.cbegin(); it != task.completedPartEtags.cend(); ++it)
        parts.append(quesail::S3MultipartPart{it.key(), it.value()});
    const QByteArray xml = quesail::buildS3CompleteMultipartXml(parts);
    try {
        QMap<QString, QString> query;
        query.insert(QStringLiteral("uploadId"), item.uploadId);
        const auto signedReq = quesail::signS3Request(task.profile, "POST", item.bucket, item.objectKey,
                                                      query, xml, QByteArrayLiteral("application/xml"));
        auto *reply = network_->post(makeSignedNetworkRequest(signedReq), xml);
        configureReplySsl(reply, task.profile.ignoreSslErrors);
        task.reply = reply;
        connect(reply, &QNetworkReply::finished, this, [this, id, reply] {
            const auto body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (!active_.contains(id)) return;
            if (active_.value(id).pauseRequested || active_.value(id).cancelRequested) return;
            if (err != QNetworkReply::NoError || status >= 400) {
                const QString detail = quesail::parseS3ErrorXml(body).friendlySummary();
                finishItem(id, ObjectStorageTransferStatus::Failed, detail.isEmpty() ? errStr : detail);
                return;
            }
            const int i = findIndex(id);
            if (i >= 0) items_[i].transferredBytes = items_[i].totalBytes;
            pausedPartEtags_.remove(id);
            finishItem(id, ObjectStorageTransferStatus::Succeeded);
        });
    } catch (const std::exception &ex) {
        finishItem(id, ObjectStorageTransferStatus::Failed, QString::fromUtf8(ex.what()));
    }
}

void ObjectStorageTransferManager::abortMultipartUpload(const quesail::ObjectStorageProfile &profile,
                                                        const QString &bucket,
                                                        const QString &objectKey,
                                                        const QString &uploadId) {
    if (uploadId.isEmpty() || profile.provider == quesail::ObjectStorageProvider::WebDav) return;
    try {
        QMap<QString, QString> query;
        query.insert(QStringLiteral("uploadId"), uploadId);
        const auto signedReq = quesail::signS3Request(profile, "DELETE", bucket, objectKey, query);
        auto *reply = network_->deleteResource(makeSignedNetworkRequest(signedReq));
        configureReplySsl(reply, profile.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    } catch (const std::exception &) {
    }
}

void ObjectStorageTransferManager::startDownload(int idx) {
    const QString id = items_.at(idx).id;
    items_[idx].status = ObjectStorageTransferStatus::Running;
    const auto item = items_.at(idx);
    const QFileInfo fi(item.localPath);
    QDir().mkpath(fi.absolutePath());
    const QString partPath = item.localPath + QStringLiteral(".quesail.part");
    const qint64 existingBytes = QFileInfo::exists(partPath) ? QFileInfo(partPath).size() : 0;

    auto *file = new QFile(partPath, this);
    const QIODevice::OpenMode mode = existingBytes > 0
        ? (QIODevice::WriteOnly | QIODevice::Append)
        : (QIODevice::WriteOnly | QIODevice::Truncate);
    if (!file->open(mode)) {
        file->deleteLater();
        finishItem(id, ObjectStorageTransferStatus::Failed, quesail::trText(QStringLiteral("无法写入本地文件")));
        return;
    }

    ActiveTask task;
    task.profile = profiles_.value(id);
    task.file = file;
    task.partFilePath = partPath;
    task.resumeOffset = existingBytes;
    task.appendMode = (existingBytes > 0);
    task.speedTimer.start();
    task.lastSampleBytes = existingBytes;
    active_.insert(id, task);
    items_[idx].transferredBytes = existingBytes;
    emit itemsChanged();

    try {
        QNetworkRequest req;
        if (task.profile.provider == quesail::ObjectStorageProvider::WebDav) {
            req = makeWebDavRequest(task.profile, item.bucket, item.objectKey);
        } else {
            QMap<QString, QString> query;
            if (!item.versionId.isEmpty()) query.insert(QStringLiteral("versionId"), item.versionId);
            const auto signedReq = quesail::signS3Request(task.profile, "GET", item.bucket, item.objectKey, query);
            req = makeSignedNetworkRequest(signedReq);
        }
        if (existingBytes > 0)
            req.setRawHeader("Range", QStringLiteral("bytes=%1-").arg(existingBytes).toLatin1());

        auto *reply = network_->get(req);
        configureReplySsl(reply, task.profile.ignoreSslErrors);
        applyReadThrottle(reply);
        active_[id].reply = reply;

        connect(reply, &QNetworkReply::readyRead, this, [this, id, reply] {
            if (!active_.contains(id)) return;
            auto &t = active_[id];
            if (!t.file || t.pauseRequested || t.cancelRequested) return;
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status >= 400) return;
            if (!t.headerHandled) {
                t.headerHandled = true;
                if (t.appendMode && status == 200) {
                    // Server ignored Range header; restart from byte 0
                    t.file->resize(0);
                    t.file->seek(0);
                    t.resumeOffset = 0;
                    t.appendMode = false;
                }
            }
            const QByteArray chunk = reply->readAll();
            if (!chunk.isEmpty()) {
                t.file->write(chunk);
                const qint64 cur = t.file->size();
                updateSpeedMetrics(id, cur);
                emit itemsChanged();
            }
        });
        connect(reply, &QNetworkReply::downloadProgress, this, [this, id](qint64 got, qint64 total) {
            if (!active_.contains(id)) return;
            const int i = findIndex(id);
            if (i >= 0 && total > 0) {
                const qint64 base = active_.value(id).appendMode ? active_.value(id).resumeOffset : 0;
                items_[i].totalBytes = base + total;
                updateSpeedMetrics(id, std::max(items_[i].transferredBytes, base + got));
                emit itemsChanged();
            }
        });
        connect(reply, &QNetworkReply::finished, this, [this, id, reply] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            const QByteArray rest = reply->readAll();
            const QString etag = normalizedHexEtag(reply->rawHeader("ETag"));
            reply->deleteLater();
            if (!active_.contains(id)) return;
            auto &t = active_[id];
            if (t.pauseRequested || t.cancelRequested) return;
            const int i = findIndex(id);
            if (err != QNetworkReply::NoError || status >= 400) {
                const QString detail = quesail::parseS3ErrorXml(rest).friendlySummary();
                finishItem(id, ObjectStorageTransferStatus::Failed, detail.isEmpty() ? errStr : detail, false);
                return;
            }
            const QString finalPath = (i >= 0) ? items_.at(i).localPath : QString{};
            const QString partPathLocal = t.partFilePath;
            if (t.file) {
                if (!t.headerHandled && t.appendMode && status == 200) {
                    t.file->resize(0);
                    t.file->seek(0);
                }
                if (!rest.isEmpty()) t.file->write(rest);
                t.file->flush();
                if (i >= 0) {
                    items_[i].totalBytes = t.file->size();
                    items_[i].transferredBytes = t.file->size();
                }
                t.file->close();
                t.file->deleteLater();
                t.file = nullptr;
            }
            bool verified = false;
            if (isSimpleMd5Hex(etag)) {
                const QString md5 = computeFileMd5Hex(partPathLocal);
                if (!md5.isEmpty() && md5 != etag) {
                    finishItem(id, ObjectStorageTransferStatus::Failed,
                               quesail::trText(QStringLiteral("ETag 校验不一致，请重试下载")), false);
                    return;
                }
                verified = (md5 == etag);
            }
            if (!finalPath.isEmpty()) {
                if (QFile::exists(finalPath)) QFile::remove(finalPath);
                if (!QFile::rename(partPathLocal, finalPath)) {
                    finishItem(id, ObjectStorageTransferStatus::Failed,
                               quesail::trText(QStringLiteral("无法重命名临时下载文件")), false);
                    return;
                }
            }
            if (i >= 0) items_[i].checksumVerified = verified;
            finishItem(id, ObjectStorageTransferStatus::Succeeded);
        });
    } catch (const std::exception &ex) {
        finishItem(id, ObjectStorageTransferStatus::Failed, QString::fromUtf8(ex.what()), false);
    }
}

void ObjectStorageTransferManager::finishItem(const QString &id,
                                              ObjectStorageTransferStatus status,
                                              const QString &error,
                                              bool removePartFile) {
    auto it = active_.find(id);
    if (it != active_.end()) {
        if (it->file) {
            if (it->file->isOpen()) it->file->close();
            if (removePartFile) it->file->remove();
            it->file->deleteLater();
        } else if (removePartFile && !it->partFilePath.isEmpty()) {
            QFile::remove(it->partFilePath);
        }
        active_.erase(it);
    }
    const int idx = findIndex(id);
    if (idx >= 0) {
        items_[idx].status = status;
        items_[idx].error = error;
        items_[idx].bytesPerSecond = 0.0;
        items_[idx].etaSeconds = -1;
        emit transferFinished(id, status == ObjectStorageTransferStatus::Succeeded,
                              items_.at(idx).bucket, items_.at(idx).objectKey, error);
    }
    emit itemsChanged();
    pumpQueue();
}

// ============================================================================
// ObjectStorageTransferPanel
// ============================================================================

ObjectStorageTransferPanel::ObjectStorageTransferPanel(ObjectStorageTransferManager *manager,
                                                       QWidget *parent)
    : QFrame(parent), manager_(manager) {
    setObjectName(QStringLiteral("objectStorageTransferPanel"));
    setFrameShape(QFrame::StyledPanel);
    setMinimumHeight(110);
    setMaximumHeight(240);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 6, 10, 6);
    root->setSpacing(6);

    auto *header = new QHBoxLayout;
    header->setSpacing(8);
    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("传输队列")), this);
    quesail::ui::applyRelativeFont(summaryLabel_, 0, true);

    auto *limitLbl = new QLabel(quesail::trText(QStringLiteral("限速")), this);
    speedLimitSelect_ = new Select(this);
    speedLimitSelect_->addItem(quesail::trText(QStringLiteral("不限速")), qint64(0));
    speedLimitSelect_->addItem(QStringLiteral("512 KiB/s"), qint64(512 * 1024));
    speedLimitSelect_->addItem(QStringLiteral("2 MiB/s"), qint64(2 * 1024 * 1024));
    speedLimitSelect_->addItem(QStringLiteral("10 MiB/s"), qint64(10 * 1024 * 1024));
    speedLimitSelect_->addItem(QStringLiteral("50 MiB/s"), qint64(50 * 1024 * 1024));

    cancelAllBtn_ = new PushButton(quesail::trText(QStringLiteral("取消全部")), this);
    cancelAllBtn_->setIcon(quesail::ui::quickActionIcon(QuickActionIcon::Stop, false));
    clearBtn_ = new PushButton(quesail::trText(QStringLiteral("清理已完成")), this);
    clearBtn_->setIcon(quesail::ui::quickActionIcon(QuickActionIcon::Erase, false));

    header->addWidget(summaryLabel_);
    header->addStretch(1);
    header->addWidget(limitLbl);
    header->addWidget(speedLimitSelect_);
    header->addWidget(cancelAllBtn_);
    header->addWidget(clearBtn_);
    root->addLayout(header);

    scroll_ = new QScrollArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    listBox_ = new QWidget(scroll_);
    listLayout_ = new QVBoxLayout(listBox_);
    listLayout_->setContentsMargins(0, 0, 0, 0);
    listLayout_->setSpacing(4);
    listLayout_->addStretch(1);
    scroll_->setWidget(listBox_);
    root->addWidget(scroll_, 1);

    if (manager_) {
        connect(manager_, &ObjectStorageTransferManager::itemsChanged, this, &ObjectStorageTransferPanel::rebuildRows);
        connect(cancelAllBtn_, &QPushButton::clicked, manager_, &ObjectStorageTransferManager::cancelAll);
        connect(clearBtn_, &QPushButton::clicked, manager_, &ObjectStorageTransferManager::clearFinished);
        connect(speedLimitSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
            if (manager_) manager_->setBandwidthLimitBytesPerSec(speedLimitSelect_->currentData().toLongLong());
        });
    }

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    rebuildRows();
}

void ObjectStorageTransferPanel::changeEvent(QEvent *event) {
    QFrame::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ObjectStorageTransferPanel::applyTheme() {
    if (applyingTheme_) return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QFrame#objectStorageTransferPanel { background-color: %1; border-top: 1px solid %2; }"
        "QProgressBar { background-color: %3; border: 1px solid %2; border-radius: 4px; height: 8px; text-align: center; }"
        "QProgressBar::chunk { background-color: %4; border-radius: 3px; }")
        .arg(c.bgSurface, c.borderSubtle, c.bgSubtle, c.accent));
    if (summaryLabel_)
        summaryLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textPrimary));
}

void ObjectStorageTransferPanel::rebuildRows() {
    if (!listLayout_ || !listBox_ || !summaryLabel_ || !cancelAllBtn_ || !clearBtn_) return;
    while (listLayout_->count() > 0) {
        QLayoutItem *li = listLayout_->takeAt(0);
        if (QWidget *w = li->widget()) w->deleteLater();
        delete li;
    }

    const auto all = manager_ ? manager_->items() : QVector<ObjectStorageTransferItem>{};
    const int active = manager_ ? manager_->activeCount() : 0;
    summaryLabel_->setText(quesail::trText(QStringLiteral("传输队列（%1 进行中 / 共 %2 项）")).arg(active).arg(all.size()));
    cancelAllBtn_->setEnabled(active > 0);
    clearBtn_->setEnabled(int(all.size()) > active);

    const auto &c = quesail::activeThemeSpec().colors;
    if (all.isEmpty()) {
        auto *empty = new QLabel(quesail::trText(QStringLiteral("暂无传输任务")), listBox_);
        empty->setAlignment(Qt::AlignCenter);
        empty->setStyleSheet(QStringLiteral("QLabel { color: %1; padding: 12px; }").arg(c.textMuted));
        listLayout_->addWidget(empty);
        listLayout_->addStretch(1);
        return;
    }

    for (const auto &item : all) {
        auto *row = new QFrame(listBox_);
        auto *hl = new QHBoxLayout(row);
        hl->setContentsMargins(6, 3, 6, 3);
        hl->setSpacing(6);

        auto *dirIcon = new QLabel(row);
        dirIcon->setFixedSize(16, 16);
        const auto ic = (item.kind == ObjectStorageTransferKind::Upload) ? QuickActionIcon::Up : QuickActionIcon::Down;
        dirIcon->setPixmap(quesail::ui::quickActionIcon(ic, false).pixmap(14, 14));
        hl->addWidget(dirIcon);

        auto *nameLbl = new QLabel(item.objectKey, row);
        nameLbl->setProperty("i18nSkip", true);
        nameLbl->setMinimumWidth(160);
        nameLbl->setMaximumWidth(250);
        nameLbl->setToolTip(item.bucket + QLatin1Char('/') + item.objectKey);
        hl->addWidget(nameLbl);

        auto *bar = new QProgressBar(row);
        bar->setTextVisible(false);
        bar->setFixedHeight(8);
        if (item.totalBytes > 0) {
            bar->setRange(0, 100);
            bar->setValue(int(std::clamp<qint64>(item.transferredBytes * 100 / item.totalBytes, 0, 100)));
        } else {
            bar->setRange(0, item.status == ObjectStorageTransferStatus::Succeeded ? 100 : 0);
            bar->setValue(item.status == ObjectStorageTransferStatus::Succeeded ? 100 : 0);
        }
        hl->addWidget(bar, 1);

        auto *sizeLbl = new QLabel(
            item.totalBytes > 0
                ? QStringLiteral("%1 / %2").arg(formatTransferBytes(item.transferredBytes), formatTransferBytes(item.totalBytes))
                : formatTransferBytes(item.transferredBytes),
            row);
        sizeLbl->setProperty("i18nSkip", true);
        sizeLbl->setMinimumWidth(115);
        sizeLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        sizeLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textSecondary));
        hl->addWidget(sizeLbl);

        auto *statusLbl = new QLabel(transferStatusText(item), row);
        statusLbl->setProperty("i18nSkip", true);
        statusLbl->setMinimumWidth(120);
        statusLbl->setMaximumWidth(220);
        const QString statusColor = (item.status == ObjectStorageTransferStatus::Succeeded) ? c.success
            : (item.status == ObjectStorageTransferStatus::Failed) ? c.danger
            : (item.status == ObjectStorageTransferStatus::Paused) ? c.warning
            : (item.status == ObjectStorageTransferStatus::Running) ? c.accentText : c.textMuted;
        statusLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(statusColor));
        statusLbl->setToolTip(transferStatusText(item));
        hl->addWidget(statusLbl);

        const QString itemId = item.id;
        if (item.status == ObjectStorageTransferStatus::Queued || item.status == ObjectStorageTransferStatus::Running) {
            auto *pauseBtn = new PushButton(quesail::trText(QStringLiteral("暂停")), row);
            connect(pauseBtn, &QPushButton::clicked, this, [this, itemId] {
                if (manager_) manager_->pauseItem(itemId);
            });
            hl->addWidget(pauseBtn);
            auto *cancelBtn = new PushButton(quesail::trText(QStringLiteral("取消")), row);
            connect(cancelBtn, &QPushButton::clicked, this, [this, itemId] {
                if (manager_) manager_->cancelItem(itemId);
            });
            hl->addWidget(cancelBtn);
        } else if (item.status == ObjectStorageTransferStatus::Paused) {
            auto *resumeBtn = new PushButton(quesail::trText(QStringLiteral("继续")), row);
            connect(resumeBtn, &QPushButton::clicked, this, [this, itemId] {
                if (manager_) manager_->resumeItem(itemId);
            });
            hl->addWidget(resumeBtn);
            auto *cancelBtn = new PushButton(quesail::trText(QStringLiteral("取消")), row);
            connect(cancelBtn, &QPushButton::clicked, this, [this, itemId] {
                if (manager_) manager_->cancelItem(itemId);
            });
            hl->addWidget(cancelBtn);
        } else if (item.status == ObjectStorageTransferStatus::Failed || item.status == ObjectStorageTransferStatus::Cancelled) {
            auto *retryBtn = new PushButton(quesail::trText(QStringLiteral("重试")), row);
            connect(retryBtn, &QPushButton::clicked, this, [this, itemId] {
                if (manager_) manager_->retryItem(itemId);
            });
            hl->addWidget(retryBtn);
        }
        listLayout_->addWidget(row);
    }
    listLayout_->addStretch(1);
}

} // namespace quesail::ui
