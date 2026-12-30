// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_folder_workbench_pane.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QFileDialog>
#include <QFont>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPalette>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <memory>

namespace quesail::ui {

namespace {

constexpr int kMaxUiResultRows = 1000;
constexpr qint64 kMaxUiResultBytes = 16LL * 1024 * 1024;
constexpr int kMaxUiCellBytes = 64 * 1024;
constexpr int kMaxDisplayCellChars = 256;
constexpr int kMaxTooltipCellChars = 1024;
constexpr int kEntryIndexRole = Qt::UserRole + 1;

QString formatByteSize(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    const double kib = static_cast<double>(bytes) / 1024.0;
    if (kib < 1024.0)
        return QStringLiteral("%1 KB").arg(kib, 0, 'f', 1);
    const double mib = kib / 1024.0;
    if (mib < 1024.0)
        return QStringLiteral("%1 MB").arg(mib, 0, 'f', 2);
    const double gib = mib / 1024.0;
    return QStringLiteral("%1 GB").arg(gib, 0, 'f', 2);
}

QString formatCellDisplayText(const QVariant &value, int maxChars) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray raw = value.toByteArray();
        const int sliceLen = std::max(1, maxChars / 2);
        QString hex = QStringLiteral("0x") + QString::fromLatin1(raw.left(sliceLen).toHex());
        if (int(raw.size()) > sliceLen)
            hex += QStringLiteral("…");
        return hex;
    }
    const QString text = value.toString();
    if (int(text.size()) > maxChars)
        return text.left(maxChars) + QStringLiteral("…");
    return text;
}

bool isNumericValue(const QVariant &value) {
    const int t = value.userType();
    return t == QMetaType::Int || t == QMetaType::UInt ||
           t == QMetaType::LongLong || t == QMetaType::ULongLong ||
           t == QMetaType::Double || t == QMetaType::Float;
}

QString resolveInitialRootPath(const quesail::ConnectionProfile &profile) {
    const QString db = profile.database.trimmed();
    if (!db.isEmpty())
        return db;
    return profile.host.trimmed();
}

} // namespace

DataFolderWorkbenchPane::DataFolderWorkbenchPane(const quesail::ConnectionProfile &profile,
                                                 QWidget *parent)
    : QWidget(parent),
      profile_(profile),
      rootPath_(resolveInitialRootPath(profile)) {
    buildUi();
    applyThemeColors();
    bindThemeRefresh(this, [this]() { applyThemeColors(); });
    updateRootPathBadge();
    updateActionStates();
    if (!rootPath_.isEmpty())
        refreshFiles();
}

DataFolderWorkbenchPane::~DataFolderWorkbenchPane() {
    if (scanCancel_)
        scanCancel_->store(true);
    if (queryCancel_)
        queryCancel_->store(true);
}

void DataFolderWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange && !refreshingTheme_) {
        applyThemeColors();
    }
}

