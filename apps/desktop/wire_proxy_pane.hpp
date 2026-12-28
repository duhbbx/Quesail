// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/local_wire_proxy.hpp"
#include <QVector>
#include <QWidget>

class QAbstractTableModel;
class QLabel;
class QPlainTextEdit;
class QSpinBox;
class QTableView;
class QTabWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * Workspace tab providing a local transparent SQL wire proxy workbench with
 * live capture table, filtering, SQL detail inspection, and N+1 hotspot aggregation.
 */
class WireProxyPane final : public QWidget {
    Q_OBJECT

public:
    explicit WireProxyPane(QWidget *parent = nullptr);
    ~WireProxyPane() override;

    QString tabTitle() const;
    void refreshTheme();
    void stopProxy();

signals:
    void openSqlInEditor(const QString &sql, quesail::WireProtocolKind protocol);

private:
    class EventTableModel;
    class HotspotTableModel;

    void buildUi();
    void wireSignals();
    void toggleProxy();
    void copyLocalAddress();
    void copySelectedSql();
    void sendSelectedSqlToEditor();
    void clearAll();
    void applyFilters();
    void updateStatsStrip(const quesail::WireProxyStats &stats);
    void updateDetailPanel();
    void refreshHotspots();
    quesail::WireProtocolKind selectedProtocol() const;
    const quesail::WireCaptureEvent *selectedEvent() const;

    quesail::LocalWireProxyServer *proxy_ = nullptr;
    EventTableModel *eventModel_ = nullptr;
    HotspotTableModel *hotspotModel_ = nullptr;

    // Top configuration bar
    quesail::ui::TextInput *upstreamHostInput_ = nullptr;
    QSpinBox *upstreamPortSpin_ = nullptr;
    quesail::ui::Select *protocolSelect_ = nullptr;
    QSpinBox *localPortSpin_ = nullptr;
    quesail::ui::CheckBox *upstreamTlsCheck_ = nullptr;
    QSpinBox *slowThresholdSpin_ = nullptr;
    quesail::ui::Button *toggleButton_ = nullptr;
    quesail::ui::Button *copyAddrButton_ = nullptr;
    quesail::ui::Button *clearButton_ = nullptr;

    // Stats strip
    QLabel *statusLabel_ = nullptr;
    QLabel *sessionsLabel_ = nullptr;
    QLabel *capturedLabel_ = nullptr;
    QLabel *slowLabel_ = nullptr;
    QLabel *errorLabel_ = nullptr;
    QLabel *nPlusOneLabel_ = nullptr;
    QLabel *trafficLabel_ = nullptr;

    // Filter bar
    quesail::ui::TextInput *filterInput_ = nullptr;
    quesail::ui::CheckBox *onlySlowCheck_ = nullptr;
    quesail::ui::CheckBox *onlyErrorCheck_ = nullptr;
    quesail::ui::CheckBox *onlyNPlusOneCheck_ = nullptr;

    // Main views & detail tabs
    QTableView *eventTable_ = nullptr;
    QTabWidget *detailTabs_ = nullptr;
    QPlainTextEdit *sqlDetailView_ = nullptr;
    quesail::ui::Button *copySqlButton_ = nullptr;
    quesail::ui::Button *sendEditorButton_ = nullptr;
    QTableView *hotspotTable_ = nullptr;

    QVector<quesail::WireCaptureEvent> allEvents_;
    QVector<int> filteredIndexes_;
    bool running_ = false;
    quint16 boundPort_ = 0;
    int maxEvents_ = 5000;
};
