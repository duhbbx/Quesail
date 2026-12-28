// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "result_model.hpp"
#include "result_profile_host.hpp"
#include "quesail/result_profiler.hpp"
#include "quesail/types.hpp"

#include <QWidget>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QLabel;
class QSortFilterProxyModel;
class QSplitter;
class QTableView;
class QTableWidget;
class QToolButton;

namespace quesail::ui {

class Button;
class ResultProfileDistributionCanvas;
class ResultProfileTableModel;
class ResultProfileFilterProxy;
class Select;
class TextInput;

class ResultProfileWidget final : public QWidget {
    Q_OBJECT
public:
    enum class ScopeMode {
        FilteredCache,
        FullCache,
        ServerExact
    };

    struct Config {
        QString title;
        std::function<quesail::QueryResult(ScopeMode scope)> dataProvider;
        std::function<std::optional<quesail::ServerProfileTarget>()> serverTargetProvider;
        std::function<std::optional<quesail::ConnectionProfile>()> profileProvider;
        std::function<void(int columnIndex, ResultModel::FilterOperator op, const QString &value)> onFilterColumn;
        std::function<void(int columnIndex)> onLocateColumn;
        std::function<void(const QString &sql)> onOpenSql;
        std::function<void(const QString &prompt)> onSendToAi;
        std::function<void(const quesail::DatasetProfileReport &report)> onReportReady;
        std::function<void(bool enabled)> onHeaderMiniBarToggled;
        bool supportsFullCacheScope = false;
        bool allowHeaderMiniBarToggle = true;
        bool showLayoutToggle = false;
        bool showCloseButton = false;
    };

    explicit ResultProfileWidget(Config config, QWidget *parent = nullptr);
    ~ResultProfileWidget() override;

    void setConfig(Config config);
    void markStale();
    void refreshNow();
    void cancelRunning();
    void focusColumn(int columnIndex);
    void setScopeMode(ScopeMode mode);
    void setHeaderMiniBarEnabled(bool enabled);
    bool isHeaderMiniBarEnabled() const { return headerMiniBarEnabled_; }
    void setQualityFilter(const QString &filterKey);
    const quesail::DatasetProfileReport &currentReport() const { return report_; }
    bool isBusy() const { return busy_; }

signals:
    void reportReady(const quesail::DatasetProfileReport &report);
    void splitModeToggled(bool sideBySide);
    void closeRequested();

protected:
    void changeEvent(QEvent *event) override;

private:
    void buildUi();
    void refreshThemeStyles();
    void updateScopeOptions();
    void startClientProfiling(ScopeMode scope);
    void startServerProfiling(const quesail::ServerProfileTarget &target);
    void runNextServerBatch(int batchIdx);
    void finishReport(quesail::DatasetProfileReport report);
    void setBusyState(bool busy, const QString &status = {});
    void updateKpiBar();
    void updateQualityPillCounts();
    void updateDetailPanel(int sourceColumnIndex);
    void populateTopValuesTable(const quesail::ColumnProfile &col);
    void triggerExport(const QString &format);
    void copySummary();
    void fetchExactTopValuesForCurrentColumn();
    void emitFilterForSelectedTopValue();
    void openGeneratedAnalysisSql(bool copyOnly);
    void sendToAi();
    const quesail::ColumnProfile *currentColumnProfile() const;

    Config config_;
    quesail::DatasetProfileReport report_;
    std::optional<quesail::ServerProfileTarget> activeServerTarget_;
    quesail::ServerProfilePlan activeServerPlan_;
    std::shared_ptr<std::atomic<quint64>> gen_ = std::make_shared<std::atomic<quint64>>(0);
    quesail::Cancellation activeCancel_;
    ProfileSqlCancelCallback activeServerCancel_;
    bool busy_ = false;
    bool stale_ = false;
    bool autoRefresh_ = false;
    bool headerMiniBarEnabled_ = false;
    bool chartPrefersTopValues_ = false;
    int pendingFocusColumn_ = -1;
    int selectedColumnIndex_ = -1;
    QString currentQualityFilter_ = QStringLiteral("all");

    Select *scopeSelect_ = nullptr;
    TextInput *searchInput_ = nullptr;
    QToolButton *miniBarBtn_ = nullptr;
    QToolButton *autoRefreshBtn_ = nullptr;
    Button *refreshBtn_ = nullptr;
    Button *stopBtn_ = nullptr;
    QToolButton *exportBtn_ = nullptr;
    Button *aiBtn_ = nullptr;
    QToolButton *splitToggleBtn_ = nullptr;
    QToolButton *closeBtn_ = nullptr;

    QWidget *pillBar_ = nullptr;
    QVector<QPair<QString, QToolButton *>> qualityPills_;

    QWidget *staleBanner_ = nullptr;
    QLabel *staleLabel_ = nullptr;
    Button *staleRefreshBtn_ = nullptr;

    QWidget *kpiBar_ = nullptr;
    QLabel *kpiRows_ = nullptr;
    QLabel *kpiCols_ = nullptr;
    QLabel *kpiFill_ = nullptr;
    QLabel *kpiAlerts_ = nullptr;
    QLabel *kpiTime_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QSplitter *splitter_ = nullptr;
    QTableView *overviewTable_ = nullptr;
    ResultProfileTableModel *tableModel_ = nullptr;
    ResultProfileFilterProxy *proxyModel_ = nullptr;

    QWidget *detailPanel_ = nullptr;
    QLabel *detailTitle_ = nullptr;
    QLabel *detailMeta_ = nullptr;
    QLabel *detailFlags_ = nullptr;
    QLabel *detailMetrics_ = nullptr;
    QToolButton *modeHistBtn_ = nullptr;
    QToolButton *modeTopBtn_ = nullptr;
    ResultProfileDistributionCanvas *distCanvas_ = nullptr;
    QTableWidget *topTable_ = nullptr;

    Button *actFilterVal_ = nullptr;
    Button *actFilterNull_ = nullptr;
    Button *actFilterEmpty_ = nullptr;
    Button *actFilterOutlier_ = nullptr;
    Button *actLocateCol_ = nullptr;
    Button *actExactTop_ = nullptr;
    QToolButton *actSqlBtn_ = nullptr;
};

} // namespace quesail::ui
