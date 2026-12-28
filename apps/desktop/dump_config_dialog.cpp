// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dump_config_dialog.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "object_list_filter.hpp"
#include "search_highlights.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "result_grid.hpp"

#include <QButtonGroup>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSet>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>
#include <thread>

namespace quesail::ui {
namespace {
constexpr int kNodeRoleKind = Qt::UserRole + 1;
constexpr int kNodeRoleDb = Qt::UserRole + 2;
constexpr int kNodeRoleSchema = Qt::UserRole + 3;
constexpr int kNodeRoleTable = Qt::UserRole + 4;
constexpr int kNodeRoleLoaded = Qt::UserRole + 5;

enum TargetCol {
    ColTarget = 0,
    ColData = 1,
    ColIndexes = 2,
    ColConstraints = 3,
    ColTriggers = 4,
    ColCompress = 5,
    ColStatus = 6,
    ColCount = 7,
};

QString kindKindLabel(DumpLevel lvl) {
    switch (lvl) {
    case DumpLevel::FullDatabase: return quesail::trText(QStringLiteral("数据库"));
    case DumpLevel::MultiSchema: return quesail::trText(QStringLiteral("模式"));
    case DumpLevel::Tables: return quesail::trText(QStringLiteral("表"));
    }
    return {};
}

QString defaultDumpOutputDir(const QWidget* w) {
    const QString d = exportDirectory(w);
    return d.isEmpty() ? systemDownloadDirectory() : d;
}

QString defaultSingleFileDumpPath(const QString& baseDir, const ConnectionProfile& profile, bool compress) {
    static const QRegularExpression kUnsafe(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f\x7f])"));
    QString stem = profile.name.trimmed().isEmpty() ? QStringLiteral("quesail") : profile.name.trimmed();
    stem.replace(kUnsafe, QStringLiteral("_"));
    while (stem.startsWith(QLatin1Char('.')))
        stem.remove(0, 1);
    stem.truncate(64);
    if (stem.isEmpty())
        stem = QStringLiteral("quesail");
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMddHHmmss"));
    return QDir(baseDir).filePath(stem + QLatin1Char('-') + stamp + (compress ? QStringLiteral(".sql.gz") : QStringLiteral(".sql")));
}

} // namespace

DumpConfigDialog::DumpConfigDialog(const ConnectionProfile& profile,
                                   const QVector<CatalogNode>& availableNamespaces,
                                   const QVector<CatalogNode>& preselected,
                                   const QString& storePath,
                                   BackgroundTasks* tasks,
                                   QWidget* parent,
                                   bool defaultWithData)
    : Dialog(parent),
      profile_(profile),
      availableNamespaces_(availableNamespaces),
      preselected_(preselected),
      storePath_(storePath),
      tasks_(tasks),
      capabilities_(dumpCapabilitiesFor(profile.driver)) {
    setObjectName(QStringLiteral("dumpConfigDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("数据库转储配置")));
    resize(1160, 740);
    setMinimumSize(940, 620);

    config_.content.includeData = defaultWithData;
    config_.level = capabilities_.supportsSchemaLevel ? DumpLevel::MultiSchema : DumpLevel::FullDatabase;
    config_.outputMode = DumpOutputMode::PerTargetFile;
    config_.outputPath = defaultDumpOutputDir(this);
    config_.parallelism = capabilities_.supportsParallel ? 4 : 1;
    config_.compress = false;
    config_.compressionAlgorithm = capabilities_.compressionAlgorithms.value(0, QStringLiteral("gzip"));
    config_.content.cycleFreeOrder = true;

    if (!preselected_.isEmpty()) {
        const QString firstKind = preselected_.first().kind;
        if (firstKind == QLatin1String("database"))
            config_.level = DumpLevel::FullDatabase;
        else if (firstKind == QLatin1String("schema"))
            config_.level = DumpLevel::MultiSchema;
        else if (firstKind == QLatin1String("table"))
            config_.level = DumpLevel::Tables;
        else if (firstKind == QLatin1String("tables")) {
            const bool hasSchema = !preselected_.first().schema.isEmpty();
            config_.level = (hasSchema && capabilities_.supportsSchemaLevel)
                                ? DumpLevel::MultiSchema
                                : DumpLevel::FullDatabase;
            config_.content.includeStructure = true;
            config_.content.includeData = defaultWithData;
            config_.content.includeIndexes = true;
            config_.content.includeConstraints = true;
            config_.content.includeTriggers = false;
            config_.content.includeViews = false;
            config_.content.includeRoutines = false;
            config_.content.includeGrants = false;
        }
    }

    buildUi();
    applyTheme();
    bindThemeRefresh(this, [this] { applyTheme(); });
    loadTemplatesToCombo();
    populateObjectTree();
    applyConfigToUi(config_);
    refreshCompatibilityAndAdvancedVisibility();
    refreshValidation();
}

DumpConfigDialog::~DumpConfigDialog() {
    if (running_ && activeCancel_)
        activeCancel_->store(true);
    config_.encryptPassword.clear();
}

void DumpConfigDialog::closeEvent(QCloseEvent* event) {
    if (running_ || hasStartedRun_) {
        setAttribute(Qt::WA_DeleteOnClose, false);
        if (!running_) {
            config_.encryptPassword.clear();
            if (encryptPwdInput_) encryptPwdInput_->clear();
        }
        Dialog::closeEvent(event);
        return;
    }
    if (activeCancel_)
        activeCancel_->store(true);
    config_.encryptPassword.clear();
    if (encryptPwdInput_)
        encryptPwdInput_->clear();
    Dialog::closeEvent(event);
}

void DumpConfigDialog::applyTheme() {
    const auto spec = quesail::activeThemeSpec();
    const auto& c = spec.colors;
    setPalette(buildThemePalette(spec));
    setStyleSheet(
        QStringLiteral(R"(
            QDialog#dumpConfigDialog { background:%1; color:%2; }
            QFrame#dumpHeaderBar { background:%3; border:1px solid %4; border-radius:10px; }
            QLabel#dumpDialogTitle { font-size:18px; font-weight:650; color:%2; }
            QLabel#dumpDriverBadge { background:%5; color:%6; border:1px solid %7; border-radius:6px; padding:2px 8px; font-weight:600; }
            QLabel#dumpCompatBanner { background:%8; color:%9; border:1px solid %4; border-radius:8px; padding:6px 10px; }
            QLabel#dumpStepActive { background:%5; color:%6; border:1px solid %7; border-radius:12px; padding:3px 12px; font-weight:600; }
            QLabel#dumpStepInactive { background:%8; color:%9; border:1px solid %4; border-radius:12px; padding:3px 12px; }
            QFrame#dumpTreeCard, QFrame#dumpSectionCard, QFrame#dumpPreflightCard, QFrame#dumpCliCard {
                background:%3; border:1px solid %4; border-radius:10px;
            }
            QLabel#dumpCardTitle { font-size:13px; font-weight:650; color:%2; }
            QPushButton#dumpAdvancedToggle { text-align:left; background:transparent; border:0; font-weight:650; padding:2px 0; color:%2; }
            QPushButton#dumpAdvancedToggle:hover { color:%6; background:transparent; border:0; }
            QDialog#dumpConfigDialog QPushButton[dumpPresetChip="true"] {
                background:%8; color:%9; border:1px solid %4; border-radius:6px; font-weight:500;
            }
            QDialog#dumpConfigDialog QPushButton[dumpPresetChip="true"]:hover {
                background:%5; color:%6; border-color:%7;
            }
            QDialog#dumpConfigDialog QPushButton[dumpPresetChip="true"]:checked {
                background:%12; color:white; border:1px solid %12; font-weight:600;
            }
            QDialog#dumpConfigDialog QPushButton[dumpPresetChip="true"]:checked:hover {
                background:%13; color:white; border-color:%13;
            }
            QLabel#dumpMutedText { color:%9; }
            QLabel#dumpValidationError { background:%8; color:%10; border:1px solid %10; border-radius:8px; padding:6px 10px; }
            QLabel#dumpValidationWarn, QLabel#dumpTreePerfWarn { background:%8; color:%11; border:1px solid %11; border-radius:8px; padding:5px 10px; }
            QLabel#dumpTargetChip { background:%5; color:%6; border:1px solid %7; border-radius:10px; padding:2px 6px; }
            QScrollArea#dumpConfigScroll { background:transparent; border:none; }
            QWidget#dumpConfigScrollBody { background:transparent; }
            QProgressBar#dumpOverallProgress { border:1px solid %7; border-radius:6px; background:%8; color:%2; text-align:center; min-height:16px; }
            QProgressBar#dumpOverallProgress::chunk { background:%12; border-radius:5px; }
        )")
            .arg(c.bgCanvas, c.textPrimary, c.bgSurface, c.border, c.accentSoft, c.accentText,
                 c.accentBorder, c.bgSubtle, c.textSecondary, c.danger, c.warning, c.accent)
            .arg(c.accentHover));
}

void DumpConfigDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    root->addWidget(buildHeaderBar(this));

    stack_ = new QStackedWidget(this);
    stack_->addWidget(buildStep1Page(stack_));
    stack_->addWidget(buildStep2Page(stack_));
    root->addWidget(stack_, 1);
}

QWidget* DumpConfigDialog::buildHeaderBar(QWidget* parent) {
    auto* bar = new QFrame(parent);
    bar->setObjectName(QStringLiteral("dumpHeaderBar"));
    auto* layout = new QVBoxLayout(bar);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(8);

    auto* topRow = new QHBoxLayout;
    auto* dbIcon = new QLabel(bar);
    dbIcon->setPixmap(connectionListIcon(profile_.driver).pixmap(22, 22));
    topRow->addWidget(dbIcon);
    auto* title = new QLabel(profile_.name.isEmpty() ? quesail::trText(QStringLiteral("数据库转储")) : profile_.name, bar);
    title->setObjectName(QStringLiteral("dumpDialogTitle"));
    title->setProperty("i18nSkip", true);
    topRow->addWidget(title);
    auto* badge = new QLabel(databaseKindName(profile_.driver), bar);
    badge->setObjectName(QStringLiteral("dumpDriverBadge"));
    topRow->addWidget(badge);
    topRow->addSpacing(12);

    stepBadge1_ = new QLabel(quesail::trText(QStringLiteral("1. 目标与参数配置")), bar);
    stepBadge1_->setObjectName(QStringLiteral("dumpStepActive"));
    stepBadge2_ = new QLabel(quesail::trText(QStringLiteral("2. 预检确认与执行进度")), bar);
    stepBadge2_->setObjectName(QStringLiteral("dumpStepInactive"));
    topRow->addWidget(stepBadge1_);
    topRow->addWidget(new QLabel(QStringLiteral("→"), bar));
    topRow->addWidget(stepBadge2_);
    topRow->addStretch();

    templateSelect_ = new Select(bar);
    templateSelect_->setObjectName(QStringLiteral("dumpTemplateSelect"));
    templateSelect_->setMinimumWidth(160);
    topRow->addWidget(templateSelect_);
    saveTplBtn_ = new PushButton(quesail::trText(QStringLiteral("保存模板")), bar);
    saveTplBtn_->setObjectName(QStringLiteral("dumpSaveTemplateBtn"));
    delTplBtn_ = new PushButton(quesail::trText(QStringLiteral("删除模板")), bar);
    delTplBtn_->setObjectName(QStringLiteral("dumpDeleteTemplateBtn"));
    topRow->addWidget(saveTplBtn_);
    topRow->addWidget(delTplBtn_);
    layout->addLayout(topRow);

    auto* presetRow = new QHBoxLayout;
    presetRow->setSpacing(6);
    auto* presetLbl = new QLabel(quesail::trText(QStringLiteral("场景预设")), bar);
    presetLbl->setObjectName(QStringLiteral("dumpMutedText"));
    presetRow->addWidget(presetLbl);
    const QVector<DumpPreset> presets = {
        DumpPreset::FullMigration,
        DumpPreset::SchemaBackup,
        DumpPreset::StructureOnlySync,
        DumpPreset::FilteredExtract,
        DumpPreset::LargeTableBoost,
    };
    for (auto p : presets) {
        auto* btn = new PushButton(dumpPresetDisplayName(p), bar);
        btn->setCheckable(true);
        btn->setProperty("dumpPresetChip", true);
        btn->setProperty("dumpPreset", int(p));
        connect(btn, &QPushButton::clicked, this, [this, p] { applyPresetToUi(p); });
        presetButtons_.append(btn);
        presetRow->addWidget(btn);
    }
    presetRow->addStretch();
    layout->addLayout(presetRow);

    compatBanner_ = new QLabel(capabilities_.compatibilityNote, bar);
    compatBanner_->setObjectName(QStringLiteral("dumpCompatBanner"));
    compatBanner_->setWordWrap(true);
    layout->addWidget(compatBanner_);

    connect(templateSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx <= 0) return;
        const QString name = templateSelect_->currentData().toString();
        for (const auto& tpl : loadDumpTemplates(storePath_)) {
            if (tpl.name == name) {
                DumpConfig merged = tpl.config;
                merged.targets = config_.targets;
                if (merged.outputPath.isEmpty())
                    merged.outputPath = config_.outputPath;
                activePresets_.clear();
                prePresetConfig_.reset();
                applyConfigToUi(merged);
                syncPresetButtonStates();
                break;
            }
        }
    });
    connect(saveTplBtn_, &QPushButton::clicked, this, [this] { saveCurrentAsTemplate(); });
    connect(delTplBtn_, &QPushButton::clicked, this, [this] { deleteSelectedTemplate(); });
    return bar;
}

QWidget* DumpConfigDialog::buildCard(QWidget* parent, const QString& title, const QString& objectName) {
    auto* card = new QFrame(parent);
    card->setObjectName(objectName.isEmpty() ? QStringLiteral("dumpSectionCard") : objectName);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);
    if (!title.isEmpty()) {
        auto* lbl = new QLabel(title, card);
        lbl->setObjectName(QStringLiteral("dumpCardTitle"));
        layout->addWidget(lbl);
    }
    return card;
}

