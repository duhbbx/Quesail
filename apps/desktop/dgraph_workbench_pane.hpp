// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/dgraph_client.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QObject;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class PushButton;
class SingleLineStatusLabel;
class TextInput;

class DgraphWorkbenchPane final : public QWidget {
    Q_OBJECT
public:
    explicit DgraphWorkbenchPane(const quesail::ConnectionProfile &profile,
                                 QWidget *parent = nullptr);
    ~DgraphWorkbenchPane() override;

    void executeCurrentQuery();
    void refreshSchema();
    void refreshClusterState();
    void refreshAll();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QLabel *engineBadge() const { return engineBadge_; }
    QPlainTextEdit *dqlEdit() const { return dqlEdit_; }
    PushButton *executeButton() const { return executeBtn_; }
    TextInput *schemaFilterInput() const { return schemaFilterInput_; }
    PushButton *refreshSchemaButton() const { return refreshSchemaBtn_; }
    PushButton *refreshClusterButton() const { return refreshClusterBtn_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }
    QTabWidget *tabs() const { return tabs_; }
    QTableWidget *resultTable() const { return resultTable_; }
    QTableWidget *schemaTable() const { return schemaTable_; }
    QTableWidget *clusterTable() const { return clusterTable_; }
    QPlainTextEdit *jsonEdit() const { return jsonEdit_; }

protected:
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void setupUi();
    void applyThemeVisuals();
    void recolorStatusItems();
    void populateResultTable(const quesail::DgraphQueryResult &res);
    void populateSchemaTable();
    void populateClusterTable(const quesail::DgraphStateResult &state);
    void updateTabLabels();
    void setStatus(const QString &message, const QString &tone = {});

    quesail::ConnectionProfile profile_;
    QVector<quesail::DgraphSchemaPredicate> allPredicates_;
    QVector<quesail::DgraphSchemaPredicate> visiblePredicates_;
    int lastResultRowCount_ = 0;
    int lastClusterRowCount_ = 0;

    quint64 queryGen_ = 0;
    quint64 schemaGen_ = 0;
    quint64 stateGen_ = 0;

    QLabel *engineBadge_ = nullptr;
    QPlainTextEdit *dqlEdit_ = nullptr;
    PushButton *executeBtn_ = nullptr;
    TextInput *schemaFilterInput_ = nullptr;
    PushButton *refreshSchemaBtn_ = nullptr;
    PushButton *refreshClusterBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QTableWidget *resultTable_ = nullptr;
    QTableWidget *schemaTable_ = nullptr;
    QTableWidget *clusterTable_ = nullptr;
    QPlainTextEdit *jsonEdit_ = nullptr;
};

} // namespace quesail::ui
