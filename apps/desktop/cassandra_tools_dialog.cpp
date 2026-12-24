// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cassandra_tools_dialog.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <stdexcept>

namespace ui = quesail::ui;

namespace {

QTableWidget *makeDbaTable(const QStringList &headers, QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setHorizontalHeaderLabels(headers);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setAlternatingRowColors(true);
    return table;
}

void setItem(QTableWidget *table, int row, int col, const QString &text) {
    auto *item = new QTableWidgetItem(text);
    table->setItem(row, col, item);
}

QString formatLatency(double ms) {
    return ms >= 0.0 ? QStringLiteral("%1 ms").arg(ms, 0, 'f', 2) : QStringLiteral("—");
}

} // namespace

CassandraToolsDialog::CassandraToolsDialog(quesail::ConnectionProfile profile,
                                           QWidget *parent,
                                           int initialTab,
                                           QString initialKeyspace)
    : QDialog(parent),
      profile_(std::move(profile)),
      initialKeyspace_(initialKeyspace.isEmpty() ? profile_.database : std::move(initialKeyspace)),
      cancel_(quesail::cancellation()) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("cassandraToolsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("Cassandra / ScyllaDB 运维与诊断工具 · %1")).arg(profile_.name));
    resize(980, 680);
    buildUi(initialTab);
    refreshTopology();
}

CassandraToolsDialog::~CassandraToolsDialog() {
    if (cancel_)
        cancel_->store(true);
    if (worker_.joinable())
        worker_.join();
}

void CassandraToolsDialog::buildUi(int initialTab) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    auto *split = new QSplitter(Qt::Vertical, this);
    split->setChildrenCollapsible(false);

    tabs_ = new QTabWidget(split);
    tabs_->setObjectName(QStringLiteral("cassandraToolsTabs"));
    tabs_->addTab(buildTopologyTab(), QStringLiteral("集群拓扑"));
    tabs_->addTab(buildDiagnosticsTab(), QStringLiteral("存储与诊断"));
    tabs_->addTab(buildRbacTab(), QStringLiteral("角色与权限"));
    tabs_->addTab(buildUdtTab(), QStringLiteral("UDT 类型管理"));
    tabs_->addTab(buildCellMetaTab(), QStringLiteral("TTL / Writetime"));
    if (initialTab >= 0 && initialTab < tabs_->count())
        tabs_->setCurrentIndex(initialTab);
    split->addWidget(tabs_);

    auto *logBox = new QWidget(split);
    auto *logLayout = new QVBoxLayout(logBox);
    logLayout->setContentsMargins(0, 0, 0, 0);
    logLayout->setSpacing(4);
    auto *logTitle = new QLabel(QStringLiteral("CQL 预览与执行日志"), logBox);
    logTitle->setProperty("muted", true);
    output_ = new QPlainTextEdit(logBox);
    output_->setObjectName(QStringLiteral("cassandraToolsOutput"));
    output_->setReadOnly(true);
    output_->setMaximumHeight(150);
    logLayout->addWidget(logTitle);
    logLayout->addWidget(output_, 1);
    split->addWidget(logBox);
    split->setSizes({480, 140});
    root->addWidget(split, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(QStringLiteral("就绪"), this);
    statusLabel_->setObjectName(QStringLiteral("cassandraToolsStatus"));
    cancelBtn_ = new ui::PushButton(QStringLiteral("停止"), this);
    cancelBtn_->setEnabled(false);
    closeBtn_ = new ui::PushButton(QStringLiteral("关闭"), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(cancelBtn_);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(cancelBtn_, &QPushButton::clicked, this, [this] {
        if (cancel_)
            cancel_->store(true);
        statusLabel_->setText(QStringLiteral("正在停止"));
    });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::close);
}

