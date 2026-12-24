// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_ingest_page.hpp"

#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"

#include <QClipboard>
#include <QComboBox>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QVBoxLayout>

#include <stdexcept>

namespace quesail::ui {
namespace {

QStringList splitCommaList(const QString &raw) {
    QStringList out;
    const QStringList parts = raw.split(QLatin1Char(','));
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString item = parts.at(i).trimmed();
        if (!item.isEmpty())
            out.append(item);
    }
    return out;
}

} // namespace

DorisIngestPage::DorisIngestPage(DorisPageHost host, QWidget *parent)
    : QWidget(parent), host_(std::move(host)) {
    setObjectName(QStringLiteral("dorisIngestPage"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(10);

    root->addWidget(buildRoutineLoadCard());
    root->addWidget(buildS3TvfCard());
    root->addWidget(buildMigrationPlannerCard());
    root->addStretch(1);
}

QWidget *DorisIngestPage::buildRoutineLoadCard() {
    auto *card = dorisUi::makeCard(this, cards_);
    auto *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(
        trText(QStringLiteral("Kafka Routine Load 创建向导")), card));

    auto *hint = new QLabel(
        trText(QStringLiteral("生成 Apache Doris CREATE ROUTINE LOAD 语句；预览与复制时 SASL 密码自动脱敏为 ***。")),
        card);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    layout->addWidget(hint);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    auto *targetRow = new QHBoxLayout;
    targetRow->setContentsMargins(0, 0, 0, 0);
    targetRow->setSpacing(8);
    rlDbInput_ = new TextInput(card);
    rlDbInput_->setObjectName(QStringLiteral("dorisRoutineLoadDb"));
    rlDbInput_->setPlaceholderText(trText(QStringLiteral("数据库")));
    rlDbInput_->setText(host_.profile.database);
    rlJobInput_ = new TextInput(card);
    rlJobInput_->setObjectName(QStringLiteral("dorisRoutineLoadJob"));
    rlJobInput_->setPlaceholderText(trText(QStringLiteral("作业名")));
    rlTableInput_ = new TextInput(card);
    rlTableInput_->setObjectName(QStringLiteral("dorisRoutineLoadTable"));
    rlTableInput_->setPlaceholderText(trText(QStringLiteral("目标表")));
    targetRow->addWidget(rlDbInput_, 1);
    targetRow->addWidget(rlJobInput_, 1);
    targetRow->addWidget(rlTableInput_, 1);
    form->addRow(trText(QStringLiteral("目标库 / 作业 / 表")), targetRow);

    auto *kafkaRow = new QHBoxLayout;
    kafkaRow->setContentsMargins(0, 0, 0, 0);
    kafkaRow->setSpacing(8);
    rlBrokersInput_ = new TextInput(card);
    rlBrokersInput_->setObjectName(QStringLiteral("dorisRoutineLoadBrokers"));
    rlBrokersInput_->setPlaceholderText(QStringLiteral("127.0.0.1:9092"));
    rlTopicInput_ = new TextInput(card);
    rlTopicInput_->setObjectName(QStringLiteral("dorisRoutineLoadTopic"));
    rlTopicInput_->setPlaceholderText(trText(QStringLiteral("Kafka Topic")));
    kafkaRow->addWidget(rlBrokersInput_, 2);
    kafkaRow->addWidget(rlTopicInput_, 1);
    form->addRow(trText(QStringLiteral("Brokers / Topic")), kafkaRow);

    auto *fmtRow = new QHBoxLayout;
    fmtRow->setContentsMargins(0, 0, 0, 0);
    fmtRow->setSpacing(8);
    rlFormatSelect_ = new Select(card);
    rlFormatSelect_->setObjectName(QStringLiteral("dorisRoutineLoadFormat"));
    rlFormatSelect_->addItem(QStringLiteral("JSON"), QStringLiteral("json"));
    rlFormatSelect_->addItem(QStringLiteral("CSV"), QStringLiteral("csv"));
    rlSepInput_ = new TextInput(card);
    rlSepInput_->setObjectName(QStringLiteral("dorisRoutineLoadSeparator"));
    rlSepInput_->setText(QStringLiteral(","));
    rlSepInput_->setMaximumWidth(80);
    rlStripArrayCheck_ = new CheckBox(trText(QStringLiteral("剥离外层数组")), card);
    rlStripArrayCheck_->setObjectName(QStringLiteral("dorisRoutineLoadStripOuterArray"));
    fmtRow->addWidget(rlFormatSelect_);
    fmtRow->addWidget(new QLabel(trText(QStringLiteral("分隔符")), card));
    fmtRow->addWidget(rlSepInput_);
    fmtRow->addWidget(rlStripArrayCheck_);
    fmtRow->addStretch(1);
    form->addRow(trText(QStringLiteral("数据格式")), fmtRow);

    rlColumnsInput_ = new TextInput(card);
    rlColumnsInput_->setObjectName(QStringLiteral("dorisRoutineLoadColumns"));
    rlColumnsInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 id, name, event_time")));
    form->addRow(trText(QStringLiteral("列映射")), rlColumnsInput_);

    rlWhereInput_ = new TextInput(card);
    rlWhereInput_->setObjectName(QStringLiteral("dorisRoutineLoadWhere"));
    rlWhereInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 status = 'active'")));
    form->addRow(trText(QStringLiteral("过滤条件 WHERE")), rlWhereInput_);

    rlJsonPathsInput_ = new TextInput(card);
    rlJsonPathsInput_->setObjectName(QStringLiteral("dorisRoutineLoadJsonPaths"));
    rlJsonPathsInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 [\"$.id\",\"$.name\"]")));
    form->addRow(trText(QStringLiteral("JSON Paths")), rlJsonPathsInput_);

    auto *tuneRow = new QHBoxLayout;
    tuneRow->setContentsMargins(0, 0, 0, 0);
    tuneRow->setSpacing(8);
    rlConcurrentSpin_ = new NumberInput(card);
    rlConcurrentSpin_->setObjectName(QStringLiteral("dorisRoutineLoadConcurrency"));
    rlConcurrentSpin_->setRange(1, 64);
    rlConcurrentSpin_->setValue(1);
    rlBatchIntervalSpin_ = new NumberInput(card);
    rlBatchIntervalSpin_->setObjectName(QStringLiteral("dorisRoutineLoadBatchInterval"));
    rlBatchIntervalSpin_->setRange(5, 300);
    rlBatchIntervalSpin_->setValue(20);
    rlBatchIntervalSpin_->setSuffix(QStringLiteral(" s"));
    rlBatchRowsSpin_ = new NumberInput(card);
    rlBatchRowsSpin_->setObjectName(QStringLiteral("dorisRoutineLoadBatchRows"));
    rlBatchRowsSpin_->setRange(1000, 10000000);
    rlBatchRowsSpin_->setSingleStep(50000);
    rlBatchRowsSpin_->setValue(200000);
    rlMaxErrorSpin_ = new NumberInput(card);
    rlMaxErrorSpin_->setObjectName(QStringLiteral("dorisRoutineLoadMaxError"));
    rlMaxErrorSpin_->setRange(0, 10000000);
    rlMaxErrorSpin_->setValue(0);
    tuneRow->addWidget(new QLabel(trText(QStringLiteral("并发")), card));
    tuneRow->addWidget(rlConcurrentSpin_);
    tuneRow->addWidget(new QLabel(trText(QStringLiteral("批间隔")), card));
    tuneRow->addWidget(rlBatchIntervalSpin_);
    tuneRow->addWidget(new QLabel(trText(QStringLiteral("批行数")), card));
    tuneRow->addWidget(rlBatchRowsSpin_);
    tuneRow->addWidget(new QLabel(trText(QStringLiteral("容错上限")), card));
    tuneRow->addWidget(rlMaxErrorSpin_);
    tuneRow->addStretch(1);
    form->addRow(trText(QStringLiteral("调度参数")), tuneRow);

    auto *offsetRow = new QHBoxLayout;
    offsetRow->setContentsMargins(0, 0, 0, 0);
    offsetRow->setSpacing(8);
    rlPartitionsInput_ = new TextInput(card);
    rlPartitionsInput_->setObjectName(QStringLiteral("dorisRoutineLoadPartitions"));
    rlPartitionsInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 0,1,2")));
    rlOffsetsSelect_ = new Select(card);
    rlOffsetsSelect_->setObjectName(QStringLiteral("dorisRoutineLoadOffsets"));
    rlOffsetsSelect_->addItem(QStringLiteral("OFFSET_BEGINNING"), QStringLiteral("OFFSET_BEGINNING"));
    rlOffsetsSelect_->addItem(QStringLiteral("OFFSET_END"), QStringLiteral("OFFSET_END"));
    offsetRow->addWidget(rlPartitionsInput_, 1);
    offsetRow->addWidget(rlOffsetsSelect_);
    form->addRow(trText(QStringLiteral("分区 / 位点")), offsetRow);

    auto *secRow = new QHBoxLayout;
    secRow->setContentsMargins(0, 0, 0, 0);
    secRow->setSpacing(8);
    rlProtocolSelect_ = new Select(card);
    rlProtocolSelect_->setObjectName(QStringLiteral("dorisRoutineLoadSecurityProtocol"));
    rlProtocolSelect_->addItem(trText(QStringLiteral("无")), QString());
    rlProtocolSelect_->addItem(QStringLiteral("PLAINTEXT"), QStringLiteral("PLAINTEXT"));
    rlProtocolSelect_->addItem(QStringLiteral("SASL_PLAINTEXT"), QStringLiteral("SASL_PLAINTEXT"));
    rlProtocolSelect_->addItem(QStringLiteral("SASL_SSL"), QStringLiteral("SASL_SSL"));
    rlProtocolSelect_->addItem(QStringLiteral("SSL"), QStringLiteral("SSL"));
    rlSaslUserInput_ = new TextInput(card);
    rlSaslUserInput_->setObjectName(QStringLiteral("dorisRoutineLoadSaslUser"));
    rlSaslUserInput_->setPlaceholderText(trText(QStringLiteral("SASL 用户名")));
    rlSaslPassInput_ = new TextInput(card);
    rlSaslPassInput_->setObjectName(QStringLiteral("dorisRoutineLoadSaslPass"));
    rlSaslPassInput_->setEchoMode(QLineEdit::Password);
    rlSaslPassInput_->setPlaceholderText(trText(QStringLiteral("SASL 密码")));
    secRow->addWidget(rlProtocolSelect_);
    secRow->addWidget(rlSaslUserInput_, 1);
    secRow->addWidget(rlSaslPassInput_, 1);
    form->addRow(trText(QStringLiteral("安全认证")), secRow);

    layout->addLayout(form);

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch(1);
    rlCopyBtn_ = new PushButton(trText(QStringLiteral("复制脱敏 SQL")), card);
    rlCopyBtn_->setObjectName(QStringLiteral("dorisRoutineLoadCopyBtn"));
    rlCopyBtn_->setIcon(quickActionIcon(QuickActionIcon::Copy, false));
    rlPreviewBtn_ = new PushButton(trText(QStringLiteral("预览创建 SQL")), card);
    rlPreviewBtn_->setObjectName(QStringLiteral("dorisRoutineLoadPreviewBtn"));
    rlPreviewBtn_->setIcon(quickActionIcon(QuickActionIcon::Run, false));
    btnRow->addWidget(rlCopyBtn_);
    btnRow->addWidget(rlPreviewBtn_);
    layout->addLayout(btnRow);

    auto syncFormat = [this] {
        const bool isJson = rlFormatSelect_->currentData().toString() == QLatin1String("json");
        rlSepInput_->setEnabled(!isJson);
        rlStripArrayCheck_->setEnabled(isJson);
        rlJsonPathsInput_->setEnabled(isJson);
    };
    connect(rlFormatSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, syncFormat);
    syncFormat();

    connect(rlPreviewBtn_, &QPushButton::clicked, this, [this] {
        previewRoutineLoadCreateSql();
    });
    connect(rlCopyBtn_, &QPushButton::clicked, this, [this] {
        copyRoutineLoadRedactedSql();
    });
    return card;
}

