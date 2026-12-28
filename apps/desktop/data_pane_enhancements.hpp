// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QObject>
#include <QPointer>
#include <QSet>

class DataPane;
class QHBoxLayout;
class QLabel;
class QMenu;
class QSplitter;
class QToolButton;
class QVBoxLayout;

namespace quesail::ui {
class DataStagingDrawer;
class ResultProfileWidget;
}

class DataPaneEnhancements final : public QObject {
    Q_OBJECT

public:
    static DataPaneEnhancements *attach(DataPane *pane,
                                        QVBoxLayout *rootLayout,
                                        QHBoxLayout *footerLayout,
                                        bool hideWriteButtons);
    static DataPaneEnhancements *forPane(const DataPane *pane);

    void appendHeaderMenuActions(QMenu &menu, int logicalColumn);
    bool interceptCommitClick();
    bool handleCommitSucceeded();
    void refreshStagingPreview();
    void setStagingDrawerVisible(bool visible);
    bool isStagingDrawerVisible() const;

private:
    DataPaneEnhancements(DataPane *pane,
                         QVBoxLayout *rootLayout,
                         QHBoxLayout *footerLayout,
                         bool hideWriteButtons);
    void commitSubset(const QSet<int> &modelRows);
    void updateStagingButton();

    QPointer<DataPane> pane_;
    QSplitter *verticalSplitter_ = nullptr;
    quesail::ui::DataStagingDrawer *stagingDrawer_ = nullptr;
    quesail::ui::ResultProfileWidget *profileWidget_ = nullptr;
    QToolButton *profileBtn_ = nullptr;
    QToolButton *reviewBtn_ = nullptr;
    QLabel *selectionStatsLabel_ = nullptr;
    QSet<int> pendingSubset_;
    bool committingSubset_ = false;
    bool stagingOpen_ = false;
};
