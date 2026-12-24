// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "query_surface_spec.hpp"

#include <functional>

class QJsonObject;
class QMenu;
class QTabWidget;
class QToolButton;
class QWidget;

namespace quesail {
namespace ui { class OverflowStrip; }

void setQueryButtonLabel(QToolButton *button, const QString &sourceKey);

void rebuildQueryEngineCommandMenu(
    QMenu *menu,
    DatabaseKind driver,
    const std::function<void(const QJsonObject &)> &insertJson,
    const std::function<void(const QString &)> &insertText);

void applyQueryToolbarSurface(QWidget *pane,
                              ui::OverflowStrip *viewToolbar,
                              const QuerySurfaceSpec &spec,
                              DatabaseKind driver,
                              bool isQueryTab,
                              bool visualInteractive,
                              bool sourceAvailable,
                              bool editorWritable,
                              bool hasProfile,
                              const QString &cqlProfileDefault,
                              QToolButton *openScriptBtn,
                              QToolButton *saveScriptBtn,
                              QToolButton *runStatement,
                              QToolButton *formatBtn,
                              QToolButton *parseAstBtn,
                              QToolButton *conversionBtn,
                              QToolButton *optimizeBtn,
                              QToolButton *explainBtn,
                              QToolButton *outlineToggleBtn,
                              QToolButton *searchCommandsBtn,
                              QToolButton *engineWorkbenchBtn,
                              QWidget *transactionTools,
                              QTabWidget *resultTabs,
                              QWidget *planView);

} // namespace quesail
