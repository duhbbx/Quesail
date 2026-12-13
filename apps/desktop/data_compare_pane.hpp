#pragma once

#include "workspace_pane.hpp"
#include "quesail/data_compare.hpp"
#include <functional>
#include <optional>

class QButtonGroup;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QTableView;
class QTableWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class Select;
class TextInput;
}

class DataComparePane final : public WorkspacePane {
    Q_OBJECT

public:
    DataComparePane(const QVector<quesail::ConnectionProfile> *profiles,
                    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
                    QWidget *parent = nullptr);
    ~DataComparePane() override;

    struct SideBySideFieldDiff {
        QString column;
        QString sourceValue;
        QString targetValue;
        quesail::DataRowDiffKind rowKind = quesail::DataRowDiffKind::Identical;
        bool changed = false;
    };

    static QVector<SideBySideFieldDiff> buildRowSideBySideDiff(
        const quesail::DataCompareResult &result, int diffIndex, bool onlyChanged = false);

    QJsonObject sessionState() const override { return {}; }

private:
    class DiffTableModel;
    enum class Side { Source, Target };
    enum class DiffFilter { AllDiffs, OnlyInSource, OnlyInTarget, Different, Identical };

    void populateConnections();
    void onConnectionChanged(Side side);
    void onScopeChanged(Side side);
    void loadScopesForSide(Side side, const quesail::ConnectionProfile &profile);
    void loadTablesForSide(Side side, const quesail::ConnectionProfile &profile,
                           const quesail::CatalogNode &scopeNode);
    void startCompare();
    void stopOperation();
    void applyFilter(DiffFilter filter);
    void selectVisibleRows(bool checked);
    void generateSyncSql();
    void copySql();
    void exportSql();
    void applySyncSql();
    void updateActionStates();
    void updateFilterButtons();
    void updateStatsSummary();
    void refreshSideBySideDiff();
    std::optional<quesail::ConnectionProfile> resolveProfile(Side side, const QString &profileId);
    quesail::CatalogNode currentTableNode(Side side) const;
    QString currentProfileId(Side side) const;

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate_;

    quesail::ui::Select *sourceConnection_ = nullptr;
    quesail::ui::Select *sourceScope_ = nullptr;
    quesail::ui::Select *sourceTable_ = nullptr;
    quesail::ui::Select *targetConnection_ = nullptr;
    quesail::ui::Select *targetScope_ = nullptr;
    quesail::ui::Select *targetTable_ = nullptr;

    quesail::ui::TextInput *keyColumnsInput_ = nullptr;
    quesail::ui::CheckBox *caseInsensitiveCheck_ = nullptr;
    quesail::ui::CheckBox *nullEqualsEmptyCheck_ = nullptr;
    quesail::ui::CheckBox *trimStringsCheck_ = nullptr;
    quesail::ui::Button *compareButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;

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

    QPlainTextEdit *sqlPreview_ = nullptr;
    quesail::ui::Button *generateSqlButton_ = nullptr;
    quesail::ui::Button *copySqlButton_ = nullptr;
    quesail::ui::Button *exportSqlButton_ = nullptr;
    quesail::ui::Button *applySyncButton_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    std::optional<quesail::ConnectionProfile> sourceAuthProfile_;
    std::optional<quesail::ConnectionProfile> targetAuthProfile_;
    quint64 sourceScopeGen_ = 0;
    quint64 targetScopeGen_ = 0;
    quint64 sourceTableGen_ = 0;
    quint64 targetTableGen_ = 0;
    quesail::Cancellation sourceLoadCancel_;
    quesail::Cancellation targetLoadCancel_;
    quesail::Cancellation activeCancel_;
    bool busy_ = false;

    quesail::DataCompareResult compareResult_;
    std::optional<quesail::ConnectionProfile> lastTargetProfile_;
    quesail::CatalogNode lastTargetTable_;
    QStringList generatedStatements_;
    DiffFilter currentFilter_ = DiffFilter::AllDiffs;
};
