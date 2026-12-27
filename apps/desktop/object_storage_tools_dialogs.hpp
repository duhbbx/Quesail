// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/object_storage.hpp"

#include <QPointer>
#include <QStringList>
#include <QVector>

class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QTabWidget;
class QTableWidget;
class QTreeWidget;

namespace quesail::ui {

class ObjectStorageSearchDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ObjectStorageSearchDialog(const quesail::ObjectStorageProfile &profile,
                                       const QString &bucket,
                                       const QString &initialPrefix,
                                       QWidget *parent = nullptr);
    ~ObjectStorageSearchDialog() override;

signals:
    void locateObjectRequested(const QString &bucket, const QString &objectKey);

private:
    void startSearch();
    void stopSearch();
    void scanPage(const QString &token);
    void appendIfMatched(const quesail::ObjectStorageEntry &e);

    quesail::ObjectStorageProfile profile_;
    QString bucket_;
    QNetworkAccessManager *network_ = nullptr;
    QPointer<QNetworkReply> activeReply_;
    bool cancelled_ = false;
    int scanned_ = 0;

    TextInput *prefixEdit_ = nullptr;
    TextInput *patternEdit_ = nullptr;
    NumberInput *minSizeMbSpin_ = nullptr;
    NumberInput *maxSizeMbSpin_ = nullptr;
    Select *storageClassSelect_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QTreeWidget *resultsTree_ = nullptr;
    PushButton *searchBtn_ = nullptr;
    PushButton *stopBtn_ = nullptr;
};

class ObjectStorageAnalyticsDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ObjectStorageAnalyticsDialog(const quesail::ObjectStorageProfile &profile,
                                          const QString &bucket,
                                          const QString &initialPrefix,
                                          QWidget *parent = nullptr);
    ~ObjectStorageAnalyticsDialog() override;

signals:
    void locateObjectRequested(const QString &bucket, const QString &objectKey);

private:
    void startScan();
    void stopScan();
    void scanPage(const QString &token);
    void rebuildReport();

    quesail::ObjectStorageProfile profile_;
    QString bucket_;
    QString prefix_;
    QNetworkAccessManager *network_ = nullptr;
    QPointer<QNetworkReply> activeReply_;
    bool cancelled_ = false;
    QVector<quesail::ObjectStorageEntry> scanned_;

    QLabel *kpiObjects_ = nullptr;
    QLabel *kpiBytes_ = nullptr;
    QLabel *kpiMax_ = nullptr;
    QLabel *kpiDirs_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QTreeWidget *dirTree_ = nullptr;
    QTreeWidget *extTree_ = nullptr;
    QTreeWidget *classTree_ = nullptr;
    QTreeWidget *topTree_ = nullptr;
    PushButton *scanBtn_ = nullptr;
    PushButton *stopBtn_ = nullptr;
};

class ObjectStorageBatchOpsDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ObjectStorageBatchOpsDialog(const quesail::ObjectStorageProfile &profile,
                                         const QString &bucket,
                                         const QStringList &objectKeys,
                                         QWidget *parent = nullptr);

signals:
    void batchCompleted(int succeeded, int failed);

private:
    void applyStorageClass();
    void applyRestoreArchive();
    void applyHeadersMetadata();
    void applyTags();
    void applyAcl();
    void recordResult(bool ok, const QString &err = {});

    quesail::ObjectStorageProfile profile_;
    QString bucket_;
    QStringList keys_;
    QNetworkAccessManager *network_ = nullptr;
    int pending_ = 0;
    int succeeded_ = 0;
    int failed_ = 0;

    Select *storageClassSelect_ = nullptr;
    NumberInput *restoreDaysSpin_ = nullptr;
    Select *restoreTierSelect_ = nullptr;
    TextInput *cacheControlEdit_ = nullptr;
    TextInput *contentTypeEdit_ = nullptr;
    QTableWidget *metaTable_ = nullptr;
    QTableWidget *tagsTable_ = nullptr;
    Select *aclSelect_ = nullptr;
    QLabel *statusLabel_ = nullptr;
};

} // namespace quesail::ui
