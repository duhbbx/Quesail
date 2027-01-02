// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "popup_surface.hpp"
#include "result_grid_appearance.hpp"
#include <functional>

class QButtonGroup;
class QLabel;
class QToolButton;
class QWidget;
struct ApplicationSettings;

namespace quesail::ui {

class Button;
class CheckBox;
class Select;

class ResultViewOptionsPopover final : public PopupSurface {
    Q_OBJECT
public:
    explicit ResultViewOptionsPopover(QWidget *parent = nullptr);

    void showAt(QWidget *anchor);
    void syncFromCurrent();

protected:
    void changeEvent(QEvent *event) override;

private:
    void applyCurrentUiToBus();
    void populateFontSelect();
    void refreshTheme();
    void updateFontSizeLabel();

    bool syncing_ = false;
    int fontSize_ = 12;

    QLabel *titleLabel_ = nullptr;
    Button *resetBtn_ = nullptr;
    Select *fontSelect_ = nullptr;
    Button *fontDecBtn_ = nullptr;
    QLabel *fontSizeLabel_ = nullptr;
    Button *fontIncBtn_ = nullptr;
    QButtonGroup *alignGroup_ = nullptr;
    Button *alignLeftBtn_ = nullptr;
    Button *alignRightBtn_ = nullptr;
    QButtonGroup *densityGroup_ = nullptr;
    Button *densityCompactBtn_ = nullptr;
    Button *densityStandardBtn_ = nullptr;
    Button *densityComfortableBtn_ = nullptr;
    Select *maxColWidthSelect_ = nullptr;
    CheckBox *tabularCheck_ = nullptr;
    CheckBox *typeColorCheck_ = nullptr;
    CheckBox *highlightMatchCheck_ = nullptr;
    CheckBox *invisibleCharsCheck_ = nullptr;
    CheckBox *columnCommentsCheck_ = nullptr;
    CheckBox *freezeTransposedCheck_ = nullptr;
};

QToolButton *attachResultViewOptionsButton(QWidget *siblingInToolbar);

struct GridAppearanceSettingsControls {
    Select *fontSelect = nullptr;
    Select *fontSizeSelect = nullptr;
    CheckBox *tabularCheck = nullptr;
    Select *alignSelect = nullptr;
    Select *densitySelect = nullptr;
};

GridAppearanceSettingsControls appendGridAppearanceSettingsRows(
    QWidget *page,
    const std::function<void(const QString &, QWidget *, const QString &)> &addRow,
    const ApplicationSettings &settings);

void applyGridAppearanceSettingsControls(
    const GridAppearanceSettingsControls &controls,
    ApplicationSettings &settings);

} // namespace quesail::ui
