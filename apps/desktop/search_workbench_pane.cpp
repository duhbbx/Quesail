#include "search_workbench_pane.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/search_index.hpp"
#include "quesail/ui_theme.hpp"
#include "query_session_controller.hpp"
#include "search_dialogs.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QCompleter>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStringListModel>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kTabOverview = 0;
constexpr int kTabIndices = 1;
constexpr int kTabDocuments = 2;
constexpr int kTabAliases = 3;
constexpr int kTabTemplates = 4;
constexpr int kTabConsole = 5;

QTableWidget *makeReadOnlyTable(const QStringList &headers, QWidget *parent = nullptr) {
    auto *table = new QTableWidget(0, headers.size(), parent);
    QStringList translated;
    for (const auto &header : headers) translated << quesail::trText(header);
    table->setHorizontalHeaderLabels(translated);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

SqlEditor *makeJsonView(bool readOnly, QWidget *parent = nullptr) {
    auto *editor = new SqlEditor(parent);
    editor->setDiagnosticContext(quesail::DatabaseKind::Elasticsearch);
    editor->setReadOnly(readOnly);
    return editor;
}

QFrame *makeSummaryCard(const QString &objectName, const QString &title, QLabel **valueOut, QWidget *parent = nullptr) {
    auto *card = new QFrame(parent);
    card->setObjectName(objectName);
    card->setProperty("searchStatCard", true);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(4);
    auto *titleLbl = new QLabel(quesail::trText(title));
    titleLbl->setProperty("searchCardTitle", true);
    auto *valueLbl = new QLabel(QStringLiteral("-"));
    valueLbl->setProperty("searchCardValue", true);
    valueLbl->setProperty("i18nSkip", true);
    auto f = valueLbl->font();
    f.setPointSize(f.pointSize() + 4);
    f.setBold(true);
    valueLbl->setFont(f);
    layout->addWidget(titleLbl);
    layout->addWidget(valueLbl);
    *valueOut = valueLbl;
    return card;
}

void collectMappingFields(const QJsonObject &properties, const QString &prefix, QStringList &out) {
    for (auto it = properties.constBegin(); it != properties.constEnd(); ++it) {
        const QString fullPath = prefix.isEmpty() ? it.key() : (prefix + QLatin1Char('.') + it.key());
        const auto obj = it.value().toObject();
        if (obj.contains("properties") && obj.value("properties").isObject()) {
            collectMappingFields(obj.value("properties").toObject(), fullPath, out);
        } else {
            out << fullPath;
        }
    }
}

QString compactValuePreview(const QJsonValue &val) {
    if (val.isUndefined() || val.isNull()) return {};
    if (val.isString()) return val.toString();
    if (val.isBool()) return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble()) return QString::number(val.toDouble());
    if (val.isObject()) return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    if (val.isArray()) return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

QJsonValue resolveFieldPath(const QJsonObject &obj, const QString &dottedPath) {
    const auto parts = dottedPath.split('.');
    QJsonValue cur(obj);
    for (const auto &part : parts) {
        if (!cur.isObject()) return {};
        cur = cur.toObject().value(part);
    }
    return cur;
}

QString jsonCommandString(const QJsonObject &cmd) {
    return QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Compact));
}
} // namespace

SearchWorkbenchPane::SearchWorkbenchPane(const quesail::ConnectionProfile &profile,
                                         quesail::QueryService &service,
                                         ResolveProfile resolveProfile,
                                         std::function<void(const QString &)> openQueryDraft,
                                         std::function<void()> onCatalogMutated,
                                         QWidget *parent)
    : WorkspacePane(parent),
      service_(service),
      resolveProfile_(std::move(resolveProfile)),
      openQueryDraft_(std::move(openQueryDraft)),
      onCatalogMutated_(std::move(onCatalogMutated)),
      sessionId_(QuerySessionController::createLocalResultSessionId()),
      readOnly_(profile.readOnly),
      connectionName_(profile.name) {
    profileId = profile.id;
    database = profile.database;
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("searchWorkbenchPane"));

    setupUi();

    connect(&service_, &quesail::QueryService::completed,
            this, &SearchWorkbenchPane::handleOutcome);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    syncSearchEditorCompletionContexts();
    refreshThemeStyles();
    updateControls();
}

void SearchWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // Header
    auto *header = new QHBoxLayout;
    compactToolbarRow(header, 0, 0, 0);
    titleLabel_ = new QLabel(connectionName_);
    titleLabel_->setProperty("i18nSkip", true);
    auto tf = titleLabel_->font();
    tf.setBold(true);
    tf.setPointSize(tf.pointSize() + 1);
    titleLabel_->setFont(tf);
    header->addWidget(titleLabel_);

    clusterBadge_ = new QLabel(quesail::trText(QStringLiteral("集群状态：未知")));
    clusterBadge_->setObjectName(QStringLiteral("esClusterBadge"));
    header->addWidget(clusterBadge_);

    readOnlyBadge_ = new QLabel(quesail::trText(QStringLiteral("只读连接")));
    readOnlyBadge_->setObjectName(QStringLiteral("esReadOnlyBadge"));
    readOnlyBadge_->setVisible(readOnly_);
    header->addWidget(readOnlyBadge_);

    header->addStretch(1);

    openQueryBtn_ = new Button(QStringLiteral("打开 JSON 查询"), QStringLiteral("esWorkbenchOpenQuery"), Icon::Query);
    connect(openQueryBtn_, &QToolButton::clicked, this, [this] {
        if (openQueryDraft_) {
            const auto currentIdx = selectedIndexEntry();
            const QString target = currentIdx ? currentIdx->index : QStringLiteral("my_index");
            const QJsonObject draft{
                {"operation", QStringLiteral("search")},
                {"index", target},
                {"body", QJsonObject{{"query", QJsonObject{{"match_all", QJsonObject{}}}}, {"size", 20}}}
            };
            openQueryDraft_(QString::fromUtf8(QJsonDocument(draft).toJson(QJsonDocument::Indented)));
        }
    });
    header->addWidget(openQueryBtn_);

    refreshTabBtn_ = new Button(QStringLiteral("刷新当前页"), QStringLiteral("esWorkbenchRefresh"), Icon::Refresh);
    connect(refreshTabBtn_, &QToolButton::clicked, this, [this] {
        switch (tabs_->currentIndex()) {
        case kTabOverview: loadOverview(); break;
        case kTabIndices: loadIndices(); break;
        case kTabDocuments: runDocumentSearch(docsOffset_); break;
        case kTabAliases: loadAliases(); break;
        case kTabTemplates: loadTemplates(); break;
        default: break;
        }
    });
    header->addWidget(refreshTabBtn_);
    root->addLayout(header);

    tabs_ = new QTabWidget;
    tabs_->setObjectName(QStringLiteral("searchWorkbenchTabs"));
    tabs_->addTab(buildOverviewTab(), quesail::trText(QStringLiteral("集群概览")));
    tabs_->addTab(buildIndicesTab(), quesail::trText(QStringLiteral("索引管理")));
    tabs_->addTab(buildDocumentsTab(), quesail::trText(QStringLiteral("文档浏览")));
    tabs_->addTab(buildAliasesTab(), quesail::trText(QStringLiteral("别名管理")));
    tabs_->addTab(buildTemplatesTab(), quesail::trText(QStringLiteral("索引模板")));
    tabs_->addTab(buildRestConsoleTab(), quesail::trText(QStringLiteral("REST 控制台")));
    root->addWidget(tabs_, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")));
    statusLabel_->setObjectName(QStringLiteral("esWorkbenchStatus"));
    root->addWidget(statusLabel_);

    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        const int bit = 1 << index;
        if (tabLoadedMask_ & bit) return;
        tabLoadedMask_ |= bit;
        switch (index) {
        case kTabOverview: loadOverview(); break;
        case kTabIndices: loadIndices(); break;
        case kTabDocuments:
            if (indices_.isEmpty()) {
        loadIndices();
        tabLoadedMask_ |= (1 << kTabIndices);
    }
            if (!docsIndexSelect_->currentText().trimmed().isEmpty())
                runDocumentSearch(0);
            break;
        case kTabAliases: loadAliases(); break;
        case kTabTemplates: loadTemplates(); break;
        default: break;
        }
    });
}

QWidget *SearchWorkbenchPane::buildOverviewTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *cardsRow = new QHBoxLayout;
    cardsRow->setObjectName(QStringLiteral("esOverviewCards"));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("esCardCluster"), QStringLiteral("集群健康"), &cardClusterValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("esCardNodes"), QStringLiteral("节点数"), &cardNodesValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("esCardShards"), QStringLiteral("活跃分片"), &cardShardsValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("esCardUnassigned"), QStringLiteral("未分配分片"), &cardUnassignedValue_));
    layout->addLayout(cardsRow);

    auto *subTabs = new QTabWidget;
    subTabs->setObjectName(QStringLiteral("esOverviewSubTabs"));

    nodesTable_ = makeReadOnlyTable({
        QStringLiteral("节点名称"), QStringLiteral("IP"), QStringLiteral("角色"), QStringLiteral("主节点"),
        QStringLiteral("堆内存%"), QStringLiteral("内存%"), QStringLiteral("CPU%"),
        QStringLiteral("1m 负载"), QStringLiteral("磁盘%"), QStringLiteral("运行时间"), QStringLiteral("版本")
    });
    nodesTable_->setObjectName(QStringLiteral("esNodesTable"));
    subTabs->addTab(nodesTable_, quesail::trText(QStringLiteral("节点列表")));

    auto *shardsPage = new QWidget;
    auto *shardsLayout = new QVBoxLayout(shardsPage);
    shardsLayout->setContentsMargins(0, 6, 0, 0);
    auto *shardFilterRow = new QHBoxLayout;
    shardIndexFilter_ = new TextInput;
    shardIndexFilter_->setPlaceholderText(QStringLiteral("按索引名称筛选分片"));
    shardStateFilter_ = new Select;
    shardStateFilter_->addItem(quesail::trText(QStringLiteral("全部状态")), QString());
    shardStateFilter_->addItem(QStringLiteral("STARTED"), QStringLiteral("STARTED"));
    shardStateFilter_->addItem(QStringLiteral("UNASSIGNED"), QStringLiteral("UNASSIGNED"));
    shardStateFilter_->addItem(QStringLiteral("INITIALIZING"), QStringLiteral("INITIALIZING"));
    shardStateFilter_->addItem(QStringLiteral("RELOCATING"), QStringLiteral("RELOCATING"));
    shardFilterRow->addWidget(shardIndexFilter_, 1);
    shardFilterRow->addWidget(shardStateFilter_);
    shardsLayout->addLayout(shardFilterRow);

    shardsTable_ = makeReadOnlyTable({
        QStringLiteral("索引"), QStringLiteral("分片"), QStringLiteral("主/副"), QStringLiteral("状态"),
        QStringLiteral("文档数"), QStringLiteral("存储大小"), QStringLiteral("IP"), QStringLiteral("节点"),
        QStringLiteral("未分配原因")
    });
    shardsTable_->setObjectName(QStringLiteral("esShardsTable"));
    shardsLayout->addWidget(shardsTable_, 1);

    const auto refilterShards = [this] {
        const QString idxTerm = shardIndexFilter_->text().trimmed();
        const QString stateTerm = shardStateFilter_->currentData().toString();
        shardsTable_->setRowCount(0);
        for (const auto &val : std::as_const(cachedShards_)) {
            const auto rowArr = val.toArray();
            const QString idx = rowArr.at(0).toString();
            const QString state = rowArr.at(3).toString();
            if (!idxTerm.isEmpty() && !idx.contains(idxTerm, Qt::CaseInsensitive)) continue;
            if (!stateTerm.isEmpty() && state != stateTerm) continue;
            const int r = shardsTable_->rowCount();
            shardsTable_->insertRow(r);
            for (int c = 0; c < qMin(9, int(rowArr.size())); ++c) {
                auto *item = new QTableWidgetItem(rowArr.at(c).toString());
                shardsTable_->setItem(r, c, item);
            }
        }
    };
    connect(shardIndexFilter_, &QLineEdit::textChanged, this, refilterShards);
    connect(shardStateFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refilterShards);
    subTabs->addTab(shardsPage, quesail::trText(QStringLiteral("分片分配")));

    layout->addWidget(subTabs, 1);
    return page;
}