QWidget *CassandraToolsDialog::buildTopologyTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    auto *top = new QHBoxLayout;
    clusterSummaryLabel_ = new QLabel(QStringLiteral("点击刷新读取节点拓扑与 Token 分布"), page);
    auto *refreshBtn = new ui::PushButton(QStringLiteral("刷新拓扑"), page);
    refreshBtn->setObjectName(QStringLiteral("cassRefreshTopology"));
    top->addWidget(clusterSummaryLabel_, 1);
    top->addWidget(refreshBtn);
    layout->addLayout(top);

    topologyTable_ = makeDbaTable(
        QStringList{QStringLiteral("节点地址"), QStringLiteral("角色"), QStringLiteral("机房 (DC)"),
                    QStringLiteral("机架 (Rack)"), QStringLiteral("版本"), QStringLiteral("Schema 版本"),
                    QStringLiteral("Token 数"), QStringLiteral("示例 Token")},
        page);
    layout->addWidget(topologyTable_, 1);

    connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshTopology(); });
    return page;
}

QWidget *CassandraToolsDialog::buildDiagnosticsTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    auto *top = new QHBoxLayout;
    diagSummaryLabel_ = new QLabel(QStringLiteral("Zero-JMX 虚拟表诊断（Cassandra 4.0+/5.0+）"), page);
    auto *refreshBtn = new ui::PushButton(QStringLiteral("刷新诊断"), page);
    refreshBtn->setObjectName(QStringLiteral("cassRefreshDiagnostics"));
    top->addWidget(diagSummaryLabel_, 1);
    top->addWidget(refreshBtn);
    layout->addLayout(top);

    auto *split = new QSplitter(Qt::Vertical, page);
    diskTable_ = makeDbaTable(QStringList{QStringLiteral("Keyspace"), QStringLiteral("表"), QStringLiteral("磁盘占用 (MiB)")}, split);
    taskTable_ = makeDbaTable(QStringList{QStringLiteral("任务 ID"), QStringLiteral("Keyspace"), QStringLiteral("表"),
                                          QStringLiteral("类型"), QStringLiteral("进度"), QStringLiteral("总量"), QStringLiteral("单位")}, split);
    poolTable_ = makeDbaTable(QStringList{QStringLiteral("线程池"), QStringLiteral("运行中"), QStringLiteral("待处理"),
                                          QStringLiteral("阻塞"), QStringLiteral("已完成")}, split);
    split->addWidget(diskTable_);
    split->addWidget(taskTable_);
    split->addWidget(poolTable_);
    layout->addWidget(split, 1);

    connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshDiagnostics(); });
    return page;
}

