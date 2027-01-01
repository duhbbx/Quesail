#include <QButtonGroup>
#include "quesail/i18n.hpp"
#include "export_paths.hpp"
#include "table_task_dialog.hpp"
#include "drop_impact_panel.hpp"
#include "task_center.hpp"
#include "task_origin_snapshots.hpp"
#include "editor.hpp"
#include "result_model.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/generation_configuration.hpp"
#include "quesail/local_store.hpp"
#include "quesail/navigation_display.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/drop_impact.hpp"
#include "quesail/object_management.hpp"
#include "quesail/server_accounts.hpp"
#include <QCompleter>
#include <QCoreApplication>
#include <QFileDialog>
#include <QApplication>
#include <QLocale>
#include <QStyledItemDelegate>
#include <QAbstractTableModel>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include "message_dialog.hpp"
#include <QPointer>
#include <QProgressBar>
#include <QFileInfo>
#include <QRunnable>
#include <QThreadPool>
#include <algorithm>
#include <stdexcept>
#include <utility>
#include <QPlainTextEdit>
#include <QTableView>
#include <QTimer>
#include <QSignalBlocker>
#include <QUuid>
#include <QVBoxLayout>

namespace {using A=quesail::TableAction;bool dangerous(A a){return a==A::Drop || a==A::DeleteRows || a==A::Truncate;}bool fileAction(A a){return a==A::ImportCsv || a==A::ExportCsv || a==A::ExportSql || a==A::Dictionary;}
QThreadPool* tableTaskAccountPool() {
    static auto* pool = [] {
        auto* app = QCoreApplication::instance();
        auto* worker = new QThreadPool(app);
        worker->setMaxThreadCount(4);
        QObject::connect(app, &QCoreApplication::aboutToQuit, worker, [worker] { worker->waitForDone(); });
        return worker;
    }();
    return pool;
}
std::pair<QString, QString> parseGranteeCell(const QString& raw, bool usesHost) {
    auto value = raw.trimmed();
    if (!usesHost) return {value, {}};
    const int at = value.lastIndexOf('@');
    if (at <= 0) return {value, {}};
    auto stripQuotes = [](QString part) {
        part = part.trimmed();
        if (part.size() >= 2 && ((part.startsWith('\'') && part.endsWith('\'')) ||
                                  (part.startsWith('`') && part.endsWith('`'))))
            part = part.mid(1, part.size() - 2);
        return part;
    };
    return {stripQuotes(value.left(at)), stripQuotes(value.mid(at + 1))};
}
QString distributionDisplayText(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed == QLatin1String("uniform") || trimmed == QStringLiteral("均匀"))
        return quesail::trText(QStringLiteral("均匀"));
    if (trimmed == QLatin1String("low") || trimmed == QStringLiteral("偏低"))
        return quesail::trText(QStringLiteral("偏低"));
    if (trimmed == QLatin1String("high") || trimmed == QStringLiteral("偏高"))
        return quesail::trText(QStringLiteral("偏高"));
    if (trimmed == QLatin1String("bell") || trimmed == QStringLiteral("钟形"))
        return quesail::trText(QStringLiteral("钟形"));
    return raw;
}
QString distributionCanonicalValue(const QString& input) {
    const QString trimmed = input.trimmed();
    if (trimmed.isEmpty() || trimmed == quesail::trText(QStringLiteral("均匀")) || trimmed == QStringLiteral("均匀"))
        return QStringLiteral("均匀");
    if (trimmed == quesail::trText(QStringLiteral("偏低")) || trimmed == QStringLiteral("偏低"))
        return QStringLiteral("偏低");
    if (trimmed == quesail::trText(QStringLiteral("偏高")) || trimmed == QStringLiteral("偏高"))
        return QStringLiteral("偏高");
    if (trimmed == quesail::trText(QStringLiteral("钟形")) || trimmed == QStringLiteral("钟形"))
        return QStringLiteral("钟形");
    return input;
}
}
constexpr int GenerationRuleKeysRole = Qt::UserRole;

class GenerationRuleModel final : public QAbstractTableModel {
    struct Entry {
        quesail::TableColumn column;
        QString kind, value, distribution, reference, enumPreview;
        bool requiresEnum = false;
        bool readOnly = false;
    };
    QVector<Entry> entries_;
    QJsonObject suggested_;
    const QStringList keys_ = quesail::generationRuleKeys();
    const QStringList labels_ = quesail::generationRuleLabels();
    bool allowsRule(const Entry& field, const QString& kind) const {
        if (kind == "foreign") return !field.reference.isEmpty();
        if (kind == "enum") return field.requiresEnum || !field.enumPreview.isEmpty();
        if (kind == "default") return !field.requiresEnum;
        return true;
    }
public:
    explicit GenerationRuleModel(QObject* parent) : QAbstractTableModel(parent) {}

    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : int(entries_.size());
    }
    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : 5;
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal) return {};
        const QString raw = QStringList{"字段", "类型", "生成规则", "规则参数", "分布形状 / 小时权重"}.value(section);
        return raw.isEmpty() ? QVariant{} : quesail::trText(raw);
    }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid()) return {};
        const auto& field = entries_[index.row()];
        if (role == GenerationRuleKeysRole && index.column() == 2) {
            QStringList allowed;
            for (const auto& key : keys_)
                if (allowsRule(field, key)) allowed << key;
            return allowed;
        }
        if (role == Qt::ToolTipRole && index.column() == 3 && field.kind == "enum")
            return field.enumPreview;
        if (role == Qt::ToolTipRole && !field.reference.isEmpty()) return field.reference;
        if (role != Qt::DisplayRole && role != Qt::EditRole) return {};
        switch (index.column()) {
        case 0: return role == Qt::DisplayRole && !field.reference.isEmpty()
                       ? field.column.name + "  ↗" : field.column.name;
        case 1: return field.column.type;
        case 2: return role == Qt::EditRole ? field.kind : quesail::trText(labels_.value(keys_.indexOf(field.kind)));
        case 3:
            if (field.kind == "foreign") return role == Qt::EditRole ? QString{} : field.reference;
            if (field.kind == "enum") return field.enumPreview;
            return field.value;
        case 4: return role == Qt::DisplayRole && (field.kind == "number" || field.kind == "temporal")
                       ? distributionDisplayText(field.distribution) : field.distribution;
        }
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex& index) const override {
        auto flags = QAbstractTableModel::flags(index);
        if (!index.isValid()) return flags;
        const auto& field = entries_[index.row()];
        if (field.readOnly) return flags;
        if (index.column() == 2 ||
            (index.column() == 3 && field.kind != "foreign" && field.kind != "default" &&
             field.kind != "null" && field.kind != "enum") ||
            (index.column() == 4 && (field.kind == "number" || field.kind == "temporal")))
            flags |= Qt::ItemIsEditable;
        return flags;
    }
    bool setData(const QModelIndex& index, const QVariant& value, int role) override {
        if (role != Qt::EditRole || !(flags(index) & Qt::ItemIsEditable)) return false;
        auto& field = entries_[index.row()];
        if (index.column() == 2) {
            const auto kind = value.toString();
            if (!keys_.contains(kind) || !allowsRule(field, kind)) return false;
            if (field.kind == kind) return true;
            field.kind = kind;
            field.value = kind == "enum" ? QString{} : quesail::generationRuleExample(kind, field.column);
            field.distribution.clear();
            emit dataChanged(this->index(index.row(), 2), this->index(index.row(), 4));
            return true;
        }
        if (index.column() == 3) field.value = value.toString();
        else if (index.column() == 4) field.distribution = value.toString();
        else return false;
        emit dataChanged(index, index);
        return true;
    }
    void load(const quesail::TableDefinition& table, quesail::DatabaseKind driver) {
        suggested_ = quesail::suggestedGenerationRules(table, driver);
        beginResetModel();
        entries_.clear();
        for (const auto& column : table.columns) {
            const auto rule = suggested_.value(column.name).toObject();
            Entry entry;
            entry.column = column;
            entry.kind = rule.value("kind").toString();
            entry.value = rule.value("value").toString();
            entry.requiresEnum = entry.kind == "enum";
            if (quesail::isMySqlFamily(driver)) entry.enumPreview = quesail::generationRuleExample("enum", column);
            entry.readOnly = column.autoIncrement || !column.generation.isEmpty() ||
                             !column.generatedExpression.isEmpty() || column.protectedReason.contains("标识") ||
                             column.protectedReason.contains("生成") || column.protectedReason.contains("计算");
            for (const auto& constraint : table.objects) {
                if (constraint.kind != quesail::TableObjectKind::ForeignKey ||
                    (!constraint.enabled && !quesail::usesNativePostgres(driver))) continue;
                const int position = constraint.columns.indexOf(column.name);
                if (position < 0) continue;
                const auto target = (constraint.referenceSchema.isEmpty() ? QString{} : constraint.referenceSchema + ".") +
                                    constraint.referenceTable;
                const auto referenced = constraint.referenceColumns.value(position);
                if (!entry.reference.isEmpty()) entry.reference += " / ";
                entry.reference += target + (referenced.isEmpty() ? QString{} : "." + referenced);
            }
            entries_ << std::move(entry);
        }
        endResetModel();
    }
    QJsonObject rules(bool editableOnly = false) const {
        QJsonObject result;
        for (const auto& field : entries_) {
            if (editableOnly && field.readOnly) continue;
            result.insert(field.column.name, QJsonObject{{"kind", field.kind}, {"value", field.value},
                                                         {"distribution", field.distribution}});
        }
        return result;
    }
    int applyConfiguration(const QJsonObject& configuration) {
        const auto compatibleRule = [&](const Entry& field) {
            auto rule = configuration.value(field.column.name).toObject();
            const auto kind = rule.value("kind").toString();
            if (kind == "default" && field.requiresEnum) return suggested_.value(field.column.name).toObject();
            if (!allowsRule(field, kind)) rule = {};
            return rule;
        };
        int matched = 0;
        for (const auto& field : entries_)
            if (!field.readOnly && !compatibleRule(field).isEmpty()) ++matched;
        if (!configuration.isEmpty() && !matched)
            throw std::runtime_error("此配置没有可以应用到当前表的字段规则");
        for (auto& field : entries_) {
            if (field.readOnly) continue;
            auto rule = compatibleRule(field);
            if (rule.isEmpty()) rule = suggested_.value(field.column.name).toObject();
            field.kind = rule.value("kind").toString();
            field.value = field.kind == "enum" ? QString{} : rule.value("value").toString();
            field.distribution = rule.value("distribution").toString();
        }
        if (!entries_.isEmpty()) emit dataChanged(index(0, 2), index(rowCount() - 1, 4));
        return matched;
    }
};

class GenerationRuleDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex& index) const override {
        if (index.column() == 3) return new quesail::ui::TextInput(parent);
        auto* select = new quesail::ui::Select(parent);
        if (index.column() == 4) {
            select->setEditable(true);
            select->addItems({quesail::trText(QStringLiteral("均匀")), quesail::trText(QStringLiteral("偏低")),
                              quesail::trText(QStringLiteral("偏高")), quesail::trText(QStringLiteral("钟形"))});
            return select;
        }
        const auto keys = quesail::generationRuleKeys();
        const auto labels = quesail::generationRuleLabels();
        const auto allowed = index.data(GenerationRuleKeysRole).toStringList();
        for (int i = 0; i < keys.size(); ++i)
            if (allowed.contains(keys[i])) select->addItem(quesail::trText(labels[i]), keys[i]);
        return select;
    }
    void setEditorData(QWidget* editor, const QModelIndex& index) const override {
        if (auto* select = qobject_cast<QComboBox*>(editor)) {
            if (index.column() == 4) {
                const auto text = index.data(Qt::EditRole).toString();
                select->setEditText(distributionDisplayText(text));
            } else select->setCurrentIndex(select->findData(index.data(Qt::EditRole)));
            return;
        }
        QStyledItemDelegate::setEditorData(editor, index);
    }
    void setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const override {
        if (auto* select = qobject_cast<QComboBox*>(editor)) {
            model->setData(index, index.column() == 4 ? QVariant(distributionCanonicalValue(select->currentText())) : select->currentData(),
                           Qt::EditRole);
            return;
        }
        QStyledItemDelegate::setModelData(editor, model, index);
    }
};

