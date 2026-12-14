#include "sequence_dialog.hpp"
#include "database_action_form.hpp"
#include "quesail/i18n.hpp"
#include <QFormLayout>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <stdexcept>

SequencePane::SequencePane(const quesail::ConnectionProfile &profile,
                           const quesail::CatalogNode &node, bool existing,
                           QWidget *parent)
    : ObjectDesignPane(parent), profile_(profile), node_(node), loaded_(!existing) {
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = node_.database;
    baseline_.node = node;
    baseline_.exists = existing;
    values_ = quesail::sequenceParameterDefaults(profile_, baseline_);
    setObjectName("sequenceParameterPane");
    namespace appearance = quesail::ui::databaseActionForm;
    const QString title = existing ? "序列参数" : "新建序列";
    QStringList location{profile.name, node.database, node.schema};
    location.removeAll(QString{});
    auto *layout = appearance::layout(
        *this, title, location.join(" · "), "sliders-horizontal");
    auto *split = new QSplitter;
    split->setChildrenCollapsible(false);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->viewport()->setAutoFillBackground(false);
    auto *settings = new QWidget;
    auto *settingsLayout = new QVBoxLayout(settings);
    settingsLayout->setContentsMargins(0, 0, 8, 0);
    auto *identity = quesail::ui::connectionForm::section(
        settingsLayout, "序列", "sliders-horizontal");
    name_ = new quesail::ui::TextInput;
    name_->setObjectName("sequenceParameterName");
    name_->setProperty("databaseActionInput", true);
    name_->setMaxLength(128);
    name_->setText(node.object);
    initialName_ = name_->text();
    identity->addRow("名称", name_);
    fields_ = quesail::ui::connectionForm::section(settingsLayout, "参数",
                                                   "sliders-horizontal");
    fieldsPanel_ = fields_->parentWidget();
    settingsLayout->addStretch();
    scroll->setWidget(settings);
    split->addWidget(scroll);
    auto *sql = new QWidget;
    auto *sqlLayout = new QVBoxLayout(sql);
    sqlLayout->setContentsMargins(0, 0, 0, 0);
    auto *previewArea = appearance::panel(sqlLayout, "databaseActionPanel", 1);
    previewArea->addWidget(quesail::ui::connectionForm::iconHeading(
        "file-code", "SQL 预览", "databaseActionSection"));
    preview_ = new SqlReadOnlyView;
    preview_->setObjectName("sequenceParameterSql");
    preview_->setAccessibleName("SQL 预览");
    preview_->setDatabaseKind(profile.driver);
    previewArea->addWidget(preview_, 1);
    preview_->setMinimumWidth(300);
    split->addWidget(sql);
    split->setSizes({350, 550});
    layout->addWidget(split, 1);
    message_ = appearance::message({});
    message_->setObjectName("sequenceParameterMessage");
    layout->addWidget(message_);
    auto *footer = appearance::footerBar(layout);
    reload_ = new quesail::ui::PushButton("重新读取");
    reload_->setObjectName("sequenceParameterReload");
    copy_ = new quesail::ui::PushButton("复制 SQL");
    copy_->setObjectName("sequenceParameterCopy");
    execute_ = new quesail::ui::PushButton("执行 SQL");
    execute_->setObjectName("executeSequenceParameters");
    close_ = new quesail::ui::PushButton("关闭");
    close_->setObjectName("sequenceParameterClose");
    for (auto *button : {reload_, copy_, execute_, close_})
        button->setAutoDefault(false);
    footer->addWidget(reload_);
    footer->addWidget(copy_);
    footer->addStretch();
    footer->addWidget(close_);
    footer->addWidget(execute_);
    connect(name_, &QLineEdit::textChanged, this, [this] { updatePreview(); });
    connect(copy_, &QPushButton::clicked, this,
            [this] { QApplication::clipboard()->setText(sql_); });
    connect(reload_, &QPushButton::clicked, this, [this] { requestReload(); });
    connect(execute_, &QPushButton::clicked, this, [this] { requestExecute(); });
    connect(close_, &QPushButton::clicked, this, [this] { cancelOrClose(); });
    rebuildFields();
    initialValues_ = values();
    updateTitle();
}

quesail::CatalogNode SequencePane::desiredNode() const {
    if (baseline_.exists)
        return baseline_.node;
    auto node = node_;
    node.object = node.name = name_->text();
    return node;
}