QWidget *CassandraToolsDialog::buildRbacTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    auto *top = new QHBoxLayout;
    auto *refreshBtn = new ui::PushButton(QStringLiteral("刷新角色与权限"), page);
    refreshBtn->setObjectName(QStringLiteral("cassRefreshRbac"));
    top->addStretch();
    top->addWidget(refreshBtn);
    layout->addLayout(top);

    auto *tablesSplit = new QSplitter(Qt::Horizontal, page);
    rolesTable_ = makeDbaTable(QStringList{QStringLiteral("角色"), QStringLiteral("可登录"), QStringLiteral("超级用户")}, tablesSplit);
    permsTable_ = makeDbaTable(QStringList{QStringLiteral("角色"), QStringLiteral("资源"), QStringLiteral("权限")}, tablesSplit);
    tablesSplit->addWidget(rolesTable_);
    tablesSplit->addWidget(permsTable_);
    tablesSplit->setSizes({300, 560});
    layout->addWidget(tablesSplit, 1);

    auto *form = new QFormLayout;
    roleNameInput_ = new ui::TextInput(page);
    roleNameInput_->setPlaceholderText(QStringLiteral("例如 app_reader"));
    auto *roleFlags = new QHBoxLayout;
    roleLoginCheck_ = new ui::CheckBox(QStringLiteral("允许登录"), page);
    roleLoginCheck_->setChecked(true);
    roleSuperCheck_ = new ui::CheckBox(QStringLiteral("超级用户"), page);
    roleFlags->addWidget(roleLoginCheck_);
    roleFlags->addWidget(roleSuperCheck_);
    roleFlags->addStretch();
    form->addRow(QStringLiteral("角色名称"), roleNameInput_);
    form->addRow(QStringLiteral("角色属性"), roleFlags);

    auto *permRow = new QHBoxLayout;
    permActionSelect_ = new ui::Select(page);
    permActionSelect_->addItem(QStringLiteral("GRANT"), true);
    permActionSelect_->addItem(QStringLiteral("REVOKE"), false);
    permSelect_ = new ui::Select(page);
    permSelect_->addItems(QStringList{QStringLiteral("SELECT"), QStringLiteral("MODIFY"), QStringLiteral("CREATE"),
                                      QStringLiteral("ALTER"), QStringLiteral("DROP"), QStringLiteral("DESCRIBE"),
                                      QStringLiteral("AUTHORIZE"), QStringLiteral("EXECUTE"), QStringLiteral("ALL PERMISSIONS")});
    permScopeSelect_ = new ui::Select(page);
    permScopeSelect_->addItem(QStringLiteral("键空间"), QStringLiteral("keyspace"));
    permScopeSelect_->addItem(QStringLiteral("指定表"), QStringLiteral("table"));
    permScopeSelect_->addItem(QStringLiteral("全部键空间"), QStringLiteral("all_keyspaces"));
    permKsInput_ = new ui::TextInput(page);
    permKsInput_->setPlaceholderText(QStringLiteral("keyspace"));
    permKsInput_->setText(initialKeyspace_);
    permTableInput_ = new ui::TextInput(page);
    permTableInput_->setPlaceholderText(QStringLiteral("table"));
    permRow->addWidget(permActionSelect_);
    permRow->addWidget(permSelect_);
    permRow->addWidget(permScopeSelect_);
    permRow->addWidget(permKsInput_);
    permRow->addWidget(permTableInput_);
    form->addRow(QStringLiteral("权限操作"), permRow);
    layout->addLayout(form);

    auto *btns = new QHBoxLayout;
    auto *previewRoleBtn = new ui::PushButton(QStringLiteral("预览创建角色"), page);
    auto *dropRoleBtn = new ui::PushButton(QStringLiteral("删除角色"), page);
    auto *previewPermBtn = new ui::PushButton(QStringLiteral("预览授权 SQL"), page);
    auto *execPermBtn = new ui::PushButton(QStringLiteral("执行授权 SQL"), page);
    btns->addWidget(previewRoleBtn);
    btns->addWidget(dropRoleBtn);
    btns->addStretch();
    btns->addWidget(previewPermBtn);
    btns->addWidget(execPermBtn);
    layout->addLayout(btns);

    connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshRbac(); });
    connect(previewRoleBtn, &QPushButton::clicked, this, [this] {
        try {
            appendLog(quesail::buildCassandraCreateRoleSql(roleNameInput_->text(), roleLoginCheck_->isChecked(), roleSuperCheck_->isChecked()));
        } catch (const std::exception &e) { appendLog(QString::fromUtf8(e.what())); }
    });
    connect(dropRoleBtn, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = quesail::buildCassandraDropRoleSql(roleNameInput_->text());
            executePreviewedSql(sql, QStringLiteral("删除角色"), [this] { refreshRbac(); });
        } catch (const std::exception &e) { appendLog(QString::fromUtf8(e.what())); }
    });
    const auto buildPermSql = [this] {
        return quesail::buildCassandraGrantRevokeSql(
            permActionSelect_->currentData().toBool(),
            permSelect_->currentText(),
            permScopeSelect_->currentData().toString(),
            permKsInput_->text(),
            permTableInput_->text(),
            roleNameInput_->text());
    };
    connect(previewPermBtn, &QPushButton::clicked, this, [this, buildPermSql] {
        try { appendLog(buildPermSql()); } catch (const std::exception &e) { appendLog(QString::fromUtf8(e.what())); }
    });
    connect(execPermBtn, &QPushButton::clicked, this, [this, buildPermSql] {
        try { executePreviewedSql(buildPermSql(), QStringLiteral("更新角色权限"), [this] { refreshRbac(); }); }
        catch (const std::exception &e) { appendLog(QString::fromUtf8(e.what())); }
    });
    return page;
}

