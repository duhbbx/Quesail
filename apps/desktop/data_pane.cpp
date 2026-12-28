#include "quesail/materialize.hpp"
#include "quesail/i18n.hpp"
#include "quesail/questdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "data_pane.hpp"
#include "data_pane_enhancements.hpp"
#include "data_pane_partition_bar.hpp"
#include "partition_ops_dialog.hpp"
#include "data_pane_json_view.hpp"
#include "data_surface_spec.hpp"
#include "cell_inspector_drawer.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "env_watermark_overlay.hpp"
#include "read_only_guard_dialog.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/query_service.hpp"
#include "fk_inline_preview_popup.hpp"
#include "grid_batch_edit_dialog.hpp"
#include "typed_cell_editor_delegate.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include "search_highlights.hpp"
#include <QActionGroup>
#include <QTableView>
#include <QHeaderView>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QColor>
#include <QFont>
#include <QFontDatabase>
#include <QMenu>
#include "message_dialog.hpp"
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSplitter>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include "ui_motion.hpp"
#include "ui_preferences_cache.hpp"
#include <QUuid>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QRegularExpression>
#include <QShortcut>
#include <QClipboard>
#include <QApplication>
#include <QSignalBlocker>
#include <QSet>
#include <QScopeGuard>
#include <QUuid>
#include <algorithm>
#include <utility>
namespace {
bool nullValue(const QVariant& v){return !v.isValid() || v.isNull();}
bool sameValue(const QVariant& a,const QVariant& b){return nullValue(a)||nullValue(b)?nullValue(a)&&nullValue(b):a.userType()==b.userType() && a==b;}
bool binary(const quesail::TableColumn& column) {
    const auto type = column.type.section('(', 0, 0).trimmed().toUpper();
    const bool blob = type.contains("BLOB") && type != "BLOB SUB_TYPE 1" && type != "BLOB SUB_TYPE TEXT";
    return blob || type == "BYTEA" || type == "BINARY" || type == "VARBINARY" || type == "IMAGE" ||
        column.type.endsWith("FOR BIT DATA", Qt::CaseInsensitive);
}
using Filter = quesail::DataFilter;
const QVector<QPair<QString, Filter>>& filterOperations() {
    static const QVector<QPair<QString, Filter>> operations{
        {"等于", Filter::Equal}, {"不等于", Filter::NotEqual}, {"包含", Filter::Contains},
        {"开头匹配", Filter::StartsWith}, {"小于", Filter::Less}, {"小于等于", Filter::AtMost},
        {"大于", Filter::Greater}, {"大于等于", Filter::AtLeast},
        {"为 NULL", Filter::IsNull}, {"非 NULL", Filter::IsNotNull}
    };
    return operations;
}

bool filterNeedsValue(Filter operation) {
    return operation != Filter::None && operation != Filter::IsNull && operation != Filter::IsNotNull;
}

Filter defaultFilterOpSetting() {
    const int raw = quesail::ui::UiPreferencesCache::instance().value(QStringLiteral("dataPane/defaultFilterOperator"), int(Filter::Equal)).toInt();
    const auto candidate = static_cast<Filter>(raw);
    for (const auto& entry : filterOperations()) {
        if (entry.second == candidate)
            return candidate;
    }
    return Filter::Equal;
}

void saveDefaultFilterOpSetting(Filter op) {
    for (const auto& entry : filterOperations()) {
        if (entry.second == op) {
            quesail::ui::UiPreferencesCache::instance().setValue(QStringLiteral("dataPane/defaultFilterOperator"), int(op));
            return;
        }
    }
}

QVector<QPair<QString, Filter>> orderedFilterOpsList() {
    const auto preferred = defaultFilterOpSetting();
    QVector<QPair<QString, Filter>> ordered;
    const auto& all = filterOperations();
    ordered.reserve(all.size());
    for (const auto& entry : all) {
        if (entry.second == preferred)
            ordered.append(entry);
    }
    for (const auto& entry : all) {
        if (entry.second != preferred)
            ordered.append(entry);
    }
    return ordered;
}

QVector<quesail::DataSortTerm> selectedOrder(const quesail::DataPageRequest& request,
                                             const quesail::TableDefinition& schema) {
    if (!request.order.isEmpty())
        return request.order;
    if (request.sortColumn >= 0 && request.sortColumn < schema.columns.size())
        return {{schema.columns[request.sortColumn].name, request.descending}};
    return {};
}

quesail::ui::ContextSelect* fieldPicker() {
    using Picker = quesail::ui::ContextSelect;
    auto* picker = new Picker(nullptr, Picker::View::FieldList);
    picker->setProperty("elideCurrentText", true);
    return picker;
}

class DataCriteriaDialog final : public quesail::ui::Dialog {
public:
    DataCriteriaDialog(const quesail::TableDefinition& schema, quesail::DataPageRequest request,
                       quesail::DatabaseKind driver, QWidget* parent)
        : Dialog(parent), request_(std::move(request)), driver_(driver),
          iotdbTable_(schema.node.tableProperties.value("iotdbTable",true).toBool()), cql_(quesail::isCqlFamily(driver)) {
        namespace ui = quesail::ui;
        using Icon = ui::QuickActionIcon;
        for (const auto& field : schema.columns) {
            if (!cql_ || quesail::cqlDataFilterColumn(schema, field.name)) filterFields_ << field.name;
            if (!cql_ || quesail::cqlDataSortColumn(schema, field.name)) sortFields_ << field.name;
        }
        cqlPartition_ = schema.node.tableProperties.value("cqlPartitionFields").toStringList();
        setObjectName("dataCriteriaDialog");
        setWindowTitle("筛选与排序");
        resize(720, 500);
        auto* outer = new QVBoxLayout(this);
        outer->setContentsMargins(16, 14, 16, 12);
        auto* scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        outer->addWidget(scroll, 1);
        auto* body = new QWidget;
        auto* layout = new QVBoxLayout(body);
        layout->setContentsMargins(0, 0, 4, 0);
        scroll->setWidget(body);
        if (cql_) {
            auto* hint = new QLabel("为每个分区键设置等于条件。聚簇键可在同一分区内筛选范围与排序。");
            hint->setWordWrap(true);
            layout->addWidget(hint);
        }
        auto* filterHeader = new QHBoxLayout;
        filterHeader->addWidget(new QLabel("筛选条件"));
        filterHeader->addStretch();
        mode_ = new ui::Select;
        mode_->setObjectName("dataCriteriaMatch");
        mode_->setAccessibleName("条件匹配方式");
        mode_->addItems({"满足所有条件（AND）", "满足任一条件（OR）"});
        mode_->setCurrentIndex(request_.matchAny ? 1 : 0);
        filterHeader->addWidget(mode_);
        auto* whereMode = new ui::CheckBox("自定义 WHERE");
        whereMode->setObjectName("useCustomDataWhere");
        whereMode_ = whereMode;
        filterHeader->addWidget(whereMode_);
        layout->addLayout(filterHeader);
        auto* guidedWidget = new QWidget;
        auto* guided = new QVBoxLayout(guidedWidget);
        guided->setContentsMargins(0, 0, 0, 0);
        filterRows_ = new QVBoxLayout;
        guided->addLayout(filterRows_);
        addFilter_ = new ui::Button("添加条件", "addDataCondition", Icon::Add);
        guided->addWidget(addFilter_, 0, Qt::AlignLeft);
        layout->addWidget(guidedWidget);
        where_ = new ui::MultiLineInput;
        where_->setObjectName("customDataWhere");
        where_->setAccessibleName("自定义 WHERE 条件");
        where_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        where_->setPlaceholderText(cql_ ? "例如 partition_id = 42 AND event_id >= 10" :
            "例如 status = 'active' AND qty > 0");
        where_->setPlainText(request_.filterExpression);
        where_->setFixedHeight(120);
        layout->addWidget(where_);
        const auto switchMode = [this, guidedWidget](bool raw) {
            guidedWidget->setVisible(!raw);
            mode_->setVisible(!raw && !cql_);
            where_->setVisible(raw);
        };
        connect(whereMode_, &QCheckBox::toggled, this, switchMode);
        whereMode_->setChecked(!request_.filterExpression.isEmpty());
        switchMode(whereMode_->isChecked());

        auto* sortHeading = new QLabel("排序优先级");
        sortHeading->setContentsMargins(0, 8, 0, 0);
        layout->addWidget(sortHeading);
        sortRows_ = new QVBoxLayout;
        layout->addLayout(sortRows_);
        addSort_ = new ui::Button("添加排序字段", "addDataOrdering", Icon::Add);
        layout->addWidget(addSort_, 0, Qt::AlignLeft);
        layout->addStretch();

        const auto& initial = request_;
        auto filters = initial.filters;
        if (filters.isEmpty() && initial.filter != Filter::None &&
            initial.filterColumn >= 0 && initial.filterColumn < schema.columns.size())
            filters << quesail::DataFilterTerm{schema.columns.at(initial.filterColumn).name, initial.filter, initial.filterValue};
        for (const auto& filter : filters)
            addFilter(filter);
        for (const auto& sort : selectedOrder(initial, schema))
            addSort(sort);
        connect(addFilter_, &QToolButton::clicked, this, [this] { addFilter({}); });
        connect(addSort_, &QToolButton::clicked, this, [this] { addSort({}); });

        feedback_ = new QLabel;
        feedback_->setTextFormat(Qt::PlainText);
        feedback_->setWordWrap(true);
        feedback_->setStyleSheet("color: #9b2828;");
        feedback_->hide();
        outer->addWidget(feedback_);
        auto* buttons = new QDialogButtonBox(this);
        const auto clear = buttons->addButton("清除配置", QDialogButtonBox::ResetRole);
        buttons->addButton("取消", QDialogButtonBox::RejectRole);
        auto* apply = buttons->addButton("应用", QDialogButtonBox::AcceptRole);
        apply->setObjectName("applyDataCriteria");
        outer->addWidget(buttons);
        connect(clear, &QPushButton::clicked, this, [this] {
            for (const auto& row : filters_) delete row.widget;
            for (const auto& row : sorts_) delete row.widget;
            filters_.clear();
            sorts_.clear();
            where_->clear();
            whereMode_->setChecked(false);
            updateButtons();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, this, [this] { applyCriteria(); });
        updateButtons();
    }

    quesail::DataPageRequest request() const { return request_; }

private:
    struct Rule {
        QWidget* widget;
        quesail::ui::Select* field;
        quesail::ui::Select* op;
        QLineEdit* value;
    };
    quesail::DataPageRequest request_;
    quesail::DatabaseKind driver_;
    const bool iotdbTable_;
    bool cql_;
    QStringList filterFields_, sortFields_, cqlPartition_;
    QVBoxLayout *filterRows_, *sortRows_;
    QToolButton *addFilter_, *addSort_;
    quesail::ui::Select* mode_;
    QCheckBox* whereMode_;
    QPlainTextEdit* where_;
    QLabel* feedback_;
    QVector<Rule> filters_, sorts_;

    Rule row(const QString& field, const QStringList& fields, const char* objectName, const QString& fieldLabel) {
        auto* widget = new QWidget;
        widget->setObjectName(objectName);
        auto* controls = new QHBoxLayout(widget);
        controls->setContentsMargins(0, 0, 0, 0);
        controls->setSpacing(5);
        auto* column = fieldPicker();
        column->setObjectName("dataCriteriaField");
        column->setAccessibleName(quesail::trText(fieldLabel));
        column->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        column->setMinimumContentsLength(12);
        for (const auto& choice : fields)
            column->addItem(choice, choice);
        if (!field.isEmpty() && !fields.contains(field))
            column->addItem(field + quesail::trText(QStringLiteral("（已不存在）")), field);
        if (!field.isEmpty())
            column->setCurrentIndex(column->findData(field));
        controls->addWidget(column, 1);
        auto* op = new quesail::ui::Select;
        op->setObjectName("dataCriteriaOperation");
        controls->addWidget(op);
        return {widget, column, op, nullptr};
    }

    void addFilter(const quesail::DataFilterTerm& initial) {
        if (filterFields_.isEmpty() || filters_.size() >= quesail::maxDataFilterTerms)
            return;
        auto filter = row(initial.column, filterFields_, "dataConditionRow", quesail::trText(QStringLiteral("筛选字段")));
        const auto operations = [this, filter](Filter preferred) {
            filter.op->clear();
            const bool partition = cqlPartition_.contains(filter.field->currentData().toString());
            for (const auto& [label, op] : orderedFilterOpsList()) {
                const bool range = op == Filter::Less || op == Filter::AtMost || op == Filter::Greater || op == Filter::AtLeast;
                if (!cql_ || op == Filter::Equal || (!partition && range))
                    filter.op->addItem(label, int(op));
            }
            const auto targetOp = (preferred == Filter::None) ? defaultFilterOpSetting() : preferred;
            filter.op->setCurrentIndex(qMax(0, filter.op->findData(int(targetOp))));
        };
        operations(initial.operation);
        if (cql_) connect(filter.field, qOverload<int>(&QComboBox::currentIndexChanged), filter.widget, [filter, operations] {
            operations(static_cast<Filter>(filter.op->currentData().toInt()));
        });
        filter.op->setAccessibleName("筛选运算符");
        auto* controls = static_cast<QHBoxLayout*>(filter.widget->layout());
        filter.value = new quesail::ui::TextInput;
        filter.value->setObjectName("dataCriteriaValue");
        filter.value->setPlaceholderText("筛选值");
        filter.value->setAccessibleName("筛选值");
        filter.value->setText(initial.value.toString());
        controls->addWidget(filter.value, 2);
        const auto valueEnabled = [filter] {
            filter.value->setEnabled(filterNeedsValue(static_cast<Filter>(filter.op->currentData().toInt())));
        };
        connect(filter.op, qOverload<int>(&QComboBox::currentIndexChanged), filter.value, valueEnabled);
        valueEnabled();
        addRemoveButton(filter, filters_, filterRows_);
        filters_ << filter;
        filterRows_->addWidget(filter.widget);
        updateButtons();
    }

    void addSort(const quesail::DataSortTerm& initial) {
        if (sortFields_.isEmpty() || sorts_.size() >= quesail::maxDataSortTerms)
            return;
        auto sort = row(initial.column, sortFields_, "dataOrderingRow", quesail::trText(QStringLiteral("排序字段")));
        sort.op->setAccessibleName(quesail::trText(QStringLiteral("排序方向")));
        sort.op->addItems({quesail::trText(QStringLiteral("升序")), quesail::trText(QStringLiteral("降序"))});
        sort.op->setCurrentIndex(initial.descending ? 1 : 0);
        auto* controls = static_cast<QHBoxLayout*>(sort.widget->layout());
        using Icon = quesail::ui::QuickActionIcon;
        for (const int delta : {-1, 1}) {
            auto* move = new quesail::ui::Button(delta < 0 ? "上移" : "下移",
                delta < 0 ? "moveDataOrderUp" : "moveDataOrderDown", delta < 0 ? Icon::Up : Icon::Down);
            controls->addWidget(move);
            connect(move, &QToolButton::clicked, this, [this, widget = sort.widget, delta] {
                const auto from = sortRows_->indexOf(widget);
                const auto to = from + delta;
                if (from < 0 || to < 0 || to >= sorts_.size()) return;
                sorts_.move(from, to);
                sortRows_->removeWidget(widget);
                sortRows_->insertWidget(to, widget);
                updateButtons();
            });
        }
        addRemoveButton(sort, sorts_, sortRows_);
        sorts_ << sort;
        sortRows_->addWidget(sort.widget);
        updateButtons();
    }

    void addRemoveButton(const Rule& rule, QVector<Rule>& rules, QVBoxLayout* layout) {
        auto* remove = new quesail::ui::Button("移除", "removeDataCriterion", quesail::ui::QuickActionIcon::Remove);
        rule.widget->layout()->addWidget(remove);
        connect(remove, &QToolButton::clicked, this, [this, &rules, layout, widget = rule.widget] {
            const auto it = std::find_if(rules.begin(), rules.end(), [widget](const auto& row) { return row.widget == widget; });
            if (it != rules.end()) rules.erase(it);
            widget->hide();
            layout->removeWidget(widget);
            widget->deleteLater();
            updateButtons();
        });
    }

    void updateButtons() {
        addFilter_->setEnabled(!filterFields_.isEmpty() && filters_.size() < quesail::maxDataFilterTerms);
        addSort_->setEnabled(!sortFields_.isEmpty() && sorts_.size() < quesail::maxDataSortTerms);
        for (int i = 0; i < sorts_.size(); ++i) {
            sorts_[i].widget->findChild<QToolButton*>("moveDataOrderUp")->setEnabled(i > 0);
            sorts_[i].widget->findChild<QToolButton*>("moveDataOrderDown")->setEnabled(i + 1 < sorts_.size());
        }
    }

    void applyCriteria() {
        QVector<quesail::DataFilterTerm> filters;
        QVector<quesail::DataSortTerm> order;
        QSet<QString> sorted;
        const auto notify = [this](const QString& message) { feedback_->setText(message); feedback_->show(); };
        QString expression;
        if (whereMode_->isChecked()) {
            try {
                expression = quesail::dataWhereExpression(driver_, where_->toPlainText(),iotdbTable_);
            } catch (const std::exception& error) {
                notify(QString::fromUtf8(error.what()));
                where_->setFocus();
                return;
            }
        }
        for (const auto& filter : filters_) {
            const auto name = filter.field->currentData().toString();
            if (expression.isEmpty() && !filterFields_.contains(name)) {
                notify("筛选条件中有字段已不存在，请重新选择。");
                return;
            }
            filters << quesail::DataFilterTerm{name, static_cast<Filter>(filter.op->currentData().toInt()),
                                              filter.value->text()};
        }
        for (const auto& sort : sorts_) {
            const auto name = sort.field->currentData().toString();
            if (!sortFields_.contains(name) || sorted.contains(name)) {
                notify("排序字段必须存在，且每个字段只能使用一次。");
                return;
            }
            sorted.insert(name);
            order << quesail::DataSortTerm{name, sort.op->currentIndex() == 1};
        }
        request_.filters = std::move(filters);
        request_.filterExpression = std::move(expression);
        request_.order = std::move(order);
        request_.matchAny = !cql_ && mode_->currentIndex() == 1;
        request_.filterColumn = request_.sortColumn = -1;
        request_.filter = Filter::None;
        request_.filterValue.clear();
        request_.descending = false;
        request_.offset = 0;
        request_.afterKey.clear();
        request_.cqlCursor.clear();
        accept();
    }
};

quesail::ui::TypedCellEditorDelegate *makeTypedDelegate(
    QAbstractItemView *view, DataGridModel *model, quesail::DatabaseKind driver, QObject *parent) {
    auto *d = new quesail::ui::TypedCellEditorDelegate(view, parent);
    d->setDialect(driver);
    d->setColumnSpecProvider([model, driver](int col) {
        if (!model || col < 0 || col >= int(model->schema.columns.size()))
            return quesail::CellEditorSpec{};
        const auto &c = model->schema.columns.at(col);
        const bool fk = !quesail::findOutgoingFkJumps(model->schema, c.name, QVariant(), driver).isEmpty();
        return quesail::classifyColumnEditorSpec(c, driver, fk);
    });
    d->setForeignKeyProvider([model, driver](int col, const QVariant &val) -> std::optional<quesail::FkJumpTarget> {
        if (!model || col < 0 || col >= int(model->schema.columns.size())) return std::nullopt;
        const auto jumps = quesail::findOutgoingFkJumps(model->schema, model->schema.columns.at(col).name, val, driver);
        if (jumps.isEmpty()) return std::nullopt;
        return jumps.first();
    });
    return d;
}

void appendDataEditActions(QMenu& menu, DataGridModel& model, const QModelIndex& index,
                           quesail::DatabaseKind driver, const QModelIndexList& selected = {}) {
    if (!(index.flags() & Qt::ItemIsEditable)) return;
    using Icon = quesail::ui::QuickActionIcon;
    if (driver != quesail::DatabaseKind::ManticoreSearch)
        quesail::ui::addIconAction(menu, Icon::Erase, "设为 NULL", &model,
                                  [&model, index] { model.setData(index, QVariant{}); });
    auto* restoreOne = quesail::ui::addIconAction(menu, Icon::Undo, "还原单元格", &model,
                                                  [&model, index] { model.restoreCell(index); });
    restoreOne->setEnabled(model.isCellModified(index));
    if (selected.size() > 1) {
        int modifiedCount = 0;
        QSet<QPair<int, int>> seen;
        QVector<quesail::GridBatchCellInput> batchCells;
        for (const auto& cell : selected) {
            if (!cell.isValid() || !(cell.flags() & Qt::ItemIsEditable)) continue;
            const auto key = qMakePair(cell.row(), cell.column());
            if (seen.contains(key)) continue;
            seen.insert(key);
            if (model.isCellModified(cell)) ++modifiedCount;
            batchCells.append({cell.row(), cell.column(), cell.data(Qt::EditRole),
                               model.headerData(cell.column(), Qt::Horizontal, Qt::UserRole).toString()});
        }
        if (batchCells.size() > 1) {
            auto* batchAct = quesail::ui::addIconAction(menu, Icon::Edit, "批量编辑选中单元格", &model,
                [&model, batchCells, driver] {
                    quesail::ui::GridBatchEditDialog dlg(batchCells, driver, qobject_cast<QWidget*>(QApplication::activeWindow()));
                    if (dlg.exec() != QDialog::Accepted) return;
                    for (const auto& diff : dlg.resultPlan().diffs) {
                        if (diff.changed && !diff.skipped)
                            model.setData(model.index(diff.row, diff.column), diff.afterValue);
                    }
                });
            batchAct->setObjectName(QStringLiteral("dataBatchEditCellsAction"));
        }
        if (modifiedCount > 0) {
            quesail::ui::addIconAction(menu, Icon::Undo, "还原所选单元格", &model,
                                       [&model, selected] { model.restoreCells(selected); });
        }
    }
    if (model.canUseDefault(index))
        quesail::ui::addIconAction(menu, Icon::Check, "使用默认值", &model,
                                  [&model, index] { model.useDefault(index); });
}

QVector<int> selectedDataRows(const QTableView& grid) {
    QSet<int> rows;
    for (const auto& range : grid.selectionModel()->selection())
        for (int row = range.top(); row <= range.bottom(); ++row)
            rows.insert(row);
    if (rows.isEmpty() && grid.currentIndex().isValid())
        rows.insert(grid.currentIndex().row());
    return QVector<int>(rows.cbegin(), rows.cend());
}

QColor blendThemeColor(const QColor& base, const QColor& accent, qreal ratio) {
    const qreal t = qBound<qreal>(0.0, ratio, 1.0);
    return QColor::fromRgbF(
        base.redF() * (1.0 - t) + accent.redF() * t,
        base.greenF() * (1.0 - t) + accent.greenF() * t,
        base.blueF() * (1.0 - t) + accent.blueF() * t);
}
}

CachedQueryRowsEditor::CachedQueryRowsEditor(quesail::ui::ObjectGrid& grid, const ResultModel& result,
                                           quesail::QueryService& service, const quesail::ConnectionProfile& profile,
                                           const quesail::EditableQuerySnapshot& snapshot,
                                           ResolveProfile resolveProfile)
    : grid_(grid), service_(service), driver_(profile.driver), resolveProfile_(std::move(resolveProfile)),
      model_(new DataGridModel(this)), tableName_(snapshot.table.node.object),
      baseRowCount_(result.result().rows.size()), hasVersions_(!snapshot.versions.isEmpty()) {
    namespace ui = quesail::ui;
    using Icon = ui::QuickActionIcon;
    setObjectName("queryResultEditor");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* strip = new ui::OverflowStrip;
    strip->setObjectName("queryResultEditToolbar");
    strip->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto* tools = strip->row();
    insert_ = new ui::Button("新增记录", "insertCachedQueryRow", Icon::Add);
    duplicate_ = new ui::Button("复制行", "duplicateCachedQueryRow", Icon::Copy);
    duplicate_->setToolTip("复制当前选中记录为待提交的新行（跳过自增列与生成列）");
    paste_ = new ui::Button("粘贴新行", "pasteCachedQueryRows", Icon::Import);
    paste_->setToolTip("从剪贴板解析制表符或逗号分隔的多行数据并粘贴为待提交新行");
    const bool quest = driver_ == quesail::DatabaseKind::QuestDb;
    remove_ = new ui::Button(quest ? "移除新增草稿" : "删除所选行", "deleteCachedQueryRows", Icon::Remove);
    commit_ = new ui::Button("提交修改", "commitCachedQueryRows", Icon::Check);
    ui::setButtonIcon(commit_, Icon::Check, QColor(quesail::activeThemeSpec().colors.textSelected));
    commit_->setProperty("primary", true);
    discard_ = new ui::Button("放弃修改", "discardCachedQueryRows", Icon::Undo);
    inspectCell_ = new ui::Button("查看单元格", "viewCachedQueryCell", Icon::Views);
    refresh_ = new ui::Button("刷新", "refreshCachedQueryRows", Icon::Refresh);
    openSource_ = new ui::Button("在数据页打开", "openCachedQuerySourceTable", Icon::Tables);
    openSource_->setToolTip("在完整表数据视图中打开源表");
    stop_ = new ui::Button("停止", "stopCachedQueryCommit", Icon::Stop);
    for (auto* button : {insert_, duplicate_, paste_, remove_, commit_, discard_, inspectCell_, refresh_, openSource_, stop_})
        tools->addWidget(button);
    tools->addStretch();
    strip->complete({insert_, duplicate_, paste_, remove_, commit_, discard_, inspectCell_, refresh_, openSource_, stop_});
    layout->addWidget(strip);

    quesail::DataPageResult page;
    page.schema = snapshot.table;
    page.result = result.currentPageResult();
    sourceRows_.reserve(result.rowCount());
    for (int row = 0; row < result.rowCount(); ++row) {
        const int srcRow = result.sourceRow(row);
        sourceRows_ << srcRow;
        if (!snapshot.versions.isEmpty())
            page.versions << snapshot.versions.value(srcRow);
    }
    model_->rowNumberOffset = result.pageStartRow();
    const auto& table = page.schema;
    const bool trino = driver_ == quesail::DatabaseKind::Dremio || quesail::isTrinoFamily(driver_);
    const bool streaming = quesail::isStreamingSql(driver_);
    page.editable = !(quest || trino || streaming);
    if (driver_ == quesail::DatabaseKind::RisingWave) {
        page.canInsertSingleRow = quesail::canInsertRisingWaveRows(profile, table);
        page.canUpdateSingleRow = quesail::canChangeRisingWaveRows(profile, table);
    } else if (driver_ == quesail::DatabaseKind::Materialize) {
        page.canInsertSingleRow = page.canUpdateSingleRow = quesail::canEditMaterializeRows(profile, table);
    }
    if (trino) {
        page.canInsertSingleRow = table.node.tableProperties.contains("trinoIcebergVersion") ||
            table.node.tableProperties.contains("prestoDataDdl") ||
            table.node.tableProperties.value("dremioIceberg").toBool();
        page.canUpdateSingleRow = table.node.tableProperties.contains("dremioSnapshot") ||
            (driver_ == quesail::DatabaseKind::Trino && page.canInsertSingleRow &&
             snapshot.versions.size() == result.result().rows.size());
    }
    if (quest) {
        page.canInsertSingleRow = quesail::canInsertQuestDbRows(profile, table);
        page.canUpdateSingleRow = quesail::canUpdateQuestDbRow(profile, table);
    }
    model_->setShowColumnComments(result.showColumnComments());
    model_->setTypeColorCodingEnabled(result.typeColorCodingEnabled());
    model_->setPage(page);
    connect(insert_, &QToolButton::clicked, this, [this] {
        finishCellEditing();
        const int row = model_->rowCount();
        model_->addRow();
        focusNewInsertedRow(row);
    });
    connect(duplicate_, &QToolButton::clicked, this, [this] {
        finishCellEditing();
        const int firstNew = model_->rowCount();
        const int added = model_->duplicateRows(selectedRows());
        if (added > 0)
            focusNewInsertedRow(firstNew);
    });
    connect(paste_, &QToolButton::clicked, this, &CachedQueryRowsEditor::pasteClipboardRows);
    connect(remove_, &QToolButton::clicked, this, [this] {
        finishCellEditing();
        model_->deleteRows(selectedRows());
    });
    connect(discard_, &QToolButton::clicked, this, [this] {
        finishCellEditing();
        model_->discard();
        if (!stale_) {
            preserveStatusMessage_ = true;
            setStatusText(quesail::trText(QStringLiteral("已放弃未提交的修改。")));
        }
    });
    connect(commit_, &QToolButton::clicked, this, &CachedQueryRowsEditor::commit);
    connect(inspectCell_, &QToolButton::clicked, this, [this] {
        if (grid_.currentIndex().isValid())
            quesail::ui::inspectCell(&grid_, grid_.currentIndex());
    });
    connect(refresh_, &QToolButton::clicked, this, [this] {
        if (!busy() && !dirty())
            emit refreshRequested();
    });
    connect(openSource_, &QToolButton::clicked, this, [this] {
        if (!busy())
            emit openSourceTableRequested();
    });
    connect(stop_, &QToolButton::clicked, this, [this] {
        if (requestId_.isEmpty()) return;
        service_.cancel();
        preserveStatusMessage_ = true;
        setStatusText(quesail::trText(QStringLiteral("正在停止提交…")));
    });
    connect(model_, &DataGridModel::pendingChanged, this, [this] {
        preserveStatusMessage_ = false;
        updateActions();
    });
    connect(&service_, &quesail::QueryService::dataCommitCompleted, this, &CachedQueryRowsEditor::finish);
    updateStatusSummary();
}

void CachedQueryRowsEditor::focusNewInsertedRow(int firstRow) {
    if (firstRow < 0 || firstRow >= model_->rowCount())
        return;
    for (int column = 0; column < model_->columnCount(); ++column) {
        const auto index = model_->index(firstRow, column);
        if (!grid_.isColumnHidden(column) && (index.flags() & Qt::ItemIsEditable)) {
            grid_.setCurrentIndex(index);
            grid_.scrollTo(index);
            grid_.setFocus();
            return;
        }
    }
    grid_.scrollToBottom();
}

void CachedQueryRowsEditor::setStatusText(const QString& text) {
    if (statusText_ == text)
        return;
    statusText_ = text;
    emit statusTextChanged(statusText_);
}

void CachedQueryRowsEditor::setCommittedStatus(const QString& text) {
    preserveStatusMessage_ = true;
    setStatusText(text);
}

void CachedQueryRowsEditor::setRefreshing(bool refreshing, const QString& status) {
    refreshing_ = refreshing;
    if (!status.isEmpty()) {
        preserveStatusMessage_ = true;
        setStatusText(status);
    }
    updateActions();
    emit activityChanged();
}

void CachedQueryRowsEditor::pasteClipboardRows() {
    if (busy() || stale_ || !model_->canAddRow())
        return;
    finishCellEditing();
    const QString clipText = QApplication::clipboard() ? QApplication::clipboard()->text() : QString{};
    const auto parsedRows = DataGridModel::parseTabularClipboardRows(clipText);
    if (parsedRows.isEmpty()) {
        preserveStatusMessage_ = true;
        setStatusText(quesail::trText(QStringLiteral("剪贴板中没有可粘贴的表格数据。")));
        return;
    }
    const int firstNew = model_->rowCount();
    const int pasted = model_->pasteRowsAsNew(parsedRows, false);
    if (pasted > 0) {
        preserveStatusMessage_ = true;
        setStatusText(quesail::trText(QStringLiteral("已粘贴 %1 条新行（待提交）")).arg(pasted));
        focusNewInsertedRow(firstNew);
    }
}

void CachedQueryRowsEditor::updateStatusSummary() {
    if (stale_ || !requestId_.isEmpty() || preserveStatusMessage_)
        return;
    int inserted = 0, modified = 0, deleted = 0;
    for (const auto& row : model_->rows) {
        if (row.state == quesail::DataRowState::Inserted) ++inserted;
        else if (row.state == quesail::DataRowState::Modified) ++modified;
        else if (row.state == quesail::DataRowState::Deleted) ++deleted;
    }
    if (inserted + modified + deleted > 0) {
        setStatusText(quesail::trText(QStringLiteral("待提交：新增 %1 · 修改 %2 · 删除 %3（目标表 %4）"))
                          .arg(inserted).arg(modified).arg(deleted).arg(tableName_));
    } else {
        setStatusText(quesail::trText(QStringLiteral("直接编辑 %1 · 双击单元格修改，支持新增、复制行、粘贴新行与删除"))
                          .arg(tableName_));
    }
}

void CachedQueryRowsEditor::attach() {
    grid_.setItemDelegate(makeTypedDelegate(&grid_, model_, driver_, this));
    connect(grid_.selectionModel(), &QItemSelectionModel::selectionChanged, this, &CachedQueryRowsEditor::updateActions);
    connect(grid_.selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                const auto [r0, r1] = quesail::ui::visibleRowBounds(&grid_);
                if (current.isValid() && current.row() < model_->rows.size() && current.column() < model_->schema.columns.size()) {
                    const auto& row = model_->rows.at(current.row());
                    const bool defaultValue = row.defaulted.contains(current.column()) ||
                        (row.state == quesail::DataRowState::Inserted && !row.touched.contains(current.column()));
                    const auto& value = row.values.at(current.column());
                    model_->setHighlightedMatchValue((defaultValue || nullValue(value)) ? std::nullopt : std::optional<QVariant>(value), r0, r1);
                } else {
                    model_->setHighlightedMatchValue(std::nullopt, r0, r1);
                }
                updateActions();
            });
    updateActions();
}

