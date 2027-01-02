#include "query_history_pane.hpp"
#include "project_scope_controller.hpp"
#include "tool_pane_project_scope.hpp"
#include "application_settings.hpp"
#include "background_job.hpp"
#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/cst/formatter.hpp"

#include "components.hpp"
#include "search_highlights.hpp"
#include "message_dialog.hpp"
#include "quesail/database_types.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRunnable>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableView>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <atomic>
#include <chrono>
#include <type_traits>
#include <utility>

namespace {

template <typename Fn>
void runInPool(Fn &&fn) {
    quesail::ui::startGuardedRunnable(QThreadPool::globalInstance(), "query-history", std::forward<Fn>(fn));
}

QString formatTimestamp(qint64 utcMs) {
    if (utcMs <= 0)
        return QStringLiteral("-");
    return QDateTime::fromMSecsSinceEpoch(utcMs).toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString statusLabel(quesail::QueryHistoryStatus status) {
    switch (status) {
    case quesail::QueryHistoryStatus::Succeeded: return quesail::trText(QStringLiteral("成功"));
    case quesail::QueryHistoryStatus::Failed: return quesail::trText(QStringLiteral("失败"));
    case quesail::QueryHistoryStatus::Cancelled: return quesail::trText(QStringLiteral("已取消"));
    }
    return {};
}

QString statusBadgeKind(quesail::QueryHistoryStatus status) {
    switch (status) {
    case quesail::QueryHistoryStatus::Succeeded: return QStringLiteral("success");
    case quesail::QueryHistoryStatus::Failed: return QStringLiteral("danger");
    case quesail::QueryHistoryStatus::Cancelled: return QStringLiteral("warning");
    }
    return {};
}

QString connectionDisplayName(const quesail::QueryHistoryEntry &entry) {
    const QString name = entry.connectionName.isEmpty() ? entry.profileId : entry.connectionName;
    if (name.isEmpty())
        return QStringLiteral("-");
    if (entry.environment == quesail::ConnectionEnvironment::Unspecified)
        return name;
    return QStringLiteral("%1 [%2]").arg(name, quesail::connectionEnvironmentLabel(entry.environment));
}

QString databaseDisplayName(const quesail::QueryHistoryEntry &entry) {
    if (!entry.database.isEmpty() && !entry.schema.isEmpty())
        return QStringLiteral("%1.%2").arg(entry.database, entry.schema);
    if (!entry.database.isEmpty())
        return entry.database;
    if (!entry.schema.isEmpty())
        return entry.schema;
    return QStringLiteral("-");
}

QString makeSqlSnippet(const QString &sql) {
    constexpr int kMaxChars = 140;
    QString line;
    line.reserve(qMin(sql.size(), kMaxChars + 8));
    bool lastWasSpace = true;
    for (int i = 0; i < sql.size(); ++i) {
        const QChar ch = sql.at(i);
        if (ch.isSpace()) {
            if (!lastWasSpace) {
                line.append(QLatin1Char(' '));
                lastWasSpace = true;
            }
        } else {
            line.append(ch);
            lastWasSpace = false;
        }
        if (line.size() > kMaxChars) {
            line.truncate(kMaxChars);
            if (!line.isEmpty() && line.at(line.size() - 1).isHighSurrogate())
                line.chop(1);
            line.append(QStringLiteral("…"));
            break;
        }
    }
    return line.trimmed();
}

QString rowsSummary(const quesail::QueryHistoryEntry &entry) {
    if (entry.returnedRows > 0)
        return QString::number(entry.returnedRows);
    if (entry.affectedRows > 0)
        return quesail::trText(QStringLiteral("%1 (影响)")).arg(entry.affectedRows);
    return QStringLiteral("0");
}

void applyBadgeStyle(QLabel *label, const QString &text, const QString &kind) {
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

} // namespace

class QueryHistoryModel final : public QAbstractTableModel {
public:
    enum Column {
        ColTime = 0,
        ColConnection,
        ColDatabase,
        ColSql,
        ColDuration,
        ColRows,
        ColStatus,
        ColumnCount
    };

    explicit QueryHistoryModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setEntries(QVector<quesail::QueryHistoryEntry> entries) {
        beginResetModel();
        entries_ = std::move(entries);
        endResetModel();
    }

    const QVector<quesail::QueryHistoryEntry> &entries() const { return entries_; }

    const quesail::QueryHistoryEntry *entryAt(int row) const {
        if (row < 0 || row >= entries_.size())
            return nullptr;
        return &entries_.at(row);
    }

    int rowOfId(qint64 id) const {
        if (id <= 0)
            return -1;
        for (int i = 0; i < entries_.size(); ++i) {
            if (entries_.at(i).id == id)
                return i;
        }
        return -1;
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : entries_.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : ColumnCount;
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= entries_.size())
            return {};
        const auto &entry = entries_.at(index.row());

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case ColTime: return formatTimestamp(entry.executedAtUtcMs);
            case ColConnection: return connectionDisplayName(entry);
            case ColDatabase: return databaseDisplayName(entry);
            case ColSql: return makeSqlSnippet(entry.sql);
            case ColDuration: return QStringLiteral("%1 ms").arg(entry.durationMs);
            case ColRows: return rowsSummary(entry);
            case ColStatus: return statusLabel(entry.status);
            default: break;
            }
        } else if (role == Qt::DecorationRole && index.column() == ColConnection) {
            return quesail::ui::connectionListIcon(entry.driver);
        } else if (role == Qt::TextAlignmentRole) {
            if (index.column() == ColDuration || index.column() == ColRows)
                return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
            if (index.column() == ColStatus)
                return static_cast<int>(Qt::AlignCenter);
            return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
        } else if (role == Qt::ForegroundRole && index.column() == ColStatus) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            switch (entry.status) {
            case quesail::QueryHistoryStatus::Succeeded: return QColor(p.success);
            case quesail::QueryHistoryStatus::Failed: return QColor(p.danger);
            case quesail::QueryHistoryStatus::Cancelled: return QColor(p.warning);
            }
        } else if (role == Qt::ToolTipRole) {
            if (index.column() == ColSql)
                return entry.sql.left(1024);
            if (index.column() == ColStatus && !entry.errorSummary.isEmpty())
                return entry.errorSummary;
        }
        return {};
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case ColTime: return quesail::trText(QStringLiteral("时间"));
        case ColConnection: return quesail::trText(QStringLiteral("连接"));
        case ColDatabase: return quesail::trText(QStringLiteral("数据库"));
        case ColSql: return quesail::trText(QStringLiteral("SQL 摘要"));
        case ColDuration: return quesail::trText(QStringLiteral("耗时"));
        case ColRows: return quesail::trText(QStringLiteral("行数"));
        case ColStatus: return quesail::trText(QStringLiteral("状态"));
        default: return {};
        }
    }

