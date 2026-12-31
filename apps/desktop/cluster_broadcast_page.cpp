// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cluster_broadcast_page.hpp"

#include "components.hpp"
#include "dba_cluster_attach.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QColor>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QSaveFile>
#include <QSet>
#include <QSplitter>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>
#include <thread>

namespace quesail::ui {
namespace {

QTableWidgetItem *roItem(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
}

void setRowCells(QTableWidget *table, int row, const QStringList &vals) {
    for (int c = 0; c < int(vals.size()) && c < table->columnCount(); ++c)
        table->setItem(row, c, roItem(vals.at(c)));
}

void polishFlatPanels(const QVector<QFrame *> &panels) {
    for (QFrame *panel : panels) {
        if (!panel)
            continue;
        styleFlatPanel(panel);
        if (auto *st = panel->style()) {
            st->unpolish(panel);
            st->polish(panel);
        }
        panel->update();
    }
}

} // namespace

ClusterSqlBroadcastPage::ClusterSqlBroadcastPage(
    const ConnectionProfile &profile,
    std::function<void(const QString &)> logCallback,
    QWidget *parent)
    : QWidget(parent), profile_(profile), log_(std::move(logCallback)) {
    setObjectName(QStringLiteral("clusterSqlBroadcastPage"));
    targets_ = resolveGenericClusterTargets(profile_);
    buildUi();
    reloadTargetsTable();
}

ClusterSqlBroadcastPage::~ClusterSqlBroadcastPage() {
    if (cancel_)
        cancel_->store(true);
}

QTableWidget *ClusterSqlBroadcastPage::makeTable(const QStringList &headers,
                                                 const QVector<int> &widths,
                                                 QWidget *parent) {
    auto *t = new QTableWidget(0, int(headers.size()), parent);
    t->setHorizontalHeaderLabels(headers);
    t->verticalHeader()->setVisible(false);
    t->setAlternatingRowColors(true);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < t->columnCount(); ++i)
        t->setColumnWidth(i, widths.at(i));
    autoFitTableColumns(t);
    return t;
}

