// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_governance_page.hpp"

#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>

#include <exception>

namespace quesail::ui {

namespace {

constexpr int kMaxAuditLogRows = 500;
constexpr int kMaxGovernanceRows = 200;

QString yesNoText(bool value) {
    return value ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
}

QHBoxLayout *makeRow(int spacing = 8, int topMargin = 0) {
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, topMargin, 0, 0);
    row->setSpacing(spacing);
    return row;
}

QFormLayout *makeForm() {
    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(6);
    return form;
}

TextInput *makeTextInput(QWidget *parent,
                         const QString &objectName,
                         const QString &placeholder = {},
                         const QString &initial = {}) {
    auto *input = new TextInput(parent);
    input->setObjectName(objectName);
    if (!placeholder.isEmpty())
        input->setPlaceholderText(placeholder);
    if (!initial.isEmpty())
        input->setText(initial);
    return input;
}

NumberInput *makeNumberInput(QWidget *parent,
                             const QString &objectName,
                             int minVal,
                             int maxVal,
                             int initial = 0) {
    auto *spin = new NumberInput(parent);
    spin->setObjectName(objectName);
    spin->setRange(minVal, maxVal);
    spin->setValue(initial);
    return spin;
}

PushButton *makeActionButton(QWidget *parent,
                             QuickActionIcon icon,
                             const QString &text,
                             const QString &objectName,
                             QVector<PushButton *> &buttons) {
    auto *btn = new PushButton(quickActionIcon(icon, false), text, parent);
    btn->setObjectName(objectName);
    buttons.append(btn);
    return btn;
}

} // namespace

