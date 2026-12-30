// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "unity_catalog_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kMaxDisplayRows = 5000;
constexpr int kRoleIndex = Qt::UserRole + 1;

QFont makeMonospaceFont(const QFont &base) {
    QFont mono = adjustedFont(base, 0.0, 10.0);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    return mono;
}

void configureReadOnlyTable(QTableWidget *table) {
    table->setProperty("i18nSkip", true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
}

QTableWidgetItem *makeTextCell(const QString &text, int rowIndex = -1) {
    auto *item = new QTableWidgetItem(text);
    if (rowIndex >= 0)
        item->setData(kRoleIndex, rowIndex);
    return item;
}

QString formatTableDetail(const quesail::ConnectionProfile &profile, const quesail::UcTable &t) {
    QStringList lines;
    lines.append(QStringLiteral("-- %1").arg(t.fullName.isEmpty() ? t.name : t.fullName));
    if (!t.tableType.isEmpty())
        lines.append(quesail::trText(QStringLiteral("-- 类型: %1")).arg(t.tableType));
    if (!t.dataSourceFormat.isEmpty())
        lines.append(quesail::trText(QStringLiteral("-- 格式: %1")).arg(t.dataSourceFormat));
    if (!t.owner.isEmpty())
        lines.append(quesail::trText(QStringLiteral("-- 所有者: %1")).arg(t.owner));
    if (!t.storageLocation.isEmpty())
        lines.append(quesail::trText(QStringLiteral("-- 存储路径: %1")).arg(t.storageLocation));
    if (!t.comment.isEmpty())
        lines.append(quesail::trText(QStringLiteral("-- 说明: %1")).arg(t.comment));

    if (!t.columns.isEmpty()) {
        lines.append(QString());
        lines.append(quesail::trText(QStringLiteral("-- 列定义 (%1)")).arg(int(t.columns.size())));
        for (int i = 0; i < int(t.columns.size()); ++i) {
            const quesail::UcColumn &col = t.columns.at(i);
            QString colLine = QStringLiteral("--   %1 %2 %3")
                                  .arg(col.name,
                                       col.typeText.isEmpty() ? col.typeName : col.typeText,
                                       col.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
            if (!col.comment.isEmpty())
                colLine += QStringLiteral("  /* %1 */").arg(col.comment);
            lines.append(colLine);
        }
    }

    lines.append(QString());
    lines.append(QStringLiteral("-- DuckDB SQL"));
    lines.append(quesail::buildUcDuckDbSnippet(profile, t));
    lines.append(QString());
    lines.append(QStringLiteral("-- Spark SQL"));
    lines.append(quesail::buildUcSparkSqlSnippet(t));
    return lines.join(QLatin1Char('\n'));
}

QString formatVolumeDetail(const quesail::UcVolume &v) {
    QStringList lines;
    lines.append(v.fullName.isEmpty() ? v.name : v.fullName);
    if (!v.volumeType.isEmpty())
        lines.append(quesail::trText(QStringLiteral("类型: %1")).arg(v.volumeType));
    if (!v.owner.isEmpty())
        lines.append(quesail::trText(QStringLiteral("所有者: %1")).arg(v.owner));
    if (!v.storageLocation.isEmpty())
        lines.append(quesail::trText(QStringLiteral("存储路径: %1")).arg(v.storageLocation));
    if (!v.comment.isEmpty())
        lines.append(quesail::trText(QStringLiteral("说明: %1")).arg(v.comment));
    return lines.join(QLatin1Char('\n'));
}

QString formatFunctionDetail(const quesail::UcFunction &f) {
    QStringList lines;
    lines.append(f.fullName.isEmpty() ? f.name : f.fullName);
    if (!f.inputParamsSummary.isEmpty())
        lines.append(quesail::trText(QStringLiteral("参数: %1")).arg(f.inputParamsSummary));
    const QString retType = !f.fullDataType.isEmpty() ? f.fullDataType : f.dataType;
    if (!retType.isEmpty())
        lines.append(quesail::trText(QStringLiteral("返回类型: %1")).arg(retType));
    if (!f.routineBody.isEmpty())
        lines.append(quesail::trText(QStringLiteral("语言/体: %1")).arg(f.routineBody));
    if (!f.parameterStyle.isEmpty())
        lines.append(quesail::trText(QStringLiteral("参数风格: %1")).arg(f.parameterStyle));
    if (!f.owner.isEmpty())
        lines.append(quesail::trText(QStringLiteral("所有者: %1")).arg(f.owner));
    if (!f.comment.isEmpty())
        lines.append(quesail::trText(QStringLiteral("说明: %1")).arg(f.comment));
    if (!f.routineDefinition.isEmpty()) {
        lines.append(QString());
        lines.append(f.routineDefinition);
    }
    return lines.join(QLatin1Char('\n'));
}

struct SchemaObjectsResult {
    QVector<quesail::UcTable> tables;
    QVector<quesail::UcVolume> volumes;
    QVector<quesail::UcFunction> functions;
    QString tablesErr;
    QString volumesErr;
    QString functionsErr;
};

} // namespace

UnityCatalogPane::UnityCatalogPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    applyThemeStyles();
    bindThemeRefresh(this, [this]() { applyThemeStyles(); });
}

