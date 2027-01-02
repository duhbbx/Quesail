// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/table_drag_copy.hpp"

#include <QDialog>
#include <QHash>
#include <QSet>

class QFrame;
class QLabel;
class QTableWidget;
class QTableWidgetItem;

namespace quesail::ui {

class Button;
class CheckBox;
class Select;
class SingleLineStatusLabel;

class DragCopyTablesDialog final : public QDialog {
    Q_OBJECT

public:
    DragCopyTablesDialog(const ConnectionProfile &source,
                         const QString &sourceDatabase,
                         const QString &sourceSchema,
                         const QStringList &initialTables,
                         const ConnectionProfile &target,
                         const QString &targetDatabase,
                         const QString &targetSchema,
                         QWidget *parent = nullptr);

    void setAnalysisReport(const TableCopyDependencyReport &report);
    void setAnalysisError(const QString &error);
    TableCopyRequest buildRequest() const;
    bool openInMigrationWorkbench() const { return openInMigration_; }

    // Inspection helpers for automated UI tests.
    bool missingParentsBannerVisible() const;
    bool circularFkBannerVisible() const;
    TableCopyExternalFkPolicy selectedExternalFkPolicy() const;
    TableCopyConflictPolicy selectedConflictPolicy() const;
    QTableWidget *tablesWidget() const { return tablesTable_; }
    QTableWidget *missingParentsWidget() const { return missingParentsTable_; }
    Select *externalFkPolicySelect() const { return externalFkSelect_; }
    Select *conflictPolicySelect() const { return conflictSelect_; }
    Button *startButton() const { return startBtn_; }

private:
    void buildUi();
    void applyThemeColors();
    void populateInitialRows();
    void rebuildTablesFromReport();
    void rebuildMissingParentsPanel();
    void syncCascadeParentsIntoTable();
    void refreshConflictStatesAndValidation();
    void onExternalFkPolicyChanged();
    void onMissingParentItemChanged(QTableWidgetItem *item);
    void onTableItemChanged(QTableWidgetItem *item);
    QString formatScopePath(const ConnectionProfile &p, const QString &db, const QString &schema) const;

    ConnectionProfile source_;
    QString sourceDatabase_;
    QString sourceSchema_;
    QStringList initialTables_;
    ConnectionProfile target_;
    QString targetDatabase_;
    QString targetSchema_;
    bool sameScope_ = false;
    bool sameEngineFamily_ = false;
    bool openInMigration_ = false;
    bool updating_ = false;

    TableCopyDependencyReport report_;
    QSet<QString> targetExistingLower_;
    QHash<QString, QString> userEditedTargetNames_;
    QHash<QString, bool> userUncheckedSources_;
    QSet<QString> checkedMissingParentsLower_;

    QFrame *routeCard_ = nullptr;
    QLabel *strategyBadge_ = nullptr;
    QFrame *prodBanner_ = nullptr;
    QLabel *prodLabel_ = nullptr;
    QFrame *missingBanner_ = nullptr;
    QLabel *missingTitle_ = nullptr;
    QTableWidget *missingParentsTable_ = nullptr;
    Select *externalFkSelect_ = nullptr;
    QFrame *cycleBanner_ = nullptr;
    QLabel *cycleLabel_ = nullptr;

    Select *modeSelect_ = nullptr;
    Select *conflictSelect_ = nullptr;
    CheckBox *includeTriggersCheck_ = nullptr;
    QTableWidget *tablesTable_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    Button *openMigrationBtn_ = nullptr;
    Button *cancelBtn_ = nullptr;
    Button *startBtn_ = nullptr;
};

} // namespace quesail::ui