QWidget* DumpConfigDialog::buildStep1Page(QWidget* parent) {
    auto* page = new QWidget(parent);
    auto* pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(8);

    auto* splitter = new QSplitter(Qt::Horizontal, page);
    splitter->setChildrenCollapsible(false);

    // Left object tree pane
    auto* leftCard = buildCard(splitter, quesail::trText(QStringLiteral("对象树（跨库跨模式多选）")), QStringLiteral("dumpTreeCard"));
    leftCard->setMinimumWidth(250);
    auto* leftLay = qobject_cast<QVBoxLayout*>(leftCard->layout());
    auto* treeSearchBox = new ObjectFilterBox(leftCard, QStringLiteral("dumpTreeSearch"));
    treeSearchBox->setPlaceholderText(quesail::trText(QStringLiteral("搜索库 / 模式 / 表")));
    treeSearch_ = treeSearchBox->input();
    leftLay->addWidget(treeSearchBox);

    auto* selBar = new QHBoxLayout;
    selectAllVisibleBtn_ = new PushButton(quesail::trText(QStringLiteral("全选")), leftCard);
    selectAllVisibleBtn_->setObjectName(QStringLiteral("dumpSelectAllVisible"));
    invertVisibleBtn_ = new PushButton(quesail::trText(QStringLiteral("反选")), leftCard);
    invertVisibleBtn_->setObjectName(QStringLiteral("dumpInvertVisible"));
    selectedCountBadge_ = new QLabel(leftCard);
    selectedCountBadge_->setObjectName(QStringLiteral("dumpMutedText"));
    selBar->addWidget(selectAllVisibleBtn_);
    selBar->addWidget(invertVisibleBtn_);
    selBar->addStretch();
    selBar->addWidget(selectedCountBadge_);
    leftLay->addLayout(selBar);

    treePerfWarn_ = new QLabel(leftCard);
    treePerfWarn_->setObjectName(QStringLiteral("dumpTreePerfWarn"));
    treePerfWarn_->setWordWrap(true);
    leftLay->addWidget(treePerfWarn_);
    treePerfWarn_->hide();

    objectTree_ = new ObjectTree(leftCard);
    objectTree_->setObjectName(QStringLiteral("dumpObjectTree"));
    objectTree_->setHeaderHidden(true);
    objectTree_->setUniformRowHeights(true);
    leftLay->addWidget(objectTree_, 1);
    splitter->addWidget(leftCard);

    // Right configuration scroll area
    configScroll_ = new QScrollArea(splitter);
    configScroll_->setObjectName(QStringLiteral("dumpConfigScroll"));
    configScroll_->setWidgetResizable(true);
    configScroll_->setFrameShape(QFrame::NoFrame);
    auto* rightBody = new QWidget(configScroll_);
    rightBody->setObjectName(QStringLiteral("dumpConfigScrollBody"));
    auto* rightLay = new QVBoxLayout(rightBody);
    rightLay->setContentsMargins(6, 0, 6, 4);
    rightLay->setSpacing(10);

    // 1. Export Level card
    auto* levelCard = buildCard(rightBody, quesail::trText(QStringLiteral("导出级别")));
    auto* levelLay = qobject_cast<QVBoxLayout*>(levelCard->layout());
    auto* radioRow = new QHBoxLayout;
    levelGroup_ = new QButtonGroup(levelCard);
    levelFull_ = new QRadioButton(quesail::trText(QStringLiteral("整库")), levelCard);
    levelFull_->setObjectName(QStringLiteral("dumpLevelFull"));
    levelSchema_ = new QRadioButton(quesail::trText(QStringLiteral("多模式")), levelCard);
    levelSchema_->setObjectName(QStringLiteral("dumpLevelSchema"));
    levelTables_ = new QRadioButton(quesail::trText(QStringLiteral("指定表")), levelCard);
    levelTables_->setObjectName(QStringLiteral("dumpLevelTables"));
    levelGroup_->addButton(levelFull_, int(DumpLevel::FullDatabase));
    levelGroup_->addButton(levelSchema_, int(DumpLevel::MultiSchema));
    levelGroup_->addButton(levelTables_, int(DumpLevel::Tables));
    radioRow->addWidget(levelFull_);
    radioRow->addWidget(levelSchema_);
    radioRow->addWidget(levelTables_);
    radioRow->addStretch();
    levelLay->addLayout(radioRow);

    fullSummaryLabel_ = new QLabel(levelCard);
    fullSummaryLabel_->setObjectName(QStringLiteral("dumpMutedText"));
    levelLay->addWidget(fullSummaryLabel_);
    fullSummaryLabel_->hide();

    tableFilterRow_ = new QWidget(levelCard);
    auto* tfLay = new QHBoxLayout(tableFilterRow_);
    tfLay->setContentsMargins(0, 0, 0, 0);
    tableFilterInput_ = new TextInput(tableFilterRow_);
    tableFilterInput_->setObjectName(QStringLiteral("dumpTableFilterInput"));
    tableFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("表级通配符，例如 schema_*.t_order*")));
    applyTableFilterBtn_ = new PushButton(quesail::trText(QStringLiteral("应用过滤")), tableFilterRow_);
    tfLay->addWidget(new QLabel(quesail::trText(QStringLiteral("表级过滤")), tableFilterRow_));
    tfLay->addWidget(tableFilterInput_, 1);
    tfLay->addWidget(applyTableFilterBtn_);
    levelLay->addWidget(tableFilterRow_);
    tableFilterRow_->hide();
    rightLay->addWidget(levelCard);

    // 2. Selected Targets & Scheme A inline override table
    targetsCard_ = qobject_cast<QFrame*>(buildCard(rightBody, quesail::trText(QStringLiteral("已选目标与差异化配置（行内覆盖）"))));
    auto* tgtLay = qobject_cast<QVBoxLayout*>(targetsCard_->layout());
    auto* tgtTop = new QHBoxLayout;
    chipsContainer_ = new QWidget(targetsCard_);
    chipsLayout_ = new QHBoxLayout(chipsContainer_);
    chipsLayout_->setContentsMargins(0, 0, 0, 0);
    chipsLayout_->setSpacing(4);
    tgtTop->addWidget(chipsContainer_, 1);
    batchApplyBtn_ = new PushButton(quesail::trText(QStringLiteral("批量应用当前设置")), targetsCard_);
    batchApplyBtn_->setObjectName(QStringLiteral("dumpBatchApplyBtn"));
    tgtTop->addWidget(batchApplyBtn_);
    tgtLay->addLayout(tgtTop);

    targetsTable_ = new ObjectGrid(targetsCard_);
    targetsTable_->setObjectName(QStringLiteral("dumpTargetsTable"));
    targetsModel_ = new QStandardItemModel(0, ColCount, targetsTable_);
    targetsModel_->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("目标")),
        quesail::trText(QStringLiteral("数据行")),
        quesail::trText(QStringLiteral("索引")),
        quesail::trText(QStringLiteral("约束")),
        quesail::trText(QStringLiteral("触发器")),
        quesail::trText(QStringLiteral("压缩")),
        quesail::trText(QStringLiteral("状态")),
    });
    targetsTable_->setModel(targetsModel_);
    auto* targetsHeader = targetsTable_->horizontalHeader();
    targetsHeader->setStretchLastSection(true);
    targetsHeader->setSectionResizeMode(QHeaderView::Interactive);
    targetsHeader->setSectionResizeMode(ColStatus, QHeaderView::Stretch);
    targetsTable_->verticalHeader()->hide();
    targetsTable_->verticalHeader()->setDefaultSectionSize(30);
    targetsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    targetsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    targetsTable_->setAlternatingRowColors(true);
    targetsTable_->setMinimumHeight(130);
    targetsTable_->setMaximumHeight(220);
    tgtLay->addWidget(targetsTable_);
    rightLay->addWidget(targetsCard_);

    // 3. Content toggles card
    auto* contentCard = buildCard(rightBody, quesail::trText(QStringLiteral("内容取舍")));
    auto* cLay = qobject_cast<QVBoxLayout*>(contentCard->layout());
    auto* cGrid = new QGridLayout;
    cGrid->setHorizontalSpacing(18);
    cGrid->setVerticalSpacing(6);
    chkStructure_ = new CheckBox(quesail::trText(QStringLiteral("表结构 (DDL)")), contentCard);
    chkData_ = new CheckBox(quesail::trText(QStringLiteral("数据行")), contentCard);
    chkIndexes_ = new CheckBox(quesail::trText(QStringLiteral("索引")), contentCard);
    chkConstraints_ = new CheckBox(quesail::trText(QStringLiteral("约束与外键")), contentCard);
    chkTriggers_ = new CheckBox(quesail::trText(QStringLiteral("触发器")), contentCard);
    chkViews_ = new CheckBox(quesail::trText(QStringLiteral("视图")), contentCard);
    chkRoutines_ = new CheckBox(quesail::trText(QStringLiteral("函数与存储过程")), contentCard);
    chkGrants_ = new CheckBox(quesail::trText(QStringLiteral("权限 (GRANTS)")), contentCard);
    chkCycleFree_ = new CheckBox(quesail::trText(QStringLiteral("无循环依赖模式（延迟外键与触发器）")), contentCard);
    chkAddDrop_ = new CheckBox(quesail::trText(QStringLiteral("导出前附加 DROP 语句")), contentCard);
    chkOmitSchema_ = new CheckBox(quesail::trText(QStringLiteral("不带 Schema 前缀（便于跨模式恢复）")), contentCard);
    cGrid->addWidget(chkStructure_, 0, 0);
    cGrid->addWidget(chkData_, 0, 1);
    cGrid->addWidget(chkIndexes_, 0, 2);
    cGrid->addWidget(chkConstraints_, 1, 0);
    cGrid->addWidget(chkTriggers_, 1, 1);
    cGrid->addWidget(chkViews_, 1, 2);
    cGrid->addWidget(chkRoutines_, 2, 0);
    cGrid->addWidget(chkGrants_, 2, 1);
    cGrid->addWidget(chkAddDrop_, 2, 2);
    cGrid->addWidget(chkCycleFree_, 3, 0, 1, 2);
    cGrid->addWidget(chkOmitSchema_, 3, 2);
    cLay->addLayout(cGrid);

    auto* exRow = new QHBoxLayout;
    exRow->addWidget(new QLabel(quesail::trText(QStringLiteral("排除表 / 对象")), contentCard));
    excludeTablesInput_ = new TextInput(contentCard);
    excludeTablesInput_->setPlaceholderText(quesail::trText(QStringLiteral("逗号分隔通配符，例如 tmp_*, log_*")));
    exRow->addWidget(excludeTablesInput_, 1);
    cLay->addLayout(exRow);
    rightLay->addWidget(contentCard);

    // 4. Data Filter card
    auto* filterCard = buildCard(rightBody, quesail::trText(QStringLiteral("数据过滤（可选）")));
    auto* fLay = qobject_cast<QVBoxLayout*>(filterCard->layout());
    auto* wRow = new QHBoxLayout;
    wRow->addWidget(new QLabel(QStringLiteral("WHERE"), filterCard));
    globalWhereInput_ = new TextInput(filterCard);
    globalWhereInput_->setObjectName(QStringLiteral("dumpGlobalWhereInput"));
    globalWhereInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如: status = 'ACTIVE'")));
    wRow->addWidget(globalWhereInput_, 1);
    fLay->addLayout(wRow);
    whereNoteLabel_ = new QLabel(filterCard);
    whereNoteLabel_->setObjectName(QStringLiteral("dumpMutedText"));
    whereNoteLabel_->setWordWrap(true);
    fLay->addWidget(whereNoteLabel_);
    rightLay->addWidget(filterCard);

    // 5. Output mode & path card
    auto* outCard = buildCard(rightBody, quesail::trText(QStringLiteral("输出方式与路径")));
    auto* oGrid = new QGridLayout;
    oGrid->setContentsMargins(0, 2, 0, 0);
    oGrid->setHorizontalSpacing(12);
    oGrid->setVerticalSpacing(10);
    oGrid->setColumnStretch(1, 1);

    outputModeSelect_ = new Select(outCard);
    outputModeSelect_->setObjectName(QStringLiteral("dumpOutputModeSelect"));
    outputModeSelect_->setMinimumWidth(210);
    outputModeSelect_->addItem(quesail::trText(QStringLiteral("单个合并 SQL 文件")), int(DumpOutputMode::SingleFile));
    outputModeSelect_->addItem(quesail::trText(QStringLiteral("每个目标独立文件")), int(DumpOutputMode::PerTargetFile));
    outputModeSelect_->addItem(quesail::trText(QStringLiteral("按对象拆分目录")), int(DumpOutputMode::SplitByObject));
    chkOverwrite_ = new CheckBox(quesail::trText(QStringLiteral("覆盖已存在的同名文件")), outCard);

    auto* modeRow = new QHBoxLayout;
    modeRow->setContentsMargins(0, 0, 0, 0);
    modeRow->setSpacing(0);
    modeRow->addWidget(outputModeSelect_);
    modeRow->addSpacing(16);
    modeRow->addWidget(chkOverwrite_);
    modeRow->addStretch(1);

    outputPathInput_ = new TextInput(outCard);
    outputPathInput_->setObjectName(QStringLiteral("dumpOutputPathInput"));
    outputPathInput_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    browseOutputBtn_ = new PushButton(quesail::trText(QStringLiteral("选择")), outCard);
    browseOutputBtn_->setIcon(quickActionIcon(QuickActionIcon::Open, false));

    auto* pathRow = new QHBoxLayout;
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->setSpacing(8);
    pathRow->addWidget(outputPathInput_, 1);
    pathRow->addWidget(browseOutputBtn_);

    auto* modeLbl = new QLabel(quesail::trText(QStringLiteral("输出方式")), outCard);
    modeLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto* pathLbl = new QLabel(quesail::trText(QStringLiteral("输出路径")), outCard);
    pathLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    oGrid->addWidget(modeLbl, 0, 0);
    oGrid->addLayout(modeRow, 0, 1);
    oGrid->addWidget(pathLbl, 1, 0);
    oGrid->addLayout(pathRow, 1, 1);
    qobject_cast<QVBoxLayout*>(outCard->layout())->addLayout(oGrid);
    rightLay->addWidget(outCard);

    // 6. Collapsible Advanced settings card
    auto* advCard = buildCard(rightBody, {});
    auto* advLay = qobject_cast<QVBoxLayout*>(advCard->layout());
    advancedToggle_ = new PushButton(quesail::trText(QStringLiteral("高级性能、压缩、分卷与加密设置")), advCard);
    advancedToggle_->setObjectName(QStringLiteral("dumpAdvancedToggle"));
    advancedToggle_->setCheckable(true);
    advancedToggle_->setChecked(false);
    advancedToggle_->setIcon(quickActionIcon(QuickActionIcon::Unfold, false));
    advLay->addWidget(advancedToggle_);

    advancedBody_ = new QWidget(advCard);
    auto* aGrid = new QGridLayout(advancedBody_);
    aGrid->setContentsMargins(0, 6, 0, 2);
    aGrid->setHorizontalSpacing(14);
    aGrid->setVerticalSpacing(10);
    aGrid->setColumnMinimumWidth(0, 156);
    aGrid->setColumnStretch(1, 1);

    // Row 0: Parallelism + Split size
    auto* parLbl = new QLabel(quesail::trText(QStringLiteral("并行度 (PARALLEL / -j)")), advancedBody_);
    parLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    parallelismSpin_ = new NumberInput(advancedBody_);
    parallelismSpin_->setObjectName(QStringLiteral("dumpParallelSpin"));
    parallelismSpin_->setRange(1, 64);
    parallelismSpin_->setFixedWidth(96);
    splitSizeSpin_ = new NumberInput(advancedBody_);
    splitSizeSpin_->setRange(0, 102400);
    splitSizeSpin_->setSuffix(QStringLiteral(" MB"));
    splitSizeSpin_->setSpecialValueText(quesail::trText(QStringLiteral("不分割")));
    splitSizeSpin_->setFixedWidth(128);
    auto* parRow = new QHBoxLayout;
    parRow->setContentsMargins(0, 0, 0, 0);
    parRow->setSpacing(10);
    parRow->addWidget(parallelismSpin_);
    parRow->addSpacing(24);
    parRow->addWidget(new QLabel(quesail::trText(QStringLiteral("文件分割大小")), advancedBody_));
    parRow->addWidget(splitSizeSpin_);
    parRow->addStretch(1);
    aGrid->addWidget(parLbl, 0, 0);
    aGrid->addLayout(parRow, 0, 1);

    // Row 1: Dameng table-level parallelism (hidden for non-Dameng)
    damengParallelLabel_ = new QLabel(quesail::trText(QStringLiteral("达梦单表并发")), advancedBody_);
    damengParallelLabel_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    damengParallelRow_ = new QWidget(advancedBody_);
    auto* dmLay = new QHBoxLayout(damengParallelRow_);
    dmLay->setContentsMargins(0, 0, 0, 0);
    dmLay->setSpacing(8);
    tableParallelSpin_ = new NumberInput(damengParallelRow_);
    tableParallelSpin_->setRange(1, 32);
    tableParallelSpin_->setFixedWidth(84);
    tablePoolSpin_ = new NumberInput(damengParallelRow_);
    tablePoolSpin_->setRange(1, 64);
    tablePoolSpin_->setFixedWidth(84);
    auto* tpLbl = new QLabel(QStringLiteral("TABLE_PARALLEL"), damengParallelRow_);
    tpLbl->setObjectName(QStringLiteral("dumpMutedText"));
    auto* poolLbl = new QLabel(QStringLiteral("TABLE_POOL"), damengParallelRow_);
    poolLbl->setObjectName(QStringLiteral("dumpMutedText"));
    dmLay->addWidget(tpLbl);
    dmLay->addWidget(tableParallelSpin_);
    dmLay->addSpacing(18);
    dmLay->addWidget(poolLbl);
    dmLay->addWidget(tablePoolSpin_);
    dmLay->addStretch(1);
    aGrid->addWidget(damengParallelLabel_, 1, 0);
    aGrid->addWidget(damengParallelRow_, 1, 1);

    // Row 2: Compression (no redundant row label)
    chkCompress_ = new CheckBox(quesail::trText(QStringLiteral("启用压缩")), advancedBody_);
    compressAlgSelect_ = new Select(advancedBody_);
    compressAlgSelect_->setFixedWidth(116);
    for (const auto& alg : capabilities_.compressionAlgorithms)
        compressAlgSelect_->addItem(alg, alg);
    compressLevelSpin_ = new NumberInput(advancedBody_);
    compressLevelSpin_->setRange(0, 9);
    compressLevelSpin_->setValue(6);
    compressLevelSpin_->setFixedWidth(78);
    auto* compRow = new QHBoxLayout;
    compRow->setContentsMargins(0, 0, 0, 0);
    compRow->setSpacing(8);
    compRow->addWidget(compressAlgSelect_);
    compRow->addSpacing(16);
    auto* lvlLbl = new QLabel(quesail::trText(QStringLiteral("级别")), advancedBody_);
    lvlLbl->setObjectName(QStringLiteral("dumpMutedText"));
    compRow->addWidget(lvlLbl);
    compRow->addWidget(compressLevelSpin_);
    compRow->addStretch(1);
    aGrid->addWidget(chkCompress_, 2, 0);
    aGrid->addLayout(compRow, 2, 1);

    // Row 3: Encryption (no redundant row label, hidden for non-Dameng/Oracle)
    chkEncrypt_ = new CheckBox(quesail::trText(QStringLiteral("启用加密")), advancedBody_);
    encryptSection_ = new QWidget(advancedBody_);
    encryptSection_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* encLay = new QHBoxLayout(encryptSection_);
    encLay->setContentsMargins(0, 0, 0, 0);
    encLay->setSpacing(8);
    encryptAlgSelect_ = new Select(encryptSection_);
    encryptAlgSelect_->setFixedWidth(116);
    encryptAlgSelect_->addItem(QStringLiteral("AES256"), QStringLiteral("AES256"));
    encryptAlgSelect_->addItem(QStringLiteral("AES128"), QStringLiteral("AES128"));
    encryptPwdInput_ = new TextInput(encryptSection_);
    encryptPwdInput_->setObjectName(QStringLiteral("dumpEncryptPasswordInput"));
    encryptPwdInput_->setMinimumWidth(220);
    encryptPwdInput_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    encryptPwdInput_->setEchoMode(QLineEdit::Password);
    encryptPwdInput_->setPlaceholderText(quesail::trText(QStringLiteral("仅本次生效，不保存密码")));
    encLay->addWidget(encryptAlgSelect_);
    encLay->addSpacing(12);
    encLay->addWidget(encryptPwdInput_, 1);
    aGrid->addWidget(chkEncrypt_, 3, 0);
    aGrid->addWidget(encryptSection_, 3, 1);

    advLay->addWidget(advancedBody_);
    advancedBody_->hide();
    rightLay->addWidget(advCard);
    rightLay->addStretch();

    configScroll_->setWidget(rightBody);
    splitter->addWidget(configScroll_);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 3);
    splitter->setSizes({290, 820});
    pageLayout->addWidget(splitter, 1);

    validationBanner_ = new QLabel(page);
    validationBanner_->setObjectName(QStringLiteral("dumpValidationError"));
    validationBanner_->setWordWrap(true);
    pageLayout->addWidget(validationBanner_);
    validationBanner_->hide();

    auto* footer = new QHBoxLayout;
    footer->addStretch();
    cancelBtn_ = new PushButton(quesail::trText(QStringLiteral("取消")), page);
    nextBtn_ = new PushButton(quesail::trText(QStringLiteral("下一步")), page);
    nextBtn_->setObjectName(QStringLiteral("dumpNextBtn"));
    nextBtn_->setDefault(true);
    footer->addWidget(cancelBtn_);
    footer->addWidget(nextBtn_);
    pageLayout->addLayout(footer);

    // Wire signals
    treeSearchTimer_ = new QTimer(this);
    treeSearchTimer_->setSingleShot(true);
    treeSearchTimer_->setInterval(120);
    connect(treeSearchTimer_, &QTimer::timeout, this, [this] {
        if (treeSearch_) filterTree(treeSearch_->text());
    });
    connect(treeSearch_, &QLineEdit::textEdited, this, [this](const QString&) {
        pendingTreeSearchUserEdit_ = true;
        treeSearchTimer_->start();
    });
    connect(treeSearch_, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (pendingTreeSearchUserEdit_) {
            pendingTreeSearchUserEdit_ = false;
            return;
        }
        treeSearchTimer_->stop();
        filterTree(text);
    });
    bindViewSearchHighlight(objectTree_, treeSearch_, false);
    connect(treeSearchBox, &ObjectFilterBox::onlyShowMatchesChanged, this, [this](bool) {
        if (treeSearch_) filterTree(treeSearch_->text());
    });
    connect(treeSearch_, &QLineEdit::returnPressed, this, [this] {
        treeSearchTimer_->stop();
        filterTree(treeSearch_->text());
    });
    connect(selectAllVisibleBtn_, &QPushButton::clicked, this, [this] { setAllVisibleChecked(true); });
    connect(invertVisibleBtn_, &QPushButton::clicked, this, [this] { invertVisibleChecked(); });
    connect(objectTree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int) {
        if (syncingTree_ || !item) return;
        syncingTree_ = true;
        const auto kind = item->data(0, kNodeRoleKind).toString();
        if (kind == QLatin1String("database") && config_.level == DumpLevel::MultiSchema) {
            const auto st = item->checkState(0);
            item->setExpanded(true);
            for (int i = 0; i < item->childCount(); ++i) {
                auto* ch = item->child(i);
                if (ch->data(0, kNodeRoleKind).toString() == QLatin1String("schema"))
                    ch->setCheckState(0, st);
            }
        }
        syncingTree_ = false;
        syncTreeChecksToTargets();
    });
    connect(objectTree_, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) {
        if (!item || config_.level != DumpLevel::Tables) return;
        if (item->data(0, kNodeRoleLoaded).toBool()) return;
        CatalogNode ns;
        ns.database = item->data(0, kNodeRoleDb).toString();
        ns.schema = item->data(0, kNodeRoleSchema).toString();
        ns.kind = item->data(0, kNodeRoleKind).toString();
        if (ns.kind == QLatin1String("schema") || ns.kind == QLatin1String("database"))
            loadAvailableTablesAsync(item, ns);
    });
    connect(levelFull_, &QRadioButton::clicked, this, [this] { switchDumpLevel(DumpLevel::FullDatabase); });
    connect(levelSchema_, &QRadioButton::clicked, this, [this] { switchDumpLevel(DumpLevel::MultiSchema); });
    connect(levelTables_, &QRadioButton::clicked, this, [this] { switchDumpLevel(DumpLevel::Tables); });
    connect(applyTableFilterBtn_, &QPushButton::clicked, this, &DumpConfigDialog::applyTableWildcardFilter);
    connect(batchApplyBtn_, &QPushButton::clicked, this, &DumpConfigDialog::applyBatchSettingsToRows);
    connect(targetsModel_, &QStandardItemModel::itemChanged, this, [this](QStandardItem* item) {
        if (syncingTable_ || !item) return;
        const int r = item->row();
        if (r < 0 || r >= config_.targets.size()) return;
        auto& t = config_.targets[r];
        const bool checked = item->checkState() == Qt::Checked;
        switch (item->column()) {
        case ColData: t.includeData = checked; break;
        case ColIndexes: t.includeIndexes = checked; break;
        case ColConstraints: t.includeConstraints = checked; break;
        case ColTriggers: t.includeTriggers = checked; break;
        case ColCompress: t.compress = checked; break;
        default: return;
        }
        syncingTable_ = true;
        if (auto* st = targetsModel_->item(r, ColStatus))
            st->setText(t.summaryStatusLabel(config_.content.includeStructure));
        syncingTable_ = false;
    });

    auto syncFlags = [this] {
        if (syncingUi_) return;
        config_.content.includeStructure = chkStructure_->isChecked();
        config_.content.includeData = chkData_->isChecked();
        config_.content.includeIndexes = chkIndexes_->isChecked();
        config_.content.includeConstraints = chkConstraints_->isChecked();
        config_.content.includeTriggers = chkTriggers_->isChecked();
        config_.content.includeViews = chkViews_->isChecked();
        config_.content.includeRoutines = chkRoutines_->isChecked();
        config_.content.includeGrants = chkGrants_->isChecked();
        config_.content.cycleFreeOrder = chkCycleFree_->isChecked();
        config_.content.addDropStatements = chkAddDrop_->isChecked();
        config_.content.omitSchemaQualifier = chkOmitSchema_->isChecked();
        config_.excludeTablePatterns = parseDumpPatternList(excludeTablesInput_->text());
        config_.globalWhereClause = globalWhereInput_->text().trimmed();
        config_.tableFilterPattern = tableFilterInput_->text().trimmed();
        config_.outputMode = DumpOutputMode(outputModeSelect_->currentData().toInt());
        config_.outputPath = outputPathInput_->text().trimmed();
        config_.overwriteExisting = chkOverwrite_->isChecked();
        config_.parallelism = parallelismSpin_->value();
        config_.tableParallelism = tableParallelSpin_->value();
        config_.tablePool = tablePoolSpin_->value();
        config_.compress = chkCompress_->isChecked();
        config_.compressionAlgorithm = compressAlgSelect_->currentData().toString();
        config_.compressionLevel = compressLevelSpin_->value();
        config_.splitFileSizeMb = splitSizeSpin_->value();
        config_.encrypt = chkEncrypt_->isChecked();
        config_.encryptAlgorithm = encryptAlgSelect_->currentData().toString();
        config_.encryptPassword = encryptPwdInput_->text();
        refreshValidation();
    };
    for (auto* cb : {chkStructure_, chkData_, chkIndexes_, chkConstraints_, chkTriggers_,
                     chkViews_, chkRoutines_, chkGrants_, chkCycleFree_, chkAddDrop_, chkOmitSchema_,
                     chkOverwrite_, chkCompress_, chkEncrypt_}) {
        connect(cb, &QCheckBox::toggled, this, syncFlags);
    }
    for (auto* ed : {excludeTablesInput_, globalWhereInput_, tableFilterInput_, outputPathInput_, encryptPwdInput_})
        connect(ed, &QLineEdit::textChanged, this, syncFlags);
    for (auto* sp : {parallelismSpin_, tableParallelSpin_, tablePoolSpin_, compressLevelSpin_, splitSizeSpin_})
        connect(sp, QOverload<int>::of(&QSpinBox::valueChanged), this, syncFlags);
    connect(outputModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, syncFlags](int) {
        if (!syncingUi_) {
            const auto nextMode = DumpOutputMode(outputModeSelect_->currentData().toInt());
            const QString cur = outputPathInput_->text().trimmed();
            if (nextMode == DumpOutputMode::SingleFile && (cur.isEmpty() || QFileInfo(cur).isDir())) {
                outputPathInput_->setText(defaultSingleFileDumpPath(cur.isEmpty() ? defaultDumpOutputDir(this) : cur, profile_, chkCompress_->isChecked()));
            } else if (nextMode != DumpOutputMode::SingleFile && !cur.isEmpty() && !QFileInfo(cur).isDir()) {
                const QFileInfo fi(cur);
                const QString lower = fi.fileName().toLower();
                if (fi.absoluteDir().exists() && (lower.endsWith(QStringLiteral(".sql")) || lower.endsWith(QStringLiteral(".gz")) || lower.endsWith(QStringLiteral(".dmp")) || lower.endsWith(QStringLiteral(".zst")) || lower.endsWith(QStringLiteral(".lz4"))))
                    outputPathInput_->setText(fi.absolutePath());
            }
        }
        syncFlags();
    });
    connect(compressAlgSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, syncFlags);
    connect(encryptAlgSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, syncFlags);
    connect(chkCompress_, &QCheckBox::toggled, this, [this](bool on) {
        compressAlgSelect_->setEnabled(on);
        compressLevelSpin_->setEnabled(on);
    });
    connect(chkEncrypt_, &QCheckBox::toggled, this, [this](bool on) {
        encryptAlgSelect_->setEnabled(on);
        encryptPwdInput_->setEnabled(on);
    });
    connect(browseOutputBtn_, &QPushButton::clicked, this, &DumpConfigDialog::chooseOutputPath);
    connect(advancedToggle_, &QPushButton::toggled, this, [this](bool on) {
        advancedBody_->setVisible(on);
        advancedToggle_->setIcon(quickActionIcon(on ? QuickActionIcon::Fold : QuickActionIcon::Unfold, false));
    });
    connect(cancelBtn_, &QPushButton::clicked, this, &QDialog::reject);
    connect(nextBtn_, &QPushButton::clicked, this, &DumpConfigDialog::enterStep2);
    return page;
}