bool SequencePane::matchesSequence(const QString &id,
                                   const quesail::CatalogNode &target) const {
    return profileId == id && baseline_.exists &&
           baseline_.node.database == target.database &&
           baseline_.node.schema == target.schema &&
           baseline_.node.object == target.object;
}

void SequencePane::focusName() {
    name_->setFocus();
    name_->selectAll();
}

void SequencePane::requestReload() {
    if (operationBusy_ || serviceBusy_)
        return;
    // Keep the current form until the replacement metadata has arrived.
    emit reloadRequested();
}

QJsonObject SequencePane::values() const {
    QJsonObject out;
    for (auto it = inputs_.begin(); it != inputs_.end(); ++it) {
        if (auto *input = qobject_cast<QLineEdit *>(it.value()))
            out[it.key()] = input->text();
        else if (auto *combo = qobject_cast<QComboBox *>(it.value()))
            out[it.key()] = combo->currentData().toString();
    }
    return out;
}

bool SequencePane::editable() const {
    if (!loaded_ || reloadRequired_ || profile_.readOnly ||
        profile_.http.enabled)
        return false;
    if (!baseline_.exists)
        return quesail::supportsSequences(profile_);
    if (!quesail::supportsSequenceAlter(profile_.driver) ||
        !baseline_.creationContext.value("alterSupported").toBool(true))
        return false;
    const auto type = baseline_.creationContext["parameters"]
                          .toObject()["sequenceType"]
                          .toString();
    return profile_.driver != quesail::DatabaseKind::PolarDbX ||
           (type != "TIME" && type != "GROUP");
}

void SequencePane::rebuildFields() {
    rebuilding_ = true;
    inputs_.clear();
    while (fields_->rowCount())
        fields_->removeRow(0);
    auto spec = baseline_;
    if (reloadRequired_ && spec.sql.isEmpty())
        spec.exists = false;
    const auto fields =
        quesail::sequenceParameterFields(profile_, spec, values_);
    if (baseline_.exists) {
        const auto parameters =
            baseline_.creationContext["parameters"].toObject();
        for (const auto &key : {QString("sequenceType"), QString("type")}) {
            const auto value = parameters[key].toString();
            if (!value.isEmpty()) {
                auto *type = new QLabel(value);
                type->setTextFormat(Qt::PlainText);
                fields_->addRow(key == "sequenceType" ? "序列类型" : "数据类型",
                                type);
            }
        }
    }

    for (const auto &field : fields) {
        QWidget *control;
        if (field.choices.isEmpty()) {
            auto *input = new quesail::ui::TextInput;
            input->setProperty("databaseActionInput", true);
            input->setMaxLength(100);
            input->setPlaceholderText(baseline_.exists ? "留空保持当前设置"
                                                       : "数据库默认值");
            input->setText(values_[field.key].toString());
            connect(input, &QLineEdit::textChanged, this,
                    [this] { updatePreview(); });
            control = input;
        } else {
            auto *combo = new quesail::ui::Select;
            if (field.key != "sequenceType")
                combo->addItem(baseline_.exists ? "保持当前设置"
                                                : "数据库默认值",
                               QString{});
            for (const auto &value : field.choices)
                combo->addItem(value == "true"    ? QString("启用")
                               : value == "false" ? QString("禁用")
                                                  : value,
                               value);
            const int selected = combo->findData(values_[field.key].toString());
            combo->setCurrentIndex(selected < 0 ? 0 : selected);
            connect(combo, qOverload<int>(&QComboBox::currentIndexChanged),
                    this, [this, key = field.key, combo] {
                        if (rebuilding_)
                            return;
                        if (key == "sequenceType") {
                            values_ = {{"sequenceType",
                                        combo->currentData().toString()}};
                            // Rebuild after the combo's signal has returned.
                            QTimer::singleShot(0, this,
                                               [this] { rebuildFields(); });
                        } else
                            updatePreview();
                    });
            control = combo;
        }
        control->setObjectName("sequenceParameter_" + field.key);
        control->setToolTip(field.hint);
        fields_->addRow(field.label, control);
        inputs_[field.key] = control;
    }
    rebuilding_ = false;
    updatePreview();
}

