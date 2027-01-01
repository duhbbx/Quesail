// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QWidget>

class QToolButton;

namespace quesail::ui {

class TopUtilityToolbar final : public QWidget {
    Q_OBJECT

public:
    explicit TopUtilityToolbar(QWidget *parent = nullptr);

    void setUpdateBadge(int readyCount, int availableCount);
    void setNavigationSidebarActive(bool active);
    void setTasksActive(bool active, int activeCount = 0);
    void setQueryLibraryActive(bool active);
    void setScriptRepoActive(bool active);
    void setHistoryActive(bool active);
    void setAiActive(bool active);
    void setExpanded(bool expanded, bool persist = false);
    bool isExpanded() const { return expanded_; }
    void refreshTheme();

signals:
    void updateRequested();
    void navigationSidebarRequested();
    void tasksRequested();
    void queryLibraryRequested();
    void scriptRepoRequested();
    void historyRequested();
    void aiRequested();
    void themeMenuRequested(QToolButton *anchor);
    void githubRequested();
    void settingsRequested();
    void layoutChanged();

protected:
    void changeEvent(QEvent *event) override;

private:
    void applyExpansionState();
    void retranslate();
    void refreshUpdateLabel();

    bool expanded_ = false;
    int updateReadyCount_ = 0;
    int updateAvailableCount_ = 0;
    int activeTaskCount_ = 0;

    QToolButton *updateBtn_ = nullptr;
    QToolButton *navSidebarBtn_ = nullptr;
    QToolButton *tasksBtn_ = nullptr;
    QToolButton *queryLibraryBtn_ = nullptr;
    QToolButton *scriptRepoBtn_ = nullptr;
    QToolButton *historyBtn_ = nullptr;
    QToolButton *aiBtn_ = nullptr;
    QToolButton *themeBtn_ = nullptr;
    QToolButton *githubBtn_ = nullptr;
    QToolButton *expandBtn_ = nullptr;
    QToolButton *settingsBtn_ = nullptr;
};

} // namespace quesail::ui