void DumpConfigDialog::refreshCompatibilityAndAdvancedVisibility() {
    damengParallelLabel_->setVisible(capabilities_.supportsTableParallel);
    damengParallelRow_->setVisible(capabilities_.supportsTableParallel);
    chkEncrypt_->setVisible(capabilities_.supportsNativeEncryption);
    encryptSection_->setVisible(capabilities_.supportsNativeEncryption);
    whereNoteLabel_->setText(
        capabilities_.supportsNativeQueryFilter
            ? quesail::trText(QStringLiteral("当前数据库支持原生 QUERY/WHERE 条件过滤。"))
            : quesail::trText(QStringLiteral("当前数据库 CLI 无原生行级 WHERE 参数，该过滤将在支持的导出通道中生效。")));
}

void DumpConfigDialog::populateObjectTree() {
    syncingTree_ = true;
    objectTree_->clear();

    QSet<QString> preKeys;
    for (const auto& p : preselected_) {
        if (!p.object.isEmpty() && p.kind == QLatin1String("table"))
            preKeys.insert(p.database + QLatin1Char('/') + p.schema + QLatin1Char('.') + p.object);
        else if (!p.schema.isEmpty())
            preKeys.insert(p.database + QLatin1Char('/') + p.schema);
        else
            preKeys.insert(p.database);
    }

    QMap<QString, QTreeWidgetItem*> dbItems;
    auto ensureDb = [&](const QString& dbName) -> QTreeWidgetItem* {
        if (dbItems.contains(dbName))
            return dbItems.value(dbName);
        auto* item = new QTreeWidgetItem(objectTree_);
        item->setText(0, dbName.isEmpty() ? profile_.name : dbName);
        item->setIcon(0, quickActionIcon(QuickActionIcon::Database, false));
        item->setData(0, kNodeRoleKind, QStringLiteral("database"));
        item->setData(0, kNodeRoleDb, dbName);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, preKeys.contains(dbName) && config_.level == DumpLevel::FullDatabase ? Qt::Checked : Qt::Unchecked);
        dbItems.insert(dbName, item);
        return item;
    };

    for (const auto& ns : availableNamespaces_) {
        if (isSystemCatalogNode(profile_.driver, ns))
            continue;
        if (ns.kind == QLatin1String("database")) {
            ensureDb(ns.database.isEmpty() ? ns.name : ns.database);
        } else if (ns.kind == QLatin1String("schema")) {
            auto* parent = ensureDb(ns.database);
            auto* sc = new QTreeWidgetItem(parent);
            sc->setText(0, ns.schema.isEmpty() ? ns.name : ns.schema);
            sc->setIcon(0, quickActionIcon(QuickActionIcon::Folder, false));
            sc->setData(0, kNodeRoleKind, QStringLiteral("schema"));
            sc->setData(0, kNodeRoleDb, ns.database);
            sc->setData(0, kNodeRoleSchema, ns.schema.isEmpty() ? ns.name : ns.schema);
            sc->setChildIndicatorPolicy(config_.level == DumpLevel::Tables
                                            ? QTreeWidgetItem::ShowIndicator
                                            : QTreeWidgetItem::DontShowIndicator);
            sc->setFlags(sc->flags() | Qt::ItemIsUserCheckable);
            const QString key = ns.database + QLatin1Char('/') + (ns.schema.isEmpty() ? ns.name : ns.schema);
            sc->setCheckState(0, preKeys.contains(key) ? Qt::Checked : Qt::Unchecked);
            parent->setExpanded(true);
        }
    }

    // Ensure preselected nodes exist even if not yet cached in navigation tree.
    for (const auto& p : preselected_) {
        if (isSystemCatalogNode(profile_.driver, p))
            continue;
        const bool isTablesFolder = (p.kind == QLatin1String("tables"));
        const bool asDatabase = (p.kind == QLatin1String("database")) ||
                                (isTablesFolder && (p.schema.isEmpty() || config_.level == DumpLevel::FullDatabase));
        const bool asSchema = (p.kind == QLatin1String("schema")) ||
                              (isTablesFolder && !p.schema.isEmpty() && config_.level == DumpLevel::MultiSchema);
        if (asDatabase) {
            auto* it = ensureDb(p.database.isEmpty() ? p.name : p.database);
            if (config_.level == DumpLevel::FullDatabase)
                it->setCheckState(0, Qt::Checked);
        } else if (asSchema) {
            auto* parent = ensureDb(p.database);
            bool found = false;
            const QString sName = p.schema.isEmpty() ? p.name : p.schema;
            for (int i = 0; i < parent->childCount(); ++i) {
                if (parent->child(i)->data(0, kNodeRoleSchema).toString() == sName) {
                    parent->child(i)->setCheckState(0, Qt::Checked);
                    found = true;
                    break;
                }
            }
            if (!found) {
                auto* sc = new QTreeWidgetItem(parent);
                sc->setText(0, sName);
                sc->setIcon(0, quickActionIcon(QuickActionIcon::Folder, false));
                sc->setData(0, kNodeRoleKind, QStringLiteral("schema"));
                sc->setData(0, kNodeRoleDb, p.database);
                sc->setData(0, kNodeRoleSchema, sName);
                sc->setFlags(sc->flags() | Qt::ItemIsUserCheckable);
                sc->setCheckState(0, Qt::Checked);
                parent->setExpanded(true);
            }
        }
    }

    syncingTree_ = false;
    syncTreeChecksToTargets();
}