QWidget *DorisIngestPage::buildS3TvfCard() {
    auto *card = dorisUi::makeCard(this, cards_);
    auto *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(
        trText(QStringLiteral("S3 TVF 导入与 Outfile 导出")), card));

    auto *hint = new QLabel(
        trText(QStringLiteral("生成 INSERT INTO ... SELECT ... FROM S3(...) 与 SELECT ... INTO OUTFILE 语句；Secret Key 始终脱敏为 ***。")),
        card);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    layout->addWidget(hint);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    s3UriInput_ = new TextInput(card);
    s3UriInput_->setObjectName(QStringLiteral("dorisS3Uri"));
    s3UriInput_->setPlaceholderText(QStringLiteral("s3://bucket/prefix/*.parquet"));
    form->addRow(trText(QStringLiteral("S3 URI")), s3UriInput_);

    auto *fmtRow = new QHBoxLayout;
    fmtRow->setContentsMargins(0, 0, 0, 0);
    fmtRow->setSpacing(8);
    s3FormatSelect_ = new Select(card);
    s3FormatSelect_->setObjectName(QStringLiteral("dorisS3Format"));
    s3FormatSelect_->addItem(QStringLiteral("parquet"), QStringLiteral("parquet"));
    s3FormatSelect_->addItem(QStringLiteral("orc"), QStringLiteral("orc"));
    s3FormatSelect_->addItem(QStringLiteral("csv"), QStringLiteral("csv"));
    s3FormatSelect_->addItem(QStringLiteral("csv_with_names"), QStringLiteral("csv_with_names"));
    s3FormatSelect_->addItem(QStringLiteral("json"), QStringLiteral("json"));
    s3SepInput_ = new TextInput(card);
    s3SepInput_->setObjectName(QStringLiteral("dorisS3Separator"));
    s3SepInput_->setText(QStringLiteral(","));
    s3SepInput_->setMaximumWidth(80);
    fmtRow->addWidget(s3FormatSelect_);
    fmtRow->addWidget(new QLabel(trText(QStringLiteral("分隔符")), card));
    fmtRow->addWidget(s3SepInput_);
    fmtRow->addStretch(1);
    form->addRow(trText(QStringLiteral("文件格式")), fmtRow);

    auto *epRow = new QHBoxLayout;
    epRow->setContentsMargins(0, 0, 0, 0);
    epRow->setSpacing(8);
    s3EndpointInput_ = new TextInput(card);
    s3EndpointInput_->setObjectName(QStringLiteral("dorisS3Endpoint"));
    s3EndpointInput_->setPlaceholderText(QStringLiteral("s3.us-east-1.amazonaws.com"));
    s3RegionInput_ = new TextInput(card);
    s3RegionInput_->setObjectName(QStringLiteral("dorisS3Region"));
    s3RegionInput_->setPlaceholderText(QStringLiteral("us-east-1"));
    epRow->addWidget(s3EndpointInput_, 2);
    epRow->addWidget(s3RegionInput_, 1);
    form->addRow(trText(QStringLiteral("Endpoint / Region")), epRow);

    auto *akRow = new QHBoxLayout;
    akRow->setContentsMargins(0, 0, 0, 0);
    akRow->setSpacing(8);
    s3AccessKeyInput_ = new TextInput(card);
    s3AccessKeyInput_->setObjectName(QStringLiteral("dorisS3AccessKey"));
    s3AccessKeyInput_->setPlaceholderText(trText(QStringLiteral("Access Key")));
    s3SecretKeyInput_ = new TextInput(card);
    s3SecretKeyInput_->setObjectName(QStringLiteral("dorisS3SecretKey"));
    s3SecretKeyInput_->setEchoMode(QLineEdit::Password);
    s3SecretKeyInput_->setPlaceholderText(trText(QStringLiteral("Secret Key")));
    akRow->addWidget(s3AccessKeyInput_, 1);
    akRow->addWidget(s3SecretKeyInput_, 1);
    form->addRow(trText(QStringLiteral("访问凭据")), akRow);

    auto *tblRow = new QHBoxLayout;
    tblRow->setContentsMargins(0, 0, 0, 0);
    tblRow->setSpacing(8);
    s3TargetDbInput_ = new TextInput(card);
    s3TargetDbInput_->setObjectName(QStringLiteral("dorisS3TargetDb"));
    s3TargetDbInput_->setPlaceholderText(trText(QStringLiteral("数据库")));
    s3TargetDbInput_->setText(host_.profile.database);
    s3TargetTableInput_ = new TextInput(card);
    s3TargetTableInput_->setObjectName(QStringLiteral("dorisS3TargetTable"));
    s3TargetTableInput_->setPlaceholderText(trText(QStringLiteral("目标表 / 源表")));
    tblRow->addWidget(s3TargetDbInput_, 1);
    tblRow->addWidget(s3TargetTableInput_, 1);
    form->addRow(trText(QStringLiteral("目标库 / 表")), tblRow);

    s3ColumnsInput_ = new TextInput(card);
    s3ColumnsInput_->setObjectName(QStringLiteral("dorisS3Columns"));
    s3ColumnsInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 id, name, amount")));
    form->addRow(trText(QStringLiteral("列列表")), s3ColumnsInput_);

    s3SelectInput_ = new MultiLineInput(card);
    s3SelectInput_->setObjectName(QStringLiteral("dorisS3SelectSql"));
    s3SelectInput_->setPlaceholderText(trText(QStringLiteral("导出时可选填自定义 SELECT SQL，留空则按库表生成")));
    s3SelectInput_->setFixedHeight(68);
    form->addRow(trText(QStringLiteral("导出查询 SQL")), s3SelectInput_);

    auto *optRow = new QHBoxLayout;
    optRow->setContentsMargins(0, 0, 0, 0);
    optRow->setSpacing(10);
    s3DeleteExistingCheck_ = new CheckBox(trText(QStringLiteral("删除已有文件")), card);
    s3DeleteExistingCheck_->setObjectName(QStringLiteral("dorisS3DeleteExisting"));
    s3MaxFileSizeSpin_ = new NumberInput(card);
    s3MaxFileSizeSpin_->setObjectName(QStringLiteral("dorisS3MaxFileSizeMb"));
    s3MaxFileSizeSpin_->setRange(0, 10240);
    s3MaxFileSizeSpin_->setValue(0);
    s3MaxFileSizeSpin_->setSuffix(QStringLiteral(" MB"));
    optRow->addWidget(s3DeleteExistingCheck_);
    optRow->addWidget(new QLabel(trText(QStringLiteral("单文件上限")), card));
    optRow->addWidget(s3MaxFileSizeSpin_);
    optRow->addStretch(1);
    form->addRow(trText(QStringLiteral("导出选项")), optRow);

    layout->addLayout(form);

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch(1);
    s3PreviewImportBtn_ = new PushButton(trText(QStringLiteral("预览导入 SQL")), card);
    s3PreviewImportBtn_->setObjectName(QStringLiteral("dorisS3PreviewImportBtn"));
    s3PreviewExportBtn_ = new PushButton(trText(QStringLiteral("预览导出 SQL")), card);
    s3PreviewExportBtn_->setObjectName(QStringLiteral("dorisS3PreviewExportBtn"));
    btnRow->addWidget(s3PreviewImportBtn_);
    btnRow->addWidget(s3PreviewExportBtn_);
    layout->addLayout(btnRow);

    auto syncS3Format = [this] {
        const QString fmt = s3FormatSelect_->currentData().toString();
        const bool isCsv = fmt.startsWith(QLatin1String("csv"));
        s3SepInput_->setEnabled(isCsv);
    };
    connect(s3FormatSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, syncS3Format);
    syncS3Format();

    connect(s3PreviewImportBtn_, &QPushButton::clicked, this, [this] {
        previewS3TvfInsertSql();
    });
    connect(s3PreviewExportBtn_, &QPushButton::clicked, this, [this] {
        previewS3OutfileSql();
    });
    return card;
}