QWidget *SearchWorkbenchPane::buildIndicesTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    indicesFilterInput_ = new TextInput;
    indicesFilterInput_->setObjectName(QStringLiteral("esIndicesFilterInput"));
    indicesFilterInput_->setPlaceholderText(QStringLiteral("过滤索引名称"));
    showSystemIndicesCheck_ = new CheckBox(QStringLiteral("显示系统索引"));
    showSystemIndicesCheck_->setObjectName(QStringLiteral("esShowSystemIndices"));
    createIndexBtn_ = new Button(QStringLiteral("新建索引"), QStringLiteral("esCreateIndexBtn"), Icon::Add);
    reindexBtn_ = new Button(QStringLiteral("数据迁移 Reindex"), QStringLiteral("esReindexBtn"), Icon::Compare);
    auto *refreshBtn = new Button(QStringLiteral("刷新"), QStringLiteral("esRefreshIndicesBtn"), Icon::Refresh);

    topRow->addWidget(indicesFilterInput_, 1);
    topRow->addWidget(showSystemIndicesCheck_);
    topRow->addWidget(createIndexBtn_);
    topRow->addWidget(reindexBtn_);
    topRow->addWidget(refreshBtn);
    layout->addLayout(topRow);

    auto *actionRow = new QHBoxLayout;
    compactToolbarRow(actionRow, 0, 0, 0);
    browseDocsBtn_ = new Button(QStringLiteral("浏览文档"), QStringLiteral("esBrowseIndexDocs"), Icon::Search);
    generateIndexDataBtn_ = new Button(QStringLiteral("数据生成"), QStringLiteral("esGenerateIndexDataBtn"), Icon::Sequence);
    openIndexBtn_ = new Button(QStringLiteral("打开"), QStringLiteral("esOpenIndexBtn"), Icon::Run);
    closeIndexBtn_ = new Button(QStringLiteral("关闭"), QStringLiteral("esCloseIndexBtn"), Icon::Close);
    refreshIndexBtn_ = new Button(QStringLiteral("Refresh"), QStringLiteral("esIndexRefreshBtn"), Icon::Refresh);
    flushIndexBtn_ = new Button(QStringLiteral("Flush"), QStringLiteral("esIndexFlushBtn"), Icon::Save);
    forcemergeIndexBtn_ = new Button(QStringLiteral("Forcemerge"), QStringLiteral("esIndexForcemergeBtn"), Icon::Repair);
    editSettingsBtn_ = new Button(QStringLiteral("编辑设置"), QStringLiteral("esEditIndexSettingsBtn"), Icon::Settings);
    editMappingBtn_ = new Button(QStringLiteral("更新映射"), QStringLiteral("esEditIndexMappingBtn"), Icon::Columns);
    deleteIndexBtn_ = new Button(QStringLiteral("删除索引"), QStringLiteral("esDeleteIndexBtn"), Icon::Remove);

    for (auto *btn : {browseDocsBtn_, generateIndexDataBtn_, openIndexBtn_, closeIndexBtn_, refreshIndexBtn_,
                      flushIndexBtn_, forcemergeIndexBtn_, editSettingsBtn_, editMappingBtn_, deleteIndexBtn_})
        actionRow->addWidget(btn);
    actionRow->addStretch(1);
    layout->addLayout(actionRow);

    auto *splitter = new QSplitter(Qt::Vertical);
    indicesTable_ = makeReadOnlyTable({
        QStringLiteral("健康"), QStringLiteral("索引"), QStringLiteral("状态"),
        QStringLiteral("主分片"), QStringLiteral("副本"), QStringLiteral("文档数"),
        QStringLiteral("已删文档"), QStringLiteral("主存储"), QStringLiteral("总存储"), QStringLiteral("UUID")
    });
    indicesTable_->setObjectName(QStringLiteral("esIndicesTable"));
    indicesTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    splitter->addWidget(indicesTable_);

    indexInspectorTabs_ = new QTabWidget;
    indexInspectorTabs_->setObjectName(QStringLiteral("esIndexInspectorTabs"));
    indexMappingView_ = makeJsonView(true);
    indexMappingView_->setObjectName(QStringLiteral("esIndexMappingView"));
    indexSettingsView_ = makeJsonView(true);
    indexSettingsView_->setObjectName(QStringLiteral("esIndexSettingsView"));
    indexStatsView_ = makeJsonView(true);
    indexStatsView_->setObjectName(QStringLiteral("esIndexStatsView"));
    indexInspectorTabs_->addTab(indexMappingView_, quesail::trText(QStringLiteral("字段映射")));
    indexInspectorTabs_->addTab(indexSettingsView_, quesail::trText(QStringLiteral("索引设置")));
    indexInspectorTabs_->addTab(indexStatsView_, quesail::trText(QStringLiteral("索引统计")));
    splitter->addWidget(indexInspectorTabs_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter, 1);

    connect(indicesFilterInput_, &QLineEdit::textChanged, this, &SearchWorkbenchPane::renderIndicesTable);
    connect(showSystemIndicesCheck_, &QCheckBox::toggled, this, &SearchWorkbenchPane::renderIndicesTable);
    connect(refreshBtn, &QToolButton::clicked, this, &SearchWorkbenchPane::loadIndices);
    connect(createIndexBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::createIndex);
    connect(reindexBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::runReindex);
    connect(browseDocsBtn_, &QToolButton::clicked, this, [this] {
        if (const auto entry = selectedIndexEntry()) {
            selectDocumentsIndex(entry->index);
            tabs_->setCurrentIndex(kTabDocuments);
            runDocumentSearch(0);
        }
    });
    connect(generateIndexDataBtn_, &QToolButton::clicked, this, [this] {
        const auto entry = selectedIndexEntry();
        emit generateDataRequested(entry ? entry->index : QString{});
    });
    connect(indicesTable_, &QWidget::customContextMenuRequested,
            this, &SearchWorkbenchPane::showIndicesContextMenu);
    connect(openIndexBtn_, &QToolButton::clicked, this, [this] { runIndexLifecycle(QStringLiteral("openIndex")); });
    connect(closeIndexBtn_, &QToolButton::clicked, this, [this] { runIndexLifecycle(QStringLiteral("closeIndex")); });
    connect(refreshIndexBtn_, &QToolButton::clicked, this, [this] { runIndexLifecycle(QStringLiteral("refreshIndex")); });
    connect(flushIndexBtn_, &QToolButton::clicked, this, [this] { runIndexLifecycle(QStringLiteral("flushIndex")); });
    connect(forcemergeIndexBtn_, &QToolButton::clicked, this, [this] {
        runIndexLifecycle(QStringLiteral("forcemergeIndex"), QJsonObject{{"maxSegments", 1}});
    });
    connect(editSettingsBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::editSelectedIndexSettings);
    connect(editMappingBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::editSelectedIndexMapping);
    connect(deleteIndexBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::deleteSelectedIndex);
    connect(indicesTable_, &QTableWidget::itemSelectionChanged, this, &SearchWorkbenchPane::inspectSelectedIndex);
    connect(indicesTable_, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        if (const auto entry = selectedIndexEntry()) {
            selectDocumentsIndex(entry->index);
            tabs_->setCurrentIndex(kTabDocuments);
            runDocumentSearch(0);
        }
    });
    return page;
}

