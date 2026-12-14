#include "cql_view_dialog.hpp"
#include "database_action_form.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"

#include <QJsonArray>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QUuid>
#include <algorithm>
#include <limits>

namespace ui = quesail::ui;
namespace appearance = ui::databaseActionForm;

namespace {
void initializeList(ui::ObjectList &list, QStandardItemModel &model, const QString &name) {
    list.setObjectName(name);
    list.setModel(&model);
    list.setEditTriggers(QAbstractItemView::NoEditTriggers);
    list.setMinimumHeight(130);
}
} // namespace

CqlViewPane::CqlViewPane(quesail::ConnectionProfile profile,
                         quesail::CatalogNode node,
                         bool edit,
                         quesail::QueryService &service,
                         ObjectProfileProvider authenticate,
                         QWidget *parent)
    : ObjectDesignPane(parent),
      profile_(std::move(profile)),
      node_(std::move(node)),
      edit_(edit),
      service_(service),
      authenticate_(std::move(authenticate)),
      saveId_(QUuid::createUuid().toString(QUuid::Id128)),
      projection_(this),
      keyModel_(this) {
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = node_.database;
    setObjectName("cqlViewPane");

    const QString title = edit_ ? "编辑物化视图属性" : "新建物化视图";
    auto *layout = appearance::layout(*this, title,
                                      profile_.name + " / " + node_.schema +
                                          (edit_ ? " / " + node_.object : QString{}),
                                      "database");
    auto *split = new QSplitter;
    split->setChildrenCollapsible(false);

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->viewport()->setAutoFillBackground(false);
    auto *left = new QWidget;
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 8, 0);

    auto *form = ui::connectionForm::section(leftLayout, edit_ ? "视图属性" : "视图定义", "sliders-horizontal");
    formContainer_ = form->parentWidget();
    comment_ = new ui::MultiLineInput;
    comment_->setMaximumHeight(65);
    comment_->setObjectName("cqlViewComment");
    comment_->setProperty("databaseActionInput", true);
    if (edit_) {
        grace_ = new ui::NumberInput;
        grace_->setObjectName("cqlViewGcGrace");
        grace_->setRange(0, std::numeric_limits<int>::max());
        form->addRow("墓碑保留期（秒）", grace_);
    } else {
        name_ = new ui::TextInput;
        name_->setObjectName("cqlViewName");
        name_->setProperty("databaseActionInput", true);
        form->addRow("物化视图名称", name_);
        source_ = new ui::Select;
        source_->setObjectName("cqlViewSource");
        form->addRow("源表", source_);

        auto *lists = new QWidget;
        auto *listSplit = new QHBoxLayout(lists);
        listSplit->setContentsMargins(0, 0, 0, 0);
        auto *selectFields = new QVBoxLayout;
        auto *columnList = new ui::ObjectList;
        initializeList(*columnList, projection_, "cqlViewProjection");
        selectFields->addWidget(appearance::message("输出字段"));
        selectFields->addWidget(columnList);
        listSplit->addLayout(selectFields, 1);

        auto *keyFields = new QVBoxLayout;
        keyList_ = new ui::ObjectList;
        initializeList(*keyList_, keyModel_, "cqlViewKeyColumns");
        keyFields->addWidget(appearance::message("主键字段顺序"));
        keyFields->addWidget(keyList_);
        listSplit->addLayout(keyFields, 1);
        form->addRow(lists);

        auto *controls = new QWidget;
        auto *keyRow = new QHBoxLayout(controls);
        keyRow->setContentsMargins(0, 0, 0, 0);
        extraKey_ = new ui::Select;
        extraKey_->setObjectName("cqlViewExtraKey");
        keyRow->addWidget(extraKey_, 1);
        addKey_ = new ui::PushButton("添加");
        removeKey_ = new ui::PushButton("移除");
        up_ = new ui::PushButton("上移");
        down_ = new ui::PushButton("下移");
        for (auto *button : {addKey_, removeKey_, up_, down_}) {
            button->setAutoDefault(false);
            keyRow->addWidget(button);
        }
        form->addRow("可选主键字段", controls);
        partitionCount_ = new ui::NumberInput;
        partitionCount_->setObjectName("cqlViewPartitionCount");
        partitionCount_->setRange(1, 1);
        form->addRow("分区字段数量", partitionCount_);
        form->addRow(appearance::message("主键列表中的前若干项作为分区字段，其余为聚簇字段。"));
    }
    form->addRow("注释", comment_);
    leftLayout->addStretch();
    scroll->setWidget(left);
    split->addWidget(scroll);

    auto *right = new QWidget;
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    preview_ = appearance::sqlPreview(rightLayout, profile_.driver, "cqlViewPreview");
    preview_->setMinimumWidth(300);
    split->addWidget(right);
    split->setSizes({480, 420});
    layout->addWidget(split, 1);

    notice_ = appearance::message("");
    notice_->setObjectName("cqlViewStatus");
    layout->addWidget(notice_);

    auto *footer = appearance::footerBar(layout);
    reload_ = new ui::PushButton("重新读取");
    reload_->setObjectName("cqlViewReload");
    close_ = new ui::PushButton("关闭");
    close_->setObjectName("cqlViewClose");
    save_ = new ui::PushButton(edit_ ? "保存修改" : "新建物化视图");
    save_->setObjectName("executeNamespaceCreate");
    for (auto *button : {reload_, close_, save_})
        button->setAutoDefault(false);
    footer->addWidget(reload_);
    footer->addStretch();
    footer->addWidget(close_);
    footer->addWidget(save_);

    connect(comment_, &QPlainTextEdit::textChanged, this, [this] { rebuild(); });
    connect(reload_, &QPushButton::clicked, this, [this] { requestLoad(); });
    connect(close_, &QPushButton::clicked, this, [this] { cancelOrClose(); });
    connect(save_, &QPushButton::clicked, this, [this] { requestExecute(); });

    if (edit_) {
        grace_->setEnabled(false);
        comment_->setEnabled(false);
        connect(grace_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { rebuild(); });
        connect(&service_, &quesail::QueryService::objectDetailsCompleted, this,
                [this](const QString &id, const quesail::CatalogObjectDetails &result) {
                    if (id != requestId_)
                        return;
                    loading_ = false;
                    const auto seconds = result.settings.value("gcGraceSeconds", -1).toInt();
                    if (result.cancelled || !result.error.isEmpty() || seconds < 0) {
                        notice_->setText(result.cancelled
                                             ? QString("读取已停止，请重新读取属性。")
                                             : result.error.isEmpty() ? QString("未能读取当前属性，请刷新目录后重试。") : result.error);
                        rebuild();
                        emit activityChanged();
                        return;
                    }
                    request_.previous = quesail::CqlViewOptions{result.settings.value("comment").toString(), seconds};
                    {
                        const QSignalBlocker bGrace(grace_), bComment(comment_);
                        grace_->setValue(seconds);
                        comment_->setPlainText(request_.previous->comment);
                    }
                    grace_->setEnabled(true);
                    comment_->setEnabled(true);
                    notice_->clear();
                    rebuild();
                    emit activityChanged();
                });
    } else {
        connect(name_, &QLineEdit::textChanged, this, [this] { rebuild(); });
        connect(&projection_, &QStandardItemModel::itemChanged, this, [this] { rebuild(); });
        connect(keyList_->selectionModel(), &QItemSelectionModel::currentChanged, this, [this] { selectionChanged(); });
        connect(extraKey_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { selectionChanged(); });
        connect(partitionCount_, qOverload<int>(&QSpinBox::valueChanged), this,
                [this] { renderKeys(keyList_->currentIndex().row()); });
        connect(addKey_, &QPushButton::clicked, this, [this] {
            const auto selected = extraKey_->currentData().toString();
            if (selected.isEmpty() || keys_.contains(selected) || keys_.size() != required_.size())
                return;
            keys_ << selected;
            renderKeys(keys_.size() - 1);
        });
        connect(removeKey_, &QPushButton::clicked, this, [this] {
            const int i = keyList_->currentIndex().row();
            if (i < 0 || i >= keys_.size() || required_.contains(keys_[i]))
                return;
            keys_.removeAt(i);
            renderKeys(qMin(i, int(keys_.size()) - 1));
        });
        connect(up_, &QPushButton::clicked, this, [this] { moveKey(-1); });
        connect(down_, &QPushButton::clicked, this, [this] { moveKey(1); });
        connect(source_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
            request_.source = source_->currentData().value<quesail::CatalogNode>();
            loading_ = true;
            keys_.clear();
            required_.clear();
            projection_.clear();
            renderKeys();
            save_->setEnabled(false);
            if (request_.source.kind == "table")
                requestCatalog(request_.source, "columns");
            else {
                loading_ = false;
                rebuild();
            }
        });
        connect(&service_, &quesail::QueryService::catalogCompleted, this,
                [this](const QString &id, const quesail::CatalogResult &result) {
                    if (id != catalogId_)
                        return;
                    loading_ = false;
                    source_->setEnabled(node_.kind != "table");
                    if (result.cancelled || !result.error.isEmpty() || result.truncated) {
                        notice_->setText(result.cancelled
                                             ? QString("目录读取已停止。")
                                             : result.error.isEmpty() ? QString("未能完整读取目录。") : result.error);
                        rebuild();
                        emit activityChanged();
                        return;
                    }
                    notice_->clear();
                    if (catalogKind_ == "tables") {
                        const QSignalBlocker block(source_);
                        source_->clear();
                        source_->addItem("选择源表");
                        availableTables_.clear();
                        for (const auto &table : result.nodes) {
                            if (!QUuid(table.key).isNull()) {
                                availableTables_.append(table);
                                source_->addItem(table.name, QVariant::fromValue(table));
                            }
                        }
                        if (source_->count() == 1)
                            notice_->setText("此键空间没有可用的源表。");
                        rebuild();
                        emit activityChanged();
                        return;
                    }
                    applyColumns(result.nodes);
                    emit activityChanged();
                });
        if (node_.kind == "table") {
            const QSignalBlocker blockSource(source_);
            request_.source = node_;
            source_->addItem(node_.object, QVariant::fromValue(node_));
            source_->setEnabled(false);
        }
    }

    connect(&service_, &quesail::QueryService::objectChangeCompleted, this,
            [this](const QString &id, const quesail::CatalogObjectChangeResult &result) {
                if (id != saveId_)
                    return;
                saving_ = false;
                if (result.applied) {
                    saved_ = true;
                    updateTitle();
                    emit activityChanged();
                    emit applied(node_);
                    return;
                }
                formContainer_->setEnabled(true);
                notice_->setText(result.cancelled ? QString("操作已停止，请刷新目录核对状态。") : result.error);
                rebuild();
                emit activityChanged();
            });

    rebuild();
}