QWidget *DorisIngestPage::buildMigrationPlannerCard() {
    auto *card = dorisUi::makeCard(this, cards_);
    auto *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(
        trText(QStringLiteral("跨库至 Doris 迁移规划")), card));

    auto *hint = new QLabel(
        trText(QStringLiteral("基于源表 CREATE TABLE DDL 推导 Doris 建表语句，并配套生成密码脱敏的 Stream Load curl 命令。")),
        card);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    layout->addWidget(hint);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    auto *srcRow = new QHBoxLayout;
    srcRow->setContentsMargins(0, 0, 0, 0);
    srcRow->setSpacing(8);
    migSourceKindSelect_ = new Select(card);
    migSourceKindSelect_->setObjectName(QStringLiteral("dorisMigrationSourceKind"));
    migSourceKindSelect_->addItem(QStringLiteral("MySQL"), int(DatabaseKind::MySQL));
    migSourceKindSelect_->addItem(QStringLiteral("PostgreSQL"), int(DatabaseKind::PostgreSQL));
    migSourceKindSelect_->addItem(QStringLiteral("Oracle"), int(DatabaseKind::Oracle));
    migSourceKindSelect_->addItem(QStringLiteral("ClickHouse"), int(DatabaseKind::ClickHouse));
    migSourceKindSelect_->addItem(QStringLiteral("SQL Server"), int(DatabaseKind::SQLServer));
    migTargetDbInput_ = new TextInput(card);
    migTargetDbInput_->setObjectName(QStringLiteral("dorisMigrationTargetDb"));
    migTargetDbInput_->setPlaceholderText(trText(QStringLiteral("目标数据库")));
    migTargetDbInput_->setText(host_.profile.database);
    migTargetTableInput_ = new TextInput(card);
    migTargetTableInput_->setObjectName(QStringLiteral("dorisMigrationTargetTable"));
    migTargetTableInput_->setPlaceholderText(trText(QStringLiteral("目标表（留空沿用源表名）")));
    srcRow->addWidget(migSourceKindSelect_);
    srcRow->addWidget(migTargetDbInput_, 1);
    srcRow->addWidget(migTargetTableInput_, 1);
    form->addRow(trText(QStringLiteral("源库 / 目标库表")), srcRow);

    auto *modelRow = new QHBoxLayout;
    modelRow->setContentsMargins(0, 0, 0, 0);
    modelRow->setSpacing(8);
    migKeyModelSelect_ = new Select(card);
    migKeyModelSelect_->setObjectName(QStringLiteral("dorisMigrationKeyModel"));
    migKeyModelSelect_->addItem(QStringLiteral("DUPLICATE"), QStringLiteral("DUPLICATE"));
    migKeyModelSelect_->addItem(QStringLiteral("UNIQUE"), QStringLiteral("UNIQUE"));
    migKeyModelSelect_->addItem(QStringLiteral("AGGREGATE"), QStringLiteral("AGGREGATE"));
    migKeyColsInput_ = new TextInput(card);
    migKeyColsInput_->setObjectName(QStringLiteral("dorisMigrationKeyColumns"));
    migKeyColsInput_->setPlaceholderText(trText(QStringLiteral("Key 列（逗号分隔，留空取主键）")));
    modelRow->addWidget(migKeyModelSelect_);
    modelRow->addWidget(migKeyColsInput_, 1);
    form->addRow(trText(QStringLiteral("数据模型 / Key 列")), modelRow);

    auto *distRow = new QHBoxLayout;
    distRow->setContentsMargins(0, 0, 0, 0);
    distRow->setSpacing(8);
    migBucketColInput_ = new TextInput(card);
    migBucketColInput_->setObjectName(QStringLiteral("dorisMigrationBucketCol"));
    migBucketColInput_->setPlaceholderText(trText(QStringLiteral("分桶列（留空取首 Key 列）")));
    migBucketsSpin_ = new NumberInput(card);
    migBucketsSpin_->setObjectName(QStringLiteral("dorisMigrationBuckets"));
    migBucketsSpin_->setRange(1, 1024);
    migBucketsSpin_->setValue(8);
    migReplSpin_ = new NumberInput(card);
    migReplSpin_->setObjectName(QStringLiteral("dorisMigrationReplication"));
    migReplSpin_->setRange(1, 10);
    migReplSpin_->setValue(1);
    distRow->addWidget(migBucketColInput_, 1);
    distRow->addWidget(new QLabel(trText(QStringLiteral("分桶数")), card));
    distRow->addWidget(migBucketsSpin_);
    distRow->addWidget(new QLabel(trText(QStringLiteral("副本数")), card));
    distRow->addWidget(migReplSpin_);
    form->addRow(trText(QStringLiteral("分桶与副本")), distRow);

    migSampleFileInput_ = new TextInput(card);
    migSampleFileInput_->setObjectName(QStringLiteral("dorisMigrationSampleFile"));
    migSampleFileInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 /data/orders.csv")));
    form->addRow(trText(QStringLiteral("样例数据文件")), migSampleFileInput_);

    migSourceDdlInput_ = new MultiLineInput(card);
    migSourceDdlInput_->setObjectName(QStringLiteral("dorisMigrationSourceDdl"));
    migSourceDdlInput_->setPlaceholderText(
        trText(QStringLiteral("粘贴源库 CREATE TABLE 语句")));
    migSourceDdlInput_->setFixedHeight(108);
    form->addRow(trText(QStringLiteral("源表 DDL")), migSourceDdlInput_);

    layout->addLayout(form);

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch(1);
    migGenerateBtn_ = new PushButton(trText(QStringLiteral("生成迁移方案")), card);
    migGenerateBtn_->setObjectName(QStringLiteral("dorisMigrationGenerateBtn"));
    migGenerateBtn_->setIcon(quickActionIcon(QuickActionIcon::Run, false));
    btnRow->addWidget(migGenerateBtn_);
    layout->addLayout(btnRow);

    layout->addWidget(new QLabel(trText(QStringLiteral("生成的 Doris DDL")), card));
    migOutputDdl_ = new MultiLineInput(card);
    migOutputDdl_->setObjectName(QStringLiteral("dorisMigrationOutputDdl"));
    migOutputDdl_->setReadOnly(true);
    migOutputDdl_->setProperty("i18nSkip", true);
    migOutputDdl_->setFixedHeight(110);
    layout->addWidget(migOutputDdl_);

    layout->addWidget(new QLabel(trText(QStringLiteral("配套 Stream Load curl 命令（密码已脱敏）")), card));
    migOutputCurl_ = new MultiLineInput(card);
    migOutputCurl_->setObjectName(QStringLiteral("dorisMigrationOutputCurl"));
    migOutputCurl_->setReadOnly(true);
    migOutputCurl_->setProperty("i18nSkip", true);
    migOutputCurl_->setFixedHeight(88);
    layout->addWidget(migOutputCurl_);

    layout->addWidget(new QLabel(trText(QStringLiteral("迁移说明与告警")), card));
    migOutputNotes_ = new MultiLineInput(card);
    migOutputNotes_->setObjectName(QStringLiteral("dorisMigrationNotes"));
    migOutputNotes_->setReadOnly(true);
    migOutputNotes_->setProperty("i18nSkip", true);
    migOutputNotes_->setFixedHeight(80);
    layout->addWidget(migOutputNotes_);

    connect(migGenerateBtn_, &QPushButton::clicked, this, [this] {
        generateMigrationPlan();
    });
    return card;
}