QWidget *CassandraToolsDialog::buildUdtTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    auto *top = new QHBoxLayout;
    udtKsInput_ = new ui::TextInput(page);
    udtKsInput_->setPlaceholderText(QStringLiteral("输入 Keyspace 名称"));
    udtKsInput_->setText(initialKeyspace_);
    auto *refreshBtn = new ui::PushButton(QStringLiteral("刷新 UDT"), page);
    refreshBtn->setObjectName(QStringLiteral("cassRefreshUdts"));
    top->addWidget(new QLabel(QStringLiteral("Keyspace"), page));
    top->addWidget(udtKsInput_, 1);
    top->addWidget(refreshBtn);
    layout->addLayout(top);

    udtTable_ = makeDbaTable(QStringList{QStringLiteral("UDT 名称"), QStringLiteral("字段定义")}, page);
    layout->addWidget(udtTable_, 1);

    auto *form = new QFormLayout;
    udtNameInput_ = new ui::TextInput(page);
    udtNameInput_->setPlaceholderText(QStringLiteral("例如 address"));
    udtFieldsInput_ = new QPlainTextEdit(page);
    udtFieldsInput_->setMaximumHeight(72);
    udtFieldsInput_->setPlaceholderText(QStringLiteral("每行一个字段定义：city text"));
    auto *alterRow = new QHBoxLayout;
    udtAlterFieldInput_ = new ui::TextInput(page);
    udtAlterFieldInput_->setPlaceholderText(QStringLiteral("字段名（新增 / 原名）"));
    udtAlterValueInput_ = new ui::TextInput(page);
    udtAlterValueInput_->setPlaceholderText(QStringLiteral("类型（新增）或新字段名（重命名）"));
    alterRow->addWidget(udtAlterFieldInput_);
    alterRow->addWidget(udtAlterValueInput_);
    form->addRow(QStringLiteral("UDT 名称"), udtNameInput_);
    form->addRow(QStringLiteral("字段列表"), udtFieldsInput_);
    form->addRow(QStringLiteral("修改字段"), alterRow);
    layout->addLayout(form);

    auto *btns = new QHBoxLayout;
    auto *createBtn = new ui::PushButton(QStringLiteral("创建 UDT"), page);
    auto *addFieldBtn = new ui::PushButton(QStringLiteral("新增字段"), page);
    auto *renameFieldBtn = new ui::PushButton(QStringLiteral("重命名字段"), page);
    auto *dropBtn = new ui::PushButton(QStringLiteral("删除 UDT"), page);
    btns->addWidget(createBtn);
    btns->addWidget(addFieldBtn);
    btns->addWidget(renameFieldBtn);
    btns->addStretch();
    btns->addWidget(dropBtn);
    layout->addLayout(btns);

    connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshUdts(); });
    connect(udtTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *item = udtTable_->item(row, 0))
            udtNameInput_->setText(item->text());
    });
    connect(createBtn, &QPushButton::clicked, this, [this] {
        try {
            QVector<quesail::CassandraUdtField> fields;
            const QStringList lines = udtFieldsInput_->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString &line : lines) {
                const QString trimmed = line.trimmed();
                const int sp = trimmed.indexOf(QLatin1Char(' '));
                if (sp <= 0)
                    throw std::runtime_error("UDT 字段行格式应为：字段名 类型");
                fields.append({trimmed.left(sp).trimmed(), trimmed.mid(sp + 1).trimmed()});
            }
            const QString sql = quesail::buildCassandraCreateTypeSql(udtKsInput_->text(), udtNameInput_->text(), fields);
            executePreviewedSql(sql, QStringLiteral("创建 UDT"), [this] { refreshUdts(); });
        } catch (const std::exception &e) { appendLog(QString::fromUtf8(e.what())); }
    });
    connect(addFieldBtn, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = quesail::buildCassandraAlterTypeAddFieldSql(
                udtKsInput_->text(), udtNameInput_->text(), udtAlterFieldInput_->text(), udtAlterValueInput_->text());
            executePreviewedSql(sql, QStringLiteral("新增 UDT 字段"), [this] { refreshUdts(); });
        } catch (const std::exception &e) { appendLog(QString::fromUtf8(e.what())); }
    });
    connect(renameFieldBtn, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = quesail::buildCassandraAlterTypeRenameFieldSql(
                udtKsInput_->text(), udtNameInput_->text(), udtAlterFieldInput_->text(), udtAlterValueInput_->text());
            executePreviewedSql(sql, QStringLiteral("重命名 UDT 字段"), [this] { refreshUdts(); });
        } catch (const std::exception &e) { appendLog(QString::fromUtf8(e.what())); }
    });
    connect(dropBtn, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = quesail::buildCassandraDropTypeSql(udtKsInput_->text(), udtNameInput_->text());
            executePreviewedSql(sql, QStringLiteral("删除 UDT"), [this] { refreshUdts(); });
        } catch (const std::exception &e) { appendLog(QString::fromUtf8(e.what())); }
    });
    return page;
}

