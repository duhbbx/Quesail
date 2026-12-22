#pragma once

#include "quesail/background_tasks.hpp"
#include <QPointer>
#include <QTimer>
#include <QWidget>

class QDialog;
class QProgressBar;
class QPlainTextEdit;
class QStatusBar;
class QTableView;
class QLabel;
class MainWindow;

namespace quesail::ui {
class PushButton;
class Select;
class TaskHoverPopup;
class TaskListModel;

BackgroundTasks* backgroundTasksFor(const QWidget*);
void rememberTaskDialog(const QString&, QDialog&);

class TaskCenter final : public QObject {
    Q_OBJECT
public:
    TaskCenter(BackgroundTasks&, QStatusBar&, QWidget& window);
    void show();
    void showTask(const QString& selectTaskId);
    void retranslate();
    void rememberDialog(const QString&, QDialog&, bool keepFinished = false);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    BackgroundTasks& tasks_;
    QWidget& window_;
    PushButton* entry_;
    TaskHoverPopup* hoverPopup_ = nullptr;
    QTimer hoverOpenTimer_;
    QTimer hoverCloseTimer_;
    QDialog* dialog_;
    QTableView* grid_;
    TaskListModel* model_;
    QLabel *count_, *detailTitle_;
    QPlainTextEdit* detail_;
    QProgressBar* progress_;
    Select* artifacts_;
    PushButton *reopen_, *stop_, *openFile_, *openFolder_, *delete_, *clear_;
    struct TaskWindow {
        QPointer<QDialog> dialog;
        bool keepFinished = false;
    };
    QHash<QString, TaskWindow> dialogs_;

    QString selectedId() const;
    QStringList selectedIds() const;
    QStringList deletableSelectedIds() const;
    void deleteSelected();
    void refresh(const QString& id);
    void refreshSelection();
    void openArtifact(bool directory);
    void openArtifactPath(const QString& path, bool directory);
    void reopen();
};

}
