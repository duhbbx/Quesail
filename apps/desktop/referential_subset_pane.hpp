// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "workspace_pane.hpp"
#include "quesail/referential_subset.hpp"

#include <QPointer>
#include <QString>
#include <QVector>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableWidget;
class SqlReadOnlyView;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class ScopeCascadeController;
class Select;
class TextInput;
} // namespace quesail::ui

class ReferentialSubsetPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit ReferentialSubsetPane(
        const QVector<quesail::ConnectionProfile> &profiles,
        const QString &initialProfileId = {},
        const QString &initialDatabase = {},
        const QString &initialSchema = {},
        const QString &initialTable = {},
        QWidget *parent = nullptr);
    ~ReferentialSubsetPane() override;

    QJsonObject sessionState() const override;
    void setCachedNamespacesProvider(std::function<QVector<quesail::CatalogNode>(const QString &)> fn);

signals:
    void openSqlInEditor(const QString &sql,
                         const QString &profileId,
                         const QString &database,
                         const QString &schema);

private:
    enum class OutputMode {
        SqliteFile = 0,
        SqlScript = 1,
        TargetConnection = 2
    };

    void buildUi();
    void applyThemeStyles();
    void populateProfiles(const QString &initialProfileId,
                          const QString &initialDatabase,
                          const QString &initialSchema,
                          const QString &initialTable);
    void onSourceProfileChanged();
    void onOutputModeChanged();
    void loadSchemaAsync(bool silent = false);
    void generatePlan();
    void populatePlanTable();
    void populateMaskRulesTable();
    void refreshMaskPreviews();
    void chooseOutputPath();
    void regenerateSalt();
    void startExtraction();
    void cancelOperation();
    void openExportedSqlInEditor();
    void applyExecutionReport(const quesail::SubsetExecutionReport &report);
    void setBusyState(bool busy);
    void updateActionStates();
    void updateFkBadge(bool hasRun, bool passed, int violationCount);

    quesail::ConnectionProfile findProfileById(const QString &id, bool *found = nullptr) const;
    quesail::SubsetExtractionConfig buildConfigFromUi() const;
    QStringList collectDisabledTables() const;
    QVector<quesail::SubsetColumnMaskRule> collectMaskRules() const;
    OutputMode currentOutputMode() const;

    QVector<quesail::ConnectionProfile> profiles_;
    QVector<quesail::TableDefinition> loadedTables_;
    quesail::SubsetPlan currentPlan_;
    QVector<quesail::SubsetColumnMaskRule> currentMaskRules_;
    quesail::SubsetExecutionReport lastReport_;
    quesail::Cancellation activeCancel_;
    bool hasExecuted_ = false;
    bool busy_ = false;
    bool updatingMaskTable_ = false;
    QString pendingInitialTable_;
    std::function<QVector<quesail::CatalogNode>(const QString &)> cachedNamespaces_;
    quesail::ui::ScopeCascadeController *scopeCascade_ = nullptr;
    QString lastAutoSchemaKey_;

    QFrame *configCard_ = nullptr;
    QFrame *planCard_ = nullptr;
    QFrame *maskCard_ = nullptr;
    QFrame *outputCard_ = nullptr;
    QSplitter *middleSplitter_ = nullptr;

    quesail::ui::Select *sourceProfileSelect_ = nullptr;
    quesail::ui::Select *databaseInput_ = nullptr;
    quesail::ui::Select *schemaInput_ = nullptr;
    quesail::ui::Select *seedTableSelect_ = nullptr;
    quesail::ui::TextInput *whereInput_ = nullptr;
    quesail::ui::NumberInput *maxSeedRowsSpin_ = nullptr;
    quesail::ui::NumberInput *maxRowsPerTableSpin_ = nullptr;
    quesail::ui::NumberInput *maxDepthSpin_ = nullptr;
    quesail::ui::CheckBox *pullParentsCheck_ = nullptr;
    quesail::ui::CheckBox *pullChildrenCheck_ = nullptr;
    quesail::ui::TextInput *saltInput_ = nullptr;
    quesail::ui::Button *randomSaltBtn_ = nullptr;
    quesail::ui::Button *generatePlanBtn_ = nullptr;
    QLabel *schemaStatusLabel_ = nullptr;

    QTableWidget *planTable_ = nullptr;
    QTableWidget *maskTable_ = nullptr;

    quesail::ui::Select *outputModeSelect_ = nullptr;
    quesail::ui::TextInput *outputPathInput_ = nullptr;
    quesail::ui::Button *browseOutputBtn_ = nullptr;
    quesail::ui::Select *targetProfileSelect_ = nullptr;
    quesail::ui::Button *runBtn_ = nullptr;
    quesail::ui::Button *cancelBtn_ = nullptr;
    quesail::ui::Button *openSqlBtn_ = nullptr;

    QLabel *progressLabel_ = nullptr;
    QLabel *fkBadgeLabel_ = nullptr;
    QLabel *summaryLabel_ = nullptr;

    QTabWidget *resultTabs_ = nullptr;
    QTableWidget *statsTable_ = nullptr;
    SqlReadOnlyView *sqlPreview_ = nullptr;
    QPlainTextEdit *warningsView_ = nullptr;
};
