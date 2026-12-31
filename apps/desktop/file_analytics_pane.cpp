#include "file_analytics_pane.hpp"
#include "background_job.hpp"
#include "quesail/i18n.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "item_view_delegates.hpp"
#include "message_dialog.hpp"
#include "quesail/database.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QListWidget>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableView>
#include <QTextCursor>
#include <QThread>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace {

constexpr int kMaxDisplayCellChars = 256;
constexpr int kMaxTooltipCellChars = 2048;

QString formatFileSize(qint64 bytes) {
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

QString formatCellForView(const QVariant &value, int maxChars) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        QString hex = QStringLiteral("0x") + QString::fromLatin1(bytes.left(maxChars / 2).toHex());
        if (bytes.size() * 2 + 2 > maxChars)
            hex += QStringLiteral("…");
        return hex;
    }
    const QString text = value.toString();
    if (text.size() > maxChars)
        return text.left(maxChars) + QStringLiteral("…");
    return text;
}

bool isNumericVariant(const QVariant &value) {
    const int type = value.userType();
    return type == QMetaType::Int || type == QMetaType::UInt ||
           type == QMetaType::LongLong || type == QMetaType::ULongLong ||
           type == QMetaType::Double || type == QMetaType::Float;
}

QString badgeKindForFormat(quesail::LocalFileFormat format) {
    switch (format) {
    case quesail::LocalFileFormat::Parquet: return QStringLiteral("dev");
    case quesail::LocalFileFormat::Csv:
    case quesail::LocalFileFormat::Tsv: return QStringLiteral("staging");
    case quesail::LocalFileFormat::Json:
    case quesail::LocalFileFormat::Ndjson: return QStringLiteral("test");
    case quesail::LocalFileFormat::Xlsx: return QStringLiteral("success");
    case quesail::LocalFileFormat::Auto: break;
    }
    return {};
}

void applyBadgeAppearance(QLabel *label, const QString &text, const QString &kind) {
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    QString border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    label->setText(text);
    label->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:2px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

QStringList extractSupportedLocalFiles(const QMimeData *mime) {
    QStringList paths;
    if (!mime || !mime->hasUrls())
        return paths;
    for (const QUrl &url : mime->urls()) {
        if (!url.isLocalFile())
            continue;
        const QString localPath = url.toLocalFile();
        if (QFileInfo(localPath).isFile() &&
            quesail::detectLocalFileFormat(localPath) != quesail::LocalFileFormat::Auto) {
            paths.append(localPath);
        }
    }
    return paths;
}

} // namespace

class FileAnalyticsPane::ResultTableModel final : public QAbstractTableModel {
public:
    explicit ResultTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setQueryResult(quesail::QueryResult result) {
        beginResetModel();
        result_ = std::move(result);
        endResetModel();
    }

    void clear() {
        beginResetModel();
        result_ = {};
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : result_.rows.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : result_.columns.size();
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= result_.rows.size() ||
            index.column() < 0 || index.column() >= result_.columns.size()) {
            return {};
        }
        const auto &row = result_.rows.at(index.row());
        const QVariant val = index.column() < row.size() ? row.at(index.column()) : QVariant{};

        if (role == Qt::DisplayRole)
            return formatCellForView(val, kMaxDisplayCellChars);
        if (role == Qt::EditRole)
            return (!val.isValid() || val.isNull()) ? QString() : val.toString();
        if (role == Qt::ToolTipRole)
            return formatCellForView(val, kMaxTooltipCellChars);
        if (role == Qt::TextAlignmentRole) {
            if (isNumericVariant(val))
                return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
            return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
        }
        if (role == Qt::ForegroundRole && (!val.isValid() || val.isNull())) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            return QColor(p.textMuted);
        }
        if (role == Qt::FontRole && (!val.isValid() || val.isNull())) {
            QFont f;
            f.setItalic(true);
            return f;
        }
        return {};
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation == Qt::Horizontal) {
            if (section < 0 || section >= result_.columns.size())
                return {};
            if (role == Qt::DisplayRole)
                return result_.columns.at(section);
            if (role == Qt::ToolTipRole) {
                const QString type = result_.columnTypes.value(section);
                return type.isEmpty() ? result_.columns.at(section)
                                      : QStringLiteral("%1 (%2)").arg(result_.columns.at(section), type);
            }
            return {};
        }
        if (orientation == Qt::Vertical && role == Qt::DisplayRole)
            return section + 1;
        return {};
    }

