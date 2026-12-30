// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cloud_table_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QEvent>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kRoleTableId = Qt::UserRole + 1;
constexpr int kRoleTableName = Qt::UserRole + 2;
constexpr int kMaxDisplayRows = 5000;
constexpr int kDefaultCloudPageSize = 100;

QFont makeMonospaceFont(const QFont &base) {
    QFont mono = adjustedFont(base, 0.0, 10.0);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    return mono;
}

} // namespace

CloudTableWorkbenchPane::CloudTableWorkbenchPane(const quesail::ConnectionProfile &profile,
                                                 QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    applyThemeStyles();
    bindThemeRefresh(this, [this]() { applyThemeStyles(); });
}

CloudTableWorkbenchPane::~CloudTableWorkbenchPane() = default;

QString CloudTableWorkbenchPane::engineDisplayName() const {
    switch (profile_.driver) {
    case quesail::DatabaseKind::FeishuBitable:
        return QStringLiteral("飞书多维表格");
    case quesail::DatabaseKind::NotionDb:
        return QStringLiteral("Notion Database");
    case quesail::DatabaseKind::Airtable:
        return QStringLiteral("Airtable");
    case quesail::DatabaseKind::GoogleSheets:
        return QStringLiteral("Google Sheets");
    default:
        return quesail::databaseKindName(profile_.driver);
    }
}

void CloudTableWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        applyThemeStyles();
    }
}

void CloudTableWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top bar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(engineDisplayName(), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    const QString resolvedBase = profile_.driver == quesail::DatabaseKind::GoogleSheets
                                     ? quesail::extractGoogleSpreadsheetId(profile_)
                                     : profile_.database.trimmed();
    const QString baseText = resolvedBase.isEmpty() ? QStringLiteral("-") : resolvedBase;
    baseLabel_ = new QLabel(baseText, this);
    baseLabel_->setProperty("i18nSkip", true);
    baseLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    baseLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    baseLabel_->setMaximumWidth(240);
    if (profile_.driver == quesail::DatabaseKind::GoogleSheets) {
        baseLabel_->setToolTip(quesail::trText(
            QStringLiteral("Spreadsheet ID 或 API 路径；user=apikey 使用 API Key，否则使用 Bearer OAuth Token")));
    }
    topBar->addWidget(baseLabel_);

    refreshTablesBtn_ = new Button(quesail::trText(QStringLiteral("刷新表列表")),
                                   QStringLiteral("cloudRefreshTablesBtn"),
                                   QuickActionIcon::Refresh,
                                   this);
    topBar->addWidget(refreshTablesBtn_);

    nextPageBtn_ = new Button(quesail::trText(QStringLiteral("加载下一页")),
                              QStringLiteral("cloudNextPageBtn"),
                              QuickActionIcon::Run,
                              this);
    nextPageBtn_->setEnabled(false);
    topBar->addWidget(nextPageBtn_);

    exportCsvBtn_ = new Button(quesail::trText(QStringLiteral("导出 CSV")),
                               QStringLiteral("cloudExportCsvBtn"),
                               QuickActionIcon::Save,
                               this);
    exportCsvBtn_->setEnabled(false);
    topBar->addWidget(exportCsvBtn_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    // Main horizontal splitter
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    // Left panel: Searchable table list
    auto *leftPane = new QWidget(mainSplitter_);
    auto *leftLayout = new QVBoxLayout(leftPane);
    leftLayout->setContentsMargins(0, 0, 4, 0);
    leftLayout->setSpacing(6);

    tableSearchInput_ = new TextInput(leftPane);
    tableSearchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索数据表")));
    tableSearchInput_->setClearButtonEnabled(true);
    leftLayout->addWidget(tableSearchInput_);

    tableListWidget_ = new QTableWidget(0, 2, leftPane);
    tableListWidget_->setProperty("i18nSkip", true);
    tableListWidget_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表名")),
        quesail::trText(QStringLiteral("字段数"))
    });
    tableListWidget_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tableListWidget_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableListWidget_->setSelectionMode(QAbstractItemView::SingleSelection);
    tableListWidget_->setAlternatingRowColors(true);
    tableListWidget_->verticalHeader()->setVisible(false);
    tableListWidget_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    tableListWidget_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    leftLayout->addWidget(tableListWidget_, 1);

    leftPane->setMinimumWidth(200);
    mainSplitter_->addWidget(leftPane);

    // Right panel: Filter + data preview + cell detail
    auto *rightPane = new QWidget(mainSplitter_);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(4, 0, 0, 0);
    rightLayout->setSpacing(6);

    rowFilterInput_ = new TextInput(rightPane);
    rowFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选当前页记录")));
    rowFilterInput_->setClearButtonEnabled(true);
    rightLayout->addWidget(rowFilterInput_);

    rightSplitter_ = new QSplitter(Qt::Vertical, rightPane);
    rightSplitter_->setChildrenCollapsible(false);

    dataTableWidget_ = new QTableWidget(0, 0, rightSplitter_);
    dataTableWidget_->setProperty("i18nSkip", true);
    dataTableWidget_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    dataTableWidget_->setSelectionBehavior(QAbstractItemView::SelectItems);
    dataTableWidget_->setSelectionMode(QAbstractItemView::SingleSelection);
    dataTableWidget_->setAlternatingRowColors(true);
    dataTableWidget_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    rightSplitter_->addWidget(dataTableWidget_);

    detailEditor_ = new QPlainTextEdit(rightSplitter_);
    detailEditor_->setProperty("i18nSkip", true);
    detailEditor_->setReadOnly(true);
    detailEditor_->setFont(makeMonospaceFont(font()));
    detailEditor_->setPlaceholderText(quesail::trText(QStringLiteral("选中单元格查看完整内容")));
    rightSplitter_->addWidget(detailEditor_);

    rightSplitter_->setStretchFactor(0, 4);
    rightSplitter_->setStretchFactor(1, 1);
    rightSplitter_->setSizes(QList<int>{420, 110});

    rightLayout->addWidget(rightSplitter_, 1);

    mainSplitter_->addWidget(rightPane);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setSizes(QList<int>{250, 750});

    root->addWidget(mainSplitter_, 1);

    // Signals
    connect(refreshTablesBtn_, &QToolButton::clicked, this, [this]() { refreshTables(); });
    connect(nextPageBtn_, &QToolButton::clicked, this, [this]() { loadNextPage(); });
    connect(exportCsvBtn_, &QToolButton::clicked, this, [this]() { exportCurrentCsv(); });
    connect(tableSearchInput_, &QLineEdit::textChanged, this, [this]() { populateTableList(); });
    connect(rowFilterInput_, &QLineEdit::textChanged, this, [this]() { populateDataTable(); });
    connect(tableListWidget_, &QTableWidget::itemSelectionChanged, this, [this]() {
        onTableSelectionChanged();
    });
    connect(dataTableWidget_, &QTableWidget::itemSelectionChanged, this, [this]() {
        updateCellDetail();
    });
}

