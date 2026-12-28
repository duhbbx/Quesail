// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "local_kv_browser_pane.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "hex_viewer.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QAbstractTableModel>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kDefaultPageLimit = 200;
constexpr int kMaxPrettyJsonBytes = 512 * 1024;
constexpr int kBucketPathRole = Qt::UserRole + 1;

QString formatByteSize(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes < 1024)
        return quesail::trText(QStringLiteral("%1 B")).arg(bytes);
    if (bytes < 1024 * 1024)
        return quesail::trText(QStringLiteral("%1 KiB")).arg(QString::number(double(bytes) / 1024.0, 'f', 1));
    if (bytes < 1024LL * 1024 * 1024)
        return quesail::trText(QStringLiteral("%1 MiB")).arg(QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 2));
    return quesail::trText(QStringLiteral("%1 GiB"))
        .arg(QString::number(double(bytes) / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

QString formatInspectorText(const quesail::LocalKvEntry &entry) {
    if (entry.valueIsBinary)
        return entry.valuePreview;
    if (entry.value.size() <= kMaxPrettyJsonBytes && !entry.value.isEmpty()) {
        const QByteArray trimmed = entry.value.trimmed();
        if (!trimmed.isEmpty() && (trimmed.at(0) == '{' || trimmed.at(0) == '[')) {
            QJsonParseError parseErr;
            const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &parseErr);
            if (parseErr.error == QJsonParseError::NoError && !doc.isNull())
                return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
        }
    }
    return QString::fromUtf8(entry.value);
}

QColor resolveTokenColor(const QString &primary, const QString &fallback) {
    QColor c(primary);
    if (!c.isValid())
        c = QColor(fallback);
    return c;
}

} // namespace

class LocalKvBrowserPane::EntryModel final : public QAbstractTableModel {
public:
    enum Column {
        ColKey = 0,
        ColSize,
        ColType,
        ColSource,
        ColCount
    };

    explicit EntryModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : entries_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : ColCount;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= entries_.size())
            return {};
        const quesail::LocalKvEntry &entry = entries_.at(index.row());
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case ColKey:
                return entry.keyText;
            case ColSize:
                return entry.truncated
                           ? quesail::trText(QStringLiteral("%1 (已截断)")).arg(formatByteSize(entry.value.size()))
                           : formatByteSize(entry.value.size());
            case ColType:
                return entry.valueIsBinary ? quesail::trText(QStringLiteral("二进制"))
                                           : quesail::trText(QStringLiteral("文本"));
            case ColSource:
                if (entry.sequence > 0 && !entry.source.isEmpty())
                    return QStringLiteral("#%1 / %2").arg(entry.sequence).arg(entry.source);
                if (entry.sequence > 0)
                    return QStringLiteral("#%1").arg(entry.sequence);
                return entry.source;
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole && index.column() == ColKey)
            return entry.keyText;
        if (role == Qt::TextAlignmentRole && index.column() == ColSize)
            return QVariant(int(Qt::AlignRight | Qt::AlignVCenter));
        return {};
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case ColKey: return quesail::trText(QStringLiteral("键"));
        case ColSize: return quesail::trText(QStringLiteral("大小"));
        case ColType: return quesail::trText(QStringLiteral("类型"));
        case ColSource: return quesail::trText(QStringLiteral("序列 / 来源"));
        default: return {};
        }
    }

    void setEntries(const QVector<quesail::LocalKvEntry> &entries) {
        beginResetModel();
        entries_ = entries;
        endResetModel();
    }

    void appendEntries(const QVector<quesail::LocalKvEntry> &more) {
        if (more.isEmpty())
            return;
        const int first = entries_.size();
        const int last = first + more.size() - 1;
        beginInsertRows(QModelIndex(), first, last);
        entries_.append(more);
        endInsertRows();
    }

    void clear() {
        if (entries_.isEmpty())
            return;
        beginResetModel();
        entries_.clear();
        endResetModel();
    }

    const quesail::LocalKvEntry *entryAt(int row) const {
        if (row < 0 || row >= entries_.size())
            return nullptr;
        return &entries_.at(row);
    }