private:
    QVector<quesail::QueryHistoryEntry> entries_;
};

QueryHistoryPane::QueryHistoryPane(const QString &dataDirectory,
                                   const QVector<quesail::ConnectionProfile> *profiles,
                                   bool *recordingEnabled,
                                   QWidget *parent)
    : WorkspacePane(parent),
      dataDirectory_(dataDirectory),
      dbPath_(quesail::queryHistoryPath(dataDirectory)),
      profiles_(profiles),
      recordingEnabled_(recordingEnabled) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("queryHistoryPane"));

    const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top toolbar
    auto *toolbar = new QWidget(this);
    toolbar->setObjectName(QStringLiteral("queryViewToolbar"));
    toolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *toolbarLayout = new QHBoxLayout(toolbar);
    toolbarLayout->setContentsMargins(10, 6, 10, 6);
    toolbarLayout->setSpacing(8);

    searchInput_ = new quesail::ui::TextInput(toolbar);
    searchInput_->setObjectName(QStringLiteral("historySearchInput"));
    searchInput_->setPlaceholderText(QStringLiteral("搜索 SQL、连接、库名或错误信息"));
    searchInput_->setClearButtonEnabled(true);
    searchInput_->setMinimumWidth(210);
    searchInput_->setMaximumWidth(340);
    toolbarLayout->addWidget(searchInput_, 2);

    connectionSelect_ = new quesail::ui::Select(toolbar);
    connectionSelect_->setObjectName(QStringLiteral("historyConnectionSelect"));
    connectionSelect_->setProperty("elideCurrentText", true);
    connectionSelect_->setMinimumWidth(140);
    connectionSelect_->setMaximumWidth(220);
    connectionSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    toolbarLayout->addWidget(connectionSelect_);

    statusSelect_ = new quesail::ui::Select(toolbar);
    statusSelect_->setObjectName(QStringLiteral("historyStatusSelect"));
    statusSelect_->addItem(QStringLiteral("全部"), -1);
    statusSelect_->addItem(QStringLiteral("成功"), static_cast<int>(quesail::QueryHistoryStatus::Succeeded));
    statusSelect_->addItem(QStringLiteral("失败"), static_cast<int>(quesail::QueryHistoryStatus::Failed));
    statusSelect_->addItem(QStringLiteral("已取消"), static_cast<int>(quesail::QueryHistoryStatus::Cancelled));
    statusSelect_->setMinimumWidth(96);
    toolbarLayout->addWidget(statusSelect_);

    recordingCheck_ = new quesail::ui::CheckBox(QStringLiteral("记录执行历史"), toolbar);
    recordingCheck_->setObjectName(QStringLiteral("historyRecordingCheck"));
    recordingCheck_->setChecked(recordingEnabled_ ? *recordingEnabled_ : true);
    toolbarLayout->addWidget(recordingCheck_);

    crossProjectCheck_ = createCrossProjectToggle(
        toolbar, [this] { reload(); }, quesail::trText(QStringLiteral("显示其他项目历史")));
    crossProjectCheck_->setObjectName(QStringLiteral("queryHistoryCrossProjectCheck"));
    toolbarLayout->addWidget(crossProjectCheck_);

    toolbarLayout->addStretch(1);

    summaryLabel_ = new QLabel(toolbar);
    summaryLabel_->setObjectName(QStringLiteral("muted"));
    summaryLabel_->setTextFormat(Qt::PlainText);
    toolbarLayout->addWidget(summaryLabel_);

    refreshBtn_ = new quesail::ui::Button(QStringLiteral("刷新"), QStringLiteral("historyRefresh"),
                                          quesail::ui::QuickActionIcon::Refresh, toolbar);
    toolbarLayout->addWidget(refreshBtn_);

    clearBtn_ = new quesail::ui::Button(QStringLiteral("清空"), QStringLiteral("historyClear"),
                                        quesail::ui::QuickActionIcon::Erase, toolbar);
    toolbarLayout->addWidget(clearBtn_);

    root->addWidget(toolbar);

    // Main horizontal splitter: table on the left, detail inspector card on the right
    splitter_ = new QSplitter(Qt::Horizontal, this);
    splitter_->setChildrenCollapsible(false);

    model_ = new QueryHistoryModel(this);
    tableView_ = new QTableView(splitter_);
    tableView_->setObjectName(QStringLiteral("historyTableView"));
    tableView_->setModel(model_);
    quesail::ui::bindViewSearchHighlight(tableView_, searchInput_);
    tableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    tableView_->setAlternatingRowColors(true);
    tableView_->setWordWrap(false);
    tableView_->setShowGrid(false);
    tableView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tableView_->setContextMenuPolicy(Qt::CustomContextMenu);
    tableView_->verticalHeader()->setVisible(false);
    tableView_->verticalHeader()->setDefaultSectionSize(28);
    tableView_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    tableView_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    auto *header = tableView_->horizontalHeader();
    header->setHighlightSections(false);
    header->setStretchLastSection(false);
    header->setSectionResizeMode(QueryHistoryModel::ColTime, QHeaderView::Interactive);
    header->setSectionResizeMode(QueryHistoryModel::ColConnection, QHeaderView::Interactive);
    header->setSectionResizeMode(QueryHistoryModel::ColDatabase, QHeaderView::Interactive);
    header->setSectionResizeMode(QueryHistoryModel::ColSql, QHeaderView::Stretch);
    header->setSectionResizeMode(QueryHistoryModel::ColDuration, QHeaderView::Interactive);
    header->setSectionResizeMode(QueryHistoryModel::ColRows, QHeaderView::Interactive);
    header->setSectionResizeMode(QueryHistoryModel::ColStatus, QHeaderView::Interactive);
    tableView_->setColumnWidth(QueryHistoryModel::ColTime, 148);
    tableView_->setColumnWidth(QueryHistoryModel::ColConnection, 150);
    tableView_->setColumnWidth(QueryHistoryModel::ColDatabase, 120);
    tableView_->setColumnWidth(QueryHistoryModel::ColDuration, 82);
    tableView_->setColumnWidth(QueryHistoryModel::ColRows, 72);
    tableView_->setColumnWidth(QueryHistoryModel::ColStatus, 78);
    splitter_->addWidget(tableView_);

    // Right inspector container
    auto *inspectorWrapper = new QWidget(splitter_);
    auto *wrapperLayout = new QVBoxLayout(inspectorWrapper);
    wrapperLayout->setContentsMargins(10, 10, 10, 10);
    wrapperLayout->setSpacing(0);

    inspectorCard_ = new QFrame(inspectorWrapper);
    inspectorCard_->setObjectName(QStringLiteral("historyInspectorCard"));
    quesail::ui::styleCardPanel(inspectorCard_);
    auto *cardLayout = new QVBoxLayout(inspectorCard_);
    cardLayout->setContentsMargins(14, 14, 14, 14);
    cardLayout->setSpacing(10);

    inspectorEmptyLabel_ = new QLabel(QStringLiteral("选择左侧一条执行记录查看详情"), inspectorCard_);
    inspectorEmptyLabel_->setObjectName(QStringLiteral("muted"));
    inspectorEmptyLabel_->setAlignment(Qt::AlignCenter);
    inspectorEmptyLabel_->setWordWrap(true);
    cardLayout->addWidget(inspectorEmptyLabel_, 1);

    inspectorContent_ = new QWidget(inspectorCard_);
    auto *contentLayout = new QVBoxLayout(inspectorContent_);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(10);

    // Badges row
    auto *badgesRow = new QHBoxLayout;
    badgesRow->setSpacing(6);
    statusBadge_ = quesail::ui::makeBadgeLabel(QString(), QStringLiteral("success"), inspectorContent_);
    envBadge_ = quesail::ui::makeBadgeLabel(QString(), QStringLiteral("dev"), inspectorContent_);
    truncatedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("SQL 已截断 (64 KiB)"),
                                                  QStringLiteral("warning"), inspectorContent_);
    badgesRow->addWidget(statusBadge_);
    badgesRow->addWidget(envBadge_);
    badgesRow->addWidget(truncatedBadge_);
    badgesRow->addStretch(1);
    contentLayout->addLayout(badgesRow);

    // Metadata grid
    auto *metaGrid = new QGridLayout;
    metaGrid->setHorizontalSpacing(10);
    metaGrid->setVerticalSpacing(4);
    metaGrid->setColumnStretch(1, 1);

    auto addMetaRow = [&](int row, const QString &labelText, QLabel *&valueLabel) {
        auto *key = new QLabel(labelText, inspectorContent_);
        key->setObjectName(QStringLiteral("objectPropertyKey"));
        key->setTextFormat(Qt::PlainText);
        valueLabel = new QLabel(inspectorContent_);
        valueLabel->setTextFormat(Qt::PlainText);
        valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        valueLabel->setWordWrap(true);
        metaGrid->addWidget(key, row, 0, Qt::AlignTop);
        metaGrid->addWidget(valueLabel, row, 1, Qt::AlignTop);
    };

    addMetaRow(0, QStringLiteral("执行时间"), timeValue_);
    addMetaRow(1, QStringLiteral("连接 / 驱动"), connectionValue_);
    addMetaRow(2, QStringLiteral("库 / Schema"), databaseValue_);
    addMetaRow(3, QStringLiteral("执行耗时"), durationValue_);
    addMetaRow(4, QStringLiteral("行数统计"), rowsValue_);
    contentLayout->addLayout(metaGrid);

    // SQL section header and toolbar
    auto *sqlHeaderRow = new QHBoxLayout;
    quesail::ui::compactToolbarRow(sqlHeaderRow, 0, 0, 0);
    auto *sqlLabel = new QLabel(QStringLiteral("SQL 语句"), inspectorContent_);
    sqlLabel->setObjectName(QStringLiteral("sectionTitle"));
    sqlHeaderRow->addWidget(sqlLabel);
    sqlHeaderRow->addStretch(1);

    formatSqlBtn_ = new quesail::ui::Button(QStringLiteral("格式化"), QStringLiteral("historyFormatSql"),
                                            quesail::ui::QuickActionIcon::Format, inspectorContent_);
    formatSqlBtn_->setCheckable(true);
    formatSqlBtn_->setToolTip(QStringLiteral("切换原始与格式化 SQL 显示"));
    sqlHeaderRow->addWidget(formatSqlBtn_);

    foldAllBtn_ = new quesail::ui::Button(QStringLiteral("全部折叠"), QStringLiteral("historyFoldAll"),
                                          quesail::ui::QuickActionIcon::Fold, inspectorContent_);
    sqlHeaderRow->addWidget(foldAllBtn_);

    unfoldAllBtn_ = new quesail::ui::Button(QStringLiteral("全部展开"), QStringLiteral("historyUnfoldAll"),
                                            quesail::ui::QuickActionIcon::Unfold, inspectorContent_);
    sqlHeaderRow->addWidget(unfoldAllBtn_);

    findSqlBtn_ = new quesail::ui::Button(QStringLiteral("查找"), QStringLiteral("historyFindSql"),
                                          quesail::ui::QuickActionIcon::Search, inspectorContent_);
    sqlHeaderRow->addWidget(findSqlBtn_);
    contentLayout->addLayout(sqlHeaderRow);

    sqlView_ = new SqlEditor(inspectorContent_);
    sqlView_->setObjectName(QStringLiteral("historySqlView"));
    sqlView_->setReadOnly(true);
    sqlView_->setStatementGutterEnabled(false);
    sqlView_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    contentLayout->addWidget(sqlView_, 2);

    diagnosticStatusLabel_ = new QLabel(inspectorContent_);
    diagnosticStatusLabel_->setObjectName(QStringLiteral("historyDiagnosticStatus"));
    diagnosticStatusLabel_->setMaximumWidth(420);
    diagnosticStatusLabel_->setTextFormat(Qt::PlainText);
    contentLayout->addWidget(diagnosticStatusLabel_);
    bindLiveSqlDiagnosticStatus(sqlView_, diagnosticStatusLabel_, false);

    // Error box
    errorBox_ = new QFrame(inspectorContent_);
    errorBox_->setObjectName(QStringLiteral("historyErrorBox"));
    auto *errorLayout = new QVBoxLayout(errorBox_);
    errorLayout->setContentsMargins(8, 6, 8, 8);
    errorLayout->setSpacing(4);
    errorTitle_ = new QLabel(QStringLiteral("错误信息"), errorBox_);
    errorLayout->addWidget(errorTitle_);
    errorView_ = new QPlainTextEdit(errorBox_);
    errorView_->setReadOnly(true);
    errorView_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    errorView_->setMaximumHeight(110);
    errorLayout->addWidget(errorView_);
    contentLayout->addWidget(errorBox_);
    Q_UNUSED(palette);

    // Action buttons
    auto *actionsRow = new QHBoxLayout;
    actionsRow->setSpacing(8);
    openInQueryBtn_ = new quesail::ui::Button(QStringLiteral("在新建查询中打开"), QStringLiteral("historyOpenInQuery"),
                                              quesail::ui::QuickActionIcon::NewQuery, inspectorContent_);
    openInQueryBtn_->setProperty("primary", true);
    copySqlBtn_ = new quesail::ui::Button(QStringLiteral("复制到剪贴板"), QStringLiteral("historyCopySql"),
                                          quesail::ui::QuickActionIcon::Copy, inspectorContent_);
    deleteBtn_ = new quesail::ui::Button(QStringLiteral("删除记录"), QStringLiteral("historyDeleteEntry"),
                                         quesail::ui::QuickActionIcon::Remove, inspectorContent_);
    actionsRow->addWidget(openInQueryBtn_);
    actionsRow->addWidget(copySqlBtn_);
    actionsRow->addStretch(1);
    actionsRow->addWidget(deleteBtn_);
    contentLayout->addLayout(actionsRow);

    cardLayout->addWidget(inspectorContent_, 1);
    wrapperLayout->addWidget(inspectorCard_, 1);
    splitter_->addWidget(inspectorWrapper);
    splitter_->setStretchFactor(0, 3);
    splitter_->setStretchFactor(1, 2);
    splitter_->setSizes({640, 400});

    root->addWidget(splitter_, 1);

    // Search debounce timer
    searchDebounce_ = new QTimer(this);
    searchDebounce_->setSingleShot(true);
    searchDebounce_->setInterval(200);

    connect(searchDebounce_, &QTimer::timeout, this, &QueryHistoryPane::scheduleReload);
    connect(searchInput_, &QLineEdit::textChanged, this, [this] { searchDebounce_->start(); });
    connect(searchInput_, &QLineEdit::returnPressed, this, [this] {
        searchDebounce_->stop();
        scheduleReload();
    });
    connect(connectionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { scheduleReload(); });
    connect(statusSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { scheduleReload(); });
    connect(recordingCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (recordingEnabled_)
            *recordingEnabled_ = checked;
        emit recordingToggled(checked);
    });
    connect(refreshBtn_, &QToolButton::clicked, this, &QueryHistoryPane::reload);
    connect(clearBtn_, &QToolButton::clicked, this, &QueryHistoryPane::clearHistory);

    connect(tableView_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this](const QItemSelection &, const QItemSelection &) {
                const auto *entry = selectedEntry();
                selectedEntryId_ = entry ? entry->id : 0;
                updateInspector();
            });
    connect(tableView_, &QTableView::doubleClicked, this, [this](const QModelIndex &) { openSelectedSql(); });
    connect(tableView_, &QWidget::customContextMenuRequested, this, &QueryHistoryPane::showTableContextMenu);

    connect(openInQueryBtn_, &QToolButton::clicked, this, &QueryHistoryPane::openSelectedSql);
    connect(copySqlBtn_, &QToolButton::clicked, this, &QueryHistoryPane::copySelectedSql);
    connect(deleteBtn_, &QToolButton::clicked, this, &QueryHistoryPane::deleteSelectedEntry);
    connect(formatSqlBtn_, &QToolButton::toggled, this, &QueryHistoryPane::toggleFormatSql);
    connect(foldAllBtn_, &QToolButton::clicked, this, [this] {
        if (sqlView_)
            sqlView_->foldAll();
    });
    connect(unfoldAllBtn_, &QToolButton::clicked, this, [this] {
        if (sqlView_)
            sqlView_->unfoldAll();
    });
    connect(findSqlBtn_, &QToolButton::clicked, this, [this] {
        if (sqlView_)
            sqlView_->showFind(false);
    });

    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    applyThemeStyles();
    rebuildConnectionFilter();
    updateInspector();
    reload();
}