bool CqlViewPane::matchesTarget(const QString &id, const quesail::CatalogNode &node) const {
    return profileId == id && edit_ &&
           node_.schema == node.schema &&
           node_.object == node.object;
}

void CqlViewPane::focusInput() {
    if (name_) {
        name_->setFocus();
        name_->selectAll();
    } else if (grace_) {
        grace_->setFocus();
    }
}

void CqlViewPane::requestLoad() {
    if (saving_ || serviceBusy_)
        return;
    if (edit_) {
        const auto target = authenticate_ ? authenticate_() : std::optional<quesail::ConnectionProfile>(profile_);
        if (!target)
            return;
        requestId_ = QUuid::createUuid().toString(QUuid::Id128);
        if (!service_.objectDetails(*target, node_, requestId_)) {
            notice_->setText("请等待当前数据库操作完成后再重新读取。");
            return;
        }
        loading_ = true;
        grace_->setEnabled(false);
        comment_->setEnabled(false);
        notice_->setText("正在读取当前属性…");
        rebuild();
        emit activityChanged();
        return;
    }
    if (node_.kind == "table") {
        requestCatalog(node_, "columns");
    } else if (request_.source.kind == "table") {
        requestCatalog(request_.source, "columns");
    } else {
        requestCatalog(node_, "tables");
    }
}