QWidget *CassandraToolsDialog::buildCellMetaTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    auto *form = new QFormLayout;
    metaKsInput_ = new ui::TextInput(page);
    metaKsInput_->setText(initialKeyspace_);
    metaTableInput_ = new ui::TextInput(page);
    metaTableInput_->setPlaceholderText(QStringLiteral("例如 users"));
    metaPkColsInput_ = new ui::TextInput(page);
    metaPkColsInput_->setPlaceholderText(QStringLiteral("id（复合主键用逗号分隔）"));
    metaPkValsInput_ = new ui::TextInput(page);
    metaPkValsInput_->setPlaceholderText(QStringLiteral("与主键列一一对应，逗号分隔"));
    metaTargetColsInput_ = new ui::TextInput(page);
    metaTargetColsInput_->setPlaceholderText(QStringLiteral("name,email"));
    metaTtlInput_ = new ui::NumberInput(page);
    metaTtlInput_->setRange(1, 630720000);
    metaTtlInput_->setValue(86400);
    form->addRow(QStringLiteral("Keyspace"), metaKsInput_);
    form->addRow(QStringLiteral("表名"), metaTableInput_);
    form->addRow(QStringLiteral("主键列名"), metaPkColsInput_);
    form->addRow(QStringLiteral("主键值"), metaPkValsInput_);
    form->addRow(QStringLiteral("待检视列"), metaTargetColsInput_);
    form->addRow(QStringLiteral("写入 TTL（秒）"), metaTtlInput_);
    layout->addLayout(form);

    auto *btns = new QHBoxLayout;
    auto *queryBtn = new ui::PushButton(QStringLiteral("查询 TTL / Writetime"), page);
    auto *genTtlBtn = new ui::PushButton(QStringLiteral("生成 USING TTL 更新 SQL"), page);
    btns->addWidget(queryBtn);
    btns->addWidget(genTtlBtn);
    btns->addStretch();
    layout->addLayout(btns);

    metaTable_ = makeDbaTable(QStringList{QStringLiteral("列名"), QStringLiteral("剩余 TTL（秒）"),
                                          QStringLiteral("WRITETIME（微秒）"), QStringLiteral("写入时间 (UTC)")}, page);
    layout->addWidget(metaTable_, 1);

    connect(queryBtn, &QPushButton::clicked, this, [this] { inspectCellMeta(); });
    connect(genTtlBtn, &QPushButton::clicked, this, [this] {
        const QString ks = metaKsInput_->text().trimmed();
        const QString tbl = metaTableInput_->text().trimmed();
        const QStringList pkCols = metaPkColsInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
        const QStringList cols = metaTargetColsInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (ks.isEmpty() || tbl.isEmpty() || pkCols.isEmpty() || cols.isEmpty()) {
            appendLog(QStringLiteral("请填写 Keyspace、表名、主键列名和目标列。"));
            return;
        }
        QStringList sets;
        for (const QString &c : cols)
            sets << QStringLiteral("%1 = <value>").arg(c.trimmed());
        QStringList wheres;
        for (const QString &p : pkCols)
            wheres << QStringLiteral("%1 = <pk>").arg(p.trimmed());
        appendLog(QStringLiteral("UPDATE %1.%2 USING TTL %3 SET %4 WHERE %5;")
                      .arg(ks, tbl, QString::number(metaTtlInput_->value()),
                           sets.join(QStringLiteral(", ")), wheres.join(QStringLiteral(" AND "))));
    });
    return page;
}

