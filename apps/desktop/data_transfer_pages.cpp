#include "data_transfer_internal.hpp"
#include "scope_catalog_service.hpp"

using namespace quesail::desktop::data_transfer_detail;

void DataTransferPane::setupUi() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    rootStack_ = new QStackedWidget(this);
    rootStack_->setObjectName(QStringLiteral("transferRootStack"));
    outer->addWidget(rootStack_, 1);

    buildTaskListView();
    buildTaskDetailView();

    // Opening Migration from toolbar/menu enters the Task List view first.
    rootStack_->setCurrentWidget(taskListPage_);
}

void DataTransferPane::buildTaskListView() {
    taskListPage_ = new QWidget(rootStack_);
    taskListPage_->setObjectName(QStringLiteral("transferTaskListPage"));
    auto *layout = new QVBoxLayout(taskListPage_);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(8);

    // Header + Actions Card
    auto *headerCard = new QFrame(taskListPage_);
    quesail::ui::styleCardPanel(headerCard);
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(12, 8, 12, 8);
    headerLayout->setSpacing(8);

    auto *titleLbl = new QLabel(QStringLiteral("数据库迁移任务列表"), headerCard);
    titleLbl->setStyleSheet(QStringLiteral("font-weight:600; font-size:14px;"));

    taskListSearchInput_ = new quesail::ui::TextInput(headerCard);
    taskListSearchInput_->setObjectName(QStringLiteral("transferTaskListSearch"));
    taskListSearchInput_->setPlaceholderText(QStringLiteral("按任务名称或连接名搜索"));
    taskListSearchInput_->setClearButtonEnabled(true);
    taskListSearchInput_->setMinimumWidth(200);

    taskListStatusFilter_ = new quesail::ui::Select(headerCard);
    taskListStatusFilter_->setObjectName(QStringLiteral("transferTaskListStatusFilter"));
    taskListStatusFilter_->addItem(QStringLiteral("全部状态"), QStringLiteral(""));
    for (auto st : {quesail::MigrationTaskStatus::Pending,
                    quesail::MigrationTaskStatus::Profiling,
                    quesail::MigrationTaskStatus::PreChecking,
                    quesail::MigrationTaskStatus::Running,
                    quesail::MigrationTaskStatus::Paused,
                    quesail::MigrationTaskStatus::Completed,
                    quesail::MigrationTaskStatus::CompletedWithErrors,
                    quesail::MigrationTaskStatus::Confirmed,
                    quesail::MigrationTaskStatus::Archived}) {
        taskListStatusFilter_->addItem(quesail::migrationTaskStatusLabel(st),
                                       quesail::migrationTaskStatusKey(st));
    }

    createTaskListButton_ = new quesail::ui::PushButton(QStringLiteral("新建任务"), headerCard);
    createTaskListButton_->setObjectName(QStringLiteral("transferTaskListCreateBtn"));
    createTaskListButton_->setProperty("primary", true);

    openTaskListButton_ = new quesail::ui::Button(QStringLiteral("任务详情"),
                                                  QStringLiteral("transferTaskListOpenBtn"),
                                                  quesail::ui::QuickActionIcon::Outline,
                                                  headerCard);
    editTaskListButton_ = new quesail::ui::Button(QStringLiteral("修改任务"),
                                                  QStringLiteral("transferTaskListEditBtn"),
                                                  quesail::ui::QuickActionIcon::Edit,
                                                  headerCard);
    deleteTaskListButton_ = new quesail::ui::Button(QStringLiteral("删除任务"),
                                                    QStringLiteral("transferTaskListDeleteBtn"),
                                                    quesail::ui::QuickActionIcon::Remove,
                                                    headerCard);
    selectAllTasksButton_ = new quesail::ui::Button(QStringLiteral("全选"),
                                                    QStringLiteral("transferTaskListSelectAllBtn"),
                                                    quesail::ui::QuickActionIcon::SelectAll,
                                                    headerCard);
    clearTaskSelectionButton_ = new quesail::ui::Button(QStringLiteral("取消全选"),
                                                        QStringLiteral("transferTaskListClearSelBtn"),
                                                        quesail::ui::QuickActionIcon::Close,
                                                        headerCard);
    refreshTaskListButton_ = new quesail::ui::Button(QStringLiteral("刷新"),
                                                     QStringLiteral("transferTaskListRefreshBtn"),
                                                     quesail::ui::QuickActionIcon::Refresh,
                                                     headerCard);

    headerLayout->addWidget(titleLbl);
    headerLayout->addSpacing(8);
    headerLayout->addWidget(taskListSearchInput_, 1);
    headerLayout->addWidget(taskListStatusFilter_);
    headerLayout->addWidget(refreshTaskListButton_);
    headerLayout->addWidget(selectAllTasksButton_);
    headerLayout->addWidget(clearTaskSelectionButton_);
    headerLayout->addWidget(deleteTaskListButton_);
    headerLayout->addWidget(editTaskListButton_);
    headerLayout->addWidget(openTaskListButton_);
    headerLayout->addWidget(createTaskListButton_);
    layout->addWidget(headerCard);

    // Task Table Card
    auto *tableCard = new QFrame(taskListPage_);
    quesail::ui::styleCardPanel(tableCard);
    auto *tableLayout = new QVBoxLayout(tableCard);
    tableLayout->setContentsMargins(8, 8, 8, 8);
    tableLayout->setSpacing(6);

    taskListModel_ = new MigrationTaskListModel(this);
    taskListTableView_ = new QTableView(tableCard);
    taskListTableView_->setObjectName(QStringLiteral("transferTaskListTable"));
    taskListTableView_->setModel(taskListModel_);
    taskListTableView_->setAlternatingRowColors(true);
    taskListTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    taskListTableView_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    taskListTableView_->verticalHeader()->setVisible(false);
    taskListTableView_->horizontalHeader()->setStretchLastSection(true);
    taskListTableView_->setContextMenuPolicy(Qt::CustomContextMenu);

    auto *hintLbl = new QLabel(
        QStringLiteral("提示：任务名称不可重复。支持勾选左侧复选框或按住 Command / Shift 多选后批量删除；双击任务可进入详情。"),
        tableCard);
    hintLbl->setObjectName(QStringLiteral("muted"));

    tableLayout->addWidget(taskListTableView_, 1);
    tableLayout->addWidget(hintLbl);
    layout->addWidget(tableCard, 1);

    rootStack_->addWidget(taskListPage_);

    connect(createTaskListButton_, &QPushButton::clicked, this, &DataTransferPane::promptCreateTaskDialog);
    connect(openTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::openSelectedTaskFromList);
    connect(editTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::promptEditSelectedTaskDialog);
    connect(selectAllTasksButton_, &QToolButton::clicked, this, [this] { setAllVisibleTasksChecked(true); });
    connect(clearTaskSelectionButton_, &QToolButton::clicked, this, [this] { setAllVisibleTasksChecked(false); });
    connect(deleteTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::deleteSelectedTaskFromList);
    connect(refreshTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::refreshTaskListTable);
    connect(taskListSearchInput_, &QLineEdit::textChanged, this, [this] {
        taskListModel_->setFilter(taskListSearchInput_->text(),
                                  taskListStatusFilter_->currentData().toString());
        updateActionStates();
    });
    connect(taskListStatusFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        taskListModel_->setFilter(taskListSearchInput_->text(),
                                  taskListStatusFilter_->currentData().toString());
        updateActionStates();
    });
    connect(taskListModel_, &QAbstractItemModel::dataChanged,
            this, [this](const QModelIndex &, const QModelIndex &) {
        updateActionStates();
    });
    connect(taskListTableView_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, [this](const QItemSelection &, const QItemSelection &) {
        updateActionStates();
    });
    connect(taskListTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) {
        updateActionStates();
    });
    connect(taskListTableView_, &QTableView::doubleClicked, this, [this](const QModelIndex &) {
        openSelectedTaskFromList();
    });
    connect(taskListTableView_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        const auto idx = taskListTableView_->indexAt(pos);
        if (!idx.isValid())
            return;
        if (!taskListTableView_->selectionModel()->isRowSelected(idx.row(), QModelIndex()))
            taskListTableView_->selectRow(idx.row());
        const QStringList selIds = selectedListTaskIds();
        QMenu menu(this);
        auto *openAct = menu.addAction(QStringLiteral("打开任务详情"));
        auto *editAct = menu.addAction(QStringLiteral("修改任务"));
        auto *delAct = menu.addAction(
            selIds.size() > 1 ? quesail::trText(QStringLiteral("删除所选任务 (%1)")).arg(selIds.size())
                              : QStringLiteral("删除任务"));
        QAction *chosen = menu.exec(taskListTableView_->viewport()->mapToGlobal(pos));
        if (chosen == openAct)
            openSelectedTaskFromList();
        else if (chosen == editAct)
            promptEditSelectedTaskDialog();
        else if (chosen == delAct)
            deleteSelectedTaskFromList();
    });
}

void DataTransferPane::buildTaskDetailView() {
    taskDetailPage_ = new QWidget(rootStack_);
    taskDetailPage_->setObjectName(QStringLiteral("transferTaskDetailPage"));
    auto *root = new QVBoxLayout(taskDetailPage_);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    buildTopTaskBar(root);
    buildStepperBar(root);

    detailContentSplitter_ = new QSplitter(Qt::Horizontal, taskDetailPage_);
    detailContentSplitter_->setObjectName(QStringLiteral("transferDetailContentSplitter"));
    detailContentSplitter_->setChildrenCollapsible(false);

    pageStack_ = new QStackedWidget(detailContentSplitter_);
    pageStack_->setObjectName(QStringLiteral("transferPageStack"));
    detailContentSplitter_->addWidget(pageStack_);

    copilotPanel_ = new MigrationCopilotPanel(detailContentSplitter_);
    copilotPanel_->hide();
    detailContentSplitter_->addWidget(copilotPanel_);
    detailContentSplitter_->setStretchFactor(0, 3);
    detailContentSplitter_->setStretchFactor(1, 1);
    detailContentSplitter_->setSizes({920, 330});

    root->addWidget(detailContentSplitter_, 1);

    buildPageConnectAssess();
    buildPageObjectsPolicy();
    buildPageSqlPreviewAi();
    buildPageExecutionMonitor();
    buildPageResultPending();

    rootStack_->addWidget(taskDetailPage_);

    connect(copilotPanel_, &MigrationCopilotPanel::autonomyModeChanged, this, [this](quesail::MigrationAiAutonomyMode mode) {
        currentMemory_.autonomyMode = mode;
        saveCurrentTaskMemory();
        updateActionStates();
    });
    connect(copilotPanel_, &MigrationCopilotPanel::maxAutoRetryRoundsChanged, this, [this](int rounds) {
        currentMemory_.maxAutoRetryRounds = qBound(1, rounds, 3);
        saveCurrentTaskMemory();
    });
    connect(copilotPanel_, &MigrationCopilotPanel::allowSampleInspectChanged, this, [this](bool allowed) {
        currentMemory_.allowSampleInspect = allowed;
        saveCurrentTaskMemory();
    });
    connect(copilotPanel_, &MigrationCopilotPanel::memoryEdited, this, [this](const quesail::MigrationTaskMemory &updated) {
        currentMemory_ = updated;
        saveCurrentTaskMemory();
        syncCopilotSummary();
    });
    connect(copilotPanel_, &MigrationCopilotPanel::knowledgeBaseEdited, this, [this](const quesail::MigrationDialectKnowledgeBase &updatedKb) {
        knowledgeBase_ = updatedKb;
        quesail::saveMigrationKnowledgeBase(workspaceDataDirectory(), knowledgeBase_);
        const auto srcDriver = currentTask_.sourceDriver != quesail::DatabaseKind::Unknown
                                   ? currentTask_.sourceDriver
                                   : currentMemory_.l1Facts.sourceDriver;
        const auto dstDriver = currentTask_.targetDriver != quesail::DatabaseKind::Unknown
                                   ? currentTask_.targetDriver
                                   : currentMemory_.l1Facts.targetDriver;
        if (!currentMemory_.archivedReadOnly &&
            srcDriver != quesail::DatabaseKind::Unknown &&
            dstDriver != quesail::DatabaseKind::Unknown) {
            if (quesail::mountKnowledgeBaseRulesIntoTaskMemory(currentMemory_, knowledgeBase_, srcDriver, dstDriver) > 0)
                saveCurrentTaskMemory();
        }
    });
    quesail::loadMigrationKnowledgeBase(workspaceDataDirectory(), knowledgeBase_);
    copilotPanel_->setKnowledgeBase(knowledgeBase_);
    connect(copilotPanel_, &MigrationCopilotPanel::questionSubmitted, this, &DataTransferPane::askCopilotQuestionAsync);
    connect(copilotPanel_, &MigrationCopilotPanel::batchAutoHealRequested, this, [this] {
        runAiBatchAutoHealAsync(false);
    });
    connect(copilotPanel_, &MigrationCopilotPanel::closeRequested, this, [this] {
        if (copilotPanel_)
            copilotPanel_->hide();
        if (toggleCopilotButton_) {
            QSignalBlocker b(toggleCopilotButton_);
            toggleCopilotButton_->setChecked(false);
        }
    });

    for (auto *tv : findChildren<QTableView *>()) {
        const int maxW = (tv == previewObjectListView_) ? 220 : quesail::ui::kDefaultMaxGridColumnWidth;
        installAdaptiveTableColumns(tv, maxW);
    }
    setCurrentPageIndex(PageConnectAssess);
}

void DataTransferPane::buildTopTaskBar(QVBoxLayout *root) {
    topTaskCard_ = new QFrame(taskDetailPage_);
    topTaskCard_->setObjectName(QStringLiteral("transferTopTaskCard"));
    quesail::ui::styleCardPanel(topTaskCard_);
    auto *row = new QHBoxLayout(topTaskCard_);
    row->setContentsMargins(10, 6, 10, 6);
    row->setSpacing(8);

    backToTaskListButton_ = new quesail::ui::Button(QStringLiteral("返回任务列表"),
                                                    QStringLiteral("transferBackToTaskListBtn"),
                                                    quesail::ui::QuickActionIcon::Previous,
                                                    topTaskCard_);

    taskTitleLabel_ = new QLabel(QStringLiteral("未命名任务"), topTaskCard_);
    taskTitleLabel_->setObjectName(QStringLiteral("transferTaskTitleLabel"));
    taskTitleLabel_->setStyleSheet(QStringLiteral("font-weight:600; font-size:13px;"));

    renameTaskButton_ = new quesail::ui::Button(QStringLiteral("修改名称"),
                                                QStringLiteral("transferRenameTaskBtn"),
                                                quesail::ui::QuickActionIcon::Edit,
                                                topTaskCard_);

    auto *taskLabel = new QLabel(QStringLiteral("切换任务"), topTaskCard_);
    taskLabel->setStyleSheet(QStringLiteral("font-weight:600;"));
    taskSelect_ = new quesail::ui::Select(topTaskCard_);
    taskSelect_->setObjectName(QStringLiteral("transferTaskSelect"));
    configureFixedElidedSelect(taskSelect_, 260);
    taskSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    newTaskButton_ = new quesail::ui::Button(QStringLiteral("新建任务"),
                                             QStringLiteral("transferNewTask"),
                                             quesail::ui::QuickActionIcon::Add,
                                             topTaskCard_);

    taskStatusBadge_ = quesail::ui::makeBadgeLabel(
        quesail::migrationTaskStatusLabel(quesail::MigrationTaskStatus::Pending),
        QStringLiteral("neutral"),
        topTaskCard_);
    taskStatusBadge_->setObjectName(QStringLiteral("transferTaskStatusBadge"));

    confirmTaskButton_ = new quesail::ui::Button(QStringLiteral("确认结果"),
                                                 QStringLiteral("transferConfirmTask"),
                                                 quesail::ui::QuickActionIcon::Check,
                                                 topTaskCard_);
    archiveTaskButton_ = new quesail::ui::Button(QStringLiteral("归档任务"),
                                                 QStringLiteral("transferArchiveTask"),
                                                 quesail::ui::QuickActionIcon::Save,
                                                 topTaskCard_);
    enableAiAssistCheck_ = new quesail::ui::CheckBox(QStringLiteral("启用 AI 辅助"), topTaskCard_);
    enableAiAssistCheck_->setObjectName(QStringLiteral("transferEnableAiCheck"));
    enableAiAssistCheck_->setChecked(false);
    enableAiAssistCheck_->setToolTip(QStringLiteral("勾选后启用 AI 评估、方言转换、编译自修复、自动自愈与副驾驶助手；默认不勾选，不使用 AI。"));
    toggleCopilotButton_ = new quesail::ui::Button(QStringLiteral("AI 副驾驶"),
                                                   QStringLiteral("transferToggleCopilotBtn"),
                                                   quesail::ui::QuickActionIcon::Sidebar,
                                                   topTaskCard_);
    toggleCopilotButton_->setCheckable(true);
    toggleCopilotButton_->setChecked(false);

    row->addWidget(backToTaskListButton_);
    row->addWidget(taskTitleLabel_);
    row->addWidget(renameTaskButton_);
    row->addSpacing(6);
    row->addWidget(taskLabel);
    row->addWidget(taskSelect_);
    row->addWidget(newTaskButton_);
    row->addWidget(taskStatusBadge_);
    row->addStretch();
    row->addWidget(confirmTaskButton_);
    row->addWidget(archiveTaskButton_);
    row->addWidget(enableAiAssistCheck_);
    row->addWidget(toggleCopilotButton_);

    root->addWidget(topTaskCard_);

    connect(backToTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::showTaskList);
    connect(renameTaskButton_, &QToolButton::clicked, this, &DataTransferPane::promptRenameCurrentTask);
    connect(taskSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &DataTransferPane::onTaskSelected);
    connect(newTaskButton_, &QToolButton::clicked, this, &DataTransferPane::promptCreateTaskDialog);
    connect(confirmTaskButton_, &QToolButton::clicked, this, &DataTransferPane::confirmCurrentTask);
    connect(archiveTaskButton_, &QToolButton::clicked, this, &DataTransferPane::archiveCurrentTask);
    connect(enableAiAssistCheck_, &QCheckBox::toggled, this, [this](bool enabled) {
        currentTask_.options.enableAiAssist = enabled;
        applyAiAssistEnabledToUi(enabled);
        updateActionStates();
    });
    connect(toggleCopilotButton_, &QToolButton::toggled, this, [this](bool visible) {
        if (copilotPanel_) copilotPanel_->setVisible(visible && isAiAssistEnabled());
    });
}

void DataTransferPane::buildStepperBar(QVBoxLayout *root) {
    stepperCard_ = new QFrame(this);
    stepperCard_->setObjectName(QStringLiteral("transferStepperCard"));
    quesail::ui::styleCardPanel(stepperCard_);
    auto *row = new QHBoxLayout(stepperCard_);
    row->setContentsMargins(10, 6, 10, 6);
    row->setSpacing(6);

    stepButtonGroup_ = new QButtonGroup(this);
    stepButtonGroup_->setExclusive(true);

    struct StepMeta {
        QString label;
        QString key;
    };
    const QVector<StepMeta> steps = {
        {QStringLiteral("1. 连接与评估"), QStringLiteral("stepConnectAssess")},
        {QStringLiteral("2. 对象与策略"), QStringLiteral("stepObjectsPolicy")},
        {QStringLiteral("3. SQL 预览与 AI"), QStringLiteral("stepSqlPreviewAi")},
        {QStringLiteral("4. 执行监控"), QStringLiteral("stepExecutionMonitor")},
        {QStringLiteral("5. 结果与待处理"), QStringLiteral("stepResultPending")},
    };

    stepButtons_.clear();
    for (int i = 0; i < steps.size(); ++i) {
        auto *btn = new quesail::ui::Button(steps[i].label,
                                            QStringLiteral("transferStep%1").arg(i),
                                            stepperCard_);
        btn->setProperty("stepKey", steps[i].key);
        btn->setCheckable(true);
        btn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        stepButtonGroup_->addButton(btn, i);
        stepButtons_.push_back(btn);
        row->addWidget(btn);
    }
    row->addStretch(1);

    connect(stepButtonGroup_, &QButtonGroup::idClicked, this, [this](int id) {
        if (id > PageConnectAssess && !isAssessmentGateSatisfied()) {
            quesail::ui::MessageDialog::information(this, QStringLiteral("连接与评估"), assessmentGateBlockReason());
            updateActionStates();
            return;
        }
        setCurrentPageIndex(id);
    });

    root->addWidget(stepperCard_);
}