void CqlViewPane::requestCatalog(quesail::CatalogNode parent, const QString &kind) {
    if (saving_ || serviceBusy_)
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<quesail::ConnectionProfile>(profile_);
    if (!target)
        return;
    catalogId_ = QUuid::createUuid().toString(QUuid::Id128);
    parent.kind = kind;
    catalogKind_ = kind;
    if (!service_.catalog(*target, parent, catalogId_, true)) {
        source_->setEnabled(node_.kind != "table");
        notice_->setText("请等待当前操作完成后重新读取目录。");
        return;
    }
    loading_ = true;
    preview_->setSourceSql({});
    preview_->setPlaceholderText("正在读取目录…");
    save_->setEnabled(false);
    source_->setEnabled(false);
    notice_->setText("正在读取目录…");
    rebuild();
    emit activityChanged();
}

void CqlViewPane::applyColumns(const QVector<quesail::CatalogNode> &columns) {
    const QSignalBlocker blockExtra(extraKey_), blockCount(partitionCount_);
    request_.sourceColumns = columns;
    projection_.clear();
    extraKey_->clear();
    QVector<QPair<int, QString>> partition, clustering;
    for (const auto &column : columns) {
        const auto role = column.tableProperties.value("cqlColumnKind").toString();
        const auto position = column.tableProperties.value("cqlColumnPosition").toInt();
        if (role == "partition_key")
            partition.push_back({position, column.name});
        else if (role == "clustering")
            clustering.push_back({position, column.name});
        else if (role == "regular")
            extraKey_->addItem(column.name, column.name);
        else
            continue;
        auto *field = new QStandardItem(column.name);
        field->setToolTip(column.detail);
        field->setCheckable(true);
        field->setCheckState(Qt::Checked);
        projection_.appendRow(field);
    }
    std::sort(partition.begin(), partition.end());
    std::sort(clustering.begin(), clustering.end());
    keys_.clear();
    for (const auto &key : partition)
        keys_ << key.second;
    for (const auto &key : clustering)
        keys_ << key.second;
    required_ = QSet<QString>(keys_.cbegin(), keys_.cend());
    partitionCount_->setMaximum(qMax(1, int(keys_.size())));
    partitionCount_->setValue(qMax(1, int(partition.size())));
    loading_ = false;
    renderKeys();
}

