// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/emqx_client.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class PushButton;
class SingleLineStatusLabel;
class TextInput;

class EmqxWorkbenchPane final : public QWidget {
    Q_OBJECT
public:
    explicit EmqxWorkbenchPane(const quesail::ConnectionProfile &profile,
                               QWidget *parent = nullptr);
    ~EmqxWorkbenchPane() override;

    void refreshAll();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QLabel *engineBadge() const { return engineBadge_; }
    TextInput *filterInput() const { return filterInput_; }
    PushButton *refreshButton() const { return refreshBtn_; }
    PushButton *kickButton() const { return kickBtn_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }
    QTabWidget *tabs() const { return tabs_; }
    QTableWidget *clientsTable() const { return clientsTable_; }
    QTableWidget *subsTable() const { return subsTable_; }
    QTableWidget *rulesTable() const { return rulesTable_; }
    QTableWidget *bridgesTable() const { return bridgesTable_; }
    QTableWidget *nodesTable() const { return nodesTable_; }
    QPlainTextEdit *detailEdit() const { return detailEdit_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void applyThemeVisuals();
    void recolorTableStates();
    void applyFilter();
    void populateClientsTable(const QString &needle);
    void populateSubsTable(const QString &needle);
    void populateRulesTable(const QString &needle);
    void populateBridgesTable(const QString &needle);
    void populateNodesTable(const QString &needle);
    void updateTabLabels();
    void updateDetailFromCurrentSelection();
    void updateActionButtons();
    void onKickClientClicked();
    void setStatus(const QString &message, const QString &tone = {});
    QString selectedClientId() const;
    QString activeSelectedRawJson() const;

    quesail::ConnectionProfile profile_;
    quesail::EmqxSnapshot snapshot_;
    QVector<quesail::EmqxClientInfo> visibleClients_;
    QVector<quesail::EmqxSubscriptionInfo> visibleSubs_;
    QVector<quesail::EmqxRuleInfo> visibleRules_;
    QVector<quesail::EmqxBridgeInfo> visibleBridges_;
    QVector<quesail::EmqxNodeInfo> visibleNodes_;

    quint64 snapshotGen_ = 0;
    bool mutating_ = false;

    QLabel *engineBadge_ = nullptr;
    TextInput *filterInput_ = nullptr;
    PushButton *refreshBtn_ = nullptr;
    PushButton *kickBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    QTabWidget *tabs_ = nullptr;
    QTableWidget *clientsTable_ = nullptr;
    QTableWidget *subsTable_ = nullptr;
    QTableWidget *rulesTable_ = nullptr;
    QTableWidget *bridgesTable_ = nullptr;
    QTableWidget *nodesTable_ = nullptr;
    QLabel *detailHeader_ = nullptr;
    QPlainTextEdit *detailEdit_ = nullptr;
};

} // namespace quesail::ui