void DataFolderWorkbenchPane::buildUi() {
    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(10, 10, 10, 8);
    rootLayout->setSpacing(8);

    // Top bar
    auto *topBar = new QHBoxLayout();
    topBar->setContentsMargins(0, 0, 0, 0);
    topBar->setSpacing(8);

    auto *dirTitle = new QLabel(quesail::trText(QStringLiteral("数据目录")), this);
    dirTitle->setFont(adjustedFont(dirTitle->font(), 0, 9.0));
    topBar->addWidget(dirTitle);

    rootPathBadge_ = new QLabel(this);
    rootPathBadge_->setProperty("i18nSkip", true);
    rootPathBadge_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    rootPathBadge_->setAutoFillBackground(true);
    rootPathBadge_->setContentsMargins(8, 3, 8, 3);
    rootPathBadge_->setMinimumWidth(120);
    rootPathBadge_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(rootPathBadge_, 1);

    formatFilter_ = new Select(this);
    formatFilter_->setSearchMode(Select::SearchMode::Never);
    formatFilter_->addItem(quesail::trText(QStringLiteral("全部格式")), QStringLiteral("all"));
    formatFilter_->addItem(QStringLiteral("Parquet"),
                           static_cast<int>(quesail::DataFolderFileKind::Parquet));
    formatFilter_->addItem(QStringLiteral("CSV"),
                           static_cast<int>(quesail::DataFolderFileKind::Csv));
    formatFilter_->addItem(QStringLiteral("TSV"),
                           static_cast<int>(quesail::DataFolderFileKind::Tsv));
    formatFilter_->addItem(QStringLiteral("JSONL"),
                           static_cast<int>(quesail::DataFolderFileKind::JsonLines));
    formatFilter_->addItem(QStringLiteral("JSON"),
                           static_cast<int>(quesail::DataFolderFileKind::Json));
    formatFilter_->addItem(QStringLiteral("Arrow"),
                           static_cast<int>(quesail::DataFolderFileKind::ArrowIpc));
    formatFilter_->addItem(QStringLiteral("Delta Lake"),
                           static_cast<int>(quesail::DataFolderFileKind::DeltaLake));
    formatFilter_->addItem(QStringLiteral("Iceberg"),
                           static_cast<int>(quesail::DataFolderFileKind::Iceberg));
    formatFilter_->setMinimumWidth(116);
    topBar->addWidget(formatFilter_);

    searchInput_ = new TextInput(this);
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索文件或视图名")));
    searchInput_->setClearButtonEnabled(true);
    searchInput_->setMinimumWidth(180);
    searchInput_->setMaximumWidth(260);
    topBar->addWidget(searchInput_);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新目录")),
                             QStringLiteral("dataFolderRefreshBtn"),
                             QuickActionIcon::Refresh,
                             this);
    topBar->addWidget(refreshBtn_);

    switchDirBtn_ = new Button(quesail::trText(QStringLiteral("切换目录")),
                               QStringLiteral("dataFolderSwitchDirBtn"),
                               QuickActionIcon::Folder,
                               this);
    topBar->addWidget(switchDirBtn_);

    rootLayout->addLayout(topBar);

    // Main horizontal splitter
    splitter_ = new QSplitter(Qt::Horizontal, this);
    splitter_->setChildrenCollapsible(false);

    // Left panel: file list + format summary
    auto *leftPanel = new QWidget(splitter_);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(0, 0, 6, 0);
    leftLayout->setSpacing(6);

    fileTable_ = new QTableWidget(0, 6, leftPanel);
    fileTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("选择")),
        quesail::trText(QStringLiteral("文件")),
        quesail::trText(QStringLiteral("格式")),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("视图名")),
        quesail::trText(QStringLiteral("修改时间"))
    });
    fileTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    fileTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    fileTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    fileTable_->setAlternatingRowColors(true);
    fileTable_->setShowGrid(true);
    fileTable_->verticalHeader()->setVisible(false);
    fileTable_->verticalHeader()->setDefaultSectionSize(26);
    fileTable_->horizontalHeader()->setStretchLastSection(false);
    fileTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    fileTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    fileTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    fileTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    fileTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Interactive);
    fileTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    leftLayout->addWidget(fileTable_, 1);

    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("尚未扫描目录")), leftPanel);
    summaryLabel_->setFont(adjustedFont(summaryLabel_->font(), -1.0, 9.0));
    summaryLabel_->setWordWrap(true);
    leftLayout->addWidget(summaryLabel_);

    splitter_->addWidget(leftPanel);

    // Right panel: quick actions, JOIN controls, SQL editor, result table, status bar
    auto *rightPanel = new QWidget(splitter_);
    auto *rightLayout = new QVBoxLayout(rightPanel);
    rightLayout->setContentsMargins(6, 0, 0, 0);
    rightLayout->setSpacing(6);

    auto *actionBar = new QHBoxLayout();
    actionBar->setContentsMargins(0, 0, 0, 0);
    actionBar->setSpacing(6);

    previewBtn_ = new Button(quesail::trText(QStringLiteral("预览数据")),
                             QStringLiteral("dataFolderPreviewBtn"),
                             this);
    actionBar->addWidget(previewBtn_);

    schemaBtn_ = new Button(quesail::trText(QStringLiteral("查看结构")),
                            QStringLiteral("dataFolderSchemaBtn"),
                            this);
    actionBar->addWidget(schemaBtn_);

    countBtn_ = new Button(quesail::trText(QStringLiteral("统计行数")),
                           QStringLiteral("dataFolderCountBtn"),
                           this);
    actionBar->addWidget(countBtn_);

    joinSqlBtn_ = new Button(quesail::trText(QStringLiteral("生成跨文件 JOIN SQL")),
                             QStringLiteral("dataFolderJoinSqlBtn"),
                             this);
    actionBar->addWidget(joinSqlBtn_);

    exportParquetBtn_ = new Button(quesail::trText(QStringLiteral("导出为 Parquet")),
                                   QStringLiteral("dataFolderExportParquetBtn"),
                                   QuickActionIcon::Export,
                                   this);
    actionBar->addWidget(exportParquetBtn_);

    actionBar->addStretch(1);

    runSqlBtn_ = new Button(quesail::trText(QStringLiteral("运行 SQL")),
                            QStringLiteral("dataFolderRunSqlBtn"),
                            QuickActionIcon::Run,
                            this);
    runSqlBtn_->setProperty("primary", true);
    actionBar->addWidget(runSqlBtn_);

    rightLayout->addLayout(actionBar);

    auto *joinBar = new QHBoxLayout();
    joinBar->setContentsMargins(0, 0, 0, 0);
    joinBar->setSpacing(8);

    auto *joinLabel = new QLabel(quesail::trText(QStringLiteral("JOIN 设置")), rightPanel);
    joinLabel->setFont(adjustedFont(joinLabel->font(), -0.5, 9.0));
    joinBar->addWidget(joinLabel);

    joinTypeSelect_ = new Select(rightPanel);
    joinTypeSelect_->setSearchMode(Select::SearchMode::Never);
    joinTypeSelect_->addItem(QStringLiteral("INNER JOIN"), QStringLiteral("INNER JOIN"));
    joinTypeSelect_->addItem(QStringLiteral("LEFT JOIN"), QStringLiteral("LEFT JOIN"));
    joinTypeSelect_->addItem(QStringLiteral("FULL OUTER JOIN"), QStringLiteral("FULL OUTER JOIN"));
    joinTypeSelect_->setMinimumWidth(144);
    joinBar->addWidget(joinTypeSelect_);

    joinKeyInput_ = new TextInput(rightPanel);
    joinKeyInput_->setPlaceholderText(quesail::trText(QStringLiteral("JOIN 字段名，默认 id")));
    joinKeyInput_->setClearButtonEnabled(true);
    joinKeyInput_->setMaximumWidth(240);
    joinBar->addWidget(joinKeyInput_);

    joinBar->addStretch(1);
    rightLayout->addLayout(joinBar);

    auto *rightSplitter = new QSplitter(Qt::Vertical, rightPanel);
    rightSplitter->setChildrenCollapsible(false);

    sqlEditor_ = new QPlainTextEdit(rightSplitter);
    sqlEditor_->setProperty("i18nSkip", true);
    sqlEditor_->setFont(adjustedFont(QFontDatabase::systemFont(QFontDatabase::FixedFont), 0.0, 9.0));
    sqlEditor_->setPlaceholderText(quesail::trText(QStringLiteral("在此输入或生成 DuckDB SQL")));
    sqlEditor_->setTabStopDistance(28.0);
    sqlEditor_->setMinimumHeight(110);
    rightSplitter->addWidget(sqlEditor_);

    resultTable_ = new QTableWidget(0, 0, rightSplitter);
    resultTable_->setSelectionBehavior(QAbstractItemView::SelectItems);
    resultTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    resultTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    resultTable_->setAlternatingRowColors(true);
    resultTable_->setShowGrid(true);
    resultTable_->verticalHeader()->setDefaultSectionSize(24);
    rightSplitter->addWidget(resultTable_);

    rightSplitter->setStretchFactor(0, 1);
    rightSplitter->setStretchFactor(1, 2);
    rightLayout->addWidget(rightSplitter, 1);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), rightPanel);
    statusLabel_->setProperty("i18nSkip", true);
    rightLayout->addWidget(statusLabel_);

    splitter_->addWidget(rightPanel);
    splitter_->setStretchFactor(0, 2);
    splitter_->setStretchFactor(1, 3);
    rootLayout->addWidget(splitter_, 1);

    // Wire signals
    connect(refreshBtn_, &QToolButton::clicked, this, [this]() { refreshFiles(); });
    connect(switchDirBtn_, &QToolButton::clicked, this, [this]() { chooseRootDirectory(); });
    connect(formatFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyFileFilters(); });
    connect(searchInput_, &QLineEdit::textChanged, this, [this](const QString &) {
        applyFileFilters();
    });
    connect(fileTable_, &QTableWidget::itemChanged,
            this, &DataFolderWorkbenchPane::onFileItemChanged);
    connect(fileTable_, &QTableWidget::cellDoubleClicked,
            this, &DataFolderWorkbenchPane::onFileCellDoubleClicked);
    connect(fileTable_, &QTableWidget::itemSelectionChanged,
            this, [this]() { updateActionStates(); });

    connect(previewBtn_, &QToolButton::clicked, this, [this]() { previewSelectedFile(); });
    connect(schemaBtn_, &QToolButton::clicked, this, [this]() { inspectSelectedSchema(); });
    connect(countBtn_, &QToolButton::clicked, this, [this]() { countSelectedRows(); });
    connect(joinSqlBtn_, &QToolButton::clicked, this, [this]() { generateJoinSql(); });
    connect(exportParquetBtn_, &QToolButton::clicked, this, [this]() { exportParquet(); });
    connect(runSqlBtn_, &QToolButton::clicked, this, [this]() { runEditorSql(); });
}