private:
    QVector<quesail::LocalKvEntry> entries_;
};

LocalKvBrowserPane::LocalKvBrowserPane(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("localKvBrowserPane"));

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(8, 8, 8, 8);
    rootLayout->setSpacing(6);

    auto *toolbar = new QWidget(this);
    auto *toolbarLayout = new QHBoxLayout(toolbar);
    toolbarLayout->setContentsMargins(0, 0, 0, 0);
    toolbarLayout->setSpacing(6);

    openBoltBtn_ = new Button(quesail::trText(QStringLiteral("打开 BoltDB 文件")),
                              QStringLiteral("localKvOpenBoltButton"),
                              QuickActionIcon::Open,
                              toolbar);
    openLsmBtn_ = new Button(quesail::trText(QStringLiteral("打开 LevelDB / RocksDB 目录")),
                             QStringLiteral("localKvOpenLsmButton"),
                             QuickActionIcon::Folder,
                             toolbar);
    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")),
                             QStringLiteral("localKvRefreshButton"),
                             QuickActionIcon::Refresh,
                             toolbar);
    refreshBtn_->setEnabled(false);

    summaryBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("未打开存储")),
                                   QStringLiteral("dev"),
                                   toolbar);
    summaryBadge_->setObjectName(QStringLiteral("localKvSummaryBadge"));
    summaryBadge_->setProperty("i18nSkip", true);

    toolbarLayout->addWidget(openBoltBtn_);
    toolbarLayout->addWidget(openLsmBtn_);
    toolbarLayout->addWidget(refreshBtn_);
    toolbarLayout->addStretch(1);
    toolbarLayout->addWidget(summaryBadge_);
    rootLayout->addWidget(toolbar);

    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    bucketTree_ = new QTreeWidget(mainSplitter_);
    bucketTree_->setObjectName(QStringLiteral("localKvBucketTree"));
    bucketTree_->setHeaderHidden(true);
    bucketTree_->setMinimumWidth(160);
    bucketTree_->setUniformRowHeights(true);
    bucketTree_->setProperty("i18nSkip", true);

    rightSplitter_ = new QSplitter(Qt::Horizontal, mainSplitter_);
    rightSplitter_->setChildrenCollapsible(false);

    auto *centerPane = new QWidget(rightSplitter_);
    auto *centerLayout = new QVBoxLayout(centerPane);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(6);

    auto *filterBar = new QWidget(centerPane);
    auto *filterLayout = new QHBoxLayout(filterBar);
    filterLayout->setContentsMargins(0, 0, 0, 0);
    filterLayout->setSpacing(6);

    prefixInput_ = new TextInput(filterBar);
    prefixInput_->setObjectName(QStringLiteral("localKvPrefixInput"));
    prefixInput_->setPlaceholderText(quesail::trText(QStringLiteral("按键前缀过滤")));
    prefixInput_->setClearButtonEnabled(true);

    searchBtn_ = new Button(quesail::trText(QStringLiteral("搜索")),
                            QStringLiteral("localKvSearchButton"),
                            QuickActionIcon::Search,
                            filterBar);

    filterLayout->addWidget(prefixInput_, 1);
    filterLayout->addWidget(searchBtn_);
    centerLayout->addWidget(filterBar);

    entryModel_ = new EntryModel(this);
    entryTable_ = new QTableView(centerPane);
    entryTable_->setObjectName(QStringLiteral("localKvEntryTable"));
    entryTable_->setModel(entryModel_);
    entryTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    entryTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    entryTable_->setAlternatingRowColors(true);
    entryTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    entryTable_->verticalHeader()->setVisible(false);
    entryTable_->verticalHeader()->setDefaultSectionSize(24);
    entryTable_->horizontalHeader()->setStretchLastSection(true);
    entryTable_->setColumnWidth(EntryModel::ColKey, 240);
    entryTable_->setColumnWidth(EntryModel::ColSize, 90);
    entryTable_->setColumnWidth(EntryModel::ColType, 70);
    entryTable_->setProperty("i18nSkip", true);
    centerLayout->addWidget(entryTable_, 1);

    auto *footerBar = new QWidget(centerPane);
    auto *footerLayout = new QHBoxLayout(footerBar);
    footerLayout->setContentsMargins(0, 0, 0, 0);
    footerLayout->setSpacing(6);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("请选择 BoltDB 文件或 LevelDB / RocksDB 目录")),
                                             footerBar);
    statusLabel_->setObjectName(QStringLiteral("localKvStatusLabel"));

    loadMoreBtn_ = new Button(quesail::trText(QStringLiteral("加载更多")),
                              QStringLiteral("localKvLoadMoreButton"),
                              QuickActionIcon::Down,
                              footerBar);
    loadMoreBtn_->setEnabled(false);

    footerLayout->addWidget(statusLabel_, 1);
    footerLayout->addWidget(loadMoreBtn_);
    centerLayout->addWidget(footerBar);

    inspectorTabs_ = new QTabWidget(rightSplitter_);
    inspectorTabs_->setObjectName(QStringLiteral("localKvInspectorTabs"));
    inspectorTabs_->setMinimumWidth(280);

    textPreview_ = new QPlainTextEdit(inspectorTabs_);
    textPreview_->setObjectName(QStringLiteral("localKvTextPreview"));
    textPreview_->setReadOnly(true);
    textPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    textPreview_->setProperty("i18nSkip", true);
    inspectorTabs_->addTab(textPreview_, quesail::trText(QStringLiteral("文本 / JSON")));

    hexViewer_ = new HexViewerWidget(inspectorTabs_);
    hexViewer_->setObjectName(QStringLiteral("localKvHexViewer"));
    inspectorTabs_->addTab(hexViewer_, quesail::trText(QStringLiteral("Hex")));

    mainSplitter_->addWidget(bucketTree_);
    mainSplitter_->addWidget(rightSplitter_);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setSizes({210, 820});

    rightSplitter_->addWidget(centerPane);
    rightSplitter_->addWidget(inspectorTabs_);
    rightSplitter_->setStretchFactor(0, 3);
    rightSplitter_->setStretchFactor(1, 2);
    rightSplitter_->setSizes({480, 340});

    rootLayout->addWidget(mainSplitter_, 1);

    connect(openBoltBtn_, &QToolButton::clicked, this, [this] { chooseBoltDbFile(); });
    connect(openLsmBtn_, &QToolButton::clicked, this, [this] { chooseLsmDirectory(); });
    connect(refreshBtn_, &QToolButton::clicked, this, [this] { reloadStore(); });
    connect(searchBtn_, &QToolButton::clicked, this, [this] { startScan(false); });
    connect(prefixInput_, &QLineEdit::returnPressed, this, [this] { startScan(false); });
    connect(loadMoreBtn_, &QToolButton::clicked, this, [this] { startScan(true); });

    connect(bucketTree_, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *current, QTreeWidgetItem *) {
                if (!current)
                    return;
                selectedBucketPath_ = current->data(0, kBucketPathRole).toString();
                startScan(false);
            });

    if (auto *sel = entryTable_->selectionModel()) {
        connect(sel, &QItemSelectionModel::currentRowChanged, this,
                [this](const QModelIndex &current, const QModelIndex &) {
                    if (!current.isValid()) {
                        clearInspector();
                        return;
                    }
                    updateSelectionInspector(current.row());
                });
    }

    QPointer<LocalKvBrowserPane> self(this);
    bindThemeRefresh(this, [self] {
        if (self)
            self->refreshTheme();
    });
    refreshTheme();
}

