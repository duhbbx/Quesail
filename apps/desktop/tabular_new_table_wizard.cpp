// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tabular_new_table_wizard.hpp"

#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "tabular_import_controls.hpp"

#include <QAbstractItemView>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>
#include <QVBoxLayout>
#include <stdexcept>

using namespace quesail;
using namespace quesail::ui;

TabularNewTableImportDialog::TabularNewTableImportDialog(const ConnectionProfile &profile,
                                                         const CatalogNode &scopeNode,
                                                         const QString &initialFilePath,
                                                         QWidget *parent)
    : Dialog(parent), profile_(profile), scopeNode_(scopeNode) {
    setObjectName(QStringLiteral("tabularNewTableImportDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("从文件导入新建表")));
    resize(900, 680);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setSpacing(8);
    auto *fileRow = new QHBoxLayout;
    fileEdit_ = new TextInput(this);
    fileEdit_->setObjectName(QStringLiteral("newTableSourceFileEdit"));
    fileEdit_->setPlaceholderText(quesail::trText(QStringLiteral("请选择 .csv、.tsv、.xlsx、.json、.jsonl 或 .ndjson 文件")));
    fileEdit_->setReadOnly(true);
    auto *browseBtn = new Button(quesail::trText(QStringLiteral("选择文件")), QStringLiteral("newTableBrowseBtn"), this);
    fileRow->addWidget(fileEdit_, 1);
    fileRow->addWidget(browseBtn);
    form->addRow(quesail::trText(QStringLiteral("源文件")), fileRow);

    tableNameEdit_ = new TextInput(this);
    tableNameEdit_->setObjectName(QStringLiteral("newTableTargetNameEdit"));
    tableNameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("默认使用文件名作为表名")));
    form->addRow(quesail::trText(QStringLiteral("目标表名")), tableNameEdit_);
    root->addLayout(form);

    optionsBar_ = new TabularSourceOptionsBar(false, this);
    root->addWidget(optionsBar_);

    tabs_ = new QTabWidget(this);

    schemaTable_ = new QTableWidget(0, 4, tabs_);
    schemaTable_->setObjectName(QStringLiteral("newTableSchemaTable"));
    schemaTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("字段名")),
        quesail::trText(QStringLiteral("SQL 类型")),
        quesail::trText(QStringLiteral("可空")),
        quesail::trText(QStringLiteral("主键")),
    });
    schemaTable_->verticalHeader()->setVisible(false);
    schemaTable_->horizontalHeader()->setStretchLastSection(false);
    schemaTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    schemaTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    schemaTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    schemaTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    tabs_->addTab(schemaTable_, quesail::trText(QStringLiteral("字段结构")));

    sheetsTable_ = new QTableWidget(0, 2, tabs_);
    sheetsTable_->setObjectName(QStringLiteral("newTableSheetsTable"));
    sheetsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("工作表（勾选批量建表）")),
        quesail::trText(QStringLiteral("目标表名")),
    });
    sheetsTable_->verticalHeader()->setVisible(false);
    sheetsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    sheetsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    tabs_->addTab(sheetsTable_, quesail::trText(QStringLiteral("Excel 多表")));

    ddlPreview_ = new QPlainTextEdit(tabs_);
    ddlPreview_->setObjectName(QStringLiteral("newTableDdlPreview"));
    ddlPreview_->setReadOnly(true);
    tabs_->addTab(ddlPreview_, quesail::trText(QStringLiteral("建表 SQL")));

    previewTable_ = new QTableWidget(0, 0, tabs_);
    previewTable_->setObjectName(QStringLiteral("newTableDataPreview"));
    previewTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tabs_->addTab(previewTable_, quesail::trText(QStringLiteral("数据预览")));
    root->addWidget(tabs_, 1);

    progressBar_ = new QProgressBar(this);
    progressBar_->setRange(0, 0);
    progressBar_->hide();
    root->addWidget(progressBar_);

    errorLog_ = new QPlainTextEdit(this);
    errorLog_->setReadOnly(true);
    errorLog_->setMaximumHeight(96);
    errorLog_->hide();
    root->addWidget(errorLog_);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("请选择源文件")), this);
    statusLabel_->setTextFormat(Qt::PlainText);
    root->addWidget(statusLabel_);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    stopBtn_ = new Button(quesail::trText(QStringLiteral("停止")), QStringLiteral("newTableStopBtn"), this);
    stopBtn_->setEnabled(false);
    closeBtn_ = new Button(quesail::trText(QStringLiteral("关闭")), QStringLiteral("newTableCloseBtn"), this);
    startBtn_ = new Button(quesail::trText(QStringLiteral("建表并导入")), QStringLiteral("newTableStartBtn"), this);
    startBtn_->setProperty("primary", true);
    startBtn_->setEnabled(false);
    footer->addWidget(stopBtn_);
    footer->addWidget(closeBtn_);
    footer->addWidget(startBtn_);
    root->addLayout(footer);

    connect(browseBtn, &QToolButton::clicked, this, [this] { chooseFile(); });
    connect(optionsBar_, &TabularSourceOptionsBar::optionsChanged, this, [this] { reloadPreview(); });
    connect(tableNameEdit_, &QLineEdit::textChanged, this, [this] { refreshDdlPreview(); });
    connect(schemaTable_, &QTableWidget::itemChanged, this, [this] {
        if (!updatingSchema_) refreshDdlPreview();
    });
    connect(startBtn_, &QToolButton::clicked, this, [this] { startImport(); });
    connect(stopBtn_, &QToolButton::clicked, this, [this] { stopImport(); });
    connect(closeBtn_, &QToolButton::clicked, this, &QDialog::reject);

    applyTheme(this);
    if (!initialFilePath.trimmed().isEmpty()) {
        fileEdit_->setText(initialFilePath.trimmed());
        tableNameEdit_->setText(QFileInfo(initialFilePath.trimmed()).completeBaseName());
        reloadPreview();
    }
}

