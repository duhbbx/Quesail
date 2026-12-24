#pragma once
#include "workspace_pane.hpp"
namespace quesail { void attachCqlConsistencyControl(QWidget *, QHBoxLayout *); }
#include "editor_offsets.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "sql_outline.hpp"
#include "result_model.hpp"
#include "quesail/script_document.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sql.hpp"
#include "sql_ast_view.hpp"
#include "estimated_plan_view.hpp"
#include "chart_view_widget.hpp"
#include "cell_inspector_drawer.hpp"
namespace quesail::ui { class EnvWatermarkOverlay; }
#include "quesail/document_commands.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/pii_masking.hpp"
#include "export_paths.hpp"
#include <QCryptographicHash>
#include <QApplication>
#include <QClipboard>
#include <QDynamicPropertyChangeEvent>
#include <QFontDatabase>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QTableView>
#include "result_grid.hpp"
#include <QTabBar>
#include <QTabWidget>
#include <QSplitter>
#include <QShortcut>
#include <QUuid>
#include <algorithm>
#include "query_messages.hpp"
#include "sql_problems_pane.hpp"
enum class QueryContextPart { Connection, Database, Schema };
class EditorSqlTools;
class CachedQueryRowsEditor;
class QueryPane;
namespace quesail { class QueryService; }

class QueryResultPage final : public QWidget {
    Q_OBJECT
public:
    static QToolButton* makeButton(const QString& text, const QString& name, quesail::ui::QuickActionIcon icon) {
        return new quesail::ui::Button(text, name, icon);
    }

    bool isPrimary = false;
    bool isPinned = false;
    bool initialized = false;
    bool wired = false;
    bool queryTab = true;
    bool definitionTab = false;
    bool applyingMask = false;
    quesail::MongoJsonFormat mongoJsonFormat = quesail::MongoJsonFormat::RelaxedIndented;
    std::optional<quesail::QueryResult> pendingResult;
    std::optional<quesail::QueryDataSource> pendingDataSource;
    std::optional<quesail::QueryDataSource> dataSource;
    quesail::QueryResult unmaskedResult;
    QueryMessageSource statementSource; int statementBegin = 0, statementEnd = 0;
    QString statementSql; int statementStartLine = 0; QWidget *sqlOriginBar = nullptr; QWidget *sqlOriginDrawer = nullptr;

    QWidget *header = nullptr;
    QLabel *titleLabel = nullptr;
    QLabel *summaryLabel = nullptr;
    QToolButton *filterBtn = nullptr, *locateSearchBtn = nullptr, *sortBtn = nullptr,
        *columnsBtn = nullptr, *columnJumpBtn = nullptr, *inspectorBtn = nullptr,
        *pinBtn = nullptr, *compareBtn = nullptr, *piiMaskBtn = nullptr, *sourceBtn = nullptr;
    QWidget *mongoViewSwitchBar = nullptr;
    QToolButton *mongoViewTable = nullptr, *mongoViewDocument = nullptr, *mongoViewJson = nullptr;

    QWidget *filterBar = nullptr;
    quesail::ui::Select *filterColumn = nullptr, *filterOp = nullptr;
    quesail::ui::TextInput *filterValue = nullptr;
    QToolButton *filterHistoryBtn = nullptr, *filterApplyBtn = nullptr,
        *filterClearBtn = nullptr, *advancedCriteriaBtn = nullptr;
    quesail::ui::Select *sortColumn = nullptr, *sortDirection = nullptr;

    QWidget *searchBar = nullptr;
    QLineEdit *searchInput = nullptr;
    QToolButton *searchPrevBtn = nullptr, *searchNextBtn = nullptr, *searchCloseBtn = nullptr;
    QLabel *searchCount = nullptr;

    QSplitter *bodySplitter = nullptr;
    quesail::ui::ObjectGrid *grid = nullptr;
    quesail::ui::ObjectGrid *transposedGrid = nullptr;
    ResultModel *model = nullptr;
    QPointer<QAbstractTableModel> transposedModel;
    QWidget *mongoJsonPanel = nullptr;
    QToolButton *mongoJsonCopyAll = nullptr, *mongoJsonFormatBtn = nullptr;
    QLabel *mongoJsonStatus = nullptr;
    QPlainTextEdit *mongoJsonView = nullptr;
    quesail::ui::CellInspectorDrawer *inspectorDrawer = nullptr;

    QWidget *statusStrip = nullptr;
    QLabel *selectionSummary = nullptr;
    QLabel *filteredRows = nullptr;
    QLabel *editStatus = nullptr;
    QString noticeText;

    QWidget *footer = nullptr;
    QWidget *editHost = nullptr;
    CachedQueryRowsEditor *editor = nullptr;
    QAbstractItemDelegate *readDelegate = nullptr;
    quint64 refreshGeneration = 0;
    bool refreshingAfterCommit = false;
    QWidget *paginationBar = nullptr;
    QToolButton *firstPageBtn = nullptr, *prevPageBtn = nullptr, *nextPageBtn = nullptr,
        *lastPageBtn = nullptr, *footerExportBtn = nullptr;
    QLabel *pageProgress = nullptr, *rowCountLabel = nullptr;
    quesail::ui::Select *pageSizeBox = nullptr;
    quesail::Cancellation filterCancellation;

