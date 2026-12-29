// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/update_service.hpp"

#include <QWidget>

class QFrame;
class QLabel;
class QProgressBar;

namespace quesail::ui {
class PushButton;
class Select;
class PreferenceSwitch;
} // namespace quesail::ui

class UpdateCenterAppTab final : public QWidget {
    Q_OBJECT

public:
    explicit UpdateCenterAppTab(quesail::UpdateService *service,
                                int dirtyTabCount,
                                int activeTaskCount,
                                QWidget *parent = nullptr);

    void refresh();
    void applyTheme();

signals:
    void checkRequested();
    void openOfflineVerifierRequested();
    void openDownloadPageRequested();
    void restartAndUpdateRequested(const QString &stagedPath);

private:
    quesail::UpdateService *service_ = nullptr;
    int dirtyTabCount_ = 0;
    int activeTaskCount_ = 0;

    QFrame *versionCard_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLabel *subtitleLabel_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    QLabel *hostInfoLabel_ = nullptr;
    QLabel *artifactLabel_ = nullptr;

    QProgressBar *progressBar_ = nullptr;
    QLabel *progressLabel_ = nullptr;

    QFrame *safetyCard_ = nullptr;
    QLabel *safetyLabel_ = nullptr;

    quesail::ui::Select *channelSelect_ = nullptr;
    quesail::ui::PreferenceSwitch *autoSilentSwitch_ = nullptr;

    quesail::ui::PushButton *primaryBtn_ = nullptr;
    quesail::ui::PushButton *checkBtn_ = nullptr;
    quesail::ui::PushButton *openPageBtn_ = nullptr;
    quesail::ui::PushButton *offlineBtn_ = nullptr;
};