UnityCatalogPane::~UnityCatalogPane() = default;

void UnityCatalogPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        applyThemeStyles();
}

void UnityCatalogPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top bar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(QStringLiteral("Unity Catalog"), this);
    engineBadge_->setObjectName(QStringLiteral("ucEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    const QString baseUrl = quesail::buildUnityCatalogBaseUrl(profile_);
    baseLabel_ = new QLabel(baseUrl.isEmpty() ? QStringLiteral("-") : baseUrl, this);
    baseLabel_->setObjectName(QStringLiteral("ucBaseLabel"));
    baseLabel_->setProperty("i18nSkip", true);
    baseLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    baseLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    baseLabel_->setMaximumWidth(260);
    topBar->addWidget(baseLabel_);

    auto *catalogLabel = new QLabel(quesail::trText(QStringLiteral("Catalog")), this);
    topBar->addWidget(catalogLabel);

    catalogSelect_ = new Select(this);
    catalogSelect_->setObjectName(QStringLiteral("ucCatalogSelect"));
    catalogSelect_->setProperty("i18nSkip", true);
    catalogSelect_->setMinimumWidth(160);
    catalogSelect_->setSearchPlaceholder(quesail::trText(QStringLiteral("筛选 Catalog")));
    topBar->addWidget(catalogSelect_);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")),
                             QStringLiteral("ucRefreshBtn"),
                             QuickActionIcon::Refresh,
                             this);
    topBar->addWidget(refreshBtn_);

    copyDuckDbBtn_ = new Button(quesail::trText(QStringLiteral("复制 DuckDB SQL")),
                                QStringLiteral("ucCopyDuckDbBtn"),
                                QuickActionIcon::Copy,
                                this);
    copyDuckDbBtn_->setEnabled(false);
    topBar->addWidget(copyDuckDbBtn_);

    copySparkSqlBtn_ = new Button(quesail::trText(QStringLiteral("复制 Spark SQL")),
                                  QStringLiteral("ucCopySparkSqlBtn"),
                                  QuickActionIcon::Copy,
                                  this);
    copySparkSqlBtn_->setEnabled(false);
    topBar->addWidget(copySparkSqlBtn_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setObjectName(QStringLiteral("ucStatusLabel"));
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    // Main horizontal splitter
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    // Left panel: Schema list
    auto *leftPane = new QWidget(mainSplitter_);
    auto *leftLayout = new QVBoxLayout(leftPane);
    leftLayout->setContentsMargins(0, 0, 4, 0);
    leftLayout->setSpacing(6);

    schemaHeaderLabel_ = new QLabel(quesail::trText(QStringLiteral("Schema")), leftPane);
    schemaHeaderLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    leftLayout->addWidget(schemaHeaderLabel_);

    schemaList_ = new QListWidget(leftPane);
    schemaList_->setObjectName(QStringLiteral("ucSchemaList"));
    schemaList_->setProperty("i18nSkip", true);
    schemaList_->setSelectionMode(QAbstractItemView::SingleSelection);
    schemaList_->setAlternatingRowColors(true);
    leftLayout->addWidget(schemaList_, 1);

    leftPane->setMinimumWidth(180);
    mainSplitter_->addWidget(leftPane);

    // Right panel: Object tabs + detail / SQL snippet viewer
    rightSplitter_ = new QSplitter(Qt::Vertical, mainSplitter_);
    rightSplitter_->setChildrenCollapsible(false);

    objectsTabs_ = new QTabWidget(rightSplitter_);
    objectsTabs_->setObjectName(QStringLiteral("ucObjectsTabs"));

    tablesTable_ = new QTableWidget(0, 5, objectsTabs_);
    tablesTable_->setObjectName(QStringLiteral("ucTablesTable"));
    configureReadOnlyTable(tablesTable_);
    tablesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表名")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("格式")),
        quesail::trText(QStringLiteral("列数")),
        quesail::trText(QStringLiteral("存储路径"))
    });
    tablesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tablesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tablesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    tablesTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    tablesTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    objectsTabs_->addTab(tablesTable_, quesail::trText(QStringLiteral("表")));

    volumesTable_ = new QTableWidget(0, 4, objectsTabs_);
    volumesTable_->setObjectName(QStringLiteral("ucVolumesTable"));
    configureReadOnlyTable(volumesTable_);
    volumesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("存储路径")),
        quesail::trText(QStringLiteral("说明"))
    });
    volumesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    volumesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    volumesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    volumesTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    objectsTabs_->addTab(volumesTable_, QStringLiteral("Volume"));

    functionsTable_ = new QTableWidget(0, 5, objectsTabs_);
    functionsTable_->setObjectName(QStringLiteral("ucFunctionsTable"));
    configureReadOnlyTable(functionsTable_);
    functionsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("函数名")),
        quesail::trText(QStringLiteral("返回类型")),
        quesail::trText(QStringLiteral("参数")),
        quesail::trText(QStringLiteral("语言/体")),
        quesail::trText(QStringLiteral("说明"))
    });
    functionsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    functionsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    functionsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    functionsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    functionsTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    objectsTabs_->addTab(functionsTable_, quesail::trText(QStringLiteral("函数")));

    rightSplitter_->addWidget(objectsTabs_);

    detailEdit_ = new QPlainTextEdit(rightSplitter_);
    detailEdit_->setObjectName(QStringLiteral("ucDetailEdit"));
    detailEdit_->setProperty("i18nSkip", true);
    detailEdit_->setReadOnly(true);
    detailEdit_->setFont(makeMonospaceFont(font()));
    detailEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选择表、Volume 或函数查看详情与 SQL 片段")));
    rightSplitter_->addWidget(detailEdit_);

    rightSplitter_->setStretchFactor(0, 3);
    rightSplitter_->setStretchFactor(1, 2);
    rightSplitter_->setSizes(QList<int>{340, 220});

    mainSplitter_->addWidget(rightSplitter_);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setSizes(QList<int>{220, 780});

    root->addWidget(mainSplitter_, 1);

    // Signals
    connect(refreshBtn_, &QToolButton::clicked, this, [this]() { refreshAll(); });
    connect(copyDuckDbBtn_, &QToolButton::clicked, this, [this]() { copyDuckDbSql(); });
    connect(copySparkSqlBtn_, &QToolButton::clicked, this, [this]() { copySparkSql(); });

    connect(catalogSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (populatingSelectors_)
            return;
        const QString catalog = currentCatalogName();
        if (!catalog.isEmpty())
            loadSchemas(catalog);
    });

    connect(schemaList_, &QListWidget::currentRowChanged, this, [this](int) {
        if (populatingSelectors_)
            return;
        const QString catalog = currentCatalogName();
        const QString schema = currentSchemaName();
        if (!catalog.isEmpty() && !schema.isEmpty())
            loadSchemaObjects(catalog, schema);
    });

    connect(objectsTabs_, &QTabWidget::currentChanged, this, [this](int) {
        updateDetailView();
        updateActionStates();
    });
    connect(tablesTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        updateDetailView();
        updateActionStates();
    });
    connect(volumesTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        updateDetailView();
        updateActionStates();
    });
    connect(functionsTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        updateDetailView();
        updateActionStates();
    });
}