QVector<int> CachedQueryRowsEditor::selectedRows() const {
    return selectedDataRows(grid_);
}

void CachedQueryRowsEditor::updateActions() {
    const bool idle = !busy();
    const bool editable = idle && !stale_;
    grid_.setEnabled(idle);
    grid_.setEditTriggers(editable ? QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed
                                   : QAbstractItemView::NoEditTriggers);
    insert_->setEnabled(editable && model_->canAddRow());
    const auto rows = selectedRows();
    const bool hasCopyableSource = std::any_of(rows.cbegin(), rows.cend(), [this](int r) {
        return r >= 0 && r < model_->rows.size() &&
               model_->rows.at(r).state != quesail::DataRowState::Deleted;
    });
    if (duplicate_)
        duplicate_->setEnabled(editable && model_->canAddRow() && hasCopyableSource);
    if (paste_)
        paste_->setEnabled(editable && model_->canAddRow());
    bool removable = !rows.isEmpty();
    if (removable && driver_ == quesail::DatabaseKind::QuestDb)
        removable = rows.size() == 1 && model_->rows[rows.front()].state == quesail::DataRowState::Inserted;
    else if (removable && !model_->editable)
        removable = model_->canDeleteStagedRows(rows);
    if (driver_ == quesail::DatabaseKind::Tdengine && !quesail::tdengineCanDelete(model_->schema))
        for (const auto row : rows)
            if (model_->rows[row].state != quesail::DataRowState::Inserted) removable = false;
    remove_->setEnabled(editable && removable);
    const auto state = rows.size() == 1 ? model_->rows[rows.front()].state : quesail::DataRowState::Clean;
    remove_->setText(state == quesail::DataRowState::Inserted || driver_ == quesail::DatabaseKind::QuestDb
        ? quesail::trText(QStringLiteral("移除新增草稿")) : state == quesail::DataRowState::Deleted
        ? quesail::trText(QStringLiteral("撤销删除"))
        : rows.size() > 1 ? quesail::trText(QStringLiteral("删除 %1 行")).arg(rows.size())
                          : quesail::trText(QStringLiteral("删除所选行")));
    commit_->setEnabled(editable && !service_.busy() && dirty());
    discard_->setEnabled(idle && dirty());
    if (inspectCell_)
        inspectCell_->setEnabled(idle && grid_.currentIndex().isValid());
    if (refresh_)
        refresh_->setEnabled(idle && !dirty());
    if (openSource_)
        openSource_->setEnabled(idle);
    stop_->setEnabled(!requestId_.isEmpty());
    updateStatusSummary();
}

void CachedQueryRowsEditor::appendCellActions(QMenu& menu, const QModelIndex& index) {
    if (busy() || stale_)
        return;
    using Icon = quesail::ui::QuickActionIcon;
    menu.addSeparator();
    auto* addAct = quesail::ui::addIconAction(menu, Icon::Add, "新增记录", this, [this] {
        finishCellEditing();
        const int row = model_->rowCount();
        model_->addRow();
        focusNewInsertedRow(row);
    });
    addAct->setEnabled(model_->canAddRow());
    const auto rows = selectedRows();
    const bool hasCopyable = std::any_of(rows.cbegin(), rows.cend(), [this](int r) {
        return r >= 0 && r < model_->rows.size() &&
               model_->rows.at(r).state != quesail::DataRowState::Deleted;
    });
    auto* dupAct = quesail::ui::addIconAction(menu, Icon::Copy, "复制所选行", this, [this] {
        finishCellEditing();
        const int firstNew = model_->rowCount();
        const int added = model_->duplicateRows(selectedRows());
        if (added > 0)
            focusNewInsertedRow(firstNew);
    });
    dupAct->setObjectName(QStringLiteral("duplicateCachedQueryRowsAction"));
    dupAct->setEnabled(model_->canAddRow() && hasCopyable);
    const QString clipText = QApplication::clipboard() ? QApplication::clipboard()->text() : QString{};
    const auto parsedRows = DataGridModel::parseTabularClipboardRows(clipText);
    auto* pasteAct = quesail::ui::addIconAction(menu, Icon::Import, "粘贴为新行", this, &CachedQueryRowsEditor::pasteClipboardRows);
    pasteAct->setObjectName(QStringLiteral("pasteCachedQueryRowsAction"));
    pasteAct->setEnabled(model_->canAddRow() && !parsedRows.isEmpty());
    auto* delAct = quesail::ui::addIconAction(menu, Icon::Remove, remove_->text(), this, [this] {
        finishCellEditing();
        model_->deleteRows(selectedRows());
    });
    delAct->setEnabled(remove_->isEnabled());
    if (index.isValid() && (index.flags() & Qt::ItemIsEditable)) {
        menu.addSeparator();
        const auto selected = grid_.selectionModel() ? grid_.selectionModel()->selectedIndexes() : QModelIndexList{};
        appendDataEditActions(menu, *model_, index, driver_, selected);
    }
}

void CachedQueryRowsEditor::finishCellEditing() {
    if (auto* delegate = dynamic_cast<quesail::ui::TypedCellEditorDelegate*>(grid_.itemDelegate()))
        delegate->commitActiveEditor();
    if (auto* focused = QApplication::focusWidget(); focused && grid_.isAncestorOf(focused))
        grid_.setFocus(Qt::OtherFocusReason);
}

void CachedQueryRowsEditor::invalidate() {
    finishCellEditing();
    stale_ = true;
    preserveStatusMessage_ = true;
    setStatusText(quesail::trText(QStringLiteral("查询上下文已变化，请重新运行查询。")));
    updateActions();
}

void CachedQueryRowsEditor::applyCommittedTo(quesail::QueryResult& base) const {
    model_->applyCommittedChangesToResult(base, sourceRows_);
}

void CachedQueryRowsEditor::commit() {
    finishCellEditing();
    if (busy() || stale_ || !dirty() || service_.busy()) return;
    preparing_ = true;
    const auto ready = qScopeGuard([this] {
        preparing_ = false;
        updateActions();
        emit activityChanged();
    });
    const auto target = resolveProfile_();
    if (stale_ || !target) {
        if (!stale_) {
            preserveStatusMessage_ = true;
            setStatusText(quesail::trText(QStringLiteral("连接未就绪，修改仍保留。")));
        }
        return;
    }
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (!service_.commitData(*target, model_->schema, model_->changes(), id)) {
        preserveStatusMessage_ = true;
        setStatusText(quesail::trText(QStringLiteral("正在执行另一项数据库操作，请稍后重试。")));
        return;
    }
    requestId_ = id;
    preserveStatusMessage_ = true;
    setStatusText(quesail::trText(QStringLiteral("正在提交结果中的数据修改…")));
}

void CachedQueryRowsEditor::finish(const QString& id, const quesail::DataCommitResult& result) {
    if (requestId_ != id) return;
    requestId_.clear();
    if (result.commitUnknown || ((result.cancelled || !result.error.isEmpty()) &&
                                 (result.inserted || result.updated || result.deleted) && !result.rolledBack)) {
        stale_ = true;
        preserveStatusMessage_ = true;
        setStatusText(quesail::trText(QStringLiteral("%1\n提交结果需要核对，请重新运行查询。")).arg(result.error));
    } else if (result.error.isEmpty() && !result.cancelled) {
        const bool needsRefresh = hasVersions_ || model_->requiresServerRefreshAfterCommit();
        emit committed(result);
        model_->acceptCommittedChanges(sourceRows_, baseRowCount_);
        baseRowCount_ = qMax(0, baseRowCount_ - result.deleted) + result.inserted;
        if (!needsRefresh) {
            preserveStatusMessage_ = true;
            setStatusText(quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3。可继续编辑。"))
                              .arg(result.inserted).arg(result.updated).arg(result.deleted));
            updateActions();
            emit activityChanged();
            return;
        }
        emit refreshAfterCommitRequested(result);
        return;
    } else if (result.cancelled) {
        preserveStatusMessage_ = true;
        setStatusText(quesail::trText(QStringLiteral("提交已停止，修改仍保留。")));
    } else {
        preserveStatusMessage_ = true;
        setStatusText(result.error);
    }
    updateActions();
    emit activityChanged();
}

void CachedQueryRowsEditor::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange) {
        quesail::ui::setButtonIcon(commit_, quesail::ui::QuickActionIcon::Check,
                                   QColor(quesail::activeThemeSpec().colors.textSelected));
        updateActions();
    }
}

