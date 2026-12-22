// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "popup_surface.hpp"
#include "quesail/background_tasks.hpp"

class QLabel;
class QScrollArea;
class QVBoxLayout;

namespace quesail::ui {
class PushButton;

class TaskHoverPopup final : public PopupSurface {
    Q_OBJECT
public:
    TaskHoverPopup(BackgroundTasks& tasks, QWidget& owner);
    void refresh();
    void showAbove(QWidget* anchor);

signals:
    void openDialogRequested(const QString& taskId);
    void openArtifactRequested(const QString& path, bool directory);

private:
    BackgroundTasks& tasks_;
    QLabel* countLabel_ = nullptr;
    QLabel* emptyLabel_ = nullptr;
    PushButton* clearButton_ = nullptr;
    PushButton* openAllButton_ = nullptr;
    QScrollArea* scrollArea_ = nullptr;
    QWidget* listContainer_ = nullptr;
    QVBoxLayout* listLayout_ = nullptr;
};

} // namespace quesail::ui
