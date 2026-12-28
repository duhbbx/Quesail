// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/local_kv_reader.hpp"

#include <QByteArray>
#include <QString>
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableView;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {

class Button;
class HexViewerWidget;
class TextInput;

/**
 * Read-only desktop workspace pane for browsing BoltDB / bbolt files and
 * LevelDB / RocksDB data directories without blocking the GUI thread.
 */
class LocalKvBrowserPane final : public QWidget {
    Q_OBJECT

public:
    explicit LocalKvBrowserPane(QWidget *parent = nullptr);
    ~LocalKvBrowserPane() override;

    void openPath(const QString &path);
    QString currentPath() const { return currentPath_; }
    QString tabTitle() const;

    QTabWidget *inspectorTabs() const { return inspectorTabs_; }
    int addValueInspectorTab(const QString &title, QWidget *widget);
    QByteArray currentValueBytes() const { return currentValueBytes_; }

public slots:
    void refreshTheme();

signals:
    void currentValueChanged(const QByteArray &value);
    void tabTitleChanged(const QString &title);

private:
    class EntryModel;

    void chooseBoltDbFile();
    void chooseLsmDirectory();
    void reloadStore();
    void startScan(bool append);
    void populateBucketTree(const QVector<quesail::LocalKvBucketInfo> &buckets,
                            quesail::LocalKvFormat format);
    void updateSummaryBadge(const quesail::LocalKvStoreInfo &info);
    void updateStatus(const QString &message, bool isError = false);
    void updateSelectionInspector(int row);
    void clearInspector();
    void setBusy(bool busy);

    QString currentPath_;
    QString selectedBucketPath_;
    quesail::LocalKvFormat currentFormat_ = quesail::LocalKvFormat::Unknown;
    QByteArray nextCursor_;
    bool hasMore_ = false;
    bool busy_ = false;
    quint64 requestGen_ = 0;
    QByteArray currentValueBytes_;

    Button *openBoltBtn_ = nullptr;
    Button *openLsmBtn_ = nullptr;
    Button *refreshBtn_ = nullptr;
    QLabel *summaryBadge_ = nullptr;
    QSplitter *mainSplitter_ = nullptr;
    QSplitter *rightSplitter_ = nullptr;
    QTreeWidget *bucketTree_ = nullptr;
    TextInput *prefixInput_ = nullptr;
    Button *searchBtn_ = nullptr;
    QTableView *entryTable_ = nullptr;
    EntryModel *entryModel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    Button *loadMoreBtn_ = nullptr;
    QTabWidget *inspectorTabs_ = nullptr;
    QPlainTextEdit *textPreview_ = nullptr;
    HexViewerWidget *hexViewer_ = nullptr;
};

} // namespace quesail::ui
