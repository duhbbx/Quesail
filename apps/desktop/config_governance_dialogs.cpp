// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "config_governance_dialogs.hpp"

#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>

namespace {

QFont fixedMonospaceFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase fdb;
    return fdb.systemFont(QFontDatabase::FixedFont);
#endif
}

QString formatMetadataMap(const QMap<QString, QString> &meta) {
    if (meta.isEmpty())
        return {};
    QStringList parts;
    for (auto it = meta.constBegin(); it != meta.constEnd(); ++it)
        parts << QStringLiteral("%1=%2").arg(it.key(), it.value());
    return parts.join(QStringLiteral(", "));
}

} // namespace

// ===========================================================================
// 1. ConfigRevisionDiffDialog
// ===========================================================================

ConfigRevisionDiffDialog::ConfigRevisionDiffDialog(quesail::DatabaseKind kind,
                                                   const QString &key,
                                                   const QString &group,
                                                   const QString &currentContent,
                                                   const QString &namespaceId,
                                                   RollbackCallback onRollback,
                                                   QWidget *parent)
    : quesail::ui::Dialog(parent),
      kind_(kind),
      key_(key),
      group_(group),
      currentContent_(currentContent),
      namespaceId_(namespaceId),
      onRollback_(std::move(onRollback)) {
    setObjectName(QStringLiteral("configRevisionDiffDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("版本历史与回滚")));
    resize(840, 560);
    setupUi();
    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updateActionState();
}

void ConfigRevisionDiffDialog::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setSpacing(8);

    const QString targetDisplay = group_.isEmpty()
        ? key_
        : QStringLiteral("%1 / %2").arg(group_, key_);
    headerLabel_ = new QLabel(targetDisplay, this);
    headerLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(headerLabel_, 0, true);
    root->addWidget(headerLabel_);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    historyTable_ = new QTableWidget(splitter);
    historyTable_->setObjectName(QStringLiteral("revisionHistoryTable"));
    historyTable_->setColumnCount(4);
    historyTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("版本")),
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("作者")),
        quesail::trText(QStringLiteral("摘要")),
    });
    historyTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    historyTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    historyTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    historyTable_->setAlternatingRowColors(true);
    historyTable_->verticalHeader()->setVisible(false);
    historyTable_->verticalHeader()->setDefaultSectionSize(24);
    historyTable_->horizontalHeader()->setStretchLastSection(true);
    historyTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    historyTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    historyTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    splitter->addWidget(historyTable_);

    auto *rightHost = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(rightHost);
    rightLayout->setContentsMargins(6, 0, 0, 0);
    rightLayout->setSpacing(4);

    diffSummaryLabel_ = new QLabel(quesail::trText(QStringLiteral("选择左侧历史版本对比差异")), rightHost);
    diffSummaryLabel_->setObjectName(QStringLiteral("revisionDiffSummary"));
    diffSummaryLabel_->setProperty("muted", true);
    rightLayout->addWidget(diffSummaryLabel_);

    diffView_ = new QPlainTextEdit(rightHost);
    diffView_->setObjectName(QStringLiteral("revisionDiffView"));
    diffView_->setReadOnly(true);
    diffView_->setLineWrapMode(QPlainTextEdit::NoWrap);
    diffView_->setFont(fixedMonospaceFont());
    rightLayout->addWidget(diffView_, 1);
    splitter->addWidget(rightHost);

    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    root->addWidget(splitter, 1);

    auto *actions = new QHBoxLayout;
    rollbackBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("一键回滚此版本")), this);
    rollbackBtn_->setObjectName(QStringLiteral("revisionRollbackBtn"));
    rollbackBtn_->setProperty("primary", true);
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    actions->addWidget(rollbackBtn_);
    actions->addStretch();
    actions->addWidget(closeBtn_);
    root->addLayout(actions);

    connect(historyTable_, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int) {
                selectedRow_ = row;
                renderDiff(row);
                updateActionState();
            });
    connect(rollbackBtn_, &QPushButton::clicked, this, &ConfigRevisionDiffDialog::triggerRollback);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);
}

void ConfigRevisionDiffDialog::setRevisions(const QVector<quesail::ConfigRevisionEntry> &revisions) {
    revisions_ = revisions;
    selectedRow_ = -1;
    if (!historyTable_)
        return;
    historyTable_->setRowCount(0);
    for (int i = 0; i < int(revisions_.size()); ++i) {
        const auto &rev = revisions_.at(i);
        historyTable_->insertRow(i);
        historyTable_->setItem(i, 0, new QTableWidgetItem(rev.versionId));
        historyTable_->setItem(i, 1, new QTableWidgetItem(rev.timestamp));
        historyTable_->setItem(i, 2, new QTableWidgetItem(rev.author));
        historyTable_->setItem(i, 3, new QTableWidgetItem(rev.summary));
    }
    if (!revisions_.isEmpty())
        selectRevisionRow(0);
    else {
        diffView_->clear();
        diffSummaryLabel_->setText(quesail::trText(QStringLiteral("暂无历史版本记录")));
    }
    updateActionState();
}