TableTaskDialog::TableTaskDialog(const quesail::ConnectionProfile& p,quesail::TableTask task,
                                 quesail::QueryService& service,QWidget* parent,QString configurationStorePath,
                                 bool requireNameConfirm)
    :Dialog(parent),profile_(p),original_(task),service_(service),
      requireNameConfirm_(requireNameConfirm),
      configurationStorePath_(std::move(configurationStorePath)) {
    if (task.action == A::GenerateData) {
        quesail::installDatagenRuntimeHooks();
        profile_.advanced.initialSql.clear();
    }
    if (quesail::tableActionRunsInBackground(task.action)) tasks_ = quesail::ui::backgroundTasksFor(parent);
    setObjectName("tableTaskDialog");setWindowTitle(p.driver==quesail::DatabaseKind::ScyllaDb && task.action==A::Check ? "检查表目录" : quesail::tableActionName(task.action));
    resize(task.action==A::GrantPrivileges ? QSize(740, 640) : task.action==A::Drop ? QSize(740, 580) : QSize(680, 580));
    if (task.action == A::GrantPrivileges) setMinimumSize(640, 540);
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(20, 16, 20, 16);
    layout->setSpacing(10);
    QStringList contextParts;
    if (!p.name.isEmpty())
        contextParts << p.name;
    if (!task.node.database.isEmpty())
        contextParts << task.node.database;
    if (!task.node.schema.isEmpty() && task.node.schema != task.node.database)
        contextParts << task.node.schema;
    auto* context = new QLabel(contextParts.join(QStringLiteral(" / ")));
    context->setProperty("i18nSkip", true);
    context->setWordWrap(true);
    context->setTextFormat(Qt::PlainText);
    context->setTextInteractionFlags(Qt::TextSelectableByMouse);
    context->setObjectName("muted");
    layout->addWidget(context);
    fields_=new QWidget;
    fields_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* form=new QFormLayout(fields_);
    form->setContentsMargins(0, 2, 0, 4);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    layout->addWidget(fields_);
    table_=new quesail::ui::Select;table_->setObjectName("taskTable");table_->setEditable(true);table_->addItem(task.node.object);table_->setEnabled(task.node.kind!="table" && task.node.kind!="iotdbDevice");form->addRow(task.node.kind=="iotdbDevice"?"设备：":"表：",table_);
    target_=new quesail::ui::TextInput(fields_);target_->setObjectName("taskTargetName");
    if(task.action==A::Rename || task.action==A::CopyData || task.action==A::CopyStructure){target_->setText(task.targetName.isEmpty()?(task.action==A::Rename?task.node.object:quesail::defaultCloneTableName(task.node.object)):task.targetName);form->addRow("新表名：",target_);}else target_->hide();
    file_=new quesail::ui::TextInput(fields_);file_->setObjectName("taskFile");file_->setText(task.path);
    if(fileAction(task.action)) {
        auto* pathRow=new QWidget;auto* line=new QHBoxLayout(pathRow);line->setContentsMargins(0,0,0,0);line->addWidget(file_);auto* browse=new quesail::ui::PushButton("选择");browse->setObjectName("taskBrowse");line->addWidget(browse);form->addRow(task.action==A::ImportCsv?"来源文件：":"保存文件：",pathRow);
        connect(browse, &QPushButton::clicked, this, [this] {
            const auto action = original_.action;
            const auto filter = action == A::Dictionary ? "Markdown (*.md)"
                : action == A::ExportSql ? "SQL (*.sql)" : "UTF-8 CSV (*.csv)";
            const auto purpose = quesail::tableActionName(action) + "-" + table_->currentText();
            const auto context = quesail::ui::exportContext(profile_, original_.node.database,
                                                              original_.node.schema);
            const auto path = action == A::ImportCsv
                ? QFileDialog::getOpenFileName(this, "导入 CSV", quesail::ui::defaultOpenDirectory(this), filter)
                : quesail::ui::chooseExportFile(this, "保存文件", context, purpose, filter);
            if (!path.isEmpty()) file_->setText(path);
        });
    }else file_->hide();
    const bool collectTeradataStats=p.driver==quesail::DatabaseKind::Teradata && task.action==A::Analyze;
    dimension_=new quesail::ui::Select(fields_);
    dimension_->setObjectName("taskDimension");
    dimension_->setEditable(!collectTeradataStats);
    if (task.action==A::BuildBI) form->addRow("分组字段：",dimension_);
    else if (collectTeradataStats) form->addRow("统计范围",dimension_);
    else dimension_->hide();
    grantee_=new quesail::ui::Select(fields_);grantee_->setObjectName("taskGrantee");
    granteeHost_=new quesail::ui::TextInput("%",fields_);granteeHost_->setObjectName("taskGranteeHost");
    revoke_=new quesail::ui::CheckBox("撤销所选权限",fields_);
    revoke_->setObjectName("taskRevokePrivileges");
    revoke_->setMinimumHeight(24);
    if (task.action==A::GrantPrivileges) {
        const bool impala=p.driver==quesail::DatabaseKind::Impala;
        const bool phoenix=p.driver==quesail::DatabaseKind::Phoenix;
        const bool quest=p.driver==quesail::DatabaseKind::QuestDb;
        const bool manticore=p.driver==quesail::DatabaseKind::ManticoreSearch;
        const bool bigquery=p.driver==quesail::DatabaseKind::BigQuery;
        const bool spanner=quesail::isSpanner(p.driver);
        const bool cql=quesail::isCqlFamily(p.driver);
        const bool hive=p.driver==quesail::DatabaseKind::Hive || usesTranswarpWarehouse(p.driver);
        grantee_->setEditable(true);
        grantee_->setInsertPolicy(QComboBox::NoInsert);
        grantee_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        grantee_->setMinimumContentsLength(24);
        grantee_->enableTextFilter();
        if (auto* line = grantee_->lineEdit()) {
            line->setClearButtonEnabled(true);
            line->setPlaceholderText(bigquery ? "user:name@example.com" :
                phoenix ? "HBase 用户名或 @用户组" :
                spanner ? "选择或输入数据库角色" :
                hive || impala || manticore ? "选择或输入用户" :
                quest ? "选择或输入用户 / 用户组" : "选择或输入用户 / 角色");
        }
        if (!task.grantee.isEmpty()) grantee_->setEditText(task.grantee);
        form->addRow(bigquery ? "IAM 主体：" : spanner ? "数据库角色：" : hive || impala || manticore ? "用户：" : quest ? "用户 / 用户组：" : "用户 / 角色：",grantee_);
        if (quesail::isMySqlFamily(p.driver) || p.driver==quesail::DatabaseKind::GBase8a) form->addRow("账号主机：",granteeHost_);
        else granteeHost_->hide();
        auto* choices=new QWidget(fields_);
        auto* grid=new QGridLayout(choices);
        grid->setContentsMargins(0, 2, 0, 2);
        grid->setHorizontalSpacing(18);
        grid->setVerticalSpacing(8);
        auto* group=impala || cql || manticore ? new QButtonGroup(choices) : nullptr;
        const bool clickhouse=p.driver==quesail::DatabaseKind::ClickHouse;
        const auto available=phoenix ? QStringList{"READ","WRITE","EXEC","CREATE","ADMIN"} :
            quest ? QStringList{"SELECT","INSERT","UPDATE","TRUNCATE TABLE"} :
            p.driver==quesail::DatabaseKind::Databend ? QStringList{"SELECT","INSERT"} :
            clickhouse ? QStringList{"SELECT","INSERT","ALTER UPDATE","ALTER DELETE","ALTER TABLE","DROP TABLE","TRUNCATE","OPTIMIZE"} :
            bigquery ? QStringList{"roles/bigquery.dataViewer","roles/bigquery.dataEditor","roles/bigquery.dataOwner"} :
            manticore ? QStringList{"read","write","schema"} :
            impala ? QStringList{"SELECT","INSERT","REFRESH","ALTER","DROP","ALL"} :
            cql ? QStringList{"SELECT","MODIFY","ALTER","DROP","AUTHORIZE"} :
            p.driver==quesail::DatabaseKind::Tdengine ? QStringList{"READ","WRITE","ALTER","ALL"} :
            p.driver==quesail::DatabaseKind::Exasol || p.driver==quesail::DatabaseKind::GBase8a ? QStringList{"SELECT","INSERT","UPDATE","DELETE","ALTER"} :
            p.driver==quesail::DatabaseKind::Derby ? QStringList{"SELECT","INSERT","UPDATE","DELETE","REFERENCES","TRIGGER"} :
            quesail::isInterSystems(p.driver) ? QStringList{"SELECT","INSERT","UPDATE","DELETE","REFERENCES","%ALTER"} :
            QStringList{"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
        const int columns = bigquery ? 1 : (available.size() > 5 ? 4 : 5);
        int index = 0;
        for (const auto& privilege:available) {
            if ((p.driver==quesail::DatabaseKind::PolarDbX || hive || spanner || quesail::isTrinoFamily(p.driver)) &&
                privilege=="REFERENCES") continue;
            if (p.driver==quesail::DatabaseKind::PrestoSql && privilege=="UPDATE") continue;
            if (quesail::isH2Family(p.driver) && !QStringList{"SELECT","INSERT","UPDATE","DELETE"}.contains(privilege)) continue;
            auto* check=new quesail::ui::CheckBox(privilege, choices);
            check->setMinimumHeight(24);
            privileges_<<check;
            if (group) group->addButton(check);
            grid->addWidget(check, index / columns, index % columns);
            ++index;
            connect(check,&QCheckBox::toggled,this,&TableTaskDialog::updatePreview);
        }
        grid->setColumnStretch(columns, 1);
        form->addRow("权限：",choices);
        auto* revokeRow = new QWidget(fields_);
        auto* revokeLayout = new QHBoxLayout(revokeRow);
        revokeLayout->setContentsMargins(0, 2, 0, 2);
        revokeLayout->addWidget(revoke_);
        revokeLayout->addStretch();
        form->addRow("操作：", revokeRow);
    } else {
        grantee_->hide();
        granteeHost_->hide();
        revoke_->hide();
    }
    rowLimit_=new quesail::ui::NumberInput(fields_);rowLimit_->setObjectName("taskRowLimit");rowLimit_->setRange(1,1000000);rowLimit_->setValue(task.maxRows);if(task.action==A::ImportCsv)form->addRow("最大导入行数：",rowLimit_);else rowLimit_->hide();
    if (task.action == A::GenerateData) {
        resize(940, 690);
        addGenerationConfigurationControls(*form);
        generationMode_ = new quesail::ui::Select(fields_);
        generationMode_->setObjectName("generationSizeMode");
        generationMode_->addItems({"按行数", "按估算容量"});
        generationMode_->setCurrentIndex(task.generation.sizeMode == quesail::GenerationSizeMode::Capacity ? 1 : 0);
        generationSize_ = new quesail::ui::TextInput(fields_);
        generationSize_->setObjectName("generationSize");
        generationSize_->setMaxLength(60);
        generationSize_->setText(task.generation.size.isEmpty() ? QString::number(task.maxRows) : task.generation.size);
        generationSize_->setPlaceholderText(generationMode_->currentIndex() == 1
            ? "例如 20 GB、1.5 TiB" : "例如 100,000,000,000,000");
        generationSeed_ = new quesail::ui::TextInput(QString::number(task.generation.seed), fields_);
        generationSeed_->setObjectName("generationSeed");
        generationSeed_->setMaxLength(20);
        generationSeed_->setToolTip("相同规则、种子和父键候选集可复现随机值。自动递增从目标表当前最大值接续。");
        auto* sizeRow = new QWidget(fields_);
        auto* sizeLayout = new QHBoxLayout(sizeRow);
        sizeLayout->setContentsMargins(0, 0, 0, 0);
        sizeLayout->addWidget(generationMode_);
        sizeLayout->addWidget(generationSize_, 1);
        sizeLayout->addWidget(new QLabel("随机种子"));
        sizeLayout->addWidget(generationSeed_);
        form->addRow("生成规模", sizeRow);
        connect(generationMode_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
            const bool capacity = generationMode_->currentIndex() == 1;
            generationSize_->setPlaceholderText(capacity ? "例如 20 GB、1.5 TiB" : "例如 100,000,000,000,000");
            generationSize_->setText(capacity ? "1 GiB" : QString::number(original_.maxRows));
        });
        connect(generationSize_, &QLineEdit::textChanged, this, &TableTaskDialog::updatePreview);
        connect(generationSeed_, &QLineEdit::textChanged, this, &TableTaskDialog::updatePreview);
    }
    data_=new quesail::ui::CheckBox("包含表数据",fields_);data_->setObjectName("taskWithData");data_->setMinimumHeight(24);data_->setChecked(task.withData);if(task.action==A::ExportSql)form->addRow({},data_);else data_->hide();
    confirmation_=new quesail::ui::TextInput(fields_);confirmation_->setObjectName("taskConfirmName");
    const bool needsNameConfirm = dangerous(task.action) && (task.action != A::Drop || requireNameConfirm_);
    if(needsNameConfirm){confirmation_->setPlaceholderText("输入完整表名确认");form->addRow("确认表名：",confirmation_);}else confirmation_->hide();
    QString note;
    if(task.action==A::DeleteRows)note="执行 DELETE，保留表结构；会触发相关 DELETE 触发器，外键约束由数据库检查。";
    if(task.action==A::Drop)note=task.cascade ?
        (p.driver==quesail::DatabaseKind::Oracle || p.driver==quesail::DatabaseKind::SQLServer ?
            "将删除表、数据及引用这张表的外键约束。" :
            "将删除表和数据。数据库也会删除依赖视图、外键等依赖对象，范围可能跨 Schema。") :
        "将删除表及其中的数据。数据库会按普通删除规则检查依赖。";
    if(task.action==A::Truncate)note="清除全部记录并重置自增计数。SQLite 使用 DELETE 与计数重置；其他引擎执行 TRUNCATE，事务和触发器行为由数据库决定。";
    if(task.action==A::CopyData || task.action==A::CopyStructure)note=p.driver==quesail::DatabaseKind::SQLite?"保留原始建表定义及索引，外键仍指向原引用对象；不复制触发器。":"按数据库 LIKE 语义复制字段与索引；不复制外键、触发器或权限。PostgreSQL 的 serial 默认值可能仍引用原序列。";
    if ((task.action==A::CopyData || task.action==A::CopyStructure || task.action==A::ExportSql) &&
        p.driver==quesail::DatabaseKind::Ignite3)
        note="保留主键、索引、共置键、分布区和存储配置。Ignite 3.1 目录未提供字段默认值，需按原始 DDL 补充。";
    if ((task.action == A::CopyData || task.action == A::CopyStructure) && p.driver == quesail::DatabaseKind::SQLServer)
        note = "在同一 Schema 复制表定义、索引和约束。选择复制数据时保留标识值。触发器和权限可单独管理。";
    if(task.action==A::ImportCsv)note="UTF-8 CSV，首行为目标字段名，按名称匹配并追加导入；移除生成字段等不可写列。未加引号的 \\N 表示 NULL，二进制字段使用 base64: 编码。重复键或格式错误时回滚整批；MySQL 要求 InnoDB。";
    if (quesail::isCqlFamily(p.driver)) {
        if (task.action==A::ImportCsv)
            note="UTF-8 CSV 首行使用字段名，需包含完整主键。支持标量和 base64: 二进制值。每个分区批次检查主键冲突，发生冲突时保留此前已确认的批次。";
        if (task.action==A::CopyData || task.action==A::CopyStructure)
            note="在同一键空间使用原始建表定义创建新表。数据按页读取，目标写入逐行确认。索引、物化视图和授权可单独管理。";
        if (task.action==A::Truncate)
            note="清除表的数据并保留结构。此操作立即提交。";
    }
    if(task.action==A::ExportCsv)note="导出整张表，UTF-8 CSV；NULL 为未加引号的 \\N，二进制为 base64: 编码。超过单元格或页内存上限时停止，保留原输出文件。";
    if (task.action==A::ExportCsv && quesail::isCqlFamily(p.driver))
        note += " Cassandra 和 ScyllaDB 逐页读取整表，并发写入期间文件可能包含不同时间读取的数据。";
    if (task.action==A::ExportCsv && p.driver==quesail::DatabaseKind::Firebird)
        note += " Firebird 单次导出上限为 100,000 行和 64 MiB，超限可在查询页缩小范围。";
    if(task.action==A::ExportSql)note=p.driver==quesail::DatabaseKind::PostgreSQL?"使用 PostgreSQL 官方 pg_dump；请使用与服务器主版本匹配的客户端。按工具规则导出所选表，不导出角色和权限；依赖的外部对象需另行准备。":"导出表结构及可选数据；不包含触发器、权限与依赖对象。请在正确的数据库 / Schema 中执行脚本。";
    if (task.action == A::ExportSql && p.driver == quesail::DatabaseKind::SQLServer)
        note = "导出表、索引、约束、触发器及可选数据。请在目标数据库提前准备此表引用的对象。";
    if(task.action==A::Optimize && p.driver==quesail::DatabaseKind::Exasol)note="重组所选本地表的存储、分布和分区。";
    if(task.action==A::Optimize && p.driver==quesail::DatabaseKind::SQLite)note="SQLite 的 VACUUM 会整理整个数据库文件；请确认有足够磁盘空间。";
    if(task.action==A::Repair)note=quesail::trText(QStringLiteral("数据库引擎可能仅对特定存储引擎支持修复；执行前请备份。维修选项：%1")).arg(task.option);
    if (collectTeradataStats) note="可重新收集表的已有统计，或选择一个字段首次收集统计。";
    if(task.action==A::GrantPrivileges)note="显示账号可见的显式表权限；角色或数据库级继承权限可能不在列表中。仅对已存在的用户 / 角色授予或撤销所选权限。";
    if (task.action == A::GenerateData)
        note = "双击单元格配置规则。外键从已有父键采样，复合外键使用同一组值。可先预览样本和容量，写入时由数据库校验完整约束。";
    if (p.driver==quesail::DatabaseKind::Phoenix && task.action==A::ImportCsv)
        note="UTF-8 CSV，首行为字段名，必须包含完整行键。逐行执行 UPSERT，已有行键会更新；失败前已提交的行会保留。支持常用标量类型，最多 10000 行。";
    if (p.driver==quesail::DatabaseKind::BigQuery && (task.action==A::GenerateData || task.action==A::ImportCsv))
        note+=" BigQuery 单次写入上限为 1000 行和 10000 个显式值。主键和外键由服务器作为元数据记录。";
    if(task.action==A::BuildBI)note="按选定字段统计记录数，显示最多 20 个分组；此版提供本地分布图与数据表。";
    if(!note.isEmpty()){
        auto* label=new QLabel(note);
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        if (task.action==A::GrantPrivileges) label->setObjectName("muted");
        if (task.action==A::Drop) dropNoteLabel_=label;
        layout->addWidget(label);
    }
    if (task.action == A::Drop && quesail::supportsDependencyGraph(p.driver)) {
        dropImpact_ = new quesail::ui::DropImpactPanel(p, {task.node}, task.cascade, true, this);
        layout->addWidget(dropImpact_);
    }
    if (task.action == A::Drop) {
        dropCascadeSupported_ = task.cascade;
        if (!dropCascadeSupported_ && quesail::supportsObjectCascade(p.driver, QStringLiteral("table"))) {
            try {
                auto probe = task;
                probe.cascade = true;
                dropCascadeSupported_ = !quesail::tableTaskSql(p, probe).trimmed().isEmpty();
            } catch (const std::exception&) {
                dropCascadeSupported_ = false;
            }
        }
        if (dropCascadeSupported_) {
            dropCascade_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("级联删除依赖对象 (CASCADE)")), this);
            dropCascade_->setObjectName(QStringLiteral("taskDropCascadeCheck"));
            dropCascade_->setChecked(task.cascade);
            layout->addWidget(dropCascade_);
            dropCascadeHint_ = new QLabel(this);
            dropCascadeHint_->setObjectName(QStringLiteral("taskDropCascadeHint"));
            dropCascadeHint_->setProperty("muted", true);
            dropCascadeHint_->setTextFormat(Qt::PlainText);
            dropCascadeHint_->setWordWrap(true);
            layout->addWidget(dropCascadeHint_);
            dropCascadeHint_->hide();
        }
    }
    if (task.action == A::GenerateData) {
        auto* grid = new quesail::ui::ObjectGrid(this);
        grid->setObjectName("generationRules");
        rules_ = new GenerationRuleModel(grid);
        grid->setModel(rules_);
        grid->setItemDelegate(new GenerationRuleDelegate(grid));
        grid->setSelectionMode(QAbstractItemView::SingleSelection);
        grid->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        grid->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        grid->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        grid->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
        grid->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Interactive);
        grid->setColumnWidth(4, 145);
        layout->addWidget(grid, 2);
        ruleHelp_ = new QLabel;
        ruleHelp_->setTextFormat(Qt::PlainText);
        ruleHelp_->setWordWrap(true);
        ruleHelp_->setObjectName("muted");
        layout->addWidget(ruleHelp_);
        connect(grid->selectionModel(), &QItemSelectionModel::currentChanged, this, &TableTaskDialog::updateRuleHelp);
        connect(rules_, &QAbstractItemModel::dataChanged, this, [this] { updateRuleHelp(); updatePreview(); });
        updateRuleHelp();
    }
    auto* sqlPreview=new SqlReadOnlyView(this);sqlPreview->setDatabaseKind(p.driver);preview_=sqlPreview;preview_->setObjectName("taskSqlPreview");
    if (task.action == A::GrantPrivileges) { preview_->setMinimumHeight(76); preview_->setMaximumHeight(96); }
    else preview_->setMaximumHeight(120);
    auto* sqlActions = preview_->withActions();
    if (rules_) sqlActions->hide();
    else layout->addWidget(sqlActions);
    if (task.action == A::GrantPrivileges) {
        resultTitle_ = new QLabel("当前表权限", this);
        resultTitle_->setObjectName("taskResultTitle");
        auto titleFont = resultTitle_->font();
        titleFont.setWeight(QFont::DemiBold);
        resultTitle_->setFont(titleFont);
        layout->addWidget(resultTitle_);
    }
    result_=new QTableView;result_->setObjectName("taskResult");model_=new ResultModel(result_);result_->setModel(model_);
    connect(model_, &QAbstractItemModel::modelReset, this, &TableTaskDialog::fitResultColumns);
    result_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    result_->setAlternatingRowColors(true);
    result_->verticalHeader()->hide();
    result_->setSelectionBehavior(QAbstractItemView::SelectRows);
    result_->setSelectionMode(QAbstractItemView::SingleSelection);
    result_->setWordWrap(false);
    result_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    result_->horizontalHeader()->setMinimumSectionSize(110);
    result_->horizontalHeader()->setStretchLastSection(true);
    if (task.action == A::GrantPrivileges) {
        result_->setMinimumHeight(160);
        result_->show();
    } else {
        result_->hide();
    }
    layout->addWidget(result_,1);
    message_=new QLabel;message_->setObjectName("taskMessage");message_->setTextFormat(Qt::PlainText);message_->setWordWrap(true);message_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (task.action == A::GrantPrivileges) message_->hide();
    layout->addWidget(message_);
    if (!rules_ && task.action != A::GrantPrivileges) layout->addStretch();
    if (dropCascadeSupported_) {
        auto* promptFrame = new QFrame(this);
        promptFrame->setObjectName(QStringLiteral("taskDropCascadePrompt"));
        promptFrame->setFrameShape(QFrame::StyledPanel);
        auto* promptRow = new QHBoxLayout(promptFrame);
        promptRow->setContentsMargins(10, 8, 10, 8);
        promptRow->setSpacing(10);
        auto* promptText = new QLabel(
            quesail::trText(QStringLiteral("其他对象依赖此对象导致无法直接删除。可切换为级联删除，核对影响对象与 SQL 后再确认执行。")),
            promptFrame);
        promptText->setTextFormat(Qt::PlainText);
        promptText->setWordWrap(true);
        promptRow->addWidget(promptText, 1);
        switchToCascadeBtn_ = new quesail::ui::Button(
            quesail::trText(QStringLiteral("切换为级联删除")),
            QStringLiteral("switchTaskToCascadeDrop"),
            quesail::ui::QuickActionIcon::Remove);
        switchToCascadeBtn_->setParent(promptFrame);
        promptRow->addWidget(switchToCascadeBtn_);
        dropCascadePrompt_ = promptFrame;
        layout->addWidget(dropCascadePrompt_);
        dropCascadePrompt_->hide();
    }
    buttons_=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);buttons_->button(QDialogButtonBox::Ok)->setText(task.action==A::Drop && task.cascade ? quesail::trText(QStringLiteral("级联删除")) : quesail::trText(QStringLiteral("执行")));buttons_->button(QDialogButtonBox::Ok)->setProperty(task.action==A::Drop ? "destructive" : "primary",true);buttons_->button(QDialogButtonBox::Cancel)->setText("取消");if (task.action==A::Drop && !requireNameConfirm_) { buttons_->button(QDialogButtonBox::Cancel)->setDefault(true); buttons_->button(QDialogButtonBox::Ok)->setAutoDefault(false); }layout->addWidget(buttons_);
    if (dropCascade_) {
        connect(dropCascade_, &QCheckBox::toggled, this, [this](bool checked) {
            if (running_) return;
            applyDropCascadeMode(checked);
        });
    }
    if (switchToCascadeBtn_ && dropCascade_) {
        connect(switchToCascadeBtn_, &QToolButton::clicked, this, [this] {
            if (running_) return;
            if (!dropCascade_->isChecked()) dropCascade_->setChecked(true);
            else applyDropCascadeMode(true);
            if (dropCascadePrompt_) dropCascadePrompt_->hide();
            setMessage(quesail::trText(QStringLiteral("已切换为级联删除，请核对上方依赖对象与 SQL 预览后再次点击“级联删除”确认执行。")));
        });
    }
    if (dropImpact_ && dropCascadeHint_) {
        connect(dropImpact_, &quesail::ui::DropImpactPanel::analysisFinished, this,
                [this](int, int blockingItems) {
            if (!original_.cascade && blockingItems > 0) {
                dropCascadeHint_->setText(quesail::trText(
                    QStringLiteral("检测到 %1 个依赖对象可能阻止直接删除，可勾选上方选项使用 CASCADE 级联删除。"))
                    .arg(blockingItems));
                dropCascadeHint_->show();
            } else {
                dropCascadeHint_->hide();
            }
        });
    }
    if (tasks_ || rules_) {
        taskProgress_ = new QProgressBar(this);
        taskProgress_->setObjectName("tableTaskProgress");
        taskProgress_->hide();
        layout->insertWidget(layout->indexOf(message_), taskProgress_);
    }
    if (tasks_) {
        stop_ = new quesail::ui::PushButton("取消任务", this);
        stop_->setObjectName("stopTableBackgroundTask");
        buttons_->addButton(stop_, QDialogButtonBox::ActionRole);
        stop_->hide();
        connect(stop_, &QPushButton::clicked, this, [this] { tasks_->cancel(requestId_); });
        connect(tasks_, &quesail::BackgroundTasks::changed, this, [this](const QString& id) {
            if (!backgroundRequest_ || id != requestId_) return;
            if (const auto* info = tasks_->info(id); info && info->active()) showProgress(*info);
        });
        connect(tasks_, &quesail::BackgroundTasks::finished, this,
                [this](const QString& id, const quesail::TaskResult& result) {
            if (!backgroundRequest_ || id != requestId_) return;
            const auto request = std::exchange(backgroundRequest_, {}).value();
            auto outcome = result.payload.value<quesail::TableTaskResult>();
            if (!result.payload.isValid()) {
                outcome.error = result.error.isEmpty() ? result.detail : result.error;
                outcome.cancelled = result.cancelled;
            }
            emit backgroundCompleted(request, outcome);
            finishRequest(outcome);
        });
    }
    if (rules_) {
        buttons_->button(QDialogButtonBox::Ok)->setText("生成并写入");
        estimate_ = new quesail::ui::PushButton("预览与估算", this);
        result_->horizontalHeader()->setResizeContentsPrecision(12);
        estimate_->setObjectName("estimateGeneration");
        buttons_->addButton(estimate_, QDialogButtonBox::ActionRole);
        connect(estimate_, &QPushButton::clicked, this, [this] { startTask(true); });
        connect(&service_, &quesail::QueryService::tableTaskProgress, this,
                [this](const QString& id, qint64 done, qint64 total) {
            if (running_ && !backgroundRequest_ && id == requestId_ &&
                buttons_->button(QDialogButtonBox::Cancel)->isEnabled()) {
                quesail::TaskInfo info;
                info.state = quesail::TaskState::Running;
                info.progress = {done, total, quesail::TaskUnit::Rows, "正在生成并写入"};
                showProgress(info);
            }
        });
    }
    connect(grantee_,&QComboBox::currentTextChanged,this,&TableTaskDialog::updatePreview);
    connect(grantee_,qOverload<int>(&QComboBox::activated),this,&TableTaskDialog::applyGranteeChoice);
    if (auto* completer = grantee_->completer()) {
        connect(completer, qOverload<const QModelIndex&>(&QCompleter::activated), this, [this] {
            QTimer::singleShot(0, this, [this] {
                if (!grantee_) return;
                const int idx = grantee_->findText(grantee_->currentText());
                if (idx >= 0) applyGranteeChoice(idx);
            });
        });
    }
    connect(granteeHost_,&QLineEdit::textChanged,this,&TableTaskDialog::updatePreview);connect(revoke_,&QCheckBox::toggled,this,&TableTaskDialog::updatePreview);connect(dimension_,&QComboBox::currentTextChanged,this,&TableTaskDialog::updatePreview);
    connect(buttons_,&QDialogButtonBox::accepted,this,&TableTaskDialog::accept);connect(buttons_,&QDialogButtonBox::rejected,this,&TableTaskDialog::reject);
    for(auto* input:{target_,file_,confirmation_})connect(input,&QLineEdit::textChanged,this,&TableTaskDialog::updatePreview);connect(table_,&QComboBox::currentTextChanged,this,[this]{updatePreview();if(dropImpact_ && !table_->currentText().trimmed().isEmpty())dropImpact_->setTargets({this->task().node});});connect(data_,&QCheckBox::toggled,this,&TableTaskDialog::updatePreview);
    if (task.action == A::GrantPrivileges) {
        connect(result_, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
            if (!index.isValid() || !model_) return;
            const bool usesHost = granteeHost_->isVisible();
            const int cols = model_->columnCount();
            int targetCol = 0;
            for (int c = 0; c < cols; ++c) {
                const auto hdr = model_->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString()
                    .section('\n', 0, 0).trimmed().toLower();
                if (hdr == "grantee" || hdr == "user_name" || hdr == "role_name") {
                    if (!model_->index(index.row(), c).data(Qt::DisplayRole).toString().trimmed().isEmpty()) {
                        targetCol = c;
                        break;
                    }
                }
            }
            const auto raw = model_->index(index.row(), targetCol).data(Qt::DisplayRole).toString();
            const auto [name, host] = parseGranteeCell(raw, usesHost);
            if (name.isEmpty()) return;
            grantee_->setEditText(name);
            if (usesHost && !host.isEmpty()) granteeHost_->setText(host);
            updatePreview();
        });
    }
    connect(&service_,&quesail::QueryService::tableTaskCompleted,this,[this](const QString& id,const quesail::TableTaskResult& outcome){
        if(id==metadataId_){loading_=false;setMessage(outcome.error);if(outcome.error.isEmpty()){model_->setResult(outcome.result);seedGranteesFromResult(outcome.result);result_->show();fitResultColumns();}updatePreview();return;}
        if (id == requestId_) finishRequest(outcome);
    });
    if(task.node.kind!="table" && task.node.kind!="iotdbDevice") {
        loading_=true;catalogId_=QUuid::createUuid().toString();
        connect(&service_,&quesail::QueryService::catalogCompleted,this,[this](const QString& id,const quesail::CatalogResult& result){if(id!=catalogId_)return;loading_=false;for(auto n:result.nodes)if(n.kind=="table")table_->addItem(n.object);message_->setText(result.error);updatePreview();});
        QTimer::singleShot(0,this,[this]{auto folder=original_.node;folder.kind="tables";if(!service_.catalog(profile_,folder,catalogId_,true)){loading_=false;message_->setText("数据库正在处理其他请求，可手动输入表名。");updatePreview();}});
    }
    if(task.action==A::GenerateData || task.action==A::BuildBI || collectTeradataStats){
        metadataReady_=false;connect(&service_,&quesail::QueryService::tableDesignCompleted,this,[this,collectTeradataStats](const QString& id,const quesail::TableDesignResult& result){if(id!=metadataId_)return;loading_=false;table_->setEnabled(original_.node.kind!="table");metadataReady_=result.error.isEmpty() && !result.definition.columns.isEmpty();message_->setText(result.error);if(metadataReady_){if (rules_) { rules_->load(result.definition, profile_.driver); updateRuleHelp(); }dimension_->clear();if (collectTeradataStats) dimension_->addItem("重新收集已有统计");for(const auto& c:result.definition.columns)dimension_->addItem(c.name,c.name);}updatePreview();});
        auto* retry=new quesail::ui::PushButton("重新读取字段");retry->setObjectName("taskMetadataRetry");layout->insertWidget(2,retry);connect(retry,&QPushButton::clicked,this,&TableTaskDialog::loadTableMetadata);
        if(original_.node.kind=="table")QTimer::singleShot(0,this,&TableTaskDialog::loadTableMetadata);
        else {connect(table_,QOverload<int>::of(&QComboBox::activated),this,[this]{loadTableMetadata();});connect(table_->lineEdit(),&QLineEdit::returnPressed,this,&TableTaskDialog::loadTableMetadata);}
    }else if(task.action==A::GrantPrivileges){
        loading_=true;metadataId_=QUuid::createUuid().toString();
        QTimer::singleShot(0,this,[this]{
            loadGrantees();
            auto view=original_;view.action=A::TablePrivileges;
            if(!service_.tableTask(profile_,view,metadataId_)){loading_=false;updatePreview();}
        });
    }
    if (dropImpact_ && !task.node.object.trimmed().isEmpty()) dropImpact_->startAnalysis();
    updatePreview();
}
TableTaskDialog::~TableTaskDialog() {
    if (accountCancel_) accountCancel_->store(true);
    if (dropImpact_) dropImpact_->cancel();
}
void TableTaskDialog::setMessage(const QString& text) {
    message_->setText(text);
    if (original_.action == A::GrantPrivileges)
        message_->setVisible(!text.trimmed().isEmpty());
}
void TableTaskDialog::fitResultColumns() {
    if (!result_ || !model_ || model_->columnCount() == 0) return;
    if ((!rules_ || model_->columnCount() <= 64) && model_->rowCount() <= 200) result_->resizeColumnsToContents(); // perf-allow: capped at <=200 rows and <=64 cols
    const auto fm = result_->horizontalHeader()->fontMetrics();
    for (int c = 0; c < model_->columnCount(); ++c) {
        const auto header = model_->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
        int maxLineWidth = 0;
        for (const auto& line : header.split('\n'))
            maxLineWidth = qMax(maxLineWidth, fm.horizontalAdvance(line));
        const int minWidth = qMax(120, maxLineWidth + 28);
        if (result_->columnWidth(c) < minWidth) result_->setColumnWidth(c, minWidth);
    }
}
void TableTaskDialog::addGranteeOption(const QString& name, const QString& host, bool isRole, bool isCurrent) {
    const auto trimmed = name.trimmed();
    if (trimmed.isEmpty()) return;
    const bool usesHost = granteeHost_ && granteeHost_->isVisible();
    const auto normalizedHost = usesHost ? host.trimmed() : QString{};
    const auto key = trimmed + QChar(0) + normalizedHost;
    if (granteeKeys_.contains(key)) return;
    granteeKeys_.insert(key);
    const QSignalBlocker blocker(grantee_);
    const auto previousText = grantee_->currentText();
    const auto display = (usesHost && !normalizedHost.isEmpty()) ? (trimmed + QLatin1Char('@') + normalizedHost) : trimmed;
    const auto icon = quesail::ui::quickActionIcon(
        isRole ? quesail::ui::QuickActionIcon::Protection : quesail::ui::QuickActionIcon::Users, false);
    grantee_->addItem(icon, display, trimmed);
    const int row = grantee_->count() - 1;
    grantee_->setItemData(row, normalizedHost, Qt::UserRole + 1);
    QString tip = isRole ? quesail::trText(QStringLiteral("角色")) : quesail::trText(QStringLiteral("用户"));
    if (isCurrent) {
        tip += QStringLiteral(" · ") + quesail::trText(QStringLiteral("当前账号"));
        auto itemFont = grantee_->font();
        itemFont.setWeight(QFont::DemiBold);
        grantee_->setItemData(row, itemFont, Qt::FontRole);
    }
    grantee_->setItemData(row, tip, Qt::ToolTipRole);
    grantee_->setCurrentIndex(-1);
    grantee_->setEditText(previousText);
}
void TableTaskDialog::applyGranteeChoice(int index) {
    if (index < 0 || index >= grantee_->count()) return;
    const auto rawName = grantee_->itemData(index, Qt::UserRole).toString();
    const auto rawHost = grantee_->itemData(index, Qt::UserRole + 1).toString();
    if (!rawName.isEmpty()) {
        const QSignalBlocker blocker(grantee_);
        grantee_->setEditText(rawName);
    }
    if (granteeHost_ && granteeHost_->isVisible() && !rawHost.isEmpty()) {
        const QSignalBlocker blocker(granteeHost_);
        granteeHost_->setText(rawHost);
    }
    updatePreview();
}
void TableTaskDialog::seedGranteesFromResult(const quesail::QueryResult& result) {
    if (result.columns.isEmpty()) return;
    const bool usesHost = granteeHost_ && granteeHost_->isVisible();
    QVector<int> cols;
    for (int c = 0; c < result.columns.size(); ++c) {
        const auto col = result.columns.at(c).trimmed().toLower();
        if (col == "grantee" || col == "user_name" || col == "role_name") cols << c;
    }
    if (cols.isEmpty()) return;
    for (const auto& row : result.rows) {
        for (int c : cols) {
            if (c >= row.size()) continue;
            const auto raw = row.at(c).toString();
            const bool isRoleCol = result.columns.at(c).trimmed().compare(QLatin1String("role_name"), Qt::CaseInsensitive) == 0;
            const auto [name, host] = parseGranteeCell(raw, usesHost);
            if (!name.isEmpty()) addGranteeOption(name, host, isRoleCol, false);
        }
    }
}
void TableTaskDialog::loadGrantees() {
    const auto engine = quesail::accountEngine(profile_.driver);
    if (engine == quesail::AccountEngine::None || engine == quesail::AccountEngine::File ||
        profile_.driver == quesail::DatabaseKind::Ignite3 || quesail::isGenericJdbc(profile_.driver))
        return;
    if (profile_.host.trimmed().isEmpty() && profile_.database.trimmed().isEmpty()) return;
    if (accountCancel_) accountCancel_->store(true);
    accountCancel_ = quesail::cancellation();
    auto target = quesail::scopeDatabase(profile_, original_.node);
    target.advanced.initialSql.clear();
    target.advanced.connectTimeout = qBound(1, target.advanced.connectTimeout, 10);
    target.advanced.readTimeout = qBound(1, target.advanced.readTimeout ? target.advanced.readTimeout : 12, 20);
    tableTaskAccountPool()->start(QRunnable::create(
        [guard = QPointer<TableTaskDialog>(this), app = QCoreApplication::instance(),
         token = accountCancel_, target = std::move(target)]() mutable {
            QVector<quesail::ServerPrincipal> principals;
            try {
                auto db = quesail::connectDatabase(target);
                if (!token->load()) {
                    const auto catalog = quesail::readServerAccounts(*db, target, token, quesail::AccountRealm::Database);
                    principals = catalog.principals;
                }
            } catch (...) {
                return;
            }
            if (!app || token->load()) return;
            QMetaObject::invokeMethod(app, [guard, token, principals = std::move(principals)] {
                if (!guard || token->load()) return;
                for (const auto& principal : principals) {
                    guard->addGranteeOption(principal.name, principal.host,
                                            principal.kind == quesail::PrincipalKind::Role, principal.current);
                }
            }, Qt::QueuedConnection);
        }));
}
quesail::TableTask TableTaskDialog::task() const {auto t=original_;if(t.node.kind!="iotdbDevice")t.node.kind="table";t.node.name=t.node.object=table_->currentText();t.targetName=target_->text();t.path=file_->text();t.withData=data_->isChecked();t.maxRows=rowLimit_->value();t.dimension=profile_.driver==quesail::DatabaseKind::Teradata && t.action==A::Analyze ? dimension_->currentData().toString() : dimension_->currentText();
    auto granteeText = grantee_->currentText().trimmed();
    if (granteeHost_->isVisible()) {
        const int idx = grantee_->findText(granteeText);
        if (idx >= 0) {
            const auto raw = grantee_->itemData(idx, Qt::UserRole).toString();
            if (!raw.isEmpty()) granteeText = raw;
        }
    }
    t.grantee=granteeText;t.granteeHost=granteeHost_->text();t.revoke=revoke_->isChecked();for(auto* check:privileges_)if(check->isChecked())t.privileges<<check->text();if (rules_) {
        t.generationRules = rules_->rules();
        t.generation.size = generationSize_->text();
        t.generation.sizeMode = generationMode_->currentIndex() == 1
            ? quesail::GenerationSizeMode::Capacity : quesail::GenerationSizeMode::Rows;
        t.generation.seed = generationSeed_->text().toULongLong();
    }
    return t;}
