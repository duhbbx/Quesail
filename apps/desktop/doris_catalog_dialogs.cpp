// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_catalog_dialogs.hpp"

#include "database_job.hpp"
#include "editor.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/node_action_policy.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QTableWidget>
#include <QVBoxLayout>
#include <stdexcept>

using namespace quesail;
using namespace quesail::ui;

namespace {

void setDialogStatus(QLabel *label, const QString &text, bool isError) {
    if (!label)
        return;
    label->setText(text);
    const auto c = quesail::activeThemeSpec().colors;
    label->setProperty("statusTone", isError ? QStringLiteral("danger") : QStringLiteral("muted"));
    QPalette pal = label->palette();
    pal.setColor(QPalette::WindowText, isError ? QColor(c.danger) : QColor(c.textMuted));
    label->setPalette(pal);
}

QString executeOlapDdl(const ConnectionProfile &profile, const QString &sql) {
    const auto db = connectDatabase(profile);
    const auto res = db->execute(sql, {16, 65536, 4096}, cancellation());
    if (res.cancelled)
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已取消")).toStdString());
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    return {};
}

} // namespace

QString olapCatalogActionLabel(NodeAction action,
                               const CatalogNode &node,
                               const ConnectionProfile *profile) {
    const QString kind = node.kind;
    if (kind == QLatin1String("externalCatalogs") && action == NodeAction::NewSource)
        return quesail::trText(QStringLiteral("新建 Catalog"));
    if (kind == QLatin1String("externalCatalog")) {
        if (action == NodeAction::OpenDatabase) {
            const QString cat = olapCatalogName(node);
            const QString activeCat = profile ? parseOlapCatalogDatabase(profile->database).catalog : QString{};
            const bool isDefault = !activeCat.isEmpty() && cat.compare(activeCat, Qt::CaseInsensitive) == 0;
            return isDefault ? quesail::trText(QStringLiteral("切回内置 Catalog"))
                             : quesail::trText(QStringLiteral("设为默认 Catalog"));
        }
        if (action == NodeAction::NewDatabase)
            return quesail::trText(QStringLiteral("新建数据库"));
        if (action == NodeAction::DropNamespace)
            return quesail::trText(QStringLiteral("删除 Catalog"));
    }
    if (kind == QLatin1String("externalCatalogDb") && action == NodeAction::DropNamespace)
        return quesail::trText(QStringLiteral("删除数据库"));
    return {};
}

