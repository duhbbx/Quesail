# Quesail 0.60.25 Release Notes

## Cross-Platform Build & CI Stability Fixes

- **Qt 5.15 / Legacy Windows Compatibility (`Windows 7` & `Windows 8`)**: Added `#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)` `qHash` overloads (with `<qhashfunctions.h>`) for `quesail::UiLanguage` in `include/quesail/i18n.hpp` and `quesail::DatabaseKind` in `include/quesail/database_types.hpp` so Qt 5.15 MinGW builds resolve enum-class `QHash`/`QSet` keys cleanly.
- **ASan + UBSan Test Teardown Margin**: Raised `quesail-theme-system` CTest `TIMEOUT` from `30` to `90` seconds in `CMakeLists.txt` so instrumented runs that pass all 23 test cases do not hit teardown limits at exit.
- **GitHub Actions Runner Timeout Headroom**: Raised `timeout-minutes` in `.github/workflows/build.yml` from `60` to `90` for Windows and macOS (`Arm`/`Intel`) jobs and from `90` to `120` for `macOS Universal` so full compilation, NSIS packaging, and smoke checks complete cleanly.
