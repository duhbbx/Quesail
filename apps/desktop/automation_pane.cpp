#include "automation_pane.hpp"
#include "background_job.hpp"
#include "catalog_surface_spec.hpp"
#include "quesail/credentials.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "scope_catalog_service.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSaveFile>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableView>
#include <QUuid>
#include <QVBoxLayout>
#include <utility>

namespace {

QString stepRetrySummary(const quesail::AutomationStep &step) {
    QStringList tags;
    if (step.failOnDrift &&
        (step.kind == quesail::AutomationStepKind::SchemaCompareCheck ||
         step.kind == quesail::AutomationStepKind::DataCompareCheck)) {
        tags << QStringLiteral("漂移即失败");
    }
    if (step.maxRetries > 0)
        tags << quesail::trText(QStringLiteral("重试 %1 次")).arg(step.maxRetries);
    return tags.isEmpty() ? QStringLiteral("默认") : tags.join(QStringLiteral(" · "));
}

} // namespace

class AutomationPane::StepListModel final : public QAbstractTableModel {
public:
    explicit StepListModel(quesail::AutomationPipeline *pipeline, QObject *parent = nullptr)
        : QAbstractTableModel(parent), pipeline_(pipeline) {}

    void setConnectionNames(const QHash<QString, QString> &names) {
        connNames_ = names;
        if (rowCount() > 0)
            emit dataChanged(index(0, 3), index(rowCount() - 1, 3), {Qt::DisplayRole});
    }

    void resetAll() {
        beginResetModel();
        endResetModel();
    }

    void notifyRowUpdated(int row) {
        if (row < 0 || row >= rowCount())
            return;
        emit dataChanged(index(row, 0), index(row, columnCount() - 1));
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !pipeline_) ? 0 : pipeline_->steps.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("启用"));
        case 1:
            return quesail::trText(QStringLiteral("步骤名称"));
        case 2:
            return quesail::trText(QStringLiteral("类型"));
        case 3:
            return quesail::trText(QStringLiteral("连接"));
        case 4:
            return quesail::trText(QStringLiteral("策略"));
        default:
            return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!pipeline_ || !index.isValid() || index.row() < 0 || index.row() >= pipeline_->steps.size())
            return {};
        const auto &step = pipeline_->steps.at(index.row());

        if (index.column() == 0) {
            if (role == Qt::CheckStateRole)
                return step.enabled ? Qt::Checked : Qt::Unchecked;
            return {};
        }

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 1:
                return step.name.trimmed().isEmpty()
                           ? quesail::trText(QStringLiteral("步骤 %1")).arg(index.row() + 1)
                           : step.name;
            case 2:
                return quesail::automationStepKindLabel(step.kind);
            case 3: {
                const QString src = connNames_.value(step.connectionId, step.connectionId);
                if (step.kind == quesail::AutomationStepKind::RunSqlScript ||
                    step.kind == quesail::AutomationStepKind::ExportQueryResult) {
                    return src.isEmpty() ? QStringLiteral("未指定") : src;
                }
                const QString dst = connNames_.value(step.targetConnectionId, step.targetConnectionId);
                return QStringLiteral("%1 -> %2")
                    .arg(src.isEmpty() ? QStringLiteral("未指定") : src,
                         dst.isEmpty() ? QStringLiteral("未指定") : dst);
            }
            case 4:
                return stepRetrySummary(step);
            default:
                return {};
            }
        }

        if (role == Qt::ForegroundRole && !step.enabled) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            return QColor(p.textMuted);
        }

        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (!pipeline_ || !index.isValid() || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        const int row = index.row();
        if (row < 0 || row >= pipeline_->steps.size())
            return false;
        const bool checked = (value.toInt() == Qt::Checked);
        if (pipeline_->steps[row].enabled == checked)
            return false;
        pipeline_->steps[row].enabled = checked;
        emit dataChanged(index, index, {Qt::CheckStateRole, Qt::ForegroundRole});
        return true;
    }

private:
    quesail::AutomationPipeline *pipeline_ = nullptr;
    QHash<QString, QString> connNames_;
};