QVariant DataGridModel::data(const QModelIndex& i,int role)const {
    if(role==quesail::ui::searchHighlightQueryRole)return searchHighlightQuery_.isEmpty()?QVariant{}:QVariant(searchHighlightQuery_);
    if(role==quesail::ui::searchHighlightCaseRole)return searchCaseSensitive_;
    if(role==quesail::ui::searchHighlightFocusedRole)return !searchHighlightQuery_.isEmpty() && currentSearchMatchIndex_>=0 && currentSearchMatchIndex_<searchMatches_.size() && searchMatches_.at(currentSearchMatchIndex_).row==i.row() && searchMatches_.at(currentSearchMatchIndex_).column==i.column();
    if(role!=Qt::DisplayRole && role!=Qt::ToolTipRole && role!=Qt::EditRole && role!=Qt::BackgroundRole && role!=Qt::ForegroundRole && role!=Qt::FontRole && role!=Qt::UserRole)return {};
    if(!i.isValid() || i.row()>=rows.size() || i.column()>=schema.columns.size())return {};const auto& row=rows[i.row()];const auto& value=row.values[i.column()];bool defaultValue=row.defaulted.contains(i.column()) || (row.state==quesail::DataRowState::Inserted && !row.touched.contains(i.column()));
    if(role==Qt::UserRole)return defaultValue ? QVariant(QStringLiteral("DEFAULT")) : value;
    if(role==Qt::EditRole)return value.userType()==QMetaType::QByteArray?QString::fromLatin1(value.toByteArray().toHex()):value;
    if(role==Qt::DisplayRole || role==Qt::ToolTipRole) {
        if(defaultValue)return QString("DEFAULT");
        if(nullValue(value))return QString("NULL");
        const auto fmt = indexedColumnFormats_.value(i.column(), ResultModel::ColumnDisplayFormat::Default);
        if (const auto tsText = ResultModel::formatUnixTimestamp(value, fmt))
            return role == Qt::ToolTipRole
                ? quesail::trText(QStringLiteral("%1\n原始值: %2")).arg(*tsText, value.toString())
                : *tsText;
        if (fmt == ResultModel::ColumnDisplayFormat::Uuid) {
            if (const auto uuidText = ResultModel::formatUuidValue(value)) {
                if (role == Qt::ToolTipRole) {
                    const QString raw = value.userType() == QMetaType::QByteArray
                        ? QString::fromLatin1(value.toByteArray().toHex())
                        : value.toString();
                    return quesail::trText(QStringLiteral("%1\n原始值: %2")).arg(*uuidText, raw);
                }
                return *uuidText;
            }
        }
        if (const auto dmyText = ResultModel::formatDateDmyValue(value, fmt)) {
            if (role == Qt::ToolTipRole)
                return quesail::trText(QStringLiteral("%1\n原始值: %2")).arg(*dmyText, value.toString());
            return *dmyText;
        }
        if(value.userType()==QMetaType::QByteArray)return QString("[BLOB: %1 bytes]").arg(value.toByteArray().size());
        if (const auto vec = ResultModel::summarizeVectorCell(value, schema.columns.at(i.column()).type)) {
            if (role == Qt::ToolTipRole)
                return quesail::trText(QStringLiteral("向量（%1 维）\n前 4 维：%2\n可在右侧抽屉查看或复制完整向量")).arg(vec->dimensions).arg(vec->preview);
            return QStringLiteral("[vec: %1d]").arg(vec->dimensions);
        }
        auto text = value.toString();
        if (showInvisibleChars_)
            text = ResultModel::visualizeInvisibleChars(text);
        if (role == Qt::ToolTipRole) {
            QString tip = ResultModel::formatHoverTooltip(text);
            if (const QString fkSummary = foreignKeySummaryAtColumn(i.column()); !fkSummary.isEmpty()) {
                tip += QLatin1Char('\n') +
                       quesail::trText(QStringLiteral("外键关联：%1 · 按住 Cmd/Ctrl 单击或右键可预览或跳转到关联行"))
                           .arg(fkSummary);
            }
            return tip;
        }
        return text.size() > 150 ? text.left(150) + QStringLiteral("…") : text;
    }
    if(role==Qt::BackgroundRole){
        const bool hasSearch=!searchHighlightQuery_.isEmpty() && !searchMatches_.isEmpty();
        const bool hasState=row.state!=quesail::DataRowState::Clean;
        const bool hasTouched=row.touched.contains(i.column());
        const bool hasMatch=highlightMatchingValues_ && highlightedMatchValue_.has_value() && !defaultValue && !nullValue(value);
        if(!hasSearch && !hasState && !hasTouched && !hasMatch)return {};
        const auto& colors=ResultModel::gridThemeColors();
        if(hasSearch && searchMatchKeys_.contains((quint64(i.row())<<32)|quint32(i.column()))){
            const bool focused=currentSearchMatchIndex_>=0 && currentSearchMatchIndex_<searchMatches_.size() && searchMatches_.at(currentSearchMatchIndex_).row==i.row() && searchMatches_.at(currentSearchMatchIndex_).column==i.column();
            return focused?colors.searchFocusedBg:colors.searchMatchBg;
        }
        if(row.state==quesail::DataRowState::Deleted)return colors.deletedRowBg;
        if(row.state==quesail::DataRowState::Inserted)return colors.insertedRowBg;
        if(hasTouched)return colors.touchedCellBg;
        if(hasMatch && ResultModel::sameHighlightValue(value,*highlightedMatchValue_))return colors.sameValueMatchBg;
    }
    if(role==Qt::FontRole && row.state==quesail::DataRowState::Deleted){QFont f;f.setStrikeOut(true);return f;}
    if(role==Qt::FontRole && !defaultValue && !nullValue(value) && hasForeignKeyAtColumn(i.column())){QFont f;f.setUnderline(true);return f;}
    if(role==Qt::ForegroundRole && (defaultValue || nullValue(value)))return ResultModel::gridThemeColors().textMuted;
    if(role==Qt::ForegroundRole && row.state!=quesail::DataRowState::Deleted && hasForeignKeyAtColumn(i.column()))return ResultModel::gridThemeColors().accent;
    if(role==Qt::ForegroundRole && typeColorCoding_)
        return ResultModel::cellTypeForeground(
            value, columnTypeIsTemporal_.value(i.column(), false),
            indexedColumnFormats_.value(i.column(), ResultModel::ColumnDisplayFormat::Default));
    return {};
}
QVariant DataGridModel::headerData(int index,Qt::Orientation o,int role)const {
    if(o==Qt::Horizontal && role==Qt::UserRole)return index>=0 && index<schema.columns.size()?QVariant(schema.columns[index].name):QVariant{};
    if(o==Qt::Horizontal && role==quesail::ui::kColumnCommentRole)return index>=0 && index<schema.columns.size()?QVariant(schema.columns[index].comment):QVariant{};
    if(o==Qt::Horizontal && role==Qt::ToolTipRole) {
        if(index<0 || index>=schema.columns.size())return {};
        const auto& c=schema.columns[index];
        QString tip = c.name + QLatin1Char('\n') + c.type +
                      (c.comment.isEmpty() ? QString{} : QLatin1Char('\n') + c.comment);
        if (const QString fkSummary = foreignKeySummaryAtColumn(index); !fkSummary.isEmpty())
            tip += QLatin1Char('\n') + quesail::trText(QStringLiteral("外键关联：%1")).arg(fkSummary);
        return tip;
    }
    if(role!=Qt::DisplayRole)return {};
    if(o==Qt::Horizontal){
        if(index<0 || index>=schema.columns.size())return {};
        const auto& c=schema.columns[index];
        QString text = c.name + QLatin1Char('\n') + c.type;
        if (showColumnComments_ && !c.comment.trimmed().isEmpty()) {
            const QString singleLine = c.comment.simplified();
            constexpr int kMaxCommentHeaderChars = 40;
            text += QLatin1Char('\n') + (singleLine.size() > kMaxCommentHeaderChars
                ? singleLine.left(kMaxCommentHeaderChars) + QStringLiteral("…")
                : singleLine);
        }
        return text;
    }
    if(index<0 || index>=rows.size())return {};auto state=rows[index].state;return QString(state==quesail::DataRowState::Inserted?"+ ":state==quesail::DataRowState::Deleted?"− ":state==quesail::DataRowState::Modified?"● ":"")+QString::number(rowNumberOffset + index + 1);
}
Qt::ItemFlags DataGridModel::flags(const QModelIndex& i)const {
    auto flags = QAbstractTableModel::flags(i);
    if (!i.isValid() || i.row() < 0 || i.row() >= rows.size() ||
        i.column() < 0 || i.column() >= schema.columns.size())
        return flags;
    using State = quesail::DataRowState;
    const auto& row = rows[i.row()];
    const auto state = row.state;
    const auto& column = schema.columns[i.column()];
    const bool modifyCql = canModifyCqlRow && !column.primaryKey &&
        (state == State::Modified || (state == State::Clean && !pendingCount())) &&
        quesail::canModifyCqlDataRow(schema, row.original);
    const bool updateSingle = canUpdateSingleRow && !quesail::questDbDesignated(column) &&
        (state == State::Modified || (state == State::Clean && !pendingCount()));
    const bool canEdit = (editable && state != State::Deleted) ||
        (canInsertSingleRow && state == State::Inserted) || modifyCql || updateSingle;
    const bool fixedShardKey = state != State::Inserted && column.name == schema.tdSqlShardKey;
    const bool fixedPrimaryKey=state!=State::Inserted && column.primaryKey &&
        (schema.node.tableProperties.contains("risingWaveAppendOnly") ||
         schema.node.tableProperties.value("gbaseEnforcedPrimaryKey").toBool() ||
         schema.node.tableProperties.value("ignite3Transactional").toBool() ||
         schema.node.tableProperties.value("ignite2Transactional").toBool() ||
         schema.node.tableProperties.value("phoenixWritable").toBool());
    const bool fixedTdengine = schema.node.tableProperties.value("tdengineDataGrid").toBool() &&
        (quesail::tdengineTag(column) || (state!=State::Inserted && column.primaryKey));
    const bool fixedSeriesKey=(schema.node.tableProperties.value("iotdbDataGrid").toBool() ||
        schema.node.tableProperties.value("cnosDataGrid").toBool()) &&
        state!=State::Inserted && column.primaryKey;
    if (canEdit && !fixedSeriesKey && !fixedTdengine && !fixedShardKey && !fixedPrimaryKey && column.protectedReason.isEmpty() && column.generatedExpression.isEmpty())
        flags |= Qt::ItemIsEditable;
    return flags;
}
bool DataGridModel::setData(const QModelIndex& i,const QVariant& input,int role) {
    if(role!=Qt::EditRole || !i.isValid() || i.row()<0 || i.row()>=rows.size() ||
       i.column()<0 || i.column()>=schema.columns.size() || !(flags(i)&Qt::ItemIsEditable))return false;
    auto& targetRow=rows[i.row()];
    if(i.column()>=targetRow.values.size() ||
       (targetRow.state!=quesail::DataRowState::Inserted && i.column()>=targetRow.original.size()))return false;
    auto value=input;
    if(binary(schema.columns[i.column()]) && value.userType()==QMetaType::QString){auto hex=value.toString();hex.remove(' ');if(!QRegularExpression("^(?:[0-9a-fA-F]{2})*$").match(hex).hasMatch())return false;value=QByteArray::fromHex(hex.toLatin1());}
    if(value.userType()==QMetaType::QByteArray?value.toByteArray().size()>65536:value.toString().size()>32768)return false;
    auto& row=rows[i.row()];row.values[i.column()]=value;row.defaulted.remove(i.column());row.touched.insert(i.column());
    if(row.state!=quesail::DataRowState::Inserted){if(sameValue(value,row.original[i.column()]))row.touched.remove(i.column());row.state=row.touched.isEmpty()?quesail::DataRowState::Clean:quesail::DataRowState::Modified;}
    if(!searchHighlightQuery_.isEmpty())rebuildSearchMatches();
    emit dataChanged(i,i);emit headerDataChanged(Qt::Vertical,i.row(),i.row());emit pendingChanged();return true;
}
void DataGridModel::rebuildForeignKeyCache() {
    const int cols = schema.columns.size();
    fkColumnLabels_.clear();
    fkColumnLabels_.resize(cols);
    for (int c = 0; c < cols; ++c) {
        const QString &colName = schema.columns.at(c).name;
        if (colName.trimmed().isEmpty())
            continue;
        const auto jumps = quesail::findOutgoingFkJumps(schema, colName, QVariant(), quesail::DatabaseKind::SQLite);
        if (jumps.isEmpty())
            continue;
        QStringList labels;
        for (const auto &jump : jumps) {
            const QString targetTable = jump.targetSchema.isEmpty()
                ? jump.targetTable
                : (jump.targetSchema + QLatin1Char('.') + jump.targetTable);
            labels << QStringLiteral("%1(%2)").arg(targetTable, jump.targetColumn);
        }
        fkColumnLabels_[c] = labels.join(QStringLiteral(", "));
    }
}
bool DataGridModel::hasForeignKeyAtColumn(int column) const {
    return column >= 0 && column < fkColumnLabels_.size() && !fkColumnLabels_.at(column).isEmpty();
}
bool DataGridModel::hasAnyForeignKey() const {
    for (const QString &label : fkColumnLabels_) {
        if (!label.isEmpty())
            return true;
    }
    return false;
}
QString DataGridModel::foreignKeySummaryAtColumn(int column) const {
    return (column >= 0 && column < fkColumnLabels_.size()) ? fkColumnLabels_.at(column) : QString();
}
void DataGridModel::setPage(const quesail::DataPageResult& page){beginResetModel();schema=page.schema;editable=page.editable;canInsertSingleRow=page.canInsertSingleRow;canModifyCqlRow=page.canModifyCqlRow;canUpdateSingleRow=page.canUpdateSingleRow;rows.clear();for(int i=0;i<page.result.rows.size();++i){quesail::DataRowChange row;row.original=row.values=page.result.rows[i];row.version=page.versions.value(i);rows<<row;}highlightedMatchValue_.reset();rebuildColumnFormatCache();rebuildForeignKeyCache();rebuildSearchMatches();endResetModel();emit pendingChanged();}
bool DataGridModel::canAddRow() const {
    const auto pending = pendingCount();
    return (editable && pending < 1000) || (canInsertSingleRow && !pending);
}
void DataGridModel::addRow(){if(!canAddRow())return;int index=rows.size();beginInsertRows({},index,index);quesail::DataRowChange row;row.state=quesail::DataRowState::Inserted;row.values.resize(schema.columns.size());rows<<row;if(!searchHighlightQuery_.isEmpty())rebuildSearchMatches();endInsertRows();emit pendingChanged();}

int DataGridModel::duplicateRows(const QVector<int>& sourceRows) {
    if (!canAddRow() || schema.columns.isEmpty() || sourceRows.isEmpty())
        return 0;
    QVector<int> ordered = sourceRows;
    std::sort(ordered.begin(), ordered.end());
    ordered.erase(std::unique(ordered.begin(), ordered.end()), ordered.end());
    QVector<quesail::DataRowChange> added;
    for (int srcIdx : ordered) {
        if (srcIdx < 0 || srcIdx >= rows.size())
            continue;
        if (pendingCount() + added.size() >= 1000 ||
            (!editable && canInsertSingleRow && (pendingCount() > 0 || !added.isEmpty())))
            break;
        const auto& src = rows.at(srcIdx);
        if (src.state == quesail::DataRowState::Deleted)
            continue;
        quesail::DataRowChange copy;
        copy.state = quesail::DataRowState::Inserted;
        copy.values.resize(schema.columns.size());
        for (int c = 0; c < schema.columns.size(); ++c) {
            const auto& col = schema.columns.at(c);
            if (col.autoIncrement || !col.protectedReason.isEmpty() || !col.generatedExpression.isEmpty())
                continue;
            const bool srcDefault = src.defaulted.contains(c) ||
                (src.state == quesail::DataRowState::Inserted && !src.touched.contains(c));
            if (srcDefault)
                continue;
            if (c < src.values.size()) {
                copy.values[c] = src.values.at(c);
                copy.touched.insert(c);
            }
        }
        added.push_back(std::move(copy));
    }
    if (added.isEmpty())
        return 0;
    const int first = rows.size();
    const int last = first + added.size() - 1;
    beginInsertRows({}, first, last);
    for (auto& r : added)
        rows << std::move(r);
    if (!searchHighlightQuery_.isEmpty())
        rebuildSearchMatches();
    endInsertRows();
    emit pendingChanged();
    return added.size();
}

QVector<QStringList> DataGridModel::parseTabularClipboardRows(const QString &text) {
    QVector<QStringList> parsed;
    if (text.trimmed().isEmpty())
        return parsed;

    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    // Auto-detect delimiter from first non-quoted line: prefer tab if present (Excel/TSV), otherwise comma.
    QChar delim = QLatin1Char('\t');
    {
        bool inQuotes = false;
        bool hasTab = false, hasComma = false;
        for (int i = 0; i < normalized.size(); ++i) {
            const QChar ch = normalized.at(i);
            if (ch == QLatin1Char('"'))
                inQuotes = !inQuotes;
            else if (!inQuotes && ch == QLatin1Char('\n'))
                break;
            else if (!inQuotes && ch == QLatin1Char('\t'))
                hasTab = true;
            else if (!inQuotes && ch == QLatin1Char(','))
                hasComma = true;
        }
        if (!hasTab && hasComma)
            delim = QLatin1Char(',');
    }

    QStringList currentRow;
    QString currentField;
    bool inQuotes = false;
    bool fieldStartedQuoted = false;
    for (int i = 0; i < normalized.size(); ++i) {
        const QChar ch = normalized.at(i);
        const QChar next = (i + 1 < normalized.size()) ? normalized.at(i + 1) : QChar();
        if (inQuotes) {
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"')) {
                    currentField.append(QLatin1Char('"'));
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                currentField.append(ch);
            }
            continue;
        }
        if (ch == QLatin1Char('"') && currentField.isEmpty()) {
            inQuotes = true;
            fieldStartedQuoted = true;
            continue;
        }
        if (ch == delim) {
            currentRow.append(currentField);
            currentField.clear();
            fieldStartedQuoted = false;
            continue;
        }
        if (ch == QLatin1Char('\n')) {
            currentRow.append(currentField);
            parsed.append(currentRow);
            currentRow.clear();
            currentField.clear();
            fieldStartedQuoted = false;
            continue;
        }
        currentField.append(ch);
    }
    if (fieldStartedQuoted || !currentField.isEmpty() || !currentRow.isEmpty()) {
        currentRow.append(currentField);
        parsed.append(currentRow);
    }
    while (!parsed.isEmpty() && parsed.last().size() == 1 && parsed.last().first().isEmpty())
        parsed.removeLast();
    return parsed;
}

int DataGridModel::pasteRowsAsNew(const QVector<QStringList> &tabularRows, bool firstRowIsHeader) {
    if (!canAddRow() || tabularRows.isEmpty() || schema.columns.isEmpty())
        return 0;

    QHash<QString, int> colByName;
    for (int c = 0; c < schema.columns.size(); ++c)
        colByName.insert(schema.columns.at(c).name.trimmed().toLower(), c);

    QVector<int> columnMap;
    int startRow = 0;
    if (firstRowIsHeader && !tabularRows.isEmpty()) {
        const auto &header = tabularRows.first();
        int matched = 0;
        QVector<int> candidateMap(header.size(), -1);
        for (int i = 0; i < header.size(); ++i) {
            const int mapped = colByName.value(header.at(i).trimmed().toLower(), -1);
            if (mapped >= 0) {
                candidateMap[i] = mapped;
                ++matched;
            }
        }
        if (matched > 0) {
            columnMap = std::move(candidateMap);
            startRow = 1;
        }
    }

    QVector<quesail::DataRowChange> added;
    for (int r = startRow; r < tabularRows.size(); ++r) {
        if (pendingCount() + added.size() >= 1000 || (!editable && canInsertSingleRow && (pendingCount() > 0 || !added.isEmpty())))
            break;
        const auto &cells = tabularRows.at(r);
        quesail::DataRowChange change;
        change.state = quesail::DataRowState::Inserted;
        change.values.resize(schema.columns.size());
        for (int i = 0; i < cells.size(); ++i) {
            const int targetCol = columnMap.isEmpty() ? i : columnMap.value(i, -1);
            if (targetCol < 0 || targetCol >= schema.columns.size())
                continue;
            const auto &col = schema.columns.at(targetCol);
            if (!col.protectedReason.isEmpty() || !col.generatedExpression.isEmpty())
                continue;
            const QString rawVal = cells.at(i);
            const bool isNullLiteral = (rawVal.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0 ||
                                        (rawVal.isEmpty() && col.nullable));
            change.values[targetCol] = isNullLiteral ? QVariant{} : QVariant(rawVal);
            change.touched.insert(targetCol);
        }
        added.push_back(std::move(change));
    }
    if (added.isEmpty())
        return 0;
    const int first = rows.size();
    const int last = first + added.size() - 1;
    beginInsertRows({}, first, last);
    for (auto &row : added)
        rows << std::move(row);
    if (!searchHighlightQuery_.isEmpty())
        rebuildSearchMatches();
    endInsertRows();
    emit pendingChanged();
    return added.size();
}
bool DataGridModel::canDeleteStagedRows(const QVector<int>& selection) const {
    if (schema.node.tableProperties.contains("risingWaveAppendOnly")) {
        if (selection.isEmpty() || selection.size()>25) return false;
        if (selection.size()==1 && rows.value(selection.front()).state==quesail::DataRowState::Inserted)
            return true;
        if (!canUpdateSingleRow) return false;
        const QSet<int> selected(selection.cbegin(),selection.cend());
        int count=0;
        for (int i=0;i<rows.size();++i) {
            const auto state=rows[i].state;
            if (state==quesail::DataRowState::Inserted || (state==quesail::DataRowState::Modified && !selected.contains(i)))
                return false;
            if (state==quesail::DataRowState::Deleted || selected.contains(i)) ++count;
        }
        return count<=25;
    }
    const bool dremio=canUpdateSingleRow && schema.node.tableProperties.contains("dremioSnapshot");
    if (dremio || (canInsertSingleRow && schema.node.tableProperties.value("prestoAcidDelete").toBool())) {
        if (selection.isEmpty() || selection.size()>10) return false;
        const QSet<int> selected(selection.cbegin(),selection.cend());
        if (selected.size()==1 && rows.value(selection.front()).state==quesail::DataRowState::Inserted)
            return true;
        int deletes=0;
        using State=quesail::DataRowState;
        for (const auto index : selected)
            if (index<0 || index>=rows.size() || (!dremio && rows[index].version.isEmpty())) return false;
        for (int index=0;index<rows.size();++index) {
            const auto& row=rows[index];
            if (row.state==State::Inserted || row.state==State::Modified) return false;
            if (row.state==State::Deleted || selected.contains(index)) ++deletes;
        }
        return deletes<=10;
    }
    if (canUpdateSingleRow && schema.node.tableProperties.contains("trinoIcebergVersion") &&
        selection.size()==1) {
        const auto index=selection.front();
        if (index<0 || index>=rows.size()) return false;
        const auto& row=rows[index];
        return !row.version.isEmpty() && (row.state!=quesail::DataRowState::Clean || !pendingCount());
    }
    if (selection.isEmpty() || selection.size() > quesail::maxCqlDeleteRows) return false;
    using State = quesail::DataRowState;
    const QSet<int> selected(selection.cbegin(),selection.cend());
    for (const auto index : selected)
        if (index < 0 || index >= rows.size()) return false;
    if (selected.size() == 1) {
        const auto& row = rows[selection.front()];
        if (row.state == State::Inserted) return canInsertSingleRow;
        if (row.state == State::Deleted) return canModifyCqlRow;
    }
    if (!canModifyCqlRow) return false;
    QVector<QVector<QVariant>> originals;
    bool withEdits = false;
    for (int index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        if (row.state == State::Inserted || (row.state == State::Modified && !selected.contains(index)))
            return false;
        if (row.state != State::Deleted && !selected.contains(index)) continue;
        if (!quesail::canModifyCqlDataRow(schema, row.original)) return false;
        originals << row.original;
        withEdits |= !row.touched.isEmpty();
    }
    if (originals.size() == 1) return true;
    return !withEdits && originals.size() <= quesail::maxCqlDeleteRows &&
        quesail::cqlDataRowsSharePartition(schema, originals);
}
void DataGridModel::deleteRows(QVector<int> selection) {
    if ((!editable && !canInsertSingleRow && !canModifyCqlRow && !canUpdateSingleRow) || selection.isEmpty())
        return;
    std::sort(selection.begin(), selection.end(), std::greater<int>{});
    selection.erase(std::unique(selection.begin(), selection.end()), selection.end());
    const bool toggle = selection.size() == 1;
    if (!editable && !canDeleteStagedRows(selection)) return;
    if (schema.node.tableProperties.value("tdengineDataGrid").toBool() && !quesail::tdengineCanDelete(schema) &&
        std::any_of(selection.cbegin(),selection.cend(),[&](int index) {
            return index>=0 && index<rows.size() && rows[index].state!=quesail::DataRowState::Inserted;
        })) return;
    bool changed = false;
    for (int index : selection) {
        if (index < 0 || index >= rows.size())
            continue;
        auto& row = rows[index];
        using State = quesail::DataRowState;
        if (row.state == State::Inserted) {
            beginRemoveRows({}, index, index);
            rows.removeAt(index);
            endRemoveRows();
        } else {
            if (row.state == State::Deleted && !toggle)
                continue;
            row.state = row.state == State::Deleted
                ? (row.touched.isEmpty() ? State::Clean : State::Modified) : State::Deleted;
            emit dataChanged(this->index(index, 0), this->index(index, columnCount() - 1));
            emit headerDataChanged(Qt::Vertical, index, index);
        }
        changed = true;
    }
    if (changed) {
        if (!searchHighlightQuery_.isEmpty())
            rebuildSearchMatches();
        emit pendingChanged();
    }
}
bool DataGridModel::isCellModified(const QModelIndex& index) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= rows.size() ||
        index.column() < 0 || index.column() >= schema.columns.size())
        return false;
    const auto& row = rows.at(index.row());
    using State = quesail::DataRowState;
    if (row.state == State::Modified)
        return row.touched.contains(index.column()) || row.defaulted.contains(index.column());
    if (row.state == State::Inserted)
        return row.touched.contains(index.column());
    return false;
}

void DataGridModel::restoreCell(const QModelIndex& i){
    if (!i.isValid() || i.row() < 0 || i.row() >= rows.size() ||
        i.column() < 0 || i.column() >= schema.columns.size())
        return;
    auto& row = rows[i.row()];
    if (row.state == quesail::DataRowState::Inserted) {
        row.touched.remove(i.column());
        row.defaulted.remove(i.column());
        row.values[i.column()] = {};
        if (!searchHighlightQuery_.isEmpty()) rebuildSearchMatches();
        emit dataChanged(i, i);
        emit headerDataChanged(Qt::Vertical, i.row(), i.row());
        emit pendingChanged();
        return;
    }
    if (i.column() >= row.original.size())
        return;
    row.defaulted.remove(i.column());
    row.touched.remove(i.column());
    row.values[i.column()] = row.original[i.column()];
    row.state = row.touched.isEmpty() ? quesail::DataRowState::Clean : quesail::DataRowState::Modified;
    if (!searchHighlightQuery_.isEmpty()) rebuildSearchMatches();
    emit dataChanged(i, i);
    emit headerDataChanged(Qt::Vertical, i.row(), i.row());
    emit pendingChanged();
}

