#include "mongo_workbench_pane.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "query_session_controller.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kTabCollections = 0;
constexpr int kTabDocuments = 1;
constexpr int kTabAggregation = 2;
constexpr int kTabIndexes = 3;

constexpr int kViewTable = 0;
constexpr int kViewTree = 1;
constexpr int kViewJson = 2;

QTableWidget *makeReadOnlyTable(const QStringList &headers, QWidget *parent = nullptr) {
    auto *table = new QTableWidget(0, headers.size(), parent);
    QStringList translated;
    for (const auto &header : headers)
        translated << quesail::trText(header);
    table->setHorizontalHeaderLabels(translated);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

SqlEditor *makeMongoJsonEditor(bool readOnly, QWidget *parent = nullptr) {
    auto *editor = new SqlEditor(parent);
    editor->setDiagnosticContext(quesail::DatabaseKind::MongoDb);
    editor->setReadOnly(readOnly);
    return editor;
}

QFrame *makeSummaryCard(const QString &objectName, const QString &title, QLabel **valueOut, QWidget *parent = nullptr) {
    auto *card = new QFrame(parent);
    card->setObjectName(objectName);
    card->setProperty("mongoStatCard", true);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(4);
    auto *titleLbl = new QLabel(quesail::trText(title));
    titleLbl->setProperty("mongoCardTitle", true);
    auto *valueLbl = new QLabel(QStringLiteral("-"));
    valueLbl->setProperty("mongoCardValue", true);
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

QString jsonCommandString(const QJsonObject &cmd) {
    return QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Compact));
}

QString formatByteSize(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0)
        return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    const double gb = mb / 1024.0;
    return QStringLiteral("%1 GB").arg(QString::number(gb, 'f', 2));
}

qint64 jsonNumberAsInt64(const QJsonValue &val, qint64 fallback = -1) {
    if (val.isDouble())
        return static_cast<qint64>(val.toDouble());
    if (val.isString()) {
        bool ok = false;
        const qint64 parsed = val.toString().toLongLong(&ok);
        return ok ? parsed : fallback;
    }
    if (val.isObject()) {
        const auto obj = val.toObject();
        if (obj.contains(QStringLiteral("$numberLong"))) {
            bool ok = false;
            const qint64 parsed = obj.value(QStringLiteral("$numberLong")).toString().toLongLong(&ok);
            return ok ? parsed : fallback;
        }
        if (obj.contains(QStringLiteral("$numberInt"))) {
            bool ok = false;
            const qint64 parsed = obj.value(QStringLiteral("$numberInt")).toString().toLongLong(&ok);
            return ok ? parsed : fallback;
        }
    }
    return fallback;
}

QString compactJsonValueText(const QJsonValue &val) {
    if (val.isUndefined() || val.isNull())
        return QStringLiteral("null");
    if (val.isString())
        return val.toString();
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isDouble())
        return QString::number(val.toDouble(), 'g', 15);
    if (val.isObject())
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

QString jsonValueTypeLabel(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return QStringLiteral("Null");
    if (val.isBool())
        return QStringLiteral("Boolean");
    if (val.isDouble())
        return QStringLiteral("Number");
    if (val.isString())
        return QStringLiteral("String");
    if (val.isArray())
        return QStringLiteral("Array");
    if (val.isObject()) {
        const auto obj = val.toObject();
        if (obj.contains(QStringLiteral("$oid")))
            return QStringLiteral("ObjectId");
        if (obj.contains(QStringLiteral("$date")))
            return QStringLiteral("Date");
        if (obj.contains(QStringLiteral("$numberLong")))
            return QStringLiteral("Int64");
        if (obj.contains(QStringLiteral("$numberDecimal")))
            return QStringLiteral("Decimal128");
        if (obj.contains(QStringLiteral("$binary")))
            return QStringLiteral("Binary");
        return QStringLiteral("Object");
    }
    return QStringLiteral("Unknown");
}

void populateTreeChildren(QTreeWidgetItem *parent, const QJsonValue &val, int depth) {
    if (!parent || depth > 16)
        return;
    constexpr int kMaxTreeChildren = 500;
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        int count = 0;
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (++count > kMaxTreeChildren) {
                auto *more = new QTreeWidgetItem(parent);
                more->setText(0, quesail::trText(QStringLiteral("已达到显示上限")));
                more->setText(1, quesail::trText(QStringLiteral("共 %1 个字段")).arg(obj.size()));
                more->setText(2, QStringLiteral("Truncated"));
                break;
            }
            auto *child = new QTreeWidgetItem(parent);
            child->setText(0, it.key());
            child->setText(2, jsonValueTypeLabel(it.value()));
            if (it.value().isObject() && !it.value().toObject().contains(QStringLiteral("$oid")) &&
                !it.value().toObject().contains(QStringLiteral("$date"))) {
                child->setText(1, quesail::trText(QStringLiteral("{ %1 字段 }")).arg(it.value().toObject().size()));
                populateTreeChildren(child, it.value(), depth + 1);
            } else if (it.value().isArray()) {
                child->setText(1, quesail::trText(QStringLiteral("[ %1 项 ]")).arg(it.value().toArray().size()));
                populateTreeChildren(child, it.value(), depth + 1);
            } else {
                child->setText(1, compactJsonValueText(it.value()).left(4096));
            }
        }
    } else if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        const int cap = qMin(arr.size(), kMaxTreeChildren);
        for (int i = 0; i < cap; ++i) {
            const QJsonValue &item = arr.at(i);
            auto *child = new QTreeWidgetItem(parent);
            child->setText(0, QStringLiteral("[%1]").arg(i));
            child->setText(2, jsonValueTypeLabel(item));
            if (item.isObject()) {
                child->setText(1, quesail::trText(QStringLiteral("{ %1 字段 }")).arg(item.toObject().size()));
                populateTreeChildren(child, item, depth + 1);
            } else if (item.isArray()) {
                child->setText(1, quesail::trText(QStringLiteral("[ %1 项 ]")).arg(item.toArray().size()));
                populateTreeChildren(child, item, depth + 1);
            } else {
                child->setText(1, compactJsonValueText(item).left(4096));
            }
        }
        if (arr.size() > kMaxTreeChildren) {
            auto *more = new QTreeWidgetItem(parent);
            more->setText(0, quesail::trText(QStringLiteral("已达到显示上限")));
            more->setText(1, quesail::trText(QStringLiteral("共 %1 项")).arg(arr.size()));
            more->setText(2, QStringLiteral("Truncated"));
        }
    }
}

QString stageTemplateJson(const QString &stageOp) {
    if (stageOp == QLatin1String("$match"))
        return QStringLiteral("{\n  \"$match\": {\n    \"status\": \"active\"\n  }\n}");
    if (stageOp == QLatin1String("$project"))
        return QStringLiteral("{\n  \"$project\": {\n    \"_id\": 1,\n    \"name\": 1\n  }\n}");
    if (stageOp == QLatin1String("$group"))
        return QStringLiteral("{\n  \"$group\": {\n    \"_id\": \"$status\",\n    \"count\": { \"$sum\": 1 }\n  }\n}");
    if (stageOp == QLatin1String("$sort"))
        return QStringLiteral("{\n  \"$sort\": {\n    \"_id\": -1\n  }\n}");
    if (stageOp == QLatin1String("$limit"))
        return QStringLiteral("{\n  \"$limit\": 50\n}");
    if (stageOp == QLatin1String("$skip"))
        return QStringLiteral("{\n  \"$skip\": 0\n}");
    if (stageOp == QLatin1String("$unwind"))
        return QStringLiteral("{\n  \"$unwind\": \"$items\"\n}");
    if (stageOp == QLatin1String("$lookup"))
        return QStringLiteral("{\n  \"$lookup\": {\n    \"from\": \"target_collection\",\n    \"localField\": \"ref_id\",\n    \"foreignField\": \"_id\",\n    \"as\": \"joined\"\n  }\n}");
    if (stageOp == QLatin1String("$addFields"))
        return QStringLiteral("{\n  \"$addFields\": {\n    \"total\": { \"$add\": [\"$price\", \"$tax\"] }\n  }\n}");
    if (stageOp == QLatin1String("$count"))
        return QStringLiteral("{\n  \"$count\": \"total_count\"\n}");
    return QStringLiteral("{\n  \"%1\": {}\n}").arg(stageOp);
}

QString formatExplainSummaryText(const quesail::MongoExplainSummary &summary) {
    if (!summary.valid)
        return summary.error;
    const QString stage = summary.winningStage.isEmpty() ? QStringLiteral("-") : summary.winningStage;
    const QString index = summary.indexName.isEmpty() ? quesail::trText(QStringLiteral("无索引")) : summary.indexName;
    const QString scanHint = summary.isCollectionScan
        ? quesail::trText(QStringLiteral("全表扫描 COLLSCAN"))
        : quesail::trText(QStringLiteral("索引 / 计划：%1")).arg(stage);
    return quesail::trText(QStringLiteral("%1 · 索引：%2 · 扫描文档：%3 · 扫描索引键：%4 · 返回：%5 · 耗时：%6 ms"))
        .arg(scanHint,
             index,
             summary.docsExamined >= 0 ? QString::number(summary.docsExamined) : QStringLiteral("-"),
             summary.keysExamined >= 0 ? QString::number(summary.keysExamined) : QStringLiteral("-"),
             summary.nReturned >= 0 ? QString::number(summary.nReturned) : QStringLiteral("-"),
             summary.executionTimeMillis >= 0 ? QString::number(summary.executionTimeMillis) : QStringLiteral("-"));
}

QString firstDocumentJsonFromResult(const quesail::QueryResult &res) {
    if (res.rows.isEmpty() || res.rows.first().isEmpty())
        return {};
    return res.rows.first().first().toString();
}
} // namespace

MongoWorkbenchPane::MongoWorkbenchPane(const quesail::ConnectionProfile &profile,
                                       quesail::QueryService &service,
                                       ResolveProfile resolveProfile,
                                       std::function<void(const QString &, const QString &)> openQueryDraft,
                                       std::function<void()> onCatalogMutated,
                                       QWidget *parent)
    : WorkspacePane(parent),
      service_(&service),
      resolveProfile_(std::move(resolveProfile)),
      openQueryDraft_(std::move(openQueryDraft)),
      onCatalogMutated_(std::move(onCatalogMutated)),
      sessionId_(QuerySessionController::createLocalResultSessionId()),
      readOnly_(profile.readOnly),
      connectionName_(profile.name),
      activeDatabase_(profile.database.trimmed().isEmpty() ? QStringLiteral("admin") : profile.database.trimmed()) {
    profileId = profile.id;
    database = activeDatabase_;
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("mongoWorkbenchPane"));

    setupUi();

    if (service_) {
        connect(service_.data(), &quesail::QueryService::completed,
                this, &MongoWorkbenchPane::handleOutcome);
    }
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    updateControls();
}

MongoWorkbenchPane::~MongoWorkbenchPane() {
    disconnect();
}