AutomationPane::AutomationPane(QWidget *parent) : WorkspacePane(parent) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("automationPane"));

    pipeline_.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    pipeline_.name = QStringLiteral("日常批处理流水线");
    pipeline_.stopOnError = true;

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // Header bar
    headerCard_ = new QFrame(this);
    quesail::ui::styleToolbarStrip(headerCard_);
    auto *headerLayout = new QHBoxLayout(headerCard_);
    headerLayout->setContentsMargins(12, 8, 12, 8);
    headerLayout->setSpacing(8);

    auto *nameLabel = new QLabel(QStringLiteral("流水线名称"), headerCard_);
    pipelineNameInput_ = new quesail::ui::TextInput(headerCard_);
    pipelineNameInput_->setPlaceholderText(QStringLiteral("输入自动化流水线名称"));
    pipelineNameInput_->setText(pipeline_.name);
    pipelineNameInput_->setMinimumWidth(180);

    stopOnErrorCheck_ = new quesail::ui::CheckBox(QStringLiteral("出错即停止"), headerCard_);
    stopOnErrorCheck_->setChecked(true);

    newButton_ = new quesail::ui::Button(QStringLiteral("新建流水线"), QStringLiteral("automationNew"),
                                         quesail::ui::QuickActionIcon::Add, headerCard_);
    loadButton_ = new quesail::ui::Button(QStringLiteral("加载 JSON"), QStringLiteral("automationLoad"),
                                          quesail::ui::QuickActionIcon::Open, headerCard_);
    saveButton_ = new quesail::ui::Button(QStringLiteral("保存 JSON"), QStringLiteral("automationSave"),
                                          quesail::ui::QuickActionIcon::Save, headerCard_);
    runButton_ = new quesail::ui::PushButton(QStringLiteral("运行流水线"), headerCard_);
    runButton_->setObjectName(QStringLiteral("automationRun"));
    runButton_->setProperty("primary", true);
    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("automationStop"),
                                          quesail::ui::QuickActionIcon::Stop, headerCard_);

    headerLayout->addWidget(nameLabel);
    headerLayout->addWidget(pipelineNameInput_, 1);
    headerLayout->addWidget(stopOnErrorCheck_);
    headerLayout->addWidget(newButton_);
    headerLayout->addWidget(loadButton_);
    headerLayout->addWidget(saveButton_);
    validateButton_ = new quesail::ui::Button(QStringLiteral("预检验证"), QStringLiteral("automationValidate"),
                                              quesail::ui::QuickActionIcon::Check, headerCard_);
    cliButton_ = new quesail::ui::Button(QStringLiteral("CLI / CI 编排"), QStringLiteral("automationCliGuide"),
                                         quesail::ui::QuickActionIcon::Terminal, headerCard_);
    headerLayout->addWidget(validateButton_);
    headerLayout->addWidget(cliButton_);
    headerLayout->addWidget(runButton_);
    headerLayout->addWidget(stopButton_);
    rootLayout->addWidget(headerCard_);

    // Main splitter
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    // Left: step list
    auto *leftCard = new QFrame(mainSplitter_);
    quesail::ui::styleFlatPanel(leftCard);
    auto *leftLayout = new QVBoxLayout(leftCard);
    leftLayout->setContentsMargins(10, 10, 10, 10);
    leftLayout->setSpacing(8);

    auto *stepToolbar = new QHBoxLayout();
    stepToolbar->setSpacing(4);
    auto *stepsTitle = new QLabel(QStringLiteral("流水线步骤"), leftCard);
    stepsTitle->setObjectName(QStringLiteral("sectionTitle"));
    addStepButton_ = new quesail::ui::Button(QStringLiteral("添加步骤"), QStringLiteral("addAutomationStep"),
                                             quesail::ui::QuickActionIcon::Add, leftCard);
    removeStepButton_ = new quesail::ui::Button(QStringLiteral("删除步骤"), QStringLiteral("removeAutomationStep"),
                                                quesail::ui::QuickActionIcon::Remove, leftCard);
    moveUpButton_ = new quesail::ui::Button(QStringLiteral("上移"), QStringLiteral("moveStepUp"),
                                            quesail::ui::QuickActionIcon::Up, leftCard);
    moveDownButton_ = new quesail::ui::Button(QStringLiteral("下移"), QStringLiteral("moveStepDown"),
                                              quesail::ui::QuickActionIcon::Down, leftCard);
    stepToolbar->addWidget(stepsTitle);
    stepToolbar->addStretch();
    stepToolbar->addWidget(addStepButton_);
    stepToolbar->addWidget(removeStepButton_);
    stepToolbar->addWidget(moveUpButton_);
    stepToolbar->addWidget(moveDownButton_);
    leftLayout->addLayout(stepToolbar);

    stepModel_ = new StepListModel(&pipeline_, this);
    stepTable_ = new QTableView(leftCard);
    stepTable_->setModel(stepModel_);
    stepTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    stepTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    stepTable_->setAlternatingRowColors(true);
    stepTable_->verticalHeader()->setVisible(false);
    stepTable_->horizontalHeader()->setStretchLastSection(true);
    stepTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    stepTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    stepTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    stepTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    leftLayout->addWidget(stepTable_, 1);

    // Right: step editor + live markdown report
    rightSplitter_ = new QSplitter(Qt::Vertical, mainSplitter_);
    rightSplitter_->setChildrenCollapsible(false);

    editorCard_ = new QFrame(rightSplitter_);
    quesail::ui::styleFlatPanel(editorCard_);
    auto *editorOuter = new QVBoxLayout(editorCard_);
    editorOuter->setContentsMargins(12, 10, 12, 10);
    editorOuter->setSpacing(8);

    auto *editorHeader = new QHBoxLayout();
    auto *editorTitle = new QLabel(QStringLiteral("步骤配置"), editorCard_);
    editorTitle->setObjectName(QStringLiteral("sectionTitle"));
    stepEnabledCheck_ = new quesail::ui::CheckBox(QStringLiteral("启用此步骤"), editorCard_);
    failOnDriftCheck_ = new quesail::ui::CheckBox(QStringLiteral("检测到漂移时判定失败"), editorCard_);
    editorHeader->addWidget(editorTitle);
    editorHeader->addStretch();
    editorHeader->addWidget(failOnDriftCheck_);
    editorHeader->addWidget(stepEnabledCheck_);
    editorOuter->addLayout(editorHeader);

    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);

    stepNameInput_ = new quesail::ui::TextInput(editorCard_);
    stepNameInput_->setPlaceholderText(QStringLiteral("步骤名称"));

    stepKindSelect_ = new quesail::ui::Select(editorCard_);
    stepKindSelect_->addItem(quesail::automationStepKindLabel(quesail::AutomationStepKind::RunSqlScript),
                             static_cast<int>(quesail::AutomationStepKind::RunSqlScript));
    stepKindSelect_->addItem(quesail::automationStepKindLabel(quesail::AutomationStepKind::SchemaCompareCheck),
                             static_cast<int>(quesail::AutomationStepKind::SchemaCompareCheck));
    stepKindSelect_->addItem(quesail::automationStepKindLabel(quesail::AutomationStepKind::DataCompareCheck),
                             static_cast<int>(quesail::AutomationStepKind::DataCompareCheck));
    stepKindSelect_->addItem(quesail::automationStepKindLabel(quesail::AutomationStepKind::DataTransfer),
                             static_cast<int>(quesail::AutomationStepKind::DataTransfer));
    stepKindSelect_->addItem(quesail::automationStepKindLabel(quesail::AutomationStepKind::ExportQueryResult),
                             static_cast<int>(quesail::AutomationStepKind::ExportQueryResult));
    stepKindSelect_->addItem(quesail::automationStepKindLabel(quesail::AutomationStepKind::WebhookNotify),
                             static_cast<int>(quesail::AutomationStepKind::WebhookNotify));

    sourceConnSelect_ = new quesail::ui::Select(editorCard_);
    targetConnSelect_ = new quesail::ui::Select(editorCard_);
    sourceConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    targetConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    sourceDbInput_ = new quesail::ui::Select(editorCard_);
    sourceDbInput_->setObjectName(QStringLiteral("automationSourceDb"));
    sourceDbInput_->setEditable(true);
    sourceDbInput_->enableTextFilter();
    sourceDbInput_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    if (auto *le = sourceDbInput_->lineEdit())
        le->setPlaceholderText(QStringLiteral("数据库"));
    targetDbInput_ = new quesail::ui::Select(editorCard_);
    targetDbInput_->setObjectName(QStringLiteral("automationTargetDb"));
    targetDbInput_->setEditable(true);
    targetDbInput_->enableTextFilter();
    targetDbInput_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    if (auto *le = targetDbInput_->lineEdit())
        le->setPlaceholderText(QStringLiteral("数据库"));
    sourceSchemaInput_ = new quesail::ui::TextInput(editorCard_);
    sourceSchemaInput_->setPlaceholderText(QStringLiteral("可选 Schema / 数据库"));
    targetSchemaInput_ = new quesail::ui::TextInput(editorCard_);
    targetSchemaInput_->setPlaceholderText(QStringLiteral("目标 Schema / 数据库"));
    tableNameInput_ = new quesail::ui::TextInput(editorCard_);
    tableNameInput_->setPlaceholderText(QStringLiteral("表名（迁移可逗号分隔多表）"));

    maxRetriesInput_ = new quesail::ui::NumberInput(editorCard_);
    maxRetriesInput_->setRange(0, 10);
    maxRetriesInput_->setValue(0);

    sqlInput_ = new quesail::ui::MultiLineInput(editorCard_);
    sqlInput_->setPlaceholderText(QStringLiteral("输入 SQL 脚本、查询语句或本地 .sql 文件路径"));
    sqlInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlInput_->setMinimumHeight(88);

    browseSqlButton_ = new quesail::ui::Button(QStringLiteral("选择 SQL 文件"), QStringLiteral("browseSqlFile"),
                                               quesail::ui::QuickActionIcon::Open, editorCard_);

    exportPathInput_ = new quesail::ui::TextInput(editorCard_);
    exportPathInput_->setPlaceholderText(QStringLiteral("导出文件路径"));
    browseExportButton_ = new quesail::ui::Button(QStringLiteral("选择导出路径"), QStringLiteral("browseExportPath"),
                                                  quesail::ui::QuickActionIcon::Folder, editorCard_);

    exportFormatSelect_ = new quesail::ui::Select(editorCard_);
    exportFormatSelect_->addItem(QStringLiteral("CSV"), static_cast<int>(quesail::ResultExportFormat::Csv));
    exportFormatSelect_->addItem(QStringLiteral("JSON"), static_cast<int>(quesail::ResultExportFormat::Json));
    exportFormatSelect_->addItem(QStringLiteral("SQL"), static_cast<int>(quesail::ResultExportFormat::Sql));
    exportFormatSelect_->addItem(QStringLiteral("XLSX"), static_cast<int>(quesail::ResultExportFormat::Xlsx));
    exportFormatSelect_->addItem(QStringLiteral("Markdown"), static_cast<int>(quesail::ResultExportFormat::Markdown));
    exportFormatSelect_->addItem(QStringLiteral("HTML"), static_cast<int>(quesail::ResultExportFormat::Html));
    exportFormatSelect_->addItem(QStringLiteral("NDJSON"), static_cast<int>(quesail::ResultExportFormat::Ndjson));

    targetConnLabel_ = new QLabel(QStringLiteral("目标连接"), editorCard_);
    sourceDbLabel_ = new QLabel(QStringLiteral("源数据库"), editorCard_);
    targetDbLabel_ = new QLabel(QStringLiteral("目标数据库"), editorCard_);
    sourceSchemaLabel_ = new QLabel(QStringLiteral("源 Schema"), editorCard_);
    targetSchemaLabel_ = new QLabel(QStringLiteral("目标 Schema"), editorCard_);
    tableNameLabel_ = new QLabel(QStringLiteral("目标表名"), editorCard_);
    sqlLabel_ = new QLabel(QStringLiteral("SQL / 路径"), editorCard_);
    exportPathLabel_ = new QLabel(QStringLiteral("输出文件"), editorCard_);
    exportFormatLabel_ = new QLabel(QStringLiteral("导出格式"), editorCard_);
    webhookUrlLabel_ = new QLabel(QStringLiteral("Webhook URL"), editorCard_);

    runConditionSelect_ = new quesail::ui::Select(editorCard_);
    runConditionSelect_->setObjectName(QStringLiteral("automationStepCondition"));
    runConditionSelect_->addItem(quesail::automationStepConditionLabel(quesail::AutomationStepCondition::OnSuccess),
                                 static_cast<int>(quesail::AutomationStepCondition::OnSuccess));
    runConditionSelect_->addItem(quesail::automationStepConditionLabel(quesail::AutomationStepCondition::OnFailure),
                                 static_cast<int>(quesail::AutomationStepCondition::OnFailure));
    runConditionSelect_->addItem(quesail::automationStepConditionLabel(quesail::AutomationStepCondition::Always),
                                 static_cast<int>(quesail::AutomationStepCondition::Always));

    dependsOnSelect_ = new quesail::ui::Select(editorCard_);
    dependsOnSelect_->setObjectName(QStringLiteral("automationStepDependsOn"));

    webhookUrlInput_ = new quesail::ui::TextInput(editorCard_);
    webhookUrlInput_->setObjectName(QStringLiteral("automationWebhookUrl"));
    webhookUrlInput_->setPlaceholderText(QStringLiteral("https://example.com/hook"));

    grid->addWidget(new QLabel(QStringLiteral("步骤名称"), editorCard_), 0, 0);
    grid->addWidget(stepNameInput_, 0, 1);
    grid->addWidget(new QLabel(QStringLiteral("步骤类型"), editorCard_), 0, 2);
    grid->addWidget(stepKindSelect_, 0, 3);

    grid->addWidget(new QLabel(QStringLiteral("源连接"), editorCard_), 1, 0);
    grid->addWidget(sourceConnSelect_, 1, 1);
    grid->addWidget(targetConnLabel_, 1, 2);
    grid->addWidget(targetConnSelect_, 1, 3);

    grid->addWidget(sourceDbLabel_, 2, 0);
    grid->addWidget(sourceDbInput_, 2, 1);
    grid->addWidget(targetDbLabel_, 2, 2);
    grid->addWidget(targetDbInput_, 2, 3);

    grid->addWidget(sourceSchemaLabel_, 3, 0);
    grid->addWidget(sourceSchemaInput_, 3, 1);
    grid->addWidget(targetSchemaLabel_, 3, 2);
    grid->addWidget(targetSchemaInput_, 3, 3);

    grid->addWidget(tableNameLabel_, 4, 0);
    grid->addWidget(tableNameInput_, 4, 1);
    grid->addWidget(new QLabel(QStringLiteral("失败重试次数"), editorCard_), 4, 2);
    grid->addWidget(maxRetriesInput_, 4, 3);
    grid->addWidget(new QLabel(QStringLiteral("执行条件"), editorCard_), 7, 0);
    grid->addWidget(runConditionSelect_, 7, 1);
    grid->addWidget(new QLabel(QStringLiteral("依赖步骤"), editorCard_), 7, 2);
    grid->addWidget(dependsOnSelect_, 7, 3);
    grid->addWidget(webhookUrlLabel_, 8, 0);
    grid->addWidget(webhookUrlInput_, 8, 1, 1, 3);

    auto *sqlHeaderCol = new QVBoxLayout();
    sqlHeaderCol->setSpacing(4);
    sqlHeaderCol->addWidget(sqlLabel_);
    sqlHeaderCol->addWidget(browseSqlButton_);
    sqlHeaderCol->addStretch();
    grid->addLayout(sqlHeaderCol, 5, 0);
    grid->addWidget(sqlInput_, 5, 1, 1, 3);

    auto *exportRow = new QHBoxLayout();
    exportRow->setSpacing(6);
    exportRow->addWidget(exportPathInput_, 1);
    exportRow->addWidget(browseExportButton_);
    grid->addWidget(exportPathLabel_, 6, 0);
    grid->addLayout(exportRow, 6, 1);
    grid->addWidget(exportFormatLabel_, 6, 2);
    grid->addWidget(exportFormatSelect_, 6, 3);

    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);
    editorOuter->addLayout(grid, 1);

    // Report card
    reportCard_ = new QFrame(rightSplitter_);
    quesail::ui::styleFlatPanel(reportCard_);
    auto *reportLayout = new QVBoxLayout(reportCard_);
    reportLayout->setContentsMargins(12, 10, 12, 10);
    reportLayout->setSpacing(8);

    auto *reportBar = new QHBoxLayout();
    reportBar->setSpacing(8);
    auto *reportTitle = new QLabel(QStringLiteral("执行报告预览 (Markdown)"), reportCard_);
    reportTitle->setObjectName(QStringLiteral("sectionTitle"));
    statusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("就绪"), QStringLiteral("default"), reportCard_);
    statusLabel_ = new quesail::ui::SingleLineStatusLabel(QStringLiteral("添加并配置步骤后点击运行流水线"), reportCard_);
    copyReportButton_ = new quesail::ui::Button(QStringLiteral("复制报告"), QStringLiteral("copyAutomationReport"),
                                                quesail::ui::QuickActionIcon::Copy, reportCard_);
    exportReportButton_ = new quesail::ui::Button(QStringLiteral("导出报告"), QStringLiteral("exportAutomationReport"),
                                                  quesail::ui::QuickActionIcon::Export, reportCard_);
    reportBar->addWidget(reportTitle);
    reportBar->addWidget(statusBadge_);
    reportBar->addWidget(statusLabel_, 1);
    reportBar->addWidget(copyReportButton_);
    reportBar->addWidget(exportReportButton_);
    reportLayout->addLayout(reportBar);

    progressBar_ = new QProgressBar(reportCard_);
    progressBar_->setRange(0, 1);
    progressBar_->setValue(0);
    progressBar_->setTextVisible(false);
    progressBar_->setFixedHeight(6);
    reportLayout->addWidget(progressBar_);

    reportPreview_ = new QPlainTextEdit(reportCard_);
    reportPreview_->setReadOnly(true);
    reportPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    reportPreview_->setPlainText(QStringLiteral("# 自动化流水线报告\n\n尚未执行流水线。"));
    reportLayout->addWidget(reportPreview_, 1);

    mainSplitter_->addWidget(leftCard);
    mainSplitter_->addWidget(rightSplitter_);
    mainSplitter_->setStretchFactor(0, 4);
    mainSplitter_->setStretchFactor(1, 6);
    rightSplitter_->setStretchFactor(0, 5);
    rightSplitter_->setStretchFactor(1, 5);

    rootLayout->addWidget(mainSplitter_, 1);

    // Signal wiring
    connect(pipelineNameInput_, &QLineEdit::textChanged, this, [this](const QString &text) {
        pipeline_.name = text;
    });
    connect(stopOnErrorCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        pipeline_.stopOnError = checked;
    });

    connect(newButton_, &QToolButton::clicked, this, &AutomationPane::createNewPipeline);
    connect(loadButton_, &QToolButton::clicked, this, &AutomationPane::loadPipelineFromFile);
    connect(saveButton_, &QToolButton::clicked, this, &AutomationPane::savePipelineToFile);
    connect(runButton_, &QPushButton::clicked, this, &AutomationPane::startRun);
    connect(stopButton_, &QToolButton::clicked, this, &AutomationPane::stopRun);
    connect(validateButton_, &QToolButton::clicked, this, &AutomationPane::validatePipeline);
    connect(cliButton_, &QToolButton::clicked, this, &AutomationPane::showCliOrchestrationDialog);

    connect(addStepButton_, &QToolButton::clicked, this, &AutomationPane::addStep);
    connect(removeStepButton_, &QToolButton::clicked, this, &AutomationPane::removeSelectedStep);
    connect(moveUpButton_, &QToolButton::clicked, this, [this] { moveSelectedStep(-1); });
    connect(moveDownButton_, &QToolButton::clicked, this, [this] { moveSelectedStep(1); });

    connect(stepTable_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onStepSelectionChanged(); });
    connect(stepModel_, &QAbstractItemModel::dataChanged, this, [this](const QModelIndex &tl, const QModelIndex &) {
        if (!loadingEditor_ && tl.isValid() && tl.row() == activeRow_ && tl.column() == 0) {
            QSignalBlocker b(stepEnabledCheck_);
            stepEnabledCheck_->setChecked(pipeline_.steps[activeRow_].enabled);
        }
    });

    auto bindEditorUpdate = [this] { saveEditorToStep(); };
    connect(stepEnabledCheck_, &QCheckBox::toggled, this, bindEditorUpdate);
    connect(stepNameInput_, &QLineEdit::textChanged, this, bindEditorUpdate);
    connect(stepKindSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        saveEditorToStep();
        updateEditorVisibilityForKind();
    });
    connect(sourceConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        saveEditorToStep();
        updateEditorVisibilityForKind();
        fetchEndpointDatabasesAsync(false);
    });
    connect(targetConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        saveEditorToStep();
        updateEditorVisibilityForKind();
        fetchEndpointDatabasesAsync(true);
    });
    connect(sourceDbInput_, &QComboBox::editTextChanged, this, bindEditorUpdate);
    connect(targetDbInput_, &QComboBox::editTextChanged, this, bindEditorUpdate);
    connect(sourceDbInput_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, bindEditorUpdate);
    connect(targetDbInput_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, bindEditorUpdate);
    connect(sourceSchemaInput_, &QLineEdit::textChanged, this, bindEditorUpdate);
    connect(targetSchemaInput_, &QLineEdit::textChanged, this, bindEditorUpdate);
    connect(tableNameInput_, &QLineEdit::textChanged, this, bindEditorUpdate);
    connect(sqlInput_, &QPlainTextEdit::textChanged, this, bindEditorUpdate);
    connect(exportPathInput_, &QLineEdit::textChanged, this, bindEditorUpdate);
    connect(exportFormatSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, bindEditorUpdate);
    connect(failOnDriftCheck_, &QCheckBox::toggled, this, bindEditorUpdate);
    connect(maxRetriesInput_, QOverload<int>::of(&QSpinBox::valueChanged), this, bindEditorUpdate);
    connect(runConditionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, bindEditorUpdate);
    connect(dependsOnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, bindEditorUpdate);
    connect(webhookUrlInput_, &QLineEdit::textChanged, this, bindEditorUpdate);

    connect(browseSqlButton_, &QToolButton::clicked, this, &AutomationPane::chooseSqlFile);
    connect(browseExportButton_, &QToolButton::clicked, this, &AutomationPane::chooseExportFile);
    connect(copyReportButton_, &QToolButton::clicked, this, &AutomationPane::copyReport);
    connect(exportReportButton_, &QToolButton::clicked, this, &AutomationPane::exportReport);

    // Seed with one initial step so users can start immediately.
    addStep();
    updateActionStates();
}