private:
    quesail::QueryResult result_;
};

FileAnalyticsPane::FileAnalyticsPane(QWidget *parent) : WorkspacePane(parent) {
    kind = quesail::WorkspaceTabKind::Definition;
    setAcceptDrops(true);

    const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    // Left panel: source actions + file list + inferred Schema tree
    auto *leftPanel = new QWidget(mainSplitter_);
    leftPanel->setMinimumWidth(240);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(8, 8, 8, 8);
    leftLayout->setSpacing(8);

    auto *sourceToolbar = new QFrame(leftPanel);
    quesail::ui::styleToolbarStrip(sourceToolbar);
    auto *sourceBarLayout = new QHBoxLayout(sourceToolbar);
    sourceBarLayout->setContentsMargins(8, 6, 8, 6);
    sourceBarLayout->setSpacing(6);

    addButton_ = new quesail::ui::Button(QStringLiteral("添加文件"), QStringLiteral("addLocalFiles"),
                                         quesail::ui::QuickActionIcon::Add, sourceToolbar);
    removeButton_ = new quesail::ui::Button(QStringLiteral("移除"), QStringLiteral("removeLocalFile"),
                                            quesail::ui::QuickActionIcon::Remove, sourceToolbar);
    clearButton_ = new quesail::ui::Button(QStringLiteral("清空"), QStringLiteral("clearLocalFiles"),
                                           quesail::ui::QuickActionIcon::Erase, sourceToolbar);
    sourceBarLayout->addWidget(addButton_);
    sourceBarLayout->addWidget(removeButton_);
    sourceBarLayout->addWidget(clearButton_);
    sourceBarLayout->addStretch();
    leftLayout->addWidget(sourceToolbar);

    leftSplitter_ = new QSplitter(Qt::Vertical, leftPanel);
    leftSplitter_->setChildrenCollapsible(false);

    auto *fileListCard = new QFrame(leftSplitter_);
    quesail::ui::styleFlatPanel(fileListCard);
    auto *fileListLayout = new QVBoxLayout(fileListCard);
    fileListLayout->setContentsMargins(8, 8, 8, 8);
    fileListLayout->setSpacing(4);
    auto *fileListHeader = new QLabel(QStringLiteral("本地数据文件"), fileListCard);
    fileListHeader->setObjectName(QStringLiteral("sectionTitle"));
    fileListLayout->addWidget(fileListHeader);

    fileList_ = new QListWidget(fileListCard);
    fileList_->setAcceptDrops(false);
    fileList_->setSelectionMode(QAbstractItemView::SingleSelection);
    fileList_->setAlternatingRowColors(true);
    fileList_->setMinimumHeight(110);
    fileListLayout->addWidget(fileList_, 1);

    auto *schemaCard = new QFrame(leftSplitter_);
    quesail::ui::styleFlatPanel(schemaCard);
    auto *schemaLayout = new QVBoxLayout(schemaCard);
    schemaLayout->setContentsMargins(8, 8, 8, 8);
    schemaLayout->setSpacing(4);
    auto *schemaHeader = new QLabel(QStringLiteral("推断 Schema（双击插入查询）"), schemaCard);
    schemaHeader->setObjectName(QStringLiteral("sectionTitle"));
    schemaLayout->addWidget(schemaHeader);

    schemaTree_ = new QTreeWidget(schemaCard);
    schemaTree_->setAcceptDrops(false);
    schemaTree_->setColumnCount(3);
    schemaTree_->setHeaderLabels({QStringLiteral("对象 / 列"), QStringLiteral("格式 / 类型"), QStringLiteral("大小")});
    schemaTree_->setRootIsDecorated(true);
    schemaTree_->setAlternatingRowColors(true);
    schemaTree_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    schemaTree_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    schemaTree_->setItemDelegateForColumn(1, new quesail::ui::BadgePillDelegate(schemaTree_));
    schemaTree_->header()->setStretchLastSection(false);
    schemaTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    schemaTree_->header()->setSectionResizeMode(1, QHeaderView::Interactive);
    schemaTree_->header()->setSectionResizeMode(2, QHeaderView::Interactive);
    schemaTree_->header()->resizeSection(1, 86);
    schemaTree_->header()->resizeSection(2, 84);
    schemaLayout->addWidget(schemaTree_, 1);

    leftSplitter_->addWidget(fileListCard);
    leftSplitter_->addWidget(schemaCard);
    leftSplitter_->setStretchFactor(0, 1);
    leftSplitter_->setStretchFactor(1, 2);
    leftLayout->addWidget(leftSplitter_, 1);

    // Right panel: top SQL editor + toolbar, bottom result grid + status label
    rightSplitter_ = new QSplitter(Qt::Vertical, mainSplitter_);
    rightSplitter_->setChildrenCollapsible(false);

    auto *editorPane = new QWidget(rightSplitter_);
    auto *editorLayout = new QVBoxLayout(editorPane);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(0);

    auto *queryToolbar = new QWidget(editorPane);
    queryToolbar->setObjectName(QStringLiteral("queryToolbar"));
    auto *toolbarRow = new QHBoxLayout(queryToolbar);
    quesail::ui::compactToolbarRow(toolbarRow, 4, 4, 8);
    toolbarRow->setSpacing(6);

    runButton_ = new quesail::ui::Button(QStringLiteral("运行"), QStringLiteral("runQuery"),
                                         quesail::ui::QuickActionIcon::Run, queryToolbar);
    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("stopQuery"),
                                          quesail::ui::QuickActionIcon::Stop, queryToolbar);
    exportButton_ = new quesail::ui::Button(QStringLiteral("导出结果"), QStringLiteral("exportAnalyticsResult"),
                                            quesail::ui::QuickActionIcon::Export, queryToolbar);

    auto *limitLabel = new QLabel(QStringLiteral("上限"), queryToolbar);
    limitSelect_ = new quesail::ui::Select(queryToolbar);
    for (int limit : {100, 500, 1000, 5000, 10000, 50000}) {
        limitSelect_->addItem(quesail::trText(QStringLiteral("%1 行")).arg(limit), limit);
    }
    const int defaultLimitIdx = limitSelect_->findData(1000);
    if (defaultLimitIdx >= 0)
        limitSelect_->setCurrentIndex(defaultLimitIdx);

    engineBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("SQLite"), QStringLiteral("staging"), queryToolbar);

    toolbarRow->addWidget(runButton_);
    toolbarRow->addWidget(stopButton_);
    toolbarRow->addWidget(exportButton_);
    toolbarRow->addSpacing(8);
    toolbarRow->addWidget(limitLabel);
    toolbarRow->addWidget(limitSelect_);
    toolbarRow->addStretch();
    toolbarRow->addWidget(engineBadge_);
    editorLayout->addWidget(queryToolbar);

    sqlEditor_ = new QPlainTextEdit(editorPane);
    sqlEditor_->setAcceptDrops(false);
    sqlEditor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlEditor_->setTabStopDistance(sqlEditor_->fontMetrics().horizontalAdvance(QLatin1Char(' ')) * 4);
    sqlEditor_->setPlaceholderText(QStringLiteral(
        "拖入或添加本地文件（Parquet / CSV / TSV / JSON / NDJSON / XLSX），在此编写 SQL 分析查询，例如：\n"
        "SELECT * FROM <alias> LIMIT 100"));
    editorLayout->addWidget(sqlEditor_, 1);

    auto *resultPane = new QWidget(rightSplitter_);
    auto *resultLayout = new QVBoxLayout(resultPane);
    resultLayout->setContentsMargins(0, 0, 0, 0);
    resultLayout->setSpacing(0);

    resultModel_ = new ResultTableModel(this);
    resultTable_ = new QTableView(resultPane);
    resultTable_->setAcceptDrops(false);
    resultTable_->setModel(resultModel_);
    resultTable_->setAlternatingRowColors(true);
    resultTable_->setSelectionBehavior(QAbstractItemView::SelectItems);
    resultTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    resultTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    resultTable_->setWordWrap(false);
    resultTable_->horizontalHeader()->setStretchLastSection(false);
    resultTable_->verticalHeader()->setDefaultSectionSize(24);
    resultLayout->addWidget(resultTable_, 1);

    auto *statusBar = new QWidget(resultPane);
    statusBar->setStyleSheet(
        QStringLiteral("QWidget { background:%1; border-top:1px solid %2; }")
            .arg(palette.bgSubtle, palette.border));
    auto *statusLayout = new QHBoxLayout(statusBar);
    statusLayout->setContentsMargins(10, 4, 10, 4);
    statusLabel_ = new quesail::ui::SingleLineStatusLabel(QStringLiteral("请添加或拖入本地文件开始分析"), statusBar);
    statusLayout->addWidget(statusLabel_, 1);
    resultLayout->addWidget(statusBar);

    rightSplitter_->addWidget(editorPane);
    rightSplitter_->addWidget(resultPane);
    rightSplitter_->setStretchFactor(0, 2);
    rightSplitter_->setStretchFactor(1, 3);

    mainSplitter_->addWidget(leftPanel);
    mainSplitter_->addWidget(rightSplitter_);
    mainSplitter_->setStretchFactor(0, 1);
    mainSplitter_->setStretchFactor(1, 3);
    mainSplitter_->setSizes({310, 760});

    rootLayout->addWidget(mainSplitter_, 1);

    connect(addButton_, &QToolButton::clicked, this, &FileAnalyticsPane::chooseFiles);
    connect(removeButton_, &QToolButton::clicked, this, &FileAnalyticsPane::removeSelectedFile);
    connect(clearButton_, &QToolButton::clicked, this, &FileAnalyticsPane::clearFiles);
    connect(runButton_, &QToolButton::clicked, this, &FileAnalyticsPane::runQuery);
    connect(stopButton_, &QToolButton::clicked, this, &FileAnalyticsPane::stopOperation);
    connect(exportButton_, &QToolButton::clicked, this, &FileAnalyticsPane::exportResult);

    connect(fileList_, &QListWidget::currentRowChanged, this, [this](int) {
        syncTreeSelectionFromList();
        updateActionStates();
    });
    connect(fileList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (!item)
            return;
        const QString alias = item->data(Qt::UserRole).toString();
        if (!alias.isEmpty())
            insertSqlTemplateForAlias(alias);
    });

    connect(schemaTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *, QTreeWidgetItem *) {
        syncListSelectionFromTree();
        updateActionStates();
    });
    connect(schemaTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item, int) {
        if (!item)
            return;
        const QString alias = item->data(0, Qt::UserRole).toString();
        if (!alias.isEmpty()) {
            insertSqlTemplateForAlias(alias);
            return;
        }
        const QString column = item->data(0, Qt::UserRole + 1).toString();
        if (!column.isEmpty())
            insertTextAtCursor(column);
    });

    auto *runCtrlReturn = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Return")), sqlEditor_);
    runCtrlReturn->setContext(Qt::WidgetWithChildrenShortcut);
    connect(runCtrlReturn, &QShortcut::activated, this, &FileAnalyticsPane::runQuery);

    auto *runF5 = new QShortcut(QKeySequence(Qt::Key_F5), this);
    runF5->setContext(Qt::WidgetWithChildrenShortcut);
    connect(runF5, &QShortcut::activated, this, &FileAnalyticsPane::runQuery);

    auto *copyCells = new QShortcut(QKeySequence::Copy, resultTable_);
    copyCells->setContext(Qt::WidgetWithChildrenShortcut);
    connect(copyCells, &QShortcut::activated, this, &FileAnalyticsPane::copySelectedCells);

    updateEngineBadge();
    updateActionStates();
}