void CassandraToolsDialog::setBusy(bool busy, const QString &status) {
    running_.store(busy);
    cancelBtn_->setEnabled(busy);
    if (!status.isEmpty())
        statusLabel_->setText(status);
}

void CassandraToolsDialog::appendLog(const QString &text) {
    if (!text.trimmed().isEmpty())
        output_->appendPlainText(text);
}

void CassandraToolsDialog::runTask(const QString &label,
                                   std::function<void(const quesail::Cancellation &)> work) {
    if (running_.load())
        return;
    if (worker_.joinable())
        worker_.join();
    cancel_ = quesail::cancellation();
    setBusy(true, quesail::trText(QStringLiteral("正在执行：%1")).arg(label));
    const auto token = cancel_;
    QPointer<CassandraToolsDialog> self(this);
    worker_ = std::thread([self, token, label, work = std::move(work)] {
        try {
            work(token);
        } catch (const std::exception &ex) {
            const QString msg = QString::fromUtf8(ex.what());
            QMetaObject::invokeMethod(self, [self, msg] {
                if (!self) return;
                self->appendLog(msg);
                self->setBusy(false, msg);
            }, Qt::QueuedConnection);
            return;
        }
        QMetaObject::invokeMethod(self, [self, label] {
            if (!self) return;
            self->setBusy(false, quesail::trText(QStringLiteral("完成：%1")).arg(label));
        }, Qt::QueuedConnection);
    });
}

void CassandraToolsDialog::refreshTopology() {
    const auto profile = profile_;
    QPointer<CassandraToolsDialog> self(this);
    runTask(QStringLiteral("刷新拓扑"), [self, profile](const quesail::Cancellation &cancel) {
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = quesail::connectDatabase(target);
        const auto report = quesail::readCassandraTopology(*db, cancel);
        QMetaObject::invokeMethod(self, [self, report] {
            if (!self) return;
            self->topologyTable_->setRowCount(0);
            for (const auto &n : report.nodes) {
                const int r = self->topologyTable_->rowCount();
                self->topologyTable_->insertRow(r);
                setItem(self->topologyTable_, r, 0, n.address);
                setItem(self->topologyTable_, r, 1, n.role);
                setItem(self->topologyTable_, r, 2, n.dataCenter);
                setItem(self->topologyTable_, r, 3, n.rack);
                setItem(self->topologyTable_, r, 4, n.releaseVersion);
                setItem(self->topologyTable_, r, 5, n.schemaVersion.left(13));
                setItem(self->topologyTable_, r, 6, QString::number(n.tokenCount));
                setItem(self->topologyTable_, r, 7, n.sampleToken);
            }
            self->clusterSummaryLabel_->setText(
                quesail::trText(QStringLiteral("集群：%1 · 节点数：%2 · Schema：%3"))
                    .arg(report.clusterName.isEmpty() ? QStringLiteral("—") : report.clusterName)
                    .arg(int(report.nodes.size()))
                    .arg(report.schemaConsistent ? QStringLiteral("一致") : QStringLiteral("存在分歧")));
            for (const QString &w : report.warnings)
                self->appendLog(w);
        }, Qt::QueuedConnection);
    });
}

