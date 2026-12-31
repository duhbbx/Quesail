// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "change_plan_audit_dialog.hpp"

#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quick_action_icons.hpp"
#include "theme_style.hpp"

#include <QDateTime>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSplitter>
#include <QStyle>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace quesail::ui {

QString ChangePlanAuditDialog::outcomeLabel(quesail::ChangePlanAuditOutcome outcome) {
    switch (outcome) {
    case quesail::ChangePlanAuditOutcome::ApprovedAndExecuted:
        return quesail::trText(QStringLiteral("已执行"));
    case quesail::ChangePlanAuditOutcome::ExecutionFailed:
        return quesail::trText(QStringLiteral("执行失败"));
    case quesail::ChangePlanAuditOutcome::RolledBack:
        return quesail::trText(QStringLiteral("回滚"));
    case quesail::ChangePlanAuditOutcome::Rejected:
        return quesail::trText(QStringLiteral("已拒绝"));
    case quesail::ChangePlanAuditOutcome::Blocked:
        return quesail::trText(QStringLiteral("禁止执行"));
    }
    return quesail::trText(QStringLiteral("禁止执行"));
}

ChangePlanAuditDialog::ChangePlanAuditDialog(const QString &dataDirectory,
                                             const QString &profileFilter,
                                             QWidget *parent)
    : Dialog(parent), dataDirectory_(dataDirectory), profileFilter_(profileFilter) {
    setObjectName(QStringLiteral("changePlanAuditDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("执行计划")));
    resize(920, 600);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    integrityStrip_ = new QFrame(this);
    integrityStrip_->setObjectName(QStringLiteral("changePlanAuditIntegrityStrip"));
    styleCardPanel(integrityStrip_);
    auto *stripLayout = new QHBoxLayout(integrityStrip_);
    stripLayout->setContentsMargins(10, 8, 10, 8);
    stripLayout->setSpacing(8);

    integrityBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("校验")), QStringLiteral("success"), integrityStrip_);
    integrityBadge_->setObjectName(QStringLiteral("changePlanAuditIntegrityBadge"));
    integrityLabel_ = new QLabel(integrityStrip_);
    integrityLabel_->setObjectName(QStringLiteral("changePlanAuditIntegrityLabel"));
    integrityLabel_->setProperty("i18nSkip", true);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")), QStringLiteral("changePlanAuditRefresh"),
                             QuickActionIcon::Refresh, integrityStrip_);
    stripLayout->addWidget(integrityBadge_);
    stripLayout->addWidget(integrityLabel_, 1);
    stripLayout->addWidget(refreshBtn_);
    root->addWidget(integrityStrip_);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    table_ = new QTreeWidget(splitter);
    table_->setObjectName(QStringLiteral("changePlanAuditTable"));
    table_->setRootIsDecorated(false);
    table_->setUniformRowHeights(true);
    table_->setAlternatingRowColors(true);
    table_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("来源")),
        quesail::trText(QStringLiteral("目标对象")),
        quesail::trText(QStringLiteral("风险")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("哈希")),
    });
    table_->header()->setStretchLastSection(true);
    table_->setColumnWidth(0, 150);
    table_->setColumnWidth(1, 100);
    table_->setColumnWidth(2, 180);
    table_->setColumnWidth(3, 100);
    table_->setColumnWidth(4, 110);
    splitter->addWidget(table_);

    auto *previewContainer = new QWidget(splitter);
    auto *previewLayout = new QHBoxLayout(previewContainer);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->setSpacing(8);

    auto *sqlBox = new QVBoxLayout();
    sqlBox->addWidget(new QLabel(QStringLiteral("SQL"), previewContainer));
    sqlPreview_ = new MultiLineInput(previewContainer);
    sqlPreview_->setObjectName(QStringLiteral("changePlanAuditSqlPreview"));
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setProperty("i18nSkip", true);
    sqlBox->addWidget(sqlPreview_, 1);

    auto *rollbackBox = new QVBoxLayout();
    rollbackBox->addWidget(new QLabel(quesail::trText(QStringLiteral("回滚")), previewContainer));
    rollbackPreview_ = new MultiLineInput(previewContainer);
    rollbackPreview_->setObjectName(QStringLiteral("changePlanAuditRollbackPreview"));
    rollbackPreview_->setReadOnly(true);
    rollbackPreview_->setProperty("i18nSkip", true);
    rollbackBox->addWidget(rollbackPreview_, 1);

    previewLayout->addLayout(sqlBox, 3);
    previewLayout->addLayout(rollbackBox, 2);
    splitter->addWidget(previewContainer);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    auto *footer = new QHBoxLayout();
    footer->addStretch(1);
    closeBtn_ = new Button(quesail::trText(QStringLiteral("关闭")), QStringLiteral("changePlanAuditClose"),
                           QuickActionIcon::Close, this);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(refreshBtn_, &QToolButton::clicked, this, &ChangePlanAuditDialog::reload);
    connect(closeBtn_, &QToolButton::clicked, this, &QDialog::close);
    connect(table_, &QTreeWidget::itemSelectionChanged, this, &ChangePlanAuditDialog::updateSelectionPreview);

    bindThemeRefresh(this, [this]() { applyTheme(); });
    applyTheme();
    reload();
}