void CqlViewPane::selectionChanged() {
    if (edit_)
        return;
    const int position = keyList_->currentIndex().row();
    const bool ready = !loading_ && !saving_ && !request_.sourceColumns.isEmpty();
    addKey_->setEnabled(ready && extraKey_->currentIndex() >= 0 && keys_.size() == required_.size());
    removeKey_->setEnabled(ready && position >= 0 && !required_.contains(keys_.value(position)));
    up_->setEnabled(ready && position > 0);
    down_->setEnabled(ready && position >= 0 && position + 1 < keys_.size());
}

void CqlViewPane::renderKeys(int selected) {
    if (edit_)
        return;
    const QSignalBlocker blockCount(partitionCount_);
    partitionCount_->setMaximum(qMax(1, int(keys_.size())));
    keyModel_.clear();
    for (int i = 0; i < keys_.size(); ++i) {
        const auto role = i < partitionCount_->value() ? QString("分区") : QString("聚簇");
        keyModel_.appendRow(new QStandardItem(keys_.at(i) + "  ·  " + role));
    }
    keyList_->setCurrentIndex(keyModel_.index(selected, 0));
    {
        const QScopedValueRollback<bool> guard(updatingProjection_, true);
        for (int i = 0; i < projection_.rowCount(); ++i) {
            auto *field = projection_.item(i);
            const bool key = keys_.contains(field->text());
            if (key)
                field->setCheckState(Qt::Checked);
            field->setCheckable(!key);
        }
    }
    selectionChanged();
    rebuild();
}

