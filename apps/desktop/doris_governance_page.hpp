// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "doris_page_host.hpp"
#include "quesail/doris_governance.hpp"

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

class DorisGovernancePage final : public QWidget {
public:
    explicit DorisGovernancePage(DorisPageHost host, QWidget *parent = nullptr);

    void setBusy(bool busy);
    void refreshThemeStyles();

    void previewCreateWorkloadGroupSql();
    void previewCreateRowPolicySql();
    void previewAuditLogSql();

private:
    QFrame *buildWorkloadCard();
    QFrame *buildRowPolicyCard();
    QFrame *buildAuditLogCard();

    DorisWorkloadGroupSpec currentWorkloadGroupSpec() const;
    DorisWorkloadPolicySpec currentWorkloadPolicySpec() const;
    DorisRowPolicySpec currentRowPolicySpec() const;
    DorisAuditLogQuerySpec currentAuditLogSpec() const;

    void reportError(const QString &message);
    void previewSql(const QString &comment, const QString &sql, const QString &statusMsg);

    void refreshWorkloadGroups();
    void populateWorkloadGroups(const QueryResult &result);
    void createWorkloadGroup();
    void alterWorkloadGroup();
    void dropWorkloadGroup();

    void refreshWorkloadPolicies();
    void populateWorkloadPolicies(const QueryResult &result);
    void previewCreateWorkloadPolicySql();
    void createWorkloadPolicy();
    void dropWorkloadPolicy();

    void refreshRowPolicies();
    void populateRowPolicies(const QueryResult &result);
    void createRowPolicy();
    void dropRowPolicy();

    void runAuditLogQuery();
    void populateAuditLogTable(const QueryResult &result);

    DorisPageHost host_;
    QVector<QFrame *> cards_;
    QVector<PushButton *> actionButtons_;

    // Card 1A: Workload Groups
    QTableWidget *groupsTable_ = nullptr;
    QVector<DorisWorkloadGroupInfo> groupsData_;
    TextInput *groupNameInput_ = nullptr;
    NumberInput *groupCpuShareSpin_ = nullptr;
    TextInput *groupMemLimitInput_ = nullptr;
    CheckBox *groupOvercommitCheck_ = nullptr;
    NumberInput *groupMaxConcSpin_ = nullptr;
    NumberInput *groupMaxQueueSpin_ = nullptr;
    NumberInput *groupQueueTimeoutSpin_ = nullptr;
    TextInput *groupCpuHardInput_ = nullptr;
    NumberInput *groupScanThreadSpin_ = nullptr;
    TextInput *groupTagInput_ = nullptr;

    // Card 1B: Workload Policies
    QTableWidget *policiesTable_ = nullptr;
    QVector<DorisWorkloadPolicyInfo> policiesData_;
    TextInput *policyNameInput_ = nullptr;
    TextInput *policyCondInput_ = nullptr;
    TextInput *policyActionInput_ = nullptr;
    NumberInput *policyPrioritySpin_ = nullptr;
    CheckBox *policyEnabledCheck_ = nullptr;
    TextInput *policyGroupInput_ = nullptr;

    // Card 2: Row Policies
    TextInput *rowFilterPrincipalInput_ = nullptr;
    QTableWidget *rowPoliciesTable_ = nullptr;
    QVector<DorisRowPolicyInfo> rowPoliciesData_;
    TextInput *rowDbInput_ = nullptr;
    TextInput *rowTableInput_ = nullptr;
    TextInput *rowPolicyNameInput_ = nullptr;
    CheckBox *rowForRoleCheck_ = nullptr;
    TextInput *rowPrincipalInput_ = nullptr;
    Select *rowFilterTypeSelect_ = nullptr;
    TextInput *rowFilterExprInput_ = nullptr;

    // Card 3: Audit Log Analyzer
    NumberInput *auditHoursSpin_ = nullptr;
    NumberInput *auditMinMsSpin_ = nullptr;
    TextInput *auditUserInput_ = nullptr;
    TextInput *auditDbInput_ = nullptr;
    Select *auditOrderBySelect_ = nullptr;
    NumberInput *auditLimitSpin_ = nullptr;
    QTableWidget *auditTable_ = nullptr;
};

} // namespace quesail::ui
