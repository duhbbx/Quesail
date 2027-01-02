// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_transfer_scale_panel.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QFont>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace quesail::desktop {

DataTransferScalePanel::DataTransferScalePanel(QWidget *parent)
    : QFrame(parent) {
    setObjectName(QStringLiteral("transferScalePanel"));
    quesail::ui::styleCardPanel(this);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *headerRow = new QHBoxLayout;
    headerRow->setContentsMargins(0, 0, 0, 0);
    auto *title = new QLabel(QStringLiteral("大规模与在线迁移选项"), this);
    QFont titleFont = title->font();
    titleFont.setBold(true);
    title->setFont(titleFont);
    enableScaleCheck_ = new quesail::ui::CheckBox(QStringLiteral("启用高速分片流水线（推荐）"), this);
    enableScaleCheck_->setObjectName(QStringLiteral("transferScaleEnabled"));
    enableScaleCheck_->setChecked(true);
    headerRow->addWidget(title);
    headerRow->addSpacing(12);
    headerRow->addWidget(enableScaleCheck_);
    headerRow->addStretch();
    root->addLayout(headerRow);

    auto *grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);

    availabilitySelect_ = new quesail::ui::Select(this);
    availabilitySelect_->setObjectName(QStringLiteral("transferAvailabilityMode"));
    availabilitySelect_->addItem(QStringLiteral("离线极速全量"), int(quesail::MigrationAvailabilityMode::OfflineFast));
    availabilitySelect_->addItem(QStringLiteral("一致快照全量"), int(quesail::MigrationAvailabilityMode::ConsistentSnapshot));
    availabilitySelect_->addItem(QStringLiteral("在线不停机（快照 + CDC 割接）"), int(quesail::MigrationAvailabilityMode::OnlineCdcCutover));

    topologySelect_ = new quesail::ui::Select(this);
    topologySelect_->setObjectName(QStringLiteral("transferExecutionTopology"));
    topologySelect_->addItem(QStringLiteral("本机并发引擎"), int(quesail::MigrationExecutionTopology::LocalInProcess));
    topologySelect_->addItem(QStringLiteral("同 VPC 远程 Worker"), int(quesail::MigrationExecutionTopology::RemoteEdgeWorker));
    topologySelect_->addItem(QStringLiteral("分布式分片集群"), int(quesail::MigrationExecutionTopology::DistributedCluster));
    topologySelect_->addItem(QStringLiteral("对象存储中转直灌"), int(quesail::MigrationExecutionTopology::ObjectStorageStage));

    writeTierSelect_ = new quesail::ui::Select(this);
    writeTierSelect_->setObjectName(QStringLiteral("transferWriteTierPolicy"));
    writeTierSelect_->addItem(QStringLiteral("自动最优（Bulk -> 批绑定 -> 多行）"), int(quesail::MigrationWriteTierPolicy::AutoFastest));
    writeTierSelect_->addItem(QStringLiteral("仅原生 Bulk 流"), int(quesail::MigrationWriteTierPolicy::BulkOnly));
    writeTierSelect_->addItem(QStringLiteral("批量预编译绑定"), int(quesail::MigrationWriteTierPolicy::PreparedBatch));
    writeTierSelect_->addItem(QStringLiteral("标准 SQL 写入"), int(quesail::MigrationWriteTierPolicy::SqlInsert));

    verifyModeSelect_ = new quesail::ui::Select(this);
    verifyModeSelect_->setObjectName(QStringLiteral("transferVerifyMode"));
    verifyModeSelect_->addItem(QStringLiteral("分片指纹校验（百亿级推荐）"), int(quesail::MigrationVerificationMode::ChunkFingerprint));
    verifyModeSelect_->addItem(QStringLiteral("主键抽样校验"), int(quesail::MigrationVerificationMode::SampledPk));
    verifyModeSelect_->addItem(QStringLiteral("跳过校验"), int(quesail::MigrationVerificationMode::None));

    rowCountModeSelect_ = new quesail::ui::Select(this);
    rowCountModeSelect_->setObjectName(QStringLiteral("transferRowCountStrategy"));
    rowCountModeSelect_->addItem(QStringLiteral("系统表快速估算"), int(quesail::MigrationRowCountStrategy::EstimatedFast));
    rowCountModeSelect_->addItem(QStringLiteral("精确 COUNT(*)"), int(quesail::MigrationRowCountStrategy::ExactCount));

    chunkRowsInput_ = new quesail::ui::NumberInput(this);
    chunkRowsInput_->setObjectName(QStringLiteral("transferChunkTargetRows"));
    chunkRowsInput_->setRange(1000, 10000000);
    chunkRowsInput_->setSingleStep(50000);
    chunkRowsInput_->setValue(500000);
    chunkRowsInput_->setSuffix(QStringLiteral(" 行/片"));

    maxChunksInput_ = new quesail::ui::NumberInput(this);
    maxChunksInput_->setObjectName(QStringLiteral("transferMaxConcurrentChunks"));
    maxChunksInput_->setRange(1, 64);
    maxChunksInput_->setValue(8);
    maxChunksInput_->setSuffix(QStringLiteral(" 并发"));

    truncateFastCheck_ = new quesail::ui::CheckBox(QStringLiteral("清表优先 TRUNCATE"), this);
    truncateFastCheck_->setChecked(true);
    walCheckpointCheck_ = new quesail::ui::CheckBox(QStringLiteral("SQLite WAL 分片续传"), this);
    walCheckpointCheck_->setChecked(true);
    adaptiveGuardCheck_ = new quesail::ui::CheckBox(QStringLiteral("自适应源库限流保护"), this);
    adaptiveGuardCheck_->setChecked(true);

    grid->addWidget(new QLabel(QStringLiteral("可用性模式"), this), 0, 0);
    grid->addWidget(availabilitySelect_, 0, 1);
    grid->addWidget(new QLabel(QStringLiteral("运行拓扑"), this), 0, 2);
    grid->addWidget(topologySelect_, 0, 3);
    grid->addWidget(new QLabel(QStringLiteral("写入通道"), this), 0, 4);
    grid->addWidget(writeTierSelect_, 0, 5);

    grid->addWidget(new QLabel(QStringLiteral("校验策略"), this), 1, 0);
    grid->addWidget(verifyModeSelect_, 1, 1);
    grid->addWidget(new QLabel(QStringLiteral("行数统计"), this), 1, 2);
    grid->addWidget(rowCountModeSelect_, 1, 3);
    grid->addWidget(new QLabel(QStringLiteral("分片规模"), this), 1, 4);
    auto *shardRow = new QHBoxLayout;
    shardRow->setContentsMargins(0, 0, 0, 0);
    shardRow->setSpacing(6);
    shardRow->addWidget(chunkRowsInput_);
    shardRow->addWidget(maxChunksInput_);
    grid->addLayout(shardRow, 1, 5);

    auto *flagsRow = new QHBoxLayout;
    flagsRow->setContentsMargins(0, 0, 0, 0);
    flagsRow->setSpacing(12);
    flagsRow->addWidget(truncateFastCheck_);
    flagsRow->addWidget(walCheckpointCheck_);
    flagsRow->addWidget(adaptiveGuardCheck_);
    flagsRow->addStretch();
    grid->addLayout(flagsRow, 2, 0, 1, 6);
    root->addLayout(grid);

    // Online CDC & Cutover section
    cdcRow_ = new QWidget(this);
    auto *cdcLayout = new QHBoxLayout(cdcRow_);
    cdcLayout->setContentsMargins(0, 2, 0, 0);
    cdcLayout->setSpacing(8);
    cdcEngineSelect_ = new quesail::ui::Select(cdcRow_);
    cdcEngineSelect_->addItem(QStringLiteral("自动适配 CDC"), QStringLiteral("auto"));
    cdcEngineSelect_->addItem(QStringLiteral("原生日志订阅"), QStringLiteral("native"));
    cdcEngineSelect_->addItem(QStringLiteral("外部流 (Debezium/Kafka)"), QStringLiteral("external"));
    cdcEngineSelect_->addItem(QStringLiteral("通用水位增量"), QStringLiteral("watermark"));
    watermarkColInput_ = new quesail::ui::TextInput(cdcRow_);
    watermarkColInput_->setPlaceholderText(QStringLiteral("水位列名（如 updated_at）"));
    replayParallelInput_ = new quesail::ui::NumberInput(cdcRow_);
    replayParallelInput_->setRange(1, 32);
    replayParallelInput_->setValue(4);
    replayParallelInput_->setSuffix(QStringLiteral(" 通道"));
    autoAdvanceSeqCheck_ = new quesail::ui::CheckBox(QStringLiteral("自动校准序列"), cdcRow_);
    autoAdvanceSeqCheck_->setChecked(true);
    reverseSyncCheck_ = new quesail::ui::CheckBox(QStringLiteral("预留反向回滚"), cdcRow_);
    cutoverStatusLabel_ = new QLabel(QStringLiteral("增量未启动"), cdcRow_);
    cutoverButton_ = new quesail::ui::PushButton(QStringLiteral("执行割接"), cdcRow_);
    cutoverButton_->setObjectName(QStringLiteral("transferExecuteCutover"));
    cutoverButton_->setEnabled(false);

    cdcLayout->addWidget(new QLabel(QStringLiteral("CDC 引擎"), cdcRow_));
    cdcLayout->addWidget(cdcEngineSelect_);
    cdcLayout->addWidget(watermarkColInput_);
    cdcLayout->addWidget(replayParallelInput_);
    cdcLayout->addWidget(autoAdvanceSeqCheck_);
    cdcLayout->addWidget(reverseSyncCheck_);
    cdcLayout->addStretch();
    cdcLayout->addWidget(cutoverStatusLabel_);
    cdcLayout->addWidget(cutoverButton_);
    root->addWidget(cdcRow_);

    // Distributed Coordinator section
    distributedRow_ = new QWidget(this);
    auto *distLayout = new QHBoxLayout(distributedRow_);
    distLayout->setContentsMargins(0, 2, 0, 0);
    distLayout->setSpacing(8);
    coordinatorUrlInput_ = new quesail::ui::TextInput(distributedRow_);
    coordinatorUrlInput_->setPlaceholderText(QStringLiteral("Coordinator URL（如 https://quesail-master/api/v1）"));
    zoneIdInput_ = new quesail::ui::TextInput(distributedRow_);
    zoneIdInput_->setPlaceholderText(QStringLiteral("亲和区域 ID（可选）"));
    distLayout->addWidget(new QLabel(QStringLiteral("控制面地址"), distributedRow_));
    distLayout->addWidget(coordinatorUrlInput_, 2);
    distLayout->addWidget(new QLabel(QStringLiteral("区域"), distributedRow_));
    distLayout->addWidget(zoneIdInput_, 1);
    root->addWidget(distributedRow_);

    // Object Storage Staging section
    objectStageRow_ = new QWidget(this);
    auto *stageLayout = new QHBoxLayout(objectStageRow_);
    stageLayout->setContentsMargins(0, 2, 0, 0);
    stageLayout->setSpacing(8);
    bucketInput_ = new quesail::ui::TextInput(objectStageRow_);
    bucketInput_->setPlaceholderText(QStringLiteral("S3/OSS Bucket（留空使用本地中转目录）"));
    prefixInput_ = new quesail::ui::TextInput(objectStageRow_);
    prefixInput_->setText(QStringLiteral("quesail-migration"));
    stageFormatSelect_ = new quesail::ui::Select(objectStageRow_);
    stageFormatSelect_->addItem(QStringLiteral("CSV"), QStringLiteral("csv"));
    stageFormatSelect_->addItem(QStringLiteral("JSONL"), QStringLiteral("jsonl"));
    stageFormatSelect_->addItem(QStringLiteral("Parquet"), QStringLiteral("parquet"));
    stageLayout->addWidget(new QLabel(QStringLiteral("中转 Bucket"), objectStageRow_));
    stageLayout->addWidget(bucketInput_, 2);
    stageLayout->addWidget(new QLabel(QStringLiteral("前缀"), objectStageRow_));
    stageLayout->addWidget(prefixInput_, 1);
    stageLayout->addWidget(new QLabel(QStringLiteral("格式"), objectStageRow_));
    stageLayout->addWidget(stageFormatSelect_);
    root->addWidget(objectStageRow_);

    const auto emitChanged = [this]() {
        syncConditionalVisibility();
        emit optionsChanged();
    };
    connect(availabilitySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, emitChanged);
    connect(topologySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, emitChanged);
    connect(writeTierSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, emitChanged);
    connect(verifyModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, emitChanged);
    connect(rowCountModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, emitChanged);
    connect(enableScaleCheck_, &QCheckBox::toggled, this, emitChanged);
    connect(cutoverButton_, &QPushButton::clicked, this, &DataTransferScalePanel::cutoverRequested);

    syncConditionalVisibility();
}

