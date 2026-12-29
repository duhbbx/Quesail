// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/update_service.hpp"

#include <QSet>
#include <QWidget>

class QLabel;
class QScrollArea;
class QVBoxLayout;

namespace quesail::ui {
class PushButton;
} // namespace quesail::ui

class UpdateCenterChangelogTab final : public QWidget {
    Q_OBJECT

public:
    explicit UpdateCenterChangelogTab(quesail::UpdateService *service, QWidget *parent = nullptr);

    void refresh();
    void applyTheme();

signals:
    void checkRequested();
    void openReleasePageRequested();

private:
    quesail::UpdateService *service_ = nullptr;
    QSet<QString> expandedTags_;
    bool initializedFirstExpand_ = false;

    QLabel *titleLabel_ = nullptr;
    QLabel *subtitleLabel_ = nullptr;
    quesail::ui::PushButton *checkBtn_ = nullptr;
    quesail::ui::PushButton *openSiteBtn_ = nullptr;
    quesail::ui::PushButton *refreshBtn_ = nullptr;
    QScrollArea *scroll_ = nullptr;
    QWidget *listHost_ = nullptr;
    QVBoxLayout *listLayout_ = nullptr;
};