DorisCreateCatalogDialog::DorisCreateCatalogDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent), profile_(profile) {
    setObjectName(QStringLiteral("dorisCreateCatalogDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("新建外部 Catalog")));
    resize(720, 620);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setSpacing(8);

    nameEdit_ = new TextInput(this);
    nameEdit_->setObjectName(QStringLiteral("dorisCatalogNameEdit"));
    nameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如 iceberg_prod 或 hive_dw")));
    form->addRow(quesail::trText(QStringLiteral("Catalog 名称")), nameEdit_);

    typeSelect_ = new Select(this);
    typeSelect_->setObjectName(QStringLiteral("dorisCatalogTypeSelect"));
    typeSelect_->addItem(QStringLiteral("Iceberg"), QStringLiteral("iceberg"));
    typeSelect_->addItem(QStringLiteral("Hive (HMS)"), QStringLiteral("hms"));
    typeSelect_->addItem(QStringLiteral("JDBC"), QStringLiteral("jdbc"));
    typeSelect_->addItem(QStringLiteral("Paimon"), QStringLiteral("paimon"));
    typeSelect_->addItem(QStringLiteral("MaxCompute"), QStringLiteral("maxcompute"));
    typeSelect_->addItem(quesail::trText(QStringLiteral("自定义")), QStringLiteral("custom"));
    form->addRow(quesail::trText(QStringLiteral("Catalog 类型")), typeSelect_);

    commentEdit_ = new TextInput(this);
    commentEdit_->setObjectName(QStringLiteral("dorisCatalogCommentEdit"));
    commentEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选备注")));
    form->addRow(quesail::trText(QStringLiteral("备注")), commentEdit_);

    ifNotExistsCheck_ = new CheckBox(quesail::trText(QStringLiteral("包含 IF NOT EXISTS")), this);
    ifNotExistsCheck_->setChecked(true);
    form->addRow(QString{}, ifNotExistsCheck_);
    root->addLayout(form);

    auto *propsHeader = new QHBoxLayout;
    propsHeader->addWidget(new QLabel(quesail::trText(QStringLiteral("Catalog 属性（PROPERTIES）")), this));
    propsHeader->addStretch(1);
    auto *addPropBtn = new Button(quesail::trText(QStringLiteral("添加属性")),
                                  QStringLiteral("dorisAddCatalogPropBtn"), QuickActionIcon::Add, this);
    auto *delPropBtn = new Button(quesail::trText(QStringLiteral("删除属性")),
                                  QStringLiteral("dorisRemoveCatalogPropBtn"), QuickActionIcon::Remove, this);
    propsHeader->addWidget(addPropBtn);
    propsHeader->addWidget(delPropBtn);
    root->addLayout(propsHeader);

    propsTable_ = new QTableWidget(0, 2, this);
    propsTable_->setObjectName(QStringLiteral("dorisCatalogPropsTable"));
    propsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("属性键")),
        quesail::trText(QStringLiteral("属性值")),
    });
    propsTable_->verticalHeader()->setVisible(false);
    propsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    propsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    propsTable_->horizontalHeader()->setStretchLastSection(true);
    propsTable_->setMinimumHeight(180);
    root->addWidget(propsTable_, 1);

    root->addWidget(new QLabel(quesail::trText(QStringLiteral("SQL 预览")), this));
    sqlPreview_ = new SqlReadOnlyView(this);
    sqlPreview_->setObjectName(QStringLiteral("dorisCatalogSqlPreview"));
    sqlPreview_->setDatabaseKind(profile_.driver);
    sqlPreview_->setFormattingEnabled(false);
    sqlPreview_->setMinimumHeight(140);
    root->addWidget(sqlPreview_->withActions(true));

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("dorisCatalogStatusLabel"));
    statusLabel_->setWordWrap(true);
    statusLabel_->setTextFormat(Qt::PlainText);
    root->addWidget(statusLabel_);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    cancelBtn_ = new Button(quesail::trText(QStringLiteral("取消")), QStringLiteral("dorisCatalogCancelBtn"), this);
    createBtn_ = new Button(quesail::trText(QStringLiteral("创建")), QStringLiteral("dorisCatalogCreateBtn"), this);
    createBtn_->setProperty("primary", true);
    footer->addWidget(cancelBtn_);
    footer->addWidget(createBtn_);
    root->addLayout(footer);

    connect(typeSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        applyPreset(typeSelect_->currentData().toString());
    });
    connect(nameEdit_, &QLineEdit::textChanged, this, [this] { refreshPreview(); });
    connect(commentEdit_, &QLineEdit::textChanged, this, [this] { refreshPreview(); });
    connect(ifNotExistsCheck_, &QCheckBox::toggled, this, [this] { refreshPreview(); });
    connect(addPropBtn, &QToolButton::clicked, this, [this] {
        addPropertyRow();
        refreshPreview();
    });
    connect(delPropBtn, &QToolButton::clicked, this, [this] {
        removeSelectedPropertyRow();
        refreshPreview();
    });
    connect(propsTable_, &QTableWidget::itemChanged, this, [this] {
        if (!updatingProps_)
            refreshPreview();
    });
    connect(cancelBtn_, &QToolButton::clicked, this, &QDialog::reject);
    connect(createBtn_, &QToolButton::clicked, this, [this] { submit(); });

    applyPreset(typeSelect_->currentData().toString());
    applyTheme(this);
    refreshPreview();
}

void DorisCreateCatalogDialog::applyPreset(const QString &presetKey) {
    updatingProps_ = true;
    propsTable_->setRowCount(0);
    const auto props = olapCatalogPresetProperties(presetKey);
    for (int i = 0; i < int(props.size()); ++i)
        addPropertyRow(props.at(i).first, props.at(i).second);
    updatingProps_ = false;
    refreshPreview();
}

void DorisCreateCatalogDialog::addPropertyRow(const QString &key, const QString &value) {
    const int row = propsTable_->rowCount();
    propsTable_->insertRow(row);
    propsTable_->setItem(row, 0, new QTableWidgetItem(key));
    propsTable_->setItem(row, 1, new QTableWidgetItem(value));
}

