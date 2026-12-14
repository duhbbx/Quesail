#include "sqlserver_indexed_view_dialog.hpp"
#include "database_action_form.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"

#include <QJsonArray>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardItemModel>
#include <QUuid>

namespace ui = quesail::ui;
namespace appearance = ui::databaseActionForm;

SqlServerIndexedViewPane::SqlServerIndexedViewPane(quesail::ConnectionProfile profile,
                                                   quesail::CatalogNode scope,
                                                   bool existing,
                                                   quesail::QueryService &service,
                                                   ObjectProfileProvider authenticate,
                                                   QWidget *parent)
    : ObjectDesignPane(parent),
      profile_(std::move(profile)),
      scope_(std::move(scope)),
      node_(scope_),
      existing_(existing),
      service_(service),
      authenticate_(std::move(authenticate)),
      readId_(QUuid::createUuid().toString(QUuid::Id128)),
      writeId_(QUuid::createUuid().toString(QUuid::Id128)) {
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = scope_.database;
    node_.kind = "view";
    setObjectName("sqlServerIndexedViewPane");

    const QString title = existing_ ? "建立唯一聚集索引" : "新建索引视图";
    const auto context = profile_.name + " / " + scope_.schema +
                         (existing_ ? " / " + scope_.object : QString{});
    auto *layout = appearance::layout(*this, title, context, "database");

    auto *split = new QSplitter;
    split->setChildrenCollapsible(false);

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->viewport()->setAutoFillBackground(false);
    auto *left = new QWidget;
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 8, 0);
    leftLayout->setSpacing(10);

    auto *form = ui::connectionForm::section(leftLayout, "视图与索引", "sliders-horizontal");
    if (!existing_) {
        name_ = new ui::TextInput;
        name_->setObjectName("sqlServerIndexedViewName");
        name_->setProperty("databaseActionInput", true);
        form->addRow("视图名称", name_);

        auto *selectFrame = new QFrame;
        selectFrame->setObjectName("databaseActionEditorFrame");
        auto *selectLayout = new QVBoxLayout(selectFrame);
        selectLayout->setContentsMargins(1, 1, 1, 1);
        select_ = new SqlEditor(selectFrame);
        select_->setDatabaseContext(profile_, profile_.database, scope_.schema);
        select_->setObjectName("sqlServerIndexedViewSelect");
        select_->setPlaceholderText("SELECT ... FROM schema.table");
        select_->setMinimumHeight(120);
        select_->setMaximumHeight(200);
        selectLayout->addWidget(select_);
        form->addRow("SELECT 查询", selectFrame);
    }

    index_ = new ui::TextInput;
    index_->setObjectName("sqlServerIndexedViewIndex");
    index_->setProperty("databaseActionInput", true);
    if (existing_) {
        initialIndexName_ = ("IX_" + scope_.object).left(128);
        index_->setText(initialIndexName_);
    }
    form->addRow("索引名称", index_);

    auto *controls = new QWidget;
    auto *keyRow = new QHBoxLayout(controls);
    keyRow->setContentsMargins(0, 0, 0, 0);
    columns_ = new ui::Select;
    columns_->setObjectName("sqlServerIndexedViewColumn");
    analyze_ = new ui::Button("读取字段", "sqlServerIndexedViewAnalyze", ui::QuickActionIcon::Refresh);
    add_ = new ui::Button("添加", "sqlServerIndexedViewAddKey", ui::QuickActionIcon::Add);
    keyRow->addWidget(columns_, 1);
    keyRow->addWidget(analyze_);
    keyRow->addWidget(add_);
    form->addRow("可用字段", controls);

    auto *keyPanel = new QWidget;
    auto *keyLayout = new QHBoxLayout(keyPanel);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    list_ = new ui::ObjectList;
    list_->setObjectName("sqlServerIndexedViewKeys");
    list_->setMinimumHeight(90);
    list_->setMaximumHeight(150);
    list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    model_ = new QStandardItemModel(list_);
    list_->setModel(model_);
    auto *actions = new QVBoxLayout;
    up_ = new ui::Button("上移", "sqlServerIndexedViewMoveUp", ui::QuickActionIcon::Up);
    down_ = new ui::Button("下移", "sqlServerIndexedViewMoveDown", ui::QuickActionIcon::Down);
    remove_ = new ui::Button("移除", "sqlServerIndexedViewRemoveKey", ui::QuickActionIcon::Remove);
    for (auto *action : {up_, down_, remove_})
        actions->addWidget(action);
    actions->addStretch();
    keyLayout->addWidget(list_, 1);
    keyLayout->addLayout(actions);
    form->addRow("索引键顺序", keyPanel);

    auto *hint = appearance::message("使用当前数据库中带 Schema 的表名。SQL Server 会在写入源表时同步维护索引。");
    leftLayout->addWidget(hint);
    leftLayout->addStretch();
    scroll->setWidget(left);
    split->addWidget(scroll);

    auto *right = new QWidget;
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    preview_ = appearance::sqlPreview(rightLayout, profile_.driver, "sqlServerIndexedViewPreview");
    preview_->setFormattingEnabled(false);
    preview_->setMinimumWidth(300);
    split->addWidget(right);
    split->setSizes({460, 440});
    layout->addWidget(split, 1);

    feedback_ = appearance::message({});
    feedback_->setObjectName("sqlServerIndexedViewStatus");
    layout->addWidget(feedback_);

    auto *footer = appearance::footerBar(layout);
    close_ = new ui::PushButton("关闭");
    close_->setObjectName("sqlServerIndexedViewClose");
    accept_ = new ui::PushButton(title);
    accept_->setObjectName("executeNamespaceCreate");
    close_->setAutoDefault(false);
    accept_->setAutoDefault(false);
    footer->addStretch();
    footer->addWidget(close_);
    footer->addWidget(accept_);

    connect(analyze_, &QToolButton::clicked, this, [this] { requestInspect(); });
    if (select_) {
        connect(select_, &QPlainTextEdit::textChanged, this, [this] {
            inspection_ = {};
            keys_.clear();
            columns_->clear();
            renderKeys(-1);
            feedbackText({});
        });
    }
    if (name_)
        connect(name_, &QLineEdit::textChanged, this, [this] { refresh(); });
    connect(index_, &QLineEdit::textChanged, this, [this] { refresh(); });
    connect(columns_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { refresh(); });
    connect(list_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { refresh(); });
    connect(add_, &QToolButton::clicked, this, [this] {
        keys_ << columns_->currentText();
        renderKeys(int(keys_.size()) - 1);
    });
    connect(remove_, &QToolButton::clicked, this, [this] {
        const int row = list_->currentIndex().row();
        if (row < 0 || row >= keys_.size())
            return;
        keys_.removeAt(row);
        renderKeys(qMin(row, int(keys_.size()) - 1));
    });
    connect(up_, &QToolButton::clicked, this, [this] { moveKey(-1); });
    connect(down_, &QToolButton::clicked, this, [this] { moveKey(1); });
    connect(close_, &QPushButton::clicked, this, [this] { cancelOrClose(); });
    connect(accept_, &QPushButton::clicked, this, [this] { requestExecute(); });

    connect(&service_, &quesail::QueryService::indexedViewInspectionCompleted, this,
        [this](const QString &responseId, quesail::SqlServerIndexedViewState result) {
            if (responseId != readId_)
                return;
            reading_ = false;
            inspection_ = std::move(result);
            for (auto it = keys_.begin(); it != keys_.end();) {
                if (inspection_.columns.contains(*it))
                    ++it;
                else
                    it = keys_.erase(it);
            }
            columns_->clear();
            columns_->addItems(inspection_.columns);
            if (!inspection_.error.isEmpty())
                feedbackText(inspection_.error, true);
            else if (existing_ && (!inspection_.schemaBound || !inspection_.indexes.isEmpty()))
                feedbackText("请使用尚未建立索引的 SCHEMABINDING 视图。", true);
            else
                feedbackText({});
            renderKeys(0);
            emit activityChanged();
        });

    connect(&service_, &quesail::QueryService::objectChangeCompleted, this,
        [this](const QString &responseId, const quesail::CatalogObjectChangeResult &result) {
            if (responseId != writeId_)
                return;
            saving_ = false;
            if (result.applied) {
                saved_ = true;
                updateTitle();
                emit activityChanged();
                emit applied(node_);
                return;
            }
            refresh();
            feedbackText(result.cancelled ? QString("操作已停止。") : result.error, !result.cancelled);
            emit activityChanged();
        });

    refresh();
}

