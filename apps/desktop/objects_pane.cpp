#include "objects_pane.hpp"
#include "quesail/i18n.hpp"
#include "navigation_pane.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/source_design.hpp"
#include "components.hpp"
#include "search_highlights.hpp"
#include "editor.hpp"
#include <QApplication>
#include <QClipboard>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTableView>
#include <QTabWidget>
#include <QUuid>
#include <QVBoxLayout>
namespace {
QString kindTitle(const QString &kind) {
  if (kind == "mongoCollection")
    return quesail::trText(QStringLiteral("集合"));
  if (kind == "redisKey")
    return quesail::trText(QStringLiteral("Redis 键"));
  if (kind == "table")
    return quesail::trText(QStringLiteral("表"));
  if (kind == "materializedView")
    return quesail::trText(QStringLiteral("物化视图"));
  if (kind == "view")
    return quesail::trText(QStringLiteral("视图"));
  if (kind == "function" || kind == "builtin")
    return quesail::trText(QStringLiteral("函数"));
  if (kind == "trigger") return quesail::trText(QStringLiteral("触发器"));
  if (kind == "package") return quesail::trText(QStringLiteral("包"));
  if (kind == "packageSpec") return quesail::trText(QStringLiteral("包头"));
  if (kind == "packageBody") return quesail::trText(QStringLiteral("包体"));
  if (kind == "sequence") return quesail::trText(QStringLiteral("序列"));
  if (kind == "procedure")
    return quesail::trText(QStringLiteral("存储过程"));
  if (kind == "tableGroup")
    return quesail::trText(QStringLiteral("表分组"));
  if (kind == "database")
    return quesail::trText(QStringLiteral("数据库"));
  if (kind == "schema")
    return "Schema";
  return kind;
}

bool sameObject(const quesail::CatalogNode &a, const quesail::CatalogNode &b) {
  return a.kind == b.kind && a.database == b.database && a.schema == b.schema &&
         a.name == b.name && a.object == b.object && a.key == b.key;
}

QLabel *inspectionLabel(const QString &name = {}) {
  auto *label = new QLabel;
  label->setObjectName(name);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  return label;
}

constexpr int sortRole = Qt::UserRole + 1;
QStandardItem *textItem(const QString &value) {
  auto *item = new QStandardItem(value);
  item->setData(value, sortRole);
  item->setToolTip(value);
  return item;
}

QString triggerTargetName(const quesail::CatalogNode &node) {
  QString target = node.tableProperties.value(QStringLiteral("triggerTable")).toString().trimmed();
  if (target.isEmpty())
    target = node.tableProperties.value(QStringLiteral("gbaseTriggerTable")).toString().trimmed();
  if (target.isEmpty())
    target = node.key.trimmed();
  return target;
}

QString triggerActionText(const quesail::CatalogNode &node) {
  return node.tableProperties.value(QStringLiteral("triggerAction")).toString().trimmed();
}

QString triggerStatusText(const quesail::CatalogNode &node) {
  const QString objStatus = node.tableProperties.value(QStringLiteral("objectStatus")).toString().trimmed();
  QString status = node.tableProperties.value(QStringLiteral("triggerStatus")).toString().trimmed();
  if (status.isEmpty()) {
    const QString detail = node.detail;
    if (detail.contains(QStringLiteral("已禁用")))
      status = QStringLiteral("已禁用");
    else if (detail.contains(QStringLiteral("无效")))
      status = QStringLiteral("无效");
    else if (detail.contains(QStringLiteral("REPLICA")))
      status = QStringLiteral("REPLICA");
    else if (detail.contains(QStringLiteral("ALWAYS")))
      status = QStringLiteral("ALWAYS");
    else if (detail.contains(QStringLiteral("已启用")))
      status = QStringLiteral("已启用");
    else if (!objStatus.isEmpty())
      status = objStatus.compare(QLatin1String("VALID"), Qt::CaseInsensitive) == 0
                   ? QStringLiteral("已启用")
                   : QStringLiteral("无效");
  }
  if (!objStatus.isEmpty() && objStatus.compare(QLatin1String("VALID"), Qt::CaseInsensitive) != 0) {
    if (status == QStringLiteral("已启用") || status.isEmpty())
      status = QStringLiteral("无效");
  }
  if (status == QStringLiteral("已启用") || status == QStringLiteral("已禁用") ||
      status == QStringLiteral("无效"))
    return quesail::trText(status);
  return status;
}

class ObjectPatternFilterProxy final : public QSortFilterProxyModel {
public:
  using QSortFilterProxyModel::QSortFilterProxyModel;
  void setPatternExpression(const QString &expression) {
    if (expression_ == expression)
      return;
    expression_ = expression;
    invalidateFilter();
  }
protected:
  bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override {
    if (expression_.trimmed().isEmpty() || !sourceModel())
      return true;
    const int totalCols = sourceModel()->columnCount(sourceParent);
    if (totalCols <= 0)
      return true;
    const int keyCol = filterKeyColumn();
    const int firstCol = (keyCol >= 0 && keyCol < totalCols) ? keyCol : 0;
    const int lastCol = (keyCol >= 0 && keyCol < totalCols) ? keyCol : (totalCols - 1);

    QStringList includes;
    QStringList excludes;
    static const QRegularExpression kSep(QStringLiteral("[,;]"));
    const QStringList tokens = expression_.split(kSep, Qt::SkipEmptyParts);
    for (const QString &rawTok : tokens) {
      const QString tok = rawTok.trimmed();
      if (tok.isEmpty())
        continue;
      if (tok.startsWith(QLatin1Char('!'))) {
        const QString ex = tok.mid(1).trimmed();
        if (!ex.isEmpty())
          excludes.append(ex);
      } else {
        includes.append(tok);
      }
    }

    auto columnMatches = [&](int col, const QString &expr) {
      const QModelIndex idx = sourceModel()->index(sourceRow, col, sourceParent);
      return NavigationPane::matchesObjectFilterPattern(idx.data(Qt::DisplayRole).toString(), expr, false);
    };

    for (const QString &ex : excludes) {
      for (int col = firstCol; col <= lastCol; ++col) {
        if (columnMatches(col, ex))
          return false;
      }
    }
    if (includes.isEmpty())
      return true;
    for (const QString &inc : includes) {
      for (int col = firstCol; col <= lastCol; ++col) {
        if (columnMatches(col, inc))
          return true;
      }
    }
    return false;
  }
private:
  QString expression_;
};
} // namespace
ObjectsPane::ObjectsPane(QWidget *parent) : WorkspacePane(parent) {
  setObjectName("objectsBrowser");
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  auto *toolbar = new QWidget;
  toolbar->setObjectName("objectsToolbar");
  auto *tools = new QHBoxLayout(toolbar);
  quesail::ui::compactToolbarRow(tools, 3, 3);
  auto control = [&](QString label, QString name, quesail::ui::QuickActionIcon icon) {
    auto *value = new quesail::ui::Button(label, name, icon);
    tools->addWidget(value);
    return value;
  };
  open_ = control("打开", "openBrowserObject", quesail::ui::QuickActionIcon::Open);
  design_ = control("设计", "designBrowserObject", quesail::ui::QuickActionIcon::EditTable);
  create_ = control("新建对象", "newBrowserObject", quesail::ui::QuickActionIcon::Add);
  remove_ = control("删除", "deleteBrowserObject", quesail::ui::QuickActionIcon::Remove);
  refresh_ = control("刷新", "refreshBrowserObjects", quesail::ui::QuickActionIcon::Refresh);
  tools->addStretch();
  connection_ = new quesail::ui::ContextSelect;
  connection_->setObjectName("objectConnection");
  connection_->setAccessibleName("连接");
  connection_->setSearchPlaceholder("搜索连接");
  connection_->setMaximumWidth(170);
  scope_ = new quesail::ui::ContextSelect;
  scope_->setObjectName("objectScope");
  scope_->setMaximumWidth(190);
  tools->addWidget(connection_);
  tools->addWidget(scope_);
  connect(connection_, qOverload<int>(&QComboBox::activated), this, [this](int index) {
    emit connectionRequested(connection_->itemData(index).toString());
  });
  connect(scope_, qOverload<int>(&QComboBox::activated), this, [this](int index) {
    const auto node = scope_->itemData(index).value<quesail::CatalogNode>();
    if (!node.kind.isEmpty()) emit scopeRequested(node);
  });
  auto *filter = new quesail::ui::TextInput;
  filter->setObjectName("objectListFilter");
  filter->setPlaceholderText("筛选对象（支持 * ? 与 !排除）");
  filter->setToolTip("支持通配符 * ? 与 !前缀 反向排除，逗号分隔多条件");
  filter->setClearButtonEnabled(true);
  filter->addAction(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false),
                    QLineEdit::LeadingPosition);
  filter->setMaximumWidth(240);
  tools->addWidget(filter);
  layout->addWidget(toolbar);
  auto *split = new QSplitter;
  split->setObjectName("objectBrowserSplit");
  split->setChildrenCollapsible(false);
  list_ = new quesail::ui::ObjectGrid;
  list_->setObjectName("objectList");
  model_ = new QStandardItemModel(this);
  auto *patternProxy = new ObjectPatternFilterProxy(this);
  proxy_ = patternProxy;
  proxy_->setSourceModel(model_);
  proxy_->setSortRole(sortRole);
  proxy_->setFilterKeyColumn(-1);
  proxy_->setFilterCaseSensitivity(Qt::CaseInsensitive);
  list_->setModel(proxy_);
  quesail::ui::bindViewSearchHighlight(list_, filter, true);
  list_->setSelectionBehavior(QAbstractItemView::SelectRows);
  list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
  list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  list_->setAlternatingRowColors(true);
  list_->setSortingEnabled(true);
  list_->sortByColumn(0, Qt::AscendingOrder);
  list_->verticalHeader()->hide();
  list_->verticalHeader()->setDefaultSectionSize(24);
  list_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft |
                                                 Qt::AlignVCenter);
  list_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
  list_->horizontalHeader()->setStretchLastSection(true);
  configureColumns();
  split->addWidget(list_);
  auto *details = new QFrame;
  details->setObjectName("objectBrowserDetails");
  details->setMinimumWidth(245);
  auto *detailsLayout = new QVBoxLayout(details);
  detailsLayout->setContentsMargins(12, 11, 12, 8);
  detailsLayout->setSpacing(9);
  auto *identity = new QHBoxLayout;
  identity->setSpacing(8);
  inspectorIcon_ = new QLabel;
  inspectorIcon_->setFixedSize(26, 26);
  identity->addWidget(inspectorIcon_, 0, Qt::AlignTop);
  auto *titles = new QVBoxLayout;
  titles->setSpacing(2);
  inspectorName_ = inspectionLabel("objectInspectorName");
  inspectorScope_ = inspectionLabel("objectInspectorScope");
  for (auto *label : {inspectorName_, inspectorScope_}) {
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    titles->addWidget(label);
  }
  identity->addLayout(titles, 1);
  detailsLayout->addLayout(identity);

  inspector_ = new QTabWidget;
  inspector_->setObjectName("objectInspectorTabs");
  auto *scroll = new QScrollArea;
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *propertyPage = new QWidget;
  properties_ = new QFormLayout(propertyPage);
  properties_->setContentsMargins(9, 9, 9, 9);
  properties_->setHorizontalSpacing(9);
  properties_->setVerticalSpacing(7);
  properties_->setRowWrapPolicy(QFormLayout::WrapLongRows);
  properties_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  scroll->setWidget(propertyPage);
  using Icon = quesail::ui::QuickActionIcon;
  inspector_->addTab(scroll, quesail::ui::quickActionIcon(Icon::Info, false), "属性");

  auto *definitionPage = new QWidget;
  auto *definitionLayout = new QVBoxLayout(definitionPage);
  definitionLayout->setContentsMargins(0, 5, 0, 0);
  definitionLayout->setSpacing(2);
  auto *definitionTools = new QHBoxLayout;
  definitionStatus_ = inspectionLabel("objectDefinitionStatus");
  definitionStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  definitionTools->addWidget(definitionStatus_, 1);
  reloadDefinition_ = new quesail::ui::Button("刷新", "reloadObjectDefinition", Icon::Refresh);
  reloadDefinition_->setToolTip("重新读取对象定义");
  definitionTools->addWidget(reloadDefinition_, 0, Qt::AlignTop);
  definitionLayout->addLayout(definitionTools);
  definition_ = new SqlReadOnlyView;
  definition_->setObjectName("objectDefinitionPreview");
  definition_->setMinimumWidth(0);
  definitionLayout->addWidget(definition_->withActions(), 1);
  inspector_->addTab(definitionPage, quesail::ui::quickActionIcon(Icon::Document, false), "DDL");
  detailsLayout->addWidget(inspector_, 1);
  split->addWidget(details);
  split->setStretchFactor(0, 1);
  split->setStretchFactor(1, 0);
  split->setSizes({850, 285});
  layout->addWidget(split, 1);
  count_ = new QLabel("请选择导航树中的表、视图、函数、存储过程或触发器目录");
  count_->setObjectName("objectBrowserCount");
  count_->setContentsMargins(12, 6, 12, 6);
  layout->addWidget(count_);
  connect(filter, &QLineEdit::textChanged, this, [this, filter, patternProxy](const QString &text) {
    filter->setProperty("filterActive", !text.trimmed().isEmpty());
    patternProxy->setPatternExpression(text);
    updateSelection();
    updateCount();
  });
  detailsTimer_.setSingleShot(true);
  detailsTimer_.setInterval(220);
  connect(&detailsTimer_, &QTimer::timeout, this, &ObjectsPane::requestDefinition);
  connect(inspector_, &QTabWidget::currentChanged, this, &ObjectsPane::scheduleDefinition);
  connect(reloadDefinition_, &QToolButton::clicked, this, [this] {
    resetInspection();
    requestDefinition();
  });
  connect(list_->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this] { updateSelection(); });
  connect(list_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
          [this] { updateSelection(); });
  connect(list_, &QTableView::doubleClicked, this,
          [this](const QModelIndex &index) {
            list_->afterDoubleClick(
                index, [this](const QModelIndex &activated) {
                  const auto node = activated.siblingAtColumn(0)
                                        .data(Qt::UserRole)
                                        .value<quesail::CatalogNode>();
                  if (open_->isEnabled() && !node.object.isEmpty())
                    emit actionRequested("open", node);
                });
          });
  for (auto pair : {qMakePair(open_, QString("open")),
                    qMakePair(design_, QString("design")),
                    qMakePair(remove_, QString("delete"))})
    connect(pair.first, &QToolButton::clicked, this,
            [this, action = pair.second] {
              emit actionRequested(action, selectedNode());
            });
  connect(create_, &QToolButton::clicked, this,
          [this] { emit actionRequested("create", folder); });
  connect(refresh_, &QToolButton::clicked, this, [this] {
    resetInspection();
    updateProperties();
    emit actionRequested("refresh", folder);
    scheduleDefinition();
  });
  list_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(list_, &QWidget::customContextMenuRequested, this,
          [this](QPoint position) {
            auto index = list_->indexAt(position);
            if (index.isValid() && !list_->selectionModel()->isSelected(index))
              list_->selectionModel()->setCurrentIndex(
                  index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            const auto selected = index.isValid() ? selectedNodes() : QVector<quesail::CatalogNode>{};
            const auto global = list_->viewport()->mapToGlobal(position);
            if (selected.size() > 1)
              emit batchContextRequested(selected, global);
            else
              emit contextRequested(index.isValid() ? selectedNode() : folder, global);
          });
  auto *copy = new QShortcut(QKeySequence::Copy, list_);
  connect(copy, &QShortcut::activated, this, [this] {
    const auto nodes = selectedNodes();
    QStringList names;
    for (const auto &n : nodes) {
      const QString label = n.name.isEmpty() ? n.object : n.name;
      if (!label.isEmpty())
        names << label;
    }
    if (!names.isEmpty())
      QApplication::clipboard()->setText(names.join(QLatin1Char('\n')));
  });
  auto *enter = new QShortcut(QKeySequence(Qt::Key_Return), list_);
  connect(enter, &QShortcut::activated, this, [this] {
    if (open_->isEnabled())
      emit actionRequested("open", selectedNode());
  });
  updateSelection();
}
void ObjectsPane::requestRefresh() {
  if (refresh_ && refresh_->isEnabled())
    refresh_->click();
}
void ObjectsPane::setContext(const quesail::ConnectionProfile &p,
                             const quesail::CatalogNode &node) {
  const bool changed = profileId != p.id || driver_ != p.driver || folder.kind != node.kind ||
                       folder.database != node.database ||
                       folder.schema != node.schema || folder.key != node.key;
  profileId = p.id;
  database = node.database;
  folder = node;
  connectionName_ = p.name;
  driver_ = p.driver;
  definition_->setDatabaseKind(driver_);
  contextAvailable_ = true;
  if (changed) {
    waitingForFolder = false;
    const QSignalBlocker blocker(list_->selectionModel());
    list_->setCurrentIndex({});
    list_->clearSelection();
    findChild<QLineEdit *>("objectListFilter")->clear();
  }
  const bool statistics = quesail::isMySqlFamily(driver_) &&
                          (node.kind == "tables" || node.kind == "tableGroup");
  const bool triggers = node.kind == "triggers";
  if (showTableStatistics_ != statistics || showTriggerDetails_ != triggers) {
    showTableStatistics_ = statistics;
    showTriggerDetails_ = triggers;
    configureColumns();
  }
  const bool tables = node.kind == "tables" || node.kind == "tableGroup";
  if (tables)
    definitionOnly_ = quesail::usesExtendedCatalog(p.driver) && !quesail::hasExtendedTableDesigner(p.driver);
  else if (node.kind == "sequences")
    definitionOnly_ = !quesail::supportsSequenceAlter(p.driver);
  else {
    auto type = node.kind;
    if (type.endsWith('s')) type.chop(1);
    definitionOnly_ = !quesail::supportsSourceDesign(p.driver, type);
  }
  const bool sequenceActions = node.kind == "sequences" && quesail::supportsSequences(p.driver);
  writable_ = !p.readOnly && !p.http.enabled && !quesail::isCommandDatabase(p.driver) &&
              (!definitionOnly_ || sequenceActions);
  olapTableCreate_ = tables && !p.readOnly && !p.http.enabled && quesail::hasOlapNativeTableDesigner(p.driver);
  design_->setText(node.kind=="sequences" ? quesail::trText(QStringLiteral("参数"))
                   : definitionOnly_     ? quesail::trText(QStringLiteral("定义"))
                                         : quesail::trText(QStringLiteral("设计")));
  create_->setText(node.kind == "tables" || node.kind == "tableGroup" ? quesail::trText(QStringLiteral("新建表"))
                   : node.kind == "views"     ? quesail::trText(QStringLiteral("新建视图"))
                   : node.kind == "materializedViews" ? quesail::trText(QStringLiteral("新建物化视图"))
                   : node.kind == "functions" ? quesail::trText(QStringLiteral("新建函数"))
                   : node.kind == "triggers" ? quesail::trText(QStringLiteral("新建触发器"))
                   : node.kind == "packages" ? quesail::trText(QStringLiteral("新建包"))
                   : node.kind == "sequences" ? quesail::trText(QStringLiteral("新建序列"))
                                              : quesail::trText(QStringLiteral("新建存储过程")));
  updateSelection();
}
void ObjectsPane::setContextChoices(const QVector<quesail::ConnectionProfile>& connections,
                                    const QVector<quesail::CatalogNode>& scopes, bool available,
                                    bool showCurrent) {
  contextAvailable_ = available;
  const QSignalBlocker connectionUpdates(connection_);
  const QSignalBlocker scopeUpdates(scope_);
  connection_->clear();
  for (const auto& connection : connections)
    connection_->addItem(quesail::ui::connectionListIcon(connection.driver), connection.name, connection.id);
  connection_->setCurrentIndex(connection_->findData(profileId));
  connection_->setToolTip(connection_->currentText().toHtmlEscaped());

  const bool schemaOnly = quesail::usesSchemaAtConnection(driver_) || driver_ == quesail::DatabaseKind::DuckDb;
  const QString scopeLabel = schemaOnly ? QStringLiteral("Schema") : quesail::trText(QStringLiteral("数据库 / Schema"));
  scope_->setAccessibleName(scopeLabel);
  scope_->setSearchPlaceholder(quesail::trText(QStringLiteral("搜索 %1")).arg(scopeLabel));
  scope_->clear();
  scope_->setPlaceholderText({});
  int selection = -1;
  if (!available && folder.database.isEmpty() && folder.schema.isEmpty())
    scope_->addItem(quesail::trText(QStringLiteral("选择 %1")).arg(scopeLabel));
  for (const auto& node : scopes) {
    if (schemaOnly && node.kind != "schema") continue;
    const auto label = node.schema.isEmpty() ? node.name
        : schemaOnly || node.database.isEmpty() ? node.schema : node.database + " / " + node.schema;
    if (node.database == folder.database && node.schema == folder.schema)
      selection = scope_->count();
    scope_->addItem(quesail::ui::objectIcon(node.kind, true), label, QVariant::fromValue(node));
  }
  if (selection < 0 && (!folder.database.isEmpty() || !folder.schema.isEmpty())) {
    const auto label = folder.schema.isEmpty() ? folder.database : folder.schema;
    if (showCurrent) {
      selection = scope_->count();
      scope_->addItem(label);
    } else {
      scope_->setPlaceholderText(label);
    }
  }
  scope_->setCurrentIndex(selection < 0 && showCurrent ? 0 : selection);
  scope_->setVisible(!scopes.isEmpty() || !folder.database.isEmpty() || !folder.schema.isEmpty()
                     || schemaOnly || !available);
  scope_->setToolTip((showCurrent ? scope_->currentText() : scope_->placeholderText()).toHtmlEscaped());
  connection_->refreshDisplay();
  scope_->refreshDisplay();
  updateCount();
  updateSelection();
}

