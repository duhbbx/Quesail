// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/cassandra_dba.hpp"
#include "quesail/types.hpp"

#include <QDialog>
#include <QString>
#include <QVector>
#include <atomic>
#include <functional>
#include <thread>

namespace quesail::ui {
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
}

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;

class CassandraToolsDialog final : public QDialog {
public:
    explicit CassandraToolsDialog(quesail::ConnectionProfile profile,
                                  QWidget *parent = nullptr,
                                  int initialTab = 0,
                                  QString initialKeyspace = {});
    ~CassandraToolsDialog() override;

private:
    void buildUi(int initialTab);
    QWidget *buildTopologyTab();
    QWidget *buildDiagnosticsTab();
    QWidget *buildRbacTab();
    QWidget *buildUdtTab();
    QWidget *buildCellMetaTab();

    void setBusy(bool busy, const QString &status = {});
    void appendLog(const QString &text);
    void runTask(const QString &label,
                 std::function<void(const quesail::Cancellation &)> work);

    void refreshTopology();
    void refreshDiagnostics();
    void refreshRbac();
    void refreshUdts();
    void inspectCellMeta();
    void executePreviewedSql(const QString &sql, const QString &label,
                             std::function<void()> onSuccess = {});

    quesail::ConnectionProfile profile_;
    QString initialKeyspace_;
    quesail::Cancellation cancel_;
    std::atomic<bool> running_{false};
    std::thread worker_;

    QTabWidget *tabs_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::PushButton *cancelBtn_ = nullptr;
    quesail::ui::PushButton *closeBtn_ = nullptr;
    QPlainTextEdit *output_ = nullptr;

    // Tab 1: Topology
    QLabel *clusterSummaryLabel_ = nullptr;
    QTableWidget *topologyTable_ = nullptr;

    // Tab 2: Diagnostics
    QLabel *diagSummaryLabel_ = nullptr;
    QTableWidget *diskTable_ = nullptr;
    QTableWidget *taskTable_ = nullptr;
    QTableWidget *poolTable_ = nullptr;

    // Tab 3: RBAC
    QTableWidget *rolesTable_ = nullptr;
    QTableWidget *permsTable_ = nullptr;
    quesail::ui::TextInput *roleNameInput_ = nullptr;
    quesail::ui::CheckBox *roleLoginCheck_ = nullptr;
    quesail::ui::CheckBox *roleSuperCheck_ = nullptr;
    quesail::ui::Select *permActionSelect_ = nullptr;
    quesail::ui::Select *permSelect_ = nullptr;
    quesail::ui::Select *permScopeSelect_ = nullptr;
    quesail::ui::TextInput *permKsInput_ = nullptr;
    quesail::ui::TextInput *permTableInput_ = nullptr;

    // Tab 4: UDT
    quesail::ui::TextInput *udtKsInput_ = nullptr;
    QTableWidget *udtTable_ = nullptr;
    quesail::ui::TextInput *udtNameInput_ = nullptr;
    QPlainTextEdit *udtFieldsInput_ = nullptr;
    quesail::ui::TextInput *udtAlterFieldInput_ = nullptr;
    quesail::ui::TextInput *udtAlterValueInput_ = nullptr;

    // Tab 5: TTL / WRITETIME
    quesail::ui::TextInput *metaKsInput_ = nullptr;
    quesail::ui::TextInput *metaTableInput_ = nullptr;
    quesail::ui::TextInput *metaPkColsInput_ = nullptr;
    quesail::ui::TextInput *metaPkValsInput_ = nullptr;
    quesail::ui::TextInput *metaTargetColsInput_ = nullptr;
    quesail::ui::NumberInput *metaTtlInput_ = nullptr;
    QTableWidget *metaTable_ = nullptr;
};
