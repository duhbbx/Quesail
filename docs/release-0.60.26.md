# Quesail 0.60.26 Release Notes

## Cross-Platform Qt 5.15 & UI Test Stability Fixes

- **Qt 5.15 / Legacy Windows (`Windows 7` & `Windows 8`)**:
  - Replaced brace-enclosed initializer list assignments to `QStringList` fields with explicit `QStringList{...}` construction in `src/core/auto_updater.cpp`, `src/core/redis_commands.cpp`, and `apps/desktop/redis_workspace_tools.cpp` to avoid MinGW GCC 8 `operator=` overload ambiguity in Qt 5.15.
  - Replaced `QByteArrayView("\0", 1)` in `src/drivers/jdbc_bridge.cpp` with the Qt 5.15 / Qt 6 compatible `addData("\0", 1)` overload.
- **UI Regression Stability (`Fedora`)**:
  - Updated `UiTest::tableDesignerChildPagesSaveAndRestoreObjectDrafts` in `tests/ui_test.cpp` to wait for `pane->add->isEnabled()` / `pane->remove->isEnabled()` after table structure saves before invoking `focusObject(..., 1)` / `remove`, eliminating a post-save background catalog refresh race condition.
