// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/types.hpp"

class QWidget;

namespace quesail::ui {

class CnPgToolsPane;

class CnPgToolsDialog final : public Dialog {
public:
    explicit CnPgToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~CnPgToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    QString headerTitleText() const;
    QString headerEngineBadgeText() const;
    void previewCompatibilitySql();
    void previewDumpCommand();
    void previewRestoreCommand();
    void refreshThemeStyles();

private:
    CnPgToolsPane *pane_ = nullptr;
};

} // namespace quesail::ui
