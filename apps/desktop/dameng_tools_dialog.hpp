// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/dameng_dba.hpp"
#include "quesail/types.hpp"

#include <QVector>

class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;
class QWidget;

namespace quesail::ui {

class Select;
class DamengOpsPage;

class DamengToolsDialog final : public Dialog {
    Q_OBJECT

public:
    explicit DamengToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~DamengToolsDialog() override;

private:
    void buildUi();
    QWidget *buildHeaderBanner(QWidget *parent);
    QWidget *buildSecurityPage(QWidget *parent);
    QWidget *buildEnterpriseObjectsPage(QWidget *parent);
    QWidget *buildBackupPage(QWidget *parent);
    QWidget *buildClusterDiagnosticsPage(QWidget *parent);
    QWidget *buildConsolePane(QWidget *parent);
    QWidget *buildFooterBar(QWidget *parent);

    QFrame *createCard(QWidget *parent);
    void configureTable(QTableWidget *table, const QStringList &headers, const QVector<int> &widths);
    void refreshThemeStyles();

    void appendLog(const QString &text);
    void setBusy(bool busy, const QString &message = {});
    void setStatus(const QString &message, const QString &tone = {});
    Cancellation beginTask(const QString &label);
    void cancelActiveTask();

    void runAsyncStatusRefresh();
    void runAsyncUsersRefresh();
    void runAsyncDbLinksRefresh();
    void runAsyncDirectoriesRefresh();
    void runAsyncExternalTablesRefresh();
    void runAsyncClusterRefresh();
    void runAsyncTrxWaitRefresh();
    void runAsyncSqlHistoryRefresh();
    void runAsyncSqlExecution(const QString &sql, const QString &actionLabel);
    void runAsyncArchiveCheck();

    void previewCreateProfile();
    void previewAlterUserLimit();
    void executeSecurityPolicySql();
    void previewCreateDbLink();
    void previewDropDbLink();
    void previewCreateDirectory();
    void previewDropDirectory();
    void previewHotBackup();
    void executeHotBackup();
    void previewDexpCommand();
    void previewDimpCommand();

    DamengProfilePolicy currentProfilePolicy() const;
    DamengBackupOptions currentBackupOptions() const;
    DamengLogicalExportOptions currentExportOptions() const;

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    int activeTasks_ = 0;

    QVector<QFrame *> cards_;

    // Header
    QLabel *roleBadge_ = nullptr;
    QLabel *archiveBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 1: Three-way privilege separation & security
    QLabel *sysDbaCapBadge_ = nullptr;
    QLabel *sysSsoCapBadge_ = nullptr;
    QLabel *sysAuditorCapBadge_ = nullptr;
    QTableWidget *usersTable_ = nullptr;
    TextInput *policyTargetEdit_ = nullptr;
    NumberInput *failedAttemptsSpin_ = nullptr;
    NumberInput *passwordLifeSpin_ = nullptr;
    NumberInput *passwordReuseSpin_ = nullptr;
    NumberInput *passwordLockSpin_ = nullptr;
    NumberInput *sessionPerUserSpin_ = nullptr;
    QString lastSecuritySql_;

    // Page 2: DM8 enterprise objects
    QTableWidget *dbLinksTable_ = nullptr;
    TextInput *dbLinkSchemaFilter_ = nullptr;
    TextInput *dbLinkNameEdit_ = nullptr;
    TextInput *dbLinkUserEdit_ = nullptr;
    TextInput *dbLinkHostEdit_ = nullptr;
    CheckBox *dbLinkPublicCheck_ = nullptr;

    QTableWidget *directoriesTable_ = nullptr;
    TextInput *directoryNameEdit_ = nullptr;
    TextInput *directoryPathEdit_ = nullptr;
    QString lastObjectSql_;

    QTableWidget *externalTablesTable_ = nullptr;
    TextInput *externalSchemaFilter_ = nullptr;

    // Page 3: Online hot backup & dexp/dimp
    Select *backupModeSelect_ = nullptr;
    TextInput *backupDirEdit_ = nullptr;
    TextInput *baseBackupDirEdit_ = nullptr;
    NumberInput *compressLevelSpin_ = nullptr;
    NumberInput *backupParallelSpin_ = nullptr;
    CheckBox *withArchiveCheck_ = nullptr;
    CheckBox *verifyBackupCheck_ = nullptr;

    TextInput *exportDirEdit_ = nullptr;
    TextInput *dumpFileEdit_ = nullptr;
    TextInput *logFileEdit_ = nullptr;
    TextInput *exportSchemasEdit_ = nullptr;
    TextInput *exportTablesEdit_ = nullptr;
    CheckBox *exportDataCheck_ = nullptr;
    CheckBox *exportParallelCheck_ = nullptr;
    NumberInput *exportThreadsSpin_ = nullptr;

    // Page 4: Cluster & lock diagnostics
    QTableWidget *clusterTable_ = nullptr;
    QTableWidget *trxWaitTable_ = nullptr;
    NumberInput *slowSqlMinMsSpin_ = nullptr;
    NumberInput *slowSqlLimitSpin_ = nullptr;
    QTableWidget *slowSqlTable_ = nullptr;

    // Console & footer
    MultiLineInput *console_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    DamengOpsPage *opsPage_ = nullptr;
};

} // namespace quesail::ui