void DataFolderWorkbenchPane::applyThemeColors() {
    refreshingTheme_ = true;
    const auto spec = quesail::activeThemeSpec();
    const auto &colors = spec.colors;
    const auto &editor = spec.editor;

    if (rootPathBadge_) {
        QPalette badgePal = rootPathBadge_->palette();
        badgePal.setColor(QPalette::Window, QColor(colors.bgSubtle));
        badgePal.setColor(QPalette::WindowText, QColor(colors.textPrimary));
        rootPathBadge_->setPalette(badgePal);
    }

    if (summaryLabel_) {
        QPalette sumPal = summaryLabel_->palette();
        sumPal.setColor(QPalette::WindowText, QColor(colors.textSecondary));
        summaryLabel_->setPalette(sumPal);
    }

    if (sqlEditor_) {
        QPalette edPal = sqlEditor_->palette();
        edPal.setColor(QPalette::Base, QColor(editor.background));
        edPal.setColor(QPalette::Text, QColor(editor.foreground));
        edPal.setColor(QPalette::Highlight, QColor(editor.selectionBg));
        edPal.setColor(QPalette::HighlightedText, QColor(editor.selectionFg));
        sqlEditor_->setPalette(edPal);
        sqlEditor_->setFont(adjustedFont(QFontDatabase::systemFont(QFontDatabase::FixedFont), 0.0, 9.0));
    }

    if (statusLabel_)
        statusLabel_->update();

    refreshingTheme_ = false;
}

