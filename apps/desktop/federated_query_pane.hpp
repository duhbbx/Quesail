#pragma once

#include "workspace_pane.hpp"
#include "quesail/types.hpp"
#include <QPointer>
#include <functional>
#include <optional>

class ChartViewWidget;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableView;
class QTableWidget;
class QThread;
class ResultModel;

namespace quesail::ui {
class Button;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

class FederatedQueryPane final : public WorkspacePane {
    Q_OBJECT

public:
    FederatedQueryPane(const QVector<quesail::ConnectionProfile> *profiles,
                       std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
                       QWidget *parent = nullptr);
    ~FederatedQueryPane() override;

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;
    void refreshConnections();

private:
    struct BindingDraft {
        QString sourceAlias;
        QString profileId;
        QString schema;
        QString table;
    };

    void addBindingRow(const QString &defaultAlias = {});
    void removeSelectedBindingRow();
    void populateConnectionCombo(quesail::ui::Select *combo, const QString &selectedProfileId = {});
    void onRowConnectionChanged(int row);
    QString nextSourceAlias() const;
    QString defaultSchemaForProfile(const quesail::ConnectionProfile &profile) const;
    std::optional<quesail::ConnectionProfile> findProfile(const QString &profileId) const;
    std::optional<quesail::ConnectionProfile> authenticateProfile(const QString &profileId);

    void runFederatedQuery();
    void stopFederatedQuery();
    void updateActionStates();

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate_;

    QFrame *topCard_ = nullptr;
    QTableWidget *bindingsTable_ = nullptr;
    quesail::ui::Button *addBindingButton_ = nullptr;
    quesail::ui::Button *removeBindingButton_ = nullptr;

    QSplitter *mainSplitter_ = nullptr;
    QPlainTextEdit *sqlEditor_ = nullptr;
    quesail::ui::Button *runButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QTabWidget *outputTabs_ = nullptr;
    QTableView *resultTable_ = nullptr;
    ResultModel *resultModel_ = nullptr;
    ChartViewWidget *chartView_ = nullptr;

    bool busy_ = false;
    bool externalBusy_ = false;
    quesail::Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
};
