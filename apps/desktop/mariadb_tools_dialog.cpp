// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"
#include "mariadb_tools_dialog.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mariadb_backup.hpp"
#include "quesail/mariadb_migration.hpp"
#include "quesail/mariadb_ops.hpp"
#include "quesail/mariadb_rbac.hpp"
#include "quesail/mariadb_table_features.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTabWidget>
#include <QThread>
#include <QVBoxLayout>
#include <exception>

namespace {

QString formatTemporalTablesReport(const QVector<quesail::MariaDbTemporalTableInfo> &tables) {
    if (tables.isEmpty())
        return quesail::trText(QStringLiteral("未发现 SYSTEM VERSIONED 时态表。"));
    QStringList lines;
    lines << quesail::trText(QStringLiteral("共发现 %1 张时态表：")).arg(int(tables.size()));
    for (const auto &t : tables) {
        lines << QStringLiteral("- %1.%2 | engine=%3 | rows=%4 | data=%5 B | index=%6 B | %7")
                     .arg(t.schema, t.tableName, t.engine)
                     .arg(t.tableRows)
                     .arg(t.dataBytes)
                     .arg(t.indexBytes)
                     .arg(t.createOptions);
    }
    return lines.join(QLatin1Char('\n'));
}

QString formatGaleraReport(const quesail::MariaDbGaleraStatus &g) {
    if (!g.enabled)
        return quesail::trText(QStringLiteral("Galera 集群：未启用（wsrep_on != ON）"));
    QStringList lines;
    lines << quesail::trText(QStringLiteral("Galera 集群状态："));
    lines << QStringLiteral("  wsrep_cluster_name: %1").arg(g.clusterName);
    lines << QStringLiteral("  wsrep_cluster_size: %1").arg(g.clusterSize);
    lines << QStringLiteral("  wsrep_cluster_status: %1").arg(g.clusterStatus);
    lines << QStringLiteral("  wsrep_local_state: %1 (%2)").arg(g.localState, g.localStateComment);
    lines << QStringLiteral("  wsrep_ready / connected: %1 / %2")
                 .arg(g.ready ? QStringLiteral("ON") : QStringLiteral("OFF"),
                      g.connected ? QStringLiteral("ON") : QStringLiteral("OFF"));
    lines << QStringLiteral("  wsrep_flow_control_paused: %1").arg(QString::number(g.flowControlPaused, 'f', 4));
    lines << QStringLiteral("  wsrep_cert_deps_distance: %1").arg(g.certDepsDistance);
    if (!g.incomingAddresses.isEmpty())
        lines << QStringLiteral("  wsrep_incoming_addresses: %1").arg(g.incomingAddresses);
    if (!g.providerVersion.isEmpty())
        lines << QStringLiteral("  wsrep_provider_version: %1").arg(g.providerVersion);
    return lines.join(QLatin1Char('\n'));
}

QString formatReplicaChannelsReport(const QVector<quesail::MariaDbReplicaChannel> &channels) {
    if (channels.isEmpty())
        return quesail::trText(QStringLiteral("未配置多源或主从复制通道。"));
    QStringList lines;
    lines << quesail::trText(QStringLiteral("共发现 %1 条复制通道：")).arg(int(channels.size()));
    for (const auto &ch : channels) {
        const QString name = ch.connectionName.isEmpty() ? QStringLiteral("(default)") : ch.connectionName;
        lines << QStringLiteral("- [%1] %2:%3 | IO=%4 | SQL=%5 | Behind=%6")
                     .arg(name, ch.masterHost)
                     .arg(ch.masterPort)
                     .arg(ch.slaveIoRunning, ch.slaveSqlRunning, ch.secondsBehindMaster);
        if (!ch.gtidIoPos.isEmpty())
            lines << QStringLiteral("    GTID_IO_POS: %1").arg(ch.gtidIoPos);
        if (!ch.lastError.isEmpty())
            lines << QStringLiteral("    ERROR: %1").arg(ch.lastError);
    }
    return lines.join(QLatin1Char('\n'));
}

QString formatStorageReport(const quesail::MariaDbStorageEngineReport &r,
                            const quesail::MariaDbEitsStats &eits) {
    QStringList lines;
    lines << quesail::trText(QStringLiteral("服务端版本：%1")).arg(r.serverVersion);
    if (r.innodbHitRatio >= 0.0) {
        lines << quesail::trText(QStringLiteral("InnoDB 缓冲池命中率：%1%（reads=%2 / req=%3）"))
                     .arg(QString::number(r.innodbHitRatio, 'f', 2))
                     .arg(r.innodbBufferPoolReads)
                     .arg(r.innodbBufferPoolReadRequests);
    }
    if (r.ariaHitRatio >= 0.0) {
        lines << quesail::trText(QStringLiteral("Aria Pagecache 命中率：%1%（reads=%2 / req=%3）"))
                     .arg(QString::number(r.ariaHitRatio, 'f', 2))
                     .arg(r.ariaPagecacheReads)
                     .arg(r.ariaPagecacheReadRequests);
    }
    if (r.threadpoolThreads > 0) {
        lines << quesail::trText(QStringLiteral("线程池：总线程=%1，空闲=%2"))
                     .arg(r.threadpoolThreads)
                     .arg(r.threadpoolIdleThreads);
    }
    lines << quesail::trText(QStringLiteral("EITS 统计：use_stat_tables=%1")).arg(eits.useStatTables);
    if (eits.tableStatsAccessible) {
        lines << QStringLiteral("  table_stats=%1, column_stats=%2, index_stats=%3")
                     .arg(eits.tableStatsCount)
                     .arg(eits.columnStatsCount)
                     .arg(eits.indexStatsCount);
    } else if (!eits.note.isEmpty()) {
        lines << QStringLiteral("  (%1)").arg(eits.note);
    }
    lines << QString();
    lines << quesail::trText(QStringLiteral("存储引擎 (%1)：")).arg(int(r.engines.size()));
    for (const auto &e : r.engines)
        lines << QStringLiteral("  - %1 [%2] %3").arg(e.name, e.status, e.comment);
    lines << QString();
    lines << quesail::trText(QStringLiteral("已激活插件 (%1)：")).arg(int(r.activePlugins.size()));
    for (const auto &p : r.activePlugins)
        lines << QStringLiteral("  - %1 (%2 v%3)").arg(p.name, p.type, p.version);
    return lines.join(QLatin1Char('\n'));
}

QString formatSqlModeAndRolesReport(const quesail::MariaDbSqlModeInfo &info) {
    QStringList lines;
    lines << quesail::trText(QStringLiteral("当前 sql_mode：%1")).arg(info.sqlMode);
    lines << quesail::trText(QStringLiteral("ORACLE 兼容模式：%1"))
                 .arg(info.oracleModeActive ? quesail::trText(QStringLiteral("已启用")) : quesail::trText(QStringLiteral("未启用")));
    lines << QStringLiteral("ANSI_QUOTES: %1 | STRICT_TRANS_TABLES: %2")
                 .arg(info.ansiQuotesActive ? QStringLiteral("ON") : QStringLiteral("OFF"),
                      info.strictTransTablesActive ? QStringLiteral("ON") : QStringLiteral("OFF"));
    lines << QString();
    lines << quesail::trText(QStringLiteral("角色授权映射 (%1)：")).arg(int(info.roleMappings.size()));
    for (const auto &rm : info.roleMappings) {
        const QString userPart = rm.host.isEmpty() ? rm.user : (rm.user + QLatin1Char('@') + rm.host);
        lines << QStringLiteral("  - %1 -> %2%3")
                     .arg(rm.role, userPart, rm.adminOption ? QStringLiteral(" [ADMIN]") : QString());
    }
    lines << QString();
    lines << quesail::trText(QStringLiteral("Oracle 模式程序包 (%1)：")).arg(int(info.packages.size()));
    for (const auto &pkg : info.packages)
        lines << QStringLiteral("  - %1.%2 (%3)").arg(pkg.schema, pkg.name, pkg.type);
    if (!info.note.isEmpty()) {
        lines << QString();
        lines << info.note;
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

MariaDbToolsDialog::MariaDbToolsDialog(quesail::ConnectionProfile profile,
                                       const QString &initialDatabase,
                                       QWidget *parent)
    : QDialog(parent),
      profile_(std::move(profile)),
      initialDatabase_(initialDatabase.isEmpty() ? profile_.database : initialDatabase),
      cancel_(quesail::cancellation()) {
    setObjectName(QStringLiteral("mariaDbToolsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("MariaDB 运维与诊断工具 - %1")).arg(profile_.name));
    setAttribute(Qt::WA_DeleteOnClose, true);
    resize(820, 600);
    buildUi();
}

MariaDbToolsDialog::~MariaDbToolsDialog() {
    if (cancel_)
        cancel_->store(true);
}

void MariaDbToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    tabs_ = new QTabWidget(this);

    // Tab 1: Temporal tables & time-travel
    auto *temporalTab = new QWidget(tabs_);
    auto *temporalLayout = new QVBoxLayout(temporalTab);
    temporalLayout->setContentsMargins(12, 12, 12, 12);
    temporalLayout->setSpacing(10);

    auto *tForm = new QFormLayout;
    auto *schemaRow = new QHBoxLayout;
    temporalSchema_ = new quesail::ui::TextInput(temporalTab);
    temporalSchema_->setText(initialDatabase_);
    temporalSchema_->setPlaceholderText(quesail::trText(QStringLiteral("留空扫描全部业务库")));
    auto *listTemporalBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新时态表")), temporalTab);
    schemaRow->addWidget(temporalSchema_, 1);
    schemaRow->addWidget(listTemporalBtn);
    tForm->addRow(quesail::trText(QStringLiteral("数据库")), schemaRow);

    temporalTable_ = new quesail::ui::TextInput(temporalTab);
    temporalTable_->setPlaceholderText(quesail::trText(QStringLiteral("输入表名")));
    tForm->addRow(quesail::trText(QStringLiteral("表名")), temporalTable_);

    timeTravelMode_ = new quesail::ui::Select(temporalTab);
    timeTravelMode_->addItem(quesail::trText(QStringLiteral("AS OF 时间点")), int(quesail::MariaDbTimeTravelMode::AsOf));
    timeTravelMode_->addItem(quesail::trText(QStringLiteral("BETWEEN 时间范围")), int(quesail::MariaDbTimeTravelMode::Between));
    timeTravelMode_->addItem(quesail::trText(QStringLiteral("FROM ... TO 时间范围")), int(quesail::MariaDbTimeTravelMode::FromTo));
    timeTravelMode_->addItem(quesail::trText(QStringLiteral("ALL 全部历史")), int(quesail::MariaDbTimeTravelMode::All));
    tForm->addRow(quesail::trText(QStringLiteral("时间旅行模式")), timeTravelMode_);

    auto *tsRow = new QHBoxLayout;
    tsFrom_ = new quesail::ui::TextInput(temporalTab);
    tsFrom_->setPlaceholderText(quesail::trText(QStringLiteral("起始时间戳，例如 2026-01-01 00:00:00")));
    tsTo_ = new quesail::ui::TextInput(temporalTab);
    tsTo_->setPlaceholderText(quesail::trText(QStringLiteral("结束时间戳（范围模式使用）")));
    tsRow->addWidget(tsFrom_, 1);
    tsRow->addWidget(tsTo_, 1);
    tForm->addRow(quesail::trText(QStringLiteral("时间戳")), tsRow);
    temporalLayout->addLayout(tForm);

    auto *tBtns = new QHBoxLayout;
    auto *genQueryBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成查询 SQL")), temporalTab);
    auto *runQueryBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行时间旅行查询")), temporalTab);
    auto *copyQueryBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制查询 SQL")), temporalTab);
    auto *enableVerBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("启用系统版本控制")), temporalTab);
    auto *delHistBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("清理历史版本")), temporalTab);
    tBtns->addWidget(genQueryBtn);
    tBtns->addWidget(runQueryBtn);
    tBtns->addWidget(copyQueryBtn);
    tBtns->addWidget(enableVerBtn);
    tBtns->addWidget(delHistBtn);
    tBtns->addStretch(1);
    temporalLayout->addLayout(tBtns);
    tabs_->addTab(temporalTab, quesail::trText(QStringLiteral("时态表与时间旅行")));