AutomationPane::~AutomationPane() {
    if (activeCancel_)
        activeCancel_->store(true);
    joinWorkerIfNeeded();
}

void AutomationPane::joinWorkerIfNeeded() {
    if (workerThread_.joinable())
        workerThread_.join();
}

void AutomationPane::showEvent(QShowEvent *event) {
    WorkspacePane::showEvent(event);
    if (!connectionsPopulatedOnce_ && connectionsProvider)
        refreshConnections();
}

void AutomationPane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateActionStates();
}

QVector<quesail::ConnectionProfile> AutomationPane::fetchConnections() const {
    if (!connectionsProvider)
        return {};
    return connectionsProvider();
}

void AutomationPane::populateConnectionCombo(quesail::ui::Select *combo, const QString &preferredId) {
    QSignalBlocker blocker(combo);
    combo->clear();
    const auto conns = fetchConnections();
    for (const auto &c : conns) {
        if (quesail::isCommandDatabase(c.driver) || quesail::isNonDatabaseConnection(c.driver))
            continue;
        const QString label = c.name.isEmpty() ? c.database : c.name;
        combo->addItem(quesail::ui::connectionListIcon(c.driver), label, c.id);
    }
    if (!preferredId.isEmpty()) {
        const int idx = combo->findData(preferredId);
        if (idx >= 0)
            combo->setCurrentIndex(idx);
    }
}