DorisRoutineLoadCreateSpec DorisIngestPage::buildRoutineLoadSpec() const {
    DorisRoutineLoadCreateSpec spec;
    spec.dbName = rlDbInput_->text().trimmed();
    spec.jobName = rlJobInput_->text().trimmed();
    spec.tableName = rlTableInput_->text().trimmed();
    spec.kafkaBrokers = rlBrokersInput_->text().trimmed();
    spec.kafkaTopic = rlTopicInput_->text().trimmed();
    spec.format = rlFormatSelect_->currentData().toString();
    spec.columnSeparator = rlSepInput_->text();
    spec.columns = rlColumnsInput_->text().trimmed();
    spec.whereClause = rlWhereInput_->text().trimmed();
    spec.jsonPaths = rlJsonPathsInput_->text().trimmed();
    spec.stripOuterArray = rlStripArrayCheck_->isChecked();
    spec.desiredConcurrentNumber = rlConcurrentSpin_->value();
    spec.maxBatchIntervalSec = rlBatchIntervalSpin_->value();
    spec.maxBatchRows = rlBatchRowsSpin_->value();
    spec.maxErrorNumber = rlMaxErrorSpin_->value();
    spec.kafkaPartitions = rlPartitionsInput_->text().trimmed();
    spec.kafkaOffsets = rlOffsetsSelect_->currentData().toString();
    spec.securityProtocol = rlProtocolSelect_->currentData().toString();
    spec.saslUsername = rlSaslUserInput_->text().trimmed();
    spec.saslPassword = rlSaslPassInput_->text();
    return spec;
}