void ClusterSqlBroadcastPage::buildUi() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 4, 0);
    outer->setSpacing(8);

    auto *topSplitter = new QSplitter(Qt::Horizontal, this);
    topSplitter->setChildrenCollapsible(false);

    // Left: target nodes panel
    auto *nodeCard = new QFrame(topSplitter);
    styleFlatPanel(nodeCard);
    cards_.push_back(nodeCard);
    auto *nodeLay = new QVBoxLayout(nodeCard);
    nodeLay->setContentsMargins(10, 8, 10, 8);
    nodeLay->setSpacing(6);

    auto *nodeBtnRow = new QHBoxLayout();
    auto *addBtn = new PushButton(trText(QStringLiteral("添加节点")), nodeCard);
    connect(addBtn, &PushButton::clicked, this, [this] { onAddTarget(); });
    auto *rmBtn = new PushButton(trText(QStringLiteral("移除")), nodeCard);
    connect(rmBtn, &PushButton::clicked, this, [this] { onRemoveSelectedTarget(); });
    auto *allBtn = new PushButton(trText(QStringLiteral("全选")), nodeCard);
    connect(allBtn, &PushButton::clicked, this, [this] { onToggleAllTargets(true); });
    nodeBtnRow->addWidget(addBtn);
    nodeBtnRow->addWidget(rmBtn);
    nodeBtnRow->addWidget(allBtn);
    nodeBtnRow->addStretch(1);
    nodeLay->addLayout(nodeBtnRow);

    targetsTable_ = makeTable(
        QStringList{trText(QStringLiteral("启用")), trText(QStringLiteral("节点")),
                    trText(QStringLiteral("地址")), trText(QStringLiteral("角色"))},
        QVector<int>{46, 105, 130, 80}, nodeCard);
    nodeLay->addWidget(targetsTable_, 1);

    // Right: SQL editor & engine presets panel
    auto *sqlCard = new QFrame(topSplitter);
    styleFlatPanel(sqlCard);
    cards_.push_back(sqlCard);
    auto *sqlLay = new QVBoxLayout(sqlCard);
    sqlLay->setContentsMargins(10, 8, 10, 8);
    sqlLay->setSpacing(6);

    const auto presets = clusterBroadcastPresetsFor(profile_.driver);
    auto *presetRow = new QHBoxLayout();
    for (const auto &preset : presets) {
        auto *btn = new PushButton(preset.label, sqlCard);
        const QString presetSql = preset.sql;
        connect(btn, &PushButton::clicked, this, [this, presetSql] {
            sqlEditor_->setPlainText(presetSql);
        });
        presetRow->addWidget(btn);
    }
    presetRow->addStretch(1);
    sqlLay->addLayout(presetRow);

    sqlEditor_ = new SqlEditor(sqlCard);
    sqlEditor_->setObjectName(QStringLiteral("ogBroadcastSqlEditor"));
    sqlEditor_->setHighlightDialect(
        compilerDialectFor(profile_.driver).value_or(sql::compiler::Dialect::PostgreSQL));
    if (!presets.isEmpty())
        sqlEditor_->setPlainText(presets.first().sql);
    sqlEditor_->setMinimumHeight(96);
    sqlLay->addWidget(sqlEditor_, 1);

    auto *actRow = new QHBoxLayout();
    runBtn_ = new PushButton(trText(QStringLiteral("并发执行")), sqlCard);
    runBtn_->setObjectName(QStringLiteral("ogBroadcastRunBtn"));
    runBtn_->setProperty("primary", true);
    connect(runBtn_, &PushButton::clicked, this, [this] { onExecuteBroadcast(); });
    stopBtn_ = new PushButton(trText(QStringLiteral("停止")), sqlCard);
    stopBtn_->setEnabled(false);
    connect(stopBtn_, &PushButton::clicked, this, [this] { onStopBroadcast(); });
    exportBtn_ = new PushButton(trText(QStringLiteral("导出 CSV")), sqlCard);
    connect(exportBtn_, &PushButton::clicked, this, [this] { onExportCsv(); });
    exportJsonBtn_ = new PushButton(trText(QStringLiteral("导出 JSON")), sqlCard);
    connect(exportJsonBtn_, &PushButton::clicked, this, [this] { onExportJson(); });
    summaryLabel_ = new QLabel(trText(QStringLiteral("就绪")), sqlCard);
    summaryLabel_->setProperty("muted", true);
    actRow->addWidget(runBtn_);
    actRow->addWidget(stopBtn_);
    actRow->addWidget(exportBtn_);
    actRow->addWidget(exportJsonBtn_);
    actRow->addStretch(1);
    actRow->addWidget(summaryLabel_);
    sqlLay->addLayout(actRow);

    topSplitter->addWidget(nodeCard);
    topSplitter->addWidget(sqlCard);
    topSplitter->setSizes(QList<int>{340, 480});

    // Bottom: results panel
    auto *resCard = new QFrame(this);
    styleFlatPanel(resCard);
    cards_.push_back(resCard);
    auto *resLay = new QVBoxLayout(resCard);
    resLay->setContentsMargins(10, 8, 10, 8);
    resultTabs_ = new QTabWidget(resCard);

    auto *summarySplit = new QSplitter(Qt::Vertical, resultTabs_);
    summarySplit->setChildrenCollapsible(false);
    outcomeTable_ = makeTable(
        QStringList{trText(QStringLiteral("节点")), trText(QStringLiteral("地址")),
                    trText(QStringLiteral("角色")), trText(QStringLiteral("状态")),
                    trText(QStringLiteral("耗时(ms)")), trText(QStringLiteral("行数")),
                    trText(QStringLiteral("摘要/错误"))},
        QVector<int>{120, 130, 80, 70, 78, 60, 220}, summarySplit);
    connect(outcomeTable_, &QTableWidget::currentCellChanged,
            this, [this](int row, int, int, int) { showNodeDetail(row); });
    detailTable_ = makeTable(QStringList{trText(QStringLiteral("结果"))}, QVector<int>{200}, summarySplit);
    summarySplit->addWidget(outcomeTable_);
    summarySplit->addWidget(detailTable_);
    summarySplit->setSizes(QList<int>{130, 130});
    resultTabs_->addTab(summarySplit, trText(QStringLiteral("节点汇总")));

    mergedTable_ = makeTable(QStringList{trText(QStringLiteral("节点"))}, QVector<int>{160}, resultTabs_);
    resultTabs_->addTab(mergedTable_, trText(QStringLiteral("跨节点合并")));

    auto *driftPane = new QWidget(resultTabs_);
    auto *driftLay = new QVBoxLayout(driftPane);
    driftLay->setContentsMargins(0, 4, 0, 0);
    driftLay->setSpacing(6);
    auto *driftBar = new QHBoxLayout();
    driftOnlyCheck_ = new CheckBox(trText(QStringLiteral("仅看差异项")), driftPane);
    driftOnlyCheck_->setObjectName(QStringLiteral("clusterDriftOnlyCheck"));
    connect(driftOnlyCheck_, &QCheckBox::toggled, this, [this](bool) { rebuildDriftView(); });
    auto *keyLbl = new QLabel(trText(QStringLiteral("对齐键列")), driftPane);
    keyLbl->setProperty("muted", true);
    driftKeySelect_ = new Select(driftPane);
    driftKeySelect_->setObjectName(QStringLiteral("clusterDriftKeySelect"));
    driftKeySelect_->setMinimumWidth(140);
    connect(driftKeySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { rebuildDriftView(); });
    auto *exportDriftBtn = new PushButton(trText(QStringLiteral("导出差异 Markdown")), driftPane);
    connect(exportDriftBtn, &PushButton::clicked, this, [this] { onExportDriftMarkdown(); });
    driftSummaryLabel_ = new QLabel(trText(QStringLiteral("尚无对比数据")), driftPane);
    driftSummaryLabel_->setProperty("muted", true);
    driftBar->addWidget(driftOnlyCheck_);
    driftBar->addWidget(keyLbl);
    driftBar->addWidget(driftKeySelect_);
    driftBar->addWidget(exportDriftBtn);
    driftBar->addStretch(1);
    driftBar->addWidget(driftSummaryLabel_);
    driftLay->addLayout(driftBar);
    driftTable_ = makeTable(QStringList{trText(QStringLiteral("键")), trText(QStringLiteral("状态"))},
                            QVector<int>{180, 90}, driftPane);
    driftTable_->setObjectName(QStringLiteral("clusterDriftTable"));
    driftLay->addWidget(driftTable_, 1);
    resultTabs_->addTab(driftPane, trText(QStringLiteral("差异对比 (Drift)")));

    resLay->addWidget(resultTabs_);

    auto *vSplit = new QSplitter(Qt::Vertical, this);
    vSplit->setChildrenCollapsible(false);
    vSplit->addWidget(topSplitter);
    vSplit->addWidget(resCard);
    vSplit->setSizes(QList<int>{240, 280});
    outer->addWidget(vSplit, 1);
}