QWidget *SearchWorkbenchPane::buildDocumentsTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    docsIndexSelect_ = new Select;
    docsIndexSelect_->setObjectName(QStringLiteral("esDocsIndexSelect"));
    docsIndexSelect_->setEditable(true);
    docsIndexSelect_->setMinimumWidth(190);
    docsDslModeCheck_ = new CheckBox(QStringLiteral("高级 DSL"));
    docsDslModeCheck_->setObjectName(QStringLiteral("esDocsDslMode"));
    docsPageSizeSelect_ = new Select;
    for (int sz : {20, 50, 100, 200}) docsPageSizeSelect_->addItem(QString::number(sz), sz);
    auto *searchBtn = new Button(QStringLiteral("查询文档"), QStringLiteral("esDocsSearchBtn"), Icon::Search);
    docsPrevBtn_ = new Button(QStringLiteral("上一页"), QStringLiteral("esDocsPrevBtn"), Icon::Previous);
    docsNextBtn_ = new Button(QStringLiteral("下一页"), QStringLiteral("esDocsNextBtn"), Icon::Next);
    docsPageLabel_ = new QLabel(QStringLiteral("0-0"));
    docsPageLabel_->setProperty("i18nSkip", true);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("索引/别名"))));
    topRow->addWidget(docsIndexSelect_);
    topRow->addWidget(docsDslModeCheck_);
    topRow->addWidget(docsPageSizeSelect_);
    topRow->addWidget(searchBtn);
    topRow->addWidget(docsPrevBtn_);
    topRow->addWidget(docsNextBtn_);
    topRow->addWidget(docsPageLabel_);
    topRow->addStretch(1);
    layout->addLayout(topRow);

    docsQuickBar_ = new QWidget;
    auto *quickLayout = new QHBoxLayout(docsQuickBar_);
    compactToolbarRow(quickLayout, 0, 0, 0);
    docsFieldSelect_ = new Select;
    docsFieldSelect_->setEditable(true);
    docsFieldSelect_->setObjectName(QStringLiteral("esDocsFieldSelect"));
    docsOpSelect_ = new Select;
    docsOpSelect_->setObjectName(QStringLiteral("esDocsOpSelect"));
    docsOpSelect_->addItem(quesail::trText(QStringLiteral("全部匹配")), QStringLiteral("match_all"));
    docsOpSelect_->addItem(quesail::trText(QStringLiteral("全文匹配 (match)")), QStringLiteral("match"));
    docsOpSelect_->addItem(quesail::trText(QStringLiteral("精确匹配 (term)")), QStringLiteral("term"));
    docsOpSelect_->addItem(quesail::trText(QStringLiteral("前缀匹配 (prefix)")), QStringLiteral("prefix"));
    docsOpSelect_->addItem(quesail::trText(QStringLiteral("通配符 (wildcard)")), QStringLiteral("wildcard"));
    docsOpSelect_->addItem(quesail::trText(QStringLiteral("字段存在 (exists)")), QStringLiteral("exists"));
    docsValueInput_ = new TextInput;
    docsValueInput_->setObjectName(QStringLiteral("esDocsValueInput"));
    docsValueInput_->setPlaceholderText(QStringLiteral("输入检索值，如 active 或 *demo*"));
    docsSortFieldSelect_ = new Select;
    docsSortFieldSelect_->setEditable(true);
    docsSortFieldSelect_->addItem(quesail::trText(QStringLiteral("默认相关性")), QString());
    docsSortDirSelect_ = new Select;
    docsSortDirSelect_->addItem(QStringLiteral("desc"), QStringLiteral("desc"));
    docsSortDirSelect_->addItem(QStringLiteral("asc"), QStringLiteral("asc"));
    quickLayout->addWidget(docsFieldSelect_);
    quickLayout->addWidget(docsOpSelect_);
    quickLayout->addWidget(docsValueInput_, 1);
    quickLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("排序"))));
    quickLayout->addWidget(docsSortFieldSelect_);
    quickLayout->addWidget(docsSortDirSelect_);
    layout->addWidget(docsQuickBar_);

    docsDslBar_ = new QWidget;
    docsDslBar_->setVisible(false);
    auto *dslLayout = new QVBoxLayout(docsDslBar_);
    dslLayout->setContentsMargins(0, 0, 0, 0);
    auto *dslTools = new QHBoxLayout;
    compactToolbarRow(dslTools, 0, 0, 0);
    docsPresetBtn_ = new Button(QStringLiteral("DSL 模板"), QStringLiteral("esDocsDslPresetBtn"), Icon::Bi);
    docsPresetMenu_ = attachToolbarMenu(docsPresetBtn_, Qt::AlignLeft);
    addIconAction(*docsPresetMenu_, Icon::Search, QStringLiteral("全部文档 (match_all)"), this, [this] { insertDocumentDslPreset(QStringLiteral("match_all")); });
    addIconAction(*docsPresetMenu_, Icon::Filter, QStringLiteral("布尔过滤 (bool/filter)"), this, [this] { insertDocumentDslPreset(QStringLiteral("bool")); });
    addIconAction(*docsPresetMenu_, Icon::Bi, QStringLiteral("Terms 聚合统计"), this, [this] { insertDocumentDslPreset(QStringLiteral("aggs")); });
    auto *dslFormatBtn = new Button(QStringLiteral("格式化 JSON"), QStringLiteral("esDocsFormatDsl"), Icon::Format);
    dslTools->addWidget(docsPresetBtn_);
    dslTools->addWidget(dslFormatBtn);
    dslTools->addStretch(1);
    dslLayout->addLayout(dslTools);
    docsDslEditor_ = makeJsonView(false);
    docsDslEditor_->setObjectName(QStringLiteral("esDocsDslEditor"));
    docsDslEditor_->setMaximumHeight(140);
    docsDslEditor_->setPlainText(QStringLiteral("{\n  \"query\": {\n    \"match_all\": {}\n  }\n}"));
    dslLayout->addWidget(docsDslEditor_);
    layout->addWidget(docsDslBar_);

    connect(dslFormatBtn, &QToolButton::clicked, this, [this] {
        QJsonParseError err{};
        const auto doc = QJsonDocument::fromJson(docsDslEditor_->toPlainText().toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject())
            docsDslEditor_->setPlainText(QString::fromUtf8(doc.toJson(QJsonDocument::Indented)));
    });

    auto *crudRow = new QHBoxLayout;
    compactToolbarRow(crudRow, 0, 0, 0);
    docsNewBtn_ = new Button(QStringLiteral("新建文档"), QStringLiteral("esDocsNewBtn"), Icon::Add);
    docsEditBtn_ = new Button(QStringLiteral("弹窗编辑"), QStringLiteral("esDocsEditBtn"), Icon::Edit);
    docsDeleteBtn_ = new Button(QStringLiteral("删除文档"), QStringLiteral("esDocsDeleteBtn"), Icon::Remove);
    docsBulkBtn_ = new Button(QStringLiteral("Bulk 批量导入"), QStringLiteral("esDocsBulkBtn"), Icon::Import);
    docsGenerateDataBtn_ = new Button(QStringLiteral("数据生成"), QStringLiteral("esDocsGenerateDataBtn"), Icon::Sequence);
    auto *exportBtn = new Button(QStringLiteral("导出 JSON"), QStringLiteral("esDocsExportBtn"), Icon::Export);
    crudRow->addWidget(docsNewBtn_);
    crudRow->addWidget(docsEditBtn_);
    crudRow->addWidget(docsDeleteBtn_);
    crudRow->addWidget(docsBulkBtn_);
    crudRow->addWidget(docsGenerateDataBtn_);
    crudRow->addWidget(exportBtn);
    crudRow->addStretch(1);
    layout->addLayout(crudRow);

    auto *splitter = new QSplitter(Qt::Horizontal);
    docsTable_ = makeReadOnlyTable({QStringLiteral("文档 ID"), QStringLiteral("_score"), QStringLiteral("内容摘要")});
    docsTable_->setObjectName(QStringLiteral("esDocsTable"));
    docsTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    splitter->addWidget(docsTable_);

    auto *detailPane = new QWidget;
    auto *detailLayout = new QVBoxLayout(detailPane);
    detailLayout->setContentsMargins(4, 0, 0, 0);
    docMetaLabel_ = new QLabel(quesail::trText(QStringLiteral("选择一条文档以查看或内联编辑 JSON")));
    docMetaLabel_->setProperty("i18nSkip", true);
    docMetaLabel_->setWordWrap(true);
    detailLayout->addWidget(docMetaLabel_);

    auto *detailActions = new QHBoxLayout;
    compactToolbarRow(detailActions, 0, 0, 0);
    docSaveOverwriteBtn_ = new Button(QStringLiteral("覆盖保存"), QStringLiteral("esDocSaveOverwrite"), Icon::Save);
    docSavePartialBtn_ = new Button(QStringLiteral("局部更新"), QStringLiteral("esDocSavePartial"), Icon::Edit);
    auto *copyDocBtn = new Button(QStringLiteral("复制 JSON"), QStringLiteral("esDocCopyJson"), Icon::Copy);
    detailActions->addWidget(docSaveOverwriteBtn_);
    detailActions->addWidget(docSavePartialBtn_);
    detailActions->addWidget(copyDocBtn);
    detailActions->addStretch(1);
    detailLayout->addLayout(detailActions);

    docJsonEditor_ = makeJsonView(readOnly_);
    docJsonEditor_->setObjectName(QStringLiteral("esDocJsonEditor"));
    detailLayout->addWidget(docJsonEditor_, 2);

    docsAggsBox_ = new QWidget;
    docsAggsBox_->setVisible(false);
    auto *aggsLayout = new QVBoxLayout(docsAggsBox_);
    aggsLayout->setContentsMargins(0, 4, 0, 0);
    aggsLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("聚合统计结果"))));
    docsAggsEditor_ = makeJsonView(true);
    docsAggsEditor_->setObjectName(QStringLiteral("esDocsAggsEditor"));
    docsAggsEditor_->setMaximumHeight(160);
    aggsLayout->addWidget(docsAggsEditor_);
    detailLayout->addWidget(docsAggsBox_, 1);

    splitter->addWidget(detailPane);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter, 1);

    connect(docsDslModeCheck_, &QCheckBox::toggled, this, [this](bool dsl) {
        docsQuickBar_->setVisible(!dsl);
        docsDslBar_->setVisible(dsl);
    });
    connect(docsIndexSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const QString idx = docsIndexSelect_->currentText().trimmed();
        if (!idx.isEmpty()) loadDocumentFieldSchema(idx);
    });
    connect(searchBtn, &QToolButton::clicked, this, [this] { runDocumentSearch(0); });
    connect(docsValueInput_, &QLineEdit::returnPressed, this, [this] { runDocumentSearch(0); });
    connect(docsPrevBtn_, &QToolButton::clicked, this, [this] {
        const int sz = docsPageSizeSelect_->currentData().toInt();
        runDocumentSearch(qMax(0, docsOffset_ - sz));
    });
    connect(docsNextBtn_, &QToolButton::clicked, this, [this] {
        const int sz = docsPageSizeSelect_->currentData().toInt();
        runDocumentSearch(docsOffset_ + sz);
    });
    connect(docsTable_, &QTableWidget::itemSelectionChanged, this, &SearchWorkbenchPane::showSelectedDocumentDetails);
    connect(docsNewBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::createDocument);
    connect(docsEditBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::editSelectedDocument);
    connect(docsDeleteBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::deleteSelectedDocument);
    connect(docsBulkBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::importBulkDocuments);
    connect(docsGenerateDataBtn_, &QToolButton::clicked, this, [this] {
        emit generateDataRequested(docsIndexSelect_->currentText().trimmed());
    });
    connect(docsTable_, &QWidget::customContextMenuRequested,
            this, &SearchWorkbenchPane::showDocumentsContextMenu);
    connect(exportBtn, &QToolButton::clicked, this, &SearchWorkbenchPane::exportVisibleHitsJson);
    connect(docSaveOverwriteBtn_, &QToolButton::clicked, this, [this] { saveInlineDocument(false); });
    connect(docSavePartialBtn_, &QToolButton::clicked, this, [this] { saveInlineDocument(true); });
    connect(copyDocBtn, &QToolButton::clicked, this, [this] {
        if (auto *clip = QApplication::clipboard()) clip->setText(docJsonEditor_->toPlainText());
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制文档 JSON")));
    });
    return page;
}

QWidget *SearchWorkbenchPane::buildAliasesTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    aliasesFilterInput_ = new TextInput;
    aliasesFilterInput_->setObjectName(QStringLiteral("esAliasesFilterInput"));
    aliasesFilterInput_->setPlaceholderText(QStringLiteral("按别名或索引名称过滤"));
    addAliasBtn_ = new Button(QStringLiteral("绑定 / 切换别名"), QStringLiteral("esAddAliasBtn"), Icon::Add);
    auto *refreshBtn = new Button(QStringLiteral("刷新"), QStringLiteral("esRefreshAliasesBtn"), Icon::Refresh);
    bar->addWidget(aliasesFilterInput_, 1);
    bar->addWidget(addAliasBtn_);
    bar->addWidget(refreshBtn);
    layout->addLayout(bar);

    aliasesTable_ = makeReadOnlyTable({
        QStringLiteral("别名"), QStringLiteral("目标索引"), QStringLiteral("写索引"),
        QStringLiteral("路由"), QStringLiteral("过滤条件"), QStringLiteral("操作")
    });
    aliasesTable_->setObjectName(QStringLiteral("esAliasesTable"));
    layout->addWidget(aliasesTable_, 1);

    connect(aliasesFilterInput_, &QLineEdit::textChanged, this, &SearchWorkbenchPane::renderAliasesTable);
    connect(addAliasBtn_, &QToolButton::clicked, this, [this] { addOrSwitchAlias(); });
    connect(refreshBtn, &QToolButton::clicked, this, &SearchWorkbenchPane::loadAliases);
    return page;
}

QWidget *SearchWorkbenchPane::buildTemplatesTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    templatesFilterInput_ = new TextInput;
    templatesFilterInput_->setObjectName(QStringLiteral("esTemplatesFilterInput"));
    templatesFilterInput_->setPlaceholderText(QStringLiteral("按模板名称或模式过滤"));
    newTemplateBtn_ = new Button(QStringLiteral("新建模板"), QStringLiteral("esNewTemplateBtn"), Icon::Add);
    editTemplateBtn_ = new Button(QStringLiteral("编辑模板"), QStringLiteral("esEditTemplateBtn"), Icon::Edit);
    deleteTemplateBtn_ = new Button(QStringLiteral("删除模板"), QStringLiteral("esDeleteTemplateBtn"), Icon::Remove);
    auto *refreshBtn = new Button(QStringLiteral("刷新"), QStringLiteral("esRefreshTemplatesBtn"), Icon::Refresh);
    bar->addWidget(templatesFilterInput_, 1);
    bar->addWidget(newTemplateBtn_);
    bar->addWidget(editTemplateBtn_);
    bar->addWidget(deleteTemplateBtn_);
    bar->addWidget(refreshBtn);
    layout->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Horizontal);
    templatesTable_ = makeReadOnlyTable({QStringLiteral("模板名称"), QStringLiteral("索引匹配模式"), QStringLiteral("优先级")});
    templatesTable_->setObjectName(QStringLiteral("esTemplatesTable"));
    splitter->addWidget(templatesTable_);

    templateDetailEditor_ = makeJsonView(true);
    templateDetailEditor_->setObjectName(QStringLiteral("esTemplateDetailEditor"));
    splitter->addWidget(templateDetailEditor_);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    layout->addWidget(splitter, 1);

    connect(templatesFilterInput_, &QLineEdit::textChanged, this, &SearchWorkbenchPane::renderTemplatesTable);
    connect(newTemplateBtn_, &QToolButton::clicked, this, [this] { createOrEditTemplate(false); });
    connect(editTemplateBtn_, &QToolButton::clicked, this, [this] { createOrEditTemplate(true); });
    connect(deleteTemplateBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::deleteSelectedTemplate);
    connect(refreshBtn, &QToolButton::clicked, this, &SearchWorkbenchPane::loadTemplates);
    connect(templatesTable_, &QTableWidget::itemSelectionChanged, this, &SearchWorkbenchPane::showSelectedTemplateDetails);
    return page;
}