void AutomationPane::refreshConnections() {
    connectionsPopulatedOnce_ = true;
    const auto conns = fetchConnections();
    QHash<QString, QString> names;
    for (const auto &c : conns)
        names.insert(c.id, c.name.isEmpty() ? c.database : c.name);
    stepModel_->setConnectionNames(names);

    const QString curSrc = (activeRow_ >= 0 && activeRow_ < pipeline_.steps.size())
                               ? pipeline_.steps[activeRow_].connectionId
                               : sourceConnSelect_->currentData().toString();
    const QString curDst = (activeRow_ >= 0 && activeRow_ < pipeline_.steps.size())
                               ? pipeline_.steps[activeRow_].targetConnectionId
                               : targetConnSelect_->currentData().toString();
    populateConnectionCombo(sourceConnSelect_, curSrc);
    populateConnectionCombo(targetConnSelect_, curDst);

    if (activeRow_ >= 0 && activeRow_ < pipeline_.steps.size())
        loadStepIntoEditor(activeRow_);
}

quesail::AutomationPipeline AutomationPane::pipeline() const {
    return pipeline_;
}

void AutomationPane::setPipeline(const quesail::AutomationPipeline &pipeline) {
    if (running_)
        return;
    pipeline_ = pipeline;
    {
        QSignalBlocker b1(pipelineNameInput_);
        QSignalBlocker b2(stopOnErrorCheck_);
        pipelineNameInput_->setText(pipeline_.name);
        stopOnErrorCheck_->setChecked(pipeline_.stopOnError);
    }
    activeRow_ = -1;
    stepModel_->resetAll();
    if (!pipeline_.steps.isEmpty()) {
        stepTable_->selectRow(0);
        loadStepIntoEditor(0);
    } else {
        loadStepIntoEditor(-1);
    }
    updateActionStates();
}