void DorisCreateCatalogDialog::removeSelectedPropertyRow() {
    const int row = propsTable_->currentRow();
    if (row >= 0 && row < propsTable_->rowCount())
        propsTable_->removeRow(row);
}

OlapCreateCatalogSpec DorisCreateCatalogDialog::currentSpec() const {
    OlapCreateCatalogSpec spec;
    spec.name = nameEdit_->text().trimmed();
    spec.comment = commentEdit_->text();
    spec.ifNotExists = ifNotExistsCheck_->isChecked();
    for (int r = 0; r < propsTable_->rowCount(); ++r) {
        const auto *kItem = propsTable_->item(r, 0);
        const auto *vItem = propsTable_->item(r, 1);
        const QString k = kItem ? kItem->text().trimmed() : QString{};
        const QString v = vItem ? vItem->text() : QString{};
        if (k.isEmpty())
            continue;
        if (k.compare(QLatin1String("type"), Qt::CaseInsensitive) == 0)
            spec.catalogType = v.trimmed();
        spec.properties.append(qMakePair(k, v));
    }
    return spec;
}

void DorisCreateCatalogDialog::refreshPreview() {
    const auto spec = currentSpec();
    const QStringList errors = validateOlapCreateCatalogSpec(spec);
    if (!errors.isEmpty()) {
        generatedSql_.clear();
        QStringList lines;
        for (int i = 0; i < int(errors.size()); ++i)
            lines << QStringLiteral("-- ") + errors.at(i);
        sqlPreview_->setSourceSql(lines.join(QLatin1Char('\n')));
        setDialogStatus(statusLabel_, errors.first(), true);
        createBtn_->setEnabled(false);
        return;
    }
    generatedSql_ = buildOlapCreateCatalogSql(profile_.driver, spec);
    sqlPreview_->setSourceSql(generatedSql_);
    setDialogStatus(statusLabel_, quesail::trText(QStringLiteral("SQL 校验通过，可创建 Catalog")), false);
    createBtn_->setEnabled(!busy_ && !profile_.readOnly);
}

void DorisCreateCatalogDialog::submit() {
    if (busy_ || generatedSql_.isEmpty() || profile_.readOnly)
        return;
    busy_ = true;
    createBtn_->setEnabled(false);
    cancelBtn_->setEnabled(false);
    setDialogStatus(statusLabel_, quesail::trText(QStringLiteral("正在创建 Catalog")), false);

    const QString sql = generatedSql_;
    const QString catName = nameEdit_->text().trimmed();
    ConnectionProfile target = profile_;
    target.database.clear();
    QPointer<DorisCreateCatalogDialog> self(this);
    runDatabaseJob(
        this,
        [target, sql] { return executeOlapDdl(target, sql); },
        [self, catName](std::optional<QString> ok, const QString &err) {
            if (!self)
                return;
            self->busy_ = false;
            self->cancelBtn_->setEnabled(true);
            if (!ok || !err.isEmpty()) {
                setDialogStatus(self->statusLabel_, err.isEmpty() ? quesail::trText(QStringLiteral("创建失败")) : err, true);
                self->createBtn_->setEnabled(true);
                return;
            }
            self->createdCatalogName_ = catName;
            self->accept();
        });
}