void ObjectsPane::setNodes(const QVector<quesail::CatalogNode> &nodes,
                           bool loaded, bool truncated) {
  loaded_ = loaded;
  truncated_ = truncated;
  total_ = nodes.size();
  const auto previous = selectedNode();
  const QSignalBlocker blocker(list_->selectionModel());
  model_->removeRows(0, model_->rowCount());
  int selected = -1;
  for (const auto &node : nodes) {
    auto *name = textItem(quesail::catalogNodeLabel(node));
    name->setIcon(quesail::ui::objectIcon(node.kind));
    name->setData(QVariant::fromValue(node), Qt::UserRole);
    QList<QStandardItem *> row{name};
    if (showTableStatistics_) {
      for (const auto &field : quesail::catalogTableFields()) {
        if (!field.listWidth) continue;
        const auto raw = node.tableProperties.value(field.key);
        const auto value = quesail::catalogTableValue(field, raw);
        auto *cell = textItem(value.isEmpty() ? QString("—") : value);
        if (field.format != quesail::CatalogTableField::Format::Text) {
          cell->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          cell->setData(value.isEmpty() ? QVariant{} : QVariant::fromValue(raw.toULongLong()), sortRole);
          if (!value.isEmpty())
            cell->setToolTip(quesail::catalogTableValue(field, raw, true));
        } else cell->setData(raw, sortRole);
        row.append(cell);
      }
    } else if (showTriggerDetails_) {
      const QString target = triggerTargetName(node);
      const QString action = triggerActionText(node);
      const QString status = triggerStatusText(node);
      const QString comment = node.comment.simplified();
      row << textItem(target.isEmpty() ? QStringLiteral("—") : target)
          << textItem(action.isEmpty() ? QStringLiteral("—") : action)
          << textItem(status.isEmpty() ? QStringLiteral("—") : status)
          << textItem(comment.isEmpty() ? QStringLiteral("—") : comment);
    } else {
      row << textItem(kindTitle(node.kind))
          << textItem(node.schema.isEmpty() ? node.database : node.schema)
          << textItem(node.detail);
    }
    model_->appendRow(row);
    if (sameObject(node, previous))
      selected = model_->rowCount() - 1;
  }
  if (selected >= 0)
    list_->setCurrentIndex(proxy_->mapFromSource(model_->index(selected, 0)));
  updateCount();
  updateSelection();
}