FileAnalyticsPane::~FileAnalyticsPane() {
    if (inspectCancel_)
        inspectCancel_->store(true);
    if (queryCancel_)
        queryCancel_->store(true);
    if (inspectThread_)
        inspectThread_->wait();
    if (queryThread_)
        queryThread_->wait();
}

void FileAnalyticsPane::dragEnterEvent(QDragEnterEvent *event) {
    if (!extractSupportedLocalFiles(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
        return;
    }
    WorkspacePane::dragEnterEvent(event);
}

void FileAnalyticsPane::dropEvent(QDropEvent *event) {
    const QStringList paths = extractSupportedLocalFiles(event->mimeData());
    if (paths.isEmpty()) {
        WorkspacePane::dropEvent(event);
        return;
    }
    event->acceptProposedAction();
    addFiles(paths);
}

void FileAnalyticsPane::chooseFiles() {
    const QString filter = QStringLiteral(
        "分析数据文件 (*.parquet *.csv *.tsv *.json *.ndjson *.jsonl *.xlsx);;"
        "Parquet (*.parquet);;CSV (*.csv);;TSV (*.tsv);;"
        "JSON / NDJSON (*.json *.ndjson *.jsonl);;Excel (*.xlsx)");
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, QStringLiteral("添加本地文件"), quesail::ui::defaultOpenDirectory(this), filter);
    if (!paths.isEmpty())
        addFiles(paths);
}