LocalKvBrowserPane::~LocalKvBrowserPane() {
    ++requestGen_;
}

QString LocalKvBrowserPane::tabTitle() const {
    if (currentPath_.isEmpty())
        return quesail::trText(QStringLiteral("本地 KV 浏览器"));
    const QString base = QFileInfo(currentPath_).fileName();
    return base.isEmpty() ? currentPath_ : base;
}

int LocalKvBrowserPane::addValueInspectorTab(const QString &title, QWidget *widget) {
    if (!inspectorTabs_ || !widget)
        return -1;
    widget->setParent(inspectorTabs_);
    return inspectorTabs_->addTab(widget, title);
}

void LocalKvBrowserPane::openPath(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty())
        return;
    currentPath_ = trimmed;
    selectedBucketPath_.clear();
    nextCursor_.clear();
    hasMore_ = false;
    refreshBtn_->setEnabled(true);
    emit tabTitleChanged(tabTitle());
    reloadStore();
}

void LocalKvBrowserPane::chooseBoltDbFile() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        quesail::trText(QStringLiteral("选择 BoltDB 文件")),
        currentPath_.isEmpty() ? QString() : QFileInfo(currentPath_).absolutePath(),
        quesail::trText(QStringLiteral("BoltDB 文件 (*.db *.bolt);;所有文件 (*)")));
    if (!path.isEmpty())
        openPath(path);
}