void MongoWorkbenchPane::setupUi() {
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

    header->addWidget(new QLabel(quesail::trText(QStringLiteral("数据库"))));
    dbSelect_ = new Select;
    dbSelect_->setObjectName(QStringLiteral("mongoDbSelect"));
    dbSelect_->setMinimumWidth(160);
    dbSelect_->addItem(activeDatabase_, activeDatabase_);
    header->addWidget(dbSelect_);

    dbStatsBadge_ = new QLabel(quesail::trText(QStringLiteral("集合：- · 文档：-")));
    dbStatsBadge_->setObjectName(QStringLiteral("mongoDbStatsBadge"));
    header->addWidget(dbStatsBadge_);

    readOnlyBadge_ = new QLabel(quesail::trText(QStringLiteral("只读连接")));
    readOnlyBadge_->setObjectName(QStringLiteral("mongoReadOnlyBadge"));
    readOnlyBadge_->setVisible(readOnly_);
    header->addWidget(readOnlyBadge_);

    header->addStretch(1);

    openQueryBtn_ = new Button(QStringLiteral("打开命令查询"), QStringLiteral("mongoWorkbenchOpenQuery"), Icon::Query);
    connect(openQueryBtn_, &QToolButton::clicked, this, [this] {
        if (!openQueryDraft_)
            return;
        const QString coll = currentCollection();
        const QJsonObject cmd = coll.isEmpty()
            ? QJsonObject{{QStringLiteral("listCollections"), 1}, {QStringLiteral("nameOnly"), true}}
            : quesail::mongoFindCommand(coll, QStringLiteral("{}"), {}, {}, 50, 0);
        openQueryDraft_(QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Indented)), currentDatabase());
    });
    header->addWidget(openQueryBtn_);

    refreshTabBtn_ = new Button(QStringLiteral("刷新当前页"), QStringLiteral("mongoWorkbenchRefresh"), Icon::Refresh);
    connect(refreshTabBtn_, &QToolButton::clicked, this, [this] {
        switch (tabs_->currentIndex()) {
        case kTabCollections:
            loadDatabases();
            loadOverviewAndCollections();
            break;
        case kTabDocuments:
            runFindDocuments();
            break;
        case kTabAggregation:
            runAggregationPipeline(false);
            break;
        case kTabIndexes:
            loadIndexes();
            break;
        default:
            break;
        }
    });
    header->addWidget(refreshTabBtn_);
    root->addLayout(header);

    tabs_ = new QTabWidget;
    tabs_->setObjectName(QStringLiteral("mongoWorkbenchTabs"));
    tabs_->addTab(buildCollectionsTab(), quesail::trText(QStringLiteral("概览与集合")));
    tabs_->addTab(buildDocumentsTab(), quesail::trText(QStringLiteral("文档浏览器")));
    tabs_->addTab(buildAggregationTab(), quesail::trText(QStringLiteral("聚合管道")));
    tabs_->addTab(buildIndexesTab(), quesail::trText(QStringLiteral("索引与执行计划")));
    root->addWidget(tabs_, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")));
    statusLabel_->setObjectName(QStringLiteral("mongoWorkbenchStatus"));
    root->addWidget(statusLabel_);

    connect(dbSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const QString chosen = dbSelect_->currentData().toString().trimmed();
        const QString target = chosen.isEmpty() ? dbSelect_->currentText().trimmed() : chosen;
        if (!target.isEmpty() && target != activeDatabase_)
            switchDatabase(target, true);
    });

    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        if (index == kTabIndexes && idxExplainFilterInput_ && docsFilterInput_ &&
            idxExplainFilterInput_->text().trimmed().isEmpty()) {
            idxExplainFilterInput_->setText(docsFilterInput_->text().trimmed().isEmpty()
                                                ? QStringLiteral("{}")
                                                : docsFilterInput_->text().trimmed());
        }
        const int bit = 1 << index;
        if (tabLoadedMask_ & bit)
            return;
        tabLoadedMask_ |= bit;
        switch (index) {
        case kTabCollections:
            loadDatabases();
            loadOverviewAndCollections();
            break;
        case kTabDocuments:
            if (collections_.isEmpty()) {
                loadOverviewAndCollections();
                tabLoadedMask_ |= (1 << kTabCollections);
            }
            if (!currentCollection().isEmpty())
                runFindDocuments(0);
            break;
        case kTabAggregation:
            if (collections_.isEmpty()) {
                loadOverviewAndCollections();
                tabLoadedMask_ |= (1 << kTabCollections);
            }
            break;
        case kTabIndexes:
            if (collections_.isEmpty()) {
                loadOverviewAndCollections();
                tabLoadedMask_ |= (1 << kTabCollections);
            }
            if (!currentCollection().isEmpty())
                loadIndexes();
            break;
        default:
            break;
        }
    });
}

QWidget *MongoWorkbenchPane::buildCollectionsTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *cardsRow = new QHBoxLayout;
    cardsRow->setObjectName(QStringLiteral("mongoOverviewCards"));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("mongoCardCollections"), QStringLiteral("集合数量"), &cardCollectionsValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("mongoCardObjects"), QStringLiteral("文档总数"), &cardObjectsValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("mongoCardDataSize"), QStringLiteral("数据大小"), &cardDataSizeValue_));
    cardsRow->addWidget(makeSummaryCard(QStringLiteral("mongoCardIndexSize"), QStringLiteral("索引大小"), &cardIndexSizeValue_));
    layout->addLayout(cardsRow);

    auto *toolbar = new QHBoxLayout;
    compactToolbarRow(toolbar, 0, 0, 0);
    collectionsFilterInput_ = new TextInput;
    collectionsFilterInput_->setObjectName(QStringLiteral("mongoCollectionsFilterInput"));
    collectionsFilterInput_->setPlaceholderText(QStringLiteral("过滤集合名称"));
    createCollectionBtn_ = new Button(QStringLiteral("新建集合"), QStringLiteral("mongoCreateCollectionBtn"), Icon::Add);
    renameCollectionBtn_ = new Button(QStringLiteral("重命名集合"), QStringLiteral("mongoRenameCollectionBtn"), Icon::Edit);
    clearCollectionBtn_ = new Button(QStringLiteral("清空集合"), QStringLiteral("mongoClearCollectionBtn"), Icon::Erase);
    dropCollectionBtn_ = new Button(QStringLiteral("删除集合"), QStringLiteral("mongoDropCollectionBtn"), Icon::Remove);
    refreshCollectionsBtn_ = new Button(QStringLiteral("刷新"), QStringLiteral("mongoRefreshCollectionsBtn"), Icon::Refresh);

    toolbar->addWidget(collectionsFilterInput_, 1);
    toolbar->addWidget(createCollectionBtn_);
    toolbar->addWidget(renameCollectionBtn_);
    toolbar->addWidget(clearCollectionBtn_);
    toolbar->addWidget(dropCollectionBtn_);
    toolbar->addWidget(refreshCollectionsBtn_);
    layout->addLayout(toolbar);

    collectionsTable_ = makeReadOnlyTable({
        QStringLiteral("集合名称"), QStringLiteral("类型"), QStringLiteral("文档数"),
        QStringLiteral("数据大小"), QStringLiteral("存储大小"), QStringLiteral("索引数"),
        QStringLiteral("索引大小"), QStringLiteral("选项")
    });
    collectionsTable_->setObjectName(QStringLiteral("mongoCollectionsTable"));
    collectionsTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(collectionsTable_, 1);

    connect(collectionsFilterInput_, &QLineEdit::textChanged, this, &MongoWorkbenchPane::renderCollectionsTable);
    connect(refreshCollectionsBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::loadOverviewAndCollections);
    connect(createCollectionBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::createCollection);
    connect(renameCollectionBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::renameSelectedCollection);
    connect(clearCollectionBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::clearSelectedCollection);
    connect(dropCollectionBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::dropSelectedCollection);
    connect(collectionsTable_, &QTableWidget::itemSelectionChanged, this, &MongoWorkbenchPane::updateControls);
    connect(collectionsTable_, &QWidget::customContextMenuRequested,
            this, &MongoWorkbenchPane::showCollectionsContextMenu);
    connect(collectionsTable_, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        if (const auto entry = selectedCollectionEntry()) {
            selectActiveCollection(entry->name);
            tabs_->setCurrentIndex(kTabDocuments);
            tabLoadedMask_ |= (1 << kTabDocuments);
            runFindDocuments(0);
        }
    });

    return page;
}

QWidget *MongoWorkbenchPane::buildDocumentsTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    docsCollectionSelect_ = new Select;
    docsCollectionSelect_->setObjectName(QStringLiteral("mongoDocsCollectionSelect"));
    docsCollectionSelect_->setEditable(true);
    docsCollectionSelect_->setMinimumWidth(180);

    docsQueryBtn_ = new Button(QStringLiteral("查询"), QStringLiteral("mongoDocsQueryBtn"), Icon::Search);
    docsPrevBtn_ = new Button(QStringLiteral("上一页"), QStringLiteral("mongoDocsPrevBtn"), Icon::Previous);
    docsNextBtn_ = new Button(QStringLiteral("下一页"), QStringLiteral("mongoDocsNextBtn"), Icon::Next);
    docsPageLabel_ = new QLabel(QStringLiteral("0-0"));
    docsPageLabel_->setObjectName(QStringLiteral("mongoDocsPageLabel"));
    docsPageLabel_->setProperty("i18nSkip", true);

    docsViewTableBtn_ = new Button(QStringLiteral("表格视图"), QStringLiteral("mongoDocsViewTableBtn"), Icon::Tables);
    docsViewTreeBtn_ = new Button(QStringLiteral("树形视图"), QStringLiteral("mongoDocsViewTreeBtn"), Icon::Outline);
    docsViewJsonBtn_ = new Button(QStringLiteral("JSON 视图"), QStringLiteral("mongoDocsViewJsonBtn"), Icon::Document);
    for (auto *btn : {docsViewTableBtn_, docsViewTreeBtn_, docsViewJsonBtn_}) {
        btn->setCheckable(true);
        btn->setAutoExclusive(true);
    }
    docsViewTableBtn_->setChecked(true);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("集合"))));
    topRow->addWidget(docsCollectionSelect_);
    topRow->addWidget(docsQueryBtn_);
    topRow->addWidget(docsPrevBtn_);
    topRow->addWidget(docsNextBtn_);
    topRow->addWidget(docsPageLabel_);
    topRow->addStretch(1);
    topRow->addWidget(docsViewTableBtn_);
    topRow->addWidget(docsViewTreeBtn_);
    topRow->addWidget(docsViewJsonBtn_);
    layout->addLayout(topRow);

    auto *queryRow = new QHBoxLayout;
    compactToolbarRow(queryRow, 0, 0, 0);
    docsFilterInput_ = new TextInput(QStringLiteral("{}"));
    docsFilterInput_->setObjectName(QStringLiteral("mongoDocsFilterInput"));
    docsFilterInput_->setPlaceholderText(QStringLiteral("Filter JSON，例如 {\"status\": \"active\"}"));

    docsProjectionInput_ = new TextInput;
    docsProjectionInput_->setObjectName(QStringLiteral("mongoDocsProjectionInput"));
    docsProjectionInput_->setPlaceholderText(QStringLiteral("Projection JSON（可选）"));

    docsSortInput_ = new TextInput;
    docsSortInput_->setObjectName(QStringLiteral("mongoDocsSortInput"));
    docsSortInput_->setPlaceholderText(QStringLiteral("Sort JSON，例如 {\"_id\": -1}"));

    docsLimitSelect_ = new Select;
    docsLimitSelect_->setObjectName(QStringLiteral("mongoDocsLimitSelect"));
    for (int sz : {20, 50, 100, 200, 500})
        docsLimitSelect_->addItem(QString::number(sz), sz);
    docsLimitSelect_->setCurrentIndex(1); // 50

    docsSkipInput_ = new NumberInput;
    docsSkipInput_->setObjectName(QStringLiteral("mongoDocsSkipInput"));
    docsSkipInput_->setRange(0, 10000000);
    docsSkipInput_->setValue(0);

    queryRow->addWidget(new QLabel(QStringLiteral("Filter")));
    queryRow->addWidget(docsFilterInput_, 2);
    queryRow->addWidget(new QLabel(QStringLiteral("Projection")));
    queryRow->addWidget(docsProjectionInput_, 1);
    queryRow->addWidget(new QLabel(QStringLiteral("Sort")));
    queryRow->addWidget(docsSortInput_, 1);
    queryRow->addWidget(new QLabel(QStringLiteral("Limit")));
    queryRow->addWidget(docsLimitSelect_);
    queryRow->addWidget(new QLabel(QStringLiteral("Skip")));
    queryRow->addWidget(docsSkipInput_);
    layout->addLayout(queryRow);

    auto *crudRow = new QHBoxLayout;
    compactToolbarRow(crudRow, 0, 0, 0);
    docsNewBtn_ = new Button(QStringLiteral("新建文档"), QStringLiteral("mongoDocsNewBtn"), Icon::Add);
    docsEditBtn_ = new Button(QStringLiteral("编辑文档"), QStringLiteral("mongoDocsEditBtn"), Icon::Edit);
    docsDeleteBtn_ = new Button(QStringLiteral("删除文档"), QStringLiteral("mongoDocsDeleteBtn"), Icon::Remove);
    docsImportBtn_ = new Button(QStringLiteral("批量导入"), QStringLiteral("mongoDocsImportBtn"), Icon::Import);
    docsExportBtn_ = new Button(QStringLiteral("导出 JSON"), QStringLiteral("mongoDocsExportBtn"), Icon::Export);
    docsGenerateDataBtn_ = new Button(QStringLiteral("数据生成"), QStringLiteral("mongoDocsGenerateDataBtn"), Icon::Sequence);

    crudRow->addWidget(docsNewBtn_);
    crudRow->addWidget(docsEditBtn_);
    crudRow->addWidget(docsDeleteBtn_);
    crudRow->addWidget(docsImportBtn_);
    crudRow->addWidget(docsExportBtn_);
    crudRow->addWidget(docsGenerateDataBtn_);
    crudRow->addStretch(1);
    layout->addLayout(crudRow);

    docsViewStack_ = new QStackedWidget;
    docsViewStack_->setObjectName(QStringLiteral("mongoDocsViewStack"));

    docsTable_ = makeReadOnlyTable({QStringLiteral("_id")});
    docsTable_->setObjectName(QStringLiteral("mongoDocsTable"));
    docsTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    docsViewStack_->addWidget(docsTable_);

    docsTree_ = new QTreeWidget;
    docsTree_->setObjectName(QStringLiteral("mongoDocsTree"));
    docsTree_->setHeaderLabels({
        quesail::trText(QStringLiteral("字段 / 文档")),
        quesail::trText(QStringLiteral("值")),
        quesail::trText(QStringLiteral("类型"))
    });
    docsTree_->setAlternatingRowColors(true);
    docsTree_->setContextMenuPolicy(Qt::CustomContextMenu);
    docsViewStack_->addWidget(docsTree_);

    docsJsonEditor_ = makeMongoJsonEditor(true);
    docsJsonEditor_->setObjectName(QStringLiteral("mongoDocsJsonEditor"));
    docsViewStack_->addWidget(docsJsonEditor_);

    layout->addWidget(docsViewStack_, 1);

    connect(docsCollectionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (syncingCollectionCombos_)
            return;
        const QString coll = docsCollectionSelect_->currentText().trimmed();
        if (!coll.isEmpty())
            selectActiveCollection(coll);
        updateControls();
    });
    connect(docsQueryBtn_, &QToolButton::clicked, this, [this] { runFindDocuments(); });
    for (auto *input : {docsFilterInput_, docsProjectionInput_, docsSortInput_}) {
        connect(input, &QLineEdit::returnPressed, this, [this] { runFindDocuments(0); });
    }
    connect(docsPrevBtn_, &QToolButton::clicked, this, [this] {
        const int limit = qMax(1, docsLimitSelect_->currentData().toInt());
        const int nextSkip = qMax(0, docsSkipInput_->value() - limit);
        runFindDocuments(nextSkip);
    });
    connect(docsNextBtn_, &QToolButton::clicked, this, [this] {
        const int limit = qMax(1, docsLimitSelect_->currentData().toInt());
        const int nextSkip = docsSkipInput_->value() + limit;
        runFindDocuments(nextSkip);
    });
    connect(docsViewTableBtn_, &QToolButton::clicked, this, [this] { setDocumentViewMode(kViewTable); });
    connect(docsViewTreeBtn_, &QToolButton::clicked, this, [this] { setDocumentViewMode(kViewTree); });
    connect(docsViewJsonBtn_, &QToolButton::clicked, this, [this] { setDocumentViewMode(kViewJson); });
    connect(docsTable_, &QTableWidget::itemSelectionChanged, this, &MongoWorkbenchPane::updateControls);
    connect(docsTree_, &QTreeWidget::itemSelectionChanged, this, &MongoWorkbenchPane::updateControls);
    connect(docsTable_, &QWidget::customContextMenuRequested, this, &MongoWorkbenchPane::showDocumentsContextMenu);
    connect(docsTree_, &QWidget::customContextMenuRequested, this, &MongoWorkbenchPane::showDocumentsContextMenu);
    connect(docsNewBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::createDocument);
    connect(docsEditBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::editSelectedDocument);
    connect(docsDeleteBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::deleteSelectedDocument);
    connect(docsImportBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::importBulkDocuments);
    connect(docsExportBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::exportVisibleDocumentsJson);
    connect(docsGenerateDataBtn_, &QToolButton::clicked, this, [this] {
        emit generateDataRequested(currentDatabase(), currentCollection());
    });

    return page;
}