int DataGridModel::restoreCells(const QModelIndexList& indexes) {
    QSet<QPair<int, int>> seen;
    int restored = 0;
    for (const auto& cell : indexes) {
        if (!cell.isValid())
            continue;
        const auto key = qMakePair(cell.row(), cell.column());
        if (seen.contains(key))
            continue;
        seen.insert(key);
        if (!isCellModified(cell))
            continue;
        restoreCell(cell);
        ++restored;
    }
    return restored;
}
bool DataGridModel::canUseDefault(const QModelIndex& index) const {
    if (!index.isValid() || index.row()>=rows.size() || !(flags(index)&Qt::ItemIsEditable)) return false;
    return rows[index.row()].state==quesail::DataRowState::Inserted ||
        ((schema.node.tableProperties.value("h2Transactional").toBool() ||
          schema.node.tableProperties.value("hsqlTransactional").toBool() ||
          schema.node.tableProperties.value("interSystemsWritable").toBool() ||
          schema.node.tableProperties.value("derbyTransactional").toBool() ||
          schema.node.tableProperties.value("databricksCatalogCommits").toBool() ||
          schema.node.tableProperties.value("verticaWritable").toBool() ||
          schema.node.tableProperties.value("teradataWritable").toBool() ||
          schema.node.tableProperties.value("exasolWritable").toBool() ||
          schema.node.tableProperties.value("gbaseWritable").toBool() ||
          schema.node.tableProperties.value("phoenixWritable").toBool() ||
          schema.node.tableProperties.value("informixWritable").toBool() ||
          schema.node.tableProperties.value("verifiedJdbcWritable").toBool() ||
          schema.node.tableProperties.contains("risingWaveAppendOnly") ||
          schema.node.tableProperties.value("kwdbEngine")=="RELATIONAL" ||
          schema.node.tableProperties.contains("hivePartitionColumns") ||
          schema.node.tableProperties.value("sparkDeltaRowTracking").toBool() ||
          schema.node.tableProperties.value("impalaIcebergV2").toBool() ||
          schema.node.tableProperties.contains("accessLinked")) &&
         !schema.columns[index.column()].defaultExpression.isEmpty()) ||
        (schema.node.tableProperties.contains("manticoreType") && schema.columns[index.column()].name!="id");
}

void DataGridModel::useDefault(const QModelIndex& index) {
    if (!canUseDefault(index)) return;
    auto& row=rows[index.row()];
    if (row.state==quesail::DataRowState::Inserted) row.touched.remove(index.column());
    else {
        row.defaulted.insert(index.column());
        row.touched.insert(index.column());
        row.state=quesail::DataRowState::Modified;
    }
    row.values[index.column()]={};
    if (!searchHighlightQuery_.isEmpty()) rebuildSearchMatches();
    emit dataChanged(index,index);
    emit headerDataChanged(Qt::Vertical,index.row(),index.row());
    emit pendingChanged();
}
void DataGridModel::discard(){beginResetModel();for(int i=rows.size()-1;i>=0;--i){if(rows[i].state==quesail::DataRowState::Inserted)rows.removeAt(i);else{rows[i].values=rows[i].original;rows[i].state=quesail::DataRowState::Clean;rows[i].touched.clear();rows[i].defaulted.clear();}}if(!searchHighlightQuery_.isEmpty())rebuildSearchMatches();endResetModel();emit pendingChanged();}
int DataGridModel::pendingCount()const{int n=0;for(const auto& row:rows)if(row.state!=quesail::DataRowState::Clean)++n;return n;}
QVector<quesail::DataRowChange> DataGridModel::changes()const{QVector<quesail::DataRowChange> out;for(auto row:rows)if(row.state!=quesail::DataRowState::Clean)out<<row;return out;}

bool DataGridModel::requiresServerRefreshAfterCommit() const {
    const bool hasGeneratedColumn = std::any_of(schema.columns.cbegin(), schema.columns.cend(),
        [](const auto& col) { return !col.generatedExpression.isEmpty(); });
    for (const auto& row : rows) {
        if (row.state == quesail::DataRowState::Clean || row.state == quesail::DataRowState::Deleted)
            continue;
        if (!row.defaulted.isEmpty() || hasGeneratedColumn)
            return true;
        if (row.state == quesail::DataRowState::Inserted) {
            for (int c = 0; c < schema.columns.size(); ++c) {
                const auto& col = schema.columns.at(c);
                const bool touched = row.touched.contains(c);
                if (!touched) {
                    if (col.primaryKey > 0 || col.autoIncrement ||
                        !col.defaultExpression.isEmpty() || !col.defaultConstraint.isEmpty())
                        return true;
                } else if (col.autoIncrement && nullValue(row.values.value(c))) {
                    return true;
                }
            }
        }
    }
    return false;
}

void DataGridModel::acceptCommittedChanges(QVector<int>& sourceRows, int baseRowCountBeforeApply) {
    QVector<int> deletedBase;
    for (int r = 0; r < rows.size(); ++r) {
        if (rows.at(r).state == quesail::DataRowState::Deleted && r < sourceRows.size() && sourceRows.at(r) >= 0)
            deletedBase << sourceRows.at(r);
    }
    std::sort(deletedBase.begin(), deletedBase.end());
    deletedBase.erase(std::unique(deletedBase.begin(), deletedBase.end()), deletedBase.end());
    const int remainingBase = qMax(0, baseRowCountBeforeApply - int(deletedBase.size()));

    beginResetModel();
    QVector<quesail::DataRowChange> nextRows;
    QVector<int> nextSourceRows;
    nextRows.reserve(rows.size());
    nextSourceRows.reserve(rows.size());
    int appendOffset = 0;
    for (int r = 0; r < rows.size(); ++r) {
        auto row = rows.at(r);
        if (row.state == quesail::DataRowState::Deleted)
            continue;
        if (row.state == quesail::DataRowState::Inserted) {
            for (int c = 0; c < row.values.size(); ++c) {
                if (!row.touched.contains(c) || row.defaulted.contains(c))
                    row.values[c] = QVariant{};
            }
            row.original = row.values;
            row.state = quesail::DataRowState::Clean;
            row.touched.clear();
            row.defaulted.clear();
            nextRows << std::move(row);
            nextSourceRows << (remainingBase + appendOffset++);
            continue;
        }
        const int oldBase = r < sourceRows.size() ? sourceRows.at(r) : -1;
        int newBase = oldBase;
        if (oldBase >= 0) {
            const int deletedBefore = int(std::lower_bound(deletedBase.cbegin(), deletedBase.cend(), oldBase) - deletedBase.cbegin());
            newBase = oldBase - deletedBefore;
        }
        if (row.state == quesail::DataRowState::Modified) {
            row.original = row.values;
            row.state = quesail::DataRowState::Clean;
            row.touched.clear();
            row.defaulted.clear();
        }
        nextRows << std::move(row);
        nextSourceRows << newBase;
    }
    rows = std::move(nextRows);
    sourceRows = std::move(nextSourceRows);
    if (!searchHighlightQuery_.isEmpty())
        rebuildSearchMatches();
    endResetModel();
    emit pendingChanged();
}

void DataGridModel::applyCommittedChangesToResult(quesail::QueryResult& base, const QVector<int>& sourceRows) const {
    QVector<int> deletedIndices;
    QVector<QVector<QVariant>> appendedRows;
    for (int r = 0; r < rows.size(); ++r) {
        const auto& change = rows.at(r);
        if (change.state == quesail::DataRowState::Inserted) {
            appendedRows << change.values;
            continue;
        }
        if (r >= sourceRows.size())
            continue;
        const int baseIdx = sourceRows.at(r);
        if (baseIdx < 0 || baseIdx >= base.rows.size())
            continue;
        if (change.state == quesail::DataRowState::Modified)
            base.rows[baseIdx] = change.values;
        else if (change.state == quesail::DataRowState::Deleted)
            deletedIndices << baseIdx;
    }
    std::sort(deletedIndices.begin(), deletedIndices.end(), std::greater<int>{});
    deletedIndices.erase(std::unique(deletedIndices.begin(), deletedIndices.end()), deletedIndices.end());
    for (int idx : deletedIndices)
        base.rows.removeAt(idx);
    for (auto& row : appendedRows)
        base.rows << std::move(row);
}

void DataGridModel::rebuildSearchMatches() {
    searchMatches_.clear();
    searchMatchKeys_.clear();
    currentSearchMatchIndex_ = -1;
    if (searchHighlightQuery_.isEmpty())
        return;
    const int nRows = rowCount();
    const int nCols = columnCount();
    const Qt::CaseSensitivity cs = searchCaseSensitive_ ? Qt::CaseSensitive : Qt::CaseInsensitive;
    constexpr int kMaxSearchMatches = 10000;
    for (int r = 0; r < nRows && searchMatches_.size() < kMaxSearchMatches; ++r) {
        for (int c = 0; c < nCols && searchMatches_.size() < kMaxSearchMatches; ++c) {
            const QString cellText = data(index(r, c), Qt::DisplayRole).toString();
            if (cellText.contains(searchHighlightQuery_, cs)) {
                searchMatches_.append({r, c});
                searchMatchKeys_.insert((quint64(r) << 32) | quint32(c));
            }
        }
    }
    if (!searchMatches_.isEmpty())
        currentSearchMatchIndex_ = 0;
}

void DataGridModel::setSearchHighlight(const QString& query, bool caseSensitive) {
    if (searchHighlightQuery_ == query && searchCaseSensitive_ == caseSensitive)
        return;
    searchHighlightQuery_ = query;
    searchCaseSensitive_ = caseSensitive;
    rebuildSearchMatches();
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {Qt::BackgroundRole});
}

std::optional<ResultModel::SearchMatch> DataGridModel::navigateSearchMatch(int delta) {
    if (searchMatches_.isEmpty())
        return std::nullopt;
    const int previous = currentSearchMatchIndex_;
    const int n = searchMatches_.size();
    int next = previous < 0 ? 0 : (previous + delta) % n;
    if (next < 0)
        next += n;
    currentSearchMatchIndex_ = next;
    if (previous >= 0 && previous < n) {
        const auto& m = searchMatches_.at(previous);
        const QModelIndex idx = index(m.row, m.column);
        if (idx.isValid())
            emit dataChanged(idx, idx, {Qt::BackgroundRole});
    }
    const auto& cur = searchMatches_.at(currentSearchMatchIndex_);
    const QModelIndex curIdx = index(cur.row, cur.column);
    if (curIdx.isValid())
        emit dataChanged(curIdx, curIdx, {Qt::BackgroundRole});
    return cur;
}