void ConfigRevisionDiffDialog::setReadOnly(bool readOnly) {
    readOnly_ = readOnly;
    updateActionState();
}

void ConfigRevisionDiffDialog::selectRevisionRow(int row) {
    if (!historyTable_ || row < 0 || row >= int(revisions_.size()))
        return;
    historyTable_->selectRow(row);
    selectedRow_ = row;
    renderDiff(row);
    updateActionState();
}

quesail::ConfigRevisionEntry ConfigRevisionDiffDialog::selectedRevision() const {
    if (selectedRow_ < 0 || selectedRow_ >= int(revisions_.size()))
        return {};
    return revisions_.at(selectedRow_);
}

QString ConfigRevisionDiffDialog::currentDiffText() const {
    return diffView_ ? diffView_->toPlainText() : QString{};
}

void ConfigRevisionDiffDialog::renderDiff(int row) {
    if (!diffView_ || !diffSummaryLabel_)
        return;
    if (row < 0 || row >= int(revisions_.size())) {
        diffView_->clear();
        diffSummaryLabel_->setText(quesail::trText(QStringLiteral("选择左侧历史版本对比差异")));
        return;
    }
    const auto &rev = revisions_.at(row);
    const auto lines = quesail::computeConfigLineDiff(currentContent_, rev.content);
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;

    QColor addedBg(c.success);
    addedBg.setAlpha(spec.isDark ? 55 : 35);
    QColor removedBg(c.danger);
    removedBg.setAlpha(spec.isDark ? 55 : 35);

    QTextCharFormat equalFmt;
    equalFmt.setForeground(QColor(c.textMuted));
    QTextCharFormat addedFmt;
    addedFmt.setForeground(QColor(c.success));
    addedFmt.setBackground(addedBg);
    QTextCharFormat removedFmt;
    removedFmt.setForeground(QColor(c.danger));
    removedFmt.setBackground(removedBg);
    QTextCharFormat headerFmt;
    headerFmt.setForeground(QColor(c.textSecondary));

    int added = 0;
    int removed = 0;
    diffView_->clear();
    QTextCursor cursor(diffView_->document());
    cursor.insertText(quesail::trText(QStringLiteral("--- 当前版本\n+++ 目标版本 %1")).arg(rev.versionId),
                      headerFmt);
    for (int i = 0; i < int(lines.size()); ++i) {
        cursor.insertBlock();
        const auto &line = lines.at(i);
        if (line.kind == quesail::ConfigDiffLine::Kind::Added) {
            ++added;
            cursor.insertText(QStringLiteral("+ ") + line.text, addedFmt);
        } else if (line.kind == quesail::ConfigDiffLine::Kind::Removed) {
            ++removed;
            cursor.insertText(QStringLiteral("- ") + line.text, removedFmt);
        } else {
            cursor.insertText(QStringLiteral("  ") + line.text, equalFmt);
        }
    }
    diffSummaryLabel_->setText((added == 0 && removed == 0)
        ? quesail::trText(QStringLiteral("与当前版本内容一致"))
        : quesail::trText(QStringLiteral("回滚将新增 %1 行，移除 %2 行")).arg(added).arg(removed));
}

void ConfigRevisionDiffDialog::triggerRollback() {
    if (readOnly_ || selectedRow_ < 0 || selectedRow_ >= int(revisions_.size()))
        return;
    const auto rev = revisions_.at(selectedRow_);
    const auto answer = quesail::ui::MessageDialog::question(
        this,
        quesail::trText(QStringLiteral("确认回滚")),
        quesail::trText(QStringLiteral("确定将配置“%1”回滚到版本 %2 吗？")).arg(key_, rev.versionId),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return;

    const QString cmd = quesail::buildRollbackCommand(kind_, key_, group_, rev, namespaceId_);
    emit rollbackRequested(cmd);
    if (onRollback_)
        onRollback_(cmd, rev);
}

void ConfigRevisionDiffDialog::updateActionState() {
    if (rollbackBtn_)
        rollbackBtn_->setEnabled(!readOnly_ && selectedRow_ >= 0 && selectedRow_ < int(revisions_.size()));
}

void ConfigRevisionDiffDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    if (selectedRow_ >= 0 && selectedRow_ < int(revisions_.size()))
        renderDiff(selectedRow_);
}

// ===========================================================================
// 2. ServiceGovernanceDialog
// ===========================================================================