void CqlViewPane::moveKey(int offset) {
    const int from = keyList_->currentIndex().row(), to = from + offset;
    if (from < 0 || to < 0 || from >= keys_.size() || to >= keys_.size())
        return;
    keys_.move(from, to);
    renderKeys(to);
}

void CqlViewPane::rebuild() {
    const bool opBusy = loading_ || saving_;
    const bool blocked = opBusy || serviceBusy_;
    reload_->setEnabled(!blocked);
    close_->setText(opBusy ? "停止" : "关闭");
    save_->setEnabled(false);
    if (opBusy || updatingProjection_ || (edit_ && !request_.previous.has_value()) ||
        (!edit_ && request_.sourceColumns.isEmpty())) {
        updateTitle();
        return;
    }
    request_.comment = comment_->toPlainText();
    if (edit_) {
        request_.gcGraceSeconds = grace_->value();
    } else {
        request_.name = name_->text().trimmed();
        request_.keyColumns = keys_;
        request_.partitionColumns = partitionCount_->value();
        request_.projection.clear();
        for (int i = 0; i < projection_.rowCount(); ++i)
            if (projection_.item(i)->checkState() == Qt::Checked)
                request_.projection << projection_.item(i)->text();
    }
    try {
        preview_->setSourceSql(quesail::cqlViewSql(profile_, node_, request_));
        save_->setEnabled(!blocked);
    } catch (const std::exception &error) {
        preview_->setSourceSql({});
        preview_->setPlaceholderText(QString::fromUtf8(error.what()));
    }
    updateTitle();
}

void CqlViewPane::requestExecute() {
    if (loading_ || saving_ || serviceBusy_ || !save_->isEnabled())
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<quesail::ConnectionProfile>(profile_);
    if (!target)
        return;
    saveId_ = QUuid::createUuid().toString(QUuid::Id128);
    if (!service_.changeCqlView(*target, node_, request_, saveId_)) {
        notice_->setText("请等待当前数据库操作完成。");
        return;
    }
    saving_ = true;
    formContainer_->setEnabled(false);
    notice_->setText("正在执行物化视图操作…");
    rebuild();
    emit activityChanged();
}

void CqlViewPane::cancelOrClose() {
    if (loading_ || saving_) {
        service_.cancel();
        notice_->setText("正在停止，请等待数据库返回结果。");
        return;
    }
    if (closeRequested)
        closeRequested();
}

void CqlViewPane::setBusy(bool busy) {
    serviceBusy_ = busy;
    rebuild();
}

bool CqlViewPane::canExecute() const {
    return save_->isEnabled();
}

bool CqlViewPane::hasDraftChanges() const {
    if (saved_)
        return false;
    if (edit_) {
        return request_.previous.has_value() &&
               (comment_->toPlainText() != request_.previous->comment ||
                grace_->value() != request_.previous->gcGraceSeconds);
    }
    return (name_ && !name_->text().trimmed().isEmpty()) ||
           !comment_->toPlainText().trimmed().isEmpty() ||
           (node_.kind != "table" && source_ && source_->currentIndex() > 0);
}

QString CqlViewPane::tabTitle() const {
    QString base;
    if (edit_) {
        base = quesail::trText(QStringLiteral("物化视图 · %1")).arg(node_.object);
    } else {
        const auto viewName = name_ ? name_->text().trimmed() : QString{};
        base = viewName.isEmpty() ? quesail::trText(QStringLiteral("新建物化视图"))
                                  : quesail::trText(QStringLiteral("新建物化视图 · %1")).arg(viewName);
    }
    return hasDraftChanges() ? base + " *" : base;
}

void CqlViewPane::updateTitle() {
    const auto current = tabTitle();
    if (current != lastTitle_) {
        lastTitle_ = current;
        if (titleChanged)
            titleChanged();
    }
}