void DataFolderWorkbenchPane::updateRootPathBadge() {
    if (!rootPathBadge_)
        return;
    if (rootPath_.isEmpty()) {
        rootPathBadge_->setText(quesail::trText(QStringLiteral("未选择目录")));
        rootPathBadge_->setToolTip(QString());
    } else {
        rootPathBadge_->setText(rootPath_);
        rootPathBadge_->setToolTip(rootPath_);
    }
}

void DataFolderWorkbenchPane::refreshFiles() {
    if (rootPath_.trimmed().isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择数据目录")), QStringLiteral("warning"));
        updateActionStates();
        return;
    }

    if (scanCancel_)
        scanCancel_->store(true);
    scanCancel_ = std::make_shared<std::atomic_bool>(false);
    const quint64 gen = ++scanGeneration_;
    const QString pathCopy = rootPath_;
    scanning_ = true;
    updateActionStates();
    setStatusMessage(quesail::trText(QStringLiteral("正在扫描目录")));

    QPointer<DataFolderWorkbenchPane> self(this);
    QThread *thread = QThread::create([self, gen, pathCopy]() {
        quesail::DataFolderScanSummary summary = quesail::scanDataFolder(pathCopy, 500);
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, gen, summary = std::move(summary)]() mutable {
                    if (!self)
                        return;
                    self->onScanFinished(gen, summary);
                },
                Qt::QueuedConnection);
        }
    });
    scanThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DataFolderWorkbenchPane::onScanFinished(quint64 generation,
                                             const quesail::DataFolderScanSummary &summary) {
    if (generation != scanGeneration_)
        return;
    scanning_ = false;
    scanSummary_ = summary;

    // Drop checked paths that no longer exist in the latest scan.
    QSet<QString> currentPaths;
    for (int i = 0; i < int(scanSummary_.entries.size()); ++i) {
        currentPaths.insert(scanSummary_.entries.at(i).fullPath);
    }
    checkedPaths_.intersect(currentPaths);

    applyFileFilters();
    updateFormatSummary();
    updateActionStates();

    if (!summary.error.isEmpty()) {
        setStatusMessage(summary.error, QStringLiteral("error"));
    } else {
        const QString msg = summary.truncated
                                ? quesail::trText(QStringLiteral("已扫描 %1 个数据集（结果已截断）"))
                                      .arg(int(summary.entries.size()))
                                : quesail::trText(QStringLiteral("已扫描 %1 个数据集"))
                                      .arg(int(summary.entries.size()));
        setStatusMessage(msg, QStringLiteral("success"));
    }
}