void CassandraToolsDialog::refreshDiagnostics() {
    const auto profile = profile_;
    QPointer<CassandraToolsDialog> self(this);
    runTask(QStringLiteral("刷新诊断"), [self, profile](const quesail::Cancellation &cancel) {
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = quesail::connectDatabase(target);
        const auto report = quesail::readCassandraDiagnostics(*db, cancel);
        QMetaObject::invokeMethod(self, [self, report] {
            if (!self) return;
            self->diagSummaryLabel_->setText(
                quesail::trText(QStringLiteral("客户端：%1 · 读 P99：%2 · 写 P99：%3 · 墓碑扫描：%4（峰值 %5）"))
                    .arg(report.clientCount)
                    .arg(formatLatency(report.readLatencyP99Ms), formatLatency(report.writeLatencyP99Ms))
                    .arg(report.tombstoneCount)
                    .arg(report.tombstoneMax));
            self->diskTable_->setRowCount(0);
            for (const auto &d : report.diskUsage) {
                const int r = self->diskTable_->rowCount();
                self->diskTable_->insertRow(r);
                setItem(self->diskTable_, r, 0, d.keyspace);
                setItem(self->diskTable_, r, 1, d.table);
                setItem(self->diskTable_, r, 2, d.mebibytes);
            }
            self->taskTable_->setRowCount(0);
            for (const auto &t : report.sstableTasks) {
                const int r = self->taskTable_->rowCount();
                self->taskTable_->insertRow(r);
                setItem(self->taskTable_, r, 0, t.taskId);
                setItem(self->taskTable_, r, 1, t.keyspace);
                setItem(self->taskTable_, r, 2, t.table);
                setItem(self->taskTable_, r, 3, t.kind);
                setItem(self->taskTable_, r, 4, t.progress);
                setItem(self->taskTable_, r, 5, t.total);
                setItem(self->taskTable_, r, 6, t.unit);
            }
            self->poolTable_->setRowCount(0);
            for (const auto &p : report.threadPools) {
                const int r = self->poolTable_->rowCount();
                self->poolTable_->insertRow(r);
                setItem(self->poolTable_, r, 0, p.name);
                setItem(self->poolTable_, r, 1, QString::number(p.active));
                setItem(self->poolTable_, r, 2, QString::number(p.pending));
                setItem(self->poolTable_, r, 3, QString::number(p.blocked));
                setItem(self->poolTable_, r, 4, QString::number(p.completed));
            }
            for (const QString &w : report.warnings)
                self->appendLog(w);
        }, Qt::QueuedConnection);
    });
}

void CassandraToolsDialog::refreshRbac() {
    const auto profile = profile_;
    QPointer<CassandraToolsDialog> self(this);
    runTask(QStringLiteral("刷新角色与权限"), [self, profile](const quesail::Cancellation &cancel) {
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = quesail::connectDatabase(target);
        QVector<quesail::CassandraRoleEntry> roles;
        QVector<quesail::CassandraPermissionEntry> perms;
        QStringList warnings;
        quesail::readCassandraRolesAndPermissions(*db, cancel, roles, perms, warnings);
        QMetaObject::invokeMethod(self, [self, roles, perms, warnings] {
            if (!self) return;
            self->rolesTable_->setRowCount(0);
            for (const auto &r : roles) {
                const int idx = self->rolesTable_->rowCount();
                self->rolesTable_->insertRow(idx);
                setItem(self->rolesTable_, idx, 0, r.name);
                setItem(self->rolesTable_, idx, 1, r.canLogin ? QStringLiteral("是") : QStringLiteral("否"));
                setItem(self->rolesTable_, idx, 2, r.isSuperuser ? QStringLiteral("是") : QStringLiteral("否"));
            }
            self->permsTable_->setRowCount(0);
            for (const auto &p : perms) {
                const int idx = self->permsTable_->rowCount();
                self->permsTable_->insertRow(idx);
                setItem(self->permsTable_, idx, 0, p.role.isEmpty() ? p.username : p.role);
                setItem(self->permsTable_, idx, 1, p.resource);
                setItem(self->permsTable_, idx, 2, p.permission);
            }
            for (const QString &w : warnings)
                self->appendLog(w);
        }, Qt::QueuedConnection);
    });
}