void DataTransferPane::buildPageConnectAssess() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageConnectAssess"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 1. Endpoints & Schema Discovery Card
    auto *endpointCard = new QFrame(page);
    endpointCard->setObjectName(QStringLiteral("transferEndpointCard"));
    quesail::ui::styleCardPanel(endpointCard);
    auto *grid = new QGridLayout(endpointCard);
    grid->setContentsMargins(12, 10, 12, 10);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(8);

    auto *srcConnLbl = new QLabel(QStringLiteral("源连接"), endpointCard);
    srcConnLbl->setStyleSheet(QStringLiteral("font-weight:600;"));
    sourceConnSelect_ = new quesail::ui::Select(endpointCard);
    sourceConnSelect_->setObjectName(QStringLiteral("transferSourceConnection"));
    configureFixedElidedSelect(sourceConnSelect_, 220);
    sourceConnSelect_->enableTextFilter();
    sourceConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    auto *srcSchemaLbl = new QLabel(QStringLiteral("源 Schema"), endpointCard);
    sourceSchemaSelect_ = new quesail::ui::ContextSelect(endpointCard);
    sourceSchemaSelect_->setObjectName(QStringLiteral("transferSourceSchemaSelect"));
    sourceSchemaSelect_->setEditable(false);
    sourceSchemaSelect_->setSearchPlaceholder(QStringLiteral("搜索 Schema"));
    configureFixedElidedSelect(sourceSchemaSelect_, 200);

    multiSchemaButton_ = new quesail::ui::Button(QStringLiteral("多 Schema (0)"),
                                                 QStringLiteral("transferMultiSchemaBtn"),
                                                 endpointCard);
    multiSchemaMenu_ = quesail::ui::attachToolbarMenu(multiSchemaButton_, Qt::AlignLeft);
    connect(multiSchemaMenu_, &QMenu::aboutToShow, this, [this] { if (discoveredSourceSchemas_.isEmpty()) rebuildMultiSchemaMenu(); });

    swapButton_ = new quesail::ui::Button(QStringLiteral("交换"),
                                          QStringLiteral("swapTransferEndpoints"),
                                          quesail::ui::QuickActionIcon::Compare,
                                          endpointCard);

    auto *dstConnLbl = new QLabel(QStringLiteral("目标连接"), endpointCard);
    dstConnLbl->setStyleSheet(QStringLiteral("font-weight:600;"));
    targetConnSelect_ = new quesail::ui::Select(endpointCard);
    targetConnSelect_->setObjectName(QStringLiteral("transferTargetConnection"));
    configureFixedElidedSelect(targetConnSelect_, 220);
    targetConnSelect_->enableTextFilter();
    targetConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    auto *dstSchemaLbl = new QLabel(QStringLiteral("目标 Schema"), endpointCard);
    targetSchemaSelect_ = new quesail::ui::ContextSelect(endpointCard);
    targetSchemaSelect_->setObjectName(QStringLiteral("transferTargetSchemaSelect"));
    targetSchemaSelect_->setEditable(false);
    targetSchemaSelect_->setSearchPlaceholder(QStringLiteral("搜索 Schema"));
    configureFixedElidedSelect(targetSchemaSelect_, 200);

    newTargetSchemaButton_ = new quesail::ui::Button(QStringLiteral("新建目标 Schema"),
                                                     QStringLiteral("transferNewTargetSchema"),
                                                     quesail::ui::QuickActionIcon::Add,
                                                     endpointCard);

    targetStatusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未选择"), QStringLiteral("neutral"), endpointCard);
    targetStatusBadge_->setObjectName(QStringLiteral("transferTargetStatusBadge"));

    grid->addWidget(srcConnLbl, 0, 0);
    grid->addWidget(sourceConnSelect_, 0, 1);
    grid->addWidget(srcSchemaLbl, 0, 2);
    grid->addWidget(sourceSchemaSelect_, 0, 3);
    grid->addWidget(multiSchemaButton_, 0, 4);

    grid->addWidget(dstConnLbl, 1, 0);
    grid->addWidget(targetConnSelect_, 1, 1);
    grid->addWidget(dstSchemaLbl, 1, 2);
    grid->addWidget(targetSchemaSelect_, 1, 3);
    grid->addWidget(newTargetSchemaButton_, 1, 4);
    auto *dstRight = new QHBoxLayout;
    dstRight->setContentsMargins(0, 0, 0, 0);
    dstRight->setSpacing(6);
    dstRight->addWidget(targetStatusBadge_);
    dstRight->addWidget(swapButton_);
    grid->addLayout(dstRight, 1, 5);

    grid->setColumnStretch(6, 1);
    layout->addWidget(endpointCard);

    // 2. Checkpoint Resume Card
    checkpointCard_ = new QFrame(page);
    checkpointCard_->setObjectName(QStringLiteral("transferCheckpointCard"));
    quesail::ui::styleCardPanel(checkpointCard_);
    auto *ckptRow = new QHBoxLayout(checkpointCard_);
    ckptRow->setContentsMargins(12, 7, 12, 7);
    ckptRow->setSpacing(8);

    auto *ckptLbl = new QLabel(QStringLiteral("断点续传"), checkpointCard_);
    ckptLbl->setStyleSheet(QStringLiteral("font-weight:600;"));
    checkpointSelect_ = new quesail::ui::Select(checkpointCard_);
    checkpointSelect_->setObjectName(QStringLiteral("transferCheckpointSelect"));
    configureFixedElidedSelect(checkpointSelect_, 420);
    resumeCheckpointButton_ = new quesail::ui::Button(QStringLiteral("恢复断点"),
                                                      QStringLiteral("transferResumeCheckpoint"),
                                                      quesail::ui::QuickActionIcon::Run,
                                                      checkpointCard_);
    deleteCheckpointButton_ = new quesail::ui::Button(QStringLiteral("删除断点"),
                                                      QStringLiteral("transferDeleteCheckpoint"),
                                                      quesail::ui::QuickActionIcon::Remove,
                                                      checkpointCard_);
    ckptRow->addWidget(ckptLbl);
    ckptRow->addWidget(checkpointSelect_);
    ckptRow->addWidget(resumeCheckpointButton_);
    ckptRow->addWidget(deleteCheckpointButton_);
    ckptRow->addStretch(1);
    layout->addWidget(checkpointCard_);

    // 3. Assessment Tabs Card
    auto *assessCard = new QFrame(page);
    assessCard->setObjectName(QStringLiteral("transferAssessCard"));
    quesail::ui::styleCardPanel(assessCard);
    auto *assessLayout = new QVBoxLayout(assessCard);
    assessLayout->setContentsMargins(12, 10, 12, 10);
    assessLayout->setSpacing(8);

    auto *badgeRow = new QHBoxLayout;
    badgeRow->setSpacing(6);
    portraitEngineBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("引擎：未采集"), QStringLiteral("neutral"), assessCard);
    portraitCharsetBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("字符集：-"), QStringLiteral("neutral"), assessCard);
    portraitInstanceBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("实例：-"), QStringLiteral("neutral"), assessCard);
    portraitSizeBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("规模：-"), QStringLiteral("neutral"), assessCard);
    preCheckStatusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("预检：未执行"), QStringLiteral("neutral"), assessCard);
    preCheckStatusBadge_->setObjectName(QStringLiteral("transferPreCheckStatusBadge"));

    portraitFilterSelect_ = new quesail::ui::Select(assessCard);
    portraitFilterSelect_->setObjectName(QStringLiteral("transferPortraitFilter"));
    portraitFilterSelect_->addItem(QStringLiteral("全部画像与风险"), QStringLiteral("all"));
    portraitFilterSelect_->addItem(QStringLiteral("仅兼容性风险"), QStringLiteral("risk"));
    portraitFilterSelect_->addItem(QStringLiteral("Top 大表"), QStringLiteral("large"));
    portraitFilterSelect_->addItem(QStringLiteral("含 LOB 字段表"), QStringLiteral("lob"));
    portraitFilterSelect_->addItem(QStringLiteral("分区表"), QStringLiteral("partition"));
    portraitFilterSelect_->addItem(QStringLiteral("无主键表"), QStringLiteral("nopk"));
    portraitFilterSelect_->addItem(QStringLiteral("含触发器表"), QStringLiteral("trigger"));
    portraitFilterSelect_->addItem(QStringLiteral("外键循环引用"), QStringLiteral("circular_fk"));

    badgeRow->addWidget(portraitEngineBadge_);
    badgeRow->addWidget(portraitCharsetBadge_);
    badgeRow->addWidget(portraitInstanceBadge_);
    badgeRow->addWidget(portraitSizeBadge_);
    badgeRow->addWidget(preCheckStatusBadge_);
    badgeRow->addStretch();
    badgeRow->addWidget(new QLabel(QStringLiteral("筛选"), assessCard));
    badgeRow->addWidget(portraitFilterSelect_);
    assessLayout->addLayout(badgeRow);

    assessTabs_ = new QTabWidget(assessCard);
    assessTabs_->setObjectName(QStringLiteral("transferAssessTabs"));

    portraitTableModel_ = new PortraitDetailModel(this);
    portraitTableView_ = new QTableView(assessTabs_);
    portraitTableView_->setObjectName(QStringLiteral("transferPortraitTable"));
    portraitTableView_->setModel(portraitTableModel_);
    portraitTableView_->setAlternatingRowColors(true);
    portraitTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    portraitTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    portraitTableView_->verticalHeader()->setVisible(false);
    portraitTableView_->horizontalHeader()->setStretchLastSection(true);
    assessTabs_->addTab(portraitTableView_, QStringLiteral("源库画像明细"));

    targetPortraitTab_ = new QWidget(assessTabs_);
    targetPortraitTab_->setObjectName(QStringLiteral("transferTargetPortraitTab"));
    auto *targetTabLayout = new QVBoxLayout(targetPortraitTab_);
    targetTabLayout->setContentsMargins(0, 6, 0, 0);
    targetTabLayout->setSpacing(6);

    auto *targetCtrlRow = new QHBoxLayout;
    targetCtrlRow->setSpacing(8);
    auto *overheadLabel = new QLabel(QStringLiteral("索引膨胀系数"), targetPortraitTab_);
    indexOverheadSpin_ = new quesail::ui::DecimalInput(targetPortraitTab_);
    indexOverheadSpin_->setObjectName(QStringLiteral("transferIndexOverhead"));
    indexOverheadSpin_->setRange(1.00, 3.00);
    indexOverheadSpin_->setSingleStep(0.10);
    indexOverheadSpin_->setDecimals(2);
    indexOverheadSpin_->setValue(1.30);

    targetSpaceBadge_ = quesail::ui::makeBadgeLabel(
        QStringLiteral("空间评估：未评估"), QStringLiteral("neutral"), targetPortraitTab_);
    targetSpaceBadge_->setObjectName(QStringLiteral("transferTargetSpaceBadge"));

    collectTargetPortraitButton_ = new quesail::ui::Button(QStringLiteral("采集目标库画像"),
                                                           QStringLiteral("transferCollectTargetPortrait"),
                                                           quesail::ui::QuickActionIcon::Bi,
                                                           targetPortraitTab_);
    targetCtrlRow->addWidget(overheadLabel);
    targetCtrlRow->addWidget(indexOverheadSpin_);
    targetCtrlRow->addWidget(targetSpaceBadge_);
    targetCtrlRow->addStretch();
    targetCtrlRow->addWidget(collectTargetPortraitButton_);
    targetTabLayout->addLayout(targetCtrlRow);

    targetPortraitSummaryText_ = new QPlainTextEdit(targetPortraitTab_);
    targetPortraitSummaryText_->setObjectName(QStringLiteral("transferTargetPortraitSummary"));
    targetPortraitSummaryText_->setReadOnly(true);
    targetPortraitSummaryText_->setPlaceholderText(
        QStringLiteral("点击「采集目标库画像」或「执行迁移前检查」查看目标端存在性、字符集对比、可用空间与容量评估"));
    targetTabLayout->addWidget(targetPortraitSummaryText_, 1);
    assessTabs_->addTab(targetPortraitTab_, QStringLiteral("目标库画像 (S2)"));

    strategyText_ = new QPlainTextEdit(assessTabs_);
    strategyText_->setObjectName(QStringLiteral("transferStrategyText"));
    strategyText_->setReadOnly(true);
    strategyText_->setPlaceholderText(QStringLiteral("点击「采集源库画像」或「生成策略并下一步」生成目标库初始化建议、依赖迁移顺序与耗时估算"));
    assessTabs_->addTab(strategyText_, QStringLiteral("智能迁移策略"));

    preCheckTab_ = new QWidget(assessTabs_);
    auto *preCheckLayout = new QVBoxLayout(preCheckTab_);
    preCheckLayout->setContentsMargins(0, 6, 0, 0);
    preCheckLayout->setSpacing(6);
    auto *preCheckSplitter = new QSplitter(Qt::Horizontal, preCheckTab_);

    preCheckModel_ = new PreCheckModel(this);
    preCheckModel_->setItems(&currentPreChecks_);
    preCheckTableView_ = new QTableView(preCheckSplitter);
    preCheckTableView_->setObjectName(QStringLiteral("transferPreCheckTable"));
    preCheckTableView_->setModel(preCheckModel_);
    preCheckTableView_->setAlternatingRowColors(true);
    preCheckTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    preCheckTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    preCheckTableView_->verticalHeader()->setVisible(false);
    preCheckTableView_->horizontalHeader()->setStretchLastSection(true);

    auto *preRight = new QWidget(preCheckSplitter);
    auto *preRightLayout = new QVBoxLayout(preRight);
    preRightLayout->setContentsMargins(6, 0, 0, 0);
    preRightLayout->setSpacing(6);
    preCheckDetailText_ = new QPlainTextEdit(preRight);
    preCheckDetailText_->setReadOnly(true);
    preCheckDetailText_->setPlaceholderText(QStringLiteral("选中一条迁移前检查项查看详细诊断与处理建议"));
    overridePreCheckButton_ = new quesail::ui::Button(QStringLiteral("强制忽略选中阻塞项"),
                                                      QStringLiteral("transferOverridePreCheck"),
                                                      quesail::ui::QuickActionIcon::Check,
                                                      preRight);
    preRightLayout->addWidget(preCheckDetailText_, 1);
    preRightLayout->addWidget(overridePreCheckButton_, 0, Qt::AlignRight);
    preCheckSplitter->setStretchFactor(0, 3);
    preCheckSplitter->setStretchFactor(1, 2);
    preCheckLayout->addWidget(preCheckSplitter, 1);
    assessTabs_->addTab(preCheckTab_, QStringLiteral("迁移前检查"));

    assessLayout->addWidget(assessTabs_, 1);
    layout->addWidget(assessCard, 1);

    // 4. Bottom Action Bar
    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);
    collectPortraitButton_ = new quesail::ui::Button(QStringLiteral("采集源库画像"),
                                                     QStringLiteral("transferCollectPortrait"),
                                                     quesail::ui::QuickActionIcon::Bi,
                                                     page);
    preCheckButton_ = new quesail::ui::Button(QStringLiteral("执行迁移前检查"),
                                              QStringLiteral("transferRunPreChecks"),
                                              quesail::ui::QuickActionIcon::Check,
                                              page);
    exportAssessmentPdfButton_ = new quesail::ui::Button(QStringLiteral("导出评估报告 PDF"),
                                                         QStringLiteral("transferExportAssessPdf"),
                                                         quesail::ui::QuickActionIcon::Export,
                                                         page);
    exportAssessmentDocxButton_ = new quesail::ui::Button(QStringLiteral("导出评估报告 Word"),
                                                          QStringLiteral("transferExportAssessDocx"),
                                                          quesail::ui::QuickActionIcon::Export,
                                                          page);
    aiAssessButton_ = new quesail::ui::Button(QStringLiteral("AI 深度评估与预检解读"),
                                              QStringLiteral("transferAiAssess"),
                                              quesail::ui::QuickActionIcon::Message,
                                              page);
    applyAiStrategyButton_ = new quesail::ui::Button(QStringLiteral("应用 AI 建议配置"),
                                                     QStringLiteral("transferApplyAiStrategy"),
                                                     quesail::ui::QuickActionIcon::Check,
                                                     page);
    assessNextButton_ = new quesail::ui::PushButton(QStringLiteral("生成策略并下一步"), page);
    assessNextButton_->setObjectName(QStringLiteral("transferAssessNext"));
    assessNextButton_->setProperty("primary", true);

    actionRow->addWidget(collectPortraitButton_);
    actionRow->addWidget(preCheckButton_);
    actionRow->addWidget(aiAssessButton_);
    actionRow->addWidget(applyAiStrategyButton_);
    actionRow->addWidget(exportAssessmentPdfButton_);
    actionRow->addWidget(exportAssessmentDocxButton_);
    actionRow->addStretch();
    actionRow->addWidget(assessNextButton_);
    layout->addLayout(actionRow);

    pageStack_->addWidget(page);

    // Signals for Page 1
    connect(sourceConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onConnectionChanged(Side::Source);
        invalidateAssessmentResults();
        scheduleAutoLoadSchemasIfReady(discoveredTargetSchemas_.isEmpty() ? SchemaDiscoveryScope::Both
                                                                          : SchemaDiscoveryScope::SourceOnly);
    });
    connect(&quesail::ui::ScopeCatalogService::instance(), &quesail::ui::ScopeCatalogService::profileAuthenticated, this, [this](const QString &pid) {
        const bool isSrc = (!pid.isEmpty() && pid == currentProfileId(Side::Source) && discoveredSourceSchemas_.isEmpty());
        const bool isDst = (!pid.isEmpty() && pid == currentProfileId(Side::Target) && discoveredTargetSchemas_.isEmpty());
        if (isSrc || isDst) scheduleAutoLoadSchemasIfReady((isSrc && isDst) ? SchemaDiscoveryScope::Both : (isSrc ? SchemaDiscoveryScope::SourceOnly : SchemaDiscoveryScope::TargetOnly));
    });
    connect(targetConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onConnectionChanged(Side::Target);
        invalidateAssessmentResults();
        if (canAutoLoadMigrationProfileSilently(findProfile(currentProfileId(Side::Target))))
            scheduleAutoLoadSchemasIfReady(SchemaDiscoveryScope::TargetOnly);
        else
            refreshTargetInspection();
    });
    connect(sourceSchemaSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const QString schema = sourceSchemaSelect_->currentData().toString();
        if (!schema.isEmpty() && checkedSourceSchemas_.size() <= 1) {
            checkedSourceSchemas_.clear();
            checkedSourceSchemas_.insert(schema);
            rebuildMultiSchemaMenu();
            syncMultiSchemaButtonLabel();
        }
        if (!schema.isEmpty() && targetSchemaSelect_->findData(schema) < 0) {
            QSignalBlocker b(targetSchemaSelect_);
            targetSchemaSelect_->addItem(
                quesail::ui::objectIcon(QStringLiteral("schema")),
                quesail::trText(QStringLiteral("%1 (待新建 · 将自动创建)")).arg(schema),
                schema);
        }
        invalidateAssessmentResults();
        updateActionStates();
    });
    connect(targetSchemaSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        invalidateAssessmentResults();
        refreshTargetInspection();
        updateActionStates();
    });
    connect(newTargetSchemaButton_, &QToolButton::clicked, this, &DataTransferPane::promptCustomTargetSchema);
    connect(swapButton_, &QToolButton::clicked, this, &DataTransferPane::swapSides);
    connect(resumeCheckpointButton_, &QToolButton::clicked, this, &DataTransferPane::resumeSelectedCheckpoint);
    connect(deleteCheckpointButton_, &QToolButton::clicked, this, &DataTransferPane::deleteSelectedCheckpoint);
    connect(portraitFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshPortraitView();
    });
    connect(indexOverheadSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double) { onIndexOverheadChanged(); });
    connect(collectTargetPortraitButton_, &QToolButton::clicked,
            this, &DataTransferPane::collectTargetPortraitAsync);
    connect(preCheckTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &current, const QModelIndex &) {
        const auto *item = current.isValid() ? preCheckModel_->itemAt(current.row()) : nullptr;
        preCheckDetailText_->setPlainText(item ? item->detail : QString{});
        updateActionStates();
    });
    connect(overridePreCheckButton_, &QToolButton::clicked, this, &DataTransferPane::forceOverrideSelectedPreCheck);
    connect(collectPortraitButton_, &QToolButton::clicked, this, [this] { collectPortraitAndStrategy(false); });
    connect(preCheckButton_, &QToolButton::clicked, this, [this] { runPreChecksAsync(false); });
    connect(aiAssessButton_, &QToolButton::clicked, this, &DataTransferPane::runAiAssessmentAnalysisAsync);
    connect(applyAiStrategyButton_, &QToolButton::clicked, this, &DataTransferPane::applyLastAiStrategyPatch);
    connect(exportAssessmentPdfButton_, &QToolButton::clicked, this, &DataTransferPane::exportAssessmentPdf);
    connect(exportAssessmentDocxButton_, &QToolButton::clicked, this, &DataTransferPane::exportAssessmentDocx);
    connect(assessNextButton_, &QPushButton::clicked, this, &DataTransferPane::handleAssessNextClicked);
}

