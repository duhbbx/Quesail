#include "estimated_plan_view.hpp"
#include "quesail/i18n.hpp"
#include "editor.hpp"
#include "components.hpp"
#include "search_highlights.hpp"
#include "result_grid.hpp"
#include <QAbstractTableModel>
#include <QApplication>
#include <QBuffer>
#include <QButtonGroup>
#include <QClipboard>
#include <QEvent>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHeaderView>
#include <QImage>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include "message_dialog.hpp"
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <cmath>
#include <iterator>
namespace {
constexpr int nodeRole=Qt::UserRole+3;
QString number(const std::optional<double> &value) {
  return value?QString::number(*value,'g',10):QString::fromUtf8("—");
}
QString serverId(const quesail::EstimatedPlanNode &n) {
  for(auto it=n.properties.begin();it!=n.properties.end();++it)
    if(it.key().compare("NodeId",Qt::CaseInsensitive)==0 || it.key().compare("ID",Qt::CaseInsensitive)==0)return it.value();
  return {};
}
QString searchable(const quesail::EstimatedPlanNode &n) {
  auto text=n.operation+"\n"+n.object+"\n"+n.index+"\n"+n.alias;
  for(auto it=n.properties.begin();it!=n.properties.end() && text.size()<32768;++it)text+="\n"+it.key()+":"+it.value();
  return text.left(32768);
}
QString preview(const QByteArray &bytes) {
  auto text=QString::fromUtf8(bytes.left(256*1024));
  if(bytes.size()>256*1024)text+="\n\n……界面只预览前 256 KiB，导出原始文档可保留完整内容。";
  return text;
}
} // namespace
// One virtual row per visible operator; no per-cell widgets or copies of plans.
class FlatPlanModel final:public QAbstractTableModel {
  const quesail::EstimatedPlan *plan_;
  QVector<int> ids_,parents_;
  QVector<QString> search_;
  double maxCost_ = 0.0;
public:
  FlatPlanModel(const quesail::EstimatedPlan *plan,QObject *owner):QAbstractTableModel(owner),plan_(plan){}
  void reset(QVector<int> ids={},QVector<int> parents={},QVector<QString> search={}, double maxCost = 0.0) {
    beginResetModel();ids_=std::move(ids);parents_=std::move(parents);search_=std::move(search);maxCost_=maxCost;endResetModel();
  }
  int rowCount(const QModelIndex &parent={})const override{return parent.isValid()?0:ids_.size();}
  int columnCount(const QModelIndex &parent={})const override{return parent.isValid()?0:12;}
  QVariant headerData(int section,Qt::Orientation orientation,int role)const override {
    if(role!=Qt::DisplayRole && role!=Qt::UserRole)return {};
    static const QStringList labels={"算子","对象","估计行数","服务端 COST","估计时间（μs）","行宽（字节）","索引","别名","启动成本","节点 ID","父节点 ID","服务端 ID"};
    return orientation==Qt::Horizontal && section>=0 && section<labels.size()?QVariant(quesail::trText(labels[section])):QVariant(section+1);
  }
  void notifyHeadersChanged() {
    emit headerDataChanged(Qt::Horizontal, 0, columnCount() - 1);
  }
  QVariant data(const QModelIndex &index,int role)const override {
    if(!index.isValid() || index.row()<0 || index.row()>=ids_.size() || ids_[index.row()]>=plan_->nodes.size())return {};
    const auto id=ids_[index.row()];const auto &n=plan_->nodes[id];
    if(role==nodeRole)return id;
    if(role==Qt::UserRole+1 || role==Qt::ToolTipRole)return search_.value(index.row());
    if (role == Qt::ForegroundRole || role == Qt::BackgroundRole) {
      if (index.column() == 0 || index.column() == 3) {
        const auto sev = EstimatedPlanView::classifyPlanNode(n, maxCost_);
        if (sev != EstimatedPlanView::PlanNodeSeverity::Neutral) {
          const bool dark = QApplication::instance() &&
              QApplication::palette().color(QPalette::Window).lightness() < 128;
          const QColor color = role == Qt::ForegroundRole
              ? EstimatedPlanView::severityForeground(sev, dark)
              : EstimatedPlanView::severityBackground(sev, dark);
          if (color.isValid())
            return color;
        }
      }
      return {};
    }
    if(role==Qt::TextAlignmentRole && (index.column()==2 || index.column()==3 || index.column()==4 || index.column()==5 || index.column()>=8))return int(Qt::AlignRight|Qt::AlignVCenter);
    if(role!=Qt::DisplayRole && role!=Qt::UserRole && role!=Qt::UserRole+2)return {};
    const bool display=role==Qt::DisplayRole;
    auto numeric=[&](std::optional<double> value)->QVariant{return display?QVariant(number(value)):value?QVariant(*value):QVariant{};};
    switch(index.column()) {
    case 0:return n.operation;
    case 1:return n.object;
    case 2:return numeric(n.rows);
    case 3:return numeric(n.totalCost);
    case 4:return numeric(n.estimatedTimeUs);
    case 5:return numeric(n.rowBytes);
    case 6:return n.index;
    case 7:return n.alias;
    case 8:return numeric(n.startupCost);
    case 9:return id;
    case 10:return parents_.value(index.row(),-1)<0?QVariant{}:QVariant(parents_[index.row()]);
    case 11:return serverId(n);
    }
    return {};
  }
};
EstimatedPlanView::EstimatedPlanView(QWidget *parent):QWidget(parent) {
  using Icon = quesail::ui::QuickActionIcon;
  setObjectName("estimatedPlanView");
  auto *layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
  auto *bar=new QHBoxLayout;
  quesail::ui::compactToolbarRow(bar, 0, 0, 0);
  status_=new QLabel;status_->setWordWrap(true);status_->setTextFormat(Qt::PlainText);status_->setObjectName("estimatedPlanStatus");bar->addWidget(status_,1);
  copy_=new quesail::ui::Button("复制计划 JSON","copyEstimatedPlan",Icon::Copy);
  save_=new quesail::ui::Button("导出计划","exportEstimatedPlan",Icon::Export);
  raw_=new quesail::ui::Button("导出原始文档","exportRawEstimatedPlan",Icon::Export);
  bar->addWidget(copy_);bar->addWidget(save_);bar->addWidget(raw_);layout->addLayout(bar);
  source_=new QLabel;source_->setWordWrap(true);source_->setTextFormat(Qt::PlainText);source_->setObjectName("estimatedPlanSource");source_->setTextInteractionFlags(Qt::TextSelectableByMouse);layout->addWidget(source_);
  auto *tools=new QHBoxLayout;quesail::ui::compactToolbarRow(tools, 0, 0, 0);auto *modes=new QButtonGroup(this);modes->setExclusive(true);
  const struct {
    const char* title;
    const char* name;
    Icon icon;
  } views[] = {
    {"树形", "planTreeMode", Icon::Model},
    {"表形", "planTableMode", Icon::Tables},
    {"原文", "planRawMode", Icon::Document},
    {"计划请求", "planRequestMode", Icon::Query},
  };
  for (int i = 0; i < static_cast<int>(std::size(views)); ++i) {
    const auto& view = views[i];
    auto *button = new quesail::ui::Button(view.title, view.name, view.icon);
    button->setCheckable(true);
    button->setChecked(i == 0);
    modes->addButton(button, i);
    tools->addWidget(button);
    connect(button,&QToolButton::clicked,this,[this,i]{
      pages_->setCurrentIndex(i);details_->setVisible(i<2 && detailsToggle_->isChecked());detailsToggle_->setEnabled(i<2);search_->setEnabled(i<2);expand_->setEnabled(i==0);collapse_->setEnabled(i==0);
      if(i<2)showNode(selected_);
    });
  }
  search_=new quesail::ui::TextInput;search_->setObjectName("estimatedPlanSearch");search_->setAccessibleName("搜索执行计划");search_->setPlaceholderText("搜索算子、对象、索引或条件…");search_->setClearButtonEnabled(true);tools->addWidget(search_,1);
  search_->addAction(quesail::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
  expand_=new quesail::ui::Button("展开","expandEstimatedPlan",Icon::Unfold);collapse_=new quesail::ui::Button("收起","collapseEstimatedPlan",Icon::Fold);tools->addWidget(expand_);tools->addWidget(collapse_);
  detailsToggle_=new quesail::ui::Button("详情","estimatedPlanToggleDetails",Icon::Info);detailsToggle_->setCheckable(true);detailsToggle_->setToolTip("显示所选算子的详细属性");tools->addWidget(detailsToggle_);
  connect(detailsToggle_,&QToolButton::toggled,this,[this](bool show){details_->setVisible(show && pages_->currentIndex()<2);});
  layout->addLayout(tools);
  split_=new QSplitter;pages_=new QStackedWidget;pages_->setObjectName("estimatedPlanModes");
  tree_=new QTreeView;tree_->setObjectName("estimatedPlanTree");tree_->setUniformRowHeights(true);tree_->setAlternatingRowColors(true);tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  model_=new QStandardItemModel(tree_);model_->setHorizontalHeaderLabels({quesail::trText(QStringLiteral("算子")),quesail::trText(QStringLiteral("对象 / 索引")),quesail::trText(QStringLiteral("估计行数")),quesail::trText(QStringLiteral("服务端 COST")),quesail::trText(QStringLiteral("行宽（字节）")),quesail::trText(QStringLiteral("估计时间（μs）"))});
  proxy_=new QSortFilterProxyModel(tree_);proxy_->setSourceModel(model_);proxy_->setRecursiveFilteringEnabled(true);proxy_->setFilterCaseSensitivity(Qt::CaseInsensitive);proxy_->setFilterKeyColumn(0);proxy_->setFilterRole(Qt::UserRole+1);proxy_->setSortRole(Qt::UserRole+2);
  tree_->setModel(proxy_);tree_->setSortingEnabled(true);tree_->sortByColumn(-1,Qt::AscendingOrder);tree_->header()->resizeSection(0,230);tree_->header()->resizeSection(1,180);pages_->addWidget(tree_);
  table_=new quesail::ui::ObjectGrid;table_->setObjectName("estimatedPlanTable");flat_=new FlatPlanModel(&plan_,table_);
  flatProxy_=new QSortFilterProxyModel(table_);flatProxy_->setSourceModel(flat_);flatProxy_->setFilterCaseSensitivity(Qt::CaseInsensitive);flatProxy_->setFilterKeyColumn(0);flatProxy_->setFilterRole(Qt::UserRole+1);flatProxy_->setSortRole(Qt::UserRole+2);
  table_->setModel(flatProxy_);quesail::ui::configureResultGrid(table_);table_->setSortingEnabled(true);table_->sortByColumn(-1,Qt::AscendingOrder);table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->horizontalHeader()->setMaximumSectionSize(480);
  const int widths[]={220,180,100,110,125,110,160,100,110,85,85,100};
  for(int i=0;i<12;++i)table_->setColumnWidth(i,widths[i]);
  pages_->addWidget(table_);
  auto document=[&](const QString &name){auto *edit=new QPlainTextEdit;edit->setObjectName(name);edit->setReadOnly(true);edit->setLineWrapMode(QPlainTextEdit::NoWrap);edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));pages_->addWidget(edit);return edit;};
  rawDocument_ = document("estimatedPlanRaw");
  request_ = new SqlReadOnlyView;
  request_->setObjectName("estimatedPlanRequest");
  pages_->addWidget(request_->withActions());
  split_->addWidget(pages_);
  details_=new QPlainTextEdit;details_->setReadOnly(true);details_->setObjectName("estimatedPlanDetails");details_->setPlaceholderText("选择算子查看服务端属性；节点 ID 是本界面编号，服务端 ID 单独保留。");split_->addWidget(details_);split_->setStretchFactor(0,3);split_->setStretchFactor(1,2);details_->hide();layout->addWidget(split_,1);
  connect(search_,&QLineEdit::textChanged,this,[this](const QString &text){proxy_->setFilterFixedString(text);flatProxy_->setFilterFixedString(text);if(!text.isEmpty())tree_->expandAll();});
  quesail::ui::bindViewSearchHighlight(tree_, search_);
  quesail::ui::bindViewSearchHighlight(table_, search_);
  connect(expand_,&QToolButton::clicked,tree_,&QTreeView::expandAll);connect(collapse_,&QToolButton::clicked,tree_,&QTreeView::collapseAll);
  connect(tree_->selectionModel(),&QItemSelectionModel::currentChanged,this,[this](const QModelIndex &i){if(pages_->currentIndex()==0)showNode(i.isValid()?i.sibling(i.row(),0).data(Qt::UserRole).toInt():-1);});
  connect(table_->selectionModel(),&QItemSelectionModel::currentChanged,this,[this](const QModelIndex &i){if(pages_->currentIndex()==1)showNode(i.isValid()?i.data(nodeRole).toInt():-1);});
  connect(copy_,&QToolButton::clicked,this,[this]{try{QApplication::clipboard()->setText(QString::fromUtf8(quesail::estimatedPlanJson(plan_)));}catch(const std::exception &e){quesail::ui::MessageDialog::warning(this,"复制失败",QString::fromUtf8(e.what()));}});
  auto exportData=[this](bool raw){try{
    const bool xml=raw && plan_.format.contains("xml");
    const bool text = raw && (plan_.format.endsWith("-text") || plan_.format.endsWith("-fragments"));
    const QString filter = raw
        ? (xml ? QStringLiteral("SQL Server 计划 (*.sqlplan);;XML (*.xml)")
               : (text ? QStringLiteral("文本 (*.txt)") : QStringLiteral("JSON (*.json)")))
        : QStringLiteral("JSON (*.json);;SVG 矢量图 (*.svg);;PNG 图片 (*.png);;HTML 报告 (*.html *.htm)");
    auto path=quesail::ui::chooseExportFile(this,"导出数据库估计计划",exportContext_,raw?"原始执行计划":"执行计划",filter);
    if(path.isEmpty())return;
    QByteArray bytes;
    if (raw) {
      bytes = plan_.raw;
    } else {
      const QString ext = QFileInfo(path).suffix().toLower();
      if (ext == QLatin1String("svg"))
        bytes = quesail::estimatedPlanSvg(plan_);
      else if (ext == QLatin1String("html") || ext == QLatin1String("htm"))
        bytes = quesail::estimatedPlanHtml(plan_);
      else if (ext == QLatin1String("png"))
        bytes = renderPlanPng(plan_);
      else
        bytes = quesail::estimatedPlanJson(plan_);
    }
    QSaveFile file(path);if(!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit())throw std::runtime_error(file.errorString().toStdString());
  }catch(const std::exception &e){quesail::ui::MessageDialog::warning(this,"导出失败",QString::fromUtf8(e.what()));}};
  connect(save_,&QToolButton::clicked,this,[exportData]{exportData(false);});connect(raw_,&QToolButton::clicked,this,[exportData]{exportData(true);});setPlan({});
}

