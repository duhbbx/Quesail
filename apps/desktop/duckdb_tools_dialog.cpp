// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "duckdb_tools_dialog.hpp"

#include "components.hpp"
#include "quesail/duckdb_ops.hpp"
#include "quesail/duckdb_analytics.hpp"
#include "quesail/i18n.hpp"

#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>
#include <stdexcept>

namespace {

QString formatDuckBytes(qint64 bytes) {
    if (bytes >= 1024LL * 1024 * 1024)
        return QString::number(double(bytes) / (1024.0 * 1024.0 * 1024.0), 'f', 2) + QStringLiteral(" GiB");
    if (bytes >= 1024 * 1024)
        return QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 2) + QStringLiteral(" MiB");
    if (bytes >= 1024)
        return QString::number(double(bytes) / 1024.0, 'f', 1) + QStringLiteral(" KiB");
    return QString::number(bytes) + QStringLiteral(" B");
}

} // namespace

DuckDbToolsDialog::DuckDbToolsDialog(quesail::ConnectionProfile profile, QWidget *parent)
    : QDialog(parent), profile_(std::move(profile)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(quesail::trText(QStringLiteral("DuckDB 运维与诊断工具 · %1")).arg(profile_.name));
    resize(820, 620);
    buildUi();
    loadSettings();
}

DuckDbToolsDialog::~DuckDbToolsDialog() {
    if (cancel_)
        cancel_->store(true);
}

void DuckDbToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_);

    // Tab 1: 运行与维护
    auto *opsPage = new QWidget(tabs_);
    auto *opsLayout = new QVBoxLayout(opsPage);
    opsLayout->setContentsMargins(12, 12, 12, 12);
    opsLayout->setSpacing(8);

    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("正在读取 DuckDB 状态")), opsPage);
    opsLayout->addWidget(summaryLabel_);

    auto *maintRow = new QHBoxLayout();
    auto *btnCheckpoint = new quesail::ui::PushButton(QStringLiteral("CHECKPOINT"), opsPage);
    auto *btnForceCheckpoint = new quesail::ui::PushButton(QStringLiteral("FORCE CHECKPOINT"), opsPage);
    auto *btnVacuum = new quesail::ui::PushButton(QStringLiteral("VACUUM"), opsPage);
    auto *btnAnalyze = new quesail::ui::PushButton(QStringLiteral("ANALYZE"), opsPage);
    auto *btnInvalid = new quesail::ui::PushButton(quesail::trText(QStringLiteral("无效对象检查")), opsPage);
    maintRow->addWidget(btnCheckpoint);
    maintRow->addWidget(btnForceCheckpoint);
    maintRow->addWidget(btnVacuum);
    maintRow->addWidget(btnAnalyze);
    maintRow->addWidget(btnInvalid);
    maintRow->addStretch();
    opsLayout->addLayout(maintRow);

    auto *settingsForm = new QFormLayout();
    settingsForm->setSpacing(6);
    memoryLimit_ = new quesail::ui::TextInput(opsPage);
    memoryLimit_->setPlaceholderText(quesail::trText(QStringLiteral("例如 4GB、512MiB")));
    threads_ = new quesail::ui::NumberInput(opsPage);
    threads_->setRange(0, 256);
    threads_->setSpecialValueText(quesail::trText(QStringLiteral("自动")));
    tempDir_ = new quesail::ui::TextInput(opsPage);
    preserveOrder_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("保持插入顺序 (preserve_insertion_order)")), opsPage);
    preserveOrder_->setChecked(true);
    settingsForm->addRow(quesail::trText(QStringLiteral("内存上限 (memory_limit)")), memoryLimit_);
    settingsForm->addRow(quesail::trText(QStringLiteral("线程数 (threads)")), threads_);
    settingsForm->addRow(quesail::trText(QStringLiteral("临时目录 (temp_directory)")), tempDir_);
    settingsForm->addRow(QString(), preserveOrder_);
    opsLayout->addLayout(settingsForm);

    auto *cfgBtnRow = new QHBoxLayout();
    auto *btnRefreshCfg = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新读取")), opsPage);
    auto *btnApplyCfg = new quesail::ui::PushButton(quesail::trText(QStringLiteral("应用配置")), opsPage);
    cfgBtnRow->addWidget(btnRefreshCfg);
    cfgBtnRow->addWidget(btnApplyCfg);
    cfgBtnRow->addStretch();
    opsLayout->addLayout(cfgBtnRow);

    auto *backupForm = new QFormLayout();
    backupForm->setSpacing(6);
    auto *expRow = new QHBoxLayout();
    exportFormat_ = new quesail::ui::Select(opsPage);
    exportFormat_->addItem(QStringLiteral("PARQUET"), int(quesail::DuckDbExportFormat::Parquet));
    exportFormat_->addItem(QStringLiteral("CSV"), int(quesail::DuckDbExportFormat::Csv));
    exportCompression_ = new quesail::ui::Select(opsPage);
    exportCompression_->addItems(QStringList{QStringLiteral("ZSTD"), QStringLiteral("SNAPPY"), QStringLiteral("GZIP"), QStringLiteral("UNCOMPRESSED")});
    exportDir_ = new quesail::ui::TextInput(opsPage);
    exportDir_->setPlaceholderText(quesail::trText(QStringLiteral("EXPORT DATABASE 目标目录")));
    auto *btnBrowseExp = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), opsPage);
    auto *btnDoExp = new quesail::ui::PushButton(quesail::trText(QStringLiteral("导出整库")), opsPage);
    expRow->addWidget(exportFormat_);
    expRow->addWidget(exportCompression_);
    expRow->addWidget(exportDir_, 1);
    expRow->addWidget(btnBrowseExp);
    expRow->addWidget(btnDoExp);
    backupForm->addRow(QStringLiteral("EXPORT DATABASE"), expRow);

    auto *impRow = new QHBoxLayout();
    importDir_ = new quesail::ui::TextInput(opsPage);
    importDir_->setPlaceholderText(quesail::trText(QStringLiteral("IMPORT DATABASE 源目录（含 schema.sql/load.sql）")));
    auto *btnBrowseImp = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), opsPage);
    auto *btnDoImp = new quesail::ui::PushButton(quesail::trText(QStringLiteral("导入整库")), opsPage);
    impRow->addWidget(importDir_, 1);
    impRow->addWidget(btnBrowseImp);
    impRow->addWidget(btnDoImp);
    backupForm->addRow(QStringLiteral("IMPORT DATABASE"), impRow);

    auto *cmpRow = new QHBoxLayout();
    compactPath_ = new quesail::ui::TextInput(opsPage);
    compactPath_->setPlaceholderText(quesail::trText(QStringLiteral("目标紧凑 .duckdb 文件路径")));
    auto *btnBrowseCmp = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), opsPage);
    auto *btnDoCmp = new quesail::ui::PushButton(quesail::trText(QStringLiteral("压缩复制库")), opsPage);
    cmpRow->addWidget(compactPath_, 1);
    cmpRow->addWidget(btnBrowseCmp);
    cmpRow->addWidget(btnDoCmp);
    backupForm->addRow(quesail::trText(QStringLiteral("库压缩迁移")), cmpRow);
    opsLayout->addLayout(backupForm);
    opsLayout->addStretch();
    tabs_->addTab(opsPage, quesail::trText(QStringLiteral("运行与维护")));

    // Tab 2: 扩展与云凭据
    auto *extPage = new QWidget(tabs_);
    auto *extLayout = new QVBoxLayout(extPage);
    extLayout->setContentsMargins(12, 12, 12, 12);
    extLayout->setSpacing(6);

    auto *extFilterRow = new QHBoxLayout();
    extFilterEdit_ = new quesail::ui::TextInput(extPage);
    extFilterEdit_->setPlaceholderText(quesail::trText(QStringLiteral("搜索扩展名或描述")));
    extStatusFilter_ = new quesail::ui::Select(extPage);
    extStatusFilter_->addItem(quesail::trText(QStringLiteral("全部状态")), 0);
    extStatusFilter_->addItem(quesail::trText(QStringLiteral("已加载")), 1);
    extStatusFilter_->addItem(quesail::trText(QStringLiteral("已安装")), 2);
    extStatusFilter_->addItem(quesail::trText(QStringLiteral("未安装")), 3);
    auto *btnExtList = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新扩展列表")), extPage);
    auto *btnExtUpdate = new quesail::ui::PushButton(quesail::trText(QStringLiteral("更新全部扩展")), extPage);
    extFilterRow->addWidget(extFilterEdit_, 1);
    extFilterRow->addWidget(extStatusFilter_);
    extFilterRow->addWidget(btnExtList);
    extFilterRow->addWidget(btnExtUpdate);
    extLayout->addLayout(extFilterRow);

    extTable_ = new QTableWidget(0, 5, extPage);
    extTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("版本")),
        quesail::trText(QStringLiteral("来源")),
        quesail::trText(QStringLiteral("描述")),
    });
    extTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    extTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    extTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    extTable_->setAlternatingRowColors(true);
    extTable_->verticalHeader()->setVisible(false);
    extTable_->horizontalHeader()->setStretchLastSection(true);
    extTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    extTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    extTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    extTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    extTable_->setMinimumHeight(140);
    extLayout->addWidget(extTable_, 2);

    auto *extRow = new QHBoxLayout();
    extName_ = new quesail::ui::TextInput(extPage);
    extName_->setPlaceholderText(quesail::trText(QStringLiteral("扩展名，例如 httpfs、spatial、iceberg")));
    extRepo_ = new quesail::ui::Select(extPage);
    extRepo_->addItem(QStringLiteral("core"), QString());
    extRepo_->addItem(QStringLiteral("community"), QStringLiteral("community"));
    auto *btnExtInstall = new quesail::ui::PushButton(quesail::trText(QStringLiteral("安装")), extPage);
    auto *btnExtLoad = new quesail::ui::PushButton(quesail::trText(QStringLiteral("加载")), extPage);
    auto *btnExtBoth = new quesail::ui::PushButton(quesail::trText(QStringLiteral("安装并加载")), extPage);
    extRow->addWidget(extName_, 1);
    extRow->addWidget(extRepo_);
    extRow->addWidget(btnExtInstall);
    extRow->addWidget(btnExtLoad);
    extRow->addWidget(btnExtBoth);
    extLayout->addLayout(extRow);

    secretTable_ = new QTableWidget(0, 5, extPage);
    secretTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("提供方")),
        quesail::trText(QStringLiteral("持久化")),
        quesail::trText(QStringLiteral("作用域")),
    });
    secretTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    secretTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    secretTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    secretTable_->setAlternatingRowColors(true);
    secretTable_->verticalHeader()->setVisible(false);
    secretTable_->horizontalHeader()->setStretchLastSection(true);
    secretTable_->setMinimumHeight(96);
    extLayout->addWidget(secretTable_, 1);

    auto *secForm = new QFormLayout();
    secForm->setSpacing(5);
    secretName_ = new quesail::ui::TextInput(extPage);
    secretName_->setPlaceholderText(QStringLiteral("my_s3_secret"));
    secretEndpoint_ = new quesail::ui::TextInput(extPage);
    secretEndpoint_->setPlaceholderText(QStringLiteral("s3.amazonaws.com / minio:9000"));
    secretRegion_ = new quesail::ui::TextInput(extPage);
    secretRegion_->setPlaceholderText(QStringLiteral("us-east-1"));
    secretKeyId_ = new quesail::ui::TextInput(extPage);
    secretKeyId_->setPlaceholderText(quesail::trText(QStringLiteral("留空则使用环境变量凭据链")));
    secretAccessKey_ = new quesail::ui::TextInput(extPage);
    secretAccessKey_->setEchoMode(QLineEdit::Password);
    secretAccessKey_->setPlaceholderText(quesail::trText(QStringLiteral("仅本次下发，不写入配置文件")));
    secretUseSsl_ = new quesail::ui::CheckBox(QStringLiteral("HTTPS (USE_SSL)"), extPage);
    secretUseSsl_->setChecked(true);
    secretPathStyle_ = new quesail::ui::CheckBox(QStringLiteral("Path Style (URL_STYLE='path')"), extPage);
    secretPathStyle_->setChecked(true);
    secretPersistent_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("持久化到 DuckDB Secret 存储")), extPage);

    auto *secFlags = new QHBoxLayout();
    secFlags->addWidget(secretUseSsl_);
    secFlags->addWidget(secretPathStyle_);
    secFlags->addWidget(secretPersistent_);
    secFlags->addStretch();

    secForm->addRow(quesail::trText(QStringLiteral("Secret 名称")), secretName_);
    secForm->addRow(QStringLiteral("Endpoint"), secretEndpoint_);
    secForm->addRow(QStringLiteral("Region"), secretRegion_);
    secForm->addRow(QStringLiteral("Access Key ID"), secretKeyId_);
    secForm->addRow(QStringLiteral("Secret Access Key"), secretAccessKey_);
    secForm->addRow(QString(), secFlags);
    extLayout->addLayout(secForm);

    auto *secBtnRow = new QHBoxLayout();
    auto *btnSecList = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新 Secret 列表")), extPage);
    auto *btnSecCreate = new quesail::ui::PushButton(quesail::trText(QStringLiteral("创建 S3 Secret")), extPage);
    auto *btnSecDrop = new quesail::ui::PushButton(quesail::trText(QStringLiteral("删除 Secret")), extPage);
    secBtnRow->addWidget(btnSecList);
    secBtnRow->addWidget(btnSecCreate);
    secBtnRow->addWidget(btnSecDrop);
    secBtnRow->addStretch();
    extLayout->addLayout(secBtnRow);
    const int extTabIndex = tabs_->addTab(extPage, quesail::trText(QStringLiteral("扩展与云凭据")));

    // Tab 3: 存储与 Parquet
    auto *storePage = new QWidget(tabs_);
    auto *storeLayout = new QVBoxLayout(storePage);
    storeLayout->setContentsMargins(12, 12, 12, 12);
    storeLayout->setSpacing(8);

    auto *diagRow = new QHBoxLayout();
    auto *btnMemStorage = new quesail::ui::PushButton(quesail::trText(QStringLiteral("查看内存与存储统计")), storePage);
    auto *btnAttached = new quesail::ui::PushButton(quesail::trText(QStringLiteral("查看附加数据库")), storePage);
    auto *btnSummarize = new quesail::ui::PushButton(quesail::trText(QStringLiteral("数据画像 (SUMMARIZE)")), storePage);
    auto *btnStorageInfo = new quesail::ui::PushButton(quesail::trText(QStringLiteral("列存压缩分析")), storePage);
    auto *btnSpatialPreview = new quesail::ui::PushButton(quesail::trText(QStringLiteral("空间几何 WKT 预览")), storePage);
    diagRow->addWidget(btnMemStorage);
    diagRow->addWidget(btnAttached);
    diagRow->addWidget(btnSummarize);
    diagRow->addWidget(btnStorageInfo);
    diagRow->addWidget(btnSpatialPreview);
    diagRow->addStretch();
    storeLayout->addLayout(diagRow);

    auto *pqForm = new QFormLayout();
    pqForm->setSpacing(6);
    parquetSchema_ = new quesail::ui::TextInput(storePage);
    parquetSchema_->setText(QStringLiteral("main"));
    parquetTable_ = new quesail::ui::TextInput(storePage);
    parquetTable_->setPlaceholderText(quesail::trText(QStringLiteral("表名")));
    parquetCompression_ = new quesail::ui::Select(storePage);
    parquetCompression_->addItems(QStringList{QStringLiteral("ZSTD"), QStringLiteral("SNAPPY"), QStringLiteral("GZIP"), QStringLiteral("UNCOMPRESSED")});

    auto *pqDestRow = new QHBoxLayout();
    parquetDest_ = new quesail::ui::TextInput(storePage);
    parquetDest_->setPlaceholderText(quesail::trText(QStringLiteral("目标 .parquet 文件路径")));
    auto *btnBrowsePqDest = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), storePage);
    auto *btnExportPq = new quesail::ui::PushButton(quesail::trText(QStringLiteral("导出 Parquet")), storePage);
    pqDestRow->addWidget(parquetDest_, 1);
    pqDestRow->addWidget(btnBrowsePqDest);
    pqDestRow->addWidget(btnExportPq);

    auto *impFileRow = new QHBoxLayout();
    importFile_ = new quesail::ui::TextInput(storePage);
    importFile_->setPlaceholderText(quesail::trText(QStringLiteral("源 .parquet / .csv / .tsv / .json 文件路径")));
    auto *btnBrowseImpFile = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), storePage);
    importReplace_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("覆盖同名表")), storePage);
    auto *btnImportFile = new quesail::ui::PushButton(quesail::trText(QStringLiteral("导入建表")), storePage);
    impFileRow->addWidget(importFile_, 1);
    impFileRow->addWidget(btnBrowseImpFile);
    impFileRow->addWidget(importReplace_);
    impFileRow->addWidget(btnImportFile);

    pqForm->addRow(QStringLiteral("Schema"), parquetSchema_);
    pqForm->addRow(quesail::trText(QStringLiteral("表名")), parquetTable_);
    pqForm->addRow(quesail::trText(QStringLiteral("压缩算法")), parquetCompression_);
    pqForm->addRow(quesail::trText(QStringLiteral("表导出 Parquet")), pqDestRow);
    pqForm->addRow(quesail::trText(QStringLiteral("文件导入建表")), impFileRow);
    auto *attachRow = new QHBoxLayout();
    attachAlias_ = new quesail::ui::TextInput(storePage);
    attachAlias_->setPlaceholderText(quesail::trText(QStringLiteral("别名，例如 ext_db")));
    attachTarget_ = new quesail::ui::TextInput(storePage);
    attachTarget_->setPlaceholderText(quesail::trText(QStringLiteral("文件路径或连接 DSN")));
    attachType_ = new quesail::ui::Select(storePage);
    attachType_->addItem(quesail::trText(QStringLiteral("自动")), QString());
    for (const QString &t : {QStringLiteral("DUCKDB"), QStringLiteral("SQLITE"), QStringLiteral("POSTGRES"),
                             QStringLiteral("MYSQL"), QStringLiteral("DUCKLAKE"), QStringLiteral("ICEBERG")})
        attachType_->addItem(t, t);
    attachReadOnly_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("只读")), storePage);
    auto *btnAttach = new quesail::ui::PushButton(quesail::trText(QStringLiteral("挂载 (ATTACH)")), storePage);
    auto *btnDetach = new quesail::ui::PushButton(quesail::trText(QStringLiteral("卸载 (DETACH)")), storePage);
    attachRow->addWidget(attachAlias_);
    attachRow->addWidget(attachTarget_, 1);
    attachRow->addWidget(attachType_);
    attachRow->addWidget(attachReadOnly_);
    attachRow->addWidget(btnAttach);
    attachRow->addWidget(btnDetach);
    pqForm->addRow(quesail::trText(QStringLiteral("动态挂载源")), attachRow);
    storeLayout->addLayout(pqForm);
    storeLayout->addStretch();
    tabs_->addTab(storePage, quesail::trText(QStringLiteral("存储与 Parquet")));

    // Tab 4: 实测计划
    auto *planPage = new QWidget(tabs_);
    auto *planLayout = new QVBoxLayout(planPage);
    planLayout->setContentsMargins(12, 12, 12, 12);
    planLayout->setSpacing(8);
    explainSql_ = new quesail::ui::TextInput(planPage);
    explainSql_->setPlaceholderText(quesail::trText(QStringLiteral("输入 SQL 执行 EXPLAIN ANALYZE")));
    explainJson_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("输出 JSON 格式 (FORMAT JSON)")), planPage);
    explainJson_->setChecked(true);
    auto *btnExplain = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行实测计划")), planPage);
    auto *planRow = new QHBoxLayout();
    planRow->addWidget(explainSql_, 1);
    planRow->addWidget(explainJson_);
    planRow->addWidget(btnExplain);
    planLayout->addLayout(planRow);
    planLayout->addStretch();
    tabs_->addTab(planPage, quesail::trText(QStringLiteral("实测计划")));

    // Tab 5: 湖仓分析
    auto *lakePage = new QWidget(tabs_);
    auto *lakeForm = new QFormLayout(lakePage);
    lakeForm->setContentsMargins(12, 12, 12, 12);
    lakeForm->setSpacing(8);
    lakeFormat_ = new quesail::ui::Select(lakePage);
    lakeFormat_->addItem(QStringLiteral("Iceberg"), int(quesail::DuckDbLakehouseFormat::Iceberg));
    lakeFormat_->addItem(QStringLiteral("Delta Lake"), int(quesail::DuckDbLakehouseFormat::Delta));
    lakePath_ = new quesail::ui::TextInput(lakePage);
    lakePath_->setPlaceholderText(quesail::trText(QStringLiteral("本地目录或 s3:// / https:// 湖仓表路径")));
    lakeIcebergMode_ = new quesail::ui::Select(lakePage);
    lakeIcebergMode_->addItem(quesail::trText(QStringLiteral("扫描数据")), 0);
    lakeIcebergMode_->addItem(quesail::trText(QStringLiteral("查看快照")), 1);
    lakeIcebergMode_->addItem(quesail::trText(QStringLiteral("查看元数据")), 2);
    lakeIcebergMode_->addItem(quesail::trText(QStringLiteral("快照时间旅行")), 3);
    lakeSnapshotId_ = new quesail::ui::NumberInput(lakePage);
    lakeSnapshotId_->setRange(0, 2147483647);
    lakeSnapshotId_->setSpecialValueText(quesail::trText(QStringLiteral("最新快照")));
    lakeLimit_ = new quesail::ui::NumberInput(lakePage);
    lakeLimit_->setRange(1, 100000);
    lakeLimit_->setValue(200);
    auto *btnQueryLake = new quesail::ui::PushButton(quesail::trText(QStringLiteral("查询湖仓")), lakePage);
    lakeForm->addRow(quesail::trText(QStringLiteral("湖仓格式")), lakeFormat_);
    lakeForm->addRow(quesail::trText(QStringLiteral("表路径 / URI")), lakePath_);
    lakeForm->addRow(quesail::trText(QStringLiteral("Iceberg 模式")), lakeIcebergMode_);
    lakeForm->addRow(quesail::trText(QStringLiteral("快照 ID")), lakeSnapshotId_);
    lakeForm->addRow(quesail::trText(QStringLiteral("行数上限")), lakeLimit_);
    lakeForm->addRow(QString(), btnQueryLake);
    tabs_->addTab(lakePage, quesail::trText(QStringLiteral("湖仓分析")));

    output_ = new QPlainTextEdit(this);
    output_->setReadOnly(true);
    output_->setMinimumHeight(200);
    root->addWidget(output_, 1);

    auto *footer = new QHBoxLayout();
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    cancelBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("停止")), this);
    cancelBtn_->setEnabled(false);
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(cancelBtn_);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(cancelBtn_, &QPushButton::clicked, this, [this] {
        if (cancel_)
            cancel_->store(true);
    });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::close);

    // Tab 1 actions
    auto runMaint = [this](quesail::DuckDbMaintenanceOp op, const QString &label) {
        const auto p = profile_;
        runTask(label, [p, op](const quesail::Cancellation &c) {
            const auto res = quesail::runDuckDbMaintenance(p, op, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    };
    connect(btnCheckpoint, &QPushButton::clicked, this, [runMaint] {
        runMaint(quesail::DuckDbMaintenanceOp::Checkpoint, QStringLiteral("CHECKPOINT"));
    });
    connect(btnForceCheckpoint, &QPushButton::clicked, this, [runMaint] {
        runMaint(quesail::DuckDbMaintenanceOp::ForceCheckpoint, QStringLiteral("FORCE CHECKPOINT"));
    });
    connect(btnVacuum, &QPushButton::clicked, this, [runMaint] {
        runMaint(quesail::DuckDbMaintenanceOp::Vacuum, QStringLiteral("VACUUM"));
    });
    connect(btnAnalyze, &QPushButton::clicked, this, [runMaint] {
        runMaint(quesail::DuckDbMaintenanceOp::Analyze, QStringLiteral("ANALYZE"));
    });
    connect(btnInvalid, &QPushButton::clicked, this, [runMaint] {
        runMaint(quesail::DuckDbMaintenanceOp::InvalidObjectsCheck, quesail::trText(QStringLiteral("正在检查无效视图")));
    });
    connect(btnRefreshCfg, &QPushButton::clicked, this, [this] { loadSettings(); });
    connect(btnApplyCfg, &QPushButton::clicked, this, [this] {
        quesail::DuckDbRuntimeSettings s;
        s.memoryLimit = memoryLimit_->text().trimmed();
        s.threads = threads_->value();
        s.tempDirectory = tempDir_->text().trimmed();
        s.preserveInsertionOrder = preserveOrder_->isChecked();
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在应用 DuckDB 配置")), [p, s](const quesail::Cancellation &c) {
            const auto res = quesail::applyDuckDbRuntimeSettings(p, s, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnBrowseExp, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(this, quesail::trText(QStringLiteral("选择 EXPORT DATABASE 目标目录")), exportDir_->text());
        if (!dir.isEmpty()) exportDir_->setText(dir);
    });
    connect(btnDoExp, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString dir = exportDir_->text().trimmed();
        const auto fmt = quesail::DuckDbExportFormat(exportFormat_->currentData().toInt());
        const QString cmp = exportCompression_->currentText();
        runTask(QStringLiteral("EXPORT DATABASE"), [p, dir, fmt, cmp](const quesail::Cancellation &c) {
            const auto res = quesail::exportDuckDbDatabase(p, dir, fmt, cmp, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnBrowseImp, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(this, quesail::trText(QStringLiteral("选择 IMPORT DATABASE 源目录")), importDir_->text());
        if (!dir.isEmpty()) importDir_->setText(dir);
    });
    connect(btnDoImp, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString dir = importDir_->text().trimmed();
        runTask(QStringLiteral("IMPORT DATABASE"), [p, dir](const quesail::Cancellation &c) {
            const auto res = quesail::importDuckDbDatabase(p, dir, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnBrowseCmp, &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getSaveFileName(this, quesail::trText(QStringLiteral("选择目标紧凑 DuckDB 文件")), compactPath_->text(), QStringLiteral("DuckDB (*.duckdb)"));
        if (!file.isEmpty()) compactPath_->setText(file);
    });
    connect(btnDoCmp, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString dst = compactPath_->text().trimmed();
        runTask(quesail::trText(QStringLiteral("正在压缩复制数据库")), [p, dst](const quesail::Cancellation &c) {
            const auto res = quesail::compactDuckDbDatabaseTo(p, dst, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });

    // Tab 2 actions
    connect(extFilterEdit_, &QLineEdit::textChanged, this, [this] { applyExtensionFilter(); });
    connect(extStatusFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { applyExtensionFilter(); });
    connect(extTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *item = extTable_->item(row, 0))
            extName_->setText(item->text());
        if (auto *src = extTable_->item(row, 3)) {
            const bool isCommunity = src->text().contains(QLatin1String("community"), Qt::CaseInsensitive);
            const int idx = extRepo_->findData(isCommunity ? QStringLiteral("community") : QString());
            if (idx >= 0)
                extRepo_->setCurrentIndex(idx);
        }
    });
    connect(extTable_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        auto *nameItem = extTable_->item(row, 0);
        if (!nameItem)
            return;
        const QString name = nameItem->text().trimmed();
        const QString src = extTable_->item(row, 3) ? extTable_->item(row, 3)->text() : QString{};
        const QString repo = src.contains(QLatin1String("community"), Qt::CaseInsensitive) ? QStringLiteral("community") : QString{};
        const bool loaded = nameItem->data(Qt::UserRole).toBool();
        const bool installed = nameItem->data(Qt::UserRole + 1).toBool();
        if (loaded) {
            appendLog(quesail::trText(QStringLiteral("扩展 %1 已加载。")).arg(name));
        } else if (installed) {
            runExtensionAction(quesail::DuckDbExtensionAction::Load, quesail::trText(QStringLiteral("正在加载扩展")), name, repo);
        } else {
            runExtensionAction(quesail::DuckDbExtensionAction::InstallAndLoad, quesail::trText(QStringLiteral("正在安装并加载扩展")), name, repo);
        }
    });
    connect(secretTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *item = secretTable_->item(row, 0))
            secretName_->setText(item->text());
        if (auto *pers = secretTable_->item(row, 3))
            secretPersistent_->setChecked(pers->data(Qt::UserRole).toBool());
    });
    connect(tabs_, &QTabWidget::currentChanged, this, [this, extTabIndex](int index) {
        if (index == extTabIndex && !extTabLoaded_ && !running_.load()) {
            extTabLoaded_ = true;
            refreshExtensionsTable();
        }
    });
    connect(btnExtList, &QPushButton::clicked, this, [this] { refreshExtensionsTable(); });
    connect(btnExtInstall, &QPushButton::clicked, this, [this] {
        runExtensionAction(quesail::DuckDbExtensionAction::Install, quesail::trText(QStringLiteral("正在安装扩展")));
    });
    connect(btnExtLoad, &QPushButton::clicked, this, [this] {
        runExtensionAction(quesail::DuckDbExtensionAction::Load, quesail::trText(QStringLiteral("正在加载扩展")));
    });
    connect(btnExtBoth, &QPushButton::clicked, this, [this] {
        runExtensionAction(quesail::DuckDbExtensionAction::InstallAndLoad, quesail::trText(QStringLiteral("正在安装并加载扩展")));
    });
    connect(btnExtUpdate, &QPushButton::clicked, this, [this] {
        runExtensionAction(quesail::DuckDbExtensionAction::UpdateAll, quesail::trText(QStringLiteral("正在更新全部扩展")));
    });
    connect(btnSecList, &QPushButton::clicked, this, [this] { refreshSecretsTable(); });
    connect(btnSecCreate, &QPushButton::clicked, this, [this] {
        quesail::DuckDbS3SecretRequest req;
        req.spec.secretName = secretName_->text().trimmed();
        req.spec.endpoint = secretEndpoint_->text().trimmed();
        req.spec.region = secretRegion_->text().trimmed();
        req.spec.useSsl = secretUseSsl_->isChecked();
        req.spec.pathStyle = secretPathStyle_->isChecked();
        req.spec.useCredentialChain = secretKeyId_->text().trimmed().isEmpty() && secretAccessKey_->text().isEmpty();
        req.accessKeyId = secretKeyId_->text().trimmed();
        req.secretAccessKey = secretAccessKey_->text();
        req.persistent = secretPersistent_->isChecked();
        secretAccessKey_->clear();
        const auto p = profile_;
        if (running_.load())
            return;
        cancel_ = std::make_shared<std::atomic<bool>>(false);
        const auto token = cancel_;
        setBusy(true, quesail::trText(QStringLiteral("正在创建 S3 Secret")));
        QPointer<DuckDbToolsDialog> self(this);
        auto *thread = QThread::create([self, token, p, req] {
            quesail::DuckDbOpResult res;
            try {
                res = quesail::createDuckDbS3Secret(p, req, token);
            } catch (const std::exception &e) {
                res.error = QString::fromUtf8(e.what());
            } catch (...) {
                res.error = quesail::trText(QStringLiteral("未知错误"));
            }
            if (!self)
                return;
            QMetaObject::invokeMethod(self, [self, res] {
                if (!self)
                    return;
                self->appendLog(res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error));
                self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
                if (res.ok)
                    self->refreshSecretsTable();
            }, Qt::QueuedConnection);
        });
        connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();
    });
    connect(btnSecDrop, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString name = secretName_->text().trimmed();
        const bool persistent = secretPersistent_->isChecked();
        if (running_.load())
            return;
        cancel_ = std::make_shared<std::atomic<bool>>(false);
        const auto token = cancel_;
        setBusy(true, quesail::trText(QStringLiteral("正在删除 Secret")));
        QPointer<DuckDbToolsDialog> self(this);
        auto *thread = QThread::create([self, token, p, name, persistent] {
            quesail::DuckDbOpResult res;
            try {
                res = quesail::dropDuckDbSecret(p, name, persistent, token);
            } catch (const std::exception &e) {
                res.error = QString::fromUtf8(e.what());
            } catch (...) {
                res.error = quesail::trText(QStringLiteral("未知错误"));
            }
            if (!self)
                return;
            QMetaObject::invokeMethod(self, [self, res] {
                if (!self)
                    return;
                self->appendLog(res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error));
                self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
                if (res.ok)
                    self->refreshSecretsTable();
            }, Qt::QueuedConnection);
        });
        connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();
    });

    // Tab 3 actions
    connect(btnMemStorage, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在读取内存与存储统计")), [p](const quesail::Cancellation &c) {
            QString err;
            const QString text = quesail::listDuckDbMemoryAndStorage(p, c, &err);
            return err.isEmpty() ? text : quesail::trText(QStringLiteral("失败：%1")).arg(err);
        });
    });
    connect(btnAttached, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        runTask(quesail::trText(QStringLiteral("正在读取附加数据库")), [p](const quesail::Cancellation &c) {
            QString err;
            const QString text = quesail::listDuckDbAttachedDatabases(p, c, &err);
            return err.isEmpty() ? text : quesail::trText(QStringLiteral("失败：%1")).arg(err);
        });
    });
    connect(btnSummarize, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString s = parquetSchema_->text().trimmed();
        const QString t = parquetTable_->text().trimmed();
        runTask(QStringLiteral("SUMMARIZE"), [p, s, t](const quesail::Cancellation &c) {
            const auto res = quesail::summarizeDuckDbTarget(p, s, t, false, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnStorageInfo, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString s = parquetSchema_->text().trimmed();
        const QString t = parquetTable_->text().trimmed();
        runTask(quesail::trText(QStringLiteral("正在分析列存压缩")), [p, s, t](const quesail::Cancellation &c) {
            const auto res = quesail::inspectDuckDbTableStorage(p, s, t, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnSpatialPreview, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString s = parquetSchema_->text().trimmed();
        const QString t = parquetTable_->text().trimmed();
        runTask(quesail::trText(QStringLiteral("正在预览空间几何数据")), [p, s, t](const quesail::Cancellation &c) {
            const auto res = quesail::previewDuckDbSpatialTable(p, s, t, 100, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnAttach, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        quesail::DuckDbAttachSpec spec;
        spec.alias = attachAlias_->text().trimmed();
        spec.target = attachTarget_->text().trimmed();
        spec.type = attachType_->currentData().toString();
        spec.readOnly = attachReadOnly_->isChecked();
        runTask(QStringLiteral("ATTACH"), [p, spec](const quesail::Cancellation &c) {
            const auto res = quesail::attachDuckDbCatalog(p, spec, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnDetach, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString alias = attachAlias_->text().trimmed();
        runTask(QStringLiteral("DETACH"), [p, alias](const quesail::Cancellation &c) {
            const auto res = quesail::detachDuckDbCatalog(p, alias, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnQueryLake, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const auto fmt = quesail::DuckDbLakehouseFormat(lakeFormat_->currentData().toInt());
        const QString path = lakePath_->text().trimmed();
        const int mode = lakeIcebergMode_->currentData().toInt();
        const auto kind = mode == 1 ? quesail::DuckDbIcebergQueryKind::Snapshots
                        : mode == 2 ? quesail::DuckDbIcebergQueryKind::Metadata
                                    : quesail::DuckDbIcebergQueryKind::ScanData;
        const qint64 snapId = (mode == 3) ? qint64(lakeSnapshotId_->value()) : 0;
        const int lim = lakeLimit_->value();
        runTask(quesail::trText(QStringLiteral("正在查询湖仓表")), [p, fmt, path, kind, snapId, lim](const quesail::Cancellation &c) {
            const auto res = quesail::queryDuckDbLakehouse(p, fmt, path, kind, snapId, lim, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnBrowsePqDest, &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getSaveFileName(this, quesail::trText(QStringLiteral("保存 Parquet 文件")), parquetDest_->text(), QStringLiteral("Parquet (*.parquet)"));
        if (!file.isEmpty()) parquetDest_->setText(file);
    });
    connect(btnExportPq, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString s = parquetSchema_->text().trimmed();
        const QString t = parquetTable_->text().trimmed();
        const QString dst = parquetDest_->text().trimmed();
        const QString cmp = parquetCompression_->currentText();
        runTask(quesail::trText(QStringLiteral("正在导出 Parquet")), [p, s, t, dst, cmp](const quesail::Cancellation &c) {
            const auto res = quesail::exportDuckDbTableToParquet(p, s, t, dst, cmp, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });
    connect(btnBrowseImpFile, &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getOpenFileName(
            this, quesail::trText(QStringLiteral("选择数据文件")), importFile_->text(),
            QStringLiteral("Data Files (*.parquet *.pq *.csv *.tsv *.json *.jsonl *.ndjson);;*"));
        if (!file.isEmpty()) importFile_->setText(file);
    });
    connect(btnImportFile, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString s = parquetSchema_->text().trimmed();
        const QString t = parquetTable_->text().trimmed();
        const QString src = importFile_->text().trimmed();
        const bool rep = importReplace_->isChecked();
        runTask(quesail::trText(QStringLiteral("正在导入数据文件")), [p, s, t, src, rep](const quesail::Cancellation &c) {
            const auto res = quesail::importFileIntoDuckDbTable(p, s, t, src, rep, c);
            return res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error);
        });
    });

    // Tab 4 actions
    connect(btnExplain, &QPushButton::clicked, this, [this] {
        const auto p = profile_;
        const QString sql = explainSql_->text();
        const bool jsonFmt = explainJson_->isChecked();
        runTask(QStringLiteral("EXPLAIN ANALYZE"), [p, sql, jsonFmt](const quesail::Cancellation &c) {
            QString err;
            const QString plan = quesail::explainDuckDbAnalyze(p, sql, jsonFmt, c, &err);
            return err.isEmpty() ? plan : quesail::trText(QStringLiteral("失败：%1")).arg(err);
        });
    });
}

void DuckDbToolsDialog::setBusy(bool busy, const QString &statusText) {
    running_.store(busy);
    cancelBtn_->setEnabled(busy);
    if (!statusText.isEmpty())
        statusLabel_->setText(statusText);
}

void DuckDbToolsDialog::appendLog(const QString &text) {
    output_->setPlainText(text);
}

void DuckDbToolsDialog::runTask(const QString &label, std::function<QString(const quesail::Cancellation &)> work) {
    if (running_.load())
        return;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    const auto token = cancel_;
    setBusy(true, label);
    QPointer<DuckDbToolsDialog> self(this);
    auto *thread = QThread::create([self, token, work = std::move(work)]() mutable {
        QString text;
        try {
            text = work(token);
        } catch (const std::exception &e) {
            text = quesail::trText(QStringLiteral("失败：%1")).arg(QString::fromUtf8(e.what()));
        } catch (...) {
            text = quesail::trText(QStringLiteral("执行过程中发生未知错误。"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self, [self, text] {
            if (!self)
                return;
            self->appendLog(text);
            self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DuckDbToolsDialog::loadSettings() {
    if (running_.load())
        return;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    const auto token = cancel_;
    const auto p = profile_;
    setBusy(true, quesail::trText(QStringLiteral("正在读取 DuckDB 状态")));
    QPointer<DuckDbToolsDialog> self(this);
    auto *thread = QThread::create([self, token, p] {
        QString err;
        quesail::DuckDbRuntimeSettings s;
        try {
            s = quesail::readDuckDbRuntimeSettings(p, token, &err);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("未知错误"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self, [self, s, err] {
            if (!self)
                return;
            if (!err.isEmpty()) {
                self->summaryLabel_->setText(quesail::trText(QStringLiteral("读取失败：%1")).arg(err));
                self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
                return;
            }
            self->memoryLimit_->setText(s.memoryLimit);
            self->threads_->setValue(s.threads);
            self->tempDir_->setText(s.tempDirectory);
            self->preserveOrder_->setChecked(s.preserveInsertionOrder);
            self->summaryLabel_->setText(
                quesail::trText(QStringLiteral("DuckDB %1 · 模式 %2 · 库体积 %3 · 内存占用 %4"))
                    .arg(s.duckdbVersion.isEmpty() ? QStringLiteral("DuckDB") : s.duckdbVersion,
                         s.accessMode.isEmpty() ? QStringLiteral("-") : s.accessMode,
                         formatDuckBytes(s.databaseSizeBytes),
                         formatDuckBytes(s.memoryUsageBytes)));
            self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DuckDbToolsDialog::applyExtensionFilter() {
    if (!extTable_)
        return;
    const QString keyword = extFilterEdit_ ? extFilterEdit_->text().trimmed() : QString{};
    const int statusMode = extStatusFilter_ ? extStatusFilter_->currentData().toInt() : 0;
    extTable_->setRowCount(0);
    for (int i = 0; i < int(cachedExtensions_.size()); ++i) {
        const auto &e = cachedExtensions_.at(i);
        if (statusMode == 1 && !e.loaded) continue;
        if (statusMode == 2 && !e.installed) continue;
        if (statusMode == 3 && e.installed) continue;
        if (!keyword.isEmpty() &&
            !e.name.contains(keyword, Qt::CaseInsensitive) &&
            !e.description.contains(keyword, Qt::CaseInsensitive))
            continue;
        const int row = extTable_->rowCount();
        extTable_->insertRow(row);
        auto *nameItem = new QTableWidgetItem(e.name);
        nameItem->setData(Qt::UserRole, e.loaded);
        nameItem->setData(Qt::UserRole + 1, e.installed);
        const QString statusText = e.loaded
            ? quesail::trText(QStringLiteral("已加载"))
            : (e.installed ? quesail::trText(QStringLiteral("已安装")) : quesail::trText(QStringLiteral("未安装")));
        const QString sourceText = !e.installedFrom.trimmed().isEmpty() ? e.installedFrom : e.installMode;
        extTable_->setItem(row, 0, nameItem);
        extTable_->setItem(row, 1, new QTableWidgetItem(statusText));
        extTable_->setItem(row, 2, new QTableWidgetItem(e.version));
        extTable_->setItem(row, 3, new QTableWidgetItem(sourceText));
        extTable_->setItem(row, 4, new QTableWidgetItem(e.description));
    }
}

void DuckDbToolsDialog::refreshExtensionsTable() {
    if (running_.load())
        return;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    const auto token = cancel_;
    const auto p = profile_;
    setBusy(true, quesail::trText(QStringLiteral("正在读取扩展列表")));
    QPointer<DuckDbToolsDialog> self(this);
    auto *thread = QThread::create([self, token, p] {
        QString err;
        QVector<quesail::DuckDbExtensionInfo> list;
        try {
            list = quesail::listDuckDbExtensions(p, token, &err);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("未知错误"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self, [self, list, err] {
            if (!self)
                return;
            if (!err.isEmpty()) {
                self->appendLog(quesail::trText(QStringLiteral("失败：%1")).arg(err));
            } else {
                self->cachedExtensions_ = list;
                self->applyExtensionFilter();
                self->appendLog(quesail::trText(QStringLiteral("已加载 %1 个扩展条目。")).arg(int(list.size())));
            }
            self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
            if (err.isEmpty() && self->secretTable_ && self->secretTable_->rowCount() == 0)
                self->refreshSecretsTable();
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DuckDbToolsDialog::runExtensionAction(quesail::DuckDbExtensionAction act, const QString &label,
                                           const QString &overrideName, const QString &overrideRepo) {
    if (running_.load())
        return;
    const auto p = profile_;
    const QString name = overrideName.isEmpty() ? extName_->text().trimmed() : overrideName.trimmed();
    const QString repo = overrideRepo.isEmpty() ? extRepo_->currentData().toString() : overrideRepo;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    const auto token = cancel_;
    setBusy(true, label);
    QPointer<DuckDbToolsDialog> self(this);
    auto *thread = QThread::create([self, token, p, name, act, repo] {
        quesail::DuckDbOpResult res;
        try {
            res = quesail::manageDuckDbExtension(p, name, act, repo, token);
        } catch (const std::exception &e) {
            res.error = QString::fromUtf8(e.what());
        } catch (...) {
            res.error = quesail::trText(QStringLiteral("未知错误"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self, [self, res] {
            if (!self)
                return;
            self->appendLog(res.ok ? res.summary : quesail::trText(QStringLiteral("失败：%1")).arg(res.error));
            self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
            if (res.ok)
                self->refreshExtensionsTable();
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DuckDbToolsDialog::refreshSecretsTable() {
    if (running_.load())
        return;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    const auto token = cancel_;
    const auto p = profile_;
    setBusy(true, quesail::trText(QStringLiteral("正在读取 Secret 列表")));
    QPointer<DuckDbToolsDialog> self(this);
    auto *thread = QThread::create([self, token, p] {
        QString err;
        QVector<quesail::DuckDbSecretInfo> list;
        try {
            list = quesail::listDuckDbSecrets(p, token, &err);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("未知错误"));
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self, [self, list, err] {
            if (!self)
                return;
            if (!err.isEmpty()) {
                self->appendLog(quesail::trText(QStringLiteral("失败：%1")).arg(err));
            } else if (self->secretTable_) {
                self->secretTable_->setRowCount(0);
                for (int i = 0; i < int(list.size()); ++i) {
                    const auto &s = list.at(i);
                    const int row = self->secretTable_->rowCount();
                    self->secretTable_->insertRow(row);
                    auto *persItem = new QTableWidgetItem(s.persistent ? quesail::trText(QStringLiteral("是")) : quesail::trText(QStringLiteral("否")));
                    persItem->setData(Qt::UserRole, s.persistent);
                    self->secretTable_->setItem(row, 0, new QTableWidgetItem(s.name));
                    self->secretTable_->setItem(row, 1, new QTableWidgetItem(s.type));
                    self->secretTable_->setItem(row, 2, new QTableWidgetItem(s.provider));
                    self->secretTable_->setItem(row, 3, persItem);
                    self->secretTable_->setItem(row, 4, new QTableWidgetItem(s.scope));
                }
            }
            self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