int ClusterSqlBroadcastPage::targetCount() const {
    return int(targets_.size());
}

void ClusterSqlBroadcastPage::reloadTargetsTable() {
    QHash<QString, Qt::CheckState> savedStates;
    for (int r = 0; r < targetsTable_->rowCount(); ++r) {
        auto *chkItem = targetsTable_->item(r, 0);
        auto *addrItem = targetsTable_->item(r, 2);
        if (chkItem && addrItem && !addrItem->text().trimmed().isEmpty())
            savedStates.insert(addrItem->text().trimmed().toLower(), chkItem->checkState());
    }
    targetsTable_->setRowCount(int(targets_.size()));
    for (int r = 0; r < int(targets_.size()); ++r) {
        const auto &t = targets_.at(r);
        const QString addr = t.host + QLatin1Char(':') + QString::number(t.port);
        auto *chk = new QTableWidgetItem();
        chk->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chk->setCheckState(savedStates.value(addr.toLower(), Qt::Checked));
        targetsTable_->setItem(r, 0, chk);
        targetsTable_->setItem(r, 1, roItem(t.label));
        targetsTable_->setItem(r, 2, roItem(addr));
        targetsTable_->setItem(r, 3, roItem(t.role));
    }
    autoFitTableColumns(targetsTable_);
}

void ClusterSqlBroadcastPage::mergeDiscoveredEndpoints(const QVector<ClusterMemberEndpoint> &endpoints) {
    if (endpoints.isEmpty())
        return;
    QSet<QString> existing;
    for (const auto &t : targets_)
        existing.insert(t.host.toLower() + QLatin1Char(':') + QString::number(t.port));
    const auto discovered = resolveGenericClusterTargets(profile_, endpoints);
    bool changed = false;
    for (const auto &t : discovered) {
        const QString key = t.host.toLower() + QLatin1Char(':') + QString::number(t.port);
        if (!existing.contains(key)) {
            targets_.push_back(t);
            existing.insert(key);
            changed = true;
        }
    }
    if (changed)
        reloadTargetsTable();
}