QWidget *SearchWorkbenchPane::buildRestConsoleTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    restMethodSelect_ = new Select;
    restMethodSelect_->setObjectName(QStringLiteral("esRestMethod"));
    for (const auto &m : {"GET", "POST", "PUT", "DELETE", "HEAD"})
        restMethodSelect_->addItem(QString::fromLatin1(m), QString::fromLatin1(m));
    restPathInput_ = new TextInput(QStringLiteral("/_cluster/health"));
    restPathInput_->setObjectName(QStringLiteral("esRestPath"));
    restPathInput_->setPlaceholderText(QStringLiteral("/_search 或 /my_index/_settings"));
    restPathModel_ = new QStringListModel(restPathInput_);
    restPathCompleter_ = new QCompleter(restPathModel_, restPathInput_);
    restPathCompleter_->setCaseSensitivity(Qt::CaseInsensitive);
    restPathCompleter_->setFilterMode(Qt::MatchContains);
    restPathInput_->setCompleter(restPathCompleter_);
    restSendBtn_ = new Button(QStringLiteral("发送请求"), QStringLiteral("esRestSend"), Icon::Run);
    auto *formatBtn = new Button(QStringLiteral("格式化 JSON"), QStringLiteral("esRestFormat"), Icon::Format);
    restPresetBtn_ = new Button(QStringLiteral("API 预设"), QStringLiteral("esRestPresets"), Icon::Bi);
    restPresetMenu_ = attachToolbarMenu(restPresetBtn_, Qt::AlignLeft);
    addIconAction(*restPresetMenu_, Icon::Info, QStringLiteral("集群健康 GET /_cluster/health"), this, [this] {
        insertRestPreset(QStringLiteral("GET"), QStringLiteral("/_cluster/health"));
    });
    addIconAction(*restPresetMenu_, Icon::Bi, QStringLiteral("集群状态 GET /_cluster/stats"), this, [this] {
        insertRestPreset(QStringLiteral("GET"), QStringLiteral("/_cluster/stats"));
    });
    addIconAction(*restPresetMenu_, Icon::Tables, QStringLiteral("节点状态 GET /_cat/nodes?v"), this, [this] {
        insertRestPreset(QStringLiteral("GET"), QStringLiteral("/_cat/nodes?format=json"));
    });
    addIconAction(*restPresetMenu_, Icon::Search, QStringLiteral("全局搜索 POST /_search"), this, [this] {
        insertRestPreset(QStringLiteral("POST"), QStringLiteral("/_search"),
                         QJsonObject{{"query", QJsonObject{{"match_all", QJsonObject{}}}}, {"size", 10}});
    });
    addIconAction(*restPresetMenu_, Icon::Columns, QStringLiteral("分词测试 POST /_analyze"), this, [this] {
        insertRestPreset(QStringLiteral("POST"), QStringLiteral("/_analyze"),
                         QJsonObject{{"analyzer", QStringLiteral("standard")}, {"text", QStringLiteral("Elasticsearch 2026 测试")}});
    });
    restHistorySelect_ = new Select;
    restHistorySelect_->setObjectName(QStringLiteral("esRestHistory"));
    restHistorySelect_->setMinimumWidth(180);
    restHistorySelect_->addItem(quesail::trText(QStringLiteral("请求历史")), -1);

    topRow->addWidget(restMethodSelect_);
    topRow->addWidget(restPathInput_, 1);
    topRow->addWidget(restSendBtn_);
    topRow->addWidget(formatBtn);
    topRow->addWidget(restPresetBtn_);
    topRow->addWidget(restHistorySelect_);
    layout->addLayout(topRow);

    auto *splitter = new QSplitter(Qt::Horizontal);
    restRequestEditor_ = makeJsonView(false);
    restRequestEditor_->setObjectName(QStringLiteral("esRestRequestEditor"));
    restRequestEditor_->setPlaceholderText(QStringLiteral("输入 JSON 请求体（GET / HEAD / DELETE 通常无需请求体）"));
    splitter->addWidget(restRequestEditor_);

    auto *rightPane = new QWidget;
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(4, 0, 0, 0);
    auto *respHeader = new QHBoxLayout;
    compactToolbarRow(respHeader, 0, 0, 0);
    restStatusBadge_ = new QLabel(quesail::trText(QStringLiteral("尚未发送")));
    restStatusBadge_->setObjectName(QStringLiteral("esRestStatusBadge"));
    restMetricsLabel_ = new QLabel;
    restMetricsLabel_->setProperty("i18nSkip", true);
    auto *copyRespBtn = new Button(QStringLiteral("复制响应"), QStringLiteral("esRestCopyResponse"), Icon::Copy);
    respHeader->addWidget(restStatusBadge_);
    respHeader->addWidget(restMetricsLabel_, 1);
    respHeader->addWidget(copyRespBtn);
    rightLayout->addLayout(respHeader);

    restResponseEditor_ = makeJsonView(true);
    restResponseEditor_->setObjectName(QStringLiteral("esRestResponseEditor"));
    rightLayout->addWidget(restResponseEditor_, 1);
    splitter->addWidget(rightPane);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    connect(restSendBtn_, &QToolButton::clicked, this, &SearchWorkbenchPane::executeRestRequest);
    connect(restPathInput_, &QLineEdit::returnPressed, this, &SearchWorkbenchPane::executeRestRequest);
    connect(restPathInput_, &QLineEdit::textChanged, this, &SearchWorkbenchPane::syncSearchEditorCompletionContexts);
    auto *shortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), restRequestEditor_);
    shortcut->setContext(Qt::WidgetShortcut);
    connect(shortcut, &QShortcut::activated, this, &SearchWorkbenchPane::executeRestRequest);

    connect(formatBtn, &QToolButton::clicked, this, [this] {
        QJsonParseError err{};
        const auto doc = QJsonDocument::fromJson(restRequestEditor_->toPlainText().toUtf8(), &err);
        if (err.error == QJsonParseError::NoError)
            restRequestEditor_->setPlainText(QString::fromUtf8(doc.toJson(QJsonDocument::Indented)));
    });
    connect(restHistorySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int comboIdx) {
        const int idx = restHistorySelect_->itemData(comboIdx).toInt();
        if (idx < 0 || idx >= restHistory_.size()) return;
        const auto &item = restHistory_.at(idx);
        if (const int m = restMethodSelect_->findData(item.method); m >= 0) restMethodSelect_->setCurrentIndex(m);
        restPathInput_->setText(item.path);
        restRequestEditor_->setPlainText(item.body);
    });
    connect(copyRespBtn, &QToolButton::clicked, this, [this] {
        if (auto *clip = QApplication::clipboard()) clip->setText(restResponseEditor_->toPlainText());
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制 REST 响应内容")));
    });
    return page;
}

void SearchWorkbenchPane::enqueueTask(TaskKind kind, const QJsonObject &command,
                                      const QString &targetName, bool writes, bool refreshesCatalog) {
    queue_.enqueue({kind, command, targetName, {}, writes, refreshesCatalog});
    pumpQueue();
}

void SearchWorkbenchPane::pumpQueue() {
    if (activeTask_ || queue_.isEmpty()) {
        updateControls();
        return;
    }
    auto profile = resolveProfile_ ? resolveProfile_() : std::nullopt;
    if (!profile) {
        queue_.clear();
        statusLabel_->setText(quesail::trText(QStringLiteral("无法解析连接配置，请重新连接。")));
        updateControls();
        return;
    }
    profile->readOnly |= readOnly_;
    const auto task = queue_.dequeue();
    quesail::QueryExecutionOptions options;
    options.sessionId = sessionId_;
    quesail::QueryLimits limits;
    limits.maxRows = 500;
    limits.maxCellBytes = 256 * 1024;
    limits.maxBytes = 8 * 1024 * 1024;

    if (!service_.run(*profile, jsonCommandString(task.command), limits, options)) {
        queue_.prepend(task);
        statusLabel_->setText(quesail::trText(QStringLiteral("服务通道正忙，等待重试")));
        updateControls();
        return;
    }
    activeTask_ = task;
    statusLabel_->setText(quesail::trText(QStringLiteral("正在执行搜索服务请求…")));
    updateControls();
}

void SearchWorkbenchPane::handleOutcome(const quesail::QueryOutcome &outcome) {
    if (outcome.sessionId != sessionId_ || !activeTask_) return;
    const auto task = *activeTask_;
    activeTask_.reset();

    if (outcome.result.cancelled || !outcome.result.error.isEmpty()) {
        statusLabel_->setText(outcome.result.cancelled
            ? quesail::trText(QStringLiteral("操作已取消"))
            : outcome.result.error);
        if (task.kind == TaskKind::ClusterHealth) {
            updateClusterBadge(QStringLiteral("error"));
        }
        pumpQueue();
        return;
    }

    const auto &res = outcome.result;
    statusLabel_->setText(quesail::trText(QStringLiteral("就绪 · 耗时 %1 ms")).arg(res.elapsedMs));

    switch (task.kind) {
    case TaskKind::ClusterHealth: {
        if (!res.rows.isEmpty()) {
            const auto &row = res.rows.first();
            const QString st = row.value(1).toString();
            const int nodes = row.value(2).toInt();
            const int activeShards = row.value(3).toInt();
            const int unassigned = row.value(4).toInt();
            updateClusterBadge(st, nodes, activeShards, unassigned);
        }
        break;
    }
    case TaskKind::Nodes: {
        nodesTable_->setRowCount(0);
        for (const auto &row : res.rows) {
            const int r = nodesTable_->rowCount();
            nodesTable_->insertRow(r);
            for (int c = 0; c < 11; ++c)
                nodesTable_->setItem(r, c, new QTableWidgetItem(row.value(c).toString()));
        }
        break;
    }
    case TaskKind::Shards: {
        cachedShards_ = QJsonArray{};
        for (const auto &row : res.rows) {
            QJsonArray arr;
            for (int c = 0; c < 9; ++c) arr.append(row.value(c).toString());
            cachedShards_.append(arr);
        }
        shardIndexFilter_->textChanged(shardIndexFilter_->text());
        break;
    }
    case TaskKind::Indices: {
        indices_.clear();
        QStringList indexNames;
        for (const auto &row : res.rows) {
            const auto raw = QJsonDocument::fromJson(row.value(1).toString().toUtf8()).object();
            IndexEntry entry;
            entry.index = raw.value("index").toString(row.value(0).toString());
            entry.uuid = raw.value("uuid").toString();
            entry.health = raw.value("health").toString();
            entry.status = raw.value("status").toString();
            entry.pri = raw.value("pri").toString();
            entry.rep = raw.value("rep").toString();
            entry.docsCount = raw.value("docs.count").toString();
            entry.docsDeleted = raw.value("docs.deleted").toString();
            entry.storeSize = raw.value("store.size").toString();
            entry.priStoreSize = raw.value("pri.store.size").toString();
            entry.raw = raw;
            if (!entry.index.isEmpty()) {
                if (!entry.index.startsWith('.')) indexNames << entry.index;
                indices_.append(std::move(entry));
            }
        }
        const QString previousDocIndex = docsIndexSelect_->currentText();
        {
            const QSignalBlocker blocker(docsIndexSelect_);
            docsIndexSelect_->clear();
            for (const auto &idx : indexNames) docsIndexSelect_->addItem(idx, idx);
            for (const auto &a : aliases_) {
                if (docsIndexSelect_->findText(a.alias) < 0) docsIndexSelect_->addItem(a.alias, a.alias);
            }
            if (!previousDocIndex.isEmpty()) docsIndexSelect_->setCurrentText(previousDocIndex);
        }
        renderIndicesTable();
        syncSearchEditorCompletionContexts();
        break;
    }
    case TaskKind::IndexMappingInspector: {
        if (!res.rows.isEmpty()) {
            const auto obj = QJsonDocument::fromJson(res.rows.first().value(1).toString().toUtf8()).object();
            indexMappingView_->setPlainText(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)));
        }
        break;
    }
    case TaskKind::IndexSettingsInspector: {
        if (!res.rows.isEmpty()) {
            const auto obj = QJsonDocument::fromJson(res.rows.first().value(1).toString().toUtf8()).object();
            indexSettingsView_->setPlainText(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)));
        }
        break;
    }
    case TaskKind::IndexStatsInspector: {
        if (!res.rows.isEmpty()) {
            const auto obj = QJsonDocument::fromJson(res.rows.first().value(1).toString().toUtf8()).object();
            indexStatsView_->setPlainText(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)));
        }
        break;
    }
    case TaskKind::IndexMutation:
    case TaskKind::IndexLifecycle:
    case TaskKind::Reindex: {
        if (task.refreshesCatalog && onCatalogMutated_) onCatalogMutated_();
        loadIndices();
        loadOverview();
        break;
    }
    case TaskKind::DocumentMappingFields: {
        QStringList fields;
        if (!res.rows.isEmpty()) {
            const auto mapObj = QJsonDocument::fromJson(res.rows.first().value(1).toString().toUtf8()).object();
            const auto props = mapObj.value("mappings").toObject().value("properties").toObject();
            collectMappingFields(props, {}, fields);
        }
        cachedFields_ = fields;
        syncSearchEditorCompletionContexts();
        const QString prevField = docsFieldSelect_->currentText();
        const QString prevSort = docsSortFieldSelect_->currentData().toString();
        docsFieldSelect_->clear();
        docsSortFieldSelect_->clear();
        docsSortFieldSelect_->addItem(quesail::trText(QStringLiteral("默认相关性")), QString());
        docsSortFieldSelect_->addItem(QStringLiteral("_id"), QStringLiteral("_id"));
        for (const auto &f : fields) {
            docsFieldSelect_->addItem(f, f);
            docsSortFieldSelect_->addItem(f, f);
        }
        if (!prevField.isEmpty()) docsFieldSelect_->setCurrentText(prevField);
        if (const int idx = docsSortFieldSelect_->findData(prevSort); idx >= 0) docsSortFieldSelect_->setCurrentIndex(idx);
        break;
    }
    case TaskKind::SearchDocuments: {
        documentHits_.clear();
        docsHasMore_ = res.truncated;
        for (const auto &row : res.rows) {
            const auto hitObj = QJsonDocument::fromJson(row.value(1).toString().toUtf8()).object();
            DocumentHit h;
            h.id = hitObj.value("_id").toString(row.value(0).toString());
            h.index = hitObj.value("_index").toString(docsIndexSelect_->currentText().trimmed());
            h.type = hitObj.value("_type").toString();
            h.score = hitObj.value("_score").toDouble();
            h.hit = hitObj;
            h.source = hitObj.value("_source").toObject();
            documentHits_.append(std::move(h));
        }
        renderDocumentsTable();
        const auto aggRows = outcome.results.size() > 1
            ? outcome.results.at(1).rows
            : (!res.moreResults.isEmpty() ? res.moreResults.first().rows : QVector<QVector<QVariant>>{});
        if (!aggRows.isEmpty()) {
            QJsonObject aggsObj;
            for (const auto &aggRow : aggRows) {
                const auto parsed = QJsonDocument::fromJson(aggRow.value(1).toString().toUtf8());
                aggsObj.insert(aggRow.value(0).toString(), parsed.isObject() ? QJsonValue(parsed.object()) : QJsonValue(aggRow.value(1).toString()));
            }
            docsAggsEditor_->setPlainText(QString::fromUtf8(QJsonDocument(aggsObj).toJson(QJsonDocument::Indented)));
            docsAggsBox_->setVisible(true);
        } else {
            docsAggsBox_->setVisible(false);
        }
        break;
    }
    case TaskKind::DocumentWrite:
    case TaskKind::DocumentBulk: {
        if (task.refreshesCatalog && onCatalogMutated_) onCatalogMutated_();
        runDocumentSearch(docsOffset_);
        loadIndices();
        break;
    }
    case TaskKind::Aliases: {
        aliases_.clear();
        for (const auto &row : res.rows) {
            const auto raw = QJsonDocument::fromJson(row.value(1).toString().toUtf8()).object();
            AliasEntry entry;
            entry.alias = raw.value("alias").toString(row.value(0).toString());
            entry.index = raw.value("index").toString();
            entry.filter = raw.value("filter").toString();
            entry.routingIndex = raw.value("routing.index").toString();
            entry.routingSearch = raw.value("routing.search").toString();
            const auto writeVal = raw.value("is_write_index");
            entry.isWriteIndex = writeVal.isBool() ? writeVal.toBool() : (writeVal.toString() == QLatin1String("true"));
            entry.raw = raw;
            if (!entry.alias.isEmpty()) aliases_.append(std::move(entry));
        }
        renderAliasesTable();
        syncSearchEditorCompletionContexts();
        break;
    }
    case TaskKind::AliasMutation: {
        if (onCatalogMutated_) onCatalogMutated_();
        loadAliases();
        break;
    }
    case TaskKind::Templates: {
        templates_.clear();
        for (const auto &row : res.rows) {
            TemplateEntry entry;
            entry.name = row.value(0).toString();
            entry.patterns = row.value(1).toString();
            entry.priority = row.value(2).toInt();
            entry.definition = QJsonDocument::fromJson(row.value(3).toString().toUtf8()).object();
            if (!entry.name.isEmpty()) templates_.append(std::move(entry));
        }
        renderTemplatesTable();
        break;
    }
    case TaskKind::TemplateMutation: {
        if (onCatalogMutated_) onCatalogMutated_();
        loadTemplates();
        break;
    }
    case TaskKind::RestRequest: {
        if (!res.rows.isEmpty()) {
            const int status = res.rows.first().value(0).toInt();
            const int ms = res.rows.first().value(1).toInt();
            const QString rawBody = res.rows.first().value(2).toString();
            lastRestHttpStatus_ = status;
            restStatusBadge_->setText(quesail::trText(QStringLiteral("HTTP %1")).arg(status));
            restMetricsLabel_->setText(quesail::trText(QStringLiteral("%1 ms · %2 字节")).arg(ms).arg(rawBody.toUtf8().size()));
            const auto parsed = QJsonDocument::fromJson(rawBody.toUtf8());
            restResponseEditor_->setPlainText(parsed.isNull()
                ? rawBody
                : QString::fromUtf8(parsed.toJson(QJsonDocument::Indented)));
            refreshThemeStyles();
            if (task.writes && status >= 200 && status < 300 && onCatalogMutated_) onCatalogMutated_();
        }
        break;
    }
    }
    pumpQueue();
}

