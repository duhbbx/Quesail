// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class AiAssistant;
class ProjectScopeController;
class QComboBox;
class QTabWidget;
class QWidget;

namespace quesail::ui {
class CheckBox;
} // namespace quesail::ui

QVector<quesail::ConnectionProfile> resolveToolPaneProfiles(
    const QWidget *pane,
    const QVector<quesail::ConnectionProfile> *allProfiles,
    bool includeOtherProjects,
    const QStringList &alwaysIncludeIds = {});

QString formatToolPaneConnectionLabel(
    const QWidget *pane,
    const quesail::ConnectionProfile &profile,
    bool includeOtherProjects);

quesail::ui::CheckBox *createCrossProjectToggle(
    QWidget *parent,
    std::function<void()> onToggled,
    const QString &label = {});

void populateToolPaneConnectionCombo(
    const QWidget *pane,
    QComboBox *combo,
    const QVector<quesail::ConnectionProfile> *allProfiles,
    bool includeOtherProjects,
    const QString &preserveId,
    const std::function<bool(const quesail::ConnectionProfile &)> &predicate,
    bool includeIcons = true);

void refreshWorkspaceToolPanesForProjectScope(
    QTabWidget *tabs,
    const QVector<quesail::ConnectionProfile> &profiles,
    ProjectScopeController *controller,
    AiAssistant *aiAssistant);