void DataTransferPane::buildPageObjectsPolicy() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageObjectsPolicy"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 1. Policy & Filter Card
    auto *policyCard = new QFrame(page);
    quesail::ui::styleCardPanel(policyCard);
    auto *policyLayout = new QHBoxLayout(policyCard);
    policyLayout->setContentsMargins(12, 8, 12, 8);
    policyLayout->setSpacing(8);

    selectionModeSelect_ = new quesail::ui::Select(policyCard);
    selectionModeSelect_->setObjectName(QStringLiteral("transferSelectionMode"));
    selectionModeSelect_->addItem(selectionModeLabel(quesail::ObjectSelectionMode::AllLive),
                                  static_cast<int>(quesail::ObjectSelectionMode::AllLive));
    selectionModeSelect_->addItem(selectionModeLabel(quesail::ObjectSelectionMode::Snapshot),
                                  static_cast<int>(quesail::ObjectSelectionMode::Snapshot));
    selectionModeSelect_->addItem(selectionModeLabel(quesail::ObjectSelectionMode::Custom),
                                  static_cast<int>(quesail::ObjectSelectionMode::Custom));

    objectConflictSelect_ = new quesail::ui::Select(policyCard);
    objectConflictSelect_->setObjectName(QStringLiteral("transferObjectConflict"));
    objectConflictSelect_->addItem(objectConflictLabel(quesail::ObjectConflictPolicy::Overwrite),
                                   static_cast<int>(quesail::ObjectConflictPolicy::Overwrite));
    objectConflictSelect_->addItem(objectConflictLabel(quesail::ObjectConflictPolicy::Skip),
                                   static_cast<int>(quesail::ObjectConflictPolicy::Skip));
    objectConflictSelect_->addItem(objectConflictLabel(quesail::ObjectConflictPolicy::Rename),
                                   static_cast<int>(quesail::ObjectConflictPolicy::Rename));

    dataConflictSelect_ = new quesail::ui::Select(policyCard);
    dataConflictSelect_->setObjectName(QStringLiteral("transferDataConflict"));
    dataConflictSelect_->addItem(dataConflictLabel(quesail::DataConflictPolicy::TruncateAndInsert),
                                 static_cast<int>(quesail::DataConflictPolicy::TruncateAndInsert));
    dataConflictSelect_->addItem(dataConflictLabel(quesail::DataConflictPolicy::Append),
                                 static_cast<int>(quesail::DataConflictPolicy::Append));
    dataConflictSelect_->addItem(dataConflictLabel(quesail::DataConflictPolicy::UpsertByPrimaryKey),
                                 static_cast<int>(quesail::DataConflictPolicy::UpsertByPrimaryKey));

    auto *objectSearchBox = new quesail::ui::ObjectFilterBox(policyCard, QStringLiteral("transferObjectSearch"));
    objectSearchBox->setPlaceholderText(QStringLiteral("搜索对象名称或 Schema"));
    objectSearchBox->setMinimumWidth(160);
    objectSearchInput_ = objectSearchBox->input();

    planObjectsButton_ = new quesail::ui::Button(QStringLiteral("重新扫描对象"),
                                                 QStringLiteral("transferPlanObjects"),
                                                 quesail::ui::QuickActionIcon::Refresh,
                                                 policyCard);
    selectAllButton_ = new quesail::ui::Button(QStringLiteral("全选可见"),
                                               QStringLiteral("transferSelectAllObjects"),
                                               quesail::ui::QuickActionIcon::SelectAll,
                                               policyCard);
    deselectAllButton_ = new quesail::ui::Button(QStringLiteral("取消可见"),
                                                 QStringLiteral("transferDeselectAllObjects"),
                                                 quesail::ui::QuickActionIcon::Disable,
                                                 policyCard);

    policyLayout->addWidget(new QLabel(QStringLiteral("模式"), policyCard));
    policyLayout->addWidget(selectionModeSelect_);
    policyLayout->addWidget(new QLabel(QStringLiteral("对象冲突"), policyCard));
    policyLayout->addWidget(objectConflictSelect_);
    policyLayout->addWidget(new QLabel(QStringLiteral("数据冲突"), policyCard));
    policyLayout->addWidget(dataConflictSelect_);
    policyLayout->addWidget(objectSearchBox, 1);
    policyLayout->addWidget(planObjectsButton_);
    policyLayout->addWidget(selectAllButton_);
    policyLayout->addWidget(deselectAllButton_);
    layout->addWidget(policyCard);

    // 1b. Column Length Policy & Split/Trigger Policy Card
    auto *lengthPolicyCard = new QFrame(page);
    lengthPolicyCard->setObjectName(QStringLiteral("transferLengthPolicyCard"));
    quesail::ui::styleCardPanel(lengthPolicyCard);
    auto *lpOuter = new QVBoxLayout(lengthPolicyCard);
    lpOuter->setContentsMargins(12, 7, 12, 7);
    lpOuter->setSpacing(6);

    auto *lpRow = new QHBoxLayout;
    lpRow->setSpacing(8);
    lengthMultiplierSelect_ = new quesail::ui::Select(lengthPolicyCard);
    lengthMultiplierSelect_->setObjectName(QStringLiteral("transferLengthMultiplier"));
    lengthMultiplierSelect_->addItem(QStringLiteral("1.0x 原样"), 1.0);
    lengthMultiplierSelect_->addItem(QStringLiteral("1.5x 扩容"), 1.5);
    lengthMultiplierSelect_->addItem(QStringLiteral("2.0x 扩容"), 2.0);
    lengthMultiplierSelect_->addItem(QStringLiteral("3.0x 扩容"), 3.0);

    promoteOverLimitCheck_ = new quesail::ui::CheckBox(QStringLiteral("超长自动升 TEXT/CLOB"), lengthPolicyCard);
    promoteOverLimitCheck_->setObjectName(QStringLiteral("transferPromoteOverLimit"));
    promoteOverLimitCheck_->setChecked(true);

    widenCharToVarcharCheck_ = new quesail::ui::CheckBox(QStringLiteral("CHAR 转 VARCHAR"), lengthPolicyCard);
    widenCharToVarcharCheck_->setObjectName(QStringLiteral("transferWidenChar"));
    widenCharToVarcharCheck_->setChecked(false);

    applyLengthPolicyButton_ = new quesail::ui::Button(QStringLiteral("应用长度与命名策略"),
                                                       QStringLiteral("transferApplyLengthPolicy"),
                                                       quesail::ui::QuickActionIcon::Check,
                                                       lengthPolicyCard);

    lpRow->addWidget(new QLabel(QStringLiteral("字段长度策略"), lengthPolicyCard));
    lpRow->addWidget(lengthMultiplierSelect_);
    lpRow->addWidget(promoteOverLimitCheck_);
    lpRow->addWidget(widenCharToVarcharCheck_);
    lpRow->addStretch();
    lpRow->addWidget(applyLengthPolicyButton_);

    auto *structRow = new QHBoxLayout;
    structRow->setSpacing(10);
    identifierCaseSelect_ = new quesail::ui::Select(lengthPolicyCard);
    identifierCaseSelect_->setObjectName(QStringLiteral("transferIdentifierCasePolicy"));
    identifierCaseSelect_->addItem(QStringLiteral("保持源库原样"),
                                   static_cast<int>(quesail::IdentifierCasePolicy::Preserve));
    identifierCaseSelect_->addItem(QStringLiteral("按目标库默认（达梦/Oracle大写、PG小写）"),
                                   static_cast<int>(quesail::IdentifierCasePolicy::TargetDefault));
    identifierCaseSelect_->addItem(QStringLiteral("目标标识全小写"),
                                   static_cast<int>(quesail::IdentifierCasePolicy::LowerCase));
    identifierCaseSelect_->addItem(QStringLiteral("目标标识全大写"),
                                   static_cast<int>(quesail::IdentifierCasePolicy::UpperCase));

    caseSensitiveCheck_ = new quesail::ui::CheckBox(QStringLiteral("大小写敏感匹配"), lengthPolicyCard);
    caseSensitiveCheck_->setObjectName(QStringLiteral("transferCaseSensitiveCheck"));
    caseSensitiveCheck_->setChecked(false);

    splitConstraintsCheck_ = new quesail::ui::CheckBox(QStringLiteral("拆分表结构并延后补全索引/外键"), lengthPolicyCard);
    splitConstraintsCheck_->setObjectName(QStringLiteral("transferSplitConstraints"));
    splitConstraintsCheck_->setChecked(true);

    disableTriggersCheck_ = new quesail::ui::CheckBox(QStringLiteral("数据迁移期间禁用触发器"), lengthPolicyCard);
    disableTriggersCheck_->setObjectName(QStringLiteral("transferDisableTriggers"));
    disableTriggersCheck_->setChecked(true);

    structRow->addWidget(new QLabel(QStringLiteral("标识命名策略"), lengthPolicyCard));
    structRow->addWidget(identifierCaseSelect_);
    structRow->addWidget(caseSensitiveCheck_);
    structRow->addWidget(splitConstraintsCheck_);
    structRow->addWidget(disableTriggersCheck_);
    emulateSequencesCheck_ = quesail::desktop::data_transfer_detail::createEmulateSequencesCheck(lengthPolicyCard);
    structRow->addWidget(emulateSequencesCheck_);
    structRow->addStretch();

    lpOuter->addLayout(lpRow);
    lpOuter->addLayout(structRow);
    layout->addWidget(lengthPolicyCard);

    // 2. Main Splitter: Object Tree (Left) + Object Grid & Recordset Slicing (Right)
    auto *splitter = new QSplitter(Qt::Horizontal, page);
    splitter->setChildrenCollapsible(false);

    auto *treeCard = new QFrame(splitter);
    quesail::ui::styleCardPanel(treeCard);
    auto *treeLayout = new QVBoxLayout(treeCard);
    treeLayout->setContentsMargins(6, 6, 6, 6);
    objectTree_ = new QTreeWidget(treeCard);
    objectTree_->setObjectName(QStringLiteral("transferObjectTree"));
    objectTree_->setHeaderLabel(QStringLiteral("对象分组导航"));
    objectTree_->setMinimumWidth(190);
    treeLayout->addWidget(objectTree_, 1);

    auto *rightPane = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(8);

    auto *tableCard = new QFrame(rightPane);
    quesail::ui::styleCardPanel(tableCard);
    auto *tableLayout = new QVBoxLayout(tableCard);
    tableLayout->setContentsMargins(8, 8, 8, 8);
    objectModel_ = new ObjectPlanModel(false, this);
    objectTableView_ = new QTableView(tableCard);
    objectTableView_->setObjectName(QStringLiteral("transferObjectTable"));
    objectTableView_->setModel(objectModel_);
    objectTableView_->setAlternatingRowColors(true);
    objectTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    objectTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    objectTableView_->verticalHeader()->setVisible(false);
    objectTableView_->horizontalHeader()->setStretchLastSection(true);
    tableLayout->addWidget(objectTableView_, 1);
    rightLayout->addWidget(tableCard, 1);

    // Table Filter & Big-Table Recordset Slicing Card
    auto *sliceCard = new QFrame(rightPane);
    quesail::ui::styleCardPanel(sliceCard);
    auto *sliceLayout = new QGridLayout(sliceCard);
    sliceLayout->setContentsMargins(10, 8, 10, 8);
    sliceLayout->setHorizontalSpacing(8);
    sliceLayout->setVerticalSpacing(6);

    tableWhereInput_ = new quesail::ui::TextInput(sliceCard);
    tableWhereInput_->setObjectName(QStringLiteral("transferTableWhere"));
    tableWhereInput_->setPlaceholderText(QStringLiteral("可选 WHERE 条件，例如 status = 1"));

    splitColumnInput_ = new quesail::ui::TextInput(sliceCard);
    splitColumnInput_->setObjectName(QStringLiteral("transferSplitColumn"));
    splitColumnInput_->setPlaceholderText(QStringLiteral("分片列，例如 id"));

    splitStartInput_ = new quesail::ui::TextInput(sliceCard);
    splitStartInput_->setObjectName(QStringLiteral("transferSplitStart"));
    splitStartInput_->setPlaceholderText(QStringLiteral("起始值"));

    splitEndInput_ = new quesail::ui::TextInput(sliceCard);
    splitEndInput_->setObjectName(QStringLiteral("transferSplitEnd"));
    splitEndInput_->setPlaceholderText(QStringLiteral("结束值"));

    splitChunksInput_ = new quesail::ui::NumberInput(sliceCard);
    splitChunksInput_->setObjectName(QStringLiteral("transferSplitChunks"));
    splitChunksInput_->setRange(1, 256);
    splitChunksInput_->setValue(1);
    splitChunksInput_->setSuffix(QStringLiteral(" 片"));

    applyTableFilterButton_ = new quesail::ui::Button(QStringLiteral("应用过滤与分片"),
                                                      QStringLiteral("transferApplyTableFilter"),
                                                      quesail::ui::QuickActionIcon::Filter,
                                                      sliceCard);

    sliceLayout->addWidget(new QLabel(QStringLiteral("记录过滤 WHERE"), sliceCard), 0, 0);
    sliceLayout->addWidget(tableWhereInput_, 0, 1, 1, 5);
    sliceLayout->addWidget(applyTableFilterButton_, 0, 6);

    sliceLayout->addWidget(new QLabel(QStringLiteral("大表分片列"), sliceCard), 1, 0);
    sliceLayout->addWidget(splitColumnInput_, 1, 1);
    sliceLayout->addWidget(new QLabel(QStringLiteral("范围"), sliceCard), 1, 2);
    sliceLayout->addWidget(splitStartInput_, 1, 3);
    sliceLayout->addWidget(splitEndInput_, 1, 4);
    sliceLayout->addWidget(splitChunksInput_, 1, 5);
    sliceLayout->setColumnStretch(1, 1);
    sliceLayout->setColumnStretch(3, 1);
    sliceLayout->setColumnStretch(4, 1);

    rightLayout->addWidget(sliceCard);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 4);
    layout->addWidget(splitter, 1);

    // 3. Bottom Summary & Navigation Bar
    auto *bottomRow = new QHBoxLayout;
    bottomRow->setSpacing(8);
    page2SelectedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("已选 0 个对象"), QStringLiteral("neutral"), page);
    page2SizeBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("预计数据量：0 B"), QStringLiteral("neutral"), page);
    page2EstimateBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("预估耗时：待评估"), QStringLiteral("neutral"), page);

    auto *backBtn = new quesail::ui::Button(QStringLiteral("上一步"), QStringLiteral("transferPage2Back"),
                                            quesail::ui::QuickActionIcon::Previous, page);
    toPreviewButton_ = new quesail::ui::PushButton(QStringLiteral("下一步：SQL 预览与 AI"), page);
    toPreviewButton_->setObjectName(QStringLiteral("transferToPreview"));
    toPreviewButton_->setProperty("primary", true);

    bottomRow->addWidget(page2SelectedBadge_);
    bottomRow->addWidget(page2SizeBadge_);
    bottomRow->addWidget(page2EstimateBadge_);
    bottomRow->addStretch();
    bottomRow->addWidget(backBtn);
    bottomRow->addWidget(toPreviewButton_);
    layout->addLayout(bottomRow);

    pageStack_->addWidget(page);

    // Signals for Page 2
    connect(selectionModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { onSelectionModeChanged(); });
    connect(objectConflictSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { onConflictPolicyChanged(); });
    connect(dataConflictSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { onConflictPolicyChanged(); });
    quesail::ui::bindViewSearchHighlight(objectTableView_, objectSearchInput_, false);
    connect(objectSearchBox, &quesail::ui::ObjectFilterBox::filterChanged, this, [this] { applyObjectFilters(); });
    connect(objectTree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item, int) {
        onObjectTreeClicked(item);
    });
    connect(planObjectsButton_, &QToolButton::clicked, this, [this] { planObjectsAsync(false); });
    connect(selectAllButton_, &QToolButton::clicked, this, [this] { selectAllVisibleObjects(true); });
    connect(deselectAllButton_, &QToolButton::clicked, this, [this] { selectAllVisibleObjects(false); });
    connect(objectModel_, &QAbstractItemModel::dataChanged, this, [this] {
        updatePage2SummaryBadges();
        updateActionStates();
    });
    connect(objectTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onSelectedObjectChanged(); });
    connect(applyTableFilterButton_, &QToolButton::clicked, this, &DataTransferPane::applySelectedTableFilterConfig);
    connect(identifierCaseSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyLengthPolicyToPlan(); });
    connect(caseSensitiveCheck_, &QCheckBox::toggled,
            this, [this](bool) { applyLengthPolicyToPlan(); });
    connect(emulateSequencesCheck_, &QCheckBox::toggled, this, [this](bool) { applyLengthPolicyToPlan(); });
    connect(applyLengthPolicyButton_, &QToolButton::clicked, this, &DataTransferPane::applyLengthPolicyToPlan);
    connect(backBtn, &QToolButton::clicked, this, [this] { setCurrentPageIndex(PageConnectAssess); });
    connect(toPreviewButton_, &QPushButton::clicked, this, [this] {
        if (currentPlan_.objects.isEmpty()) {
            planObjectsAsync(true);
            return;
        }
        setCurrentPageIndex(PageSqlPreviewAi);
    });
}