void ObjectsPane::retranslateHeaders() {
  QStringList labels{quesail::trText(QStringLiteral("名称"))};
  if (showTableStatistics_) {
    for (const auto &field : quesail::catalogTableFields()) {
      if (!field.listWidth) continue;
      labels << quesail::trText(QString::fromUtf8(field.label));
    }
  } else if (showTriggerDetails_) {
    labels << quesail::trText(QStringLiteral("所属对象"))
           << quesail::trText(QStringLiteral("触发动作"))
           << quesail::trText(QStringLiteral("状态"))
           << quesail::trText(QStringLiteral("注释"));
  } else {
    labels << quesail::trText(QStringLiteral("类型"))
           << quesail::trText(QStringLiteral("Schema / 数据库"))
           << quesail::trText(QStringLiteral("说明 / 参数"));
  }
  model_->setColumnCount(labels.size());
  model_->setHorizontalHeaderLabels(labels);
  if (showTableStatistics_ && model_->horizontalHeaderItem(1))
    model_->horizontalHeaderItem(1)->setToolTip(quesail::trText(QStringLiteral("来自数据库目录的统计，InnoDB 等引擎可能返回估算值。")));
}

void ObjectsPane::configureColumns() {
  retranslateHeaders();
  QVector<int> widths{showTableStatistics_ ? 220 : showTriggerDetails_ ? 210 : 245};
  if (showTableStatistics_) {
    for (const auto &field : quesail::catalogTableFields()) {
      if (!field.listWidth) continue;
      widths << field.listWidth;
    }
  } else if (showTriggerDetails_) {
    widths << 160 << 190 << 96 << 220;
  } else {
    widths << 84 << 140 << 165;
  }
  for (int i = 0; i < widths.size(); ++i)
    list_->setColumnWidth(i, widths.at(i));
  list_->sortByColumn(0, Qt::AscendingOrder);
}
quesail::CatalogNode ObjectsPane::selectedNode() const {
  auto index = list_->currentIndex();
  if (!index.isValid())
    return {};
  auto source = proxy_->mapToSource(index);
  return model_->index(source.row(), 0)
      .data(Qt::UserRole)
      .value<quesail::CatalogNode>();
}
QVector<quesail::CatalogNode> ObjectsPane::selectedNodes() const {
  QVector<quesail::CatalogNode> out;
  if (!list_->selectionModel())
    return out;
  auto rows = list_->selectionModel()->selectedRows(0);
  std::sort(rows.begin(), rows.end(), [](const QModelIndex &a, const QModelIndex &b) {
    return a.row() < b.row();
  });
  out.reserve(rows.size());
  for (const auto &index : rows) {
    const auto source = proxy_->mapToSource(index);
    const auto node = model_->index(source.row(), 0).data(Qt::UserRole).value<quesail::CatalogNode>();
    if (!node.object.isEmpty() || !node.name.isEmpty())
      out << node;
  }
  return out;
}
void ObjectsPane::setBusy(bool value) {
  busy_ = value;
  updateSelection();
}
void ObjectsPane::updateSelection() {
  const auto node = selectedNode();
  const bool selected =
      QStringList{"table", "view", "materializedView", "function", "procedure", "trigger", "sequence", "package", "builtin", "mongoCollection", "redisKey"}.contains(node.kind);
  open_->setEnabled(!busy_ && selected);
  const bool specialView=driver_==quesail::DatabaseKind::ClickHouse && node.kind=="view" && !node.detail.isEmpty() && node.detail!="View";
  const bool metadataOnly=(driver_==quesail::DatabaseKind::SQLite && node.kind=="builtin") || (quesail::isRoutineObject(node.kind) && !quesail::supportsSourceDesign(driver_,node.kind) && quesail::supportsObjectProperties(driver_,node.kind));
  const bool mvDef = node.kind == "materializedView" && quesail::supportsSourceDesign(driver_, "materializedView");
  design_->setText(quesail::trText(node.kind=="sequence" ? QStringLiteral("参数") : (node.kind == "materializedView" && !mvDef) || metadataOnly ? QStringLiteral("属性") : definitionOnly_ ? QStringLiteral("定义") : QStringLiteral("设计")));
  design_->setEnabled(!busy_ && selected && !specialView && (writable_ || definitionOnly_ || metadataOnly || node.kind=="sequence" || node.kind == "materializedView" || (node.kind=="view" && quesail::supportsSourceDesign(driver_,"view"))));
  remove_->setEnabled(!busy_ && writable_ && selected && !specialView && !metadataOnly && !quesail::isPackageMember(node) && !((driver_==quesail::DatabaseKind::Inceptor || driver_==quesail::DatabaseKind::ArgoDb) && node.tableProperties.value("routineOverloads").toInt()>1));
  create_->setEnabled(!busy_ && (writable_ || olapTableCreate_) && contextAvailable_);
  connection_->setEnabled(!busy_ && connection_->count() > 0);
  scope_->setEnabled(!busy_ && scope_->count() > 0 &&
                     (scope_->count() > 1 || scope_->itemData(0).isValid()));
  refresh_->setEnabled(!busy_ && !profileId.isEmpty());
  const bool changed = !sameObject(node, inspectedNode_);
  const bool propertiesChanged = node.tableProperties != inspectedNode_.tableProperties ||
                                 node.detail != inspectedNode_.detail;
  inspectedNode_ = node;
  if (changed) resetInspection();
  if (changed || propertiesChanged || inspectorName_->text().isEmpty()) updateProperties();
  scheduleDefinition();
}