DorisGovernancePage::DorisGovernancePage(DorisPageHost host, QWidget *parent)
    : QWidget(parent), host_(std::move(host)) {
    setObjectName(QStringLiteral("dorisGovernancePage"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(10);
    root->addWidget(buildWorkloadCard());
    root->addWidget(buildRowPolicyCard());
    root->addWidget(buildAuditLogCard());
    root->addStretch(1);
}

QFrame *DorisGovernancePage::buildWorkloadCard() {
    auto *card = dorisUi::makeCard(this, cards_);
    auto *layout = dorisUi::makeCardLayout(card);

    auto *headerRow = makeRow();
    headerRow->addWidget(dorisUi::makeSectionTitle(
        trText(QStringLiteral("工作负载组与调度策略")), card));
    headerRow->addStretch(1);
    auto *refreshGroupsBtn = makeActionButton(
        card, QuickActionIcon::Refresh, trText(QStringLiteral("刷新负载组")),
        QStringLiteral("dorisGovRefreshGroupsBtn"), actionButtons_);
    headerRow->addWidget(refreshGroupsBtn);
    layout->addLayout(headerRow);

    auto *hint = new QLabel(
        trText(QStringLiteral("管理 Workload Group 资源配额与 Workload Sched Policy 自动化调度规则。")),
        card);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    layout->addWidget(hint);

    groupsTable_ = dorisUi::makeReadOnlyTable(
        QStringList{trText(QStringLiteral("ID")), trText(QStringLiteral("名称")),
                    trText(QStringLiteral("CPU 权重")), trText(QStringLiteral("内存上限")),
                    trText(QStringLiteral("允许超卖")), trText(QStringLiteral("最大并发")),
                    trText(QStringLiteral("队列大小")), trText(QStringLiteral("队列超时(ms)")),
                    trText(QStringLiteral("CPU 硬限")), trText(QStringLiteral("扫描线程")),
                    trText(QStringLiteral("标签"))},
        QVector<int>{60, 120, 76, 80, 72, 76, 76, 92, 80, 76, 90},
        QStringLiteral("dorisGovGroupsTable"), card);
    groupsTable_->setMinimumHeight(140);
    layout->addWidget(groupsTable_);

    auto *groupForm = makeForm();
    auto *groupBasicRow = makeRow();
    groupNameInput_ = makeTextInput(card, QStringLiteral("dorisGovGroupName"),
                                    trText(QStringLiteral("例如 bi_group")));
    groupCpuShareSpin_ = makeNumberInput(card, QStringLiteral("dorisGovGroupCpuShare"),
                                         1, 10000, 10);
    groupMemLimitInput_ = makeTextInput(card, QStringLiteral("dorisGovGroupMemLimit"),
                                        QStringLiteral("30%"), QStringLiteral("30%"));
    groupOvercommitCheck_ = new CheckBox(trText(QStringLiteral("允许内存超卖")), card);
    groupOvercommitCheck_->setObjectName(QStringLiteral("dorisGovGroupOvercommit"));
    groupOvercommitCheck_->setChecked(true);
    groupBasicRow->addWidget(groupNameInput_, 2);
    groupBasicRow->addWidget(new QLabel(trText(QStringLiteral("CPU 权重")), card));
    groupBasicRow->addWidget(groupCpuShareSpin_);
    groupBasicRow->addWidget(new QLabel(trText(QStringLiteral("内存上限")), card));
    groupBasicRow->addWidget(groupMemLimitInput_, 1);
    groupBasicRow->addWidget(groupOvercommitCheck_);
    groupForm->addRow(trText(QStringLiteral("负载组配置")), groupBasicRow);

    auto *groupLimitRow = makeRow();
    groupMaxConcSpin_ = makeNumberInput(card, QStringLiteral("dorisGovGroupMaxConc"), 0, 100000);
    groupMaxQueueSpin_ = makeNumberInput(card, QStringLiteral("dorisGovGroupMaxQueue"), 0, 100000);
    groupQueueTimeoutSpin_ = makeNumberInput(card, QStringLiteral("dorisGovGroupQueueTimeout"),
                                             0, 3600000);
    groupCpuHardInput_ = makeTextInput(card, QStringLiteral("dorisGovGroupCpuHard"),
                                       trText(QStringLiteral("可选，如 50%")));
    groupScanThreadSpin_ = makeNumberInput(card, QStringLiteral("dorisGovGroupScanThreads"), 0, 4096);
    groupTagInput_ = makeTextInput(card, QStringLiteral("dorisGovGroupTag"),
                                   trText(QStringLiteral("可选标签")));
    groupLimitRow->addWidget(new QLabel(trText(QStringLiteral("并发")), card));
    groupLimitRow->addWidget(groupMaxConcSpin_);
    groupLimitRow->addWidget(new QLabel(trText(QStringLiteral("队列")), card));
    groupLimitRow->addWidget(groupMaxQueueSpin_);
    groupLimitRow->addWidget(new QLabel(trText(QStringLiteral("超时(ms)")), card));
    groupLimitRow->addWidget(groupQueueTimeoutSpin_);
    groupLimitRow->addWidget(new QLabel(trText(QStringLiteral("CPU 硬限")), card));
    groupLimitRow->addWidget(groupCpuHardInput_, 1);
    groupLimitRow->addWidget(new QLabel(trText(QStringLiteral("扫描线程")), card));
    groupLimitRow->addWidget(groupScanThreadSpin_);
    groupLimitRow->addWidget(groupTagInput_, 1);
    groupForm->addRow(trText(QStringLiteral("高级限制")), groupLimitRow);
    layout->addLayout(groupForm);

    auto *groupBtnRow = makeRow();
    groupBtnRow->addStretch(1);
    auto *previewCreateGroupBtn = makeActionButton(
        card, QuickActionIcon::Copy, trText(QStringLiteral("预览创建 SQL")),
        QStringLiteral("dorisGovPreviewCreateGroupBtn"), actionButtons_);
    auto *createGroupBtn = makeActionButton(
        card, QuickActionIcon::Add, trText(QStringLiteral("创建负载组")),
        QStringLiteral("dorisGovCreateGroupBtn"), actionButtons_);
    auto *alterGroupBtn = makeActionButton(
        card, QuickActionIcon::Edit, trText(QStringLiteral("修改负载组")),
        QStringLiteral("dorisGovAlterGroupBtn"), actionButtons_);
    auto *dropGroupBtn = makeActionButton(
        card, QuickActionIcon::Remove, trText(QStringLiteral("删除负载组")),
        QStringLiteral("dorisGovDropGroupBtn"), actionButtons_);
    groupBtnRow->addWidget(previewCreateGroupBtn);
    groupBtnRow->addWidget(createGroupBtn);
    groupBtnRow->addWidget(alterGroupBtn);
    groupBtnRow->addWidget(dropGroupBtn);
    layout->addLayout(groupBtnRow);

    // Sub-section B: Workload Policies
    auto *policyHeader = makeRow(8, 6);
    auto *policyTitle = new QLabel(trText(QStringLiteral("工作负载调度策略")), card);
    applyRelativeFont(policyTitle, 0, true);
    policyHeader->addWidget(policyTitle);
    policyHeader->addStretch(1);
    auto *refreshPoliciesBtn = makeActionButton(
        card, QuickActionIcon::Refresh, trText(QStringLiteral("刷新调度策略")),
        QStringLiteral("dorisGovRefreshPoliciesBtn"), actionButtons_);
    policyHeader->addWidget(refreshPoliciesBtn);
    layout->addLayout(policyHeader);

    policiesTable_ = dorisUi::makeReadOnlyTable(
        QStringList{trText(QStringLiteral("ID")), trText(QStringLiteral("名称")),
                    trText(QStringLiteral("条件")), trText(QStringLiteral("动作")),
                    trText(QStringLiteral("优先级")), trText(QStringLiteral("启用")),
                    trText(QStringLiteral("版本")), trText(QStringLiteral("工作负载组"))},
        QVector<int>{60, 120, 200, 180, 68, 60, 60, 110},
        QStringLiteral("dorisGovPoliciesTable"), card);
    policiesTable_->setMinimumHeight(130);
    layout->addWidget(policiesTable_);

    auto *policyForm = makeForm();
    auto *policyTopRow = makeRow();
    policyNameInput_ = makeTextInput(card, QStringLiteral("dorisGovPolicyName"),
                                     trText(QStringLiteral("例如 kill_big_scan")));
    policyPrioritySpin_ = makeNumberInput(card, QStringLiteral("dorisGovPolicyPriority"), 0, 100);
    policyEnabledCheck_ = new CheckBox(trText(QStringLiteral("启用")), card);
    policyEnabledCheck_->setObjectName(QStringLiteral("dorisGovPolicyEnabled"));
    policyEnabledCheck_->setChecked(true);
    policyGroupInput_ = makeTextInput(card, QStringLiteral("dorisGovPolicyGroup"),
                                      trText(QStringLiteral("可选，绑定负载组")));
    policyTopRow->addWidget(policyNameInput_, 2);
    policyTopRow->addWidget(new QLabel(trText(QStringLiteral("优先级")), card));
    policyTopRow->addWidget(policyPrioritySpin_);
    policyTopRow->addWidget(policyEnabledCheck_);
    policyTopRow->addWidget(policyGroupInput_, 1);
    policyForm->addRow(trText(QStringLiteral("策略名称")), policyTopRow);

    auto *policyRuleRow = makeRow();
    policyCondInput_ = makeTextInput(card, QStringLiteral("dorisGovPolicyConditions"),
                                     QStringLiteral("query_time > 30000"));
    policyActionInput_ = makeTextInput(card, QStringLiteral("dorisGovPolicyActions"),
                                       QStringLiteral("cancel_query"));
    policyRuleRow->addWidget(new QLabel(trText(QStringLiteral("条件")), card));
    policyRuleRow->addWidget(policyCondInput_, 2);
    policyRuleRow->addWidget(new QLabel(trText(QStringLiteral("动作")), card));
    policyRuleRow->addWidget(policyActionInput_, 2);
    policyForm->addRow(trText(QStringLiteral("规则定义")), policyRuleRow);
    layout->addLayout(policyForm);

    auto *policyBtnRow = makeRow();
    policyBtnRow->addStretch(1);
    auto *previewPolicyBtn = makeActionButton(
        card, QuickActionIcon::Copy, trText(QStringLiteral("预览策略 SQL")),
        QStringLiteral("dorisGovPreviewCreatePolicyBtn"), actionButtons_);
    auto *createPolicyBtn = makeActionButton(
        card, QuickActionIcon::Add, trText(QStringLiteral("创建调度策略")),
        QStringLiteral("dorisGovCreatePolicyBtn"), actionButtons_);
    auto *dropPolicyBtn = makeActionButton(
        card, QuickActionIcon::Remove, trText(QStringLiteral("删除调度策略")),
        QStringLiteral("dorisGovDropPolicyBtn"), actionButtons_);
    policyBtnRow->addWidget(previewPolicyBtn);
    policyBtnRow->addWidget(createPolicyBtn);
    policyBtnRow->addWidget(dropPolicyBtn);
    layout->addLayout(policyBtnRow);

    connect(groupsTable_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                if (row < 0 || row >= int(groupsData_.size()))
                    return;
                const auto &g = groupsData_.at(row);
                groupNameInput_->setText(g.name);
                bool ok = false;
                const int share = g.cpuShare.toInt(&ok);
                if (ok && share > 0)
                    groupCpuShareSpin_->setValue(share);
                if (!g.memoryLimit.isEmpty())
                    groupMemLimitInput_->setText(g.memoryLimit);
                groupOvercommitCheck_->setChecked(g.enableMemoryOvercommit);
                const int maxConc = g.maxConcurrency.toInt(&ok);
                groupMaxConcSpin_->setValue(ok && maxConc >= 0 ? maxConc : 0);
                const int maxQueue = g.maxQueueSize.toInt(&ok);
                groupMaxQueueSpin_->setValue(ok && maxQueue >= 0 ? maxQueue : 0);
                const int timeoutMs = g.queueTimeoutMs.toInt(&ok);
                groupQueueTimeoutSpin_->setValue(ok && timeoutMs >= 0 ? timeoutMs : 0);
                groupCpuHardInput_->setText(g.cpuHardLimit);
                const int scanNum = g.scanThreadNum.toInt(&ok);
                groupScanThreadSpin_->setValue(ok && scanNum >= 0 ? scanNum : 0);
                groupTagInput_->setText(g.tag);
            });
    connect(policiesTable_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                if (row < 0 || row >= int(policiesData_.size()))
                    return;
                const auto &p = policiesData_.at(row);
                policyNameInput_->setText(p.name);
                policyCondInput_->setText(p.conditions);
                policyActionInput_->setText(p.actions);
                policyPrioritySpin_->setValue(p.priority);
                policyEnabledCheck_->setChecked(p.enabled);
                policyGroupInput_->setText(p.workloadGroup);
            });

    connect(refreshGroupsBtn, &QPushButton::clicked, this, [this] { refreshWorkloadGroups(); });
    connect(previewCreateGroupBtn, &QPushButton::clicked, this,
            [this] { previewCreateWorkloadGroupSql(); });
    connect(createGroupBtn, &QPushButton::clicked, this, [this] { createWorkloadGroup(); });
    connect(alterGroupBtn, &QPushButton::clicked, this, [this] { alterWorkloadGroup(); });
    connect(dropGroupBtn, &QPushButton::clicked, this, [this] { dropWorkloadGroup(); });
    connect(refreshPoliciesBtn, &QPushButton::clicked, this,
            [this] { refreshWorkloadPolicies(); });
    connect(previewPolicyBtn, &QPushButton::clicked, this,
            [this] { previewCreateWorkloadPolicySql(); });
    connect(createPolicyBtn, &QPushButton::clicked, this, [this] { createWorkloadPolicy(); });
    connect(dropPolicyBtn, &QPushButton::clicked, this, [this] { dropWorkloadPolicy(); });

    return card;
}