void DataTransferPane::buildPageSqlPreviewAi() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageSqlPreviewAi"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    auto *mainSplitter = new QSplitter(Qt::Horizontal, page);
    mainSplitter->setChildrenCollapsible(false);

    // Left object list
    auto *leftCard = new QFrame(mainSplitter);
    quesail::ui::styleCardPanel(leftCard);
    auto *leftLayout = new QVBoxLayout(leftCard);
    leftLayout->setContentsMargins(8, 8, 8, 8);
    leftLayout->setSpacing(6);

    previewFilterSelect_ = new quesail::ui::Select(leftCard);
    previewFilterSelect_->setObjectName(QStringLiteral("transferPreviewFilter"));
    previewFilterSelect_->addItem(QStringLiteral("全部已选对象"), QStringLiteral(""));
    previewFilterSelect_->addItem(QStringLiteral("1. 序列与自定义类型"), QStringLiteral("stage1"));
    previewFilterSelect_->addItem(QStringLiteral("2. 基础表结构与主键"), QStringLiteral("stage2"));
    previewFilterSelect_->addItem(QStringLiteral("3. 表数据批量迁移"), QStringLiteral("stage3"));
    previewFilterSelect_->addItem(QStringLiteral("4. 外键约束与二级索引"), QStringLiteral("stage4"));
    previewFilterSelect_->addItem(QStringLiteral("5. 视图与物化视图"), QStringLiteral("stage5"));
    previewFilterSelect_->addItem(QStringLiteral("6. 函数、存储过程与程序包"), QStringLiteral("stage6"));
    previewFilterSelect_->addItem(QStringLiteral("7. 触发器与 DBLink"), QStringLiteral("stage7"));
    previewFilterSelect_->addItem(QStringLiteral("警告或需人工处理"), QStringLiteral("attention"));

    previewObjectModel_ = new ObjectPlanModel(true, this);
    previewObjectListView_ = new QTableView(leftCard);
    previewObjectListView_->setObjectName(QStringLiteral("transferPreviewObjectList"));
    previewObjectListView_->setModel(previewObjectModel_);
    previewObjectListView_->setAlternatingRowColors(true);
    previewObjectListView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    previewObjectListView_->setSelectionMode(QAbstractItemView::SingleSelection);
    previewObjectListView_->verticalHeader()->setVisible(false);
    previewObjectListView_->horizontalHeader()->setStretchLastSection(true);
    previewObjectListView_->setMinimumWidth(220);

    leftLayout->addWidget(previewFilterSelect_);
    leftLayout->addWidget(previewObjectListView_, 1);

    // Right preview + AI panel
    auto *rightPane = new QWidget(mainSplitter);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(6);

    auto *toolbarCard = new QFrame(rightPane);
    quesail::ui::styleCardPanel(toolbarCard);
    auto *tbCardLayout = new QHBoxLayout(toolbarCard);
    tbCardLayout->setContentsMargins(6, 4, 6, 4);
    tbCardLayout->setSpacing(0);
    auto *tbStrip = new quesail::ui::OverflowStrip(toolbarCard);
    tbStrip->setObjectName(QStringLiteral("transferPreviewToolbarStrip"));
    auto *tbLayout = tbStrip->row();
    tbLayout->setSpacing(6);

    previewDialectBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("方言待定"), QStringLiteral("neutral"), tbStrip);
    previewStatusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未选择对象"), QStringLiteral("neutral"), tbStrip);
    saveDdlEditButton_ = new quesail::ui::Button(QStringLiteral("保存 DDL 修改"), QStringLiteral("transferSaveDdlEdit"),
                                                 quesail::ui::QuickActionIcon::Save, tbStrip);
    applyDegradedButton_ = new quesail::ui::Button(QStringLiteral("采用降级方案"), QStringLiteral("transferApplyDegraded"),
                                                   quesail::ui::QuickActionIcon::Check, tbStrip);
    applyDegradedButton_->hide();
    revertDdlButton_ = new quesail::ui::Button(QStringLiteral("还原自动转换"), QStringLiteral("transferRevertDdl"),
                                               quesail::ui::QuickActionIcon::Undo, toolbarCard);
    copyDdlButton_ = new quesail::ui::Button(QStringLiteral("复制目标 DDL"), QStringLiteral("transferCopyDdl"),
                                             quesail::ui::QuickActionIcon::Copy, toolbarCard);
    copyPreviewDiagnosticButton_ = new quesail::ui::Button(QStringLiteral("复制完整诊断"), QStringLiteral("transferCopyPreviewDiagnostic"),
                                                           quesail::ui::QuickActionIcon::Copy, toolbarCard);
    aiSuggestButton_ = new quesail::ui::Button(QStringLiteral("获取 AI 建议"), QStringLiteral("transferAiSuggest"),
                                               quesail::ui::QuickActionIcon::Repair, toolbarCard);
    adversarialRefineButton_ = new quesail::ui::Button(QStringLiteral("AI 对抗精修"), QStringLiteral("transferAdversarialRefineBtn"),
                                                       quesail::ui::QuickActionIcon::Repair, toolbarCard);
    aiPreConvertButton_ = new quesail::ui::Button(QStringLiteral("AI 预转换需人工对象"), QStringLiteral("transferAiPreConvertBtn"),
                                                  quesail::ui::QuickActionIcon::Repair, toolbarCard);
    testCompileButton_ = new quesail::ui::Button(QStringLiteral("在目标库执行测试"), QStringLiteral("transferTestCompile"),
                                                 quesail::ui::QuickActionIcon::Run, tbStrip);
    previewAiToolsButton_ = new quesail::ui::Button(QStringLiteral("AI 工具"), QStringLiteral("transferPreviewAiToolsBtn"),
                                                    quesail::ui::QuickActionIcon::Repair, tbStrip);
    attachDelegateToolMenu(previewAiToolsButton_, {aiSuggestButton_, adversarialRefineButton_, aiPreConvertButton_});
    previewMoreToolsButton_ = new quesail::ui::Button(QStringLiteral("工具"), QStringLiteral("transferPreviewMoreToolsBtn"),
                                                      quesail::ui::QuickActionIcon::Settings, tbStrip);
    attachDelegateToolMenu(previewMoreToolsButton_, {revertDdlButton_, copyDdlButton_, copyPreviewDiagnosticButton_});
    toggleAiPanelButton_ = new quesail::ui::Button(QStringLiteral("展开 AI 面板"), QStringLiteral("transferToggleAiPanel"),
                                                   quesail::ui::QuickActionIcon::Fold, tbStrip);

    tbLayout->addWidget(previewDialectBadge_); tbLayout->addWidget(previewStatusBadge_); tbLayout->addSpacing(6);
    tbLayout->addWidget(saveDdlEditButton_); tbLayout->addWidget(applyDegradedButton_); tbLayout->addWidget(testCompileButton_);
    tbLayout->addWidget(previewAiToolsButton_); tbLayout->addWidget(previewMoreToolsButton_); tbLayout->addWidget(toggleAiPanelButton_);
    tbStrip->complete({saveDdlEditButton_, testCompileButton_, previewAiToolsButton_, previewMoreToolsButton_, toggleAiPanelButton_});
    tbLayout->addStretch(1);
    tbCardLayout->addWidget(tbStrip);
    rightLayout->addWidget(toolbarCard);

    previewNotesView_ = new QPlainTextEdit(rightPane);
    previewNotesView_->setObjectName(QStringLiteral("transferPreviewNotesView"));
    previewNotesView_->setReadOnly(true);
    previewNotesView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    previewNotesView_->setMaximumHeight(58);
    previewNotesView_->setFrameShape(QFrame::StyledPanel);
    previewNotesView_->hide();
    rightLayout->addWidget(previewNotesView_);

    auto *rightVSplitter = new QSplitter(Qt::Vertical, rightPane);
    rightVSplitter->setChildrenCollapsible(false);

    auto *tabsCard = new QFrame(rightVSplitter);
    quesail::ui::styleCardPanel(tabsCard);
    auto *tabsLayout = new QVBoxLayout(tabsCard);
    tabsLayout->setContentsMargins(6, 6, 6, 6);
    previewRightTabs_ = new QTabWidget(tabsCard);
    previewRightTabs_->setObjectName(QStringLiteral("transferPreviewTabs"));

    // Tab 0: Dual SqlEditor DDL Diff
    auto *diffTab = new QWidget(previewRightTabs_);
    auto *diffLayout = new QHBoxLayout(diffTab);
    diffLayout->setContentsMargins(0, 4, 0, 0);
    auto *diffSplitter = new QSplitter(Qt::Horizontal, diffTab);
    diffSplitter->setChildrenCollapsible(false);

    auto *srcDdlBox = new QWidget(diffSplitter);
    auto *srcDdlLayout = new QVBoxLayout(srcDdlBox);
    srcDdlLayout->setContentsMargins(0, 0, 4, 0);
    srcDdlLayout->setSpacing(4);
    auto *srcHeader = new QLabel(QStringLiteral("源库 DDL (只读)"), srcDdlBox);
    srcHeader->setStyleSheet(QStringLiteral("font-weight:600;"));
    sourceDdlEditor_ = new SqlEditor(srcDdlBox, this);
    sourceDdlEditor_->setObjectName(QStringLiteral("transferSourceDdlEditor"));
    sourceDdlEditor_->setReadOnly(true);
    sourceDdlEditor_->setSqlToolsEnabled(false, false);
    srcDdlLayout->addWidget(srcHeader);
    srcDdlLayout->addWidget(sourceDdlEditor_, 1);

    auto *dstDdlBox = new QWidget(diffSplitter);
    auto *dstDdlLayout = new QVBoxLayout(dstDdlBox);
    dstDdlLayout->setContentsMargins(4, 0, 0, 0);
    dstDdlLayout->setSpacing(4);
    auto *dstHeader = new QLabel(QStringLiteral("目标库 DDL (可在线编辑)"), dstDdlBox);
    dstHeader->setStyleSheet(QStringLiteral("font-weight:600;"));
    targetDdlEditor_ = new SqlEditor(dstDdlBox, this);
    targetDdlEditor_->setObjectName(QStringLiteral("transferTargetDdlEditor"));
    targetDdlEditor_->setReadOnly(false);
    targetDdlEditor_->setSqlToolsEnabled(false, false);
    dstDdlLayout->addWidget(dstHeader);
    dstDdlLayout->addWidget(targetDdlEditor_, 1);

    diffSplitter->setStretchFactor(0, 1);
    diffSplitter->setStretchFactor(1, 1);
    diffLayout->addWidget(diffSplitter, 1);
    previewRightTabs_->addTab(diffTab, QStringLiteral("DDL 差异对比"));

    // Tab 1: Data SELECT / INSERT Preview
    auto *sqlTab = new QWidget(previewRightTabs_);
    auto *sqlLayout = new QVBoxLayout(sqlTab);
    sqlLayout->setContentsMargins(0, 4, 0, 0);
    auto *sqlSplitter = new QSplitter(Qt::Vertical, sqlTab);

    auto *selBox = new QWidget(sqlSplitter);
    auto *selLayout = new QVBoxLayout(selBox);
    selLayout->setContentsMargins(0, 0, 0, 4);
    selLayout->setSpacing(4);
    selLayout->addWidget(new QLabel(QStringLiteral("源库抽取 SELECT SQL"), selBox));
    previewSelectEditor_ = new SqlEditor(selBox, this);
    previewSelectEditor_->setObjectName(QStringLiteral("transferPreviewSelectEditor"));
    previewSelectEditor_->setReadOnly(true);
    previewSelectEditor_->setSqlToolsEnabled(false, false);
    selLayout->addWidget(previewSelectEditor_, 1);

    auto *insBox = new QWidget(sqlSplitter);
    auto *insLayout = new QVBoxLayout(insBox);
    insLayout->setContentsMargins(0, 4, 0, 0);
    insLayout->setSpacing(4);
    insLayout->addWidget(new QLabel(QStringLiteral("目标库写入 INSERT / UPSERT SQL"), insBox));
    previewInsertEditor_ = new SqlEditor(insBox, this);
    previewInsertEditor_->setObjectName(QStringLiteral("transferPreviewInsertEditor"));
    previewInsertEditor_->setReadOnly(true);
    previewInsertEditor_->setSqlToolsEnabled(false, false);
    insLayout->addWidget(previewInsertEditor_, 1);

    sqlLayout->addWidget(sqlSplitter, 1);
    previewRightTabs_->addTab(sqlTab, QStringLiteral("数据 SQL 预览"));

    // Tab 2: Column Mapping
    auto *mappingTab = new QWidget(previewRightTabs_);
    auto *mappingLayout = new QVBoxLayout(mappingTab);
    mappingLayout->setContentsMargins(0, 6, 0, 0);
    mappingLayout->setSpacing(6);

    auto *mappingSearchInput = new quesail::ui::TextInput(mappingTab);
    mappingSearchInput->setObjectName(QStringLiteral("transferMappingSearchInput"));
    mappingSearchInput->setPlaceholderText(QStringLiteral("按源字段名、目标字段名或类型筛选"));
    mappingSearchInput->setClearButtonEnabled(true);
    mappingLayout->addWidget(mappingSearchInput);

    mappingModel_ = new ColumnMappingModel(this);
    auto *mappingProxy = new QSortFilterProxyModel(this);
    mappingProxy->setSourceModel(mappingModel_);
    mappingProxy->setFilterKeyColumn(-1);
    mappingProxy->setFilterCaseSensitivity(Qt::CaseInsensitive);

    mappingTableView_ = new QTableView(mappingTab);
    mappingTableView_->setObjectName(QStringLiteral("transferMappingTable"));
    mappingTableView_->setModel(mappingProxy);
    mappingTableView_->setAlternatingRowColors(true);
    mappingTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    mappingTableView_->verticalHeader()->setVisible(false);
    mappingTableView_->horizontalHeader()->setStretchLastSection(true);
    mappingLayout->addWidget(mappingTableView_, 1);
    previewRightTabs_->addTab(mappingTab, QStringLiteral("字段类型映射"));

    connect(mappingSearchInput, &QLineEdit::textChanged, mappingProxy, &QSortFilterProxyModel::setFilterFixedString);

    // Tab 3: S4/S6 Split DDL Preview
    splitDdlEditor_ = new SqlEditor(previewRightTabs_, this);
    splitDdlEditor_->setObjectName(QStringLiteral("transferSplitDdlEditor"));
    splitDdlEditor_->setReadOnly(true);
    splitDdlEditor_->setSqlToolsEnabled(false, false);
    previewRightTabs_->addTab(splitDdlEditor_, QStringLiteral("S4/S6 拆分 DDL"));

    tabsLayout->addWidget(previewRightTabs_, 1);

    // Collapsible AI Panel
    aiPanel_ = new QFrame(rightVSplitter);
    aiPanel_->setObjectName(QStringLiteral("transferAiPanel"));
    quesail::ui::styleCardPanel(aiPanel_);
    auto *aiLayout = new QVBoxLayout(aiPanel_);
    aiLayout->setContentsMargins(10, 8, 10, 8);
    aiLayout->setSpacing(6);

    auto *aiHeader = new QHBoxLayout;
    aiHeader->setSpacing(8);
    auto *aiTitle = new QLabel(QStringLiteral("AI 方言转换与编译自修复"), aiPanel_);
    aiTitle->setStyleSheet(QStringLiteral("font-weight:600;"));
    aiConfidenceBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("置信度：-"), QStringLiteral("neutral"), aiPanel_);
    aiConfidenceBadge_->setObjectName(QStringLiteral("transferAiConfidenceBadge"));
    aiAutoRetryCheck_ = new quesail::ui::CheckBox(QStringLiteral("编译失败自动 AI 修复"), aiPanel_);
    aiAutoRetryCheck_->setObjectName(QStringLiteral("transferAiAutoRetry"));
    aiAutoRetryCheck_->setChecked(true);
    aiMaxRoundsInput_ = new quesail::ui::NumberInput(aiPanel_);
    aiMaxRoundsInput_->setObjectName(QStringLiteral("transferAiMaxRounds"));
    aiMaxRoundsInput_->setRange(1, 5);
    aiMaxRoundsInput_->setValue(2);
    aiMaxRoundsInput_->setSuffix(QStringLiteral(" 轮"));

    applyAiChangesButton_ = new quesail::ui::Button(QStringLiteral("应用勾选变更"), QStringLiteral("transferApplyAiChanges"),
                                                    quesail::ui::QuickActionIcon::Check, aiPanel_);
    copyAiSqlButton_ = new quesail::ui::Button(QStringLiteral("复制 AI SQL"), QStringLiteral("transferCopyAiSql"),
                                               quesail::ui::QuickActionIcon::Copy, aiPanel_);
    exportAiSqlButton_ = new quesail::ui::Button(QStringLiteral("导出 AI SQL"), QStringLiteral("transferExportAiSql"),
                                                 quesail::ui::QuickActionIcon::Export, aiPanel_);

    aiHeader->addWidget(aiTitle);
    aiHeader->addWidget(aiConfidenceBadge_);
    aiHeader->addWidget(aiAutoRetryCheck_);
    aiHeader->addWidget(aiMaxRoundsInput_);
    aiHeader->addStretch();
    aiHeader->addWidget(applyAiChangesButton_);
    aiHeader->addWidget(copyAiSqlButton_);
    aiHeader->addWidget(exportAiSqlButton_);
    aiLayout->addLayout(aiHeader);

    aiRisksLabel_ = new QLabel(defaultAiRisksPrompt(), aiPanel_);
    aiRisksLabel_->setObjectName(QStringLiteral("transferAiRisksLabel"));
    aiRisksLabel_->setWordWrap(true);
    aiLayout->addWidget(aiRisksLabel_);

    aiChangesModel_ = new AiChangesModel(this);
    aiChangesModel_->setChanges(&currentAiSuggestion_.changes);
    aiChangesTableView_ = new QTableView(aiPanel_);
    aiChangesTableView_->setObjectName(QStringLiteral("transferAiChangesTable"));
    aiChangesTableView_->setModel(aiChangesModel_);
    aiChangesTableView_->setAlternatingRowColors(true);
    aiChangesTableView_->verticalHeader()->setVisible(false);
    aiChangesTableView_->horizontalHeader()->setStretchLastSection(true);
    aiChangesTableView_->setMinimumHeight(100);
    aiLayout->addWidget(aiChangesTableView_, 1);
    aiPanel_->hide();

    rightVSplitter->setStretchFactor(0, 3);
    rightVSplitter->setStretchFactor(1, 2);
    rightLayout->addWidget(rightVSplitter, 1);

    mainSplitter->setStretchFactor(0, 1);
    mainSplitter->setStretchFactor(1, 3);
    layout->addWidget(mainSplitter, 1);

    // Bottom Bar
    auto *bottomRow = new QHBoxLayout;
    bottomRow->setSpacing(8);
    auto *backBtn = new quesail::ui::Button(QStringLiteral("上一步"), QStringLiteral("transferPage3Back"),
                                            quesail::ui::QuickActionIcon::Previous, page);
    exportAllSqlButton_ = new quesail::ui::Button(QStringLiteral("导出全部 SQL 脚本"), QStringLiteral("transferExportAllSql"),
                                                  quesail::ui::QuickActionIcon::Export, page);
    toExecuteButton_ = new quesail::ui::PushButton(QStringLiteral("下一步：执行迁移"), page);
    toExecuteButton_->setObjectName(QStringLiteral("transferToExecute"));
    toExecuteButton_->setProperty("primary", true);

    bottomRow->addWidget(backBtn);
    bottomRow->addStretch();
    bottomRow->addWidget(exportAllSqlButton_);
    bottomRow->addWidget(toExecuteButton_);
    layout->addLayout(bottomRow);

    pageStack_->addWidget(page);

    // Signals for Page 3
    connect(previewFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { refreshPreviewObjectList(); });
    connect(previewObjectListView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &current, const QModelIndex &) {
        activePreviewObjectKey_ = current.isValid()
                                      ? previewObjectModel_->entryKeyAtVisibleRow(current.row())
                                      : QString{};
        refreshSqlAndDiffPreview();
        updateActionStates();
    });
    connect(targetDdlEditor_, &QPlainTextEdit::textChanged, this, &DataTransferPane::onTargetDdlEdited);
    connect(mappingModel_, &QAbstractItemModel::dataChanged, this, [this] {
        refreshSqlAndDiffPreview();
    });
    connect(saveDdlEditButton_, &QToolButton::clicked, this, &DataTransferPane::saveManualDdlEdit);
    connect(applyDegradedButton_, &QToolButton::clicked, this, &DataTransferPane::applyDegradedPlan);
    connect(revertDdlButton_, &QToolButton::clicked, this, &DataTransferPane::revertDdlEdit);
    connect(copyDdlButton_, &QToolButton::clicked, this, &DataTransferPane::copyTargetDdl);
    connect(copyPreviewDiagnosticButton_, &QToolButton::clicked, this, &DataTransferPane::copyPreviewDiagnosticBundle);
    connect(aiSuggestButton_, &QToolButton::clicked, this, [this] {
        requestAiSuggestion(false, {}, {}, 0);
    });
    connect(adversarialRefineButton_, &QToolButton::clicked, this, &DataTransferPane::runAdversarialRefineForActiveObjectAsync);
    connect(aiPreConvertButton_, &QToolButton::clicked, this, &DataTransferPane::runAiPreConvertManualObjectsAsync);
    connect(testCompileButton_, &QToolButton::clicked, this, [this] {
        testExecuteTargetObjectDdl();
    });
    connect(toggleAiPanelButton_, &QToolButton::clicked, this, [this] {
        if (!isAiAssistEnabled()) return;
        const bool show = !aiPanel_->isVisible();
        aiPanel_->setVisible(show);
        toggleAiPanelButton_->setText(show ? QStringLiteral("折叠 AI 面板") : QStringLiteral("展开 AI 面板"));
    });
    connect(applyAiChangesButton_, &QToolButton::clicked, this, &DataTransferPane::applyAcceptedAiChanges);
    connect(copyAiSqlButton_, &QToolButton::clicked, this, &DataTransferPane::copyAiSuggestionSql);
    connect(exportAiSqlButton_, &QToolButton::clicked, this, &DataTransferPane::exportAiSuggestionSql);
    connect(exportAllSqlButton_, &QToolButton::clicked, this, &DataTransferPane::exportAllObjectsSql);
    connect(backBtn, &QToolButton::clicked, this, [this] { setCurrentPageIndex(PageObjectsPolicy); });
    connect(toExecuteButton_, &QPushButton::clicked, this, [this] { setCurrentPageIndex(PageExecutionMonitor); });
}