void LocalKvBrowserPane::chooseLsmDirectory() {
    const QString path = QFileDialog::getExistingDirectory(
        this,
        quesail::trText(QStringLiteral("选择 LevelDB / RocksDB 数据目录")),
        currentPath_.isEmpty() ? QString() : QFileInfo(currentPath_).absolutePath());
    if (!path.isEmpty())
        openPath(path);
}

void LocalKvBrowserPane::reloadStore() {
    if (currentPath_.isEmpty())
        return;

    const quint64 gen = ++requestGen_;
    const QString path = currentPath_;
    setBusy(true);
    updateStatus(quesail::trText(QStringLiteral("正在读取存储元数据")));
    entryModel_->clear();
    bucketTree_->clear();
    clearInspector();
    nextCursor_.clear();
    hasMore_ = false;
    loadMoreBtn_->setEnabled(false);

    QPointer<LocalKvBrowserPane> self(this);
    QThread *thread = createGuardedThread(
        "local-kv-inspect",
        [self, gen, path] {
            const quesail::LocalKvStoreInfo info = quesail::inspectLocalKvStore(path);
            QVector<quesail::LocalKvBucketInfo> buckets;
            QString bucketErr;
            QStringList bucketWarnings;
            if (info.ok)
                buckets = quesail::listLocalKvBuckets(path, &bucketErr, &bucketWarnings);
            postToGui(self, [self, gen, info, buckets, bucketErr, bucketWarnings] {
                if (!self || self->requestGen_ != gen)
                    return;
                self->setBusy(false);
                if (!info.ok) {
                    self->currentFormat_ = quesail::LocalKvFormat::Unknown;
                    self->summaryBadge_->setText(quesail::trText(QStringLiteral("打开失败")));
                    self->updateStatus(info.error, true);
                    return;
                }
                self->currentFormat_ = info.format;
                self->updateSummaryBadge(info);
                self->populateBucketTree(buckets, info.format);
                if (!bucketErr.isEmpty()) {
                    self->updateStatus(bucketErr, true);
                } else if (!info.warnings.isEmpty()) {
                    self->updateStatus(info.warnings.first(), false);
                } else if (!bucketWarnings.isEmpty()) {
                    self->updateStatus(bucketWarnings.first(), false);
                }
                self->startScan(false);
            });
        },
        [self, gen](const QString &errorMsg) {
            postToGui(self, [self, gen, errorMsg] {
                if (!self || self->requestGen_ != gen)
                    return;
                self->setBusy(false);
                self->updateStatus(errorMsg, true);
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void LocalKvBrowserPane::startScan(bool append) {
    if (currentPath_.isEmpty())
        return;
    if (append && !hasMore_)
        return;

    const quint64 gen = ++requestGen_;
    const QString path = currentPath_;
    quesail::LocalKvScanOptions opts;
    opts.bucketPath = selectedBucketPath_;
    opts.prefix = prefixInput_->text().toUtf8();
    opts.limit = kDefaultPageLimit;
    opts.startAfterKey = append ? nextCursor_ : QByteArray();

    setBusy(true);
    updateStatus(append ? quesail::trText(QStringLiteral("正在加载更多键"))
                        : quesail::trText(QStringLiteral("正在扫描键值对")));

    QPointer<LocalKvBrowserPane> self(this);
    QThread *thread = createGuardedThread(
        "local-kv-scan",
        [self, gen, path, opts, append] {
            const quesail::LocalKvScanResult res = quesail::scanLocalKvEntries(path, opts);
            postToGui(self, [self, gen, res, append] {
                if (!self || self->requestGen_ != gen)
                    return;
                self->setBusy(false);
                if (!res.ok) {
                    self->updateStatus(res.error, true);
                    return;
                }
                if (append) {
                    self->entryModel_->appendEntries(res.entries);
                } else {
                    self->entryModel_->setEntries(res.entries);
                    self->clearInspector();
                }
                self->hasMore_ = res.hasMore;
                self->nextCursor_ = res.nextCursor;
                self->loadMoreBtn_->setEnabled(res.hasMore);

                QString msg = quesail::trText(QStringLiteral("已加载 %1 条记录")).arg(self->entryModel_->rowCount());
                if (res.hasMore)
                    msg += QStringLiteral(" · ") + quesail::trText(QStringLiteral("还有更多"));
                if (!res.warnings.isEmpty())
                    msg += QStringLiteral(" · ") + res.warnings.first();
                self->updateStatus(msg, false);
            });
        },
        [self, gen](const QString &errorMsg) {
            postToGui(self, [self, gen, errorMsg] {
                if (!self || self->requestGen_ != gen)
                    return;
                self->setBusy(false);
                self->updateStatus(errorMsg, true);
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void LocalKvBrowserPane::populateBucketTree(const QVector<quesail::LocalKvBucketInfo> &buckets,
                                            quesail::LocalKvFormat format) {
    bucketTree_->blockSignals(true);
    bucketTree_->clear();

    QHash<QString, QTreeWidgetItem *> nodesByPath;
    if (format == quesail::LocalKvFormat::BoltDb) {
        auto *rootItem = new QTreeWidgetItem(bucketTree_);
        rootItem->setText(0, quesail::trText(QStringLiteral("(根桶)")));
        rootItem->setData(0, kBucketPathRole, QString());
        nodesByPath.insert(QString(), rootItem);
    }

    for (const quesail::LocalKvBucketInfo &b : buckets) {
        QTreeWidgetItem *parentItem = nodesByPath.value(b.parentPath, nullptr);
        QTreeWidgetItem *item = parentItem ? new QTreeWidgetItem(parentItem)
                                           : new QTreeWidgetItem(bucketTree_);
        QString label = b.name;
        if (b.isInline)
            label += QStringLiteral(" ") + quesail::trText(QStringLiteral("[内联]"));
        if (b.estimatedKeys >= 0)
            label += QStringLiteral(" (%1)").arg(b.estimatedKeys);
        item->setText(0, label);
        item->setData(0, kBucketPathRole, b.fullPath);
        item->setToolTip(0, b.fullPath);
        nodesByPath.insert(b.fullPath, item);
    }

    bucketTree_->expandAll();
    if (bucketTree_->topLevelItemCount() > 0) {
        QTreeWidgetItem *first = bucketTree_->topLevelItem(0);
        bucketTree_->setCurrentItem(first);
        selectedBucketPath_ = first->data(0, kBucketPathRole).toString();
    } else {
        selectedBucketPath_.clear();
    }
    bucketTree_->blockSignals(false);
}

void LocalKvBrowserPane::updateSummaryBadge(const quesail::LocalKvStoreInfo &info) {
    QStringList parts;
    parts.append(quesail::localKvFormatName(info.format));
    parts.append(formatByteSize(info.sizeBytes));
    if (info.format == quesail::LocalKvFormat::BoltDb) {
        if (info.pageSize > 0)
            parts.append(quesail::trText(QStringLiteral("页 %1 B")).arg(info.pageSize));
        parts.append(QStringLiteral("tx %1").arg(info.txId));
    } else {
        parts.append(quesail::trText(QStringLiteral("%1 SST / %2 WAL"))
                         .arg(info.tableFileCount)
                         .arg(info.walFileCount));
    }
    summaryBadge_->setText(parts.join(QStringLiteral(" · ")));
    summaryBadge_->setToolTip(info.path);
}

void LocalKvBrowserPane::updateStatus(const QString &message, bool isError) {
    statusLabel_->setText(message);
    setStatusLabelTone(statusLabel_, isError ? QStringLiteral("error") : QStringLiteral("muted"));
}

void LocalKvBrowserPane::updateSelectionInspector(int row) {
    const quesail::LocalKvEntry *entry = entryModel_->entryAt(row);
    if (!entry) {
        clearInspector();
        return;
    }
    currentValueBytes_ = entry->value;
    textPreview_->setPlainText(formatInspectorText(*entry));
    hexViewer_->setData(entry->value);
    emit currentValueChanged(currentValueBytes_);
}

void LocalKvBrowserPane::clearInspector() {
    currentValueBytes_.clear();
    textPreview_->clear();
    hexViewer_->clear();
    emit currentValueChanged(currentValueBytes_);
}

void LocalKvBrowserPane::setBusy(bool busy) {
    busy_ = busy;
    openBoltBtn_->setEnabled(!busy);
    openLsmBtn_->setEnabled(!busy);
    refreshBtn_->setEnabled(!busy && !currentPath_.isEmpty());
    searchBtn_->setEnabled(!busy && !currentPath_.isEmpty());
    loadMoreBtn_->setEnabled(!busy && hasMore_);
}

void LocalKvBrowserPane::refreshTheme() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    QPalette previewPal = textPreview_->palette();
    previewPal.setColor(QPalette::Base, resolveTokenColor(ed.background, c.bgSurface));
    previewPal.setColor(QPalette::Text, resolveTokenColor(ed.foreground, c.textPrimary));
    previewPal.setColor(QPalette::Highlight, resolveTokenColor(ed.selectionBg, c.accent));
    previewPal.setColor(QPalette::HighlightedText, resolveTokenColor(ed.selectionFg, c.textSelected));
    textPreview_->setPalette(previewPal);

    QPalette tablePal = entryTable_->palette();
    tablePal.setColor(QPalette::Base, resolveTokenColor(c.bgSurface, c.bgCanvas));
    tablePal.setColor(QPalette::AlternateBase, resolveTokenColor(c.bgSubtle, c.bgCanvas));
    tablePal.setColor(QPalette::Text, resolveTokenColor(c.textPrimary, c.textSecondary));
    tablePal.setColor(QPalette::Highlight, resolveTokenColor(c.bgSelected, c.accent));
    tablePal.setColor(QPalette::HighlightedText, resolveTokenColor(c.textPrimary, c.textSelected));
    entryTable_->setPalette(tablePal);

    QPalette treePal = bucketTree_->palette();
    treePal.setColor(QPalette::Base, resolveTokenColor(c.bgSurface, c.bgCanvas));
    treePal.setColor(QPalette::Text, resolveTokenColor(c.textPrimary, c.textSecondary));
    treePal.setColor(QPalette::Highlight, resolveTokenColor(c.bgSelected, c.accent));
    treePal.setColor(QPalette::HighlightedText, resolveTokenColor(c.textPrimary, c.textSelected));
    bucketTree_->setPalette(treePal);

    hexViewer_->refreshTheme();
}

} // namespace quesail::ui