void DataFolderWorkbenchPane::applyFileFilters() {
    if (!fileTable_)
        return;
    const QVariant filterData = formatFilter_ ? formatFilter_->currentData() : QVariant();
    const bool filterAll = !filterData.isValid() || filterData.toString() == QLatin1String("all");
    const int targetKind = filterAll ? -1 : filterData.toInt();
    const QString keyword = searchInput_ ? searchInput_->text().trimmed().toLower() : QString();

    visibleEntryIndices_.clear();
    for (int i = 0; i < int(scanSummary_.entries.size()); ++i) {
        const auto &entry = scanSummary_.entries.at(i);
        if (!filterAll && static_cast<int>(entry.format) != targetKind)
            continue;
        if (!keyword.isEmpty()) {
            const bool matchRel = entry.relativePath.toLower().contains(keyword);
            const bool matchView = entry.viewName.toLower().contains(keyword);
            if (!matchRel && !matchView)
                continue;
        }
        visibleEntryIndices_.append(i);
    }

    const QSignalBlocker blocker(fileTable_);
    fileTable_->setUpdatesEnabled(false);
    fileTable_->setRowCount(int(visibleEntryIndices_.size()));

    for (int row = 0; row < int(visibleEntryIndices_.size()); ++row) {
        const int entryIdx = visibleEntryIndices_.at(row);
        const auto &entry = scanSummary_.entries.at(entryIdx);

        auto *checkItem = new QTableWidgetItem();
        checkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        checkItem->setCheckState(checkedPaths_.contains(entry.fullPath) ? Qt::Checked : Qt::Unchecked);
        checkItem->setData(kEntryIndexRole, entryIdx);
        fileTable_->setItem(row, 0, checkItem);

        auto *fileItem = new QTableWidgetItem(entry.relativePath);
        fileItem->setToolTip(entry.fullPath);
        fileItem->setData(kEntryIndexRole, entryIdx);
        fileTable_->setItem(row, 1, fileItem);

        auto *fmtItem = new QTableWidgetItem(quesail::dataFolderFormatLabel(entry.format));
        fileTable_->setItem(row, 2, fmtItem);

        auto *sizeItem = new QTableWidgetItem(formatByteSize(entry.sizeBytes));
        sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        fileTable_->setItem(row, 3, sizeItem);

        auto *viewItem = new QTableWidgetItem(entry.viewName);
        fileTable_->setItem(row, 4, viewItem);

        const QString modText = entry.modifiedAt.isValid()
                                    ? entry.modifiedAt.toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                                    : QStringLiteral("-");
        auto *modItem = new QTableWidgetItem(modText);
        fileTable_->setItem(row, 5, modItem);
    }

    fileTable_->setUpdatesEnabled(true);
    updateActionStates();
}