void DataTransferPane::buildPageExecutionMonitor() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageExecution"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 1. Execution & Throttling Options Card
    auto *optsCard = new QFrame(page);
    quesail::ui::styleCardPanel(optsCard);
    auto *optsGrid = new QGridLayout(optsCard);
    optsGrid->setContentsMargins(12, 10, 12, 10);
    optsGrid->setHorizontalSpacing(12);
    optsGrid->setVerticalSpacing(8);

    batchSizeInput_ = new quesail::ui::NumberInput(optsCard);
    batchSizeInput_->setObjectName(QStringLiteral("transferBatchSize"));
    batchSizeInput_->setRange(100, 50000);
    batchSizeInput_->setSingleStep(500);
    batchSizeInput_->setValue(5000);
    batchSizeInput_->setSuffix(QStringLiteral(" 行/批"));

    chunkTxCheck_ = new quesail::ui::CheckBox(QStringLiteral("每批次独立事务"), optsCard);
    chunkTxCheck_->setObjectName(QStringLiteral("transferChunkTx"));
    chunkTxCheck_->setChecked(true);

    continueOnErrorCheck_ = new quesail::ui::CheckBox(QStringLiteral("单对象失败时继续其余迁移"), optsCard);
    continueOnErrorCheck_->setObjectName(QStringLiteral("transferContinueOnError"));
    continueOnErrorCheck_->setChecked(true);

    rateRowsInput_ = new quesail::ui::NumberInput(optsCard);
    rateRowsInput_->setObjectName(QStringLiteral("transferRateRows"));
    rateRowsInput_->setRange(0, 1000000);
    rateRowsInput_->setSingleStep(1000);
    rateRowsInput_->setValue(0);
    rateRowsInput_->setSpecialValueText(QStringLiteral("不限速"));
    rateRowsInput_->setSuffix(QStringLiteral(" 行/秒"));

    rateMbInput_ = new quesail::ui::NumberInput(optsCard);
    rateMbInput_->setObjectName(QStringLiteral("transferRateMb"));
    rateMbInput_->setRange(0, 2048);
    rateMbInput_->setValue(0);
    rateMbInput_->setSpecialValueText(QStringLiteral("不限速"));
    rateMbInput_->setSuffix(QStringLiteral(" MB/秒"));

    sampleVerifyRowsInput_ = new quesail::ui::NumberInput(optsCard);
    sampleVerifyRowsInput_->setObjectName(QStringLiteral("transferSampleVerifyRows"));
    sampleVerifyRowsInput_->setRange(0, 500);
    sampleVerifyRowsInput_->setValue(20);
    sampleVerifyRowsInput_->setSuffix(QStringLiteral(" 行/表"));

    workerThreadsInput_ = new quesail::ui::NumberInput(optsCard);
    workerThreadsInput_->setObjectName(QStringLiteral("transferWorkerThreads"));
    workerThreadsInput_->setRange(1, 16);
    workerThreadsInput_->setValue(4);
    workerThreadsInput_->setSuffix(QStringLiteral(" 线程"));

    webhookUrlInput_ = new quesail::ui::TextInput(optsCard);
    webhookUrlInput_->setObjectName(QStringLiteral("transferWebhookUrl"));
    webhookUrlInput_->setPlaceholderText(QStringLiteral("可选 Webhook URL (http/https)"));
    webhookUrlInput_->setClearButtonEnabled(true);

    notifyCompleteCheck_ = new quesail::ui::CheckBox(QStringLiteral("完成时通知"), optsCard);
    notifyCompleteCheck_->setObjectName(QStringLiteral("transferNotifyComplete"));
    notifyFailureCheck_ = new quesail::ui::CheckBox(QStringLiteral("失败时通知"), optsCard);
    notifyFailureCheck_->setObjectName(QStringLiteral("transferNotifyFailure"));
    notifyPauseCheck_ = new quesail::ui::CheckBox(QStringLiteral("暂停时通知"), optsCard);
    notifyPauseCheck_->setObjectName(QStringLiteral("transferNotifyPause"));

    optsGrid->addWidget(new QLabel(QStringLiteral("批量大小"), optsCard), 0, 0);
    optsGrid->addWidget(batchSizeInput_, 0, 1);
    optsGrid->addWidget(new QLabel(QStringLiteral("行速率限制"), optsCard), 0, 2);
    optsGrid->addWidget(rateRowsInput_, 0, 3);
    optsGrid->addWidget(new QLabel(QStringLiteral("带宽限制"), optsCard), 0, 4);
    optsGrid->addWidget(rateMbInput_, 0, 5);
    optsGrid->addWidget(new QLabel(QStringLiteral("并行线程数"), optsCard), 0, 6);
    optsGrid->addWidget(workerThreadsInput_, 0, 7);

    optsGrid->addWidget(new QLabel(QStringLiteral("抽样校验"), optsCard), 1, 0);
    optsGrid->addWidget(sampleVerifyRowsInput_, 1, 1);
    optsGrid->addWidget(chunkTxCheck_, 1, 2, 1, 3);
    optsGrid->addWidget(continueOnErrorCheck_, 1, 5, 1, 3);

    optsGrid->addWidget(new QLabel(QStringLiteral("Webhook 通知"), optsCard), 2, 0);
    optsGrid->addWidget(webhookUrlInput_, 2, 1, 1, 4);
    auto *notifyChecksRow = new QHBoxLayout;
    notifyChecksRow->setContentsMargins(0, 0, 0, 0);
    notifyChecksRow->setSpacing(8);
    notifyChecksRow->addWidget(notifyCompleteCheck_);
    notifyChecksRow->addWidget(notifyFailureCheck_);
    notifyChecksRow->addWidget(notifyPauseCheck_);
    notifyChecksRow->addStretch();
    optsGrid->addLayout(notifyChecksRow, 2, 5, 1, 3);
    layout->addWidget(optsCard);

    // 2. Progress & KPI Card
    auto *progCard = new QFrame(page);
    quesail::ui::styleCardPanel(progCard);
    auto *progLayout = new QGridLayout(progCard);
    progLayout->setContentsMargins(12, 10, 12, 10);
    progLayout->setHorizontalSpacing(10);
    progLayout->setVerticalSpacing(6);

    auto makeProgress = [&](const QString &name) {
        auto *bar = new QProgressBar(progCard);
        bar->setObjectName(name);
        bar->setRange(0, 100);
        bar->setValue(0);
        bar->setTextVisible(true);
        return bar;
    };

    auto *stepMetaRow = new QHBoxLayout;
    stepMetaRow->setSpacing(12);
    currentStepLabel_ = new QLabel(QStringLiteral("当前步骤：就绪"), progCard);
    currentStepLabel_->setObjectName(QStringLiteral("transferCurrentStepLabel"));
    currentStepLabel_->setStyleSheet(QStringLiteral("font-weight:600;"));
    kpiActiveThreadsLabel_ = new QLabel(QStringLiteral("活跃线程：0"), progCard);
    kpiActiveThreadsLabel_->setObjectName(QStringLiteral("transferKpiActiveThreads"));
    kpiElapsedEtaLabel_ = new QLabel(QStringLiteral("已耗时：0 ms / 预计剩余：未知"), progCard);
    kpiElapsedEtaLabel_->setObjectName(QStringLiteral("transferKpiElapsedEta"));
    stepMetaRow->addWidget(currentStepLabel_);
    stepMetaRow->addWidget(kpiActiveThreadsLabel_);
    stepMetaRow->addStretch();
    stepMetaRow->addWidget(kpiElapsedEtaLabel_);

    totalProgressBar_ = makeProgress(QStringLiteral("transferTotalProgress"));
    s4ProgressBar_ = makeProgress(QStringLiteral("transferS4Progress"));
    s5ProgressBar_ = makeProgress(QStringLiteral("transferS5Progress"));
    s6ProgressBar_ = makeProgress(QStringLiteral("transferS6Progress"));
    tableProgressBar_ = makeProgress(QStringLiteral("transferTableProgress"));
    viewProgressBar_ = makeProgress(QStringLiteral("transferViewProgress"));
    routineProgressBar_ = makeProgress(QStringLiteral("transferRoutineProgress"));
    otherProgressBar_ = makeProgress(QStringLiteral("transferOtherProgress"));

    progLayout->addLayout(stepMetaRow, 0, 0, 1, 2);

    auto addProgressRow = [&](int rowIdx, const QString &labelText, QProgressBar *bar) {
        auto *lbl = new QLabel(labelText, progCard);
        lbl->setMinimumWidth(145);
        progLayout->addWidget(lbl, rowIdx, 0);
        progLayout->addWidget(bar, rowIdx, 1);
    };
    addProgressRow(1, QStringLiteral("加权总进度"), totalProgressBar_);
    addProgressRow(2, QStringLiteral("S4 结构创建"), s4ProgressBar_);
    addProgressRow(3, QStringLiteral("S5 数据迁移"), s5ProgressBar_);
    addProgressRow(4, QStringLiteral("S6 索引 / 约束 / 外键"), s6ProgressBar_);
    addProgressRow(5, QStringLiteral("表与数据"), tableProgressBar_);
    addProgressRow(6, QStringLiteral("视图 / 物化视图"), viewProgressBar_);
    addProgressRow(7, QStringLiteral("函数 / 过程 / 触发器"), routineProgressBar_);
    addProgressRow(8, QStringLiteral("序列 / 类型 / 其他"), otherProgressBar_);
    progLayout->setColumnStretch(1, 1);

    auto *kpiRow = new QHBoxLayout;
    kpiRow->setSpacing(12);
    kpiRowsLabel_ = new QLabel(QStringLiteral("已迁移：0 / 0 行"), progCard);
    kpiCurrentObjLabel_ = new QLabel(QStringLiteral("当前对象：就绪"), progCard);
    kpiSpeedLabel_ = new QLabel(QStringLiteral("实时吞吐：0 行/秒 · 0.00 MB/秒"), progCard);
    liveErrorJumpButton_ = new quesail::ui::Button(QStringLiteral("查看待修复队列"),
                                                   QStringLiteral("transferLiveErrorJump"),
                                                   quesail::ui::QuickActionIcon::Info,
                                                   progCard);
    liveErrorJumpButton_->hide();

    kpiRow->addWidget(kpiRowsLabel_);
    kpiRow->addWidget(kpiCurrentObjLabel_, 1);
    kpiRow->addWidget(kpiSpeedLabel_);
    kpiRow->addWidget(liveErrorJumpButton_);
    progLayout->addLayout(kpiRow, 9, 0, 1, 2);
    layout->addWidget(progCard);

    // 3. Control Row (including Single-Table Re-migration)
    auto *ctrlRow = new QHBoxLayout;
    ctrlRow->setSpacing(8);
    auto *backBtn = new quesail::ui::Button(QStringLiteral("上一步"), QStringLiteral("transferPage4Back"),
                                            quesail::ui::QuickActionIcon::Previous, page);

    remigrateTableSelect_ = new quesail::ui::Select(page);
    remigrateTableSelect_->setObjectName(QStringLiteral("transferRemigrateTableSelect"));
    remigrateTableSelect_->setProperty("elideCurrentText", true);
    remigrateTableSelect_->setMinimumWidth(170);
    remigrateTableSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    remigrateTableButton_ = new quesail::ui::Button(QStringLiteral("单表重迁"),
                                                    QStringLiteral("transferRemigrateTableBtn"),
                                                    quesail::ui::QuickActionIcon::Refresh,
                                                    page);

    runMigrationButton_ = new quesail::ui::PushButton(QStringLiteral("开始迁移"), page);
    runMigrationButton_->setObjectName(QStringLiteral("transferRunMigration"));
    runMigrationButton_->setProperty("primary", true);

    pauseMigrationButton_ = new quesail::ui::Button(QStringLiteral("暂停"), QStringLiteral("transferPauseMigration"),
                                                    quesail::ui::QuickActionIcon::Pause, page);
    resumeMigrationButton_ = new quesail::ui::Button(QStringLiteral("继续"), QStringLiteral("transferResumeMigration"),
                                                     quesail::ui::QuickActionIcon::Run, page);
    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("transferStopMigration"),
                                          quesail::ui::QuickActionIcon::Stop, page);
    toggleLogButton_ = new quesail::ui::Button(QStringLiteral("查看执行日志"), QStringLiteral("transferToggleLog"),
                                               quesail::ui::QuickActionIcon::Outline, page);

    ctrlRow->addWidget(backBtn);
    ctrlRow->addWidget(remigrateTableSelect_);
    ctrlRow->addWidget(remigrateTableButton_);
    ctrlRow->addStretch();
    ctrlRow->addWidget(toggleLogButton_);
    ctrlRow->addWidget(pauseMigrationButton_);
    ctrlRow->addWidget(resumeMigrationButton_);
    ctrlRow->addWidget(stopButton_);
    ctrlRow->addWidget(runMigrationButton_);
    layout->addLayout(ctrlRow);

    // 4. Live All-Objects Progress & Filtered Execution Log Tabs
    auto *bottomCard = new QFrame(page);
    quesail::ui::styleCardPanel(bottomCard);
    auto *bottomLayout = new QVBoxLayout(bottomCard);
    bottomLayout->setContentsMargins(8, 8, 8, 8);
    bottomLayout->setSpacing(6);

    execBottomTabs_ = new QTabWidget(bottomCard);
    execBottomTabs_->setObjectName(QStringLiteral("transferExecBottomTabs"));

    // Tab 0 (Default): All Objects Live Progress
    auto *liveTab = new QWidget(execBottomTabs_);
    auto *liveLayout = new QVBoxLayout(liveTab);
    liveLayout->setContentsMargins(0, 6, 0, 0);
    liveLayout->setSpacing(6);

    auto *liveFilterRow = new QHBoxLayout;
    liveFilterRow->setSpacing(6);
    liveStatusFilter_ = new quesail::ui::Select(liveTab);
    liveStatusFilter_->setObjectName(QStringLiteral("transferLiveStatusFilter"));
    liveStatusFilter_->addItem(QStringLiteral("全部"), QStringLiteral(""));
    liveStatusFilter_->addItem(QStringLiteral("待处理"), QStringLiteral("pending"));
    liveStatusFilter_->addItem(QStringLiteral("迁移中"), QStringLiteral("running"));
    liveStatusFilter_->addItem(QStringLiteral("成功"), QStringLiteral("success"));
    liveStatusFilter_->addItem(QStringLiteral("警告"), QStringLiteral("warning"));
    liveStatusFilter_->addItem(QStringLiteral("失败"), QStringLiteral("failed"));
    liveStatusFilter_->addItem(QStringLiteral("跳过"), QStringLiteral("skipped"));

    liveSearchInput_ = new quesail::ui::TextInput(liveTab);
    liveSearchInput_->setObjectName(QStringLiteral("transferLiveSearch"));
    liveSearchInput_->setPlaceholderText(QStringLiteral("按 Schema、对象名或说明搜索"));
    liveSearchInput_->setClearButtonEnabled(true);

    liveFilterRow->addWidget(new QLabel(QStringLiteral("状态筛选"), liveTab));
    liveFilterRow->addWidget(liveStatusFilter_);
    liveFilterRow->addWidget(liveSearchInput_, 1);
    liveLayout->addLayout(liveFilterRow);

    liveObjectModel_ = new ReportObjectModel(this);
    liveObjectTableView_ = new QTableView(liveTab);
    liveObjectTableView_->setObjectName(QStringLiteral("transferLiveObjectTable"));
    liveObjectTableView_->setModel(liveObjectModel_);
    liveObjectTableView_->setAlternatingRowColors(true);
    liveObjectTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    liveObjectTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    liveObjectTableView_->verticalHeader()->setVisible(false);
    liveObjectTableView_->horizontalHeader()->setStretchLastSection(true);
    liveLayout->addWidget(liveObjectTableView_, 1);
    execBottomTabs_->addTab(liveTab, QStringLiteral("全部对象处理进度"));

    // Tab 1: Filtered Execution Log
    auto *logTab = new QWidget(execBottomTabs_);
    auto *logLayout = new QVBoxLayout(logTab);
    logLayout->setContentsMargins(0, 6, 0, 0);
    logLayout->setSpacing(6);

    auto *logFilterRow = new QHBoxLayout;
    logFilterRow->setSpacing(6);
    logStepFilter_ = new quesail::ui::Select(logTab);
    logStepFilter_->setObjectName(QStringLiteral("transferLogStepFilter"));
    logStepFilter_->addItem(QStringLiteral("全部步骤"), QStringLiteral("ALL"));
    for (int s = 1; s <= 8; ++s) {
        const QString code = QStringLiteral("S%1").arg(s);
        logStepFilter_->addItem(code, code);
    }

    logLevelFilter_ = new quesail::ui::Select(logTab);
    logLevelFilter_->setObjectName(QStringLiteral("transferLogLevelFilter"));
    logLevelFilter_->addItem(QStringLiteral("全部级别"), QStringLiteral("ALL"));
    logLevelFilter_->addItem(QStringLiteral("INFO"), QStringLiteral("INFO"));
    logLevelFilter_->addItem(QStringLiteral("WARN"), QStringLiteral("WARN"));
    logLevelFilter_->addItem(QStringLiteral("ERROR"), QStringLiteral("ERROR"));

    logSearchInput_ = new quesail::ui::TextInput(logTab);
    logSearchInput_->setObjectName(QStringLiteral("transferLogSearch"));
    logSearchInput_->setPlaceholderText(QStringLiteral("按对象名或日志内容筛选"));
    logSearchInput_->setClearButtonEnabled(true);

    logFilterRow->addWidget(logStepFilter_);
    logFilterRow->addWidget(logLevelFilter_);
    logFilterRow->addWidget(logSearchInput_, 1);
    logLayout->addLayout(logFilterRow);

    execLogView_ = new QPlainTextEdit(logTab);
    execLogView_->setObjectName(QStringLiteral("transferExecLog"));
    execLogView_->setReadOnly(true);
    execLogView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    execLogView_->setMaximumBlockCount(kMaxLogLines);
    execLogView_->setPlaceholderText(QStringLiteral("迁移任务执行日志将实时输出在此处"));
    logLayout->addWidget(execLogView_, 1);
    execBottomTabs_->addTab(logTab, QStringLiteral("执行日志"));
    execBottomTabs_->setCurrentIndex(0);

    bottomLayout->addWidget(execBottomTabs_, 1);
    layout->addWidget(bottomCard, 1);

    pageStack_->addWidget(page);

    // Signals for Page 4
    connect(runMigrationButton_, &QPushButton::clicked, this, [this] { startMigration(false); });
    connect(remigrateTableButton_, &QToolButton::clicked, this, &DataTransferPane::remigrateSelectedTable);
    connect(pauseMigrationButton_, &QToolButton::clicked, this, &DataTransferPane::pauseMigration);
    connect(resumeMigrationButton_, &QToolButton::clicked, this, &DataTransferPane::resumeMigration);
    connect(stopButton_, &QToolButton::clicked, this, &DataTransferPane::stopOperation);
    connect(toggleLogButton_, &QToolButton::clicked, this, [this] {
        if (!execBottomTabs_)
            return;
        execBottomTabs_->setCurrentIndex(execBottomTabs_->currentIndex() == 1 ? 0 : 1);
    });
    connect(execBottomTabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        toggleLogButton_->setText(idx == 1 ? QStringLiteral("返回对象进度") : QStringLiteral("查看执行日志"));
    });
    connect(liveStatusFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyLiveObjectFilters(); });
    connect(liveSearchInput_, &QLineEdit::textChanged,
            this, [this](const QString &) { applyLiveObjectFilters(); });
    connect(logStepFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { refreshFilteredLogs(); });
    connect(logLevelFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { refreshFilteredLogs(); });
    connect(logSearchInput_, &QLineEdit::textChanged,
            this, [this](const QString &) { refreshFilteredLogs(); });
    connect(liveErrorJumpButton_, &QToolButton::clicked, this, [this] {
        setCurrentPageIndex(PageResultPending);
        resultSubTabs_->setCurrentIndex(1);
    });
    connect(backBtn, &QToolButton::clicked, this, [this] { setCurrentPageIndex(PageSqlPreviewAi); });
}