QByteArray EstimatedPlanView::renderPlanPng(const quesail::EstimatedPlan &plan) {
  struct LayoutNode {
    int id = -1;
    double x = 0.0, y = 0.0;
  };
  QVector<LayoutNode> layoutNodes;
  QVector<QPair<int, int>> edges;
  constexpr double nodeW = 228.0, nodeH = 76.0, gapX = 28.0, gapY = 48.0, margin = 24.0;
  QVector<int> roots = plan.roots;
  if (roots.isEmpty() && !plan.nodes.isEmpty())
    roots.append(0);
  QSet<int> visited;
  int leafSlot = 0;
  auto dfs = [&](auto &self, int nodeId, int parentIdx, int depth) -> QPair<double, double> {
    if (nodeId < 0 || nodeId >= plan.nodes.size() || depth > 128 || visited.size() >= 1000 ||
        visited.contains(nodeId))
      return {0.0, 0.0};
    visited.insert(nodeId);
    const int myIdx = layoutNodes.size();
    layoutNodes.append({nodeId, 0.0, 0.0});
    if (parentIdx >= 0)
      edges.append({parentIdx, myIdx});
    double minX = 0.0, maxX = 0.0;
    bool hasChild = false;
    for (int childId : plan.nodes[nodeId].children) {
      if (visited.contains(childId) || childId < 0 || childId >= plan.nodes.size())
        continue;
      const auto span = self(self, childId, myIdx, depth + 1);
      if (!hasChild) {
        minX = span.first;
        maxX = span.second;
        hasChild = true;
      } else {
        minX = qMin(minX, span.first);
        maxX = qMax(maxX, span.second);
      }
    }
    double centerX = 0.0;
    if (!hasChild) {
      centerX = margin + leafSlot++ * (nodeW + gapX) + nodeW * 0.5;
      minX = centerX;
      maxX = centerX;
    } else {
      centerX = (minX + maxX) * 0.5;
    }
    layoutNodes[myIdx].x = centerX - nodeW * 0.5;
    layoutNodes[myIdx].y = margin + depth * (nodeH + gapY);
    return {minX, maxX};
  };
  for (int rootId : roots)
    dfs(dfs, rootId, -1, 0);

  double totalW = nodeW + margin * 2.0;
  double totalH = nodeH + margin * 2.0;
  for (const auto &ln : layoutNodes) {
    totalW = qMax(totalW, ln.x + nodeW + margin);
    totalH = qMax(totalH, ln.y + nodeH + margin);
  }
  const int imgW = qBound(320, int(std::ceil(totalW)), 8192);
  const int imgH = qBound(180, int(std::ceil(totalH)), 8192);
  QImage image(imgW, imgH, QImage::Format_ARGB32_Premultiplied);
  image.fill(QColor(QStringLiteral("#f7fafd")));

  QPainter painter(&image);
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setRenderHint(QPainter::TextAntialiasing, true);
  QFont baseFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
  baseFont.setPointSize(10);
  QFont opFont = baseFont;
  opFont.setBold(true);
  QFont metaFont = baseFont;
  metaFont.setPointSize(9);

  painter.setPen(QPen(QColor(QStringLiteral("#8da6bf")), 1.5));
  painter.setBrush(Qt::NoBrush);
  for (const auto &edge : edges) {
    const auto &p = layoutNodes[edge.first];
    const auto &c = layoutNodes[edge.second];
    const QPointF p1(p.x + nodeW * 0.5, p.y + nodeH);
    const QPointF p2(c.x + nodeW * 0.5, c.y);
    const double midY = (p1.y() + p2.y()) * 0.5;
    QPainterPath path(p1);
    path.cubicTo(QPointF(p1.x(), midY), QPointF(p2.x(), midY), p2);
    painter.drawPath(path);
  }

  if (layoutNodes.isEmpty()) {
    painter.setFont(opFont);
    painter.setPen(QColor(QStringLiteral("#132a40")));
    painter.drawText(QRectF(24, 24, imgW - 48, 40), Qt::AlignLeft | Qt::AlignVCenter,
                     QStringLiteral("暂无可导出的执行计划算子"));
  } else {
    for (const auto &ln : layoutNodes) {
      const auto &n = plan.nodes[ln.id];
      const QRectF box(ln.x, ln.y, nodeW, nodeH);
      painter.setPen(QPen(QColor(QStringLiteral("#bfd1e2")), 1.2));
      painter.setBrush(QColor(QStringLiteral("#ffffff")));
      painter.drawRoundedRect(box, 8.0, 8.0);

      painter.setFont(opFont);
      painter.setPen(QColor(QStringLiteral("#132a40")));
      painter.drawText(QRectF(ln.x + 12.0, ln.y + 8.0, nodeW - 24.0, 20.0),
                       Qt::AlignLeft | Qt::AlignVCenter, n.operation.left(34));

      QString sub = n.object;
      if (!n.index.isEmpty())
        sub += (sub.isEmpty() ? QString() : QStringLiteral(" / ")) + n.index;
      if (sub.isEmpty())
        sub = n.alias;
      painter.setFont(baseFont);
      painter.setPen(QColor(QStringLiteral("#435c74")));
      painter.drawText(QRectF(ln.x + 12.0, ln.y + 29.0, nodeW - 24.0, 18.0),
                       Qt::AlignLeft | Qt::AlignVCenter, sub.left(40));

      const QString metrics = quesail::trText(QStringLiteral("行数: %1  成本: %2"))
          .arg(number(n.rows), number(n.totalCost));
      painter.setFont(metaFont);
      painter.setPen(QColor(QStringLiteral("#5f7489")));
      painter.drawText(QRectF(ln.x + 12.0, ln.y + 49.0, nodeW - 24.0, 18.0),
                       Qt::AlignLeft | Qt::AlignVCenter, metrics);
    }
  }
  painter.end();

  QByteArray pngBytes;
  QBuffer buffer(&pngBytes);
  buffer.open(QIODevice::WriteOnly);
  if (!image.save(&buffer, "PNG") || pngBytes.isEmpty())
    throw std::runtime_error("执行计划 PNG 渲染失败");
  return pngBytes;
}
void EstimatedPlanView::showNode(int id) {
  selected_=id;details_->clear();if(id<0 || id>=plan_.nodes.size())return;
  const auto &n=plan_.nodes[id];auto text=quesail::trText(QString("节点 ID：%1\n服务端 ID：%2\n%3\n对象：%4\n索引：%5\n别名：%6\n估计行数：%7\n启动成本：%8\n累计成本：%9\n行宽：%10\n"))
    .arg(id).arg(serverId(n)).arg(n.operation,n.object,n.index,n.alias,number(n.rows),number(n.startupCost),number(n.totalCost),number(n.rowBytes));
  if(n.estimatedTimeUs)text+=quesail::trText(QStringLiteral("\n估计时间（μs）：%1")).arg(number(n.estimatedTimeUs));
  for(auto it=n.properties.begin();it!=n.properties.end() && text.size()<262144;++it)text+="\n"+it.key()+"："+it.value();details_->setPlainText(text.left(262144));
}
void EstimatedPlanView::setPlan(const quesail::EstimatedPlan &plan) {
  flat_->reset();model_->removeRows(0,model_->rowCount());plan_=plan;search_->clear();details_->clear();selected_=-1;
  rawDocument_->setPlainText(preview(plan_.raw));copy_->setEnabled(plan.complete);save_->setEnabled(plan.complete);raw_->setEnabled(!plan.raw.isEmpty());
  const auto &r=plan_.request;
  QString source;
  if(r.issued)source=quesail::trText(QString("来源：%1数据库计划请求 · 连接：%2 · 数据库：%3%4 · 隔离会话 · %5 ms%6"))
    .arg(quesail::databaseKindName(plan.driver),r.connectionName,r.database,r.schema.isEmpty()?QString{}:quesail::trText(QStringLiteral(" · Schema：%1")).arg(r.schema)).arg(r.elapsedMs).arg(r.received?quesail::trText(QStringLiteral(" · 已收到响应")):quesail::trText(QStringLiteral(" · 未取得完整响应")));
  else source=quesail::trText(plan.raw.isEmpty()?QStringLiteral("尚未取得数据库执行计划"):QStringLiteral("来源：已解析的计划文档，未附在线请求记录"));
  if(r.genericParameters)source+=quesail::trText(QStringLiteral(" · 通用参数计划（按占位符估算）"));
  source_->setText(source);
  QString request=quesail::trText(QStringLiteral("%1\n服务器版本：%2\n请求时间（UTC）：%3\n\n以下为实际交给驱动的计划请求语句；连接初始化 / Schema 设置不在此列表。原 SQL 未作为普通 DML 执行。\n")).arg(source,r.serverVersion,r.requestedAtUtc);
  if(!r.issued)request=quesail::trText(QStringLiteral("没有在线计划请求记录；不能根据导入的文档推断已经连接过数据库。\n"));
  request = "-- " + request.replace('\n', "\n-- ");
  bool truncated = false;
  int i = 0;
  for (const auto &command : r.commands) {
    if (request.size() > 256 * 1024) {
      request += quesail::trText(QStringLiteral("\n-- 界面预览达到上限，完整记录在计划 JSON 导出中。"));
      truncated = true;
      break;
    }
    truncated |= command.size() > 256 * 1024;
    request += quesail::trText(QStringLiteral("\n-- 计划请求 %1\n%2\n")).arg(++i).arg(command.left(256 * 1024));
  }
  request_->setDatabaseKind(plan.driver);
  request_->setSourceSql(request.left(512 * 1024));
  request_->setFormattingEnabled(!truncated && request.size() <= 512 * 1024 && !r.commands.isEmpty());
  const bool h2Text = plan.format == "h2-text" && !plan.raw.isEmpty();
  for (const auto *name : {"planTreeMode", "planTableMode"})
    if (auto *mode = findChild<QToolButton *>(name)) mode->setEnabled(!h2Text);
  if (h2Text) {
    status_->setText(plan.warning);
    pages_->setCurrentIndex(2);
    if (auto *rawMode = findChild<QToolButton *>("planRawMode")) rawMode->setChecked(true);
    details_->hide();
    return;
  }
  if(!plan.complete){status_->setText(plan.warning.isEmpty()?quesail::trText(QStringLiteral("点击“解释”，读取当前数据库的估计执行计划。")):quesail::trText(QStringLiteral("%1；可切换原文或原始结果查看。")).arg(plan.warning));return;}
  double maxCost = 0.0;
  for (const auto &node : plan.nodes) {
    if (!node.totalCost || *node.totalCost <= 0.0)
      continue;
    const QString opUpper = node.operation.toUpper();
    if (plan.nodes.size() > 1 &&
        (opUpper == QLatin1String("SELECT STATEMENT") || opUpper == QLatin1String("UPDATE STATEMENT") ||
         opUpper == QLatin1String("DELETE STATEMENT") || opUpper == QLatin1String("INSERT STATEMENT")))
      continue;
    maxCost = qMax(maxCost, *node.totalCost);
  }
  const bool darkPalette = QApplication::instance() &&
      QApplication::palette().color(QPalette::Window).lightness() < 128;
  struct Work {int id,parentId,depth;QStandardItem *parent;};QVector<Work> work;
  for(auto it=plan.roots.rbegin();it!=plan.roots.rend();++it)work.append({*it,-1,0,model_->invisibleRootItem()});
  QSet<int> seen;QVector<int> ids,parents;QVector<QString> searches;
  while(!work.isEmpty() && seen.size()<1000) {
    const auto w=work.takeLast();if(w.id<0 || w.id>=plan.nodes.size() || w.depth>128 || seen.contains(w.id))continue;seen.insert(w.id);
    const auto &n=plan.nodes[w.id];const auto search=searchable(n);ids.append(w.id);parents.append(w.parentId);searches.append(search);
    QList<QStandardItem*> row;
    for(const auto &text:QStringList{n.operation,n.object+(n.index.isEmpty()?"":" / "+n.index),number(n.rows),number(n.totalCost),number(n.rowBytes),number(n.estimatedTimeUs)}) {
      auto *item=new QStandardItem(text);item->setData(w.id,Qt::UserRole);item->setData(search,Qt::UserRole+1);item->setData(text,Qt::UserRole+2);item->setToolTip(search);row.append(item);
    }
    if(n.rows)row[2]->setData(*n.rows,Qt::UserRole+2);if(n.totalCost)row[3]->setData(*n.totalCost,Qt::UserRole+2);if(n.rowBytes)row[4]->setData(*n.rowBytes,Qt::UserRole+2);if(n.estimatedTimeUs)row[5]->setData(*n.estimatedTimeUs,Qt::UserRole+2);
    const auto sev = classifyPlanNode(n, maxCost);
    if (sev != PlanNodeSeverity::Neutral) {
      const QColor fg = severityForeground(sev, darkPalette);
      const QColor bg = severityBackground(sev, darkPalette);
      for (int colIdx : {0, 3}) {
        if (fg.isValid()) row[colIdx]->setForeground(fg);
        if (bg.isValid()) row[colIdx]->setBackground(bg);
      }
    }
    w.parent->appendRow(row);for(auto it=n.children.rbegin();it!=n.children.rend();++it)work.append({*it,w.id,w.depth+1,row[0]});
  }
  flat_->reset(std::move(ids),std::move(parents),std::move(searches), maxCost);
  status_->setText(quesail::trText(QString("%1 · %2 个算子 · 数据库估计值，COST 不跨库比较%3")).arg(quesail::databaseKindName(plan.driver)).arg(plan.nodes.size()).arg(seen.size()<plan.nodes.size()?quesail::trText(QStringLiteral(" · 界面显示前 1000 个，导出保留完整结果")):QString{}));
  tree_->expandToDepth(3);if(model_->rowCount())tree_->setCurrentIndex(proxy_->index(0,0));
}

