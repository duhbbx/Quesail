#pragma once

#include "workspace_pane.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/schema_compare.hpp"
#include <QPointer>
#include <functional>
#include <optional>

class QButtonGroup;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableView;
class QThread;
class SqlReadOnlyView;

namespace quesail::ui {
class Button;
class CheckBox;
class PushButton;
class Select;
}

class SchemaComparePane final : public WorkspacePane {
    Q_OBJECT

public:
    SchemaComparePane(const QVector<quesail::ConnectionProfile> *profiles,
                      std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
                      std::function<QVector<quesail::CatalogNode>(const QString &)> namespacesProvider = {},
                      QWidget *parent = nullptr);
    ~SchemaComparePane() override;

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;
    void refreshConnections();
    void setSourceSelection(const QString &profileId, const QString &schema = {}, const QString &database = {});
    void setTargetSelection(const QString &profileId, const QString &schema = {}, const QString &database = {});
    quesail::TaskSpec buildBackgroundTaskSpec(const QString &title, const QString &scope) const;
    bool restoreFromTaskSnapshot(const QJsonObject &snapshot);
    static bool defaultCheckedForDiff(quesail::SchemaDiffKind kind);

    struct SyncRollbackPlan {
        QStringList rollbackStatements;
        QStringList preChangeBackupStatements;
        QStringList dataRestoreStatements;
        QString rollbackScript;
        QStringList riskWarnings;
        bool hasIrreversibleDrops = false;
    };

    struct ChangeReviewReportInput {
        QString sourceLabel;
        QString targetLabel;
        QString sourceSchema;
        QString targetSchema;
        quesail::DatabaseKind sourceDriver = quesail::DatabaseKind::Unknown;
        quesail::DatabaseKind targetDriver = quesail::DatabaseKind::Unknown;
        quesail::ConnectionEnvironment targetEnvironment = quesail::ConnectionEnvironment::Unspecified;
        bool reverseDirection = false;
        int totalObjects = 0;
        int onlyInSourceCount = 0;
        int onlyInTargetCount = 0;
        int modifiedCount = 0;
        int identicalCount = 0;
        int selectedCount = 0;
        QStringList forwardStatements;
        SyncRollbackPlan rollbackPlan;
        QString generatedAtIso;
        QVector<quesail::SchemaObjectDiff> objectDiffs;
        QStringList selectedObjectNames;
    };

    static SyncRollbackPlan buildRollbackPlan(const quesail::ConnectionProfile &destProfile,
                                              const quesail::SchemaCompareResult &result,
                                              const QStringList &selectedObjects,
                                              const QStringList &forwardStatements,
                                              bool reverseDirection = false,
                                              const QString &destSchemaOverride = {});
    static QString formatChangeReviewMarkdown(const ChangeReviewReportInput &input);
    static QString formatChangeReviewHtml(const ChangeReviewReportInput &input);
    static bool exportChangeReviewDocx(const ChangeReviewReportInput &input,
                                       const QString &filePath,
                                       QString *errorOut = nullptr);

private:
    class ObjectDiffModel;
    class PropertyDiffModel;
    enum class Side { Source, Target };
    enum class DiffFilter { All, OnlyInSource, OnlyInTarget, Modified, Identical };

    void populateConnections();
    void onConnectionChanged(Side side);
    void onDatabaseCommitted(Side side);
    void refreshEndpointNamespaces(Side side, bool allowPrompt = false);
    void applyEndpointNamespaceChoices(Side side, const QStringList &databases, const QStringList &schemas,
                                       bool updateDatabases, bool updateSchemas);
    void updateEndpointFieldStates(Side side);
    void swapSides();
    void startCompare();
    void stopOperation();
    void applyFilter(DiffFilter filter);
    void onObjectSelectionChanged();
    void selectVisibleDiffs(bool checked);
    void generateSyncSql();
    void copySql();
    void exportSql();
    void copyRollbackSql();
    void exportRollbackSql();
    void exportChangeReport();
    void executeSyncSql();
    void togglePreviewCollapsed();
    void applyThemeStyles();
    void updateFilterControls();
    void updateActionStates();

    std::optional<quesail::ConnectionProfile> findProfile(const QString &profileId) const;
    std::optional<quesail::ConnectionProfile> authenticateProfile(const QString &profileId);
    QString currentProfileId(Side side) const;
    QString currentDatabase(Side side) const;
    QString currentSchema(Side side) const;
    QString effectiveSchemaForCompare(Side side) const;
    quesail::ConnectionProfile scopedProfileForCompare(Side side, const quesail::ConnectionProfile &base) const;
    QString defaultSchemaForProfile(const quesail::ConnectionProfile &profile) const;
    quesail::SchemaCompareOptions currentOptions() const;

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate_;
    std::function<QVector<quesail::CatalogNode>(const QString &)> namespacesProvider_;