QWidget *MongoWorkbenchPane::buildAggregationTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    aggCollectionSelect_ = new Select;
    aggCollectionSelect_->setObjectName(QStringLiteral("mongoAggCollectionSelect"));
    aggCollectionSelect_->setEditable(true);
    aggCollectionSelect_->setMinimumWidth(160);

    aggTemplateSelect_ = new Select;
    aggTemplateSelect_->setObjectName(QStringLiteral("mongoAggTemplateSelect"));
    for (const auto &op : {
             QStringLiteral("$match"), QStringLiteral("$project"), QStringLiteral("$group"),
             QStringLiteral("$sort"), QStringLiteral("$limit"), QStringLiteral("$skip"),
             QStringLiteral("$unwind"), QStringLiteral("$lookup"), QStringLiteral("$addFields"),
             QStringLiteral("$count")}) {
        aggTemplateSelect_->addItem(op, op);
    }

    aggAddStageBtn_ = new Button(QStringLiteral("添加阶段"), QStringLiteral("mongoAggAddStageBtn"), Icon::Add);
    aggMoveUpBtn_ = new Button(QStringLiteral("上移"), QStringLiteral("mongoAggMoveUpBtn"), Icon::Up);
    aggMoveDownBtn_ = new Button(QStringLiteral("下移"), QStringLiteral("mongoAggMoveDownBtn"), Icon::Down);
    aggDeleteStageBtn_ = new Button(QStringLiteral("删除阶段"), QStringLiteral("mongoAggDeleteStageBtn"), Icon::Remove);
    aggRunBtn_ = new Button(QStringLiteral("运行管道"), QStringLiteral("mongoAggRunBtn"), Icon::Run);
    aggExplainBtn_ = new Button(QStringLiteral("执行计划"), QStringLiteral("mongoAggExplainBtn"), Icon::Bi);
    aggOpenQueryBtn_ = new Button(QStringLiteral("在查询页打开"), QStringLiteral("mongoAggOpenQueryBtn"), Icon::Query);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("集合"))));
    topRow->addWidget(aggCollectionSelect_);
    topRow->addWidget(aggTemplateSelect_);
    topRow->addWidget(aggAddStageBtn_);
    topRow->addWidget(aggMoveUpBtn_);
    topRow->addWidget(aggMoveDownBtn_);
    topRow->addWidget(aggDeleteStageBtn_);
    topRow->addStretch(1);
    topRow->addWidget(aggRunBtn_);
    topRow->addWidget(aggExplainBtn_);
    topRow->addWidget(aggOpenQueryBtn_);
    layout->addLayout(topRow);

    auto *mainSplit = new QSplitter(Qt::Vertical);

    auto *builderSplit = new QSplitter(Qt::Horizontal);
    auto *leftPanel = new QWidget;
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("管道阶段（勾选启用）"))));
    aggStageList_ = new QListWidget;
    aggStageList_->setObjectName(QStringLiteral("mongoAggStageList"));
    leftLayout->addWidget(aggStageList_, 1);
    builderSplit->addWidget(leftPanel);

    auto *midPanel = new QWidget;
    auto *midLayout = new QVBoxLayout(midPanel);
    midLayout->setContentsMargins(0, 0, 0, 0);
    midLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("当前阶段 JSON"))));
    aggStageEditor_ = makeMongoJsonEditor(false);
    aggStageEditor_->setObjectName(QStringLiteral("mongoAggStageEditor"));
    midLayout->addWidget(aggStageEditor_, 1);
    builderSplit->addWidget(midPanel);

    auto *rightPanel = new QWidget;
    auto *rightLayout = new QVBoxLayout(rightPanel);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("完整管道预览"))));
    aggPipelinePreview_ = makeMongoJsonEditor(true);
    aggPipelinePreview_->setObjectName(QStringLiteral("mongoAggPipelinePreview"));
    rightLayout->addWidget(aggPipelinePreview_, 1);
    aggPipelineStatusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")));
    aggPipelineStatusLabel_->setObjectName(QStringLiteral("mongoAggPipelineStatus"));
    rightLayout->addWidget(aggPipelineStatusLabel_);
    builderSplit->addWidget(rightPanel);
    builderSplit->setStretchFactor(0, 2);
    builderSplit->setStretchFactor(1, 3);
    builderSplit->setStretchFactor(2, 3);

    mainSplit->addWidget(builderSplit);

    aggResultTabs_ = new QTabWidget;
    aggResultTabs_->setObjectName(QStringLiteral("mongoAggResultTabs"));
    aggResultTable_ = makeReadOnlyTable({QStringLiteral("结果")});
    aggResultTable_->setObjectName(QStringLiteral("mongoAggResultTable"));
    aggResultTabs_->addTab(aggResultTable_, quesail::trText(QStringLiteral("结果表格")));

    aggResultJson_ = makeMongoJsonEditor(true);
    aggResultJson_->setObjectName(QStringLiteral("mongoAggResultJson"));
    aggResultTabs_->addTab(aggResultJson_, quesail::trText(QStringLiteral("结果 JSON")));

    auto *explainPanel = new QWidget;
    auto *explainLayout = new QVBoxLayout(explainPanel);
    explainLayout->setContentsMargins(4, 4, 4, 4);
    aggExplainSummaryLabel_ = new QLabel(quesail::trText(QStringLiteral("点击“执行计划”查看管道优化与扫描统计")));
    aggExplainSummaryLabel_->setObjectName(QStringLiteral("mongoAggExplainSummary"));
    aggExplainSummaryLabel_->setWordWrap(true);
    aggExplainView_ = makeMongoJsonEditor(true);
    aggExplainView_->setObjectName(QStringLiteral("mongoAggExplainView"));
    explainLayout->addWidget(aggExplainSummaryLabel_);
    explainLayout->addWidget(aggExplainView_, 1);
    aggResultTabs_->addTab(explainPanel, quesail::trText(QStringLiteral("执行计划")));

    mainSplit->addWidget(aggResultTabs_);
    mainSplit->setStretchFactor(0, 3);
    mainSplit->setStretchFactor(1, 2);
    layout->addWidget(mainSplit, 1);

    // Seed an initial $match stage for immediate usability.
    addAggregationStagePreset(QStringLiteral("$match"));

    connect(aggCollectionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (syncingCollectionCombos_)
            return;
        const QString coll = aggCollectionSelect_->currentText().trimmed();
        if (!coll.isEmpty())
            selectActiveCollection(coll);
        updateControls();
    });
    connect(aggAddStageBtn_, &QToolButton::clicked, this, [this] {
        addAggregationStagePreset(aggTemplateSelect_->currentData().toString());
    });
    connect(aggMoveUpBtn_, &QToolButton::clicked, this, [this] { moveAggregationStage(-1); });
    connect(aggMoveDownBtn_, &QToolButton::clicked, this, [this] { moveAggregationStage(1); });
    connect(aggDeleteStageBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::deleteAggregationStage);
    connect(aggRunBtn_, &QToolButton::clicked, this, [this] { runAggregationPipeline(false); });
    connect(aggExplainBtn_, &QToolButton::clicked, this, [this] { runAggregationPipeline(true); });
    connect(aggOpenQueryBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::openAggregationInQueryTab);

    connect(aggStageList_, &QListWidget::currentRowChanged, this, [this](int row) {
        updatingAggEditor_ = true;
        if (row >= 0 && row < aggStages_.size())
            aggStageEditor_->setPlainText(aggStages_.at(row).jsonText);
        else
            aggStageEditor_->clear();
        updatingAggEditor_ = false;
        updateControls();
    });
    connect(aggStageList_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        if (!item)
            return;
        const int row = aggStageList_->row(item);
        if (row < 0 || row >= aggStages_.size())
            return;
        aggStages_[row].enabled = (item->checkState() == Qt::Checked);
        updateAggregationPreview();
    });
    connect(aggStageEditor_, &QPlainTextEdit::textChanged, this, [this] {
        if (updatingAggEditor_)
            return;
        const int row = aggStageList_->currentRow();
        if (row < 0 || row >= aggStages_.size())
            return;
        aggStages_[row].jsonText = aggStageEditor_->toPlainText();
        const QJsonDocument doc = QJsonDocument::fromJson(aggStages_.at(row).jsonText.toUtf8());
        if (doc.isObject() && !doc.object().isEmpty()) {
            const QString firstKey = doc.object().keys().first();
            aggStages_[row].op = firstKey;
            if (auto *item = aggStageList_->item(row)) {
                const QSignalBlocker blocker(aggStageList_);
                item->setText(QStringLiteral("%1. %2").arg(row + 1).arg(firstKey));
            }
        }
        updateAggregationPreview();
    });

    return page;
}

QWidget *MongoWorkbenchPane::buildIndexesTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    idxCollectionSelect_ = new Select;
    idxCollectionSelect_->setObjectName(QStringLiteral("mongoIdxCollectionSelect"));
    idxCollectionSelect_->setEditable(true);
    idxCollectionSelect_->setMinimumWidth(180);

    idxRefreshBtn_ = new Button(QStringLiteral("刷新索引"), QStringLiteral("mongoIdxRefreshBtn"), Icon::Refresh);
    idxCreateBtn_ = new Button(QStringLiteral("新建索引"), QStringLiteral("mongoIdxCreateBtn"), Icon::Add);
    idxDropBtn_ = new Button(QStringLiteral("删除索引"), QStringLiteral("mongoIdxDropBtn"), Icon::Remove);

    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("集合"))));
    topRow->addWidget(idxCollectionSelect_);
    topRow->addWidget(idxRefreshBtn_);
    topRow->addWidget(idxCreateBtn_);
    topRow->addWidget(idxDropBtn_);
    topRow->addStretch(1);
    layout->addLayout(topRow);

    auto *explainBar = new QHBoxLayout;
    compactToolbarRow(explainBar, 0, 0, 0);
    idxExplainFilterInput_ = new TextInput(QStringLiteral("{}"));
    idxExplainFilterInput_->setObjectName(QStringLiteral("mongoIdxExplainFilterInput"));
    idxExplainFilterInput_->setPlaceholderText(QStringLiteral("用于解释执行计划的 Filter JSON"));
    idxExplainFilterBtn_ = new Button(QStringLiteral("解释当前筛选查询"), QStringLiteral("mongoIdxExplainFilterBtn"), Icon::Bi);
    explainBar->addWidget(new QLabel(quesail::trText(QStringLiteral("查询条件"))));
    explainBar->addWidget(idxExplainFilterInput_, 1);
    explainBar->addWidget(idxExplainFilterBtn_);
    layout->addLayout(explainBar);

    auto *splitter = new QSplitter(Qt::Vertical);
    indexesTable_ = makeReadOnlyTable({
        QStringLiteral("索引名称"), QStringLiteral("键定义"), QStringLiteral("唯一"),
        QStringLiteral("稀疏"), QStringLiteral("TTL (秒)"), QStringLiteral("部分过滤条件")
    });
    indexesTable_->setObjectName(QStringLiteral("mongoIndexesTable"));
    indexesTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    splitter->addWidget(indexesTable_);

    auto *planPanel = new QWidget;
    auto *planLayout = new QVBoxLayout(planPanel);
    planLayout->setContentsMargins(0, 4, 0, 0);
    idxExplainSummaryLabel_ = new QLabel(quesail::trText(QStringLiteral("点击“解释当前筛选查询”检查索引命中与扫描开销")));
    idxExplainSummaryLabel_->setObjectName(QStringLiteral("mongoIdxExplainSummary"));
    idxExplainSummaryLabel_->setWordWrap(true);
    idxExplainView_ = makeMongoJsonEditor(true);
    idxExplainView_->setObjectName(QStringLiteral("mongoIdxExplainView"));
    planLayout->addWidget(idxExplainSummaryLabel_);
    planLayout->addWidget(idxExplainView_, 1);
    splitter->addWidget(planPanel);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    layout->addWidget(splitter, 1);

    connect(idxCollectionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (syncingCollectionCombos_)
            return;
        const QString coll = idxCollectionSelect_->currentText().trimmed();
        if (!coll.isEmpty()) {
            selectActiveCollection(coll);
            loadIndexes();
        }
        updateControls();
    });
    connect(idxRefreshBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::loadIndexes);
    connect(idxCreateBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::createIndex);
    connect(idxDropBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::dropSelectedIndex);
    connect(idxExplainFilterBtn_, &QToolButton::clicked, this, &MongoWorkbenchPane::explainCurrentFilter);
    connect(idxExplainFilterInput_, &QLineEdit::returnPressed, this, &MongoWorkbenchPane::explainCurrentFilter);
    connect(indexesTable_, &QTableWidget::itemSelectionChanged, this, &MongoWorkbenchPane::updateControls);
    connect(indexesTable_, &QWidget::customContextMenuRequested, this, &MongoWorkbenchPane::showIndexesContextMenu);

    return page;
}

