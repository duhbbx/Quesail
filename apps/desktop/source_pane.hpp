#pragma once
#include "workspace_pane.hpp"
#include "quesail/source_design.hpp"
#include <QList>
class SqlEditor;
class SqlEditorArea;
class SqlProblemsPane;
class TriggerHeaderBar;
class QLineEdit;
class QToolButton;
class QTableView;
class QStandardItemModel;
class QLabel;
class EditorSqlTools;
class DebugPane;
class RoutineTestWindow;
class QTabWidget;
class QHBoxLayout;
class QSplitter;
class QTimer;
namespace quesail::ui { class Select; }
class SourcePane final:public WorkspacePane {
    Q_OBJECT
public:
    quesail::ConnectionProfile profile;
    quesail::SourceDefinition baseline;
    quesail::CatalogNode node;
    QString requestId;
    bool loaded=false,loading=false,saving=false,removing=false,needsReload=false;
    SqlEditor* editor;
    DebugPane* debugger=nullptr;
    QToolButton* debug;
    QToolButton* testProfile_ = nullptr;
    QToolButton* opsScript_ = nullptr;
    RoutineTestWindow* testWindow_ = nullptr;
    void openTestAndProfiler();
    void startDebugger(const quesail::ConnectionProfile&);
    bool debugging()const;
    bool canTrialTrinoDraft() const;
    QLineEdit* name;
    QToolButton *save,*reload,*stop,*copy,*run,*compile,*properties;
    QToolButton *saveLocal = nullptr;
    QToolButton* query;
    QStandardItemModel* parameters;
    QLabel* message;
    SourcePane(const quesail::ConnectionProfile&,const quesail::CatalogNode&,bool existing,QWidget* parent=nullptr);
    bool dirty()const;
    bool sqlToolsAvailable()const;
    static QString suggestedLocalSqlFilename(const quesail::CatalogNode &node);
    static QVector<QPair<int, QColor>> computeModifiedLineHighlights(
        const QString &baselineSql, const QString &currentSql, bool dark);
    bool showModifiedLineHighlights() const { return showModifiedLineHighlights_; }
    void setShowModifiedLineHighlights(bool enabled);
    QString saveableSourceSql() const;
    QString exportableSourceSql() const;
    bool saveSourceToLocalFile(const QString &path = {});
    QString tabTitle() const;
    void setPackageSplitMode(bool, bool restored = false);
    void setPackageBodyNameEditable(bool);
    quesail::CatalogNode desiredNode()const;
    void acceptDefinition(const quesail::SourceDefinition&);
    bool jumpToSourceLocation(int line, int column = 0, const QString &errorContext = {});
    void showCompileErrors(const QList<quesail::SourceCompileError> &errors);
    void recoverPackageDraft(const quesail::SourceDefinition&,bool keepEditor);
    void markPackageCreationUncertain();
    void setBusy(bool) override;
    void updateWorkspaceActivity(Activity activity) override { setBusy(activity.exclusiveOperation); }
    void setSqlTools(const EditorSqlTools &tools) { sqlTools_ = &tools; }
    void openSqlTool(EditorSqlTool) override;
    QJsonObject sessionState()const override;
    void restoreState(const QJsonObject&);
signals:
    void saveRequested();
    void reloadRequested();
    void compileRequested();
    void propertiesRequested();
    void stopRequested();
    void callRequested();
    void queryRequested();
    void debugRequested();
    void mysqlTestCopyRequested();
    void debugQueryRequested(const QString&);
    void traceCallRequested();
    void draftChanged();
    void formatRequested();
    void packageSplitRequested();
    void materializedViewRevisionRequested();
protected:
    void changeEvent(QEvent *event) override;

private:
    SqlEditorArea *editorArea_;
    SqlProblemsPane *problemsPane_ = nullptr;
    TriggerHeaderBar *triggerHeaderBar_ = nullptr;
    QTabWidget* sections_;
    QHBoxLayout *toolbar_, *splitToolbar_;
    QWidget *splitToolRow_;
    QLabel *nameLabel_ = nullptr;
    QLabel *connectionContext_;
    QLabel *checkStatus_ = nullptr;
    QToolButton *format_, *convert_, *outlineToggle_, *splitButton_ = nullptr;
    QToolButton* materializedViewRevision_ = nullptr;
    QToolButton* deploymentDefinition_ = nullptr;
    QToolButton* enableTrigger_ = nullptr;
    QToolButton* disableTrigger_ = nullptr;
    quesail::ui::Select* routineOutline_ = nullptr;
    QTimer* routineOutlineTimer_ = nullptr;
    QTimer* diffHighlightTimer_ = nullptr;
    QTimer* editSyncTimer_ = nullptr;
    bool lastReportedDirty_ = false, lastReportedNonEmpty_ = false;
    bool showModifiedLineHighlights_ = false;
    quesail::DatabaseKind syntaxDriver_ = quesail::DatabaseKind::Unknown;
    bool outlineBeforeSplit_ = false;
    bool packageBodyNameEditable_ = false;
    bool serviceBusy_=false, parameterMetadataLoaded_=false, triggerToggleBusy_=false;
    const EditorSqlTools *sqlTools_ = nullptr;
    void refreshRoutineOutline();
    void refreshModifiedLineHighlights();
    void jumpToRoutineOutline(int index);
    void toggleTrigger(bool enable);
};

class PackageSplitPane final : public WorkspacePane {
public:
    PackageSplitPane(SourcePane *spec, SourcePane *body, bool restored = false);
    SourcePane *const spec;
    SourcePane *const body;
    QToolButton *const detachButton;
    SourcePane *activeEditor() const { return active_; }
    void selectEditor(SourcePane *);
    QString tabTitle() const;
    bool dirty() const;
    void clearDeletedBody();
    void setBusy(bool) override;
    void updateWorkspaceActivity(Activity activity) override { setBusy(activity.exclusiveOperation); }
    void openSqlTool(EditorSqlTool) override;
    QJsonObject sessionState() const override;
    void restoreLayout(const QJsonObject &);
private:
    QSplitter *splitter_;
    SourcePane *active_;
};

QVector<SourcePane *> sourceEditors(QWidget *);
SourcePane *activeSourceEditor(QWidget *);
WorkspacePane *sourceWorkspace(SourcePane *);
SqlEditor *resolveActiveSearchEditor(QWidget *tabWidget);