    explicit QueryResultPage(bool primary, bool pinned, bool query, bool definition, QWidget *parent = nullptr)
        : QWidget(parent), isPrimary(primary), isPinned(pinned), queryTab(query), definitionTab(definition) {
        setObjectName(pinned ? QStringLiteral("pinnedResultPage")
                             : primary ? QStringLiteral("primaryResultPage")
                                       : QStringLiteral("secondaryResultPage"));
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);
        if (primary || pinned)
            ensureInitialized();
    }

    void ensureInitialized() {
        if (initialized)
            return;
        initialized = true;
        auto *root = static_cast<QVBoxLayout *>(layout());
        using Icon = quesail::ui::QuickActionIcon;

        header = new QWidget(this);
        header->setObjectName(QStringLiteral("resultHeader"));
        header->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *headerLayout = new QHBoxLayout(header);
        headerLayout->setContentsMargins(10, 4, 10, 4);
        const QString titleKey = isPinned ? QStringLiteral("固定结果")
            : (queryTab ? QStringLiteral("查询结果")
                        : definitionTab ? QStringLiteral("对象定义 / 结构")
                                        : QStringLiteral("数据预览"));
        titleLabel = new QLabel(quesail::trText(titleKey), header);
        titleLabel->setObjectName(QStringLiteral("sectionTitle"));
        headerLayout->addWidget(titleLabel);

        const QString initialSummary = !isPrimary ? QString{}
            : (queryTab ? QStringLiteral("运行 SQL 后查看结果")
                        : definitionTab ? QStringLiteral("等待读取定义")
                                        : QStringLiteral("等待加载数据"));
        summaryLabel = new quesail::ui::SingleLineStatusLabel(initialSummary, header);
        summaryLabel->setObjectName(QStringLiteral("muted"));
        summaryLabel->setTextFormat(Qt::PlainText);
        summaryLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        headerLayout->addWidget(summaryLabel, 1);

        filterBtn = makeButton("筛选", "queryResultFilter", Icon::Filter);
        filterBtn->setToolTip("筛选当前结果的已缓存行");
        locateSearchBtn = makeButton("定位查找", "queryResultLocateSearch", Icon::Search);
        locateSearchBtn->setCheckable(true);
        locateSearchBtn->setToolTip("在当前结果中高亮查找并前后定位，保留上下文行");
        sortBtn = makeButton("排序", "queryResultSort", Icon::Down);
        sortBtn->setToolTip("排序当前结果的已缓存行");
        columnsBtn = makeButton("显示字段", "queryResultColumns", Icon::Columns);
        columnJumpBtn = makeButton("跳转列", "queryResultColumnJump", Icon::Locate);
        headerLayout->addWidget(filterBtn);
        headerLayout->addWidget(locateSearchBtn);
        headerLayout->addWidget(sortBtn);
        headerLayout->addWidget(columnsBtn);
        headerLayout->addWidget(columnJumpBtn);

        if (isPrimary) {
            mongoViewSwitchBar = new QWidget(header);
            mongoViewSwitchBar->setObjectName("mongoViewSwitchBar");
            auto *mongoSwitchLayout = new QHBoxLayout(mongoViewSwitchBar);
            mongoSwitchLayout->setContentsMargins(0, 0, 0, 0);
            mongoSwitchLayout->setSpacing(2);
            mongoViewTable = makeButton("表格视图", "mongoViewTable", Icon::Tables);
            mongoViewDocument = makeButton("文档视图", "mongoViewDocument", Icon::Document);
            mongoViewJson = makeButton("JSON 视图", "mongoViewJson", Icon::Outline);
            for (auto *mv : {mongoViewTable, mongoViewDocument, mongoViewJson}) {
                mv->setCheckable(true);
                mv->setAutoExclusive(true);
                mongoSwitchLayout->addWidget(mv);
            }
            mongoViewTable->setChecked(true);
            mongoViewSwitchBar->hide();
            headerLayout->addWidget(mongoViewSwitchBar);
        }

        inspectorBtn = makeButton("行转列检视", "queryResultInspector", Icon::Transpose);
        inspectorBtn->setCheckable(true);
        inspectorBtn->setToolTip("将整个结果表行和列转置，并同步右侧单元格检视面板");
        headerLayout->addWidget(inspectorBtn);

        pinBtn = makeButton("固定结果", "pinQueryResult", Icon::Save);
        headerLayout->addWidget(pinBtn);
        pinBtn->setVisible(queryTab && !isPinned);
        pinBtn->setToolTip("将当前结果快照固定到独立结果标签页，后续执行不会覆盖");

        compareBtn = makeButton("结果对比", "compareQueryResults", Icon::Compare);
        compareBtn->setVisible(false);
        compareBtn->setToolTip("对比当前查询标签下的任意两个结果集（按主键列或行号高亮新增/移除/修改）");
        headerLayout->addWidget(compareBtn);

        piiMaskBtn = makeButton("脱敏预览", "queryPiiMaskToggle", Icon::Protection);
        piiMaskBtn->setCheckable(true);
        headerLayout->addWidget(piiMaskBtn);
        piiMaskBtn->setVisible(queryTab);
        piiMaskBtn->setToolTip("按脱敏规则遮蔽当前结果中的敏感字段展示");

        sourceBtn = makeButton("编辑源表", "queryEditSourceTable", Icon::EditTable);
        sourceBtn->hide();
        headerLayout->addWidget(sourceBtn);
        root->addWidget(header);

        filterBar = new QWidget(this);
        filterBar->setObjectName("queryResultFilterBar");
        filterBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *filterRow = new QHBoxLayout(filterBar);
        quesail::ui::compactToolbarRow(filterRow, 3, 3);
        filterColumn = new quesail::ui::Select(filterBar);
        filterColumn->setObjectName("queryResultInlineFilterColumn");
        filterColumn->setAccessibleName("筛选字段");
        filterColumn->addItem(quesail::trText(QStringLiteral("筛选字段")), -1);
        filterRow->addWidget(filterColumn);
        filterOp = new quesail::ui::Select(filterBar);
        filterOp->setObjectName("queryResultInlineFilterOp");
        filterOp->setAccessibleName("筛选条件");
        filterOp->setContextMenuPolicy(Qt::CustomContextMenu);
        filterRow->addWidget(filterOp);
        filterValue = new quesail::ui::TextInput(filterBar);
        filterValue->setObjectName("queryResultInlineFilterValue");
        filterValue->setAccessibleName("筛选值");
        filterValue->setPlaceholderText("筛选值");
        filterValue->setClearButtonEnabled(true);
        filterRow->addWidget(filterValue, 1);
        filterHistoryBtn = makeButton("筛选历史", "queryResultFilterHistory", Icon::Events);
        filterHistoryBtn->setToolTip("查看并复用最近筛选条件");
        filterRow->addWidget(filterHistoryBtn);
        sortColumn = new quesail::ui::Select(filterBar);
        sortColumn->setObjectName("queryResultInlineSortColumn");
        sortColumn->setAccessibleName("排序字段");
        sortColumn->addItem(quesail::trText(QStringLiteral("默认顺序")), -1);
        filterRow->addWidget(sortColumn);
        sortDirection = new quesail::ui::Select(filterBar);
        sortDirection->setObjectName("queryResultInlineSortDirection");
        sortDirection->setAccessibleName("排序方向");
        sortDirection->addItems({quesail::trText(QStringLiteral("升序")), quesail::trText(QStringLiteral("降序"))});
        filterRow->addWidget(sortDirection);
        filterApplyBtn = makeButton("应用", "applyQueryResultInlineFilter", Icon::Filter);
        filterApplyBtn->setToolTip("应用筛选与排序到当前结果");
        filterRow->addWidget(filterApplyBtn);
        filterClearBtn = makeButton("清除", "clearQueryResultInlineFilter", Icon::Undo);
        filterClearBtn->setToolTip("清除结果筛选条件");
        filterRow->addWidget(filterClearBtn);
        advancedCriteriaBtn = makeButton("筛选与排序", "queryResultAdvancedCriteria", Icon::Settings);
        advancedCriteriaBtn->setToolTip("设置多条件筛选（AND / OR）、自定义 WHERE 或多列排序");
        filterRow->addWidget(advancedCriteriaBtn);
        filterBar->hide();
        root->addWidget(filterBar);

        searchBar = new QWidget(this);
        searchBar->setObjectName("queryResultSearchBar");
        searchBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *searchRow = new QHBoxLayout(searchBar);
        searchRow->setContentsMargins(10, 3, 10, 3);
        searchRow->setSpacing(6);
        searchInput = new quesail::ui::TextInput(searchBar);
        searchInput->setObjectName("queryResultSearchInput");
        searchInput->setPlaceholderText("在当前结果中高亮查找（保留相邻上下文）");
        searchInput->setClearButtonEnabled(true);
        searchPrevBtn = makeButton("上一个", "queryResultSearchPrev", Icon::Up);
        searchNextBtn = makeButton("下一个", "queryResultSearchNext", Icon::Down);
        searchCount = new QLabel("0 匹配", searchBar);
        searchCount->setObjectName("queryResultSearchCount");
        searchCount->setMinimumWidth(68);
        searchCloseBtn = makeButton("关闭", "queryResultSearchClose", Icon::Close);
        searchRow->addWidget(searchInput, 1);
        searchRow->addWidget(searchPrevBtn);
        searchRow->addWidget(searchNextBtn);
        searchRow->addWidget(searchCount);
        searchRow->addWidget(searchCloseBtn);
        searchBar->hide();
        root->addWidget(searchBar);

        bodySplitter = new QSplitter(Qt::Horizontal, this);
        bodySplitter->setObjectName("resultBodySplitter");
        bodySplitter->setChildrenCollapsible(false);
        bodySplitter->setHandleWidth(1);
        grid = new quesail::ui::ObjectGrid;
        grid->setObjectName(isPinned ? QStringLiteral("pinnedResultTable") : QStringLiteral("resultTable"));
        model = new ResultModel(grid);
        model->setPageSize(definitionTab ? 0 : 100);
        grid->setModel(model);
        bodySplitter->addWidget(grid);

        if (isPrimary) {
            mongoJsonPanel = new QWidget(bodySplitter);
            mongoJsonPanel->setObjectName("mongoJsonPanel");
            auto *mongoPanelLayout = new QVBoxLayout(mongoJsonPanel);
            mongoPanelLayout->setContentsMargins(0, 0, 0, 0);
            mongoPanelLayout->setSpacing(0);
            auto *mongoToolbar = new QWidget(mongoJsonPanel);
            mongoToolbar->setObjectName("mongoJsonToolbar");
            mongoToolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
            auto *mongoToolbarLayout = new QHBoxLayout(mongoToolbar);
            quesail::ui::compactToolbarRow(mongoToolbarLayout, 6, 4);
            mongoJsonStatus = new QLabel(QStringLiteral("当前页暂无文档"), mongoToolbar);
            mongoJsonStatus->setObjectName("mongoJsonStatus");
            mongoToolbarLayout->addWidget(mongoJsonStatus);
            mongoToolbarLayout->addStretch();
            mongoJsonCopyAll = makeButton("复制全部 JSON", "mongoJsonCopyAll", Icon::Copy);
            mongoJsonFormatBtn = makeButton("JSON 格式", "mongoJsonFormatMenu", Icon::Settings);
            mongoJsonFormatBtn->setProperty("toolbarMenu", true);
            mongoJsonFormatBtn->setPopupMode(QToolButton::InstantPopup);
            mongoToolbarLayout->addWidget(mongoJsonFormatBtn);
            mongoToolbarLayout->addWidget(mongoJsonCopyAll);
            mongoPanelLayout->addWidget(mongoToolbar);
            mongoJsonView = new QPlainTextEdit(mongoJsonPanel);
            mongoJsonView->setObjectName("mongoJsonView");
            mongoJsonView->setReadOnly(true);
            mongoJsonView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            mongoJsonView->setLineWrapMode(QPlainTextEdit::NoWrap);
            mongoPanelLayout->addWidget(mongoJsonView, 1);
            mongoJsonPanel->hide();
            bodySplitter->addWidget(mongoJsonPanel);
        }

        bodySplitter->setStretchFactor(0, 1);
        if (isPrimary)
            bodySplitter->setStretchFactor(1, 1);
        root->addWidget(bodySplitter, 1);

        statusStrip = new QWidget(this);
        statusStrip->setObjectName("queryResultStatusStrip");
        statusStrip->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *statusLayout = new QHBoxLayout(statusStrip);
        statusLayout->setContentsMargins(10, 3, 10, 3);
        statusLayout->setSpacing(12);
        selectionSummary = new QLabel(statusStrip);
        selectionSummary->setObjectName("querySelectionSummary");
        selectionSummary->setTextFormat(Qt::PlainText);
        selectionSummary->hide();
        statusLayout->addWidget(selectionSummary);
        filteredRows = new QLabel(statusStrip);
        filteredRows->setObjectName("queryFilteredResultCount");
        filteredRows->setTextFormat(Qt::PlainText);
        filteredRows->hide();
        statusLayout->addWidget(filteredRows);
        editStatus = new QLabel(statusStrip);
        editStatus->setObjectName("queryResultEditStatus");
        editStatus->setTextFormat(Qt::PlainText);
        editStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
        editStatus->setWordWrap(true);
        editStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        editStatus->hide();
        statusLayout->addWidget(editStatus, 1);
        statusStrip->hide();
        root->addWidget(statusStrip);

        footer = new QWidget(this);
        footer->setObjectName("queryResultFooter");
        footer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *footerLayout = new QVBoxLayout(footer);
        footerLayout->setContentsMargins(0, 0, 0, 0);
        footerLayout->setSpacing(0);
        editHost = new QWidget(footer);
        editHost->setObjectName("queryResultEditHost");
        editHost->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *editHostLayout = new QVBoxLayout(editHost);
        editHostLayout->setContentsMargins(0, 0, 0, 0);
        editHostLayout->setSpacing(0);
        editHost->hide();
        footerLayout->addWidget(editHost);

        paginationBar = new QWidget(footer);
        paginationBar->setObjectName("queryResultPaginationBar");
        paginationBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto *nav = new QHBoxLayout(paginationBar);
        quesail::ui::compactToolbarRow(nav, 3, 3, 6);
        firstPageBtn = makeButton("首页", "firstResultPage", Icon::First);
        prevPageBtn = makeButton("上一页", "previousResultPage", Icon::Previous);
        pageProgress = new QLabel(quesail::trText(QStringLiteral("第 %1 / %2 页")).arg(1).arg(1), paginationBar);
        pageProgress->setObjectName("queryResultPageProgress");
        nextPageBtn = makeButton("下一页", "nextResultPage", Icon::Next);
        lastPageBtn = makeButton("末页", "lastResultPage", Icon::Next);
        pageSizeBox = new quesail::ui::Select(paginationBar);
        pageSizeBox->setObjectName("queryResultPageSize");
        for (int size : {100, 250, 500, 1000})
            pageSizeBox->addItem(quesail::trText(QStringLiteral("%1 行 / 页")).arg(size), size);
        pageSizeBox->addItem(quesail::trText(QStringLiteral("全部")), 0);
        if (const int defaultIdx = pageSizeBox->findData(model->pageSize()); defaultIdx >= 0)
            pageSizeBox->setCurrentIndex(defaultIdx);
        rowCountLabel = new QLabel(paginationBar);
        rowCountLabel->setObjectName("queryResultRowCount");
        footerExportBtn = makeButton("导出", "exportResultFooter", Icon::Export);
        nav->addWidget(firstPageBtn);
        nav->addWidget(prevPageBtn);
        nav->addWidget(pageProgress);
        nav->addWidget(nextPageBtn);
        nav->addWidget(lastPageBtn);
        nav->addWidget(pageSizeBox);
        nav->addWidget(rowCountLabel);
        nav->addStretch(1);
        nav->addWidget(footerExportBtn);
        footerLayout->addWidget(paginationBar);
        footer->hide();
        root->addWidget(footer);
        header->show();
        bodySplitter->show();
        grid->show();
    }
};