void MongoWorkbenchPane::enqueueTask(TaskKind kind,
                                     const QString &databaseName,
                                     const QJsonObject &command,
                                     const QString &targetCollection,
                                     bool writes,
                                     bool refreshesCatalog) {
    queue_.enqueue({kind, databaseName, command, targetCollection, writes, refreshesCatalog, requestGeneration_});
    pumpQueue();
}

void MongoWorkbenchPane::pumpQueue() {
    if (activeTask_ || queue_.isEmpty() || !service_) {
        updateControls();
        return;
    }
    auto profile = resolveProfile_ ? resolveProfile_() : std::nullopt;
    if (!profile) {
        queue_.clear();
        statusLabel_->setText(quesail::trText(QStringLiteral("无法解析连接配置，请重新连接")));
        updateControls();
        return;
    }
    const auto task = queue_.dequeue();
    if (task.generation != requestGeneration_) {
        pumpQueue();
        return;
    }
    profile->readOnly |= readOnly_;
    if (!task.database.isEmpty())
        profile->database = task.database;

    if (!openedDatabases_.contains(profile->database)) {
        if (openedDatabases_.size() >= 3) {
            QString victim;
            for (const QString &db : std::as_const(openedDatabases_)) {
                if (db != profile->database && db != activeDatabase_) {
                    victim = db;
                    break;
                }
            }
            if (!victim.isEmpty()) {
                service_->disconnectSession(profileId, victim, sessionId_);
                openedDatabases_.remove(victim);
            }
        }
        openedDatabases_.insert(profile->database);
    }

    quesail::QueryExecutionOptions options;
    options.sessionId = sessionId_;
    quesail::QueryLimits limits;
    limits.maxRows = 500;
    limits.maxCellBytes = 512 * 1024;
    limits.maxBytes = 8 * 1024 * 1024;

    if (!service_->run(*profile, jsonCommandString(task.command), limits, options)) {
        queue_.prepend(task);
        if (pumpRetryCount_ < 30) {
            ++pumpRetryCount_;
            statusLabel_->setText(quesail::trText(QStringLiteral("服务通道正忙，等待重试")));
            QTimer::singleShot(60, this, &MongoWorkbenchPane::pumpQueue);
        } else {
            queue_.clear();
            pumpRetryCount_ = 0;
            statusLabel_->setText(quesail::trText(QStringLiteral("服务通道持续繁忙，请稍后手动刷新")));
        }
        updateControls();
        return;
    }
    pumpRetryCount_ = 0;
    activeTask_ = task;
    statusLabel_->setText(quesail::trText(QStringLiteral("正在执行 MongoDB 请求")));
    updateControls();
}

void MongoWorkbenchPane::handleOutcome(const quesail::QueryOutcome &outcome) {
    if (outcome.sessionId != sessionId_ || !activeTask_)
        return;
    const auto task = *activeTask_;
    activeTask_.reset();

    if (task.generation != requestGeneration_) {
        pumpQueue();
        return;
    }

    if (outcome.result.cancelled || !outcome.result.error.isEmpty()) {
        statusLabel_->setText(outcome.result.cancelled
            ? quesail::trText(QStringLiteral("操作已取消"))
            : outcome.result.error);
        pumpQueue();
        return;
    }

    const auto &res = outcome.result;
    statusLabel_->setText(quesail::trText(QStringLiteral("就绪 · 耗时 %1 ms")).arg(res.elapsedMs));

    switch (task.kind) {
    case TaskKind::ListDatabases: {
        QStringList dbs;
        for (const auto &row : res.rows) {
            const auto obj = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
            const QString name = obj.value(QStringLiteral("name")).toString();
            if (!name.isEmpty() && !dbs.contains(name))
                dbs << name;
        }
        if (!activeDatabase_.isEmpty() && !dbs.contains(activeDatabase_))
            dbs.prepend(activeDatabase_);
        {
            const QSignalBlocker blocker(dbSelect_);
            dbSelect_->clear();
            for (const QString &db : std::as_const(dbs))
                dbSelect_->addItem(db, db);
            const int idx = dbSelect_->findData(activeDatabase_);
            if (idx >= 0)
                dbSelect_->setCurrentIndex(idx);
        }
        break;
    }
    case TaskKind::DbStats: {
        const auto obj = QJsonDocument::fromJson(firstDocumentJsonFromResult(res).toUtf8()).object();
        const qint64 colls = jsonNumberAsInt64(obj.value(QStringLiteral("collections")), collections_.size());
        const qint64 objs = jsonNumberAsInt64(obj.value(QStringLiteral("objects")), 0);
        const qint64 dataSz = jsonNumberAsInt64(obj.value(QStringLiteral("dataSize")), 0);
        const qint64 idxSz = jsonNumberAsInt64(obj.value(QStringLiteral("indexSize")), 0);
        cardCollectionsValue_->setText(colls >= 0 ? QString::number(colls) : QStringLiteral("-"));
        cardObjectsValue_->setText(objs >= 0 ? QString::number(objs) : QStringLiteral("-"));
        cardDataSizeValue_->setText(formatByteSize(dataSz));
        cardIndexSizeValue_->setText(formatByteSize(idxSz));
        dbStatsBadge_->setText(quesail::trText(QStringLiteral("集合：%1 · 文档：%2"))
                                   .arg(colls >= 0 ? QString::number(colls) : QStringLiteral("-"))
                                   .arg(objs >= 0 ? QString::number(objs) : QStringLiteral("-")));
        break;
    }
    case TaskKind::ListCollections: {
        collections_.clear();
        for (const auto &row : res.rows) {
            const auto obj = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
            CollectionEntry entry;
            entry.name = obj.value(QStringLiteral("name")).toString();
            entry.type = obj.value(QStringLiteral("type")).toString(QStringLiteral("collection"));
            const auto opts = obj.value(QStringLiteral("options")).toObject();
            QStringList optParts;
            if (opts.value(QStringLiteral("capped")).toBool())
                optParts << QStringLiteral("capped");
            if (opts.contains(QStringLiteral("viewOn")))
                optParts << QStringLiteral("viewOn:") + opts.value(QStringLiteral("viewOn")).toString();
            if (opts.contains(QStringLiteral("timeseries")))
                optParts << QStringLiteral("timeseries");
            entry.optionsSummary = optParts.join(QStringLiteral(", "));
            if (!entry.name.isEmpty())
                collections_.append(std::move(entry));
        }
        std::sort(collections_.begin(), collections_.end(), [](const CollectionEntry &a, const CollectionEntry &b) {
            return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
        });
        syncCollectionSelectors(pendingCollection_);
        pendingCollection_.clear();
        renderCollectionsTable();

        // Load collStats for bounded initial set of non-view collections.
        int queuedStats = 0;
        for (const auto &c : std::as_const(collections_)) {
            if (c.type == QLatin1String("view"))
                continue;
            enqueueTask(TaskKind::CollStats, activeDatabase_,
                        QJsonObject{{QStringLiteral("collStats"), c.name}}, c.name);
            if (++queuedStats >= 30)
                break;
        }
        break;
    }
    case TaskKind::CollStats: {
        const auto obj = QJsonDocument::fromJson(firstDocumentJsonFromResult(res).toUtf8()).object();
        for (auto &c : collections_) {
            if (c.name == task.targetCollection) {
                c.count = jsonNumberAsInt64(obj.value(QStringLiteral("count")), -1);
                c.size = jsonNumberAsInt64(obj.value(QStringLiteral("size")), -1);
                c.storageSize = jsonNumberAsInt64(obj.value(QStringLiteral("storageSize")), -1);
                c.nindexes = int(jsonNumberAsInt64(obj.value(QStringLiteral("nindexes")), -1));
                c.totalIndexSize = jsonNumberAsInt64(obj.value(QStringLiteral("totalIndexSize")), -1);
                c.statsLoaded = true;
                break;
            }
        }
        renderCollectionsTable();
        break;
    }
    case TaskKind::CollectionMutation: {
        if (task.refreshesCatalog && onCatalogMutated_)
            onCatalogMutated_();
        loadOverviewAndCollections();
        break;
    }
    case TaskKind::FindDocuments: {
        docsHasMore_ = res.truncated || (res.rows.size() >= qMax(1, docsLimitSelect_->currentData().toInt()));
        renderDocumentsViews(res);
        break;
    }
    case TaskKind::DocumentMutation: {
        runFindDocuments();
        loadOverviewAndCollections();
        break;
    }
    case TaskKind::RunAggregation: {
        const auto flat = quesail::flattenMongoResultTable(res, 64);
        aggResultTable_->clear();
        aggResultTable_->setColumnCount(flat.columns.size());
        aggResultTable_->setHorizontalHeaderLabels(flat.columns);
        aggResultTable_->setRowCount(0);
        for (int r = 0; r < flat.rows.size(); ++r) {
            aggResultTable_->insertRow(r);
            const auto &row = flat.rows.at(r);
            for (int c = 0; c < flat.columns.size() && c < row.size(); ++c) {
                auto *item = new QTableWidgetItem(row.at(c).toString());
                aggResultTable_->setItem(r, c, item);
            }
        }
        aggResultJson_->setPlainText(quesail::formatMongoResultJson(res, quesail::MongoJsonFormat::RelaxedIndented));
        if (aggResultTabs_->currentIndex() == 2)
            aggResultTabs_->setCurrentIndex(0);
        break;
    }
    case TaskKind::ExplainAggregation: {
        const QString raw = firstDocumentJsonFromResult(res);
        const auto summary = quesail::summarizeMongoExplainReply(raw);
        aggExplainSummaryLabel_->setText(formatExplainSummaryText(summary));
        const auto doc = QJsonDocument::fromJson(raw.toUtf8());
        aggExplainView_->setPlainText(doc.isNull() ? raw : QString::fromUtf8(doc.toJson(QJsonDocument::Indented)));
        aggResultTabs_->setCurrentIndex(2);
        break;
    }
    case TaskKind::ListIndexes: {
        indexes_.clear();
        for (const auto &row : res.rows) {
            const auto obj = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
            IndexEntry entry;
            entry.name = obj.value(QStringLiteral("name")).toString();
            entry.keysText = QString::fromUtf8(QJsonDocument(obj.value(QStringLiteral("key")).toObject()).toJson(QJsonDocument::Compact));
            entry.unique = obj.value(QStringLiteral("unique")).toBool();
            entry.sparse = obj.value(QStringLiteral("sparse")).toBool();
            entry.expireAfterSeconds = jsonNumberAsInt64(obj.value(QStringLiteral("expireAfterSeconds")), -1);
            if (obj.contains(QStringLiteral("partialFilterExpression"))) {
                entry.partialFilter = QString::fromUtf8(
                    QJsonDocument(obj.value(QStringLiteral("partialFilterExpression")).toObject()).toJson(QJsonDocument::Compact));
            }
            entry.raw = obj;
            if (!entry.name.isEmpty())
                indexes_.append(std::move(entry));
        }
        renderIndexesTable();
        break;
    }
    case TaskKind::IndexMutation: {
        if (task.refreshesCatalog && onCatalogMutated_)
            onCatalogMutated_();
        loadIndexes();
        break;
    }
    case TaskKind::ExplainFilter: {
        const QString raw = firstDocumentJsonFromResult(res);
        const auto summary = quesail::summarizeMongoExplainReply(raw);
        idxExplainSummaryLabel_->setText(formatExplainSummaryText(summary));
        const auto doc = QJsonDocument::fromJson(raw.toUtf8());
        idxExplainView_->setPlainText(doc.isNull() ? raw : QString::fromUtf8(doc.toJson(QJsonDocument::Indented)));
        break;
    }
    }

    pumpQueue();
}