void DataTransferPane::buildPageResultPending() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageResultPending"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 1. Summary Badges Row & Step/Error Distribution Strips
    auto *summaryCard = new QFrame(page);
    quesail::ui::styleCardPanel(summaryCard);
    auto *summaryOuter = new QVBoxLayout(summaryCard);
    summaryOuter->setContentsMargins(12, 8, 12, 8);
    summaryOuter->setSpacing(6);

    auto *sumRow = new QHBoxLayout;
    sumRow->setSpacing(8);

    sumSuccessBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("成功 0"), QStringLiteral("success"), summaryCard);
    sumFailedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("失败 0"), QStringLiteral("danger"), summaryCard);
    sumWarningBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("警告 0"), QStringLiteral("warning"), summaryCard);
    sumSkippedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("跳过 0"), QStringLiteral("neutral"), summaryCard);
    sumRowsBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("已迁移 0 行"), QStringLiteral("dev"), summaryCard);
    sumElapsedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("耗时 0 ms"), QStringLiteral("neutral"), summaryCard);
    sumStorageBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("目标空间 -"), QStringLiteral("neutral"), summaryCard);
    openSummaryReportButton_ = new quesail::ui::Button(QStringLiteral("查看详细报告"),
                                                       QStringLiteral("transferOpenSummaryReportBtn"),
                                                       quesail::ui::QuickActionIcon::Bi,
                                                       summaryCard);

    sumRow->addWidget(sumSuccessBadge_);
    sumRow->addWidget(sumFailedBadge_);
    sumRow->addWidget(sumWarningBadge_);
    sumRow->addWidget(sumSkippedBadge_);
    sumRow->addWidget(sumRowsBadge_);
    sumRow->addWidget(sumElapsedBadge_);
    sumRow->addWidget(sumStorageBadge_);
    sumRow->addStretch();
    sumRow->addWidget(openSummaryReportButton_);
    summaryOuter->addLayout(sumRow);

    stepElapsedStrip_ = new QWidget(summaryCard);
    stepElapsedStrip_->setObjectName(QStringLiteral("transferStepElapsedStrip"));
    stepElapsedLayout_ = new QHBoxLayout(stepElapsedStrip_);
    stepElapsedLayout_->setContentsMargins(0, 0, 0, 0);
    stepElapsedLayout_->setSpacing(6);
    stepElapsedStrip_->hide();
    summaryOuter->addWidget(stepElapsedStrip_);

    errorCategoryStrip_ = new QWidget(summaryCard);
    errorCategoryStrip_->setObjectName(QStringLiteral("transferErrorCategoryStrip"));
    errorCategoryLayout_ = new QHBoxLayout(errorCategoryStrip_);
    errorCategoryLayout_->setContentsMargins(0, 0, 0, 0);
    errorCategoryLayout_->setSpacing(6);
    errorCategoryStrip_->hide();
    summaryOuter->addWidget(errorCategoryStrip_);

    layout->addWidget(summaryCard);

    // 2. Result Sub-Tabs
    auto *tabsCard = new QFrame(page);
    quesail::ui::styleCardPanel(tabsCard);
    auto *tabsLayout = new QVBoxLayout(tabsCard);
    tabsLayout->setContentsMargins(8, 8, 8, 8);
    resultSubTabs_ = new QTabWidget(tabsCard);
    resultSubTabs_->setObjectName(QStringLiteral("transferResultSubTabs"));

    // Sub-tab 0 (Default): All Objects Overview
    auto *reportTab = new QWidget(resultSubTabs_);
    auto *reportLayout = new QVBoxLayout(reportTab);
    reportLayout->setContentsMargins(0, 6, 0, 0);
    reportLayout->setSpacing(6);

    auto *reportFilterRow = new QHBoxLayout;
    reportFilterRow->setSpacing(6);
    reportKindFilter_ = new quesail::ui::Select(reportTab);
    reportKindFilter_->addItem(QStringLiteral("全部对象类型"), QStringLiteral(""));
    for (int k = static_cast<int>(quesail::MigrationObjectKind::Table);
         k <= static_cast<int>(quesail::MigrationObjectKind::ForeignKey); ++k) {
        const auto kindVal = static_cast<quesail::MigrationObjectKind>(k);
        reportKindFilter_->addItem(quesail::migrationObjectKindLabel(kindVal),
                                   quesail::migrationObjectKindKey(kindVal));
    }

    reportStatusFilter_ = new quesail::ui::Select(reportTab);
    reportStatusFilter_->addItem(QStringLiteral("全部状态"), QStringLiteral(""));
    reportStatusFilter_->addItem(QStringLiteral("成功"), QStringLiteral("success"));
    reportStatusFilter_->addItem(QStringLiteral("警告"), QStringLiteral("warning"));
    reportStatusFilter_->addItem(QStringLiteral("失败"), QStringLiteral("failed"));
    reportStatusFilter_->addItem(QStringLiteral("跳过"), QStringLiteral("skipped"));
    reportStatusFilter_->addItem(QStringLiteral("已解决"), QStringLiteral("resolved"));
    reportStatusFilter_->addItem(QStringLiteral("等待执行"), QStringLiteral("pending"));
    reportStatusFilter_->addItem(QStringLiteral("已暂停"), QStringLiteral("paused"));
    reportStatusFilter_->addItem(QStringLiteral("已取消"), QStringLiteral("cancelled"));

    reportSearchInput_ = new quesail::ui::TextInput(reportTab);
    reportSearchInput_->setPlaceholderText(QStringLiteral("搜索源对象、目标对象或备注"));
    reportSearchInput_->setClearButtonEnabled(true);

    reportJumpErrorButton_ = new quesail::ui::Button(QStringLiteral("查看与处理详情"),
                                                     QStringLiteral("transferReportJumpError"),
                                                     quesail::ui::QuickActionIcon::Repair, reportTab);
    reportResolveWarningButton_ = new quesail::ui::Button(QStringLiteral("确认告警已处理"),
                                                          QStringLiteral("transferReportResolveWarning"),
                                                          quesail::ui::QuickActionIcon::Check, reportTab);
    copyReportDiagnosticButton_ = new quesail::ui::Button(QStringLiteral("复制 DDL 与原因"),
                                                          QStringLiteral("transferCopyReportDiagnostic"),
                                                          quesail::ui::QuickActionIcon::Copy, reportTab);
    exportReportSingleErrorButton_ = new quesail::ui::Button(QStringLiteral("导出当前失败"),
                                                             QStringLiteral("transferExportReportSingleError"),
                                                             quesail::ui::QuickActionIcon::Export, reportTab);
    generateAiReportButton_ = new quesail::ui::Button(QStringLiteral("生成 AI 报告总结"),
                                                      QStringLiteral("transferGenerateAiReportSummary"),
                                                      quesail::ui::QuickActionIcon::Message, reportTab);
    exportReportPdfButton_ = new quesail::ui::Button(QStringLiteral("导出迁移报告 PDF"),
                                                     QStringLiteral("transferExportReportPdf"),
                                                     quesail::ui::QuickActionIcon::Export, reportTab);
    exportReportDocxButton_ = new quesail::ui::Button(QStringLiteral("导出迁移报告 Word"),
                                                      QStringLiteral("transferExportReportDocx"),
                                                      quesail::ui::QuickActionIcon::Export, reportTab);
    exportReportCsvButton_ = new quesail::ui::Button(QStringLiteral("导出明细 CSV"),
                                                     QStringLiteral("transferExportReportCsv"),
                                                     quesail::ui::QuickActionIcon::Export, reportTab);

    reportFilterRow->addWidget(reportKindFilter_);
    reportFilterRow->addWidget(reportStatusFilter_);
    reportFilterRow->addWidget(reportSearchInput_, 1);
    reportFilterRow->addWidget(reportJumpErrorButton_);
    reportFilterRow->addWidget(reportResolveWarningButton_);
    reportFilterRow->addWidget(copyReportDiagnosticButton_);
    reportFilterRow->addWidget(exportReportSingleErrorButton_);
    reportFilterRow->addWidget(generateAiReportButton_);
    reportFilterRow->addWidget(exportReportPdfButton_);
    reportFilterRow->addWidget(exportReportDocxButton_);
    reportFilterRow->addWidget(exportReportCsvButton_);
    reportLayout->addLayout(reportFilterRow);

    auto *reportSplitter = new QSplitter(Qt::Vertical, reportTab);
    reportSplitter->setChildrenCollapsible(false);

    reportModel_ = new ReportObjectModel(this);
    reportTableView_ = new QTableView(reportSplitter);
    reportTableView_->setObjectName(QStringLiteral("transferReportTable"));
    reportTableView_->setModel(reportModel_);
    reportTableView_->setAlternatingRowColors(true);
    reportTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    reportTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    reportTableView_->verticalHeader()->setVisible(false);
    reportTableView_->horizontalHeader()->setStretchLastSection(true);

    reportObjectDetailView_ = new QPlainTextEdit(reportSplitter);
    reportObjectDetailView_->setObjectName(QStringLiteral("transferReportObjectDetailView"));
    reportObjectDetailView_->setReadOnly(true);
    reportObjectDetailView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    reportObjectDetailView_->setMaximumHeight(160);
    reportObjectDetailView_->setPlaceholderText(QStringLiteral("选择上方对象查看完整迁移状态、转换警告说明、源/目标 DDL 与原因（支持鼠标拖选复制）"));

    reportSplitter->setStretchFactor(0, 3);
    reportSplitter->setStretchFactor(1, 2);
    reportLayout->addWidget(reportSplitter, 1);
    resultSubTabs_->addTab(reportTab, QStringLiteral("全部对象处理情况"));

    // Sub-tab 1: Pending Error Queue
    auto *pendingTab = new QWidget(resultSubTabs_);
    auto *pendingLayout = new QVBoxLayout(pendingTab);
    pendingLayout->setContentsMargins(0, 6, 0, 0);
    pendingLayout->setSpacing(6);

    auto *pendingFilterRow = new QHBoxLayout;
    pendingFilterRow->setSpacing(6);
    pendingCategoryFilter_ = new quesail::ui::Select(pendingTab);
    pendingCategoryFilter_->addItem(QStringLiteral("全部错误分类"), -1);
    for (int c = static_cast<int>(quesail::MigrationErrorCategory::Syntax);
         c <= static_cast<int>(quesail::MigrationErrorCategory::Other); ++c) {
        const auto cat = static_cast<quesail::MigrationErrorCategory>(c);
        pendingCategoryFilter_->addItem(quesail::migrationErrorCategoryLabel(cat), c);
    }

    pendingKindFilter_ = new quesail::ui::Select(pendingTab);
    pendingKindFilter_->addItem(QStringLiteral("全部对象类型"), QStringLiteral(""));
    for (int k = static_cast<int>(quesail::MigrationObjectKind::Table);
         k <= static_cast<int>(quesail::MigrationObjectKind::ForeignKey); ++k) {
        const auto kindVal = static_cast<quesail::MigrationObjectKind>(k);
        pendingKindFilter_->addItem(quesail::migrationObjectKindLabel(kindVal),
                                    quesail::migrationObjectKindKey(kindVal));
    }

    pendingSearchInput_ = new quesail::ui::TextInput(pendingTab);
    pendingSearchInput_->setPlaceholderText(QStringLiteral("搜索对象名或错误信息"));
    pendingSearchInput_->setClearButtonEnabled(true);

    exportFailedSqlButton_ = new quesail::ui::Button(QStringLiteral("导出全部失败"),
                                                     QStringLiteral("transferExportFailedSql"),
                                                     quesail::ui::QuickActionIcon::Export, pendingTab);
    batchRetryButton_ = new quesail::ui::Button(QStringLiteral("批量重试选中"),
                                                QStringLiteral("transferBatchRetry"),
                                                quesail::ui::QuickActionIcon::Run, pendingTab);
    markResolvedButton_ = new quesail::ui::Button(QStringLiteral("标记已解决"),
                                                  QStringLiteral("transferMarkResolved"),
                                                  quesail::ui::QuickActionIcon::Check, pendingTab);

    pendingFilterRow->addWidget(pendingCategoryFilter_);
    pendingFilterRow->addWidget(pendingKindFilter_);
    pendingFilterRow->addWidget(pendingSearchInput_, 1);
    pendingFilterRow->addWidget(exportFailedSqlButton_);
    pendingFilterRow->addWidget(batchRetryButton_);
    pendingFilterRow->addWidget(markResolvedButton_);
    pendingLayout->addLayout(pendingFilterRow);

    auto *pendingSplitter = new QSplitter(Qt::Horizontal, pendingTab);
    pendingSplitter->setChildrenCollapsible(false);

    pendingErrorModel_ = new ErrorQueueModel(this);
    pendingErrorTableView_ = new QTableView(pendingSplitter);
    pendingErrorTableView_->setObjectName(QStringLiteral("transferPendingErrorTable"));
    pendingErrorTableView_->setModel(pendingErrorModel_);
    pendingErrorTableView_->setAlternatingRowColors(true);
    pendingErrorTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    pendingErrorTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    pendingErrorTableView_->verticalHeader()->setVisible(false);
    pendingErrorTableView_->horizontalHeader()->setStretchLastSection(true);

    auto *pendingRight = new QWidget(pendingSplitter);
    auto *pendingRightLayout = new QVBoxLayout(pendingRight);
    pendingRightLayout->setContentsMargins(6, 0, 0, 0);
    pendingRightLayout->setSpacing(6);

    auto *pendingRightSplitter = new QSplitter(Qt::Vertical, pendingRight);
    pendingRightSplitter->setObjectName(QStringLiteral("transferPendingVerticalSplitter"));
    pendingRightSplitter->setChildrenCollapsible(false);

    pendingRawErrorView_ = new QPlainTextEdit(pendingRightSplitter);
    pendingRawErrorView_->setObjectName(QStringLiteral("transferPendingRawErrorView"));
    pendingRawErrorView_->setReadOnly(true);
    pendingRawErrorView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    pendingRawErrorView_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    pendingRawErrorView_->setMinimumHeight(64);
    pendingRawErrorView_->setPlaceholderText(
        QStringLiteral("选择左侧失败对象查看完整报错详情、源对象/失败 SQL 与在线修复编辑器（支持鼠标拖选复制）"));

    auto *refSqlContainer = new QWidget(pendingRightSplitter);
    auto *refSqlLayout = new QVBoxLayout(refSqlContainer);
    refSqlLayout->setContentsMargins(0, 0, 0, 0);
    refSqlLayout->setSpacing(4);
    pendingReferenceSqlTabs_ = new QTabWidget(refSqlContainer);
    pendingReferenceSqlTabs_->setObjectName(QStringLiteral("transferPendingReferenceSqlTabs"));

    pendingFailedSqlView_ = new SqlEditor(pendingReferenceSqlTabs_, this);
    pendingFailedSqlView_->setObjectName(QStringLiteral("transferPendingFailedSqlEditor"));
    pendingFailedSqlView_->setReadOnly(true);
    pendingFailedSqlView_->setSqlToolsEnabled(false, false);
    pendingReferenceSqlTabs_->addTab(pendingFailedSqlView_, QStringLiteral("失败执行 SQL"));

    pendingSourceDdlView_ = new SqlEditor(pendingReferenceSqlTabs_, this);
    pendingSourceDdlView_->setObjectName(QStringLiteral("transferPendingSourceDdlEditor"));
    pendingSourceDdlView_->setReadOnly(true);
    pendingSourceDdlView_->setSqlToolsEnabled(false, false);
    pendingReferenceSqlTabs_->addTab(pendingSourceDdlView_, QStringLiteral("源对象 DDL"));
    refSqlLayout->addWidget(pendingReferenceSqlTabs_, 1);

    auto *fixDdlContainer = new QWidget(pendingRightSplitter);
    auto *fixDdlLayout = new QVBoxLayout(fixDdlContainer);
    fixDdlLayout->setContentsMargins(0, 0, 0, 0);
    fixDdlLayout->setSpacing(4);
    fixDdlLayout->addWidget(new QLabel(QStringLiteral("修复目标 DDL (编辑后可直接保存或重试)"), fixDdlContainer));
    pendingFixDdlEditor_ = new SqlEditor(fixDdlContainer, this);
    pendingFixDdlEditor_->setObjectName(QStringLiteral("transferPendingFixDdlEditor"));
    pendingFixDdlEditor_->setSqlToolsEnabled(false, false);
    fixDdlLayout->addWidget(pendingFixDdlEditor_, 1);

    pendingRightSplitter->setStretchFactor(0, 1);
    pendingRightSplitter->setStretchFactor(1, 2);
    pendingRightSplitter->setStretchFactor(2, 3);
    pendingRightSplitter->setSizes({95, 165, 240});

    auto *pendingEditActions = new QHBoxLayout;
    pendingEditActions->setSpacing(6);
    copyPendingSqlButton_ = new quesail::ui::Button(QStringLiteral("复制失败 SQL"),
                                                    QStringLiteral("transferCopyPendingSql"),
                                                    quesail::ui::QuickActionIcon::Copy, pendingRight);
    copyPendingDiagnosticButton_ = new quesail::ui::Button(QStringLiteral("复制完整诊断"),
                                                           QStringLiteral("transferCopyPendingDiagnostic"),
                                                           quesail::ui::QuickActionIcon::Copy, pendingRight);
    exportSingleFailedSqlButton_ = new quesail::ui::Button(QStringLiteral("导出当前失败"),
                                                           QStringLiteral("transferExportSingleFailedSql"),
                                                           quesail::ui::QuickActionIcon::Export, pendingRight);
    savePendingFixButton_ = new quesail::ui::Button(QStringLiteral("保存改写 DDL"),
                                                    QStringLiteral("transferSavePendingFix"),
                                                    quesail::ui::QuickActionIcon::Save, pendingRight);
    aiFixPendingButton_ = new quesail::ui::Button(QStringLiteral("AI 修复建议"),
                                                  QStringLiteral("transferAiFixPending"),
                                                  quesail::ui::QuickActionIcon::Repair, pendingRight);
    retrySingleButton_ = new quesail::ui::Button(QStringLiteral("单对象重试"),
                                                 QStringLiteral("transferRetrySingle"),
                                                 quesail::ui::QuickActionIcon::Run, pendingRight);

    pendingEditActions->addWidget(copyPendingSqlButton_);
    pendingEditActions->addWidget(copyPendingDiagnosticButton_);
    pendingEditActions->addWidget(exportSingleFailedSqlButton_);
    pendingEditActions->addStretch();
    pendingEditActions->addWidget(savePendingFixButton_);
    pendingEditActions->addWidget(aiFixPendingButton_);
    pendingEditActions->addWidget(retrySingleButton_);

    pendingRightLayout->addWidget(pendingRightSplitter, 1);
    pendingRightLayout->addLayout(pendingEditActions);

    pendingSplitter->setStretchFactor(0, 3);
    pendingSplitter->setStretchFactor(1, 3);
    pendingLayout->addWidget(pendingSplitter, 1);
    resultSubTabs_->addTab(pendingTab, QStringLiteral("待处理错误队列"));

    // Sub-tab 2: Post-Migration Verification
    auto *verifyTab = new QWidget(resultSubTabs_);
    auto *verifyLayout = new QVBoxLayout(verifyTab);
    verifyLayout->setContentsMargins(0, 6, 0, 0);
    verifyLayout->setSpacing(6);

    auto *verifyTopRow = new QHBoxLayout;
    verifyTopRow->setSpacing(8);
    runVerifyButton_ = new quesail::ui::Button(QStringLiteral("执行迁移后校验"),
                                               QStringLiteral("transferRunVerify"),
                                               quesail::ui::QuickActionIcon::Check, verifyTab);
    aiVerifyAttributionButton_ = new quesail::ui::Button(QStringLiteral("AI 差异归因分析"),
                                                         QStringLiteral("transferAiVerifyAttribution"),
                                                         quesail::ui::QuickActionIcon::Message, verifyTab);
    jumpInvalidFixButton_ = new quesail::ui::Button(QStringLiteral("跳转至待修复队列"),
                                                    QStringLiteral("transferJumpInvalidFix"),
                                                    quesail::ui::QuickActionIcon::Locate, verifyTab);
    verifyTopRow->addWidget(runVerifyButton_);
    verifyTopRow->addWidget(aiVerifyAttributionButton_);
    verifyTopRow->addWidget(jumpInvalidFixButton_);
    verifyTopRow->addStretch();
    verifyLayout->addLayout(verifyTopRow);

    verifySubTabs_ = new QTabWidget(verifyTab);
    verifyObjectCountModel_ = new VerificationTableModel(VerificationTableModel::Mode::ObjectCounts, this);
    verifyRowCountModel_ = new VerificationTableModel(VerificationTableModel::Mode::RowCounts, this);
    verifyRoutineModel_ = new VerificationTableModel(VerificationTableModel::Mode::Routines, this);
    verifySampleModel_ = new VerificationTableModel(VerificationTableModel::Mode::SampledDiffs, this);
    verifyFkModel_ = new VerificationTableModel(VerificationTableModel::Mode::ForeignKeys, this);

    auto makeVerifyTable = [&](const QString &name, VerificationTableModel *model) {
        auto *tv = new QTableView(verifySubTabs_);
        tv->setObjectName(name);
        tv->setModel(model);
        tv->setAlternatingRowColors(true);
        tv->setSelectionBehavior(QAbstractItemView::SelectRows);
        tv->setSelectionMode(QAbstractItemView::SingleSelection);
        tv->verticalHeader()->setVisible(false);
        tv->horizontalHeader()->setStretchLastSection(true);
        return tv;
    };

    verifyObjectCountTable_ = makeVerifyTable(QStringLiteral("transferVerifyObjectCountTable"), verifyObjectCountModel_);
    verifyRowCountTable_ = makeVerifyTable(QStringLiteral("transferVerifyRowCountTable"), verifyRowCountModel_);
    verifyRoutineTable_ = makeVerifyTable(QStringLiteral("transferVerifyRoutineTable"), verifyRoutineModel_);
    verifyFkTable_ = makeVerifyTable(QStringLiteral("transferVerifyFkTable"), verifyFkModel_);

    auto *verifySampleTab = new QWidget(verifySubTabs_);
    auto *verifySampleLayout = new QVBoxLayout(verifySampleTab);
    verifySampleLayout->setContentsMargins(0, 0, 0, 0);
    verifySampleLayout->setSpacing(6);
    auto *verifySampleSplitter = new QSplitter(Qt::Vertical, verifySampleTab);
    verifySampleSplitter->setChildrenCollapsible(false);

    verifySampleTable_ = makeVerifyTable(QStringLiteral("transferVerifySampleTable"), verifySampleModel_);
    verifySampleTable_->setParent(verifySampleSplitter);
    verifySampleSplitter->addWidget(verifySampleTable_);

    auto *sampleDetailPanel = new QWidget(verifySampleSplitter);
    auto *sampleDetailLayout = new QVBoxLayout(sampleDetailPanel);
    sampleDetailLayout->setContentsMargins(4, 4, 4, 4);
    sampleDetailLayout->setSpacing(6);

    auto *sampleDetailTopRow = new QHBoxLayout;
    sampleDetailTopRow->setSpacing(6);
    auto *sampleDetailTitle = new QLabel(
        QStringLiteral("抽样差异详情（含两端字段类型、抽样 SQL 与单行核对查询 SQL，支持鼠标拖选复制）"),
        sampleDetailPanel);
    copySampleDiffButton_ = new quesail::ui::Button(QStringLiteral("复制差异详情"),
                                                    QStringLiteral("transferCopySampleDiff"),
                                                    quesail::ui::QuickActionIcon::Copy,
                                                    sampleDetailPanel);
    exportSingleSampleDiffButton_ = new quesail::ui::Button(QStringLiteral("导出当前表差异"),
                                                            QStringLiteral("transferExportSingleSampleDiff"),
                                                            quesail::ui::QuickActionIcon::Export,
                                                            sampleDetailPanel);
    exportAllSampleDiffButton_ = new quesail::ui::Button(QStringLiteral("导出全部差异"),
                                                         QStringLiteral("transferExportAllSampleDiff"),
                                                         quesail::ui::QuickActionIcon::Export,
                                                         sampleDetailPanel);
    sampleDetailTopRow->addWidget(sampleDetailTitle);
    sampleDetailTopRow->addStretch();
    sampleDetailTopRow->addWidget(copySampleDiffButton_);
    sampleDetailTopRow->addWidget(exportSingleSampleDiffButton_);
    sampleDetailTopRow->addWidget(exportAllSampleDiffButton_);

    verifySampleDetailView_ = new QPlainTextEdit(sampleDetailPanel);
    verifySampleDetailView_->setObjectName(QStringLiteral("transferVerifySampleDetail"));
    verifySampleDetailView_->setReadOnly(true);
    verifySampleDetailView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    verifySampleDetailView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    verifySampleDetailView_->setPlaceholderText(
        QStringLiteral("点击上方抽样比对表中的任意一行，即可查看完整差异数据、两端字段类型以及源库/目标库核对查询 SQL"));

    sampleDetailLayout->addLayout(sampleDetailTopRow);
    sampleDetailLayout->addWidget(verifySampleDetailView_, 1);
    verifySampleSplitter->addWidget(sampleDetailPanel);
    verifySampleSplitter->setSizes({210, 260});
    verifySampleLayout->addWidget(verifySampleSplitter, 1);

    verifySubTabs_->addTab(verifyObjectCountTable_, QStringLiteral("对象数量对比"));
    verifySubTabs_->addTab(verifyRowCountTable_, QStringLiteral("表行数校验"));
    verifySubTabs_->addTab(verifyRoutineTable_, QStringLiteral("例程编译状态"));
    verifySubTabs_->addTab(verifySampleTab, QStringLiteral("抽样数据比对"));
    verifySubTabs_->addTab(verifyFkTable_, QStringLiteral("外键完整性校验"));
    verifyLayout->addWidget(verifySubTabs_, 1);
    resultSubTabs_->addTab(verifyTab, QStringLiteral("迁移后数据校验"));

    // Sub-tab 3: Rich Visual Migration Analysis & Summary Report
    reportDashboard_ = new MigrationReportDashboard(resultSubTabs_);
    resultSubTabs_->addTab(reportDashboard_, QStringLiteral("迁移分析报告"));
    resultSubTabs_->setCurrentIndex(0);

    tabsLayout->addWidget(resultSubTabs_, 1);
    layout->addWidget(tabsCard, 1);

    pageStack_->addWidget(page);

    // Signals for Page 5
    connect(pendingCategoryFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyPendingFilters(); });
    connect(pendingKindFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyPendingFilters(); });
    connect(pendingSearchInput_, &QLineEdit::textChanged,
            this, [this](const QString &) { applyPendingFilters(); });
    connect(pendingErrorTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onPendingErrorSelected(); });
    connect(copyPendingSqlButton_, &QToolButton::clicked, this, [this] {
        const QString text = (pendingReferenceSqlTabs_ && pendingReferenceSqlTabs_->currentIndex() == 1 && pendingSourceDdlView_)
                                 ? pendingSourceDdlView_->textSnapshot().trimmed()
                                 : (pendingFailedSqlView_ ? pendingFailedSqlView_->textSnapshot().trimmed() : QString{});
        if (!text.isEmpty())
            QApplication::clipboard()->setText(text);
    });
    connect(copyPendingDiagnosticButton_, &QToolButton::clicked, this, &DataTransferPane::copyPendingDiagnosticBundle);
    connect(exportSingleFailedSqlButton_, &QToolButton::clicked, this, &DataTransferPane::exportSingleFailedPendingSql);
    connect(savePendingFixButton_, &QToolButton::clicked, this, &DataTransferPane::savePendingDdlRewrite);
    connect(aiFixPendingButton_, &QToolButton::clicked, this, &DataTransferPane::triggerAiFixForPendingError);
    connect(retrySingleButton_, &QToolButton::clicked, this, &DataTransferPane::retrySinglePendingError);
    connect(batchRetryButton_, &QToolButton::clicked, this, &DataTransferPane::batchRetryPendingErrors);
    connect(exportFailedSqlButton_, &QToolButton::clicked, this, &DataTransferPane::exportFailedPendingSql);
    connect(markResolvedButton_, &QToolButton::clicked, this, &DataTransferPane::markSelectedPendingResolved);

    connect(runVerifyButton_, &QToolButton::clicked, this, &DataTransferPane::runVerificationAsync);
    connect(verifySampleTable_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onSampleDiffSelected(); });
    connect(verifySampleTable_, &QTableView::clicked,
            this, [this](const QModelIndex &) { onSampleDiffSelected(); });
    connect(copySampleDiffButton_, &QToolButton::clicked, this, &DataTransferPane::copySelectedSampleDiff);
    connect(exportSingleSampleDiffButton_, &QToolButton::clicked,
            this, [this] { exportSampleDiffReportFile(true); });
    connect(exportAllSampleDiffButton_, &QToolButton::clicked,
            this, [this] { exportSampleDiffReportFile(false); });
    connect(jumpInvalidFixButton_, &QToolButton::clicked, this, [this] {
        const int tabIdx = verifySubTabs_->currentIndex();
        QPair<QString, QString> target;
        if (tabIdx == 1) {
            const auto idx = verifyRowCountTable_->currentIndex();
            target = verifyRowCountModel_->schemaAndNameAt(idx.row());
        } else if (tabIdx == 2) {
            const auto idx = verifyRoutineTable_->currentIndex();
            target = verifyRoutineModel_->schemaAndNameAt(idx.row());
        } else if (tabIdx == 3) {
            const auto idx = verifySampleTable_->currentIndex();
            target = verifySampleModel_->schemaAndNameAt(idx.row());
        } else if (tabIdx == 4) {
            const auto idx = verifyFkTable_->currentIndex();
            target = verifyFkModel_->schemaAndNameAt(idx.row());
        }
        jumpToPendingFixForObject(target.first, target.second);
    });

    connect(reportKindFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyReportFilters(); });
    connect(reportStatusFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyReportFilters(); });
    connect(reportSearchInput_, &QLineEdit::textChanged,
            this, [this](const QString &) { applyReportFilters(); });
    connect(reportTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onReportObjectSelected(); });
    connect(reportTableView_, &QTableView::doubleClicked,
            this, [this](const QModelIndex &) { jumpToSelectedReportObjectError(true); });
    connect(reportJumpErrorButton_, &QToolButton::clicked,
            this, [this] { jumpToSelectedReportObjectError(false); });
    connect(reportResolveWarningButton_, &QToolButton::clicked,
            this, &DataTransferPane::resolveSelectedReportWarning);
    connect(copyReportDiagnosticButton_, &QToolButton::clicked,
            this, &DataTransferPane::copyReportDiagnosticBundle);
    connect(exportReportSingleErrorButton_, &QToolButton::clicked,
            this, &DataTransferPane::exportSingleReportObjectError);
    connect(generateAiReportButton_, &QToolButton::clicked, this, &DataTransferPane::generateAiReportSummaryAsync);
    connect(aiVerifyAttributionButton_, &QToolButton::clicked, this, &DataTransferPane::runAiVerificationAttributionAsync);
    connect(exportReportPdfButton_, &QToolButton::clicked, this, &DataTransferPane::exportMigrationPdfReport);
    connect(exportReportDocxButton_, &QToolButton::clicked, this, &DataTransferPane::exportMigrationDocxReport);
    connect(exportReportCsvButton_, &QToolButton::clicked, this, &DataTransferPane::exportMigrationCsvReport);
    if (openSummaryReportButton_) {
        connect(openSummaryReportButton_, &QToolButton::clicked, this, [this] {
            if (resultSubTabs_ && reportDashboard_)
                resultSubTabs_->setCurrentWidget(reportDashboard_);
        });
    }
    if (reportDashboard_) {
        connect(reportDashboard_, &MigrationReportDashboard::exportHtmlRequested,
                this, &DataTransferPane::exportMigrationHtmlReport);
        connect(reportDashboard_, &MigrationReportDashboard::exportPdfRequested,
                this, &DataTransferPane::exportMigrationPdfReport);
        connect(reportDashboard_, &MigrationReportDashboard::exportDocxRequested,
                this, &DataTransferPane::exportMigrationDocxReport);
        connect(reportDashboard_, &MigrationReportDashboard::exportCsvRequested,
                this, &DataTransferPane::exportMigrationCsvReport);
    }
}

// ============================================================================
// Connection & Schema Management
// ============================================================================

