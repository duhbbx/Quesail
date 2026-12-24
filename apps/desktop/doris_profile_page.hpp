// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "components.hpp"
#include "doris_page_host.hpp"
#include "quesail/doris_profile_analyzer.hpp"
#include "select.hpp"

#include <QFrame>
#include <QLabel>
#include <QTableWidget>
#include <QVector>
#include <QWidget>

namespace quesail::ui {

class DorisProfilePage final : public QWidget {
public:
    explicit DorisProfilePage(DorisPageHost host, QWidget *parent = nullptr);

    void setBusy(bool busy);
    void refreshThemeStyles();
    void setAnalyzeInputText(const QString &text);
    void runLocalAnalysis();
    int operatorRowCount() const;
    int diagnosticRowCount() const;

private:
    QString currentExplainSql() const;
    void applyProfileToggle();
    void previewExplainSql();
    void executeExplainSql();
    void refreshProfileList();
    void fetchProfileById();
    void populateProfileList(const QueryResult &result);
    void clearAnalysis();
    QString formatResultAsText(const QueryResult &result) const;
    QString severityLabel(const QString &severity) const;

    DorisPageHost host_;
    QVector<QFrame *> cards_;

    // Card 1: Explain SQL Runner
    Select *explainModeSelect_ = nullptr;
    MultiLineInput *explainSqlInput_ = nullptr;
    CheckBox *enableProfileCheck_ = nullptr;
    PushButton *applyProfileBtn_ = nullptr;
    PushButton *previewExplainBtn_ = nullptr;
    PushButton *execExplainBtn_ = nullptr;

    // Card 2: Recent Query Profiles
    PushButton *refreshProfilesBtn_ = nullptr;
    QTableWidget *profileTable_ = nullptr;
    TextInput *queryIdInput_ = nullptr;
    PushButton *fetchProfileBtn_ = nullptr;

    // Card 3: Offline / Live Profile Analyzer
    MultiLineInput *analyzeInput_ = nullptr;
    PushButton *analyzeBtn_ = nullptr;
    PushButton *clearAnalyzeBtn_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QTableWidget *operatorTable_ = nullptr;
    QTableWidget *diagnosticTable_ = nullptr;
};

} // namespace quesail::ui
