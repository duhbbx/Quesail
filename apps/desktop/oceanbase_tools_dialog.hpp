// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/oceanbase_dba.hpp"

#include <QPointer>
#include <QVector>
#include <functional>

class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;
class QThread;

namespace quesail::ui {

class Select;

class OceanBaseToolsDialog final : public Dialog {
    Q_OBJECT

public:
    explicit OceanBaseToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~OceanBaseToolsDialog() override;

    OceanBaseMode mode() const { return mode_; }
    void refreshThemeStyles();

private:
    void buildUi();
    QWidget *buildHeaderBanner(QWidget *parent);
    QWidget *buildTenantsAndUnitsPage(QWidget *parent);
    QWidget *buildCompactionPage(QWidget *parent);
    QWidget *buildLocationsPage(QWidget *parent);
    QWidget *buildSqlAuditPage(QWidget *parent);
    QWidget *buildConsoleCard(QWidget *parent);
    QWidget *buildFooterBar(QWidget *parent);

    QFrame *createCard(QWidget *parent, const QString &title = {}, const QString &subtitle = {});
    QTableWidget *createStyledTable(QWidget *parent,
                                    const QStringList &headers,
                                    const QVector<int> &widths);

    void appendLog(const QString &text);
    void setStatus(const QString &text, const QString &tone = {});
    void setBusy(bool busy, const QString &statusText = {});
    void cancelActiveTask();

    void startAsyncTask(const QString &title,
                        std::function<void(const Cancellation &)> work,
                        std::function<void()> onSuccess = {});

    void refreshStatusOverview();

    // Page 0: Tenants & Resource Units
    void refreshTenantsAndResources();
    void populateTenantsTable(const QVector<OceanBaseTenantEntry> &rows);
    void populatePoolsTable(const QVector<OceanBaseResourcePoolEntry> &rows);
    void populateUnitConfigsTable(const QVector<OceanBaseUnitConfigEntry> &rows);
    void populateUnitsTable(const QVector<OceanBaseUnitEntry> &rows);

    // Page 1: Major Compaction & Minor Freeze
    void refreshCompactionInfo();
    void previewFreezeSql(OceanBaseFreezeAction action);
    void executeFreezeAction(OceanBaseFreezeAction action);
    void populateCompactionTable(const QVector<OceanBaseCompactionEntry> &rows);
    void populateProgressTable(const QVector<OceanBaseCompactionProgressEntry> &rows);

    // Page 2: Partitions & Leader Distribution
    void refreshTableLocations();
    void previewTableLocationsSql();
    void populateLocationsTable(const QVector<OceanBaseTableLocationEntry> &rows);

    // Page 3: SQL Audit & Slow Queries
    OceanBaseSqlAuditFilter collectSqlAuditFilter() const;
    void refreshSqlAudit();
    void previewPlanCacheSql();
    void populateSqlAuditTable(const QVector<OceanBaseSqlAuditEntry> &rows);

    ConnectionProfile profile_;
    OceanBaseMode mode_ = OceanBaseMode::MySql;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    bool statusLoaded_ = false;
    int lastTenantCount_ = 0;

    QVector<QFrame *> cards_;

    // Header
    QLabel *modeBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Tenants & Resource Units
    QTableWidget *tenantTable_ = nullptr;
    QTableWidget *poolTable_ = nullptr;
    QTableWidget *unitConfigTable_ = nullptr;
    QTableWidget *unitTable_ = nullptr;
    QVector<OceanBaseTenantEntry> tenants_;

    // Page 1: Major Compaction & Minor Freeze
    QTableWidget *compactionTable_ = nullptr;
    TextInput *progressTenantIdInput_ = nullptr;
    QTableWidget *progressTable_ = nullptr;
    TextInput *freezeTenantNameInput_ = nullptr;

    // Page 2: Partitions & Leader Distribution
    TextInput *locDbInput_ = nullptr;
    TextInput *locTableInput_ = nullptr;
    NumberInput *locLimitSpin_ = nullptr;
    QLabel *locSummaryLabel_ = nullptr;
    QTableWidget *locTable_ = nullptr;

    // Page 3: SQL Audit & Slow Queries
    Select *auditSortSelect_ = nullptr;
    NumberInput *auditLimitSpin_ = nullptr;
    DecimalInput *auditMinMsSpin_ = nullptr;
    TextInput *auditUserInput_ = nullptr;
    TextInput *auditDbInput_ = nullptr;
    CheckBox *auditExcludeInnerCheck_ = nullptr;
    CheckBox *auditOnlyErrorsCheck_ = nullptr;
    QTableWidget *auditTable_ = nullptr;

    // Console & Footer
    MultiLineInput *console_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
