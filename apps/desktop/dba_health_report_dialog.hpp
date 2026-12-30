// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/types.hpp"

class QWidget;

namespace quesail::ui {

class DbaHealthReportPane;

/**
 * Cross-database DBA health inspection, scoring, preview, and Markdown/HTML/PDF exporter dialog.
 */
class DbaHealthReportDialog final : public Dialog {
public:
    explicit DbaHealthReportDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~DbaHealthReportDialog() override;

    void loadDemoReport();
    void switchToPage(int index);
    int currentPageIndex() const;
    int healthScore() const;
    void refreshThemeStyles();

private:
    DbaHealthReportPane *pane_ = nullptr;
};

} // namespace quesail::ui