void DataTransferScalePanel::syncConditionalVisibility() {
    const auto avail = static_cast<quesail::MigrationAvailabilityMode>(availabilitySelect_->currentData().toInt());
    const auto topo = static_cast<quesail::MigrationExecutionTopology>(topologySelect_->currentData().toInt());
    cdcRow_->setVisible(avail == quesail::MigrationAvailabilityMode::OnlineCdcCutover);
    distributedRow_->setVisible(topo == quesail::MigrationExecutionTopology::DistributedCluster ||
                                topo == quesail::MigrationExecutionTopology::RemoteEdgeWorker);
    objectStageRow_->setVisible(topo == quesail::MigrationExecutionTopology::ObjectStorageStage);
}

quesail::ScaleMigrationOptions DataTransferScalePanel::options() const {
    quesail::ScaleMigrationOptions opts;
    opts.enableScalePipeline = enableScaleCheck_->isChecked();
    opts.availabilityMode = static_cast<quesail::MigrationAvailabilityMode>(availabilitySelect_->currentData().toInt());
    opts.executionTopology = static_cast<quesail::MigrationExecutionTopology>(topologySelect_->currentData().toInt());
    opts.writeTierPolicy = static_cast<quesail::MigrationWriteTierPolicy>(writeTierSelect_->currentData().toInt());
    opts.verificationMode = static_cast<quesail::MigrationVerificationMode>(verifyModeSelect_->currentData().toInt());
    opts.rowCountStrategy = static_cast<quesail::MigrationRowCountStrategy>(rowCountModeSelect_->currentData().toInt());
    opts.chunkTargetRows = chunkRowsInput_->value();
    opts.maxConcurrentChunks = maxChunksInput_->value();
    opts.preferTruncateOverDelete = truncateFastCheck_->isChecked();
    opts.useSqliteWalCheckpoints = walCheckpointCheck_->isChecked();
    opts.sourceGuard.adaptiveBackoff = adaptiveGuardCheck_->isChecked();
    opts.onlineCdc.cdcEngine = cdcEngineSelect_->currentData().toString();
    opts.onlineCdc.watermarkColumn = watermarkColInput_->text().trimmed();
    opts.onlineCdc.replayParallelism = replayParallelInput_->value();
    opts.onlineCdc.autoAdvanceSequences = autoAdvanceSeqCheck_->isChecked();
    opts.onlineCdc.enableReverseSync = reverseSyncCheck_->isChecked();
    opts.remoteCoordinatorUrl = coordinatorUrlInput_->text().trimmed();
    opts.edgeZoneId = zoneIdInput_->text().trimmed();
    opts.objectStage.bucket = bucketInput_->text().trimmed();
    opts.objectStage.prefix = prefixInput_->text().trimmed();
    opts.objectStage.format = stageFormatSelect_->currentData().toString();
    return opts;
}

