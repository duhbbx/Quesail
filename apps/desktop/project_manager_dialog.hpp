// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/types.hpp"
#include <QStringList>

class QListWidget;
class QWidget;

class ProjectManagerDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    ProjectManagerDialog(const quesail::WorkspaceProfiles &workspace,
                         const QString &dataDirectory,
                         QWidget *parent = nullptr);

    quesail::WorkspaceProfiles updatedWorkspace() const { return workspace_; }
    QStringList deletedConnectionIds() const { return deletedConnectionIds_; }

private:
    void reloadList(const QString &selectProjectId = {});
    void loadSelectedIntoEditor();
    void commitEditorToCurrentProject();
    void handleCreateProject();
    void handleDeleteProject();
    void handleBrowseRepo();

    quesail::WorkspaceProfiles workspace_;
    QString dataDirectory_;
    QStringList deletedConnectionIds_;
    bool loadingEditor_ = false;
    QString currentProjectId_;

    QListWidget *list_ = nullptr;
    QWidget *editorWidget_ = nullptr;
    quesail::ui::TextInput *nameInput_ = nullptr;
    quesail::ui::TextInput *descInput_ = nullptr;
    quesail::ui::Select *colorSelect_ = nullptr;
    quesail::ui::CheckBox *showGlobalCheck_ = nullptr;
    quesail::ui::CheckBox *defaultReadOnlyCheck_ = nullptr;
    quesail::ui::CheckBox *lockScopeTransferCheck_ = nullptr;
    quesail::ui::CheckBox *highlightWindowAccentCheck_ = nullptr;
    quesail::ui::Select *repoSelect_ = nullptr;
    quesail::ui::PushButton *deleteBtn_ = nullptr;
};

bool promptQuickCreateProject(QWidget *parent,
                              const QString &dataDirectory,
                              quesail::WorkspaceProfiles &workspace,
                              quesail::ConnectionProject *createdOut = nullptr);