QFrame *DorisGovernancePage::buildRowPolicyCard() {
    auto *card = dorisUi::makeCard(this, cards_);
    auto *layout = dorisUi::makeCardLayout(card);

    auto *headerRow = makeRow();
    headerRow->addWidget(dorisUi::makeSectionTitle(trText(QStringLiteral("行级权限策略")), card));
    headerRow->addStretch(1);
    rowFilterPrincipalInput_ = makeTextInput(
        card, QStringLiteral("dorisGovRowFilterPrincipal"),
        trText(QStringLiteral("可选用户或 ROLE 角色名")));
    auto *refreshBtn = makeActionButton(
        card, QuickActionIcon::Refresh, trText(QStringLiteral("刷新行策略")),
        QStringLiteral("dorisGovRefreshRowPoliciesBtn"), actionButtons_);
    headerRow->addWidget(rowFilterPrincipalInput_);
    headerRow->addWidget(refreshBtn);
    layout->addLayout(headerRow);

    rowPoliciesTable_ = dorisUi::makeReadOnlyTable(
        QStringList{trText(QStringLiteral("策略名")), trText(QStringLiteral("数据库")),
                    trText(QStringLiteral("表")), trText(QStringLiteral("类型")),
                    trText(QStringLiteral("过滤模式")), trText(QStringLiteral("过滤条件")),
                    trText(QStringLiteral("用户")), trText(QStringLiteral("角色")),
                    trText(QStringLiteral("原始语句"))},
        QVector<int>{110, 90, 100, 76, 92, 160, 84, 84, 180},
        QStringLiteral("dorisGovRowPoliciesTable"), card);
    rowPoliciesTable_->setMinimumHeight(130);
    layout->addWidget(rowPoliciesTable_);

    auto *form = makeForm();
    auto *targetRow = makeRow();
    rowDbInput_ = makeTextInput(card, QStringLiteral("dorisGovRowDb"),
                                trText(QStringLiteral("数据库")), host_.profile.database);
    rowTableInput_ = makeTextInput(card, QStringLiteral("dorisGovRowTable"),
                                   trText(QStringLiteral("表名")));
    rowPolicyNameInput_ = makeTextInput(card, QStringLiteral("dorisGovRowPolicyName"),
                                        trText(QStringLiteral("策略名")));
    targetRow->addWidget(rowDbInput_, 1);
    targetRow->addWidget(rowTableInput_, 1);
    targetRow->addWidget(rowPolicyNameInput_, 1);
    form->addRow(trText(QStringLiteral("策略目标")), targetRow);

    auto *principalRow = makeRow();
    rowForRoleCheck_ = new CheckBox(trText(QStringLiteral("针对角色")), card);
    rowForRoleCheck_->setObjectName(QStringLiteral("dorisGovRowForRole"));
    rowPrincipalInput_ = makeTextInput(card, QStringLiteral("dorisGovRowPrincipal"),
                                       trText(QStringLiteral("用户名或角色名")));
    rowFilterTypeSelect_ = new Select(card);
    rowFilterTypeSelect_->setObjectName(QStringLiteral("dorisGovRowFilterType"));
    rowFilterTypeSelect_->addItem(QStringLiteral("RESTRICTIVE"), QStringLiteral("RESTRICTIVE"));
    rowFilterTypeSelect_->addItem(QStringLiteral("PERMISSIVE"), QStringLiteral("PERMISSIVE"));
    principalRow->addWidget(rowForRoleCheck_);
    principalRow->addWidget(rowPrincipalInput_, 2);
    principalRow->addWidget(new QLabel(trText(QStringLiteral("过滤模式")), card));
    principalRow->addWidget(rowFilterTypeSelect_, 1);
    form->addRow(trText(QStringLiteral("授权对象")), principalRow);

    rowFilterExprInput_ = makeTextInput(card, QStringLiteral("dorisGovRowFilterExpr"),
                                        QStringLiteral("tenant_id = 1001"));
    form->addRow(trText(QStringLiteral("过滤表达式")), rowFilterExprInput_);
    layout->addLayout(form);

    auto *btnRow = makeRow();
    btnRow->addStretch(1);
    auto *previewBtn = makeActionButton(
        card, QuickActionIcon::Copy, trText(QStringLiteral("预览行策略 SQL")),
        QStringLiteral("dorisGovPreviewRowPolicyBtn"), actionButtons_);
    auto *createBtn = makeActionButton(
        card, QuickActionIcon::Add, trText(QStringLiteral("创建行策略")),
        QStringLiteral("dorisGovCreateRowPolicyBtn"), actionButtons_);
    auto *dropBtn = makeActionButton(
        card, QuickActionIcon::Remove, trText(QStringLiteral("删除行策略")),
        QStringLiteral("dorisGovDropRowPolicyBtn"), actionButtons_);
    btnRow->addWidget(previewBtn);
    btnRow->addWidget(createBtn);
    btnRow->addWidget(dropBtn);
    layout->addLayout(btnRow);

    connect(rowPoliciesTable_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                if (row < 0 || row >= int(rowPoliciesData_.size()))
                    return;
                const auto &p = rowPoliciesData_.at(row);
                rowPolicyNameInput_->setText(p.policyName);
                rowDbInput_->setText(p.dbName);
                rowTableInput_->setText(p.tableName);
                const bool isRole = !p.roleName.trimmed().isEmpty();
                rowForRoleCheck_->setChecked(isRole);
                rowPrincipalInput_->setText(isRole ? p.roleName : p.user);
                const int idx = rowFilterTypeSelect_->findData(p.filterType.trimmed().toUpper());
                if (idx >= 0)
                    rowFilterTypeSelect_->setCurrentIndex(idx);
                rowFilterExprInput_->setText(p.wherePredicate);
            });
    connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshRowPolicies(); });
    connect(previewBtn, &QPushButton::clicked, this, [this] { previewCreateRowPolicySql(); });
    connect(createBtn, &QPushButton::clicked, this, [this] { createRowPolicy(); });
    connect(dropBtn, &QPushButton::clicked, this, [this] { dropRowPolicy(); });

    return card;
}