void DataTransferScalePanel::setOptions(const quesail::ScaleMigrationOptions &opts) {
    QSignalBlocker b1(availabilitySelect_);
    QSignalBlocker b2(topologySelect_);
    QSignalBlocker b3(writeTierSelect_);
    QSignalBlocker b4(verifyModeSelect_);
    QSignalBlocker b5(rowCountModeSelect_);
    enableScaleCheck_->setChecked(opts.enableScalePipeline);
    availabilitySelect_->setCurrentIndex(qMax(0, availabilitySelect_->findData(int(opts.availabilityMode))));
    topologySelect_->setCurrentIndex(qMax(0, topologySelect_->findData(int(opts.executionTopology))));
    writeTierSelect_->setCurrentIndex(qMax(0, writeTierSelect_->findData(int(opts.writeTierPolicy))));
    verifyModeSelect_->setCurrentIndex(qMax(0, verifyModeSelect_->findData(int(opts.verificationMode))));
    rowCountModeSelect_->setCurrentIndex(qMax(0, rowCountModeSelect_->findData(int(opts.rowCountStrategy))));
    chunkRowsInput_->setValue(qBound(1000, int(opts.chunkTargetRows), 10000000));
    maxChunksInput_->setValue(qBound(1, opts.maxConcurrentChunks, 64));
    truncateFastCheck_->setChecked(opts.preferTruncateOverDelete);
    walCheckpointCheck_->setChecked(opts.useSqliteWalCheckpoints);
    adaptiveGuardCheck_->setChecked(opts.sourceGuard.adaptiveBackoff);
    const int cdcIdx = cdcEngineSelect_->findData(opts.onlineCdc.cdcEngine);
    if (cdcIdx >= 0) cdcEngineSelect_->setCurrentIndex(cdcIdx);
    watermarkColInput_->setText(opts.onlineCdc.watermarkColumn);
    replayParallelInput_->setValue(qBound(1, opts.onlineCdc.replayParallelism, 32));
    autoAdvanceSeqCheck_->setChecked(opts.onlineCdc.autoAdvanceSequences);
    reverseSyncCheck_->setChecked(opts.onlineCdc.enableReverseSync);
    coordinatorUrlInput_->setText(opts.remoteCoordinatorUrl);
    zoneIdInput_->setText(opts.edgeZoneId);
    bucketInput_->setText(opts.objectStage.bucket);
    prefixInput_->setText(opts.objectStage.prefix);
    const int fmtIdx = stageFormatSelect_->findData(opts.objectStage.format);
    if (fmtIdx >= 0) stageFormatSelect_->setCurrentIndex(fmtIdx);
    syncConditionalVisibility();
}

