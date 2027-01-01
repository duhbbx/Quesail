// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/database_clone.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QTimer>
#include <functional>

class QButtonGroup;
class QFrame;
class QLabel;
class QTableWidget;
class QToolButton;

namespace quesail::ui {

class DatabaseCopyDialog final : public QDialog {
    Q_OBJECT

public:
    enum class ResultAction {
        Cancelled = 0,
        DirectClone = 1,
        OpenCrossDialectMigration = 2
    };

    DatabaseCopyDialog(const QVector<ConnectionProfile> &profiles,
                       const QString &sourceProfileId,
                       const CatalogNode &sourceNode,
                       QWidget *parent = nullptr);
    ~DatabaseCopyDialog() override;

    ResultAction resultAction() const { return resultAction_; }
    DatabaseCloneRequest cloneRequest() const { return request_; }
    DatabaseClonePlan currentPlan() const { return currentPlan_; }
    DatabaseCloneMode selectedMode() const;
    QString selectedTargetProfileId() const;
    QString selectedTargetName() const;

    // Optional hook to disable live background checks (existence / tables) in offline tests.
    void setTargetExistCheckEnabled(bool enabled) { existCheckEnabled_ = enabled; }
    void setTableEntries(const QStringList &tables);

protected:
    void changeEvent(QEvent *event) override;

private:
    void buildUi();
    void populateTargetConnections();
    bool targetUsesDatabaseSelector() const;
    QString selectedTargetDatabase() const;
    void syncTargetDatabaseControl(bool resetToDefault = false);
    void fetchTargetDatabasesAsync();
    void applyThemeColors();
    void updatePlanBanner();
    void scheduleTargetExistenceCheck();
    void runTargetExistenceCheck();
    void updateConflictRowState();
    void toggleScopeSection(bool expanded);
    void toggleAdvancedSection(bool expanded);
    void loadSourceTablesIfNeeded();
    void populateTableMapping(const QStringList &tables);
    void refreshTableMappingStyles();
    void resetTargetTableNames();
    void filterTableList(const QString &keyword);
    void onAcceptClicked();
    void onHandoffClicked();
    DatabaseCloneRequest buildCurrentRequest() const;
    const ConnectionProfile *findProfile(const QString &id) const;

    QVector<ConnectionProfile> profiles_;
    QString sourceProfileId_;
    CatalogNode sourceNode_;
    bool isSchemaScope_ = false;
    bool isCqlKeyspace_ = false;
    QString sourceScopeName_;

    ResultAction resultAction_ = ResultAction::Cancelled;
    DatabaseCloneRequest request_;
    DatabaseClonePlan currentPlan_;

    bool existCheckEnabled_ = true;
    bool targetExistsKnown_ = false;
    bool targetExists_ = false;
    QTimer existDebounce_;
    quint64 existGen_ = 0;
    Cancellation existCancel_;

    bool tablesLoaded_ = false;
    bool tablesLoading_ = false;
    bool updatingTableItems_ = false;
    quint64 targetDbFetchGen_ = 0;
    Cancellation tablesCancel_;
    QStringList loadedTables_;

    // UI widgets
    QLabel *sourceLabel_ = nullptr;
    Select *targetConnSelect_ = nullptr;
    QLabel *targetDbLabel_ = nullptr;
    Select *targetDbSelect_ = nullptr;
    TextInput *targetNameInput_ = nullptr;
    QLabel *targetStatusLabel_ = nullptr;
    QWidget *conflictRow_ = nullptr;
    Select *conflictPolicySelect_ = nullptr;

    QWidget *modeWrap_ = nullptr;
    QButtonGroup *modeGroup_ = nullptr;
    PushButton *modeSchemaDataBtn_ = nullptr;
    PushButton *modeSchemaOnlyBtn_ = nullptr;
    PushButton *modeDataOnlyBtn_ = nullptr;

    QFrame *strategyCard_ = nullptr;
    QLabel *strategyTitleLabel_ = nullptr;
    QLabel *strategyDetailLabel_ = nullptr;
    QFrame *prodWarningCard_ = nullptr;
    QLabel *prodWarningLabel_ = nullptr;

    QToolButton *scopeToggleBtn_ = nullptr;
    QWidget *scopePanel_ = nullptr;
    CheckBox *chkTables_ = nullptr;
    CheckBox *chkViews_ = nullptr;
    CheckBox *chkRoutines_ = nullptr;
    CheckBox *chkTriggers_ = nullptr;
    CheckBox *chkEvents_ = nullptr;
    CheckBox *chkSequences_ = nullptr;
    TextInput *tableSearchInput_ = nullptr;
    Button *selectAllTablesBtn_ = nullptr;
    Button *clearAllTablesBtn_ = nullptr;
    Button *resetTableNamesBtn_ = nullptr;
    QTableWidget *tableMappingWidget_ = nullptr;
    QLabel *tableStatusLabel_ = nullptr;

    QToolButton *advToggleBtn_ = nullptr;
    QWidget *advPanel_ = nullptr;
    CheckBox *chkStripDefiner_ = nullptr;
    CheckBox *chkSyncSequences_ = nullptr;
    CheckBox *chkContinueOnError_ = nullptr;
    CheckBox *chkTryPgTemplate_ = nullptr;
    QLabel *concurrencyLabel_ = nullptr;
    NumberInput *concurrencySpin_ = nullptr;

    Button *handoffButton_ = nullptr;
    Button *cancelButton_ = nullptr;
    PushButton *primaryButton_ = nullptr;
};

} // namespace quesail::ui