void AutomationPane::createNewPipeline() {
    if (running_ || externalBusy_)
        return;
    quesail::AutomationPipeline fresh;
    fresh.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    fresh.name = QStringLiteral("新建自动化流水线");
    fresh.stopOnError = true;
    setPipeline(fresh);
    addStep();
}

void AutomationPane::loadPipelineFromFile() {
    if (running_ || externalBusy_)
        return;
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("加载流水线配置"), quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("JSON 文件 (*.json);;所有文件 (*)"));
    if (path.isEmpty())
        return;

    quesail::AutomationPipeline loaded;
    QString err;
    if (!quesail::loadAutomationPipelineFile(path, loaded, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("加载流水线失败"), err);
        return;
    }
    setPipeline(loaded);
    refreshConnections();
    statusLabel_->setText(quesail::trText(QStringLiteral("已加载流水线：%1")).arg(path));
}

void AutomationPane::savePipelineToFile() {
    if (running_ || externalBusy_)
        return;
    saveEditorToStep();
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("保存流水线配置"),
        quesail::ui::defaultSaveFilePath(this, QStringLiteral("pipeline.json")),
        QStringLiteral("JSON 文件 (*.json)"));
    if (path.isEmpty())
        return;

    QString err;
    if (!quesail::saveAutomationPipelineFile(path, pipeline_, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("保存流水线失败"), err);
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已保存流水线到 %1")).arg(path));
}

void AutomationPane::addStep() {
    if (running_ || externalBusy_)
        return;
    quesail::AutomationStep step;
    step.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    step.name = quesail::trText(QStringLiteral("步骤 %1")).arg(++stepCounter_);
    step.kind = quesail::AutomationStepKind::RunSqlScript;
    const auto conns = fetchConnections();
    if (!conns.isEmpty())
        step.connectionId = conns.first().id;

    const int insertRow = pipeline_.steps.size();
    pipeline_.steps.append(std::move(step));
    stepModel_->resetAll();
    stepTable_->selectRow(insertRow);
    loadStepIntoEditor(insertRow);
    updateActionStates();
}

void AutomationPane::removeSelectedStep() {
    if (running_ || externalBusy_)
        return;
    const int row = selectedStepRow();
    if (row < 0 || row >= pipeline_.steps.size())
        return;
    pipeline_.steps.removeAt(row);
    activeRow_ = -1;
    stepModel_->resetAll();
    if (!pipeline_.steps.isEmpty()) {
        const int nextRow = qMin(row, pipeline_.steps.size() - 1);
        stepTable_->selectRow(nextRow);
        loadStepIntoEditor(nextRow);
    } else {
        loadStepIntoEditor(-1);
    }
    updateActionStates();
}

void AutomationPane::moveSelectedStep(int delta) {
    if (running_ || externalBusy_)
        return;
    const int row = selectedStepRow();
    const int target = row + delta;
    if (row < 0 || target < 0 || target >= pipeline_.steps.size())
        return;
    saveEditorToStep();
    pipeline_.steps.swapItemsAt(row, target);
    activeRow_ = target;
    stepModel_->resetAll();
    stepTable_->selectRow(target);
    loadStepIntoEditor(target);
    updateActionStates();
}

int AutomationPane::selectedStepRow() const {
    const auto idx = stepTable_->currentIndex();
    return idx.isValid() ? idx.row() : -1;
}

void AutomationPane::onStepSelectionChanged() {
    const int row = selectedStepRow();
    if (row == activeRow_)
        return;
    loadStepIntoEditor(row);
    updateActionStates();
}