void ClusterSqlBroadcastPage::mergeDiscoveredMembers(const QVector<OpenGaussClusterMember> &members) {
    if (members.isEmpty())
        return;
    const int defPort = profile_.port > 0 ? profile_.port : defaultClusterPortFor(profile_.driver);
    QVector<ClusterMemberEndpoint> endpoints;
    for (const auto &m : members) {
        for (const QString &addr : {m.peerAddr, m.localAddr}) {
            if (addr.trimmed().isEmpty())
                continue;
            const auto parsed = parseClusterEndpoints(addr, defPort);
            if (!parsed.isEmpty()) {
                const auto &ep = parsed.first();
                endpoints.push_back(ClusterMemberEndpoint{
                    m.nodeName, ep.host, ep.port > 0 ? ep.port : defPort, m.role});
            }
        }
    }
    mergeDiscoveredEndpoints(endpoints);
}

void ClusterSqlBroadcastPage::addOrSelectEndpoint(const QString &host, int port,
                                                  const QString &role, const QString &label) {
    const int defPort = port > 0 ? port : (profile_.port > 0 ? profile_.port : defaultClusterPortFor(profile_.driver));
    mergeDiscoveredEndpoints({ClusterMemberEndpoint{label, host, defPort, role}});
    const QString targetKey = host.toLower() + QLatin1Char(':') + QString::number(defPort);
    for (int r = 0; r < int(targets_.size()) && r < targetsTable_->rowCount(); ++r) {
        const QString key = targets_.at(r).host.toLower() + QLatin1Char(':') + QString::number(targets_.at(r).port);
        if (key == targetKey) {
            if (auto *item = targetsTable_->item(r, 0))
                item->setCheckState(Qt::Checked);
            targetsTable_->selectRow(r);
            break;
        }
    }
}

void ClusterSqlBroadcastPage::onAddTarget() {
    bool ok = false;
    const QString text = QInputDialog::getText(
        this, trText(QStringLiteral("添加集群节点")),
        trText(QStringLiteral("请输入节点地址 (host:port)：")), QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok || text.isEmpty())
        return;
    ConnectionProfile copy = profile_;
    copy.host = text;
    copy.jdbcConnectionUrl.clear();
    const auto added = resolveGenericClusterTargets(copy);
    for (const auto &t : added)
        targets_.push_back(t);
    reloadTargetsTable();
}

void ClusterSqlBroadcastPage::onRemoveSelectedTarget() {
    const int row = targetsTable_->currentRow();
    if (row >= 0 && row < int(targets_.size())) {
        targets_.removeAt(row);
        reloadTargetsTable();
    }
}

void ClusterSqlBroadcastPage::onToggleAllTargets(bool checked) {
    for (int r = 0; r < targetsTable_->rowCount(); ++r) {
        if (auto *item = targetsTable_->item(r, 0))
            item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    }
}

void ClusterSqlBroadcastPage::onExecuteBroadcast() {
    if (busy_)
        return;
    const QString sql = sqlEditor_->toPlainText().trimmed();
    if (sql.isEmpty())
        return;
    QVector<ClusterSqlTarget> selected;
    for (int r = 0; r < targetsTable_->rowCount() && r < int(targets_.size()); ++r) {
        if (targetsTable_->item(r, 0) && targetsTable_->item(r, 0)->checkState() == Qt::Checked)
            selected.push_back(targets_.at(r));
    }
    if (selected.isEmpty()) {
        summaryLabel_->setText(trText(QStringLiteral("请至少勾选一个节点")));
        return;
    }
    if (int(selected.size()) > 1 && isPotentiallyDestructiveBroadcastSql(sql)) {
        const auto btn = MessageDialog::question(
            this,
            trText(QStringLiteral("确认并发执行写操作或 DDL")),
            trText(QStringLiteral("检测到写操作或管理语句，即将同时在 %1 个节点上执行，是否继续？")).arg(int(selected.size())),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (btn != QMessageBox::Yes)
            return;
    }
    if (log_)
        log_(QStringLiteral("-- Cluster Broadcast (%1 nodes)\n%2").arg(int(selected.size())).arg(sql));
    busy_ = true;
    runBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    summaryLabel_->setText(trText(QStringLiteral("正在向 %1 个节点并发执行")).arg(int(selected.size())));
    cancel_ = cancellation();
    const Cancellation tok = cancel_;
    QPointer<ClusterSqlBroadcastPage> self(this);

    std::thread([self, selected, sql, tok] {
        const auto res = executeClusterSqlBroadcast(selected, sql, tok, 4);
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res] {
            if (self.isNull())
                return;
            self->busy_ = false;
            self->runBtn_->setEnabled(true);
            self->stopBtn_->setEnabled(false);
            self->lastResult_ = res;
            self->populateResults(res);
            self->summaryLabel_->setText(
                trText(QStringLiteral("成功 %1 / 失败 %2 · %3 ms"))
                    .arg(res.succeededCount).arg(res.failedCount).arg(res.totalDurationMs));
        }, Qt::QueuedConnection);
    }).detach();
}

