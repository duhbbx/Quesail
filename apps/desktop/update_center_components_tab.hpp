// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/update_service.hpp"

#include <QWidget>

class QLabel;
class QScrollArea;
class QVBoxLayout;

namespace quesail::ui {
class PushButton;
} // namespace quesail::ui

class UpdateCenterComponentsTab final : public QWidget {
    Q_OBJECT

public:
    UpdateCenterComponentsTab(quesail::UpdateService *service,
                              quesail::UpdateItemCategory category,
                              const QString &heading,
                              const QString &subtitle,
                              QWidget *parent = nullptr);

    void refresh();
    void applyTheme();

signals:
    void checkRequested();
    void openDriverManagerRequested();

private:
    quesail::UpdateService *service_ = nullptr;
    quesail::UpdateItemCategory category_;
    QString heading_;
    QString subtitle_;

    QLabel *titleLabel_ = nullptr;
    QLabel *subtitleLabel_ = nullptr;
    quesail::ui::PushButton *checkBtn_ = nullptr;
    quesail::ui::PushButton *manageBtn_ = nullptr;
    QScrollArea *scroll_ = nullptr;
    QWidget *listHost_ = nullptr;
    QVBoxLayout *listLayout_ = nullptr;
};