void ObjectsPane::updateProperties() {
  while (properties_->rowCount()) properties_->removeRow(0);
  const auto &node = inspectedNode_;
  if (node.name.isEmpty()) {
    inspectorIcon_->clear();
    inspectorIcon_->hide();
    inspectorName_->setText(quesail::trText(QStringLiteral("选择对象")));
    inspectorScope_->clear();
    return;
  }
  inspectorIcon_->setPixmap(quesail::ui::objectIcon(node.kind).pixmap(24, 24));
  inspectorIcon_->show();
  inspectorName_->setText(node.name);
  inspectorName_->setToolTip(node.name);
  inspectorScope_->setText(kindTitle(node.kind));
  QSet<QString> shown;
  const auto add = [&](const QString &title, const QString &value) {
    if (shown.contains(title)) return;
    shown.insert(title);
    auto *key = inspectionLabel("objectPropertyKey");
    key->setText(quesail::trText(title));
    auto *text = inspectionLabel("objectPropertyValue");
    text->setProperty("i18nSkip", true);
    const auto detail = std::find_if(inspectedDetails_.properties.cbegin(), inspectedDetails_.properties.cend(),
        [&](const auto& property) { return property.first==title && !property.second.isEmpty(); });
    text->setText(value.isEmpty() && detail!=inspectedDetails_.properties.cend() ? detail->second : value);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (title == "目录行数")
      text->setToolTip(quesail::trText(QStringLiteral("来自数据库目录的统计，InnoDB 等引擎可能返回估算值。")));
    properties_->addRow(key, text);
  };
  add("连接", connectionName_);
  add("数据库", node.database);
  if (node.schema.isEmpty() || node.schema != node.database) add("Schema", node.schema);
  if (node.kind == "trigger") {
    add("所属对象", triggerTargetName(node));
    add("触发动作", triggerActionText(node));
    add("状态", triggerStatusText(node));
  }
  if (node.kind != "table") add("注释", node.comment);
  if (node.kind == "table") {
    auto *heading = inspectionLabel("objectPropertySection");
    heading->setText(quesail::trText(QStringLiteral("表统计与存储")));
    properties_->addRow(heading);
    for (const auto &field : quesail::catalogTableFields())
      add(QString::fromUtf8(field.label), quesail::catalogTableValue(field, node.tableProperties.value(field.key), true));
  } else if (node.kind != "trigger") {
    add("说明 / 参数", node.detail);
  }
  for (const auto &property : inspectedDetails_.properties) {
    const auto &key = property.first;
    if (key != "名称" && key != "对象类型" && key != "连接" && key != "数据库" && key != "Schema" &&
        !(node.kind == "table" && key == "所属表") &&
        !(node.kind == "trigger" && key == "所属表"))
      add(key, property.second);
  }
}