DorisS3TvfSpec DorisIngestPage::buildS3TvfSpec() const {
    DorisS3TvfSpec spec;
    spec.uri = s3UriInput_->text().trimmed();
    spec.format = s3FormatSelect_->currentData().toString();
    spec.columnSeparator = s3SepInput_->text();
    spec.endpoint = s3EndpointInput_->text().trimmed();
    spec.region = s3RegionInput_->text().trimmed();
    spec.accessKey = s3AccessKeyInput_->text().trimmed();
    spec.secretKey = s3SecretKeyInput_->text();
    spec.targetDb = s3TargetDbInput_->text().trimmed();
    spec.targetTable = s3TargetTableInput_->text().trimmed();
    spec.columns = s3ColumnsInput_->text().trimmed();
    spec.sourceSelectSql = s3SelectInput_->toPlainText().trimmed();
    spec.deleteExistingFiles = s3DeleteExistingCheck_->isChecked();
    spec.maxFileSizeMb = s3MaxFileSizeSpin_->value();
    return spec;
}

DorisMigrationPlanInput DorisIngestPage::buildMigrationInput() const {
    DorisMigrationPlanInput input;
    input.sourceKind = static_cast<DatabaseKind>(migSourceKindSelect_->currentData().toInt());
    input.sourceDdl = migSourceDdlInput_->toPlainText();
    input.targetDb = migTargetDbInput_->text().trimmed();
    input.targetTable = migTargetTableInput_->text().trimmed();
    input.keyModel = migKeyModelSelect_->currentData().toString();
    input.keyColumns = splitCommaList(migKeyColsInput_->text());
    input.bucketColumn = migBucketColInput_->text().trimmed();
    input.buckets = migBucketsSpin_->value();
    input.replicationNum = migReplSpin_->value();
    input.feHost = host_.profile.host.trimmed().isEmpty()
                       ? QStringLiteral("127.0.0.1")
                       : host_.profile.host.trimmed();
    input.feHttpPort = 8030;
    input.user = host_.profile.user.trimmed().isEmpty()
                     ? QStringLiteral("root")
                     : host_.profile.user.trimmed();
    input.sampleFilePath = migSampleFileInput_->text().trimmed();
    return input;
}