void SearchWorkbenchPane::refreshThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    QString healthFg = c.textPrimary;
    QString healthBg = c.bgSubtle;
    if (clusterStatusValue_ == QLatin1String("green")) {
        healthFg = c.success;
        healthBg = c.bgSubtle;
    } else if (clusterStatusValue_ == QLatin1String("yellow")) {
        healthFg = c.warning;
        healthBg = c.bgSubtle;
    } else if (clusterStatusValue_ == QLatin1String("red") || clusterStatusValue_ == QLatin1String("error")) {
        healthFg = c.danger;
        healthBg = c.bgSubtle;
    }

    QString restBg = c.bgSubtle;
    QString restFg = c.textSecondary;
    if (lastRestHttpStatus_ >= 200 && lastRestHttpStatus_ < 300) restFg = c.success;
    else if (lastRestHttpStatus_ >= 400) restFg = c.danger;
    else if (lastRestHttpStatus_ >= 300) restFg = c.warning;

    setStyleSheet(QStringLiteral(
                      "QFrame[searchStatCard=\"true\"] { background:%1; border:1px solid %2; border-radius:6px; }"
                      "QLabel[searchCardTitle=\"true\"] { color:%3; font-size:12px; }"
                      "QLabel[searchCardValue=\"true\"] { color:%4; }"
                      "QLabel#esClusterBadge { background:%5; color:%6; border:1px solid %2; border-radius:4px; padding:2px 8px; font-weight:600; }"
                      "QLabel#esReadOnlyBadge { background:%7; color:%8; border:1px solid %2; border-radius:4px; padding:2px 8px; font-weight:600; }"
                      "QLabel#esRestStatusBadge { background:%9; color:%10; border:1px solid %2; border-radius:4px; padding:2px 8px; font-weight:600; }"
                      "QLabel#esWorkbenchStatus { color:%3; }")
                      .arg(c.bgSurface, c.borderSubtle, c.textSecondary, c.textPrimary,
                           healthBg, healthFg, c.badgeProdBg, c.badgeProdFg, restBg, restFg));
}

void SearchWorkbenchPane::updateClusterBadge(const QString &status, int nodes, int activeShards, int unassigned) {
    clusterStatusValue_ = status.trimmed().toLower();
    clusterBadge_->setText(quesail::trText(QStringLiteral("集群状态：%1")).arg(status));
    cardClusterValue_->setText(status);
    if (nodes >= 0) cardNodesValue_->setText(QString::number(nodes));
    if (activeShards >= 0) cardShardsValue_->setText(QString::number(activeShards));
    if (unassigned >= 0) cardUnassignedValue_->setText(QString::number(unassigned));
    refreshThemeStyles();
}

void SearchWorkbenchPane::updateControls() {
    const bool busy = activeTask_.has_value();
    const bool hasIndex = selectedIndexEntry().has_value();
    const bool hasSystemSelected = hasIndex && selectedIndexEntry()->index.startsWith('.');
    const bool writableIndex = !readOnly_ && hasIndex && !hasSystemSelected;
    const bool hasDoc = !docsTable_->selectedItems().isEmpty() && !documentHits_.isEmpty();
    const bool hasTemplate = !templatesTable_->selectedItems().isEmpty() && !visibleTemplateRows_.isEmpty();

    createIndexBtn_->setEnabled(!readOnly_);
    reindexBtn_->setEnabled(!readOnly_);
    browseDocsBtn_->setEnabled(hasIndex);
    openIndexBtn_->setEnabled(writableIndex);
    closeIndexBtn_->setEnabled(writableIndex);
    refreshIndexBtn_->setEnabled(writableIndex);
    flushIndexBtn_->setEnabled(writableIndex);
    forcemergeIndexBtn_->setEnabled(writableIndex);
    editSettingsBtn_->setEnabled(writableIndex && !selectedIndexEntry()->uuid.isEmpty());
    editMappingBtn_->setEnabled(writableIndex && !selectedIndexEntry()->uuid.isEmpty());
    deleteIndexBtn_->setEnabled(writableIndex && !selectedIndexEntry()->uuid.isEmpty());

    const int rawPageSize = docsPageSizeSelect_->currentData().toInt();
    const int pageSize = rawPageSize > 0 ? rawPageSize : 20;
    docsPrevBtn_->setEnabled(!busy && docsOffset_ > 0);
    docsNextBtn_->setEnabled(!busy && (docsHasMore_ || documentHits_.size() >= pageSize));
    docsNewBtn_->setEnabled(!readOnly_ && !docsIndexSelect_->currentText().trimmed().isEmpty());
    docsEditBtn_->setEnabled(!readOnly_ && hasDoc);
    docsDeleteBtn_->setEnabled(!readOnly_ && hasDoc);
    docsBulkBtn_->setEnabled(!readOnly_);
    docSaveOverwriteBtn_->setEnabled(!readOnly_ && hasDoc);
    docSavePartialBtn_->setEnabled(!readOnly_ && hasDoc);

    addAliasBtn_->setEnabled(!readOnly_);
    newTemplateBtn_->setEnabled(!readOnly_);
    editTemplateBtn_->setEnabled(!readOnly_ && hasTemplate);
    deleteTemplateBtn_->setEnabled(!readOnly_ && hasTemplate);
    restSendBtn_->setEnabled(!busy);
}

void SearchWorkbenchPane::loadOverview() {
    enqueueTask(TaskKind::ClusterHealth, QJsonObject{{"operation", QStringLiteral("clusterHealth")}});
    enqueueTask(TaskKind::Nodes, QJsonObject{{"operation", QStringLiteral("nodes")}});
    enqueueTask(TaskKind::Shards, QJsonObject{{"operation", QStringLiteral("shards")}});
}

void SearchWorkbenchPane::loadIndices() {
    enqueueTask(TaskKind::Indices, QJsonObject{{"operation", QStringLiteral("indices")}});
}

void SearchWorkbenchPane::renderIndicesTable() {
    const QString prevSelected = selectedIndexEntry() ? selectedIndexEntry()->index : QString{};
    const QString filter = indicesFilterInput_->text().trimmed();
    const bool showSystem = showSystemIndicesCheck_->isChecked();
    int restoreRow = -1;
    {
        const QSignalBlocker blocker(indicesTable_);
        indicesTable_->setRowCount(0);
        visibleIndexRows_.clear();
        const auto &c = quesail::activeThemeSpec().colors;

        for (int i = 0; i < indices_.size(); ++i) {
            const auto &e = indices_.at(i);
            if (!showSystem && e.index.startsWith('.')) continue;
            if (!filter.isEmpty() && !e.index.contains(filter, Qt::CaseInsensitive)) continue;
            const int r = indicesTable_->rowCount();
            indicesTable_->insertRow(r);
            visibleIndexRows_.append(i);
            if (!prevSelected.isEmpty() && e.index == prevSelected) restoreRow = r;

            auto *healthItem = new QTableWidgetItem(e.health);
            if (e.health == QLatin1String("green")) healthItem->setForeground(QColor(c.success));
            else if (e.health == QLatin1String("yellow")) healthItem->setForeground(QColor(c.warning));
            else if (e.health == QLatin1String("red")) healthItem->setForeground(QColor(c.danger));

            indicesTable_->setItem(r, 0, healthItem);
            indicesTable_->setItem(r, 1, new QTableWidgetItem(e.index));
            indicesTable_->setItem(r, 2, new QTableWidgetItem(e.status));
            indicesTable_->setItem(r, 3, new QTableWidgetItem(e.pri));
            indicesTable_->setItem(r, 4, new QTableWidgetItem(e.rep));
            indicesTable_->setItem(r, 5, new QTableWidgetItem(e.docsCount));
            indicesTable_->setItem(r, 6, new QTableWidgetItem(e.docsDeleted));
            indicesTable_->setItem(r, 7, new QTableWidgetItem(e.priStoreSize));
            indicesTable_->setItem(r, 8, new QTableWidgetItem(e.storeSize));
            indicesTable_->setItem(r, 9, new QTableWidgetItem(e.uuid));
        }
        if (restoreRow >= 0) {
            indicesTable_->setCurrentCell(restoreRow, 0);
            indicesTable_->selectRow(restoreRow);
        }
    }
    updateControls();
}