class QueryPane : public WorkspacePane {
    Q_OBJECT
    friend class WorkbenchRegressionTest;
    static QToolButton* button(const QString& text, const QString& name) {
        return new quesail::ui::Button(text, name);
    }
    static QToolButton* button(const QString& text, const QString& name, quesail::ui::QuickActionIcon icon) {
        return new quesail::ui::Button(text, name, icon);
    }
    void connectControls();
    void requestConversion();
    void requestOptimization();
    void requestDatabaseChange();
    void requestSchemaChange();
    void toggleAutoCommit(bool enabled);
    void showReturnedDefinition(const quesail::QueryOutcome &);
    void updateResultTabBar();
    void relayoutResultTabBar();
    quesail::DatabaseKind statementDriver_ = quesail::DatabaseKind::Unknown;
    quesail::sql::Dialect statementDialect_ = quesail::sql::Dialect::SQLite;
    QWidget *generatedSqlPage_;
    quesail::QueryOutcome analysisOutcome_;
    bool analysisPending_ = false, astPending_ = false, generatedPending_ = false, chartPending_ = false;
    quesail::DatabaseKind analysisDriver_ = quesail::DatabaseKind::Unknown;
    QueryResultPage *primaryPage_ = nullptr;
    QVector<quesail::StatementExecutionProgress> executedStatements_;
    QVector<QWidget *> pinnedResultTabs_;
    QToolButton *formatDdlButton_ = nullptr;
    QString rawDefinitionDdl_;
    bool togglingDefinitionDdl_ = false;
    quesail::QueryResult rawMongoResult_;
    QString lastQueryError_;
    void updateMongoViewControls();
    void applyMongoViewMode(const QString &mode);
    void refreshMongoJsonView();
    void rebuildSearchCommandMenu();
    void insertSearchCommandTemplate(const QJsonObject &command);
    void updateResultTabVisibility();
    QMenu *searchCommandMenu_ = nullptr;
    QLabel *envBadge_ = nullptr;
    quesail::ui::EnvWatermarkOverlay *watermarkOverlay_ = nullptr;
    quesail::PiiMaskingConfig piiMaskConfig_ = quesail::defaultPiiMaskingConfig();
    bool piiMaskedByDefault_ = false;
    bool minimalQuoting_ = false;
    bool showColumnComments_ = true;
    bool typeColorCoding_ = false;
    bool freezeTransposedFieldColumns_ = true;
    int maxGridColumnWidth_ = 360;
    QString customPrimaryResultTitle_;
    void wireResultPage(QueryResultPage *);
    void syncTransposedGrid(QueryResultPage *);
    void retranslatePageControls(QueryResultPage *);
    QVector<QueryResultPage *> resultPages() const;
    QueryResultPage *pageForGrid(const QTableView *) const;
    QueryResultPage *activeResultPage() const;
    void hookGridSelection(QTableView *);
    void pinCurrentResult();
    void pinPageResult(QueryResultPage *);
    void comparePageResults(QueryResultPage *preferredLeft = nullptr);
    int comparableResultCount() const;
    void renameResultTab(int index); void locateResultTabStatement(int index); void bindResultStatementSource(QueryResultPage *, const quesail::QueryOutcome &, const quesail::QueryResult &, int, bool, const QueryMessageSource &);
    void ensureResultSqlOriginBar(QueryResultPage *); void updateResultSqlOriginBar(QueryResultPage *); void updateResultTabToolTip(QueryResultPage *); bool locateResultStatementInEditor(QueryResultPage *, bool unmaximizeIfNeeded);
    void updateSelectionInspector(QTableView *);
    void updateEnvironmentBadge(quesail::ConnectionEnvironment);
    void replacePageResultModel(QueryResultPage *, QAbstractItemModel *);
    QString recordResultProfile_;
    void updateResultSearchHighlight(QueryResultPage *page = nullptr);
    void stepResultSearchMatch(int delta, QueryResultPage *page = nullptr);
    void updateResultColumnActions();
    void updatePageColumnActions(QueryResultPage *);
    void syncResultFilterBar(QueryResultPage *page = nullptr);
    void rebuildResultFilterOperatorItems(QueryResultPage *page = nullptr);
    ResultModel* editableSourceModel(QTableView* grid) const;
    void applyInlineResultFilter(QueryResultPage *page = nullptr);
    void applyInlineResultSort(QueryResultPage *page = nullptr);
    void clearInlineResultFilter(QueryResultPage *page = nullptr);
    void applyResultQuickFilter(QTableView* grid, std::optional<ResultModel::Filter> filter);
    void linkResultColumnToFilterBar(QTableView* grid, int column, const QVariant& initialValue = {});
    QString resultFilterHistoryKey(const QTableView* grid) const;
    void prepareResultGrid(QueryResultPage *);
    void updateResultFooter(QueryResultPage *page = nullptr);
    void updateResultStatusStripVisibility(QueryResultPage *page = nullptr);
    void navigateResultPage(QueryResultPage *page, int targetPage);
    void changeResultPageSize(QueryResultPage *page, int newSize);
    void triggerActiveResultExport();
    void triggerPageExport(QueryResultPage *);
    void closeCleanResultEditor(QueryResultPage *page);
    bool pageHasResultEdits(const QueryResultPage *page) const;
    bool pageCommittingResultEdits(const QueryResultPage *page) const;
    void invalidatePageResultEditing(QueryResultPage *page, const QString &notice = {});
    void invalidateSiblingEditorsForTable(QueryResultPage *committedPage, const quesail::QueryDataSource &source);
    void editResultFilter(QTableView&);
    void showResultSortMenu(QTableView&, int column, const QPoint& screenPosition);
    void materializeResultPage();
    void renderGeneratedSql();
    void resetResultDetails();
    void showResults(const quesail::QueryOutcome &, const QueryMessageSource &source = {});
    bool previewing_ = false, savingScript_ = false;
    bool transactionsSupported_ = true;
    bool resumeAutoCommit_ = false;
    void updateCommitMode(quesail::TransactionState, bool sqlTransaction);
    const EditorSqlTools *sqlTools_ = nullptr;
    QLabel *scriptPolicy_;
    SqlEditorArea *editorArea_;
    bool loadingScript_ = false;
    bool restoringScript_ = false;
    QString pendingReadPath_;
    QString draftId_;
    int draftRevision_ = -1;
    bool restoreModified_ = false;
    void startReadingScript();
    void finishScriptLoad();
    void updateScriptPolicy(const QString &progress = {});
    void updateSqlActions();
    Activity activity_{false, false};
    bool safetyReviewPending_ = false;
public:
    QTableView *activeResultGrid() const;
    ResultModel *activeResultSourceModel() const;
    int resultTabIndex(const QWidget *widget) const;
    QWidget *primaryResultPage() const { return primaryPage_; }
    bool hasActiveResultEdits() const;
    const quesail::QueryResult& primaryCachedResult() const { return model->result(); }
    struct AiEvidence {
        QString profile, database, schema, error;
        int revision = -1;
        bool hasRows = false;
        QString failedSql;
    };
    const AiEvidence &aiEvidence() const { return aiEvidence_; }
    bool hasCurrentAiError() const;
    void invalidateResultEditing();
    void editResultRows(quesail::QueryService&, const quesail::ConnectionProfile&,
                        const quesail::EditableQuerySnapshot&,
                        std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
                        bool focusGrid = true,
                        QWidget *targetPage = nullptr);
    void closeCleanResultEditor();
    bool editingResultRows() const;
    bool hasResultEdits() const;
    bool committingResultEdits() const;
    void finishResultCellEditing();
    quint64 resultPageGeneration(const QWidget *targetPage) const;
    void finishResultPageRefresh(QWidget *targetPage,
                                 std::optional<quesail::QueryResult> refreshedResult,
                                 std::optional<quesail::QueryDataSource> refreshedSource,
                                 const quesail::DataCommitResult &commitResult,
                                 const QString &error = {});
    quesail::ScriptDocument script;
    bool dirty() const;
    bool defaultQueryRunCurrent_ = false;
    bool savingScript() const { return savingScript_; }
    bool hasQueryPreview() const { return previewing_; }
    void compareResults();
    void showQueryPreview(const quesail::QueryResult &);
    void discardCachedResults();
    void setPiiMaskingConfig(const quesail::PiiMaskingConfig &config, bool enabledByDefault);
    void setPiiMaskingConfig(const quesail::PiiMaskingConfig &config);
    void setMinimalIdentifierQuoting(bool minimal);
    void setShowColumnComments(bool show);
    void setTypeColorCodingEnabled(bool enabled);
    bool typeColorCodingEnabled() const { return typeColorCoding_; }
    void setFreezeTransposedFieldColumns(bool freeze);
    bool freezeTransposedFieldColumns() const { return freezeTransposedFieldColumns_; }
    void setMaxGridColumnWidth(int px);
    int maxGridColumnWidth() const { return maxGridColumnWidth_; }
    void setDefaultQueryRunCurrent(bool enabled) { defaultQueryRunCurrent_ = enabled; }
    bool defaultQueryRunCurrent() const { return defaultQueryRunCurrent_; }
    const std::optional<quesail::QueryDataSource> &dataSource() const { return primaryPage_->dataSource; }
    qint64 cachedResultBytes() const;
    void restoreOutlineState(const QJsonObject &state) { editorArea_->setOutlineOpen(state["outlineOpen"].toBool()); }
    bool saveSqlFile(bool saveAs=false);
    quesail::ui::ExportContext scriptExportContext() const;
    quesail::ui::ExportContext selectedExportContext, resultExportContext;
    quesail::DatabaseKind resultExportDriver = quesail::DatabaseKind::SQLite;
    void setScriptDocument(const quesail::ScriptDocument&);
    void openScriptFile(const QString &path);
    void restoreLargeScript(const QJsonObject &state, const QString &draftPath);
    bool scriptReady() const { return !loadingScript_ && !restoringScript_; }
    bool allowSqlAction();
    bool externalScriptState() const;
    bool needsExternalDraft() const;
    QString reusableDraft() const;
    void restoreScriptState(const QJsonObject&);
    void setContextEditable(bool database, bool schema);
    void setConnectionCapabilities(quesail::DatabaseKind driver, bool transactionsSupported);
    void updateEditorContext(const quesail::ConnectionProfile &);
    bool canRun(bool exclusiveOperation) const;
    void setSafetyReviewPending(bool);
    void updateWorkspaceActivity(Activity activity) override;
    QString statementAtCursor(int *documentStart = nullptr, QString *hint = nullptr) const;
    void explainCurrent();
    static QString resultSummary(const quesail::QueryResult &);
    bool hasActiveTransaction() const;
    bool requestedAutoCommit() const { return resumeAutoCommit_ || autoCommit->isChecked(); } bool continueOnErrorEnabled() const; void setContinueOnError(bool enabled);
    void resetSession();
    void startExecution(bool analyzeOnly, quesail::TransactionAction);
    void onStatementProgress(const quesail::StatementExecutionProgress &progress);
    const QVector<quesail::StatementExecutionProgress> &executedStatements() const { return executedStatements_; }
    void setSqlTools(const EditorSqlTools &tools) { sqlTools_ = &tools; }
    void openSqlTool(EditorSqlTool) override;
    void applyOutcome(const quesail::QueryOutcome &, const QString &summaryText,
                      const quesail::ConnectionProfile *profile, const QueryMessageSource& = {});
    SqlEditor* editor;
    ResultModel* model;
    quesail::ui::ObjectGrid* table;
    QueryMessages* messages;
    SqlProblemsPane* problemsPane = nullptr;
    QPlainTextEdit* analysis;
    SqlReadOnlyView* generatedSql;
    SqlAstView* astView;
    EstimatedPlanView* planView;
    ChartViewWidget* chartView = nullptr;
    QToolButton* parseAst;
    bool sessionContextChanged=false;
    QLabel* summary;
    QTabWidget* resultTabs;
    QString sessionId=QUuid::createUuid().toString(QUuid::Id128),sessionDatabase;
    QString schema;
    quesail::TransactionState transactionState=quesail::TransactionState::Idle;
    bool executing=false,editorFocus=false,changingContext=false,resultPanelMaximized=false;
    QSplitter* resultSplitter; QList<int> savedResultSplitterSizes_;
    QWidget* resultArea;
    QToolButton *focusEditor, *resultsBelow, *resultsBeside, *maximizeResultPanel_ = nullptr, *hideResultPanel_ = nullptr;
    QWidget *transactionTools_ = nullptr; quesail::ui::OverflowStrip *viewToolbar_ = nullptr; QTimer *execDimTimer_ = nullptr; bool execDimmed_ = false;
    QToolButton *outlineToggle_ = nullptr;
    QLabel *checkStatus_ = nullptr;
    QCheckBox *autoCommit, *continueOnError;
    QToolButton *beginTransaction,*commitTransaction,*rollbackTransaction,*runStatement;
    QLabel* transactionStatus;
    QComboBox *connection,*limit;
    quesail::ui::ContextSelect *databaseContext,*schemaContext;
    QLabel *redisSessionDatabase;
    QToolButton *run,*stop,*format,*searchCommands_,*searchWorkbench_,*mongoWorkbench_,*mqWorkbench_,*graphWorkbench_,*olapTsWorkbench_,*exportButton,*explain,*conversion,*optimize;
    void updateMongoWorkbenchAction(quesail::DatabaseKind driver) {
        updateWorkbenchActions(driver);
    }
    void updateWorkbenchActions(quesail::DatabaseKind driver) {
        const bool isQuery = kind == quesail::WorkspaceTabKind::Query;
        auto syncBtn = [&](QToolButton *btn, bool visible) {
            if (!btn)
                return;
            if (viewToolbar_) viewToolbar_->setButtonExcluded(btn, !visible);
            else { btn->setProperty("overflowExcluded", !visible); btn->setVisible(visible); }
            btn->setEnabled(visible && !profileId.isEmpty());
        };
        syncBtn(mongoWorkbench_, isQuery && quesail::isMongoFamily(driver));
        syncBtn(mqWorkbench_, isQuery && quesail::supportsMqWorkbench(driver));
        syncBtn(graphWorkbench_, isQuery && quesail::supportsGraphWorkbench(driver));
        syncBtn(olapTsWorkbench_, isQuery && quesail::supportsOlapTsWorkbench(driver));
    }
    explicit QueryPane(const QVector<quesail::ConnectionProfile>& profiles,quesail::WorkspaceTabKind tabKind,QWidget* parent = nullptr) : WorkspacePane(parent) {
        kind=tabKind;setObjectName("queryPane");
        const bool query = kind == quesail::WorkspaceTabKind::Query;
        const bool definition = kind == quesail::WorkspaceTabKind::Definition;
        auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(0);
        // “打开 SQL”“保存 SQL”“格式化 SQL”所在的命令栏。
        // OverflowStrip 使用 compactToolbarRow 排布按钮，内边距和背景在 components.hpp 的 applyTheme 中设置。
        auto* viewToolbar=new quesail::ui::OverflowStrip;viewToolbar_=viewToolbar;viewToolbar->setObjectName("queryViewToolbar");viewToolbar->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);auto* views=viewToolbar->row();
        auto* openScript=button("打开 SQL","openSqlFile", quesail::ui::QuickActionIcon::Open);auto* saveScript=button("保存 SQL","saveSqlFile", quesail::ui::QuickActionIcon::Save);auto* saveToLibrary=button("保存到查询库","saveSqlToLibrary", quesail::ui::QuickActionIcon::Folder);views->addWidget(openScript);views->addWidget(saveScript);views->addWidget(saveToLibrary);connect(openScript,&QToolButton::clicked,this,&QueryPane::openSqlRequested);connect(saveScript,&QToolButton::clicked,this,[this]{saveSqlFile();});connect(saveToLibrary,&QToolButton::clicked,this,&QueryPane::saveInLibraryRequested);
        format=button("格式化 SQL","formatQuery", quesail::ui::QuickActionIcon::Format);views->addWidget(format);searchCommands_=button("命令模板","searchQuickCommands", quesail::ui::QuickActionIcon::Query);searchCommandMenu_=quesail::ui::attachToolbarMenu(searchCommands_);searchCommands_->setProperty("overflowExcluded", true);searchCommands_->hide();views->addWidget(searchCommands_);searchWorkbench_=button("搜索工作台","openSearchWorkbench", quesail::ui::QuickActionIcon::Bi);searchWorkbench_->setProperty("overflowExcluded", true);searchWorkbench_->hide();connect(searchWorkbench_,&QToolButton::clicked,this,[this]{ emit searchWorkbenchRequested(profileId); });views->addWidget(searchWorkbench_);mongoWorkbench_=button("MongoDB 工作台","openMongoWorkbench", quesail::ui::QuickActionIcon::Bi);mongoWorkbench_->setProperty("overflowExcluded", true);mongoWorkbench_->hide();connect(mongoWorkbench_,&QToolButton::clicked,this,[this]{ emit mongoWorkbenchRequested(profileId, database); });views->addWidget(mongoWorkbench_);mqWorkbench_=button("消息队列工作台","openMqWorkbench", quesail::ui::QuickActionIcon::Message);mqWorkbench_->setProperty("overflowExcluded", true);mqWorkbench_->hide();connect(mqWorkbench_,&QToolButton::clicked,this,[this]{ emit mqWorkbenchRequested(profileId); });views->addWidget(mqWorkbench_);graphWorkbench_=button("图谱工作台","openGraphWorkbench", quesail::ui::QuickActionIcon::Network);graphWorkbench_->setProperty("overflowExcluded", true);graphWorkbench_->hide();connect(graphWorkbench_,&QToolButton::clicked,this,[this]{ emit graphWorkbenchRequested(profileId, database); });views->addWidget(graphWorkbench_);olapTsWorkbench_=button("OLAP/时序工作台","openOlapTsWorkbench", quesail::ui::QuickActionIcon::Bi);olapTsWorkbench_->setProperty("overflowExcluded", true);olapTsWorkbench_->hide();connect(olapTsWorkbench_,&QToolButton::clicked,this,[this]{ emit olapTsWorkbenchRequested(profileId, database); });views->addWidget(olapTsWorkbench_);conversion=button("转换 SQL","convertQuery", quesail::ui::QuickActionIcon::Compare);views->addWidget(conversion);optimize=button("本地优化","optimizeQuery", quesail::ui::QuickActionIcon::Settings);views->addWidget(optimize);connect(optimize,&QToolButton::clicked,this,[this]{ requestOptimization(); });connect(conversion,&QToolButton::clicked,this,[this]{ requestConversion(); });parseAst=button("解析 AST","parseAst", quesail::ui::QuickActionIcon::Outline);parseAst->setToolTip("仅本地解析选中或全部 SQL，不连接数据库、不执行语句。");views->addWidget(parseAst);connect(parseAst,&QToolButton::clicked,this,&QueryPane::analyzeRequested);auto* findSql=button("查找","findSql", quesail::ui::QuickActionIcon::Search);views->addWidget(findSql);connect(findSql,&QToolButton::clicked,this,[this]{editor->showFind();});
        auto *outlineToggle = button("结构导航", "toggleSqlOutline", quesail::ui::QuickActionIcon::Outline);
        outlineToggle_ = outlineToggle;
        views->addWidget(outlineToggle);
        explain=button("解释","explainQuery", quesail::ui::QuickActionIcon::Bi);
        explain->setToolTip("连接当前数据库并发送 EXPLAIN / SHOWPLAN，读取服务端估计计划，不执行原语句。使用独立会话，无法查看本页的临时表或未提交结构。");
        views->addWidget(explain);
        views->addStretch();
        using Icon = quesail::ui::QuickActionIcon;
        resultsBelow = button("结果在下方", "resultsBelow", Icon::LayoutBelow);
        resultsBeside = button("结果在右侧", "resultsBeside", Icon::LayoutBeside);
        focusEditor = button("专注编辑", "focusQueryEditor", Icon::Focus);
        for (auto* control : {resultsBelow, resultsBeside, focusEditor}) {
            control->setCheckable(true); control->setToolButtonStyle(Qt::ToolButtonIconOnly); control->setProperty("iconOnly", true);
            control->setToolTip(control->text()); control->setAccessibleName(control->text()); views->addWidget(control);
        }
        resultsBelow->setChecked(true);
        layout->addWidget(viewToolbar);
        viewToolbar->setVisible(kind == quesail::WorkspaceTabKind::Query);
        connect(resultsBelow, &QToolButton::clicked, this, [this] { setResultsLayout(false); });
        connect(resultsBeside, &QToolButton::clicked, this, [this] { setResultsLayout(true); });
        connect(focusEditor, &QToolButton::clicked, this, &QueryPane::setEditorFocus);
        auto* toolbar=new QWidget;toolbar->setObjectName("queryToolbar");toolbar->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);auto* tools=new QHBoxLayout(toolbar);quesail::ui::compactToolbarRow(tools,3,3);
        auto* connectionPicker = new quesail::ui::ContextSelect;
        connectionPicker->setProperty("connectionPicker", true);
        connectionPicker->setSearchPlaceholder("搜索连接…");
        connection = connectionPicker;
        connection->setObjectName("activeConnection");
        connection->setAccessibleName("连接");
        connection->setMinimumWidth(180);
        connection->setMaximumWidth(330);
        for (const auto &profile : profiles)
            if (!quesail::isNonDatabaseConnection(profile.driver))
                connection->addItem(quesail::ui::connectionListIcon(profile.driver), profile.name, profile.id);
        tools->addWidget(connection);
        envBadge_ = quesail::ui::makeBadgeLabel(QString(), QStringLiteral("default"));
        envBadge_->setObjectName("queryEnvironmentBadge");
        envBadge_->hide();
        tools->addWidget(envBadge_);
        databaseContext=new quesail::ui::ContextSelect;databaseContext->setObjectName("queryDatabase");databaseContext->setSearchPlaceholder("搜索数据库…");databaseContext->setNamesCopyable(true);databaseContext->setAccessibleName("数据库");databaseContext->setEditable(true);databaseContext->setMinimumWidth(130);databaseContext->setMaximumWidth(300);tools->addWidget(databaseContext);
        schemaContext=new quesail::ui::ContextSelect;schemaContext->setObjectName("querySchema");schemaContext->setSearchPlaceholder("搜索 Schema…");schemaContext->setNamesCopyable(true);schemaContext->setAccessibleName("Schema");schemaContext->setEditable(true);schemaContext->setMinimumWidth(120);schemaContext->setMaximumWidth(260);tools->addWidget(schemaContext);
        redisSessionDatabase = new QLabel;
        redisSessionDatabase->setObjectName("redisSessionDatabase");
        redisSessionDatabase->setToolTip("当前标签的 Redis 会话库。键浏览器和其他标签各自使用自己的数据库。");
        redisSessionDatabase->hide();
        tools->addWidget(redisSessionDatabase);
        run=button(kind==quesail::WorkspaceTabKind::Preview?"刷新数据":kind==quesail::WorkspaceTabKind::Definition?"读取定义":"运行","runQuery");
        const auto runIcon = kind == quesail::WorkspaceTabKind::Preview ? Icon::Refresh
            : kind == quesail::WorkspaceTabKind::Definition ? Icon::Document : Icon::Run;
        quesail::ui::setButtonIcon(run, runIcon, Qt::white);tools->addWidget(run);
        runStatement=button("运行当前语句","runStatement", quesail::ui::QuickActionIcon::Run);tools->addWidget(runStatement);runStatement->setVisible(kind==quesail::WorkspaceTabKind::Query);
        stop=button("停止","stopQuery", quesail::ui::QuickActionIcon::Stop);stop->setEnabled(false);tools->addWidget(stop);
        tools->addStretch();
        auto* cap=new QLabel("缓存上限");cap->setObjectName("muted");tools->addWidget(cap);
        // 缓存上限标签和下拉框之间的额外间隙。
        tools->addSpacing(query ? 3 : 0);
        limit=new quesail::ui::Select;limit->setObjectName("rowLimit");for(int n:{1000,5000,10000})limit->addItem(QString::number(n)+quesail::trText(QStringLiteral(" 行")),n);tools->addWidget(limit);
        cap->setVisible(query);
        limit->setVisible(query);
        formatDdlButton_ = button("格式化 DDL", "formatDefinitionDdl", Icon::Format);
        formatDdlButton_->setCheckable(true);
        tools->addWidget(formatDdlButton_);
        formatDdlButton_->setVisible(definition);
        quesail::attachCqlConsistencyControl(toolbar, tools);
        exportButton=button("导出","exportCsv", quesail::ui::QuickActionIcon::Export); if(!query) tools->addWidget(exportButton); else { exportButton->setParent(toolbar); exportButton->hide(); } layout->addWidget(toolbar);
        auto* transactionTools=new QWidget;transactionTools_=transactionTools;transactionTools->setObjectName("queryTransactionToolbar");transactionTools->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);auto* transactionLayout=new QHBoxLayout(transactionTools);quesail::ui::compactToolbarRow(transactionLayout,3,4);autoCommit=new quesail::ui::CheckBox("自动提交");autoCommit->setObjectName("queryAutoCommit");autoCommit->setChecked(true);transactionLayout->addWidget(autoCommit);transactionLayout->addSpacing(3);beginTransaction=button("开始事务","beginTransaction", quesail::ui::QuickActionIcon::Events);commitTransaction=button("提交","commitTransaction",Icon::Check);rollbackTransaction=button("回滚","rollbackTransaction", quesail::ui::QuickActionIcon::Undo);transactionLayout->addWidget(beginTransaction);transactionLayout->addWidget(commitTransaction);transactionLayout->addWidget(rollbackTransaction);transactionLayout->addSpacing(8);continueOnError=new quesail::ui::CheckBox("出错继续");continueOnError->setObjectName("queryContinueOnError");continueOnError->setToolTip("执行多条 SQL 时，某条语句出错后继续执行后续语句（默认出错停止）");transactionLayout->addWidget(continueOnError);transactionStatus=new QLabel("无活动事务");transactionStatus->setObjectName("queryTransactionStatus");transactionLayout->addStretch();transactionLayout->addWidget(transactionStatus);layout->addWidget(transactionTools);transactionTools->setVisible(kind==quesail::WorkspaceTabKind::Query);
        scriptPolicy_ = new QLabel;
        scriptPolicy_->setObjectName("sqlScriptPolicy");
        scriptPolicy_->setTextFormat(Qt::PlainText);
        scriptPolicy_->setWordWrap(true);
        scriptPolicy_->setContentsMargins(10, 5, 10, 5);
        scriptPolicy_->setStyleSheet("QLabel#sqlScriptPolicy { background: palette(alternate-base); color: palette(text); }");
        scriptPolicy_->hide();
        layout->addWidget(scriptPolicy_);
        auto* split = new QSplitter(Qt::Vertical);resultSplitter=split;split->setObjectName("queryResultSplitter");split->setChildrenCollapsible(true);split->setHandleWidth(1);
        editor = new SqlEditor; editor->setSqlToolsEnabled(kind==quesail::WorkspaceTabKind::Query,kind==quesail::WorkspaceTabKind::Query); editor->setMinimumHeight(0); editorArea_ = new SqlEditorArea(editor, outlineToggle, false); editorArea_->setMinimumHeight(0); editorArea_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored); split->addWidget(editorArea_);connect(editor,&QPlainTextEdit::textChanged,this,[this]{if(scriptReady())emit documentChanged();});connect(editor,&QPlainTextEdit::modificationChanged,this,[this]{if(scriptReady())emit documentChanged();});
        auto* checkStatus=new QLabel(quesail::trText(QStringLiteral("等待检查…")));checkStatus_=checkStatus;checkStatus->setObjectName("sqlCheckStatus");
        checkStatus->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        checkStatus->setMinimumWidth(0);
        checkStatus->setMaximumWidth(460);views->insertWidget(views->indexOf(parseAst),checkStatus);
        bindLiveSqlDiagnosticStatus(editor, checkStatus, true);
        viewToolbar->complete({openScript,saveScript,saveToLibrary,format,searchCommands_,searchWorkbench_,mongoWorkbench_,mqWorkbench_,graphWorkbench_,olapTsWorkbench_,conversion,optimize,parseAst,findSql,outlineToggle,explain,resultsBelow,resultsBeside,focusEditor},checkStatus);
        editorArea_->setVisible(kind==quesail::WorkspaceTabKind::Query);editor->setReadOnly(kind!=quesail::WorkspaceTabKind::Query);
        auto* results = new QWidget;resultArea=results;results->setObjectName("queryResultArea");auto* resultLayout = new QVBoxLayout(results); resultLayout->setContentsMargins(0, 0, 0, 0); resultLayout->setSpacing(0);
        resultTabs = new QTabWidget; resultTabs->setObjectName("resultTabs"); resultTabs->setMinimumHeight(0); resultTabs->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        if (auto* bar = resultTabs->tabBar()) {
            bar->setExpanding(false);
            bar->setUsesScrollButtons(true);
        }
        primaryPage_ = new QueryResultPage(true, false, query, definition, resultTabs);
        table = primaryPage_->grid;
        model = primaryPage_->model;
        summary = primaryPage_->summaryLabel;
        messages = new QueryMessages(*editor);
        messages->statusChanged = [this](const QString& status) { emit statusRequested(status); };
        analysis=new QPlainTextEdit;analysis->setObjectName("queryAnalysis");analysis->setReadOnly(true);analysis->setMaximumBlockCount(400);analysis->setPlaceholderText("运行 SQL 后查看本地方言解析结果。");
        resultTabs->addTab(primaryPage_, quesail::ui::quickActionIcon(Icon::Tables, false), quesail::trText(QStringLiteral("数据")));
        resultTabs->addTab(messages, quesail::ui::quickActionIcon(Icon::Message, false), quesail::trText(QStringLiteral("消息")));
        problemsPane = new SqlProblemsPane(resultTabs);
        resultTabs->addTab(problemsPane, quesail::ui::quickActionIcon(Icon::Info, false), quesail::trText(QStringLiteral("问题")));
        resultTabs->addTab(analysis, quesail::ui::quickActionIcon(Icon::Search, false), quesail::trText(QStringLiteral("SQL 分析")));
        astView=new SqlAstView;resultTabs->addTab(astView, quesail::ui::quickActionIcon(Icon::Outline, false), quesail::trText(QStringLiteral("语法树")));
        generatedSql=new SqlReadOnlyView;generatedSql->setObjectName("generatedSql");generatedSql->setReadOnly(true);generatedSql->setPlaceholderText("解析 AST 或运行后，查看从统一 IR 生成的同方言规范 SQL。此处不会执行 SQL。");
        generatedSqlPage_=generatedSql->withActions();resultTabs->addTab(generatedSqlPage_, quesail::ui::quickActionIcon(Icon::Document, false), quesail::trText(QStringLiteral("规范 SQL")));
        planView=new EstimatedPlanView;resultTabs->addTab(planView, quesail::ui::quickActionIcon(Icon::Model, false), quesail::trText(QStringLiteral("执行计划视图")));
        chartView=new ChartViewWidget;resultTabs->addTab(chartView, quesail::ui::quickActionIcon(Icon::Bi, false), quesail::trText(QStringLiteral("图表")));
        resultTabs->setTabVisible(resultTabs->indexOf(chartView), false);
        astView->sourceActivated=[this](int begin,int end,const QByteArray& hash){
            if (editor->largeDocument() || !scriptReady()) return;
            if (resultPanelMaximized) setResultPanelMaximized(false);
            const auto bytes=editor->toPlainText().toUtf8();if(hash!=QCryptographicHash::hash(bytes,QCryptographicHash::Sha256) || begin<0 || end<begin || end>bytes.size()) {astView->setToolTip("编辑器内容已变化，或本次只解析了选区；请重新解析全部 SQL 后定位。");return;}
            const auto start = quesail::ui::editorLength({bytes.constData(), std::size_t(begin)});
            const auto finish = start + quesail::ui::editorLength({bytes.constData() + begin, std::size_t(end - begin)});
            editor->centerRangeInViewport(start, finish, false);
        };
        if (!query) {
            resultTabs->setTabText(resultTabs->indexOf(primaryPage_), quesail::trText(definition ? QStringLiteral("结构") : QStringLiteral("数据")));
            for (auto* page : {static_cast<QWidget*>(messages), static_cast<QWidget*>(problemsPane), static_cast<QWidget*>(analysis),
                               static_cast<QWidget*>(astView), generatedSqlPage_, static_cast<QWidget*>(planView),
                               static_cast<QWidget*>(chartView)})
                resultTabs->setTabVisible(resultTabs->indexOf(page), false);
            updateResultTabBar();
        }
        resultLayout->addWidget(resultTabs, 1);

        results->setMinimumHeight(0); results->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored); split->addWidget(results); split->setSizes({360, 350}); layout->addWidget(split,1);
        connectControls();
        {
            QHash<QString, quesail::DatabaseKind> driverById;
            for (const auto &p : profiles)
                driverById.insert(p.id, p.driver);
            connect(connection, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                    [this, driverById](int) {
                        const QString selectedId = connection->currentData().toString();
                        const auto drv = driverById.value(selectedId, quesail::DatabaseKind::Unknown);
                        updateWorkbenchActions(drv);
                    });
            class DialectPropertyWatcher final : public QObject {
                QueryPane *pane_;
            public:
                DialectPropertyWatcher(QueryPane *pane, QObject *parent) : QObject(parent), pane_(pane) {}
                bool eventFilter(QObject *watched, QEvent *event) override {
                    if (event->type() == QEvent::DynamicPropertyChange) {
                        auto *propEv = static_cast<QDynamicPropertyChangeEvent *>(event);
                        if (propEv->propertyName() == QByteArrayLiteral("quesailDialect")) {
                            const auto drv = static_cast<quesail::DatabaseKind>(watched->property("quesailDialect").toInt());
                            pane_->updateWorkbenchActions(drv);
                        }
                    }
                    return false;
                }
            };
            if (table)
                table->installEventFilter(new DialectPropertyWatcher(this, table));
        }
    }
    void updateTransaction(bool busy){
        const bool supported = transactionsSupported_;
        const bool active=transactionState==quesail::TransactionState::Active || transactionState==quesail::TransactionState::Failed;autoCommit->setEnabled(!busy && supported);beginTransaction->setEnabled(!busy && supported && !active);commitTransaction->setEnabled(!busy && supported && transactionState==quesail::TransactionState::Active);rollbackTransaction->setEnabled(!busy && supported && active);continueOnError->setEnabled(!busy);
        const QString statusText = !supported?(quesail::isRedisFamily(statementDriver_)?quesail::databaseKindName(statementDriver_)+quesail::trText(QStringLiteral(" 命令会话")):quesail::trText(QStringLiteral("HTTP 独立会话"))):transactionState==quesail::TransactionState::Failed?quesail::trText(QStringLiteral("事务已失败 · 请回滚")):active?quesail::trText(QStringLiteral("事务进行中 · 尚未提交")):autoCommit->isChecked()?quesail::trText(QStringLiteral("无活动事务")):quesail::trText(QStringLiteral("手动提交 · 等待执行")); if (transactionStatus->text() != statusText) transactionStatus->setText(statusText);
    }
    void setEditorFocus(bool value); void setResultsLayout(bool horizontal);
    void setupResultPanelControls(); void setResultPanelMaximized(bool maximized); void toggleResultPanelVisible(); void refreshResultPanelControls();
    QJsonObject sessionState() const override;
