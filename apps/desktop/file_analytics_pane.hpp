#pragma once

#include "quesail/local_file_analytics.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QPointer>
#include <QStringList>
#include <QVector>

class QDragEnterEvent;
class QDropEvent;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QSplitter;
class QTableView;
class QThread;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {
class Button;
class Select;
} // namespace quesail::ui

class FileAnalyticsPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit FileAnalyticsPane(QWidget *parent = nullptr);
    ~FileAnalyticsPane() override;

    QJsonObject sessionState() const override { return {}; }
    void addFiles(const QStringList &paths, bool autoRun = false);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    class ResultTableModel;

    void chooseFiles();
    void removeSelectedFile();
    void clearFiles();
    void runQuery();
    void stopOperation();
    void exportResult();

    void rebuildSourceViews(const QString &selectAlias = {});
    void syncTreeSelectionFromList();
    void syncListSelectionFromTree();
    void insertSqlTemplateForAlias(const QString &alias);
    void insertTextAtCursor(const QString &text);
    void copySelectedCells();
    void updateEngineBadge(const QString &overrideEngine = {});
    void updateActionStates();
    QString makeUniqueAlias(const QString &baseAlias, const QVector<quesail::LocalFileSource> &existing) const;

    quesail::ui::Button *addButton_ = nullptr;
    quesail::ui::Button *removeButton_ = nullptr;
    quesail::ui::Button *clearButton_ = nullptr;
    QListWidget *fileList_ = nullptr;
    QTreeWidget *schemaTree_ = nullptr;

    quesail::ui::Button *runButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;
    quesail::ui::Button *exportButton_ = nullptr;
    quesail::ui::Select *limitSelect_ = nullptr;
    QLabel *engineBadge_ = nullptr;

    QPlainTextEdit *sqlEditor_ = nullptr;
    QTableView *resultTable_ = nullptr;
    ResultTableModel *resultModel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QSplitter *mainSplitter_ = nullptr;
    QSplitter *leftSplitter_ = nullptr;
    QSplitter *rightSplitter_ = nullptr;

    QVector<quesail::LocalFileSource> sources_;
    quesail::LocalFileQueryResult lastResult_;

    quesail::Cancellation inspectCancel_;
    quesail::Cancellation queryCancel_;
    QPointer<QThread> inspectThread_;
    QPointer<QThread> queryThread_;
    quint64 inspectGeneration_ = 0;
    quint64 queryGeneration_ = 0;
    bool inspecting_ = false;
    bool querying_ = false;
};
