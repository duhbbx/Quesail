// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/api_gateway_client.hpp"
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

class ApiGatewayWorkbenchPane final : public QWidget {
    Q_OBJECT
public:
    explicit ApiGatewayWorkbenchPane(const quesail::ConnectionProfile &profile,
                                     QWidget *parent = nullptr);
    ~ApiGatewayWorkbenchPane() override;

    void refreshAll();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QLabel *engineBadge() const { return engineBadge_; }
    TextInput *filterInput() const { return filterInput_; }
    PushButton *refreshButton() const { return refreshBtn_; }
    PushButton *deleteRouteButton() const { return deleteRouteBtn_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }
    QTabWidget *resourceTabs() const { return resourceTabs_; }
    QTableWidget *routesTable() const { return routesTable_; }
    QTableWidget *servicesTable() const { return servicesTable_; }
    QTableWidget *upstreamsTable() const { return upstreamsTable_; }
    QTableWidget *pluginsTable() const { return pluginsTable_; }
    QTableWidget *consumersTable() const { return consumersTable_; }
    QPlainTextEdit *detailEdit() const { return detailEdit_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void applyThemeVisuals();
    void recolorTableStates();
    void applyFilter();
    void populateRoutesTable(const QString &needle);
    void populateServicesTable(const QString &needle);
    void populateUpstreamsTable(const QString &needle);
    void populatePluginsTable(const QString &needle);
    void populateConsumersTable(const QString &needle);
    void updateTabLabels();
    void updateDetailFromCurrentSelection();
    void updateActionButtons();
    void onDeleteRouteClicked();
    void setStatus(const QString &message, const QString &tone = {});
    QString selectedRouteId(QString *nameOut = nullptr) const;
    QString activeSelectedRawJson() const;

    quesail::ConnectionProfile profile_;
    quesail::ApiGatewaySnapshot snapshot_;
    QVector<quesail::ApiGatewayRoute> visibleRoutes_;
    QVector<quesail::ApiGatewayService> visibleServices_;
    QVector<quesail::ApiGatewayUpstream> visibleUpstreams_;
    QVector<quesail::ApiGatewayPlugin> visiblePlugins_;
    QVector<quesail::ApiGatewayConsumer> visibleConsumers_;

    quint64 snapshotGen_ = 0;
    bool mutating_ = false;

    QLabel *engineBadge_ = nullptr;
    TextInput *filterInput_ = nullptr;
    PushButton *refreshBtn_ = nullptr;
    PushButton *deleteRouteBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    QTabWidget *resourceTabs_ = nullptr;
    QTableWidget *routesTable_ = nullptr;
    QTableWidget *servicesTable_ = nullptr;
    QTableWidget *upstreamsTable_ = nullptr;
    QTableWidget *pluginsTable_ = nullptr;
    QTableWidget *consumersTable_ = nullptr;
    QLabel *detailHeader_ = nullptr;
    QPlainTextEdit *detailEdit_ = nullptr;
};

} // namespace quesail::ui