QFrame *DorisGovernancePage::buildAuditLogCard() {
    auto *card = dorisUi::makeCard(this, cards_);
    auto *layout = dorisUi::makeCardLayout(card);

    layout->addWidget(dorisUi::makeSectionTitle(
        trText(QStringLiteral("审计日志 Top 慢查询与大扫描分析")), card));

    auto *hint = new QLabel(
        trText(QStringLiteral("基于 __internal_schema.audit_log 按耗时、扫描字节数或扫描行数排序分析（LIMIT 1 至 500）。")),
        card);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    layout->addWidget(hint);

    auto *form = makeForm();
    auto *timeRow = makeRow();
    auditHoursSpin_ = makeNumberInput(card, QStringLiteral("dorisGovAuditHours"), 1, 720, 24);
    auditHoursSpin_->setSuffix(trText(QStringLiteral(" 小时")));
    auditMinMsSpin_ = makeNumberInput(card, QStringLiteral("dorisGovAuditMinMs"),
                                      0, 36000000, 1000);
    auditMinMsSpin_->setSingleStep(500);
    auditMinMsSpin_->setSuffix(QStringLiteral(" ms"));
    auditLimitSpin_ = makeNumberInput(card, QStringLiteral("dorisGovAuditLimit"), 1, 500, 50);
    timeRow->addWidget(auditHoursSpin_);
    timeRow->addWidget(new QLabel(trText(QStringLiteral("最小耗时")), card));
    timeRow->addWidget(auditMinMsSpin_);
    timeRow->addWidget(new QLabel(trText(QStringLiteral("返回条数")), card));
    timeRow->addWidget(auditLimitSpin_);
    timeRow->addStretch(1);
    form->addRow(trText(QStringLiteral("时间与阈值")), timeRow);

    auto *filterRow = makeRow();
    auditUserInput_ = makeTextInput(card, QStringLiteral("dorisGovAuditUser"),
                                    trText(QStringLiteral("可选用户过滤")));
    auditDbInput_ = makeTextInput(card, QStringLiteral("dorisGovAuditDb"),
                                  trText(QStringLiteral("可选数据库过滤")), host_.profile.database);
    auditOrderBySelect_ = new Select(card);
    auditOrderBySelect_->setObjectName(QStringLiteral("dorisGovAuditOrderBy"));
    auditOrderBySelect_->addItem(trText(QStringLiteral("查询耗时 (query_time)")),
                                 QStringLiteral("query_time"));
    auditOrderBySelect_->addItem(trText(QStringLiteral("扫描字节 (scan_bytes)")),
                                 QStringLiteral("scan_bytes"));
    auditOrderBySelect_->addItem(trText(QStringLiteral("扫描行数 (scan_rows)")),
                                 QStringLiteral("scan_rows"));
    filterRow->addWidget(auditUserInput_, 1);
    filterRow->addWidget(auditDbInput_, 1);
    filterRow->addWidget(new QLabel(trText(QStringLiteral("排序指标")), card));
    filterRow->addWidget(auditOrderBySelect_, 1);
    form->addRow(trText(QStringLiteral("筛选与排序")), filterRow);
    layout->addLayout(form);

    auto *btnRow = makeRow();
    btnRow->addStretch(1);
    auto *previewBtn = makeActionButton(
        card, QuickActionIcon::Copy, trText(QStringLiteral("预览审计 SQL")),
        QStringLiteral("dorisGovPreviewAuditSqlBtn"), actionButtons_);
    auto *runBtn = makeActionButton(
        card, QuickActionIcon::Run, trText(QStringLiteral("查询审计日志")),
        QStringLiteral("dorisGovRunAuditSqlBtn"), actionButtons_);
    btnRow->addWidget(previewBtn);
    btnRow->addWidget(runBtn);
    layout->addLayout(btnRow);

    auditTable_ = dorisUi::makeReadOnlyTable(
        QStringList{trText(QStringLiteral("Query ID")), trText(QStringLiteral("时间")),
                    trText(QStringLiteral("用户")), trText(QStringLiteral("数据库")),
                    trText(QStringLiteral("状态")), trText(QStringLiteral("耗时(ms)")),
                    trText(QStringLiteral("扫描字节")), trText(QStringLiteral("扫描行数")),
                    trText(QStringLiteral("返回行数")), trText(QStringLiteral("SQL 语句"))},
        QVector<int>{130, 140, 80, 86, 68, 82, 92, 86, 86, 220},
        QStringLiteral("dorisGovAuditTable"), card);
    auditTable_->setMinimumHeight(180);
    layout->addWidget(auditTable_);

    connect(previewBtn, &QPushButton::clicked, this, [this] { previewAuditLogSql(); });
    connect(runBtn, &QPushButton::clicked, this, [this] { runAuditLogQuery(); });

    return card;
}