QJsonObject CqlViewPane::sessionState() const {
    QJsonObject state{
        {"kind", "cqlView"},
        {"profileId", profileId},
        {"database", database},
        {"edit", edit_},
        {"node", serializeCatalogNode(node_)},
        {"comment", comment_->toPlainText()}};
    if (edit_) {
        state["gcGrace"] = grace_->value();
        if (request_.previous) {
            state["hasPrevious"] = true;
            state["previousComment"] = request_.previous->comment;
            state["previousGcGrace"] = request_.previous->gcGraceSeconds;
        }
    } else {
        QJsonArray tables, columns, checked, keyArray;
        for (const auto &t : availableTables_)
            tables.append(serializeCatalogNode(t));
        for (const auto &c : request_.sourceColumns)
            columns.append(serializeCatalogNode(c));
        for (int i = 0; i < projection_.rowCount(); ++i)
            if (projection_.item(i)->checkState() == Qt::Checked)
                checked.append(projection_.item(i)->text());
        for (const auto &k : keys_)
            keyArray.append(k);
        state["name"] = name_->text();
        state["tables"] = tables;
        state["source"] = serializeCatalogNode(request_.source);
        state["sourceColumns"] = columns;
        state["projection"] = checked;
        state["keys"] = keyArray;
        state["partitionColumns"] = partitionCount_->value();
    }
    return state;
}

void CqlViewPane::restoreState(const QJsonObject &state) {
    loading_ = false;
    if (edit_) {
        if (state["hasPrevious"].toBool()) {
            request_.previous = quesail::CqlViewOptions{
                state["previousComment"].toString(),
                state["previousGcGrace"].toInt()};
            grace_->setEnabled(true);
            comment_->setEnabled(true);
        }
        {
            const QSignalBlocker bGrace(grace_), bComment(comment_);
            grace_->setValue(state["gcGrace"].toInt());
            comment_->setPlainText(state["comment"].toString());
        }
        if (!request_.previous.has_value())
            notice_->setText("请点击重新读取获取最新属性。");
        rebuild();
        return;
    }

    {
        const QSignalBlocker bName(name_), bComment(comment_);
        name_->setText(state["name"].toString());
        comment_->setPlainText(state["comment"].toString());
    }
    if (node_.kind != "table") {
        availableTables_.clear();
        const QSignalBlocker bSource(source_);
        source_->clear();
        source_->addItem("选择源表");
        for (const auto &v : state["tables"].toArray()) {
            const auto t = deserializeCatalogNode(v.toObject());
            availableTables_.append(t);
            source_->addItem(t.name, QVariant::fromValue(t));
        }
        const auto savedSource = deserializeCatalogNode(state["source"].toObject());
        if (!savedSource.name.isEmpty()) {
            request_.source = savedSource;
            const int idx = source_->findText(savedSource.name);
            if (idx >= 0)
                source_->setCurrentIndex(idx);
        }
        source_->setEnabled(true);
    }
    QVector<quesail::CatalogNode> cols;
    for (const auto &v : state["sourceColumns"].toArray())
        cols.append(deserializeCatalogNode(v.toObject()));
    if (!cols.isEmpty()) {
        applyColumns(cols);
        QStringList restoredKeys;
        for (const auto &v : state["keys"].toArray())
            restoredKeys << v.toString();
        if (!restoredKeys.isEmpty())
            keys_ = restoredKeys;
        {
            const QSignalBlocker bPart(partitionCount_);
            partitionCount_->setMaximum(qMax(1, int(keys_.size())));
            partitionCount_->setValue(qBound(1, state["partitionColumns"].toInt(1), qMax(1, int(keys_.size()))));
        }
        QSet<QString> checkedSet;
        for (const auto &v : state["projection"].toArray())
            checkedSet.insert(v.toString());
        {
            const QScopedValueRollback<bool> guard(updatingProjection_, true);
            for (int i = 0; i < projection_.rowCount(); ++i) {
                auto *field = projection_.item(i);
                const bool isKey = keys_.contains(field->text());
                field->setCheckState((isKey || checkedSet.contains(field->text())) ? Qt::Checked : Qt::Unchecked);
            }
        }
        loading_ = false;
        renderKeys();
    } else {
        notice_->setText("请点击重新读取获取最新表字段。");
        rebuild();
    }
}
