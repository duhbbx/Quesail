// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "fulltext_data_search_dialog.hpp"
#include "connection_categories.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QProgressBar>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace quesail::ui {

FullTextDataSearchDialog::FullTextDataSearchDialog(
    const QVector<quesail::ConnectionProfile> &profiles,
    const QString &initialProfileId,
    const QString &initialDatabase,
    const QString &initialSchema,
    QWidget *parent)
    : Dialog(parent), profiles_(profiles) {
    setObjectName(QStringLiteral("fullTextDataSearchDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("全库数据全文检索")));
    resize(980, 620);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    // Top scope bar
    auto *scopeRow = new QHBoxLayout;
    scopeRow->setSpacing(6);
    connectionSelect_ = new Select(this);
    connectionSelect_->setObjectName(QStringLiteral("ftdsConnection"));
    connectionSelect_->setSearchMode(Select::SearchMode::Always);
    for (int i = 0; i < profiles_.size(); ++i) {
        const auto &p = profiles_.at(i);
        if (quesail::isNonDatabaseConnection(p.driver))
            continue;
        connectionSelect_->addItem(connectionListIcon(p.driver), p.name, p.id);
    }
    if (!initialProfileId.isEmpty()) {
        const int idx = connectionSelect_->findData(initialProfileId);
        if (idx >= 0)
            connectionSelect_->setCurrentIndex(idx);
    }
    databaseInput_ = new TextInput(this);
    databaseInput_->setPlaceholderText(quesail::trText(QStringLiteral("数据库（可选）")));
    databaseInput_->setText(initialDatabase);
    schemaInput_ = new TextInput(this);
    schemaInput_->setPlaceholderText(quesail::trText(QStringLiteral("Schema（可选）")));
    schemaInput_->setText(initialSchema);
    loadTablesBtn_ = new Button(quesail::trText(QStringLiteral("加载表列表")),
                                QStringLiteral("ftdsLoadTables"), QuickActionIcon::Refresh, this);

    scopeRow->addWidget(new QLabel(quesail::trText(QStringLiteral("连接")), this));
    scopeRow->addWidget(connectionSelect_, 2);
    scopeRow->addWidget(databaseInput_, 1);
    scopeRow->addWidget(schemaInput_, 1);
    scopeRow->addWidget(loadTablesBtn_);
    root->addLayout(scopeRow);

    // Query options bar
    auto *queryRow = new QHBoxLayout;
    queryRow->setSpacing(6);
    queryInput_ = new TextInput(this);
    queryInput_->setObjectName(QStringLiteral("ftdsQueryInput"));
    queryInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入要检索的订单号、关键词或数值")));
    queryInput_->setClearButtonEnabled(true);

    matchModeSelect_ = new Select(this);
    matchModeSelect_->addItem(quesail::trText(QStringLiteral("包含")), int(quesail::DatabaseSearchMode::Contains));
    matchModeSelect_->addItem(quesail::trText(QStringLiteral("开头匹配")), int(quesail::DatabaseSearchMode::StartsWith));
    matchModeSelect_->addItem(quesail::trText(QStringLiteral("完全匹配")), int(quesail::DatabaseSearchMode::Exact));

    columnScopeSelect_ = new Select(this);
    columnScopeSelect_->addItem(quesail::trText(QStringLiteral("文本与数值列")), int(quesail::FullTextColumnScope::TextAndNumeric));
    columnScopeSelect_->addItem(quesail::trText(QStringLiteral("仅文本列")), int(quesail::FullTextColumnScope::TextOnly));
    columnScopeSelect_->addItem(quesail::trText(QStringLiteral("全部标量列")), int(quesail::FullTextColumnScope::AllScalar));

    caseSensitiveCheck_ = new CheckBox(quesail::trText(QStringLiteral("区分大小写")), this);
    perTableLimit_ = new NumberInput(this);
    perTableLimit_->setRange(1, 200);
    perTableLimit_->setValue(20);
    perTableLimit_->setSuffix(quesail::trText(QStringLiteral(" 行/表")));

    searchBtn_ = new PushButton(quesail::trText(QStringLiteral("开始检索")), this);
    searchBtn_->setObjectName(QStringLiteral("ftdsStartSearch"));
    searchBtn_->setProperty("primary", true);
    stopBtn_ = new Button(quesail::trText(QStringLiteral("停止")), QStringLiteral("ftdsStop"), QuickActionIcon::Stop, this);
    stopBtn_->setEnabled(false);

    queryRow->addWidget(queryInput_, 3);
    queryRow->addWidget(matchModeSelect_);
    queryRow->addWidget(columnScopeSelect_);
    queryRow->addWidget(caseSensitiveCheck_);
    queryRow->addWidget(perTableLimit_);
    queryRow->addWidget(searchBtn_);
    queryRow->addWidget(stopBtn_);
    root->addLayout(queryRow);

    // Body splitter: table checklist | results tree
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    auto *left = new QWidget(splitter);
    auto *leftLay = new QVBoxLayout(left);
    leftLay->setContentsMargins(0, 0, 0, 0);
    leftLay->setSpacing(6);
    tableFilterInput_ = new TextInput(left);
    tableFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选表名")));
    tableFilterInput_->setClearButtonEnabled(true);
    leftLay->addWidget(tableFilterInput_);

    tableList_ = new QTreeWidget(left);
    tableList_->setObjectName(QStringLiteral("ftdsTableList"));
    tableList_->setRootIsDecorated(false);
    tableList_->setUniformRowHeights(true);
    tableList_->setHeaderLabels(QStringList{quesail::trText(QStringLiteral("待检索表"))});
    leftLay->addWidget(tableList_, 1);

    auto *selBtns = new QHBoxLayout;
    selectAllBtn_ = new Button(quesail::trText(QStringLiteral("全选")), QStringLiteral("ftdsSelectAll"), QuickActionIcon::Check, left);
    clearAllBtn_ = new Button(quesail::trText(QStringLiteral("清空")), QStringLiteral("ftdsClearAll"), QuickActionIcon::Erase, left);
    selBtns->addWidget(selectAllBtn_);
    selBtns->addWidget(clearAllBtn_);
    selBtns->addStretch(1);
    leftLay->addLayout(selBtns);
    splitter->addWidget(left);

    resultsTree_ = new QTreeWidget(splitter);
    resultsTree_->setObjectName(QStringLiteral("ftdsResultsTree"));
    resultsTree_->setRootIsDecorated(false);
    resultsTree_->setAlternatingRowColors(true);
    resultsTree_->setUniformRowHeights(true);
    resultsTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表")),
        quesail::trText(QStringLiteral("匹配列")),
        quesail::trText(QStringLiteral("命中值")),
        quesail::trText(QStringLiteral("行摘要"))
    });
    resultsTree_->header()->setStretchLastSection(true);
    resultsTree_->header()->resizeSection(0, 140);
    resultsTree_->header()->resizeSection(1, 110);
    resultsTree_->header()->resizeSection(2, 180);
    splitter->addWidget(resultsTree_);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 5);
    root->addWidget(splitter, 1);

    progressBar_ = new QProgressBar(this);
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    progressBar_->hide();
    root->addWidget(progressBar_);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("先加载表列表，或直接输入关键词检索全部表")), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    footer->addWidget(statusLabel_, 1);
    openRowBtn_ = new Button(quesail::trText(QStringLiteral("定位到表数据")), QStringLiteral("ftdsOpenRow"), QuickActionIcon::Locate, this);
    openSqlBtn_ = new Button(quesail::trText(QStringLiteral("打开预览 SQL")), QStringLiteral("ftdsOpenSql"), QuickActionIcon::Query, this);
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    openRowBtn_->setEnabled(false);
    openSqlBtn_->setEnabled(false);
    footer->addWidget(openRowBtn_);
    footer->addWidget(openSqlBtn_);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(loadTablesBtn_, &QToolButton::clicked, this, [this] { loadTablesAsync(); });
    connect(tableFilterInput_, &QLineEdit::textChanged, this, [this] { filterTableChecklist(); });
    connect(selectAllBtn_, &QToolButton::clicked, this, [this] { setAllTablesChecked(true); });
    connect(clearAllBtn_, &QToolButton::clicked, this, [this] { setAllTablesChecked(false); });
    connect(searchBtn_, &QPushButton::clicked, this, [this] { startSearchAsync(); });
    connect(queryInput_, &QLineEdit::returnPressed, searchBtn_, &QPushButton::click);
    connect(stopBtn_, &QToolButton::clicked, this, [this] { stopWorker(); });
    connect(resultsTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *cur, QTreeWidgetItem *) {
        const bool ok = cur != nullptr;
        openRowBtn_->setEnabled(ok);
        openSqlBtn_->setEnabled(ok);
    });
    connect(resultsTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *, int) { openSelectedMatch(false); });
    connect(openRowBtn_, &QToolButton::clicked, this, [this] { openSelectedMatch(false); });
    connect(openSqlBtn_, &QToolButton::clicked, this, [this] { openSelectedMatch(true); });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::reject);
}