void DataFolderWorkbenchPane::updateFormatSummary() {
    if (!summaryLabel_)
        return;
    if (!scanSummary_.error.isEmpty()) {
        summaryLabel_->setText(scanSummary_.error);
        return;
    }
    if (scanSummary_.entries.isEmpty()) {
        summaryLabel_->setText(quesail::trText(QStringLiteral("未发现支持的数据文件")));
        return;
    }
    QStringList parts;
    for (auto it = scanSummary_.formatCounts.constBegin();
         it != scanSummary_.formatCounts.constEnd(); ++it) {
        parts.append(QStringLiteral("%1: %2").arg(it.key()).arg(it.value()));
    }
    const QString countSummary =
        quesail::trText(QStringLiteral("共 %1 项 · %2 · %3"))
            .arg(int(scanSummary_.entries.size()))
            .arg(formatByteSize(scanSummary_.totalBytes), parts.join(QStringLiteral(", ")));
    summaryLabel_->setText(scanSummary_.truncated
                               ? quesail::trText(QStringLiteral("%1（已截断）")).arg(countSummary)
                               : countSummary);
}

void DataFolderWorkbenchPane::updateActionStates() {
    const bool hasCurrent = currentEntryIndex() >= 0;
    const bool hasChecked = !checkedEntries().isEmpty();
    const bool hasSql = sqlEditor_ && !sqlEditor_->toPlainText().trimmed().isEmpty();

    if (refreshBtn_)
        refreshBtn_->setEnabled(!scanning_ && !rootPath_.isEmpty());
    if (previewBtn_)
        previewBtn_->setEnabled(!querying_ && hasCurrent);
    if (schemaBtn_)
        schemaBtn_->setEnabled(!querying_ && hasCurrent);
    if (countBtn_)
        countBtn_->setEnabled(!querying_ && hasCurrent);
    if (joinSqlBtn_)
        joinSqlBtn_->setEnabled(hasChecked || hasCurrent);
    if (exportParquetBtn_)
        exportParquetBtn_->setEnabled(!querying_ && (hasSql || hasCurrent));
    if (runSqlBtn_)
        runSqlBtn_->setEnabled(!querying_);
}

void DataFolderWorkbenchPane::chooseRootDirectory() {
    const QString chosen = QFileDialog::getExistingDirectory(
        this,
        quesail::trText(QStringLiteral("选择本地数据目录")),
        rootPath_);
    if (chosen.isEmpty())
        return;
    rootPath_ = chosen;
    profile_.database = chosen;
    checkedPaths_.clear();
    updateRootPathBadge();
    refreshFiles();
}

int DataFolderWorkbenchPane::currentEntryIndex() const {
    if (!fileTable_)
        return -1;
    const int row = fileTable_->currentRow();
    if (row < 0 || row >= int(visibleEntryIndices_.size()))
        return -1;
    const int idx = visibleEntryIndices_.at(row);
    if (idx < 0 || idx >= int(scanSummary_.entries.size()))
        return -1;
    return idx;
}

QVector<quesail::DataFolderFileEntry> DataFolderWorkbenchPane::checkedEntries() const {
    QVector<quesail::DataFolderFileEntry> out;
    for (int i = 0; i < int(scanSummary_.entries.size()); ++i) {
        const auto &entry = scanSummary_.entries.at(i);
        if (checkedPaths_.contains(entry.fullPath))
            out.append(entry);
    }
    return out;
}

void DataFolderWorkbenchPane::onFileItemChanged(QTableWidgetItem *item) {
    if (!item || item->column() != 0)
        return;
    const int idx = item->data(kEntryIndexRole).toInt();
    if (idx < 0 || idx >= int(scanSummary_.entries.size()))
        return;
    const QString fullPath = scanSummary_.entries.at(idx).fullPath;
    if (item->checkState() == Qt::Checked)
        checkedPaths_.insert(fullPath);
    else
        checkedPaths_.remove(fullPath);
    updateActionStates();
}