void DumpConfigDialog::loadAvailableTablesAsync(QTreeWidgetItem* parentItem, const CatalogNode& nsNode) {
    parentItem->setData(0, kNodeRoleLoaded, true);
    QPointer<DumpConfigDialog> guard(this);
    const QPersistentModelIndex idx(objectTree_->indexFromItem(parentItem));
    const ConnectionProfile prof = profile_;
    std::thread([guard, idx, prof, nsNode] {
        QStringList tables;
        try {
            auto copy = prof;
            copy.advanced.initialSql.clear();
            if (!nsNode.database.isEmpty())
                copy.database = nsNode.database;
            auto db = connectDatabase(copy);
            const auto loaded = loadCatalog(*db, copy, nsNode, cancellation());
            for (const auto& n : loaded.nodes) {
                if (n.kind == QLatin1String("table"))
                    tables << (n.object.isEmpty() ? n.name : n.object);
            }
            if (tables.isEmpty()) {
                for (const auto& n : loaded.nodes) {
                    if (n.kind == QLatin1String("tables")) {
                        const auto nested = loadCatalog(*db, copy, n, cancellation());
                        for (const auto& t : nested.nodes)
                            if (t.kind == QLatin1String("table"))
                                tables << (t.object.isEmpty() ? t.name : t.object);
                        break;
                    }
                }
            }
        } catch (const std::exception&) {
        }
        if (!guard) return;
        QMetaObject::invokeMethod(guard.data(), [guard, idx, nsNode, tables] {
            if (!guard || !idx.isValid()) return;
            auto* parent = guard->objectTree_->itemFromIndex(idx);
            if (!parent) return;
            guard->syncingTree_ = true;
            for (const QString& t : tables) {
                auto* it = new QTreeWidgetItem(parent);
                it->setText(0, t);
                it->setIcon(0, quickActionIcon(QuickActionIcon::Tables, false));
                it->setData(0, kNodeRoleKind, QStringLiteral("table"));
                it->setData(0, kNodeRoleDb, nsNode.database);
                it->setData(0, kNodeRoleSchema, nsNode.schema);
                it->setData(0, kNodeRoleTable, t);
                it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
                it->setCheckState(0, Qt::Unchecked);
            }
            guard->syncingTree_ = false;
        }, Qt::QueuedConnection);
    }).detach();
}

