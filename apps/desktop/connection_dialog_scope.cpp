// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_dialog_scope.hpp"

#include "connection_dialog.hpp"
#include "navigation_project_bar.hpp"
#include "quesail/i18n.hpp"
#include "quesail/project_scope.hpp"

#include <QFormLayout>
#include <QObject>

namespace {

constexpr const char *kHolderName = "_quesailConnectionDialogScopeHolder";
constexpr const char *kScopeSelectName = "connectionScopeSelect";

struct ScopeHolder final : public QObject {
    QVector<quesail::ConnectionProject> projects;
    QString defaultActiveProjectId;
    quesail::ui::Select *scopeSelect = nullptr;

    explicit ScopeHolder(QObject *parent) : QObject(parent) {
        setObjectName(QString::fromLatin1(kHolderName));
    }
};

ScopeHolder &ensureScopeHolder(ConnectionDialog &dialog) {
    if (auto *existing = dynamic_cast<ScopeHolder *>(
            dialog.findChild<QObject *>(QString::fromLatin1(kHolderName),
                                        Qt::FindDirectChildrenOnly))) {
        return *existing;
    }
    return *new ScopeHolder(&dialog);
}

void populateScopeSelect(ScopeHolder &holder) {
    if (!holder.scopeSelect)
        return;
    const QString prevData = holder.scopeSelect->currentData().toString();
    const QSignalBlocker block(holder.scopeSelect);
    holder.scopeSelect->clear();
    holder.scopeSelect->addItem(
        projectBadgeDotIcon(QStringLiteral("neutral"), 10),
        quesail::trText(QStringLiteral("全局连接（所有项目可见）")),
        QString{});
    for (int i = 0; i < int(holder.projects.size()); ++i) {
        const auto &proj = holder.projects.at(i);
        holder.scopeSelect->addItem(
            projectBadgeDotIcon(proj.badgeColorKey, 10),
            quesail::trText(QStringLiteral("项目：%1")).arg(proj.name),
            proj.id);
    }
    const int prevIdx = holder.scopeSelect->findData(prevData);
    holder.scopeSelect->setCurrentIndex(prevIdx >= 0 ? prevIdx : 0);
}

} // namespace

void ConnectionDialogScopeAccess::setProjects(ConnectionDialog &dialog,
                                              const QVector<quesail::ConnectionProject> &projects,
                                              const QString &defaultActiveProjectId) {
    auto &holder = ensureScopeHolder(dialog);
    holder.projects = projects;
    holder.defaultActiveProjectId = defaultActiveProjectId;
    populateScopeSelect(holder);
    loadScopeFromProfile(dialog, dialog.original_);
}

void ConnectionDialogScopeAccess::installScopeSelector(ConnectionDialog &dialog, QFormLayout *form) {
    if (!form)
        return;
    auto &holder = ensureScopeHolder(dialog);
    if (holder.scopeSelect)
        return;
    auto *select = new quesail::ui::Select(&dialog);
    select->setObjectName(QString::fromLatin1(kScopeSelectName));
    holder.scopeSelect = select;
    populateScopeSelect(holder);
    int row = -1;
    QFormLayout::ItemRole role = QFormLayout::FieldRole;
    if (dialog.group_)
        form->getWidgetPosition(dialog.group_, &row, &role);
    if (row >= 0)
        form->insertRow(row, quesail::trText(QStringLiteral("连接作用域")), select);
    else
        form->addRow(quesail::trText(QStringLiteral("连接作用域")), select);
    QObject::connect(select, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog,
                     [&dialog](int) {
                         const QString keepGroup = dialog.group_ ? dialog.group_->currentData().toString() : QString{};
                         ConnectionDialogScopeAccess::refreshGroupChoices(dialog, keepGroup);
                     });
}

void ConnectionDialogScopeAccess::refreshGroupChoices(ConnectionDialog &dialog,
                                                      const QString &preferredGroupId) {
    if (!dialog.group_)
        return;
    const auto &holder = ensureScopeHolder(dialog);
    const QString targetProjectId = holder.scopeSelect ? holder.scopeSelect->currentData().toString() : QString{};
    const QSignalBlocker block(dialog.group_);
    dialog.group_->clear();
    dialog.group_->addItem(quesail::trText(QStringLiteral("我的连接")), QString{});
    for (int i = 0; i < int(dialog.groups_.size()); ++i) {
        const auto &g = dialog.groups_.at(i);
        if (g.projectId == targetProjectId)
            dialog.group_->addItem(g.name, g.id);
    }
    const int idx = dialog.group_->findData(preferredGroupId);
    dialog.group_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void ConnectionDialogScopeAccess::loadScopeFromProfile(ConnectionDialog &dialog,
                                                       const quesail::ConnectionProfile &p) {
    auto &holder = ensureScopeHolder(dialog);
    QString targetProjId;
    if (p.scope == quesail::ConnectionScope::Project &&
        quesail::findConnectionProject(holder.projects, p.projectId)) {
        targetProjId = p.projectId;
    } else if (!dialog.editing_ && p.id.isEmpty() &&
               !holder.defaultActiveProjectId.isEmpty() &&
               quesail::findConnectionProject(holder.projects, holder.defaultActiveProjectId)) {
        targetProjId = holder.defaultActiveProjectId;
    }
    if (holder.scopeSelect) {
        const QSignalBlocker block(holder.scopeSelect);
        const int idx = holder.scopeSelect->findData(targetProjId);
        holder.scopeSelect->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    refreshGroupChoices(dialog, p.groupId);
}

void ConnectionDialogScopeAccess::applyScopeToProfile(const ConnectionDialog &dialog,
                                                      quesail::ConnectionProfile &p) {
    const auto *holder = dynamic_cast<const ScopeHolder *>(
        dialog.findChild<QObject *>(QString::fromLatin1(kHolderName),
                                    Qt::FindDirectChildrenOnly));
    if (!holder || !holder->scopeSelect)
        return;
    const QString selectedProj = holder->scopeSelect->currentData().toString().trimmed();
    if (!selectedProj.isEmpty() && quesail::findConnectionProject(holder->projects, selectedProj)) {
        p.scope = quesail::ConnectionScope::Project;
        p.projectId = selectedProj;
    } else {
        p.scope = quesail::ConnectionScope::Global;
        p.projectId.clear();
    }
}