QueryHistoryPane::~QueryHistoryPane() = default;

void QueryHistoryPane::reload() {
    rebuildConnectionFilter();
    if (recordingEnabled_ && recordingCheck_) {
        const QSignalBlocker blocker(recordingCheck_);
        recordingCheck_->setChecked(*recordingEnabled_);
    }
    scheduleReload();
}

void QueryHistoryPane::rebuildConnectionFilter() {
    if (!connectionSelect_)
        return;
    const QString currentId = connectionSelect_->currentData().toString();
    const QSignalBlocker blocker(connectionSelect_);
    connectionSelect_->clear();
    connectionSelect_->addItem(quesail::trText(QStringLiteral("全部连接")), QString());
    const bool includeOthers = crossProjectCheck_ && crossProjectCheck_->isChecked();
    populateToolPaneConnectionCombo(this, connectionSelect_, profiles_, includeOthers, currentId, {});
    const int idx = currentId.isEmpty() ? 0 : connectionSelect_->findData(currentId);
    connectionSelect_->setCurrentIndex(idx >= 0 ? idx : 0);
}

quesail::QueryHistoryFilter QueryHistoryPane::currentFilter() const {
    quesail::QueryHistoryFilter filter;
    filter.searchText = searchInput_ ? searchInput_->text().trimmed() : QString();
    filter.profileId = connectionSelect_ ? connectionSelect_->currentData().toString() : QString();
    const bool includeOthers = crossProjectCheck_ && crossProjectCheck_->isChecked();
    if (filter.profileId.isEmpty() && !includeOthers) {
        if (const auto *pc = ProjectScopeController::findOn(window());
            pc && !pc->activeProjectId().isEmpty()) {
            filter.filterByProfileIds = true;
            const auto visible = pc->visibleProfiles();
            for (int i = 0; i < int(visible.size()); ++i)
                filter.profileIds.push_back(visible.at(i).id);
        }
    }
    const int statusVal = statusSelect_ ? statusSelect_->currentData().toInt() : -1;
    if (statusVal >= 0)
        filter.status = static_cast<quesail::QueryHistoryStatus>(statusVal);
    filter.limit = 500;
    filter.offset = 0;
    return filter;
}