void DataTransferPane::updateActionStates() {
    const bool locked = busy_ || externalBusy_;
    const bool archived = isTaskArchived();
    const bool editable = !locked && !archived;
    const bool hasSource = !currentProfileId(Side::Source).isEmpty();
    const bool hasTarget = !currentProfileId(Side::Target).isEmpty();
    const bool hasEndpoints = hasSource && hasTarget;
    const bool hasPlanObjects = !currentPlan_.objects.isEmpty();
    const bool hasSelectedObjects = objectModel_ && objectModel_->selectedCount() > 0;
    const bool hasActivePreview = !activePreviewObjectKey_.isEmpty();
    const bool isRunningPauseable = busy_ && activePause_ != nullptr;
    const bool isPaused = activePause_ && activePause_->load();

    // Task List buttons
    const QStringList selectedIds = selectedListTaskIds();
    const int selectedCount = selectedIds.size();
    const bool hasListSelection = !selectedListTaskId().isEmpty();
    const bool hasAnyTasks = taskListModel_ && taskListModel_->rowCount() > 0;
    if (createTaskListButton_)
        createTaskListButton_->setEnabled(!locked);
    if (openTaskListButton_)
        openTaskListButton_->setEnabled(hasListSelection);
    if (editTaskListButton_)
        editTaskListButton_->setEnabled(!locked && hasListSelection);
    if (selectAllTasksButton_)
        selectAllTasksButton_->setEnabled(!locked && hasAnyTasks);
    if (clearTaskSelectionButton_)
        clearTaskSelectionButton_->setEnabled(!locked && taskListModel_ && !taskListModel_->checkedVisibleTaskIds().isEmpty());
    if (deleteTaskListButton_) {
        deleteTaskListButton_->setEnabled(!locked && selectedCount > 0);
        deleteTaskListButton_->setText(selectedCount > 1
                                           ? quesail::trText(QStringLiteral("删除所选 (%1)")).arg(selectedCount)
                                           : QStringLiteral("删除任务"));
    }
    if (refreshTaskListButton_)
        refreshTaskListButton_->setEnabled(!locked);

    // Top Task Bar
    if (backToTaskListButton_) backToTaskListButton_->setEnabled(true);
    if (renameTaskButton_) renameTaskButton_->setEnabled(editable && !currentTask_.taskId.isEmpty());
    if (taskSelect_) taskSelect_->setEnabled(!locked);
    if (newTaskButton_) newTaskButton_->setEnabled(!locked);
    if (confirmTaskButton_) {
        const bool canConfirm = editable &&
                                currentTask_.status != quesail::MigrationTaskStatus::Confirmed &&
                                (!lastReport_.objects.isEmpty() ||
                                 currentTask_.status == quesail::MigrationTaskStatus::Completed ||
                                 currentTask_.status == quesail::MigrationTaskStatus::CompletedWithErrors);
        confirmTaskButton_->setEnabled(canConfirm);
    }
    if (archiveTaskButton_) archiveTaskButton_->setEnabled(editable && !currentTask_.taskId.isEmpty());

    // Stepper
    const bool gateOk = isAssessmentGateSatisfied();
    const QString gateTip = gateOk ? QString{} : assessmentGateBlockReason();
    for (int i = 0; i < stepButtons_.size(); ++i) {
        if (auto *btn = stepButtons_[i]) {
            const bool ok = (i == PageConnectAssess) || gateOk;
            btn->setEnabled((!locked && ok) || btn->isChecked());
            btn->setToolTip(ok ? QString{} : gateTip);
        }
    }
    refreshPreCheckStatusBadge(preCheckStatusBadge_, currentPreChecks_);

    // Page 1
    if (sourceConnSelect_) sourceConnSelect_->setEnabled(editable);
    if (sourceSchemaSelect_) sourceSchemaSelect_->setEnabled(editable && sourceSchemaSelect_->count() > 0);
    if (multiSchemaButton_) multiSchemaButton_->setEnabled(editable && hasSource);
    if (targetConnSelect_) targetConnSelect_->setEnabled(editable);
    if (targetSchemaSelect_) targetSchemaSelect_->setEnabled(editable && targetSchemaSelect_->count() > 0);
    if (newTargetSchemaButton_) newTargetSchemaButton_->setEnabled(editable && hasTarget);
    if (swapButton_) swapButton_->setEnabled(editable && hasEndpoints);

    const bool hasCkpt = !checkpointSelect_->currentData().toString().isEmpty();
    checkpointSelect_->setEnabled(editable && hasCkpt);
    resumeCheckpointButton_->setEnabled(editable && hasCkpt);
    deleteCheckpointButton_->setEnabled(editable && hasCkpt);

    const auto preIdx = preCheckTableView_->currentIndex();
    const auto *preItem = preIdx.isValid() ? preCheckModel_->itemAt(preIdx.row()) : nullptr;
    overridePreCheckButton_->setEnabled(editable && preItem && preItem->canForceOverride);
    if (indexOverheadSpin_) indexOverheadSpin_->setEnabled(editable);
    if (collectTargetPortraitButton_) collectTargetPortraitButton_->setEnabled(editable && hasTarget);
    collectPortraitButton_->setEnabled(editable && hasSource);
    preCheckButton_->setEnabled(editable && hasEndpoints);
    const bool hasPortraitOrChecks = hasSourcePortrait() || hasPreChecks();
    const bool aiEnabled = isAiAssistEnabled();
    if (enableAiAssistCheck_) enableAiAssistCheck_->setEnabled(editable);
    if (toggleCopilotButton_) toggleCopilotButton_->setEnabled(aiEnabled);
    if (aiAssessButton_) aiAssessButton_->setEnabled(editable && aiEnabled && hasPortraitOrChecks);
    if (applyAiStrategyButton_) applyAiStrategyButton_->setEnabled(editable && aiEnabled && lastAiAssessAdvice_.has_value());
    exportAssessmentPdfButton_->setEnabled(!locked && hasPortraitOrChecks);
    if (exportAssessmentDocxButton_) exportAssessmentDocxButton_->setEnabled(!locked && hasPortraitOrChecks);
    assessNextButton_->setEnabled(editable && hasEndpoints);

    // Page 2
    selectionModeSelect_->setEnabled(editable);
    objectConflictSelect_->setEnabled(editable);
    dataConflictSelect_->setEnabled(editable);
    objectSearchInput_->setEnabled(!locked);
    planObjectsButton_->setEnabled(editable && hasEndpoints);
    selectAllButton_->setEnabled(editable && hasPlanObjects);
    deselectAllButton_->setEnabled(editable && hasPlanObjects);
    if (lengthMultiplierSelect_)
        lengthMultiplierSelect_->setEnabled(editable);
    if (promoteOverLimitCheck_)
        promoteOverLimitCheck_->setEnabled(editable);
    if (widenCharToVarcharCheck_)
        widenCharToVarcharCheck_->setEnabled(editable);
    if (identifierCaseSelect_)
        identifierCaseSelect_->setEnabled(editable);
    if (caseSensitiveCheck_)
        caseSensitiveCheck_->setEnabled(editable);
    if (applyLengthPolicyButton_) {
        applyLengthPolicyButton_->setEnabled(editable && hasPlanObjects && hasTarget);
    }
    if (splitConstraintsCheck_)
        splitConstraintsCheck_->setEnabled(editable);
    if (disableTriggersCheck_)
        disableTriggersCheck_->setEnabled(editable);
    if (emulateSequencesCheck_) emulateSequencesCheck_->setEnabled(editable);
    {
        const auto objIdx = objectTableView_->currentIndex();
        const auto *selObj = objIdx.isValid() ? objectModel_->objectAtVisibleRow(objIdx.row()) : nullptr;
        const bool isSubObj = objIdx.isValid() && objectModel_->subObjectAtVisibleRow(objIdx.row()) != nullptr;
        const bool canEditSlice = editable && selObj && selObj->kind == quesail::MigrationObjectKind::Table && !isSubObj;
        tableWhereInput_->setEnabled(canEditSlice);
        splitColumnInput_->setEnabled(canEditSlice);
        splitStartInput_->setEnabled(canEditSlice);
        splitEndInput_->setEnabled(canEditSlice);
        splitChunksInput_->setEnabled(canEditSlice);
        applyTableFilterButton_->setEnabled(canEditSlice);
    }
    toPreviewButton_->setEnabled(editable && hasEndpoints);

    // Page 3
    const bool isPreviewDataRow = !activePreviewObjectKey_.isEmpty() &&
                                  findTablePlanForDataKeyConst(currentPlan_, activePreviewObjectKey_) != nullptr;
    const auto *activePreviewSub = hasActivePreview
                                       ? findSubObjectPlanConst(currentPlan_, activePreviewObjectKey_, nullptr)
                                       : nullptr;
    const bool previewAllowsAi = !activePreviewSub || activePreviewSub->allowAiSuggestion;
    previewFilterSelect_->setEnabled(!locked);
    targetDdlEditor_->setReadOnly(archived || isPreviewDataRow);
    saveDdlEditButton_->setEnabled(editable && hasActivePreview && !isPreviewDataRow);
    if (applyDegradedButton_) {
        applyDegradedButton_->setEnabled(
            editable && activePreviewSub && !activePreviewSub->degradedDdl.trimmed().isEmpty() &&
            !activePreviewSub->manuallyEdited);
    }
    revertDdlButton_->setEnabled(editable && hasActivePreview && !isPreviewDataRow);
    copyDdlButton_->setEnabled(hasActivePreview && !targetDdlEditor_->textSnapshot().trimmed().isEmpty());
    if (copyPreviewDiagnosticButton_) copyPreviewDiagnosticButton_->setEnabled(hasActivePreview);
    aiSuggestButton_->setEnabled(editable && aiEnabled && hasActivePreview && !isPreviewDataRow && previewAllowsAi);
    if (adversarialRefineButton_) adversarialRefineButton_->setEnabled(editable && aiEnabled && hasActivePreview && !isPreviewDataRow && previewAllowsAi);
    if (aiPreConvertButton_) aiPreConvertButton_->setEnabled(editable && aiEnabled && hasSelectedObjects);
    if (previewAiToolsButton_) previewAiToolsButton_->setEnabled(editable && aiEnabled && (hasActivePreview || hasSelectedObjects));
    if (previewMoreToolsButton_) previewMoreToolsButton_->setEnabled(!locked && hasActivePreview);
    if (toggleAiPanelButton_) toggleAiPanelButton_->setEnabled(aiEnabled);
    if (aiAutoRetryCheck_) aiAutoRetryCheck_->setEnabled(editable && aiEnabled);
    if (aiMaxRoundsInput_) aiMaxRoundsInput_->setEnabled(editable && aiEnabled);
    testCompileButton_->setEnabled(editable && hasActivePreview && !isPreviewDataRow && hasTarget);
    applyAiChangesButton_->setEnabled(editable && aiEnabled && hasActivePreview && !currentAiSuggestion_.changes.isEmpty());
    copyAiSqlButton_->setEnabled(aiEnabled && !currentAiSuggestion_.convertedCode.trimmed().isEmpty());
    exportAiSqlButton_->setEnabled(aiEnabled && !currentAiSuggestion_.convertedCode.trimmed().isEmpty());
    exportAllSqlButton_->setEnabled(!locked && hasSelectedObjects);
    toExecuteButton_->setEnabled(editable && hasEndpoints);

    // Page 4
    if (batchSizeInput_) batchSizeInput_->setEnabled(editable);
    if (workerThreadsInput_) workerThreadsInput_->setEnabled(editable);
    if (chunkTxCheck_) chunkTxCheck_->setEnabled(editable);
    if (continueOnErrorCheck_) continueOnErrorCheck_->setEnabled(editable);
    if (rateRowsInput_) rateRowsInput_->setEnabled(editable);
    if (rateMbInput_) rateMbInput_->setEnabled(editable);
    if (sampleVerifyRowsInput_) sampleVerifyRowsInput_->setEnabled(editable);
    if (webhookUrlInput_) webhookUrlInput_->setEnabled(editable);
    if (notifyCompleteCheck_) notifyCompleteCheck_->setEnabled(editable);
    if (notifyFailureCheck_) notifyFailureCheck_->setEnabled(editable);
    if (notifyPauseCheck_) notifyPauseCheck_->setEnabled(editable);

    const bool hasRemigrateTable = remigrateTableSelect_ && !remigrateTableSelect_->currentData().toString().isEmpty();
    if (remigrateTableSelect_) remigrateTableSelect_->setEnabled(editable && hasRemigrateTable);
    if (remigrateTableButton_) remigrateTableButton_->setEnabled(editable && hasRemigrateTable && hasEndpoints);

    runMigrationButton_->setEnabled(editable && hasEndpoints);
    pauseMigrationButton_->setEnabled(isRunningPauseable && !isPaused);
    resumeMigrationButton_->setEnabled(isRunningPauseable && isPaused);
    stopButton_->setEnabled(busy_);

    // Page 5
    const bool hasErrors = !lastReport_.errors.isEmpty();
    const bool hasPendingSelected = pendingErrorTableView_->currentIndex().isValid();
    pendingFixDdlEditor_->setReadOnly(archived);
    exportFailedSqlButton_->setEnabled(!locked && hasErrors);
    batchRetryButton_->setEnabled(editable && hasErrors && hasEndpoints);
    markResolvedButton_->setEnabled(editable && hasErrors);
    savePendingFixButton_->setEnabled(editable && hasPendingSelected);
    if (copyPendingDiagnosticButton_) copyPendingDiagnosticButton_->setEnabled(hasPendingSelected);
    if (exportSingleFailedSqlButton_) exportSingleFailedSqlButton_->setEnabled(!locked && hasPendingSelected);
    aiFixPendingButton_->setEnabled(editable && aiEnabled && hasPendingSelected);
    retrySingleButton_->setEnabled(editable && hasPendingSelected && hasEndpoints);
    runVerifyButton_->setEnabled(editable && hasEndpoints);
    const bool hasVerifyDiffs = !lastReport_.verification.sampledDiffs.isEmpty() ||
                                !lastReport_.verification.rowCounts.isEmpty() ||
                                !lastReport_.verification.routineChecks.isEmpty() ||
                                !lastReport_.verification.foreignKeyChecks.isEmpty();
    if (aiVerifyAttributionButton_) aiVerifyAttributionButton_->setEnabled(!locked && aiEnabled && hasVerifyDiffs);
    jumpInvalidFixButton_->setEnabled(!locked && hasErrors);
    const bool hasSampleDiffs = !lastReport_.verification.sampledDiffs.isEmpty();
    const bool hasSampleSelected = verifySampleTable_ && verifySampleTable_->currentIndex().isValid();
    if (copySampleDiffButton_)
        copySampleDiffButton_->setEnabled(hasSampleSelected && verifySampleDetailView_ && !verifySampleDetailView_->toPlainText().trimmed().isEmpty());
    if (exportSingleSampleDiffButton_) exportSingleSampleDiffButton_->setEnabled(!locked && hasSampleDiffs && hasSampleSelected);
    if (exportAllSampleDiffButton_) exportAllSampleDiffButton_->setEnabled(!locked && hasSampleDiffs);
    if (reportJumpErrorButton_) {
        const auto repIdx = reportTableView_ ? reportTableView_->currentIndex() : QModelIndex{};
        const auto *repObj = (repIdx.isValid() && reportModel_) ? reportModel_->objectAtVisibleRow(repIdx.row()) : nullptr;
        const bool canJumpReportErr = !locked && repObj &&
                                      (repObj->status == QLatin1String("failed") ||
                                       repObj->status == QLatin1String("warning"));
        reportJumpErrorButton_->setEnabled(canJumpReportErr);
        if (exportReportSingleErrorButton_)
            exportReportSingleErrorButton_->setEnabled(canJumpReportErr);
        if (reportResolveWarningButton_) {
            reportResolveWarningButton_->setEnabled(!locked && editable && repObj &&
                                                    repObj->status == QLatin1String("warning"));
        }
    }
    if (copyReportDiagnosticButton_) {
        const auto repIdx = reportTableView_ ? reportTableView_->currentIndex() : QModelIndex{};
        copyReportDiagnosticButton_->setEnabled(repIdx.isValid());
    }
    if (generateAiReportButton_) generateAiReportButton_->setEnabled(!locked && aiEnabled && !lastReport_.objects.isEmpty());
    exportReportPdfButton_->setEnabled(!locked && !lastReport_.objects.isEmpty());
    if (exportReportDocxButton_)
        exportReportDocxButton_->setEnabled(!locked && !lastReport_.objects.isEmpty());
    exportReportCsvButton_->setEnabled(!locked && !lastReport_.objects.isEmpty());
    if (openSummaryReportButton_)
        openSummaryReportButton_->setEnabled(!lastReport_.objects.isEmpty());
    if (reportDashboard_)
        reportDashboard_->setExportActionsEnabled(!locked && !lastReport_.objects.isEmpty());
}

// ============================================================================
// Task Center, Persistence & Options Helpers
// ============================================================================

void DataTransferPane::showTaskList() {
    if (!busy_ && rootStack_ && rootStack_->currentWidget() == taskDetailPage_ &&
        !currentTask_.taskId.trimmed().isEmpty()) {
        const bool hasTaskFile = QFileInfo::exists(QDir(taskDirectory()).filePath(currentTask_.taskId + QStringLiteral(".json")));
        if (hasTaskFile || currentTask_.status != quesail::MigrationTaskStatus::Pending || !lastReport_.objects.isEmpty()) {
            syncCurrentTaskSnapshot();
            persistCurrentTask();
        }
    }
    refreshTaskListTable();
    if (rootStack_ && taskListPage_)
        rootStack_->setCurrentWidget(taskListPage_);
    updateActionStates();
}

void DataTransferPane::openTaskDetailById(const QString &taskId) {
    const QString cleanId = taskId.trimmed();
    if (!cleanId.isEmpty() && cleanId != currentTask_.taskId) {
        quesail::MigrationTaskRecord loaded;
        if (quesail::loadMigrationTask(taskDirectory(), cleanId, loaded))
            loadTaskRecordIntoUi(loaded);
    }
    if (rootStack_ && taskDetailPage_)
        rootStack_->setCurrentWidget(taskDetailPage_);
    updateTaskStatusBadge();
    updateActionStates();
    scheduleAutoLoadSchemasIfReady(SchemaDiscoveryScope::Both);
}

bool DataTransferPane::isShowingTaskList() const {
    return rootStack_ && taskListPage_ && rootStack_->currentWidget() == taskListPage_;
}

void DataTransferPane::refreshTaskListTable() {
    savedTasks_ = quesail::listMigrationTasks(taskDirectory());
    if (!taskListModel_)
        return;
    const QString prevSelected = selectedListTaskId();
    taskListModel_->setTasks(savedTasks_);
    if (taskListTableView_) {
        const int row = prevSelected.isEmpty() ? (taskListModel_->rowCount() > 0 ? 0 : -1)
                                               : taskListModel_->rowForTaskId(prevSelected);
        if (row >= 0)
            taskListTableView_->selectRow(row);
    }
}

QString DataTransferPane::selectedListTaskId() const {
    if (!taskListTableView_ || !taskListModel_)
        return {};
    const QModelIndex idx = taskListTableView_->currentIndex();
    const auto *task = idx.isValid() ? taskListModel_->taskAtRow(idx.row()) : nullptr;
    return task ? task->taskId : QString{};
}

QStringList DataTransferPane::selectedListTaskIds() const {
    QStringList ids;
    if (!taskListModel_)
        return ids;
    ids = taskListModel_->checkedVisibleTaskIds();
    if (!ids.isEmpty())
        return ids;
    QSet<QString> seen;
    if (taskListTableView_ && taskListTableView_->selectionModel()) {
        const auto rows = taskListTableView_->selectionModel()->selectedRows();
        for (const QModelIndex &rIdx : rows) {
            const auto *task = taskListModel_->taskAtRow(rIdx.row());
            if (task && !task->taskId.trimmed().isEmpty() && !seen.contains(task->taskId)) {
                seen.insert(task->taskId);
                ids.append(task->taskId);
            }
        }
    }
    if (ids.isEmpty()) {
        const QString single = selectedListTaskId();
        if (!single.isEmpty())
            ids.append(single);
    }
    return ids;
}

void DataTransferPane::setAllVisibleTasksChecked(bool checked) {
    if (!taskListModel_)
        return;
    taskListModel_->setAllVisibleChecked(checked);
    if (!checked && taskListTableView_ && taskListTableView_->selectionModel())
        taskListTableView_->selectionModel()->clearSelection();
    updateActionStates();
}

QString DataTransferPane::createTaskWithTitle(const QString &title,
                                              const QString &sourceProfileId,
                                              const QString &targetProfileId,
                                              QString *errorOut,
                                              bool enableAiAssist) {
    const QString cleanTitle = title.trimmed();
    if (cleanTitle.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("任务名称不能为空");
        return {};
    }
    if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), cleanTitle)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(cleanTitle);
        return {};
    }
    savedTasks_ = quesail::listMigrationTasks(taskDirectory());
    quesail::MigrationTaskRecord fresh;
    fresh.taskId = generateUniqueTaskId(savedTasks_);
    fresh.title = cleanTitle;
    fresh.status = quesail::MigrationTaskStatus::Pending;
    fresh.steps = quesail::defaultMigrationTaskSteps();
    fresh.createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    fresh.updatedAt = fresh.createdAt;
    fresh.options.enableAiAssist = enableAiAssist;
    if (const auto srcOpt = findProfile(sourceProfileId)) {
        fresh.sourceProfileId = srcOpt->id;
        fresh.sourceName = srcOpt->name.isEmpty() ? srcOpt->database : srcOpt->name;
        fresh.sourceDriver = srcOpt->driver;
    }
    if (const auto dstOpt = findProfile(targetProfileId)) {
        fresh.targetProfileId = dstOpt->id;
        fresh.targetName = dstOpt->name.isEmpty() ? dstOpt->database : dstOpt->name;
        fresh.targetDriver = dstOpt->driver;
    }
    QString err;
    if (!quesail::saveMigrationTask(taskDirectory(), fresh, &err)) {
        if (errorOut)
            *errorOut = err;
        return {};
    }
    loadTaskRecordIntoUi(fresh);
    refreshTaskListTable();
    openTaskDetailById(fresh.taskId);
    setCurrentPageIndex(PageConnectAssess);
    return fresh.taskId;
}

