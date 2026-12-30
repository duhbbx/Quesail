// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/memcached_workbench.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVector>
#include <QWidget>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTableWidget;
class QTabWidget;

namespace quesail::ui {

class Button;
class NumberInput;
class SingleLineStatusLabel;
class TextInput;

/**
 * Desktop workspace pane for inspecting and managing Memcached instances
 * (server summary, key browser/editor, slab stats, and runtime metrics).
 */
class MemcachedBrowserPane : public QWidget {
    Q_OBJECT

public:
    explicit MemcachedBrowserPane(const quesail::ConnectionProfile &profile,
                                  QWidget *parent = nullptr);
    ~MemcachedBrowserPane() override;

    void refreshAll();
    const quesail::ConnectionProfile &profile() const { return profile_; }
    QTabWidget *tabs() const { return tabs_; }

public slots:
    void refreshTheme();

private:
    struct SummaryCard {
        QFrame *frame = nullptr;
        QLabel *titleLabel = nullptr;
        QLabel *valueLabel = nullptr;
    };

    SummaryCard buildSummaryCard(const QString &title,
                                 const QString &objectName,
                                 QWidget *parent);
    void buildKeysTab(QWidget *tabPage);
    void buildSlabsTab(QWidget *tabPage);
    void buildMetricsTab(QWidget *tabPage);

    void fetchSummaryAsync();
    void fetchSlabsAsync();
    void scanKeysAsync();
    void loadKeyValueAsync(const QString &key);
    void saveCurrentKey();
    void touchCurrentKey();
    void deleteCurrentKey();
    void confirmFlushAll();

    void applySummary(const quesail::MemcachedServerSummary &summary);
    void applySlabs(const QVector<quesail::MemcachedSlabInfo> &slabs);
    void applyScanResult(const quesail::MemcachedScanResult &result);
    void applyValueItem(const quesail::MemcachedValueItem &item);
    void filterMetricsTable();
    void renderInspectorValue();
    void setStatus(const QString &message, bool isError = false);
    void updateFormatButtons(bool prettyJson);

    quesail::ConnectionProfile profile_;
    QMap<QString, QString> rawStats_;
    QVector<quesail::MemcachedKeyEntry> currentKeys_;
    QByteArray currentRawValue_;
    bool currentValueIsBinary_ = false;
    bool prettyFormat_ = true;

    quint64 summaryGen_ = 0;
    quint64 slabsGen_ = 0;
    quint64 scanGen_ = 0;
    quint64 valueGen_ = 0;
    quint64 opGen_ = 0;

    QVector<SummaryCard> summaryCards_;
    QLabel *versionValue_ = nullptr;
    QLabel *hitRateValue_ = nullptr;
    QLabel *memoryValue_ = nullptr;
    QLabel *itemsValue_ = nullptr;
    QLabel *evictionsValue_ = nullptr;
    Button *refreshBtn_ = nullptr;
    Button *flushBtn_ = nullptr;

    QTabWidget *tabs_ = nullptr;

    // Tab 1: Keys
    TextInput *prefixInput_ = nullptr;
    Button *scanBtn_ = nullptr;
    QLabel *keyCountLabel_ = nullptr;
    QSplitter *keysSplitter_ = nullptr;
    QTableWidget *keysTable_ = nullptr;
    TextInput *keyEdit_ = nullptr;
    NumberInput *ttlSpin_ = nullptr;
    NumberInput *flagsSpin_ = nullptr;
    Button *rawFormatBtn_ = nullptr;
    Button *jsonFormatBtn_ = nullptr;
    QPlainTextEdit *valueEdit_ = nullptr;
    Button *saveKeyBtn_ = nullptr;
    Button *touchKeyBtn_ = nullptr;
    Button *deleteKeyBtn_ = nullptr;

    // Tab 2: Slabs
    QTableWidget *slabsTable_ = nullptr;

    // Tab 3: Metrics
    TextInput *metricFilterInput_ = nullptr;
    QTableWidget *metricsTable_ = nullptr;

    SingleLineStatusLabel *statusLabel_ = nullptr;
};

} // namespace quesail::ui