quesail::QueryResult DataGridModel::exportResult()const{quesail::QueryResult result;for(auto c:schema.columns){result.columns<<c.name;result.columnTypes<<c.type;}for(auto row:rows)if(row.state!=quesail::DataRowState::Deleted)result.rows<<row.values;return result;}
DataPane::DataPane(const quesail::ConnectionProfile &p, const quesail::CatalogNode &n,
                   quesail::QueryService &service, ResolveProfile resolveProfile,
                   QWidget *parent)
    : WorkspacePane(parent), service_(service), resolveProfile_(std::move(resolveProfile)),
      exportContext_(quesail::ui::exportContext(p, n.database, n.schema)),
      driver_(p.driver), connectionReadOnly_(p.readOnly), connectionName_(p.name), connectionEnvironment_(p.environment), node(n) {
    kind=quesail::WorkspaceTabKind::TableData;profileId=p.id;database=n.database;page.request.node=n;pending.node=n;setObjectName("tableDataPane");
    auto* watermark = new quesail::ui::EnvWatermarkOverlay(this); watermark->setObjectName(QStringLiteral("dataProdWatermarkOverlay")); watermark->configure(p.environment, p.name, p.user);
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
    auto* toolbar = new quesail::ui::OverflowStrip; toolbar->setObjectName("dataToolbar"); auto* tools = toolbar->row();
    QList<QToolButton*> toolbarButtons;
    auto button = [&](const char* text, const char* name, quesail::ui::QuickActionIcon icon) {
        auto* tool = new quesail::ui::Button(text, name, icon); tools->addWidget(tool); toolbarButtons << tool; return tool;
    };
    using Icon = quesail::ui::QuickActionIcon;
    refresh = button("刷新", "refreshData", Icon::Refresh);
    autoRefreshButton_ = button("自动刷新", "dataAutoRefresh", Icon::Events);
    autoRefreshButton_->setToolTip("仅刷新已打开且没有待提交修改的数据页。");
    auto* intervals = quesail::ui::attachToolbarMenu(autoRefreshButton_);
    auto* intervalGroup = new QActionGroup(intervals);
    intervalGroup->setExclusive(true);
    for (int seconds : {0, 5, 15, 30, 60}) {
        auto* action = intervals->addAction(seconds ? quesail::trText(QString("每 %1 秒刷新")).arg(seconds) : QString("关闭自动刷新"));
        action->setData(seconds);
        action->setCheckable(true);
        intervalGroup->addAction(action);
        if (seconds == 0)
            autoRefreshOff_ = action;
        connect(action, &QAction::triggered, this, [this, seconds] { setAutoRefreshInterval(seconds); });
    }
    autoRefreshOff_->setChecked(true);
    autoRefresh_ = new QTimer(this);
    autoRefresh_->setObjectName("tableDataRefreshTimer");
    connect(autoRefresh_, &QTimer::timeout, this, &DataPane::refreshAutomatically);
    add=button("新增记录","insertDataRow", Icon::Add);remove=button("删除所选行","deleteDataRow", Icon::Remove);commit=button("提交修改","commitData",Icon::Check);quesail::ui::setButtonIcon(commit,Icon::Check,Qt::white);commit->setProperty("primary",true);discard=button("放弃修改","discardData", Icon::Undo);auto* cell=button("查看单元格","viewDataCell", Icon::Views);
    fkPreviewButton_ = button("预览引用行", "dataPreviewFkRow", Icon::Views);
    fkPreviewButton_->setProperty("overflowExcluded", true);
    fkPreviewButton_->setToolTip("预览当前外键单元格引用的父表记录（按住 Cmd/Ctrl 单击单元格亦可打开）");
    fkPreviewButton_->hide();
    fkJumpButton_ = button("跳转到关联行", "dataJumpFkRow", Icon::Link);
    fkJumpButton_->setProperty("overflowExcluded", true);
    fkJumpButton_->setToolTip("打开外键关联的目标表并按引用键值过滤定位");
    fkJumpButton_->hide();
    inspectorBtn_ = button("行转列检视", "dataResultInspector", Icon::Transpose);
    inspectorBtn_->setCheckable(true);
    inspectorBtn_->setToolTip("将整个结果表行和列转置，并同步右侧单元格检视面板");
    const auto surfaceSpec = quesail::dataSurfaceSpec(driver_, node, p.readOnly, p.http.enabled);
    if (surfaceSpec.resultViewMode == quesail::DataResultViewMode::TableOrJson) {
        jsonViewToggle_ = button("JSON 视图", "dataJsonViewToggle", Icon::Document);
        jsonViewToggle_->setCheckable(true);
        jsonViewToggle_->setToolTip("在表格视图与 JSON 树 / 文本视图之间切换");
    }
    QToolButton* newTableQuery = nullptr;
    if (surfaceSpec.supportsNewTableQuery)
        newTableQuery = button("新建查询", "dataNewTableQuery", Icon::Query);
    stop=button("停止","stopData", Icon::Stop);
    tools->addStretch();
    using NodeAction = quesail::NodeAction;
    using TableAction = quesail::TableAction;
    const auto actions = quesail::nodeActions(node, true, p.driver);
    if (quesail::isGenericJdbc(p.driver) && node.kind=="table" && !p.readOnly && !p.http.enabled) {
        genericTableStructure_ = button("表结构", "dataEditTableStructure", Icon::EditTable);
        genericTableStructure_->setProperty("overflowExcluded",true);
        genericTableStructure_->hide();
        connect(genericTableStructure_, &QToolButton::clicked, this, &DataPane::tableDesignRequested);
    } else if (!quesail::isGenericJdbc(p.driver) && actions.contains(NodeAction::AlterTable)) {
        auto* design = button("表结构", "dataEditTableStructure", Icon::EditTable);
        connect(design, &QToolButton::clicked, this, &DataPane::tableDesignRequested);
        objectButtons_ << design;
    } else if (quesail::isCqlFamily(p.driver) && node.kind == "table" &&
               !p.readOnly && !p.http.enabled && !quesail::isSystemKeyspace(node.schema)) {
        cqlTableStructure_ = button("表结构", "dataEditTableStructure", Icon::EditTable);
        auto* menu = quesail::ui::attachToolbarMenu(cqlTableStructure_);
        using CqlAction = quesail::CqlTableAction;
        const struct { CqlAction action; const char* label; Icon icon; } commands[] = {
            {CqlAction::EditOptions, "编辑表属性", Icon::Settings},
            {CqlAction::AddColumn, "添加字段", Icon::Add},
            {CqlAction::DropColumn, "删除字段", Icon::Remove},
            {CqlAction::RenameKeyColumn, "重命名主键字段", Icon::EditTable},
        };
        for (const auto& [action,label,icon] : commands) {
            quesail::ui::addIconAction(*menu, icon, label, this, [this, action = action] {
                const auto& table = page.schema.node;
                if (loaded && !dirty() && !busy_ && !blocked &&
                    quesail::supportsCqlTableAction(driver_,table,action))
                    emit cqlTableEditRequested(table, action);
            });
        }
    }
    if (actions.contains(NodeAction::ObjectProperties)) {
        auto* properties = button(node.kind == "view" ? "视图属性" : "表属性", "dataShowTableProperties", Icon::Info);
        connect(properties, &QToolButton::clicked, this, &DataPane::tablePropertiesRequested);
        objectButtons_ << properties;
    }
    const struct { NodeAction available; TableAction task; Icon icon; } dataTools[] = {
        {NodeAction::ImportTable, TableAction::ImportCsv, Icon::Import},
        {NodeAction::ExportTable, TableAction::ExportCsv, Icon::Export},
        {NodeAction::Dictionary, TableAction::Dictionary, Icon::Document},
        {NodeAction::GenerateTableData, TableAction::GenerateData, Icon::Automation}
    };
    QMenu* dataMenu = nullptr;
    QToolButton* resultTools = nullptr;
    const bool toolsInResult = surfaceSpec.toolsInResultBar;
    for (const auto& [available, task, icon] : dataTools) {
        const auto writes = quesail::tableActionWrites(task);
        if (!actions.contains(available) || !quesail::supportsTableAction(p.driver, task) ||
            (writes && (p.readOnly || p.http.enabled)))
            continue;
        if (!dataMenu) {
            auto* toolsButton = toolsInResult
                ? new quesail::ui::Button("数据工具", "dataTableTools", Icon::Settings, this)
                : button("数据工具", "dataTableTools", Icon::Settings);
            if (toolsInResult) resultTools = toolsButton;
            dataMenu = quesail::ui::attachToolbarMenu(toolsButton);
            objectButtons_ << toolsButton;
        }
        const auto text = task == TableAction::ExportCsv ? QString("导出整表") : quesail::tableActionName(task);
        auto* item = quesail::ui::addIconAction(*dataMenu, icon, text, this,
                                               [this, task = task] { emit tableTaskRequested(task); });
        if (writes)
            writeTools_ << item;
    }
    if (surfaceSpec.hideWriteButtons) {
        for (auto* write : {add, remove, commit, discard}) {
            write->hide();
            toolbarButtons.removeAll(write);
        }
    }
    toolbar->complete(std::move(toolbarButtons));
    layout->addWidget(toolbar);
    auto* filter=new QWidget;filter->setObjectName("dataFilterToolbar");auto* controls=new QHBoxLayout(filter);quesail::ui::compactToolbarRow(controls,3,3);
    filterColumn=fieldPicker();filterColumn->setObjectName("dataFilterColumn");filterColumn->addItem(quesail::trText(QStringLiteral("筛选字段")),-1);controls->addWidget(filterColumn);
    filterOp=new quesail::ui::Select;filterOp->setObjectName("dataFilterOperator");
    filterOp->setContextMenuPolicy(Qt::CustomContextMenu);
    rebuildFilterOperatorItems();
    controls->addWidget(filterOp);
    filterValue=new quesail::ui::TextInput;filterValue->setObjectName("dataFilterValue");filterValue->setPlaceholderText(quesail::trText(surfaceSpec.filterPlaceholderKey));controls->addWidget(filterValue,1);
    filterHistory_ = new quesail::ui::Button("筛选历史", "dataFilterHistory", Icon::Events);
    filterHistory_->setToolTip("查看并复用最近筛选条件");
    controls->addWidget(filterHistory_);
    sortColumn=fieldPicker();sortColumn->setObjectName("dataSortColumn");sortColumn->addItem(quesail::trText(QStringLiteral("按主键排序")),-1);controls->addWidget(sortColumn);
    direction=new quesail::ui::Select;direction->setObjectName("dataSortDirection");direction->addItems({quesail::trText(QStringLiteral("升序")),quesail::trText(QStringLiteral("降序"))});controls->addWidget(direction);
    apply=new quesail::ui::Button("应用","applyDataFilter", quesail::ui::QuickActionIcon::Filter);
    controls->addWidget(apply);
    advancedCriteria_ = new quesail::ui::Button(quesail::trText(surfaceSpec.criteriaButtonLabelKey), "editDataCriteria", Icon::Settings);
    controls->addWidget(advancedCriteria_);
    viewSqlButton_ = new quesail::ui::Button(quesail::trText(surfaceSpec.viewQueryButtonLabelKey), "dataViewSql", Icon::Query);
    viewSqlButton_->setToolTip("查看当前表格浏览、筛选与排序对应的 SELECT 查询语句");
    controls->addWidget(viewSqlButton_);
    partitionBar_ = new quesail::ui::DataPanePartitionBar(this);
    if (node.tableProperties.contains(QStringLiteral("activePartition"))) { page.request.partitionName = node.tableProperties.value(QStringLiteral("activePartition")).toString(); page.request.partitionSchema = node.tableProperties.value(QStringLiteral("activePartitionSchema")).toString(); page.request.sqlServerPartitionFunction = node.tableProperties.value(QStringLiteral("sqlServerPartitionFunction")).toString(); page.request.sqlServerPartitionKey = node.tableProperties.value(QStringLiteral("sqlServerPartitionKey")).toString(); page.request.partitionNumber = node.tableProperties.value(QStringLiteral("partitionNumber")).toInt(); }
    controls->addWidget(partitionBar_);
    connect(partitionBar_, &quesail::ui::DataPanePartitionBar::partitionSelected, this, [this](const QString&) { if (!busy_ && confirmDiscard()) { auto r = controlsRequest(); partitionBar_->applyToRequest(r); queue(r, {}); } });
    connect(partitionBar_, &quesail::ui::DataPanePartitionBar::managePartitionsRequested, this, [this] { if (const auto p = resolveProfile_ ? resolveProfile_() : std::nullopt) { auto* d = new quesail::ui::PartitionOpsDialog(*p, node, quesail::PartitionOpKind::Add, partitionBar_->currentPartitionName(), resolveProfile_, this); d->setAttribute(Qt::WA_DeleteOnClose); connect(d, &quesail::ui::PartitionOpsDialog::partitionsChanged, this, [this](const QString&, const quesail::CatalogNode&) { requestRefresh(); }); d->show(); } });
    if (surfaceSpec.hideBasicFilterBar) { for (QWidget* basic : QList<QWidget*>{filterColumn, filterOp, filterValue, filterHistory_, sortColumn, direction, apply}) basic->hide(); controls->addStretch(); }
    connect(advancedCriteria_, &QToolButton::clicked, this, &DataPane::editDataCriteria);
    connect(viewSqlButton_, &QToolButton::clicked, this, [this] {
        const QString previewSql = buildPreviewSelectSql();
        if (previewSql.isEmpty())
            return;
        quesail::ui::Dialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("当前浏览 SQL"));
        dialog.resize(680, 360);
        auto* box = new QVBoxLayout(&dialog);
        auto* view = new SqlReadOnlyView(&dialog);
        view->setDatabaseKind(driver_);
        view->setSourceSql(previewSql);
        box->addWidget(view, 1);
        auto* actions = new QHBoxLayout;
        auto* copyBtn = new quesail::ui::PushButton(QStringLiteral("复制 SQL"));
        auto* openBtn = new quesail::ui::PushButton(QStringLiteral("在新查询中打开"));
        auto* closeBtn = new quesail::ui::PushButton(QStringLiteral("关闭"));
        actions->addWidget(copyBtn);
        actions->addWidget(openBtn);
        actions->addStretch();
        actions->addWidget(closeBtn);
        box->addLayout(actions);
        connect(copyBtn, &QPushButton::clicked, &dialog, [previewSql] {
            if (auto* cb = QApplication::clipboard())
                cb->setText(previewSql);
        });
        connect(openBtn, &QPushButton::clicked, &dialog, [this, &dialog, previewSql] {
            emit newTableQueryRequested(previewSql);
            dialog.accept();
        });
        connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
        dialog.exec();
    });
    layout->addWidget(filter);
    bodySplitter_ = new QSplitter(Qt::Horizontal, this);
    bodySplitter_->setObjectName(QStringLiteral("dataBodySplitter"));
    bodySplitter_->setChildrenCollapsible(false);
    bodySplitter_->setHandleWidth(1);
    grid=new quesail::ui::ObjectGrid;grid->setObjectName("dataGrid");quesail::ui::installResultHeader(grid);model=new DataGridModel(grid);grid->setModel(model);grid->setItemDelegate(makeTypedDelegate(grid,model,driver_,grid));grid->setAlternatingRowColors(true);grid->setSelectionMode(QAbstractItemView::ExtendedSelection);grid->setSelectionBehavior(QAbstractItemView::SelectItems);grid->setEditTriggers(QAbstractItemView::DoubleClicked|QAbstractItemView::EditKeyPressed);grid->verticalHeader()->setDefaultSectionSize(24);grid->verticalHeader()->setMinimumSectionSize(20);grid->verticalHeader()->setSectionResizeMode(QHeaderView::Interactive);grid->horizontalHeader()->setDefaultSectionSize(170);grid->horizontalHeader()->setStretchLastSection(false);grid->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);grid->horizontalHeader()->setSectionsMovable(true);grid->setWordWrap(false);
    if (surfaceSpec.resultViewMode == quesail::DataResultViewMode::TableOrJson)
        attachDataJsonSurface(bodySplitter_, grid, jsonViewToggle_, &dataViewStack_, &jsonView_);
    else
        bodySplitter_->addWidget(grid);
    bodySplitter_->setStretchFactor(0, 1);
    layout->addWidget(bodySplitter_, 1);

    connect(inspectorBtn_, &QToolButton::toggled, this, [this](bool checked) {
        if (checked) {
            finishCellEditing();
            ensureInspectorViews();
        }
        syncTransposedGrid();
        if (inspectorDrawer_ && bodySplitter_) {
            quesail::ui::animateSplitterPane(bodySplitter_, bodySplitter_->indexOf(inspectorDrawer_), checked, 340);
            if (checked) updateSelectionInspector();
        }
    });
    grid->setProperty("quesailColumnOrderKey", p.id + QLatin1Char('/') + n.database + QLatin1Char('/') + n.schema + QLatin1Char('/') + n.object);
    grid->viewport()->installEventFilter(this);
    quesail::ui::installReadOnlyGridGuard(grid, [this](const QModelIndex &idx, const QString &act) -> std::optional<quesail::ui::ReadOnlyCellEditContext> {
        if (!loaded || busy_ || !connectionReadOnly_) return std::nullopt;
        const QString col = (idx.column() >= 0 && idx.column() < model->schema.columns.size()) ? model->schema.columns.at(idx.column()).name : QString{};
        return quesail::ui::ReadOnlyCellEditContext{connectionName_, driver_, connectionEnvironment_, node.database, node.schema, node.object, col, idx.row() + 1, act};
    });
    quesail::ui::retainResultColumnVisibility(*grid);
    grid->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(grid->horizontalHeader(), &QWidget::customContextMenuRequested, this, &DataPane::showColumnSortMenu);
    transaction=new QLabel("修改暂存在当前页，点击提交后统一写入事务；失败时整批回滚。");transaction->setObjectName("dataTransactionStatus");transaction->setWordWrap(true);transaction->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);layout->addWidget(transaction);
    auto* footer=new QWidget;footer->setObjectName("dataFooter");auto* nav=new QHBoxLayout(footer);quesail::ui::compactToolbarRow(nav,3,3,6);
    first=new quesail::ui::Button("首页","firstDataPage", quesail::ui::QuickActionIcon::First);previous=new quesail::ui::Button("上一页","previousDataPage", quesail::ui::QuickActionIcon::Previous);next=new quesail::ui::Button("下一页","nextDataPage", quesail::ui::QuickActionIcon::Next);nav->addWidget(first);nav->addWidget(previous);nav->addWidget(next);
    pageSize=new quesail::ui::Select;pageSize->setObjectName("dataPageSize");
    const auto pageSizes = surfaceSpec.pageSizes;
    for (int size : pageSizes) pageSize->addItem(quesail::trText(QStringLiteral("%1 行 / 页")).arg(size), size);
    pageSize->setCurrentIndex(pageSize->findData(page.request.pageSize));
    pageProgressLabel_ = new QLabel(QStringLiteral("第 1 页"));
    pageProgressLabel_->setObjectName(QStringLiteral("dataPageProgress"));
    nav->addWidget(pageProgressLabel_);
    nav->addWidget(pageSize);summary=new quesail::ui::SingleLineStatusLabel("点击刷新加载数据");summary->setObjectName("dataSummary");summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);nav->addWidget(summary,1);auto* exportButton=new quesail::ui::Button("导出","exportDataCsv", quesail::ui::QuickActionIcon::Export);nav->addWidget(exportButton);layout->addWidget(footer);
    columns_ = new quesail::ui::Button("显示字段", "dataResultColumns", Icon::Columns);
    columnJump_ = new quesail::ui::Button("跳转列", "dataResultColumnJump", Icon::Locate);
    nav->insertWidget(nav->count() - 1, columns_);
    nav->insertWidget(nav->count() - 1, columnJump_);
    if (resultTools) nav->insertWidget(nav->count() - 1, resultTools);
    connect(columns_, &QToolButton::clicked, this, [this] { quesail::ui::editResultColumns(*grid); });
    connect(columnJump_, &QToolButton::clicked, this, [this] { quesail::ui::jumpToResultColumn(*grid); });
    DataPaneEnhancements::attach(this, static_cast<QVBoxLayout*>(layout), nav, surfaceSpec.hideWriteButtons);
    connect(model,&DataGridModel::pendingChanged,this,[this]{updateActions();emit tabTitleChanged(tabTitle());});
    connect(grid->selectionModel(),&QItemSelectionModel::currentChanged,this,[this](const QModelIndex& current, const QModelIndex&){
        const auto [r0, r1] = quesail::ui::visibleRowBounds(grid);
        if (current.isValid() && current.row() < model->rows.size() && current.column() < model->schema.columns.size()) {
            const auto& row = model->rows.at(current.row());
            const bool defaultValue = row.defaulted.contains(current.column()) ||
                (row.state == quesail::DataRowState::Inserted && !row.touched.contains(current.column()));
            const auto& value = row.values.at(current.column());
            model->setHighlightedMatchValue((defaultValue || nullValue(value)) ? std::nullopt : std::optional<QVariant>(value), r0, r1);
        } else {
            model->setHighlightedMatchValue(std::nullopt, r0, r1);
        }
        updateActions();
        updateSelectionInspector();
    });
    connect(grid->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { updateActions(); });
    connect(model, &QAbstractItemModel::modelReset, this, [this] {
        syncTransposedGrid();
        updateSelectionInspector();
    });
    connect(add,&QToolButton::clicked,this,[this]{finishCellEditing();model->addRow();auto index=model->index(model->rowCount()-1,0);grid->setCurrentIndex(index);grid->scrollTo(index);});
    connect(remove, &QToolButton::clicked, this, [this] { finishCellEditing(); model->deleteRows(selectedRowsForDeletion()); });
    connect(commit, &QToolButton::clicked, this, &DataPane::commitChanges);
    connect(discard, &QToolButton::clicked, model, &DataGridModel::discard);
    connect(stop, &QToolButton::clicked, this, [this] {
        if (operation_ == Operation::Load)
            service_.cancelRead(requestId_);
        else if (operation_ == Operation::Commit)
            service_.cancelOperation();
    });
    connect(cell, &QToolButton::clicked, this, &DataPane::showCell);
    if (fkPreviewButton_)
        connect(fkPreviewButton_, &QToolButton::clicked, this, [this] { triggerForeignKeyAtCurrentCell(true); });
    if (fkJumpButton_)
        connect(fkJumpButton_, &QToolButton::clicked, this, [this] { triggerForeignKeyAtCurrentCell(false); });
    if (newTableQuery) {
        connect(newTableQuery, &QToolButton::clicked, this, [this] {
            const QString filter = !pending.filterExpression.trimmed().isEmpty()
                ? pending.filterExpression
                : page.request.filterExpression;
            emit newTableQueryRequested(
                quesail::buildTableSelectQuerySql(driver_, node, filter, 100));
        });
    }
    connect(exportButton, &QToolButton::clicked, this, &DataPane::exportData);
    connect(refresh,&QToolButton::clicked,this,&DataPane::requestRefresh);
    connect(filterHistory_, &QToolButton::clicked, this, [this] {
        const QString tableKey = grid->property("quesailColumnOrderKey").toString().trimmed();
        const auto history = loadFilterHistory(tableKey);
        quesail::ui::ContextMenu menu(this);
        if (history.isEmpty()) {
            auto* emptyAct = menu.addAction(QStringLiteral("暂无筛选历史"));
            emptyAct->setEnabled(false);
        } else {
            const auto ops = filterOperations();
            const auto opLabel = [&](quesail::DataFilter op) {
                for (const auto& [label, kind] : ops)
                    if (kind == op) return label;
                return QStringLiteral("筛选");
            };
            for (const auto& entry : history) {
                const QString caption = entry.value.isEmpty()
                    ? QStringLiteral("%1 · %2").arg(entry.column, opLabel(entry.op))
                    : QStringLiteral("%1 · %2 · %3").arg(entry.column, opLabel(entry.op), entry.value.left(48));
                quesail::ui::addIconAction(menu, Icon::Filter, caption, this, [this, entry] {
                    const int colIdx = filterColumn->findText(entry.column);
                    if (colIdx >= 0)
                        filterColumn->setCurrentIndex(colIdx);
                    const int opIdx = filterOp->findData(int(entry.op));
                    if (opIdx >= 0)
                        filterOp->setCurrentIndex(opIdx);
                    filterValue->setText(entry.value);
                    apply->click();
                });
            }
            menu.addSeparator();
            quesail::ui::addIconAction(menu, Icon::Erase, QStringLiteral("清空筛选历史"), this, [tableKey] {
                clearFilterHistory(tableKey);
            });
        }
        menu.execAt(filterHistory_->mapToGlobal(QPoint(0, filterHistory_->height())), filterHistory_);
    });
    connect(apply, &QToolButton::clicked, this, [this] {
        if (!confirmDiscard())
            return;
        const auto req = controlsRequest();
        if (req.filterColumn >= 0 && req.filterColumn < page.schema.columns.size() &&
            req.filter != quesail::DataFilter::None) {
            const QString tableKey = grid->property("quesailColumnOrderKey").toString().trimmed();
            recordFilterHistory(tableKey, {page.schema.columns.at(req.filterColumn).name, req.filter, req.filterValue.toString()});
        }
        queue(req, {});
    });
    connect(filterValue, &QLineEdit::returnPressed, apply, &QToolButton::click);
    connect(first,&QToolButton::clicked,this,[this]{auto request=page.request;request.offset=0;request.afterKey.clear();request.cqlCursor.clear();queue(request,{});});
    connect(previous,&QToolButton::clicked,this,[this]{if(history_.isEmpty())return;auto history=history_;auto request=history.takeLast();queue(request,history);});
    connect(next, &QToolButton::clicked, this, [this] {
        auto request = page.request;
        request.offset += page.result.rows.size();
        request.afterKey.clear();
        if (quesail::isCqlFamily(driver_)) {
            request.cqlCursor = page.nextCqlCursor;
        } else if (!page.result.nextPageCursor.isEmpty()) {
            request.cqlCursor = page.result.nextPageCursor;
        } else if (!page.result.rows.isEmpty() && !page.result.cellTruncated) {
            const auto &last = page.result.rows.constLast();
            for (int key : quesail::dataPageCursorColumns(page.schema, request)) {
                if (nullValue(last[key]) && page.schema.columns[key].primaryKey) {
                    request.afterKey.clear();
                    break;
                }
                request.afterKey << last[key];
            }
        }
        auto history = history_;
        history << page.request;
        queue(request, history);
    });
    connect(pageSize,QOverload<int>::of(&QComboBox::activated),this,[this]{if(confirmDiscard())queue(controlsRequest(),{});});
    connect(filterOp, qOverload<int>(&QComboBox::currentIndexChanged), this, &DataPane::updateActions);
    connect(filterColumn, QOverload<int>::of(&QComboBox::activated), this, [this](int) {
        const int col = filterColumn->currentData().toInt();
        if (col >= 0 && static_cast<Filter>(filterOp->currentData().toInt()) == Filter::None) {
            if (const int idx = filterOp->findData(int(defaultFilterOperator())); idx >= 0)
                filterOp->setCurrentIndex(idx);
            filterValue->setFocus();
        }
    });
    connect(filterOp, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        quesail::ui::ContextMenu menu(filterOp);
        auto* defaultMenu = menu.addMenu(QStringLiteral("设为默认筛选条件"));
        const auto currentDefault = defaultFilterOperator();
        for (const auto& [label, op] : filterOperations()) {
            auto* act = defaultMenu->addAction(label, this, [this, op] {
                setDefaultFilterOperator(op);
                rebuildFilterOperatorItems();
            });
            act->setCheckable(true);
            act->setChecked(op == currentDefault);
        }
        menu.execAt(filterOp->mapToGlobal(pos), filterOp);
    });
    grid->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(grid,&QWidget::customContextMenuRequested,this,[this](QPoint point){
        auto index=grid->indexAt(point);
        if(!index.isValid())return;
        finishCellEditing();
        grid->setCurrentIndex(index);
        quesail::ui::ContextMenu menu(this);
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Views, "查看单元格",this,&DataPane::showCell);
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Copy, "复制并包含列名",this,[this]{try{auto text=quesail::ui::resultSelectionText(grid,true,Qt::EditRole);if(!text.isNull())QApplication::clipboard()->setText(text);}catch(const std::exception& e){summary->setText(QString::fromUtf8(e.what()));}});
        {
            const QString clipText = QApplication::clipboard() ? QApplication::clipboard()->text() : QString{};
            const auto parsedRows = DataGridModel::parseTabularClipboardRows(clipText);
            auto *pasteRowsAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Add, "粘贴为新行", this,
                [this, parsedRows] {
                    finishCellEditing();
                    const int pasted = model->pasteRowsAsNew(parsedRows, false);
                    if (pasted > 0)
                        summary->setText(quesail::trText(QStringLiteral("已粘贴 %1 条新行（待提交）")).arg(pasted));
                });
            pasteRowsAct->setObjectName(QStringLiteral("pasteRowsAsNew"));
            pasteRowsAct->setEnabled(!busy_ && model->canAddRow() && !parsedRows.isEmpty());
        }
        {
            const auto selectedRows = selectedRowsForDeletion();
            const bool hasCopyable = std::any_of(selectedRows.cbegin(), selectedRows.cend(), [this](int r) {
                return r >= 0 && r < model->rows.size() &&
                       model->rows.at(r).state != quesail::DataRowState::Deleted;
            });
            auto* duplicateRowsAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Copy, "复制所选行", this,
                [this, selectedRows] {
                    finishCellEditing();
                    const int firstNew = model->rowCount();
                    const int added = model->duplicateRows(selectedRows);
                    if (added > 0) {
                        const auto newIdx = model->index(firstNew, 0);
                        grid->setCurrentIndex(newIdx);
                        grid->scrollTo(newIdx);
                        summary->setText(quesail::trText(QStringLiteral("已复制 %1 条新行（待提交）")).arg(added));
                    }
                });
            duplicateRowsAct->setObjectName(QStringLiteral("duplicateDataRowsAsNew"));
            duplicateRowsAct->setEnabled(!busy_ && model->canAddRow() && hasCopyable);
        }
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Transpose, "转置视图", this, [this] {
            quesail::ui::showTransposedResultDialog(grid);
        })->setObjectName(QStringLiteral("dataViewTransposed"));
        if (const QString comment = quesail::ui::columnCommentAt(*model, index.column()); !comment.isEmpty()) {
            quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Copy, "复制列注释", this, [comment] {
                QApplication::clipboard()->setText(comment);
            })->setObjectName(QStringLiteral("copyDataColumnComment"));
        }
        if (loaded && !busy_ && index.row() >= 0 && index.row() < model->rows.size() &&
            index.column() >= 0 && index.column() < model->schema.columns.size()) {
            const auto& row = model->rows.at(index.row());
            const auto& colDef = model->schema.columns.at(index.column());
            const auto& cellVal = row.values.at(index.column());
            const bool defaultValue = row.defaulted.contains(index.column()) ||
                (row.state == quesail::DataRowState::Inserted && !row.touched.contains(index.column()));
            const bool isNullCell = nullValue(cellVal);
            const bool isBinaryCol = binary(colDef);
            const bool cqlBlocked = quesail::isCqlFamily(driver_) &&
                !quesail::cqlDataFilterColumn(model->schema, colDef.name);

            if (!defaultValue && !isNullCell && !colDef.name.isEmpty()) {
                const auto fkTargets = quesail::findOutgoingFkJumps(model->schema, colDef.name, cellVal, driver_);
                if (fkTargets.size() == 1) {
                    const auto target = fkTargets.first();
                    auto *previewAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Views,
                        quesail::trText(QString("预览引用行 · %1 (%2)")).arg(target.targetTable, target.targetColumn),
                        this, [this, target, cellVal] { previewForeignKeyRow(target, cellVal); });
                    previewAct->setObjectName(QStringLiteral("dataPreviewFkRowAction"));
                    auto *popAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Views,
                        quesail::trText(QStringLiteral("浮窗预览关联记录")), this, [this, target, cellVal] {
                            const auto prof = targetProfile();
                            if (!prof) return;
                            auto *popup = new quesail::ui::FkInlinePreviewPopup(
                                target, *prof,
                                [this, p = *prof, target, cellVal](const QString &, quesail::ui::FkInlinePreviewPopup::FetchDoneCallback done) {
                                    quesail::CatalogNode dest = tableNode();
                                    dest.kind = QStringLiteral("table");
                                    dest.schema = target.targetSchema.isEmpty() ? tableNode().schema : target.targetSchema;
                                    dest.name = dest.object = dest.key = target.targetTable;
                                    quesail::DataPageRequest req;
                                    req.node = dest; req.pageSize = 1;
                                    req.filters = {{target.targetColumn, quesail::DataFilter::Equal, cellVal.toString()}};
                                    const QString rid = QStringLiteral("fk-pop-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
                                    auto conn = std::make_shared<QMetaObject::Connection>();
                                    *conn = connect(&service_, &quesail::QueryService::dataPageCompleted, this,
                                        [rid, conn, done = std::move(done)](const QString &id, const quesail::DataPageResult &res) {
                                            if (id != rid) return;
                                            QObject::disconnect(*conn);
                                            if (done) done(res.result, res.error);
                                        });
                                    if (!service_.dataPage(p, req, rid)) { QObject::disconnect(*conn); }
                                },
                                [this, cellVal](const quesail::FkJumpTarget &t) { emit foreignKeyJumpRequested(t, cellVal); },
                                this);
                            popup->popupAt(QCursor::pos());
                        });
                    popAct->setObjectName(QStringLiteral("dataPopoverFkRowAction"));
                    auto *jumpAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Link,
                        quesail::trText(QString("跳转到关联行 · %1 (%2)")).arg(target.targetTable, target.targetColumn),
                        this, [this, target, cellVal] { emit foreignKeyJumpRequested(target, cellVal); });
                    jumpAct->setObjectName(QStringLiteral("dataJumpFkRowAction"));
                } else if (fkTargets.size() > 1) {
                    auto* previewMenu = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Views, "预览引用行");
                    auto* fkMenu = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Link, "跳转到关联行");
                    for (const auto& target : fkTargets) {
                        const QString targetName = target.targetSchema.isEmpty()
                            ? target.targetTable
                            : (target.targetSchema + QLatin1Char('.') + target.targetTable);
                        quesail::ui::addIconAction(*previewMenu, quesail::ui::QuickActionIcon::Views,
                            QString("%1 (%2)").arg(targetName, target.targetColumn),
                            this, [this, target, cellVal] { previewForeignKeyRow(target, cellVal); });
                        quesail::ui::addIconAction(*fkMenu, quesail::ui::QuickActionIcon::Link,
                            QString("%1 (%2)").arg(targetName, target.targetColumn),
                            this, [this, target, cellVal] { emit foreignKeyJumpRequested(target, cellVal); });
                    }
                }
            }

            auto* quickFilterMenu = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Filter, "按当前值筛选");
            const int col = index.column();
            if (!cqlBlocked) {
                if (!quesail::isCqlFamily(driver_)) {
                    quesail::ui::addIconAction(*quickFilterMenu, quesail::ui::QuickActionIcon::Filter, "筛选此列", this,
                        [this, col] { linkColumnToFilterBar(col); });
                    if (!defaultValue && !isNullCell && !isBinaryCol) {
                        quesail::ui::addIconAction(*quickFilterMenu, quesail::ui::QuickActionIcon::Edit, "在筛选栏编辑当前值", this,
                            [this, col, cellVal] { linkColumnToFilterBar(col, cellVal); });
                    }
                    quickFilterMenu->addSeparator();
                }
                if (!defaultValue && !isNullCell && !isBinaryCol) {
                    quesail::ui::addIconAction(*quickFilterMenu, quesail::ui::QuickActionIcon::Filter, "等于当前值", this,
                        [this, col, cellVal] { applyQuickCellFilter(col, Filter::Equal, cellVal); });
                    quesail::ui::addIconAction(*quickFilterMenu, quesail::ui::QuickActionIcon::Filter, "不等于当前值", this,
                        [this, col, cellVal] { applyQuickCellFilter(col, Filter::NotEqual, cellVal); });
                    if (!cellVal.toString().isEmpty()) {
                        quesail::ui::addIconAction(*quickFilterMenu, quesail::ui::QuickActionIcon::Filter, "包含当前值", this,
                            [this, col, cellVal] { applyQuickCellFilter(col, Filter::Contains, cellVal); });
                    }
                }
                quesail::ui::addIconAction(*quickFilterMenu, quesail::ui::QuickActionIcon::Filter, "为 NULL", this,
                    [this, col] { applyQuickCellFilter(col, Filter::IsNull, {}); });
                quesail::ui::addIconAction(*quickFilterMenu, quesail::ui::QuickActionIcon::Filter, "非 NULL", this,
                    [this, col] { applyQuickCellFilter(col, Filter::IsNotNull, {}); });
                quickFilterMenu->addSeparator();
            }
            if (!quesail::isCqlFamily(driver_)) {
                auto* defaultOpMenu = quickFilterMenu->addMenu(QStringLiteral("默认筛选条件"));
                const auto currentDefault = defaultFilterOperator();
                for (const auto& [label, op] : filterOperations()) {
                    auto* act = defaultOpMenu->addAction(label, this, [this, op] {
                        setDefaultFilterOperator(op);
                        rebuildFilterOperatorItems();
                    });
                    act->setCheckable(true);
                    act->setChecked(op == currentDefault);
                }
                quickFilterMenu->addSeparator();
            }
            auto* clearAct = quesail::ui::addIconAction(*quickFilterMenu, quesail::ui::QuickActionIcon::Undo, "清除筛选",
                this, &DataPane::clearQuickFilter);
            clearAct->setEnabled(hasActiveFilter());

            auto* formatMenu = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Edit, "列显示格式");
            const auto currentFmt = model->columnFormat(col);
            const auto addFmt = [&](const QString& label, ResultModel::ColumnDisplayFormat fmt) {
                auto* act = formatMenu->addAction(label, this, [this, col, fmt] {
                    model->setColumnFormat(col, fmt);
                });
                act->setCheckable(true);
                act->setChecked(currentFmt == fmt);
            };
            addFmt("默认格式", ResultModel::ColumnDisplayFormat::Default);
            addFmt("Unix 时间戳 (秒 · 本地)", ResultModel::ColumnDisplayFormat::UnixSeconds);
            addFmt("Unix 时间戳 (毫秒 · 本地)", ResultModel::ColumnDisplayFormat::UnixMilliseconds);
            addFmt("Unix 时间戳 (秒 · UTC)", ResultModel::ColumnDisplayFormat::UnixSecondsUtc);
            addFmt("Unix 时间戳 (毫秒 · UTC)", ResultModel::ColumnDisplayFormat::UnixMillisecondsUtc);
            addFmt("日期 (DD/MM/YYYY)", ResultModel::ColumnDisplayFormat::DateDmy);
            addFmt("日期时间 (DD/MM/YYYY HH:mm:ss)", ResultModel::ColumnDisplayFormat::DateTimeDmy);
            addFmt("UUID (RAW(16) / BINARY(16))", ResultModel::ColumnDisplayFormat::Uuid);
            formatMenu->addSeparator();
            auto* highlightAct = formatMenu->addAction("高亮相同值单元格", this,
                [this, cellVal, defaultValue, isNullCell](bool checked) {
                    model->setHighlightMatchingValues(checked);
                    if (checked) {
                        model->setHighlightedMatchValue(
                            (defaultValue || isNullCell) ? std::nullopt : std::optional<QVariant>(cellVal));
                    }
                });
            highlightAct->setCheckable(true);
            highlightAct->setChecked(model->highlightMatchingValuesEnabled());
        }
        menu.addSeparator();
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Unfold, "自动调整行高", this,
            [this, clickedRow = index.row()] {
                QVector<int> rows = selectedDataRows(*grid);
                if (!rows.contains(clickedRow))
                    rows = {clickedRow};
                for (int row : rows) {
                    if (row < 0 || row >= model->rowCount())
                        continue;
                    grid->resizeRowToContents(row);
                    grid->setRowHeight(row, qBound(24, grid->rowHeight(row), 320));
                }
            });
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Undo, "重置行高", this, [this] {
            grid->verticalHeader()->setDefaultSectionSize(24);
            grid->setUpdatesEnabled(false);
            const auto reenable = qScopeGuard([this] { grid->setUpdatesEnabled(true); });
            for (int row = 0; row < model->rowCount(); ++row)
                grid->setRowHeight(row, 24);
        });
        auto* invisibleAct = menu.addAction("显示零宽与不可见字符", this, [this](bool checked) {
            model->setShowInvisibleChars(checked);
        });
        invisibleAct->setObjectName(QStringLiteral("dataToggleInvisibleChars"));
        invisibleAct->setCheckable(true);
        invisibleAct->setChecked(model->showInvisibleChars());
        const auto selected = grid->selectionModel() ? grid->selectionModel()->selectedIndexes() : QModelIndexList{};
        appendDataEditActions(menu,*model,index,driver_,selected);
        menu.execAt(grid->viewport()->mapToGlobal(point),grid);
    });
    auto* copy=new QShortcut(QKeySequence::Copy,grid);copy->setContext(Qt::WidgetWithChildrenShortcut);connect(copy,&QShortcut::activated,this,[this]{try{auto text=quesail::ui::resultSelectionText(grid,false,Qt::EditRole);if(!text.isNull())QApplication::clipboard()->setText(text);}catch(const std::exception& e){summary->setText(QString::fromUtf8(e.what()));}});
    connect(&service_, &quesail::QueryService::dataPageCompleted,
            this, &DataPane::finishPage);
    connect(&service_, &quesail::QueryService::dataCommitCompleted,
            this, &DataPane::finishCommit);
    setBusy(service_.operationBusy());
}