ServiceGovernanceDialog::ServiceGovernanceDialog(quesail::DatabaseKind kind,
                                                 const QString &group,
                                                 const QString &namespaceId,
                                                 ApplyCallback onApply,
                                                 QWidget *parent)
    : quesail::ui::Dialog(parent),
      kind_(kind),
      group_(group),
      namespaceId_(namespaceId),
      onApply_(std::move(onApply)) {
    setObjectName(QStringLiteral("serviceGovernanceDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("服务实例治理")));
    resize(880, 560);
    setupUi();
    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void ServiceGovernanceDialog::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setSpacing(8);

    auto *topRow = new QHBoxLayout;
    searchInput_ = new quesail::ui::TextInput(this);
    searchInput_->setObjectName(QStringLiteral("serviceSearchInput"));
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("按服务名、实例 ID 或地址筛选")));
    topRow->addWidget(searchInput_, 1);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("serviceStatusLabel"));
    statusLabel_->setProperty("muted", true);
    topRow->addWidget(statusLabel_);
    root->addLayout(topRow);

    instanceTable_ = new QTableWidget(this);
    instanceTable_->setObjectName(QStringLiteral("serviceInstanceTable"));
    instanceTable_->setColumnCount(6);
    instanceTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("实例 ID")),
        quesail::trText(QStringLiteral("地址")),
        quesail::trText(QStringLiteral("权重")),
        quesail::trText(QStringLiteral("健康状态")),
        quesail::trText(QStringLiteral("启用")),
        quesail::trText(QStringLiteral("元数据")),
    });
    instanceTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    instanceTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    instanceTable_->setAlternatingRowColors(true);
    instanceTable_->verticalHeader()->setVisible(false);
    instanceTable_->verticalHeader()->setDefaultSectionSize(28);
    instanceTable_->horizontalHeader()->setStretchLastSection(true);
    instanceTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    instanceTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    instanceTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    instanceTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    instanceTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    instanceTable_->setColumnWidth(0, 180);
    root->addWidget(instanceTable_, 1);

    auto *previewLabel = new QLabel(quesail::trText(QStringLiteral("待执行治理命令预览")), this);
    previewLabel->setProperty("muted", true);
    root->addWidget(previewLabel);

    previewView_ = new QPlainTextEdit(this);
    previewView_->setObjectName(QStringLiteral("serviceCommandPreview"));
    previewView_->setReadOnly(true);
    previewView_->setMaximumHeight(110);
    previewView_->setFont(fixedMonospaceFont());
    root->addWidget(previewView_);

    auto *actions = new QHBoxLayout;
    applyBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("应用权重/上下线")), this);
    applyBtn_->setObjectName(QStringLiteral("serviceApplyBtn"));
    applyBtn_->setProperty("primary", true);
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    actions->addWidget(applyBtn_);
    actions->addStretch();
    actions->addWidget(closeBtn_);
    root->addLayout(actions);

    connect(searchInput_, &QLineEdit::textChanged, this, &ServiceGovernanceDialog::applyFilter);
    connect(applyBtn_, &QPushButton::clicked, this, &ServiceGovernanceDialog::applyChanges);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);
}

void ServiceGovernanceDialog::setInstances(const QVector<quesail::ServiceInstanceEntry> &instances) {
    originalInstances_.clear();
    const int cap = qMin(int(instances.size()), kMaxServiceInstances);
    originalInstances_.reserve(cap);
    for (int i = 0; i < cap; ++i)
        originalInstances_.push_back(instances.at(i));
    editedInstances_ = originalInstances_;
    rebuildTable();
    updatePreview();
}

void ServiceGovernanceDialog::setReadOnly(bool readOnly) {
    readOnly_ = readOnly;
    rebuildTable();
    if (applyBtn_)
        applyBtn_->setEnabled(!readOnly_ && !buildPendingCommands().isEmpty());
}

void ServiceGovernanceDialog::applyFilter(const QString &filterText) {
    filterText_ = filterText.trimmed();
    if (!instanceTable_)
        return;
    int visible = 0;
    for (int row = 0; row < instanceTable_->rowCount(); ++row) {
        const int idx = instanceTable_->item(row, 0)
            ? instanceTable_->item(row, 0)->data(Qt::UserRole).toInt()
            : -1;
        bool match = true;
        if (!filterText_.isEmpty() && idx >= 0 && idx < int(editedInstances_.size())) {
            const auto &inst = editedInstances_.at(idx);
            match = inst.id.contains(filterText_, Qt::CaseInsensitive) ||
                    inst.service.contains(filterText_, Qt::CaseInsensitive) ||
                    inst.host.contains(filterText_, Qt::CaseInsensitive) ||
                    QString::number(inst.port).contains(filterText_);
        }
        instanceTable_->setRowHidden(row, !match);
        if (match)
            ++visible;
    }
    if (statusLabel_) {
        statusLabel_->setText(quesail::trText(QStringLiteral("显示 %1 / %2 个实例"))
                                  .arg(visible)
                                  .arg(int(editedInstances_.size())));
    }
}

int ServiceGovernanceDialog::visibleRowCount() const {
    if (!instanceTable_)
        return 0;
    int count = 0;
    for (int r = 0; r < instanceTable_->rowCount(); ++r) {
        if (!instanceTable_->isRowHidden(r))
            ++count;
    }
    return count;
}