FullTextDataSearchDialog::~FullTextDataSearchDialog() {
    stopWorker();
    joinWorker();
}

quesail::ConnectionProfile FullTextDataSearchDialog::currentProfile(bool *ok) const {
    const QString id = connectionSelect_->currentData().toString();
    for (int i = 0; i < profiles_.size(); ++i) {
        if (profiles_.at(i).id == id) {
            if (ok) *ok = true;
            return profiles_.at(i);
        }
    }
    if (ok) *ok = false;
    return {};
}

QStringList FullTextDataSearchDialog::selectedTables() const {
    QStringList out;
    for (int i = 0; i < tableList_->topLevelItemCount(); ++i) {
        auto *item = tableList_->topLevelItem(i);
        if (item && item->checkState(0) == Qt::Checked)
            out.append(item->text(0));
    }
    return out;
}

void FullTextDataSearchDialog::filterTableChecklist() {
    const QString f = tableFilterInput_->text().trimmed();
    for (int i = 0; i < tableList_->topLevelItemCount(); ++i) {
        auto *item = tableList_->topLevelItem(i);
        item->setHidden(!f.isEmpty() && !item->text(0).contains(f, Qt::CaseInsensitive));
    }
}

void FullTextDataSearchDialog::setAllTablesChecked(bool checked) {
    for (int i = 0; i < tableList_->topLevelItemCount(); ++i) {
        auto *item = tableList_->topLevelItem(i);
        if (item && !item->isHidden())
            item->setCheckState(0, checked ? Qt::Checked : Qt::Unchecked);
    }
}

