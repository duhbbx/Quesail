// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tool_pane_project_scope.hpp"

#include "ai_assistant.hpp"
#include "batch_compile_pane.hpp"
#include "components.hpp"
#include "data_compare_pane.hpp"
#include "data_transfer_pane.hpp"
#include "fulltext_data_search_pane.hpp"
#include "multi_query_pane.hpp"
#include "project_scope_controller.hpp"
#include "query_history_pane.hpp"
#include "query_pane.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quesail/project_scope.hpp"
#include "schema_compare_pane.hpp"

#include <QComboBox>
#include <QSet>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QWidget>

QVector<quesail::ConnectionProfile> resolveToolPaneProfiles(
    const QWidget *pane,
    const QVector<quesail::ConnectionProfile> *allProfiles,
    bool includeOtherProjects,
    const QStringList &alwaysIncludeIds) {
    if (!allProfiles)
        return {};
    const auto *ctrl = ProjectScopeController::findOn(pane ? pane->window() : nullptr);
    if (!ctrl || ctrl->activeProjectId().isEmpty() || includeOtherProjects)
        return *allProfiles;

    QVector<quesail::ConnectionProfile> out = ctrl->visibleProfiles();
    if (alwaysIncludeIds.isEmpty())
        return out;

    QSet<QString> presentIds;
    presentIds.reserve(int(out.size()));
    for (int i = 0; i < int(out.size()); ++i)
        presentIds.insert(out.at(i).id);

    const QSet<QString> required(alwaysIncludeIds.cbegin(), alwaysIncludeIds.cend());
    for (int i = 0; i < int(allProfiles->size()); ++i) {
        const auto &profile = allProfiles->at(i);
        if (required.contains(profile.id) && !presentIds.contains(profile.id)) {
            out.push_back(profile);
            presentIds.insert(profile.id);
        }
    }
    return out;
}

QString formatToolPaneConnectionLabel(
    const QWidget *pane,
    const quesail::ConnectionProfile &profile,
    bool includeOtherProjects) {
    const QString base = profile.name.isEmpty() ? profile.database : profile.name;
    const auto *ctrl = ProjectScopeController::findOn(pane ? pane->window() : nullptr);
    if (!ctrl)
        return base;
    const QString activeId = ctrl->activeProjectId();
    const bool tagOtherProject =
        (activeId.isEmpty() || includeOtherProjects) &&
        profile.scope == quesail::ConnectionScope::Project &&
        profile.projectId != activeId;
    if (!tagOtherProject)
        return base;
    const QString projName = quesail::connectionProjectDisplayName(profile, ctrl->projects());
    if (projName.isEmpty())
        return base;
    return base + QStringLiteral(" [") + projName + QLatin1Char(']');
}

quesail::ui::CheckBox *createCrossProjectToggle(
    QWidget *parent,
    std::function<void()> onToggled,
    const QString &label) {
    const QString text = label.isEmpty()
        ? quesail::trText(QStringLiteral("显示其他项目连接"))
        : label;
    auto *check = new quesail::ui::CheckBox(text, parent);
    check->setObjectName(QStringLiteral("toolPaneCrossProjectCheck"));
    check->setChecked(false);
    check->setToolTip(quesail::trText(
        QStringLiteral("临时包含其他项目的连接，便于跨项目迁移、对比或批处理")));
    if (onToggled) {
        QObject::connect(check, &QCheckBox::toggled, parent, [cb = std::move(onToggled)](bool) {
            cb();
        });
    }
    return check;
}

void populateToolPaneConnectionCombo(
    const QWidget *pane,
    QComboBox *combo,
    const QVector<quesail::ConnectionProfile> *allProfiles,
    bool includeOtherProjects,
    const QString &preserveId,
    const std::function<bool(const quesail::ConnectionProfile &)> &predicate,
    bool includeIcons) {
    if (!combo)
        return;
    const QStringList always = preserveId.isEmpty() ? QStringList{} : QStringList{preserveId};
    const auto profiles = resolveToolPaneProfiles(pane, allProfiles, includeOtherProjects, always);
    for (int i = 0; i < int(profiles.size()); ++i) {
        const auto &profile = profiles.at(i);
        if (predicate && !predicate(profile))
            continue;
        const QString label = formatToolPaneConnectionLabel(pane, profile, includeOtherProjects);
        if (includeIcons)
            combo->addItem(quesail::ui::connectionListIcon(profile.driver), label, profile.id);
        else
            combo->addItem(label, profile.id);
    }
}

void refreshWorkspaceToolPanesForProjectScope(
    QTabWidget *tabs,
    const QVector<quesail::ConnectionProfile> &profiles,
    ProjectScopeController *controller,
    AiAssistant *aiAssistant) {
    if (tabs) {
        const QString activeProjectId = controller ? controller->activeProjectId() : QString{};
        const QVector<quesail::ConnectionProject> projects =
            controller ? controller->projects() : QVector<quesail::ConnectionProject>{};
        for (int i = 0; i < tabs->count(); ++i) {
            QWidget *widget = tabs->widget(i);
            if (auto *pane = dynamic_cast<QueryPane *>(widget)) {
                if (controller) {
                    controller->populateConnectionCombo(pane->connection, pane->profileId, true, true);
                } else {
                    const QSignalBlocker blocker(pane->connection);
                    pane->connection->clear();
                    for (int j = 0; j < int(profiles.size()); ++j) {
                        const auto &profile = profiles.at(j);
                        if (!quesail::isNonDatabaseConnection(profile.driver))
                            pane->connection->addItem(quesail::ui::connectionListIcon(profile.driver),
                                                      profile.name, profile.id);
                    }
                    pane->connection->setCurrentIndex(pane->connection->findData(pane->profileId));
                }
            } else if (auto *ftds = qobject_cast<quesail::ui::FullTextDataSearchPane *>(widget)) {
                ftds->refreshConnections(profiles, activeProjectId, projects);
            } else if (auto *dt = qobject_cast<DataTransferPane *>(widget)) {
                dt->refreshConnections();
            } else if (auto *sc = qobject_cast<SchemaComparePane *>(widget)) {
                sc->refreshConnections();
            } else if (auto *dc = qobject_cast<DataComparePane *>(widget)) {
                dc->refreshConnections();
            } else if (auto *compilePane = qobject_cast<BatchCompilePane *>(widget)) {
                compilePane->refreshConnections();
            } else if (auto *multiPane = qobject_cast<MultiQueryPane *>(widget)) {
                multiPane->refreshConnections();
            } else if (auto *historyPane = qobject_cast<QueryHistoryPane *>(widget)) {
                historyPane->reload();
            }
        }
    }
    if (aiAssistant)
        aiAssistant->refreshContext();
}