std::optional<SearchWorkbenchPane::IndexEntry> SearchWorkbenchPane::selectedIndexEntry() const {
    int row = indicesTable_->currentRow();
    if (row < 0 && !indicesTable_->selectedItems().isEmpty())
        row = indicesTable_->selectedItems().first()->row();
    if (row < 0 || row >= visibleIndexRows_.size()) return std::nullopt;
    return indices_.at(visibleIndexRows_.at(row));
}

void SearchWorkbenchPane::inspectSelectedIndex() {
    updateControls();
    const auto entry = selectedIndexEntry();
    if (!entry) return;
    enqueueTask(TaskKind::IndexMappingInspector, QJsonObject{{"operation", QStringLiteral("mapping")}, {"index", entry->index}});
    enqueueTask(TaskKind::IndexSettingsInspector, QJsonObject{{"operation", QStringLiteral("indexSettings")}, {"index", entry->index}});
    enqueueTask(TaskKind::IndexStatsInspector, QJsonObject{{"operation", QStringLiteral("indexStats")}, {"index", entry->index}});
}

void SearchWorkbenchPane::createIndex() {
    if (const auto cmd = quesail::searchui::promptCreateSearchIndex(this)) {
        enqueueTask(TaskKind::IndexMutation, *cmd, cmd->value("index").toString(), true, true);
    }
}

void SearchWorkbenchPane::editSelectedIndexSettings() {
    const auto entry = selectedIndexEntry();
    if (!entry || entry->uuid.isEmpty()) return;
    const auto current = QJsonDocument::fromJson(indexSettingsView_->toPlainText().toUtf8()).object();
    if (const auto cmd = quesail::searchui::promptEditSearchSettings(this, entry->index, entry->uuid, current)) {
        enqueueTask(TaskKind::IndexMutation, *cmd, entry->index, true, true);
    }
}

void SearchWorkbenchPane::editSelectedIndexMapping() {
    const auto entry = selectedIndexEntry();
    if (!entry || entry->uuid.isEmpty()) return;
    const auto current = QJsonDocument::fromJson(indexMappingView_->toPlainText().toUtf8()).object();
    if (const auto cmd = quesail::searchui::promptEditSearchMapping(this, entry->index, entry->uuid, current)) {
        enqueueTask(TaskKind::IndexMutation, *cmd, entry->index, true, true);
    }
}

void SearchWorkbenchPane::runIndexLifecycle(const QString &operation, const QJsonObject &extra) {
    const auto entry = selectedIndexEntry();
    if (!entry) return;
    QJsonObject cmd = extra;
    cmd["operation"] = operation;
    cmd["index"] = entry->index;
    const bool catalogMutating = quesail::isSearchCatalogChange(operation);
    enqueueTask(TaskKind::IndexLifecycle, cmd, entry->index, true, catalogMutating);
}

void SearchWorkbenchPane::deleteSelectedIndex() {
    const auto entry = selectedIndexEntry();
    if (!entry || entry->uuid.isEmpty()) return;
    if (!quesail::searchui::confirmSearchTargetName(
            this,
            quesail::trText(QStringLiteral("删除索引 · %1")).arg(entry->index),
            quesail::trText(QStringLiteral("删除操作不可恢复。请输入完整索引名称 %1 以确认删除：")).arg(entry->index),
            entry->index)) {
        return;
    }
    const QJsonObject cmd{
        {"operation", QStringLiteral("deleteIndex")},
        {"index", entry->index},
        {"uuid", entry->uuid},
        {"confirm", entry->index}
    };
    enqueueTask(TaskKind::IndexMutation, cmd, entry->index, true, true);
}

void SearchWorkbenchPane::runReindex() {
    QStringList names;
    for (const auto &e : indices_) if (!e.index.startsWith('.')) names << e.index;
    const auto entry = selectedIndexEntry();
    if (const auto cmd = quesail::searchui::promptSearchReindex(this, names, entry ? entry->index : QString{})) {
        enqueueTask(TaskKind::Reindex, *cmd, QStringLiteral("reindex"), true, true);
    }
}

void SearchWorkbenchPane::selectDocumentsIndex(const QString &indexName) {
    if (indexName.isEmpty()) return;
    if (docsIndexSelect_->findText(indexName) < 0) docsIndexSelect_->addItem(indexName, indexName);
    docsIndexSelect_->setCurrentText(indexName);
    loadDocumentFieldSchema(indexName);
}

void SearchWorkbenchPane::loadDocumentFieldSchema(const QString &indexName) {
    enqueueTask(TaskKind::DocumentMappingFields, QJsonObject{
        {"operation", QStringLiteral("mapping")},
        {"index", indexName}
    });
}

void SearchWorkbenchPane::runDocumentSearch(int pageOffset) {
    const QString index = docsIndexSelect_->currentText().trimmed();
    if (index.isEmpty()) return;
    docsOffset_ = qMax(0, pageOffset);
    const int rawPageSize = docsPageSizeSelect_->currentData().toInt();
    const int size = rawPageSize > 0 ? rawPageSize : 20;

    QJsonObject body;
    if (docsDslModeCheck_->isChecked()) {
        QJsonParseError err{};
        const auto doc = QJsonDocument::fromJson(docsDslEditor_->toPlainText().toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            statusLabel_->setText(quesail::trText(QStringLiteral("DSL 查询 JSON 格式错误：%1")).arg(err.errorString()));
            return;
        }
        body = doc.object();
        if (!body.contains("from")) body["from"] = docsOffset_;
        if (!body.contains("size")) body["size"] = size;
    } else {
        const QString op = docsOpSelect_->currentData().toString();
        const QString field = docsFieldSelect_->currentText().trimmed();
        const QString value = docsValueInput_->text().trimmed();
        QJsonObject query;
        if (op == QLatin1String("match_all") || (field.isEmpty() && op != QLatin1String("match")) ||
            (value.isEmpty() && op != QLatin1String("exists"))) {
            query = QJsonObject{{"match_all", QJsonObject{}}};
        } else if (op == QLatin1String("exists")) {
            query = QJsonObject{{"exists", QJsonObject{{"field", field}}}};
        } else if (op == QLatin1String("match")) {
            if (field.isEmpty())
                query = QJsonObject{{"query_string", QJsonObject{{"query", value}}}};
            else
                query = QJsonObject{{"match", QJsonObject{{field, value}}}};
        } else if (op == QLatin1String("term") || op == QLatin1String("prefix") || op == QLatin1String("wildcard")) {
            query = QJsonObject{{op, QJsonObject{{field, value}}}};
        } else {
            query = QJsonObject{{"match_all", QJsonObject{}}};
        }
        body["query"] = query;
        body["from"] = docsOffset_;
        body["size"] = size;
        const QString sortField = docsSortFieldSelect_->currentData().toString().trimmed();
        if (!sortField.isEmpty()) {
            const QString sortDir = docsSortDirSelect_->currentData().toString();
            body["sort"] = QJsonArray{QJsonObject{{sortField, sortDir.isEmpty() ? QStringLiteral("desc") : sortDir}}};
        }
    }

    enqueueTask(TaskKind::SearchDocuments, QJsonObject{
        {"operation", QStringLiteral("search")},
        {"index", index},
        {"body", body}
    });
}

void SearchWorkbenchPane::renderDocumentsTable() {
    currentDocColumns_.clear();
    QSet<QString> seenCols;
    for (const auto &h : documentHits_) {
        for (auto it = h.source.constBegin(); it != h.source.constEnd(); ++it) {
            if (seenCols.contains(it.key())) continue;
            seenCols.insert(it.key());
            currentDocColumns_.append(it.key());
            if (currentDocColumns_.size() >= 6) break;
        }
        if (currentDocColumns_.size() >= 6) break;
    }

    QStringList headers{quesail::trText(QStringLiteral("文档 ID")), QStringLiteral("_score")};
    headers += currentDocColumns_;
    docsTable_->clear();
    docsTable_->setColumnCount(headers.size());
    docsTable_->setHorizontalHeaderLabels(headers);
    docsTable_->setRowCount(0);

    for (int i = 0; i < documentHits_.size(); ++i) {
        const auto &h = documentHits_.at(i);
        docsTable_->insertRow(i);
        docsTable_->setItem(i, 0, new QTableWidgetItem(h.id));
        docsTable_->setItem(i, 1, new QTableWidgetItem(h.score > 0.0 ? QString::number(h.score, 'f', 2) : QStringLiteral("-")));
        for (int c = 0; c < currentDocColumns_.size(); ++c) {
            const auto v = resolveFieldPath(h.source, currentDocColumns_.at(c));
            docsTable_->setItem(i, 2 + c, new QTableWidgetItem(compactValuePreview(v)));
        }
    }

    const int start = documentHits_.isEmpty() ? 0 : docsOffset_ + 1;
    const int end = docsOffset_ + int(documentHits_.size());
    docsPageLabel_->setText(QStringLiteral("%1-%2").arg(start).arg(end));

    if (!documentHits_.isEmpty()) {
        docsTable_->selectRow(0);
    } else {
        docMetaLabel_->setText(quesail::trText(QStringLiteral("当前条件下暂无文档命中")));
        docJsonEditor_->clear();
    }
    updateControls();
}

void SearchWorkbenchPane::showSelectedDocumentDetails() {
    updateControls();
    const int row = docsTable_->currentRow();
    if (row < 0 || row >= documentHits_.size()) return;
    const auto &h = documentHits_.at(row);
    docMetaLabel_->setText(QStringLiteral("_index: %1   _id: %2   _score: %3")
                               .arg(h.index, h.id, QString::number(h.score, 'f', 2)));
    docJsonEditor_->setPlainText(QString::fromUtf8(QJsonDocument(h.source).toJson(QJsonDocument::Indented)));
}

void SearchWorkbenchPane::createDocument() {
    const QString index = docsIndexSelect_->currentText().trimmed();
    if (index.isEmpty()) return;
    if (const auto cmd = quesail::searchui::promptSearchDocument(this, index, {}, {}, false)) {
        enqueueTask(TaskKind::DocumentWrite, *cmd, index, true, false);
    }
}

void SearchWorkbenchPane::editSelectedDocument() {
    const int row = docsTable_->currentRow();
    if (row < 0 || row >= documentHits_.size()) return;
    const auto &h = documentHits_.at(row);
    if (const auto cmd = quesail::searchui::promptSearchDocument(this, h.index, h.id, h.source, true)) {
        enqueueTask(TaskKind::DocumentWrite, *cmd, h.index, true, false);
    }
}

void SearchWorkbenchPane::saveInlineDocument(bool partialUpdate) {
    const int row = docsTable_->currentRow();
    if (row < 0 || row >= documentHits_.size()) return;
    const auto &h = documentHits_.at(row);
    QJsonParseError err{};
    const auto parsed = QJsonDocument::fromJson(docJsonEditor_->toPlainText().toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !parsed.isObject()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("保存文档")),
                               quesail::trText(QStringLiteral("文档内容不是合法的 JSON 对象：%1")).arg(err.errorString()));
        return;
    }
    const QString op = partialUpdate ? QStringLiteral("updateDocument") : QStringLiteral("indexDocument");
    const QJsonObject body = partialUpdate ? QJsonObject{{"doc", parsed.object()}} : parsed.object();
    enqueueTask(TaskKind::DocumentWrite, QJsonObject{
        {"operation", op},
        {"index", h.index},
        {"id", h.id},
        {"body", body}
    }, h.index, true, false);
}