void FileAnalyticsPane::addFiles(const QStringList &paths, bool autoRun) {
    if (paths.isEmpty())
        return;

    QSet<QString> existingPaths;
    for (const auto &src : sources_)
        existingPaths.insert(QFileInfo(src.path).absoluteFilePath());

    QStringList pending;
    QString firstExistingAlias;
    for (const QString &raw : paths) {
        const QFileInfo info(raw);
        if (!info.isFile())
            continue;
        if (quesail::detectLocalFileFormat(raw) == quesail::LocalFileFormat::Auto)
            continue;
        const QString abs = info.absoluteFilePath();
        if (existingPaths.contains(abs)) {
            if (firstExistingAlias.isEmpty()) {
                for (const auto &src : sources_) {
                    if (QFileInfo(src.path).absoluteFilePath() == abs) {
                        firstExistingAlias = src.alias;
                        break;
                    }
                }
            }
            continue;
        }
        if (!pending.contains(abs))
            pending.append(abs);
    }

    if (pending.isEmpty()) {
        if (autoRun && !firstExistingAlias.isEmpty()) {
            rebuildSourceViews(firstExistingAlias);
            bool autoPopulatedSql = false;
            if (sqlEditor_->toPlainText().trimmed().isEmpty()) {
                sqlEditor_->setPlainText(QStringLiteral("SELECT * FROM %1 LIMIT 100").arg(firstExistingAlias));
                autoPopulatedSql = true;
            }
            if (autoPopulatedSql && !querying_ && !inspecting_)
                runQuery();
            return;
        }
        statusLabel_->setText(QStringLiteral("未发现新的受支持本地文件"));
        return;
    }

    if (inspectCancel_)
        inspectCancel_->store(true);
    inspectCancel_ = quesail::cancellation();
    const auto cancel = inspectCancel_;
    const quint64 generation = ++inspectGeneration_;
    inspecting_ = true;
    statusLabel_->setText(quesail::trText(QStringLiteral("正在解析 %1 个本地文件 Schema…")).arg(pending.size()));
    updateActionStates();

    struct InspectBatch {
        QVector<quesail::LocalFileSource> inspected;
        QStringList errors;
        bool cancelled = false;
    };
    auto batch = std::make_shared<InspectBatch>();

    auto *thread = quesail::ui::createGuardedThread(
        "file-analytics",
        [pending, cancel, batch] {
            for (const QString &filePath : pending) {
                if (cancel->load()) {
                    batch->cancelled = true;
                    return;
                }
                auto source = quesail::inspectLocalFile(filePath, 100, cancel);
                if (source.preview.cancelled || cancel->load()) {
                    batch->cancelled = true;
                    return;
                }
                if (!source.preview.error.isEmpty()) {
                    batch->errors.append(QStringLiteral("%1：%2").arg(QFileInfo(filePath).fileName(), source.preview.error));
                    continue;
                }
                batch->inspected.push_back(std::move(source));
            }
        },
        [batch](const QString &err) { batch->errors.append(err); });
    inspectThread_ = thread;

    connect(thread, &QThread::finished, this, [this, generation, batch, autoRun] {
        if (generation != inspectGeneration_)
            return;
        inspecting_ = false;

        if (batch->cancelled) {
            statusLabel_->setText(QStringLiteral("已取消文件解析"));
            updateActionStates();
            return;
        }

        QString firstAddedAlias;
        for (auto source : batch->inspected) {
            const QString abs = QFileInfo(source.path).absoluteFilePath();
            const bool alreadyAdded = std::any_of(sources_.cbegin(), sources_.cend(), [&](const auto &item) {
                return QFileInfo(item.path).absoluteFilePath() == abs;
            });
            if (alreadyAdded)
                continue;
            source.alias = makeUniqueAlias(source.alias, sources_);
            if (firstAddedAlias.isEmpty())
                firstAddedAlias = source.alias;
            sources_.push_back(std::move(source));
        }

        rebuildSourceViews(firstAddedAlias);
        updateEngineBadge();

        bool autoPopulatedSql = false;
        if (!firstAddedAlias.isEmpty() && sqlEditor_->toPlainText().trimmed().isEmpty()) {
            sqlEditor_->setPlainText(QStringLiteral("SELECT * FROM %1 LIMIT 100").arg(firstAddedAlias));
            autoPopulatedSql = true;
        }

        if (!batch->errors.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("部分文件解析失败"), batch->errors.join(QLatin1Char('\n')));
        }
        statusLabel_->setText(quesail::trText(QStringLiteral("已就绪，当前共 %1 个文件数据源")).arg(sources_.size()));
        updateActionStates();
        if (autoRun && autoPopulatedSql && !querying_)
            runQuery();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void FileAnalyticsPane::removeSelectedFile() {
    int row = fileList_->currentRow();
    if (row < 0 || row >= sources_.size()) {
        auto *item = schemaTree_->currentItem();
        while (item && item->parent())
            item = item->parent();
        if (item)
            row = schemaTree_->indexOfTopLevelItem(item);
    }
    if (row < 0 || row >= sources_.size())
        return;

    sources_.removeAt(row);
    rebuildSourceViews();
    updateEngineBadge();
    statusLabel_->setText(quesail::trText(QStringLiteral("已移除数据源，当前剩余 %1 个文件")).arg(sources_.size()));
    updateActionStates();
}

void FileAnalyticsPane::clearFiles() {
    if (sources_.isEmpty())
        return;
    sources_.clear();
    lastResult_ = {};
    resultModel_->clear();
    rebuildSourceViews();
    updateEngineBadge();
    statusLabel_->setText(QStringLiteral("已清空所有文件数据源"));
    updateActionStates();
}

void FileAnalyticsPane::runQuery() {
    if (querying_ || inspecting_)
        return;
    const QString sql = sqlEditor_->toPlainText();
    if (sql.trimmed().isEmpty()) {
        statusLabel_->setText(QStringLiteral("请先输入 SQL 查询语句"));
        return;
    }

    if (queryCancel_)
        queryCancel_->store(true);
    queryCancel_ = quesail::cancellation();
    const auto cancel = queryCancel_;
    const quint64 generation = ++queryGeneration_;

    quesail::QueryLimits limits;
    limits.maxRows = limitSelect_->currentData().toInt();
    if (limits.maxRows <= 0)
        limits.maxRows = 1000;

    const auto sourcesCopy = sources_;
    querying_ = true;
    statusLabel_->setText(QStringLiteral("正在执行本地文件分析查询…"));
    updateActionStates();

    auto result = std::make_shared<quesail::LocalFileQueryResult>();
    auto *thread = quesail::ui::createGuardedThread(
        "file-analytics",
        [sourcesCopy, sql, limits, cancel, result] {
            *result = quesail::queryLocalFiles(sourcesCopy, sql, limits, cancel);
        },
        [result](const QString &err) { result->error = err; });
    queryThread_ = thread;

    connect(thread, &QThread::finished, this, [this, generation, result] {
        if (generation != queryGeneration_)
            return;
        querying_ = false;
        lastResult_ = *result;
        if (!lastResult_.engineUsed.isEmpty())
            updateEngineBadge(lastResult_.engineUsed);
        else
            updateEngineBadge();

        if (lastResult_.cancelled) {
            quesail::ui::setStatusLabelText(statusLabel_, QStringLiteral("查询已停止"), quesail::ui::StatusTone::Warning);
            updateActionStates();
            return;
        }
        if (!lastResult_.error.isEmpty()) {
            quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("查询失败：%1")).arg(lastResult_.error), quesail::ui::StatusTone::Error);
            updateActionStates();
            return;
        }

        resultModel_->setQueryResult(lastResult_.result);
        for (int c = 0; c < lastResult_.result.columns.size(); ++c) {
            resultTable_->resizeColumnToContents(c);
            if (resultTable_->columnWidth(c) > 320)
                resultTable_->setColumnWidth(c, 320);
        }

        const QString truncatedNote = lastResult_.result.truncated
                                          ? QStringLiteral("（结果已按上限截断）")
                                          : QString();
        statusLabel_->setText(quesail::trText(QStringLiteral("引擎：%1 · 返回 %2 行%3 · 耗时 %4 ms"))
                                  .arg(lastResult_.engineUsed)
                                  .arg(lastResult_.result.rows.size())
                                  .arg(truncatedNote)
                                  .arg(lastResult_.result.elapsedMs));
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void FileAnalyticsPane::stopOperation() {
    if (inspectCancel_)
        inspectCancel_->store(true);
    if (queryCancel_)
        queryCancel_->store(true);
}

void FileAnalyticsPane::exportResult() {
    if (lastResult_.result.columns.isEmpty())
        return;

    try {
        quesail::ui::ExportContext context;
        context.connection = QStringLiteral("本地文件分析");
        const quesail::DatabaseKind dialect =
            lastResult_.engineUsed == QLatin1String("DuckDB") ? quesail::DatabaseKind::DuckDb
                                                              : quesail::DatabaseKind::SQLite;
        const QString tableName = sources_.isEmpty() ? QStringLiteral("local_analytics") : sources_.first().alias;
        const QString path = quesail::ui::exportCachedResult(
            this, lastResult_.result, context, QStringLiteral("本地文件分析结果"), dialect, tableName);
        if (!path.isEmpty())
            statusLabel_->setText(quesail::trText(QStringLiteral("已导出结果至：%1")).arg(path));
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"), QString::fromUtf8(e.what()));
    }
}

void FileAnalyticsPane::rebuildSourceViews(const QString &selectAlias) {
    const QSignalBlocker blockList(fileList_);
    const QSignalBlocker blockTree(schemaTree_);

    fileList_->clear();
    schemaTree_->clear();

    int targetRow = -1;
    for (int i = 0; i < sources_.size(); ++i) {
        const auto &src = sources_.at(i);
        const QString fileName = QFileInfo(src.path).fileName();
        const QString formatText = quesail::localFileFormatLabel(src.format);
        const QString sizeText = formatFileSize(src.fileSizeBytes);

        auto *listItem = new QListWidgetItem(
            quesail::ui::objectIcon(QStringLiteral("table")),
            QStringLiteral("%1  (%2 · %3 · %4)").arg(src.alias, fileName, formatText, sizeText),
            fileList_);
        listItem->setData(Qt::UserRole, src.alias);
        listItem->setToolTip(quesail::trText(QStringLiteral("%1\n格式：%2\n大小：%3\n列数：%4"))
                                 .arg(src.path, formatText, sizeText)
                                 .arg(src.columns.size()));

        auto *treeItem = new QTreeWidgetItem(schemaTree_);
        treeItem->setIcon(0, quesail::ui::objectIcon(QStringLiteral("table")));
        treeItem->setText(0, src.alias);
        treeItem->setData(0, Qt::UserRole, src.alias);
        treeItem->setText(2, sizeText);
        treeItem->setToolTip(0, src.path);

        treeItem->setText(1, formatText);
        treeItem->setData(1, quesail::ui::kBadgeKindRole, badgeKindForFormat(src.format));

        for (int c = 0; c < src.columns.size(); ++c) {
            auto *colItem = new QTreeWidgetItem(treeItem);
            colItem->setIcon(0, quesail::ui::objectIcon(QStringLiteral("column")));
            colItem->setText(0, src.columns.at(c));
            colItem->setData(0, Qt::UserRole + 1, src.columns.at(c));
            colItem->setText(1, src.columnTypes.value(c, QStringLiteral("VARCHAR")));
        }
        treeItem->setExpanded(true);

        if (!selectAlias.isEmpty() && src.alias == selectAlias)
            targetRow = i;
    }

    if (targetRow >= 0) {
        fileList_->setCurrentRow(targetRow);
        if (auto *top = schemaTree_->topLevelItem(targetRow))
            schemaTree_->setCurrentItem(top);
    }
}

void FileAnalyticsPane::syncTreeSelectionFromList() {
    const int row = fileList_->currentRow();
    if (row < 0 || row >= schemaTree_->topLevelItemCount())
        return;
    const QSignalBlocker blocker(schemaTree_);
    schemaTree_->setCurrentItem(schemaTree_->topLevelItem(row));
}

void FileAnalyticsPane::syncListSelectionFromTree() {
    auto *item = schemaTree_->currentItem();
    while (item && item->parent())
        item = item->parent();
    if (!item)
        return;
    const int row = schemaTree_->indexOfTopLevelItem(item);
    if (row >= 0 && row < fileList_->count()) {
        const QSignalBlocker blocker(fileList_);
        fileList_->setCurrentRow(row);
    }
}

void FileAnalyticsPane::insertSqlTemplateForAlias(const QString &alias) {
    const QString snippet = QStringLiteral("SELECT * FROM %1 LIMIT 100").arg(alias);
    if (sqlEditor_->toPlainText().trimmed().isEmpty()) {
        sqlEditor_->setPlainText(snippet);
        sqlEditor_->moveCursor(QTextCursor::End);
    } else {
        insertTextAtCursor(snippet);
    }
    sqlEditor_->setFocus();
}

void FileAnalyticsPane::insertTextAtCursor(const QString &text) {
    QTextCursor cursor = sqlEditor_->textCursor();
    cursor.insertText(text);
    sqlEditor_->setTextCursor(cursor);
    sqlEditor_->setFocus();
}

void FileAnalyticsPane::copySelectedCells() {
    const auto *selection = resultTable_->selectionModel();
    if (!selection)
        return;
    const QModelIndexList indexes = selection->selectedIndexes();
    if (indexes.isEmpty())
        return;

    int minRow = indexes.first().row();
    int maxRow = minRow;
    int minCol = indexes.first().column();
    int maxCol = minCol;
    for (const QModelIndex &idx : indexes) {
        minRow = qMin(minRow, idx.row());
        maxRow = qMax(maxRow, idx.row());
        minCol = qMin(minCol, idx.column());
        maxCol = qMax(maxCol, idx.column());
    }

    QStringList lines;
    for (int r = minRow; r <= maxRow; ++r) {
        QStringList cells;
        for (int c = minCol; c <= maxCol; ++c) {
            const QModelIndex idx = resultModel_->index(r, c);
            cells.append(selection->isSelected(idx) ? resultModel_->data(idx, Qt::EditRole).toString() : QString());
        }
        lines.append(cells.join(QLatin1Char('\t')));
    }
    QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
}

void FileAnalyticsPane::updateEngineBadge(const QString &overrideEngine) {
    QString engine = overrideEngine;
    if (engine.isEmpty()) {
        const bool hasXlsx = std::any_of(sources_.cbegin(), sources_.cend(), [](const auto &src) {
            return src.format == quesail::LocalFileFormat::Xlsx;
        });
        const bool hasDuckDb = quesail::availableDrivers().contains(quesail::DatabaseKind::DuckDb);
        engine = (hasDuckDb && !hasXlsx) ? QStringLiteral("DuckDB") : QStringLiteral("SQLite");
    }
    const QString badgeKind = engine == QLatin1String("DuckDB") ? QStringLiteral("dev") : QStringLiteral("staging");
    applyBadgeAppearance(engineBadge_, engine, badgeKind);
}

void FileAnalyticsPane::updateActionStates() {
    const bool busy = inspecting_ || querying_;
    addButton_->setEnabled(!busy);
    removeButton_->setEnabled(!busy && (fileList_->currentRow() >= 0 || schemaTree_->currentItem() != nullptr));
    clearButton_->setEnabled(!busy && !sources_.isEmpty());
    runButton_->setEnabled(!busy);
    stopButton_->setEnabled(busy);
    exportButton_->setEnabled(!busy && !lastResult_.result.columns.isEmpty());
}

QString FileAnalyticsPane::makeUniqueAlias(const QString &baseAlias,
                                         const QVector<quesail::LocalFileSource> &existing) const {
    const QString stem = baseAlias.isEmpty() ? QStringLiteral("dataset") : baseAlias;
    QSet<QString> used;
    for (const auto &src : existing)
        used.insert(src.alias.toLower());
    if (!used.contains(stem.toLower()))
        return stem;
    int suffix = 2;
    QString candidate;
    do {
        candidate = QStringLiteral("%1_%2").arg(stem).arg(suffix++);
    } while (used.contains(candidate.toLower()));
    return candidate;
}
