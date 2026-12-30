// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/lakehouse_ai_workbench.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class Button;
class Select;
class SingleLineStatusLabel;

/**
 * Interactive workbench pane adapting cleanly for:
 * - Project Nessie (`DatabaseKind::Nessie`): branch/tag selector, namespaces/tables, commit history, create branch/tag.
 * - LanceDB (`DatabaseKind::LanceDb`): local `.lance` table inspector with DuckDB SQL & Python snippet viewer.
 */
class LakehouseAiWorkbenchPane final : public QWidget {
    Q_OBJECT

public:
    explicit LakehouseAiWorkbenchPane(const quesail::ConnectionProfile &profile,
                                      QWidget *parent = nullptr);
    ~LakehouseAiWorkbenchPane() override;

    void refreshAll();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    Select *refSelect() const { return refSelect_; }
    QTableWidget *entriesTable() const { return entriesTable_; }
    QTableWidget *historyTable() const { return historyTable_; }
    QTableWidget *lanceTable() const { return lanceTable_; }
    QPlainTextEdit *snippetViewer() const { return snippetViewer_; }
    QLabel *rootPathLabel() const { return lanceRootLabel_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void buildNessieUi();
    void buildLanceDbUi();
    void applyThemeStyles();
    void setStatusMessage(const QString &text, const QString &tone = {});

    // Nessie helpers
    void refreshNessieReferences();
    void loadNessieRefDetails(const QString &refName);
    void populateNessieReferences(const QVector<quesail::NessieReference> &refs,
                                  const QString &preferRefName = {});
    void populateNessieEntries(const QVector<quesail::NessieEntry> &entries);
    void populateNessieCommits(const QVector<quesail::NessieCommit> &commits);
    void openCreateReferenceDialog();
    void setNessieBusy(bool busy, const QString &message);
    quesail::NessieReference currentSelectedRef() const;

    // LanceDB helpers
    void chooseLanceDirectory();
    void refreshLanceDirectory();
    void populateLanceTables(const quesail::LanceScanResult &result);
    void updateLanceSnippetView();
    void copySnippetToClipboard(bool pythonSnippet);
    void updateLanceActionStates();
    int currentLanceTableIndex() const;

    quesail::ConnectionProfile profile_;
    bool refreshingTheme_ = false;

    // Shared header
    QLabel *engineBadge_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    // Nessie state & widgets
    bool nessieBusy_ = false;
    bool updatingRefCombo_ = false;
    quint64 nessieRefGen_ = 0;
    quint64 nessieDetailGen_ = 0;
    quint64 nessieCreateGen_ = 0;
    QVector<quesail::NessieReference> nessieRefs_;
    Select *refSelect_ = nullptr;
    Button *nessieRefreshBtn_ = nullptr;
    Button *newBranchBtn_ = nullptr;
    QTabWidget *nessieTabs_ = nullptr;
    QTableWidget *entriesTable_ = nullptr;
    QTableWidget *historyTable_ = nullptr;

    // LanceDB state & widgets
    bool lanceScanning_ = false;
    quint64 lanceScanGen_ = 0;
    QString lanceRootPath_;
    QVector<quesail::LanceTableInfo> lanceTables_;
    QLabel *lanceRootLabel_ = nullptr;
    Button *lanceRefreshBtn_ = nullptr;
    Button *lanceSwitchDirBtn_ = nullptr;
    QSplitter *lanceSplitter_ = nullptr;
    QTableWidget *lanceTable_ = nullptr;
    QLabel *lanceDetailTitle_ = nullptr;
    Button *copyDuckDbBtn_ = nullptr;
    Button *copyPythonBtn_ = nullptr;
    QPlainTextEdit *snippetViewer_ = nullptr;
};

} // namespace quesail::ui
