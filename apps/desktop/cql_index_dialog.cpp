#include "cql_index_dialog.hpp"
#include "database_action_form.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "quesail/query_service.hpp"

#include <QDialogButtonBox>
#include <QJsonArray>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QUuid>

namespace ui = quesail::ui;
namespace appearance = ui::databaseActionForm;

CqlIndexPane::CqlIndexPane(quesail::ConnectionProfile profile,
                           quesail::CatalogNode node,
                           quesail::QueryService &service,
                           ObjectProfileProvider authenticate,
                           QWidget *parent)
    : ObjectDesignPane(parent),
      profile_(std::move(profile)),
      node_(std::move(node)),
      service_(service),
      authenticate_(std::move(authenticate)),
      loadId_(QUuid::createUuid().toString(QUuid::Id128)),
      saveId_(QUuid::createUuid().toString(QUuid::Id128)) {
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = node_.database;
    setObjectName("cqlIndexPane");

    auto *layout = appearance::layout(*this, "新建索引",
                                      profile_.name + " / " + node_.schema + " / " + node_.object,
                                      "key-round");
    auto *split = new QSplitter;
    split->setChildrenCollapsible(false);

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->viewport()->setAutoFillBackground(false);
    auto *left = new QWidget;
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 8, 0);

    auto *fields = ui::connectionForm::section(leftLayout, "索引设置", "sliders-horizontal");
    formWidget_ = fields->parentWidget();
    name_ = new ui::TextInput(formWidget_);
    name_->setProperty("databaseActionInput", true);
    name_->setObjectName("cqlIndexName");
    fields->addRow("索引名称", name_);

    auto *columnRow = new QWidget(formWidget_);
    auto *columnLayout = new QHBoxLayout(columnRow);
    columnLayout->setContentsMargins(0, 0, 0, 0);
    column_ = new ui::Select(columnRow);
    column_->setObjectName("cqlIndexColumn");
    column_->addItem("选择字段");
    column_->setEnabled(false);
    reloadColumns_ = new ui::Button("读取字段", "cqlIndexReloadColumns", ui::QuickActionIcon::Refresh);
    columnLayout->addWidget(column_, 1);
    columnLayout->addWidget(reloadColumns_);
    fields->addRow("索引字段", columnRow);

    using IndexKind = quesail::CqlIndexKind;
    indexType_ = new ui::Select(formWidget_);
    indexType_->setObjectName("cqlIndexType");
    const bool scylla = profile_.driver == quesail::DatabaseKind::ScyllaDb;
    indexType_->addItem(scylla ? "全局二级索引" : "二级索引", int(IndexKind::Secondary));
    if (scylla)
        indexType_->addItem("本地二级索引", int(IndexKind::LocalSecondary));
    else
        indexType_->addItem("存储附加索引（Cassandra 5.0+）", int(IndexKind::StorageAttached));
    fields->addRow("索引类型", indexType_);

    if (!scylla) {
        auto *saiForm = ui::connectionForm::section(leftLayout, "SAI 选项", "settings-2");
        saiOptions_ = saiForm->parentWidget();
        saiSimilarity_ = new ui::Select(saiOptions_);
        saiSimilarity_->setObjectName("cqlSaiSimilarity");
        saiSimilarity_->addItem("默认", QString{});
        saiSimilarity_->addItem("COSINE（余弦）", QStringLiteral("cosine"));
        saiSimilarity_->addItem("DOT_PRODUCT（点积）", QStringLiteral("dot_product"));
        saiSimilarity_->addItem("EUCLIDEAN（欧氏距离）", QStringLiteral("euclidean"));
        saiForm->addRow("相似度函数", saiSimilarity_);

        const auto makeTriState = [&](const char *name) {
            auto *sel = new ui::Select(saiOptions_);
            sel->setObjectName(name);
            sel->addItem("默认", QString{});
            sel->addItem("true", QStringLiteral("true"));
            sel->addItem("false", QStringLiteral("false"));
            return sel;
        };
        saiCaseSensitive_ = makeTriState("cqlSaiCaseSensitive");
        saiNormalize_ = makeTriState("cqlSaiNormalize");
        saiAscii_ = makeTriState("cqlSaiAscii");
        saiForm->addRow("区分大小写", saiCaseSensitive_);
        saiForm->addRow("Unicode 归一化", saiNormalize_);
        saiForm->addRow("ASCII 折算", saiAscii_);
    }

    leftLayout->addStretch();
    scroll->setWidget(left);
    split->addWidget(scroll);

    auto *right = new QWidget;
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    preview_ = appearance::sqlPreview(rightLayout, profile_.driver, "cqlIndexPreview");
    preview_->setMinimumWidth(300);
    split->addWidget(right);
    split->setSizes({400, 460});
    layout->addWidget(split, 1);

    message_ = appearance::message({});
    message_->setObjectName("cqlIndexStatus");
    layout->addWidget(message_);

    auto *footer = appearance::footerBar(layout);
    close_ = new ui::PushButton("关闭");
    close_->setObjectName("cqlIndexClose");
    apply_ = new ui::PushButton("新建索引");
    apply_->setObjectName("executeNamespaceCreate");
    close_->setAutoDefault(false);
    apply_->setAutoDefault(false);
    footer->addStretch();
    footer->addWidget(close_);
    footer->addWidget(apply_);

    connect(name_, &QLineEdit::textChanged, this, [this] { rebuild(); });
    connect(indexType_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { rebuild(); });
    if (saiSimilarity_) {
        connect(saiSimilarity_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { rebuild(); });
        connect(saiCaseSensitive_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { rebuild(); });
        connect(saiNormalize_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { rebuild(); });
        connect(saiAscii_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { rebuild(); });
    }
    connect(column_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { rebuild(); });
    connect(reloadColumns_, &QToolButton::clicked, this, [this] { requestLoadColumns(); });
    connect(apply_, &QPushButton::clicked, this, [this] { requestExecute(); });
    connect(close_, &QPushButton::clicked, this, [this] { cancelOrClose(); });

    connect(&service_, &quesail::QueryService::catalogCompleted, this,
            [this](const QString &id, const quesail::CatalogResult &result) {
                if (id != loadId_)
                    return;
                loading_ = false;
                if (result.error.isEmpty() && !result.cancelled && !result.truncated) {
                    applyColumns(result.nodes);
                    message_->clear();
                } else {
                    column_->clear();
                    column_->addItem("选择字段");
                    column_->setEnabled(false);
                    message_->setText(result.cancelled
                                          ? QString("字段读取已停止。")
                                          : result.error.isEmpty() ? QString("未能完整读取表字段。") : result.error);
                }
                rebuild();
                emit activityChanged();
            });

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
                rebuild();
                message_->setText(result.cancelled ? QString("操作已停止，请刷新目录核对索引。") : result.error);
                emit activityChanged();
            });

    rebuild();
}

