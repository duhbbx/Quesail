// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QToolButton>
#include <functional>

class QTimer;

namespace quesail::ui {

class PerfStatusBadge final : public QToolButton {
    Q_OBJECT
public:
    explicit PerfStatusBadge(QWidget *parent = nullptr);

    void setOpenMonitorHandler(std::function<void()> handler);
    void setBadgeVisiblePreference(bool visible);
    void refreshMetrics();

protected:
    void changeEvent(QEvent *event) override;

private:
    void applyBadgeTheme(int toneLevel);

    QTimer *timer_ = nullptr;
    std::function<void()> onOpen_;
    int lastTone_ = 0;
};

} // namespace quesail::ui
