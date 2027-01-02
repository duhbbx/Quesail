#pragma once

#include "workspace_pane.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/schema_data_compare.hpp"
#include <functional>
#include <optional>

class QButtonGroup;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QSpinBox;
class QTabWidget;
class QTableView;
class QTableWidget;
class SqlReadOnlyView;

namespace quesail::ui {
class Button;
class CheckBox;
class Select;
class TextInput;
}

class DataComparePane final : public WorkspacePane {
    Q_OBJECT

public:
    enum class CompareMode { SingleTable, WholeScope };

    DataComparePane(const QVector<quesail::ConnectionProfile> *profiles,
                    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
                    std::function<QVector<quesail::CatalogNode>(const QString &)> namespacesProvider = {},
                    QWidget *parent = nullptr);
    ~DataComparePane() override;

    void setCompareMode(CompareMode mode);
    void refreshConnections();
    void setSourceSelection(const QString &profileId, const QString &database = {}, const QString &schema = {});
    void setTargetSelection(const QString &profileId, const QString &database = {}, const QString &schema = {});

    struct SideBySideFieldDiff {
        QString column;
        QString sourceValue;
        QString targetValue;
        quesail::DataRowDiffKind rowKind = quesail::DataRowDiffKind::Identical;
        bool changed = false;
    };

    static QVector<SideBySideFieldDiff> buildRowSideBySideDiff(
        const quesail::DataCompareResult &result, int diffIndex, bool onlyChanged = false);

    struct SyncRollbackPlan {
        QStringList rollbackStatements;
        QStringList preChangeBackupStatements;
        QString rollbackScript;
        QStringList riskWarnings;
    };

    struct ChangeReviewReportInput {
        QString sourceLabel;
        QString targetLabel;
        QString sourceTableLabel;
        QString targetTableLabel;
        quesail::DatabaseKind sourceDriver = quesail::DatabaseKind::Unknown;
        quesail::DatabaseKind targetDriver = quesail::DatabaseKind::Unknown;
        quesail::ConnectionEnvironment targetEnvironment = quesail::ConnectionEnvironment::Unspecified;
        QStringList keyColumns;
        int totalRows = 0;
        int onlyInSourceCount = 0;
        int onlyInTargetCount = 0;
        int differentCount = 0;
        int identicalCount = 0;
        int selectedRowsCount = 0;
        bool truncated = false;
        QStringList forwardStatements;
        SyncRollbackPlan rollbackPlan;
        QString generatedAtIso;
    };

    static SyncRollbackPlan buildRollbackPlan(const quesail::ConnectionProfile &target,
                                              const quesail::CatalogNode &targetTable,
                                              const quesail::DataCompareResult &result,
                                              const QVector<int> &selectedDiffIndexes,
                                              const QStringList &forwardStatements);
    static QString formatChangeReviewMarkdown(const ChangeReviewReportInput &input);
    static QString formatChangeReviewHtml(const ChangeReviewReportInput &input);

    QJsonObject sessionState() const override { return {}; }
    quesail::TaskSpec buildBackgroundTaskSpec(const QString &title, const QString &scope) const;
    bool restoreFromTaskSnapshot(const QJsonObject &snapshot);

private:
    class DiffTableModel;
    class SchemaSummaryModel;
    enum class Side { Source, Target };
    enum class DiffFilter { AllDiffs, OnlyInSource, OnlyInTarget, Different, Identical };
    enum class SchemaTableFilter { All, Different, Identical, Unmatched, SkippedOrError };

