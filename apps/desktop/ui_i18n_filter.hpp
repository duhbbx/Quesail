#pragma once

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
 * Translates or re-translates `root` and all child widgets and actions in its subtree.
 */
void retranslateWidgetTree(QWidget *root);

/**
 * Translates or re-translates every active top-level window and menu in the application.
 */
void retranslateAllTopLevelWidgets();

} // namespace quesail::ui