void QueryHistoryPane::scheduleReload() {
    const quint64 generation = ++loadGeneration_;
    const quesail::QueryHistoryFilter filter = currentFilter();
    const QString dbPath = dbPath_;
    const QPointer<QueryHistoryPane> guard(this);

    runInPool([guard, generation, filter, dbPath] {
        QVector<quesail::QueryHistoryEntry> entries;
        QString error;
        try {
            quesail::QueryHistoryStore store(dbPath);
            entries = store.query(filter);
        } catch (const std::exception &ex) {
            error = QString::fromUtf8(ex.what());
        }
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [guard, generation, entries = std::move(entries), error]() mutable {
                    if (guard)
                        guard->applyLoadedEntries(generation, std::move(entries), error);
                },
                Qt::QueuedConnection);
        }
    });
}

void QueryHistoryPane::applyLoadedEntries(quint64 generation,
                                            QVector<quesail::QueryHistoryEntry> entries,
                                            const QString &error) {
    if (generation != loadGeneration_)
        return;

    const qint64 previousId = selectedEntryId_;
    model_->setEntries(std::move(entries));

    int rowToSelect = model_->rowOfId(previousId);
    if (rowToSelect < 0 && model_->rowCount() > 0)
        rowToSelect = 0;

    if (rowToSelect >= 0) {
        const QModelIndex idx = model_->index(rowToSelect, 0);
        const QSignalBlocker blocker(tableView_->selectionModel());
        tableView_->selectRow(rowToSelect);
        tableView_->setCurrentIndex(idx);
        if (const auto *entry = model_->entryAt(rowToSelect))
            selectedEntryId_ = entry->id;
    } else {
        selectedEntryId_ = 0;
        tableView_->clearSelection();
    }

    updateSummaryLabel(error);
    updateInspector();
}

