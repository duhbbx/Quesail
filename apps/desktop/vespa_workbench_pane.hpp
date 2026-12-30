// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include "quesail/vespa_client.hpp"

#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class Button;
class NumberInput;
class SingleLineStatusLabel;
class TextInput;

class VespaWorkbenchPane final : public QWidget {
    Q_OBJECT

public:
    explicit VespaWorkbenchPane(const quesail::ConnectionProfile &profile,
                                QWidget *parent = nullptr);
    ~VespaWorkbenchPane() override;

    void refreshAll();
    void executeSearch();
    void lookupDocument();
    void refreshClusterStatus();

    const quesail::ConnectionProfile &profile() const { return profile_; }

    QLabel *engineBadge() const { return engineBadge_; }
    QPlainTextEdit *yqlEdit() const { return yqlEdit_; }
    NumberInput *hitsSpin() const { return hitsSpin_; }
    TextInput *rankingInput() const { return rankingInput_; }
    Button *executeBtn() const { return executeBtn_; }
    QTabWidget *tabs() const { return tabs_; }
    QLabel *summaryLabel() const { return summaryLabel_; }
    QTableWidget *hitsTable() const { return hitsTable_; }
    QPlainTextEdit *jsonEdit() const { return jsonEdit_; }
    TextInput *namespaceInput() const { return namespaceInput_; }
    TextInput *docTypeInput() const { return docTypeInput_; }
    TextInput *docIdInput() const { return docIdInput_; }
    Button *docLookupBtn() const { return docLookupBtn_; }
    QPlainTextEdit *docJsonEdit() const { return docJsonEdit_; }
    QLabel *healthSummaryLabel() const { return healthSummaryLabel_; }
    QTableWidget *healthTable() const { return healthTable_; }
    Button *healthRefreshBtn() const { return healthRefreshBtn_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void applyThemeStyles();
    void recolorHealthTable();
    void setStatus(const QString &message, const QString &tone = {});
    void updateActionStates();
    void populateHitsTable(const quesail::VespaSearchResult &result);
    void populateHealthTable(const quesail::VespaHealthInfo &health,
                             const quesail::VespaApplicationStatus &appStatus);

    quesail::ConnectionProfile profile_;

    bool searchBusy_ = false;
    bool docBusy_ = false;
    bool healthBusy_ = false;
    quint64 searchGen_ = 0;
    quint64 docGen_ = 0;
    quint64 healthGen_ = 0;

    QLabel *engineBadge_ = nullptr;
    QLabel *serverLabel_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    QPlainTextEdit *yqlEdit_ = nullptr;
    NumberInput *hitsSpin_ = nullptr;
    TextInput *rankingInput_ = nullptr;
    Button *executeBtn_ = nullptr;

    QTabWidget *tabs_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QTableWidget *hitsTable_ = nullptr;
    QPlainTextEdit *jsonEdit_ = nullptr;

    TextInput *namespaceInput_ = nullptr;
    TextInput *docTypeInput_ = nullptr;
    TextInput *docIdInput_ = nullptr;
    Button *docLookupBtn_ = nullptr;
    QPlainTextEdit *docJsonEdit_ = nullptr;

    Button *healthRefreshBtn_ = nullptr;
    QLabel *healthSummaryLabel_ = nullptr;
    QTableWidget *healthTable_ = nullptr;
};

} // namespace quesail::ui