void DataFolderWorkbenchPane::onFileCellDoubleClicked(int row, int column) {
    Q_UNUSED(column);
    if (!fileTable_ || row < 0 || row >= int(visibleEntryIndices_.size()))
        return;
    fileTable_->setCurrentCell(row, 1);
    previewSelectedFile();
}

void DataFolderWorkbenchPane::previewSelectedFile() {
    const int idx = currentEntryIndex();
    if (idx < 0)
        return;
    const QString sql = quesail::buildDataFolderPreviewSql(scanSummary_.entries.at(idx), 100);
    if (sqlEditor_)
        sqlEditor_->setPlainText(sql);
    startSqlExecution(sql, quesail::trText(QStringLiteral("预览数据")));
}

void DataFolderWorkbenchPane::inspectSelectedSchema() {
    const int idx = currentEntryIndex();
    if (idx < 0)
        return;
    const QString sql = quesail::buildDataFolderSchemaSql(scanSummary_.entries.at(idx));
    if (sqlEditor_)
        sqlEditor_->setPlainText(sql);
    startSqlExecution(sql, quesail::trText(QStringLiteral("查看结构")));
}

void DataFolderWorkbenchPane::countSelectedRows() {
    const int idx = currentEntryIndex();
    if (idx < 0)
        return;
    const QString sql = quesail::buildDataFolderCountSql(scanSummary_.entries.at(idx));
    if (sqlEditor_)
        sqlEditor_->setPlainText(sql);
    startSqlExecution(sql, quesail::trText(QStringLiteral("统计行数")));
}

void DataFolderWorkbenchPane::generateJoinSql() {
    QVector<quesail::DataFolderFileEntry> selected = checkedEntries();
    if (selected.isEmpty()) {
        const int idx = currentEntryIndex();
        if (idx >= 0)
            selected.append(scanSummary_.entries.at(idx));
    }
    if (selected.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先勾选或选择一个或多个数据文件")),
                         QStringLiteral("warning"));
        return;
    }
    const QString joinType = joinTypeSelect_
                                 ? joinTypeSelect_->currentData().toString()
                                 : QStringLiteral("INNER JOIN");
    const QString joinKey = joinKeyInput_ ? joinKeyInput_->text().trimmed() : QString();
    const QString sql = quesail::buildDataFolderJoinSql(
        selected,
        joinType.isEmpty() ? QStringLiteral("INNER JOIN") : joinType,
        joinKey.isEmpty() ? QStringLiteral("id") : joinKey);
    if (sqlEditor_)
        sqlEditor_->setPlainText(sql);
    setStatusMessage(quesail::trText(QStringLiteral("已生成 %1 个文件的 JOIN SQL"))
                         .arg(int(selected.size())));
    updateActionStates();
}

void DataFolderWorkbenchPane::exportParquet() {
    QString querySql = sqlEditor_ ? sqlEditor_->toPlainText().trimmed() : QString();
    if (querySql.isEmpty()) {
        const int idx = currentEntryIndex();
        if (idx < 0) {
            setStatusMessage(quesail::trText(QStringLiteral("请先输入 SQL 或选择一个数据文件")),
                             QStringLiteral("warning"));
            return;
        }
        querySql = quesail::buildDataFolderPreviewSql(scanSummary_.entries.at(idx), 100000);
        if (sqlEditor_)
            sqlEditor_->setPlainText(querySql);
    }

    const QString outputPath = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出查询结果为 Parquet")),
        rootPath_,
        quesail::trText(QStringLiteral("Parquet 文件 (*.parquet)")));
    if (outputPath.isEmpty())
        return;

    const QString exportSql =
        quesail::buildDataFolderExportParquetSql(querySql, outputPath, QStringLiteral("ZSTD"));
    if (exportSql.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("无法生成导出 SQL")), QStringLiteral("error"));
        return;
    }
    startSqlExecution(exportSql, quesail::trText(QStringLiteral("导出 Parquet")));
}

void DataFolderWorkbenchPane::runEditorSql() {
    const QString sql = sqlEditor_ ? sqlEditor_->toPlainText().trimmed() : QString();
    if (sql.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请输入要执行的 SQL 语句")),
                         QStringLiteral("warning"));
        return;
    }
    startSqlExecution(sql, quesail::trText(QStringLiteral("SQL 查询")));
}