void MongoWorkbenchPane::refreshThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
                      "QFrame[mongoStatCard=\"true\"] { background:%1; border:1px solid %2; border-radius:6px; }"
                      "QLabel[mongoCardTitle=\"true\"] { color:%3; font-size:12px; }"
                      "QLabel[mongoCardValue=\"true\"] { color:%4; }"
                      "QLabel#mongoDbStatsBadge { background:%5; color:%4; border:1px solid %2; border-radius:4px; padding:2px 8px; font-weight:600; }"
                      "QLabel#mongoReadOnlyBadge { background:%6; color:%7; border:1px solid %2; border-radius:4px; padding:2px 8px; font-weight:600; }"
                      "QLabel#mongoWorkbenchStatus, QLabel#mongoAggPipelineStatus, QLabel#mongoAggExplainSummary, QLabel#mongoIdxExplainSummary { color:%3; }")
                      .arg(c.bgSurface, c.borderSubtle, c.textSecondary, c.textPrimary,
                           c.bgSubtle, c.badgeProdBg, c.badgeProdFg));
}

void MongoWorkbenchPane::updateControls() {
    auto setEnabledIf = [](QWidget *w, bool on) {
        if (w)
            w->setEnabled(on);
    };
    const bool busy = activeTask_.has_value();
    const auto selectedColl = selectedCollectionEntry();
    const bool hasCollSelected = selectedColl.has_value();
    const bool writableCollSelected = !readOnly_ && hasCollSelected &&
        selectedColl->type != QLatin1String("view") && !selectedColl->name.startsWith(QLatin1String("system."));

    setEnabledIf(createCollectionBtn_, !readOnly_);
    setEnabledIf(renameCollectionBtn_, writableCollSelected);
    setEnabledIf(clearCollectionBtn_, writableCollSelected);
    setEnabledIf(dropCollectionBtn_, !readOnly_ && hasCollSelected && !selectedColl->name.startsWith(QLatin1String("system.")));

    const QString docColl = currentCollection();
    const bool hasDocColl = !docColl.isEmpty();
    const bool hasDocSelected = selectedDocumentRow() >= 0;
    const bool writableDocColl = !readOnly_ && hasDocColl && !docColl.startsWith(QLatin1String("system."));
    setEnabledIf(docsQueryBtn_, !busy && hasDocColl);
    setEnabledIf(docsPrevBtn_, !busy && hasDocColl && docsSkipInput_ && docsSkipInput_->value() > 0);
    setEnabledIf(docsNextBtn_, !busy && hasDocColl && docsHasMore_);
    setEnabledIf(docsNewBtn_, writableDocColl);
    setEnabledIf(docsEditBtn_, writableDocColl && hasDocSelected);
    setEnabledIf(docsDeleteBtn_, writableDocColl && hasDocSelected);
    setEnabledIf(docsImportBtn_, writableDocColl);
    setEnabledIf(docsExportBtn_, !currentDocs_.isEmpty());
    setEnabledIf(docsGenerateDataBtn_, hasDocColl);

    const int stageRow = aggStageList_ ? aggStageList_->currentRow() : -1;
    const bool hasStage = stageRow >= 0 && stageRow < aggStages_.size();
    setEnabledIf(aggMoveUpBtn_, hasStage && stageRow > 0);
    setEnabledIf(aggMoveDownBtn_, hasStage && stageRow + 1 < aggStages_.size());
    setEnabledIf(aggDeleteStageBtn_, hasStage);
    setEnabledIf(aggRunBtn_, !busy && hasDocColl);
    setEnabledIf(aggExplainBtn_, !busy && hasDocColl);
    setEnabledIf(aggOpenQueryBtn_, hasDocColl);

    const auto selectedIdx = selectedIndexEntry();
    setEnabledIf(idxRefreshBtn_, !busy && hasDocColl);
    setEnabledIf(idxCreateBtn_, writableDocColl);
    setEnabledIf(idxDropBtn_, writableDocColl && selectedIdx.has_value() && selectedIdx->name != QLatin1String("_id_"));
    setEnabledIf(idxExplainFilterBtn_, !busy && hasDocColl);
}

QString MongoWorkbenchPane::currentDatabase() const {
    if (dbSelect_) {
        const QString d = dbSelect_->currentData().toString().trimmed();
        if (!d.isEmpty())
            return d;
        const QString t = dbSelect_->currentText().trimmed();
        if (!t.isEmpty())
            return t;
    }
    return activeDatabase_;
}

QString MongoWorkbenchPane::currentCollection() const {
    if (tabs_) {
        const int idx = tabs_->currentIndex();
        if (idx == kTabDocuments && docsCollectionSelect_)
            return docsCollectionSelect_->currentText().trimmed();
        if (idx == kTabAggregation && aggCollectionSelect_)
            return aggCollectionSelect_->currentText().trimmed();
        if (idx == kTabIndexes && idxCollectionSelect_)
            return idxCollectionSelect_->currentText().trimmed();
    }
    if (docsCollectionSelect_ && !docsCollectionSelect_->currentText().trimmed().isEmpty())
        return docsCollectionSelect_->currentText().trimmed();
    if (const auto entry = selectedCollectionEntry())
        return entry->name;
    return {};
}

void MongoWorkbenchPane::switchDatabase(const QString &databaseName, bool reloadCurrent) {
    const QString cleaned = databaseName.trimmed();
    if (cleaned.isEmpty())
        return;
    activeDatabase_ = cleaned;
    database = cleaned;
    ++requestGeneration_;
    queue_.clear();
    activeTask_.reset();
    collections_.clear();
    visibleCollectionRows_.clear();
    currentDocs_.clear();
    indexes_.clear();
    tabLoadedMask_ = 0;

    if (dbSelect_) {
        const QSignalBlocker blocker(dbSelect_);
        if (dbSelect_->findData(cleaned) < 0)
            dbSelect_->addItem(cleaned, cleaned);
        dbSelect_->setCurrentIndex(dbSelect_->findData(cleaned));
    }
    renderCollectionsTable();
    renderIndexesTable();
    syncCollectionSelectors();

    if (reloadCurrent && tabs_) {
        const int cur = tabs_->currentIndex();
        tabLoadedMask_ |= (1 << cur) | (1 << kTabCollections);
        loadOverviewAndCollections();
        if (cur == kTabDocuments && !currentCollection().isEmpty())
            runFindDocuments(0);
        else if (cur == kTabIndexes && !currentCollection().isEmpty())
            loadIndexes();
    }
}

void MongoWorkbenchPane::loadDatabases() {
    enqueueTask(TaskKind::ListDatabases, QStringLiteral("admin"),
                QJsonObject{{QStringLiteral("listDatabases"), 1}, {QStringLiteral("nameOnly"), true}});
}

void MongoWorkbenchPane::loadOverviewAndCollections() {
    enqueueTask(TaskKind::DbStats, activeDatabase_, QJsonObject{{QStringLiteral("dbStats"), 1}});
    enqueueTask(TaskKind::ListCollections, activeDatabase_, quesail::mongoListCollectionsCommand(false, true));
}

void MongoWorkbenchPane::renderCollectionsTable() {
    const QString prevSelected = selectedCollectionEntry() ? selectedCollectionEntry()->name : QString{};
    const QString filter = collectionsFilterInput_ ? collectionsFilterInput_->text().trimmed() : QString{};
    int restoreRow = -1;
    {
        const QSignalBlocker blocker(collectionsTable_);
        collectionsTable_->setRowCount(0);
        visibleCollectionRows_.clear();

        for (int i = 0; i < collections_.size(); ++i) {
            const auto &e = collections_.at(i);
            if (!filter.isEmpty() && !e.name.contains(filter, Qt::CaseInsensitive))
                continue;
            const int r = collectionsTable_->rowCount();
            collectionsTable_->insertRow(r);
            visibleCollectionRows_.append(i);
            if (!prevSelected.isEmpty() && e.name == prevSelected)
                restoreRow = r;

            collectionsTable_->setItem(r, 0, new QTableWidgetItem(e.name));
            collectionsTable_->setItem(r, 1, new QTableWidgetItem(e.type));
            collectionsTable_->setItem(r, 2, new QTableWidgetItem(e.statsLoaded && e.count >= 0 ? QString::number(e.count) : QStringLiteral("-")));
            collectionsTable_->setItem(r, 3, new QTableWidgetItem(e.statsLoaded ? formatByteSize(e.size) : QStringLiteral("-")));
            collectionsTable_->setItem(r, 4, new QTableWidgetItem(e.statsLoaded ? formatByteSize(e.storageSize) : QStringLiteral("-")));
            collectionsTable_->setItem(r, 5, new QTableWidgetItem(e.statsLoaded && e.nindexes >= 0 ? QString::number(e.nindexes) : QStringLiteral("-")));
            collectionsTable_->setItem(r, 6, new QTableWidgetItem(e.statsLoaded ? formatByteSize(e.totalIndexSize) : QStringLiteral("-")));
            collectionsTable_->setItem(r, 7, new QTableWidgetItem(e.optionsSummary));
        }
        if (restoreRow >= 0) {
            collectionsTable_->setCurrentCell(restoreRow, 0);
            collectionsTable_->selectRow(restoreRow);
        }
    }
    updateControls();
}

std::optional<MongoWorkbenchPane::CollectionEntry> MongoWorkbenchPane::selectedCollectionEntry() const {
    if (!collectionsTable_)
        return std::nullopt;
    int row = collectionsTable_->currentRow();
    if (row < 0 && !collectionsTable_->selectedItems().isEmpty())
        row = collectionsTable_->selectedItems().first()->row();
    if (row < 0 || row >= visibleCollectionRows_.size())
        return std::nullopt;
    return collections_.at(visibleCollectionRows_.at(row));
}

void MongoWorkbenchPane::syncCollectionSelectors(const QString &preferredCollection) {
    const QString target = !preferredCollection.isEmpty() ? preferredCollection : currentCollection();
    QStringList names;
    for (const auto &c : std::as_const(collections_))
        names << c.name;
    if (!target.isEmpty() && !names.contains(target))
        names.prepend(target);

    syncingCollectionCombos_ = true;
    for (auto *combo : {docsCollectionSelect_, aggCollectionSelect_, idxCollectionSelect_}) {
        if (!combo)
            continue;
        const QSignalBlocker blocker(combo);
        combo->clear();
        for (const QString &n : std::as_const(names))
            combo->addItem(n, n);
        if (!target.isEmpty())
            combo->setCurrentText(target);
        else if (combo->count() > 0)
            combo->setCurrentIndex(0);
    }
    syncingCollectionCombos_ = false;
    updateControls();
}

void MongoWorkbenchPane::selectActiveCollection(const QString &collectionName) {
    const QString cleaned = collectionName.trimmed();
    if (cleaned.isEmpty())
        return;
    pendingCollection_ = cleaned;
    syncingCollectionCombos_ = true;
    for (auto *combo : {docsCollectionSelect_, aggCollectionSelect_, idxCollectionSelect_}) {
        if (!combo)
            continue;
        const QSignalBlocker blocker(combo);
        if (combo->findText(cleaned) < 0)
            combo->addItem(cleaned, cleaned);
        combo->setCurrentText(cleaned);
    }
    syncingCollectionCombos_ = false;
    updateControls();
}

void MongoWorkbenchPane::createCollection() {
    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("mongoCreateCollectionDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("新建集合")));
    dialog.resize(420, 170);

    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *nameInput = new TextInput(&dialog);
    nameInput->setObjectName(QStringLiteral("mongoNewCollectionNameInput"));
    nameInput->setPlaceholderText(QStringLiteral("输入集合名称，例如 orders"));
    form->addRow(quesail::trText(QStringLiteral("集合名称")), nameInput);
    layout->addLayout(form);

    auto *buttons = new FormButtons(&dialog);
    buttons->setStandardButtons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("创建")));
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString name = nameInput->text().trimmed();
        if (!quesail::isValidMongoCollectionName(name)) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("集合名称无效")),
                                   quesail::trText(QStringLiteral("请输入合法的 MongoDB 集合名称（不能包含 $ 或以 system. 开头）")));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString name = nameInput->text().trimmed();
    pendingCollection_ = name;
    enqueueTask(TaskKind::CollectionMutation, activeDatabase_,
                QJsonObject{{QStringLiteral("create"), name}}, name, true, true);
}

