// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/sftp_sync_ops.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>
#include <functional>

class QLabel;
class QPlainTextEdit;
class QScrollArea;
class QStackedWidget;
class QTextBrowser;
class QTreeWidget;

namespace quesail::ui {

class SftpSyncDialog final : public Dialog {
    Q_OBJECT
public:
    using ExecuteCallback = std::function<void(const QVector<SftpSyncItem> &items,
                                               SftpSyncDirection direction)>;

    explicit SftpSyncDialog(const QString &localDir,
                            const QString &remoteDir,
                            const QVector<SftpSyncFileEntry> &localEntries,
                            const QVector<SftpSyncFileEntry> &remoteEntries,
                            ExecuteCallback onExecute = {},
                            QWidget *parent = nullptr);

    void setEntries(const QVector<SftpSyncFileEntry> &localEntries,
                    const QVector<SftpSyncFileEntry> &remoteEntries);
    void recomputeDiff();

    QVector<SftpSyncItem> allItems() const { return items_; }
    QVector<SftpSyncItem> selectedItems() const;
    SftpSyncDirection currentDirection() const;
    bool isMirrorMode() const;
    bool isAddOnlyMode() const;
    QStringList excludeGlobs() const;

private:
    void applyTheme();
    void populateTable();
    void updateSummary();

    QString localDir_;
    QString remoteDir_;
    QVector<SftpSyncFileEntry> localEntries_;
    QVector<SftpSyncFileEntry> remoteEntries_;
    QVector<SftpSyncItem> items_;
    ExecuteCallback onExecute_;

    Select *directionSelect_ = nullptr;
    Select *modeSelect_ = nullptr;
    TextInput *excludeInput_ = nullptr;
    QTreeWidget *diffTree_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    Button *executeBtn_ = nullptr;
    bool applyingTheme_ = false;
};

class SftpPreviewDialog final : public Dialog {
    Q_OBJECT
public:
    using SaveCallback = std::function<void(const QByteArray &content)>;

    explicit SftpPreviewDialog(const QString &remotePath,
                               const QByteArray &data,
                               SaveCallback onSave = {},
                               QWidget *parent = nullptr);

    SftpPreviewKind previewKind() const { return kind_; }
    QString displayedText() const;
    bool isMarkdownSourceMode() const { return markdownSourceMode_; }
    void toggleMarkdownMode();
    void formatJsonText();

private:
    void applyTheme();
    void buildContent(const QByteArray &data);

    QString remotePath_;
    SftpPreviewKind kind_ = SftpPreviewKind::Text;
    QString rawText_;
    SaveCallback onSave_;
    bool markdownSourceMode_ = false;
    bool applyingTheme_ = false;

    QLabel *kindBadge_ = nullptr;
    QLabel *metaLabel_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QScrollArea *imageScroll_ = nullptr;
    QLabel *imageLabel_ = nullptr;
    QTextBrowser *markdownView_ = nullptr;
    QPlainTextEdit *textEditor_ = nullptr;
    Button *toggleMdBtn_ = nullptr;
    Button *formatJsonBtn_ = nullptr;
    Button *saveBtn_ = nullptr;
};

class SftpChmodDialog final : public Dialog {
    Q_OBJECT
public:
    explicit SftpChmodDialog(const QStringList &remotePaths,
                             int initialMode = 0644,
                             const QString &initialOwner = {},
                             const QString &initialGroup = {},
                             QWidget *parent = nullptr);

    SftpChmodSpec spec() const;
    QString octalMode() const;
    QStringList generatedCommands() const;
    void setRecursive(bool recursive);
    void setOwnerGroup(const QString &owner, const QString &group);

private:
    void applyTheme();
    void refreshPreview();

    QStringList remotePaths_;
    CheckBox *boxes_[3][3] = {};
    CheckBox *recursiveBox_ = nullptr;
    TextInput *ownerInput_ = nullptr;
    TextInput *groupInput_ = nullptr;
    QLabel *octalLabel_ = nullptr;
    QPlainTextEdit *commandPreview_ = nullptr;
    bool applyingTheme_ = false;
};

bool showSftpEditConflictDialog(QWidget *parent,
                                const QString &titlePath,
                                const QByteArray &baseContent,
                                const QByteArray &remoteContent,
                                const QByteArray &localContent);

class SftpBookmarksRateBar final : public QWidget {
    Q_OBJECT
public:
    explicit SftpBookmarksRateBar(QWidget *parent = nullptr);

    void setStoreContext(const QString &storePath, const QString &profileId);
    void setCurrentRemotePathProvider(std::function<QString()> provider);
    void reloadBookmarks();
    qint64 currentRateLimitBytesPerSec() const;
    QVector<SftpBookmarkEntry> bookmarks() const { return bookmarks_; }
    bool addCurrentBookmark(const QString &remotePath, const QString &label = {});
    bool removeBookmarkAt(int index);

signals:
    void bookmarkJumpRequested(const QString &remotePath);
    void rateLimitChanged(qint64 bytesPerSec);

private:
    void applyTheme();
    void refreshCombo();

    QString storePath_;
    QString profileId_;
    std::function<QString()> pathProvider_;
    QVector<SftpBookmarkEntry> bookmarks_;

    Select *bookmarkSelect_ = nullptr;
    Button *jumpBtn_ = nullptr;
    Button *addBtn_ = nullptr;
    Button *removeBtn_ = nullptr;
    Select *rateSelect_ = nullptr;
    bool applyingTheme_ = false;
};

} // namespace quesail::ui