void AutomationPane::loadStepIntoEditor(int row) {
    loadingEditor_ = true;
    activeRow_ = (row >= 0 && row < pipeline_.steps.size()) ? row : -1;

    const bool hasRow = activeRow_ >= 0;
    editorCard_->setEnabled(hasRow && !running_ && !externalBusy_);

    QSignalBlocker b1(stepEnabledCheck_);
    QSignalBlocker b2(stepNameInput_);
    QSignalBlocker b3(stepKindSelect_);
    QSignalBlocker b4(sourceConnSelect_);
    QSignalBlocker b5(targetConnSelect_);
    QSignalBlocker b5a(sourceDbInput_);
    QSignalBlocker b5b(targetDbInput_);
    QSignalBlocker b6(sourceSchemaInput_);
    QSignalBlocker b7(targetSchemaInput_);
    QSignalBlocker b8(tableNameInput_);
    QSignalBlocker b9(sqlInput_);
    QSignalBlocker b10(exportPathInput_);
    QSignalBlocker b11(exportFormatSelect_);
    QSignalBlocker b12(failOnDriftCheck_);
    QSignalBlocker b13(maxRetriesInput_);
    QSignalBlocker b14(runConditionSelect_);
    QSignalBlocker b15(dependsOnSelect_);
    QSignalBlocker b16(webhookUrlInput_);

    dependsOnSelect_->clear();
    dependsOnSelect_->addItem(quesail::trText(QStringLiteral("无（按顺序）")), QString{});
    for (int i = 0; i < activeRow_; ++i) {
        const auto &prev = pipeline_.steps.at(i);
        if (!prev.id.trimmed().isEmpty()) {
            const QString label = prev.name.trimmed().isEmpty() ? prev.id : prev.name.trimmed();
            dependsOnSelect_->addItem(label, prev.id);
        }
    }

    if (!hasRow) {
        stepEnabledCheck_->setChecked(false);
        stepNameInput_->clear();
        sourceDbInput_->clear();
        sourceDbInput_->setCurrentText({});
        targetDbInput_->clear();
        targetDbInput_->setCurrentText({});
        sourceSchemaInput_->clear();
        targetSchemaInput_->clear();
        tableNameInput_->clear();
        sqlInput_->clear();
        exportPathInput_->clear();
        webhookUrlInput_->clear();
        failOnDriftCheck_->setChecked(false);
        maxRetriesInput_->setValue(0);
        loadingEditor_ = false;
        updateEditorVisibilityForKind();
        return;
    }

    const auto &step = pipeline_.steps.at(activeRow_);
    stepEnabledCheck_->setChecked(step.enabled);
    stepNameInput_->setText(step.name);

    const int kindIdx = stepKindSelect_->findData(static_cast<int>(step.kind));
    if (kindIdx >= 0)
        stepKindSelect_->setCurrentIndex(kindIdx);

    populateConnectionCombo(sourceConnSelect_, step.connectionId);
    populateConnectionCombo(targetConnSelect_, step.targetConnectionId);

    sourceDbInput_->clear();
    if (!step.sourceDatabase.isEmpty())
        sourceDbInput_->addItem(step.sourceDatabase, step.sourceDatabase);
    sourceDbInput_->setCurrentText(step.sourceDatabase);
    targetDbInput_->clear();
    if (!step.targetDatabase.isEmpty())
        targetDbInput_->addItem(step.targetDatabase, step.targetDatabase);
    targetDbInput_->setCurrentText(step.targetDatabase);
    sourceSchemaInput_->setText(step.sourceSchema);
    targetSchemaInput_->setText(step.targetSchema);
    tableNameInput_->setText(step.tableName);
    sqlInput_->setPlainText(step.sqlOrPath);
    exportPathInput_->setText(step.exportPath);
    webhookUrlInput_->setText(step.webhookUrl);
    const int condIdx = runConditionSelect_->findData(static_cast<int>(step.runCondition));
    if (condIdx >= 0)
        runConditionSelect_->setCurrentIndex(condIdx);
    const int depIdx = dependsOnSelect_->findData(step.dependsOnStepId);
    dependsOnSelect_->setCurrentIndex(depIdx >= 0 ? depIdx : 0);

    const int fmtIdx = exportFormatSelect_->findData(static_cast<int>(step.exportFormat));
    if (fmtIdx >= 0)
        exportFormatSelect_->setCurrentIndex(fmtIdx);

    failOnDriftCheck_->setChecked(step.failOnDrift);
    maxRetriesInput_->setValue(qBound(0, step.maxRetries, 10));

    loadingEditor_ = false;
    updateEditorVisibilityForKind();
    fetchEndpointDatabasesAsync(false);
    fetchEndpointDatabasesAsync(true);
}

void AutomationPane::saveEditorToStep() {
    if (loadingEditor_ || activeRow_ < 0 || activeRow_ >= pipeline_.steps.size())
        return;

    auto &step = pipeline_.steps[activeRow_];
    step.enabled = stepEnabledCheck_->isChecked();
    step.name = stepNameInput_->text();
    step.kind = static_cast<quesail::AutomationStepKind>(stepKindSelect_->currentData().toInt());
    if (sourceConnSelect_->currentIndex() >= 0)
        step.connectionId = sourceConnSelect_->currentData().toString();
    if (targetConnSelect_->currentIndex() >= 0)
        step.targetConnectionId = targetConnSelect_->currentData().toString();
    step.sourceDatabase = sourceDbInput_->currentText().trimmed();
    step.targetDatabase = targetDbInput_->currentText().trimmed();
    step.sourceSchema = sourceSchemaInput_->text();
    step.targetSchema = targetSchemaInput_->text();
    step.tableName = tableNameInput_->text();
    step.sqlOrPath = sqlInput_->toPlainText();
    step.exportPath = exportPathInput_->text();
    step.exportFormat = static_cast<quesail::ResultExportFormat>(exportFormatSelect_->currentData().toInt());
    step.failOnDrift = failOnDriftCheck_->isChecked();
    step.maxRetries = maxRetriesInput_->value();
    step.runCondition = static_cast<quesail::AutomationStepCondition>(runConditionSelect_->currentData().toInt());
    step.dependsOnStepId = dependsOnSelect_->currentData().toString();
    step.webhookUrl = webhookUrlInput_->text().trimmed();

    stepModel_->notifyRowUpdated(activeRow_);
}

void AutomationPane::updateEditorVisibilityForKind() {
    const auto kindVal = (activeRow_ >= 0 && activeRow_ < pipeline_.steps.size())
                             ? pipeline_.steps.at(activeRow_).kind
                             : static_cast<quesail::AutomationStepKind>(stepKindSelect_->currentData().toInt());

    const bool needsTarget = (kindVal == quesail::AutomationStepKind::SchemaCompareCheck ||
                              kindVal == quesail::AutomationStepKind::DataCompareCheck ||
                              kindVal == quesail::AutomationStepKind::DataTransfer);
    const bool needsTable = (kindVal == quesail::AutomationStepKind::DataCompareCheck ||
                             kindVal == quesail::AutomationStepKind::DataTransfer ||
                             kindVal == quesail::AutomationStepKind::ExportQueryResult);
    const bool needsSql = (kindVal == quesail::AutomationStepKind::RunSqlScript ||
                           kindVal == quesail::AutomationStepKind::ExportQueryResult ||
                           kindVal == quesail::AutomationStepKind::WebhookNotify);
    const bool needsExport = (kindVal == quesail::AutomationStepKind::ExportQueryResult);
    const bool needsWebhook = (kindVal == quesail::AutomationStepKind::WebhookNotify);
    const bool needsDrift = (kindVal == quesail::AutomationStepKind::SchemaCompareCheck ||
                             kindVal == quesail::AutomationStepKind::DataCompareCheck);
    if (webhookUrlLabel_) webhookUrlLabel_->setVisible(needsWebhook);
    if (webhookUrlInput_) webhookUrlInput_->setVisible(needsWebhook);

    const auto conns = fetchConnections();
    auto findSpec = [&conns](const QString &id) -> quesail::ScopeNamespaceSpec {
        for (const auto &c : conns) {
            if (c.id == id)
                return quesail::scopeNamespaceSpec(c);
        }
        return {};
    };
    const auto srcSpec = findSpec(sourceConnSelect_->currentData().toString());
    const auto dstSpec = findSpec(targetConnSelect_->currentData().toString());
    const bool srcTwoLevel = srcSpec.hasDatabase && srcSpec.hasSchema;
    const bool dstTwoLevel = dstSpec.hasDatabase && dstSpec.hasSchema;
    const bool srcDbOnly = srcSpec.hasDatabase && !srcSpec.hasSchema;
    const bool dstDbOnly = dstSpec.hasDatabase && !dstSpec.hasSchema;
    const bool showSrcDb = !needsWebhook && (srcTwoLevel || !sourceDbInput_->currentText().trimmed().isEmpty());
    const bool showDstDb = needsTarget && (dstTwoLevel || !targetDbInput_->currentText().trimmed().isEmpty());

    sourceDbLabel_->setVisible(showSrcDb);
    sourceDbInput_->setVisible(showSrcDb);
    sourceSchemaLabel_->setVisible(!needsWebhook);
    sourceSchemaLabel_->setText(srcDbOnly ? QStringLiteral("源数据库") : QStringLiteral("源 Schema"));
    sourceSchemaInput_->setVisible(!needsWebhook);

    targetConnLabel_->setVisible(needsTarget);
    targetConnSelect_->setVisible(needsTarget);
    targetDbLabel_->setVisible(showDstDb);
    targetDbInput_->setVisible(showDstDb);
    targetSchemaLabel_->setVisible(needsTarget);
    targetSchemaLabel_->setText(dstDbOnly ? QStringLiteral("目标数据库") : QStringLiteral("目标 Schema"));
    targetSchemaInput_->setVisible(needsTarget);

    tableNameLabel_->setVisible(needsTable);
    tableNameInput_->setVisible(needsTable);

    sqlLabel_->setVisible(needsSql);
    browseSqlButton_->setVisible(kindVal == quesail::AutomationStepKind::RunSqlScript);
    sqlInput_->setVisible(needsSql);

    exportPathLabel_->setVisible(needsExport);
    exportPathInput_->setVisible(needsExport);
    browseExportButton_->setVisible(needsExport);
    exportFormatLabel_->setVisible(needsExport);
    exportFormatSelect_->setVisible(needsExport);

    failOnDriftCheck_->setVisible(needsDrift);
}

