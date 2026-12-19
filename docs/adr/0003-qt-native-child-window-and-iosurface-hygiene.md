# ADR 0003: Qt Native Child Window & macOS `IOSurface` Hygiene

- **Status**: Accepted
- **Context**: On macOS 26 (Qt 6.10.2), calling `setVisible(true)` on a parentless child `QWidget` before `addWidget(...)` creates a transient top-level `NSWindow`, sets `Qt::WA_NativeWindow`, and virally converts ancestors/siblings into separate native `QCocoaWindow`s—each allocating multiple Retina `IOSurface` backing stores (inflating empty startup from 146 MB to 657 MB and long sessions to 1.37 GB+).
- **Decision**:
  1. Pass a `parent` at construction, or call `addWidget(...)` (on an attached layout) before calling `setVisible(non-false)` / `show()`.
  2. Never set `Qt::WA_TranslucentBackground` or `Qt::WA_NativeWindow` on non-top-level child widgets (use `Qt::WA_NoSystemBackground` for overlays; top-level popups go through `apps/desktop/popup_surface.hpp`).
  3. Heap-allocated non-modal `QDialog`s must set `Qt::WA_DeleteOnClose` (or connect `finished -> deleteLater`).
  4. Keep `Qt::AA_DontCreateNativeWidgetSiblings` enabled in `apps/desktop/main.cpp`.
- **Consequences**: Cold-start memory dropped 77.8% (657 MB → 146 MB) and `QCocoaWindow` count dropped 48 → 1. Enforced by `scripts/check-qt-native-widgets.py` (`[11/11]`), `tests/memory_diagnostics_test.cpp`, and `scripts/check-runtime-budget.py`.