void DorisGovernancePage::setBusy(bool busy) {
    for (int i = 0; i < int(actionButtons_.size()); ++i) {
        if (actionButtons_.at(i))
            actionButtons_.at(i)->setEnabled(!busy);
    }
}

void DorisGovernancePage::refreshThemeStyles() {
    dorisUi::refreshCardsTheme(cards_);
}

DorisWorkloadGroupSpec DorisGovernancePage::currentWorkloadGroupSpec() const {
    DorisWorkloadGroupSpec spec;
    spec.name = groupNameInput_->text().trimmed();
    spec.cpuShare = groupCpuShareSpin_->value();
    spec.memoryLimit = groupMemLimitInput_->text().trimmed();
    spec.enableMemoryOvercommit = groupOvercommitCheck_->isChecked();
    spec.maxConcurrency = groupMaxConcSpin_->value();
    spec.maxQueueSize = groupMaxQueueSpin_->value();
    spec.queueTimeoutMs = groupQueueTimeoutSpin_->value();
    spec.cpuHardLimit = groupCpuHardInput_->text().trimmed();
    spec.scanThreadNum = groupScanThreadSpin_->value();
    spec.tag = groupTagInput_->text().trimmed();
    return spec;
}

DorisWorkloadPolicySpec DorisGovernancePage::currentWorkloadPolicySpec() const {
    DorisWorkloadPolicySpec spec;
    spec.name = policyNameInput_->text().trimmed();
    spec.conditions = policyCondInput_->text().trimmed();
    spec.actions = policyActionInput_->text().trimmed();
    spec.priority = policyPrioritySpin_->value();
    spec.enabled = policyEnabledCheck_->isChecked();
    spec.workloadGroup = policyGroupInput_->text().trimmed();
    return spec;
}