void CqlIndexPane::focusName() {
    name_->setFocus();
    name_->selectAll();
}

void CqlIndexPane::applyColumns(const QVector<quesail::CatalogNode> &nodes) {
    loadedColumns_ = nodes;
    const QString previous = column_->currentData().toString();
    const QSignalBlocker blocker(column_);
    column_->clear();
    column_->addItem("选择字段");
    partitionFields_.clear();
    for (const auto &field : nodes) {
        const auto role = field.tableProperties.value("cqlColumnKind").toString();
        if (role == "partition_key")
            partitionFields_.insert(field.tableProperties.value("cqlColumnPosition").toInt(), field.name);
        column_->addItem(field.name + "  ·  " + field.detail, field.name);
    }
    if (!previous.isEmpty()) {
        const int idx = column_->findData(previous);
        if (idx >= 0)
            column_->setCurrentIndex(idx);
    }
    column_->setEnabled(column_->count() > 1);
}

void CqlIndexPane::requestLoadColumns() {
    if (loading_ || saving_ || serviceBusy_)
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<quesail::ConnectionProfile>(profile_);
    if (!target)
        return;
    auto fieldsNode = node_;
    fieldsNode.kind = "columns";
    loadId_ = QUuid::createUuid().toString(QUuid::Id128);
    if (!service_.catalog(*target, fieldsNode, loadId_, true)) {
        message_->setText("请等待当前数据库操作完成后再读取字段。");
        return;
    }
    loading_ = true;
    {
        const QSignalBlocker blocker(column_);
        column_->clear();
        column_->addItem("正在读取字段…");
        column_->setEnabled(false);
    }
    message_->setText("正在读取表字段…");
    rebuild();
    emit activityChanged();
}