private:
    AiEvidence aiEvidence_;
protected:
    void showEvent(QShowEvent *) override;
    void changeEvent(QEvent *event) override;
signals:
    void documentChanged();
    void scriptLoaded();
    void openSqlRequested();
    void saveInLibraryRequested();
    void explainRequested(const QString &sql, int documentStart);
    void statusRequested(const QString &message);
    void errorRequested(const QString &title, const QString &detail);
    void analyzeRequested();
    void runRequested();
    void runStatementRequested();
    void stopRequested();
    void formatRequested();
    void exportRequested();
    void editSourceTableRequested(const quesail::QueryDataSource &);
    void openSourceDataPaneRequested(const quesail::QueryDataSource &);
    void autoEditResultRequested(const quesail::QueryDataSource &, QWidget *targetPage = nullptr);
    void refreshResultPageRequested(QWidget *targetPage, const QString &sourceSql, const quesail::DataCommitResult &commitResult);
    void resultEditActivityChanged();
    void editResultRecordRequested(const quesail::CatalogNode&, const QString& operation);
    void openNacosHistoryVersionRequested(const quesail::CatalogNode&, const QString& version);
    void contextChangeRequested(QueryContextPart);
    void namespaceListRequested(bool schema);
    void transactionRequested(quesail::TransactionAction);
    void searchWorkbenchRequested(const QString &profileId);
    void mongoWorkbenchRequested(const QString &profileId, const QString &database);
    void mqWorkbenchRequested(const QString &profileId);
    void graphWorkbenchRequested(const QString &profileId, const QString &database);
    void olapTsWorkbenchRequested(const QString &profileId, const QString &database);
    void autoCommitChanged();
};
