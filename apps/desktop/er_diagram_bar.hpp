// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/er_diagrams.hpp"
#include "quesail/er_model.hpp"
#include <QWidget>
#include <functional>

class QComboBox;
class QTabBar;
class QToolButton;

namespace quesail::ui::er {

class ErDiagramBar final : public QWidget {
public:
    explicit ErDiagramBar(QWidget *parent = nullptr);
    void syncFromProject(const quesail::er::Project &project);

    std::function<void(const QString &diagramId)> diagramSelected;
    std::function<void()> newDiagramRequested;
    std::function<void()> renameDiagramRequested;
    std::function<void()> deleteDiagramRequested;
    std::function<void()> assignEntitiesRequested;
    std::function<void(quesail::er::ModelLayer)> layerChanged;
    std::function<void(quesail::er::NotationKind)> notationChanged;

private:
    void applyTheme();
    void updateLabels();

    QTabBar *tabs_ = nullptr;
    QToolButton *newBtn_ = nullptr;
    QToolButton *renameBtn_ = nullptr;
    QToolButton *deleteBtn_ = nullptr;
    QToolButton *assignBtn_ = nullptr;
    QComboBox *layerCombo_ = nullptr;
    QComboBox *notationCombo_ = nullptr;
    bool syncing_ = false;
    bool refreshingTheme_ = false;
};

} // namespace quesail::ui::er