void SearchWorkbenchPane::deleteSelectedDocument() {
    const int row = docsTable_->currentRow();
    if (row < 0 || row >= documentHits_.size()) return;
    const auto &h = documentHits_.at(row);
    if (MessageDialog::question(this, quesail::trText(QStringLiteral("删除文档")),
                                quesail::trText(QStringLiteral("确认从索引 %1 中删除文档 %2？")).arg(h.index, h.id)) !=
        QMessageBox::Yes) {
        return;
    }
    enqueueTask(TaskKind::DocumentWrite, QJsonObject{
        {"operation", QStringLiteral("deleteDocument")},
        {"index", h.index},
        {"id", h.id}
    }, h.index, true, false);
}

void SearchWorkbenchPane::importBulkDocuments() {
    const QString idx = docsIndexSelect_->currentText().trimmed();
    if (const auto cmd = quesail::searchui::promptSearchBulkImport(this, idx)) {
        enqueueTask(TaskKind::DocumentBulk, *cmd, idx, true, false);
    }
}

void SearchWorkbenchPane::exportVisibleHitsJson() {
    if (documentHits_.isEmpty()) return;
    const QString path = QFileDialog::getSaveFileName(this, quesail::trText(QStringLiteral("导出当前结果文档")),
                                                      QStringLiteral("hits.json"),
                                                      QStringLiteral("JSON (*.json);;NDJSON (*.ndjson)"));
    if (path.isEmpty()) return;
    QByteArray out;
    if (path.endsWith(QLatin1String(".ndjson"), Qt::CaseInsensitive)) {
        for (const auto &h : documentHits_) {
            out += QJsonDocument(h.source).toJson(QJsonDocument::Compact);
            out += '\n';
        }
    } else {
        QJsonArray arr;
        for (const auto &h : documentHits_) arr.append(h.hit);
        out = QJsonDocument(arr).toJson(QJsonDocument::Indented);
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    file.write(out);
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出 %1 条文档至 %2")).arg(documentHits_.size()).arg(path));
}

void SearchWorkbenchPane::insertDocumentDslPreset(const QString &preset) {
    QJsonObject obj;
    if (preset == QLatin1String("bool")) {
        obj = QJsonObject{
            {"query", QJsonObject{{"bool", QJsonObject{
                {"filter", QJsonArray{QJsonObject{{"term", QJsonObject{{"status", QStringLiteral("active")}}}}}}
            }}}},
            {"size", 20}
        };
    } else if (preset == QLatin1String("aggs")) {
        obj = QJsonObject{
            {"size", 0},
            {"aggs", QJsonObject{{"by_status", QJsonObject{{"terms", QJsonObject{{"field", QStringLiteral("status")}, {"size", 10}}}}}}}
        };
    } else {
        obj = QJsonObject{{"query", QJsonObject{{"match_all", QJsonObject{}}}}, {"size", 20}};
    }
    docsDslEditor_->setPlainText(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)));
}

void SearchWorkbenchPane::loadAliases() {
    enqueueTask(TaskKind::Aliases, QJsonObject{{"operation", QStringLiteral("aliases")}});
}

void SearchWorkbenchPane::renderAliasesTable() {
    const QString filter = aliasesFilterInput_->text().trimmed();
    aliasesTable_->setRowCount(0);
    visibleAliases_.clear();
    for (const auto &a : aliases_) {
        if (!filter.isEmpty() && !a.alias.contains(filter, Qt::CaseInsensitive) &&
            !a.index.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        const int r = aliasesTable_->rowCount();
        aliasesTable_->insertRow(r);
        visibleAliases_.append(a);

        aliasesTable_->setItem(r, 0, new QTableWidgetItem(a.alias));
        aliasesTable_->setItem(r, 1, new QTableWidgetItem(a.index));
        aliasesTable_->setItem(r, 2, new QTableWidgetItem(a.isWriteIndex ? QStringLiteral("true") : QStringLiteral("false")));
        QString routing = a.routingIndex;
        if (!a.routingSearch.isEmpty() && a.routingSearch != a.routingIndex)
            routing = routing.isEmpty() ? a.routingSearch : QStringLiteral("%1 / %2").arg(routing, a.routingSearch);
        aliasesTable_->setItem(r, 3, new QTableWidgetItem(routing));
        aliasesTable_->setItem(r, 4, new QTableWidgetItem(a.filter));

        auto *actionCell = new QWidget;
        auto *cellLayout = new QHBoxLayout(actionCell);
        cellLayout->setContentsMargins(2, 2, 2, 2);
        cellLayout->setSpacing(4);
        auto *browseBtn = new Button(QStringLiteral("浏览文档"), QStringLiteral("esAliasBrowseBtn"), Icon::Search);
        auto *removeBtn = new Button(QStringLiteral("解绑"), QStringLiteral("esAliasRemoveBtn"), Icon::Remove);
        removeBtn->setEnabled(!readOnly_);
        connect(browseBtn, &QToolButton::clicked, this, [this, a] {
            selectDocumentsIndex(a.alias);
            tabs_->setCurrentIndex(kTabDocuments);
            runDocumentSearch(0);
        });
        connect(removeBtn, &QToolButton::clicked, this, [this, a] { removeAliasEntry(a); });
        cellLayout->addWidget(browseBtn);
        cellLayout->addWidget(removeBtn);
        aliasesTable_->setCellWidget(r, 5, actionCell);
    }
    updateControls();
}

void SearchWorkbenchPane::addOrSwitchAlias(const QString &initialIndex, const QString &initialAlias) {
    QStringList names;
    for (const auto &e : indices_) if (!e.index.startsWith('.')) names << e.index;
    if (const auto cmd = quesail::searchui::promptSearchAlias(this, names, initialIndex, initialAlias)) {
        enqueueTask(TaskKind::AliasMutation, *cmd, QStringLiteral("aliases"), true, true);
    }
}

void SearchWorkbenchPane::removeAliasEntry(const AliasEntry &entry) {
    if (MessageDialog::question(this, quesail::trText(QStringLiteral("解绑别名")),
                                quesail::trText(QStringLiteral("确认解除别名 %1 与索引 %2 的绑定关系？")).arg(entry.alias, entry.index)) !=
        QMessageBox::Yes) {
        return;
    }
    const QJsonObject cmd{
        {"operation", QStringLiteral("updateAliases")},
        {"body", QJsonObject{{"actions", QJsonArray{
            QJsonObject{{"remove", QJsonObject{{"index", entry.index}, {"alias", entry.alias}}}}
        }}}}
    };
    enqueueTask(TaskKind::AliasMutation, cmd, entry.alias, true, true);
}

void SearchWorkbenchPane::loadTemplates() {
    enqueueTask(TaskKind::Templates, QJsonObject{{"operation", QStringLiteral("indexTemplates")}});
}

void SearchWorkbenchPane::renderTemplatesTable() {
    const QString filter = templatesFilterInput_->text().trimmed();
    templatesTable_->setRowCount(0);
    visibleTemplateRows_.clear();
    for (int i = 0; i < templates_.size(); ++i) {
        const auto &t = templates_.at(i);
        if (!filter.isEmpty() && !t.name.contains(filter, Qt::CaseInsensitive) &&
            !t.patterns.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        const int r = templatesTable_->rowCount();
        templatesTable_->insertRow(r);
        visibleTemplateRows_.append(i);
        templatesTable_->setItem(r, 0, new QTableWidgetItem(t.name));
        templatesTable_->setItem(r, 1, new QTableWidgetItem(t.patterns));
        templatesTable_->setItem(r, 2, new QTableWidgetItem(QString::number(t.priority)));
    }
    if (!visibleTemplateRows_.isEmpty()) templatesTable_->selectRow(0);
    else templateDetailEditor_->clear();
    updateControls();
}

void SearchWorkbenchPane::showSelectedTemplateDetails() {
    updateControls();
    const int row = templatesTable_->currentRow();
    if (row < 0 || row >= visibleTemplateRows_.size()) return;
    const auto &t = templates_.at(visibleTemplateRows_.at(row));
    templateDetailEditor_->setPlainText(QString::fromUtf8(QJsonDocument(t.definition).toJson(QJsonDocument::Indented)));
}

void SearchWorkbenchPane::createOrEditTemplate(bool editExisting) {
    QString initialName;
    QJsonObject initialDef;
    if (editExisting) {
        const int row = templatesTable_->currentRow();
        if (row < 0 || row >= visibleTemplateRows_.size()) return;
        const auto &t = templates_.at(visibleTemplateRows_.at(row));
        initialName = t.name;
        initialDef = t.definition;
    }
    if (const auto cmd = quesail::searchui::promptSearchTemplate(this, initialName, initialDef)) {
        enqueueTask(TaskKind::TemplateMutation, *cmd, cmd->value("name").toString(), true, true);
    }
}

void SearchWorkbenchPane::deleteSelectedTemplate() {
    const int row = templatesTable_->currentRow();
    if (row < 0 || row >= visibleTemplateRows_.size()) return;
    const auto &t = templates_.at(visibleTemplateRows_.at(row));
    if (!quesail::searchui::confirmSearchTargetName(
            this,
            quesail::trText(QStringLiteral("删除索引模板 · %1")).arg(t.name),
            quesail::trText(QStringLiteral("请输入完整模板名称 %1 以确认删除：")).arg(t.name),
            t.name)) {
        return;
    }
    enqueueTask(TaskKind::TemplateMutation, QJsonObject{
        {"operation", QStringLiteral("deleteIndexTemplate")},
        {"name", t.name},
        {"confirm", t.name}
    }, t.name, true, true);
}

void SearchWorkbenchPane::executeRestRequest() {
    QString method = restMethodSelect_->currentData().toString();
    if (method.isEmpty()) method = QStringLiteral("GET");
    const QString path = restPathInput_->text().trimmed();
    const QString rawBody = restRequestEditor_->toPlainText();

    QJsonObject cmd{
        {"operation", QStringLiteral("rest")},
        {"method", method},
        {"path", path}
    };
    const QString trimmed = rawBody.trimmed();
    if (!trimmed.isEmpty()) {
        const auto cleanPath = path.section('?', 0, 0);
        const bool isNdjson = cleanPath == QLatin1String("/_bulk") || cleanPath.endsWith(QLatin1String("/_bulk")) ||
                              cleanPath == QLatin1String("/_msearch") || cleanPath.endsWith(QLatin1String("/_msearch"));
        if (isNdjson) {
            cmd["body"] = rawBody;
        } else {
            QJsonParseError err{};
            const auto doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
            if (err.error != QJsonParseError::NoError) {
                MessageDialog::warning(this, quesail::trText(QStringLiteral("请求体无效")),
                                       quesail::trText(QStringLiteral("REST 请求体不是合法 JSON：%1")).arg(err.errorString()));
                return;
            }
            if (doc.isObject()) cmd["body"] = doc.object();
            else if (doc.isArray()) cmd["body"] = doc.array();
            else cmd["body"] = rawBody;
        }
    }

    bool writes = true;
    try {
        const auto validated = quesail::searchManagementRequest(quesail::DatabaseKind::Elasticsearch, readOnly_, cmd);
        writes = validated.writes;
    } catch (const std::exception &ex) {
        statusLabel_->setText(QString::fromUtf8(ex.what()));
        return;
    }

    restHistory_.prepend({method, path, rawBody});
    if (restHistory_.size() > 20) restHistory_.removeLast();
    {
        const QSignalBlocker blocker(restHistorySelect_);
        restHistorySelect_->clear();
        restHistorySelect_->addItem(quesail::trText(QStringLiteral("请求历史")), -1);
        for (int i = 0; i < restHistory_.size(); ++i) {
            const auto &h = restHistory_.at(i);
            restHistorySelect_->addItem(QStringLiteral("%1 %2").arg(h.method, h.path), i);
        }
    }

    enqueueTask(TaskKind::RestRequest, cmd, path, writes, writes);
}

void SearchWorkbenchPane::insertRestPreset(const QString &method, const QString &path, const QJsonObject &body) {
    if (const int m = restMethodSelect_->findData(method); m >= 0) restMethodSelect_->setCurrentIndex(m);
    restPathInput_->setText(path);
    if (body.isEmpty()) restRequestEditor_->clear();
    else restRequestEditor_->setPlainText(QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Indented)));
    syncSearchEditorCompletionContexts();
}