void DataFolderWorkbenchPane::startSqlExecution(const QString &sql, const QString &operationLabel) {
    if (queryCancel_)
        queryCancel_->store(true);
    queryCancel_ = std::make_shared<std::atomic_bool>(false);
    const quesail::Cancellation cancelToken = queryCancel_;
    const quint64 gen = ++queryGeneration_;

    quesail::ConnectionProfile profileCopy = profile_;
    profileCopy.driver = quesail::DatabaseKind::DataFiles;
    profileCopy.database = rootPath_;

    quesail::QueryLimits limits;
    limits.maxRows = kMaxUiResultRows;
    limits.maxBytes = kMaxUiResultBytes;
    limits.maxCellBytes = kMaxUiCellBytes;

    querying_ = true;
    updateActionStates();
    setStatusMessage(quesail::trText(QStringLiteral("正在执行：%1")).arg(operationLabel));

    QPointer<DataFolderWorkbenchPane> self(this);
    QThread *thread = QThread::create([self, gen, operationLabel, profileCopy, sql, limits, cancelToken]() {
        quesail::QueryResult result = quesail::executeDataFolderSql(profileCopy, sql, limits, cancelToken);
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, gen, operationLabel, result = std::move(result)]() mutable {
                    if (!self)
                        return;
                    self->onQueryFinished(gen, operationLabel, result);
                },
                Qt::QueuedConnection);
        }
    });
    queryThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DataFolderWorkbenchPane::onQueryFinished(quint64 generation,
                                              const QString &operationLabel,
                                              const quesail::QueryResult &result) {
    if (generation != queryGeneration_)
        return;
    querying_ = false;
    updateActionStates();

    if (result.cancelled) {
        setStatusMessage(quesail::trText(QStringLiteral("%1 已取消")).arg(operationLabel),
                         QStringLiteral("warning"));
        return;
    }
    if (!result.error.isEmpty()) {
        setStatusMessage(result.error, QStringLiteral("error"));
        return;
    }

    populateResultTable(result);

    const bool truncated = result.truncated || result.cellTruncated;
    const QString status = truncated
                               ? quesail::trText(QStringLiteral("%1 完成 · %2 行 · %3 ms · 结果已按上限截断"))
                                     .arg(operationLabel)
                                     .arg(int(result.rows.size()))
                                     .arg(result.elapsedMs)
                               : quesail::trText(QStringLiteral("%1 完成 · %2 行 · %3 ms"))
                                     .arg(operationLabel)
                                     .arg(int(result.rows.size()))
                                     .arg(result.elapsedMs);
    setStatusMessage(status, QStringLiteral("success"));
}

void DataFolderWorkbenchPane::populateResultTable(const quesail::QueryResult &result) {
    if (!resultTable_)
        return;
    const int colCount = int(result.columns.size());
    const int rowCount = std::min(int(result.rows.size()), kMaxUiResultRows);

    resultTable_->setUpdatesEnabled(false);
    resultTable_->clear();
    resultTable_->setColumnCount(colCount);
    resultTable_->setRowCount(rowCount);
    if (colCount > 0)
        resultTable_->setHorizontalHeaderLabels(result.columns);

    for (int r = 0; r < rowCount; ++r) {
        const auto &row = result.rows.at(r);
        const int cellLimit = std::min(colCount, int(row.size()));
        for (int c = 0; c < cellLimit; ++c) {
            const QVariant &val = row.at(c);
            auto *item = new QTableWidgetItem(formatCellDisplayText(val, kMaxDisplayCellChars));
            if (isNumericValue(val))
                item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            const QString tip = formatCellDisplayText(val, kMaxTooltipCellChars);
            if (tip != item->text())
                item->setToolTip(tip);
            resultTable_->setItem(r, c, item);
        }
    }

    resultTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    resultTable_->setUpdatesEnabled(true);
}

void DataFolderWorkbenchPane::setStatusMessage(const QString &text, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(text);
    setStatusLabelTone(statusLabel_, tone);
}

} // namespace quesail::ui