void MongoWorkbenchPane::renameSelectedCollection() {
    const auto entry = selectedCollectionEntry();
    if (!entry)
        return;
    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("mongoRenameCollectionDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("重命名集合 · %1")).arg(entry->name));
    dialog.resize(440, 180);

    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *nameInput = new TextInput(entry->name, &dialog);
    nameInput->setObjectName(QStringLiteral("mongoRenameCollectionInput"));
    form->addRow(quesail::trText(QStringLiteral("新集合名称")), nameInput);
    auto *dropTargetCheck = new CheckBox(QStringLiteral("若目标集合已存在则覆盖"), &dialog);
    form->addRow(QString(), dropTargetCheck);
    layout->addLayout(form);

    auto *buttons = new FormButtons(&dialog);
    buttons->setStandardButtons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("重命名")));
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString nextName = nameInput->text().trimmed();
        if (!quesail::isValidMongoCollectionName(nextName) || nextName == entry->name) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("集合名称无效")),
                                   quesail::trText(QStringLiteral("请输入不同于原名称的合法集合名称")));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString nextName = nameInput->text().trimmed();
    pendingCollection_ = nextName;
    const QString srcNs = activeDatabase_ + QLatin1Char('.') + entry->name;
    const QString dstNs = activeDatabase_ + QLatin1Char('.') + nextName;
    enqueueTask(TaskKind::CollectionMutation, QStringLiteral("admin"),
                QJsonObject{
                    {QStringLiteral("renameCollection"), srcNs},
                    {QStringLiteral("to"), dstNs},
                    {QStringLiteral("dropTarget"), dropTargetCheck->isChecked()}
                },
                nextName, true, true);
}

void MongoWorkbenchPane::clearSelectedCollection() {
    const auto entry = selectedCollectionEntry();
    if (!entry)
        return;
    if (MessageDialog::question(this, quesail::trText(QStringLiteral("清空集合")),
                                quesail::trText(QStringLiteral("确认清空集合 %1 中的全部文档？此操作不可恢复。")).arg(entry->name),
                                QMessageBox::Yes | QMessageBox::Cancel,
                                QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }
    enqueueTask(TaskKind::CollectionMutation, activeDatabase_,
                QJsonObject{
                    {QStringLiteral("delete"), entry->name},
                    {QStringLiteral("deletes"), QJsonArray{QJsonObject{{QStringLiteral("q"), QJsonObject{}}, {QStringLiteral("limit"), 0}}}}
                },
                entry->name, true, false);
}

void MongoWorkbenchPane::dropSelectedCollection() {
    const auto entry = selectedCollectionEntry();
    if (!entry)
        return;
    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("mongoDropCollectionDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("删除集合 · %1")).arg(entry->name));
    dialog.resize(440, 170);

    auto *layout = new QVBoxLayout(&dialog);
    auto *hint = new QLabel(quesail::trText(QStringLiteral("删除集合不可恢复。请输入完整集合名称 %1 以确认删除：")).arg(entry->name));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *confirmInput = new TextInput(&dialog);
    confirmInput->setObjectName(QStringLiteral("mongoDropCollectionConfirmInput"));
    layout->addWidget(confirmInput);

    auto *buttons = new FormButtons(&dialog);
    buttons->setStandardButtons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("删除")));
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (confirmInput->text().trimmed() != entry->name) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("确认失败")),
                                   quesail::trText(QStringLiteral("输入的集合名称与目标不一致")));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
        return;
    enqueueTask(TaskKind::CollectionMutation, activeDatabase_,
                QJsonObject{{QStringLiteral("drop"), entry->name}}, entry->name, true, true);
}

void MongoWorkbenchPane::showCollectionsContextMenu(const QPoint &pos) {
    if (const auto idx = collectionsTable_->indexAt(pos); idx.isValid()) {
        collectionsTable_->setCurrentCell(idx.row(), idx.column());
        collectionsTable_->selectRow(idx.row());
    }
    const auto entry = selectedCollectionEntry();
    const bool hasEntry = entry.has_value();
    const bool writable = !readOnly_ && hasEntry &&
        entry->type != QLatin1String("view") && !entry->name.startsWith(QLatin1String("system."));

    ContextMenu menu(this);
    menu.setObjectName(QStringLiteral("mongoCollectionsContextMenu"));
    if (hasEntry) {
        const QString coll = entry->name;
        addIconAction(menu, Icon::Search, QStringLiteral("浏览文档"), this, [this, coll] {
            selectActiveCollection(coll);
            tabs_->setCurrentIndex(kTabDocuments);
            tabLoadedMask_ |= (1 << kTabDocuments);
            runFindDocuments(0);
        });
        addIconAction(menu, Icon::Bi, QStringLiteral("聚合管道"), this, [this, coll] {
            selectActiveCollection(coll);
            tabs_->setCurrentIndex(kTabAggregation);
            tabLoadedMask_ |= (1 << kTabAggregation);
        });
        addIconAction(menu, Icon::Key, QStringLiteral("索引管理"), this, [this, coll] {
            selectActiveCollection(coll);
            tabs_->setCurrentIndex(kTabIndexes);
            tabLoadedMask_ |= (1 << kTabIndexes);
            loadIndexes();
        });
        addIconAction(menu, Icon::Sequence, QStringLiteral("数据生成"), this, [this, coll] {
            emit generateDataRequested(currentDatabase(), coll);
        });
        menu.addSeparator();
        addIconAction(menu, Icon::Add, QStringLiteral("新建集合"), this, &MongoWorkbenchPane::createCollection)
            ->setEnabled(!readOnly_);
        addIconAction(menu, Icon::Edit, QStringLiteral("重命名集合"), this, &MongoWorkbenchPane::renameSelectedCollection)
            ->setEnabled(writable);
        addIconAction(menu, Icon::Erase, QStringLiteral("清空集合"), this, &MongoWorkbenchPane::clearSelectedCollection)
            ->setEnabled(writable);
        addIconAction(menu, Icon::Remove, QStringLiteral("删除集合"), this, &MongoWorkbenchPane::dropSelectedCollection)
            ->setEnabled(!readOnly_ && !coll.startsWith(QLatin1String("system.")));
        menu.addSeparator();
        addIconAction(menu, Icon::Copy, QStringLiteral("复制集合名"), this, [this, coll] {
            if (auto *clip = QApplication::clipboard())
                clip->setText(coll);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制集合名：%1")).arg(coll));
        });
    } else {
        addIconAction(menu, Icon::Add, QStringLiteral("新建集合"), this, &MongoWorkbenchPane::createCollection)
            ->setEnabled(!readOnly_);
    }
    addIconAction(menu, Icon::Refresh, QStringLiteral("刷新"), this, &MongoWorkbenchPane::loadOverviewAndCollections);
    menu.exec(collectionsTable_->viewport()->mapToGlobal(pos));
}

void MongoWorkbenchPane::runFindDocuments(int skipOverride) {
    const QString coll = docsCollectionSelect_->currentText().trimmed();
    if (coll.isEmpty())
        return;
    if (skipOverride >= 0) {
        const QSignalBlocker blocker(docsSkipInput_);
        docsSkipInput_->setValue(skipOverride);
    }
    const int limit = qBound(1, docsLimitSelect_->currentData().toInt(), 500);
    const int skip = qMax(0, docsSkipInput_->value());

    QString err;
    const QJsonObject cmd = quesail::mongoFindCommand(
        coll,
        docsFilterInput_->text(),
        docsProjectionInput_->text(),
        docsSortInput_->text(),
        limit,
        skip,
        &err);
    if (cmd.isEmpty()) {
        statusLabel_->setText(err);
        MessageDialog::warning(this, quesail::trText(QStringLiteral("查询参数无效")), err);
        return;
    }
    enqueueTask(TaskKind::FindDocuments, activeDatabase_, cmd, coll);
}

void MongoWorkbenchPane::renderDocumentsViews(const quesail::QueryResult &rawResult) {
    currentDocs_.clear();
    for (const auto &row : rawResult.rows) {
        if (row.isEmpty())
            continue;
        const auto parsed = QJsonDocument::fromJson(row.first().toString().toUtf8());
        if (parsed.isObject())
            currentDocs_.append(parsed.object());
    }

    // 1. Table view via flattenMongoResultTable
    const quesail::QueryResult flat = quesail::flattenMongoResultTable(rawResult, 64);
    {
        const QSignalBlocker blocker(docsTable_);
        docsTable_->clear();
        docsTable_->setColumnCount(flat.columns.size());
        docsTable_->setHorizontalHeaderLabels(flat.columns);
        docsTable_->setRowCount(0);
        for (int r = 0; r < flat.rows.size(); ++r) {
            docsTable_->insertRow(r);
            const auto &row = flat.rows.at(r);
            for (int c = 0; c < flat.columns.size() && c < row.size(); ++c) {
                docsTable_->setItem(r, c, new QTableWidgetItem(row.at(c).toString()));
            }
        }
        if (!flat.rows.isEmpty())
            docsTable_->selectRow(0);
    }

    // 2. Tree view
    {
        const QSignalBlocker blocker(docsTree_);
        docsTree_->clear();
        for (int i = 0; i < currentDocs_.size(); ++i) {
            const QJsonObject &doc = currentDocs_.at(i);
            auto *top = new QTreeWidgetItem(docsTree_);
            const QString idPreview = doc.contains(QStringLiteral("_id"))
                ? compactJsonValueText(doc.value(QStringLiteral("_id")))
                : QStringLiteral("#%1").arg(i + 1);
            top->setText(0, QStringLiteral("[%1] %2").arg(i).arg(idPreview));
            top->setText(1, quesail::trText(QStringLiteral("{ %1 字段 }")).arg(doc.size()));
            top->setText(2, QStringLiteral("Document"));
            top->setData(0, Qt::UserRole, i);
            populateTreeChildren(top, doc, 0);
        }
        if (docsTree_->topLevelItemCount() > 0) {
            docsTree_->topLevelItem(0)->setExpanded(true);
            docsTree_->setCurrentItem(docsTree_->topLevelItem(0));
        }
    }

    // 3. JSON view
    docsJsonEditor_->setPlainText(
        quesail::formatMongoResultJson(rawResult, quesail::MongoJsonFormat::RelaxedIndented));

    const int skip = docsSkipInput_->value();
    const int start = currentDocs_.isEmpty() ? 0 : skip + 1;
    const int end = skip + int(currentDocs_.size());
    docsPageLabel_->setText(QStringLiteral("%1-%2").arg(start).arg(end));

    updateControls();
}

void MongoWorkbenchPane::setDocumentViewMode(int mode) {
    if (!docsViewStack_)
        return;
    const int bounded = qBound(0, mode, 2);
    docsViewStack_->setCurrentIndex(bounded);
    if (bounded == kViewTable)
        docsViewTableBtn_->setChecked(true);
    else if (bounded == kViewTree)
        docsViewTreeBtn_->setChecked(true);
    else
        docsViewJsonBtn_->setChecked(true);
}

int MongoWorkbenchPane::selectedDocumentRow() const {
    if (currentDocs_.isEmpty())
        return -1;
    if (docsViewStack_ && docsViewStack_->currentIndex() == kViewTree && docsTree_) {
        QTreeWidgetItem *cur = docsTree_->currentItem();
        while (cur && cur->parent())
            cur = cur->parent();
        if (cur) {
            bool ok = false;
            const int idx = cur->data(0, Qt::UserRole).toInt(&ok);
            if (ok && idx >= 0 && idx < currentDocs_.size())
                return idx;
        }
    }
    if (docsTable_) {
        int row = docsTable_->currentRow();
        if (row < 0 && !docsTable_->selectedItems().isEmpty())
            row = docsTable_->selectedItems().first()->row();
        if (row >= 0 && row < currentDocs_.size())
            return row;
    }
    return -1;
}

void MongoWorkbenchPane::createDocument() {
    const QString coll = currentCollection();
    if (coll.isEmpty())
        return;
    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("mongoCreateDocumentDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("新建文档 · %1")).arg(coll));
    dialog.resize(620, 440);

    auto *layout = new QVBoxLayout(&dialog);
    auto *editor = makeMongoJsonEditor(false, &dialog);
    editor->setObjectName(QStringLiteral("mongoCreateDocumentEditor"));
    editor->setPlainText(QStringLiteral("{\n  \"name\": \"example\"\n}"));
    layout->addWidget(editor, 1);

    auto *buttons = new FormButtons(&dialog);
    buttons->setStandardButtons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("插入文档")));
    layout->addWidget(buttons);

    QJsonObject cmd;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QString err;
        cmd = quesail::mongoInsertDocumentCommand(coll, editor->toPlainText(), &err);
        if (cmd.isEmpty()) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("文档 JSON 无效")), err);
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() == QDialog::Accepted)
        enqueueTask(TaskKind::DocumentMutation, activeDatabase_, cmd, coll, true, false);
}

void MongoWorkbenchPane::editSelectedDocument() {
    const QString coll = currentCollection();
    const int row = selectedDocumentRow();
    if (coll.isEmpty() || row < 0 || row >= currentDocs_.size())
        return;
    const QJsonObject &doc = currentDocs_.at(row);
    const QJsonValue idVal = doc.value(QStringLiteral("_id"));
    if (idVal.isUndefined() || idVal.isNull()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("无法编辑文档")),
                               quesail::trText(QStringLiteral("所选文档缺少 _id 字段（请检查 Projection 设置）")));
        return;
    }

    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("mongoEditDocumentDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("编辑文档 · %1")).arg(coll));
    dialog.resize(640, 480);

    auto *layout = new QVBoxLayout(&dialog);
    auto *editor = makeMongoJsonEditor(false, &dialog);
    editor->setObjectName(QStringLiteral("mongoEditDocumentEditor"));
    editor->setPlainText(QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Indented)));
    layout->addWidget(editor, 1);

    auto *buttons = new FormButtons(&dialog);
    buttons->setStandardButtons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("替换保存")));
    layout->addWidget(buttons);

    QJsonObject cmd;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QString err;
        cmd = quesail::mongoReplaceDocumentCommand(coll, idVal, editor->toPlainText(), &err);
        if (cmd.isEmpty()) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("文档 JSON 无效")), err);
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() == QDialog::Accepted)
        enqueueTask(TaskKind::DocumentMutation, activeDatabase_, cmd, coll, true, false);
}