void SearchWorkbenchPane::syncSearchEditorCompletionContexts() {
    QStringList targets;
    QSet<QString> seenTargets;
    for (const auto &e : indices_) {
        if (!e.index.startsWith('.') && !seenTargets.contains(e.index)) {
            seenTargets.insert(e.index);
            targets << e.index;
        }
    }
    for (const auto &a : aliases_) {
        if (!a.alias.isEmpty() && !seenTargets.contains(a.alias)) {
            seenTargets.insert(a.alias);
            targets << a.alias;
        }
    }

    if (restPathModel_) {
        QStringList paths{
            QStringLiteral("/_cluster/health"),
            QStringLiteral("/_cluster/stats"),
            QStringLiteral("/_cat/indices?format=json"),
            QStringLiteral("/_cat/nodes?format=json"),
            QStringLiteral("/_cat/shards?format=json"),
            QStringLiteral("/_cat/aliases?format=json"),
            QStringLiteral("/_search"),
            QStringLiteral("/_count"),
            QStringLiteral("/_analyze"),
            QStringLiteral("/_aliases"),
            QStringLiteral("/_index_template"),
            QStringLiteral("/_bulk"),
            QStringLiteral("/_reindex"),
            QStringLiteral("/_stats"),
            QStringLiteral("/_settings"),
            QStringLiteral("/_mapping")
        };
        for (const auto &idx : targets) {
            const QString prefix = QLatin1Char('/') + idx;
            paths << (prefix + QStringLiteral("/_search"))
                  << (prefix + QStringLiteral("/_mapping"))
                  << (prefix + QStringLiteral("/_settings"))
                  << (prefix + QStringLiteral("/_stats"))
                  << (prefix + QStringLiteral("/_count"))
                  << (prefix + QStringLiteral("/_doc/"))
                  << (prefix + QStringLiteral("/_update/"))
                  << (prefix + QStringLiteral("/_bulk"))
                  << (prefix + QStringLiteral("/_refresh"));
        }
        restPathModel_->setStringList(paths);
    }

    const QString restPath = restPathInput_ ? restPathInput_->text().trimmed() : QString{};
    if (restRequestEditor_) {
        restRequestEditor_->setSearchCompletionContext(
            {SearchCompletionScope::RestBody, restPath, targets, cachedFields_});
    }
    if (docsDslEditor_) {
        docsDslEditor_->setSearchCompletionContext(
            {SearchCompletionScope::QueryDsl, QStringLiteral("/_search"), targets, cachedFields_});
    }
    if (docJsonEditor_) {
        docJsonEditor_->setSearchCompletionContext(
            {SearchCompletionScope::Document, QStringLiteral("/_doc"), targets, cachedFields_});
    }
}

void SearchWorkbenchPane::openRestRequest(const QString &method, const QString &path, const QString &bodyText) {
    if (tabs_) tabs_->setCurrentIndex(kTabConsole);
    if (const int m = restMethodSelect_->findData(method.trimmed().toUpper()); m >= 0)
        restMethodSelect_->setCurrentIndex(m);
    if (restPathInput_)
        restPathInput_->setText(path);
    if (restRequestEditor_)
        restRequestEditor_->setPlainText(bodyText);
    syncSearchEditorCompletionContexts();
}

void SearchWorkbenchPane::showIndicesContextMenu(const QPoint &pos) {
    if (const auto idx = indicesTable_->indexAt(pos); idx.isValid()) {
        indicesTable_->setCurrentCell(idx.row(), idx.column());
        indicesTable_->selectRow(idx.row());
    }
    const auto entry = selectedIndexEntry();
    const bool hasIndex = entry.has_value();
    const bool writable = hasIndex && !readOnly_ && !entry->index.startsWith(QLatin1Char('.'));
    const bool hasUuid = hasIndex && !entry->uuid.isEmpty();

    ContextMenu menu(this);
    menu.setObjectName(QStringLiteral("esIndicesContextMenu"));
    if (hasIndex) {
        const QString indexName = entry->index;
        addIconAction(menu, Icon::Search, QStringLiteral("浏览文档"), this, [this, indexName] {
            selectDocumentsIndex(indexName);
            tabs_->setCurrentIndex(kTabDocuments);
            runDocumentSearch(0);
        });
        addIconAction(menu, Icon::Sequence, QStringLiteral("数据生成"), this, [this, indexName] {
            emit generateDataRequested(indexName);
        });
        addIconAction(menu, Icon::Terminal, QStringLiteral("在 REST 控制台搜索"), this, [this, indexName] {
            openRestRequest(QStringLiteral("POST"),
                            QLatin1Char('/') + indexName + QStringLiteral("/_search"),
                            QStringLiteral("{\n  \"query\": {\n    \"match_all\": {}\n  }\n}"));
        });
        menu.addSeparator();
        addIconAction(menu, Icon::Columns, QStringLiteral("更新映射"), this, &SearchWorkbenchPane::editSelectedIndexMapping)
            ->setEnabled(writable && hasUuid);
        addIconAction(menu, Icon::Settings, QStringLiteral("编辑设置"), this, &SearchWorkbenchPane::editSelectedIndexSettings)
            ->setEnabled(writable && hasUuid);
        addIconAction(menu, Icon::Run, QStringLiteral("打开索引"), this, [this] {
            runIndexLifecycle(QStringLiteral("openIndex"));
        })->setEnabled(writable);
        addIconAction(menu, Icon::Close, QStringLiteral("关闭索引"), this, [this] {
            runIndexLifecycle(QStringLiteral("closeIndex"));
        })->setEnabled(writable);
        addIconAction(menu, Icon::Refresh, QStringLiteral("Refresh"), this, [this] {
            runIndexLifecycle(QStringLiteral("refreshIndex"));
        })->setEnabled(writable);
        addIconAction(menu, Icon::Save, QStringLiteral("Flush"), this, [this] {
            runIndexLifecycle(QStringLiteral("flushIndex"));
        })->setEnabled(writable);
        addIconAction(menu, Icon::Repair, QStringLiteral("Forcemerge"), this, [this] {
            runIndexLifecycle(QStringLiteral("forcemergeIndex"), QJsonObject{{"maxSegments", 1}});
        })->setEnabled(writable);
        addIconAction(menu, Icon::Compare, QStringLiteral("数据迁移 Reindex"), this, &SearchWorkbenchPane::runReindex)
            ->setEnabled(!readOnly_);
        menu.addSeparator();
        addIconAction(menu, Icon::Copy, QStringLiteral("复制索引名"), this, [this, indexName] {
            if (auto *clip = QApplication::clipboard()) clip->setText(indexName);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制索引名：%1")).arg(indexName));
        });
        addIconAction(menu, Icon::Remove, QStringLiteral("删除索引"), this, &SearchWorkbenchPane::deleteSelectedIndex)
            ->setEnabled(writable && hasUuid);
        menu.addSeparator();
    }
    addIconAction(menu, Icon::Add, QStringLiteral("新建索引"), this, &SearchWorkbenchPane::createIndex)
        ->setEnabled(!readOnly_);
    addIconAction(menu, Icon::Refresh, QStringLiteral("刷新"), this, &SearchWorkbenchPane::loadIndices);
    menu.exec(indicesTable_->viewport()->mapToGlobal(pos));
}

void SearchWorkbenchPane::showDocumentsContextMenu(const QPoint &pos) {
    if (const auto idx = docsTable_->indexAt(pos); idx.isValid()) {
        docsTable_->setCurrentCell(idx.row(), idx.column());
        docsTable_->selectRow(idx.row());
    }
    const int row = docsTable_->currentRow();
    const bool hasDoc = row >= 0 && row < documentHits_.size();

    ContextMenu menu(this);
    menu.setObjectName(QStringLiteral("esDocsContextMenu"));
    if (hasDoc) {
        const auto h = documentHits_.at(row);
        addIconAction(menu, Icon::Edit, QStringLiteral("弹窗编辑"), this, &SearchWorkbenchPane::editSelectedDocument)
            ->setEnabled(!readOnly_);
        addIconAction(menu, Icon::Save, QStringLiteral("覆盖保存"), this, [this] {
            saveInlineDocument(false);
        })->setEnabled(!readOnly_);
        addIconAction(menu, Icon::Edit, QStringLiteral("局部更新"), this, [this] {
            saveInlineDocument(true);
        })->setEnabled(!readOnly_);
        addIconAction(menu, Icon::Terminal, QStringLiteral("在 REST 控制台查看"), this, [this, h] {
            openRestRequest(QStringLiteral("GET"),
                            QLatin1Char('/') + h.index + QStringLiteral("/_doc/") + h.id, {});
        });
        menu.addSeparator();
        addIconAction(menu, Icon::Copy, QStringLiteral("复制文档 JSON"), this, [this, h] {
            if (auto *clip = QApplication::clipboard())
                clip->setText(QString::fromUtf8(QJsonDocument(h.source).toJson(QJsonDocument::Indented)));
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制文档 JSON")));
        });
        addIconAction(menu, Icon::Copy, QStringLiteral("复制文档 ID"), this, [this, h] {
            if (auto *clip = QApplication::clipboard()) clip->setText(h.id);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制文档 ID：%1")).arg(h.id));
        });
        addIconAction(menu, Icon::Remove, QStringLiteral("删除文档"), this, &SearchWorkbenchPane::deleteSelectedDocument)
            ->setEnabled(!readOnly_);
        menu.addSeparator();
    }
    addIconAction(menu, Icon::Add, QStringLiteral("新建文档"), this, &SearchWorkbenchPane::createDocument)
        ->setEnabled(!readOnly_ && !docsIndexSelect_->currentText().trimmed().isEmpty());
    addIconAction(menu, Icon::Sequence, QStringLiteral("数据生成"), this, [this] {
        emit generateDataRequested(docsIndexSelect_->currentText().trimmed());
    });
    addIconAction(menu, Icon::Import, QStringLiteral("Bulk 批量导入"), this, &SearchWorkbenchPane::importBulkDocuments)
        ->setEnabled(!readOnly_);
    addIconAction(menu, Icon::Export, QStringLiteral("导出 JSON"), this, &SearchWorkbenchPane::exportVisibleHitsJson);
    addIconAction(menu, Icon::Refresh, QStringLiteral("刷新"), this, [this] {
        runDocumentSearch(docsOffset_);
    });
    menu.exec(docsTable_->viewport()->mapToGlobal(pos));
}

void SearchWorkbenchPane::openSection(const QString &section, const QString &indexName) {
    int targetTab = kTabOverview;
    if (section == QLatin1String("indices")) targetTab = kTabIndices;
    else if (section == QLatin1String("documents")) targetTab = kTabDocuments;
    else if (section == QLatin1String("aliases")) targetTab = kTabAliases;
    else if (section == QLatin1String("templates")) targetTab = kTabTemplates;
    else if (section == QLatin1String("console")) targetTab = kTabConsole;

    if (!indexName.isEmpty() && targetTab == kTabDocuments) {
        selectDocumentsIndex(indexName);
    }

    tabLoadedMask_ |= (1 << targetTab);
    tabs_->setCurrentIndex(targetTab);

    if (indices_.isEmpty()) {
        loadIndices();
        tabLoadedMask_ |= (1 << kTabIndices);
    }
    switch (targetTab) {
    case kTabOverview:
        loadOverview();
        break;
    case kTabIndices:
        break;
    case kTabDocuments:
        if (!indexName.isEmpty()) selectDocumentsIndex(indexName);
        if (!docsIndexSelect_->currentText().trimmed().isEmpty()) runDocumentSearch(0);
        break;
    case kTabAliases:
        loadAliases();
        break;
    case kTabTemplates:
        loadTemplates();
        break;
    default:
        break;
    }
}

QJsonObject SearchWorkbenchPane::sessionState() const {
    return QJsonObject{
        {"kind", QStringLiteral("searchWorkbench")},
        {"profileId", profileId},
        {"activeTab", tabs_ ? tabs_->currentIndex() : 0},
        {"selectedIndex", docsIndexSelect_ ? docsIndexSelect_->currentText().trimmed() : QString{}}
    };
}

void SearchWorkbenchPane::restoreView(const QJsonObject &state) {
    const QString idx = state.value("selectedIndex").toString();
    if (!idx.isEmpty()) selectDocumentsIndex(idx);
    const int tab = qBound(0, state.value("activeTab").toInt(0), tabs_->count() - 1);
    const QStringList sections{
        QStringLiteral("overview"), QStringLiteral("indices"), QStringLiteral("documents"),
        QStringLiteral("aliases"), QStringLiteral("templates"), QStringLiteral("console")
    };
    openSection(sections.value(tab), idx);
}

void SearchWorkbenchPane::disconnect() {
    queue_.clear();
    activeTask_.reset();
    service_.disconnectSession(profileId, database, sessionId_);
    updateControls();
}
