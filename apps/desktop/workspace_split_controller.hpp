// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QWidget>

class QMenu;
class QSplitter;
class QTabWidget;

namespace quesail::ui {

class WorkspaceTabs;

/**
 * Adds arbitrary split-view (horizontal/vertical dual tab groups) and detached
 * tear-off windows onto WorkspaceTabs without altering existing tab ownership.
 */
class WorkspaceSplitController final : public QObject {
    Q_OBJECT

public:
    static WorkspaceSplitController *attach(QWidget *workspaceHost, WorkspaceTabs *primaryTabs);
    static WorkspaceSplitController *forTabs(const WorkspaceTabs *primaryTabs);

    void splitToSecondary(QWidget *pane, Qt::Orientation orientation = Qt::Horizontal);
    void moveBackToPrimary(QWidget *pane);
    void toggleSplitOrientation();
    void mergeAllSplitTabs();

    QWidget *detachToWindow(QWidget *pane);
    void redockWindow(QWidget *window);
    void redockAllWindows();

    bool isSplitVisible() const;
    int secondaryTabCount() const;
    int detachedWindowCount() const;
    Qt::Orientation splitOrientation() const;
    QTabWidget *secondaryTabs() const { return secondaryTabs_; }

    void appendTabContextMenuActions(QMenu &menu, QWidget *pane, bool fromSecondary = false);

signals:
    void splitStateChanged();

private:
    WorkspaceSplitController(QWidget *workspaceHost, WorkspaceTabs *primaryTabs);
    void ensureSecondaryVisible();
    void hideSecondaryIfEmpty();
    void showSecondaryTabContextMenu(const QPoint &pos);

    QPointer<QWidget> workspaceHost_;
    QPointer<WorkspaceTabs> primaryTabs_;
    QPointer<QSplitter> splitHost_;
    QPointer<QTabWidget> secondaryTabs_;
    QList<QPointer<QWidget>> detachedWindows_;
    bool redocking_ = false;
};

} // namespace quesail::ui
