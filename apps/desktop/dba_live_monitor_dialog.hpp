// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/types.hpp"

class QWidget;

namespace quesail::ui {

class DbaLiveMonitorPane;

class DbaLiveMonitorDialog final : public Dialog {
    Q_OBJECT

public:
    explicit DbaLiveMonitorDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~DbaLiveMonitorDialog() override;

    // Public helpers for automated testing and visual audits.
    void injectDemoSamples(int count = 24);
    int sampleCount() const;
    int alertCount() const;
    void refreshThemeStyles();

private:
    DbaLiveMonitorPane *pane_ = nullptr;
};

} // namespace quesail::ui
