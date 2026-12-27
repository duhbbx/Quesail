// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/object_storage.hpp"

#include <QPointer>
#include <QWidget>

class QEvent;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QScrollArea;
class QStackedWidget;
class QTabWidget;
class QTableWidget;
class QTextBrowser;
class QTreeWidget;

namespace quesail::ui {

class ObjectStorageInspector final : public QWidget {
    Q_OBJECT

public:
    explicit ObjectStorageInspector(QWidget *parent = nullptr);
    ~ObjectStorageInspector() override;

    void clearObject();
    void inspectObject(const quesail::ObjectStorageProfile &profile,
                       const QString &bucket,
                       const quesail::ObjectStorageEntry &entry);
    void abortPending();

signals:
    void objectUpdated(const QString &bucket, const QString &objectKey);
    void downloadVersionRequested(const QString &bucket,
                                  const QString &objectKey,
                                  const QString &versionId);
    void statusMessage(const QString &text, const QString &tone);

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupPreviewTab();
    void setupMetadataTab();
    void setupTagsTab();
    void setupVersionsTab();

    void loadPreview(quint64 seq);
    void loadZipPreview(quint64 seq);
    void loadMetadata(quint64 seq);
    void loadObjectAcl(quint64 seq);
    void loadTags(quint64 seq);
    void loadVersions(quint64 seq);

    void savePreviewEdit();
    void saveMetadata();
    void applyObjectAcl();
    void addMetadataRow(const QString &key = {}, const QString &value = {});
    void addTagRow(const QString &key = {}, const QString &value = {});
    void saveTags();
    void deleteSelectedVersion();

    void trackReply(QNetworkReply *reply);
    void setBanner(const QString &text, const QString &tone = {});
    void applyTheme();

    QNetworkAccessManager *network_ = nullptr;
    QVector<QPointer<QNetworkReply>> pendingReplies_;
    quesail::ObjectStorageProfile profile_;
    QString bucket_;
    quesail::ObjectStorageEntry entry_;
    QByteArray loadedContentType_;
    bool hasObject_ = false;
    bool editablePreview_ = false;
    quint64 requestSeq_ = 0;
    bool applyingTheme_ = false;
    bool uiReady_ = false;

    QLabel *titleLabel_ = nullptr;
    QLabel *subtitleLabel_ = nullptr;
    QLabel *bannerLabel_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    // Preview tab
    QStackedWidget *previewStack_ = nullptr;
    QPlainTextEdit *previewEdit_ = nullptr;
    QScrollArea *imageScroll_ = nullptr;
    QLabel *imageLabel_ = nullptr;
    QLabel *imageInfoLabel_ = nullptr;
    QWidget *imageProcessBar_ = nullptr;
    QPlainTextEdit *hexEdit_ = nullptr;
    QTextBrowser *markdownView_ = nullptr;
    PushButton *mdToggleBtn_ = nullptr;
    QTreeWidget *zipTree_ = nullptr;
    PushButton *saveEditBtn_ = nullptr;
    PushButton *copyPreviewBtn_ = nullptr;
    PushButton *reloadPreviewBtn_ = nullptr;

    // Metadata tab
    QTreeWidget *systemMetaTree_ = nullptr;
    QTableWidget *editableMetaTable_ = nullptr;
    Select *aclSelect_ = nullptr;
    PushButton *saveMetaBtn_ = nullptr;
    PushButton *applyAclBtn_ = nullptr;

    // Tags tab
    QTableWidget *tagsTable_ = nullptr;
    PushButton *saveTagsBtn_ = nullptr;

    // Versions tab
    QTreeWidget *versionsTree_ = nullptr;
    PushButton *downloadVersionBtn_ = nullptr;
    PushButton *deleteVersionBtn_ = nullptr;
    QVector<quesail::ObjectStorageVersionEntry> versions_;
};

} // namespace quesail::ui
