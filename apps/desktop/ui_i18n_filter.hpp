#pragma once

#include <QtGlobal>

class QApplication;
class QWidget;

namespace quesail::ui {

/**
 * Installs a lightweight global Qt event filter that automatically translates
 * static UI chrome strings (labels, buttons, group boxes, placeholders, tabs,
 * headers, combo items, menus, window titles) while leaving user data intact.
 */
void installUiAutoTranslator(QApplication *app);

/**
 * Installs an idempotent event filter so tip, hint, status, warning, error,
 * and explanatory word-wrapped QLabels across the desktop app are selectable
 * and copyable via mouse, Ctrl/Cmd+C, and right-click context menu.
 */
void installSelectableTipLabelsFilter(QApplication *app);

/**
 * Monotonically increasing counter bumped on each full top-level language switch.
 */
quint64 currentI18nGeneration();
quint64 bumpI18nGeneration();

/**
 * Translates or re-translates `root` and child widgets/actions in its subtree.
 * When `deferInactiveTabs` is true, inactive pages inside lazy tab widgets
 * are skipped and re-translated lazily when activated.
 */
void retranslateWidgetTree(QWidget *root, bool deferInactiveTabs = false);

/**
 * Translates or re-translates every active top-level window and menu in the application.
 */
void retranslateAllTopLevelWidgets(bool deferInactiveTabs = false);

} // namespace quesail::ui
