// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "main_window_wave2_tools.hpp"
#include "components.hpp"
#include "data_pane.hpp"
#include "editor_live_template_session.hpp"
#include "fulltext_data_search_dialog.hpp"
#include "main_window.hpp"
#include "workspace_split_controller.hpp"
#include "quesail/i18n.hpp"

#include <QMenu>

namespace quesail::ui {

void appendWave2ToolsMenuActions(QMenu *toolsMenu, MainWindow *window) {
    if (!toolsMenu || !window)
        return;
    toolsMenu->addSeparator();
    addIconAction(*toolsMenu, QuickActionIcon::Search,
                  quesail::trText(QStringLiteral("全库数据全文检索")),
                  window, [window] { openFullTextDataSearchDialog(window); })
        ->setObjectName(QStringLiteral("toolFullTextDataSearch"));
    addIconAction(*toolsMenu, QuickActionIcon::Outline,
                  quesail::trText(QStringLiteral("SQL 实时模板与后缀补全")),
                  window, [window] { openLiveTemplateManagerDialog(window); })
        ->setObjectName(QStringLiteral("toolLiveTemplates"));
}

void openFullTextDataSearchDialog(MainWindow *window,
                                  const QString &profileId,
                                  const QString &database,
                                  const QString &schema) {
    if (!window)
        return;
    auto *dlg = new FullTextDataSearchDialog(window->profiles_, profileId, database, schema, window);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    QObject::connect(dlg, &FullTextDataSearchDialog::openPreviewSqlRequested, window,
                     [window](const QString &pid, const QString &db, const QString &sch, const QString &sql) {
                         window->newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, sch);
                     });
    QObject::connect(dlg, &FullTextDataSearchDialog::openTableRowRequested, window,
                     [window](const QString &pid, const quesail::CatalogNode &node,
                              const QString &col, const QVariant &val) {
                         auto it = window->profiles_.cend();
                         for (auto cur = window->profiles_.cbegin(); cur != window->profiles_.cend(); ++cur) {
                             if (cur->id == pid) { it = cur; break; }
                         }
                         if (it == window->profiles_.cend())
                             return;
                         if (auto *dp = window->createDataPane(*it, node)) {
                             if (!col.isEmpty())
                                 dp->applyInitialFilter(col, quesail::DataFilter::Equal, val);
                             window->addWorkspaceTab(dp, dp->tabTitle(), quesail::ui::databaseIcon(it->driver));
                         }
                     });
    dlg->show();
}

void openLiveTemplateManagerDialog(MainWindow *window) {
    if (!window)
        return;
    auto *dlg = new LiveTemplateManagerDialog(window);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
}

} // namespace quesail::ui
