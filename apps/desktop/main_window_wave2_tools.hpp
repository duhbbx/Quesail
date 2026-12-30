// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>

class MainWindow;
class QMenu;
class QWidget;

namespace quesail::ui {

void installMainWindowWave2SplitSupport(MainWindow *window);
void appendWave2ToolsMenuActions(QMenu *tableMenu, QMenu *queryMenu, QMenu *toolsMenu, MainWindow *window);
void openFullTextDataSearchDialog(MainWindow *window,
                                  const QString &profileId = {},
                                  const QString &database = {},
                                  const QString &schema = {});
void openLiveTemplateManagerDialog(MainWindow *window);
void openSchemaPayloadDialog(MainWindow *window);
void openWireProxyPane(MainWindow *window);
void openLocalKvBrowserPane(MainWindow *window);
void openReferentialSubsetPane(MainWindow *window);
void openStorageWastePane(MainWindow *window);
void openDatabaseStoragePane(MainWindow *window,
                             const QString &profileId = {},
                             const QString &database = {},
                             const QString &schema = {});
void installDatabaseStorageMonitor(MainWindow *window);
void openPiiCompliancePane(MainWindow *window);

} // namespace quesail::ui