QVector<int> DataPane::selectedRowsForDeletion() const {
    return selectedDataRows(*grid);
}

void DataPane::updateActions() {
    const bool dirty = this->dirty();
    const bool writable = loaded && model->editable && !busy_ && !blocked;
    const bool canFilter = loaded && !busy_;
    const bool insertable = loaded && model->canInsertSingleRow && !busy_ && !blocked;
    const bool updatable = loaded && (model->canModifyCqlRow || model->canUpdateSingleRow) && !busy_ && !blocked;
    add->setEnabled((writable || insertable) && model->canAddRow());
    auto selected = writable || insertable || updatable ? selectedRowsForDeletion() : QVector<int>{};
    if (!writable && !model->canDeleteStagedRows(selected)) selected.clear();
    if (driver_==quesail::DatabaseKind::Tdengine && !quesail::tdengineCanDelete(model->schema) &&
        std::any_of(selected.cbegin(),selected.cend(),[this](int index) {
            return model->rows.value(index).state!=quesail::DataRowState::Inserted;
        })) selected.clear();
    const bool undoDelete = selected.size() == 1 && selected.first() >= 0 &&
        selected.first() < model->rows.size() &&
        model->rows[selected.first()].state == quesail::DataRowState::Deleted;
    const bool removeDraft = !writable && selected.size() == 1 &&
        model->rows[selected.first()].state == quesail::DataRowState::Inserted;
    remove->setEnabled(!selected.isEmpty());
    if (quesail::isCqlFamily(driver_))
        remove->setToolTip(quesail::trText(QString("可删除同一分区内最多 %1 条记录。")).arg(quesail::maxCqlDeleteRows));
    remove->setText(removeDraft ? QString("移除新增草稿") : undoDelete ? QString("撤销删除")
        : selected.size() > 1 ? quesail::trText(QString("删除 %1 行")).arg(selected.size()) : QString("删除所选行"));
    commit->setEnabled((writable || insertable || updatable) && dirty && !service_.busy());
    discard->setEnabled(!busy_ && dirty);
    refresh->setEnabled(!busy_);
    autoRefreshButton_->setEnabled(loaded || autoRefresh_->isActive());
    columns_->setEnabled(loaded && !busy_ && model->columnCount() > 0);
    columnJump_->setEnabled(columns_->isEnabled());
    if (inspectorBtn_) inspectorBtn_->setEnabled(loaded && !busy_ && model->columnCount() > 0);
    if (partitionBar_) partitionBar_->setBusy(busy_);
    for (auto* button : objectButtons_)
        button->setEnabled(!busy_ && !blocked);
    if (genericTableStructure_) {
        const bool supported=loaded && quesail::genericJdbcTableDesignDialect(page.schema.node)!=quesail::DatabaseKind::Unknown;
        if (genericTableStructure_->property("overflowExcluded").toBool()==supported) {
            genericTableStructure_->setProperty("overflowExcluded",!supported);
            if (!supported) genericTableStructure_->hide();
            genericTableStructure_->parentWidget()->layout()->invalidate();
        }
        genericTableStructure_->setEnabled(supported && !busy_ && !blocked && !dirty);
    }
    if (cqlTableStructure_) {
        cqlTableStructure_->setEnabled(loaded && !busy_ && !blocked && !dirty &&
            quesail::supportsCqlTableAction(driver_,page.schema.node,quesail::CqlTableAction::EditOptions));
    }
    for (auto* action : writeTools_)
        action->setEnabled(loaded && !dirty && !busy_ && !blocked);
    stop->setEnabled(operation_ != Operation::Idle);
    const bool hasAnyFk = loaded && model->hasAnyForeignKey();
    const bool hasCurrentFk = loaded && !busy_ && !currentCellForeignKeyTargets().isEmpty();
    if (fkPreviewButton_) {
        fkPreviewButton_->setVisible(hasAnyFk);
        fkPreviewButton_->setEnabled(hasCurrentFk);
    }
    if (fkJumpButton_) {
        fkJumpButton_->setVisible(hasAnyFk);
        fkJumpButton_->setEnabled(hasCurrentFk);
    }
    const bool hasCursor = !page.nextCqlCursor.isEmpty() || !page.result.nextPageCursor.isEmpty();
    first->setEnabled(!busy_ && loaded && !dirty && (page.request.offset > 0 || !page.request.cqlCursor.isEmpty()));
    previous->setEnabled(!busy_ && !dirty && !history_.isEmpty());
    next->setEnabled(!busy_ && loaded && !dirty && (page.hasMore || hasCursor) && !page.result.truncated);
    const bool basicFilter = canFilter && page.request.filters.isEmpty() && page.request.filterExpression.isEmpty();
    const bool basicSort = canFilter && page.request.order.isEmpty();
    filterColumn->setEnabled(basicFilter);
    filterOp->setEnabled(basicFilter);
    const auto filterOperation = static_cast<Filter>(filterOp->currentData().toInt());
    filterValue->setEnabled(basicFilter && (filterOperation == Filter::None || filterNeedsValue(filterOperation)));
    sortColumn->setEnabled(basicSort);
    direction->setEnabled(basicSort);
    pageSize->setEnabled(canFilter);
    apply->setEnabled(basicFilter || basicSort);
    advancedCriteria_->setEnabled(!busy_ && !page.schema.columns.isEmpty());
    advancedCriteria_->setToolTip((page.request.filters.isEmpty() && page.request.order.isEmpty() &&
                                   page.request.filterExpression.isEmpty())
        ? QString("设置多条筛选条件和排序优先级") : QString("已应用高级条件。点击查看或修改。"));
    grid->setEnabled(!busy_);
    if (loaded)
        transaction->setText(blocked ? "提交结果待核对，请重新加载确认后再编辑"
                           : (driver_==quesail::DatabaseKind::QuestDb || quesail::isTrinoFamily(driver_)) && dirty
                               ? quesail::trText(QString("%1 行待提交，记录尚未写入。")).arg(model->pendingCount())
                           : (page.canInsertSingleRow || page.canModifyCqlRow) && dirty
                               ? quesail::trText(QString("%1 行待提交。服务器会核对主键和原始记录。")).arg(model->pendingCount())
                           : (driver_==quesail::DatabaseKind::Tdengine || driver_==quesail::DatabaseKind::IoTDb || driver_==quesail::DatabaseKind::CnosDb) ? page.readOnlyReason
                           : !page.editable ? page.readOnlyReason
                           : dirty ? quesail::trText(QString("%1 行待提交；修改尚未写入数据库")).arg(model->pendingCount())
                                   : "修改暂存在当前页，提交时使用独立事务；失败整批回滚。");
}

void DataPane::setBusy(bool busy) {
    busy_ = busy || operation_ != Operation::Idle;
    updateActions();
}

std::optional<quesail::ConnectionProfile> DataPane::targetProfile() {
    auto target = resolveProfile_();
    if (target) {
        *target = quesail::scopeDatabase(std::move(*target), node);
        exportContext_ = quesail::ui::exportContext(*target, node.database, node.schema);
        driver_ = target->driver; connectionReadOnly_ = target->readOnly; connectionName_ = target->name; connectionEnvironment_ = target->environment;
    }
    return target;
}

bool DataPane::loadPage(bool automatic) {
    const auto profile = automatic ? autoRefreshProfile_ : targetProfile();
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (!profile)
        return false;
    if (!service_.dataPage(*profile, pending, id)) {
        if (!automatic)
            emit statusChanged("数据读取队列已满或正在执行其他数据库操作");
        return false;
    }
    automaticRead_ = automatic;
    startOperation(Operation::Load, id, automatic ? QString("正在自动刷新表数据…") : QString("正在读取表数据…"));
    return true;
}

void DataPane::setAutoRefreshInterval(int seconds) {
    if (seconds > 0) {
        if (!autoRefreshProfile_)
            autoRefreshProfile_ = targetProfile();
        if (autoRefreshProfile_) {
            autoRefresh_->start(seconds * 1000);
            autoRefreshButton_->setText(quesail::trText(QString("每 %1 秒刷新")).arg(seconds));
            return;
        }
    }
    autoRefresh_->stop();
    autoRefreshProfile_.reset();
    autoRefreshOff_->setChecked(true);
    autoRefreshButton_->setText("自动刷新");
}

void DataPane::stopAutomaticRefresh() {
    if (operation_ == Operation::Load && automaticRead_)
        cancelLoad();
    else
        setAutoRefreshInterval(0);
}

void DataPane::refreshAutomatically() {
    if (!autoRefresh_->isActive() || !loaded || busy_ || blocked || dirty() || !isVisible() ||
        grid->isEditingCell() || QApplication::activeModalWidget() || QApplication::activePopupWidget())
        return;
    const auto controls = controlsRequest();
    if (controls.filterColumn != page.request.filterColumn || controls.filter != page.request.filter ||
        controls.filterValue.toString() != page.request.filterValue.toString() ||
        controls.sortColumn != page.request.sortColumn || controls.descending != page.request.descending ||
        controls.pageSize != page.request.pageSize)
        return;
    pending = page.request;
    pending.refreshSchema = false;
    pendingHistory_ = history_;
    loadPage(true);
}

void DataPane::commitChanges() {
    if (service_.busy() || blocked) return;
    finishCellEditing(); QApplication::sendPostedEvents();
    if (!dirty()) return;
    if (auto* enh = DataPaneEnhancements::forPane(this); enh && enh->interceptCommitClick()) return;
    const auto profile = targetProfile();
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (profile && service_.commitData(*profile, model->schema, model->changes(), id))
        startOperation(Operation::Commit, id, quesail::isCqlFamily(driver_) ? "正在提交 CQL 记录…" :
            (driver_==quesail::DatabaseKind::Tdengine || driver_==quesail::DatabaseKind::IoTDb || driver_==quesail::DatabaseKind::CnosDb) ? "正在逐条提交记录…" : "正在事务中提交修改…");
}

void DataPane::startOperation(Operation operation, const QString &id, const QString &message) {
    operation_ = operation;
    requestId_ = id;
    setBusy(true);
    emit activityChanged();
    emit statusChanged(message);
}

void DataPane::finishOperation() {
    operation_ = Operation::Idle;
    requestId_.clear();
    setBusy(service_.operationBusy());
    emit activityChanged();
}

void DataPane::finishPage(const QString &id, const quesail::DataPageResult &result) {
    if (operation_ != Operation::Load || requestId_ != id)
        return;
    const bool automatic = std::exchange(automaticRead_, false);
    finishOperation();
    if (automatic) {
        if (result.cancelled || !result.error.isEmpty()) {
            setAutoRefreshInterval(0);
            summary->setText(result.cancelled ? "自动刷新已停止" : "自动刷新已停止，请手动刷新");
            emit statusChanged(summary->text());
        } else if (result.result.rows != page.result.rows || result.versions != page.versions ||
                   result.hasMore != page.hasMore || result.editable != page.editable ||
                   result.canInsertSingleRow != page.canInsertSingleRow ||
                   result.canUpdateSingleRow != page.canUpdateSingleRow ||
                   result.canModifyCqlRow != page.canModifyCqlRow ||
                   result.result.columns != page.result.columns ||
                   result.result.truncated != page.result.truncated ||
                   result.result.cellTruncated != page.result.cellTruncated) {
            emit statusChanged(applyPageResult(result));
        }
        emit operationFinished();
        return;
    }
    emit statusChanged(applyPageResult(result));
    if (!result.error.isEmpty() && !result.cancelled) {
        if (quesail::isCqlFamily(driver_)) transaction->setText(result.error);
        else emit errorOccurred("数据加载失败", result.error);
    }
    emit operationFinished();
}

void DataPane::finishCommit(const QString &id, const quesail::DataCommitResult &result) {
    if (operation_ != Operation::Commit || requestId_ != id)
        return;
    finishOperation();
    const auto detail = applyCommitResult(result);
    if (!result.error.isEmpty() || result.cancelled) {
        emit statusChanged(result.cancelled ? "数据提交已停止" : "数据提交失败");
        if (!result.cancelled && !quesail::isCqlFamily(driver_))
            emit errorOccurred("数据提交失败", detail);
    } else {
        emit statusChanged(detail);
        if (loadPage())
            return;
    }
    emit operationFinished();
}

void DataPane::finishCellEditing() {
    if (auto *delegate = dynamic_cast<quesail::ui::TypedCellEditorDelegate *>(grid->itemDelegate()))
        delegate->commitActiveEditor();
    if (auto *focused = QApplication::focusWidget(); focused && grid->isAncestorOf(focused))
        grid->setFocus(Qt::OtherFocusReason);
}

void DataPane::cancelLoad() {
    if (operation_ != Operation::Load)
        return;
    service_.cancelRead(requestId_);
    if (std::exchange(automaticRead_, false))
        setAutoRefreshInterval(0);
    finishOperation();
}

QString DataPane::applyPageResult(const quesail::DataPageResult &result) {
    if (result.cancelled || !result.error.isEmpty()) {
        if (!loaded && !result.schema.columns.isEmpty()) {
            page.schema = result.schema;
            page.request = result.request;
            updateActions();
        }
        const auto status = result.cancelled ? QString("数据加载已停止") : QString("数据加载失败");
        summary->setText(status);
        return status;
    }
    acceptPage(result);
    return result.editable ? quesail::trText(QStringLiteral("数据已加载，可双击单元格编辑"))
                           : quesail::trText(QStringLiteral("数据已加载 · %1")).arg(result.readOnlyReason);
}