void AutomationPane::fetchEndpointDatabasesAsync(bool isTarget) {
    quesail::ui::Select *connSelect = isTarget ? targetConnSelect_ : sourceConnSelect_;
    quesail::ui::Select *dbInput = isTarget ? targetDbInput_ : sourceDbInput_;
    if (!connSelect || !dbInput)
        return;
    const QString profileId = connSelect->currentData().toString();
    if (profileId.isEmpty())
        return;
    const auto conns = fetchConnections();
    quesail::ConnectionProfile probe;
    bool found = false;
    for (const auto &c : conns) {
        if (c.id == profileId) {
            probe = c;
            found = true;
            break;
        }
    }
    if (!found)
        return;
    const auto spec = quesail::scopeNamespaceSpec(probe);
    if (!(spec.hasDatabase && spec.hasSchema))
        return;
    if (!quesail::tryPrepareSilentCredentials(probe))
        return;
    quint64 &genRef = isTarget ? targetDbFetchGen_ : sourceDbFetchGen_;
    const quint64 gen = ++genRef;
    QPointer<AutomationPane> self(this);
    quesail::ui::ScopeCatalogService::instance().fetchDatabases(
        probe, true, this,
        [self, isTarget, gen, profileId](const quesail::ui::ScopeListResult &res) {
            if (!self)
                return;
            const quint64 curGen = isTarget ? self->targetDbFetchGen_ : self->sourceDbFetchGen_;
            quesail::ui::Select *curConn = isTarget ? self->targetConnSelect_ : self->sourceConnSelect_;
            quesail::ui::Select *curDb = isTarget ? self->targetDbInput_ : self->sourceDbInput_;
            if (gen != curGen || !curConn || !curDb || curConn->currentData().toString() != profileId)
                return;
            if (!res.error.isEmpty() || res.items.isEmpty())
                return;
            const QString keepText = curDb->currentText();
            const QSignalBlocker blocker(curDb);
            curDb->clear();
            const QIcon dbIcon = quesail::ui::objectIcon(QStringLiteral("database"));
            for (int i = 0; i < int(res.items.size()); ++i)
                curDb->addItem(dbIcon, res.items.at(i), res.items.at(i));
            curDb->setCurrentText(keepText);
        });
}

void AutomationPane::chooseSqlFile() {
    if (running_ || externalBusy_)
        return;
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 SQL 脚本文件"),
        quesail::ui::defaultOpenDirectory(this, sqlInput_->toPlainText().trimmed()),
        QStringLiteral("SQL 文件 (*.sql);;所有文件 (*)"));
    if (!path.isEmpty())
        sqlInput_->setPlainText(path);
}

void AutomationPane::chooseExportFile() {
    if (running_ || externalBusy_)
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("选择结果输出路径"),
        quesail::ui::defaultSaveFilePath(this, QStringLiteral("result.csv"), exportPathInput_->text()),
        QStringLiteral("所有文件 (*)"));
    if (!path.isEmpty())
        exportPathInput_->setText(path);
}

void AutomationPane::startRun() {
    if (running_ || externalBusy_)
        return;
    saveEditorToStep();
    if (pipeline_.steps.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("运行流水线"),
                                                QStringLiteral("请先添加至少一个自动化步骤。"));
        return;
    }

    joinWorkerIfNeeded();

    // Snapshot connection profiles on the GUI thread before spawning worker std::thread.
    QHash<QString, quesail::ConnectionProfile> snapshot;
    for (const auto &c : fetchConnections())
        snapshot.insert(c.id, c);

    const quesail::AutomationPipeline pipelineCopy = pipeline_;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;

    running_ = true;
    progressBar_->setRange(0, qMax(1, pipelineCopy.steps.size()));
    progressBar_->setValue(0);
    statusBadge_->setText(QStringLiteral("运行中"));
    statusLabel_->setText(QStringLiteral("正在启动自动化流水线"));
    reportPreview_->setPlainText(quesail::trText(QStringLiteral("# 自动化流水线执行中\n\n正在顺序执行 %1 个步骤"))
                                     .arg(pipelineCopy.steps.size()));
    updateActionStates();

    const QPointer<AutomationPane> self(this);
    workerThread_ = std::thread([self, pipelineCopy, snapshot, cancel]() {
        const quesail::ProfileResolver resolver = [snapshot](const QString &id, quesail::ConnectionProfile &out) -> bool {
            const auto it = snapshot.constFind(id);
            if (it == snapshot.constEnd())
                return false;
            out = it.value();
            return true;
        };

        quesail::AutomationRunReport report;
        quesail::ui::safeRunWorker(
            "automation",
            [&]() {
                report = quesail::runAutomationPipeline(
                    pipelineCopy,
                    resolver,
                    cancel,
                    [self, cancel](int done, int total, const QString &stepName) {
                        if (cancel && cancel->load())
                            return;
                        quesail::ui::postToGui(self, [self, done, total, stepName] {
                            if (!self->running_)
                                return;
                            self->progressBar_->setRange(0, qMax(1, total));
                            self->progressBar_->setValue(qBound(0, done, total));
                            self->statusLabel_->setText(
                                quesail::trText(QStringLiteral("正在执行 (%1/%2)：%3")).arg(done).arg(total).arg(stepName));
                        });
                    });
            },
            [&](const QString &err) {
                report.success = false;
                report.error = err;
            });

        quesail::ui::postToGui(self, [self, report = std::move(report)]() mutable {
            self->joinWorkerIfNeeded();
            self->running_ = false;
            self->activeCancel_.reset();
            self->lastReport_ = std::move(report);

            self->progressBar_->setRange(0, qMax(1, self->lastReport_.stepReports.size()));
            self->progressBar_->setValue(self->lastReport_.stepReports.size());

            if (self->lastReport_.cancelled) {
                self->statusBadge_->setText(QStringLiteral("已取消"));
                self->statusLabel_->setText(
                    quesail::trText(QStringLiteral("流水线已停止（%1 ms）")).arg(self->lastReport_.totalElapsedMs));
            } else if (self->lastReport_.success) {
                self->statusBadge_->setText(QStringLiteral("成功"));
                self->statusLabel_->setText(
                    quesail::trText(QStringLiteral("全部步骤执行完成（%1 ms）")).arg(self->lastReport_.totalElapsedMs));
            } else {
                self->statusBadge_->setText(QStringLiteral("失败"));
                self->statusLabel_->setText(self->lastReport_.error.isEmpty()
                                                ? QStringLiteral("流水线执行失败")
                                                : self->lastReport_.error);
            }

            self->reportPreview_->setPlainText(quesail::formatAutomationReportMarkdown(self->lastReport_));
            self->updateActionStates();
        });
    });
}

