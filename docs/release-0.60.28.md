# Quesail 0.60.28 Release Notes

## Qt 5.15 Color Calculation Compatibility

- Fixed `apps/desktop/navigation_pane.cpp` (`adaptNavigationIconForTheme`) to use `qreal` instead of `float` literals (`0.25f` / `0.0f` / `0.92f`) when calling `qMax` / `qBound` with `QColor` HSL getters (`lightnessF()`, `hueF()`, `saturationF()`, `alphaF()`), which return `qreal` (`double`) on Qt 5.15 and `float` on Qt 6, unblocking `Windows 7` and `Windows 8` legacy MinGW builds.