bool SqlServerIndexedViewPane::matchesTarget(const QString &id,
                                             const quesail::CatalogNode &scope) const {
    return profileId == id && existing_ &&
           scope_.database == scope.database &&
           scope_.schema == scope.schema &&
           scope_.object == scope.object;
}

void SqlServerIndexedViewPane::focusInput() {
    if (name_) {
        name_->setFocus();
        name_->selectAll();
    } else if (index_) {
        index_->setFocus();
        index_->selectAll();
    }
}

WorkspacePane::MetadataEditor SqlServerIndexedViewPane::metadataEditor() const {
    if (!select_)
        return {};
    return {select_, scope_.schema, false, profile_.database};
}

void SqlServerIndexedViewPane::feedbackText(const QString &text, bool error) {
    feedback_->setStyleSheet(error ? "QLabel { color: #a22b2b; }" : QString{});
    feedback_->setText(text);
    feedback_->setVisible(!text.isEmpty());
}

void SqlServerIndexedViewPane::refresh() {
    const bool opBusy = reading_ || saving_;
    const bool blocked = opBusy || serviceBusy_;
    const bool ready = !opBusy && !inspection_.columns.isEmpty() &&
                       (existing_ ? inspection_.schemaBound && inspection_.indexes.isEmpty()
                                  : select_->toPlainText() == inspectedSelect_);
    if (name_)
        name_->setEnabled(!opBusy);
    if (select_)
        select_->setEnabled(!opBusy);
    index_->setEnabled(!opBusy);
    analyze_->setEnabled(!blocked && (existing_ || !select_->toPlainText().trimmed().isEmpty()));
    columns_->setEnabled(ready && !opBusy);
    const int row = list_->currentIndex().row();
    up_->setEnabled(ready && !opBusy && row > 0);
    down_->setEnabled(ready && !opBusy && row >= 0 && row + 1 < keys_.size());
    remove_->setEnabled(ready && !opBusy && row >= 0);
    add_->setEnabled(ready && !opBusy && columns_->currentIndex() >= 0 &&
                     !keys_.contains(columns_->currentText()) && keys_.size() < 16);
    close_->setText(opBusy ? "停止" : "关闭");
    accept_->setEnabled(false);
    if (!ready) {
        if (!opBusy)
            preview_->setSourceSql({});
        updateTitle();
        return;
    }
    if (name_)
        node_.name = node_.object = name_->text().trimmed();
    draft_ = {select_ ? select_->toPlainText() : QString{}, index_->text().trimmed(), keys_, inspection_.identity};
    try {
        auto statements = quesail::sqlServerIndexedViewStatements(profile_, node_, draft_);
        const auto indexSql = statements.takeLast();
        QString sql = statements.takeFirst() + ";\n" + statements.takeFirst() + ";\nGO\n";
        if (!statements.isEmpty())
            sql += statements.first() + "\nGO\n";
        preview_->setSourceSql(sql + indexSql);
        accept_->setEnabled(!blocked);
    } catch (const std::exception &error) {
        preview_->setSourceSql({});
        preview_->setPlaceholderText(QString::fromUtf8(error.what()));
    }
    updateTitle();
}

