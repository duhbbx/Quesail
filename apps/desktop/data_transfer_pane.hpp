#pragma once

#include "workspace_pane.hpp"
#include "quesail/data_transfer.hpp"
#include <QPointer>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QSplitter;
class QTabWidget;
class QTableView;
class QThread;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

class DataTransferPane final : public WorkspacePane {
    Q_OBJECT

public:
    DataTransferPane(const QVector<quesail::ConnectionProfile> *profiles,
                     std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
                     QWidget *parent = nullptr);
    ~DataTransferPane() override;

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;
    void refreshConnections();
    void setSourceSelection(const QString &profileId, const QString &schema = {});
    void setTargetSelection(const QString &profileId, const QString &schema = {});

private:
    class TablePlanModel;
    class ColumnMappingModel;
    class TransferReportModel;
    enum class Side { Source, Target };

    void populateConnections();
    void onConnectionChanged(Side side);
    void swapSides();
    void startPlan();
    void startTransfer();
    void stopOperation();
    void selectAllTables(bool checked);
    void onTableSelectionChanged();
    void refreshDdlPreview();
    void copyDdl();
    void updateSummaryBadges();
    void updateActionStates();

    std::optional<quesail::ConnectionProfile> findProfile(const QString &profileId) const;
    std::optional<quesail::ConnectionProfile> authenticateProfile(const QString &profileId);
    QString currentProfileId(Side side) const;
    QString defaultSchemaForProfile(const quesail::ConnectionProfile &profile) const;
    quesail::DataTransferMode currentMode() const;
    quesail::DataTransferConflict currentConflict() const;

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate_;

    QFrame *topCard_ = nullptr;
    quesail::ui::Select *sourceConnSelect_ = nullptr;
    quesail::ui::TextInput *sourceSchemaInput_ = nullptr;
    quesail::ui::Button *swapButton_ = nullptr;
    quesail::ui::Select *targetConnSelect_ = nullptr;
    quesail::ui::TextInput *targetSchemaInput_ = nullptr;

    quesail::ui::Select *modeSelect_ = nullptr;
    quesail::ui::Select *conflictSelect_ = nullptr;
    quesail::ui::NumberInput *batchSizeInput_ = nullptr;
    quesail::ui::PushButton *planButton_ = nullptr;
    quesail::ui::PushButton *runButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;

    QLabel *tableCountBadge_ = nullptr;
    QLabel *selectedCountBadge_ = nullptr;
    QLabel *dialectBadge_ = nullptr;
    quesail::ui::Button *selectAllButton_ = nullptr;
    quesail::ui::Button *deselectAllButton_ = nullptr;

    QSplitter *mainSplitter_ = nullptr;
    QTableView *tableListView_ = nullptr;
    TablePlanModel *tableModel_ = nullptr;

    QTabWidget *rightTabs_ = nullptr;
    QTableView *mappingTableView_ = nullptr;
    ColumnMappingModel *mappingModel_ = nullptr;
    quesail::ui::CheckBox *showAllDdlCheck_ = nullptr;
    quesail::ui::Button *copyDdlButton_ = nullptr;
    QPlainTextEdit *ddlPreview_ = nullptr;
    QTableView *reportTableView_ = nullptr;
    TransferReportModel *reportModel_ = nullptr;

    QFrame *progressCard_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QLabel *progressLabel_ = nullptr;

    bool busy_ = false;
    bool externalBusy_ = false;
    QString lastAutoSourceSchema_;
    QString lastAutoTargetSchema_;

    quesail::Cancellation activeCancel_;
    QPointer<QThread> activeThread_;

    quesail::DataTransferPlan currentPlan_;
    quesail::DataTransferReport lastReport_;
    std::optional<quesail::ConnectionProfile> lastSourceProfile_;
    std::optional<quesail::ConnectionProfile> lastTargetProfile_;
};