    // Tab 2: Galera cluster & multi-source replication
    auto *clusterTab = new QWidget(tabs_);
    auto *clusterLayout = new QVBoxLayout(clusterTab);
    clusterLayout->setContentsMargins(12, 12, 12, 12);
    clusterLayout->setSpacing(10);
    auto *clusterHint = new QLabel(
        quesail::trText(QStringLiteral("检测 Galera 集群（wsrep_%）节点健康状态与多源复制通道（SHOW ALL SLAVES/REPLICAS STATUS）。")),
        clusterTab);
    clusterHint->setWordWrap(true);
    clusterLayout->addWidget(clusterHint);
    auto *cBtns = new QHBoxLayout;
    auto *galeraBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("巡检 Galera 集群")), clusterTab);
    auto *replicaBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新多源复制")), clusterTab);
    cBtns->addWidget(galeraBtn);
    cBtns->addWidget(replicaBtn);
    cBtns->addStretch(1);
    clusterLayout->addLayout(cBtns);
    clusterLayout->addStretch(1);
    tabs_->addTab(clusterTab, quesail::trText(QStringLiteral("Galera 与多源复制")));

    // Tab 3: Storage engines, plugins & EITS
    auto *engineTab = new QWidget(tabs_);
    auto *engineLayout = new QVBoxLayout(engineTab);
    engineLayout->setContentsMargins(12, 12, 12, 12);
    engineLayout->setSpacing(10);
    auto *mForm = new QFormLayout;
    maintSchema_ = new quesail::ui::TextInput(engineTab);
    maintSchema_->setText(initialDatabase_);
    maintTable_ = new quesail::ui::TextInput(engineTab);
    maintTable_->setPlaceholderText(quesail::trText(QStringLiteral("输入表名用于 EITS 统计或维护")));
    mForm->addRow(quesail::trText(QStringLiteral("数据库")), maintSchema_);
    mForm->addRow(quesail::trText(QStringLiteral("表名")), maintTable_);
    engineLayout->addLayout(mForm);

    auto *eBtns = new QHBoxLayout;
    auto *engineRefreshBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("读取引擎与插件")), engineTab);
    auto *eitsBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新 EITS 统计")), engineTab);
    auto *optBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("优化表")), engineTab);
    auto *chkBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("检查表")), engineTab);
    eBtns->addWidget(engineRefreshBtn);
    eBtns->addWidget(eitsBtn);
    eBtns->addWidget(optBtn);
    eBtns->addWidget(chkBtn);
    eBtns->addStretch(1);
    engineLayout->addLayout(eBtns);
    engineLayout->addStretch(1);
    tabs_->addTab(engineTab, quesail::trText(QStringLiteral("引擎插件与 EITS")));

    // Tab 4: Roles & Oracle mode
    auto *roleTab = new QWidget(tabs_);
    auto *roleLayout = new QVBoxLayout(roleTab);
    roleLayout->setContentsMargins(12, 12, 12, 12);
    roleLayout->setSpacing(10);
    auto *roleHint = new QLabel(
        quesail::trText(QStringLiteral("检查当前会话 sql_mode（含 ORACLE 模式）、角色映射（mysql.roles_mapping）与已部署程序包。")),
        roleTab);
    roleHint->setWordWrap(true);
    roleLayout->addWidget(roleHint);
    auto *rBtns = new QHBoxLayout;
    auto *roleRefreshBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("巡检角色与模式")), roleTab);
    rBtns->addWidget(roleRefreshBtn);
    rBtns->addStretch(1);
    roleLayout->addLayout(rBtns);
    roleLayout->addStretch(1);
    tabs_->addTab(roleTab, quesail::trText(QStringLiteral("角色与 Oracle 模式")));

    // Tab 5: Live EXPLAIN & ANALYZE FORMAT=JSON
    auto *planTab = new QWidget(tabs_);
    auto *planLayout = new QVBoxLayout(planTab);
    planLayout->setContentsMargins(12, 12, 12, 12);
    planLayout->setSpacing(10);
    auto *pForm = new QFormLayout;
    auto *threadRow = new QHBoxLayout;
    explainThreadId_ = new quesail::ui::NumberInput(planTab);
    explainThreadId_->setRange(1, 2147483647);
    explainThreadId_->setValue(1);
    auto *showExplainBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("查看活跃线程计划")), planTab);
    threadRow->addWidget(explainThreadId_);
    threadRow->addWidget(showExplainBtn);
    threadRow->addStretch(1);
    pForm->addRow(quesail::trText(QStringLiteral("线程 ID")), threadRow);
    planLayout->addLayout(pForm);

    analyzeSql_ = new QPlainTextEdit(planTab);
    analyzeSql_->setPlaceholderText(quesail::trText(QStringLiteral("输入单条查询 SQL，将自动包裹在事务中执行 ANALYZE FORMAT=JSON 并回滚")));
    analyzeSql_->setMaximumHeight(96);
    planLayout->addWidget(analyzeSql_);

    auto *pBtns = new QHBoxLayout;
    auto *analyzeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行 ANALYZE JSON")), planTab);
    pBtns->addWidget(analyzeBtn);
    pBtns->addStretch(1);
    planLayout->addLayout(pBtns);
    tabs_->addTab(planTab, quesail::trText(QStringLiteral("实时执行计划")));

    // Tab 6: Vector / Period / Storage / Special Engines & Flashback
    auto *extTab = new QWidget(tabs_);
    auto *extLayout = new QVBoxLayout(extTab);
    extLayout->setContentsMargins(12, 12, 12, 12);
    extLayout->setSpacing(10);
    auto *extForm = new QFormLayout;
    extTable_ = new quesail::ui::TextInput(extTab);
    extTable_->setPlaceholderText(quesail::trText(QStringLiteral("输入表名")));
    extParam_ = new quesail::ui::TextInput(extTab);
    extParam_->setPlaceholderText(quesail::trText(QStringLiteral("列名 / 文件路径 / Spider 服务名")));
    vecDims_ = new quesail::ui::NumberInput(extTab);
    vecDims_->setRange(1, 65535);
    vecDims_->setValue(1536);
    flashbackLog_ = new quesail::ui::TextInput(extTab);
    flashbackLog_->setPlaceholderText(quesail::trText(QStringLiteral("例如 /var/lib/mysql/mariadb-bin.000001")));
    flashbackOut_ = new quesail::ui::TextInput(extTab);
    flashbackOut_->setPlaceholderText(quesail::trText(QStringLiteral("输出闪回 SQL 路径（可选）")));
    extForm->addRow(quesail::trText(QStringLiteral("表名")), extTable_);
    extForm->addRow(quesail::trText(QStringLiteral("扩展参数")), extParam_);
    extForm->addRow(quesail::trText(QStringLiteral("向量维度")), vecDims_);
    extForm->addRow(quesail::trText(QStringLiteral("Binlog 文件")), flashbackLog_);
    extForm->addRow(quesail::trText(QStringLiteral("闪回输出")), flashbackOut_);
    extLayout->addLayout(extForm);
    auto *extBtns1 = new QHBoxLayout;
    auto *vecBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成向量索引 DDL")), extTab);
    auto *periodBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成业务周期 DDL")), extTab);
    auto *encBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成加密压缩 DDL")), extTab);
    auto *s3Btn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("S3 模板")), extTab);
    auto *connectBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("CONNECT 模板")), extTab);
    auto *spiderBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("SPIDER 模板")), extTab);
    auto *fbBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成 Flashback 命令")), extTab);
    auto *fbRunBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行 Flashback")), extTab);
    extBtns1->addWidget(vecBtn);
    extBtns1->addWidget(periodBtn);
    extBtns1->addWidget(encBtn);
    extBtns1->addWidget(s3Btn);
    extBtns1->addWidget(connectBtn);
    extBtns1->addWidget(spiderBtn);
    extBtns1->addWidget(fbBtn);
    extBtns1->addWidget(fbRunBtn);
    extBtns1->addStretch(1);
    extLayout->addLayout(extBtns1);
    tabs_->addTab(extTab, quesail::trText(QStringLiteral("向量与特色引擎")));

    // Tab 7: Oracle -> MariaDB ORACLE mode migration assessment
    auto *migTab = new QWidget(tabs_);
    auto *migLayout = new QVBoxLayout(migTab);
    migLayout->setContentsMargins(12, 12, 12, 12);
    migLayout->setSpacing(10);
    oracleSql_ = new QPlainTextEdit(migTab);
    oracleSql_->setPlaceholderText(quesail::trText(QStringLiteral("粘贴 Oracle SQL 或 PL/SQL，本地评估 MariaDB SQL_MODE='ORACLE' 兼容度")));
    migLayout->addWidget(oracleSql_, 1);
    auto *migBtns = new QHBoxLayout;
    auto *assessBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("评估 Oracle 兼容度")), migTab);
    migBtns->addWidget(assessBtn);
    migBtns->addStretch(1);
    migLayout->addLayout(migBtns);
    tabs_->addTab(migTab, quesail::trText(QStringLiteral("Oracle 迁移评估")));

    // Tab 8: Physical hot backup (mariadb-backup), Galera conflict & InnoDB deadlock
    auto *bkTab = new QWidget(tabs_);
    auto *bkLayout = new QVBoxLayout(bkTab);
    bkLayout->setContentsMargins(12, 12, 12, 12);
    bkLayout->setSpacing(10);
    auto *bkForm = new QFormLayout;
    backupMode_ = new quesail::ui::Select(bkTab);
    backupMode_->addItem(quesail::trText(QStringLiteral("全量热备")), static_cast<int>(quesail::MariaDbBackupMode::FullBackup));
    backupMode_->addItem(quesail::trText(QStringLiteral("增量热备")), static_cast<int>(quesail::MariaDbBackupMode::IncrementalBackup));
    backupMode_->addItem(quesail::trText(QStringLiteral("准备恢复 (--prepare)")), static_cast<int>(quesail::MariaDbBackupMode::Prepare));
    backupMode_->addItem(quesail::trText(QStringLiteral("回写数据 (--copy-back)")), static_cast<int>(quesail::MariaDbBackupMode::CopyBack));
    backupTarget_ = new quesail::ui::TextInput(bkTab);
    backupTarget_->setPlaceholderText(quesail::trText(QStringLiteral("例如 /var/backups/mariadb/full")));
    backupIncrBase_ = new quesail::ui::TextInput(bkTab);
    backupIncrBase_->setPlaceholderText(quesail::trText(QStringLiteral("增量模式必填基准目录")));
    backupParallel_ = new quesail::ui::NumberInput(bkTab);
    backupParallel_->setRange(1, 64);
    backupParallel_->setValue(4);
    backupStream_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("使用 mbstream 流式输出并 gzip 压缩")), bkTab);
    bkForm->addRow(quesail::trText(QStringLiteral("备份模式")), backupMode_);
    bkForm->addRow(quesail::trText(QStringLiteral("目标目录")), backupTarget_);
    bkForm->addRow(quesail::trText(QStringLiteral("增量基准目录")), backupIncrBase_);
    bkForm->addRow(quesail::trText(QStringLiteral("并行线程")), backupParallel_);
    bkForm->addRow(QString(), backupStream_);
    bkLayout->addLayout(bkForm);
    auto *bkBtns = new QHBoxLayout;
    auto *genBackupBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成热备命令")), bkTab);
    auto *runBackupBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行热备")), bkTab);
    auto *userstatBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("分析 userstat 热点与冗余索引")), bkTab);
    auto *galeraDiagBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("诊断 Galera 冲突与流控")), bkTab);
    auto *deadlockBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("解析 InnoDB 最近死锁")), bkTab);
    bkBtns->addWidget(genBackupBtn);
    bkBtns->addWidget(runBackupBtn);
    bkBtns->addWidget(userstatBtn);
    bkBtns->addWidget(galeraDiagBtn);
    bkBtns->addWidget(deadlockBtn);
    bkBtns->addStretch(1);
    bkLayout->addLayout(bkBtns);
    tabs_->addTab(bkTab, quesail::trText(QStringLiteral("物理热备与死锁")));

    // Tab 9: RBAC Roles & Composite Authentication
    auto *rbacTab = new QWidget(tabs_);
    auto *rbacLayout = new QVBoxLayout(rbacTab);
    rbacLayout->setContentsMargins(12, 12, 12, 12);
    rbacLayout->setSpacing(10);
    auto *rbacForm = new QFormLayout;
    rbacRole_ = new quesail::ui::TextInput(rbacTab);
    rbacRole_->setPlaceholderText(quesail::trText(QStringLiteral("例如 app_readonly")));
    rbacUser_ = new quesail::ui::TextInput(rbacTab);
    rbacUser_->setPlaceholderText(quesail::trText(QStringLiteral("例如 app_user")));
    rbacHost_ = new quesail::ui::TextInput(rbacTab);
    rbacHost_->setText(QStringLiteral("%"));
    rbacPluginPreset_ = new quesail::ui::Select(rbacTab);
    rbacPluginPreset_->addItem(QStringLiteral("unix_socket OR ed25519"), QStringLiteral("unix_socket,ed25519"));
    rbacPluginPreset_->addItem(QStringLiteral("unix_socket OR mysql_native_password"), QStringLiteral("unix_socket,mysql_native_password"));
    rbacPluginPreset_->addItem(QStringLiteral("ed25519"), QStringLiteral("ed25519"));
    rbacForm->addRow(quesail::trText(QStringLiteral("角色名")), rbacRole_);
    rbacForm->addRow(quesail::trText(QStringLiteral("用户名")), rbacUser_);
    rbacForm->addRow(quesail::trText(QStringLiteral("主机")), rbacHost_);
    rbacForm->addRow(quesail::trText(QStringLiteral("认证插件组合")), rbacPluginPreset_);
    rbacLayout->addLayout(rbacForm);
    auto *rbacBtns = new QHBoxLayout;
    auto *inspectRolesBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("读取 MariaDB 角色")), rbacTab);
    auto *inspectPrivBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("读取 global_priv 认证")), rbacTab);
    auto *genRoleSqlBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成角色 SQL")), rbacTab);
    auto *genAuthSqlBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("生成复合认证 SQL")), rbacTab);
    rbacBtns->addWidget(inspectRolesBtn);
    rbacBtns->addWidget(inspectPrivBtn);
    rbacBtns->addWidget(genRoleSqlBtn);
    rbacBtns->addWidget(genAuthSqlBtn);
    rbacBtns->addStretch(1);
    rbacLayout->addLayout(rbacBtns);
    tabs_->addTab(rbacTab, quesail::trText(QStringLiteral("角色与复合认证")));
    quesail::ui::attachClusterTabsToTabWidget(tabs_, profile_, [this](const QString &msg) { appendLog(msg); });

    root->addWidget(tabs_);

    output_ = new QPlainTextEdit(this);
    output_->setReadOnly(true);
    output_->setProperty("i18nSkip", true);
    output_->setPlaceholderText(quesail::trText(QStringLiteral("诊断输出将显示在此处")));
    root->addWidget(output_, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    cancelBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("停止")), this);
    cancelBtn_->setEnabled(false);
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(cancelBtn_);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    auto buildTimeTravel = [this]() -> QString {
        const auto mode = static_cast<quesail::MariaDbTimeTravelMode>(timeTravelMode_->currentData().toInt());
        return quesail::buildMariaDbTimeTravelQuerySql(
            temporalSchema_->text(), temporalTable_->text(), mode, tsFrom_->text(), tsTo_->text());
    };

    connect(listTemporalBtn, &QPushButton::clicked, this, [this] {
        const QString schema = temporalSchema_->text();
        runTask(quesail::trText(QStringLiteral("刷新时态表")), [this, schema](const quesail::Cancellation &c) {
            return formatTemporalTablesReport(quesail::listMariaDbTemporalTables(profile_, schema, c));
        });
    });
    connect(genQueryBtn, &QPushButton::clicked, this, [this, buildTimeTravel] {
        try {
            const QString sql = buildTimeTravel();
            appendLog(sql);
        } catch (const std::exception &ex) {
            appendLog(QString::fromUtf8(ex.what()));
        }
    });
    connect(runQueryBtn, &QPushButton::clicked, this, [this, buildTimeTravel] {
        try {
            const QString sql = buildTimeTravel();
            runTask(quesail::trText(QStringLiteral("执行时间旅行查询")), [this, sql](const quesail::Cancellation &c) {
                return sql + QLatin1Char('\n') + quesail::executeMariaDbSqlAction(profile_, sql, c);
            });
        } catch (const std::exception &ex) {
            appendLog(QString::fromUtf8(ex.what()));
        }
    });
    connect(copyQueryBtn, &QPushButton::clicked, this, [this, buildTimeTravel] {
        try {
            const QString sql = buildTimeTravel();
            if (auto *cb = QApplication::clipboard())
                cb->setText(sql);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制时间旅行查询 SQL")));
            appendLog(sql);
        } catch (const std::exception &ex) {
            appendLog(QString::fromUtf8(ex.what()));
        }
    });
    connect(enableVerBtn, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = quesail::buildMariaDbEnableSystemVersioningSql(temporalSchema_->text(), temporalTable_->text());
            runTask(quesail::trText(QStringLiteral("启用系统版本控制")), [this, sql](const quesail::Cancellation &c) {
                return sql + QLatin1Char('\n') + quesail::executeMariaDbSqlAction(profile_, sql, c);
            });
        } catch (const std::exception &ex) {
            appendLog(QString::fromUtf8(ex.what()));
        }
    });
    connect(delHistBtn, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = quesail::buildMariaDbDeleteHistorySql(
                temporalSchema_->text(), temporalTable_->text(), tsFrom_->text());
            runTask(quesail::trText(QStringLiteral("清理历史版本")), [this, sql](const quesail::Cancellation &c) {
                return sql + QLatin1Char('\n') + quesail::executeMariaDbSqlAction(profile_, sql, c);
            });
        } catch (const std::exception &ex) {
            appendLog(QString::fromUtf8(ex.what()));
        }
    });

    connect(galeraBtn, &QPushButton::clicked, this, [this] {
        runTask(quesail::trText(QStringLiteral("巡检 Galera 集群")), [this](const quesail::Cancellation &c) {
            return formatGaleraReport(quesail::readMariaDbGaleraStatus(profile_, c));
        });
    });
    connect(replicaBtn, &QPushButton::clicked, this, [this] {
        runTask(quesail::trText(QStringLiteral("刷新多源复制")), [this](const quesail::Cancellation &c) {
            return formatReplicaChannelsReport(quesail::readMariaDbReplicaChannels(profile_, c));
        });
    });

    connect(engineRefreshBtn, &QPushButton::clicked, this, [this] {
        runTask(quesail::trText(QStringLiteral("读取引擎与插件")), [this](const quesail::Cancellation &c) {
            const auto rep = quesail::readMariaDbStorageEngineReport(profile_, c);
            const auto eits = quesail::readMariaDbEitsStats(profile_, c);
            return formatStorageReport(rep, eits);
        });
    });
    auto runMaint = [this](const QString &label, quesail::MariaDbEitsMaintenanceOp op) {
        const QString schema = maintSchema_->text();
        const QString table = maintTable_->text();
        runTask(label, [this, op, schema, table](const quesail::Cancellation &c) {
            return quesail::runMariaDbTableMaintenance(profile_, op, schema, table, c);
        });
    };
    connect(eitsBtn, &QPushButton::clicked, this, [runMaint] {
        runMaint(quesail::trText(QStringLiteral("刷新 EITS 统计")),
                 quesail::MariaDbEitsMaintenanceOp::AnalyzePersistentAll);
    });
    connect(optBtn, &QPushButton::clicked, this, [runMaint] {
        runMaint(quesail::trText(QStringLiteral("优化表")),
                 quesail::MariaDbEitsMaintenanceOp::OptimizeTable);
    });
    connect(chkBtn, &QPushButton::clicked, this, [runMaint] {
        runMaint(quesail::trText(QStringLiteral("检查表")),
                 quesail::MariaDbEitsMaintenanceOp::CheckTable);
    });

    connect(roleRefreshBtn, &QPushButton::clicked, this, [this] {
        const QString schema = initialDatabase_;
        runTask(quesail::trText(QStringLiteral("巡检角色与模式")), [this, schema](const quesail::Cancellation &c) {
            return formatSqlModeAndRolesReport(quesail::readMariaDbSqlModeAndRoles(profile_, schema, c));
        });
    });

    connect(showExplainBtn, &QPushButton::clicked, this, [this] {
        const qint64 tid = explainThreadId_->value();
        runTask(quesail::trText(QStringLiteral("查看活跃线程计划")), [this, tid](const quesail::Cancellation &c) {
            return quesail::runMariaDbShowExplainForThread(profile_, tid, c);
        });
    });
    connect(analyzeBtn, &QPushButton::clicked, this, [this] {
        const QString sql = analyzeSql_->toPlainText();
        const QString db = initialDatabase_;
        runTask(quesail::trText(QStringLiteral("执行 ANALYZE JSON")), [this, db, sql](const quesail::Cancellation &c) {
            return quesail::runMariaDbAnalyzeJson(profile_, db, sql, c);
        });
    });

    auto emitGenerated = [this](const std::function<QString()> &gen) {
        try {
            appendLog(gen());
        } catch (const std::exception &ex) {
            appendLog(QString::fromUtf8(ex.what()));
        }
    };
    connect(vecBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            return quesail::buildMariaDbVectorColumnAndIndexSql(
                initialDatabase_, extTable_->text(), extParam_->text(), vecDims_->value());
        });
    });
    connect(periodBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            return quesail::buildMariaDbApplicationPeriodDdl(
                initialDatabase_, extTable_->text(), extParam_->text(),
                QStringLiteral("valid_from"), QStringLiteral("valid_to"), QStringList{QStringLiteral("id")}, true);
        });
    });
    connect(encBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            return quesail::buildMariaDbTableStorageOptionsSql(initialDatabase_, extTable_->text(), true, 1, true, 6);
        });
    });
    connect(s3Btn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            return quesail::buildMariaDbSpecialEngineTableSql(
                quesail::MariaDbSpecialEngine::S3, initialDatabase_, extTable_->text(), extParam_->text());
        });
    });
    connect(connectBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            return quesail::buildMariaDbSpecialEngineTableSql(
                quesail::MariaDbSpecialEngine::ConnectCsv, initialDatabase_, extTable_->text(), extParam_->text());
        });
    });
    connect(spiderBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            return quesail::buildMariaDbSpecialEngineTableSql(
                quesail::MariaDbSpecialEngine::Spider, initialDatabase_, extTable_->text(), extParam_->text());
        });
    });
    connect(fbBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            return quesail::buildMariaDbFlashbackCommand(
                QStringList{flashbackLog_->text()}, initialDatabase_, extTable_->text(), {}, {}, flashbackOut_->text());
        });
    });
    connect(fbRunBtn, &QPushButton::clicked, this, [this] {
        QStringList argv;
        try {
            argv = quesail::buildMariaDbFlashbackArgv(
                QStringList{flashbackLog_->text()}, initialDatabase_, extTable_->text(), {}, {});
        } catch (const std::exception &ex) {
            appendLog(QString::fromUtf8(ex.what()));
            return;
        }
        const QString outPath = flashbackOut_->text().trimmed();
        if (quesail::ui::MessageDialog::question(
                this,
                quesail::trText(QStringLiteral("确认执行 Flashback")),
                quesail::trText(QStringLiteral("即将调用本机 mariadb-binlog：%1\n是否继续？")).arg(argv.join(QLatin1Char(' '))))
            != QMessageBox::Yes)
            return;
        runTask(quesail::trText(QStringLiteral("执行 Flashback")), [argv, outPath](const quesail::Cancellation &c) {
            const auto res = quesail::runMariaDbCliTool(QStringLiteral("mariadb-binlog"), argv, c, outPath);
            if (!res.error.isEmpty())
                return res.error + (res.output.isEmpty() ? QString() : (QLatin1Char('\n') + res.output));
            return res.output.isEmpty() ? quesail::trText(QStringLiteral("执行完成，输出已写入目标文件")) : res.output;
        });
    });
    connect(assessBtn, &QPushButton::clicked, this, [this] {
        const auto rep = quesail::assessOracleToMariaDbOracleMode(oracleSql_->toPlainText());
        QStringList lines;
        lines << quesail::trText(QStringLiteral("兼容度评分：%1 / 100（原生=%2，自动改写=%3，需人工确认=%4）"))
                     .arg(rep.compatibilityScore)
                     .arg(rep.nativeCount)
                     .arg(rep.convertibleCount)
                     .arg(rep.manualReviewCount);
        for (const auto &f : rep.findings)
            lines << QStringLiteral("  [%1/%2] %3: %4").arg(f.category, f.severity, f.construct, f.recommendation);
        if (!rep.rewrittenSql.isEmpty()) {
            lines << QString();
            lines << quesail::trText(QStringLiteral("建议改写 SQL："));
            lines << rep.rewrittenSql;
        }
        appendLog(lines.join(QLatin1Char('\n')));
    });

    connect(genBackupBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            quesail::MariaDbBackupSpec spec;
            spec.mode = static_cast<quesail::MariaDbBackupMode>(backupMode_->currentData().toInt());
            spec.targetDir = backupTarget_->text();
            spec.incrementalBaseDir = backupIncrBase_->text();
            spec.host = profile_.host;
            spec.port = profile_.port;
            spec.user = profile_.user;
            spec.parallelThreads = backupParallel_->value();
            spec.streamMbstream = backupStream_->isChecked();
            spec.compressGzip = backupStream_->isChecked();
            return quesail::buildMariaDbBackupCommand(spec);
        });
    });
    connect(runBackupBtn, &QPushButton::clicked, this, [this] {
        QStringList argv;
        try {
            quesail::MariaDbBackupSpec spec;
            spec.mode = static_cast<quesail::MariaDbBackupMode>(backupMode_->currentData().toInt());
            spec.targetDir = backupTarget_->text();
            spec.incrementalBaseDir = backupIncrBase_->text();
            spec.host = profile_.host;
            spec.port = profile_.port;
            spec.user = profile_.user;
            spec.parallelThreads = backupParallel_->value();
            spec.streamMbstream = backupStream_->isChecked();
            argv = quesail::buildMariaDbBackupArgv(spec);
        } catch (const std::exception &ex) {
            appendLog(QString::fromUtf8(ex.what()));
            return;
        }
        if (quesail::ui::MessageDialog::question(
                this,
                quesail::trText(QStringLiteral("确认执行热备")),
                quesail::trText(QStringLiteral("即将调用本机 mariadb-backup：%1\n是否继续？")).arg(argv.join(QLatin1Char(' '))))
            != QMessageBox::Yes)
            return;
        runTask(quesail::trText(QStringLiteral("执行热备")), [argv](const quesail::Cancellation &c) {
            const auto res = quesail::runMariaDbCliTool(QStringLiteral("mariadb-backup"), argv, c);
            if (!res.error.isEmpty())
                return res.error + (res.output.isEmpty() ? QString() : (QLatin1Char('\n') + res.output));
            return res.output.isEmpty() ? quesail::trText(QStringLiteral("热备命令执行完成")) : res.output;
        });
    });
    connect(userstatBtn, &QPushButton::clicked, this, [this] {
        runTask(quesail::trText(QStringLiteral("分析 userstat 热点与冗余索引")), [this](const quesail::Cancellation &c) {
            const auto rep = quesail::inspectMariaDbUserStats(profile_, c);
            if (!rep.userstatEnabled)
                return rep.notice;
            QStringList lines;
            lines << quesail::trText(QStringLiteral("未命中冗余索引：%1 个，热点表：%2 张，高活跃账号：%3 个"))
                         .arg(int(rep.unusedIndexes.size()))
                         .arg(int(rep.hotTables.size()))
                         .arg(int(rep.topUsers.size()));
            for (const auto &idx : rep.unusedIndexes)
                lines << QStringLiteral("  [UNUSED] %1.%2.%3 (%4) -> %5")
                             .arg(idx.schema, idx.table, idx.indexName, idx.columns, idx.dropSql);
            for (const auto &t : rep.hotTables)
                lines << QStringLiteral("  [HOT TABLE] %1.%2 read=%3 changed=%4")
                             .arg(t.schema, t.table).arg(t.rowsRead).arg(t.rowsChanged);
            for (const auto &u : rep.topUsers)
                lines << QStringLiteral("  [USER] %1 conns=%2 read=%3 sent=%4 cpu=%5s")
                             .arg(u.user).arg(u.totalConnections).arg(u.rowsRead).arg(u.rowsSent)
                             .arg(QString::number(u.cpuTimeSec, 'f', 2));
            return lines.join(QLatin1Char('\n'));
        });
    });
    connect(galeraDiagBtn, &QPushButton::clicked, this, [this] {
        runTask(quesail::trText(QStringLiteral("诊断 Galera 冲突与流控")), [this](const quesail::Cancellation &c) {
            const auto rep = quesail::inspectMariaDbGaleraDiagnostics(profile_, c);
            if (!rep.isGalera)
                return quesail::trText(QStringLiteral("当前节点未启用 Galera（wsrep_* 状态为空）"));
            QStringList lines;
            lines << quesail::trText(QStringLiteral("Galera 状态：%1 / %2（节点数=%3，ready=%4）"))
                         .arg(rep.clusterStatus, rep.localStateComment)
                         .arg(rep.clusterSize)
                         .arg(rep.wsrepReady ? QStringLiteral("ON") : QStringLiteral("OFF"));
            lines << quesail::trText(QStringLiteral("冲突与流控：cert_failures=%1，bf_aborts=%2，flow_paused=%3"))
                         .arg(rep.localCertFailures)
                         .arg(rep.localBfAborts)
                         .arg(QString::number(rep.flowControlPaused, 'f', 3));
            for (const QString &d : rep.diagnostics)
                lines << QStringLiteral("  - %1").arg(d);
            return lines.join(QLatin1Char('\n'));
        });
    });
    connect(deadlockBtn, &QPushButton::clicked, this, [this] {
        runTask(quesail::trText(QStringLiteral("解析 InnoDB 最近死锁")), [this](const quesail::Cancellation &c) {
            const auto rep = quesail::inspectMariaDbLatestDeadlock(profile_, c);
            if (!rep.found)
                return quesail::trText(QStringLiteral("未在 SHOW ENGINE INNODB STATUS 中发现死锁记录"));
            QStringList lines;
            lines << rep.summary;
            for (const auto &t : rep.transactions) {
                lines << quesail::trText(QStringLiteral("  事务 #%1（线程=%2）：%3"))
                             .arg(t.txnIndex)
                             .arg(t.threadId, t.hostUser);
                if (!t.queryText.isEmpty())
                    lines << QStringLiteral("    SQL: %1").arg(t.queryText);
                if (!t.holdingLock.isEmpty())
                    lines << QStringLiteral("    HOLDS: %1").arg(t.holdingLock);
                if (!t.waitingLock.isEmpty())
                    lines << QStringLiteral("    WAITS: %1").arg(t.waitingLock);
            }
            return lines.join(QLatin1Char('\n'));
        });
    });
    connect(inspectRolesBtn, &QPushButton::clicked, this, [this] {
        runTask(quesail::trText(QStringLiteral("读取 MariaDB 角色")), [this](const quesail::Cancellation &c) {
            const auto roles = quesail::inspectMariaDbRoles(profile_, c);
            if (roles.isEmpty())
                return quesail::trText(QStringLiteral("未发现 MariaDB 自定义角色"));
            QStringList lines;
            for (const auto &r : roles) {
                lines << QStringLiteral("ROLE '%1' (admin=%2, members=%3)")
                             .arg(r.roleName)
                             .arg(int(r.adminGrantees.size()))
                             .arg(int(r.memberGrantees.size()));
                for (const QString &g : r.grants)
                    lines << QStringLiteral("  %1").arg(g);
            }
            return lines.join(QLatin1Char('\n'));
        });
    });
    connect(inspectPrivBtn, &QPushButton::clicked, this, [this] {
        runTask(quesail::trText(QStringLiteral("读取 global_priv 认证")), [this](const quesail::Cancellation &c) {
            const auto accts = quesail::inspectMariaDbGlobalPrivAccounts(profile_, c);
            QStringList lines;
            for (const auto &a : accts) {
                QStringList plugins;
                for (const auto &b : a.authBranches)
                    plugins << b.plugin;
                lines << QStringLiteral("'%1'@'%2': [%3]%4")
                             .arg(a.user, a.host, plugins.join(QStringLiteral(" OR ")),
                                  a.accountLocked ? QStringLiteral(" LOCKED") : QString());
            }
            return lines.isEmpty() ? quesail::trText(QStringLiteral("无返回账号")) : lines.join(QLatin1Char('\n'));
        });
    });
    connect(genRoleSqlBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            QStringList sqls;
            sqls << quesail::buildMariaDbRoleCreateSql(rbacRole_->text());
            sqls << quesail::buildMariaDbGrantRoleSql(rbacRole_->text(), rbacUser_->text(), rbacHost_->text());
            sqls << quesail::buildMariaDbSetDefaultRoleSql(rbacRole_->text(), rbacUser_->text(), rbacHost_->text());
            return sqls.join(QLatin1Char('\n'));
        });
    });
    connect(genAuthSqlBtn, &QPushButton::clicked, this, [this, emitGenerated] {
        emitGenerated([this] {
            const QStringList plugins = rbacPluginPreset_->currentData().toString().split(QLatin1Char(','));
            return quesail::buildMariaDbCompositeAuthUserSql(rbacUser_->text(), rbacHost_->text(), plugins);
        });
    });

    connect(cancelBtn_, &QPushButton::clicked, this, [this] {
        if (cancel_)
            cancel_->store(true);
        statusLabel_->setText(quesail::trText(QStringLiteral("正在停止")));
    });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::close);
}