void DumpConfigDialog::filterTree(const QString& query) {
    if (!objectTree_) return;
    const QString term = query.trimmed();
    applyTreeWidgetObjectFilter(
        objectTree_, term, onlyShowMatchesFor(treeSearch_),
        [&](QTreeWidgetItem* item) { return item->text(0).contains(term, Qt::CaseInsensitive); },
        false);
}

void DumpConfigDialog::setAllVisibleChecked(bool checked) {
    syncingTree_ = true;
    const QString targetKind = config_.level == DumpLevel::FullDatabase ? QStringLiteral("database")
        : config_.level == DumpLevel::Tables ? QStringLiteral("table")
        : QStringLiteral("schema");
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* item) {
        if (item->isHidden()) return;
        if (item->data(0, kNodeRoleKind).toString() == targetKind)
            item->setCheckState(0, checked ? Qt::Checked : Qt::Unchecked);
        for (int i = 0; i < item->childCount(); ++i)
            walk(item->child(i));
    };
    for (int i = 0; i < objectTree_->topLevelItemCount(); ++i)
        walk(objectTree_->topLevelItem(i));
    syncingTree_ = false;
    syncTreeChecksToTargets();
}

void DumpConfigDialog::invertVisibleChecked() {
    syncingTree_ = true;
    const QString targetKind = config_.level == DumpLevel::FullDatabase ? QStringLiteral("database")
        : config_.level == DumpLevel::Tables ? QStringLiteral("table")
        : QStringLiteral("schema");
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* item) {
        if (item->isHidden()) return;
        if (item->data(0, kNodeRoleKind).toString() == targetKind) {
            item->setCheckState(0, item->checkState(0) == Qt::Checked ? Qt::Unchecked : Qt::Checked);
        }
        for (int i = 0; i < item->childCount(); ++i)
            walk(item->child(i));
    };
    for (int i = 0; i < objectTree_->topLevelItemCount(); ++i)
        walk(objectTree_->topLevelItem(i));
    syncingTree_ = false;
    syncTreeChecksToTargets();
}