void SqlServerIndexedViewPane::renderKeys(int selected) {
    model_->clear();
    for (const auto &key : keys_)
        model_->appendRow(new QStandardItem(key));
    list_->setCurrentIndex(model_->index(selected, 0));
    refresh();
}

void SqlServerIndexedViewPane::moveKey(int direction) {
    const int row = list_->currentIndex().row();
    const int next = row + direction;
    if (row < 0 || row >= keys_.size() || next < 0 || next >= keys_.size())
        return;
    keys_.move(row, next);
    renderKeys(next);
}

void SqlServerIndexedViewPane::requestInspect() {
    if (reading_ || saving_ || serviceBusy_)
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<quesail::ConnectionProfile>(profile_);
    if (!target)
        return;
    const auto query = select_ ? select_->toPlainText() : QString{};
    if (!service_.inspectIndexedView(*target, scope_, query, readId_)) {
        feedbackText("存在正在执行的操作，请稍后读取。", true);
        return;
    }
    inspectedSelect_ = query;
    reading_ = true;
    refresh();
    feedbackText("正在读取视图查询字段…");
    emit activityChanged();
}

void SqlServerIndexedViewPane::requestExecute() {
    if (reading_ || saving_ || serviceBusy_ || !accept_->isEnabled())
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<quesail::ConnectionProfile>(profile_);
    if (!target)
        return;
    if (!service_.createIndexedView(*target, node_, draft_, writeId_)) {
        feedbackText("存在正在执行的操作，请稍后保存。", true);
        return;
    }
    saving_ = true;
    refresh();
    feedbackText("正在建立唯一聚集索引…");
    emit activityChanged();
}