    void populateConnections();
    void onConnectionChanged(Side side);
    void onEndpointDatabaseCommitted(Side side);
    void onEndpointSchemaChanged(Side side);
    void refreshEndpointNamespaces(Side side, bool allowPrompt);
    void updateEndpointFieldStates(Side side);
    void swapSides();
    void loadTablesForSide(Side side, const quesail::ConnectionProfile &profile,
                           const quesail::CatalogNode &scopeNode);
    void startCompare();
    void startSchemaCompare();
    void stopOperation();
    void applyFilter(DiffFilter filter);
    void selectVisibleRows(bool checked);
    void generateSyncSql();
    void generateSchemaSyncSql();
    void copySql();
    void exportSql();
    void copyRollbackSql();
    void exportRollbackSql();
    void exportChangeReport();
    void exportSchemaChangeReport();
    void applySyncSql();
    void applySchemaSyncSql();
    void applyThemeStyles();
    void updateActionStates();
    void updateFilterButtons();
    void updateStatsSummary();
    void updateSchemaFilterButtons();
    void updateSchemaStatsSummary();
    void refreshSideBySideDiff();
    void onSchemaSummarySelectionChanged();
    void saveActiveSchemaRowChecks();
    QVector<bool> currentDiffRowCheckedStates() const;
    void loadCompareResultIntoDiffModel(const quesail::DataCompareResult *result,
                                        const QVector<bool> &checkedStates);
    int checkedSchemaTableCount() const;
    QWidget *buildSchemaSummaryPanel(QWidget *parent);
    std::optional<quesail::ConnectionProfile> findProfile(const QString &profileId) const;
    std::optional<quesail::ConnectionProfile> resolveProfile(Side side, const QString &profileId);
    quesail::ConnectionProfile scopedProfileForSide(Side side, const quesail::ConnectionProfile &base) const;
    quesail::CatalogNode currentScopeNode(Side side) const;
    quesail::CatalogNode currentTableNode(Side side) const;
    QString currentProfileId(Side side) const;
    QString currentDatabase(Side side) const;
    QString currentSchema(Side side) const;

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate_;
    std::function<QVector<quesail::CatalogNode>(const QString &)> namespacesProvider_;

    QWidget *modeBar_ = nullptr;
    QButtonGroup *modeGroup_ = nullptr;
    quesail::ui::Button *singleModeBtn_ = nullptr;
    quesail::ui::Button *wholeScopeModeBtn_ = nullptr;

    quesail::ui::Select *sourceConnection_ = nullptr;
    quesail::ui::Select *sourceDb_ = nullptr;
    quesail::ui::Select *sourceSchema_ = nullptr;
    quesail::ui::Select *sourceTable_ = nullptr;
    quesail::ui::Select *targetConnection_ = nullptr;
    quesail::ui::Select *targetDb_ = nullptr;
    quesail::ui::Select *targetSchema_ = nullptr;
    quesail::ui::Select *targetTable_ = nullptr;
    quesail::ui::Button *swapSidesButton_ = nullptr;

    QLabel *keyLabel_ = nullptr;
    quesail::ui::TextInput *keyColumnsInput_ = nullptr;
    QLabel *tableFilterLabel_ = nullptr;
    quesail::ui::TextInput *tableFilterInput_ = nullptr;
    QLabel *maxRowsLabel_ = nullptr;
    QSpinBox *maxRowsSpin_ = nullptr;
    quesail::ui::CheckBox *skipNoPkCheck_ = nullptr;
    quesail::ui::CheckBox *caseInsensitiveCheck_ = nullptr;
    quesail::ui::CheckBox *nullEqualsEmptyCheck_ = nullptr;
    quesail::ui::CheckBox *trimStringsCheck_ = nullptr;
    quesail::ui::CheckBox *crossProjectCheck_ = nullptr;
    quesail::ui::Button *compareButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;

    QFrame *schemaSummaryPanel_ = nullptr;
    QWidget *schemaFilterBar_ = nullptr;
    QButtonGroup *schemaFilterGroup_ = nullptr;
    quesail::ui::Button *schemaFilterAll_ = nullptr;
    quesail::ui::Button *schemaFilterDiff_ = nullptr;
    quesail::ui::Button *schemaFilterIdentical_ = nullptr;
    quesail::ui::Button *schemaFilterUnmatched_ = nullptr;
    quesail::ui::Button *schemaFilterSkipped_ = nullptr;
    quesail::ui::TextInput *schemaSearchInput_ = nullptr;
    quesail::ui::Button *schemaSelectAllDiffBtn_ = nullptr;
    quesail::ui::Button *schemaDeselectAllBtn_ = nullptr;
    QLabel *schemaStatsLabel_ = nullptr;
    QProgressBar *schemaProgressBar_ = nullptr;
    QTableView *schemaSummaryTable_ = nullptr;
    SchemaSummaryModel *schemaSummaryModel_ = nullptr;