void SequencePane::updatePreview() {
    if (rebuilding_)
        return;
    sql_.clear();
    QString message;
    if (!loaded_)
        message = "请先读取序列参数。";
    else if (reloadRequired_) {
        sql_ = submittedSql_;
        message = "执行结果需要核对，请重新读取服务器定义后再操作。";
    } else if (baseline_.exists && !editable()) {
        sql_ = baseline_.sql;
        const auto type = baseline_.creationContext["parameters"]
                              .toObject()["sequenceType"]
                              .toString();
        message =
            profile_.readOnly ? QString("此连接为只读，序列参数仅供查看。")
            : profile_.http.enabled
                ? QString("此连接仅可读取定义，请使用直连或 SSH 修改参数。")
            : profile_.driver == quesail::DatabaseKind::PolarDbX &&
                    type == "GROUP"
                ? QString("GROUP "
                          "序列仅允许显式重设起点，请使用编辑定义；此表单保留原"
                          "起点。")
                : QString(
                      "当前序列参数只读；可以查看定义、复制 SQL 或新建序列。");
    } else {
        try {
            if (name_->text().trimmed().isEmpty())
                throw std::runtime_error("请填写序列名称");
            sql_ = quesail::sequenceParameterSql(profile_, baseline_,
                                                 desiredNode(), values());
            message = baseline_.creationContext["maxValueOnly"].toBool()
                          ? QString("此版本仅支持修改最大值，不重置序列起点。请"
                                    "检查 SQL 后执行。")
                      : baseline_.exists
                          ? "仅提交已改动的参数，不重置起始值。请检查右侧 SQL "
                            "后执行。"
                          : "请检查右侧 SQL 后执行；留空参数使用数据库默认值。";
        } catch (const std::exception &error) {
            message = QString::fromUtf8(error.what());
        }
    }
    preview_->setPlainText(sql_);
    message_->setText(message);
    const bool blocked = operationBusy_ || serviceBusy_;
    execute_->setEnabled(!blocked && editable() && !sql_.isEmpty());
    copy_->setEnabled(!sql_.isEmpty());
    name_->setReadOnly(baseline_.exists || operationBusy_ || reloadRequired_);
    fieldsPanel_->setEnabled(!operationBusy_ && editable());
    reload_->setVisible(baseline_.exists || reloadRequired_);
    reload_->setEnabled(!blocked);
    close_->setText(operationBusy_ ? "停止" : "关闭");
    updateTitle();
}

void SequencePane::updateTitle() {
    const auto current = tabTitle();
    if (current != lastTitle_) {
        lastTitle_ = current;
        if (titleChanged)
            titleChanged();
    }
}

QString SequencePane::tabTitle() const {
    QString base;
    if (baseline_.exists) {
        base = quesail::trText(QStringLiteral("序列 · %1")).arg(baseline_.node.object);
    } else {
        const auto trimmed = name_->text().trimmed();
        base = trimmed.isEmpty() || trimmed == "new_sequence"
                   ? quesail::trText(QStringLiteral("新建序列"))
                   : quesail::trText(QStringLiteral("新建序列 · %1")).arg(trimmed);
    }
    return hasDraftChanges() ? base + " *" : base;
}

bool SequencePane::hasDraftChanges() const {
    if (baseline_.exists && !loaded_)
        return false;
    if (!editable() && !reloadRequired_)
        return false;
    return name_->text() != initialName_ || values() != initialValues_;
}

bool SequencePane::canExecute() const {
    return execute_->isEnabled();
}

void SequencePane::acceptDefinition(
    const quesail::SourceDefinition &definition) {
    baseline_ = definition;
    node_ = definition.node;
    loaded_ = true;
    reloadRequired_ = false;
    operationBusy_ = false;
    {
        const QSignalBlocker blocker(name_);
        name_->setText(node_.object);
    }
    initialName_ = name_->text();
    values_ = quesail::sequenceParameterDefaults(profile_, baseline_);
    rebuildFields();
    initialValues_ = values();
    if (auto *titleLabel = findChild<QLabel *>("databaseActionTitle"))
        titleLabel->setText(baseline_.exists ? "序列参数" : "新建序列");
    updateTitle();
}

void SequencePane::setOperationBusy(bool busy) {
    operationBusy_ = busy;
    updatePreview();
    if (busy)
        message_->setText("正在处理，请等待；停止后需核对服务器结果。");
}