void DumpConfigDialog::syncTreeChecksToTargets() {
    QHash<QString, DumpTargetItem> existing;
    for (const auto& t : config_.targets)
        existing.insert(t.targetKey(), t);

    const QString targetKind = config_.level == DumpLevel::FullDatabase ? QStringLiteral("database")
        : config_.level == DumpLevel::Tables ? QStringLiteral("table")
        : QStringLiteral("schema");

    QVector<DumpTargetItem> next;
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* item) {
        if (item->data(0, kNodeRoleKind).toString() == targetKind && item->checkState(0) == Qt::Checked) {
            DumpTargetItem t;
            t.database = item->data(0, kNodeRoleDb).toString();
            t.schema = item->data(0, kNodeRoleSchema).toString();
            t.table = item->data(0, kNodeRoleTable).toString();
            t.isSchema = (targetKind == QLatin1String("schema"));
            if (existing.contains(t.targetKey())) {
                t = existing.value(t.targetKey());
            } else {
                t.includeData = config_.content.includeData;
                t.includeIndexes = config_.content.includeIndexes;
                t.includeConstraints = config_.content.includeConstraints;
                t.includeTriggers = config_.content.includeTriggers;
                t.compress = config_.compress;
            }
            next.append(t);
        }
        for (int i = 0; i < item->childCount(); ++i)
            walk(item->child(i));
    };
    for (int i = 0; i < objectTree_->topLevelItemCount(); ++i)
        walk(objectTree_->topLevelItem(i));

    config_.targets = std::move(next);
    rebuildTargetChipsAndTable();
    refreshValidation();
}

void DumpConfigDialog::rebuildTargetChipsAndTable() {
    // Clear existing chips
    while (QLayoutItem* li = chipsLayout_->takeAt(0)) {
        if (li->widget()) li->widget()->deleteLater();
        delete li;
    }
    const int chipLimit = 6;
    for (int i = 0; i < std::min<int>(int(config_.targets.size()), chipLimit); ++i) {
        const auto& t = config_.targets[i];
        auto* chip = new PushButton(t.label() + QStringLiteral(" ×"), chipsContainer_);
        chip->setObjectName(QStringLiteral("dumpTargetChip"));
        chip->setProperty("i18nSkip", true);
        const QString key = t.targetKey();
        connect(chip, &QPushButton::clicked, this, [this, key] {
            syncingTree_ = true;
            std::function<void(QTreeWidgetItem*)> uncheck = [&](QTreeWidgetItem* item) {
                const QString k = !item->data(0, kNodeRoleTable).toString().isEmpty()
                    ? item->data(0, kNodeRoleDb).toString() + QLatin1Char('/') +
                          item->data(0, kNodeRoleSchema).toString() + QLatin1Char('.') +
                          item->data(0, kNodeRoleTable).toString()
                    : !item->data(0, kNodeRoleSchema).toString().isEmpty()
                    ? item->data(0, kNodeRoleDb).toString() + QLatin1Char('/') +
                          item->data(0, kNodeRoleSchema).toString()
                    : item->data(0, kNodeRoleDb).toString();
                if (k == key)
                    item->setCheckState(0, Qt::Unchecked);
                for (int c = 0; c < item->childCount(); ++c)
                    uncheck(item->child(c));
            };
            for (int r = 0; r < objectTree_->topLevelItemCount(); ++r)
                uncheck(objectTree_->topLevelItem(r));
            syncingTree_ = false;
            syncTreeChecksToTargets();
        });
        chipsLayout_->addWidget(chip);
    }
    if (config_.targets.size() > chipLimit) {
        auto* more = new QLabel(
            quesail::trText(QStringLiteral("+%1 项")).arg(config_.targets.size() - chipLimit), chipsContainer_);
        more->setObjectName(QStringLiteral("dumpMutedText"));
        chipsLayout_->addWidget(more);
    }
    chipsLayout_->addStretch();

    selectedCountBadge_->setText(quesail::trText(QStringLiteral("已选 %1 项")).arg(config_.targets.size()));
    const bool overWarn = config_.targets.size() > 50;
    if (overWarn) {
        treePerfWarn_->setText(
            quesail::trText(QStringLiteral("已选择 %1 个目标，可能影响导出性能，建议提高并行度或分批。"))
                .arg(config_.targets.size()));
        treePerfWarn_->show();
    } else {
        treePerfWarn_->hide();
    }

    const bool isFull = config_.level == DumpLevel::FullDatabase;
    targetsCard_->setVisible(!isFull);
    fullSummaryLabel_->setVisible(isFull);
    if (isFull) {
        fullSummaryLabel_->setText(
            quesail::trText(QStringLiteral("将导出 %1 个数据库的全部内容。")).arg(config_.targets.size()));
    }
    tableFilterRow_->setVisible(config_.level == DumpLevel::Tables);

    syncingTable_ = true;
    targetsModel_->setRowCount(int(config_.targets.size()));
    for (int r = 0; r < config_.targets.size(); ++r) {
        const auto& t = config_.targets[r];
        auto* nameItem = new QStandardItem(t.label());
        nameItem->setEditable(false);
        targetsModel_->setItem(r, ColTarget, nameItem);

        auto makeCheck = [](bool on) {
            auto* it = new QStandardItem();
            it->setCheckable(true);
            it->setEditable(false);
            it->setCheckState(on ? Qt::Checked : Qt::Unchecked);
            return it;
        };
        targetsModel_->setItem(r, ColData, makeCheck(t.includeData));
        targetsModel_->setItem(r, ColIndexes, makeCheck(t.includeIndexes));
        targetsModel_->setItem(r, ColConstraints, makeCheck(t.includeConstraints));
        targetsModel_->setItem(r, ColTriggers, makeCheck(t.includeTriggers));
        targetsModel_->setItem(r, ColCompress, makeCheck(t.compress));

        auto* statusItem = new QStandardItem(t.summaryStatusLabel(config_.content.includeStructure));
        statusItem->setEditable(false);
        targetsModel_->setItem(r, ColStatus, statusItem);
    }
    syncingTable_ = false;
    autoFitGridColumns(targetsTable_, 320, 64, 120);
}

void DumpConfigDialog::applyTableWildcardFilter() {
    const QStringList pats = parseDumpPatternList(tableFilterInput_->text());
    if (pats.isEmpty()) return;
    syncingTree_ = true;
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* item) {
        if (item->data(0, kNodeRoleKind).toString() == QLatin1String("table")) {
            const QString sc = item->data(0, kNodeRoleSchema).toString();
            const QString tb = item->data(0, kNodeRoleTable).toString();
            const QString full = sc.isEmpty() ? tb : (sc + QLatin1Char('.') + tb);
            bool matched = false;
            for (const QString& p : pats) {
                if (matchDumpWildcard(p, tb) || matchDumpWildcard(p, full)) {
                    matched = true;
                    break;
                }
            }
            item->setCheckState(0, matched ? Qt::Checked : Qt::Unchecked);
        }
        for (int i = 0; i < item->childCount(); ++i)
            walk(item->child(i));
    };
    for (int i = 0; i < objectTree_->topLevelItemCount(); ++i)
        walk(objectTree_->topLevelItem(i));
    syncingTree_ = false;
    syncTreeChecksToTargets();
}

void DumpConfigDialog::applyBatchSettingsToRows() {
    syncBatchDefaultsToTargets(config_);
    rebuildTargetChipsAndTable();
}

