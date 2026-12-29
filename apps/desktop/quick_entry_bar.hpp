#pragma once

#include "components.hpp"
#include <QHash>

namespace quesail::ui {

class TopUtilityToolbar;

class QuickEntryBar final : public OverflowStrip {
    Q_OBJECT

public:
    explicit QuickEntryBar(QWidget *parent = nullptr);

    void setNewConnectionEnabled(bool enabled);
    void setAiAssistantVisible(bool visible);
    void setSelectedCategory(const QString &kind);
    void setModelActions(const QList<QAction *> &actions);
    TopUtilityToolbar *utilityBar() const { return utilityBar_; }

signals:
    void newConnectionRequested();
    void newQueryRequested();
    void browseFolderRequested(const QString &kind);
    void serverObjectsRequested(bool events);
    void queryLibraryRequested();
    void backupRequested();
    void automationRequested();
    void dataGeneratorRequested();
    void biRequested();
    void aiRequested();

private:
    QToolButton *connectionButton_ = nullptr;
    TopUtilityToolbar *utilityBar_ = nullptr;
    QMenu *modelMenu_ = nullptr;
    QHash<QString, QToolButton *> categoryButtons_;
};

} // namespace quesail::ui
