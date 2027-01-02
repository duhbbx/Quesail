#pragma once

#include "workspace_pane.hpp"
#include "quesail/multi_query.hpp"

#include <QAbstractTableModel>
#include <QHash>
#include <QPointer>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QTableView;
class QThread;
class ResultModel;
class SqlEditor;

namespace quesail::ui {
class Button;
class CheckBox;
class Dialog;
class NumberInput;
class ObjectGrid;
class Select;
class TextInput;
} // namespace quesail::ui

struct MultiQueryTargetRow {
    quesail::MultiQueryTargetSpec spec;
    quesail::MultiQueryPreparedTarget prepared;
    bool hasPrepared = false;
    bool hasOutcome = false;
    quesail::MultiQueryTargetOutcome outcome;
    quesail::MultiQueryTargetState liveState = quesail::MultiQueryTargetState::Pending;
    quesail::Cancellation targetCancel;
};

class MultiQueryTargetModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column {
        ColCheck = 0,
        ColConnection,
        ColDriver,
        ColDatabase,
        ColSchema,
        ColSqlStatus,
        ColAllowReadOnlyWrite,
        ColCount
    };

    explicit MultiQueryTargetModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;

    void setRows(QVector<MultiQueryTargetRow> rows);
    void setFilter(const QString &text, std::optional<quesail::ConnectionEnvironment> envFilter = std::nullopt);
    const QVector<MultiQueryTargetRow> &rows() const { return rows_; }
    QVector<MultiQueryTargetRow> &mutableRows() { return rows_; }
    int visibleCount() const { return visibleIndices_.size(); }
    int sourceRowForVisible(int visibleRow) const;
    int visibleRowForTargetId(const QString &targetId) const;
    void notifyTargetChanged(int sourceRow);
    void notifyAllChanged();

signals:
    void targetsEdited();

private:
    void rebuildVisible();

    QVector<MultiQueryTargetRow> rows_;
    QVector<int> visibleIndices_;
    QString filterText_;
    std::optional<quesail::ConnectionEnvironment> envFilter_;
};

class MultiQuerySummaryModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column {
        ColConnection = 0,
        ColDriver,
        ColNamespace,
        ColState,
        ColElapsed,
        ColRows,
        ColAffected,
        ColMessage,
        ColCount
    };

    explicit MultiQuerySummaryModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

    void setOutcomes(QVector<quesail::MultiQueryTargetOutcome> outcomes);
    const QVector<quesail::MultiQueryTargetOutcome> &outcomes() const { return outcomes_; }

private:
    QVector<quesail::MultiQueryTargetOutcome> outcomes_;
};

class MultiQueryDiffSummaryModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    explicit MultiQueryDiffSummaryModel(QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    void setSummary(quesail::MultiQueryDiffSummary summary);
    const quesail::MultiQueryDiffSummary &summary() const { return summary_; }

private:
    quesail::MultiQueryDiffSummary summary_;
};

class MultiQueryDiffDetailModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    explicit MultiQueryDiffDetailModel(QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    void setEntries(QVector<quesail::MultiQueryDiffEntry> entries);

private:
    QVector<quesail::MultiQueryDiffEntry> entries_;
};

class MultiQueryPane final : public WorkspacePane {
    Q_OBJECT

public:
    using AuthenticateFn = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;
    using OpenSqlFn = std::function<void(const QString &profileId, const QString &sql,
                                         const QString &database, const QString &schema)>;
    using CachedNamespacesFn = std::function<QVector<quesail::CatalogNode>(const QString &profileId)>;

    MultiQueryPane(const QVector<quesail::ConnectionProfile> *profiles,
                   AuthenticateFn authenticate,
                   OpenSqlFn openSql,
                   CachedNamespacesFn cachedNamespaces = {},
                   QString presetsFilePath = {},
                   QWidget *parent = nullptr);
    ~MultiQueryPane() override;

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;
    void refreshConnections();

    quesail::MultiQueryOptions currentOptions() const;
    void applyExpandedScopesForProfile(const QString &profileId,
                                       const QVector<quesail::MultiQueryNamespaceEntry> &entries,
                                       bool autoEnableAdded = true);
    QString duplicateTargetRow(const QString &targetId);
    void removeTargetRow(const QString &targetId);
    void collapseExpandedTargets(const QString &profileId);
    MultiQueryTargetModel *targetModel() const { return targetModel_; }
    MultiQuerySummaryModel *summaryModel() const { return summaryModel_; }
    ResultModel *perTargetResultModel() const { return perTargetResultModel_; }
    ResultModel *unifiedResultModel() const { return unifiedResultModel_; }
    MultiQueryDiffSummaryModel *diffSummaryModel() const { return diffSummaryModel_; }

public slots:
    void previewConversion();
    void executeAll();
    void retryFailed();
    void stopExecution();

private:
    void buildUi();
    void loadPresets();
    void refreshPresetCombo();
    void saveCurrentPreset();
    void applySelectedPreset();
    void deleteSelectedPreset();
    void populateSourceDialects();
    void selectTargetsNonProduction();
    void selectAllTargets(bool checked);
    void onTargetFilterChanged();
    void onTargetRowSelected(const QModelIndex &current);
    void onTargetContextMenu(const QPoint &pos);
    void openScopeExpansionDialog(const QString &profileIdOverride = {});
    void onSourceDialectChanged();
    void syncOverrideEditorFromSelection();
    void saveTargetOverride();
    void clearTargetOverride();
    void applyOverrideToSameDialect();
    void launchBatch(const QSet<QString> &onlyTargetIds);
    void retrySingleTarget(const QString &targetId);
    void cancelSingleTarget(const QString &targetId);
    void onSummaryRowSelected(const QModelIndex &current);
    void onSummaryCellClicked(const QModelIndex &index);
    void onSummaryContextMenu(const QPoint &pos);
    void showSummaryMessageDetail(int row);
    void copySummaryRowMessage(int row);
    void buildPerTargetOutputWidgets(QWidget *perTargetPage);
    void copyPerTargetErrorText();
    void refreshPerTargetOutput();
    void refreshUnifiedOutput();
    void refreshDiffOutput();
    void exportResults();
    void updateActionStates();
    void applyThemeStyling();