DorisExternalDatabaseDialog::DorisExternalDatabaseDialog(const ConnectionProfile &profile,
                                                         const QString &catalogName,
                                                         QWidget *parent)
    : Dialog(parent), profile_(profile), catalogName_(catalogName.trimmed()) {
    setObjectName(QStringLiteral("dorisExternalDatabaseDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("新建外部数据库")));
    resize(560, 360);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setSpacing(8);
    auto *catLabel = new QLabel(catalogName_, this);
    catLabel->setProperty("i18nSkip", true);
    form->addRow(quesail::trText(QStringLiteral("所属 Catalog")), catLabel);

    databaseEdit_ = new TextInput(this);
    databaseEdit_->setObjectName(QStringLiteral("dorisExternalDbNameEdit"));
    databaseEdit_->setPlaceholderText(quesail::trText(QStringLiteral("请输入数据库名称")));
    form->addRow(quesail::trText(QStringLiteral("数据库名称")), databaseEdit_);

    ifNotExistsCheck_ = new CheckBox(quesail::trText(QStringLiteral("包含 IF NOT EXISTS")), this);
    ifNotExistsCheck_->setChecked(true);
    form->addRow(QString{}, ifNotExistsCheck_);
    root->addLayout(form);

    root->addWidget(new QLabel(quesail::trText(QStringLiteral("SQL 预览")), this));
    sqlPreview_ = new SqlReadOnlyView(this);
    sqlPreview_->setObjectName(QStringLiteral("dorisExternalDbSqlPreview"));
    sqlPreview_->setDatabaseKind(profile_.driver);
    sqlPreview_->setFormattingEnabled(false);
    sqlPreview_->setMinimumHeight(100);
    root->addWidget(sqlPreview_->withActions(true), 1);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("dorisExternalDbStatusLabel"));
    statusLabel_->setWordWrap(true);
    statusLabel_->setTextFormat(Qt::PlainText);
    root->addWidget(statusLabel_);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    cancelBtn_ = new Button(quesail::trText(QStringLiteral("取消")), QStringLiteral("dorisExternalDbCancelBtn"), this);
    createBtn_ = new Button(quesail::trText(QStringLiteral("创建")), QStringLiteral("dorisExternalDbCreateBtn"), this);
    createBtn_->setProperty("primary", true);
    footer->addWidget(cancelBtn_);
    footer->addWidget(createBtn_);
    root->addLayout(footer);

    connect(databaseEdit_, &QLineEdit::textChanged, this, [this] { refreshPreview(); });
    connect(ifNotExistsCheck_, &QCheckBox::toggled, this, [this] { refreshPreview(); });
    connect(cancelBtn_, &QToolButton::clicked, this, &QDialog::reject);
    connect(createBtn_, &QToolButton::clicked, this, [this] { submit(); });

    applyTheme(this);
    refreshPreview();
}

void DorisExternalDatabaseDialog::refreshPreview() {
    const QString dbName = databaseEdit_->text().trimmed();
    if (dbName.isEmpty()) {
        generatedSql_.clear();
        sqlPreview_->setSourceSql(quesail::trText(QStringLiteral("-- 请输入数据库名称")));
        setDialogStatus(statusLabel_, quesail::trText(QStringLiteral("请输入数据库名称")), false);
        createBtn_->setEnabled(false);
        return;
    }
    try {
        generatedSql_ = buildOlapCreateDatabaseSql(profile_.driver, catalogName_, dbName,
                                                   ifNotExistsCheck_->isChecked());
        sqlPreview_->setSourceSql(generatedSql_);
        setDialogStatus(statusLabel_, quesail::trText(QStringLiteral("SQL 校验通过，可创建数据库")), false);
        createBtn_->setEnabled(!busy_ && !profile_.readOnly);
    } catch (const std::exception &ex) {
        generatedSql_.clear();
        const QString msg = QString::fromUtf8(ex.what());
        sqlPreview_->setSourceSql(QStringLiteral("-- ") + msg);
        setDialogStatus(statusLabel_, msg, true);
        createBtn_->setEnabled(false);
    }
}

void DorisExternalDatabaseDialog::submit() {
    if (busy_ || generatedSql_.isEmpty() || profile_.readOnly)
        return;
    busy_ = true;
    createBtn_->setEnabled(false);
    cancelBtn_->setEnabled(false);
    setDialogStatus(statusLabel_, quesail::trText(QStringLiteral("正在创建数据库")), false);

    const QString sql = generatedSql_;
    const QString dbName = databaseEdit_->text().trimmed();
    ConnectionProfile target = profile_;
    target.database.clear();
    QPointer<DorisExternalDatabaseDialog> self(this);
    runDatabaseJob(
        this,
        [target, sql] { return executeOlapDdl(target, sql); },
        [self, dbName](std::optional<QString> ok, const QString &err) {
            if (!self)
                return;
            self->busy_ = false;
            self->cancelBtn_->setEnabled(true);
            if (!ok || !err.isEmpty()) {
                setDialogStatus(self->statusLabel_, err.isEmpty() ? quesail::trText(QStringLiteral("创建失败")) : err, true);
                self->createBtn_->setEnabled(true);
                return;
            }
            self->createdDatabaseName_ = dbName;
            self->accept();
        });
}