void ServiceGovernanceDialog::rebuildTable() {
    if (!instanceTable_)
        return;
    instanceTable_->setRowCount(0);
    for (int i = 0; i < int(editedInstances_.size()); ++i) {
        const auto &inst = editedInstances_.at(i);
        instanceTable_->insertRow(i);

        auto *idItem = new QTableWidgetItem(inst.id);
        idItem->setData(Qt::UserRole, i);
        instanceTable_->setItem(i, 0, idItem);

        const QString addr = inst.port > 0
            ? QStringLiteral("%1:%2").arg(inst.host).arg(inst.port)
            : inst.host;
        instanceTable_->setItem(i, 1, new QTableWidgetItem(addr));

        auto *weightSpin = new quesail::ui::DecimalInput(instanceTable_);
        weightSpin->setRange(0.0, 100.0);
        weightSpin->setDecimals(2);
        weightSpin->setSingleStep(0.5);
        weightSpin->setValue(inst.weight);
        weightSpin->setEnabled(!readOnly_);
        connect(weightSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
                [this, i](double val) {
                    if (i >= 0 && i < int(editedInstances_.size())) {
                        editedInstances_[i].weight = val;
                        updatePreview();
                    }
                });
        instanceTable_->setCellWidget(i, 2, weightSpin);

        auto *badgeHost = new QWidget(instanceTable_);
        auto *badgeLayout = new QHBoxLayout(badgeHost);
        badgeLayout->setContentsMargins(6, 2, 6, 2);
        badgeLayout->setAlignment(Qt::AlignCenter);
        auto *badge = new QLabel(
            inst.healthy ? quesail::trText(QStringLiteral("健康"))
                         : quesail::trText(QStringLiteral("异常")),
            badgeHost);
        badge->setObjectName(QStringLiteral("serviceHealthBadge"));
        badgeLayout->addWidget(badge);
        instanceTable_->setCellWidget(i, 3, badgeHost);

        auto *enableHost = new QWidget(instanceTable_);
        auto *enableLayout = new QHBoxLayout(enableHost);
        enableLayout->setContentsMargins(0, 0, 0, 0);
        enableLayout->setAlignment(Qt::AlignCenter);
        auto *enableCheck = new quesail::ui::CheckBox(enableHost);
        enableCheck->setChecked(inst.enabled);
        enableCheck->setEnabled(!readOnly_);
        connect(enableCheck, &QCheckBox::toggled, this, [this, i](bool checked) {
            if (i >= 0 && i < int(editedInstances_.size())) {
                editedInstances_[i].enabled = checked;
                updatePreview();
            }
        });
        enableLayout->addWidget(enableCheck);
        instanceTable_->setCellWidget(i, 4, enableHost);

        instanceTable_->setItem(i, 5, new QTableWidgetItem(formatMetadataMap(inst.metadata)));
    }
    refreshHealthyBadges();
    applyFilter(filterText_);
}

void ServiceGovernanceDialog::refreshHealthyBadges() {
    if (!instanceTable_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < qMin(instanceTable_->rowCount(), int(editedInstances_.size())); ++i) {
        QWidget *host = instanceTable_->cellWidget(i, 3);
        if (!host)
            continue;
        auto *badge = host->findChild<QLabel *>(QStringLiteral("serviceHealthBadge"));
        if (!badge)
            continue;
        const bool ok = editedInstances_.at(i).healthy;
        const QString &fg = ok ? c.success : c.danger;
        badge->setStyleSheet(
            QStringLiteral("QLabel { color:%1; background:%2; border:1px solid %1; "
                           "border-radius:8px; padding:1px 8px; }")
                .arg(fg, c.bgSubtle));
    }
}

QStringList ServiceGovernanceDialog::buildPendingCommands() const {
    QStringList cmds;
    const int n = qMin(int(originalInstances_.size()), int(editedInstances_.size()));
    for (int i = 0; i < n; ++i) {
        const auto &orig = originalInstances_.at(i);
        const auto &cur = editedInstances_.at(i);
        const bool weightChanged = std::fabs(orig.weight - cur.weight) > 1e-6;
        const bool enabledChanged = orig.enabled != cur.enabled;
        if (weightChanged || enabledChanged) {
            cmds << quesail::buildServiceInstanceUpdateCommand(kind_, cur, group_, namespaceId_);
        }
    }
    return cmds;
}

void ServiceGovernanceDialog::updatePreview() {
    const QStringList cmds = buildPendingCommands();
    if (previewView_) {
        previewView_->setPlainText(
            cmds.isEmpty() ? quesail::trText(QStringLiteral("尚未修改任何实例权重或上下线状态"))
                           : cmds.join(QLatin1Char('\n')));
    }
    if (applyBtn_)
        applyBtn_->setEnabled(!readOnly_ && !cmds.isEmpty());
}

