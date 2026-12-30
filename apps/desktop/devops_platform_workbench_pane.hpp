// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/devops_platform_client.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class Button;
class Select;
class SingleLineStatusLabel;
class TextInput;

class DevopsPlatformWorkbenchPane final : public QWidget {
    Q_OBJECT

public:
    explicit DevopsPlatformWorkbenchPane(const quesail::ConnectionProfile &profile,
                                         QWidget *parent = nullptr);
    ~DevopsPlatformWorkbenchPane() override;

    void refreshAll();
    void loadSelectedResourceTree();
    void triggerHardRefreshSelected();
    void triggerSyncSelected();
    void searchKeycloakUsers();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    bool isArgoCdMode() const;
    bool isKeycloakMode() const;

    QLabel *engineBadge() const { return engineBadge_; }
    Select *realmSelect() const { return realmSelect_; }
    TextInput *filterInput() const { return filterInput_; }
    Select *syncFilterSelect() const { return syncFilterSelect_; }
    Select *healthFilterSelect() const { return healthFilterSelect_; }
    QTableWidget *primaryTable() const { return primaryTable_; }
    QTableWidget *secondaryTable() const { return secondaryTable_; }
    QTableWidget *rolesTable() const { return rolesTable_; }
    QTableWidget *oidcTable() const { return oidcTable_; }
    QPlainTextEdit *detailEdit() const { return detailEdit_; }
    QTabWidget *modeTabs() const { return modeTabs_; }
    QTabWidget *argoDetailTabs() const { return argoDetailTabs_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }
    Button *refreshBtn() const { return refreshBtn_; }
    Button *hardRefreshBtn() const { return hardRefreshBtn_; }
    Button *syncBtn() const { return syncBtn_; }
    Button *searchUsersBtn() const { return searchUsersBtn_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupArgoCdUi();
    void setupKeycloakUi();
    void applyThemeStyles();
    void recolorTableStates();
    void setStatus(const QString &message, const QString &tone = {});
    void updateActionStates();

    // Argo CD helpers
    void refreshArgoCd();
    void populateArgoAppsTable();
    void populateArgoResourceTreeTable();
    const quesail::ArgoCdApplication *selectedArgoApp() const;
    QString selectedArgoAppName() const;
    void onArgoAppSelectionChanged();
    void executeArgoCdSync(const QString &appName);

    // Keycloak helpers
    void refreshKeycloak(bool reloadRealms);
    void populateKeycloakRealms();
    void populateKeycloakClientsTable();
    void populateKeycloakUsersTable();
    void populateKeycloakRolesTable();
    void populateKeycloakOidcTable();
    QString currentKeycloakRealm() const;
    void updateKeycloakDetailFromActiveTab();
    void applyKeycloakClientRoleFilter();

    quesail::ConnectionProfile profile_;

    // Argo CD state
    QVector<quesail::ArgoCdApplication> argoApps_;
    QVector<quesail::ArgoCdResourceNode> argoResources_;
    QString activeArgoAppName_;
    bool argoAppsLoading_ = false;
    bool argoTreeLoading_ = false;
    bool argoActionBusy_ = false;
    quint64 argoAppsGen_ = 0;
    quint64 argoTreeGen_ = 0;
    quint64 argoActionGen_ = 0;

    // Keycloak state
    QVector<quesail::KeycloakRealmInfo> kcRealms_;
    QVector<quesail::KeycloakClientInfo> kcClients_;
    QVector<quesail::KeycloakUserInfo> kcUsers_;
    QVector<quesail::KeycloakRoleInfo> kcRoles_;
    quesail::KeycloakOidcDiscovery kcOidc_;
    bool kcLoading_ = false;
    bool kcUsersLoading_ = false;
    bool kcPopulatingRealms_ = false;
    quint64 kcGen_ = 0;
    quint64 kcUsersGen_ = 0;

    // Shared widgets
    QLabel *engineBadge_ = nullptr;
    QLabel *serverLabel_ = nullptr;
    Button *refreshBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
    TextInput *filterInput_ = nullptr;
    QTableWidget *primaryTable_ = nullptr;
    QTableWidget *secondaryTable_ = nullptr;
    QPlainTextEdit *detailEdit_ = nullptr;
    QSplitter *mainSplitter_ = nullptr;

    // Argo CD widgets
    Select *syncFilterSelect_ = nullptr;
    Select *healthFilterSelect_ = nullptr;
    Button *hardRefreshBtn_ = nullptr;
    Button *syncBtn_ = nullptr;
    QTabWidget *argoDetailTabs_ = nullptr;

    // Keycloak widgets
    Select *realmSelect_ = nullptr;
    Button *searchUsersBtn_ = nullptr;
    QTabWidget *modeTabs_ = nullptr;
    QTableWidget *rolesTable_ = nullptr;
    QTableWidget *oidcTable_ = nullptr;
};

} // namespace quesail::ui