void UnityCatalogPane::applyThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (baseLabel_) {
        QPalette pal = baseLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        baseLabel_->setPalette(pal);
    }
    if (schemaHeaderLabel_) {
        QPalette pal = schemaHeaderLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        schemaHeaderLabel_->setPalette(pal);
    }
    if (detailEdit_) {
        QPalette pal = detailEdit_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        detailEdit_->setPalette(pal);
    }
}

void UnityCatalogPane::setStatusMessage(const QString &text, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(text);
    setStatusLabelTone(statusLabel_, tone);
}

void UnityCatalogPane::updateActionStates() {
    const bool busy = catalogsLoading_ || schemasLoading_ || objectsLoading_;
    if (refreshBtn_)
        refreshBtn_->setEnabled(!busy);
    const bool hasTable = (selectedTable() != nullptr);
    if (copyDuckDbBtn_)
        copyDuckDbBtn_->setEnabled(hasTable);
    if (copySparkSqlBtn_)
        copySparkSqlBtn_->setEnabled(hasTable);
}

void UnityCatalogPane::refreshAll() {
    loadCatalogs();
}

void UnityCatalogPane::loadCatalogs() {
    catalogsLoading_ = true;
    const quint64 gen = ++catalogsGen_;
    ++schemasGen_;
    ++objectsGen_;
    schemasLoading_ = false;
    objectsLoading_ = false;
    updateActionStates();
    setStatusMessage(quesail::trText(QStringLiteral("正在加载 Catalog")), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<UnityCatalogPane> self(this);
    QThread *worker = createGuardedThread(
        "unity-catalog",
        [self, profileCopy, gen]() {
            QString err;
            const QVector<quesail::UcCatalog> catalogs = quesail::listUcCatalogs(profileCopy, &err);
            postToGui(self, [self, catalogs, err, gen]() {
                if (!self || gen != self->catalogsGen_)
                    return;
                self->catalogsLoading_ = false;
                if (!err.isEmpty()) {
                    self->setStatusMessage(
                        quesail::trText(QStringLiteral("加载 Catalog 失败：%1")).arg(err),
                        QStringLiteral("error"));
                    self->updateActionStates();
                    return;
                }
                self->catalogs_ = catalogs;
                self->populateCatalogSelect(catalogs);
                const QString selected = self->currentCatalogName();
                if (!selected.isEmpty()) {
                    self->loadSchemas(selected);
                } else {
                    self->schemas_.clear();
                    self->tables_.clear();
                    self->volumes_.clear();
                    self->functions_.clear();
                    self->populateSchemaList(self->schemas_);
                    self->populateTablesTable();
                    self->populateVolumesTable();
                    self->populateFunctionsTable();
                    self->updateDetailView();
                    self->setStatusMessage(quesail::trText(QStringLiteral("未找到可用 Catalog")),
                                           QStringLiteral("muted"));
                    self->updateActionStates();
                }
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->catalogsGen_)
                    return;
                self->catalogsLoading_ = false;
                self->setStatusMessage(
                    quesail::trText(QStringLiteral("加载 Catalog 失败：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void UnityCatalogPane::loadSchemas(const QString &catalogName) {
    schemasLoading_ = true;
    const quint64 gen = ++schemasGen_;
    ++objectsGen_;
    objectsLoading_ = false;
    updateActionStates();
    setStatusMessage(quesail::trText(QStringLiteral("正在加载 %1 的 Schema")).arg(catalogName),
                     QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<UnityCatalogPane> self(this);
    QThread *worker = createGuardedThread(
        "unity-catalog",
        [self, profileCopy, catalogName, gen]() {
            QString err;
            const QVector<quesail::UcSchema> schemas =
                quesail::listUcSchemas(profileCopy, catalogName, &err);
            postToGui(self, [self, catalogName, schemas, err, gen]() {
                if (!self || gen != self->schemasGen_)
                    return;
                self->schemasLoading_ = false;
                if (!err.isEmpty()) {
                    self->schemas_.clear();
                    self->populateSchemaList(self->schemas_);
                    self->setStatusMessage(
                        quesail::trText(QStringLiteral("加载 Schema 失败：%1")).arg(err),
                        QStringLiteral("error"));
                    self->updateActionStates();
                    return;
                }
                self->schemas_ = schemas;
                self->populateSchemaList(schemas);
                const QString selectedSchema = self->currentSchemaName();
                if (!selectedSchema.isEmpty()) {
                    self->loadSchemaObjects(catalogName, selectedSchema);
                } else {
                    self->tables_.clear();
                    self->volumes_.clear();
                    self->functions_.clear();
                    self->populateTablesTable();
                    self->populateVolumesTable();
                    self->populateFunctionsTable();
                    self->updateDetailView();
                    self->setStatusMessage(
                        quesail::trText(QStringLiteral("Catalog %1 暂无 Schema")).arg(catalogName),
                        QStringLiteral("muted"));
                    self->updateActionStates();
                }
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->schemasGen_)
                    return;
                self->schemasLoading_ = false;
                self->setStatusMessage(
                    quesail::trText(QStringLiteral("加载 Schema 失败：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void UnityCatalogPane::loadSchemaObjects(const QString &catalogName, const QString &schemaName) {
    objectsLoading_ = true;
    const quint64 gen = ++objectsGen_;
    updateActionStates();
    setStatusMessage(quesail::trText(QStringLiteral("正在加载 %1.%2 对象"))
                         .arg(catalogName, schemaName),
                     QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<UnityCatalogPane> self(this);
    QThread *worker = createGuardedThread(
        "unity-catalog",
        [self, profileCopy, catalogName, schemaName, gen]() {
            SchemaObjectsResult res;
            res.tables = quesail::listUcTables(profileCopy, catalogName, schemaName, &res.tablesErr);
            res.volumes = quesail::listUcVolumes(profileCopy, catalogName, schemaName, &res.volumesErr);
            res.functions =
                quesail::listUcFunctions(profileCopy, catalogName, schemaName, &res.functionsErr);
            postToGui(self, [self, res, gen]() {
                if (!self || gen != self->objectsGen_)
                    return;
                self->objectsLoading_ = false;
                self->tables_ = res.tables;
                self->volumes_ = res.volumes;
                self->functions_ = res.functions;
                self->populateTablesTable();
                self->populateVolumesTable();
                self->populateFunctionsTable();
                self->updateDetailView();

                QStringList warnings;
                if (!res.tablesErr.isEmpty())
                    warnings.append(quesail::trText(QStringLiteral("表：%1")).arg(res.tablesErr));
                if (!res.volumesErr.isEmpty())
                    warnings.append(quesail::trText(QStringLiteral("Volume：%1")).arg(res.volumesErr));
                if (!res.functionsErr.isEmpty())
                    warnings.append(quesail::trText(QStringLiteral("函数：%1")).arg(res.functionsErr));

                if (!warnings.isEmpty()) {
                    self->setStatusMessage(
                        quesail::trText(QStringLiteral("部分加载失败（%1）"))
                            .arg(warnings.join(QStringLiteral("；"))),
                        QStringLiteral("warning"));
                } else {
                    self->setStatusMessage(
                        quesail::trText(QStringLiteral("已加载 %1 张表，%2 个 Volume，%3 个函数"))
                            .arg(int(res.tables.size()))
                            .arg(int(res.volumes.size()))
                            .arg(int(res.functions.size())),
                        QStringLiteral("success"));
                }
                self->updateActionStates();
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->objectsGen_)
                    return;
                self->objectsLoading_ = false;
                self->setStatusMessage(
                    quesail::trText(QStringLiteral("加载对象失败：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void UnityCatalogPane::populateCatalogSelect(const QVector<quesail::UcCatalog> &catalogs) {
    if (!catalogSelect_)
        return;
    const QString prevSelected = currentCatalogName();
    const QString dbDefault = profile_.database.trimmed().startsWith(QLatin1Char('/'))
                                  ? QString()
                                  : profile_.database.trimmed();

    populatingSelectors_ = true;
    catalogSelect_->clear();
    int selectIdx = 0;
    for (int i = 0; i < int(catalogs.size()); ++i) {
        const QString name = catalogs.at(i).name;
        catalogSelect_->addItem(name, name);
        if (!prevSelected.isEmpty() && name == prevSelected)
            selectIdx = i;
        else if (prevSelected.isEmpty() && !dbDefault.isEmpty() && name == dbDefault)
            selectIdx = i;
    }
    if (catalogSelect_->count() > 0)
        catalogSelect_->setCurrentIndex(selectIdx);
    populatingSelectors_ = false;
}

void UnityCatalogPane::populateSchemaList(const QVector<quesail::UcSchema> &schemas) {
    if (!schemaList_)
        return;
    const QString prevSchema = currentSchemaName();
    populatingSelectors_ = true;
    schemaList_->clear();
    int selectRow = 0;
    for (int i = 0; i < int(schemas.size()); ++i) {
        const quesail::UcSchema &s = schemas.at(i);
        auto *item = new QListWidgetItem(s.name, schemaList_);
        item->setData(Qt::UserRole, s.name);
        if (!s.comment.isEmpty())
            item->setToolTip(s.comment);
        if (!prevSchema.isEmpty() && s.name == prevSchema)
            selectRow = i;
    }
    if (schemaList_->count() > 0)
        schemaList_->setCurrentRow(selectRow);
    populatingSelectors_ = false;
}

void UnityCatalogPane::populateTablesTable() {
    if (!tablesTable_)
        return;
    const bool prevBlocked = tablesTable_->blockSignals(true);
    const int count = qMin(int(tables_.size()), kMaxDisplayRows);
    tablesTable_->setRowCount(count);
    for (int i = 0; i < count; ++i) {
        const quesail::UcTable &t = tables_.at(i);
        tablesTable_->setItem(i, 0, makeTextCell(t.name, i));
        tablesTable_->setItem(i, 1, makeTextCell(t.tableType));
        tablesTable_->setItem(i, 2, makeTextCell(t.dataSourceFormat));
        tablesTable_->setItem(i, 3, makeTextCell(QString::number(int(t.columns.size()))));
        tablesTable_->setItem(i, 4, makeTextCell(t.storageLocation));
    }
    tablesTable_->blockSignals(prevBlocked);
    if (count > 0)
        tablesTable_->selectRow(0);
}

void UnityCatalogPane::populateVolumesTable() {
    if (!volumesTable_)
        return;
    const bool prevBlocked = volumesTable_->blockSignals(true);
    const int count = qMin(int(volumes_.size()), kMaxDisplayRows);
    volumesTable_->setRowCount(count);
    for (int i = 0; i < count; ++i) {
        const quesail::UcVolume &v = volumes_.at(i);
        volumesTable_->setItem(i, 0, makeTextCell(v.name, i));
        volumesTable_->setItem(i, 1, makeTextCell(v.volumeType));
        volumesTable_->setItem(i, 2, makeTextCell(v.storageLocation));
        volumesTable_->setItem(i, 3, makeTextCell(v.comment));
    }
    volumesTable_->blockSignals(prevBlocked);
    if (count > 0)
        volumesTable_->selectRow(0);
}

void UnityCatalogPane::populateFunctionsTable() {
    if (!functionsTable_)
        return;
    const bool prevBlocked = functionsTable_->blockSignals(true);
    const int count = qMin(int(functions_.size()), kMaxDisplayRows);
    functionsTable_->setRowCount(count);
    for (int i = 0; i < count; ++i) {
        const quesail::UcFunction &f = functions_.at(i);
        const QString retType = !f.fullDataType.isEmpty() ? f.fullDataType : f.dataType;
        functionsTable_->setItem(i, 0, makeTextCell(f.name, i));
        functionsTable_->setItem(i, 1, makeTextCell(retType));
        functionsTable_->setItem(i, 2, makeTextCell(f.inputParamsSummary));
        functionsTable_->setItem(i, 3, makeTextCell(f.routineBody));
        functionsTable_->setItem(i, 4, makeTextCell(f.comment));
    }
    functionsTable_->blockSignals(prevBlocked);
    if (count > 0)
        functionsTable_->selectRow(0);
}

QString UnityCatalogPane::currentCatalogName() const {
    if (!catalogSelect_ || catalogSelect_->currentIndex() < 0)
        return {};
    return catalogSelect_->currentData().toString();
}

QString UnityCatalogPane::currentSchemaName() const {
    if (!schemaList_)
        return {};
    QListWidgetItem *item = schemaList_->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

const quesail::UcTable *UnityCatalogPane::selectedTable() const {
    if (!tablesTable_)
        return nullptr;
    const int row = tablesTable_->currentRow();
    if (row < 0)
        return nullptr;
    QTableWidgetItem *item = tablesTable_->item(row, 0);
    if (!item)
        return nullptr;
    const int idx = item->data(kRoleIndex).toInt();
    return (idx >= 0 && idx < int(tables_.size())) ? &tables_.at(idx) : nullptr;
}

const quesail::UcVolume *UnityCatalogPane::selectedVolume() const {
    if (!volumesTable_)
        return nullptr;
    const int row = volumesTable_->currentRow();
    if (row < 0)
        return nullptr;
    QTableWidgetItem *item = volumesTable_->item(row, 0);
    if (!item)
        return nullptr;
    const int idx = item->data(kRoleIndex).toInt();
    return (idx >= 0 && idx < int(volumes_.size())) ? &volumes_.at(idx) : nullptr;
}

const quesail::UcFunction *UnityCatalogPane::selectedFunction() const {
    if (!functionsTable_)
        return nullptr;
    const int row = functionsTable_->currentRow();
    if (row < 0)
        return nullptr;
    QTableWidgetItem *item = functionsTable_->item(row, 0);
    if (!item)
        return nullptr;
    const int idx = item->data(kRoleIndex).toInt();
    return (idx >= 0 && idx < int(functions_.size())) ? &functions_.at(idx) : nullptr;
}

void UnityCatalogPane::updateDetailView() {
    if (!detailEdit_ || !objectsTabs_)
        return;
    const int tabIdx = objectsTabs_->currentIndex();
    if (tabIdx == 0) {
        if (const quesail::UcTable *t = selectedTable()) {
            detailEdit_->setPlainText(formatTableDetail(profile_, *t));
            return;
        }
    } else if (tabIdx == 1) {
        if (const quesail::UcVolume *v = selectedVolume()) {
            detailEdit_->setPlainText(formatVolumeDetail(*v));
            return;
        }
    } else if (tabIdx == 2) {
        if (const quesail::UcFunction *f = selectedFunction()) {
            detailEdit_->setPlainText(formatFunctionDetail(*f));
            return;
        }
    }
    detailEdit_->clear();
}

void UnityCatalogPane::copyDuckDbSql() {
    const quesail::UcTable *t = selectedTable();
    if (!t)
        return;
    if (QClipboard *cb = QApplication::clipboard())
        cb->setText(quesail::buildUcDuckDbSnippet(profile_, *t));
    setStatusMessage(
        quesail::trText(QStringLiteral("已复制 %1 的 DuckDB SQL")).arg(t->name),
        QStringLiteral("success"));
}

void UnityCatalogPane::copySparkSql() {
    const quesail::UcTable *t = selectedTable();
    if (!t)
        return;
    if (QClipboard *cb = QApplication::clipboard())
        cb->setText(quesail::buildUcSparkSqlSnippet(*t));
    setStatusMessage(
        quesail::trText(QStringLiteral("已复制 %1 的 Spark SQL")).arg(t->name),
        QStringLiteral("success"));
}

} // namespace quesail::ui