DorisRowPolicySpec DorisGovernancePage::currentRowPolicySpec() const {
    DorisRowPolicySpec spec;
    spec.policyName = rowPolicyNameInput_->text().trimmed();
    spec.dbName = rowDbInput_->text().trimmed();
    spec.tableName = rowTableInput_->text().trimmed();
    spec.forRole = rowForRoleCheck_->isChecked();
    spec.principal = rowPrincipalInput_->text().trimmed();
    spec.filterType = rowFilterTypeSelect_->currentData().toString();
    spec.filterExpr = rowFilterExprInput_->text().trimmed();
    return spec;
}

DorisAuditLogQuerySpec DorisGovernancePage::currentAuditLogSpec() const {
    DorisAuditLogQuerySpec spec;
    spec.hoursBack = auditHoursSpin_->value();
    spec.minQueryTimeMs = auditMinMsSpin_->value();
    spec.userFilter = auditUserInput_->text().trimmed();
    spec.dbFilter = auditDbInput_->text().trimmed();
    spec.orderBy = auditOrderBySelect_->currentData().toString();
    spec.limit = auditLimitSpin_->value();
    return spec;
}

void DorisGovernancePage::reportError(const QString &message) {
    const QString text = translateErrorText(message);
    if (host_.setStatus)
        host_.setStatus(text, QStringLiteral("error"));
    if (host_.appendConsole)
        host_.appendConsole(text);
}

