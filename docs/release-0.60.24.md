# Quesail 0.60.24

## Fixes

- **Windows 10 / 11 (MSVC) Link Fix (`CMakeLists.txt`, `src/core/grid_analytics.cpp`)**:
  - Replaced `#if __has_include(<zlib.h>)` in `src/core/grid_analytics.cpp` with `#ifdef QUESAIL_GRID_ZLIB`, defined via CMake only when `ZLIB::ZLIB` is resolved and linked into `quesail_core`, fixing `LNK2019` unresolved external symbols (`inflate`, `inflateEnd`, `inflateInit2_`).
- **Windows 7 / 8 (Qt 5.15 / MinGW GCC 8.1) Compatibility (`src/core/grid_analytics.cpp`, `src/core/document_commands.cpp`)**:
  - Replaced `std::swap(byteArray[i], byteArray[j])` with swaps through `byteArray.data()` so Qt 5.15 `QByteArray::operator[]` proxy `QByteRef` rvalues no longer fail template deduction.
- **Linux Desktop UI & Test Fixes (`apps/desktop/ai_assistant.cpp`, `apps/desktop/connection_dialog.cpp`, `tests/theme_system_test.cpp`, `tests/ui_test.cpp`)**:
  - Disabled horizontal scrollbars (`Qt::ScrollBarAlwaysOff`) on `#aiQuestion` and `#aiSqlText` (`QPlainTextEdit` with `WidgetWidth` wrapping) to eliminate infinite scrollbar relayout loops causing `quesail-ui` timeouts.
  - Widened `connectionCategories` cap (`420px`) and refreshed category width on `StyleChange`/`Polish`/`Show` for Linux font metrics.
  - Normalized multi-line SQL whitespace in `ThemeSystemTest::grantPrivilegesDialogLayoutAndDropdown` and stabilized `UiTest` `QFileDialog` async selection, short connection tree fixture width, and home-directory export fallback on Linux containers.

## Verification

- `python3 scripts/check-staged-secrets.py --all`
- `scripts/check-ui-standards.sh` (6/6 PASS)
- Targeted `quesail-theme-system-tests` and `quesail-ui-tests` verification