void QueryHistoryPane::updateSummaryLabel(const QString &error) {
    if (!summaryLabel_)
        return;
    if (!error.isEmpty()) {
        summaryLabel_->setText(quesail::trText(QStringLiteral("读取失败: %1")).arg(error));
        return;
    }
    const int count = model_->rowCount();
    if (count >= 500)
        summaryLabel_->setText(QStringLiteral("显示最近 500 条"));
    else
        summaryLabel_->setText(quesail::trText(QStringLiteral("共 %1 条")).arg(count));
}

const quesail::QueryHistoryEntry *QueryHistoryPane::selectedEntry() const {
    if (!tableView_ || !tableView_->selectionModel())
        return nullptr;
    const auto rows = tableView_->selectionModel()->selectedRows();
    if (rows.isEmpty())
        return nullptr;
    return model_->entryAt(rows.first().row());
}

void QueryHistoryPane::updateInspector() {
    const auto *entry = selectedEntry();
    const bool hasSelection = entry != nullptr;
    inspectorEmptyLabel_->setVisible(!hasSelection);
    inspectorContent_->setVisible(hasSelection);
    if (!hasSelection) {
        currentInspectorEntryId_ = 0;
        currentInspectorRawSql_.clear();
        formattedEntryId_ = 0;
        formattedSqlCache_.clear();
        ++formatGeneration_;
        return;
    }

    applyBadgeStyle(statusBadge_, statusLabel(entry->status), statusBadgeKind(entry->status));

    if (entry->environment != quesail::ConnectionEnvironment::Unspecified) {
        applyBadgeStyle(envBadge_, quesail::connectionEnvironmentLabel(entry->environment),
                        quesail::connectionEnvironmentKey(entry->environment));
        envBadge_->setVisible(true);
    } else {
        envBadge_->setVisible(false);
    }

    if (entry->truncated) {
        applyBadgeStyle(truncatedBadge_, QStringLiteral("SQL 已截断 (64 KiB)"), QStringLiteral("warning"));
        truncatedBadge_->setVisible(true);
    } else {
        truncatedBadge_->setVisible(false);
    }

    timeValue_->setText(formatTimestamp(entry->executedAtUtcMs));

    const QString connName = entry->connectionName.isEmpty() ? entry->profileId : entry->connectionName;
    const QString driverName = quesail::databaseKindName(entry->driver);
    connectionValue_->setText(driverName.isEmpty()
                                  ? (connName.isEmpty() ? QStringLiteral("-") : connName)
                                  : QStringLiteral("%1 (%2)").arg(connName.isEmpty() ? QStringLiteral("-") : connName,
                                                                  driverName));

    databaseValue_->setText(databaseDisplayName(*entry));
    durationValue_->setText(QStringLiteral("%1 ms").arg(entry->durationMs));
    rowsValue_->setText(quesail::trText(QStringLiteral("返回 %1 行 / 影响 %2 行")).arg(entry->returnedRows).arg(entry->affectedRows));

    const quesail::ConnectionProfile *matchedProfile = nullptr;
    if (profiles_ && !entry->profileId.isEmpty()) {
        for (const auto &profile : *profiles_) {
            if (profile.id == entry->profileId) {
                matchedProfile = &profile;
                break;
            }
        }
    }
    if (matchedProfile)
        sqlView_->setDatabaseContext(*matchedProfile, entry->database, entry->schema);
    else
        sqlView_->setDiagnosticContext(entry->driver, entry->database, entry->schema);

    const bool entryChanged = (currentInspectorEntryId_ != entry->id || currentInspectorRawSql_ != entry->sql);
    if (entryChanged) {
        currentInspectorEntryId_ = entry->id;
        currentInspectorRawSql_ = entry->sql;
        formattedEntryId_ = 0;
        formattedSqlCache_.clear();
        ++formatGeneration_;
        if (formatSqlBtn_) {
            const QSignalBlocker blocker(formatSqlBtn_);
            formatSqlBtn_->setChecked(false);
        }
        sqlView_->setPlainText(entry->sql);
    }

    const bool hasSql = !entry->sql.isEmpty();
    if (formatSqlBtn_)
        formatSqlBtn_->setEnabled(hasSql);
    if (foldAllBtn_)
        foldAllBtn_->setEnabled(hasSql);
    if (unfoldAllBtn_)
        unfoldAllBtn_->setEnabled(hasSql);
    if (findSqlBtn_)
        findSqlBtn_->setEnabled(hasSql);
    openInQueryBtn_->setEnabled(hasSql);
    copySqlBtn_->setEnabled(hasSql);

    const bool hasError = !entry->errorSummary.trimmed().isEmpty();
    errorBox_->setVisible(hasError);
    errorView_->setPlainText(hasError ? entry->errorSummary : QString());
}