void CqlIndexPane::rebuild() {
    const bool opBusy = loading_ || saving_;
    const bool blocked = opBusy || serviceBusy_;
    formWidget_->setEnabled(!saving_);
    reloadColumns_->setEnabled(!blocked);
    column_->setEnabled(!saving_ && !loading_ && column_->count() > 1);
    close_->setText(opBusy ? "停止" : "关闭");

    request_.drop = false;
    request_.name = name_->text().trimmed();
    request_.column = column_->currentData().toString();
    request_.kind = quesail::CqlIndexKind(indexType_->currentData().toInt());
    request_.partitionFields = partitionFields_.values();
    const bool isSai = request_.kind == quesail::CqlIndexKind::StorageAttached;
    if (saiOptions_) {
        saiOptions_->setVisible(isSai);
        saiOptions_->setEnabled(!saving_ && isSai);
        const auto triBool = [](const ui::Select *sel) -> std::optional<bool> {
            const QString val = sel->currentData().toString();
            if (val == QLatin1String("true")) return true;
            if (val == QLatin1String("false")) return false;
            return std::nullopt;
        };
        request_.saiSimilarityFunction = isSai ? saiSimilarity_->currentData().toString() : QString{};
        request_.saiCaseSensitive = isSai ? triBool(saiCaseSensitive_) : std::nullopt;
        request_.saiNormalize = isSai ? triBool(saiNormalize_) : std::nullopt;
        request_.saiAscii = isSai ? triBool(saiAscii_) : std::nullopt;
    }
    try {
        preview_->setSourceSql(quesail::cqlIndexSql(profile_, node_, request_));
        apply_->setEnabled(!blocked);
    } catch (const std::exception &e) {
        preview_->setSourceSql({});
        preview_->setPlaceholderText(QString::fromUtf8(e.what()));
        apply_->setEnabled(false);
    }
    updateTitle();
}

void CqlIndexPane::requestExecute() {
    if (loading_ || saving_ || serviceBusy_ || !apply_->isEnabled())
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<quesail::ConnectionProfile>(profile_);
    if (!target)
        return;
    saveId_ = QUuid::createUuid().toString(QUuid::Id128);
    if (!service_.changeCqlIndex(*target, node_, request_, saveId_)) {
        message_->setText("请等待当前数据库操作完成。");
        return;
    }
    saving_ = true;
    rebuild();
    message_->setText("正在执行索引操作…");
    emit activityChanged();
}

void CqlIndexPane::cancelOrClose() {
    if (loading_ || saving_) {
        service_.cancel();
        message_->setText("正在停止，请等待数据库返回结果。");
        return;
    }
    if (closeRequested)
        closeRequested();
}

void CqlIndexPane::setBusy(bool busy) {
    serviceBusy_ = busy;
    rebuild();
}

bool CqlIndexPane::canExecute() const {
    return apply_->isEnabled();
}

bool CqlIndexPane::hasDraftChanges() const {
    if (saved_)
        return false;
    return !name_->text().trimmed().isEmpty() || !column_->currentData().toString().isEmpty();
}

QString CqlIndexPane::tabTitle() const {
    const auto trimmed = name_->text().trimmed();
    const QString base = trimmed.isEmpty() ? QString("新建索引") : QString("新建索引 · ") + trimmed;
    return hasDraftChanges() ? base + " *" : base;
}

void CqlIndexPane::updateTitle() {
    const auto current = tabTitle();
    if (current != lastTitle_) {
        lastTitle_ = current;
        if (titleChanged)
            titleChanged();
    }
}

QJsonObject CqlIndexPane::sessionState() const {
    QJsonArray cols;
    for (const auto &c : loadedColumns_)
        cols.append(serializeCatalogNode(c));
    return {{"kind", "cqlIndex"},
            {"profileId", profileId},
            {"database", database},
            {"node", serializeCatalogNode(node_)},
            {"name", name_->text()},
            {"column", column_->currentData().toString()},
            {"indexType", indexType_->currentData().toInt()},
            {"columns", cols}};
}