void DataTransferScalePanel::setEditable(bool editable) {
    enableScaleCheck_->setEnabled(editable);
    availabilitySelect_->setEnabled(editable);
    topologySelect_->setEnabled(editable);
    writeTierSelect_->setEnabled(editable);
    verifyModeSelect_->setEnabled(editable);
    rowCountModeSelect_->setEnabled(editable);
    chunkRowsInput_->setEnabled(editable);
    maxChunksInput_->setEnabled(editable);
    truncateFastCheck_->setEnabled(editable);
    walCheckpointCheck_->setEnabled(editable);
    adaptiveGuardCheck_->setEnabled(editable);
    cdcEngineSelect_->setEnabled(editable);
    watermarkColInput_->setEnabled(editable);
    replayParallelInput_->setEnabled(editable);
    autoAdvanceSeqCheck_->setEnabled(editable);
    reverseSyncCheck_->setEnabled(editable);
    coordinatorUrlInput_->setEnabled(editable);
    zoneIdInput_->setEnabled(editable);
    bucketInput_->setEnabled(editable);
    prefixInput_->setEnabled(editable);
    stageFormatSelect_->setEnabled(editable);
}

void DataTransferScalePanel::updateCutoverStatus(const QString &statusText, qint64 lagMs, bool ready) {
    cutoverStatusLabel_->setText(
        quesail::trText(QStringLiteral("%1（延迟 %2 ms）")).arg(statusText).arg(qMax<qint64>(0, lagMs)));
    cutoverButton_->setEnabled(ready);
}

} // namespace quesail::desktop
