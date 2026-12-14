#pragma once
#include "workspace_pane.hpp"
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
#include "quesail/document_commands.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/pii_masking.hpp"
#include "export_paths.hpp"
#include <QCryptographicHash>
#include <QApplication>
#include <QClipboard>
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
enum class QueryContextPart { Connection, Database, Schema };
class EditorSqlTools;
class CachedQueryRowsEditor;
namespace quesail { class QueryService; }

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
    QString currentCheckMessage_, insertColumnHint_;
    void requestConversion();
    void requestOptimization();
    void requestDatabaseChange();
    void requestSchemaChange();
    void toggleAutoCommit(bool enabled);
    void showReturnedDefinition(const quesail::QueryOutcome &);
    void updateResultTabBar();
    quesail::DatabaseKind statementDriver_ = quesail::DatabaseKind::Unknown;
    quesail::sql::Dialect statementDialect_ = quesail::sql::Dialect::SQLite;
    QWidget *generatedSqlPage_;
    quesail::QueryOutcome analysisOutcome_;
    bool analysisPending_ = false, astPending_ = false, generatedPending_ = false, chartPending_ = false;
    quesail::DatabaseKind analysisDriver_ = quesail::DatabaseKind::Unknown;
    QHash<QWidget *, quesail::QueryResult> pendingResultGrids_;
    QToolButton *resultColumns_, *resultColumnJump_, *resultSource_, *resultFilter_, *resultSort_;
    QWidget *resultFilterBar_ = nullptr;
    quesail::ui::Select *resultFilterColumn_ = nullptr, *resultFilterOp_ = nullptr;
    quesail::ui::TextInput *resultFilterValue_ = nullptr;
    QToolButton *resultFilterHistory_ = nullptr, *resultFilterApply_ = nullptr, *resultFilterClear_ = nullptr;
    quesail::ui::Select *resultSortColumn_ = nullptr, *resultSortDirection_ = nullptr;
    QToolButton *resultAdvancedCriteria_ = nullptr;
    QToolButton *resultLocateSearch_ = nullptr;
    QToolButton *resultInspectorToggle_ = nullptr, *piiMaskToggle_ = nullptr, *pinResultButton_ = nullptr;
    QWidget *resultSearchBar_ = nullptr;
    QLineEdit *resultSearchInput_ = nullptr;
    QToolButton *resultSearchPrev_ = nullptr, *resultSearchNext_ = nullptr, *resultSearchClose_ = nullptr;
    QLabel *resultSearchCount_ = nullptr;
    QVector<quesail::StatementExecutionProgress> executedStatements_;
    QVector<QWidget *> pinnedResultTabs_;
    QLabel *resultFilteredRows_;
    QWidget *mongoViewSwitchBar_ = nullptr;
    QToolButton *mongoViewTable_ = nullptr, *mongoViewDocument_ = nullptr, *mongoViewJson_ = nullptr;
    QToolButton *formatDdlButton_ = nullptr;
    QString rawDefinitionDdl_;
    bool togglingDefinitionDdl_ = false;
    QWidget *mongoJsonPanel_ = nullptr;
    QToolButton *mongoJsonCopyAll_ = nullptr, *mongoJsonFormatBtn_ = nullptr;
    QLabel *mongoJsonStatus_ = nullptr;
    QPlainTextEdit *mongoJsonView_ = nullptr;
    quesail::MongoJsonFormat mongoJsonFormat_ = quesail::MongoJsonFormat::RelaxedIndented;
    QString lastQueryError_;
    void updateMongoViewControls();
    void applyMongoViewMode(const QString &mode);
    void refreshMongoJsonView();
    QLabel *selectionSummary_ = nullptr;
    QLabel *envBadge_ = nullptr;
    QSplitter *resultBodySplitter_ = nullptr;
    quesail::ui::CellInspectorDrawer *inspectorDrawer_ = nullptr;
    quesail::PiiMaskingConfig piiMaskConfig_ = quesail::defaultPiiMaskingConfig();
    quesail::QueryResult unmaskedPrimaryResult_;
    quesail::QueryResult rawMongoResult_;
    bool applyingMask_ = false;
    bool minimalQuoting_ = false;
    bool showColumnComments_ = true;
    QString customPrimaryResultTitle_;
    void hookGridSelection(QTableView *);
    void pinCurrentResult();
    void renameResultTab(int index);
    void updateSelectionInspector(QTableView *);
    void updateEnvironmentBadge(quesail::ConnectionEnvironment);
    std::optional<quesail::QueryDataSource> dataSource_;
    CachedQueryRowsEditor* resultEditor_ = nullptr;
    QAbstractItemDelegate* resultReadDelegate_ = nullptr;
    void replacePrimaryResultModel(QAbstractItemModel*);
    QString recordResultProfile_;
    quesail::Cancellation resultFilterCancellation_;
    QTableView *activeResultGrid() const;
    void updateResultSearchHighlight();
    void stepResultSearchMatch(int delta);
    void updateResultColumnActions();
    void syncResultFilterBar();
    void rebuildResultFilterOperatorItems();
    ResultModel* editableSourceModel(QTableView* grid) const;
    void applyInlineResultFilter();
    void applyInlineResultSort();
    void clearInlineResultFilter();
    void applyResultQuickFilter(QTableView* grid, std::optional<ResultModel::Filter> filter);
    void linkResultColumnToFilterBar(QTableView* grid, int column, const QVariant& initialValue = {});
    QString resultFilterHistoryKey(const QTableView* grid) const;
    void prepareResultGrid(quesail::ui::ObjectGrid*);
    void editResultFilter(QTableView&);
    void showResultSortMenu(QTableView&, int column, const QPoint& screenPosition);
    void materializeResultPage();
    void renderGeneratedSql();
    void resetResultDetails();
    void showResults(const quesail::QueryOutcome &);
    bool previewing_ = false, savingScript_ = false;
    bool transactionsSupported_ = true;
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
                        bool focusGrid = true);
    void closeCleanResultEditor();
    bool editingResultRows() const { return resultEditor_ != nullptr; }
    bool hasResultEdits() const;
    bool committingResultEdits() const;
    void finishResultCellEditing();
    quesail::ScriptDocument script;
    bool dirty() const;
    bool defaultQueryRunCurrent_ = false;
    bool savingScript() const { return savingScript_; }
    bool hasQueryPreview() const { return previewing_; }
    void showQueryPreview(const quesail::QueryResult &);
    void discardCachedResults();
    void setPiiMaskingConfig(const quesail::PiiMaskingConfig &config, bool enabledByDefault);
    void setPiiMaskingConfig(const quesail::PiiMaskingConfig &config);
    void setMinimalIdentifierQuoting(bool minimal);
    void setShowColumnComments(bool show);
    void setDefaultQueryRunCurrent(bool enabled) { defaultQueryRunCurrent_ = enabled; }
    bool defaultQueryRunCurrent() const { return defaultQueryRunCurrent_; }
    const std::optional<quesail::QueryDataSource> &dataSource() const { return dataSource_; }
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
    QString statementAtCursor(int *documentStart = nullptr) const;
    void explainCurrent();
    static QString resultSummary(const quesail::QueryResult &);
    bool hasActiveTransaction() const;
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
    bool executing=false,editorFocus=false,changingContext=false;
    QSplitter* resultSplitter;
    QWidget* resultArea;
    QToolButton *focusEditor, *resultsBelow, *resultsBeside;
    QWidget *transactionTools_ = nullptr;
    QToolButton *outlineToggle_ = nullptr;
    QLabel *checkStatus_ = nullptr;
    QCheckBox* autoCommit;
    QToolButton *beginTransaction,*commitTransaction,*rollbackTransaction,*runStatement;
    QLabel* transactionStatus;
    QComboBox *connection,*limit;
    quesail::ui::ContextSelect *databaseContext,*schemaContext;
    QLabel *redisSessionDatabase;
    QToolButton *run,*stop,*format,*exportButton,*explain,*conversion,*optimize;
    explicit QueryPane(const QVector<quesail::ConnectionProfile>& profiles,quesail::WorkspaceTabKind tabKind,QWidget* parent = nullptr) : WorkspacePane(parent) {
        kind=tabKind;setObjectName("queryPane");
        const bool query = kind == quesail::WorkspaceTabKind::Query;
        const bool definition = kind == quesail::WorkspaceTabKind::Definition;
        auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(0);
        // “打开 SQL”“保存 SQL”“格式化 SQL”所在的命令栏。
        // OverflowStrip 使用 compactToolbarRow 排布按钮，内边距和背景在 components.hpp 的 applyTheme 中设置。
        auto* viewToolbar=new quesail::ui::OverflowStrip;viewToolbar->setObjectName("queryViewToolbar");viewToolbar->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);auto* views=viewToolbar->row();
        auto* openScript=button("打开 SQL","openSqlFile", quesail::ui::QuickActionIcon::Open);auto* saveScript=button("保存 SQL","saveSqlFile", quesail::ui::QuickActionIcon::Save);auto* saveToLibrary=button("保存到查询库","saveSqlToLibrary", quesail::ui::QuickActionIcon::Folder);views->addWidget(openScript);views->addWidget(saveScript);views->addWidget(saveToLibrary);connect(openScript,&QToolButton::clicked,this,&QueryPane::openSqlRequested);connect(saveScript,&QToolButton::clicked,this,[this]{saveSqlFile();});connect(saveToLibrary,&QToolButton::clicked,this,&QueryPane::saveInLibraryRequested);
        format=button("格式化 SQL","formatQuery", quesail::ui::QuickActionIcon::Format);views->addWidget(format);conversion=button("转换 SQL","convertQuery", quesail::ui::QuickActionIcon::Compare);views->addWidget(conversion);optimize=button("本地优化","optimizeQuery", quesail::ui::QuickActionIcon::Settings);views->addWidget(optimize);connect(optimize,&QToolButton::clicked,this,[this]{ requestOptimization(); });connect(conversion,&QToolButton::clicked,this,[this]{ requestConversion(); });parseAst=button("解析 AST","parseAst", quesail::ui::QuickActionIcon::Outline);parseAst->setToolTip("仅本地解析选中或全部 SQL，不连接数据库、不执行语句。");views->addWidget(parseAst);connect(parseAst,&QToolButton::clicked,this,&QueryPane::analyzeRequested);auto* findSql=button("查找","findSql", quesail::ui::QuickActionIcon::Search);views->addWidget(findSql);connect(findSql,&QToolButton::clicked,this,[this]{editor->showFind();});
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
            control->setCheckable(true);
            views->addWidget(control);
        }
        resultsBelow->setChecked(true);
        viewToolbar->setVisible(kind == quesail::WorkspaceTabKind::Query);
        layout->addWidget(viewToolbar);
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
        runStatement=button("运行当前语句","runStatement", quesail::ui::QuickActionIcon::Run);runStatement->setVisible(kind==quesail::WorkspaceTabKind::Query);tools->addWidget(runStatement);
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
        formatDdlButton_->setVisible(definition);
        tools->addWidget(formatDdlButton_);
        exportButton=button("导出","exportCsv", quesail::ui::QuickActionIcon::Export);tools->addWidget(exportButton);layout->addWidget(toolbar);
        auto* transactionTools=new QWidget;transactionTools_=transactionTools;transactionTools->setObjectName("queryTransactionToolbar");transactionTools->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);auto* transactionLayout=new QHBoxLayout(transactionTools);quesail::ui::compactToolbarRow(transactionLayout,3,4);autoCommit=new quesail::ui::CheckBox("自动提交");autoCommit->setObjectName("queryAutoCommit");autoCommit->setChecked(true);transactionLayout->addWidget(autoCommit);transactionLayout->addSpacing(3);beginTransaction=button("开始事务","beginTransaction", quesail::ui::QuickActionIcon::Events);commitTransaction=button("提交","commitTransaction",Icon::Check);rollbackTransaction=button("回滚","rollbackTransaction", quesail::ui::QuickActionIcon::Undo);transactionLayout->addWidget(beginTransaction);transactionLayout->addWidget(commitTransaction);transactionLayout->addWidget(rollbackTransaction);transactionStatus=new QLabel("无活动事务");transactionStatus->setObjectName("queryTransactionStatus");transactionLayout->addStretch();transactionLayout->addWidget(transactionStatus);transactionTools->setVisible(kind==quesail::WorkspaceTabKind::Query);layout->addWidget(transactionTools);
        scriptPolicy_ = new QLabel;
        scriptPolicy_->setObjectName("sqlScriptPolicy");
        scriptPolicy_->setTextFormat(Qt::PlainText);
        scriptPolicy_->setWordWrap(true);
        scriptPolicy_->setContentsMargins(10, 5, 10, 5);
        scriptPolicy_->setStyleSheet("QLabel#sqlScriptPolicy { background: palette(alternate-base); color: palette(text); }");
        scriptPolicy_->hide();
        layout->addWidget(scriptPolicy_);
        auto* split = new QSplitter(Qt::Vertical);resultSplitter=split;split->setObjectName("queryResultSplitter");split->setChildrenCollapsible(false);split->setHandleWidth(1);
        editor = new SqlEditor; editor->setSqlToolsEnabled(kind==quesail::WorkspaceTabKind::Query,kind==quesail::WorkspaceTabKind::Query); editor->setMinimumHeight(140); editorArea_ = new SqlEditorArea(editor, outlineToggle, false); split->addWidget(editorArea_);connect(editor,&QPlainTextEdit::textChanged,this,[this]{if(scriptReady())emit documentChanged();});connect(editor,&QPlainTextEdit::modificationChanged,this,[this]{if(scriptReady())emit documentChanged();});
        auto* checkStatus=new QLabel(quesail::trText(QStringLiteral("等待检查…")));checkStatus_=checkStatus;checkStatus->setObjectName("sqlCheckStatus");
        checkStatus->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        checkStatus->setMinimumWidth(0);
        checkStatus->setMaximumWidth(460);views->insertWidget(6,checkStatus);
        bindLiveSqlDiagnosticStatus(editor, checkStatus, true);
        viewToolbar->complete({openScript,saveScript,saveToLibrary,format,conversion,optimize,parseAst,findSql,outlineToggle,explain,resultsBelow,resultsBeside,focusEditor},checkStatus);
        editorArea_->setVisible(kind==quesail::WorkspaceTabKind::Query);editor->setReadOnly(kind!=quesail::WorkspaceTabKind::Query);
        auto* results = new QWidget;resultArea=results;results->setObjectName("queryResultArea");auto* resultLayout = new QVBoxLayout(results); resultLayout->setContentsMargins(0, 0, 0, 0); resultLayout->setSpacing(0);
        // 结果标题栏单独设置整行外边距，控件之间沿用 Qt 样式的默认间距。
        auto* resultHeader = new QWidget; resultHeader->setObjectName("resultHeader"); resultHeader->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed); auto* headerLayout = new QHBoxLayout(resultHeader); headerLayout->setContentsMargins(10, 4, 10, 4);
        auto* title = new QLabel(query ? "查询结果" : definition ? "对象定义 / 结构" : "数据预览");
        title->setObjectName("sectionTitle");
        headerLayout->addWidget(title);
        summary = new QLabel(query ? "运行 SQL 后查看结果" : definition ? "等待读取定义" : "等待加载数据");
        summary->setObjectName("muted");
        summary->setTextFormat(Qt::PlainText);
        if (!query) summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
        headerLayout->addStretch();
        headerLayout->addWidget(summary);
        resultFilteredRows_ = new QLabel;
        resultFilteredRows_->setObjectName("queryFilteredResultCount");
        resultFilteredRows_->hide();
        headerLayout->addWidget(resultFilteredRows_);
        resultFilter_ = button("筛选", "queryResultFilter", Icon::Filter);
        resultFilter_->setToolTip("筛选当前结果的已缓存行");
        resultLocateSearch_ = button("定位查找", "queryResultLocateSearch", Icon::Search);
        resultLocateSearch_->setCheckable(true);
        resultLocateSearch_->setToolTip("在当前结果中高亮查找并前后定位，保留上下文行");
        resultSort_ = button("排序", "queryResultSort", Icon::Down);
        resultSort_->setToolTip("排序当前结果的已缓存行");
        headerLayout->addWidget(resultFilter_);
        headerLayout->addWidget(resultLocateSearch_);
        headerLayout->addWidget(resultSort_);
        resultColumns_ = button("显示字段", "queryResultColumns", Icon::Columns);
        resultColumnJump_ = button("跳转列", "queryResultColumnJump", Icon::Locate);
        headerLayout->addWidget(resultColumns_);
        headerLayout->addWidget(resultColumnJump_);
        mongoViewSwitchBar_ = new QWidget(resultHeader);
        mongoViewSwitchBar_->setObjectName("mongoViewSwitchBar");
        auto* mongoSwitchLayout = new QHBoxLayout(mongoViewSwitchBar_);
        mongoSwitchLayout->setContentsMargins(0, 0, 0, 0);
        mongoSwitchLayout->setSpacing(2);
        mongoViewTable_ = button("表格视图", "mongoViewTable", Icon::Tables);
        mongoViewDocument_ = button("文档视图", "mongoViewDocument", Icon::Document);
        mongoViewJson_ = button("JSON 视图", "mongoViewJson", Icon::Outline);
        for (auto* mv : {mongoViewTable_, mongoViewDocument_, mongoViewJson_}) {
            mv->setCheckable(true);
            mv->setAutoExclusive(true);
            mongoSwitchLayout->addWidget(mv);
        }
        mongoViewTable_->setChecked(true);
        mongoViewSwitchBar_->hide();
        headerLayout->addWidget(mongoViewSwitchBar_);
        resultInspectorToggle_ = button("行转列检视", "queryResultInspector", Icon::Columns);
        resultInspectorToggle_->setCheckable(true);
        resultInspectorToggle_->setToolTip("打开或关闭右侧行转列与单元格内容检视面板");
        headerLayout->addWidget(resultInspectorToggle_);
        pinResultButton_ = button("固定结果", "pinQueryResult", Icon::Save);
        pinResultButton_->setVisible(query);
        pinResultButton_->setToolTip("将当前结果快照固定到独立结果标签页，后续执行不会覆盖");
        headerLayout->addWidget(pinResultButton_);
        piiMaskToggle_ = button("脱敏预览", "queryPiiMaskToggle", Icon::Protection);
        piiMaskToggle_->setCheckable(true);
        piiMaskToggle_->setVisible(query);
        piiMaskToggle_->setToolTip("按脱敏规则遮蔽当前结果中的敏感字段展示");
        headerLayout->addWidget(piiMaskToggle_);
        selectionSummary_ = new QLabel;
        selectionSummary_->setObjectName("querySelectionSummary");
        selectionSummary_->setTextFormat(Qt::PlainText);
        selectionSummary_->hide();
        headerLayout->addWidget(selectionSummary_);
        resultSource_ = button("编辑源表", "queryEditSourceTable", Icon::EditTable);
        headerLayout->addWidget(resultSource_);
        resultLayout->addWidget(resultHeader);
        resultFilterBar_ = new QWidget;
        resultFilterBar_->setObjectName("queryResultFilterBar");
        resultFilterBar_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto* filterRow = new QHBoxLayout(resultFilterBar_);
        quesail::ui::compactToolbarRow(filterRow, 3, 3);
        resultFilterColumn_ = new quesail::ui::Select(resultFilterBar_);
        resultFilterColumn_->setObjectName("queryResultInlineFilterColumn");
        resultFilterColumn_->setAccessibleName("筛选字段");
        resultFilterColumn_->addItem(quesail::trText(QStringLiteral("筛选字段")), -1);
        filterRow->addWidget(resultFilterColumn_);
        resultFilterOp_ = new quesail::ui::Select(resultFilterBar_);
        resultFilterOp_->setObjectName("queryResultInlineFilterOp");
        resultFilterOp_->setAccessibleName("筛选条件");
        resultFilterOp_->setContextMenuPolicy(Qt::CustomContextMenu);
        filterRow->addWidget(resultFilterOp_);
        resultFilterValue_ = new quesail::ui::TextInput(resultFilterBar_);
        resultFilterValue_->setObjectName("queryResultInlineFilterValue");
        resultFilterValue_->setAccessibleName("筛选值");
        resultFilterValue_->setPlaceholderText("筛选值");
        resultFilterValue_->setClearButtonEnabled(true);
        filterRow->addWidget(resultFilterValue_, 1);
        resultFilterHistory_ = button("筛选历史", "queryResultFilterHistory", Icon::Events);
        resultFilterHistory_->setToolTip("查看并复用最近筛选条件");
        filterRow->addWidget(resultFilterHistory_);
        resultSortColumn_ = new quesail::ui::Select(resultFilterBar_);
        resultSortColumn_->setObjectName("queryResultInlineSortColumn");
        resultSortColumn_->setAccessibleName("排序字段");
        resultSortColumn_->addItem(quesail::trText(QStringLiteral("默认顺序")), -1);
        filterRow->addWidget(resultSortColumn_);
        resultSortDirection_ = new quesail::ui::Select(resultFilterBar_);
        resultSortDirection_->setObjectName("queryResultInlineSortDirection");
        resultSortDirection_->setAccessibleName("排序方向");
        resultSortDirection_->addItems({quesail::trText(QStringLiteral("升序")), quesail::trText(QStringLiteral("降序"))});
        filterRow->addWidget(resultSortDirection_);
        resultFilterApply_ = button("应用", "applyQueryResultInlineFilter", Icon::Filter);
        resultFilterApply_->setToolTip("应用筛选与排序到当前结果");
        filterRow->addWidget(resultFilterApply_);
        resultFilterClear_ = button("清除", "clearQueryResultInlineFilter", Icon::Undo);
        resultFilterClear_->setToolTip("清除结果筛选条件");
        filterRow->addWidget(resultFilterClear_);
        resultAdvancedCriteria_ = button("筛选与排序", "queryResultAdvancedCriteria", Icon::Settings);
        resultAdvancedCriteria_->setToolTip("设置多条件筛选（AND / OR）、自定义 WHERE 或多列排序");
        filterRow->addWidget(resultAdvancedCriteria_);
        resultFilterBar_->hide();
        resultLayout->addWidget(resultFilterBar_);
        resultSearchBar_ = new QWidget;
        resultSearchBar_->setObjectName("queryResultSearchBar");
        resultSearchBar_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto* searchRow = new QHBoxLayout(resultSearchBar_);
        searchRow->setContentsMargins(10, 3, 10, 3);
        searchRow->setSpacing(6);
        resultSearchInput_ = new quesail::ui::TextInput(resultSearchBar_);
        resultSearchInput_->setObjectName("queryResultSearchInput");
        resultSearchInput_->setPlaceholderText("在当前结果中高亮查找（保留相邻上下文）");
        resultSearchInput_->setClearButtonEnabled(true);
        resultSearchPrev_ = button("上一个", "queryResultSearchPrev", Icon::Up);
        resultSearchNext_ = button("下一个", "queryResultSearchNext", Icon::Down);
        resultSearchCount_ = new QLabel("0 匹配", resultSearchBar_);
        resultSearchCount_->setObjectName("queryResultSearchCount");
        resultSearchCount_->setMinimumWidth(68);
        resultSearchClose_ = button("关闭", "queryResultSearchClose", Icon::Close);
        searchRow->addWidget(resultSearchInput_, 1);
        searchRow->addWidget(resultSearchPrev_);
        searchRow->addWidget(resultSearchNext_);
        searchRow->addWidget(resultSearchCount_);
        searchRow->addWidget(resultSearchClose_);
        resultSearchBar_->hide();
        resultLayout->addWidget(resultSearchBar_);
        resultTabs = new QTabWidget; resultTabs->setObjectName("resultTabs");
        resultBodySplitter_ = new QSplitter(Qt::Horizontal);
        resultBodySplitter_->setObjectName("resultBodySplitter");
        resultBodySplitter_->setChildrenCollapsible(false);
        resultBodySplitter_->setHandleWidth(1);
        inspectorDrawer_ = new quesail::ui::CellInspectorDrawer;
        inspectorDrawer_->setObjectName("cellInspectorDrawer");
        inspectorDrawer_->hide();
        table = new quesail::ui::ObjectGrid; table->setObjectName("resultTable"); model = new ResultModel(table); table->setModel(model);
        prepareResultGrid(table);
        messages = new QueryMessages(*editor);
        messages->statusChanged = [this](const QString& status) { emit statusRequested(status); };
        analysis=new QPlainTextEdit;analysis->setObjectName("queryAnalysis");analysis->setReadOnly(true);analysis->setMaximumBlockCount(400);analysis->setPlaceholderText("运行 SQL 后查看本地方言解析结果。");
        resultTabs->addTab(table, quesail::ui::quickActionIcon(Icon::Tables, false), quesail::trText(QStringLiteral("数据"))); resultTabs->addTab(messages, quesail::ui::quickActionIcon(Icon::Message, false), quesail::trText(QStringLiteral("消息"))); resultTabs->addTab(analysis, quesail::ui::quickActionIcon(Icon::Search, false), quesail::trText(QStringLiteral("SQL 分析")));astView=new SqlAstView;resultTabs->addTab(astView, quesail::ui::quickActionIcon(Icon::Outline, false), quesail::trText(QStringLiteral("语法树")));generatedSql=new SqlReadOnlyView;generatedSql->setObjectName("generatedSql");generatedSql->setReadOnly(true);generatedSql->setPlaceholderText("解析 AST 或运行后，查看从统一 IR 生成的同方言规范 SQL。此处不会执行 SQL。");generatedSqlPage_=generatedSql->withActions();resultTabs->addTab(generatedSqlPage_, quesail::ui::quickActionIcon(Icon::Document, false), quesail::trText(QStringLiteral("规范 SQL")));planView=new EstimatedPlanView;resultTabs->addTab(planView, quesail::ui::quickActionIcon(Icon::Model, false), quesail::trText(QStringLiteral("执行计划视图")));chartView=new ChartViewWidget;resultTabs->addTab(chartView, quesail::ui::quickActionIcon(Icon::Bi, false), quesail::trText(QStringLiteral("图表")));resultTabs->setTabVisible(resultTabs->indexOf(chartView), false);
        astView->sourceActivated=[this](int begin,int end,const QByteArray& hash){
            if (editor->largeDocument() || !scriptReady()) return;
            const auto bytes=editor->toPlainText().toUtf8();if(hash!=QCryptographicHash::hash(bytes,QCryptographicHash::Sha256) || begin<0 || end<begin || end>bytes.size()) {astView->setToolTip("编辑器内容已变化，或本次只解析了选区；请重新解析全部 SQL 后定位。");return;}
            auto cursor = editor->textCursor();
            const auto start = quesail::ui::editorLength({bytes.constData(), std::size_t(begin)});
            cursor.setPosition(start);
            cursor.setPosition(start + quesail::ui::editorLength({bytes.constData() + begin, std::size_t(end - begin)}),
                               QTextCursor::KeepAnchor);
            editor->setTextCursor(cursor);
            editor->ensureCursorVisible();
        };
        if (!query) {
            resultTabs->setTabText(resultTabs->indexOf(table), quesail::trText(definition ? QStringLiteral("结构") : QStringLiteral("数据")));
            for (auto* page : {static_cast<QWidget*>(messages), static_cast<QWidget*>(analysis),
                               static_cast<QWidget*>(astView), generatedSqlPage_, static_cast<QWidget*>(planView),
                               static_cast<QWidget*>(chartView)})
                resultTabs->setTabVisible(resultTabs->indexOf(page), false);
            updateResultTabBar();
        }
        resultBodySplitter_->addWidget(resultTabs);
        mongoJsonPanel_ = new QWidget(resultBodySplitter_);
        mongoJsonPanel_->setObjectName("mongoJsonPanel");
        auto* mongoPanelLayout = new QVBoxLayout(mongoJsonPanel_);
        mongoPanelLayout->setContentsMargins(0, 0, 0, 0);
        mongoPanelLayout->setSpacing(0);
        auto* mongoToolbar = new QWidget(mongoJsonPanel_);
        mongoToolbar->setObjectName("mongoJsonToolbar");
        mongoToolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto* mongoToolbarLayout = new QHBoxLayout(mongoToolbar);
        quesail::ui::compactToolbarRow(mongoToolbarLayout, 6, 4);
        mongoJsonStatus_ = new QLabel(QStringLiteral("当前页暂无文档"), mongoToolbar);
        mongoJsonStatus_->setObjectName("mongoJsonStatus");
        mongoToolbarLayout->addWidget(mongoJsonStatus_);
        mongoToolbarLayout->addStretch();
        mongoJsonCopyAll_ = button("复制全部 JSON", "mongoJsonCopyAll", Icon::Copy);
        mongoJsonFormatBtn_ = button("JSON 格式", "mongoJsonFormatMenu", Icon::Settings);
        mongoJsonFormatBtn_->setProperty("toolbarMenu", true);
        mongoJsonFormatBtn_->setPopupMode(QToolButton::InstantPopup);
        mongoToolbarLayout->addWidget(mongoJsonFormatBtn_);
        mongoToolbarLayout->addWidget(mongoJsonCopyAll_);
        mongoPanelLayout->addWidget(mongoToolbar);
        mongoJsonView_ = new QPlainTextEdit(mongoJsonPanel_);
        mongoJsonView_->setObjectName("mongoJsonView");
        mongoJsonView_->setReadOnly(true);
        mongoJsonView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        mongoJsonView_->setLineWrapMode(QPlainTextEdit::NoWrap);
        mongoPanelLayout->addWidget(mongoJsonView_, 1);
        mongoJsonPanel_->hide();
        resultBodySplitter_->addWidget(mongoJsonPanel_);
        resultBodySplitter_->addWidget(inspectorDrawer_);
        resultBodySplitter_->setStretchFactor(0, 1);
        resultBodySplitter_->setStretchFactor(1, 1);
        resultBodySplitter_->setStretchFactor(2, 0);
        resultLayout->addWidget(resultBodySplitter_, 1);
        results->setMinimumHeight(180); split->addWidget(results); split->setSizes({360, 350}); layout->addWidget(split,1);
        connectControls();
    }
    void updateTransaction(bool busy){
        const bool supported = transactionsSupported_;

        const bool active=transactionState==quesail::TransactionState::Active || transactionState==quesail::TransactionState::Failed;autoCommit->setEnabled(!busy && supported);beginTransaction->setEnabled(!busy && supported && !active);commitTransaction->setEnabled(!busy && supported && transactionState==quesail::TransactionState::Active);rollbackTransaction->setEnabled(!busy && supported && active);
        transactionStatus->setText(!supported?(quesail::isRedisFamily(statementDriver_)?quesail::databaseKindName(statementDriver_)+quesail::trText(QStringLiteral(" 命令会话")):quesail::trText(QStringLiteral("HTTP 独立会话"))):transactionState==quesail::TransactionState::Failed?quesail::trText(QStringLiteral("事务已失败 · 请回滚")):active?quesail::trText(QStringLiteral("事务进行中 · 尚未提交")):autoCommit->isChecked()?quesail::trText(QStringLiteral("无活动事务")):quesail::trText(QStringLiteral("手动提交 · 等待执行")));
    }
    void setEditorFocus(bool value) {
        editorFocus = value && kind == quesail::WorkspaceTabKind::Query;
        resultArea->setVisible(!editorFocus);
        focusEditor->setChecked(editorFocus);
    }
    void setResultsLayout(bool horizontal) {
        if (kind != quesail::WorkspaceTabKind::Query) return;
        setEditorFocus(false);
        resultsBelow->setChecked(!horizontal);
        resultsBeside->setChecked(horizontal);
        resultSplitter->setOrientation(horizontal ? Qt::Horizontal : Qt::Vertical);
        resultSplitter->setSizes(horizontal ? QList<int>{600,600} : QList<int>{360,350});
    }
    QJsonObject sessionState() const override;
private:
    AiEvidence aiEvidence_;
    std::function<void()> refreshCheckStatus_;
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
    void autoEditResultRequested(const quesail::QueryDataSource &);
    void resultEditActivityChanged();
    void editResultRecordRequested(const quesail::CatalogNode&, const QString& operation);
    void openNacosHistoryVersionRequested(const quesail::CatalogNode&, const QString& version);
    void contextChangeRequested(QueryContextPart);
    void namespaceListRequested(bool schema);
    void transactionRequested(quesail::TransactionAction);
    void autoCommitChanged();
};