    QButtonGroup *filterGroup_ = nullptr;
    quesail::ui::Button *filterAllDiffs_ = nullptr;
    quesail::ui::Button *filterOnlySource_ = nullptr;
    quesail::ui::Button *filterOnlyTarget_ = nullptr;
    quesail::ui::Button *filterDifferent_ = nullptr;
    quesail::ui::Button *filterIdentical_ = nullptr;
    quesail::ui::Button *selectAllButton_ = nullptr;
    quesail::ui::Button *deselectAllButton_ = nullptr;
    quesail::ui::Button *toggleSideBySideButton_ = nullptr;
    QLabel *statsLabel_ = nullptr;

    QTableView *diffTable_ = nullptr;
    DiffTableModel *diffModel_ = nullptr;

    QFrame *sideBySidePanel_ = nullptr;
    QLabel *sideBySideSummary_ = nullptr;
    quesail::ui::CheckBox *onlyChangedFieldsCheck_ = nullptr;
    QTableWidget *sideBySideTable_ = nullptr;

    QWidget *filterBar_ = nullptr;
    QTabWidget *previewTabs_ = nullptr;
    SqlReadOnlyView *sqlPreview_ = nullptr;
    SqlReadOnlyView *rollbackPreview_ = nullptr;
    quesail::ui::Button *generateSqlButton_ = nullptr;
    quesail::ui::Button *copySqlButton_ = nullptr;
    quesail::ui::Button *exportSqlButton_ = nullptr;
    quesail::ui::Button *copyRollbackButton_ = nullptr;
    quesail::ui::Button *exportRollbackButton_ = nullptr;
    quesail::ui::Button *exportReportButton_ = nullptr;
    quesail::ui::Button *applySyncButton_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    CompareMode mode_ = CompareMode::SingleTable;
    std::optional<quesail::ConnectionProfile> sourceAuthProfile_;
    std::optional<quesail::ConnectionProfile> targetAuthProfile_;
    QString lastAutoSourceDb_;
    QString lastAutoSourceSchema_;
    QString lastAutoTargetDb_;
    QString lastAutoTargetSchema_;
    quint64 sourceNsSeq_ = 0;
    quint64 targetNsSeq_ = 0;
    bool sourceNsNeedsAuth_ = false;
    bool targetNsNeedsAuth_ = false;
    bool nsAuthHooked_ = false;
    quesail::Cancellation sourceNsCancel_;
    quesail::Cancellation targetNsCancel_;
    quint64 sourceTableGen_ = 0;
    quint64 targetTableGen_ = 0;
    quesail::Cancellation sourceLoadCancel_;
    quesail::Cancellation targetLoadCancel_;
    quesail::Cancellation activeCancel_;
    bool busy_ = false;

    quesail::DataCompareResult compareResult_;
    quesail::SchemaDataCompareResult schemaResult_;
    quesail::SchemaDataSyncBundle schemaSyncBundle_;
    QVector<QVector<bool>> schemaRowChecked_;
    int activeSchemaTableIndex_ = -1;
    std::optional<quesail::ConnectionProfile> lastSourceProfile_;
    quesail::CatalogNode lastSourceScope_;
    quesail::CatalogNode lastSourceTable_;
    std::optional<quesail::ConnectionProfile> lastTargetProfile_;
    quesail::CatalogNode lastTargetScope_;
    quesail::CatalogNode lastTargetTable_;
    QStringList generatedStatements_;
    SyncRollbackPlan generatedRollback_;
    DiffFilter currentFilter_ = DiffFilter::AllDiffs;
};