void EstimatedPlanView::changeEvent(QEvent *event) {
  QWidget::changeEvent(event);
  if (!event || event->type() != QEvent::LanguageChange)
    return;
  if (model_) {
    model_->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("算子")),
        quesail::trText(QStringLiteral("对象 / 索引")),
        quesail::trText(QStringLiteral("估计行数")),
        quesail::trText(QStringLiteral("服务端 COST")),
        quesail::trText(QStringLiteral("行宽（字节）")),
        quesail::trText(QStringLiteral("估计时间（μs）")),
    });
  }
  if (flat_)
    flat_->notifyHeadersChanged();
}

EstimatedPlanView::PlanNodeSeverity EstimatedPlanView::classifyPlanNode(
    const quesail::EstimatedPlanNode &node, double maxCost) {
  const QString op = node.operation.toUpper();
  const QString options = node.properties.value(QStringLiteral("Options")).toUpper();
  const QString sig = options.isEmpty() ? op : (op + QLatin1Char(' ') + options);
  const bool isRootStatement = op == QLatin1String("SELECT STATEMENT") ||
      op == QLatin1String("UPDATE STATEMENT") || op == QLatin1String("DELETE STATEMENT") ||
      op == QLatin1String("INSERT STATEMENT") || op == QLatin1String("EXPLAIN") ||
      op == QLatin1String("RESULT");

  if (sig.contains(QLatin1String("TABLE ACCESS FULL")) ||
      sig.contains(QLatin1String("FULL TABLE SCAN")) ||
      sig.contains(QLatin1String("SEQ SCAN")) ||
      sig.contains(QLatin1String("TABLE SCAN")) ||
      sig.contains(QLatin1String("CARTESIAN")) ||
      sig.contains(QLatin1String("CROSS JOIN")) ||
      (!isRootStatement && maxCost > 0.0 && node.totalCost && *node.totalCost >= maxCost * 0.70)) {
    return PlanNodeSeverity::Danger;
  }
  if (sig.contains(QLatin1String("SORT")) ||
      sig.contains(QLatin1String("HASH JOIN")) ||
      sig.contains(QLatin1String("NESTED LOOP")) ||
      sig.contains(QLatin1String("FILESORT")) ||
      sig.contains(QLatin1String("TEMPORARY")) ||
      sig.contains(QLatin1String("MATERIALIZE")) ||
      sig.contains(QLatin1String("BITMAP CONVERSION")) ||
      (!isRootStatement && maxCost > 0.0 && node.totalCost && *node.totalCost >= maxCost * 0.35)) {
    return PlanNodeSeverity::Warning;
  }
  if (sig.contains(QLatin1String("INDEX UNIQUE")) ||
      sig.contains(QLatin1String("INDEX RANGE")) ||
      sig.contains(QLatin1String("INDEX SEEK")) ||
      sig.contains(QLatin1String("INDEX ONLY")) ||
      sig.contains(QLatin1String("PRIMARY KEY")) ||
      sig.contains(QLatin1String("ROWID")) ||
      sig.contains(QLatin1String("EQ_REF")) ||
      sig.contains(QLatin1String("CONST"))) {
    return PlanNodeSeverity::Good;
  }
  return PlanNodeSeverity::Neutral;
}

