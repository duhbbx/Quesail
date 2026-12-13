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
class QLabel;
class QScrollArea;
class QTimer;
class ChartViewWidget;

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

    QJsonObject sessionState() const override;

    void setDashboards(const QVector<quesail::BiDashboard> &dashboards);
    QVector<quesail::BiDashboard> dashboards() const { return dashboards_; }
    void refreshAllCards();

private:
    struct CardWidgetRef {
        QFrame *frame = nullptr;
        QLabel *titleLabel = nullptr;
        QLabel *statusBadge = nullptr;
        QLabel *errorLabel = nullptr;
        quesail::ui::Button *editButton = nullptr;
        quesail::ui::Button *refreshButton = nullptr;
        quesail::ui::Button *removeButton = nullptr;
        ChartViewWidget *chartView = nullptr;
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
    void rebuildCardsGrid();

    quesail::BiDashboard *activeDashboard();
    const quesail::BiDashboard *activeDashboard() const;
    quesail::BiDashboardCard *findCard(const QString &cardId);
    QString connectionDisplayName(const QString &connectionId) const;

    void createNewDashboard();
    void addCard();
    void editCard(const QString &cardId);
    void removeCard(const QString &cardId);
    void refreshCard(const QString &cardId);
    void exportHtmlReport();

    void onCardQueryFinished(const QString &cardId, quint64 generation,
                             const quesail::QueryResult &result, const QString &error);
    void applySpecToChartWidget(ChartViewWidget *chartView, const quesail::ChartSpec &spec);
    void setCardBadge(QLabel *badge, const QString &text, const QString &kind);
    void updatePaneStatus();
    void reapFinishedWorkers();
    void onAutoRefreshTick();

    QString storagePath_;
    QVector<quesail::BiDashboard> dashboards_;
    QString currentDashboardId_;

    QHash<QString, CardWidgetRef> cardWidgets_;
    QHash<QString, quesail::QueryResult> cardResults_;
    QHash<QString, quesail::Cancellation> cardCancellations_;
    QHash<QString, quint64> cardGenerations_;
    QHash<QString, qint64> cardLastRefreshMs_;
    std::vector<WorkerHandle> workers_;

    quesail::ui::Select *dashboardSelect_ = nullptr;
    quesail::ui::Button *newDashboardButton_ = nullptr;
    quesail::ui::Button *addCardButton_ = nullptr;
    quesail::ui::Button *refreshAllButton_ = nullptr;
    quesail::ui::Button *exportHtmlButton_ = nullptr;
    QLabel *statusBadge_ = nullptr;

    QScrollArea *scrollArea_ = nullptr;
    QWidget *gridHost_ = nullptr;
    QGridLayout *gridLayout_ = nullptr;
    QTimer *autoRefreshTimer_ = nullptr;
};