void SequencePane::setBusy(bool busy) {
    serviceBusy_ = busy;
    updatePreview();
}

void SequencePane::loadFailed(const QString &error) {
    operationBusy_ = false;
    loaded_ = false;
    updatePreview();
    message_->setText(error);
}

void SequencePane::showResult(const quesail::SourceDesignResult &result) {
    operationBusy_ = false;
    const bool wasExisting = baseline_.exists;
    changed_ |= result.applied || result.partial;
    if (result.applied && result.refreshError.isEmpty()) {
        if (result.definition.exists) {
            acceptDefinition(result.definition);
        } else {
            node_ = desiredNode();
            baseline_.node = node_;
            baseline_.exists = true;
            loaded_ = true;
            reloadRequired_ = false;
            initialName_ = name_->text();
            rebuildFields();
            initialValues_ = values();
            if (auto *titleLabel = findChild<QLabel *>("databaseActionTitle"))
                titleLabel->setText("序列参数");
            updateTitle();
        }
        message_->setText(wasExisting ? "序列参数已保存。" : "序列已创建。");
        emit applied(baseline_.node);
        return;
    }
    if (result.applied || result.partial || result.cancelled) {
        node_ = desiredNode();
        baseline_.node = node_;
        baseline_.exists = true;
        reloadRequired_ = true;
    }
    updatePreview();
    message_->setText(
        !result.refreshError.isEmpty()
            ? quesail::trText(QStringLiteral("SQL 已执行，但读取新定义失败：%1")).arg(result.refreshError)
        : result.cancelled ? quesail::trText(QStringLiteral("操作已停止，请重新读取服务器定义核对结果。"))
                           : result.error);
    if (result.applied || result.partial)
        emit applied(baseline_.node);
}

void SequencePane::requestExecute() {
    if (operationBusy_ || serviceBusy_ || !execute_->isEnabled())
        return;
    updatePreview();
    if (execute_->isEnabled()) {
        submittedSql_ = sql_;
        emit executeRequested();
    }
}

void SequencePane::cancelOrClose() {
    if (operationBusy_) {
        emit cancelRequested();
        message_->setText("正在停止，请等待数据库返回结果。");
        return;
    }
    if (closeRequested)
        closeRequested();
}

QJsonObject SequencePane::sessionState() const {
    return {{"kind", "sequenceDesigner"},
            {"profileId", profileId},
            {"database", database},
            {"existing", baseline_.exists},
            {"loaded", loaded_},
            {"node", serializeCatalogNode(node_)},
            {"baselineNode", serializeCatalogNode(baseline_.node)},
            {"baselineSql", baseline_.sql},
            {"baselineContext", baseline_.creationContext},
            {"initialName", initialName_},
            {"initialValues", initialValues_},
            {"draftName", name_->text()},
            {"draftValues", values()},
            {"reloadRequired", reloadRequired_},
            {"submittedSql", submittedSql_}};
}

void SequencePane::restoreState(const QJsonObject &state) {
    baseline_.exists = state["existing"].toBool(baseline_.exists);
    const auto savedNode = deserializeCatalogNode(state["node"].toObject());
    if (!savedNode.kind.isEmpty())
        node_ = savedNode;
    const auto savedBaseline = deserializeCatalogNode(state["baselineNode"].toObject());
    if (!savedBaseline.kind.isEmpty())
        baseline_.node = savedBaseline;
    baseline_.sql = state["baselineSql"].toString();
    baseline_.creationContext = state["baselineContext"].toObject();
    loaded_ = state["loaded"].toBool(!baseline_.exists);
    reloadRequired_ = state["reloadRequired"].toBool();
    submittedSql_ = state["submittedSql"].toString();
    const auto draftValues = state["draftValues"].toObject();
    values_ = draftValues.isEmpty() ? quesail::sequenceParameterDefaults(profile_, baseline_) : draftValues;
    {
        const QSignalBlocker blocker(name_);
        name_->setText(state["draftName"].toString(node_.object));
    }
    initialName_ = state.contains("initialName") ? state["initialName"].toString() : name_->text();
    rebuildFields();
    initialValues_ = state.contains("initialValues") ? state["initialValues"].toObject() : values();
    if (auto *titleLabel = findChild<QLabel *>("databaseActionTitle"))
        titleLabel->setText(baseline_.exists ? "序列参数" : "新建序列");
    updatePreview();
}