QString DataPane::applyCommitResult(const quesail::DataCommitResult &result) {
    if (result.cancelled || !result.error.isEmpty()) {
        blocked |= result.commitUnknown;
        if (result.commitUnknown && quesail::isCqlFamily(driver_)) {
            model->canInsertSingleRow = false;
            model->canModifyCqlRow = false;
            model->canUpdateSingleRow = false;
        }
        updateActions();
        auto detail = result.error;
        if (result.rolledBack)
            detail += "\n本批修改已全部回滚，当前页草稿仍保留。";
        if (result.commitUnknown)
            detail += "\n提交结果无法确认，请重新加载核对，避免重复提交。";
        transaction->setText(detail);
        return detail;
    }

    if (auto* enh = DataPaneEnhancements::forPane(this); enh && enh->handleCommitSucceeded()) { updateActions(); return quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3")).arg(result.inserted).arg(result.updated).arg(result.deleted); }
    model->discard(); blocked = true; updateActions(); prepareFirstPage();
    return quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3"))
        .arg(result.inserted).arg(result.updated).arg(result.deleted);
}

void DataPane::preventEditingAfterSchemaChange() {
    blocked = true;
    model->editable = false;
    model->canInsertSingleRow = false;
    model->canModifyCqlRow = false;
    model->canUpdateSingleRow = false;
    updateActions();
    summary->setText("表结构已更新，请刷新数据后再编辑。");
}

void DataPane::preventEditingAfterConnectionChange() {
    stopAutomaticRefresh();
    blocked = true;
    model->editable = false;
    model->canInsertSingleRow = false;
    model->canModifyCqlRow = false;
    model->canUpdateSingleRow = false;
    updateActions();
    transaction->setText(quesail::trText(QStringLiteral("连接配置已修改，请刷新数据后再编辑。")));
}

bool DataPane::matchesTable(const QString &id, const quesail::CatalogNode &table,
                            bool wholeSchema) const {
    return profileId == id && node.database == table.database &&
           node.schema == table.schema &&
           (wholeSchema || node.object == table.object);
}

QString DataPane::tabTitle() const {
    return node.object + QStringLiteral(" · ") + quesail::trText(QStringLiteral("数据")) + (dirty() ? QStringLiteral(" *") : QString());
}

QJsonObject DataPane::viewSettings() const {
    const auto& request = page.request;
    QJsonArray filters, order;
    for (const auto& rule : request.filters) {
        filters << QJsonObject{{"column", rule.column}, {"operator", int(rule.operation)},
                               {"value", QJsonValue::fromVariant(rule.value)}};
    }
    for (const auto& key : request.order)
        order << QJsonObject{{"column", key.column}, {"descending", key.descending}};
    return {{"filterColumn", request.filterColumn},
            {"filter", int(request.filter)},
            {"value", QJsonValue::fromVariant(request.filterValue)},
            {"sortColumn", request.sortColumn},
            {"descending", request.descending},
            {"filterTerms", filters},
            {"filterExpression", request.filterExpression},
            {"sortTerms", order},
            {"matchAny", request.matchAny},
            {"pageSize", request.pageSize}};
}

namespace {
void readViewSettings(quesail::DataPageRequest& request, const QJsonObject& view) {
    request.offset = 0;
    request.afterKey.clear();
    request.cqlCursor.clear();
    request.filterColumn = view["filterColumn"].toInt(-1);
    request.filter = static_cast<Filter>(view.value("filter").toInt(view["filterOp"].toInt()));
    request.filterValue = view.contains("value") ? view["value"].toVariant() : view["filterValue"].toVariant();
    request.sortColumn = view["sortColumn"].toInt(-1);
    request.descending = view["descending"].toBool();
    request.pageSize = qBound(1, view["pageSize"].toInt(100), 1000);
    request.matchAny = view["matchAny"].toBool();
    request.filterExpression = view["filterExpression"].toString();
    request.filters.clear();
    for (const auto& entry : view["filterTerms"].toArray()) {
        const auto term = entry.toObject();
        const auto column = term["column"].toString();
        if (column.isEmpty() || request.filters.size() >= quesail::maxDataFilterTerms) continue;
        request.filters << quesail::DataFilterTerm{column, static_cast<Filter>(term["operator"].toInt()),
                                                   term["value"].toVariant()};
    }
    request.order.clear();
    for (const auto& entry : view["sortTerms"].toArray()) {
        const auto term = entry.toObject();
        const auto column = term["column"].toString();
        if (column.isEmpty() || request.order.size() >= quesail::maxDataSortTerms) continue;
        request.order << quesail::DataSortTerm{column, term["descending"].toBool()};
    }
}
}

void DataPane::openSavedView(const QJsonObject& settings) {
    auto request = page.request;
    readViewSettings(request, settings);
    if (!busy_ && confirmDiscard()) {
        pendingInitialFilter_.reset();
        queue(request, {});
    }
}

void DataPane::editDataCriteria() {
    if (busy_ || page.schema.columns.isEmpty())
        return;
    DataCriteriaDialog dialog(page.schema, controlsRequest(), driver_, this);
    if (dialog.exec() == QDialog::Accepted && confirmDiscard()) {
        pendingInitialFilter_.reset();
        queue(dialog.request(), {});
    }
}

void DataPane::showColumnSortMenu(const QPoint& pos) {
    auto* header = grid->horizontalHeader();
    const int column = header->logicalIndexAt(pos);
    if (busy_ || column < 0 || column >= page.schema.columns.size())
        return;
    const auto name = page.schema.columns[column].name;
    if (quesail::isCqlFamily(driver_) && !quesail::cqlDataSortColumn(page.schema, name))
        return;
    quesail::ui::ContextMenu menu(this);
    using Icon = quesail::ui::QuickActionIcon;
    const auto order = selectedOrder(page.request, page.schema);
    auto applyOrder = [&](QVector<quesail::DataSortTerm> keys) {
        if (!confirmDiscard()) return;
        auto request = controlsRequest();
        request.order = std::move(keys);
        request.sortColumn = -1;
        request.descending = false;
        queue(request, {});
    };
    const auto addDirection = [&](bool descending) {
        const auto icon = descending ? Icon::Down : Icon::Up;
        quesail::ui::addIconAction(menu, icon,
            descending ? quesail::trText(QStringLiteral("降序排序")) : quesail::trText(QStringLiteral("升序排序")),
            this, [&, descending] {
                applyOrder({{name, descending}});
            });
        if (!order.isEmpty() && order.size() < quesail::maxDataSortTerms &&
            std::none_of(order.cbegin(), order.cend(), [&](const auto& key) { return key.column == name; })) {
            quesail::ui::addIconAction(menu, icon,
                descending ? quesail::trText(QStringLiteral("追加降序排序")) : quesail::trText(QStringLiteral("追加升序排序")),
                this, [&, descending] {
                    auto extended = order;
                    extended << quesail::DataSortTerm{name, descending};
                    applyOrder(std::move(extended));
                });
        }
    };
    addDirection(false);
    addDirection(true);
    if (!order.isEmpty()) {
        menu.addSeparator();
        quesail::ui::addIconAction(menu, Icon::Erase, "清除排序", this, [&] { applyOrder({}); });
    }
    const QString colOrderKey = grid->property("quesailColumnOrderKey").toString().trimmed();
    if (!colOrderKey.isEmpty() && header->count() > 1) {
        menu.addSeparator();
        quesail::ui::addIconAction(menu, Icon::Check, QStringLiteral("保存当前列顺序"), this, [this, colOrderKey] {
            quesail::ui::saveGridColumnOrder(*grid, colOrderKey);
        });
        auto* resetColAct = quesail::ui::addIconAction(menu, Icon::Undo, QStringLiteral("重置列顺序"), this, [this, colOrderKey] {
            quesail::ui::resetGridColumnOrder(*grid, colOrderKey);
        });
        resetColAct->setEnabled(!quesail::ui::loadSavedGridColumnOrder(colOrderKey).isEmpty());
    }
    if (auto* enh = DataPaneEnhancements::forPane(this)) enh->appendHeaderMenuActions(menu, column);
    menu.execAt(header->viewport()->mapToGlobal(pos), header);
}

void DataPane::updateSortIndicator() {
    const auto order = selectedOrder(page.request, page.schema);
    auto* header = grid->horizontalHeader();
    header->setSortIndicatorShown(!order.isEmpty());
    if (!order.isEmpty()) {
        for (int col = 0; col < page.schema.columns.size(); ++col) {
            if (page.schema.columns[col].name == order.first().column) {
                header->setSortIndicator(col, order.first().descending ? Qt::DescendingOrder : Qt::AscendingOrder);
                break;
            }
        }
    }
    QStringList terms;
    for (const auto& key : order)
        terms << (key.descending ? quesail::trText(QStringLiteral("%1 降序"))
                                 : quesail::trText(QStringLiteral("%1 升序"))).arg(key.column);
    header->setToolTip(terms.join("，"));
}

void DataPane::exportData() {
    const bool inceptor=usesTranswarpWarehouse(driver_);
    const bool hasAuthoritativeCache = quesail::isGenericJdbc(driver_) || driver_==quesail::DatabaseKind::CnosDb || driver_==quesail::DatabaseKind::IoTDb || driver_==quesail::DatabaseKind::Tdengine || driver_==quesail::DatabaseKind::ClickHouse || driver_==quesail::DatabaseKind::DuckDb || driver_==quesail::DatabaseKind::Databend || quesail::isMySqlFamily(driver_) || driver_ == quesail::DatabaseKind::SQLServer ||
        inceptor || driver_==quesail::DatabaseKind::Snowflake || driver_==quesail::DatabaseKind::DatabricksSql || driver_==quesail::DatabaseKind::Hive || quesail::usesSparkObjectDialect(driver_) || driver_==quesail::DatabaseKind::Impala || quesail::usesTypedPgwireValues(driver_);
    auto result = hasAuthoritativeCache ? page.result : cachedRows();
    if (hasAuthoritativeCache)
        result.truncated |= page.hasMore || page.request.offset > 0 || !history_.isEmpty();
    if (result.columns.isEmpty()) {
        emit statusChanged("请先加载数据再导出");
        return;
    }
    try {
        const auto path = quesail::ui::exportCachedResult(
            this, result, exportContext_, quesail::trText(QStringLiteral("表数据-%1")).arg(node.object), driver_, node.object,
            driver_==quesail::DatabaseKind::IoTDb ? &page.schema :
            (quesail::isGenericJdbc(driver_) || inceptor || driver_==quesail::DatabaseKind::CnosDb || driver_==quesail::DatabaseKind::Tdengine || driver_ == quesail::DatabaseKind::ClickHouse || driver_ == quesail::DatabaseKind::DuckDb || driver_==quesail::DatabaseKind::Databend || driver_ == quesail::DatabaseKind::SQLServer || driver_==quesail::DatabaseKind::Snowflake || driver_==quesail::DatabaseKind::DatabricksSql || driver_==quesail::DatabaseKind::Hive || quesail::usesSparkObjectDialect(driver_) || driver_==quesail::DatabaseKind::Impala ||
             quesail::usesTypedPgwireValues(driver_)) && node.kind == "table" ? &page.schema : nullptr);
        if (!path.isEmpty())
            emit statusChanged(quesail::trText(QStringLiteral("已提交导出任务：%1")).arg(path));
    } catch (const std::exception &error) {
        emit errorOccurred("导出失败", QString::fromUtf8(error.what()));
    }
}

bool DataPane::confirmDiscard(){finishCellEditing();if(!dirty())return true;if(quesail::ui::MessageDialog::question(this,"未提交修改","丢弃当前页尚未提交的数据修改？",QMessageBox::Discard|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Discard)return false;model->discard();return true;}
quesail::DataPageRequest DataPane::controlsRequest() const {
    auto request = page.request;
    request.node = node;
    request.offset = 0;
    request.afterKey.clear();
    request.cqlCursor.clear();
    if (!loaded) { if (node.tableProperties.contains(QStringLiteral("activePartition"))) { request.partitionName = node.tableProperties.value(QStringLiteral("activePartition")).toString(); request.partitionSchema = node.tableProperties.value(QStringLiteral("activePartitionSchema")).toString(); request.sqlServerPartitionFunction = node.tableProperties.value(QStringLiteral("sqlServerPartitionFunction")).toString(); request.sqlServerPartitionKey = node.tableProperties.value(QStringLiteral("sqlServerPartitionKey")).toString(); request.partitionNumber = node.tableProperties.value(QStringLiteral("partitionNumber")).toInt(); } return request; }
    if (partitionBar_) partitionBar_->applyToRequest(request);
    if (pageSize->currentIndex() >= 0) request.pageSize = pageSize->currentData().toInt();
    if (request.filters.isEmpty() && request.filterExpression.isEmpty()) { request.filterColumn = filterColumn->currentData().toInt(); request.filter = static_cast<Filter>(filterOp->currentData().toInt()); request.filterValue = filterValue->text(); }
    if (request.order.isEmpty()) { request.sortColumn = sortColumn->currentData().toInt(); request.descending = direction->currentIndex() == 1; }
    return request;
}

QString DataPane::buildPreviewSelectSql() const {
    const auto req = controlsRequest();
    const auto escapeLiteral = [](QString raw) {
        return QLatin1Char('\'') + raw.replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\'');
    };
    const auto predicate = [&](const QString &name, quesail::DataFilter op, const QVariant &value) -> QString {
        using F = quesail::DataFilter;
        const QString col = quesail::quoteIdentifier(name, driver_);
        const QString raw = value.toString();
        switch (op) {
        case F::Equal: return col + " = " + escapeLiteral(raw);
        case F::NotEqual: return col + " <> " + escapeLiteral(raw);
        case F::Greater: return col + " > " + escapeLiteral(raw);
        case F::AtLeast: return col + " >= " + escapeLiteral(raw);
        case F::Less: return col + " < " + escapeLiteral(raw);
        case F::AtMost: return col + " <= " + escapeLiteral(raw);
        case F::IsNull: return col + " IS NULL";
        case F::IsNotNull: return col + " IS NOT NULL";
        case F::Contains:
        case F::StartsWith: {
            QString pattern = raw;
            pattern.replace("!", "!!").replace("%", "!%").replace("_", "!_");
            if (op == F::Contains) pattern.prepend('%');
            return col + " LIKE " + escapeLiteral(pattern + '%') + " ESCAPE '!'";
        }
        case F::None: return {};
        }
        return {};
    };
    QString filterExpr = req.filterExpression.trimmed();
    if (filterExpr.isEmpty() && !req.filters.isEmpty()) {
        QStringList conditions;
        for (const auto &term : req.filters) {
            const auto condition = predicate(term.column, term.operation, term.value);
            if (!condition.isEmpty()) conditions.append(condition);
        }
        filterExpr = conditions.join(req.matchAny ? " OR " : " AND ");
    } else if (filterExpr.isEmpty() && req.filterColumn >= 0 && req.filterColumn < page.schema.columns.size()) {
        filterExpr = predicate(page.schema.columns.at(req.filterColumn).name, req.filter, req.filterValue);
    }

    const int limit = req.pageSize > 0 ? req.pageSize : 100;
    QString sql = quesail::buildTableSelectQuerySql(driver_, node, filterExpr, limit);

    QStringList orderTerms;
    for (const auto& term : req.order) {
        if (!term.column.isEmpty()) {
            orderTerms.append(quesail::quoteIdentifier(term.column, driver_) +
                              (term.descending ? QStringLiteral(" DESC") : QStringLiteral(" ASC")));
        }
    }
    if (orderTerms.isEmpty() && req.sortColumn >= 0 && req.sortColumn < page.schema.columns.size()) {
        orderTerms.append(quesail::quoteIdentifier(page.schema.columns.at(req.sortColumn).name, driver_) +
                          (req.descending ? QStringLiteral(" DESC") : QStringLiteral(" ASC")));
    }
    if (!orderTerms.isEmpty()) {
        const QString orderClause = QStringLiteral(" ORDER BY ") + orderTerms.join(QStringLiteral(", "));
        const int limitPos = sql.lastIndexOf(QStringLiteral(" LIMIT "), -1, Qt::CaseInsensitive);
        const int fetchPos = sql.lastIndexOf(QStringLiteral(" FETCH FIRST "), -1, Qt::CaseInsensitive);
        const int insertAt = limitPos >= 0 ? limitPos : fetchPos;
        if (insertAt >= 0)
            sql.insert(insertAt, orderClause);
        else
            sql += orderClause;
    }
    if (req.offset > 0 && sql.contains(QStringLiteral(" LIMIT "), Qt::CaseInsensitive))
        sql += QStringLiteral(" OFFSET %1").arg(req.offset);
    return sql;
}
void DataPane::queue(const quesail::DataPageRequest &request,
                     QVector<quesail::DataPageRequest> history) {
    if (busy_)
        return;
    pending = request;
    pendingHistory_ = std::move(history);
    loadPage();
}

void DataPane::applyQuickCellFilter(int column, quesail::DataFilter op, const QVariant &value) {
    if (!loaded || busy_ || column < 0 || column >= model->schema.columns.size() || !confirmDiscard())
        return;
    pendingInitialFilter_.reset();
    auto request = page.request;
    request.node = node;
    request.offset = 0;
    request.afterKey.clear();
    request.cqlCursor.clear();
    request.filters.clear();
    request.filterExpression.clear();
    request.matchAny = false;
    request.filterColumn = column;
    request.filter = op;
    request.filterValue = filterNeedsValue(op) ? value.toString() : QString{};
    queue(request, {});
}

void DataPane::clearQuickFilter() {
    if (!loaded || busy_ || !confirmDiscard())
        return;
    pendingInitialFilter_.reset();
    auto request = page.request;
    request.node = node;
    request.offset = 0;
    request.afterKey.clear();
    request.cqlCursor.clear();
    request.filterColumn = -1;
    request.filter = Filter::None;
    request.filterValue.clear();
    request.filters.clear();
    request.filterExpression.clear();
    request.matchAny = false;
    queue(request, {});
}

void DataPane::requestRefresh() {
    if (!busy_ && confirmDiscard()) {
        auto request = page.request;
        request.refreshSchema = true;
        if (quesail::isCqlFamily(driver_)) {
            request.offset = 0;
            request.cqlCursor.clear();
            queue(request, {});
            return;
        }
        queue(request, history_);
    }
}

void DataPane::prepareFirstPage(){auto request=page.request;request.offset=0;request.afterKey.clear();request.cqlCursor.clear();pending=request;pendingHistory_.clear();}

void DataPane::setDefaultPkSortDescending(bool descending) {
    page.request.descending = descending;
    pending.descending = descending;
}
void DataPane::setShowColumnComments(bool show) {
    model->setShowColumnComments(show);
    if (loaded && grid && model && model->columnCount() > 0)
        quesail::ui::autoFitGridColumns(grid, maxGridColumnWidth_);
}

void DataPane::setInitialFocusMode(const QString &mode) {
    initialFocusMode_ = mode.trimmed().compare(QStringLiteral("filter"), Qt::CaseInsensitive) == 0
        ? QStringLiteral("filter")
        : QStringLiteral("grid");
}

QWidget *DataPane::preferredInitialFocusWidget() const {
    if (initialFocusMode_ == QLatin1String("filter") && filterValue && !quesail::isCqlFamily(driver_))
        return filterValue;
    return grid;
}
bool DataPane::hasActiveFilter() const {
    return page.request.filter != Filter::None ||
           !page.request.filters.isEmpty() ||
           !page.request.filterExpression.isEmpty();
}

quesail::DataFilter DataPane::defaultFilterOperator() {
    return defaultFilterOpSetting();
}

void DataPane::setDefaultFilterOperator(quesail::DataFilter op) {
    saveDefaultFilterOpSetting(op);
}

QVector<QPair<QString, quesail::DataFilter>> DataPane::orderedFilterOperations() {
    return orderedFilterOpsList();
}

QString DataPane::filterOperatorLabel(quesail::DataFilter op) {
    for (const auto& [label, kind] : filterOperations()) {
        if (kind == op)
            return quesail::trText(label);
    }
    return {};
}

void DataPane::rebuildFilterOperatorItems() {
    const auto previous = filterOp->count() > 0 ? filterOp->currentData() : QVariant(int(Filter::None));
    const QSignalBlocker block(filterOp);
    filterOp->clear();
    filterOp->addItem(quesail::trText(QStringLiteral("不筛选")), int(Filter::None));
    QString defaultLabel;
    const auto preferred = defaultFilterOperator();
    for (const auto& [label, op] : orderedFilterOperations()) {
        const QString trLabel = quesail::trText(label);
        filterOp->addItem(trLabel, int(op));
        if (op == preferred)
            defaultLabel = trLabel;
    }
    const int idx = filterOp->findData(previous);
    filterOp->setCurrentIndex(idx >= 0 ? idx : 0);
    filterOp->setToolTip(defaultLabel.isEmpty()
        ? quesail::trText(QStringLiteral("右键可设置默认筛选条件"))
        : quesail::trText(QStringLiteral("当前默认筛选条件：%1（右键可修改）")).arg(defaultLabel));
}

void DataPane::linkColumnToFilterBar(int column, const QVariant &initialValue) {
    if (!loaded || busy_ || column < 0 || column >= model->schema.columns.size() || quesail::isCqlFamily(driver_))
        return;
    page.request.filters.clear();
    page.request.filterExpression.clear();
    page.request.matchAny = false;
    pending.filters.clear();
    pending.filterExpression.clear();
    pending.matchAny = false;

    const auto preferred = defaultFilterOperator();
    {
        const QSignalBlocker colBlock(filterColumn), opBlock(filterOp);
        if (const int colIdx = filterColumn->findData(column); colIdx >= 0)
            filterColumn->setCurrentIndex(colIdx);
        if (const int opIdx = filterOp->findData(int(preferred)); opIdx >= 0)
            filterOp->setCurrentIndex(opIdx);
    }
    if (initialValue.isValid() && !nullValue(initialValue) && filterNeedsValue(preferred))
        filterValue->setText(initialValue.toString());
    else if (!initialValue.isValid() || nullValue(initialValue) || !filterNeedsValue(preferred))
        filterValue->clear();

    updateActions();
    if (filterValue->isEnabled()) {
        filterValue->setFocus();
        filterValue->selectAll();
    } else {
        filterOp->setFocus();
    }
}
void DataPane::applyInitialFilter(const QString &columnName, quesail::DataFilter op, const QVariant &value) {
    auto resetPaginationAndFilter = [this](quesail::DataPageRequest &req) {
        req.node = node;
        req.offset = 0;
        req.afterKey.clear();
        req.cqlCursor.clear();
        req.filterExpression.clear();
        req.matchAny = false;
        req.filterColumn = -1;
        req.filter = Filter::None;
        req.filterValue.clear();
        req.filters.clear();
    };
    history_.clear();
    pendingHistory_.clear();

    if (op == Filter::None || columnName.trimmed().isEmpty()) {
        pendingInitialFilter_.reset();
        resetPaginationAndFilter(page.request);
        resetPaginationAndFilter(pending);
        if (op == Filter::None) {
            const QSignalBlocker filterBlock(filterColumn), opBlock(filterOp);
            filterColumn->setCurrentIndex(0);
            filterOp->setCurrentIndex(0);
            filterValue->clear();
        }
        updateActions();
        return;
    }

    int colIdx = -1;
    const auto &columns = page.schema.columns;
    for (int i = 0; i < columns.size(); ++i) {
        if (columns[i].name == columnName) {
            colIdx = i;
            break;
        }
    }
    if (colIdx < 0) {
        for (int i = 0; i < columns.size(); ++i) {
            if (columns[i].name.compare(columnName, Qt::CaseInsensitive) == 0) {
                colIdx = i;
                break;
            }
        }
    }

    const QString resolvedName = colIdx >= 0 ? columns[colIdx].name : columnName;
    const QVariant normalizedValue = filterNeedsValue(op) ? QVariant(value.toString()) : QVariant{};

    resetPaginationAndFilter(page.request);
    resetPaginationAndFilter(pending);

    const int comboIndex = colIdx >= 0 ? filterColumn->findData(colIdx) : -1;
    if (colIdx >= 0 && comboIndex >= 0 && !quesail::isCqlFamily(driver_)) {
        pendingInitialFilter_.reset();
        {
            const QSignalBlocker filterBlock(filterColumn), opBlock(filterOp);
            filterColumn->setCurrentIndex(comboIndex);
            if (const int opIdx = filterOp->findData(int(op)); opIdx >= 0)
                filterOp->setCurrentIndex(opIdx);
            filterValue->setText(normalizedValue.toString());
        }
        page.request.filterColumn = pending.filterColumn = colIdx;
        page.request.filter = pending.filter = op;
        page.request.filterValue = pending.filterValue = normalizedValue;
    } else {
        const quesail::DataFilterTerm term{resolvedName, op, normalizedValue};
        pendingInitialFilter_ = term;
        page.request.filters = pending.filters = {term};
    }
    updateActions();
}
void DataPane::invalidateTable(const QString &replacementName) {
    pendingInitialFilter_.reset();
    if (!replacementName.isEmpty())
        node.name = node.object = replacementName;
    page.request.node=node;page.schema.node=node;model->schema.node=node;
    if(node.kind=="view" || node.kind=="materializedView") {
        page.request.filterColumn=page.request.sortColumn=-1;
        page.request.filter=quesail::DataFilter::None;page.request.filterValue.clear();page.request.descending=false;
        page.request.filters.clear();
        page.request.filterExpression.clear();
        page.request.order.clear();
        page.request.matchAny = false;
    }
    page.request.offset=0;page.request.afterKey.clear();page.request.cqlCursor.clear();pending=page.request;history_.clear();pendingHistory_.clear();
    blocked=true;loaded=false;model->editable=false;model->canInsertSingleRow=false;model->canModifyCqlRow=false;model->canUpdateSingleRow=false;updateActions();transaction->setText(quesail::trText(node.kind=="view" || node.kind=="materializedView"?QStringLiteral("视图已变化，请刷新后继续查询。"):QStringLiteral("表已变化，请刷新后继续编辑。")));
    emit tabTitleChanged(tabTitle());
}
void DataPane::acceptPage(const quesail::DataPageResult& result) {
    const quesail::OperationTimer timing(quesail::TimedOperation::ApplyTableData);
    page = result;
    loaded = true;
    blocked = false;
    history_ = pendingHistory_;
    const QSignalBlocker filterBlock(filterColumn), sortBlock(sortColumn), operatorBlock(filterOp), sizeBlock(pageSize);
    filterColumn->clear();
    filterColumn->addItem(quesail::trText(QStringLiteral("筛选字段")), -1);
    sortColumn->clear();
    sortColumn->addItem(quesail::trText(QStringLiteral("按主键排序")), -1);
    for (int i = 0; i < result.schema.columns.size(); ++i) {
        const auto& name = result.schema.columns[i].name;
        filterColumn->addItem(name, i);
        sortColumn->addItem(name, i);
    }
    if (pendingInitialFilter_.has_value()) {
        if (!quesail::isCqlFamily(driver_) &&
            page.request.filters.size() == 1 &&
            page.request.filterColumn < 0 &&
            page.request.filter == Filter::None &&
            page.request.filterExpression.isEmpty()) {
            const auto &term = page.request.filters.first();
            int colIdx = -1;
            for (int i = 0; i < result.schema.columns.size(); ++i) {
                if (result.schema.columns[i].name == term.column) {
                    colIdx = i;
                    break;
                }
            }
            if (colIdx < 0) {
                for (int i = 0; i < result.schema.columns.size(); ++i) {
                    if (result.schema.columns[i].name.compare(term.column, Qt::CaseInsensitive) == 0) {
                        colIdx = i;
                        break;
                    }
                }
            }
            if (colIdx >= 0) {
                page.request.filterColumn = colIdx;
                page.request.filter = term.operation;
                page.request.filterValue = term.value;
                page.request.filters.clear();
            }
        }
        pendingInitialFilter_.reset();
    }
    filterColumn->setCurrentIndex(filterColumn->findData(page.request.filterColumn));
    filterOp->setCurrentIndex(filterOp->findData(int(page.request.filter)));
    filterValue->setText(page.request.filterValue.toString());
    sortColumn->setCurrentIndex(sortColumn->findData(page.request.sortColumn));
    direction->setCurrentIndex(page.request.descending ? 1 : 0);
    pageSize->setCurrentIndex(pageSize->findData(page.request.pageSize));
    model->setPage(result);
    updateSortIndicator();
    {
        QStringList currentCols;
        QStringList autoFitSig;
        currentCols.reserve(result.schema.columns.size());
        autoFitSig.reserve(result.schema.columns.size());
        for (const auto& col : result.schema.columns) {
            currentCols << col.name;
            autoFitSig << (col.name + QLatin1Char('\n') + col.type);
        }
        const QString colOrderKey = grid->property("quesailColumnOrderKey").toString().trimmed();
        if (grid->property("quesailColumnOrderSignature").toStringList() != currentCols) {
            grid->setProperty("quesailColumnOrderSignature", currentCols);
            if (!colOrderKey.isEmpty())
                quesail::ui::applySavedGridColumnOrder(*grid, colOrderKey);
        }
        if (lastAutoFitSignature_ != autoFitSig || (!lastAutoFitHadRows_ && model->rowCount() > 0)) {
            lastAutoFitSignature_ = autoFitSig;
            lastAutoFitHadRows_ = model->rowCount() > 0;
            quesail::ui::autoFitGridColumns(grid, maxGridColumnWidth_);
        }
    }
    if (!initialFocusApplied_) {
        initialFocusApplied_ = true;
        if (auto *targetFocus = preferredInitialFocusWidget()) {
            if (isVisible())
                targetFocus->setFocus();
        }
    }
    if (pageProgressLabel_) {
        const int sz = qMax(1, result.request.pageSize);
        const int pageNum = result.request.offset > 0 ? int(result.request.offset / sz) + 1 : int(history_.size()) + 1;
        const bool hasCursor = !result.nextCqlCursor.isEmpty() || !result.result.nextPageCursor.isEmpty() || !result.request.cqlCursor.isEmpty();
        const qint64 knownTotal = (result.hasMore || hasCursor) ? -1 : (result.request.offset > 0 || !result.keyset ? result.request.offset + result.result.rows.size() : qint64(history_.size()) * sz + result.result.rows.size());
        pageProgressLabel_->setText(quesail::formatDataPageProgressText(pageNum, sz, knownTotal, hasCursor));
    }
    if (partitionBar_) partitionBar_->updateFromSchema(result.schema, result.request.partitionName);
    if (jsonView_) jsonView_->setPageData(result);
    summary->setText(quesail::trText(QString("第 %1–%2 行%3"))
        .arg(result.result.rows.isEmpty() ? 0 : result.request.offset + 1)
        .arg(result.request.offset + result.result.rows.size())
        .arg(result.hasMore ? quesail::trText(QStringLiteral("，还有更多")) : QString()));
    updateActions();
    syncTransposedGrid();
    updateSelectionInspector();
}
void DataPane::showCell(){auto index=grid->currentIndex();if(!index.isValid())return;auto value=model->rows[index.row()].values[index.column()];quesail::ui::Dialog dialog(this);dialog.setWindowTitle(model->schema.columns[index.column()].name);dialog.resize(760,530);QVBoxLayout layout(&dialog);QPlainTextEdit text; text.setReadOnly(true);QString content;if(nullValue(value))content="NULL";else if(value.userType()==QMetaType::QByteArray)content=QString::fromLatin1(value.toByteArray().toHex(' '));else{content=value.toString();QJsonParseError error;auto json=QJsonDocument::fromJson(content.toUtf8(),&error);if(error.error==QJsonParseError::NoError)content=QString::fromUtf8(json.toJson(QJsonDocument::Indented));}text.setPlainText(content);layout.addWidget(&text);quesail::ui::PushButton close("关闭");layout.addWidget(&close);connect(&close,&QPushButton::clicked,&dialog,&QDialog::accept);dialog.exec();}
QJsonObject DataPane::sessionState() const {
    auto state = viewSettings();
    state["kind"] = "data";
    state["profileId"] = profileId;
    state["database"] = database;
    state["schema"] = node.schema;
    state["object"] = node.object;
    state["nodeKind"] = node.kind;
    state["filterOp"] = state["filter"];
    state["filterValue"] = state["value"];
    return state;
}

void DataPane::restoreState(const QJsonObject& state) {
    pendingInitialFilter_.reset();
    readViewSettings(page.request, state);
    pending = page.request;
    summary->setText("点击刷新恢复此数据页");
}

qint64 DataPane::cachedDataBytes() const {
    if (page.result.cachedBytes > 0)
        return page.result.cachedBytes;
    qint64 bytes = 0;
    for (const auto &row : model->rows) {
        bytes += sizeof(row);
        for (const auto &v : row.values)
            bytes += sizeof(v) + (v.userType() == QMetaType::QByteArray
                ? v.toByteArray().size() : v.toString().size() * 2);
    }
    return bytes;
}

QVector<DataPane::FilterHistoryEntry> DataPane::loadFilterHistory(const QString &tableKey) {
    const QString key = tableKey.trimmed();
    if (key.isEmpty())
        return {};
    const QByteArray raw = quesail::ui::UiPreferencesCache::instance().value(QStringLiteral("dataPane/filterHistory/") + key).toByteArray();
    if (raw.isEmpty())
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        return {};
    QVector<FilterHistoryEntry> entries;
    for (const QJsonValue &val : doc.array()) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        FilterHistoryEntry entry;
        entry.column = obj.value(QStringLiteral("column")).toString().trimmed();
        entry.op = static_cast<quesail::DataFilter>(obj.value(QStringLiteral("op")).toInt());
        entry.value = obj.value(QStringLiteral("value")).toString();
        if (entry.column.isEmpty() || entry.op == quesail::DataFilter::None)
            continue;
        entries.append(std::move(entry));
        if (entries.size() >= 20)
            break;
    }
    return entries;
}