void MongoWorkbenchPane::deleteSelectedDocument() {
    const QString coll = currentCollection();
    const int row = selectedDocumentRow();
    if (coll.isEmpty() || row < 0 || row >= currentDocs_.size())
        return;
    const QJsonValue idVal = currentDocs_.at(row).value(QStringLiteral("_id"));
    QString err;
    const QJsonObject cmd = quesail::mongoDeleteDocumentCommand(coll, idVal, &err);
    if (cmd.isEmpty()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("无法删除文档")), err);
        return;
    }
    if (MessageDialog::question(this, quesail::trText(QStringLiteral("删除文档")),
                                quesail::trText(QStringLiteral("确认从集合 %1 中删除 _id 为 %2 的文档？"))
                                    .arg(coll, compactJsonValueText(idVal)),
                                QMessageBox::Yes | QMessageBox::Cancel,
                                QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }
    enqueueTask(TaskKind::DocumentMutation, activeDatabase_, cmd, coll, true, false);
}

void MongoWorkbenchPane::importBulkDocuments() {
    const QString coll = currentCollection();
    if (coll.isEmpty())
        return;
    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("mongoBulkImportDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("批量导入文档 · %1")).arg(coll));
    dialog.resize(680, 480);

    auto *layout = new QVBoxLayout(&dialog);
    auto *topBar = new QHBoxLayout;
    compactToolbarRow(topBar, 0, 0, 0);
    auto *loadFileBtn = new Button(QStringLiteral("从文件读取"), QStringLiteral("mongoBulkLoadFileBtn"), Icon::Open);
    topBar->addWidget(new QLabel(quesail::trText(QStringLiteral("粘贴 JSON 数组或每行一个 JSON 对象（NDJSON）"))));
    topBar->addStretch(1);
    topBar->addWidget(loadFileBtn);
    layout->addLayout(topBar);

    auto *editor = makeMongoJsonEditor(false, &dialog);
    editor->setObjectName(QStringLiteral("mongoBulkImportEditor"));
    editor->setPlainText(QStringLiteral("[\n  {\"name\": \"doc1\"},\n  {\"name\": \"doc2\"}\n]"));
    layout->addWidget(editor, 1);

    connect(loadFileBtn, &QToolButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(
            &dialog, quesail::trText(QStringLiteral("选择 JSON / NDJSON 文件")),
            {}, QStringLiteral("JSON / NDJSON (*.json *.ndjson *.jsonl);;All Files (*)"));
        if (path.isEmpty())
            return;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("读取失败")), file.errorString());
            return;
        }
        constexpr qint64 kMaxImportBytes = 4 * 1024 * 1024;
        if (file.size() > kMaxImportBytes) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("文件过大")),
                                   quesail::trText(QStringLiteral("单次批量导入文件不能超过 4 MB")));
            return;
        }
        editor->setPlainText(QString::fromUtf8(file.read(kMaxImportBytes)));
    });

    auto *buttons = new FormButtons(&dialog);
    buttons->setStandardButtons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("开始导入")));
    layout->addWidget(buttons);

    QJsonArray docs;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        docs = QJsonArray{};
        const QString raw = editor->toPlainText().trimmed();
        if (raw.isEmpty()) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("导入失败")),
                                   quesail::trText(QStringLiteral("导入内容不能为空")));
            return;
        }
        QJsonParseError err{};
        const QJsonDocument parsed = QJsonDocument::fromJson(raw.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && parsed.isArray()) {
            const QJsonArray arr = parsed.array();
            for (const auto &v : arr) {
                if (!v.isObject()) {
                    MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("导入失败")),
                                           quesail::trText(QStringLiteral("JSON 数组中的每个元素都必须是 JSON 对象")));
                    return;
                }
                docs.append(v.toObject());
            }
        } else if (err.error == QJsonParseError::NoError && parsed.isObject()) {
            docs.append(parsed.object());
        } else {
            const QStringList lines = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (int i = 0; i < lines.size(); ++i) {
                const QString ln = lines.at(i).trimmed();
                if (ln.isEmpty())
                    continue;
                QJsonParseError lineErr{};
                const QJsonDocument lineDoc = QJsonDocument::fromJson(ln.toUtf8(), &lineErr);
                if (lineErr.error != QJsonParseError::NoError || !lineDoc.isObject()) {
                    MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("导入失败")),
                                           quesail::trText(QStringLiteral("第 %1 行不是合法 JSON 对象：%2"))
                                               .arg(i + 1)
                                               .arg(lineErr.errorString()));
                    return;
                }
                docs.append(lineDoc.object());
            }
        }
        if (docs.isEmpty()) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("导入失败")),
                                   quesail::trText(QStringLiteral("未解析到任何有效文档")));
            return;
        }
        if (docs.size() > 2000) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("数量超出上限")),
                                   quesail::trText(QStringLiteral("单次批量导入最多支持 2000 条文档")));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
        return;

    constexpr int kBatchSize = 500;
    for (int offset = 0; offset < docs.size(); offset += kBatchSize) {
        QJsonArray chunk;
        for (int i = offset; i < qMin(offset + kBatchSize, int(docs.size())); ++i)
            chunk.append(docs.at(i));
        const QJsonObject cmd = quesail::buildMongoInsertCommand(coll, chunk);
        if (!cmd.isEmpty())
            enqueueTask(TaskKind::DocumentMutation, activeDatabase_, cmd, coll, true, false);
    }
}

void MongoWorkbenchPane::exportVisibleDocumentsJson() {
    if (currentDocs_.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, quesail::trText(QStringLiteral("导出当前结果文档")),
        QStringLiteral("documents.json"),
        QStringLiteral("JSON (*.json);;NDJSON (*.ndjson)"));
    if (path.isEmpty())
        return;

    QByteArray out;
    if (path.endsWith(QLatin1String(".ndjson"), Qt::CaseInsensitive)) {
        for (const auto &doc : std::as_const(currentDocs_)) {
            out += QJsonDocument(doc).toJson(QJsonDocument::Compact);
            out += '\n';
        }
    } else {
        QJsonArray arr;
        for (const auto &doc : std::as_const(currentDocs_))
            arr.append(doc);
        out = QJsonDocument(arr).toJson(QJsonDocument::Indented);
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    file.write(out);
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出 %1 条文档至 %2")).arg(currentDocs_.size()).arg(path));
}

void MongoWorkbenchPane::showDocumentsContextMenu(const QPoint &pos) {
    if (sender() == docsTable_) {
        if (const auto idx = docsTable_->indexAt(pos); idx.isValid()) {
            docsTable_->setCurrentCell(idx.row(), idx.column());
            docsTable_->selectRow(idx.row());
        }
    } else if (sender() == docsTree_) {
        if (auto *item = docsTree_->itemAt(pos))
            docsTree_->setCurrentItem(item);
    }

    const QString coll = currentCollection();
    const int row = selectedDocumentRow();
    const bool hasDoc = row >= 0 && row < currentDocs_.size();
    const bool writable = !readOnly_ && !coll.isEmpty() && !coll.startsWith(QLatin1String("system."));

    ContextMenu menu(this);
    menu.setObjectName(QStringLiteral("mongoDocsContextMenu"));
    if (hasDoc) {
        const QJsonObject doc = currentDocs_.at(row);
        addIconAction(menu, Icon::Edit, QStringLiteral("编辑文档"), this, &MongoWorkbenchPane::editSelectedDocument)
            ->setEnabled(writable);
        addIconAction(menu, Icon::Copy, QStringLiteral("复制 _id"), this, [this, doc] {
            const QString idText = compactJsonValueText(doc.value(QStringLiteral("_id")));
            if (auto *clip = QApplication::clipboard())
                clip->setText(idText);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制 _id：%1")).arg(idText));
        });
        addIconAction(menu, Icon::Copy, QStringLiteral("复制 JSON"), this, [this, doc] {
            if (auto *clip = QApplication::clipboard())
                clip->setText(QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Indented)));
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制文档 JSON")));
        });
        addIconAction(menu, Icon::Query, QStringLiteral("复制为 insertOne"), this, [this, coll, doc] {
            const QString snippet = quesail::formatMongoDocumentAsInsertOneSnippet(coll, doc, false);
            if (auto *clip = QApplication::clipboard())
                clip->setText(snippet);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制 insertOne 语句")));
        });
        addIconAction(menu, Icon::Remove, QStringLiteral("删除文档"), this, &MongoWorkbenchPane::deleteSelectedDocument)
            ->setEnabled(writable);
        menu.addSeparator();
    }
    addIconAction(menu, Icon::Sequence, QStringLiteral("数据生成"), this, [this, coll] {
        emit generateDataRequested(currentDatabase(), coll);
    })->setEnabled(!coll.isEmpty());
    addIconAction(menu, Icon::Add, QStringLiteral("新建文档"), this, &MongoWorkbenchPane::createDocument)
        ->setEnabled(writable);
    addIconAction(menu, Icon::Export, QStringLiteral("导出 JSON"), this, &MongoWorkbenchPane::exportVisibleDocumentsJson)
        ->setEnabled(!currentDocs_.isEmpty());
    addIconAction(menu, Icon::Refresh, QStringLiteral("刷新"), this, [this] { runFindDocuments(); });

    QWidget *viewport = (sender() == docsTree_) ? docsTree_->viewport() : docsTable_->viewport();
    menu.exec(viewport->mapToGlobal(pos));
}

void MongoWorkbenchPane::addAggregationStagePreset(const QString &stageOp) {
    const QString op = stageOp.trimmed().isEmpty() ? QStringLiteral("$match") : stageOp.trimmed();
    aggStages_.append({op, stageTemplateJson(op), true});
    renderAggregationStageList(aggStages_.size() - 1);
}

void MongoWorkbenchPane::renderAggregationStageList(int selectRow) {
    const int targetRow = (selectRow >= 0) ? selectRow : aggStageList_->currentRow();
    {
        const QSignalBlocker blocker(aggStageList_);
        aggStageList_->clear();
        for (int i = 0; i < aggStages_.size(); ++i) {
            const auto &st = aggStages_.at(i);
            auto *item = new QListWidgetItem(QStringLiteral("%1. %2").arg(i + 1).arg(st.op));
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(st.enabled ? Qt::Checked : Qt::Unchecked);
            aggStageList_->addItem(item);
        }
    }
    if (aggStageList_->count() > 0) {
        const int clamped = qBound(0, targetRow < 0 ? 0 : targetRow, aggStageList_->count() - 1);
        aggStageList_->setCurrentRow(clamped);
        updatingAggEditor_ = true;
        aggStageEditor_->setPlainText(aggStages_.at(clamped).jsonText);
        updatingAggEditor_ = false;
    } else {
        updatingAggEditor_ = true;
        aggStageEditor_->clear();
        updatingAggEditor_ = false;
    }
    updateAggregationPreview();
    updateControls();
}

QJsonArray MongoWorkbenchPane::buildAggregationPipeline(bool enabledOnly, QString *error) const {
    if (error)
        error->clear();
    QJsonArray pipeline;
    for (int i = 0; i < aggStages_.size(); ++i) {
        const auto &st = aggStages_.at(i);
        if (enabledOnly && !st.enabled)
            continue;
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(st.jsonText.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject() || doc.object().isEmpty()) {
            if (error) {
                *error = quesail::trText(QStringLiteral("第 %1 个阶段（%2）JSON 格式无效"))
                             .arg(i + 1)
                             .arg(st.op);
            }
            return {};
        }
        pipeline.append(doc.object());
    }
    return pipeline;
}

void MongoWorkbenchPane::updateAggregationPreview() {
    QString err;
    const QJsonArray pipeline = buildAggregationPipeline(true, &err);
    if (!err.isEmpty()) {
        aggPipelineStatusLabel_->setText(err);
        return;
    }
    aggPipelineStatusLabel_->setText(quesail::trText(QStringLiteral("已启用 %1 个阶段")).arg(pipeline.size()));
    aggPipelinePreview_->setPlainText(QString::fromUtf8(QJsonDocument(pipeline).toJson(QJsonDocument::Indented)));
}

void MongoWorkbenchPane::moveAggregationStage(int delta) {
    const int row = aggStageList_->currentRow();
    const int next = row + delta;
    if (row < 0 || next < 0 || next >= aggStages_.size())
        return;
    aggStages_.swapItemsAt(row, next);
    renderAggregationStageList(next);
}

void MongoWorkbenchPane::deleteAggregationStage() {
    const int row = aggStageList_->currentRow();
    if (row < 0 || row >= aggStages_.size())
        return;
    aggStages_.removeAt(row);
    renderAggregationStageList(qMin(row, int(aggStages_.size()) - 1));
}