void ServiceGovernanceDialog::applyChanges() {
    if (readOnly_)
        return;
    const QStringList cmds = buildPendingCommands();
    if (cmds.isEmpty())
        return;
    emit applyCommandsRequested(cmds);
    if (onApply_)
        onApply_(cmds);
    originalInstances_ = editedInstances_;
    updatePreview();
}

void ServiceGovernanceDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    refreshHealthyBadges();
}

// ===========================================================================
// 3. EtcdLeaseSnapshotDialog
// ===========================================================================

EtcdLeaseSnapshotDialog::EtcdLeaseSnapshotDialog(const QString &endpoints,
                                                 CommandCallback onExecuteCommand,
                                                 QWidget *parent)
    : quesail::ui::Dialog(parent),
      endpoints_(endpoints),
      onExecuteCommand_(std::move(onExecuteCommand)) {
    setObjectName(QStringLiteral("etcdLeaseSnapshotDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("etcd 租约与快照")));
    resize(780, 540);
    setupUi();
    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updateSnapshotPreview();
    updateButtons();
}

EtcdLeaseSnapshotDialog::~EtcdLeaseSnapshotDialog() {
    if (tickTimer_)
        tickTimer_->stop();
}

void EtcdLeaseSnapshotDialog::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setSpacing(8);

    auto *grantRow = new QHBoxLayout;
    grantRow->addWidget(new QLabel(quesail::trText(QStringLiteral("新租约 TTL")), this));
    grantTtlSpin_ = new quesail::ui::NumberInput(this);
    grantTtlSpin_->setObjectName(QStringLiteral("etcdGrantTtlSpin"));
    grantTtlSpin_->setRange(1, 86400 * 30);
    grantTtlSpin_->setValue(60);
    grantTtlSpin_->setSuffix(QStringLiteral("s"));
    grantRow->addWidget(grantTtlSpin_);

    grantBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("创建租约")), this);
    grantBtn_->setObjectName(QStringLiteral("etcdGrantLeaseBtn"));
    revokeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("吊销选中租约")), this);
    revokeBtn_->setObjectName(QStringLiteral("etcdRevokeLeaseBtn"));
    grantRow->addWidget(grantBtn_);
    grantRow->addWidget(revokeBtn_);
    grantRow->addStretch();
    root->addLayout(grantRow);

    leaseTable_ = new QTableWidget(this);
    leaseTable_->setObjectName(QStringLiteral("etcdLeaseTable"));
    leaseTable_->setColumnCount(4);
    leaseTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("租约 ID")),
        quesail::trText(QStringLiteral("剩余 TTL")),
        quesail::trText(QStringLiteral("初始 TTL")),
        quesail::trText(QStringLiteral("绑定键")),
    });
    leaseTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    leaseTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    leaseTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    leaseTable_->setAlternatingRowColors(true);
    leaseTable_->verticalHeader()->setVisible(false);
    leaseTable_->verticalHeader()->setDefaultSectionSize(24);
    leaseTable_->horizontalHeader()->setStretchLastSection(true);
    leaseTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    leaseTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    leaseTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    root->addWidget(leaseTable_, 1);

    auto *snapRow = new QHBoxLayout;
    snapRow->addWidget(new QLabel(quesail::trText(QStringLiteral("快照路径")), this));
    snapshotPathInput_ = new quesail::ui::TextInput(this);
    snapshotPathInput_->setObjectName(QStringLiteral("etcdSnapshotPathInput"));
    snapshotPathInput_->setText(QStringLiteral("etcd-snapshot.db"));
    snapRow->addWidget(snapshotPathInput_, 1);
    copySnapshotBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制命令")), this);
    snapRow->addWidget(copySnapshotBtn_);
    root->addLayout(snapRow);

    commandPreview_ = new QPlainTextEdit(this);
    commandPreview_->setObjectName(QStringLiteral("etcdCommandPreview"));
    commandPreview_->setReadOnly(true);
    commandPreview_->setMaximumHeight(96);
    commandPreview_->setFont(fixedMonospaceFont());
    root->addWidget(commandPreview_);

    auto *actions = new QHBoxLayout;
    actions->addStretch();
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    actions->addWidget(closeBtn_);
    root->addLayout(actions);

    tickTimer_ = new QTimer(this);
    tickTimer_->setInterval(1000);
    connect(tickTimer_, &QTimer::timeout, this, &EtcdLeaseSnapshotDialog::tickCountdowns);
    tickTimer_->start();

    connect(leaseTable_, &QTableWidget::itemSelectionChanged, this, &EtcdLeaseSnapshotDialog::updateButtons);
    connect(grantBtn_, &QPushButton::clicked, this, &EtcdLeaseSnapshotDialog::executeGrant);
    connect(revokeBtn_, &QPushButton::clicked, this, &EtcdLeaseSnapshotDialog::executeRevoke);
    connect(snapshotPathInput_, &QLineEdit::textChanged, this, &EtcdLeaseSnapshotDialog::updateSnapshotPreview);
    connect(copySnapshotBtn_, &QPushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(snapshotCommandPreview());
    });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);
}

