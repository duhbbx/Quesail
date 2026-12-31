#include "quesail/sqlserver_view_rename.hpp"
#include "quesail/i18n.hpp"
#include <algorithm>
#include "object_dialogs.hpp"
#include "drop_impact_panel.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "database_action_form.hpp"
#include "result_grid.hpp"
#include <QSet>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>

namespace quesail::ui {
using Icon = QuickActionIcon;
namespace {
QString dependencyObjectKey(const CatalogDependencyObject& object) {
    return object.kind.toCaseFolded() + QChar(0x1f) + object.database.toCaseFolded() +
           QChar(0x1f) + object.schema.toCaseFolded() + QChar(0x1f) +
           object.object.toCaseFolded() + QChar(0x1f) + object.container.toCaseFolded();
}
QString objectTypeLabel(const CatalogDependencyObject& object) {
    return quesail::trText(catalogObjectTypeName(object.kind));
}

QString translatePropertyValue(const QString& key, const QString& raw) {
    if (key == QStringLiteral("对象类型")) return quesail::trText(raw);
    if (key == QStringLiteral("摘要说明")) return quesail::trText(raw);
    static const QSet<QString> textValueKeys{
        QStringLiteral("名称"), QStringLiteral("数据库"), QStringLiteral("schema"),
        QStringLiteral("schema_name"), QStringLiteral("datname"), QStringLiteral("nspname"),
        QStringLiteral("name"), QStringLiteral("username"), QStringLiteral("注释"),
        QStringLiteral("备注"), QStringLiteral("说明"), QStringLiteral("默认值")};
    if (textValueKeys.contains(key.toLower())) return raw;
    static const QSet<QString> enumValues{
        QStringLiteral("是"), QStringLiteral("否"), QStringLiteral("已启用"),
        QStringLiteral("已禁用"), QStringLiteral("有效"), QStringLiteral("无效"),
        QStringLiteral("可用"), QStringLiteral("不可用"), QStringLiteral("未知"),
        QStringLiteral("默认")};
    return enumValues.contains(raw) ? quesail::trText(raw) : raw;
}

QString translateSummaryDetail(const QString& raw) {
    if (raw == QStringLiteral("表类型 (TVP)")) return quesail::trText(QStringLiteral("表类型 (TVP)"));
    if (raw == QStringLiteral("用户自定义类型")) return quesail::trText(QStringLiteral("用户自定义类型"));
    if (raw == QStringLiteral("已禁用")) return quesail::trText(QStringLiteral("已禁用"));
    if (raw == QStringLiteral("已启用")) return quesail::trText(QStringLiteral("已启用"));
    if (raw == QStringLiteral("枚举")) return quesail::trText(QStringLiteral("枚举"));
    if (raw == QStringLiteral("范围")) return quesail::trText(QStringLiteral("范围"));
    if (raw == QStringLiteral("多范围")) return quesail::trText(QStringLiteral("多范围"));
    if (raw == QStringLiteral("复合类型")) return quesail::trText(QStringLiteral("复合类型"));
    return quesail::trText(raw);
}
} // namespace

ObjectDetailsDialog::ObjectDetailsDialog(const ConnectionProfile& profile, const CatalogNode& node,
                                         QWidget* parent, const QString& initialSection)
    : Dialog(parent), namespaceDetails_(node.kind == "schema" || node.kind == "database"),
      objectName_(node.name.isEmpty() ? node.object : node.name) {
    const auto& name = objectName_;
    initialSection_ = initialSection;
    focus_.kind = node.kind;
    focus_.database = node.database;
    focus_.schema = node.schema;
    focus_.object = node.object.isEmpty() ? node.name : node.object;
    if (node.kind == "trigger") focus_.container = node.key;
    if (profile.driver == DatabaseKind::SQLite || usesRemoteSqliteDialect(profile.driver)) {
        if (focus_.schema.isEmpty()) focus_.schema = QStringLiteral("main");
        if (focus_.database.isEmpty() ||
            focus_.database.compare(profile.database, Qt::CaseInsensitive) == 0)
            focus_.database = focus_.schema;
    }
    setObjectName("objectPropertiesDialog");
    setWindowTitle(quesail::trText(QStringLiteral("%1 · 属性")).arg(name));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(namespaceDetails_ ? QSize(670, 410) : QSize(820, 560));

    QVBoxLayout* layout;
    if (namespaceDetails_) {
        layout = databaseActionForm::layout(*this, node.kind == "database" ? "数据库属性" : "Schema 属性", name);
    } else {
        layout = databaseActionForm::layout(*this, name, quesail::trText(catalogObjectTypeName(node.kind)), "database");
        sections_ = new QTabWidget(this);
        sections_->setObjectName("objectPropertiesTabs");
        layout->addWidget(sections_, 1);
    }
    auto* grid = new ObjectGrid(sections_ ? static_cast<QWidget*>(sections_) : this);
    propertiesGrid_ = grid;
    grid->setObjectName("objectPropertiesGrid");
    properties_ = new QStandardItemModel(grid);
    properties_->setHorizontalHeaderLabels({"属性", "值"});
    grid->setModel(properties_);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* propHeader = grid->horizontalHeader();
    propHeader->setSectionResizeMode(0, QHeaderView::Interactive);
    propHeader->setSectionResizeMode(1, QHeaderView::Interactive);
    propHeader->setStretchLastSection(true);
    propHeader->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    propHeader->setMinimumSectionSize(80);
    grid->verticalHeader()->hide();
    grid->setAlternatingRowColors(true);
    grid->setShowGrid(false);
    grid->verticalHeader()->setMinimumSectionSize(30);
    if (!namespaceDetails_) properties_->appendRow({new QStandardItem(quesail::trText(QStringLiteral("名称"))), new QStandardItem(name)});
    properties_->appendRow({new QStandardItem(quesail::trText(QStringLiteral("对象类型"))), new QStandardItem(quesail::trText(catalogObjectTypeName(node.kind)))});
    autoFitGridColumns(propertiesGrid_, kDefaultMaxGridColumnWidth, 96, 200);
    if (sections_) {
        propertiesPage_ = grid;
        sections_->addTab(grid, "属性");
    } else {
        grid->verticalHeader()->setMinimumSectionSize(32);
        grid->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        grid->setWordWrap(true);
        databaseActionForm::panel(layout, "databaseActionPanel", 1)->addWidget(grid, 1);
    }

    sql_ = new SqlReadOnlyView;
    sql_->setObjectName("objectPropertiesSql");
    sql_->setDatabaseKind(profile.driver);
    sql_->setPlaceholderText(quesail::trText(QStringLiteral("正在读取对象定义…")));
    if (namespaceDetails_) {
        sql_->hide();
        sql_->setParent(this);
    } else if (profile.driver == DatabaseKind::MongoDb) {
        sql_->setFormattingEnabled(false);
        auto* panel = sql_->withActions();
        if (auto* format = panel->findChild<QToolButton*>("formatSqlPreview")) format->hide();
        if (auto* copy = panel->findChild<QToolButton*>("copySqlPreview")) copy->setText("复制 JSON");
        definitionPage_ = panel;
        sections_->addTab(panel, "目录 JSON");
    } else {
        definitionPage_ = sql_->withActions();
        sections_->addTab(definitionPage_, "SQL 定义");
    }

    if (!namespaceDetails_ && supportsObjectDependencies(profile.driver, node.kind))
        buildDependencyTabs();

    status_ = databaseActionForm::message("正在读取服务器目录…");
    status_->setObjectName("objectPropertiesStatus");
    status_->setMaximumHeight(90);
    layout->addWidget(status_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    if (auto* close = buttons->button(QDialogButtonBox::Close)) {
        close->setText("关闭");
        close->setProperty("primary", true);
        close->setDefault(true);
    }
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    if (sections_)
        connect(sections_, &QTabWidget::currentChanged, this, [this] { ensureDependencyTab(); });
    if (!initialSection_.isEmpty()) showSection(initialSection_);
}

void ObjectDetailsDialog::showDetails(const CatalogObjectDetails& details) {
    if (!details.properties.isEmpty()) {
        properties_->removeRows(0, properties_->rowCount());
        static const QHash<QString, QString> labels{
            {"default_character_set_name", "默认字符集"}, {"default_collation_name", "默认排序规则"},
            {"owner", "所有者"}, {"encoding", "编码"}, {"datcollate", "排序规则"},
            {"datctype", "字符分类"}, {"datconnlimit", "连接数上限"}, {"state_desc", "状态"},
            {"collation_name", "排序规则"}, {"recovery_model_desc", "恢复模式"},
            {"compatibility_level", "兼容级别"}, {"is_read_only", "只读"},
            {"user_id", "用户 ID"}, {"created", "创建时间"}, {"schema_name", "Schema"},
            {"nspname", "Schema"}, {"datname", "数据库"}, {"username", "用户名"}, {"name", "名称"}};
        static const QSet<QString> identityKeys{"名称", "数据库", "schema", "schema_name", "datname", "nspname", "name", "username"};
        for (const auto& property : details.properties) {
            const bool isSummary = (property.first == QStringLiteral("摘要说明"));
            if (!namespaceDetails_) {
                const QString keyText = quesail::trText(property.first);
                const QString valueText = isSummary
                    ? translateSummaryDetail(property.second)
                    : translatePropertyValue(property.first, property.second);
                properties_->appendRow({new QStandardItem(keyText), new QStandardItem(valueText)});
                continue;
            }
            const auto key = property.first.toLower();
            if (identityKeys.contains(key) && (property.second == objectName_ || property.second == "—")) continue;
            auto* label = new QStandardItem(quesail::trText(labels.value(key, property.first)));
            label->setToolTip(property.first);
            const QString valueText = isSummary
                ? translateSummaryDetail(property.second)
                : translatePropertyValue(property.first, property.second);
            auto* value = new QStandardItem(valueText);
            value->setToolTip(valueText);
            properties_->appendRow({label, value});
        }
        autoFitGridColumns(propertiesGrid_, kDefaultMaxGridColumnWidth, 96, 200);
    }
    sql_->setSourceSql(details.sql);
    sql_->setPlaceholderText(quesail::trText(QStringLiteral("服务器目录未提供此对象的独立 SQL 定义")));
    const auto notice = details.cancelled ? quesail::trText(QStringLiteral("读取已取消")) :
        !details.error.isEmpty() ? translateErrorText(details.error) : translateErrorText(details.warning);
    status_->setText(notice.left(1200));
    status_->setToolTip(notice);
    status_->setVisible(!notice.isEmpty());
    detailsLoaded_ = true;
    ensureDependencyTab();
}

void ObjectDetailsDialog::buildDependencyTabs() {
    const auto makeListPage = [this](const QString& hintText, const QString& listName,
                                     const QString& refreshName, const QString& fullName,
                                     bool dependents, QTreeWidget*& list, QLabel*& status,
                                     Button*& refresh, Button*& full) {
        auto* page = new QWidget(sections_);
        auto* layout = new QVBoxLayout(page);
        auto* hint = new QLabel(hintText, page);
        hint->setObjectName("objectDependenciesHint");
        hint->setTextFormat(Qt::PlainText);
        hint->setWordWrap(true);
        layout->addWidget(hint);
        auto* actions = new QHBoxLayout;
        actions->setContentsMargins(0, 0, 0, 0);
        refresh = new Button("刷新", refreshName, Icon::Refresh, page);
        full = new Button("加载完整依赖图", fullName, Icon::Network, page);
        actions->addWidget(refresh);
        actions->addWidget(full);
        actions->addStretch(1);
        layout->addLayout(actions);
        list = new QTreeWidget(page);
        list->setObjectName(listName);
        list->setHeaderLabels({"对象", "类型", "位置"});
        list->setRootIsDecorated(false);
        list->setAlternatingRowColors(true);
        list->setUniformRowHeights(true);
        list->setSelectionMode(QAbstractItemView::SingleSelection);
        list->setEditTriggers(QAbstractItemView::NoEditTriggers);
        list->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        list->header()->setStretchLastSection(true);
        layout->addWidget(list, 1);
        status = new QLabel(QStringLiteral("打开此标签页后读取依赖关系。"), page);
        status->setObjectName(dependents ? "objectDependentsStatus" : "objectDependenciesStatus");
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        status->setMaximumHeight(72);
        layout->addWidget(status);
        connect(refresh, &QToolButton::clicked, this, [this] { startDependencyRequest(false); });
        connect(full, &QToolButton::clicked, this, [this] { startDependencyRequest(true); });
        connect(list, &QTreeWidget::itemDoubleClicked, this,
                [this, list](QTreeWidgetItem*, int) { openSelectedDependency(list); });
        return page;
    };
    dependenciesPage_ = makeListPage(
        QStringLiteral("箭头从当前对象指向它引用的对象。双击依赖对象可打开其属性。"),
        "objectDependenciesList", "dependenciesRefresh", "dependenciesFullGraph", false,
        dependenciesList_, dependenciesStatus_, dependenciesRefresh_, dependenciesFullGraph_);
    sections_->addTab(dependenciesPage_, "依赖关系");
    dependentsPage_ = makeListPage(
        QStringLiteral("这些对象引用了当前对象。双击对象可打开其属性。"),
        "objectDependentsList", "dependentsRefresh", "dependentsFullGraph", true,
        dependentsList_, dependentsStatus_, dependentsRefresh_, dependentsFullGraph_);
    sections_->addTab(dependentsPage_, "被依赖关系");

    graphPage_ = new QWidget(sections_);
    auto* graphLayout = new QVBoxLayout(graphPage_);
    auto* graphHint = new QLabel(QStringLiteral(
        "有向图：箭头指向被依赖的对象。滚轮缩放，拖动平移，双击对象打开属性。"), graphPage_);
    graphHint->setTextFormat(Qt::PlainText);
    graphHint->setWordWrap(true);
    graphLayout->addWidget(graphHint);
    auto* graphActions = new QHBoxLayout;
    graphActions->setContentsMargins(0, 0, 0, 0);
    graphLocal_ = new Button("局部图", "dependencyGraphLocal", Icon::Link, graphPage_);
    graphFull_ = new Button("加载完整依赖图", "dependencyGraphFull", Icon::Network, graphPage_);
    graphFit_ = new Button("适应窗口", "dependencyGraphFit", Icon::Search, graphPage_);
    graphZoomOut_ = new Button("缩小", "dependencyGraphZoomOut", Icon::Minus, graphPage_);
    graphZoomReset_ = new Button("100%", "dependencyGraphZoomReset", graphPage_);
    graphZoomReset_->setToolTip(quesail::trText(QStringLiteral("重置缩放")));
    graphZoomReset_->setProperty("i18nSkip", true);
    graphZoomIn_ = new Button("放大", "dependencyGraphZoomIn", Icon::Add, graphPage_);
    graphActions->addWidget(graphLocal_);
    graphActions->addWidget(graphFull_);
    graphActions->addWidget(graphFit_);
    graphActions->addWidget(graphZoomOut_);
    graphActions->addWidget(graphZoomReset_);
    graphActions->addWidget(graphZoomIn_);
    graphActions->addStretch(1);
    graphLayout->addLayout(graphActions);
    graph_ = new DependencyGraphView(graphPage_);
    graph_->setEmptyText(QStringLiteral("加载依赖关系后在此显示有向图"));
    graph_->activated = [this](const CatalogDependencyObject& object) {
        if (openDependency) openDependency(object);
    };
    connect(graph_, &DependencyGraphView::zoomChanged, this, [this](qreal scale) {
        if (graphZoomReset_)
            graphZoomReset_->setText(QStringLiteral("%1%").arg(qRound(scale * 100.0)));
    });
    graphLayout->addWidget(graph_, 1);
    graphStatus_ = new QLabel(QStringLiteral("局部图只显示当前对象的一层依赖关系。"), graphPage_);
    graphStatus_->setObjectName("dependencyGraphStatus");
    graphStatus_->setTextFormat(Qt::PlainText);
    graphStatus_->setWordWrap(true);
    graphStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    graphStatus_->setMaximumHeight(72);
    graphLayout->addWidget(graphStatus_);
    sections_->addTab(graphPage_, "依赖图");
    connect(graphLocal_, &QToolButton::clicked, this, [this] {
        if (!localLoaded_) {
            startDependencyRequest(false);
            return;
        }
        showLocalGraph();
        graphStatus_->setText(quesail::trText(QStringLiteral("局部图：当前对象及其直接依赖和被依赖对象。")));
    });
    connect(graphFull_, &QToolButton::clicked, this, [this] { startDependencyRequest(true); });
    connect(graphFit_, &QToolButton::clicked, this, [this] { if (graph_) graph_->fit(); });
    connect(graphZoomOut_, &QToolButton::clicked, this, [this] { if (graph_) graph_->zoomOut(); });
    connect(graphZoomReset_, &QToolButton::clicked, this, [this] { if (graph_) graph_->resetZoom(); });
    connect(graphZoomIn_, &QToolButton::clicked, this, [this] { if (graph_) graph_->zoomIn(); });
}

void ObjectDetailsDialog::showSection(const QString& section) {
    if (!sections_) return;
    QWidget* target = nullptr;
    if (section == "properties") target = propertiesPage_;
    else if (section == "definition") target = definitionPage_;
    else if (section == "dependencies") target = dependenciesPage_;
    else if (section == "dependents") target = dependentsPage_;
    else if (section == "graph") target = graphPage_;
    if (target) sections_->setCurrentWidget(target);
    ensureDependencyTab();
}

void ObjectDetailsDialog::ensureDependencyTab() {
    if (!sections_ || !detailsLoaded_) return;
    const auto* current = sections_->currentWidget();
    if (current != dependenciesPage_ && current != dependentsPage_ && current != graphPage_) return;
    if (!localLoaded_) {
        if (pendingDependencyRequest_.isEmpty()) startDependencyRequest(false);
        return;
    }
    if (current == graphPage_ && !fullLoaded_ && graph_->nodeCount() == 0) showLocalGraph();
}

void ObjectDetailsDialog::setDependencyBusy(bool busy, bool completeGraph) {
    for (auto* button : {dependenciesRefresh_, dependentsRefresh_, dependenciesFullGraph_,
                         dependentsFullGraph_, graphLocal_, graphFull_, graphFit_})
        if (button) button->setEnabled(!busy);
    if (!busy) return;
    const auto message = quesail::trText(completeGraph ? QStringLiteral("正在读取完整依赖图…")
                                                       : QStringLiteral("正在读取依赖关系…"));
    if (completeGraph && graphStatus_) graphStatus_->setText(message);
    else {
        if (dependenciesStatus_) dependenciesStatus_->setText(message);
        if (dependentsStatus_) dependentsStatus_->setText(message);
    }
}

void ObjectDetailsDialog::startDependencyRequest(bool completeGraph) {
    if (!pendingDependencyRequest_.isEmpty()) return;
    if (!requestDependencies) {
        const auto message = quesail::trText(QStringLiteral("当前连接不支持读取依赖关系。"));
        if (dependenciesStatus_) dependenciesStatus_->setText(message);
        if (dependentsStatus_) dependentsStatus_->setText(message);
        if (graphStatus_) graphStatus_->setText(message);
        return;
    }
    const auto request = QUuid::createUuid().toString(QUuid::Id128);
    pendingDependencyRequest_ = request;
    pendingCompleteGraph_ = completeGraph;
    setDependencyBusy(true, completeGraph);
    if (!requestDependencies(completeGraph, request)) {
        pendingDependencyRequest_.clear();
        pendingCompleteGraph_ = false;
        setDependencyBusy(false, completeGraph);
        const auto message = quesail::trText(QStringLiteral("当前有数据库操作正在进行，请稍后重试。"));
        if (completeGraph && graphStatus_) graphStatus_->setText(message);
        else {
            if (dependenciesStatus_) dependenciesStatus_->setText(message);
            if (dependentsStatus_) dependentsStatus_->setText(message);
        }
        return;
    }
}

QString ObjectDetailsDialog::dependencyNotice(const CatalogDependencyResult& result) const {
    QStringList parts;
    if (result.metadata) parts << quesail::trText(QStringLiteral("来自数据库元数据"));
    else if (!result.edges.isEmpty()) parts << quesail::trText(QStringLiteral("由对象定义解析"));
    if (result.truncated) parts << quesail::trText(QStringLiteral("结果已截断"));
    if (!result.warning.isEmpty()) parts << quesail::trText(result.warning);
    return parts.join(QStringLiteral(" · "));
}

void ObjectDetailsDialog::showDependencies(const CatalogDependencyResult& result) {
    if (pendingDependencyRequest_.isEmpty()) return;
    const bool completeGraph = pendingCompleteGraph_;
    pendingDependencyRequest_.clear();
    pendingCompleteGraph_ = false;
    setDependencyBusy(false, completeGraph);
    if (result.cancelled) {
        const auto message = quesail::trText(QStringLiteral("依赖关系读取已取消。"));
        if (completeGraph && graphStatus_) graphStatus_->setText(message);
        else {
            if (dependenciesStatus_) dependenciesStatus_->setText(message);
            if (dependentsStatus_) dependentsStatus_->setText(message);
        }
        return;
    }
    if (!result.error.isEmpty()) {
        const auto translatedError = translateErrorText(result.error);
        const auto message = translatedError.left(1200);
        if (completeGraph && graphStatus_) {
            graphStatus_->setText(message);
            graphStatus_->setToolTip(translatedError);
        } else {
            if (dependenciesStatus_) {
                dependenciesStatus_->setText(message);
                dependenciesStatus_->setToolTip(translatedError);
            }
            if (dependentsStatus_) {
                dependentsStatus_->setText(message);
                dependentsStatus_->setToolTip(translatedError);
            }
            if (graphStatus_) {
                graphStatus_->setText(message);
                graphStatus_->setToolTip(translatedError);
            }
        }
        return;
    }
    const auto notice = dependencyNotice(result);
    if (completeGraph) {
        fullEdges_ = result.edges;
        fullLoaded_ = true;
        showFullGraph();
        if (sections_ && graphPage_) sections_->setCurrentWidget(graphPage_);
        if (graphStatus_) {
            auto text = graph_->edgeCount() == 0
                ? quesail::trText(QStringLiteral("完整依赖图：未发现与当前对象直接或间接相关的依赖关系。"))
                : quesail::trText(QStringLiteral("完整依赖图：%1 个对象，%2 条关系。"))
                      .arg(graph_->nodeCount()).arg(graph_->edgeCount());
            if (!notice.isEmpty()) text += QLatin1Char(' ') + notice;
            graphStatus_->setText(text);
            graphStatus_->setToolTip(text);
        }
        return;
    }
    localEdges_ = result.edges;
    localLoaded_ = true;
    fillDependencyList(dependenciesList_, localEdges_, false);
    fillDependencyList(dependentsList_, localEdges_, true);
    const auto dependencyCount = dependenciesList_ ? dependenciesList_->topLevelItemCount() : 0;
    const auto dependentCount = dependentsList_ ? dependentsList_->topLevelItemCount() : 0;
    if (dependenciesStatus_) {
        auto text = dependencyCount
            ? quesail::trText(QStringLiteral("当前对象依赖 %1 个对象。")).arg(dependencyCount)
            : quesail::trText(QStringLiteral("未发现当前对象依赖其他对象。"));
        if (!notice.isEmpty()) text += QLatin1Char(' ') + notice;
        dependenciesStatus_->setText(text);
        dependenciesStatus_->setToolTip(notice);
    }
    if (dependentsStatus_) {
        auto text = dependentCount
            ? quesail::trText(QStringLiteral("%1 个对象依赖当前对象。")).arg(dependentCount)
            : quesail::trText(QStringLiteral("未发现依赖当前对象的其他对象。"));
        if (!notice.isEmpty()) text += QLatin1Char(' ') + notice;
        dependentsStatus_->setText(text);
        dependentsStatus_->setToolTip(notice);
    }
    if (sections_->currentWidget() == graphPage_ || !fullLoaded_) showLocalGraph();
    if (graphStatus_ && graphLocalShown_) {
        auto text = quesail::trText(QStringLiteral("局部图：当前对象及其直接依赖和被依赖对象。"));
        if (!notice.isEmpty()) text += QLatin1Char(' ') + notice;
        graphStatus_->setText(text);
        graphStatus_->setToolTip(notice);
    }
}

void ObjectDetailsDialog::fillDependencyList(QTreeWidget* list,
                                             const QVector<CatalogDependencyEdge>& edges,
                                             bool dependents) {
    if (!list) return;
    list->clear();
    QVector<CatalogDependencyObject> objects;
    QSet<QString> seen;
    for (const auto& edge : edges) {
        const auto& anchor = dependents ? edge.referenced : edge.dependent;
        if (!catalogDependencyMatches(anchor, focus_)) continue;
        const auto& object = dependents ? edge.dependent : edge.referenced;
        const auto key = dependencyObjectKey(object);
        if (seen.contains(key)) continue;
        seen.insert(key);
        objects << object;
    }
    std::sort(objects.begin(), objects.end(), [](const auto& left, const auto& right) {
        return QString::localeAwareCompare(catalogDependencyObjectLabel(left),
                                           catalogDependencyObjectLabel(right)) < 0;
    });
    for (const auto& object : objects) {
        auto* item = new QTreeWidgetItem(list);
        item->setText(0, catalogDependencyObjectLabel(object));
        item->setText(1, objectTypeLabel(object));
        item->setText(2, catalogDependencyLocation(object));
        item->setData(0, Qt::UserRole, QVariant::fromValue(object));
        auto tip = catalogDependencyObjectLabel(object);
        const auto location = catalogDependencyLocation(object);
        if (!location.isEmpty()) tip += QStringLiteral("\n") + location;
        if (!object.detail.isEmpty()) tip += QStringLiteral("\n") + object.detail;
        item->setToolTip(0, tip);
        item->setToolTip(1, tip);
        item->setToolTip(2, tip);
    }
    list->resizeColumnToContents(0);
    list->resizeColumnToContents(1);
}

void ObjectDetailsDialog::openSelectedDependency(QTreeWidget* list) {
    if (!list || !openDependency) return;
    const auto* item = list->currentItem();
    if (!item) return;
    const auto object = item->data(0, Qt::UserRole).value<CatalogDependencyObject>();
    if (!object.object.isEmpty()) openDependency(object);
}

void ObjectDetailsDialog::showLocalGraph() {
    if (!graph_) return;
    QVector<CatalogDependencyObject> nodes;
    QSet<QString> seen;
    const auto add = [&](const CatalogDependencyObject& object) {
        const auto key = dependencyObjectKey(object);
        if (seen.contains(key)) return;
        seen.insert(key);
        nodes << object;
    };
    bool focusMatched = false;
    for (const auto& edge : localEdges_) {
        if (catalogDependencyMatches(edge.dependent, focus_) ||
            catalogDependencyMatches(edge.referenced, focus_)) {
            focusMatched = true;
            break;
        }
    }
    if (!focusMatched) add(focus_);
    for (const auto& edge : localEdges_) {
        add(edge.dependent);
        add(edge.referenced);
    }
    graph_->setEmptyText(QStringLiteral("此对象没有可显示的依赖关系。"));
    graph_->setGraph(nodes, localEdges_, {focus_});
    graph_->fit();
    graphLocalShown_ = true;
}

void ObjectDetailsDialog::showFullGraph() {
    if (!graph_) return;
    QHash<QString, CatalogDependencyObject> all;
    QHash<QString, QSet<QString>> adjacent;
    const auto add = [&](const CatalogDependencyObject& object) {
        all.insert(dependencyObjectKey(object), object);
    };
    bool focusMatched = false;
    for (const auto& edge : fullEdges_) {
        if (catalogDependencyMatches(edge.dependent, focus_) ||
            catalogDependencyMatches(edge.referenced, focus_)) {
            focusMatched = true;
            break;
        }
    }
    if (!focusMatched) add(focus_);
    for (const auto& edge : fullEdges_) {
        add(edge.dependent);
        add(edge.referenced);
        const auto left = dependencyObjectKey(edge.dependent);
        const auto right = dependencyObjectKey(edge.referenced);
        adjacent[left].insert(right);
        adjacent[right].insert(left);
    }
    QSet<QString> visible;
    constexpr int limit = 400;
    QVector<QString> queue;
    QString start = dependencyObjectKey(focus_);
    if (!all.contains(start)) {
        start.clear();
        for (auto it = all.cbegin(); it != all.cend(); ++it) {
            if (catalogDependencyMatches(it.value(), focus_)) {
                start = it.key();
                break;
            }
        }
    }
    if (!start.isEmpty() && all.contains(start)) {
        queue << start;
        visible.insert(start);
    }
    for (int head = 0; head < queue.size() && visible.size() < limit; ++head) {
        for (const auto& next : adjacent.value(queue[head])) {
            if (visible.size() >= limit) break;
            if (visible.contains(next)) continue;
            visible.insert(next);
            queue << next;
        }
    }
    QVector<CatalogDependencyObject> nodes;
    for (auto it = all.cbegin(); it != all.cend(); ++it)
        if (visible.contains(it.key())) nodes << it.value();
    QVector<CatalogDependencyEdge> edges;
    for (const auto& edge : fullEdges_)
        if (visible.contains(dependencyObjectKey(edge.dependent)) &&
            visible.contains(dependencyObjectKey(edge.referenced)))
            edges << edge;
    graph_->setEmptyText(QStringLiteral("当前数据库没有可读取的依赖关系。"));
    graph_->setGraph(nodes, edges, {focus_});
    graph_->fit();
    graphLocalShown_ = false;
}

bool confirmObjectDrop(QWidget* parent, const ConnectionProfile& profile, const CatalogNode& node,
                       CatalogObjectChange change, const QString& sql,
                       std::function<bool(ObjectDropFinished)> submit,
                       bool requireNameConfirm, bool canCheckDependencies) {
    ObjectDropSubmit wrappedSubmit;
    if (submit) {
        wrappedSubmit = [fn = std::move(submit)](bool, ObjectDropFinished finished) {
            return fn(std::move(finished));
        };
    }
    return confirmObjectDrop(parent, profile, node, change, sql, std::move(wrappedSubmit), {},
                             requireNameConfirm, canCheckDependencies);
}

bool confirmObjectDrop(QWidget* parent, const ConnectionProfile& profile, const CatalogNode& node,
                       CatalogObjectChange change, const QString& sql,
                       ObjectDropSubmit submit, ObjectDropSqlBuilder sqlBuilder,
                       bool requireNameConfirm, bool canCheckDependencies) {
    bool currentCascade = (change == CatalogObjectChange::DropCascade);
    const auto resolveSql = [&](bool cascadeMode) -> QString {
        if (sqlBuilder) return sqlBuilder(cascadeMode);
        if (cascadeMode == (change == CatalogObjectChange::DropCascade) && !sql.isEmpty())
            return sql;
        return catalogObjectChangeSql(
            profile, node, cascadeMode ? CatalogObjectChange::DropCascade : CatalogObjectChange::Drop);
    };
    bool cascadeSupported = quesail::supportsObjectCascade(profile.driver, node.kind);
    if (cascadeSupported && !currentCascade) {
        try {
            if (resolveSql(true).trimmed().isEmpty())
                cascadeSupported = false;
        } catch (const std::exception&) {
            cascadeSupported = false;
        }
    }
    if (currentCascade)
        cascadeSupported = true;

    class DropDialog final : public Dialog {
    public:
        using Dialog::Dialog;
        bool running = false;
        void done(int result) override {
            if (!running) Dialog::done(result);
        }
    } dialog(parent);
    dialog.setObjectName("sourceDropDialog");
    const auto type = isCqlFamily(profile.driver) && node.kind == "view"
        ? QStringLiteral("物化视图") : catalogObjectTypeName(node.kind);
    const QString typeText = quesail::trText(type);
    const auto actionFor = [](bool cascadeMode) -> QString {
        return cascadeMode ? QStringLiteral("级联删除") : QStringLiteral("删除");
    };
    const auto buildTitle = [&](bool cascadeMode) -> QString {
        return quesail::trText(actionFor(cascadeMode) + type);
    };
    const auto buildMessage = [&](bool cascadeMode) -> QString {
        const QString actionText = quesail::trText(actionFor(cascadeMode));
        auto msg = quesail::trText(QStringLiteral("将%1 %2“%3”。")).arg(actionText, typeText, node.object);
        if (isCqlFamily(profile.driver) && node.kind == "table")
            msg += QLatin1Char(' ') + quesail::trText(QStringLiteral("表及其数据将永久删除，数据库会检查物化视图依赖。"));
        if (node.kind == "package" || node.kind == "packageSpec")
            msg += QLatin1Char(' ') + quesail::trText(QStringLiteral("删除包头会同时删除包体及包内所有子程序。"));
        if (node.kind == "packageBody")
            msg += QLatin1Char(' ') + quesail::trText(QStringLiteral("仅删除包体，保留包头声明。"));
        if (cascadeMode) {
            msg += QLatin1Char(' ') + quesail::trText(
                (usesOracleSql(profile.driver) || profile.driver == DatabaseKind::YashanDb ||
                 profile.driver == DatabaseKind::Exasol)
                    ? QStringLiteral("数据库会同时删除引用该对象的外键约束。")
                    : QStringLiteral("这也可能删除其他 Schema 中的依赖对象。"));
        }
        return msg;
    };

    const QString initialTitle = buildTitle(currentCascade);
    dialog.setWindowTitle(initialTitle);
    dialog.resize(690, 420);
    auto* layout = databaseActionForm::layout(dialog, initialTitle, profile.name + " · " + node.object, "database");
    auto* titleLabel = dialog.findChild<QLabel*>(QStringLiteral("databaseActionTitle"));
    auto* warningPanel = databaseActionForm::panel(layout, "databaseActionWarning");
    auto* summary = databaseActionForm::message(buildMessage(currentCascade), "databaseActionWarningText");
    warningPanel->addWidget(summary);

    DropImpactPanel* impactPanel = nullptr;
    if (canCheckDependencies && quesail::supportsDependencyGraph(profile.driver) && node.kind != "database") {
        impactPanel = new DropImpactPanel(profile, {node}, currentCascade, true, &dialog);
        layout->addWidget(impactPanel);
        dialog.resize(740, 580);
    }

    auto* preview = databaseActionForm::sqlPreview(layout, profile.driver, "dropObjectSqlPreview");
    preview->setSourceSql(sql + ";");

    CheckBox* cascadeCheck = nullptr;
    QLabel* cascadeHint = nullptr;
    if (cascadeSupported) {
        auto* optionPanel = databaseActionForm::panel(layout, "databaseActionPanel");
        cascadeCheck = new CheckBox(quesail::trText(QStringLiteral("级联删除依赖对象 (CASCADE)")), &dialog);
        cascadeCheck->setObjectName(QStringLiteral("objectDropCascadeCheck"));
        cascadeCheck->setChecked(currentCascade);
        optionPanel->addWidget(cascadeCheck);
        cascadeHint = databaseActionForm::message({}, "databaseActionHint");
        cascadeHint->setObjectName(QStringLiteral("objectDropCascadeHint"));
        optionPanel->addWidget(cascadeHint);
        cascadeHint->hide();
    }

    auto* confirmation = new TextInput(&dialog);
    confirmation->setObjectName("confirmObjectDrop");
    confirmation->setProperty("databaseActionInput", true);
    confirmation->setPlaceholderText("输入对象完整名称");
    if (requireNameConfirm) {
        auto* confirmSection = connectionForm::section(layout, "删除确认", "sliders-horizontal");
        confirmSection->addRow("对象名称", confirmation);
    } else {
        confirmation->hide();
    }

    QWidget* cascadePrompt = nullptr;
    Button* switchToCascadeBtn = nullptr;
    if (cascadeSupported) {
        cascadePrompt = new QWidget(&dialog);
        cascadePrompt->setObjectName(QStringLiteral("objectDropCascadePrompt"));
        auto* promptOuter = new QVBoxLayout(cascadePrompt);
        promptOuter->setContentsMargins(0, 0, 0, 0);
        auto* promptFrame = databaseActionForm::panel(promptOuter, "databaseActionWarning");
        auto* promptRow = new QHBoxLayout;
        promptRow->setContentsMargins(0, 0, 0, 0);
        promptRow->setSpacing(10);
        auto* promptText = databaseActionForm::message(
            quesail::trText(QStringLiteral("其他对象依赖此对象导致无法直接删除。可切换为级联删除，核对影响对象与 SQL 后再确认执行。")),
            "databaseActionWarningText");
        promptRow->addWidget(promptText, 1);
        switchToCascadeBtn = new Button(quesail::trText(QStringLiteral("切换为级联删除")),
                                        QStringLiteral("switchToCascadeDrop"), Icon::Remove);
        switchToCascadeBtn->setParent(cascadePrompt);
        promptRow->addWidget(switchToCascadeBtn);
        promptFrame->addLayout(promptRow);
        layout->addWidget(cascadePrompt);
        cascadePrompt->hide();
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* remove = buttons->addButton(quesail::trText(actionFor(currentCascade)), QDialogButtonBox::AcceptRole);
    remove->setObjectName("executeObjectDrop");
    remove->setProperty("destructive", true);
    remove->setEnabled(!requireNameConfirm);
    auto* cancel = buttons->button(QDialogButtonBox::Cancel);
    cancel->setText("取消");
    if (!requireNameConfirm) {
        cancel->setDefault(true);
        remove->setAutoDefault(false);
    }
    auto* status = databaseActionForm::message({});
    layout->addWidget(status);

    const auto applyCascadeMode = [&](bool cascadeMode) {
        currentCascade = cascadeMode;
        const QString newTitle = buildTitle(cascadeMode);
        dialog.setWindowTitle(newTitle);
        if (titleLabel) titleLabel->setText(newTitle);
        summary->setText(buildMessage(cascadeMode));
        QString nextSql = sql;
        try {
            nextSql = resolveSql(cascadeMode);
        } catch (const std::exception& error) {
            status->setText(QString::fromUtf8(error.what()));
        }
        preview->setSourceSql(nextSql + QLatin1Char(';'));
        if (impactPanel) impactPanel->setCascade(cascadeMode);
        remove->setText(quesail::trText(actionFor(cascadeMode)));
        if (cascadeHint && cascadeMode) cascadeHint->hide();
        if (cascadePrompt && cascadeMode) cascadePrompt->hide();
    };

    if (cascadeCheck) {
        QObject::connect(cascadeCheck, &QCheckBox::toggled, &dialog, [&](bool checked) {
            if (dialog.running) return;
            applyCascadeMode(checked);
        });
    }
    if (switchToCascadeBtn && cascadeCheck) {
        QObject::connect(switchToCascadeBtn, &QToolButton::clicked, &dialog, [&] {
            if (dialog.running) return;
            if (!cascadeCheck->isChecked())
                cascadeCheck->setChecked(true);
            else
                applyCascadeMode(true);
            if (cascadePrompt) cascadePrompt->hide();
            status->setText(quesail::trText(QStringLiteral("已切换为级联删除，请核对上方依赖对象与 SQL 预览后再次点击“级联删除”确认执行。")));
        });
    }
    if (impactPanel && cascadeHint) {
        QObject::connect(impactPanel, &DropImpactPanel::analysisFinished, &dialog,
                         [&, cascadeHint](int, int blockingItems) {
            if (!currentCascade && blockingItems > 0) {
                cascadeHint->setText(quesail::trText(
                    QStringLiteral("检测到 %1 个依赖对象可能阻止直接删除，可勾选上方选项使用 CASCADE 级联删除。"))
                    .arg(blockingItems));
                cascadeHint->show();
            } else {
                cascadeHint->hide();
            }
        });
    }

    QObject::connect(confirmation, &QLineEdit::textChanged, remove, [remove, &node, requireNameConfirm](const QString& value) {
        remove->setEnabled(!requireNameConfirm || value == node.object);
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (dialog.running || (requireNameConfirm && confirmation->text() != node.object)) return;
        if (impactPanel) impactPanel->cancel();
        if (!submit) { dialog.accept(); return; }
        const auto setRunning = [&](bool value) {
            dialog.running = value;
            confirmation->setEnabled(!value);
            cancel->setEnabled(!value);
            remove->setEnabled(!value);
            if (cascadeCheck) cascadeCheck->setEnabled(!value);
            if (switchToCascadeBtn) switchToCascadeBtn->setEnabled(!value);
        };
        if (cascadePrompt) cascadePrompt->hide();
        setRunning(true);
        status->setText(quesail::trText(QStringLiteral("正在删除，等待数据库返回结果…")));
        const bool started = submit(currentCascade,
            [guard = QPointer<Dialog>(&dialog), setRunning, status, cascadePrompt, cascadeSupported,
             &currentCascade, driver = profile.driver](const CatalogObjectChangeResult& result) {
                if (!guard) return;
                setRunning(false);
                if (result.applied) {
                    guard->accept();
                    return;
                }
                if (result.cancelled) {
                    status->setText(quesail::trText(QStringLiteral("删除已停止，请刷新目录核对结果")));
                    return;
                }
                status->setText(result.error + (result.diagnostics.isEmpty() ? QString{} : "\n" + result.diagnostics));
                if (cascadePrompt && !currentCascade && cascadeSupported &&
                    quesail::isDependencyBlockingDropError(driver, result.error, result.diagnostics)) {
                    cascadePrompt->show();
                }
            });
        if (!started) {
            setRunning(false);
            status->setText(quesail::trText(QStringLiteral("删除未启动，请检查连接状态后重试。")));
        }
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, [&, impactPanel] {
        if (impactPanel) impactPanel->cancel();
        dialog.reject();
    });
    layout->addWidget(buttons);
    if (impactPanel) impactPanel->startAnalysis();
    if (requireNameConfirm) confirmation->setFocus();
    else cancel->setFocus();
    return dialog.exec() == QDialog::Accepted;
}
std::optional<QString> chooseObjectName(QWidget* parent, const ConnectionProfile& profile, const CatalogNode& node) {
    Dialog dialog(parent);
    dialog.setObjectName("objectRenameDialog");
    const auto title = quesail::trText(QStringLiteral("重命名%1")).arg(quesail::trText(catalogObjectTypeName(node.kind)));
    const auto currentName = node.name.isEmpty() ? node.object : node.name;
    dialog.setWindowTitle(title);
    dialog.resize(695, 390);
    auto* layout = databaseActionForm::layout(dialog, title, currentName, "sliders-horizontal");
    auto* form = connectionForm::section(layout, "名称设置", "sliders-horizontal");
    auto* original = new TextInput(&dialog);
    original->setObjectName("objectOriginalName");
    original->setProperty("databaseActionInput", true);
    original->setReadOnly(true);
    original->setText(currentName);
    form->addRow("原名", original);
    auto* input = new TextInput(&dialog);
    input->setObjectName("objectNewName");
    input->setProperty("databaseActionInput", true);
    input->setText(currentName);
    input->setPlaceholderText("新名称");
    input->setClearButtonEnabled(true);
    form->addRow("新名称", input);
    const bool sqlServerView = profile.driver == DatabaseKind::SQLServer && node.kind == "view";
    SqlReadOnlyView* preview = nullptr;
    if (!sqlServerView) {
        preview = databaseActionForm::sqlPreview(layout, profile.driver, "objectRenameSql");
    }
    auto* notice = databaseActionForm::message({});
    if (sqlServerView) layout->addWidget(notice);
    auto* note = databaseActionForm::message(sqlServerView
        ? "会在同一事务中更新视图名称和定义，并检查当前数据库中的对象引用。脚本和其他数据库的引用需要另行检查。"
        : "依赖对象或脚本中的名称引用可能需要随之更新。");
    layout->addWidget(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    auto* rename = buttons->addButton("重命名", QDialogButtonBox::AcceptRole);
    rename->setObjectName("executeObjectRename");
    rename->setProperty("primary", true);
    layout->addWidget(buttons);
    const auto update = [&] {
        try {
            if (sqlServerView) {
                validateSqlServerViewRename(profile, node, input->text());
                notice->setText(node.schema + "." + node.object + "  →  " + node.schema + "." + input->text());
            } else {
                preview->setSourceSql(catalogObjectChangeSql(profile, node, CatalogObjectChange::Rename, input->text()) + ";");
            }
            rename->setEnabled(true);
        } catch (const std::exception& error) {
            const auto message = QString::fromUtf8(error.what());
            if (sqlServerView) {
                notice->setText(message);
            } else {
                preview->setSourceSql({});
                preview->setPlaceholderText(message);
            }
            rename->setEnabled(false);
        }
    };
    QObject::connect(input, &QLineEdit::textChanged, &dialog, update);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {if (rename->isEnabled()) dialog.accept();});
    update();
    input->selectAll();
    input->setFocus();
    if (dialog.exec()!=QDialog::Accepted) return {};
    return input->text();
}

bool confirmObjectBatchDrop(QWidget* parent, DatabaseKind driver, int count, bool cascade, const QStringList& sql,
                            bool requireNameConfirm, const std::optional<ConnectionProfile>& impactProfile,
                            const QVector<CatalogNode>& impactNodes) {
    Dialog dialog(parent);
    dialog.setObjectName("batchObjectDropDialog");
    const auto action = cascade ? QString("批量级联删除") : QString("批量删除");
    const QString actionText = quesail::trText(action);
    dialog.setWindowTitle(actionText);
    dialog.resize(760, 470);
    auto* layout = databaseActionForm::layout(dialog, actionText, quesail::trText(QString("%1 个对象")).arg(count), "database");
    auto info = quesail::trText(QString("将%1 %2 个对象。")).arg(actionText).arg(count);
    if(std::any_of(sql.cbegin(),sql.cend(),[](const auto& statement){return statement.startsWith("DROP PACKAGE ") && !statement.startsWith("DROP PACKAGE BODY ");}))info+=QLatin1Char(' ')+quesail::trText(QStringLiteral("每个包的包体和所有包内子程序也会一起删除。"));
    if (cascade) info += QLatin1Char(' ') + quesail::trText(driver==DatabaseKind::Oracle ? QStringLiteral("引用约束将按服务器规则删除。") : QStringLiteral("依赖对象也可能被删除，范围可能跨 Schema。"));
    if (driver==DatabaseKind::Oracle || isMySqlFamily(driver) || usesJdbcCatalog(driver))
        info += QLatin1Char(' ') + quesail::trText(QStringLiteral("数据库可能逐条提交，失败时会报告已经删除的对象。"));
    databaseActionForm::panel(layout, "databaseActionWarning")->addWidget(
        databaseActionForm::message(info, "databaseActionWarningText"));
    DropImpactPanel* impactPanel = nullptr;
    if (impactProfile && !impactNodes.isEmpty() && supportsDependencyGraph(driver)) {
        impactPanel = new DropImpactPanel(*impactProfile, impactNodes, cascade, true, &dialog);
        layout->addWidget(impactPanel);
        dialog.resize(780, 590);
    }
    auto* preview = databaseActionForm::sqlPreview(layout, driver, "batchDropSqlPreview");
    preview->setSourceSql(sql.join(";\n") + ";");
    auto* input = new TextInput(&dialog);
    input->setObjectName("confirmBatchObjectDrop");
    input->setProperty("databaseActionInput", true);
    const auto phrase = quesail::trText(QString("删除 %1")).arg(count);
    input->setPlaceholderText(quesail::trText(QStringLiteral("输入「%1」确认")).arg(phrase));
    if (requireNameConfirm) {
        auto* confirmSection = connectionForm::section(layout, "删除确认", "sliders-horizontal");
        confirmSection->addRow("确认短语", input);
    } else {
        input->hide();
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel,&dialog);
    auto* cancel = buttons->button(QDialogButtonBox::Cancel);
    cancel->setText("取消");
    auto* remove = buttons->addButton(actionText,QDialogButtonBox::AcceptRole);
    remove->setObjectName("executeBatchObjectDrop");
    remove->setProperty("destructive", true);
    remove->setEnabled(!requireNameConfirm);
    if (!requireNameConfirm) {
        cancel->setDefault(true);
        remove->setAutoDefault(false);
    }
    QObject::connect(input,&QLineEdit::textChanged,remove,[remove,phrase,requireNameConfirm](const QString& text) {
        remove->setEnabled(!requireNameConfirm || text==phrase);
    });
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&, impactPanel] {
        if (!requireNameConfirm || input->text()==phrase) {
            if (impactPanel) impactPanel->cancel();
            dialog.accept();
        }
    });
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,[&dialog, impactPanel] {
        if (impactPanel) impactPanel->cancel();
        dialog.reject();
    });
    layout->addWidget(buttons);
    if (impactPanel) impactPanel->startAnalysis();
    if (!requireNameConfirm) cancel->setFocus();
    return dialog.exec()==QDialog::Accepted;
}

}
