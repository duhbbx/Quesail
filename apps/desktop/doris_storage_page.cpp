// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_storage_page.hpp"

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
#include <QTableWidget>
#include <QVBoxLayout>

#include <stdexcept>
#include <utility>

namespace quesail::ui {

namespace {

constexpr int kDefaultFetchRows = 200;

} // namespace

DorisStoragePage::DorisStoragePage(DorisPageHost host, QWidget *parent)
    : QWidget(parent), host_(std::move(host)) {
    setObjectName(QStringLiteral("dorisStoragePage"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(10);

    buildResourcesAndPoliciesCard(root);
    buildStorageVaultsCard(root);
    buildComputeGroupsCard(root);
    root->addStretch(1);

    updateVaultFieldStates();
}

void DorisStoragePage::buildResourcesAndPoliciesCard(QVBoxLayout *root) {
    QFrame *card = dorisUi::makeCard(this, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(
        trText(QStringLiteral("S3 外部资源与冷热分层策略")), card));

    auto *hint = new QLabel(
        trText(QStringLiteral("预览与复制 S3 创建命令时，Secret Key 会自动脱敏为 ***；请确认安全后再填入真实密钥执行。")),
        card);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    layout->addWidget(hint);

    // Resources toolbar & table
    auto *resBar = new QHBoxLayout;
    resBar->setContentsMargins(0, 0, 0, 0);
    resBar->setSpacing(8);
    resourceRefreshBtn_ = new PushButton(trText(QStringLiteral("刷新资源")), card);
    resourceRefreshBtn_->setObjectName(QStringLiteral("dorisResourceRefreshBtn"));
    resourcePreviewShowBtn_ = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    resourcePreviewShowBtn_->setObjectName(QStringLiteral("dorisResourcePreviewShowBtn"));
    resBar->addWidget(resourceRefreshBtn_);
    resBar->addWidget(resourcePreviewShowBtn_);
    resBar->addStretch(1);
    layout->addLayout(resBar);
    busyButtons_.append(resourceRefreshBtn_);

    resourcesTable_ = dorisUi::makeReadOnlyTable(
        QStringList{
            trText(QStringLiteral("资源名")),
            trText(QStringLiteral("类型")),
            trText(QStringLiteral("配置项")),
            trText(QStringLiteral("值")),
        },
        QVector<int>{160, 100, 180, 0},
        QStringLiteral("dorisResourcesTable"),
        card);
    resourcesTable_->setMinimumHeight(110);
    layout->addWidget(resourcesTable_);

    // S3 resource creation form
    auto *s3Form = new QFormLayout;
    s3Form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    s3Form->setHorizontalSpacing(12);
    s3Form->setVerticalSpacing(6);

    s3NameInput_ = new TextInput(card);
    s3NameInput_->setObjectName(QStringLiteral("dorisS3Name"));
    s3NameInput_->setPlaceholderText(trText(QStringLiteral("例如 remote_s3")));
    s3Form->addRow(trText(QStringLiteral("S3 资源名")), s3NameInput_);

    s3EndpointInput_ = new TextInput(card);
    s3EndpointInput_->setObjectName(QStringLiteral("dorisS3Endpoint"));
    s3EndpointInput_->setPlaceholderText(QStringLiteral("https://s3.us-east-1.amazonaws.com"));
    s3Form->addRow(trText(QStringLiteral("Endpoint")), s3EndpointInput_);

    auto *locRow = new QHBoxLayout;
    locRow->setContentsMargins(0, 0, 0, 0);
    locRow->setSpacing(8);
    s3RegionInput_ = new TextInput(card);
    s3RegionInput_->setObjectName(QStringLiteral("dorisS3Region"));
    s3RegionInput_->setPlaceholderText(QStringLiteral("us-east-1"));
    s3BucketInput_ = new TextInput(card);
    s3BucketInput_->setObjectName(QStringLiteral("dorisS3Bucket"));
    s3BucketInput_->setPlaceholderText(trText(QStringLiteral("Bucket 名称")));
    locRow->addWidget(s3RegionInput_, 1);
    locRow->addWidget(s3BucketInput_, 1);
    s3Form->addRow(trText(QStringLiteral("Region / Bucket")), locRow);

    s3RootPathInput_ = new TextInput(card);
    s3RootPathInput_->setObjectName(QStringLiteral("dorisS3RootPath"));
    s3RootPathInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 /doris/cold")));
    s3Form->addRow(trText(QStringLiteral("Root Path")), s3RootPathInput_);

    auto *credRow = new QHBoxLayout;
    credRow->setContentsMargins(0, 0, 0, 0);
    credRow->setSpacing(8);
    s3AccessKeyInput_ = new TextInput(card);
    s3AccessKeyInput_->setObjectName(QStringLiteral("dorisS3AccessKey"));
    s3AccessKeyInput_->setPlaceholderText(QStringLiteral("Access Key"));
    s3SecretKeyInput_ = new TextInput(card);
    s3SecretKeyInput_->setObjectName(QStringLiteral("dorisS3SecretKey"));
    s3SecretKeyInput_->setEchoMode(QLineEdit::Password);
    s3SecretKeyInput_->setPlaceholderText(QStringLiteral("Secret Key"));
    credRow->addWidget(s3AccessKeyInput_, 1);
    credRow->addWidget(s3SecretKeyInput_, 1);
    s3Form->addRow(trText(QStringLiteral("AK / SK")), credRow);

    auto *optRow = new QHBoxLayout;
    optRow->setContentsMargins(0, 0, 0, 0);
    optRow->setSpacing(10);
    s3PathStyleCheck_ = new CheckBox(trText(QStringLiteral("使用 Path Style")), card);
    s3PathStyleCheck_->setObjectName(QStringLiteral("dorisS3PathStyle"));
    s3MaxConnSpin_ = new NumberInput(card);
    s3MaxConnSpin_->setObjectName(QStringLiteral("dorisS3MaxConn"));
    s3MaxConnSpin_->setRange(1, 10000);
    s3MaxConnSpin_->setValue(50);
    s3MaxConnSpin_->setPrefix(trText(QStringLiteral("最大连接 ")));
    s3TimeoutSpin_ = new NumberInput(card);
    s3TimeoutSpin_->setObjectName(QStringLiteral("dorisS3TimeoutMs"));
    s3TimeoutSpin_->setRange(100, 600000);
    s3TimeoutSpin_->setValue(3000);
    s3TimeoutSpin_->setSuffix(QStringLiteral(" ms"));
    optRow->addWidget(s3PathStyleCheck_);
    optRow->addWidget(s3MaxConnSpin_);
    optRow->addWidget(s3TimeoutSpin_);
    optRow->addStretch(1);
    s3Form->addRow(trText(QStringLiteral("连接参数")), optRow);
    layout->addLayout(s3Form);

    auto *s3BtnRow = new QHBoxLayout;
    s3BtnRow->setContentsMargins(0, 0, 0, 0);
    s3BtnRow->setSpacing(8);
    s3PreviewBtn_ = new PushButton(trText(QStringLiteral("预览 SQL（已脱敏）")), card);
    s3PreviewBtn_->setObjectName(QStringLiteral("dorisS3PreviewBtn"));
    s3CopyBtn_ = new PushButton(trText(QStringLiteral("复制脱敏 SQL")), card);
    s3CopyBtn_->setObjectName(QStringLiteral("dorisS3CopyRedactedBtn"));
    s3BtnRow->addWidget(s3PreviewBtn_);
    s3BtnRow->addWidget(s3CopyBtn_);
    s3BtnRow->addStretch(1);
    layout->addLayout(s3BtnRow);

    // Drop resource row
    auto *dropResRow = new QHBoxLayout;
    dropResRow->setContentsMargins(0, 0, 0, 0);
    dropResRow->setSpacing(8);
    resourceDropNameInput_ = new TextInput(card);
    resourceDropNameInput_->setObjectName(QStringLiteral("dorisResourceDropName"));
    resourceDropNameInput_->setPlaceholderText(trText(QStringLiteral("待删除的资源名")));
    resourceDropPreviewBtn_ = new PushButton(trText(QStringLiteral("预览删除 SQL")), card);
    resourceDropPreviewBtn_->setObjectName(QStringLiteral("dorisResourceDropPreviewBtn"));
    resourceDropExecBtn_ = new PushButton(trText(QStringLiteral("删除资源")), card);
    resourceDropExecBtn_->setObjectName(QStringLiteral("dorisResourceDropExecBtn"));
    dropResRow->addWidget(resourceDropNameInput_, 1);
    dropResRow->addWidget(resourceDropPreviewBtn_);
    dropResRow->addWidget(resourceDropExecBtn_);
    layout->addLayout(dropResRow);
    busyButtons_.append(resourceDropExecBtn_);

    // Storage policies toolbar & table
    auto *polTitle = new QLabel(trText(QStringLiteral("冷热分层存储策略（Storage Policy）")), card);
    applyRelativeFont(polTitle, 0, true);
    layout->addWidget(polTitle);

    auto *polBar = new QHBoxLayout;
    polBar->setContentsMargins(0, 0, 0, 0);
    polBar->setSpacing(8);
    policyRefreshBtn_ = new PushButton(trText(QStringLiteral("刷新策略")), card);
    policyRefreshBtn_->setObjectName(QStringLiteral("dorisPolicyRefreshBtn"));
    policyPreviewShowBtn_ = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    policyPreviewShowBtn_->setObjectName(QStringLiteral("dorisPolicyPreviewShowBtn"));
    polBar->addWidget(policyRefreshBtn_);
    polBar->addWidget(policyPreviewShowBtn_);
    polBar->addStretch(1);
    layout->addLayout(polBar);
    busyButtons_.append(policyRefreshBtn_);

    policiesTable_ = dorisUi::makeReadOnlyTable(
        QStringList{
            trText(QStringLiteral("策略名")),
            QStringLiteral("ID"),
            trText(QStringLiteral("版本")),
            trText(QStringLiteral("类型")),
            trText(QStringLiteral("存储资源")),
            trText(QStringLiteral("冷却时间")),
            trText(QStringLiteral("冷却 TTL")),
            trText(QStringLiteral("属性")),
        },
        QVector<int>{130, 70, 60, 80, 120, 140, 90, 0},
        QStringLiteral("dorisStoragePoliciesTable"),
        card);
    policiesTable_->setMinimumHeight(110);
    layout->addWidget(policiesTable_);

    auto *polForm = new QFormLayout;
    polForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    polForm->setHorizontalSpacing(12);
    polForm->setVerticalSpacing(6);

    auto *polNameRow = new QHBoxLayout;
    polNameRow->setContentsMargins(0, 0, 0, 0);
    polNameRow->setSpacing(8);
    policyNameInput_ = new TextInput(card);
    policyNameInput_->setObjectName(QStringLiteral("dorisPolicyName"));
    policyNameInput_->setPlaceholderText(trText(QStringLiteral("策略名，如 cold_policy")));
    policyResourceInput_ = new TextInput(card);
    policyResourceInput_->setObjectName(QStringLiteral("dorisPolicyResource"));
    policyResourceInput_->setPlaceholderText(trText(QStringLiteral("绑定的 S3 资源名")));
    polNameRow->addWidget(policyNameInput_, 1);
    polNameRow->addWidget(policyResourceInput_, 1);
    polForm->addRow(trText(QStringLiteral("策略 / 资源")), polNameRow);

    auto *polCooldownRow = new QHBoxLayout;
    polCooldownRow->setContentsMargins(0, 0, 0, 0);
    polCooldownRow->setSpacing(8);
    policyTtlSpin_ = new NumberInput(card);
    policyTtlSpin_->setObjectName(QStringLiteral("dorisPolicyTtlSec"));
    policyTtlSpin_->setRange(0, 2147483647);
    policyTtlSpin_->setValue(86400);
    policyTtlSpin_->setSuffix(trText(QStringLiteral(" 秒")));
    policyDatetimeInput_ = new TextInput(card);
    policyDatetimeInput_->setObjectName(QStringLiteral("dorisPolicyDatetime"));
    policyDatetimeInput_->setPlaceholderText(trText(QStringLiteral("可选绝对时间，如 2026-12-31 00:00:00")));
    polCooldownRow->addWidget(policyTtlSpin_);
    polCooldownRow->addWidget(policyDatetimeInput_, 1);
    polForm->addRow(trText(QStringLiteral("冷却条件")), polCooldownRow);
    layout->addLayout(polForm);

    auto *polBtnRow = new QHBoxLayout;
    polBtnRow->setContentsMargins(0, 0, 0, 0);
    polBtnRow->setSpacing(8);
    policyCreatePreviewBtn_ = new PushButton(trText(QStringLiteral("预览创建 SQL")), card);
    policyCreatePreviewBtn_->setObjectName(QStringLiteral("dorisPolicyCreatePreviewBtn"));
    policyCreateExecBtn_ = new PushButton(trText(QStringLiteral("创建策略")), card);
    policyCreateExecBtn_->setObjectName(QStringLiteral("dorisPolicyCreateExecBtn"));
    policyDropExecBtn_ = new PushButton(trText(QStringLiteral("删除策略")), card);
    policyDropExecBtn_->setObjectName(QStringLiteral("dorisPolicyDropExecBtn"));
    polBtnRow->addWidget(policyCreatePreviewBtn_);
    polBtnRow->addWidget(policyCreateExecBtn_);
    polBtnRow->addWidget(policyDropExecBtn_);
    polBtnRow->addStretch(1);
    layout->addLayout(polBtnRow);
    busyButtons_.append(policyCreateExecBtn_);
    busyButtons_.append(policyDropExecBtn_);

    auto *bindRow = new QHBoxLayout;
    bindRow->setContentsMargins(0, 0, 0, 0);
    bindRow->setSpacing(8);
    policyBindDbInput_ = new TextInput(card);
    policyBindDbInput_->setObjectName(QStringLiteral("dorisPolicyBindDb"));
    policyBindDbInput_->setText(host_.profile.database);
    policyBindDbInput_->setPlaceholderText(trText(QStringLiteral("数据库")));
    policyBindTableInput_ = new TextInput(card);
    policyBindTableInput_->setObjectName(QStringLiteral("dorisPolicyBindTable"));
    policyBindTableInput_->setPlaceholderText(trText(QStringLiteral("表名")));
    policyBindPreviewBtn_ = new PushButton(trText(QStringLiteral("预览绑定 SQL")), card);
    policyBindPreviewBtn_->setObjectName(QStringLiteral("dorisPolicyBindPreviewBtn"));
    policyBindExecBtn_ = new PushButton(trText(QStringLiteral("绑定表策略")), card);
    policyBindExecBtn_->setObjectName(QStringLiteral("dorisPolicyBindExecBtn"));
    bindRow->addWidget(policyBindDbInput_, 1);
    bindRow->addWidget(policyBindTableInput_, 1);
    bindRow->addWidget(policyBindPreviewBtn_);
    bindRow->addWidget(policyBindExecBtn_);
    layout->addLayout(bindRow);
    busyButtons_.append(policyBindExecBtn_);

    root->addWidget(card);

    // Wire Card 1 signals
    connect(resourceRefreshBtn_, &QPushButton::clicked, this, [this] { refreshResources(); });
    connect(resourcePreviewShowBtn_, &QPushButton::clicked, this, [this] {
        if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("查看外部资源")),
                             buildDorisShowResourcesSql(),
                             trText(QStringLiteral("已生成 SHOW RESOURCES 预览")));
        }
    });
    connect(s3PreviewBtn_, &QPushButton::clicked, this, [this] { previewCreateS3ResourceSql(); });
    connect(s3CopyBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString redacted = buildDorisCreateS3ResourceSql(readS3ResourceSpec(), true);
            copyRedactedSqlToClipboard(redacted, trText(QStringLiteral("已复制脱敏后的 S3 资源创建 SQL")));
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
    connect(resourceDropPreviewBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisDropResourceSql(resourceDropNameInput_->text());
            if (host_.previewSql) {
                host_.previewSql(trText(QStringLiteral("删除外部资源")),
                                 sql,
                                 trText(QStringLiteral("已生成 DROP RESOURCE 预览")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
    connect(resourceDropExecBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisDropResourceSql(resourceDropNameInput_->text());
            if (host_.runSqlAction) {
                host_.runSqlAction(trText(QStringLiteral("删除外部资源")),
                                   sql,
                                   trText(QStringLiteral("资源已删除")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });

    connect(policyRefreshBtn_, &QPushButton::clicked, this, [this] { refreshPolicies(); });
    connect(policyPreviewShowBtn_, &QPushButton::clicked, this, [this] {
        if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("查看存储策略")),
                             buildDorisShowStoragePoliciesSql(),
                             trText(QStringLiteral("已生成 SHOW STORAGE POLICY 预览")));
        }
    });
    connect(policyCreatePreviewBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisCreateStoragePolicySql(readStoragePolicySpec());
            if (host_.previewSql) {
                host_.previewSql(trText(QStringLiteral("创建冷热分层存储策略")),
                                 sql,
                                 trText(QStringLiteral("已生成 CREATE STORAGE POLICY 预览")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
    connect(policyCreateExecBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisCreateStoragePolicySql(readStoragePolicySpec());
            if (host_.runSqlAction) {
                host_.runSqlAction(trText(QStringLiteral("创建存储策略")),
                                   sql,
                                   trText(QStringLiteral("策略已创建")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
    connect(policyDropExecBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisDropStoragePolicySql(policyNameInput_->text());
            if (host_.runSqlAction) {
                host_.runSqlAction(trText(QStringLiteral("删除存储策略")),
                                   sql,
                                   trText(QStringLiteral("策略已删除")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
    connect(policyBindPreviewBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisAlterTableStoragePolicySql(
                policyBindDbInput_->text(),
                policyBindTableInput_->text(),
                policyNameInput_->text());
            if (host_.previewSql) {
                host_.previewSql(trText(QStringLiteral("为表绑定存储策略")),
                                 sql,
                                 trText(QStringLiteral("已生成 ALTER TABLE 存储策略预览")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
    connect(policyBindExecBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisAlterTableStoragePolicySql(
                policyBindDbInput_->text(),
                policyBindTableInput_->text(),
                policyNameInput_->text());
            if (host_.runSqlAction) {
                host_.runSqlAction(trText(QStringLiteral("绑定表存储策略")),
                                   sql,
                                   trText(QStringLiteral("表策略已更新")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
}

void DorisStoragePage::buildStorageVaultsCard(QVBoxLayout *root) {
    QFrame *card = dorisUi::makeCard(this, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(
        trText(QStringLiteral("Doris 3.0 存储 Vault（存算分离）")), card));

    auto *hint = new QLabel(
        trText(QStringLiteral("支持 S3 与 HDFS 两种 Storage Vault；预览与复制的 S3 命令中 Secret Key 始终脱敏为 ***。")),
        card);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    layout->addWidget(hint);

    auto *bar = new QHBoxLayout;
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(8);
    vaultRefreshBtn_ = new PushButton(trText(QStringLiteral("刷新 Vault")), card);
    vaultRefreshBtn_->setObjectName(QStringLiteral("dorisVaultRefreshBtn"));
    vaultPreviewShowBtn_ = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    vaultPreviewShowBtn_->setObjectName(QStringLiteral("dorisVaultPreviewShowBtn"));
    bar->addWidget(vaultRefreshBtn_);
    bar->addWidget(vaultPreviewShowBtn_);
    bar->addStretch(1);
    layout->addLayout(bar);
    busyButtons_.append(vaultRefreshBtn_);

    vaultsTable_ = dorisUi::makeReadOnlyTable(
        QStringList{
            trText(QStringLiteral("Vault 名称")),
            QStringLiteral("ID"),
            trText(QStringLiteral("默认")),
            trText(QStringLiteral("属性")),
        },
        QVector<int>{160, 100, 70, 0},
        QStringLiteral("dorisVaultsTable"),
        card);
    vaultsTable_->setMinimumHeight(100);
    layout->addWidget(vaultsTable_);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(6);

    auto *headRow = new QHBoxLayout;
    headRow->setContentsMargins(0, 0, 0, 0);
    headRow->setSpacing(8);
    vaultNameInput_ = new TextInput(card);
    vaultNameInput_->setObjectName(QStringLiteral("dorisVaultName"));
    vaultNameInput_->setPlaceholderText(trText(QStringLiteral("如 s3_vault")));
    vaultTypeSelect_ = new Select(card);
    vaultTypeSelect_->setObjectName(QStringLiteral("dorisVaultType"));
    vaultTypeSelect_->addItem(QStringLiteral("S3"), QStringLiteral("S3"));
    vaultTypeSelect_->addItem(QStringLiteral("HDFS"), QStringLiteral("HDFS"));
    headRow->addWidget(vaultNameInput_, 1);
    headRow->addWidget(vaultTypeSelect_);
    form->addRow(trText(QStringLiteral("Vault 名称 / 类型")), headRow);

    vaultEndpointInput_ = new TextInput(card);
    vaultEndpointInput_->setObjectName(QStringLiteral("dorisVaultEndpoint"));
    vaultEndpointInput_->setPlaceholderText(QStringLiteral("https://s3.us-east-1.amazonaws.com"));
    form->addRow(trText(QStringLiteral("S3 Endpoint")), vaultEndpointInput_);

    auto *s3LocRow = new QHBoxLayout;
    s3LocRow->setContentsMargins(0, 0, 0, 0);
    s3LocRow->setSpacing(8);
    vaultRegionInput_ = new TextInput(card);
    vaultRegionInput_->setObjectName(QStringLiteral("dorisVaultRegion"));
    vaultRegionInput_->setPlaceholderText(QStringLiteral("us-east-1"));
    vaultBucketInput_ = new TextInput(card);
    vaultBucketInput_->setObjectName(QStringLiteral("dorisVaultBucket"));
    vaultBucketInput_->setPlaceholderText(trText(QStringLiteral("Bucket 名称")));
    s3LocRow->addWidget(vaultRegionInput_, 1);
    s3LocRow->addWidget(vaultBucketInput_, 1);
    form->addRow(trText(QStringLiteral("Region / Bucket")), s3LocRow);

    vaultPrefixInput_ = new TextInput(card);
    vaultPrefixInput_->setObjectName(QStringLiteral("dorisVaultPrefix"));
    vaultPrefixInput_->setPlaceholderText(trText(QStringLiteral("可选路径前缀")));
    form->addRow(trText(QStringLiteral("路径前缀")), vaultPrefixInput_);

    auto *s3CredRow = new QHBoxLayout;
    s3CredRow->setContentsMargins(0, 0, 0, 0);
    s3CredRow->setSpacing(8);
    vaultAccessKeyInput_ = new TextInput(card);
    vaultAccessKeyInput_->setObjectName(QStringLiteral("dorisVaultAccessKey"));
    vaultAccessKeyInput_->setPlaceholderText(QStringLiteral("Access Key"));
    vaultSecretKeyInput_ = new TextInput(card);
    vaultSecretKeyInput_->setObjectName(QStringLiteral("dorisVaultSecretKey"));
    vaultSecretKeyInput_->setEchoMode(QLineEdit::Password);
    vaultSecretKeyInput_->setPlaceholderText(QStringLiteral("Secret Key"));
    vaultPathStyleCheck_ = new CheckBox(trText(QStringLiteral("Path Style")), card);
    vaultPathStyleCheck_->setObjectName(QStringLiteral("dorisVaultPathStyle"));
    s3CredRow->addWidget(vaultAccessKeyInput_, 1);
    s3CredRow->addWidget(vaultSecretKeyInput_, 1);
    s3CredRow->addWidget(vaultPathStyleCheck_);
    form->addRow(trText(QStringLiteral("S3 AK / SK")), s3CredRow);

    auto *hdfsRow = new QHBoxLayout;
    hdfsRow->setContentsMargins(0, 0, 0, 0);
    hdfsRow->setSpacing(8);
    vaultFsNameInput_ = new TextInput(card);
    vaultFsNameInput_->setObjectName(QStringLiteral("dorisVaultFsName"));
    vaultFsNameInput_->setPlaceholderText(QStringLiteral("hdfs://namenode:8020"));
    vaultHadoopUserInput_ = new TextInput(card);
    vaultHadoopUserInput_->setObjectName(QStringLiteral("dorisVaultHadoopUser"));
    vaultHadoopUserInput_->setPlaceholderText(trText(QStringLiteral("Hadoop 用户名（可选）")));
    hdfsRow->addWidget(vaultFsNameInput_, 2);
    hdfsRow->addWidget(vaultHadoopUserInput_, 1);
    form->addRow(trText(QStringLiteral("HDFS 配置")), hdfsRow);
    layout->addLayout(form);

    auto *vaultBtnRow = new QHBoxLayout;
    vaultBtnRow->setContentsMargins(0, 0, 0, 0);
    vaultBtnRow->setSpacing(8);
    vaultPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 SQL（已脱敏）")), card);
    vaultPreviewBtn_->setObjectName(QStringLiteral("dorisVaultPreviewBtn"));
    vaultCopyBtn_ = new PushButton(trText(QStringLiteral("复制脱敏 SQL")), card);
    vaultCopyBtn_->setObjectName(QStringLiteral("dorisVaultCopyRedactedBtn"));
    vaultBtnRow->addWidget(vaultPreviewBtn_);
    vaultBtnRow->addWidget(vaultCopyBtn_);
    vaultBtnRow->addStretch(1);
    layout->addLayout(vaultBtnRow);

    auto *defaultRow = new QHBoxLayout;
    defaultRow->setContentsMargins(0, 0, 0, 0);
    defaultRow->setSpacing(8);
    vaultDefaultNameInput_ = new TextInput(card);
    vaultDefaultNameInput_->setObjectName(QStringLiteral("dorisVaultDefaultName"));
    vaultDefaultNameInput_->setPlaceholderText(trText(QStringLiteral("设为默认的 Vault 名称")));
    vaultDefaultPreviewBtn_ = new PushButton(trText(QStringLiteral("预览默认 SQL")), card);
    vaultDefaultPreviewBtn_->setObjectName(QStringLiteral("dorisVaultDefaultPreviewBtn"));
    vaultDefaultExecBtn_ = new PushButton(trText(QStringLiteral("设为默认")), card);
    vaultDefaultExecBtn_->setObjectName(QStringLiteral("dorisVaultDefaultExecBtn"));
    defaultRow->addWidget(vaultDefaultNameInput_, 1);
    defaultRow->addWidget(vaultDefaultPreviewBtn_);
    defaultRow->addWidget(vaultDefaultExecBtn_);
    layout->addLayout(defaultRow);
    busyButtons_.append(vaultDefaultExecBtn_);

    root->addWidget(card);

    // Wire Card 2 signals
    connect(vaultTypeSelect_,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            [this](int) { updateVaultFieldStates(); });
    connect(vaultRefreshBtn_, &QPushButton::clicked, this, [this] { refreshVaults(); });
    connect(vaultPreviewShowBtn_, &QPushButton::clicked, this, [this] {
        if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("查看 Storage Vault 列表")),
                             buildDorisShowStorageVaultsSql(),
                             trText(QStringLiteral("已生成 SHOW STORAGE VAULTS 预览")));
        }
    });
    connect(vaultPreviewBtn_, &QPushButton::clicked, this, [this] { previewCreateVaultSql(); });
    connect(vaultCopyBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString redacted = buildDorisCreateStorageVaultSql(readVaultSpec(), true);
            copyRedactedSqlToClipboard(redacted, trText(QStringLiteral("已复制脱敏后的 Storage Vault 创建 SQL")));
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
    connect(vaultDefaultPreviewBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisSetDefaultStorageVaultSql(vaultDefaultNameInput_->text());
            if (host_.previewSql) {
                host_.previewSql(trText(QStringLiteral("设置默认 Storage Vault")),
                                 sql,
                                 trText(QStringLiteral("已生成默认 Vault 设置预览")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
    connect(vaultDefaultExecBtn_, &QPushButton::clicked, this, [this] {
        try {
            const QString sql = buildDorisSetDefaultStorageVaultSql(vaultDefaultNameInput_->text());
            if (host_.runSqlAction) {
                host_.runSqlAction(trText(QStringLiteral("设置默认 Storage Vault")),
                                   sql,
                                   trText(QStringLiteral("默认 Vault 已更新")));
            }
        } catch (const std::exception &ex) {
            reportError(QString::fromUtf8(ex.what()));
        }
    });
}

void DorisStoragePage::buildComputeGroupsCard(QVBoxLayout *root) {
    QFrame *card = dorisUi::makeCard(this, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(
        trText(QStringLiteral("计算组概览（Compute Groups）")), card));

    auto *bar = new QHBoxLayout;
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(8);
    computeGroupsRefreshBtn_ = new PushButton(trText(QStringLiteral("刷新计算组")), card);
    computeGroupsRefreshBtn_->setObjectName(QStringLiteral("dorisComputeGroupsRefreshBtn"));
    computeGroupsPreviewBtn_ = new PushButton(trText(QStringLiteral("预览 SQL")), card);
    computeGroupsPreviewBtn_->setObjectName(QStringLiteral("dorisComputeGroupsPreviewBtn"));
    bar->addWidget(computeGroupsRefreshBtn_);
    bar->addWidget(computeGroupsPreviewBtn_);
    bar->addStretch(1);
    layout->addLayout(bar);
    busyButtons_.append(computeGroupsRefreshBtn_);

    computeGroupsTable_ = dorisUi::makeReadOnlyTable(
        QStringList{
            trText(QStringLiteral("计算组")),
            trText(QStringLiteral("类型")),
            trText(QStringLiteral("后端节点")),
            trText(QStringLiteral("状态")),
            trText(QStringLiteral("属性")),
        },
        QVector<int>{150, 90, 220, 90, 0},
        QStringLiteral("dorisComputeGroupsTable"),
        card);
    computeGroupsTable_->setMinimumHeight(110);
    layout->addWidget(computeGroupsTable_);

    root->addWidget(card);

    connect(computeGroupsRefreshBtn_, &QPushButton::clicked, this, [this] { refreshComputeGroups(); });
    connect(computeGroupsPreviewBtn_, &QPushButton::clicked, this, [this] {
        if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("查看计算组")),
                             buildDorisShowComputeGroupsSql(),
                             trText(QStringLiteral("已生成 SHOW COMPUTE GROUPS 预览")));
        }
    });
}

void DorisStoragePage::setBusy(bool busy) {
    for (int i = 0; i < int(busyButtons_.size()); ++i) {
        if (busyButtons_.at(i))
            busyButtons_.at(i)->setEnabled(!busy);
    }
}

void DorisStoragePage::refreshThemeStyles() {
    dorisUi::refreshCardsTheme(cards_);
}

void DorisStoragePage::setS3ResourceValues(const DorisS3ResourceSpec &spec) {
    s3NameInput_->setText(spec.name);
    s3EndpointInput_->setText(spec.endpoint);
    s3RegionInput_->setText(spec.region);
    s3BucketInput_->setText(spec.bucket);
    s3RootPathInput_->setText(spec.rootPath);
    s3AccessKeyInput_->setText(spec.accessKey);
    s3SecretKeyInput_->setText(spec.secretKey);
    s3PathStyleCheck_->setChecked(spec.usePathStyle);
    s3MaxConnSpin_->setValue(spec.maxConnections);
    s3TimeoutSpin_->setValue(spec.requestTimeoutMs);
}

void DorisStoragePage::setVaultValues(const DorisStorageVaultSpec &spec) {
    vaultNameInput_->setText(spec.name);
    const QString typeUpper = spec.type.trimmed().toUpper();
    const int idx = vaultTypeSelect_->findData(typeUpper);
    if (idx >= 0)
        vaultTypeSelect_->setCurrentIndex(idx);
    vaultEndpointInput_->setText(spec.endpoint);
    vaultRegionInput_->setText(spec.region);
    vaultBucketInput_->setText(spec.bucket);
    vaultPrefixInput_->setText(spec.prefix);
    vaultAccessKeyInput_->setText(spec.accessKey);
    vaultSecretKeyInput_->setText(spec.secretKey);
    vaultPathStyleCheck_->setChecked(spec.usePathStyle);
    vaultFsNameInput_->setText(spec.fsName);
    vaultHadoopUserInput_->setText(spec.hadoopUser);
    updateVaultFieldStates();
}

void DorisStoragePage::previewCreateS3ResourceSql() {
    try {
        const QString redacted = buildDorisCreateS3ResourceSql(readS3ResourceSpec(), true);
        if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("创建 S3 外部资源（已脱敏）")),
                             redacted,
                             trText(QStringLiteral("已生成脱敏预览；Secret Key 已掩码为 ***")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisStoragePage::previewCreateVaultSql() {
    try {
        const QString redacted = buildDorisCreateStorageVaultSql(readVaultSpec(), true);
        if (host_.previewSql) {
            host_.previewSql(trText(QStringLiteral("创建 Storage Vault（已脱敏）")),
                             redacted,
                             trText(QStringLiteral("已生成脱敏预览；Secret Key 已掩码为 ***")));
        }
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

DorisS3ResourceSpec DorisStoragePage::readS3ResourceSpec() const {
    DorisS3ResourceSpec spec;
    spec.name = s3NameInput_->text().trimmed();
    spec.endpoint = s3EndpointInput_->text().trimmed();
    spec.region = s3RegionInput_->text().trimmed();
    spec.bucket = s3BucketInput_->text().trimmed();
    spec.rootPath = s3RootPathInput_->text().trimmed();
    spec.accessKey = s3AccessKeyInput_->text().trimmed();
    spec.secretKey = s3SecretKeyInput_->text();
    spec.usePathStyle = s3PathStyleCheck_->isChecked();
    spec.maxConnections = s3MaxConnSpin_->value();
    spec.requestTimeoutMs = s3TimeoutSpin_->value();
    return spec;
}

DorisStoragePolicySpec DorisStoragePage::readStoragePolicySpec() const {
    DorisStoragePolicySpec spec;
    spec.name = policyNameInput_->text().trimmed();
    spec.storageResource = policyResourceInput_->text().trimmed();
    spec.cooldownTtlSec = qint64(policyTtlSpin_->value());
    spec.cooldownDatetime = policyDatetimeInput_->text().trimmed();
    return spec;
}

DorisStorageVaultSpec DorisStoragePage::readVaultSpec() const {
    DorisStorageVaultSpec spec;
    spec.name = vaultNameInput_->text().trimmed();
    spec.type = vaultTypeSelect_->currentData().toString();
    spec.endpoint = vaultEndpointInput_->text().trimmed();
    spec.region = vaultRegionInput_->text().trimmed();
    spec.bucket = vaultBucketInput_->text().trimmed();
    spec.prefix = vaultPrefixInput_->text().trimmed();
    spec.accessKey = vaultAccessKeyInput_->text().trimmed();
    spec.secretKey = vaultSecretKeyInput_->text();
    spec.usePathStyle = vaultPathStyleCheck_->isChecked();
    spec.fsName = vaultFsNameInput_->text().trimmed();
    spec.hadoopUser = vaultHadoopUserInput_->text().trimmed();
    return spec;
}

void DorisStoragePage::updateVaultFieldStates() {
    const bool isS3 = vaultTypeSelect_->currentData().toString().compare(
                          QLatin1String("HDFS"), Qt::CaseInsensitive) != 0;
    vaultEndpointInput_->setEnabled(isS3);
    vaultRegionInput_->setEnabled(isS3);
    vaultBucketInput_->setEnabled(isS3);
    vaultAccessKeyInput_->setEnabled(isS3);
    vaultSecretKeyInput_->setEnabled(isS3);
    vaultPathStyleCheck_->setEnabled(isS3);
    vaultFsNameInput_->setEnabled(!isS3);
    vaultHadoopUserInput_->setEnabled(!isS3);
}

void DorisStoragePage::refreshResources() {
    if (!host_.runFetchSql)
        return;
    host_.runFetchSql(trText(QStringLiteral("查询外部资源")),
                      trText(QStringLiteral("查看外部资源")),
                      buildDorisShowResourcesSql(),
                      kDefaultFetchRows,
                      [this](const QueryResult &result) { populateResourcesTable(result); });
}

void DorisStoragePage::refreshPolicies() {
    if (!host_.runFetchSql)
        return;
    host_.runFetchSql(trText(QStringLiteral("查询存储策略")),
                      trText(QStringLiteral("查看冷热分层策略")),
                      buildDorisShowStoragePoliciesSql(),
                      kDefaultFetchRows,
                      [this](const QueryResult &result) { populatePoliciesTable(result); });
}

void DorisStoragePage::refreshVaults() {
    if (!host_.runFetchSql)
        return;
    host_.runFetchSql(trText(QStringLiteral("查询 Storage Vault")),
                      trText(QStringLiteral("查看 Storage Vault")),
                      buildDorisShowStorageVaultsSql(),
                      kDefaultFetchRows,
                      [this](const QueryResult &result) { populateVaultsTable(result); });
}

void DorisStoragePage::refreshComputeGroups() {
    if (!host_.runFetchSql)
        return;
    host_.runFetchSql(trText(QStringLiteral("查询计算组")),
                      trText(QStringLiteral("查看计算组")),
                      buildDorisShowComputeGroupsSql(),
                      kDefaultFetchRows,
                      [this](const QueryResult &result) { populateComputeGroupsTable(result); });
}

void DorisStoragePage::populateResourcesTable(const QueryResult &result) {
    const QVector<DorisResourceInfo> rows = parseDorisResources(result);
    resourcesTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const DorisResourceInfo &r = rows.at(i);
        dorisUi::setTableRow(resourcesTable_, i, QStringList{r.name, r.type, r.item, r.value});
    }
    if (host_.setStatus) {
        host_.setStatus(trText(QStringLiteral("已加载 %1 条外部资源属性")).arg(int(rows.size())),
                        QStringLiteral("ok"));
    }
}

void DorisStoragePage::populatePoliciesTable(const QueryResult &result) {
    const QVector<DorisStoragePolicyInfo> rows = parseDorisStoragePolicies(result);
    policiesTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const DorisStoragePolicyInfo &p = rows.at(i);
        dorisUi::setTableRow(policiesTable_,
                             i,
                             QStringList{p.policyName, p.id, p.version, p.type,
                                         p.storageResource, p.cooldownDatetime,
                                         p.cooldownTtl, p.properties});
    }
    if (host_.setStatus) {
        host_.setStatus(trText(QStringLiteral("已加载 %1 条存储策略")).arg(int(rows.size())),
                        QStringLiteral("ok"));
    }
}

void DorisStoragePage::populateVaultsTable(const QueryResult &result) {
    const QVector<DorisStorageVaultInfo> rows = parseDorisStorageVaults(result);
    vaultsTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const DorisStorageVaultInfo &v = rows.at(i);
        dorisUi::setTableRow(vaultsTable_,
                             i,
                             QStringList{v.name, v.id,
                                         v.isDefault ? trText(QStringLiteral("是"))
                                                     : trText(QStringLiteral("否")),
                                         v.properties});
    }
    if (host_.setStatus) {
        host_.setStatus(trText(QStringLiteral("已加载 %1 个 Storage Vault")).arg(int(rows.size())),
                        QStringLiteral("ok"));
    }
}

void DorisStoragePage::populateComputeGroupsTable(const QueryResult &result) {
    const QVector<DorisComputeGroupInfo> rows = parseDorisComputeGroups(result);
    computeGroupsTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const DorisComputeGroupInfo &g = rows.at(i);
        dorisUi::setTableRow(computeGroupsTable_,
                             i,
                             QStringList{g.name, g.type, g.backends, g.state, g.properties});
    }
    if (host_.setStatus) {
        host_.setStatus(trText(QStringLiteral("已加载 %1 个计算组")).arg(int(rows.size())),
                        QStringLiteral("ok"));
    }
}

void DorisStoragePage::reportError(const QString &message) {
    if (host_.setStatus)
        host_.setStatus(message, QStringLiteral("error"));
}

void DorisStoragePage::copyRedactedSqlToClipboard(const QString &sql, const QString &okMessage) {
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(sql);
    if (host_.setStatus)
        host_.setStatus(okMessage, QStringLiteral("ok"));
}

} // namespace quesail::ui