    QFrame *topCard_ = nullptr;
    quesail::ui::Select *sourceConnSelect_ = nullptr;
    quesail::ui::Select *sourceDbSelect_ = nullptr;
    quesail::ui::Select *sourceSchemaSelect_ = nullptr;
    quesail::ui::Button *swapButton_ = nullptr;
    quesail::ui::Select *targetConnSelect_ = nullptr;
    quesail::ui::Select *targetDbSelect_ = nullptr;
    quesail::ui::Select *targetSchemaSelect_ = nullptr;

    quesail::ui::CheckBox *ignoreCommentsCheck_ = nullptr;
    quesail::ui::CheckBox *ignoreTableOptionsCheck_ = nullptr;
    quesail::ui::CheckBox *caseInsensitiveCheck_ = nullptr;
    quesail::ui::CheckBox *detectRenamesCheck_ = nullptr;
    quesail::ui::CheckBox *crossProjectCheck_ = nullptr;
    quesail::ui::PushButton *compareButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;

    QButtonGroup *filterGroup_ = nullptr;
    quesail::ui::Button *filterAllButton_ = nullptr;
    quesail::ui::Button *filterOnlySourceButton_ = nullptr;
    quesail::ui::Button *filterOnlyTargetButton_ = nullptr;
    quesail::ui::Button *filterModifiedButton_ = nullptr;
    quesail::ui::Button *filterIdenticalButton_ = nullptr;
    QLabel *onlySourceBadge_ = nullptr;
    QLabel *onlyTargetBadge_ = nullptr;
    QLabel *modifiedBadge_ = nullptr;
    QLabel *identicalBadge_ = nullptr;
    quesail::ui::Button *selectAllButton_ = nullptr;
    quesail::ui::Button *deselectAllButton_ = nullptr;

    QSplitter *mainSplitter_ = nullptr;
    QSplitter *diffSplitter_ = nullptr;
    QTableView *objectTable_ = nullptr;
    ObjectDiffModel *objectModel_ = nullptr;
    QTableView *propertyTable_ = nullptr;
    PropertyDiffModel *propertyModel_ = nullptr;

    QFrame *previewCard_ = nullptr;
    QLabel *previewTitle_ = nullptr;
    quesail::ui::CheckBox *reverseDirectionCheck_ = nullptr;
    quesail::ui::CheckBox *continueOnErrorCheck_ = nullptr;
    quesail::ui::Button *generateSqlButton_ = nullptr;
    quesail::ui::Button *copySqlButton_ = nullptr;
    quesail::ui::Button *exportSqlButton_ = nullptr;
    quesail::ui::Button *copyRollbackButton_ = nullptr;
    quesail::ui::Button *exportRollbackButton_ = nullptr;
    quesail::ui::Button *exportReportButton_ = nullptr;
    quesail::ui::PushButton *applySyncButton_ = nullptr;
    quesail::ui::Button *togglePreviewButton_ = nullptr;
    QTabWidget *previewTabs_ = nullptr;
    SqlReadOnlyView *sqlPreview_ = nullptr;
    SqlReadOnlyView *rollbackPreview_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    bool previewCollapsed_ = false;
    bool busy_ = false;
    bool externalBusy_ = false;
    QString lastAutoSourceDb_;
    QString lastAutoTargetDb_;
    QString lastAutoSourceSchema_;
    QString lastAutoTargetSchema_;
    bool sourceNsNeedsAuth_ = false;
    bool targetNsNeedsAuth_ = false;
    bool nsAuthHooked_ = false;
    quesail::Cancellation sourceNsCancel_;
    quesail::Cancellation targetNsCancel_;
    quint64 sourceNsSeq_ = 0;
    quint64 targetNsSeq_ = 0;

    quesail::Cancellation activeCancel_;
    QPointer<QThread> activeThread_;

    quesail::SchemaCompareResult compareResult_;
    std::optional<quesail::ConnectionProfile> lastSourceProfile_;
    std::optional<quesail::ConnectionProfile> lastTargetProfile_;
    QString lastSourceSchema_;
    QString lastTargetSchema_;
    QStringList generatedStatements_;
    SyncRollbackPlan generatedRollback_;
    DiffFilter currentFilter_ = DiffFilter::All;
};