void EtcdLeaseSnapshotDialog::setLeases(const QVector<quesail::EtcdLeaseInfo> &leases) {
    leases_ = leases;
    rebuildLeaseRows();
    updateButtons();
}

void EtcdLeaseSnapshotDialog::setReadOnly(bool readOnly) {
    readOnly_ = readOnly;
    updateButtons();
}

void EtcdLeaseSnapshotDialog::rebuildLeaseRows() {
    if (!leaseTable_)
        return;
    leaseTable_->setRowCount(0);
    for (int i = 0; i < int(leases_.size()); ++i) {
        const auto &lease = leases_.at(i);
        leaseTable_->insertRow(i);
        leaseTable_->setItem(i, 0, new QTableWidgetItem(lease.leaseId));
        leaseTable_->setItem(i, 1, new QTableWidgetItem(quesail::formatTtlCountdown(lease.ttlSeconds)));
        leaseTable_->setItem(i, 2, new QTableWidgetItem(quesail::formatTtlCountdown(lease.grantedTtlSeconds)));
        leaseTable_->setItem(i, 3, new QTableWidgetItem(lease.attachedKeys.join(QStringLiteral(", "))));
    }
    updateCountdownCells();
}

void EtcdLeaseSnapshotDialog::tickCountdowns() {
    for (int i = 0; i < int(leases_.size()); ++i) {
        if (leases_[i].ttlSeconds > 0)
            --leases_[i].ttlSeconds;
    }
    updateCountdownCells();
}

void EtcdLeaseSnapshotDialog::updateCountdownCells() {
    if (!leaseTable_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < qMin(leaseTable_->rowCount(), int(leases_.size())); ++i) {
        auto *item = leaseTable_->item(i, 1);
        if (!item)
            continue;
        const qint64 ttl = leases_.at(i).ttlSeconds;
        item->setText(quesail::formatTtlCountdown(ttl));
        if (ttl == 0)
            item->setForeground(QColor(c.danger));
        else if (ttl > 0 && ttl <= 15)
            item->setForeground(QColor(c.warning));
        else
            item->setForeground(QColor(c.success));
    }
}

QString EtcdLeaseSnapshotDialog::snapshotCommandPreview() const {
    return quesail::buildEtcdSnapshotCommand(
        snapshotPathInput_ ? snapshotPathInput_->text() : QString{}, endpoints_);
}

QString EtcdLeaseSnapshotDialog::lastLeaseCommandPreview() const {
    return commandPreview_ ? commandPreview_->toPlainText() : QString{};
}

void EtcdLeaseSnapshotDialog::updateSnapshotPreview() {
    if (commandPreview_)
        commandPreview_->setPlainText(snapshotCommandPreview());
}

void EtcdLeaseSnapshotDialog::executeGrant() {
    if (readOnly_ || !grantTtlSpin_)
        return;
    const QString cmd = quesail::buildEtcdLeaseCommand(
        QStringLiteral("grant"), {}, grantTtlSpin_->value());
    if (commandPreview_)
        commandPreview_->setPlainText(cmd + QLatin1Char('\n') + snapshotCommandPreview());
    emit leaseCommandRequested(cmd);
    if (onExecuteCommand_)
        onExecuteCommand_(cmd);
}

void EtcdLeaseSnapshotDialog::executeRevoke() {
    if (readOnly_ || !leaseTable_)
        return;
    const int row = leaseTable_->currentRow();
    if (row < 0 || row >= int(leases_.size()))
        return;
    const QString leaseId = leases_.at(row).leaseId;
    const QString cmd = quesail::buildEtcdLeaseCommand(QStringLiteral("revoke"), leaseId);
    if (commandPreview_)
        commandPreview_->setPlainText(cmd + QLatin1Char('\n') + snapshotCommandPreview());
    emit leaseCommandRequested(cmd);
    if (onExecuteCommand_)
        onExecuteCommand_(cmd);
}

void EtcdLeaseSnapshotDialog::updateButtons() {
    if (grantBtn_)
        grantBtn_->setEnabled(!readOnly_);
    if (revokeBtn_) {
        const bool hasSel = leaseTable_ && leaseTable_->currentRow() >= 0 &&
                            leaseTable_->currentRow() < int(leases_.size());
        revokeBtn_->setEnabled(!readOnly_ && hasSel);
    }
}

void EtcdLeaseSnapshotDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    updateCountdownCells();
}

// ===========================================================================
// 4. ZkAclNodeDialog
// ===========================================================================