TabularNewTableImportDialog::~TabularNewTableImportDialog() {
    if (cancel_)
        cancel_->store(true);
    if (worker_) {
        worker_->wait();
        delete worker_;
        worker_ = nullptr;
    }
}

void TabularNewTableImportDialog::chooseFile() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        quesail::trText(QStringLiteral("选择数据文件")),
        QString{},
        quesail::trText(QStringLiteral("数据文件 (*.xlsx *.csv *.tsv *.json *.jsonl *.ndjson);;Excel 工作簿 (*.xlsx);;CSV / TSV (*.csv *.tsv);;JSON / JSONL (*.json *.jsonl *.ndjson);;所有文件 (*)")));
    if (path.isEmpty())
        return;
    fileEdit_->setText(path);
    tableNameEdit_->setText(QFileInfo(path).completeBaseName());
    reloadPreview();
}

void TabularNewTableImportDialog::reloadPreview() {
    const QString path = fileEdit_->text().trimmed();
    if (path.isEmpty())
        return;
    const TabularSourceFormat fmt = detectTabularSourceFormat(path);
    optionsBar_->setFormatHint(fmt);
    const TabularSourceOptions opts = optionsBar_->currentOptions(fmt, 0);
    lastPreview_ = loadTabularPreview(path, opts, 200, 256);
    if (!lastPreview_.error.isEmpty()) {
        setStatusLabelText(statusLabel_, lastPreview_.error, StatusTone::Error);
        startBtn_->setEnabled(false);
        return;
    }
    populateSheetsTable(lastPreview_.sheets);
    populateSchemaTable();
    populatePreviewTable();
    refreshDdlPreview();
    statusLabel_->setText(quesail::trText(QStringLiteral("已识别 %1 · 编码 %2 · %3 列 · 预览 %4 行"))
                              .arg(tabularSourceFormatLabel(lastPreview_.resolvedFormat),
                                   lastPreview_.detectedEncoding)
                              .arg(int(lastPreview_.headers.size()))
                              .arg(int(lastPreview_.rows.size())));
}