void DorisIngestPage::previewRoutineLoadCreateSql() {
    try {
        const QString sql = buildDorisCreateRoutineLoadSql(buildRoutineLoadSpec(), true);
        if (host_.previewSql) {
            host_.previewSql(
                trText(QStringLiteral("-- Kafka Routine Load 创建 SQL（SASL 密码已脱敏）")),
                sql,
                trText(QStringLiteral("已生成脱敏 Routine Load 创建 SQL")));
        }
    } catch (const std::exception &ex) {
        const QString msg = QString::fromUtf8(ex.what());
        if (host_.setStatus)
            host_.setStatus(msg, QStringLiteral("error"));
        if (host_.appendConsole)
            host_.appendConsole(trText(QStringLiteral("[Routine Load 校验失败] %1")).arg(msg));
    }
}

void DorisIngestPage::copyRoutineLoadRedactedSql() {
    try {
        const QString sql = buildDorisCreateRoutineLoadSql(buildRoutineLoadSpec(), true);
        if (auto *clipboard = QGuiApplication::clipboard())
            clipboard->setText(sql);
        if (host_.setStatus) {
            host_.setStatus(trText(QStringLiteral("已复制脱敏 Routine Load SQL 到剪贴板")),
                            QStringLiteral("success"));
        }
    } catch (const std::exception &ex) {
        const QString msg = QString::fromUtf8(ex.what());
        if (host_.setStatus)
            host_.setStatus(msg, QStringLiteral("error"));
        if (host_.appendConsole)
            host_.appendConsole(trText(QStringLiteral("[Routine Load 校验失败] %1")).arg(msg));
    }
}