void MariaDbToolsDialog::setBusy(bool busy, const QString &statusText) {
    running_.store(busy);
    tabs_->setEnabled(!busy);
    cancelBtn_->setEnabled(busy);
    closeBtn_->setEnabled(!busy);
    if (!statusText.isEmpty())
        statusLabel_->setText(statusText);
}

void MariaDbToolsDialog::appendLog(const QString &text) {
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    output_->appendPlainText(QStringLiteral("[%1]\n%2\n").arg(ts, text));
}

void MariaDbToolsDialog::runTask(const QString &label,
                                 std::function<QString(const quesail::Cancellation &)> work) {
    if (running_.load())
        return;
    cancel_ = quesail::cancellation();
    const auto taskCancel = cancel_;
    setBusy(true, quesail::trText(QStringLiteral("正在执行：%1")).arg(label));
    QPointer<MariaDbToolsDialog> self(this);
    auto *thread = QThread::create([self, label, taskCancel, work = std::move(work)] {
        QString result;
        QString error;
        try {
            result = work(taskCancel);
        } catch (const std::exception &ex) {
            error = QString::fromUtf8(ex.what());
        } catch (...) {
            error = quesail::trText(QStringLiteral("发生未知错误"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, label, result, error] {
            if (!self)
                return;
            self->setBusy(false, error.isEmpty()
                                     ? quesail::trText(QStringLiteral("%1 完成")).arg(label)
                                     : quesail::trText(QStringLiteral("%1 失败")).arg(label));
            self->appendLog(error.isEmpty() ? result : quesail::trText(QStringLiteral("错误：%1")).arg(error));
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
