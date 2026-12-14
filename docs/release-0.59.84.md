# Quesail 0.59.84 Release Notes

## Highlights

- **Crisp Vector Menu & Control Indicators (`ChromeStyle` + Global QSS)**:
  - Fixed oversized native `QMacStyle` submenu `>` chevrons (`QMenu::right-arrow`) rendered inside Qt Style Sheet-styled context and toolbar menus (e.g. `管理组` / `移动到分组`).
  - Added unified vector `ChromeStyle` (`PE_IndicatorArrowRight`, `PE_IndicatorArrowLeft`, `PE_IndicatorArrowUp`, `PE_IndicatorArrowDown`, `PE_IndicatorSpinUp`, `PE_IndicatorSpinDown`, `PE_IndicatorMenuCheckMark`) in `apps/desktop/components.hpp`, shared by `ContextMenu::ColumnStyle` and installed globally via `app.setStyle(new quesail::ui::ChromeStyle)` in `apps/desktop/main.cpp`.
  - Updated `menuStyleSheet()` and `applyTheme()` (Light and Dark modes) with explicit indicator sizing and spacing for `QMenu::right-arrow`, `QMenu::indicator`, `QToolButton::menu-indicator`, `QSpinBox`, `QDoubleSpinBox`, `QDateEdit`, `QTimeEdit`, and `QDateTimeEdit`.
  - Fixed duplicate chevrons on `ConnectionDialog` comboboxes, normalized menu-indicator styling on `mongoJsonFormatBtn_` and `DictionaryWizard` menu buttons, and unified dialog comboboxes in `kylin_actions.cpp` / `navigation_actions.cpp` to `quesail::ui::Select`.
  - Added automated pixel-verification test suite `tests/menu_indicator_test.cpp`.
