// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/obs_ops_client.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QVector>
#include <QWidget>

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

class ObsOpsWorkbenchPane final : public QWidget {
    Q_OBJECT

public:
    explicit ObsOpsWorkbenchPane(const quesail::ConnectionProfile &profile,
                                 QWidget *parent = nullptr);
    ~ObsOpsWorkbenchPane() override;

    void refreshAll();
    void exportGrafanaDashboardJson();
    void openCreateSilenceDialog();
    void expireSelectedSilence();
    void updateSelectedSentryIssueStatus(const QString &status);

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QLabel *engineBadge() const { return engineBadge_; }
    QLabel *endpointLabel() const { return endpointLabel_; }
    QTableWidget *primaryTable() const { return primaryTable_; }
    QTableWidget *secondaryTable() const { return secondaryTable_; }
    QTableWidget *tertiaryTable() const { return tertiaryTable_; }
    QPlainTextEdit *detailEdit() const { return detailEdit_; }
    TextInput *filterInput() const { return filterInput_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void setupAlertmanagerViews(QWidget *container);
    void setupGrafanaViews(QWidget *container);
    void setupSentryViews(QWidget *container);
    void setupPyroscopeViews(QWidget *container);
    void applyThemeStyles();
    void updateActionStates();
    void setStatus(const QString &text, const QString &tone);
    QString engineDisplayName() const;
    QString filterText() const;

    // Alertmanager
    void refreshAlertmanager();
    void populateAlertmanagerTables();
    void showAlertmanagerDetail();

    // Grafana
    void refreshGrafana();
    void populateGrafanaTables();
    void loadSelectedGrafanaDashboard();
    void showGrafanaDetail();

    // Sentry
    void refreshSentryProjects();
    void loadSentryIssuesForSelectedProject();
    void loadSentryEventsForSelectedIssue();
    void populateSentryProjectsTable();
    void populateSentryIssuesTable();
    void populateSentryEventsTable();
    void showSentryDetail();

    // Pyroscope
    void refreshPyroscopeApps();
    void loadPyroscopeRenderForSelectedApp();
    void populatePyroscopeAppsTable();
    void populatePyroscopeTopFunctionsTable();
    void showPyroscopeDetail();

    // Generic helpers
    void applyFilter();
    QString selectedItemRawJson(QTableWidget *table) const;

    quesail::ConnectionProfile profile_;
    bool loading_ = false;
    bool subLoading_ = false;
    quint64 requestGen_ = 0;
    quint64 subRequestGen_ = 0;

    // Alertmanager state
    QVector<quesail::AlertmanagerAlert> amAlerts_;
    QVector<quesail::AlertmanagerSilence> amSilences_;

    // Grafana state
    QVector<quesail::GrafanaSearchItem> grafanaItems_;
    QVector<quesail::GrafanaDataSource> grafanaDataSources_;
    QVector<quesail::GrafanaAlertRule> grafanaAlertRules_;
    QString activeGrafanaDashboardUid_;
    QString activeGrafanaDashboardTitle_;
    QByteArray activeGrafanaDashboardJson_;

    // Sentry state
    QVector<quesail::SentryProject> sentryProjects_;
    QVector<quesail::SentryIssue> sentryIssues_;
    QVector<quesail::SentryEvent> sentryEvents_;
    QString activeSentryOrg_;
    QString activeSentryProject_;
    QString activeSentryIssueId_;

    // Pyroscope state
    QVector<quesail::PyroscopeApp> pyroscopeApps_;
    quesail::PyroscopeFlamebearerResult pyroscopeRender_;
    QString activePyroscopeApp_;

    // Top bar widgets
    QLabel *engineBadge_ = nullptr;
    QLabel *endpointLabel_ = nullptr;
    Button *refreshBtn_ = nullptr;
    Button *createSilenceBtn_ = nullptr;
    Button *expireSilenceBtn_ = nullptr;
    Button *exportJsonBtn_ = nullptr;
    Button *resolveIssueBtn_ = nullptr;
    Button *ignoreIssueBtn_ = nullptr;
    Button *reopenIssueBtn_ = nullptr;
    Select *pyroRangeSelect_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    // Main widgets
    TextInput *filterInput_ = nullptr;
    QSplitter *verticalSplitter_ = nullptr;
    QTabWidget *mainTabs_ = nullptr;
    QTableWidget *primaryTable_ = nullptr;
    QTableWidget *secondaryTable_ = nullptr;
    QTableWidget *tertiaryTable_ = nullptr;
    QPlainTextEdit *detailEdit_ = nullptr;
};

} // namespace quesail::ui