void MongoWorkbenchPane::runAggregationPipeline(bool explain) {
    const QString coll = aggCollectionSelect_->currentText().trimmed();
    if (coll.isEmpty())
        return;
    QString err;
    const QJsonArray stages = buildAggregationPipeline(true, &err);
    if (!err.isEmpty()) {
        aggPipelineStatusLabel_->setText(err);
        MessageDialog::warning(this, quesail::trText(QStringLiteral("聚合管道无效")), err);
        return;
    }
    const QJsonObject cmd = quesail::mongoAggregateCommand(coll, stages, explain, 500, &err);
    if (cmd.isEmpty()) {
        aggPipelineStatusLabel_->setText(err);
        MessageDialog::warning(this, quesail::trText(QStringLiteral("聚合管道无效")), err);
        return;
    }
    enqueueTask(explain ? TaskKind::ExplainAggregation : TaskKind::RunAggregation,
                activeDatabase_, cmd, coll);
}

void MongoWorkbenchPane::openAggregationInQueryTab() {
    if (!openQueryDraft_)
        return;
    const QString coll = aggCollectionSelect_->currentText().trimmed();
    if (coll.isEmpty())
        return;
    QString err;
    const QJsonArray stages = buildAggregationPipeline(true, &err);
    if (!err.isEmpty()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("聚合管道无效")), err);
        return;
    }
    const QJsonObject cmd = quesail::mongoAggregateCommand(coll, stages, false, 500, &err);
    if (cmd.isEmpty()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("聚合管道无效")), err);
        return;
    }
    openQueryDraft_(QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Indented)), currentDatabase());
}

void MongoWorkbenchPane::loadIndexes() {
    const QString coll = idxCollectionSelect_->currentText().trimmed();
    if (coll.isEmpty())
        return;
    enqueueTask(TaskKind::ListIndexes, activeDatabase_,
                QJsonObject{{QStringLiteral("listIndexes"), coll}}, coll);
}

void MongoWorkbenchPane::renderIndexesTable() {
    const QString prev = selectedIndexEntry() ? selectedIndexEntry()->name : QString{};
    int restoreRow = -1;
    {
        const QSignalBlocker blocker(indexesTable_);
        indexesTable_->setRowCount(0);
        for (int i = 0; i < indexes_.size(); ++i) {
            const auto &e = indexes_.at(i);
            const int r = indexesTable_->rowCount();
            indexesTable_->insertRow(r);
            if (!prev.isEmpty() && e.name == prev)
                restoreRow = r;
            indexesTable_->setItem(r, 0, new QTableWidgetItem(e.name));
            indexesTable_->setItem(r, 1, new QTableWidgetItem(e.keysText));
            indexesTable_->setItem(r, 2, new QTableWidgetItem(e.unique ? QStringLiteral("true") : QStringLiteral("false")));
            indexesTable_->setItem(r, 3, new QTableWidgetItem(e.sparse ? QStringLiteral("true") : QStringLiteral("false")));
            indexesTable_->setItem(r, 4, new QTableWidgetItem(e.expireAfterSeconds >= 0 ? QString::number(e.expireAfterSeconds) : QStringLiteral("-")));
            indexesTable_->setItem(r, 5, new QTableWidgetItem(e.partialFilter));
        }
        if (restoreRow >= 0) {
            indexesTable_->setCurrentCell(restoreRow, 0);
            indexesTable_->selectRow(restoreRow);
        }
    }
    updateControls();
}

std::optional<MongoWorkbenchPane::IndexEntry> MongoWorkbenchPane::selectedIndexEntry() const {
    if (!indexesTable_)
        return std::nullopt;
    int row = indexesTable_->currentRow();
    if (row < 0 && !indexesTable_->selectedItems().isEmpty())
        row = indexesTable_->selectedItems().first()->row();
    if (row < 0 || row >= indexes_.size())
        return std::nullopt;
    return indexes_.at(row);
}

void MongoWorkbenchPane::createIndex() {
    const QString coll = idxCollectionSelect_->currentText().trimmed();
    if (coll.isEmpty())
        return;

    Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("mongoCreateIndexDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("新建索引 · %1")).arg(coll));
    dialog.resize(480, 310);

    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;

    auto *keysInput = new TextInput(QStringLiteral("{\"field\": 1}"), &dialog);
    keysInput->setObjectName(QStringLiteral("mongoIdxKeysInput"));
    form->addRow(quesail::trText(QStringLiteral("索引键 JSON")), keysInput);

    auto *nameInput = new TextInput(&dialog);
    nameInput->setObjectName(QStringLiteral("mongoIdxNameInput"));
    nameInput->setPlaceholderText(QStringLiteral("可选，留空自动生成"));
    form->addRow(quesail::trText(QStringLiteral("索引名称")), nameInput);

    auto *uniqueCheck = new CheckBox(QStringLiteral("唯一索引 (unique)"), &dialog);
    uniqueCheck->setObjectName(QStringLiteral("mongoIdxUniqueCheck"));
    form->addRow(QString(), uniqueCheck);

    auto *sparseCheck = new CheckBox(QStringLiteral("稀疏索引 (sparse)"), &dialog);
    sparseCheck->setObjectName(QStringLiteral("mongoIdxSparseCheck"));
    form->addRow(QString(), sparseCheck);

    auto *ttlInput = new NumberInput(&dialog);
    ttlInput->setObjectName(QStringLiteral("mongoIdxTtlInput"));
    ttlInput->setRange(-1, 2147483647);
    ttlInput->setValue(-1);
    ttlInput->setSpecialValueText(quesail::trText(QStringLiteral("不启用 TTL")));
    form->addRow(quesail::trText(QStringLiteral("TTL 过期秒数")), ttlInput);

    auto *partialInput = new TextInput(&dialog);
    partialInput->setObjectName(QStringLiteral("mongoIdxPartialFilterInput"));
    partialInput->setPlaceholderText(QStringLiteral("可选 partialFilterExpression JSON"));
    form->addRow(quesail::trText(QStringLiteral("部分过滤条件")), partialInput);

    layout->addLayout(form);

    auto *buttons = new FormButtons(&dialog);
    buttons->setStandardButtons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("创建索引")));
    layout->addWidget(buttons);

    QJsonObject cmd;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QString err;
        cmd = quesail::mongoCreateIndexCommand(
            coll,
            keysInput->text(),
            nameInput->text(),
            uniqueCheck->isChecked(),
            sparseCheck->isChecked(),
            ttlInput->value(),
            partialInput->text(),
            &err);
        if (cmd.isEmpty()) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("索引配置无效")), err);
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() == QDialog::Accepted)
        enqueueTask(TaskKind::IndexMutation, activeDatabase_, cmd, coll, true, true);
}

void MongoWorkbenchPane::dropSelectedIndex() {
    const QString coll = idxCollectionSelect_->currentText().trimmed();
    const auto entry = selectedIndexEntry();
    if (coll.isEmpty() || !entry)
        return;

    QString err;
    const QJsonObject cmd = quesail::mongoDropIndexCommand(coll, entry->name, &err);
    if (cmd.isEmpty()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("无法删除索引")), err);
        return;
    }
    if (MessageDialog::question(this, quesail::trText(QStringLiteral("删除索引")),
                                quesail::trText(QStringLiteral("确认从集合 %1 中删除索引 %2？")).arg(coll, entry->name),
                                QMessageBox::Yes | QMessageBox::Cancel,
                                QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }
    enqueueTask(TaskKind::IndexMutation, activeDatabase_, cmd, coll, true, true);
}

void MongoWorkbenchPane::explainCurrentFilter() {
    const QString coll = idxCollectionSelect_->currentText().trimmed();
    if (coll.isEmpty())
        return;
    const QString filterText = idxExplainFilterInput_->text().trimmed().isEmpty()
        ? (docsFilterInput_ ? docsFilterInput_->text() : QStringLiteral("{}"))
        : idxExplainFilterInput_->text();
    const QString sortText = docsSortInput_ ? docsSortInput_->text() : QString{};

    QString err;
    const QJsonObject findCmd = quesail::mongoFindCommand(coll, filterText, {}, sortText, 50, 0, &err);
    if (findCmd.isEmpty()) {
        idxExplainSummaryLabel_->setText(err);
        MessageDialog::warning(this, quesail::trText(QStringLiteral("筛选条件无效")), err);
        return;
    }
    const QJsonObject explainCmd = quesail::mongoExplainCommand(
        QString::fromUtf8(QJsonDocument(findCmd).toJson(QJsonDocument::Compact)),
        QStringLiteral("executionStats"),
        &err);
    if (explainCmd.isEmpty()) {
        idxExplainSummaryLabel_->setText(err);
        return;
    }
    enqueueTask(TaskKind::ExplainFilter, activeDatabase_, explainCmd, coll);
}

void MongoWorkbenchPane::showIndexesContextMenu(const QPoint &pos) {
    if (const auto idx = indexesTable_->indexAt(pos); idx.isValid()) {
        indexesTable_->setCurrentCell(idx.row(), idx.column());
        indexesTable_->selectRow(idx.row());
    }
    const QString coll = idxCollectionSelect_->currentText().trimmed();
    const auto entry = selectedIndexEntry();
    const bool hasEntry = entry.has_value();
    const bool writable = !readOnly_ && !coll.isEmpty() && !coll.startsWith(QLatin1String("system."));

    ContextMenu menu(this);
    menu.setObjectName(QStringLiteral("mongoIndexesContextMenu"));
    if (hasEntry) {
        const QString idxName = entry->name;
        const QString keysText = entry->keysText;
        addIconAction(menu, Icon::Copy, QStringLiteral("复制索引名"), this, [this, idxName] {
            if (auto *clip = QApplication::clipboard())
                clip->setText(idxName);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制索引名：%1")).arg(idxName));
        });
        addIconAction(menu, Icon::Copy, QStringLiteral("复制键定义"), this, [this, keysText] {
            if (auto *clip = QApplication::clipboard())
                clip->setText(keysText);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制索引键定义")));
        });
        addIconAction(menu, Icon::Remove, QStringLiteral("删除索引"), this, &MongoWorkbenchPane::dropSelectedIndex)
            ->setEnabled(writable && idxName != QLatin1String("_id_"));
        menu.addSeparator();
    }
    addIconAction(menu, Icon::Add, QStringLiteral("新建索引"), this, &MongoWorkbenchPane::createIndex)
        ->setEnabled(writable);
    addIconAction(menu, Icon::Bi, QStringLiteral("解释当前筛选查询"), this, &MongoWorkbenchPane::explainCurrentFilter)
        ->setEnabled(!coll.isEmpty());
    addIconAction(menu, Icon::Refresh, QStringLiteral("刷新索引"), this, &MongoWorkbenchPane::loadIndexes)
        ->setEnabled(!coll.isEmpty());
    menu.exec(indexesTable_->viewport()->mapToGlobal(pos));
}

void MongoWorkbenchPane::openSection(const QString &section,
                                     const QString &databaseName,
                                     const QString &collectionName) {
    if (!databaseName.trimmed().isEmpty() && databaseName.trimmed() != activeDatabase_)
        switchDatabase(databaseName.trimmed(), false);

    int targetTab = kTabCollections;
    if (section == QLatin1String("documents"))
        targetTab = kTabDocuments;
    else if (section == QLatin1String("aggregation"))
        targetTab = kTabAggregation;
    else if (section == QLatin1String("indexes"))
        targetTab = kTabIndexes;

    if (!collectionName.trimmed().isEmpty())
        selectActiveCollection(collectionName.trimmed());

    tabLoadedMask_ |= (1 << targetTab);
    tabs_->setCurrentIndex(targetTab);

    loadDatabases();
    if (collections_.isEmpty()) {
        loadOverviewAndCollections();
        tabLoadedMask_ |= (1 << kTabCollections);
    }

    switch (targetTab) {
    case kTabCollections:
        break;
    case kTabDocuments:
        if (!currentCollection().isEmpty())
            runFindDocuments(0);
        break;
    case kTabAggregation:
        break;
    case kTabIndexes:
        if (!currentCollection().isEmpty())
            loadIndexes();
        break;
    default:
        break;
    }
}

QJsonObject MongoWorkbenchPane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("mongoWorkbench")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("database"), currentDatabase()},
        {QStringLiteral("activeTab"), tabs_ ? tabs_->currentIndex() : 0},
        {QStringLiteral("selectedCollection"), currentCollection()}
    };
}

void MongoWorkbenchPane::restoreView(const QJsonObject &state) {
    const QString db = state.value(QStringLiteral("database")).toString();
    const QString coll = state.value(QStringLiteral("selectedCollection")).toString();
    const int tab = qBound(0, state.value(QStringLiteral("activeTab")).toInt(0), tabs_->count() - 1);
    const QStringList sections{
        QStringLiteral("collections"),
        QStringLiteral("documents"),
        QStringLiteral("aggregation"),
        QStringLiteral("indexes")
    };
    openSection(sections.value(tab), db, coll);
}

void MongoWorkbenchPane::disconnect() {
    ++requestGeneration_;
    queue_.clear();
    activeTask_.reset();
    if (service_) {
        for (const QString &db : std::as_const(openedDatabases_))
            service_->disconnectSession(profileId, db, sessionId_);
    }
    openedDatabases_.clear();
    updateControls();
}