void TabularNewTableImportDialog::populateSheetsTable(const QStringList &sheets) {
    sheetsTable_->setRowCount(0);
    const bool multi = !sheets.isEmpty();
    tabs_->setTabVisible(1, multi);
    for (int i = 0; i < int(sheets.size()); ++i) {
        sheetsTable_->insertRow(i);
        auto *chk = new QTableWidgetItem(sheets.at(i));
        chk->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chk->setCheckState(i == 0 ? Qt::Checked : Qt::Unchecked);
        chk->setData(Qt::UserRole, i);
        sheetsTable_->setItem(i, 0, chk);
        sheetsTable_->setItem(i, 1, new QTableWidgetItem(sheets.at(i)));
    }
}

void TabularNewTableImportDialog::populateSchemaTable() {
    const TabularNewTablePlan plan = inferTabularNewTablePlan(
        profile_.driver, scopeNode_, fileEdit_->text().trimmed(),
        tableNameEdit_->text().trimmed(), lastPreview_.headers, lastPreview_.rows, profile_);
    updatingSchema_ = true;
    schemaTable_->setRowCount(int(plan.columns.size()));
    for (int i = 0; i < int(plan.columns.size()); ++i) {
        const auto &c = plan.columns.at(i);
        schemaTable_->setItem(i, 0, new QTableWidgetItem(c.name));
        schemaTable_->setItem(i, 1, new QTableWidgetItem(c.sqlType));
        auto *nullItem = new QTableWidgetItem;
        nullItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        nullItem->setCheckState(c.nullable ? Qt::Checked : Qt::Unchecked);
        schemaTable_->setItem(i, 2, nullItem);
        auto *pkItem = new QTableWidgetItem;
        pkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        pkItem->setCheckState(c.primaryKey ? Qt::Checked : Qt::Unchecked);
        schemaTable_->setItem(i, 3, pkItem);
    }
    updatingSchema_ = false;
}

void TabularNewTableImportDialog::populatePreviewTable() {
    previewTable_->setRowCount(int(lastPreview_.rows.size()));
    previewTable_->setColumnCount(int(lastPreview_.headers.size()));
    previewTable_->setHorizontalHeaderLabels(lastPreview_.headers);
    for (int r = 0; r < int(lastPreview_.rows.size()); ++r) {
        const auto &row = lastPreview_.rows.at(r);
        for (int c = 0; c < int(lastPreview_.headers.size()); ++c) {
            const QString txt = c < int(row.size()) ? row.at(c).toString() : QString{};
            previewTable_->setItem(r, c, new QTableWidgetItem(txt));
        }
    }
}

TabularNewTablePlan TabularNewTableImportDialog::currentPlan() const {
    TabularNewTablePlan plan;
    plan.tableName = tableNameEdit_->text().trimmed();
    for (int i = 0; i < schemaTable_->rowCount(); ++i) {
        TabularInferredColumn c;
        c.name = schemaTable_->item(i, 0) ? schemaTable_->item(i, 0)->text().trimmed() : QString{};
        c.sqlType = schemaTable_->item(i, 1) ? schemaTable_->item(i, 1)->text().trimmed() : QStringLiteral("TEXT");
        c.nullable = schemaTable_->item(i, 2) && schemaTable_->item(i, 2)->checkState() == Qt::Checked;
        c.primaryKey = schemaTable_->item(i, 3) && schemaTable_->item(i, 3)->checkState() == Qt::Checked;
        plan.columns.push_back(c);
    }
    rebuildTabularCreateTableSql(profile_.driver, scopeNode_, plan, profile_);
    return plan;
}

void TabularNewTableImportDialog::refreshDdlPreview() {
    const TabularNewTablePlan plan = currentPlan();
    if (!plan.valid) {
        ddlPreview_->setPlainText(QStringLiteral("-- ") + plan.error);
        startBtn_->setEnabled(false);
        return;
    }
    ddlPreview_->setPlainText(plan.createTableSql);
    startBtn_->setEnabled(!importing_ && !profile_.readOnly);
}

