// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/object_storage.hpp"

#include <QMap>
#include <QStringList>
#include <QVector>

class QLabel;
class QNetworkAccessManager;
class QTreeWidget;

namespace quesail::ui {

class ObjectStorageTransferManager;

enum class SyncDirection {
    LocalToCloud,
    CloudToLocal,
    CloudToCloud
};

enum class SyncPolicy {
    Incremental,
    Mirror,
    AddOnly
};

enum class SyncActionKind {
    Upload,
    Download,
    Copy,
    Delete,
    Skip
};

struct SyncEntrySnapshot {
    QString relativePath;
    qint64 size = 0;
    QString etag;
    QString localPath;
    QString remoteKey;
};

struct SyncDiffItem {
    QString relativePath;
    SyncActionKind action = SyncActionKind::Skip;
    qint64 sourceSize = 0;
    qint64 targetSize = 0;
    QString sourceKeyOrPath;
    QString targetKeyOrPath;
    QString reason;
};

// Pure diff planner (exported for unit tests).
QVector<SyncDiffItem> computeObjectSyncDiff(const QVector<SyncEntrySnapshot> &source,
                                            const QVector<SyncEntrySnapshot> &target,
                                            SyncDirection direction,
                                            SyncPolicy policy,
                                            const QStringList &excludeGlobs = {});

class ObjectStorageSyncDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ObjectStorageSyncDialog(const quesail::ObjectStorageProfile &sourceProfile,
                                     const QString &bucket,
                                     const QString &prefix,
                                     const QVector<quesail::ObjectStorageProfile> &savedProfiles,
                                     ObjectStorageTransferManager *transferManager,
                                     QWidget *parent = nullptr);

signals:
    void syncQueued(int count);

private:
    void updateModeWidgets();
    void scanDifferences();
    void executeSelected();
    void listRemoteRecursive(const quesail::ObjectStorageProfile &profile,
                             const QString &bucket,
                             const QString &prefix,
                             const QString &token,
                             QVector<SyncEntrySnapshot> *out,
                             bool isSource);
    void finishScanSide(bool isSource);
    void populateDiffTree();
    void runCrossCloudCopy(const SyncDiffItem &item,
                           const quesail::ObjectStorageProfile &srcProf,
                           const QString &srcBucket,
                           const quesail::ObjectStorageProfile &dstProf,
                           const QString &dstBucket);

    quesail::ObjectStorageProfile sourceProfile_;
    QString sourceBucket_;
    QString sourcePrefix_;
    QVector<quesail::ObjectStorageProfile> savedProfiles_;
    ObjectStorageTransferManager *transferManager_ = nullptr;
    QNetworkAccessManager *network_ = nullptr;

    Select *directionSelect_ = nullptr;
    Select *policySelect_ = nullptr;
    TextInput *localDirEdit_ = nullptr;
    PushButton *browseDirBtn_ = nullptr;
    Select *targetProfileSelect_ = nullptr;
    TextInput *targetBucketEdit_ = nullptr;
    TextInput *targetPrefixEdit_ = nullptr;
    TextInput *excludeEdit_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QTreeWidget *diffTree_ = nullptr;
    PushButton *scanBtn_ = nullptr;
    PushButton *execBtn_ = nullptr;

    QVector<SyncEntrySnapshot> sourceEntries_;
    QVector<SyncEntrySnapshot> targetEntries_;
    QVector<SyncDiffItem> diffItems_;
    bool srcDone_ = false;
    bool dstDone_ = false;
    QString activeLocalDir_;
};

} // namespace quesail::ui