bool DataTransferPane::renameTaskTitle(const QString &taskId, const QString &newTitle, QString *errorOut) {
    const QString cleanId = taskId.trimmed();
    const QString cleanTitle = newTitle.trimmed();
    if (cleanId.isEmpty() || cleanTitle.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("任务名称不能为空");
        return false;
    }
    if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), cleanTitle, cleanId)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(cleanTitle);
        return false;
    }
    quesail::MigrationTaskRecord rec;
    if (quesail::loadMigrationTask(taskDirectory(), cleanId, rec)) {
        rec.title = cleanTitle;
        rec.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        QString err;
        if (!quesail::saveMigrationTask(taskDirectory(), rec, &err)) {
            if (errorOut)
                *errorOut = err;
            return false;
        }
    }
    if (currentTask_.taskId == cleanId) {
        currentTask_.title = cleanTitle;
        if (!rec.taskId.isEmpty())
            currentTask_.updatedAt = rec.updatedAt;
        updateTaskStatusBadge();
    }
    refreshTaskSelector();
    refreshTaskListTable();
    return true;
}

bool DataTransferPane::deleteTaskById(const QString &taskId, QString *errorOut) {
    return deleteTasksByIds({taskId}, errorOut) == 1;
}

int DataTransferPane::deleteTasksByIds(const QStringList &taskIds, QString *errorOut) {
    QStringList uniqueIds;
    QSet<QString> seen;
    for (const QString &raw : taskIds) {
        const QString clean = raw.trimmed();
        if (!clean.isEmpty() && !seen.contains(clean)) {
            seen.insert(clean);
            uniqueIds.append(clean);
        }
    }
    if (uniqueIds.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("未选择任务");
        return 0;
    }

    int deletedCount = 0;
    QStringList failedIds;
    bool deletedCurrent = false;
    for (const QString &cleanId : uniqueIds) {
        if (quesail::deleteMigrationTask(taskDirectory(), cleanId)) {
            ++deletedCount;
            if (currentTask_.taskId == cleanId)
                deletedCurrent = true;
            const QString ckptPath = QDir(checkpointDirectory()).filePath(cleanId + QStringLiteral(".json"));
            if (QFileInfo::exists(ckptPath))
                QFile::remove(ckptPath);
        } else {
            failedIds.append(cleanId);
        }
    }

    if (!failedIds.isEmpty() && errorOut)
        *errorOut = quesail::trText(QStringLiteral("部分任务删除失败：%1")).arg(failedIds.join(QStringLiteral(", ")));

    if (taskListModel_)
        taskListModel_->clearChecked();
    refreshTaskListTable();
    if (deletedCurrent) {
        savedTasks_ = quesail::listMigrationTasks(taskDirectory());
        if (!savedTasks_.isEmpty()) {
            loadTaskRecordIntoUi(savedTasks_.first());
        } else {
            quesail::MigrationTaskRecord blank;
            blank.taskId = generateUniqueTaskId(savedTasks_);
            blank.title = quesail::generateUniqueMigrationTaskTitle(taskDirectory());
            blank.status = quesail::MigrationTaskStatus::Pending;
            blank.steps = quesail::defaultMigrationTaskSteps();
            blank.createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            loadTaskRecordIntoUi(blank);
        }
    } else {
        refreshTaskSelector();
    }
    updateActionStates();
    return deletedCount;
}

void DataTransferPane::promptCreateTaskDialog() {
    if (busy_ || externalBusy_)
        return;
    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("新建迁移任务"));
    auto *vbox = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;

    auto *nameInput = new quesail::ui::TextInput(&dlg);
    nameInput->setObjectName(QStringLiteral("transferDialogTaskName"));
    nameInput->setFixedWidth(320);
    nameInput->setText(quesail::generateUniqueMigrationTaskTitle(taskDirectory()));
    nameInput->selectAll();
    auto *srcCombo = new quesail::ui::Select(&dlg);
    configureFixedElidedSelect(srcCombo, 320);
    srcCombo->enableTextFilter();
    auto *dstCombo = new quesail::ui::Select(&dlg);
    configureFixedElidedSelect(dstCombo, 320);
    dstCombo->enableTextFilter();
    populateDialogConnectionSelect(srcCombo, dstCombo, profiles_);

    auto *aiCheck = new quesail::ui::CheckBox(QStringLiteral("启用 AI 辅助"), &dlg);
    aiCheck->setObjectName(QStringLiteral("transferDialogEnableAiCheck"));
    aiCheck->setChecked(false);
    form->addRow(QStringLiteral("任务名称"), nameInput);
    form->addRow(QStringLiteral("源数据库连接"), srcCombo);
    form->addRow(QStringLiteral("目标数据库连接"), dstCombo);
    form->addRow(QString{}, aiCheck);
    vbox->addLayout(form);

    auto *errLbl = new QLabel(&dlg);
    errLbl->setObjectName(QStringLiteral("muted"));
    errLbl->setStyleSheet(QStringLiteral("color:%1;").arg(quesail::activeThemeSpec().colors.danger));
    errLbl->hide();
    vbox->addWidget(errLbl);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("创建任务"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    vbox->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        const QString title = nameInput->text().trimmed();
        if (title.isEmpty()) {
            errLbl->setText(QStringLiteral("请输入任务名称"));
            errLbl->show();
            return;
        }
        if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), title)) {
            errLbl->setText(quesail::trText(QStringLiteral("任务名称「%1」已存在，请更换其他名称")).arg(title));
            errLbl->show();
            return;
        }
        dlg.accept();
    });

    if (dlg.exec() != QDialog::Accepted)
        return;

    QString err;
    if (createTaskWithTitle(nameInput->text().trimmed(), srcCombo->currentData().toString(),
                            dstCombo->currentData().toString(), &err, aiCheck->isChecked()).isEmpty() && !err.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("新建任务失败"), err);
    }
}

void DataTransferPane::promptEditSelectedTaskDialog() {
    if (busy_ || externalBusy_)
        return;
    const QString taskId = selectedListTaskId();
    if (taskId.isEmpty())
        return;
    quesail::MigrationTaskRecord rec;
    if (!quesail::loadMigrationTask(taskDirectory(), taskId, rec))
        return;

    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("修改迁移任务"));
    auto *vbox = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;

    auto *nameInput = new quesail::ui::TextInput(&dlg);
    nameInput->setObjectName(QStringLiteral("transferDialogEditTaskName"));
    nameInput->setText(rec.title.trimmed().isEmpty() ? rec.taskId : rec.title.trimmed());
    nameInput->selectAll();
    form->addRow(QStringLiteral("任务名称"), nameInput);
    vbox->addLayout(form);

    auto *errLbl = new QLabel(&dlg);
    errLbl->setStyleSheet(QStringLiteral("color:%1;").arg(quesail::activeThemeSpec().colors.danger));
    errLbl->hide();
    vbox->addWidget(errLbl);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("保存修改"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    vbox->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        const QString title = nameInput->text().trimmed();
        if (title.isEmpty()) {
            errLbl->setText(QStringLiteral("任务名称不能为空"));
            errLbl->show();
            return;
        }
        if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), title, rec.taskId)) {
            errLbl->setText(quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(title));
            errLbl->show();
            return;
        }
        dlg.accept();
    });

    if (dlg.exec() != QDialog::Accepted)
        return;

    QString err;
    if (!renameTaskTitle(rec.taskId, nameInput->text().trimmed(), &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("修改任务失败"), err);
    }
}

void DataTransferPane::deleteSelectedTaskFromList() {
    if (busy_ || externalBusy_)
        return;
    const QStringList taskIds = selectedListTaskIds();
    if (taskIds.isEmpty())
        return;

    QString confirmMsg;
    if (taskIds.size() == 1) {
        quesail::MigrationTaskRecord rec;
        const QString label = quesail::loadMigrationTask(taskDirectory(), taskIds.first(), rec) &&
                                      !rec.title.trimmed().isEmpty()
                                  ? rec.title.trimmed()
                                  : taskIds.first();
        confirmMsg = quesail::trText(QStringLiteral("确定删除迁移任务「%1」吗？该任务的持久化配置与结果报告将被移除。")).arg(label);
    } else {
        QStringList previewTitles;
        for (int i = 0; i < qMin(5, static_cast<int>(taskIds.size())); ++i) {
            quesail::MigrationTaskRecord rec;
            const QString label = quesail::loadMigrationTask(taskDirectory(), taskIds[i], rec) &&
                                          !rec.title.trimmed().isEmpty()
                                      ? rec.title.trimmed()
                                      : taskIds[i];
            previewTitles.append(QStringLiteral("· %1").arg(label));
        }
        if (taskIds.size() > 5)
            previewTitles.append(quesail::trText(QStringLiteral("等共 %1 个迁移任务")).arg(taskIds.size()));
        confirmMsg = quesail::trText(QStringLiteral("确定批量删除以下 %1 个迁移任务吗？相关持久化配置、断点与结果报告将被移除：\n%2"))
                         .arg(taskIds.size())
                         .arg(previewTitles.join(QLatin1Char('\n')));
    }

    const auto ans = quesail::ui::MessageDialog::question(
        this,
        QStringLiteral("删除迁移任务"),
        confirmMsg,
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;

    QString err;
    const int deleted = deleteTasksByIds(taskIds, &err);
    if (deleted < taskIds.size() && !err.isEmpty())
        quesail::ui::MessageDialog::warning(this, QStringLiteral("删除任务失败"), err);
}

void DataTransferPane::openSelectedTaskFromList() {
    const QString taskId = selectedListTaskId();
    if (!taskId.isEmpty())
        openTaskDetailById(taskId);
}

void DataTransferPane::promptRenameCurrentTask() {
    if (busy_ || externalBusy_ || isTaskArchived() || currentTask_.taskId.isEmpty())
        return;
    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("修改任务名称"));
    auto *vbox = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;

    auto *nameInput = new quesail::ui::TextInput(&dlg);
    nameInput->setText(currentTask_.title.trimmed().isEmpty() ? currentTask_.taskId : currentTask_.title.trimmed());
    nameInput->selectAll();
    form->addRow(QStringLiteral("任务名称"), nameInput);
    vbox->addLayout(form);

    auto *errLbl = new QLabel(&dlg);
    errLbl->setStyleSheet(QStringLiteral("color:%1;").arg(quesail::activeThemeSpec().colors.danger));
    errLbl->hide();
    vbox->addWidget(errLbl);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    vbox->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        const QString title = nameInput->text().trimmed();
        if (title.isEmpty()) {
            errLbl->setText(QStringLiteral("任务名称不能为空"));
            errLbl->show();
            return;
        }
        if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), title, currentTask_.taskId)) {
            errLbl->setText(quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(title));
            errLbl->show();
            return;
        }
        dlg.accept();
    });

    if (dlg.exec() != QDialog::Accepted)
        return;

    QString err;
    if (!renameTaskTitle(currentTask_.taskId, nameInput->text().trimmed(), &err))
        quesail::ui::MessageDialog::warning(this, QStringLiteral("重命名失败"), err);
}

void DataTransferPane::refreshTaskSelector() {
    if (!taskSelect_)
        return;
    savedTasks_ = quesail::listMigrationTasks(taskDirectory());
    QSignalBlocker b(taskSelect_);
    taskSelect_->clear();

    auto formatTaskLabel = [](const quesail::MigrationTaskRecord &t) {
        const QString statusLbl = quesail::migrationTaskStatusLabel(t.status);
        const QString head = t.title.trimmed().isEmpty() ? t.taskId : t.title.trimmed();
        return QStringLiteral("%1 (%2) [%3]").arg(head, t.taskId, statusLbl);
    };

    bool activeInSaved = false;
    for (const auto &t : savedTasks_) {
        if (t.taskId == currentTask_.taskId) {
            activeInSaved = true;
            break;
        }
    }
    if (!activeInSaved && !currentTask_.taskId.isEmpty())
        taskSelect_->addItem(formatTaskLabel(currentTask_), currentTask_.taskId);

    for (const auto &t : savedTasks_)
        taskSelect_->addItem(formatTaskLabel(t), t.taskId);

    const int idx = taskSelect_->findData(currentTask_.taskId);
    if (idx >= 0)
        taskSelect_->setCurrentIndex(idx);
    syncSelectToolTip(taskSelect_);
}

void DataTransferPane::onTaskSelected(int index) {
    if (!taskSelect_ || index < 0 || busy_ || externalBusy_)
        return;
    const QString taskId = taskSelect_->itemData(index).toString().trimmed();
    if (taskId.isEmpty() || taskId == currentTask_.taskId)
        return;

    quesail::MigrationTaskRecord loaded;
    if (!quesail::loadMigrationTask(taskDirectory(), taskId, loaded))
        return;
    loadTaskRecordIntoUi(loaded);
    scheduleAutoLoadSchemasIfReady(SchemaDiscoveryScope::Both);
}

void DataTransferPane::createNewTask() {
    if (busy_ || externalBusy_)
        return;
    const QString title = quesail::generateUniqueMigrationTaskTitle(taskDirectory());
    createTaskWithTitle(title);
}

void DataTransferPane::loadTaskRecordIntoUi(const quesail::MigrationTaskRecord &record) {
    currentTask_ = record;
    if (currentTask_.steps.isEmpty())
        currentTask_.steps = quesail::defaultMigrationTaskSteps();

    if (!record.sourceProfileId.isEmpty() && sourceConnSelect_->findData(record.sourceProfileId) >= 0) {
        const QString firstSchema = record.sourceSchemas.isEmpty() ? QString{} : record.sourceSchemas.first();
        setSourceSelection(record.sourceProfileId, firstSchema);
        checkedSourceSchemas_.clear();
        for (const QString &s : record.sourceSchemas) {
            if (s.trimmed().isEmpty())
                continue;
            checkedSourceSchemas_.insert(s);
            if (sourceSchemaSelect_->findData(s) < 0) {
                QSignalBlocker b(sourceSchemaSelect_);
                sourceSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), s, s);
            }
        }
        rebuildMultiSchemaMenu();
        syncMultiSchemaButtonLabel();
    }
    if (!record.targetProfileId.isEmpty() && targetConnSelect_->findData(record.targetProfileId) >= 0) {
        QSignalBlocker b1(targetConnSelect_);
        targetConnSelect_->setCurrentIndex(targetConnSelect_->findData(record.targetProfileId));
        customTargetSchema_ = record.targetSchema;
        QSignalBlocker b2(targetSchemaSelect_);
        targetSchemaSelect_->clear();
        if (!record.targetSchema.isEmpty()) {
            targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")),
                                         record.targetSchema, record.targetSchema);
        }
        if (record.targetPortrait.databaseKind != quesail::DatabaseKind::Unknown) {
            applyBadgeStyle(targetStatusBadge_,
                            record.targetPortrait.exists ? QStringLiteral("已存在") : QStringLiteral("将自动创建"),
                            record.targetPortrait.exists ? QStringLiteral("success") : QStringLiteral("warning"));
        }
    }

    currentPortrait_ = record.sourcePortrait;
    currentTargetPortrait_ = record.targetPortrait;
    if (currentPortrait_.databaseKind != quesail::DatabaseKind::Unknown) {
        const auto targetKind = record.targetDriver != quesail::DatabaseKind::Unknown
                                    ? record.targetDriver
                                    : currentPortrait_.databaseKind;
        currentStrategy_ = quesail::generateMigrationStrategy(currentPortrait_, targetKind);
    } else {
        currentStrategy_ = {};
    }
    currentPreChecks_ = record.preChecks;
    preCheckModel_->refresh();
    preCheckDetailText_->setPlainText(!currentPreChecks_.isEmpty() ? currentPreChecks_.first().detail : QString{});

    if (indexOverheadSpin_) {
        QSignalBlocker b(indexOverheadSpin_);
        const double factor = record.targetPortrait.databaseKind != quesail::DatabaseKind::Unknown
                                  ? record.targetPortrait.indexOverheadFactor
                                  : record.options.indexOverheadFactor;
        indexOverheadSpin_->setValue(qBound(1.0, factor > 0.0 ? factor : 1.3, 3.0));
    }

    if (lengthMultiplierSelect_) {
        QSignalBlocker b(lengthMultiplierSelect_);
        int bestIdx = 0;
        double bestDiff = 999.0;
        for (int i = 0; i < lengthMultiplierSelect_->count(); ++i) {
            const double diff = std::abs(lengthMultiplierSelect_->itemData(i).toDouble() -
                                         record.lengthPolicy.charLengthMultiplier);
            if (diff < bestDiff) {
                bestDiff = diff;
                bestIdx = i;
            }
        }
        lengthMultiplierSelect_->setCurrentIndex(bestIdx);
    }
    if (promoteOverLimitCheck_)
        promoteOverLimitCheck_->setChecked(record.lengthPolicy.promoteOverLimitToText);
    if (widenCharToVarcharCheck_)
        widenCharToVarcharCheck_->setChecked(record.lengthPolicy.widenCharToVarchar);
    if (identifierCaseSelect_) {
        QSignalBlocker b(identifierCaseSelect_);
        const int caseIdx = identifierCaseSelect_->findData(static_cast<int>(record.options.identifierCasePolicy));
        identifierCaseSelect_->setCurrentIndex(caseIdx >= 0 ? caseIdx : 0);
    }
    if (caseSensitiveCheck_) {
        QSignalBlocker b(caseSensitiveCheck_);
        caseSensitiveCheck_->setChecked(record.options.caseSensitiveMatching);
    }
    if (splitConstraintsCheck_)
        splitConstraintsCheck_->setChecked(record.options.splitTableConstraints);
    if (disableTriggersCheck_)
        disableTriggersCheck_->setChecked(record.options.disableTriggersDuringDataLoad);
    if (emulateSequencesCheck_) { QSignalBlocker b(emulateSequencesCheck_); emulateSequencesCheck_->setChecked(record.options.emulateSequencesWithTable); }

    if (batchSizeInput_)
        batchSizeInput_->setValue(qBound(100, record.options.batchSize, 50000));
    if (workerThreadsInput_)
        workerThreadsInput_->setValue(qBound(1, record.options.workerThreads, 16));
    if (chunkTxCheck_)
        chunkTxCheck_->setChecked(record.options.transactionPerChunk);
    if (continueOnErrorCheck_)
        continueOnErrorCheck_->setChecked(record.options.continueOnError);
    if (rateRowsInput_)
        rateRowsInput_->setValue(qBound(0, static_cast<int>(record.options.maxRowsPerSecond), 1000000));
    if (rateMbInput_)
        rateMbInput_->setValue(qBound(0, static_cast<int>(record.options.maxBytesPerSecond / (1024 * 1024)), 2048));
    if (sampleVerifyRowsInput_)
        sampleVerifyRowsInput_->setValue(qBound(0, record.options.sampleVerifyRows, 500));
    if (webhookUrlInput_)
        webhookUrlInput_->setText(record.options.notifyWebhookUrl);
    if (notifyCompleteCheck_)
        notifyCompleteCheck_->setChecked(record.options.notifyOnComplete);
    if (notifyFailureCheck_)
        notifyFailureCheck_->setChecked(record.options.notifyOnFailure);
    if (notifyPauseCheck_)
        notifyPauseCheck_->setChecked(record.options.notifyOnPause);
    if (enableAiAssistCheck_) {
        QSignalBlocker b(enableAiAssistCheck_);
        enableAiAssistCheck_->setChecked(record.options.enableAiAssist);
    }
    applyAiAssistEnabledToUi(record.options.enableAiAssist);

    currentPlan_ = quesail::MigrationTaskPlan{};
    currentPlan_.taskId = record.taskId;
    currentPlan_.identifierCasePolicy = record.options.identifierCasePolicy;
    currentPlan_.caseSensitiveMatching = record.options.caseSensitiveMatching;
    currentCheckpoint_ = quesail::MigrationCheckpoint{};
    lastSourceProfile_.reset(); lastTargetProfile_.reset();
    activePreviewObjectKey_.clear();
    lastAiAssessAdvice_.reset();
    clearAiSuggestions();
    objectModel_->setPlan(&currentPlan_);
    rebuildObjectTree(); applyObjectFilters(); refreshPreviewObjectList(); refreshRemigrateTableSelector();
    resetExecutionMonitorUi(record.report);
    if (liveObjectModel_) {
        liveObjectModel_->setAllObjects(record.report.objects);
        applyLiveObjectFilters();
        updateLiveProgressTabTitle(record.report.objects.size());
    }
    if (execBottomTabs_) execBottomTabs_->setCurrentIndex(0);
    currentTaskLogs_ = record.logs;
    refreshFilteredLogs();

    refreshPortraitView();
    refreshTargetPortraitView();
    populateResultViews(record.report);
    loadOrInitTaskMemory();
    syncCopilotSummary();
    refreshTaskSelector();
    updateTaskStatusBadge();
    syncSelectToolTip(sourceConnSelect_); syncSelectToolTip(sourceSchemaSelect_);
    syncSelectToolTip(targetConnSelect_); syncSelectToolTip(targetSchemaSelect_);
    updateActionStates();
}

void DataTransferPane::confirmCurrentTask() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;
    currentTask_.status = quesail::MigrationTaskStatus::Confirmed;
    syncCurrentTaskSnapshot();
    persistCurrentTask();
    refreshTaskSelector();
    updateTaskStatusBadge();
    updateActionStates();
}

void DataTransferPane::archiveCurrentTask() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;
    const auto ans = quesail::ui::MessageDialog::question(
        this,
        QStringLiteral("归档迁移任务"),
        quesail::trText(QStringLiteral("归档后任务将锁定为只读状态（仅支持查看画像、校验结果、日志与导出报告）。确定归档任务「%1」吗？"))
            .arg(currentTask_.taskId),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;

    syncCurrentTaskSnapshot();
    QString err;
    if (!quesail::saveMigrationTask(taskDirectory(), currentTask_, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("归档任务失败"), err);
        return;
    }
    if (!quesail::archiveMigrationTask(taskDirectory(), currentTask_.taskId, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("归档任务失败"), err);
        return;
    }
    quesail::MigrationTaskRecord reloaded;
    if (quesail::loadMigrationTask(taskDirectory(), currentTask_.taskId, reloaded))
        currentTask_ = reloaded;
    else
        currentTask_.status = quesail::MigrationTaskStatus::Archived;

    currentMemory_.archivedReadOnly = true;
    saveCurrentTaskMemory();
    syncCopilotSummary();
    refreshTaskSelector();
    updateTaskStatusBadge();
    updateActionStates();
}