ZkAclNodeDialog::ZkAclNodeDialog(const QString &path,
                                 ApplyCallback onApply,
                                 QWidget *parent)
    : quesail::ui::Dialog(parent),
      path_(path.isEmpty() ? QStringLiteral("/") : path),
      onApply_(std::move(onApply)) {
    setObjectName(QStringLiteral("zkAclNodeDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("ZooKeeper 节点属性与 ACL")));
    resize(780, 540);
    meta_.path = path_;
    setupUi();
    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updateCommandPreview();
    updateButtons();
}

void ZkAclNodeDialog::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setSpacing(8);

    auto *metaRow = new QHBoxLayout;
    pathLabel_ = new QLabel(path_, this);
    pathLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(pathLabel_, 0, true);
    metaRow->addWidget(pathLabel_, 1);

    ephemeralBadge_ = new QLabel(this);
    ephemeralBadge_->setObjectName(QStringLiteral("zkEphemeralBadge"));
    sequentialBadge_ = new QLabel(this);
    sequentialBadge_->setObjectName(QStringLiteral("zkSequentialBadge"));
    versionLabel_ = new QLabel(this);
    versionLabel_->setProperty("muted", true);
    versionLabel_->setProperty("i18nSkip", true);
    metaRow->addWidget(ephemeralBadge_);
    metaRow->addWidget(sequentialBadge_);
    metaRow->addWidget(versionLabel_);
    root->addLayout(metaRow);

    auto *aclTools = new QHBoxLayout;
    addAclBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("新增 ACL")), this);
    addAclBtn_->setObjectName(QStringLiteral("zkAddAclBtn"));
    removeAclBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("移除选中")), this);
    removeAclBtn_->setObjectName(QStringLiteral("zkRemoveAclBtn"));
    aclTools->addWidget(addAclBtn_);
    aclTools->addWidget(removeAclBtn_);
    aclTools->addStretch();
    root->addLayout(aclTools);

    aclTable_ = new QTableWidget(this);
    aclTable_->setObjectName(QStringLiteral("zkAclTable"));
    aclTable_->setColumnCount(7);
    aclTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("Scheme")),
        quesail::trText(QStringLiteral("ID")),
        QStringLiteral("c"),
        QStringLiteral("d"),
        QStringLiteral("r"),
        QStringLiteral("w"),
        QStringLiteral("a"),
    });
    aclTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    aclTable_->verticalHeader()->setVisible(false);
    aclTable_->verticalHeader()->setDefaultSectionSize(26);
    aclTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    aclTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    for (int col = 2; col < 7; ++col)
        aclTable_->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    aclTable_->setColumnWidth(0, 110);
    root->addWidget(aclTable_, 1);

    previewView_ = new QPlainTextEdit(this);
    previewView_->setObjectName(QStringLiteral("zkAclCommandPreview"));
    previewView_->setReadOnly(true);
    previewView_->setMaximumHeight(92);
    previewView_->setFont(fixedMonospaceFont());
    root->addWidget(previewView_);

    auto *actions = new QHBoxLayout;
    applyBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("应用 ACL")), this);
    applyBtn_->setObjectName(QStringLiteral("zkApplyAclBtn"));
    applyBtn_->setProperty("primary", true);
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    actions->addWidget(applyBtn_);
    actions->addStretch();
    actions->addWidget(closeBtn_);
    root->addLayout(actions);

    connect(aclTable_, &QTableWidget::cellChanged, this, [this] { updateCommandPreview(); });
    connect(aclTable_, &QTableWidget::itemSelectionChanged, this, &ZkAclNodeDialog::updateButtons);
    connect(addAclBtn_, &QPushButton::clicked, this, [this] {
        quesail::ConfigZkAclEntry entry;
        entry.scheme = QStringLiteral("world");
        entry.id = QStringLiteral("anyone");
        entry.perms = quesail::kZkPermRead;
        addAclRow(entry);
        updateCommandPreview();
        updateButtons();
    });
    connect(removeAclBtn_, &QPushButton::clicked, this, &ZkAclNodeDialog::removeSelectedAclRow);
    connect(applyBtn_, &QPushButton::clicked, this, &ZkAclNodeDialog::applyAcl);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);
}

void ZkAclNodeDialog::setNodeMeta(const quesail::ZkNodeMeta &meta) {
    meta_ = meta;
    if (!meta_.path.isEmpty())
        path_ = meta_.path;
    if (pathLabel_)
        pathLabel_->setText(path_);
    refreshMetaBadges();
    rebuildAclRows();
    updateCommandPreview();
    updateButtons();
}

void ZkAclNodeDialog::setReadOnly(bool readOnly) {
    readOnly_ = readOnly;
    rebuildAclRows();
    updateButtons();
}

