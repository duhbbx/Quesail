#pragma once

#include "compile_error_locator.hpp"
#include "workspace_pane.hpp"
#include "quesail/source_design.hpp"

#include <QPointer>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTableView;
class QThread;

namespace quesail::ui {
class Button;
class CheckBox;
class MultiSelectComboBox;
class PushButton;
class Select;
class TextInput;
}

class BatchCompilePane final : public WorkspacePane {
    Q_OBJECT

public:
    enum class StatusFilter { All, InvalidOrWarning, ValidOnly, CompileFailed };

    using AuthenticateFn = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;
    using ContextMenuFn = std::function<void(const QString &profileId,
                                               const QVector<quesail::CatalogNode> &nodes,
                                               const QPoint &globalPos,
                                               const std::function<void()> &refresh)>;
    using OpenObjectFn = std::function<void(const QString &profileId, const quesail::CatalogNode &node)>;
    using OpenObjectAtLocationFn = std::function<void(const QString &profileId,
                                                      const quesail::CatalogNode &node,
                                                      int line, int column,
                                                      const QString &errorContext)>;
    using OpenSqlFn = std::function<void(const QString &profileId, const QString &sql,
                                         const QString &database, const QString &schema)>;
    using ObjectsCompiledFn = std::function<void(const QString &profileId, const quesail::CatalogNode &scope)>;
    using CachedNamespacesFn = std::function<QVector<quesail::CatalogNode>(const QString &profileId)>;

    BatchCompilePane(const QVector<quesail::ConnectionProfile> *profiles,
                     AuthenticateFn authenticate,
                     ContextMenuFn showContextMenu,
                     OpenObjectFn openObject,
                     OpenSqlFn openSql,
                     ObjectsCompiledFn onObjectsCompiled,
                     CachedNamespacesFn cachedNamespaces = {},
                     QWidget *parent = nullptr);
    ~BatchCompilePane() override;

    void setOpenObjectAtLocation(OpenObjectAtLocationFn fn) { openObjectAtLocation_ = std::move(fn); }

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;

    void refreshConnections();
    void configureScope(const QString &profileId, const quesail::CatalogNode &scope = {}, bool autoLoad = true);
    void reloadObjects();
    void setLoadedObjects(const QString &profileId, const QVector<quesail::CompilableObjectEntry> &entries);

private:
    class ObjectModel;
    enum class ScopeStage { None, Databases, Schemas };

    void populateConnections();
    void onConnectionChanged();
    void onDatabaseChanged();
    void cancelScopeCatalog();
    bool loadScopeCatalog(ScopeStage stage, bool preserveSelection = false, bool silent = false);
    void startLoadObjects();
    void startCompile(bool onlyInvalid);
    void stopOperation();
    void applyFilters();
    void selectVisible(bool checked);
    void selectOnlyInvalid();
    void onRowSelectionChanged();
    void renderDiagnosticsPane();
    void openSummaryEntryAtBlock(int blockNumber, int line, int column);
    void onTableContextMenu(const QPoint &pos);
    void onTableDoubleClicked(const QModelIndex &index);
    void openCurrentRowAtLocation(int line = 0, int column = 0);
    void copyDiagnostics();
    void openSelectedCompileSql();
    void updateTypeFilterOptions();
    void applyNamespaceVisibility(const std::optional<quesail::ConnectionProfile> &profileOpt);
    void updateSummaryAndActions();
    void applyThemeStyling();

    std::optional<quesail::ConnectionProfile> findProfile(const QString &profileId) const;
    std::optional<quesail::ConnectionProfile> authenticateProfile(const QString &profileId);
    QString currentProfileId() const;
    QString currentDatabaseName() const;
    QStringList currentSchemaNames() const;
    QStringList collectCachedSchemas(const QString &profileId, const QString &activeDb, bool hasDatabase) const;
    QVector<quesail::CatalogNode> selectedTableNodes() const;

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    AuthenticateFn authenticate_;
    ContextMenuFn showContextMenu_;
    OpenObjectFn openObject_;
    OpenObjectAtLocationFn openObjectAtLocation_;
    OpenSqlFn openSql_;
    ObjectsCompiledFn onObjectsCompiled_;
    CachedNamespacesFn cachedNamespaces_;

    QFrame *topCard_ = nullptr;
    quesail::ui::Select *connectionSelect_ = nullptr;
    QLabel *dbLabel_ = nullptr;
    quesail::ui::Select *databaseSelect_ = nullptr;
    quesail::ui::Button *clearDatabaseButton_ = nullptr;
    QLabel *schemaLabel_ = nullptr;
    quesail::ui::MultiSelectComboBox *schemaSelect_ = nullptr;
    quesail::ui::CheckBox *includeSystemCheck_ = nullptr;
    quesail::ui::CheckBox *crossProjectCheck_ = nullptr;
    quesail::ui::Button *loadButton_ = nullptr;

    quesail::ui::Select *statusFilterSelect_ = nullptr;
    quesail::ui::Select *typeFilterSelect_ = nullptr;
    quesail::ui::TextInput *searchInput_ = nullptr;
    quesail::ui::Button *selectVisibleButton_ = nullptr;
    quesail::ui::Button *selectInvalidButton_ = nullptr;
    quesail::ui::Button *clearSelectionButton_ = nullptr;
    quesail::ui::PushButton *compileCheckedButton_ = nullptr;
    quesail::ui::Button *compileAllInvalidButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;

    QSplitter *mainSplitter_ = nullptr;
    QTableView *objectTable_ = nullptr;
    ObjectModel *objectModel_ = nullptr;

    QFrame *diagCard_ = nullptr;
    QLabel *diagHeaderLabel_ = nullptr;
    QLabel *diagObjectLabel_ = nullptr;
    quesail::ui::Button *showSummaryButton_ = nullptr;
    quesail::ui::Button *openErrorButton_ = nullptr;
    quesail::ui::Button *copyDiagButton_ = nullptr;
    quesail::ui::Button *openSqlButton_ = nullptr;
    QPlainTextEdit *diagText_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QPointer<QThread> activeThread_;
    quesail::Cancellation activeCancel_;
    quesail::Cancellation scopeCancel_;
    quint64 scopeRequestSeq_ = 0;
    bool scopeNeedsAuth_ = false;
    bool busy_ = false;
    bool externalBusy_ = false;
    bool autoLoadAfterScope_ = false;
    bool pendingWholeConnection_ = false;
    QString loadedProfileId_;
    QString loadedDatabase_;
    QStringList loadedSchemas_;
    QString pendingDatabase_;
    QString pendingSchema_;
    QString pendingTypeFilter_;
    QString lastBatchSummary_;
    bool showingBatchSummary_ = false;
    QVector<quesail::ui::BatchCompileSummaryEntry> lastBatchFailedEntries_;
    quesail::ui::BatchCompileSummaryDoc lastBatchSummaryDoc_;
};