void SqlServerIndexedViewPane::cancelOrClose() {
    if (reading_ || saving_) {
        service_.cancel();
        feedbackText("正在停止，请等待数据库返回结果。");
        return;
    }
    if (closeRequested)
        closeRequested();
}

void SqlServerIndexedViewPane::setBusy(bool busy) {
    serviceBusy_ = busy;
    refresh();
}

bool SqlServerIndexedViewPane::canExecute() const {
    return accept_->isEnabled();
}

bool SqlServerIndexedViewPane::hasDraftChanges() const {
    if (saved_)
        return false;
    return !keys_.isEmpty() ||
           (name_ && !name_->text().trimmed().isEmpty()) ||
           (select_ && !select_->toPlainText().trimmed().isEmpty()) ||
           index_->text() != initialIndexName_;
}

QString SqlServerIndexedViewPane::tabTitle() const {
    QString base;
    if (existing_) {
        base = quesail::trText(QStringLiteral("唯一聚集索引 · %1")).arg(scope_.object);
    } else {
        const auto viewName = name_ ? name_->text().trimmed() : QString{};
        base = viewName.isEmpty() ? quesail::trText(QStringLiteral("新建索引视图"))
                                  : quesail::trText(QStringLiteral("新建索引视图 · %1")).arg(viewName);
    }
    return hasDraftChanges() ? base + " *" : base;
}

void SqlServerIndexedViewPane::updateTitle() {
    const auto current = tabTitle();
    if (current != lastTitle_) {
        lastTitle_ = current;
        if (titleChanged)
            titleChanged();
    }
}

QJsonObject SqlServerIndexedViewPane::sessionState() const {
    QJsonArray keyArray, columnArray;
    for (const auto &k : keys_)
        keyArray.append(k);
    for (const auto &c : inspection_.columns)
        columnArray.append(c);
    QJsonObject state{
        {"kind", "sqlServerIndexedView"},
        {"profileId", profileId},
        {"database", database},
        {"existing", existing_},
        {"scope", serializeCatalogNode(scope_)},
        {"index", index_->text()},
        {"initialIndexName", initialIndexName_},
        {"keys", keyArray},
        {"inspectedSelect", inspectedSelect_},
        {"columns", columnArray},
        {"objectId", inspection_.objectId},
        {"identity", inspection_.identity},
        {"schemaBound", inspection_.schemaBound},
        {"indexed", inspection_.indexed}};
    if (name_)
        state["name"] = name_->text();
    if (select_)
        state["select"] = select_->toPlainText();
    return state;
}

void SqlServerIndexedViewPane::restoreState(const QJsonObject &state) {
    if (state.contains("initialIndexName"))
        initialIndexName_ = state["initialIndexName"].toString();
    {
        const QSignalBlocker bIndex(index_);
        if (state.contains("index"))
            index_->setText(state["index"].toString());
    }
    if (name_) {
        const QSignalBlocker bName(name_);
        name_->setText(state["name"].toString());
    }
    if (select_) {
        const QSignalBlocker bSelect(select_);
        select_->setPlainText(state["select"].toString());
    }
    inspectedSelect_ = state["inspectedSelect"].toString();
    inspection_ = {};
    inspection_.objectId = state["objectId"].toString();
    inspection_.identity = state["identity"].toString();
    inspection_.schemaBound = state["schemaBound"].toBool();
    inspection_.indexed = state["indexed"].toBool();
    for (const auto &c : state["columns"].toArray())
        inspection_.columns << c.toString();
    {
        const QSignalBlocker bCols(columns_);
        columns_->clear();
        columns_->addItems(inspection_.columns);
    }
    keys_.clear();
    for (const auto &k : state["keys"].toArray())
        keys_ << k.toString();
    renderKeys(keys_.isEmpty() ? -1 : 0);
}
