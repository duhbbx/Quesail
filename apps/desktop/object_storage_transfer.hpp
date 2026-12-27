// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_storage.hpp"

#include <QElapsedTimer>
#include <QFrame>
#include <QHash>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QVector>

class QEvent;
class QFile;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QScrollArea;
class QVBoxLayout;

namespace quesail::ui {

class PushButton;
class Select;

enum class ObjectStorageTransferKind {
    Upload,
    Download
};

enum class ObjectStorageTransferStatus {
    Queued,
    Running,
    Paused,
    Succeeded,
    Failed,
    Cancelled
};

struct ObjectStorageTransferItem {
    QString id;
    ObjectStorageTransferKind kind = ObjectStorageTransferKind::Upload;
    QString bucket;
    QString objectKey;
    QString localPath;
    QString versionId;
    QByteArray contentType;
    qint64 totalBytes = 0;
    qint64 transferredBytes = 0;
    ObjectStorageTransferStatus status = ObjectStorageTransferStatus::Queued;
    QString error;
    bool multipart = false;
    QString uploadId;
    int partsDone = 0;
    int partsTotal = 0;
    double bytesPerSecond = 0.0;
    int etaSeconds = -1;
    bool checksumVerified = false;
    int partConcurrency = 4;
};

class ObjectStorageTransferManager final : public QObject {
    Q_OBJECT

public:
    explicit ObjectStorageTransferManager(QObject *parent = nullptr);
    ~ObjectStorageTransferManager() override;

    void setConcurrencyLimit(int limit);
    void setPartConcurrency(int limit);
    void setBandwidthLimitBytesPerSec(qint64 bytesPerSec);
    qint64 bandwidthLimitBytesPerSec() const { return bandwidthLimitBytesPerSec_; }
    void setMultipartThresholdBytes(qint64 thresholdBytes);
    void setMultipartPartSizeBytes(qint64 partSizeBytes);

    QString enqueueUpload(const quesail::ObjectStorageProfile &profile,
                          const QString &bucket,
                          const QString &objectKey,
                          const QString &localPath,
                          const QByteArray &contentType = {});
    int enqueueUploadFolder(const quesail::ObjectStorageProfile &profile,
                            const QString &bucket,
                            const QString &basePrefix,
                            const QString &localDirPath);
    QString enqueueDownload(const quesail::ObjectStorageProfile &profile,
                            const QString &bucket,
                            const QString &objectKey,
                            const QString &localPath,
                            const QString &versionId = {});

    void pauseItem(const QString &id);
    void resumeItem(const QString &id);
    void cancelItem(const QString &id);
    void retryItem(const QString &id);
    void cancelAll();
    void clearFinished();

    int activeCount() const;
    QVector<ObjectStorageTransferItem> items() const;

signals:
    void itemsChanged();
    void transferFinished(const QString &id,
                          bool succeeded,
                          const QString &bucket,
                          const QString &objectKey,
                          const QString &error);

private:
    struct ActiveTask {
        quesail::ObjectStorageProfile profile;
        QPointer<QNetworkReply> reply;
        QHash<int, QPointer<QNetworkReply>> partReplies;
        QHash<int, qint64> partProgressBytes;
        QMap<int, QString> completedPartEtags;
        int nextPartNumber = 1;
        int totalParts = 0;
        QFile *file = nullptr;
        QString partFilePath;
        qint64 resumeOffset = 0;
        bool appendMode = false;
        bool headerHandled = false;
        bool cancelRequested = false;
        bool pauseRequested = false;
        bool completing = false;
        QElapsedTimer speedTimer;
        qint64 lastSampleBytes = 0;
        qint64 lastSampleMs = 0;
    };

    void pumpQueue();
    int findIndex(const QString &id) const;
    void updateSpeedMetrics(const QString &id, qint64 currentBytes);
    void startUpload(int idx);
    void startSinglePut(const QString &id);
    void startWebDavUpload(const QString &id);
    void startMultipartInitiate(const QString &id);
    void pumpMultipartParts(const QString &id);
    void completeMultipartUpload(const QString &id);
    void abortMultipartUpload(const quesail::ObjectStorageProfile &profile,
                              const QString &bucket,
                              const QString &objectKey,
                              const QString &uploadId);
    void startDownload(int idx);
    void finishItem(const QString &id, ObjectStorageTransferStatus status,
                    const QString &error = {}, bool removePartFile = false);
    void configureReplySsl(QNetworkReply *reply, bool ignoreSslErrors);
    void applyReadThrottle(QNetworkReply *reply);

    QNetworkAccessManager *network_ = nullptr;
    QVector<ObjectStorageTransferItem> items_;
    QHash<QString, quesail::ObjectStorageProfile> profiles_;
    QHash<QString, QMap<int, QString>> pausedPartEtags_;
    QHash<QString, ActiveTask> active_;
    int concurrencyLimit_ = 3;
    int partConcurrency_ = 4;
    qint64 bandwidthLimitBytesPerSec_ = 0;
    qint64 multipartThresholdBytes_ = 16LL * 1024 * 1024;
    qint64 multipartPartSizeBytes_ = 8LL * 1024 * 1024;
    bool destroying_ = false;
};

class ObjectStorageTransferPanel final : public QFrame {
    Q_OBJECT

public:
    explicit ObjectStorageTransferPanel(ObjectStorageTransferManager *manager,
                                        QWidget *parent = nullptr);

protected:
    void changeEvent(QEvent *event) override;

private:
    void rebuildRows();
    void applyTheme();

    ObjectStorageTransferManager *manager_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    Select *speedLimitSelect_ = nullptr;
    PushButton *cancelAllBtn_ = nullptr;
    PushButton *clearBtn_ = nullptr;
    QScrollArea *scroll_ = nullptr;
    QWidget *listBox_ = nullptr;
    QVBoxLayout *listLayout_ = nullptr;
    bool applyingTheme_ = false;
};

} // namespace quesail::ui
