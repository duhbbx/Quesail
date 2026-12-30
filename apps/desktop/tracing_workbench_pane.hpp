// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/tracing_workbench.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QString>
#include <QWidget>

class QLabel;
class QMouseEvent;
class QPaintEvent;
class QPlainTextEdit;
class QScrollArea;
class QSplitter;
class QTableWidget;
class QTabWidget;

namespace quesail::ui {

class Button;
class CheckBox;
class NumberInput;
class Select;
class SingleLineStatusLabel;

class SpanWaterfallWidget final : public QWidget {
    Q_OBJECT

public:
    explicit SpanWaterfallWidget(QWidget *parent = nullptr);

    void setTrace(const quesail::TraceRecord &trace);
    void clear();
    int selectedSpanIndex() const { return selectedIndex_; }
    void setSelectedSpanIndex(int index);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void spanSelected(int index);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    int spanIndexAtY(int y) const;
    void rebuildServiceColorMap();
    QColor colorForSpan(const quesail::TraceSpan &span) const;

    quesail::TraceRecord trace_;
    QHash<QString, int> serviceColorSlot_;
    int selectedIndex_ = -1;
    int hoveredIndex_ = -1;
};

class TracingWorkbenchPane final : public QWidget {
    Q_OBJECT

public:
    explicit TracingWorkbenchPane(const quesail::ConnectionProfile &profile,
                                  QWidget *parent = nullptr);
    ~TracingWorkbenchPane() override;

    void refreshServices();
    void runSearch();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    Select *serviceSelect() const { return serviceSelect_; }
    Select *operationSelect() const { return operationSelect_; }
    QTableWidget *traceTable() const { return traceTable_; }
    SpanWaterfallWidget *waterfallWidget() const { return waterfall_; }
    QTabWidget *detailTabs() const { return detailTabs_; }

private:
    void setupUi();
    void applyThemeStyles();
    void refreshOperations(const QString &service);
    void applySearchResult(const quesail::TraceSearchResult &result);
    void populateTraceTable();
    void onTraceSelectionChanged();
    void loadTraceDetailAsync(const QString &traceId);
    void displayTrace(const quesail::TraceRecord &trace);
    void populateSpanDetails(int spanIndex);
    void clearSpanDetails();
    void setStatus(const QString &message, const QString &tone = QStringLiteral("normal"));
    void updateBusyButtons();
    QString engineDisplayName() const;

    quesail::ConnectionProfile profile_;
    quesail::Cancellation cancel_;

    bool servicesLoading_ = false;
    bool operationsLoading_ = false;
    bool searchRunning_ = false;
    quint64 servicesGen_ = 0;
    quint64 opsGen_ = 0;
    quint64 searchGen_ = 0;
    quint64 traceLoadGen_ = 0;

    QVector<quesail::TraceRecord> traces_;
    quesail::TraceRecord activeTrace_;
    bool hasActiveTrace_ = false;

    // Top bar
    QLabel *engineBadge_ = nullptr;
    Select *serviceSelect_ = nullptr;
    Select *operationSelect_ = nullptr;
    Select *lookbackSelect_ = nullptr;
    NumberInput *minDurationSpin_ = nullptr;
    CheckBox *errorsOnlyCheck_ = nullptr;
    Button *refreshServicesBtn_ = nullptr;
    Button *searchBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    // Main layout
    QSplitter *mainSplitter_ = nullptr;
    QTableWidget *traceTable_ = nullptr;
    QSplitter *rightSplitter_ = nullptr;
    QScrollArea *waterfallScroll_ = nullptr;
    SpanWaterfallWidget *waterfall_ = nullptr;
    QTabWidget *detailTabs_ = nullptr;
    QTableWidget *tagsTable_ = nullptr;
    QTableWidget *logsTable_ = nullptr;
    QPlainTextEdit *rawJsonView_ = nullptr;
};

} // namespace quesail::ui
