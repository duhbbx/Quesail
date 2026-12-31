// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/bi_dashboard.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

class QFrame;
class QGridLayout;
class QHBoxLayout;
class QLabel;
class QMenu;
class QScrollArea;
class QTableView;
class QTimer;
class ChartViewWidget;
class ResultModel;

namespace quesail::ui {
class Button;
class Select;
} // namespace quesail::ui

class BiDashboardPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit BiDashboardPane(const QString &storagePath = {}, QWidget *parent = nullptr);
    ~BiDashboardPane() override;

    std::function<QVector<quesail::ConnectionProfile>()> connectionsProvider;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticatedProfileProvider;
    std::function<QStringList(const QString &connId)> cachedDatabasesProvider;
    std::function<QStringList(const QString &connId, const QString &database)> cachedSchemasProvider;
    std::function<std::optional<quesail::ConnectionProfile>(const QString &connId)> silentProfileProvider;
    std::function<void(const QString &connId, const QString &database, const QString &schema,
                       const QString &sql, const QString &title)> openSqlInQueryHandler;
    std::function<void(const QString &prompt)> aiPromptHandler;

    QJsonObject sessionState() const override;

    void setDashboards(const QVector<quesail::BiDashboard> &dashboards);
    void reloadFromDiskAndSelect(const QString &dashboardId);
    QVector<quesail::BiDashboard> dashboards() const { return dashboards_; }
    void refreshAllCards();
    void setPresentationMode(bool enabled);
    bool isPresentationMode() const { return presentationMode_; }
    QString storagePath() const { return storagePath_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    struct CardWidgetRef {
        QFrame *frame = nullptr;
        QWidget *header = nullptr;
        QLabel *typeBadge = nullptr;
        QLabel *titleLabel = nullptr;
        QLabel *statusBadge = nullptr;
        QLabel *errorLabel = nullptr;
        quesail::ui::Button *moveUpButton = nullptr;
        quesail::ui::Button *moveDownButton = nullptr;
        quesail::ui::Button *openSqlButton = nullptr;
        quesail::ui::Button *editButton = nullptr;
        quesail::ui::Button *refreshButton = nullptr;
        quesail::ui::Button *removeButton = nullptr;
        ChartViewWidget *chartView = nullptr;
        QTableView *tableView = nullptr;
        ResultModel *tableModel = nullptr;
        QLabel *markdownView = nullptr;
    };

    struct WorkerHandle {
        quesail::Cancellation cancel;
        std::shared_ptr<std::atomic_bool> finished;
        std::thread thread;
    };

    void loadInitialDashboards();
    void saveDashboardsToDisk();
    void populateDashboardSelect();
    void selectDashboardById(const QString &dashboardId);
    void rebuildHeroAndFilterBar();
    void rebuildCardsGrid();
    void applyHeroThemeStyles();

    quesail::BiDashboard *activeDashboard();
    const quesail::BiDashboard *activeDashboard() const;
    quesail::BiDashboardCard *findCard(const QString &cardId);
    QString connectionDisplayName(const QString &connectionId) const;

    void createNewDashboard();
    void editDashboardSettings();
    void openTemplatesDialog();
    void addCard(quesail::BiCardType defaultType = quesail::BiCardType::Chart);
    void editCard(const QString &cardId);
    void moveCard(const QString &cardId, int delta);
    void openCardSqlInQuery(const QString &cardId);
    void removeCard(const QString &cardId);
    void refreshCard(const QString &cardId);
    void togglePauseRefresh();
    void exportHtmlReport();
    void exportPngSnapshot();

    void onCardQueryFinished(const QString &cardId, quint64 generation,
                             const quesail::QueryResult &result, const QString &error);
    void setCardBadge(QLabel *badge, const QString &text, const QString &kind);
    void updatePaneStatus();
    void reapFinishedWorkers();
    void onAutoRefreshTick();

    QString storagePath_;
    QVector<quesail::BiDashboard> dashboards_;
    QString currentDashboardId_;
    bool presentationMode_ = false;
    qint64 lastRefreshAllMs_ = 0;

    QHash<QString, CardWidgetRef> cardWidgets_;
    QHash<QString, quesail::QueryResult> cardResults_;
    QHash<QString, quesail::Cancellation> cardCancellations_;
    QHash<QString, quint64> cardGenerations_;
    QHash<QString, qint64> cardLastRefreshMs_;
    std::vector<WorkerHandle> workers_;

    QWidget *toolbar_ = nullptr;
    QWidget *presentationBar_ = nullptr;
    QLabel *presentationTitle_ = nullptr;
    quesail::ui::Select *dashboardSelect_ = nullptr;
    quesail::ui::Button *newDashboardButton_ = nullptr;
    quesail::ui::Button *settingsButton_ = nullptr;
    quesail::ui::Button *addCardButton_ = nullptr;
    quesail::ui::Button *templatesButton_ = nullptr;
    quesail::ui::Button *refreshAllButton_ = nullptr;
    quesail::ui::Button *pauseRefreshButton_ = nullptr;
    quesail::ui::Button *presentButton_ = nullptr;
    quesail::ui::Button *exportButton_ = nullptr;
    QMenu *exportMenu_ = nullptr;
    QLabel *statusBadge_ = nullptr;

    QFrame *heroBanner_ = nullptr;
    QLabel *heroTitle_ = nullptr;
    QLabel *heroDesc_ = nullptr;
    QLabel *heroMeta_ = nullptr;
    QFrame *filterBar_ = nullptr;
    QHBoxLayout *filterRow_ = nullptr;

    QScrollArea *scrollArea_ = nullptr;
    QWidget *gridHost_ = nullptr;
    QGridLayout *gridLayout_ = nullptr;
    QTimer *autoRefreshTimer_ = nullptr;
};