void CqlIndexPane::restoreState(const QJsonObject &state) {
    QVector<quesail::CatalogNode> cols;
    for (const auto &v : state["columns"].toArray())
        cols.append(deserializeCatalogNode(v.toObject()));
    if (!cols.isEmpty())
        applyColumns(cols);
    {
        const QSignalBlocker bName(name_);
        name_->setText(state["name"].toString());
    }
    {
        const QSignalBlocker bCol(column_);
        const int colIdx = column_->findData(state["column"].toString());
        if (colIdx >= 0)
            column_->setCurrentIndex(colIdx);
    }
    {
        const QSignalBlocker bType(indexType_);
        const int typeIdx = indexType_->findData(state["indexType"].toInt());
        if (typeIdx >= 0)
            indexType_->setCurrentIndex(typeIdx);
    }
    if (cols.isEmpty())
        message_->setText("请点击读取字段获取表字段列表。");
    rebuild();
}

void MainWindow::cqlIndexDialog(const QString &profileId, const quesail::CatalogNode &node, bool drop) {
    if (!drop) {
        openCqlIndexPane(profileId, node);
        return;
    }
    if (service_.busy())
        return;
    const auto profile = databaseToolProfile(profileId, node);
    if (!profile || !quesail::isCqlFamily(profile->driver) || profile->readOnly ||
        quesail::protectedSchema(profile->driver, node.schema))
        return;
    class IndexDialog final : public ui::Dialog {
    public:
        using ui::Dialog::Dialog;
        bool saving = false;
        void reject() override {
            if (!saving)
                ui::Dialog::reject();
        }
    } dialog(this);
    const QString title = "删除索引";
    dialog.setObjectName("cqlIndexDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle(title);
    dialog.resize(620, 385);
    auto *layout = appearance::layout(dialog, title, profile->name + " / " + node.schema + " / " + node.object, "key-round");
    auto *fields = ui::connectionForm::section(layout, "删除确认", "sliders-horizontal");
    auto *form = fields->parentWidget();
    auto *name = new ui::TextInput(form);
    name->setProperty("databaseActionInput", true);
    name->setObjectName("confirmNamespaceDrop");
    name->setPlaceholderText(node.name);
    fields->addRow("输入完整索引名称", name);
    auto *preview = appearance::sqlPreview(layout, profile->driver, "cqlIndexPreview");
    auto *message = appearance::message({});
    message->setObjectName("cqlIndexStatus");
    layout->addWidget(message);
    auto *buttons = new QDialogButtonBox(&dialog);
    auto *cancel = buttons->addButton("取消", QDialogButtonBox::RejectRole);
    auto *apply = buttons->addButton(title, QDialogButtonBox::AcceptRole);
    apply->setObjectName("executeNamespaceDrop");
    apply->setAutoDefault(false);
    layout->addWidget(buttons);

    quesail::CqlIndexRequest request;
    request.drop = true;
    const auto rebuild = [&] {
        request.name = name->text().trimmed();
        try {
            preview->setSourceSql(quesail::cqlIndexSql(*profile, node, request));
            apply->setEnabled(!dialog.saving && name->text() == node.name);
        } catch (const std::exception &e) {
            preview->setSourceSql({});
            preview->setPlaceholderText(QString::fromUtf8(e.what()));
            apply->setEnabled(false);
        }
    };
    connect(name, &QLineEdit::textChanged, &dialog, rebuild);
    bool refresh = false;
    const auto saveId = QUuid::createUuid().toString(QUuid::Id128);
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        if (!service_.changeCqlIndex(*profile, node, request, saveId)) {
            message->setText("请等待当前数据库操作完成。");
            return;
        }
        dialog.saving = true;
        apply->setEnabled(false);
        cancel->setEnabled(false);
        form->setEnabled(false);
        message->setText("正在执行索引操作…");
        refreshWorkspaceActivity();
    });
    connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(&service_, &quesail::QueryService::objectChangeCompleted, &dialog,
            [&](const QString &id, const quesail::CatalogObjectChangeResult &result) {
                if (id != saveId)
                    return;
                dialog.saving = false;
                refreshWorkspaceActivity();
                refresh = result.applied || result.cancelled;
                if (result.applied) {
                    status_->setText("索引已删除");
                    dialog.accept();
                } else {
                    form->setEnabled(true);
                    cancel->setEnabled(true);
                    rebuild();
                    message->setText(result.cancelled ? "操作已停止，请刷新目录核对索引。" : result.error);
                }
            });
    rebuild();
    name->setFocus();
    dialog.exec();
    if (refresh)
        navigation_->refreshFolder(profileId, node, "indexes");
}
