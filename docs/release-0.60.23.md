# Quesail 0.60.23

## Fixes & Improvements

- **Cross-Platform CI Build & Test Fixes (Windows 7/8/10/11 & Linux Ubuntu/Debian/Debian12/Arch/Fedora/Rocky 9)**:
  - **Linux Rocky 9 (`tests/workbench_regression_test.cpp`)**: Fixed out-of-bounds access `readRows[1][3]` in `testXlsxDecimalAndLeadingZeros()` by using bounds-checked `readRows[1].value(3)` when checking trailing empty XLSX cells.
  - **Windows 7 / 8 (`src/core/source_design.cpp`, `apps/desktop/components.hpp`)**: Added `#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)` fallback (`AnchoredMatchOption`) for Qt 5.15 and replaced C++20 `std::erase_if` with C++17 `std::remove_if` + `erase` (`#include <algorithm>`).
  - **Windows 10 / 11 MSVC (`apps/desktop/components.hpp`)**: Split `applyTheme` QSS `QStringLiteral` into 3 segments to avoid MSVC `error C2026: string too big, trailing characters truncated`.
  - **Linux Ubuntu / Debian / Debian 12 (`tests/migration_agent_test.cpp`)**: Added `#include <QJsonDocument>`.
  - **Linux Arch / Fedora / Rocky 9 (`apps/desktop/connection_dialog.cpp`, `tests/theme_system_test.cpp`, `tests/ui_test.cpp`)**: Adjusted connection category list width guard and stabilized `QFileDialog` directory/selection automation with explicit timeout guards.
- **Desktop UI & Submenu Polish**:
  - Added connection type search with Pinyin/keyword filtering (`apps/desktop/connection_search.hpp`, `apps/desktop/connection_dialog.cpp`).
  - Smoothed submenu hover switching, popup rendering, `UiAutoTranslator` menu fast-path, and `Select` popup sizing (`apps/desktop/popup_surface.hpp`, `apps/desktop/select.cpp`, `apps/desktop/ui_i18n_filter.cpp`).
  - Compacted CheckBox/RadioButton indicators, zeroed `NavigationPane` outer margins, and refined global scrollbars (`apps/desktop/components.hpp`, `apps/desktop/navigation_pane.cpp`).

## Verification

- `python3 scripts/check-staged-secrets.py --all`
- `scripts/check-ui-standards.sh` (6/6 PASS)
- Local CTest suites (`quesail-workbench-regression`, `quesail-i18n-fk`, `quesail-core`, `quesail-theme-system`, `quesail-migration-agent`)