void CassandraToolsDialog::refreshUdts() {
    const auto profile = profile_;
    const QString ks = udtKsInput_->text().trimmed();
    QPointer<CassandraToolsDialog> self(this);
    runTask(QStringLiteral("刷新 UDT"), [self, profile, ks](const quesail::Cancellation &cancel) {
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = quesail::connectDatabase(target);
        QStringList warnings;
        const auto udts = quesail::readCassandraUdts(*db, ks, cancel, warnings);
        QMetaObject::invokeMethod(self, [self, udts, warnings] {
            if (!self) return;
            self->udtTable_->setRowCount(0);
            for (const auto &u : udts) {
                QStringList defs;
                for (const auto &f : u.fields)
                    defs << QStringLiteral("%1 %2").arg(f.name, f.type);
                const int idx = self->udtTable_->rowCount();
                self->udtTable_->insertRow(idx);
                setItem(self->udtTable_, idx, 0, u.name);
                setItem(self->udtTable_, idx, 1, defs.join(QStringLiteral(", ")));
            }
            for (const QString &w : warnings)
                self->appendLog(w);
        }, Qt::QueuedConnection);
    });
}

void CassandraToolsDialog::inspectCellMeta() {
    const auto profile = profile_;
    const QString ks = metaKsInput_->text().trimmed();
    const QString tbl = metaTableInput_->text().trimmed();
    QStringList pkCols, targetCols;
    QVector<QVariant> pkVals;
    for (const QString &s : metaPkColsInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts))
        pkCols << s.trimmed();
    for (const QString &s : metaPkValsInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts))
        pkVals << s.trimmed();
    for (const QString &s : metaTargetColsInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts))
        targetCols << s.trimmed();
    QPointer<CassandraToolsDialog> self(this);
    runTask(QStringLiteral("查询 TTL / Writetime"), [self, profile, ks, tbl, pkCols, pkVals, targetCols](const quesail::Cancellation &cancel) {
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = quesail::connectDatabase(target);
        QString err;
        const auto rows = quesail::readCassandraRowCellMeta(*db, ks, tbl, pkCols, pkVals, targetCols, cancel, err);
        QMetaObject::invokeMethod(self, [self, rows, err] {
            if (!self) return;
            self->metaTable_->setRowCount(0);
            if (!err.isEmpty()) {
                self->appendLog(err);
                return;
            }
            for (const auto &entry : rows) {
                const int r = self->metaTable_->rowCount();
                self->metaTable_->insertRow(r);
                setItem(self->metaTable_, r, 0, entry.column);
                setItem(self->metaTable_, r, 1, entry.ttlSeconds.isEmpty() ? QStringLiteral("永久") : entry.ttlSeconds);
                setItem(self->metaTable_, r, 2, entry.writeTimeUs);
                setItem(self->metaTable_, r, 3, entry.writeTimeUtc);
            }
        }, Qt::QueuedConnection);
    });
}

void CassandraToolsDialog::executePreviewedSql(const QString &sql,
                                               const QString &label,
                                               std::function<void()> onSuccess) {
    appendLog(sql);
    const auto profile = profile_;
    QPointer<CassandraToolsDialog> self(this);
    runTask(label, [self, profile, sql, onSuccess = std::move(onSuccess)](const quesail::Cancellation &cancel) {
        const QString err = quesail::executeCassandraDbaSql(profile, sql, cancel);
        QMetaObject::invokeMethod(self, [self, err, onSuccess] {
            if (!self) return;
            if (!err.isEmpty()) {
                self->appendLog(err);
            } else {
                self->appendLog(QStringLiteral("执行成功。"));
                if (onSuccess)
                    onSuccess();
            }
        }, Qt::QueuedConnection);
    });
}
