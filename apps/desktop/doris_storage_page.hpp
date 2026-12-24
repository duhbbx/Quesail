// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "doris_page_host.hpp"
#include "quesail/doris_storage_ops.hpp"

#include <QVector>
#include <QWidget>

class QFrame;
class QTableWidget;

namespace quesail::ui {

class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;

class DorisStoragePage final : public QWidget {
public:
    explicit DorisStoragePage(DorisPageHost host, QWidget *parent = nullptr);

    void setBusy(bool busy);
    void refreshThemeStyles();
    void setS3ResourceValues(const DorisS3ResourceSpec &spec);
    void setVaultValues(const DorisStorageVaultSpec &spec);
    void previewCreateS3ResourceSql();
    void previewCreateVaultSql();

private:
    DorisS3ResourceSpec readS3ResourceSpec() const;
    DorisStoragePolicySpec readStoragePolicySpec() const;
    DorisStorageVaultSpec readVaultSpec() const;

    void buildResourcesAndPoliciesCard(QVBoxLayout *root);
    void buildStorageVaultsCard(QVBoxLayout *root);
    void buildComputeGroupsCard(QVBoxLayout *root);
    void updateVaultFieldStates();

    void refreshResources();
    void refreshPolicies();
    void refreshVaults();
    void refreshComputeGroups();

    void populateResourcesTable(const QueryResult &result);
    void populatePoliciesTable(const QueryResult &result);
    void populateVaultsTable(const QueryResult &result);
    void populateComputeGroupsTable(const QueryResult &result);

    void reportError(const QString &message);
    void copyRedactedSqlToClipboard(const QString &sql, const QString &okMessage);

    DorisPageHost host_;
    QVector<QFrame *> cards_;
    QVector<PushButton *> busyButtons_;

    // Card 1: Resources & Cold/Hot Storage Policies
    QTableWidget *resourcesTable_ = nullptr;
    PushButton *resourceRefreshBtn_ = nullptr;
    PushButton *resourcePreviewShowBtn_ = nullptr;

    TextInput *s3NameInput_ = nullptr;
    TextInput *s3EndpointInput_ = nullptr;
    TextInput *s3RegionInput_ = nullptr;
    TextInput *s3BucketInput_ = nullptr;
    TextInput *s3RootPathInput_ = nullptr;
    TextInput *s3AccessKeyInput_ = nullptr;
    TextInput *s3SecretKeyInput_ = nullptr;
    CheckBox *s3PathStyleCheck_ = nullptr;
    NumberInput *s3MaxConnSpin_ = nullptr;
    NumberInput *s3TimeoutSpin_ = nullptr;
    PushButton *s3PreviewBtn_ = nullptr;
    PushButton *s3CopyBtn_ = nullptr;

    TextInput *resourceDropNameInput_ = nullptr;
    PushButton *resourceDropPreviewBtn_ = nullptr;
    PushButton *resourceDropExecBtn_ = nullptr;

    QTableWidget *policiesTable_ = nullptr;
    PushButton *policyRefreshBtn_ = nullptr;
    PushButton *policyPreviewShowBtn_ = nullptr;

    TextInput *policyNameInput_ = nullptr;
    TextInput *policyResourceInput_ = nullptr;
    NumberInput *policyTtlSpin_ = nullptr;
    TextInput *policyDatetimeInput_ = nullptr;
    PushButton *policyCreatePreviewBtn_ = nullptr;
    PushButton *policyCreateExecBtn_ = nullptr;
    PushButton *policyDropExecBtn_ = nullptr;

    TextInput *policyBindDbInput_ = nullptr;
    TextInput *policyBindTableInput_ = nullptr;
    PushButton *policyBindPreviewBtn_ = nullptr;
    PushButton *policyBindExecBtn_ = nullptr;

    // Card 2: Doris 3.0 Storage Vaults
    QTableWidget *vaultsTable_ = nullptr;
    PushButton *vaultRefreshBtn_ = nullptr;
    PushButton *vaultPreviewShowBtn_ = nullptr;

    TextInput *vaultNameInput_ = nullptr;
    Select *vaultTypeSelect_ = nullptr;
    TextInput *vaultEndpointInput_ = nullptr;
    TextInput *vaultRegionInput_ = nullptr;
    TextInput *vaultBucketInput_ = nullptr;
    TextInput *vaultPrefixInput_ = nullptr;
    TextInput *vaultAccessKeyInput_ = nullptr;
    TextInput *vaultSecretKeyInput_ = nullptr;
    CheckBox *vaultPathStyleCheck_ = nullptr;
    TextInput *vaultFsNameInput_ = nullptr;
    TextInput *vaultHadoopUserInput_ = nullptr;
    PushButton *vaultPreviewBtn_ = nullptr;
    PushButton *vaultCopyBtn_ = nullptr;

    TextInput *vaultDefaultNameInput_ = nullptr;
    PushButton *vaultDefaultPreviewBtn_ = nullptr;
    PushButton *vaultDefaultExecBtn_ = nullptr;

    // Card 3: Compute Groups
    QTableWidget *computeGroupsTable_ = nullptr;
    PushButton *computeGroupsRefreshBtn_ = nullptr;
    PushButton *computeGroupsPreviewBtn_ = nullptr;
};

} // namespace quesail::ui