void DataPane::recordFilterHistory(const QString &tableKey, const FilterHistoryEntry &entry) {
    const QString key = tableKey.trimmed();
    if (key.isEmpty() || entry.column.trimmed().isEmpty() || entry.op == quesail::DataFilter::None)
        return;
    FilterHistoryEntry normalized{entry.column.trimmed(), entry.op, entry.value};
    QVector<FilterHistoryEntry> entries = loadFilterHistory(key);
    entries.removeAll(normalized);
    entries.prepend(std::move(normalized));
    if (entries.size() > 20)
        entries.resize(20);
    QJsonArray arr;
    for (const auto &item : entries) {
        arr.append(QJsonObject{
            {QStringLiteral("column"), item.column},
            {QStringLiteral("op"), int(item.op)},
            {QStringLiteral("value"), item.value}
        });
    }
    quesail::ui::UiPreferencesCache::instance().setValue(QStringLiteral("dataPane/filterHistory/") + key,
                                                       QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

void DataPane::clearFilterHistory(const QString &tableKey) {
    const QString key = tableKey.trimmed();
    if (key.isEmpty())
        return;
    quesail::ui::UiPreferencesCache::instance().remove(QStringLiteral("dataPane/filterHistory/") + key);
}

void DataPane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (!event || event->type() != QEvent::LanguageChange)
        return;
    if (filterColumn && filterColumn->count() > 0 && filterColumn->itemData(0).toInt() == -1)
        filterColumn->setItemText(0, quesail::trText(QStringLiteral("筛选字段")));
    if (sortColumn && sortColumn->count() > 0 && sortColumn->itemData(0).toInt() == -1)
        sortColumn->setItemText(0, quesail::trText(QStringLiteral("按主键排序")));
    if (direction && direction->count() >= 2) {
        direction->setItemText(0, quesail::trText(QStringLiteral("升序")));
        direction->setItemText(1, quesail::trText(QStringLiteral("降序")));
    }
    rebuildFilterOperatorItems();
    if (pageProgressLabel_) {
        if (!loaded) {
            pageProgressLabel_->setText(quesail::trText(QStringLiteral("第 1 页")));
        } else {
            const int sz = qMax(1, page.request.pageSize);
            const int pageNum = page.request.offset > 0 ? int(page.request.offset / sz) + 1 : int(history_.size()) + 1;
            const bool hasCursor = !page.nextCqlCursor.isEmpty() || !page.result.nextPageCursor.isEmpty() || !page.request.cqlCursor.isEmpty();
            const qint64 knownTotal = (page.hasMore || hasCursor) ? -1 : (page.request.offset > 0 || !page.keyset ? page.request.offset + page.result.rows.size() : qint64(history_.size()) * sz + page.result.rows.size());
            pageProgressLabel_->setText(quesail::formatDataPageProgressText(pageNum, sz, knownTotal, hasCursor));
        }
    }
    if (loaded && summary) {
        summary->setText(quesail::trText(QString("第 %1–%2 行%3"))
            .arg(page.result.rows.isEmpty() ? 0 : page.request.offset + 1)
            .arg(page.request.offset + page.result.rows.size())
            .arg(page.hasMore ? quesail::trText(QStringLiteral("，还有更多")) : QString()));
    }
    emit tabTitleChanged(tabTitle());
}

QString DataPane::formatPageProgressLabel(int pageNumber, int pageSize, qint64 knownTotalRows) {
    return quesail::formatDataPageProgressText(pageNumber, pageSize, knownTotalRows, false);
}

bool DataPane::eventFilter(QObject *watched, QEvent *event) {
    if (grid && watched == grid->viewport() && loaded && !busy_) {
        if (event->type() == QEvent::MouseButtonPress) {
            const auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton && me->modifiers().testFlag(Qt::ControlModifier)) {
                const QModelIndex idx = grid->indexAt(me->pos());
                if (idx.isValid() && model->hasForeignKeyAtColumn(idx.column())) {
                    fkPressIndex_ = idx;
                } else {
                    fkPressIndex_ = QModelIndex();
                }
            } else {
                fkPressIndex_ = QModelIndex();
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            const auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton &&
                me->modifiers().testFlag(Qt::ControlModifier) &&
                fkPressIndex_.isValid()) {
                const QModelIndex releaseIdx = grid->indexAt(me->pos());
                const QModelIndex pressed = fkPressIndex_;
                fkPressIndex_ = QModelIndex();
                if (releaseIdx == pressed && pressed.row() >= 0 && pressed.row() < model->rows.size() &&
                    pressed.column() >= 0 && pressed.column() < model->schema.columns.size()) {
                    const auto &row = model->rows.at(pressed.row());
                    const auto &colDef = model->schema.columns.at(pressed.column());
                    const auto &cellVal = row.values.at(pressed.column());
                    const bool defaultValue = row.defaulted.contains(pressed.column()) ||
                        (row.state == quesail::DataRowState::Inserted && !row.touched.contains(pressed.column()));
                    if (!defaultValue && !nullValue(cellVal)) {
                        const auto targets = quesail::findOutgoingFkJumps(
                            model->schema, colDef.name, cellVal, driver_);
                        if (!targets.isEmpty()) {
                            grid->setCurrentIndex(pressed);
                            if (me->modifiers().testFlag(Qt::ShiftModifier))
                                emit foreignKeyJumpRequested(targets.first(), cellVal);
                            else
                                previewForeignKeyRow(targets.first(), cellVal);
                            return true;
                        }
                    }
                }
            }
        }
    }
    return WorkspacePane::eventFilter(watched, event);
}

QVector<quesail::FkJumpTarget> DataPane::currentCellForeignKeyTargets(QVariant *cellValueOut) const {
    if (!loaded || !grid || !model)
        return {};
    const QModelIndex idx = grid->currentIndex();
    if (!idx.isValid() || idx.row() < 0 || idx.row() >= model->rows.size() ||
        idx.column() < 0 || idx.column() >= model->schema.columns.size())
        return {};
    const auto &row = model->rows.at(idx.row());
    const auto &colDef = model->schema.columns.at(idx.column());
    const auto &cellVal = row.values.at(idx.column());
    const bool defaultValue = row.defaulted.contains(idx.column()) ||
        (row.state == quesail::DataRowState::Inserted && !row.touched.contains(idx.column()));
    if (defaultValue || nullValue(cellVal) || colDef.name.isEmpty())
        return {};
    if (cellValueOut)
        *cellValueOut = cellVal;
    return quesail::findOutgoingFkJumps(model->schema, colDef.name, cellVal, driver_);
}

void DataPane::triggerForeignKeyAtCurrentCell(bool previewOnly) {
    QVariant cellVal;
    const auto targets = currentCellForeignKeyTargets(&cellVal);
    if (targets.isEmpty())
        return;
    if (targets.size() == 1) {
        if (previewOnly)
            previewForeignKeyRow(targets.first(), cellVal);
        else
            emit foreignKeyJumpRequested(targets.first(), cellVal);
        return;
    }
    quesail::ui::ContextMenu menu(this);
    for (const auto &target : targets) {
        const QString targetName = target.targetSchema.isEmpty()
            ? target.targetTable
            : (target.targetSchema + QLatin1Char('.') + target.targetTable);
        quesail::ui::addIconAction(
            menu,
            previewOnly ? quesail::ui::QuickActionIcon::Views : quesail::ui::QuickActionIcon::Link,
            QStringLiteral("%1 (%2)").arg(targetName, target.targetColumn),
            this, [this, previewOnly, target, cellVal] {
                if (previewOnly)
                    previewForeignKeyRow(target, cellVal);
                else
                    emit foreignKeyJumpRequested(target, cellVal);
            });
    }
    QToolButton *anchor = previewOnly ? fkPreviewButton_ : fkJumpButton_;
    const QPoint pos = anchor ? anchor->mapToGlobal(QPoint(0, anchor->height())) : QCursor::pos();
    menu.execAt(pos, anchor ? static_cast<QWidget *>(anchor) : static_cast<QWidget *>(this));
}

void DataPane::previewForeignKeyRow(const quesail::FkJumpTarget &target, const QVariant &value) {
    const auto profile = targetProfile();
    if (!profile) {
        quesail::ui::MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("预览引用行")),
            quesail::trText(QStringLiteral("无法获取当前连接凭据，请先重新连接后再试。")));
        return;
    }

    const QString qualifiedTarget = target.targetSchema.isEmpty()
        ? target.targetTable
        : (target.targetSchema + QLatin1Char('.') + target.targetTable);

    quesail::ui::Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("fkPreviewDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("外键关联行预览 · %1")).arg(qualifiedTarget));
    dialog.resize(680, 380);

    auto *root = new QVBoxLayout(&dialog);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(8);

    auto *infoLabel = new QLabel(
        quesail::trText(QStringLiteral("目标表：%1 · 条件：%2 = %3"))
            .arg(qualifiedTarget, target.targetColumn, value.toString()),
        &dialog);
    infoLabel->setObjectName(QStringLiteral("sectionTitle"));
    infoLabel->setTextFormat(Qt::PlainText);
    infoLabel->setWordWrap(true);
    root->addWidget(infoLabel);

    auto *statusLabel = new QLabel(quesail::trText(QStringLiteral("正在查询引用记录")), &dialog);
    statusLabel->setObjectName(QStringLiteral("muted"));
    statusLabel->setTextFormat(Qt::PlainText);
    statusLabel->setWordWrap(true);
    root->addWidget(statusLabel);

    auto *previewGrid = new quesail::ui::ObjectGrid(&dialog);
    previewGrid->setObjectName(QStringLiteral("fkPreviewGrid"));
    auto *previewModel = new ResultModel(previewGrid);
    previewModel->setPageSize(20);
    previewGrid->setModel(previewModel);
    previewGrid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    root->addWidget(previewGrid, 1);

    auto *footerRow = new QHBoxLayout;
    footerRow->addStretch(1);
    auto *jumpBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("跳转到关联行")), &dialog);
    jumpBtn->setObjectName(QStringLiteral("fkPreviewJumpBtn"));
    jumpBtn->setProperty("primary", true);
    auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), &dialog);
    closeBtn->setObjectName(QStringLiteral("fkPreviewCloseBtn"));
    footerRow->addWidget(jumpBtn);
    footerRow->addWidget(closeBtn);
    root->addLayout(footerRow);

    bool jumpRequested = false;
    connect(jumpBtn, &QPushButton::clicked, &dialog, [&] {
        jumpRequested = true;
        dialog.accept();
    });
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::reject);

    quesail::CatalogNode dest = tableNode();
    dest.kind = QStringLiteral("table");
    dest.schema = target.targetSchema.isEmpty() ? tableNode().schema : target.targetSchema;
    dest.name = target.targetTable;
    dest.object = target.targetTable;
    dest.key = target.targetTable;

    quesail::DataPageRequest req;
    req.node = dest;
    req.pageSize = 20;
    req.filters = {{target.targetColumn, quesail::DataFilter::Equal, value.toString()}};

    const QString previewReqId = QStringLiteral("fk-preview-%1")
        .arg(QUuid::createUuid().toString(QUuid::Id128));
    QPointer<DataPane> self(this);
    QPointer<quesail::ui::Dialog> dlgPtr(&dialog);
    QPointer<QLabel> statusPtr(statusLabel);
    QPointer<ResultModel> modelPtr(previewModel);
    QPointer<quesail::ui::ObjectGrid> gridPtr(previewGrid);

    const auto conn = connect(&service_, &quesail::QueryService::dataPageCompleted, &dialog,
        [previewReqId, dlgPtr, statusPtr, modelPtr, gridPtr](
            const QString &completedId, const quesail::DataPageResult &res) {
            if (completedId != previewReqId || !dlgPtr)
                return;
            if (!res.error.isEmpty()) {
                if (statusPtr)
                    statusPtr->setText(quesail::trText(QStringLiteral("预览失败：%1")).arg(res.error));
                return;
            }
            if (modelPtr)
                modelPtr->setResult(res.result);
            if (gridPtr)
                gridPtr->resizeColumnsToContents(); // perf-allow: bounded FK reference preview dialog
            if (statusPtr) {
                statusPtr->setText(res.result.rows.isEmpty()
                    ? quesail::trText(QStringLiteral("未找到匹配的关联记录（0 行）"))
                    : quesail::trText(QStringLiteral("已加载 %1 条关联记录"))
                          .arg(res.result.rows.size()));
            }
        });

    if (!service_.dataPage(*profile, req, previewReqId)) {
        statusLabel->setText(quesail::trText(QStringLiteral("当前有其他读写操作正在执行，请稍后再试，或直接点击“跳转到关联行”。")));
    }

    dialog.exec();
    disconnect(conn);
    if (!self)
        return;
    service_.cancelRead(previewReqId);

    if (jumpRequested)
        emit foreignKeyJumpRequested(target, value);
}

void DataPane::setFreezeTransposedFieldColumns(bool freeze) {
    freezeTransposedFieldColumns_ = freeze;
    if (transposedGrid_)
        quesail::ui::setTransposedResultGridFreezeFieldColumns(transposedGrid_, freeze);
}

void DataPane::setMaxGridColumnWidth(int px) {
    maxGridColumnWidth_ = qBound(quesail::ui::kMinMaxGridColumnWidth, px, quesail::ui::kMaxMaxGridColumnWidth);
    if (loaded && grid && model && model->columnCount() > 0)
        quesail::ui::autoFitGridColumns(grid, maxGridColumnWidth_);
    if (transposedGrid_ && transposedGrid_->model() && transposedGrid_->model()->columnCount() > 0) {
        quesail::ui::autoFitGridColumns(transposedGrid_, maxGridColumnWidth_);
        quesail::ui::syncTransposedResultGridFrozenColumns(transposedGrid_);
    }
}

void DataPane::ensureInspectorViews() {
    if (!bodySplitter_) return;
    if (!transposedGrid_) {
        transposedGrid_ = quesail::ui::createTransposedResultGrid(bodySplitter_);
        transposedGrid_->setObjectName(QStringLiteral("dataTransposedGrid"));
        quesail::ui::configureResultGrid(transposedGrid_);
        quesail::ui::setTransposedResultGridFreezeFieldColumns(transposedGrid_, freezeTransposedFieldColumns_);
        transposedGrid_->hide();
        bodySplitter_->insertWidget(1, transposedGrid_);
        bodySplitter_->setStretchFactor(1, 1);
    }
    if (!inspectorDrawer_) {
        inspectorDrawer_ = new quesail::ui::CellInspectorDrawer(bodySplitter_);
        inspectorDrawer_->setObjectName(QStringLiteral("dataCellInspectorDrawer"));
        inspectorDrawer_->hide();
        bodySplitter_->addWidget(inspectorDrawer_);
        bodySplitter_->setStretchFactor(bodySplitter_->indexOf(inspectorDrawer_), 0);
        connect(inspectorDrawer_, &quesail::ui::CellInspectorDrawer::closeRequested, this, [this] {
            if (inspectorDrawer_ && bodySplitter_)
                quesail::ui::animateSplitterPane(bodySplitter_, bodySplitter_->indexOf(inspectorDrawer_), false, 340);
        });
    }
}

void DataPane::syncTransposedGrid() {
    if (!transposedGrid_)
        return;
    const bool active = inspectorBtn_ && inspectorBtn_->isChecked();
    if (!active) {
        transposedGrid_->hide();
        if (grid)
            grid->show();
        return;
    }

    QAbstractTableModel *prevModel = transposedModel_;
    transposedModel_.clear();
    if (auto *oldSel = transposedGrid_->selectionModel(); oldSel && oldSel->parent() == transposedGrid_)
        oldSel->deleteLater();
    transposedGrid_->setModel(nullptr);
    if (prevModel)
        prevModel->deleteLater();

    auto *transposed = quesail::ui::createTransposedResultModel(model, 1000, transposedGrid_);
    transposedModel_ = transposed;
    transposedGrid_->setModel(transposed);

    bool hasTypes = false;
    bool hasComments = false;
    if (transposed) {
        const int fieldCount = transposed->rowCount();
        for (int r = 0; r < fieldCount; ++r) {
            if (!transposed->index(r, 1).data(Qt::DisplayRole).toString().trimmed().isEmpty())
                hasTypes = true;
            if (!transposed->index(r, 2).data(Qt::DisplayRole).toString().trimmed().isEmpty())
                hasComments = true;
            if (hasTypes && hasComments)
                break;
        }
    }
    transposedGrid_->setColumnHidden(1, !hasTypes);
    transposedGrid_->setColumnHidden(2, !hasComments);
    quesail::ui::autoFitGridColumns(transposedGrid_, maxGridColumnWidth_);
    quesail::ui::setTransposedResultGridFreezeFieldColumns(transposedGrid_, freezeTransposedFieldColumns_);
    quesail::ui::syncTransposedResultGridFrozenColumns(transposedGrid_);

    if (auto *sel = transposedGrid_->selectionModel()) {
        connect(sel, &QItemSelectionModel::currentChanged, this,
                [this](const QModelIndex &cur, const QModelIndex &) {
                    if (!grid || !model || !cur.isValid())
                        return;
                    const int fieldRow = cur.row();
                    if (fieldRow < 0 || fieldRow >= model->columnCount() || model->rowCount() <= 0)
                        return;
                    const int srcRow = cur.column() >= 3
                        ? qBound(0, cur.column() - 3, model->rowCount() - 1)
                        : qMax(0, grid->currentIndex().row());
                    const QModelIndex targetIdx = model->index(srcRow, fieldRow);
                    if (targetIdx.isValid() && grid->currentIndex() != targetIdx) {
                        grid->setCurrentIndex(targetIdx);
                        updateSelectionInspector();
                    }
                });
    }

    if (grid)
        grid->hide();
    transposedGrid_->show();
    if (model && model->rowCount() > 0 && model->columnCount() > 0 &&
        grid && !grid->currentIndex().isValid()) {
        grid->setCurrentIndex(model->index(0, 0));
    }
    quesail::ui::syncTransposedResultGridFrozenColumns(transposedGrid_);
}

void DataPane::updateSelectionInspector() {
    if (!inspectorDrawer_ || !inspectorDrawer_->isVisible() || !model || !grid)
        return;
    QModelIndex cur = grid->currentIndex();
    if (!cur.isValid() && model->rowCount() > 0 && model->columnCount() > 0)
        cur = model->index(0, 0);
    if (!cur.isValid() || cur.row() < 0 || cur.row() >= model->rows.size() || model->schema.columns.isEmpty()) {
        inspectorDrawer_->clear();
        return;
    }

    const int colCount = model->schema.columns.size();
    QStringList cols;
    QVector<QVariant> rowVals;
    QStringList colComments;
    QStringList colTypes;
    cols.reserve(colCount);
    rowVals.reserve(colCount);
    colComments.reserve(colCount);
    colTypes.reserve(colCount);

    const auto &rowValues = model->rows.at(cur.row()).values;
    for (int c = 0; c < colCount; ++c) {
        const auto &colDef = model->schema.columns.at(c);
        cols.append(colDef.name);
        rowVals.append(c < rowValues.size() ? rowValues.at(c) : QVariant());
        colComments.append(colDef.comment);
        colTypes.append(colDef.type);
    }
    const QString focusedType = (cur.column() >= 0 && cur.column() < colTypes.size())
        ? colTypes.at(cur.column())
        : QString();
    inspectorDrawer_->inspectRow(cols, rowVals, cur.column(), focusedType, colComments, colTypes);
}