void FullTextDataSearchDialog::setBusy(bool busy) {
    busy_ = busy;
    searchBtn_->setEnabled(!busy);
    loadTablesBtn_->setEnabled(!busy);
    stopBtn_->setEnabled(busy);
    progressBar_->setVisible(busy);
}

void FullTextDataSearchDialog::stopWorker() {
    if (cancel_)
        cancel_->store(true);
}

void FullTextDataSearchDialog::joinWorker() {
    if (worker_.joinable())
        worker_.join();
}

void FullTextDataSearchDialog::loadTablesAsync() {
    if (busy_)
        return;
    bool ok = false;
    quesail::ConnectionProfile profile = currentProfile(&ok);
    if (!ok)
        return;
    if (!databaseInput_->text().trimmed().isEmpty())
        profile.database = databaseInput_->text().trimmed();

    joinWorker();
    cancel_ = quesail::cancellation();
    setBusy(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在加载表列表…")));
    progressBar_->setRange(0, 0);

    QPointer<FullTextDataSearchDialog> self(this);
    worker_ = std::thread([self, profile] {
        QStringList tables;
        QString err;
        try {
            auto db = quesail::connectDatabase(profile);
            if (db)
                tables = db->tables();
        } catch (const std::exception &ex) {
            err = QString::fromUtf8(ex.what());
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self, [self, tables, err] {
            if (!self)
                return;
            self->setBusy(false);
            self->progressBar_->setRange(0, 100);
            if (!err.isEmpty()) {
                self->statusLabel_->setText(quesail::trText(QStringLiteral("加载表失败：%1")).arg(err));
                return;
            }
            self->tableList_->clear();
            for (int i = 0; i < tables.size(); ++i) {
                auto *item = new QTreeWidgetItem(self->tableList_);
                item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                item->setCheckState(0, Qt::Checked);
                item->setText(0, tables.at(i));
            }
            self->statusLabel_->setText(quesail::trText(QStringLiteral("已加载 %1 张表")).arg(tables.size()));
        }, Qt::QueuedConnection);
    });
}

void FullTextDataSearchDialog::startSearchAsync() {
    if (busy_)
        return;
    const QString query = queryInput_->text().trimmed();
    if (query.isEmpty())
        return;
    bool ok = false;
    const quesail::ConnectionProfile profile = currentProfile(&ok);
    if (!ok)
        return;

    quesail::FullTextDataSearchOptions opts;
    opts.database = databaseInput_->text().trimmed();
    opts.schema = schemaInput_->text().trimmed();
    opts.tables = selectedTables();
    opts.query = query;
    opts.mode = static_cast<quesail::DatabaseSearchMode>(matchModeSelect_->currentData().toInt());
    opts.columnScope = static_cast<quesail::FullTextColumnScope>(columnScopeSelect_->currentData().toInt());
    opts.caseSensitive = caseSensitiveCheck_->isChecked();
    opts.maxMatchesPerTable = perTableLimit_->value();

    joinWorker();
    cancel_ = quesail::cancellation();
    matches_.clear();
    resultsTree_->clear();
    openRowBtn_->setEnabled(false);
    openSqlBtn_->setEnabled(false);
    setBusy(true);
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在检索…")));

    QPointer<FullTextDataSearchDialog> self(this);
    const quesail::Cancellation cancel = cancel_;
    worker_ = std::thread([self, profile, opts, cancel] {
        const auto res = quesail::runFullTextDataSearch(
            profile, opts, cancel,
            [self](int done, int total, const QString &tableName) {
                if (!self)
                    return;
                QMetaObject::invokeMethod(self, [self, done, total, tableName] {
                    if (!self)
                        return;
                    const int pct = total > 0 ? (done * 100 / total) : 0;
                    self->progressBar_->setValue(pct);
                    if (!tableName.isEmpty())
                        self->statusLabel_->setText(quesail::trText(QStringLiteral("正在扫描 %1 (%2/%3)")).arg(tableName).arg(done + 1).arg(total));
                }, Qt::QueuedConnection);
            },
            [self](const quesail::FullTextDataMatch &hit) {
                if (!self)
                    return;
                QMetaObject::invokeMethod(self, [self, hit] {
                    if (!self)
                        return;
                    const int idx = self->matches_.size();
                    self->matches_.append(hit);
                    auto *item = new QTreeWidgetItem(self->resultsTree_);
                    item->setData(0, Qt::UserRole, idx);
                    item->setText(0, hit.table.object);
                    item->setText(1, hit.matchedColumn);
                    item->setText(2, hit.matchedValue);
                    item->setText(3, hit.rowSummary);
                }, Qt::QueuedConnection);
            });
        if (!self)
            return;
        QMetaObject::invokeMethod(self, [self, res] {
            if (!self)
                return;
            self->setBusy(false);
            self->statusLabel_->setText(quesail::trText(QStringLiteral("已扫描 %1 张表 · 命中 %2 张表 · %3 条记录%4%5"))
                                            .arg(res.tablesScanned)
                                            .arg(res.tablesMatched)
                                            .arg(res.matches.size())
                                            .arg(res.cancelled ? quesail::trText(QStringLiteral("（已停止）")) : QString{})
                                            .arg(res.truncated ? quesail::trText(QStringLiteral("（已截断）")) : QString{}));
        }, Qt::QueuedConnection);
    });
}

void FullTextDataSearchDialog::openSelectedMatch(bool openSql) {
    auto *item = resultsTree_->currentItem();
    if (!item)
        return;
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= matches_.size())
        return;
    const auto &hit = matches_.at(idx);
    const QString profileId = connectionSelect_->currentData().toString();
    if (openSql) {
        emit openPreviewSqlRequested(profileId, hit.table.database, hit.table.schema, hit.previewSql);
    } else {
        emit openTableRowRequested(profileId, hit.table, hit.matchedColumn, hit.filterValue);
    }
}

} // namespace quesail::ui