void QueryHistoryPane::toggleFormatSql(bool checked) {
    const auto *entry = selectedEntry();
    if (!entry || !sqlView_)
        return;

    if (!checked) {
        ++formatGeneration_;
        if (sqlView_->toPlainText() != entry->sql)
            sqlView_->setPlainText(entry->sql);
        return;
    }

    if (entry->sql.isEmpty()) {
        if (formatSqlBtn_) {
            const QSignalBlocker blocker(formatSqlBtn_);
            formatSqlBtn_->setChecked(false);
        }
        return;
    }

    if (formattedEntryId_ == entry->id && !formattedSqlCache_.isEmpty()) {
        if (sqlView_->toPlainText() != formattedSqlCache_)
            sqlView_->setPlainText(formattedSqlCache_);
        return;
    }

    if (sqlView_->isJsonContext()) {
        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(entry->sql.toUtf8(), &parseError);
        if (parseError.error == QJsonParseError::NoError && !doc.isNull()) {
            const QString pretty = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
            formattedEntryId_ = entry->id;
            formattedSqlCache_ = pretty;
            if (sqlView_->toPlainText() != pretty)
                sqlView_->setPlainText(pretty);
            return;
        }
        if (formatSqlBtn_) {
            const QSignalBlocker blocker(formatSqlBtn_);
            formatSqlBtn_->setChecked(false);
        }
        return;
    }

    const qint64 entryId = entry->id;
    const quint64 generation = ++formatGeneration_;
    const QString rawSql = entry->sql;
    const QString settingsPath = QDir(dataDirectory_).filePath(QStringLiteral("settings.json"));
    const auto dialect = sqlView_->highlightDialect();
    const auto extension = sqlView_->sqlExtension();
    const auto versions = sqlView_->serverVersions();
    const QPointer<QueryHistoryPane> guard(this);

    runInPool([guard, entryId, generation, rawSql, settingsPath, dialect, extension, versions] {
        namespace sc = quesail::sql::compiler;
        sc::FormatStyle style;
        if (QFileInfo::exists(settingsPath)) {
            try {
                style = loadApplicationSettings(settingsPath).formatting;
            } catch (...) {
                style = sc::FormatStyle{};
            }
        }
        sc::FormatOptions opts;
        opts.allowIncompleteParentheses = true;
        opts.bestEffortOnSyntaxError = true;
        opts.language.extension = extension;
        opts.language.setServerVersions(versions);
        opts.language.limits.sourceBytes = 1024 * 1024;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        opts.shouldStop = [deadline] {
            return std::chrono::steady_clock::now() > deadline;
        };

        QString formattedOut;
        bool ok = false;
        QString errorText;
        try {
            const auto result = quesail::sql::cst::formatSqlPreferred(
                dialect, rawSql.toUtf8().toStdString(), style, opts);
            if (result.ok()) {
                formattedOut = QString::fromStdString(result.sql);
                ok = true;
            } else if (!result.diagnostics.empty()) {
                errorText = QString::fromStdString(result.diagnostics.front().message).left(512);
            }
        } catch (const std::exception &ex) {
            errorText = QString::fromUtf8(ex.what());
        }

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [guard, entryId, generation, ok, formattedOut, errorText]() {
                    if (!guard || generation != guard->formatGeneration_ ||
                        guard->selectedEntryId_ != entryId || !guard->formatSqlBtn_ ||
                        !guard->formatSqlBtn_->isChecked()) {
                        return;
                    }
                    if (!ok) {
                        const QSignalBlocker blocker(guard->formatSqlBtn_);
                        guard->formatSqlBtn_->setChecked(false);
                        if (guard->diagnosticStatusLabel_ && !errorText.isEmpty()) {
                            const QString msg = quesail::trText(QStringLiteral("格式化失败：%1")).arg(errorText);
                            guard->diagnosticStatusLabel_->setText(
                                guard->diagnosticStatusLabel_->fontMetrics().elidedText(
                                    msg, Qt::ElideRight, guard->diagnosticStatusLabel_->maximumWidth()));
                            guard->diagnosticStatusLabel_->setToolTip(msg);
                        }
                        return;
                    }
                    guard->formattedEntryId_ = entryId;
                    guard->formattedSqlCache_ = formattedOut;
                    if (guard->sqlView_ && guard->sqlView_->toPlainText() != formattedOut)
                        guard->sqlView_->setPlainText(formattedOut);
                },
                Qt::QueuedConnection);
        }
    });
}