void TableTaskDialog::updatePreview() {
    bool valid=metadataReady_;auto t=task();if((t.action==A::GenerateData || t.action==A::BuildBI) && metadataTable_!=t.node.object)valid=false;
    if (rules_) {
        bool seedValid = false;
        generationSeed_->text().toULongLong(&seedValid);
        const bool canConfigure = valid && !running_ && !loading_ && !succeeded_;
        const bool ready = canConfigure && seedValid && !generationSize_->text().trimmed().isEmpty();
        configurationRow_->setEnabled(canConfigure);
        saveConfiguration_->setEnabled(ready && !configurationStorePath_.isEmpty());
        exportConfiguration_->setEnabled(ready);
        estimate_->setEnabled(ready && !succeeded_);
        buttons_->button(QDialogButtonBox::Ok)->setEnabled(succeeded_ ||
                                                            (ready && !profile_.readOnly && !profile_.http.enabled));
        return;
    }
    const bool needsNameConfirm = dangerous(t.action) && (t.action != A::Drop || requireNameConfirm_);
    try{auto sql=quesail::tableTaskSql(profile_,t);preview_->setSourceSql(sql.isEmpty()?fileAction(t.action)?quesail::trText(QStringLiteral("-- 根据所选表的字段及原始结构处理文件。")):t.action==A::GenerateData?quesail::trText(QStringLiteral("-- 按上方字段规则生成并在独立事务中提交。")):t.action==A::ReverseModel?quesail::trText(QStringLiteral("-- 读取真实字段、索引与外键，生成只读模型。")):quesail::trText(QStringLiteral("-- 读取原始表定义后在独立连接中复制。")):sql+";");if(fileAction(t.action) && t.path.isEmpty())valid=false;if(needsNameConfirm && confirmation_->text()!=t.node.object)valid=false;}
    catch(const std::exception& e){preview_->setSourceSql(QStringLiteral("-- ")+quesail::trText(QString::fromUtf8(e.what())));valid=false;}
    buttons_->button(QDialogButtonBox::Ok)->setEnabled(valid && !running_ && !loading_);
}
void TableTaskDialog::addGenerationConfigurationControls(QFormLayout& form) {
    configurationRow_ = new QWidget(fields_);
    auto* layout = new QHBoxLayout(configurationRow_);
    quesail::ui::compactToolbarRow(layout, 0, 0, 0);
    const auto add = [&](const QString& label, const char* id, void (TableTaskDialog::*action)()) {
        auto* button = new quesail::ui::PushButton(label, configurationRow_);
        button->setObjectName(id);
        layout->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, button, action] {
            button->setFocus();
            QApplication::sendPostedEvents();
            try {
                (this->*action)();
            } catch (const std::exception& e) {
                message_->setText(QString::fromUtf8(e.what()));
            }
        });
        return button;
    };
    auto* select = add("选择配置", "selectGenerationConfiguration", &TableTaskDialog::selectGenerationConfiguration);
    select->setEnabled(!configurationStorePath_.isEmpty());
    saveConfiguration_ = add("保存配置", "saveGenerationConfiguration", &TableTaskDialog::saveGenerationConfiguration);
    add("导入配置", "importGenerationConfiguration", &TableTaskDialog::importGenerationConfiguration);
    exportConfiguration_ = add("导出配置", "exportGenerationConfiguration", &TableTaskDialog::exportGenerationConfiguration);
    layout->addStretch();
    form.addRow("生成配置", configurationRow_);
}
quesail::GenerationConfiguration TableTaskDialog::generationConfiguration() const {
    bool seedValid = false;
    const auto seed = generationSeed_->text().toULongLong(&seedValid);
    if (!seedValid) throw std::runtime_error("请输入有效的随机种子");
    const auto mode = generationMode_->currentIndex() == 1 ? quesail::GenerationSizeMode::Capacity
                                                           : quesail::GenerationSizeMode::Rows;
    return {{mode, generationSize_->text(), seed, false}, rules_->rules(true)};
}
void TableTaskDialog::applyGenerationConfiguration(const quesail::GenerationConfiguration& config) {
    const auto matched = rules_->applyConfiguration(config.rules);
    const bool capacity = config.request.sizeMode == quesail::GenerationSizeMode::Capacity;
    {
        const QSignalBlocker mode(generationMode_), size(generationSize_), seed(generationSeed_);
        generationMode_->setCurrentIndex(capacity ? 1 : 0);
        generationSize_->setPlaceholderText(capacity ? "例如 20 GB、1.5 TiB" : "例如 100,000,000,000,000");
        generationSize_->setText(config.request.size);
        generationSeed_->setText(QString::number(config.request.seed));
    }
    result_->hide();
    auto status = quesail::trText(QString("已应用生成配置 · %1 条字段规则")).arg(matched);
    const auto skipped = config.rules.size() - matched;
    if (skipped) status += quesail::trText(QString(" · %1 条与当前表不匹配，已跳过")).arg(skipped);
    message_->setText(status);
    updatePreview();
}
void TableTaskDialog::saveGenerationConfiguration() {
    const auto config = generationConfiguration();
    bool ok = false;
    const auto name = QInputDialog::getText(this, "保存数据生成配置", "配置名称", QLineEdit::Normal,
                                           {}, &ok).trimmed();
    if (!ok) return;
    quesail::LocalStore store(configurationStorePath_);
    if (!quesail::saveGenerationConfiguration(store, name, config)) {
        if (quesail::ui::MessageDialog::question(this, "覆盖配置", "已存在同名配置，是否覆盖？",
                                  QMessageBox::Yes | QMessageBox::Cancel,
                                  QMessageBox::Cancel) != QMessageBox::Yes) return;
        quesail::saveGenerationConfiguration(store, name, config, true);
    }
    message_->setText(quesail::trText(QStringLiteral("已保存生成配置 · %1")).arg(name));
}
void TableTaskDialog::selectGenerationConfiguration() {
    const quesail::LocalStore store(configurationStorePath_);
    const auto entries = quesail::generationConfigurations(store);
    if (entries.isEmpty()) { message_->setText("还没有已保存的数据生成配置。"); return; }
    bool ok = false;
    const auto name = QInputDialog::getItem(this, "选择数据生成配置", "已保存的配置",
                                           entries.keys(), 0, false, &ok);
    if (ok) applyGenerationConfiguration(quesail::generationConfigurationFromJson(entries.value(name).toObject()));
}
void TableTaskDialog::importGenerationConfiguration() {
    const auto path = QFileDialog::getOpenFileName(
        this, "导入数据生成配置", quesail::ui::defaultOpenDirectory(this), "数据生成配置 (*.json)");
    if (!path.isEmpty()) applyGenerationConfiguration(quesail::importGenerationConfiguration(path));
}
void TableTaskDialog::exportGenerationConfiguration() {
    const auto config = generationConfiguration();
    const auto context = quesail::ui::exportContext(profile_, original_.node.database, original_.node.schema);
    const auto path = quesail::ui::chooseExportFile(this, "导出数据生成配置", context,
                                                  quesail::trText(QStringLiteral("数据生成配置-%1")).arg(table_->currentText()),
                                                  "数据生成配置 (*.json)");
    if (path.isEmpty()) return;
    quesail::exportGenerationConfiguration(path, config);
    message_->setText("已导出数据生成配置");
}
void TableTaskDialog::loadTableMetadata() {
    if(running_ || loading_ || service_.busy() || table_->currentText().isEmpty())return;
    metadataId_=QUuid::createUuid().toString();auto current=task();metadataTable_=current.node.object;
    if(service_.tableDefinition(profile_,current.node,metadataId_)){loading_=true;metadataReady_=false;table_->setEnabled(false);message_->setText("正在读取字段…");updatePreview();}
}
void TableTaskDialog::showProgress(const quesail::TaskInfo& info) {
    using quesail::TaskState;
    if (!taskProgress_) return;
    taskProgress_->show();
    const auto& progress = info.progress;
    taskProgress_->setRange(0, progress.total > 0 ? 100 : 0);
    if (progress.total > 0)
        taskProgress_->setValue(int(std::clamp(100.0 * double(progress.done) / double(progress.total), 0.0, 100.0)));
    if (info.state == TaskState::Queued) message_->setText("排队中，等待后台执行。");
    else if (info.state == TaskState::Cancelling) {
        message_->setText("正在取消并核对写入结果…");
        if (stop_) stop_->setEnabled(false);
    } else {
        auto message = progress.phase.isEmpty() ? QString("正在后台执行…") : progress.phase;
        if (progress.total > 0 && progress.unit == quesail::TaskUnit::Rows)
            message += quesail::trText(QString(" · %1 / %2 行")).arg(QLocale().toString(progress.done), QLocale().toString(progress.total));
        message_->setText(message);
    }
}
void TableTaskDialog::applyDropCascadeMode(bool cascade) {
    original_.cascade = cascade;
    if (dropNoteLabel_) {
        const bool fkOnly = quesail::usesOracleSql(profile_.driver) ||
                            profile_.driver == quesail::DatabaseKind::SQLServer ||
                            profile_.driver == quesail::DatabaseKind::YashanDb ||
                            profile_.driver == quesail::DatabaseKind::Exasol;
        dropNoteLabel_->setText(quesail::trText(cascade
            ? (fkOnly ? QStringLiteral("将删除表、数据及引用这张表的外键约束。")
                      : QStringLiteral("将删除表和数据。数据库也会删除依赖视图、外键等依赖对象，范围可能跨 Schema。"))
            : QStringLiteral("将删除表及其中的数据。数据库会按普通删除规则检查依赖。")));
    }
    if (dropImpact_) dropImpact_->setCascade(cascade);
    buttons_->button(QDialogButtonBox::Ok)->setText(
        quesail::trText(cascade ? QStringLiteral("级联删除") : QStringLiteral("执行")));
    if (cascade) {
        if (dropCascadeHint_) dropCascadeHint_->hide();
        if (dropCascadePrompt_) dropCascadePrompt_->hide();
    }
    updatePreview();
}
void TableTaskDialog::finishRequest(const quesail::TableTaskResult& outcome) {
    if (taskProgress_) taskProgress_->hide();
    if (stop_) stop_->hide();
    auto* grid = findChild<QTableView*>("generationRules");
    if (grid) grid->setEnabled(true);
    running_ = false;
    outcome_ = outcome;
    fields_->setEnabled(true);
    if (dropCascade_) dropCascade_->setEnabled(true);
    if (switchToCascadeBtn_) switchToCascadeBtn_->setEnabled(true);
    buttons_->button(QDialogButtonBox::Cancel)->setEnabled(true);
    buttons_->button(QDialogButtonBox::Cancel)->setText("关闭");
    if (!outcome.result.columns.isEmpty()) {
        model_->setResult(outcome.result);
        result_->show();
        fitResultColumns();
    }
    const bool estimated = std::exchange(estimating_, false);
    if (!outcome.error.isEmpty()) {
        setMessage(outcome.error + (outcome.rolledBack ? "\n本批修改已回滚。" : "") +
            (outcome.partial ? "\n数据库可能已发生部分变更，请刷新核对。" : "") +
            (outcome.commitUnknown ? "\n提交结果未确认，请核对数据库后再操作。" : ""));
        if (dropCascadePrompt_ && original_.action == A::Drop && !original_.cascade &&
            quesail::isDependencyBlockingDropError(profile_.driver, outcome.error)) {
            dropCascadePrompt_->show();
        }
        if (tasks_ && !isVisible()) { QDialog::reject(); return; }
        updatePreview();
        if ((!tasks_ || estimated) && original_.action != A::Drop) quesail::ui::MessageDialog::warning(this, "操作失败", message_->text());
        return;
    }
    setMessage(outcome.report);
    if (estimated) { updatePreview(); return; }
    succeeded_ = outcome.applied;
    if (estimate_) estimate_->setEnabled(false);
    if (grid) grid->setEnabled(false);
    fields_->setEnabled(false);
    buttons_->button(QDialogButtonBox::Ok)->setText("完成");
    buttons_->button(QDialogButtonBox::Ok)->setEnabled(true);
    if ((tasks_ && !isVisible()) || original_.action == A::Rename || original_.action == A::Drop ||
        original_.action == A::CopyData || original_.action == A::CopyStructure ||
        original_.action == A::ReverseModel || original_.action == A::BuildBI)
        QDialog::accept();
}
void TableTaskDialog::updateRuleHelp() {
    if (!rules_) return;
    const auto* grid = findChild<QTableView*>("generationRules");
    const auto row = grid->currentIndex().row();
    const auto kind = row < 0 ? QString{} : rules_->index(row, 2).data(Qt::EditRole).toString();
    if (kind == "number")
        ruleHelp_->setText("数值范围示例 18..80。区间权重示例 18..35@70;36..59@25;60..80@5。分布形状应用于各区间内部。");
    else if (kind == "temporal")
        ruleHelp_->setText("输入日期范围或 ISO 时间。按小时分布时使用整日范围，可填 0..5@80;6..23@20。时间按 UTC 生成。");
    else if (kind == "choice")
        ruleHelp_->setText("候选项用分号分隔，例如 A@70;B@30。省略 @权重时，该项权重为 1。");
    else if (kind == "enum")
        ruleHelp_->setText("从当前表定义的枚举候选值中等概率抽取，无需填写规则参数。");
    else if (kind == "regex")
        ruleHelp_->setText("正则会生成全匹配文本，例如 [A-Z]{2}-[0-9]{4}。支持字符组、分支、分组和重复。");
    else if (kind == "foreign")
        ruleHelp_->setText("最多读取 4,096 组已有父键。复合外键的各列应一起采用此规则。");
    else if (kind == "sequence")
        ruleHelp_->setText("输入起始整数，或输入 auto 从目标表当前最大值加 1 开始。");
    else
        ruleHelp_->setText("选择字段查看规则说明。单次最多写入 1,000,000 行，更大规模可预览估算。");
}
void TableTaskDialog::accept() {
    if (succeeded_) { QDialog::accept(); return; }
    startTask(false);
}
void TableTaskDialog::startTask(bool isPreview) {
    if (running_ || loading_) return;
    if (isPreview ? (!estimate_ || !estimate_->isEnabled()) : !buttons_->button(QDialogButtonBox::Ok)->isEnabled()) return;
    const bool needsNameConfirm = dangerous(original_.action) && (original_.action != A::Drop || requireNameConfirm_);
    if (needsNameConfirm && confirmation_->text() != task().node.object) return;
    if (dropImpact_) dropImpact_->cancel();
    // Moving focus commits an in-place editor before snapshotting the rules.
    (isPreview ? static_cast<QPushButton*>(estimate_) : buttons_->button(QDialogButtonBox::Ok))->setFocus();
    QApplication::sendPostedEvents();
    auto request = task();
    request.generation.preview = isPreview;
    if (tasks_ && !isPreview) {
        const bool fileOutput = fileAction(request.action) && request.action != A::ImportCsv;
        if (fileAction(request.action)) request.path = QFileInfo(request.path).absoluteFilePath();
        QStringList scope{profile_.name, request.node.database, request.node.schema, request.node.object};
        scope.removeAll(QString{});
        if (!request.path.isEmpty()) scope << request.path;
        const auto resource = profile_.driver == quesail::DatabaseKind::SQLite
            ? QFileInfo(profile_.database).canonicalFilePath() : profile_.id + "/" + profile_.database;
        QString rejection;
        quesail::TaskSpec spec{quesail::tableActionName(request.action) + " · " + request.node.object,
                               scope.join(" / "), resource, fileOutput ? request.path : QString{}};
        spec.originKind = QString::fromLatin1(quesail::ui::kOriginTableTask);
        spec.originPayloadJson = quesail::ui::serializeOriginPayload(
            quesail::ui::tableTaskSnapshotToJson(profile_.id, request));
        requestId_ = tasks_->submit(std::move(spec),
            [profile = profile_, request, fileOutput](const quesail::TaskContext& context) {
                auto outcome = quesail::runTableTask(profile, request, context.cancel, {}, context.report);
                quesail::TaskResult result;
                result.detail = outcome.report;
                result.error = outcome.error;
                if (outcome.rolledBack) result.detail += "\n本批修改已回滚。";
                if (outcome.partial) result.detail += "\n可能发生了部分变更，请刷新核对。";
                if (outcome.commitUnknown) result.detail += "\n提交结果未确认，请核对数据库。";
                result.cancelled = outcome.cancelled && !outcome.commitUnknown && !outcome.partial;
                if (fileOutput && outcome.applied) result.artifacts << request.path;
                result.payload = QVariant::fromValue(std::move(outcome));
                return result;
            }, &rejection);
        if (requestId_.isEmpty()) { setMessage(rejection); return; }
        backgroundRequest_ = request;
        emit backgroundStarted(requestId_);
    } else {
        requestId_ = QUuid::createUuid().toString();
        if (!service_.tableTask(profile_, request, requestId_)) {
            setMessage("数据库正在处理其他操作。");
            return;
        }
    }
    estimating_ = isPreview;
    running_ = true;
    if (dropCascadePrompt_) dropCascadePrompt_->hide();
    if (dropCascade_) dropCascade_->setEnabled(false);
    if (switchToCascadeBtn_) switchToCascadeBtn_->setEnabled(false);
    if (auto* grid = findChild<QTableView*>("generationRules")) grid->setEnabled(false);
    fields_->setEnabled(false);
    buttons_->button(QDialogButtonBox::Cancel)->setEnabled(true);
    buttons_->button(QDialogButtonBox::Cancel)->setText(backgroundRequest_ ? "转到后台" : "停止");
    if (backgroundRequest_) {
        stop_->show();
        stop_->setEnabled(true);
        if (const auto* info = tasks_->info(requestId_)) showProgress(*info);
    } else setMessage(isPreview ? "正在生成样本并估算容量…" : "正在执行，请稍候…");
    updatePreview();
}
void TableTaskDialog::reject() {
    if (accountCancel_) accountCancel_->store(true);
    if (dropImpact_) dropImpact_->cancel();
    if (running_) {
        if (backgroundRequest_) { hide(); return; }
        service_.cancel();
        buttons_->button(QDialogButtonBox::Cancel)->setEnabled(false);
        setMessage(estimating_ ? "正在停止估算…" : "正在停止并核对事务结果…");
        return;
    }
    if (loading_) service_.cancel();
    Dialog::reject();
}