void ObjectsPane::resetInspection() {
  detailsTimer_.stop();
  detailsRequest_.clear();
  inspectedDetails_ = {};
  detailsLoaded_ = false;
  definition_->setSourceSql({});
  definitionStatus_->clear();
}

void ObjectsPane::scheduleDefinition() {
  const bool selected = !inspectedNode_.object.isEmpty() || !inspectedNode_.name.isEmpty();
  const bool supported = selected && quesail::supportsObjectProperties(driver_, inspectedNode_.kind);
  reloadDefinition_->setEnabled(supported && detailsRequest_.isEmpty() && !busy_);
  if (!supported) {
    definition_->setPlaceholderText(quesail::trText(selected ? QStringLiteral("此对象没有可预览的定义") : QStringLiteral("选择对象查看定义")));
    detailsTimer_.stop();
  } else if (!detailsLoaded_ && detailsRequest_.isEmpty()) {
    definition_->setPlaceholderText(quesail::trText(QStringLiteral("正在准备对象定义…")));
    if (inspector_->currentIndex() == 1 && isVisible() && !busy_ && !detailsTimer_.isActive())
      detailsTimer_.start();
  }
}

void ObjectsPane::requestDefinition() {
  if (inspector_->currentIndex() != 1 || !isVisible() || busy_ || detailsLoaded_ ||
      !detailsRequest_.isEmpty() || !quesail::supportsObjectProperties(driver_, inspectedNode_.kind)) return;
  detailsRequest_ = QUuid::createUuid().toString(QUuid::Id128);
  definitionStatus_->setText(quesail::trText(QStringLiteral("正在读取…")));
  reloadDefinition_->setEnabled(false);
  const auto node = inspectedNode_;
  const auto request = detailsRequest_;
  emit detailsRequested(node, request);
}