QColor EstimatedPlanView::severityForeground(PlanNodeSeverity severity, bool dark) {
  switch (severity) {
  case PlanNodeSeverity::Danger: return dark ? QColor(QStringLiteral("#fca5a5")) : QColor(QStringLiteral("#991b1b"));
  case PlanNodeSeverity::Warning: return dark ? QColor(QStringLiteral("#fcd34d")) : QColor(QStringLiteral("#92400e"));
  case PlanNodeSeverity::Good: return dark ? QColor(QStringLiteral("#86efac")) : QColor(QStringLiteral("#166534"));
  case PlanNodeSeverity::Neutral: return {};
  }
  return {};
}

QColor EstimatedPlanView::severityBackground(PlanNodeSeverity severity, bool dark) {
  switch (severity) {
  case PlanNodeSeverity::Danger: return dark ? QColor(127, 29, 29, 95) : QColor(QStringLiteral("#fee2e2"));
  case PlanNodeSeverity::Warning: return dark ? QColor(120, 53, 15, 95) : QColor(QStringLiteral("#fef3c7"));
  case PlanNodeSeverity::Good: return dark ? QColor(20, 83, 45, 90) : QColor(QStringLiteral("#dcfce7"));
  case PlanNodeSeverity::Neutral: return {};
  }
  return {};
}