void AutomationPane::stopRun() {
    if (!running_ || !activeCancel_)
        return;
    activeCancel_->store(true);
    statusBadge_->setText(QStringLiteral("停止中"));
    statusLabel_->setText(QStringLiteral("正在停止当前步骤"));
    stopButton_->setEnabled(false);
}

void AutomationPane::validatePipeline() {
    saveEditorToStep();
    const auto conns = fetchConnections();
    auto resolver = [&conns](const QString &id, quesail::ConnectionProfile &out) -> bool {
        for (int i = 0; i < conns.size(); ++i) {
            if (conns.at(i).id == id || conns.at(i).name == id) { out = conns.at(i); return true; }
        }
        return false;
    };
    const auto val = quesail::validateAutomationPipeline(pipeline_, resolver);
    QStringList lines;
    if (val.valid) {
        lines << quesail::trText(QStringLiteral("# 流水线预检通过"));
        const auto dry = quesail::runAutomationPipelineWithOptions(pipeline_, resolver, {}, true);
        lines << QString() << quesail::formatAutomationReportMarkdown(dry);
        statusLabel_->setText(quesail::trText(QStringLiteral("预检通过（%1 个问题/提示）")).arg(val.issues.size()));
    } else {
        lines << quesail::trText(QStringLiteral("# 流水线预检失败"));
        statusLabel_->setText(quesail::trText(QStringLiteral("预检发现 %1 项问题")).arg(val.issues.size()));
    }
    for (int i = 0; i < val.issues.size(); ++i) {
        const auto &iss = val.issues.at(i);
        lines << quesail::trText(QStringLiteral("- [%1] %2: %3"))
                     .arg(iss.isError ? QStringLiteral("ERROR") : QStringLiteral("WARN"),
                          iss.stepId, iss.message);
    }
    reportPreview_->setPlainText(lines.join(QLatin1Char('\n')));
}

void AutomationPane::showCliOrchestrationDialog() {
    saveEditorToStep();
    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(quesail::trText(QStringLiteral("CLI / CI 统一编排")));
    dlg.resize(720, 480);
    auto *lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(12, 12, 12, 12);
    lay->setSpacing(8);

    const QString cliCmd = quesail::buildAutomationCliCommand(QStringLiteral("pipeline.json"), pipeline_, true);
    const QString ghaYaml = quesail::buildAutomationGithubActionsYaml(QStringLiteral("pipeline.json"), pipeline_);

    lay->addWidget(new QLabel(quesail::trText(QStringLiteral("quesail-cli 命令行（先保存流水线 JSON 后直接运行）：")), &dlg));
    auto *cliEdit = new QPlainTextEdit(cliCmd, &dlg);
    cliEdit->setReadOnly(true);
    cliEdit->setMaximumHeight(68);
    cliEdit->setProperty("i18nSkip", true);
    lay->addWidget(cliEdit);
    auto *copyCliBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 CLI 命令")),
                                               QStringLiteral("copyAutomationCli"),
                                               quesail::ui::QuickActionIcon::Copy, &dlg);
    lay->addWidget(copyCliBtn, 0, Qt::AlignLeft);

    lay->addWidget(new QLabel(quesail::trText(QStringLiteral("GitHub Actions 工作流 YAML（支持定时 Cron 与 Step Summary）：")), &dlg));
    auto *yamlEdit = new QPlainTextEdit(ghaYaml, &dlg);
    yamlEdit->setReadOnly(true);
    yamlEdit->setProperty("i18nSkip", true);
    lay->addWidget(yamlEdit, 1);

    auto *footer = new QHBoxLayout;
    auto *copyYamlBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 YAML")),
                                                QStringLiteral("copyAutomationYaml"),
                                                quesail::ui::QuickActionIcon::Copy, &dlg);
    auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), &dlg);
    footer->addWidget(copyYamlBtn);
    footer->addStretch(1);
    footer->addWidget(closeBtn);
    lay->addLayout(footer);

    connect(copyCliBtn, &QToolButton::clicked, &dlg, [cliCmd] {
        if (auto *cb = QGuiApplication::clipboard()) cb->setText(cliCmd);
    });
    connect(copyYamlBtn, &QToolButton::clicked, &dlg, [ghaYaml] {
        if (auto *cb = QGuiApplication::clipboard()) cb->setText(ghaYaml);
    });
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    dlg.exec();
}

void AutomationPane::copyReport() {
    QApplication::clipboard()->setText(reportPreview_->toPlainText());
    statusLabel_->setText(QStringLiteral("已复制 Markdown 报告"));
}

void AutomationPane::exportReport() {
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出执行报告"),
        quesail::ui::defaultSaveFilePath(this, QStringLiteral("automation-report.md")),
        QStringLiteral("Markdown 文件 (*.md);;所有文件 (*)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出报告失败"), file.errorString());
        return;
    }
    const QByteArray bytes = reportPreview_->toPlainText().toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出报告失败"), file.errorString());
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出报告到 %1")).arg(path));
}

void AutomationPane::updateActionStates() {
    const bool locked = running_ || externalBusy_;
    const int row = selectedStepRow();
    const bool hasRow = row >= 0 && row < pipeline_.steps.size();

    pipelineNameInput_->setEnabled(!locked);
    stopOnErrorCheck_->setEnabled(!locked);
    newButton_->setEnabled(!locked);
    loadButton_->setEnabled(!locked);
    saveButton_->setEnabled(!locked);
    runButton_->setEnabled(!locked && !pipeline_.steps.isEmpty());
    stopButton_->setEnabled(running_ && activeCancel_ && !activeCancel_->load());

    addStepButton_->setEnabled(!locked);
    removeStepButton_->setEnabled(!locked && hasRow);
    moveUpButton_->setEnabled(!locked && hasRow && row > 0);
    moveDownButton_->setEnabled(!locked && hasRow && row + 1 < pipeline_.steps.size());
    stepTable_->setEnabled(!locked);
    editorCard_->setEnabled(!locked && hasRow);
}