void ObjectsPane::showDetails(const QString &request, const quesail::CatalogObjectDetails &details) {
  if (request != detailsRequest_) return;
  detailsRequest_.clear();
  detailsLoaded_ = true;
  inspectedDetails_ = details;
  definition_->setSourceSql(details.sql);
  definition_->setPlaceholderText(quesail::trText(QStringLiteral("未取得独立的 SQL 定义")));
  const auto notice = details.cancelled ? quesail::trText(QStringLiteral("读取已取消"))
                    : details.error.isEmpty() ? details.warning : details.error;
  definitionStatus_->setText(notice.left(360));
  definitionStatus_->setToolTip(notice);
  updateProperties();
  scheduleDefinition();
}

void ObjectsPane::showEvent(QShowEvent *event) {
  WorkspacePane::showEvent(event);
  scheduleDefinition();
}

void ObjectsPane::changeEvent(QEvent *event) {
  WorkspacePane::changeEvent(event);
  if (event && event->type() == QEvent::LanguageChange) {
    retranslateHeaders();
    updateSelection();
    updateProperties();
    scheduleDefinition();
    updateCount();
  }
}
QJsonObject ObjectsPane::sessionState() const {
  return {{"kind", "objects"},         {"profileId", profileId},
          {"database", database},      {"folderKind", folder.kind},
          {"folderName", folder.name}, {"schema", folder.schema},
          {"key", folder.key}};
}

void ObjectsPane::updateCount() {
  if (!contextAvailable_) {
    count_->setText(quesail::trText(scope_->count() > 1 ? QStringLiteral("请选择数据库或 Schema 下的对象目录")
                                                       : QStringLiteral("对象目录未就绪，点击刷新读取连接或 Schema")));
    return;
  }
  count_->setText(!loaded_
                      ? quesail::trText(QStringLiteral("目录尚未加载；点击刷新读取对象"))
                      : quesail::trText(QString("显示 %1 / %2 个对象%3"))
                            .arg(proxy_->rowCount())
                            .arg(total_)
                            .arg(truncated_ ? quesail::trText(QStringLiteral(" · 目录已达到显示上限")) : QString()));
}
