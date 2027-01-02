#pragma once

#include "quesail/query_history.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QVector>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTableView;
class QTimer;
class SqlEditor;

namespace quesail::ui {
class Button;
class CheckBox;
class Select;
class TextInput;
} // namespace quesail::ui

class QueryHistoryModel;

class QueryHistoryPane final : public WorkspacePane {
    Q_OBJECT
public:
    QueryHistoryPane(const QString &dataDirectory,
                     const QVector<quesail::ConnectionProfile> *profiles,
                     bool *recordingEnabled,
                     QWidget *parent = nullptr);
    ~QueryHistoryPane() override;

    QJsonObject sessionState() const override { return {}; }
    void reload();

protected:
    void changeEvent(QEvent *event) override;

signals:
    void openSqlRequested(const QString &profileId, const QString &database, const QString &sql);
    void insertSqlRequested(const QString &sql);
    void recordingToggled(bool enabled);

private:
    void rebuildConnectionFilter();
    quesail::QueryHistoryFilter currentFilter() const;
    void scheduleReload();
    void applyLoadedEntries(quint64 generation, QVector<quesail::QueryHistoryEntry> entries, const QString &error);
    void updateInspector();
    void toggleFormatSql(bool checked);
    void applyThemeStyles();
    void clearHistory();
    void deleteSelectedEntry();
    void copySelectedSql();
    void openSelectedSql();
    void insertSelectedSql();
    void showTableContextMenu(const QPoint &pos);
    const quesail::QueryHistoryEntry *selectedEntry() const;
    void updateSummaryLabel(const QString &error = {});

    QString dataDirectory_;
    QString dbPath_;
    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    bool *recordingEnabled_ = nullptr;

    quesail::ui::TextInput *searchInput_ = nullptr;
    quesail::ui::Select *connectionSelect_ = nullptr;
    quesail::ui::Select *statusSelect_ = nullptr;
    quesail::ui::CheckBox *recordingCheck_ = nullptr;
    quesail::ui::CheckBox *crossProjectCheck_ = nullptr;
    quesail::ui::Button *refreshBtn_ = nullptr;
    quesail::ui::Button *clearBtn_ = nullptr;
    QLabel *summaryLabel_ = nullptr;

    QSplitter *splitter_ = nullptr;
    QTableView *tableView_ = nullptr;
    QueryHistoryModel *model_ = nullptr;

    QFrame *inspectorCard_ = nullptr;
    QLabel *inspectorEmptyLabel_ = nullptr;
    QWidget *inspectorContent_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    QLabel *envBadge_ = nullptr;
    QLabel *truncatedBadge_ = nullptr;
    QLabel *timeValue_ = nullptr;
    QLabel *connectionValue_ = nullptr;
    QLabel *databaseValue_ = nullptr;
    QLabel *durationValue_ = nullptr;
    QLabel *rowsValue_ = nullptr;
    QLabel *diagnosticStatusLabel_ = nullptr;
    quesail::ui::Button *formatSqlBtn_ = nullptr;
    quesail::ui::Button *foldAllBtn_ = nullptr;
    quesail::ui::Button *unfoldAllBtn_ = nullptr;
    quesail::ui::Button *findSqlBtn_ = nullptr;
    SqlEditor *sqlView_ = nullptr;
    QFrame *errorBox_ = nullptr;
    QLabel *errorTitle_ = nullptr;
    QPlainTextEdit *errorView_ = nullptr;
    quesail::ui::Button *openInQueryBtn_ = nullptr;
    quesail::ui::Button *copySqlBtn_ = nullptr;
    quesail::ui::Button *deleteBtn_ = nullptr;

    QTimer *searchDebounce_ = nullptr;
    quint64 loadGeneration_ = 0;
    quint64 formatGeneration_ = 0;
    qint64 selectedEntryId_ = 0;
    qint64 currentInspectorEntryId_ = 0;
    QString currentInspectorRawSql_;
    qint64 formattedEntryId_ = 0;
    QString formattedSqlCache_;
};