void ClusterSqlBroadcastPage::onStopBroadcast() {
    if (cancel_)
        cancel_->store(true);
}

void ClusterSqlBroadcastPage::onExportCsv() {
    if (lastResult_.outcomes.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, trText(QStringLiteral("导出广播结果")), QStringLiteral("cluster-broadcast.csv"),
        trText(QStringLiteral("CSV 文件 (*.csv)")));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    file.write(formatClusterBroadcastCsv(lastResult_).toUtf8());
    file.commit();
}

void ClusterSqlBroadcastPage::onExportJson() {
    if (lastResult_.outcomes.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, trText(QStringLiteral("导出广播结果 JSON")), QStringLiteral("cluster-broadcast.json"),
        trText(QStringLiteral("JSON 文件 (*.json)")));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    file.write(formatClusterBroadcastJson(lastResult_).toUtf8());
    file.commit();
}

void ClusterSqlBroadcastPage::onExportDriftMarkdown() {
    if (lastDrift_.rows.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, trText(QStringLiteral("导出差异报告")), QStringLiteral("cluster-drift.md"),
        trText(QStringLiteral("Markdown 文件 (*.md)")));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    const bool onlyDiff = driftOnlyCheck_ && driftOnlyCheck_->isChecked();
    file.write(formatClusterDriftMarkdown(lastDrift_, onlyDiff).toUtf8());
    file.commit();
}

void ClusterSqlBroadcastPage::populateResults(const ClusterSqlBroadcastResult &result) {
    outcomeTable_->setRowCount(0);
    for (const auto &o : result.outcomes) {
        if (o.targetLabel.isEmpty() && o.endpoint.isEmpty())
            continue;
        const int r = outcomeTable_->rowCount();
        outcomeTable_->insertRow(r);
        const QString status = o.succeeded ? trText(QStringLiteral("成功")) : trText(QStringLiteral("失败"));
        const QString info = o.succeeded
            ? (o.rows.isEmpty() ? trText(QStringLiteral("影响 %1 行")).arg(o.affectedRows)
                                : trText(QStringLiteral("%1 列")).arg(int(o.columns.size())))
            : o.error;
        setRowCells(outcomeTable_, r, QStringList{
            o.targetLabel, o.endpoint, o.role, status,
            QString::number(o.durationMs), QString::number(int(o.rows.size())), info});
    }
    autoFitTableColumns(outcomeTable_);
    if (outcomeTable_->rowCount() > 0) {
        outcomeTable_->selectRow(0);
        showNodeDetail(0);
    }

    QStringList cols{QStringLiteral("_node"), QStringLiteral("_role")};
    QSet<QString> seen;
    for (const auto &o : result.outcomes) {
        for (const QString &c : o.columns) {
            if (!seen.contains(c)) {
                seen.insert(c);
                cols.append(c);
            }
        }
    }
    mergedTable_->clear();
    mergedTable_->setColumnCount(int(cols.size()));
    mergedTable_->setHorizontalHeaderLabels(cols);
    mergedTable_->setRowCount(0);
    for (const auto &o : result.outcomes) {
        if (!o.succeeded)
            continue;
        for (const auto &row : o.rows) {
            const int mr = mergedTable_->rowCount();
            mergedTable_->insertRow(mr);
            QHash<QString, QString> map;
            for (int c = 0; c < int(o.columns.size()) && c < int(row.size()); ++c)
                map.insert(o.columns.at(c), row.at(c).isNull() ? QString{} : row.at(c).toString());
            QStringList cells{o.targetLabel, o.role};
            for (int i = 2; i < int(cols.size()); ++i)
                cells.append(map.value(cols.at(i)));
            setRowCells(mergedTable_, mr, cells);
        }
    }
    autoFitTableColumns(mergedTable_);

    if (driftKeySelect_) {
        const QSignalBlocker blocker(driftKeySelect_);
        driftKeySelect_->clear();
        driftKeySelect_->addItem(trText(QStringLiteral("按行号 (#row)")), -1);
        for (const auto &o : result.outcomes) {
            if (o.succeeded && !o.columns.isEmpty()) {
                for (int i = 0; i < int(o.columns.size()); ++i)
                    driftKeySelect_->addItem(o.columns.at(i), i);
                if (int(o.columns.size()) > 1)
                    driftKeySelect_->setCurrentIndex(1);
                break;
            }
        }
    }
    rebuildDriftView();
}