void DorisGovernancePage::previewSql(const QString &comment,
                                     const QString &sql,
                                     const QString &statusMsg) {
    if (host_.previewSql)
        host_.previewSql(comment, sql, statusMsg);
}

void DorisGovernancePage::previewCreateWorkloadGroupSql() {
    try {
        previewSql(trText(QStringLiteral("-- 创建 Doris 工作负载组")),
                   buildDorisCreateWorkloadGroupSql(currentWorkloadGroupSpec(), true),
                   trText(QStringLiteral("已生成创建工作负载组 SQL 预览")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::previewCreateWorkloadPolicySql() {
    try {
        previewSql(trText(QStringLiteral("-- 创建 Doris 工作负载调度策略")),
                   buildDorisCreateWorkloadPolicySql(currentWorkloadPolicySpec(), true),
                   trText(QStringLiteral("已生成创建调度策略 SQL 预览")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::previewCreateRowPolicySql() {
    try {
        previewSql(trText(QStringLiteral("-- 创建 Doris 行级权限策略")),
                   buildDorisCreateRowPolicySql(currentRowPolicySpec()),
                   trText(QStringLiteral("已生成创建行策略 SQL 预览")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::previewAuditLogSql() {
    try {
        previewSql(trText(QStringLiteral("-- 查询 Doris 审计日志 Top SQL")),
                   buildDorisAuditLogTopSql(currentAuditLogSpec()),
                   trText(QStringLiteral("已生成审计日志分析 SQL 预览")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::refreshWorkloadGroups() {
    if (!host_.runFetchSql)
        return;
    host_.runFetchSql(trText(QStringLiteral("刷新工作负载组")),
                      trText(QStringLiteral("-- 查询工作负载组列表")),
                      buildDorisShowWorkloadGroupsSql(), kMaxGovernanceRows,
                      [this](const QueryResult &result) { populateWorkloadGroups(result); });
}

void DorisGovernancePage::populateWorkloadGroups(const QueryResult &result) {
    groupsData_ = parseDorisWorkloadGroups(result);
    groupsTable_->setRowCount(int(groupsData_.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignCenter,                   Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(groupsData_.size()); ++r) {
        const auto &g = groupsData_.at(r);
        dorisUi::setTableRow(groupsTable_, r,
                             QStringList{g.id, g.name, g.cpuShare, g.memoryLimit,
                                         yesNoText(g.enableMemoryOvercommit), g.maxConcurrency,
                                         g.maxQueueSize, g.queueTimeoutMs, g.cpuHardLimit,
                                         g.scanThreadNum, g.tag},
                             aligns);
    }
}

void DorisGovernancePage::createWorkloadGroup() {
    if (!host_.runSqlAction)
        return;
    try {
        host_.runSqlAction(trText(QStringLiteral("创建工作负载组")),
                           buildDorisCreateWorkloadGroupSql(currentWorkloadGroupSpec(), true),
                           trText(QStringLiteral("负载组已创建")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::alterWorkloadGroup() {
    if (!host_.runSqlAction)
        return;
    try {
        host_.runSqlAction(trText(QStringLiteral("修改工作负载组")),
                           buildDorisAlterWorkloadGroupSql(currentWorkloadGroupSpec()),
                           trText(QStringLiteral("负载组已修改")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::dropWorkloadGroup() {
    if (!host_.runSqlAction)
        return;
    try {
        host_.runSqlAction(trText(QStringLiteral("删除工作负载组")),
                           buildDorisDropWorkloadGroupSql(groupNameInput_->text().trimmed(), true),
                           trText(QStringLiteral("负载组已删除")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::refreshWorkloadPolicies() {
    if (!host_.runFetchSql)
        return;
    host_.runFetchSql(trText(QStringLiteral("刷新工作负载调度策略")),
                      trText(QStringLiteral("-- 查询工作负载调度策略列表")),
                      buildDorisShowWorkloadPoliciesSql(), kMaxGovernanceRows,
                      [this](const QueryResult &result) { populateWorkloadPolicies(result); });
}

void DorisGovernancePage::populateWorkloadPolicies(const QueryResult &result) {
    policiesData_ = parseDorisWorkloadPolicies(result);
    policiesTable_->setRowCount(int(policiesData_.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter,  Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(policiesData_.size()); ++r) {
        const auto &p = policiesData_.at(r);
        dorisUi::setTableRow(policiesTable_, r,
                             QStringList{p.id, p.name, p.conditions, p.actions,
                                         QString::number(p.priority), yesNoText(p.enabled),
                                         p.version, p.workloadGroup},
                             aligns);
    }
}

void DorisGovernancePage::createWorkloadPolicy() {
    if (!host_.runSqlAction)
        return;
    try {
        host_.runSqlAction(trText(QStringLiteral("创建调度策略")),
                           buildDorisCreateWorkloadPolicySql(currentWorkloadPolicySpec(), true),
                           trText(QStringLiteral("调度策略已创建")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::dropWorkloadPolicy() {
    if (!host_.runSqlAction)
        return;
    try {
        host_.runSqlAction(trText(QStringLiteral("删除调度策略")),
                           buildDorisDropWorkloadPolicySql(policyNameInput_->text().trimmed(), true),
                           trText(QStringLiteral("调度策略已删除")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::refreshRowPolicies() {
    if (!host_.runFetchSql)
        return;
    try {
        host_.runFetchSql(trText(QStringLiteral("刷新行级权限策略")),
                          trText(QStringLiteral("-- 查询行级权限策略列表")),
                          buildDorisShowRowPoliciesSql(rowFilterPrincipalInput_->text().trimmed()),
                          kMaxGovernanceRows,
                          [this](const QueryResult &result) { populateRowPolicies(result); });
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::populateRowPolicies(const QueryResult &result) {
    rowPoliciesData_ = parseDorisRowPolicies(result);
    rowPoliciesTable_->setRowCount(int(rowPoliciesData_.size()));
    for (int r = 0; r < int(rowPoliciesData_.size()); ++r) {
        const auto &p = rowPoliciesData_.at(r);
        dorisUi::setTableRow(rowPoliciesTable_, r,
                             QStringList{p.policyName, p.dbName, p.tableName, p.type,
                                         p.filterType, p.wherePredicate, p.user,
                                         p.roleName, p.originStmt});
    }
}

void DorisGovernancePage::createRowPolicy() {
    if (!host_.runSqlAction)
        return;
    try {
        host_.runSqlAction(trText(QStringLiteral("创建行级权限策略")),
                           buildDorisCreateRowPolicySql(currentRowPolicySpec()),
                           trText(QStringLiteral("行策略已创建")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::dropRowPolicy() {
    if (!host_.runSqlAction)
        return;
    try {
        host_.runSqlAction(trText(QStringLiteral("删除行级权限策略")),
                           buildDorisDropRowPolicySql(rowPolicyNameInput_->text().trimmed(),
                                                      rowDbInput_->text().trimmed(),
                                                      rowTableInput_->text().trimmed(),
                                                      rowForRoleCheck_->isChecked(),
                                                      rowPrincipalInput_->text().trimmed()),
                           trText(QStringLiteral("行策略已删除")));
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::runAuditLogQuery() {
    if (!host_.runFetchSql)
        return;
    try {
        host_.runFetchSql(trText(QStringLiteral("查询审计日志 Top SQL")),
                          trText(QStringLiteral("-- 查询 Doris 审计日志 Top SQL")),
                          buildDorisAuditLogTopSql(currentAuditLogSpec()),
                          kMaxAuditLogRows,
                          [this](const QueryResult &result) { populateAuditLogTable(result); });
    } catch (const std::exception &ex) {
        reportError(QString::fromUtf8(ex.what()));
    }
}

void DorisGovernancePage::populateAuditLogTable(const QueryResult &result) {
    const QVector<DorisAuditLogEntry> entries = parseDorisAuditLogEntries(result);
    auditTable_->setRowCount(int(entries.size()));
    const QVector<Qt::Alignment> aligns{
        Qt::AlignLeft | Qt::AlignVCenter,  Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter,  Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter,                   Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter, Qt::AlignLeft | Qt::AlignVCenter};
    for (int r = 0; r < int(entries.size()); ++r) {
        const auto &e = entries.at(r);
        dorisUi::setTableRow(auditTable_, r,
                             QStringList{e.queryId, e.time, e.user, e.db, e.state,
                                         QString::number(e.queryTimeMs),
                                         QString::number(e.scanBytes),
                                         QString::number(e.scanRows),
                                         QString::number(e.returnRows), e.stmt},
                             aligns);
    }
}

} // namespace quesail::ui