void QueryHistoryPane::applyThemeStyles() {
    const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    if (sqlView_)
        sqlView_->refreshTheme();
    if (errorBox_) {
        errorBox_->setStyleSheet(QStringLiteral("QFrame#historyErrorBox { background:%1; border:1px solid %2; "
                                                "border-radius:3px; }")
                                     .arg(pal.badgeProdBg, pal.danger));
    }
    if (errorTitle_) {
        errorTitle_->setStyleSheet(QStringLiteral("QLabel { color:%1; font-weight:600; background:transparent; border:0; }")
                                       .arg(pal.badgeProdFg));
    }
    if (errorView_) {
        errorView_->setStyleSheet(QStringLiteral("QPlainTextEdit { background:transparent; color:%1; border:0; padding:0; }")
                                      .arg(pal.badgeProdFg));
    }
    if (selectedEntry())
        updateInspector();
}

void QueryHistoryPane::clearHistory() {
    const QString profileId = connectionSelect_ ? connectionSelect_->currentData().toString() : QString();
    const QString profileLabel = connectionSelect_ ? connectionSelect_->currentText() : QString();
    const QString prompt = profileId.isEmpty()
                               ? QStringLiteral("确认清空全部本地 SQL 执行历史？此操作不可撤销。")
                               : quesail::trText(QStringLiteral("确认清空连接“%1”的所有 SQL 执行历史？此操作不可撤销。"))
                                     .arg(profileLabel);

    if (quesail::ui::MessageDialog::question(this, QStringLiteral("清空执行历史"), prompt,
                                             QMessageBox::Yes | QMessageBox::No,
                                             QMessageBox::No) != QMessageBox::Yes) {
        return;
    }

    const QString dbPath = dbPath_;
    const QPointer<QueryHistoryPane> guard(this);
    runInPool([guard, dbPath, profileId] {
        QString error;
        try {
            quesail::QueryHistoryStore store(dbPath);
            if (profileId.isEmpty())
                store.clearAll();
            else
                store.clearProfile(profileId);
        } catch (const std::exception &ex) {
            error = QString::fromUtf8(ex.what());
        }
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [guard, error]() {
                    if (!guard)
                        return;
                    if (!error.isEmpty())
                        guard->updateSummaryLabel(error);
                    else
                        guard->scheduleReload();
                },
                Qt::QueuedConnection);
        }
    });
}