void DorisIngestPage::previewS3TvfInsertSql() {
    try {
        const QString sql = buildDorisS3TvfInsertSql(buildS3TvfSpec(), true);
        if (host_.previewSql) {
            host_.previewSql(
                trText(QStringLiteral("-- S3 TVF 导入 SQL（Secret Key 已脱敏）")),
                sql,
                trText(QStringLiteral("已生成脱敏 S3 TVF 导入 SQL")));
        }
    } catch (const std::exception &ex) {
        const QString msg = QString::fromUtf8(ex.what());
        if (host_.setStatus)
            host_.setStatus(msg, QStringLiteral("error"));
        if (host_.appendConsole)
            host_.appendConsole(trText(QStringLiteral("[S3 导入校验失败] %1")).arg(msg));
    }
}

void DorisIngestPage::previewS3OutfileSql() {
    try {
        const QString sql = buildDorisS3OutfileSql(buildS3TvfSpec(), true);
        if (host_.previewSql) {
            host_.previewSql(
                trText(QStringLiteral("-- S3 Outfile 导出 SQL（Secret Key 已脱敏）")),
                sql,
                trText(QStringLiteral("已生成脱敏 S3 Outfile 导出 SQL")));
        }
    } catch (const std::exception &ex) {
        const QString msg = QString::fromUtf8(ex.what());
        if (host_.setStatus)
            host_.setStatus(msg, QStringLiteral("error"));
        if (host_.appendConsole)
            host_.appendConsole(trText(QStringLiteral("[S3 导出校验失败] %1")).arg(msg));
    }
}