    std::optional<quesail::ConnectionProfile> findProfile(const QString &profileId) const;
    QString selectedTargetId() const;
    int targetRowIndexById(const QString &targetId) const;

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    AuthenticateFn authenticate_;
    OpenSqlFn openSql_;
    CachedNamespacesFn cachedNamespaces_;
    QString presetsFilePath_;
    QVector<quesail::MultiQueryPreset> presets_;

    quesail::ui::Button *runButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;
    quesail::ui::Button *retryFailedButton_ = nullptr;
    quesail::ui::Button *previewButton_ = nullptr;
    quesail::ui::Button *exportButton_ = nullptr;
    quesail::ui::Select *sourceDialectSelect_ = nullptr;
    quesail::ui::CheckBox *readOnlyGuardCheck_ = nullptr;
    quesail::ui::CheckBox *autoConvertCheck_ = nullptr;
    quesail::ui::CheckBox *allowDegradedCheck_ = nullptr;
    quesail::ui::CheckBox *perTargetTxCheck_ = nullptr;
    quesail::ui::CheckBox *failFastCheck_ = nullptr;
    quesail::ui::NumberInput *concurrencySpin_ = nullptr;
    quesail::ui::NumberInput *perConnConcurrencySpin_ = nullptr;
    quesail::ui::CheckBox *reuseSessionCheck_ = nullptr;
    quesail::ui::NumberInput *rowLimitSpin_ = nullptr;
    quesail::ui::Select *presetSelect_ = nullptr;
    quesail::ui::Button *savePresetButton_ = nullptr;
    quesail::ui::Button *deletePresetButton_ = nullptr;

    quesail::ui::TextInput *targetFilterInput_ = nullptr;
    quesail::ui::CheckBox *crossProjectCheck_ = nullptr;
    quesail::ui::Select *envFilterSelect_ = nullptr;
    quesail::ui::Button *expandScopesButton_ = nullptr;
    quesail::ui::Button *selectNonProdButton_ = nullptr;
    quesail::ui::Button *clearSelectionButton_ = nullptr;
    QTableView *targetsTable_ = nullptr;
    MultiQueryTargetModel *targetModel_ = nullptr;

    QTabWidget *editorTabs_ = nullptr;
    SqlEditor *masterEditor_ = nullptr;
    QLabel *overrideTargetLabel_ = nullptr;
    QLabel *overrideStatusLabel_ = nullptr;
    SqlEditor *overrideEditor_ = nullptr;
    quesail::ui::Button *saveOverrideButton_ = nullptr;
    quesail::ui::Button *clearOverrideButton_ = nullptr;
    quesail::ui::Button *applySameDialectButton_ = nullptr;

    QTabWidget *outputTabs_ = nullptr;
    QTableView *summaryTable_ = nullptr;
    MultiQuerySummaryModel *summaryModel_ = nullptr;
    quesail::ui::Select *perTargetSelect_ = nullptr;
    quesail::ui::Select *perTargetResultSetSelect_ = nullptr;
    QStackedWidget *perTargetStack_ = nullptr;
    QFrame *perTargetErrorPage_ = nullptr;
    QLabel *perTargetErrorHeader_ = nullptr;
    QLabel *perTargetErrorCopiedHint_ = nullptr;
    QPlainTextEdit *perTargetErrorView_ = nullptr;
    quesail::ui::Button *perTargetCopyErrorBtn_ = nullptr;
    quesail::ui::Button *perTargetErrorCopyBtn_ = nullptr;
    quesail::ui::ObjectGrid *perTargetGrid_ = nullptr;
    ResultModel *perTargetResultModel_ = nullptr;
    QLabel *perTargetMessageLabel_ = nullptr;
    QPointer<quesail::ui::Dialog> summaryDetailDialog_;
    QLabel *summaryDetailMetaLabel_ = nullptr;
    QLabel *summaryDetailCopiedHint_ = nullptr;
    QPlainTextEdit *summaryDetailView_ = nullptr;
    QString summaryDetailTargetId_;

    quesail::ui::CheckBox *caseInsensitiveMergeCheck_ = nullptr;
    quesail::ui::ObjectGrid *unifiedGrid_ = nullptr;
    ResultModel *unifiedResultModel_ = nullptr;
    QLabel *unifiedStatusLabel_ = nullptr;

    quesail::ui::Select *diffBaselineSelect_ = nullptr;
    QLabel *diffSummaryLabel_ = nullptr;
    QTableView *diffSummaryTable_ = nullptr;
    MultiQueryDiffSummaryModel *diffSummaryModel_ = nullptr;
    QTableView *diffDetailTable_ = nullptr;
    MultiQueryDiffDetailModel *diffDetailModel_ = nullptr;

    QLabel *statusLabel_ = nullptr;

    QHash<QString, quesail::MultiQueryTargetOutcome> latestOutcomes_;
    quesail::QueryResult latestUnified_;
    quesail::MultiQueryDiffSummary latestDiff_;
    QString lastSelectedTargetId_;
    bool running_ = false;
    bool externalBusy_ = false;
    quesail::Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
};
