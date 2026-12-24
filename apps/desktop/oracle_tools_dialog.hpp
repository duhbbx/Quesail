// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/oracle_dba.hpp"

#include <QVector>
#include <functional>

class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;
class QThread;

namespace quesail::ui {

class Select;
class OracleOpsPage;

class OracleToolsDialog final : public Dialog {
    Q_OBJECT

public:
    explicit OracleToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~OracleToolsDialog() override;

private:
    void buildUi();
    QWidget *buildHeaderBanner(QWidget *parent);
    QWidget *buildCdbPage(QWidget *parent);
    QWidget *buildCatalogPage(QWidget *parent);
    QWidget *buildRecycleBinPage(QWidget *parent);
    QWidget *buildDiagnosticsPage(QWidget *parent);
    QWidget *buildConsoleCard(QWidget *parent);
    QWidget *buildFooterBar(QWidget *parent);

    QFrame *createCard(QWidget *parent, const QString &title = {}, const QString &subtitle = {});
    QTableWidget *createStyledTable(QWidget *parent, const QStringList &headers, const QVector<int> &widths);

    void refreshThemeStyles();
    void appendLog(const QString &text);
    void setStatus(const QString &text, const QString &tone = {});
    void setBusy(bool busy, const QString &statusText = {});
    void cancelActiveTask();

    void startAsyncTask(const QString &title,
                        std::function<void(const Cancellation &)> work,
                        std::function<void()> onSuccess = {});

    void refreshStatusOverview();
    void refreshPdbs();
    void runPdbAction(OraclePdbAction action, bool requireConfirm);
    void switchContainer();

    void refreshDbLinks();
    void previewCreateDbLink();
    void dropSelectedDbLink();

    void refreshDirectories();
    void createDirectory();
    void dropSelectedDirectory();

    void refreshMviewLogs();

    void refreshRecycleBin();
    void flashbackSelectedObject();
    void purgeSelectedObject();
    void purgeEntireRecycleBin();

    void refreshTopSql();
    void showSelectedDisplayCursor();

    OracleDataPumpOptions collectDataPumpOptions() const;
    void generateDataPumpParFile();
    void generateDataPumpCommand();

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QThread *activeThread_ = nullptr;
    bool busy_ = false;
    bool statusLoaded_ = false;
    OracleCdbInfo cdbInfo_;

    QVector<QFrame *> cards_;

    // Header
    QLabel *cdbBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & layout
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 1: CDB / PDB
    QLabel *cdbStatusSummary_ = nullptr;
    QTableWidget *pdbTable_ = nullptr;
    QVector<OraclePdbEntry> pdbs_;

    // Page 2: Enterprise Catalog Objects
    TextInput *catalogOwnerInput_ = nullptr;
    QTableWidget *dbLinkTable_ = nullptr;
    TextInput *dbLinkNameInput_ = nullptr;
    TextInput *dbLinkUserInput_ = nullptr;
    TextInput *dbLinkConnectInput_ = nullptr;
    CheckBox *dbLinkPublicCheck_ = nullptr;
    QVector<OracleDbLinkEntry> dbLinks_;

    QTableWidget *dirTable_ = nullptr;
    TextInput *dirNameInput_ = nullptr;
    TextInput *dirPathInput_ = nullptr;
    QVector<OracleDirectoryEntry> directories_;

    QTableWidget *mviewLogTable_ = nullptr;
    QVector<OracleMviewLogEntry> mviewLogs_;

    // Page 3: Recycle Bin
    QTableWidget *recycleTable_ = nullptr;
    TextInput *renameToInput_ = nullptr;
    CheckBox *dbaRecycleCheck_ = nullptr;
    QVector<OracleRecycleBinEntry> recycleEntries_;

    // Page 4: Top SQL & Data Pump
    Select *topSqlSortSelect_ = nullptr;
    NumberInput *topSqlLimitSpin_ = nullptr;
    QTableWidget *topSqlTable_ = nullptr;
    QVector<OracleTopSqlEntry> topSqlEntries_;

    Select *dpModeSelect_ = nullptr;
    TextInput *dpDirInput_ = nullptr;
    TextInput *dpDumpInput_ = nullptr;
    TextInput *dpLogInput_ = nullptr;
    TextInput *dpSchemasInput_ = nullptr;
    TextInput *dpTablesInput_ = nullptr;
    TextInput *dpRemapSchemaInput_ = nullptr;
    Select *dpTableExistsSelect_ = nullptr;
    NumberInput *dpParallelSpin_ = nullptr;
    CheckBox *dpCompressCheck_ = nullptr;
    TextInput *dpParPathInput_ = nullptr;

    // Console & Footer
    MultiLineInput *console_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
    OracleOpsPage *opsPage_ = nullptr;
};

} // namespace quesail::ui