void DorisIngestPage::generateMigrationPlan() {
    const DorisMigrationPlanResult plan = buildDorisMigrationPlan(buildMigrationInput());
    migOutputDdl_->setPlainText(plan.dorisDdl);
    migOutputCurl_->setPlainText(plan.streamLoadCurl);

    QStringList summary;
    for (int i = 0; i < int(plan.notes.size()); ++i)
        summary.append(trText(QStringLiteral("[说明] %1")).arg(plan.notes.at(i)));
    for (int i = 0; i < int(plan.warnings.size()); ++i)
        summary.append(trText(QStringLiteral("[告警] %1")).arg(plan.warnings.at(i)));
    migOutputNotes_->setPlainText(summary.join(QLatin1Char('\n')));

    if (!plan.valid) {
        const QString errMsg = plan.warnings.isEmpty()
                                   ? trText(QStringLiteral("迁移方案生成失败。"))
                                   : plan.warnings.first();
        if (host_.setStatus)
            host_.setStatus(errMsg, QStringLiteral("error"));
        if (host_.setHeaderBadge)
            host_.setHeaderBadge(trText(QStringLiteral("校验失败")), QStringLiteral("danger"));
        return;
    }

    if (host_.previewSql) {
        host_.previewSql(
            trText(QStringLiteral("-- 跨库迁移生成的 Doris DDL")),
            plan.dorisDdl,
            trText(QStringLiteral("迁移方案已生成（含脱敏 Stream Load curl）")));
    }
    if (host_.setHeaderBadge)
        host_.setHeaderBadge(trText(QStringLiteral("方案已生成")), QStringLiteral("success"));
}

void DorisIngestPage::setBusy(bool busy) {
    rlPreviewBtn_->setEnabled(!busy);
    rlCopyBtn_->setEnabled(!busy);
    s3PreviewImportBtn_->setEnabled(!busy);
    s3PreviewExportBtn_->setEnabled(!busy);
    migGenerateBtn_->setEnabled(!busy);
}

void DorisIngestPage::refreshThemeStyles() {
    dorisUi::refreshCardsTheme(cards_);
}

} // namespace quesail::ui