void ZkAclNodeDialog::refreshMetaBadges() {
    const auto &c = quesail::activeThemeSpec().colors;
    if (ephemeralBadge_) {
        ephemeralBadge_->setText(meta_.ephemeral
            ? quesail::trText(QStringLiteral("临时节点"))
            : quesail::trText(QStringLiteral("持久节点")));
        const QString &fg = meta_.ephemeral ? c.warning : c.success;
        ephemeralBadge_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; background:%2; border:1px solid %1; "
                           "border-radius:8px; padding:1px 8px; }")
                .arg(fg, c.bgSubtle));
    }
    if (sequentialBadge_) {
        sequentialBadge_->setText(meta_.sequential
            ? quesail::trText(QStringLiteral("顺序节点"))
            : quesail::trText(QStringLiteral("非顺序")));
        const QString &fg = meta_.sequential ? c.accent : c.textMuted;
        sequentialBadge_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; background:%2; border:1px solid %1; "
                           "border-radius:8px; padding:1px 8px; }")
                .arg(fg, c.bgSubtle));
    }
    if (versionLabel_) {
        versionLabel_->setText(
            QStringLiteral("v=%1  cv=%2  av=%3")
                .arg(meta_.version).arg(meta_.cversion).arg(meta_.aversion));
    }
}

void ZkAclNodeDialog::rebuildAclRows() {
    if (!aclTable_)
        return;
    aclTable_->setRowCount(0);
    for (int i = 0; i < int(meta_.aclList.size()); ++i)
        addAclRow(meta_.aclList.at(i));
}

void ZkAclNodeDialog::addAclRow(const quesail::ConfigZkAclEntry &entry) {
    if (!aclTable_)
        return;
    const int row = aclTable_->rowCount();
    aclTable_->insertRow(row);
    auto *schemeItem = new QTableWidgetItem(entry.scheme);
    auto *idItem = new QTableWidgetItem(entry.id);
    if (readOnly_) {
        schemeItem->setFlags(schemeItem->flags() & ~Qt::ItemIsEditable);
        idItem->setFlags(idItem->flags() & ~Qt::ItemIsEditable);
    }
    aclTable_->setItem(row, 0, schemeItem);
    aclTable_->setItem(row, 1, idItem);

    const int permFlags[5] = {
        quesail::kZkPermCreate,
        quesail::kZkPermDelete,
        quesail::kZkPermRead,
        quesail::kZkPermWrite,
        quesail::kZkPermAdmin,
    };
    for (int p = 0; p < 5; ++p) {
        auto *host = new QWidget(aclTable_);
        auto *lay = new QHBoxLayout(host);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setAlignment(Qt::AlignCenter);
        auto *cb = new quesail::ui::CheckBox(host);
        cb->setChecked((entry.perms & permFlags[p]) != 0);
        cb->setEnabled(!readOnly_);
        connect(cb, &QCheckBox::toggled, this, [this] { updateCommandPreview(); });
        lay->addWidget(cb);
        aclTable_->setCellWidget(row, 2 + p, host);
    }
}

void ZkAclNodeDialog::removeSelectedAclRow() {
    if (readOnly_ || !aclTable_)
        return;
    const int row = aclTable_->currentRow();
    if (row >= 0 && row < aclTable_->rowCount())
        aclTable_->removeRow(row);
    updateCommandPreview();
    updateButtons();
}

QVector<quesail::ConfigZkAclEntry> ZkAclNodeDialog::currentAclEntries() const {
    QVector<quesail::ConfigZkAclEntry> out;
    if (!aclTable_)
        return out;
    const int permFlags[5] = {
        quesail::kZkPermCreate,
        quesail::kZkPermDelete,
        quesail::kZkPermRead,
        quesail::kZkPermWrite,
        quesail::kZkPermAdmin,
    };
    for (int r = 0; r < aclTable_->rowCount(); ++r) {
        quesail::ConfigZkAclEntry entry;
        if (auto *sItem = aclTable_->item(r, 0))
            entry.scheme = sItem->text().trimmed();
        if (auto *iItem = aclTable_->item(r, 1))
            entry.id = iItem->text().trimmed();
        int perms = 0;
        for (int p = 0; p < 5; ++p) {
            if (QWidget *host = aclTable_->cellWidget(r, 2 + p)) {
                if (auto *cb = host->findChild<QCheckBox *>()) {
                    if (cb->isChecked())
                        perms |= permFlags[p];
                }
            }
        }
        entry.perms = perms;
        if (!entry.scheme.isEmpty())
            out.push_back(entry);
    }
    return out;
}

QString ZkAclNodeDialog::commandPreview() const {
    return quesail::buildZkSetAclCommand(path_, currentAclEntries(), meta_.aversion);
}

void ZkAclNodeDialog::updateCommandPreview() {
    if (previewView_)
        previewView_->setPlainText(commandPreview());
}

void ZkAclNodeDialog::applyAcl() {
    if (readOnly_)
        return;
    const QString cmd = commandPreview();
    emit applyAclRequested(cmd);
    if (onApply_)
        onApply_(cmd);
}

void ZkAclNodeDialog::updateButtons() {
    if (addAclBtn_)
        addAclBtn_->setEnabled(!readOnly_);
    if (removeAclBtn_)
        removeAclBtn_->setEnabled(!readOnly_ && aclTable_ && aclTable_->currentRow() >= 0);
    if (applyBtn_)
        applyBtn_->setEnabled(!readOnly_);
}

void ZkAclNodeDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    refreshMetaBadges();
}
