# Quesail 0.60.29 Release Notes

## Qt 5.15 Build Completion & Fedora UI Test Race Fix

- **Qt 5.15 / Legacy Windows (`Windows 7` & `Windows 8`)**:
  - Disambiguated `QComboBox::currentIndexChanged` signal connections with `QOverload<int>::of(...)` in `apps/desktop/ssh_pane.cpp` and `apps/desktop/ssh_forward_pane.cpp`.
  - Replaced `QSet<int>::values()` direct assignment to `QVector<int>` in `apps/desktop/result_grid.cpp` with explicit `reserve` + `append` iteration compatible with both Qt 5.15 and Qt 6.
- **UI Regression Stability (`Fedora`)**:
  - Flushed pending `QTimer::singleShot(0)` catalog-refresh events (`QCoreApplication::sendPostedEvents()` + `processEvents()`) after table structure saves in `UiTest::tableDesignerChildPagesSaveAndRestoreObjectDrafts` (`tests/ui_test.cpp`) before waiting for toolbar actions to re-enable.