void TabularNewTableImportDialog::startImport() {
    if (importing_ || profile_.readOnly)
        return;
    const QString path = fileEdit_->text().trimmed();
    if (path.isEmpty())
        return;

    QVector<TabularSheetImportTarget> selectedSheets;
    for (int i = 0; i < sheetsTable_->rowCount(); ++i) {
        const auto *chk = sheetsTable_->item(i, 0);
        if (chk && chk->checkState() == Qt::Checked) {
            TabularSheetImportTarget t;
            t.sheetIndex = chk->data(Qt::UserRole).toInt();
            t.sheetName = chk->text();
            t.targetTableName = sheetsTable_->item(i, 1) ? sheetsTable_->item(i, 1)->text().trimmed() : chk->text();
            t.createTable = true;
            selectedSheets.push_back(t);
        }
    }

    TabularImportJob job;
    job.profile = profile_;
    job.targetNode = scopeNode_;
    job.sourceFiles = QStringList{path};
    job.source = optionsBar_->currentOptions(lastPreview_.resolvedFormat, 0);
    job.writeMode = TabularWriteMode::CreateNewTable;
    job.preferBulkFastPath = optionsBar_->preferBulkFastPath();
    job.newTablePlan = currentPlan();
    for (int i = 0; i < int(job.newTablePlan.columns.size()); ++i) {
        TabularColumnMapping m;
        m.sourceIndex = i;
        m.sourceName = lastPreview_.headers.value(i);
        m.targetColumn.name = job.newTablePlan.columns.at(i).name;
        m.targetColumn.type = job.newTablePlan.columns.at(i).sqlType;
        job.mappings.push_back(m);
    }

    const bool multiSheet = (lastPreview_.resolvedFormat == TabularSourceFormat::Xlsx && selectedSheets.size() > 1);
    if (!multiSheet && !job.newTablePlan.valid) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("建表配置无效")), job.newTablePlan.error);
        return;
    }

    importing_ = true;
    progressBar_->show();
    errorLog_->clear();
    errorLog_->hide();
    startBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    closeBtn_->setEnabled(false);
    cancel_ = cancellation();

    if (worker_) {
        worker_->wait();
        delete worker_;
        worker_ = nullptr;
    }

    QPointer<TabularNewTableImportDialog> self(this);
    auto tok = cancel_;
    worker_ = QThread::create([self, job, path, multiSheet, selectedSheets, tok] {
        TabularImportResult res;
        try {
            const auto onProg = [self](const TabularImportProgress &p) {
                if (self) {
                    QMetaObject::invokeMethod(self, [self, p] {
                        if (self) self->statusLabel_->setText(p.statusMessage);
                    }, Qt::QueuedConnection);
                }
            };
            res = multiSheet
                      ? executeMultiSheetXlsxImport(job, path, selectedSheets, tok, onProg)
                      : executeTabularImport(job, tok, onProg);
        } catch (const std::exception &e) {
            res.fatalError = QString::fromUtf8(e.what());
        } catch (...) {
            res.fatalError = quesail::trText(QStringLiteral("未知内部异常"));
        }
        if (self) {
            QMetaObject::invokeMethod(self, [self, res] {
                if (!self) return;
                self->importing_ = false;
                self->progressBar_->hide();
                self->stopBtn_->setEnabled(false);
                self->closeBtn_->setEnabled(true);
                self->startBtn_->setEnabled(true);
                self->importedRows_ = res.importedRows;
                self->createdTableName_ = res.createdTableName;
                if (!res.fatalError.isEmpty()) {
                    self->errorLog_->setPlainText(res.fatalError);
                    self->errorLog_->show();
                    setStatusLabelText(self->statusLabel_,
                                       quesail::trText(QStringLiteral("导入失败：%1")).arg(res.fatalError),
                                       StatusTone::Error);
                    MessageDialog::warning(self, quesail::trText(QStringLiteral("导入失败")), res.fatalError);
                    return;
                }
                if (res.cancelled) {
                    self->statusLabel_->setText(quesail::trText(QStringLiteral("已停止：导入 %1 行")).arg(res.importedRows));
                    return;
                }
                self->statusLabel_->setText(quesail::trText(QStringLiteral("完成：导入 %1 行（%2）"))
                                                .arg(res.importedRows)
                                                .arg(res.engineUsed));
                self->accept();
            }, Qt::QueuedConnection);
        }
    });
    worker_->start();
}

void TabularNewTableImportDialog::stopImport() {
    if (cancel_)
        cancel_->store(true);
    stopBtn_->setEnabled(false);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在停止导入")));
}