void QueryHistoryPane::deleteSelectedEntry() {
    const auto *entry = selectedEntry();
    if (!entry)
        return;
    const qint64 id = entry->id;
    const QString dbPath = dbPath_;
    const QPointer<QueryHistoryPane> guard(this);

    runInPool([guard, dbPath, id] {
        QString error;
        try {
            quesail::QueryHistoryStore store(dbPath);
            store.remove(id);
        } catch (const std::exception &ex) {
            error = QString::fromUtf8(ex.what());
        }
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [guard, error]() {
                    if (!guard)
                        return;
                    if (!error.isEmpty())
                        guard->updateSummaryLabel(error);
                    else
                        guard->scheduleReload();
                },
                Qt::QueuedConnection);
        }
    });
}

void QueryHistoryPane::copySelectedSql() {
    const auto *entry = selectedEntry();
    if (!entry)
        return;
    const QString visible = sqlView_ ? sqlView_->toPlainText() : QString();
    const QString text = visible.isEmpty() ? entry->sql : visible;
    if (text.isEmpty())
        return;
    if (QClipboard *clipboard = QApplication::clipboard())
        clipboard->setText(text);
}

void QueryHistoryPane::openSelectedSql() {
    const auto *entry = selectedEntry();
    if (!entry || entry->sql.isEmpty())
        return;
    emit openSqlRequested(entry->profileId, entry->database, entry->sql);
}

void QueryHistoryPane::insertSelectedSql() {
    const auto *entry = selectedEntry();
    if (!entry || entry->sql.isEmpty())
        return;
    emit insertSqlRequested(entry->sql);
}

void QueryHistoryPane::showTableContextMenu(const QPoint &pos) {
    const QModelIndex idx = tableView_->indexAt(pos);
    if (!idx.isValid())
        return;
    tableView_->selectRow(idx.row());
    const auto *entry = selectedEntry();
    if (!entry)
        return;

    quesail::ui::ContextMenu menu(tableView_);
    auto *openAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::NewQuery,
                                               QStringLiteral("在新建查询中打开"));
    auto *insertAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Paste,
                                                 QStringLiteral("插入到当前编辑器"));
    auto *copyAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Copy,
                                               QStringLiteral("复制到剪贴板"));
    menu.addSeparator();
    auto *deleteAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Remove,
                                                 QStringLiteral("删除记录"));

    openAct->setEnabled(!entry->sql.isEmpty());
    insertAct->setEnabled(!entry->sql.isEmpty());
    copyAct->setEnabled(!entry->sql.isEmpty());

    connect(openAct, &QAction::triggered, this, &QueryHistoryPane::openSelectedSql);
    connect(insertAct, &QAction::triggered, this, &QueryHistoryPane::insertSelectedSql);
    connect(copyAct, &QAction::triggered, this, &QueryHistoryPane::copySelectedSql);
    connect(deleteAct, &QAction::triggered, this, &QueryHistoryPane::deleteSelectedEntry);

    menu.execAt(tableView_->viewport()->mapToGlobal(pos), tableView_);
}

void QueryHistoryPane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange) {
        rebuildConnectionFilter();
        if (tableView_) {
            if (tableView_->horizontalHeader() && tableView_->horizontalHeader()->viewport())
                tableView_->horizontalHeader()->viewport()->update();
            if (tableView_->viewport())
                tableView_->viewport()->update();
        }
        updateInspector();
    }
}