void ClusterSqlBroadcastPage::rebuildDriftView() {
    if (!driftTable_ || !driftSummaryLabel_)
        return;
    const int keyIdx = driftKeySelect_ ? driftKeySelect_->currentData().toInt() : 0;
    const bool onlyDiff = driftOnlyCheck_ && driftOnlyCheck_->isChecked();
    lastDrift_ = computeClusterBroadcastDrift(lastResult_, keyIdx, -1);

    QStringList headers{lastDrift_.keyColumn.isEmpty() ? trText(QStringLiteral("键")) : lastDrift_.keyColumn,
                        trText(QStringLiteral("状态"))};
    for (const QString &lbl : lastDrift_.nodeLabels)
        headers.append(lbl);
    driftTable_->clear();
    driftTable_->setColumnCount(int(headers.size()));
    driftTable_->setHorizontalHeaderLabels(headers);
    driftTable_->setRowCount(0);

    const auto &colors = activeThemeSpec().colors;
    QColor driftBg(colors.warning);
    driftBg.setAlpha(42);
    const QColor driftFg(colors.danger);

    for (const auto &row : lastDrift_.rows) {
        if (onlyDiff && !row.hasDrift)
            continue;
        const int r = driftTable_->rowCount();
        driftTable_->insertRow(r);
        QStringList cells{row.key, row.hasDrift ? trText(QStringLiteral("存在差异")) : trText(QStringLiteral("一致"))};
        for (const QString &v : row.nodeValues)
            cells.append(v);
        setRowCells(driftTable_, r, cells);
        if (row.hasDrift) {
            for (int c = 0; c < driftTable_->columnCount(); ++c) {
                if (auto *item = driftTable_->item(r, c)) {
                    item->setBackground(driftBg);
                    if (c == 1)
                        item->setForeground(driftFg);
                }
            }
        }
    }

    driftSummaryLabel_->setText(
        trText(QStringLiteral("共 %1 项 · 差异 %2 项 · 一致 %3 项"))
            .arg(lastDrift_.totalKeys).arg(lastDrift_.driftedKeys).arg(lastDrift_.consistentKeys));
    autoFitTableColumns(driftTable_);
}

void ClusterSqlBroadcastPage::showNodeDetail(int row) {
    if (row < 0 || row >= int(lastResult_.outcomes.size()))
        return;
    const auto &o = lastResult_.outcomes.at(row);
    detailTable_->clear();
    if (!o.succeeded || o.columns.isEmpty()) {
        detailTable_->setColumnCount(1);
        detailTable_->setHorizontalHeaderLabels(QStringList{trText(QStringLiteral("详情"))});
        detailTable_->setRowCount(1);
        detailTable_->setItem(0, 0, roItem(o.succeeded ? trText(QStringLiteral("影响 %1 行")).arg(o.affectedRows) : o.error));
        autoFitTableColumns(detailTable_);
        return;
    }
    detailTable_->setColumnCount(int(o.columns.size()));
    detailTable_->setHorizontalHeaderLabels(o.columns);
    detailTable_->setRowCount(int(o.rows.size()));
    for (int r = 0; r < int(o.rows.size()); ++r) {
        const auto &rowData = o.rows.at(r);
        for (int c = 0; c < int(o.columns.size()) && c < int(rowData.size()); ++c)
            detailTable_->setItem(r, c, roItem(rowData.at(c).isNull() ? QString{} : rowData.at(c).toString()));
    }
    autoFitTableColumns(detailTable_);
}

void ClusterSqlBroadcastPage::refreshThemeStyles() {
    polishFlatPanels(cards_);
    if (!lastDrift_.rows.isEmpty())
        rebuildDriftView();
}

} // namespace quesail::ui
