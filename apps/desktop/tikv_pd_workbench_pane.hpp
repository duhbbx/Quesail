// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/tikv_pd_client.hpp"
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

class TiKvPdWorkbenchPane final : public QWidget {
    Q_OBJECT
public:
    explicit TiKvPdWorkbenchPane(const quesail::ConnectionProfile &profile,
                                 QWidget *parent = nullptr);
    ~TiKvPdWorkbenchPane() override;

    void refreshAll();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QLabel *engineBadge() const { return engineBadge_; }
    TextInput *filterInput() const { return filterInput_; }
    PushButton *refreshButton() const { return refreshBtn_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }
    QTabWidget *resourceTabs() const { return resourceTabs_; }
    QTableWidget *storesTable() const { return storesTable_; }
    QTableWidget *regionsTable() const { return regionsTable_; }
    QTableWidget *hotReadTable() const { return hotReadTable_; }
    QTableWidget *hotWriteTable() const { return hotWriteTable_; }
    QTableWidget *rulesTable() const { return rulesTable_; }
    QTableWidget *healthTable() const { return healthTable_; }
    QPlainTextEdit *detailEdit() const { return detailEdit_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void applyThemeVisuals();
    void recolorTableStates();
    void applyFilter();
    void populateStoresTable(const QString &needle);
    void populateRegionsTable(const QString &needle);
    void populateHotTable(QTableWidget *table,
                          const QVector<quesail::TiKvPdHotStat> &source,
                          QVector<quesail::TiKvPdHotStat> &visibleOut,
                          const QString &needle);
    void populateRulesTable(const QString &needle);
    void populateHealthTable(const QString &needle);
    void updateTabLabels();
    void updateDetailFromCurrentSelection();
    void setStatus(const QString &message, const QString &tone = {});
    QString activeSelectedRawJson() const;

    quesail::ConnectionProfile profile_;
    quesail::TiKvPdSnapshot snapshot_;
    QVector<quesail::TiKvPdStore> visibleStores_;
    QVector<quesail::TiKvPdRegion> visibleRegions_;
    QVector<quesail::TiKvPdHotStat> visibleHotReads_;
    QVector<quesail::TiKvPdHotStat> visibleHotWrites_;
    QVector<quesail::TiKvPdPlacementRule> visibleRules_;
    QVector<quesail::TiKvPdHealthMember> visibleHealth_;

    quint64 snapshotGen_ = 0;

    QLabel *engineBadge_ = nullptr;
    TextInput *filterInput_ = nullptr;
    PushButton *refreshBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    QTabWidget *resourceTabs_ = nullptr;
    QTableWidget *storesTable_ = nullptr;
    QTableWidget *regionsTable_ = nullptr;
    QTableWidget *hotReadTable_ = nullptr;
    QTableWidget *hotWriteTable_ = nullptr;
    QTableWidget *rulesTable_ = nullptr;
    QTableWidget *healthTable_ = nullptr;
    QLabel *detailHeader_ = nullptr;
    QPlainTextEdit *detailEdit_ = nullptr;
};

} // namespace quesail::ui