void CloudTableWorkbenchPane::applyThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (baseLabel_) {
        QPalette pal = baseLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        baseLabel_->setPalette(pal);
    }
    if (detailEditor_) {
        QPalette pal = detailEditor_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        detailEditor_->setPalette(pal);
    }
}

void CloudTableWorkbenchPane::updateActionStates() {
    if (refreshTablesBtn_)
        refreshTablesBtn_->setEnabled(!tablesLoading_);
    if (nextPageBtn_)
        nextPageBtn_->setEnabled(!pageLoading_ && currentPage_.hasMore && !activeTableId_.isEmpty());
    if (exportCsvBtn_)
        exportCsvBtn_->setEnabled(!pageLoading_ && !currentPage_.columns.isEmpty());
}

void CloudTableWorkbenchPane::refreshTables() {
    if (tablesLoading_)
        return;
    tablesLoading_ = true;
    const quint64 gen = ++tablesGen_;
    updateActionStates();
    if (statusLabel_) {
        statusLabel_->setText(quesail::trText(QStringLiteral("正在加载数据表列表")));
        setStatusLabelTone(statusLabel_, QStringLiteral("muted"));
    }

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudTableWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-table", [self, profileCopy, gen]() {
        QString err;
        const QVector<quesail::CloudTableMeta> tables = quesail::listCloudTables(profileCopy, &err);
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, tables, err, gen]() {
                if (!self || gen != self->tablesGen_)
                    return;
                self->tablesLoading_ = false;
                if (!err.isEmpty()) {
                    if (self->statusLabel_) {
                        self->statusLabel_->setText(
                            quesail::trText(QStringLiteral("加载表列表失败：%1")).arg(err));
                        setStatusLabelTone(self->statusLabel_, QStringLiteral("error"));
                    }
                    self->updateActionStates();
                    return;
                }
                self->allTables_ = tables;
                self->populateTableList();
                if (self->statusLabel_) {
                    self->statusLabel_->setText(
                        quesail::trText(QStringLiteral("已加载 %1 张数据表")).arg(int(tables.size())));
                    setStatusLabelTone(self->statusLabel_, QStringLiteral("success"));
                }
                self->updateActionStates();
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudTableWorkbenchPane::populateTableList() {
    if (!tableListWidget_)
        return;
    const QString needle = tableSearchInput_ ? tableSearchInput_->text().trimmed() : QString();
    const bool prevBlocked = tableListWidget_->blockSignals(true);
    tableListWidget_->setUpdatesEnabled(false);
    tableListWidget_->setRowCount(0);

    int rowIdx = 0;
    for (int i = 0; i < int(allTables_.size()); ++i) {
        const auto &meta = allTables_.at(i);
        if (!needle.isEmpty() &&
            !meta.name.contains(needle, Qt::CaseInsensitive) &&
            !meta.id.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        tableListWidget_->insertRow(rowIdx);
        auto *nameItem = new QTableWidgetItem(meta.name);
        nameItem->setData(kRoleTableId, meta.id);
        nameItem->setData(kRoleTableName, meta.name);
        if (!meta.description.isEmpty())
            nameItem->setToolTip(meta.description);

        auto *countItem = new QTableWidgetItem(QString::number(int(meta.fieldNames.size())));
        countItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

        tableListWidget_->setItem(rowIdx, 0, nameItem);
        tableListWidget_->setItem(rowIdx, 1, countItem);
        ++rowIdx;
    }

    tableListWidget_->setUpdatesEnabled(true);
    tableListWidget_->blockSignals(prevBlocked);
}

void CloudTableWorkbenchPane::onTableSelectionChanged() {
    if (!tableListWidget_)
        return;
    const int row = tableListWidget_->currentRow();
    if (row < 0)
        return;
    const QTableWidgetItem *item = tableListWidget_->item(row, 0);
    if (!item)
        return;
    const QString tableId = item->data(kRoleTableId).toString();
    const QString tableName = item->data(kRoleTableName).toString();
    if (tableId.isEmpty() || tableId == activeTableId_)
        return;
    activeTableId_ = tableId;
    activeTableName_ = tableName;
    currentPage_ = quesail::CloudTablePage();
    loadTablePage(tableId, QString(), false);
}

void CloudTableWorkbenchPane::loadNextPage() {
    if (pageLoading_ || activeTableId_.isEmpty() || !currentPage_.hasMore)
        return;
    loadTablePage(activeTableId_, currentPage_.nextCursor, true);
}

void CloudTableWorkbenchPane::loadTablePage(const QString &tableId, const QString &cursor, bool append) {
    pageLoading_ = true;
    const quint64 gen = ++pageGen_;
    updateActionStates();
    if (statusLabel_) {
        statusLabel_->setText(quesail::trText(QStringLiteral("正在加载表记录")));
        setStatusLabelTone(statusLabel_, QStringLiteral("muted"));
    }

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudTableWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-table", [self, profileCopy, tableId, cursor, append, gen]() {
        const quesail::CloudTablePage page =
            quesail::fetchCloudTablePage(profileCopy, tableId, cursor, kDefaultCloudPageSize);
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, page, append, gen]() {
                if (!self || gen != self->pageGen_)
                    return;
                self->pageLoading_ = false;
                if (!page.ok) {
                    if (self->statusLabel_) {
                        self->statusLabel_->setText(
                            quesail::trText(QStringLiteral("加载记录失败：%1")).arg(page.error));
                        setStatusLabelTone(self->statusLabel_, QStringLiteral("error"));
                    }
                    self->updateActionStates();
                    return;
                }

                if (!append) {
                    self->currentPage_ = page;
                } else {
                    for (int c = 0; c < int(page.columns.size()); ++c) {
                        const QString col = page.columns.at(c);
                        if (!self->currentPage_.columns.contains(col))
                            self->currentPage_.columns.append(col);
                    }
                    const int colCount = int(self->currentPage_.columns.size());
                    for (int r = 0; r < int(page.rows.size()); ++r) {
                        if (int(self->currentPage_.rows.size()) >= kMaxDisplayRows) {
                            self->currentPage_.truncated = true;
                            break;
                        }
                        QStringList merged;
                        merged.reserve(colCount);
                        for (int c = 0; c < colCount; ++c) {
                            const int srcCol = page.columns.indexOf(self->currentPage_.columns.at(c));
                            if (srcCol >= 0 && srcCol < int(page.rows.at(r).size()))
                                merged.append(page.rows.at(r).at(srcCol));
                            else
                                merged.append(QString());
                        }
                        self->currentPage_.rows.append(std::move(merged));
                    }
                    self->currentPage_.hasMore = page.hasMore;
                    self->currentPage_.nextCursor = page.nextCursor;
                    self->currentPage_.truncated = self->currentPage_.truncated || page.truncated;
                }

                self->populateDataTable();
                if (self->statusLabel_) {
                    const QString msg = self->currentPage_.truncated
                        ? quesail::trText(QStringLiteral("已加载 %1 行记录（已截断）"))
                              .arg(int(self->currentPage_.rows.size()))
                        : quesail::trText(QStringLiteral("已加载 %1 行记录"))
                              .arg(int(self->currentPage_.rows.size()));
                    self->statusLabel_->setText(msg);
                    setStatusLabelTone(
                        self->statusLabel_,
                        self->currentPage_.truncated ? QStringLiteral("warning") : QStringLiteral("success"));
                }
                self->updateActionStates();
            },
            Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudTableWorkbenchPane::populateDataTable() {
    if (!dataTableWidget_)
        return;

    const QString needle = rowFilterInput_ ? rowFilterInput_->text().trimmed() : QString();
    const int colCount = int(currentPage_.columns.size());

    dataTableWidget_->setUpdatesEnabled(false);
    dataTableWidget_->setColumnCount(colCount);
    dataTableWidget_->setHorizontalHeaderLabels(currentPage_.columns);

    QVector<int> visibleRows;
    visibleRows.reserve(int(currentPage_.rows.size()));
    for (int r = 0; r < int(currentPage_.rows.size()) && int(visibleRows.size()) < kMaxDisplayRows; ++r) {
        if (needle.isEmpty()) {
            visibleRows.append(r);
            continue;
        }
        const QStringList &cells = currentPage_.rows.at(r);
        bool matched = false;
        for (int c = 0; c < int(cells.size()); ++c) {
            if (cells.at(c).contains(needle, Qt::CaseInsensitive)) {
                matched = true;
                break;
            }
        }
        if (matched)
            visibleRows.append(r);
    }

    dataTableWidget_->setRowCount(int(visibleRows.size()));
    for (int row = 0; row < int(visibleRows.size()); ++row) {
        const QStringList &cells = currentPage_.rows.at(visibleRows.at(row));
        for (int col = 0; col < colCount; ++col) {
            const QString val = col < int(cells.size()) ? cells.at(col) : QString();
            dataTableWidget_->setItem(row, col, new QTableWidgetItem(val));
        }
    }
    dataTableWidget_->setUpdatesEnabled(true);
    updateCellDetail();
}

void CloudTableWorkbenchPane::updateCellDetail() {
    if (!detailEditor_ || !dataTableWidget_)
        return;
    const QTableWidgetItem *item = dataTableWidget_->currentItem();
    if (!item) {
        detailEditor_->clear();
        return;
    }
    detailEditor_->setPlainText(item->text());
}

void CloudTableWorkbenchPane::exportCurrentCsv() {
    if (currentPage_.columns.isEmpty())
        return;
    const QString defaultName = activeTableName_.isEmpty()
                                    ? QStringLiteral("cloud_table.csv")
                                    : activeTableName_ + QStringLiteral(".csv");
    const QString savePath = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出 CSV")),
        defaultName,
        quesail::trText(QStringLiteral("CSV 文件 (*.csv)")));
    if (savePath.isEmpty())
        return;

    const quesail::CloudTableExportResult res = quesail::exportCloudTableToCsv(currentPage_, savePath);
    if (!statusLabel_)
        return;
    if (!res.ok) {
        statusLabel_->setText(quesail::trText(QStringLiteral("导出失败：%1")).arg(res.error));
        setStatusLabelTone(statusLabel_, QStringLiteral("error"));
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出 %1 行到 CSV")).arg(res.rowCount));
    setStatusLabelTone(statusLabel_, QStringLiteral("success"));
}

} // namespace quesail::ui