void DumpConfigDialog::switchDumpLevel(DumpLevel nextLevel) {
    if (nextLevel == config_.level)
        return;
    if (!config_.targets.isEmpty()) {
        const auto ans = MessageDialog::question(
            this,
            quesail::trText(QStringLiteral("切换导出级别")),
            quesail::trText(QStringLiteral("当前已选 %1 个%2，切换到%3将清空现有选择，是否继续？"))
                .arg(config_.targets.size())
                .arg(kindKindLabel(config_.level), kindKindLabel(nextLevel)),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (ans != QMessageBox::Yes) {
            syncingUi_ = true;
            if (auto* btn = levelGroup_->button(int(config_.level)))
                btn->setChecked(true);
            syncingUi_ = false;
            return;
        }
    }
    config_.level = nextLevel;
    config_.targets.clear();
    syncingTree_ = true;
    std::function<void(QTreeWidgetItem*)> clearChecks = [&](QTreeWidgetItem* item) {
        item->setCheckState(0, Qt::Unchecked);
        if (item->data(0, kNodeRoleKind).toString() == QLatin1String("schema")) {
            item->setChildIndicatorPolicy(nextLevel == DumpLevel::Tables
                                              ? QTreeWidgetItem::ShowIndicator
                                              : QTreeWidgetItem::DontShowIndicator);
        }
        for (int i = 0; i < item->childCount(); ++i)
            clearChecks(item->child(i));
    };
    for (int i = 0; i < objectTree_->topLevelItemCount(); ++i)
        clearChecks(objectTree_->topLevelItem(i));
    syncingTree_ = false;
    rebuildTargetChipsAndTable();
    refreshValidation();
}

void DumpConfigDialog::applyPresetToUi(DumpPreset preset) {
    auto restoreTargetsFromSnapshot = [&](DumpConfig& base, const DumpConfig& current) {
        const auto prevTargets = base.targets;
        base.targets = current.targets;
        base.outputPath = current.outputPath;
        for (auto& t : base.targets) {
            bool matched = false;
            for (const auto& old : prevTargets) {
                if (old.label() == t.label()) {
                    t.includeData = old.includeData;
                    t.includeIndexes = old.includeIndexes;
                    t.includeConstraints = old.includeConstraints;
                    t.includeTriggers = old.includeTriggers;
                    t.compress = old.compress;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                t.includeData = base.content.includeData;
                t.includeIndexes = base.content.includeIndexes;
                t.includeConstraints = base.content.includeConstraints;
                t.includeTriggers = base.content.includeTriggers;
                t.compress = base.compress;
            }
        }
    };

    if (activePresets_.isEmpty())
        prePresetConfig_ = config_;

    activePresets_ = toggleDumpPresetSelection(activePresets_, preset);
    if (activePresets_.isEmpty()) {
        DumpConfig restored = prePresetConfig_.value_or(DumpConfig{});
        restoreTargetsFromSnapshot(restored, config_);
        prePresetConfig_.reset();
        applyConfigToUi(restored);
        syncPresetButtonStates();
        return;
    }

    DumpConfig base = prePresetConfig_.value_or(config_);
    restoreTargetsFromSnapshot(base, config_);
    applyDumpPresets(base, activePresets_, profile_.driver);
    applyConfigToUi(base);
    syncPresetButtonStates();
}

void DumpConfigDialog::syncPresetButtonStates() {
    for (auto* btn : std::as_const(presetButtons_)) {
        if (!btn) continue;
        const auto p = static_cast<DumpPreset>(btn->property("dumpPreset").toInt());
        btn->setChecked(activePresets_.contains(p));
    }
}

void DumpConfigDialog::loadTemplatesToCombo() {
    templateSelect_->blockSignals(true);
    templateSelect_->clear();
    templateSelect_->addItem(quesail::trText(QStringLiteral("选择配置模板")), QString{});
    for (const auto& tpl : loadDumpTemplates(storePath_))
        templateSelect_->addItem(tpl.name, tpl.name);
    templateSelect_->blockSignals(false);
}

void DumpConfigDialog::saveCurrentAsTemplate() {
    bool ok = false;
    const QString name = QInputDialog::getText(
        this,
        quesail::trText(QStringLiteral("保存转储模板")),
        quesail::trText(QStringLiteral("模板名称（不会保存任何密码）")),
        QLineEdit::Normal,
        {},
        &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    DumpNamedTemplate tpl;
    tpl.name = name;
    tpl.driverKey = databaseKindKey(profile_.driver);
    tpl.config = config_;
    tpl.config.encryptPassword.clear();
    saveDumpTemplate(storePath_, tpl);
    loadTemplatesToCombo();
    const int idx = templateSelect_->findData(name);
    if (idx >= 0) templateSelect_->setCurrentIndex(idx);
}

void DumpConfigDialog::deleteSelectedTemplate() {
    const QString name = templateSelect_->currentData().toString();
    if (name.isEmpty()) return;
    deleteDumpTemplate(storePath_, name);
    loadTemplatesToCombo();
}

void DumpConfigDialog::applyConfigToUi(const DumpConfig& cfg) {
    syncingUi_ = true;
    config_ = cfg;
    if (auto* btn = levelGroup_->button(int(config_.level)))
        btn->setChecked(true);
    chkStructure_->setChecked(config_.content.includeStructure);
    chkData_->setChecked(config_.content.includeData);
    chkIndexes_->setChecked(config_.content.includeIndexes);
    chkConstraints_->setChecked(config_.content.includeConstraints);
    chkTriggers_->setChecked(config_.content.includeTriggers);
    chkViews_->setChecked(config_.content.includeViews);
    chkRoutines_->setChecked(config_.content.includeRoutines);
    chkGrants_->setChecked(config_.content.includeGrants);
    chkCycleFree_->setChecked(config_.content.cycleFreeOrder);
    chkAddDrop_->setChecked(config_.content.addDropStatements);
    chkOmitSchema_->setChecked(config_.content.omitSchemaQualifier);
    excludeTablesInput_->setText(config_.excludeTablePatterns.join(QStringLiteral(", ")));
    globalWhereInput_->setText(config_.globalWhereClause);
    tableFilterInput_->setText(config_.tableFilterPattern);
    const int modeIdx = outputModeSelect_->findData(int(config_.outputMode));
    if (modeIdx >= 0) outputModeSelect_->setCurrentIndex(modeIdx);
    outputPathInput_->setText(config_.outputPath);
    chkOverwrite_->setChecked(config_.overwriteExisting);
    parallelismSpin_->setValue(config_.parallelism);
    tableParallelSpin_->setValue(config_.tableParallelism);
    tablePoolSpin_->setValue(config_.tablePool);
    chkCompress_->setChecked(config_.compress);
    compressAlgSelect_->setEnabled(config_.compress);
    compressLevelSpin_->setEnabled(config_.compress);
    const int algIdx = compressAlgSelect_->findData(config_.compressionAlgorithm);
    if (algIdx >= 0) compressAlgSelect_->setCurrentIndex(algIdx);
    compressLevelSpin_->setValue(config_.compressionLevel);
    splitSizeSpin_->setValue(int(config_.splitFileSizeMb));
    chkEncrypt_->setChecked(config_.encrypt);
    encryptAlgSelect_->setEnabled(config_.encrypt);
    encryptPwdInput_->setEnabled(config_.encrypt);
    const int encIdx = encryptAlgSelect_->findData(config_.encryptAlgorithm);
    if (encIdx >= 0) encryptAlgSelect_->setCurrentIndex(encIdx);
    syncingUi_ = false;
    rebuildTargetChipsAndTable();
    refreshValidation();
}

void DumpConfigDialog::chooseOutputPath() {
    if (config_.outputMode == DumpOutputMode::SingleFile) {
        const QString path = QFileDialog::getSaveFileName(
            this,
            quesail::trText(QStringLiteral("选择合并 SQL 输出文件")),
            defaultSingleFileDumpPath(defaultOpenDirectory(this, outputPathInput_->text()), profile_, config_.compress),
            quesail::trText(QStringLiteral("SQL 文件 (*.sql);;Gzip 压缩 SQL (*.sql.gz)")),
            nullptr,
            QFileDialog::DontConfirmOverwrite);
        if (!path.isEmpty())
            outputPathInput_->setText(path);
    } else {
        const QString dir = QFileDialog::getExistingDirectory(
            this,
            quesail::trText(QStringLiteral("选择导出目录")),
            defaultOpenDirectory(this, outputPathInput_->text()));
        if (!dir.isEmpty())
            outputPathInput_->setText(dir);
    }
}

void DumpConfigDialog::refreshValidation() {
    const auto res = validateDumpConfig(config_, profile_.driver);
    nextBtn_->setEnabled(res.valid);
    if (!res.errors.isEmpty()) {
        validationBanner_->setObjectName(QStringLiteral("dumpValidationError"));
        validationBanner_->setText(res.errors.join(QLatin1Char('\n')));
        validationBanner_->show();
    } else if (!res.warnings.isEmpty()) {
        validationBanner_->setObjectName(QStringLiteral("dumpValidationWarn"));
        validationBanner_->setText(res.warnings.join(QLatin1Char('\n')));
        validationBanner_->show();
    } else {
        validationBanner_->hide();
    }
    validationBanner_->style()->unpolish(validationBanner_);
    validationBanner_->style()->polish(validationBanner_);
}

DumpConfig DumpConfigDialog::currentConfig() const {
    return config_;
}

void DumpConfigDialog::setSelectedTargetsForTest(const QVector<DumpTargetItem>& targets) {
    config_.targets = targets;
    rebuildTargetChipsAndTable();
    refreshValidation();
}

bool DumpConfigDialog::isNextButtonEnabled() const {
    return nextBtn_ && nextBtn_->isEnabled();
}

QString DumpConfigDialog::cliPreviewText() const {
    return cliPreview_ ? cliPreview_->toPlainText() : QString{};
}

} // namespace quesail::ui
