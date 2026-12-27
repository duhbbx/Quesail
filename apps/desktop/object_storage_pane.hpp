// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_storage.hpp"
#include "workspace_pane.hpp"

#include <QPointer>
#include <QVector>

class QCheckBox;
class QComboBox;
class QDragEnterEvent;
class QDropEvent;
class QEvent;
class QFrame;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QNetworkAccessManager;
class QNetworkReply;
class QSortFilterProxyModel;
class QSplitter;
class QStandardItemModel;
class QToolButton;
class QTreeView;

namespace quesail::ui {
class ObjectStorageInspector;
class ObjectStorageTransferManager;
class ObjectStorageTransferPanel;
} // namespace quesail::ui

class ObjectStoragePane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit ObjectStoragePane(const QString &dataDirectory, QWidget *parent = nullptr);
    explicit ObjectStoragePane(const quesail::ConnectionProfile &profile,
                               const QString &initialBucket = {},
                               QWidget *parent = nullptr);
    ~ObjectStoragePane() override;

    QJsonObject sessionState() const override;

protected:
    void changeEvent(QEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    void loadProfiles();
    void saveProfiles();
    void applyProfileToForm(const quesail::ObjectStorageProfile &profile);
    quesail::ObjectStorageProfile currentFormProfile() const;
    void updateProviderPresets(quesail::ObjectStorageProvider provider, bool applyDefaults);
    void updateHeaderBadge();
    void rebuildBreadcrumbs();
    void updateFilterAndSummary();
    void updateSelectionActions();
    void applyTheme();

    void listBuckets();
    void openCreateBucketDialog();
    void openBucketSettingsDialog(const QString &bucket = {});
    void deleteBucketWithConfirm(const QString &bucket);
    void listObjects(const QString &bucket, const QString &prefix, const QString &continuationToken = {});
    void populateObjectModel();
    void selectedObjectEntries(QVector<quesail::ObjectStorageEntry> &out) const;
    quesail::ObjectStorageEntry currentSelectedEntry(bool *ok = nullptr) const;
    void inspectCurrentObject();

    void uploadObjectFiles();
    void uploadObjectFolder();
    void enqueueLocalDropPaths(const QStringList &paths);
    void downloadSelectedObjects();
    void downloadFolderRecursive(const QString &bucket, const QString &prefix, const QString &localDir,
                                 const QString &token = {}, const QString &rootPrefix = {});
    void createFolder();
    void openCopyMoveDialog(bool defaultMove);
    void openPresignDialog();
    void copySelectedUri(bool publicUrl);
    void deleteSelectedObjects();
    void executeBatchDelete(const QString &bucket, const QStringList &keys);
    void collectFolderKeysForDelete(const QString &bucket, const QString &prefix,
                                    const QString &token, const QStringList &accumulated);
    void abortActiveReply();
    void setBusyState(bool busy, const QString &status = {}, const QString &tone = {});
    void attachSslHandler(QNetworkReply *reply);

    QString dataDirectory_;
    QVector<quesail::ObjectStorageProfile> profiles_;
    QNetworkAccessManager *network_ = nullptr;
    QPointer<QNetworkReply> activeReply_;
    QString currentBucket_;
    QString currentPrefix_;
    QString nextContinuationToken_;
    bool listTruncated_ = false;
    QVector<quesail::ObjectStorageEntry> entries_;
    QStringList bucketNames_;

    bool boundMode_ = false;
    QString boundInitialBucket_;
    bool applyingTheme_ = false;
    bool updatingForm_ = false;
    bool uiReady_ = false;

    // Header
    QLabel *providerIconLabel_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLabel *providerBadge_ = nullptr;
    QLabel *endpointSubtitle_ = nullptr;
    QComboBox *profileCombo_ = nullptr;
    QToolButton *connectBtn_ = nullptr;
    QToolButton *bucketSettingsBtn_ = nullptr;
    QToolButton *transferToggleBtn_ = nullptr;
    QToolButton *stopBtn_ = nullptr;

    // Connection form (standalone mode)
    QWidget *connBox_ = nullptr;
    QComboBox *providerCombo_ = nullptr;
    QComboBox *presetCombo_ = nullptr;
    QLineEdit *nameEdit_ = nullptr;
    QLineEdit *endpointEdit_ = nullptr;
    QLineEdit *regionEdit_ = nullptr;
    QLineEdit *accessKeyEdit_ = nullptr;
    QLineEdit *secretKeyEdit_ = nullptr;
    QLineEdit *sessionTokenEdit_ = nullptr;
    QLineEdit *customDomainEdit_ = nullptr;
    QCheckBox *pathStyleCheck_ = nullptr;
    QCheckBox *tlsCheck_ = nullptr;
    QCheckBox *ignoreSslCheck_ = nullptr;

    // Bucket sidebar
    QLineEdit *bucketFilterEdit_ = nullptr;
    QListWidget *bucketList_ = nullptr;

    // Center object browser
    QWidget *breadcrumbBar_ = nullptr;
    QHBoxLayout *breadcrumbLayout_ = nullptr;
    QLineEdit *prefixEdit_ = nullptr;
    QLineEdit *objectFilterEdit_ = nullptr;
    QComboBox *kindFilterCombo_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QToolButton *downloadBtn_ = nullptr;
    QToolButton *shareBtn_ = nullptr;
    QToolButton *copyMoveBtn_ = nullptr;
    QToolButton *deleteBtn_ = nullptr;
    QToolButton *loadMoreBtn_ = nullptr;
    QTreeView *objectGrid_ = nullptr;
    QStandardItemModel *objectModel_ = nullptr;
    QSortFilterProxyModel *proxyModel_ = nullptr;

    // Right inspector & bottom transfer drawer
    QSplitter *mainSplitter_ = nullptr;
    quesail::ui::ObjectStorageInspector *inspector_ = nullptr;
    quesail::ui::ObjectStorageTransferManager *transferManager_ = nullptr;
    quesail::ui::ObjectStorageTransferPanel *transferPanel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
};