void ChangePlanAuditDialog::reload() {
    entries_.clear();
    table_->clear();
    sqlPreview_->clear();
    rollbackPreview_->clear();
    chainValid_ = true;
    brokenIndex_ = -1;

    if (!dataDirectory_.trimmed().isEmpty()) {
        try {
            LocalStore store(localStorePath(dataDirectory_));
            entries_ = loadChangePlanAuditEntries(store, profileFilter_, 500);
            if (profileFilter_.trimmed().isEmpty()) {
                chainValid_ = verifyChangePlanAuditChain(entries_, &brokenIndex_);
            } else {
                const auto all = loadChangePlanAuditEntries(store, {}, 500);
                chainValid_ = verifyChangePlanAuditChain(all, &brokenIndex_);
            }
        } catch (...) {
            chainValid_ = false;
        }
    }

    for (int i = int(entries_.size()) - 1; i >= 0; --i) {
        const auto &e = entries_.at(i);
        const QString ts = e.timestampMs > 0
                               ? QDateTime::fromMSecsSinceEpoch(e.timestampMs).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
                               : QString{};
        QString target = e.profileId;
        if (!e.database.isEmpty())
            target += QStringLiteral(" / ") + e.database;
        if (!e.schema.isEmpty())
            target += QStringLiteral(".") + e.schema;
        auto *item = new QTreeWidgetItem(QStringList{
            ts,
            e.actor,
            target,
            capabilityRiskTierKey(e.riskTier),
            outcomeLabel(e.outcome),
            e.entryHash.left(12),
        });
        item->setData(0, Qt::UserRole, i);
        table_->addTopLevelItem(item);
    }

    integrityBadge_->setProperty("badgeKind", chainValid_ ? QStringLiteral("success") : QStringLiteral("danger"));
    if (QStyle *s = integrityBadge_->style()) {
        s->unpolish(integrityBadge_);
        s->polish(integrityBadge_);
    }
    integrityBadge_->setText(quesail::trText(QStringLiteral("校验")));
    integrityLabel_->setText(integritySummary());
    if (table_->topLevelItemCount() > 0)
        table_->setCurrentItem(table_->topLevelItem(0));
}

int ChangePlanAuditDialog::rowCount() const {
    return table_ ? table_->topLevelItemCount() : 0;
}

QString ChangePlanAuditDialog::integritySummary() const {
    if (chainValid_)
        return QStringLiteral("%1 (%2)").arg(quesail::trText(QStringLiteral("校验")), QString::number(int(entries_.size())));
    return QStringLiteral("%1 #%2").arg(quesail::trText(QStringLiteral("错误"))).arg(brokenIndex_);
}

void ChangePlanAuditDialog::updateSelectionPreview() {
    auto *item = table_ ? table_->currentItem() : nullptr;
    if (!item) {
        sqlPreview_->clear();
        rollbackPreview_->clear();
        return;
    }
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= int(entries_.size()))
        return;
    const auto &e = entries_.at(idx);
    sqlPreview_->setPlainText(e.sql);
    rollbackPreview_->setPlainText(e.rollbackSql.isEmpty() ? e.summary : e.rollbackSql);
}

void ChangePlanAuditDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ChangePlanAuditDialog::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    setButtonIcon(refreshBtn_, QuickActionIcon::Refresh, QColor(c.textSecondary));
    setButtonIcon(closeBtn_, QuickActionIcon::Close, QColor(c.textSecondary));
}

} // namespace quesail::ui
