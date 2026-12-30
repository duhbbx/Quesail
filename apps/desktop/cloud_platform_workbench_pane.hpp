// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cloud_platform_client.hpp"
#include "quesail/types.hpp"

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
class SingleLineStatusLabel;
class TextInput;

class CloudPlatformWorkbenchPane final : public QWidget {
    Q_OBJECT

public:
    explicit CloudPlatformWorkbenchPane(const quesail::ConnectionProfile &profile,
                                        QWidget *parent = nullptr);
    ~CloudPlatformWorkbenchPane() override;

    void refreshAll();
    void loadNextPage();
    void loadPrevPage();
    void requestPgDraft();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QLabel *engineBadge() const { return engineBadge_; }
    QTableWidget *resourceTable() const { return resourceTable_; }
    QTableWidget *recordsTable() const { return recordsTable_; }
    QPlainTextEdit *detailJsonEdit() const { return detailJsonEdit_; }
    TextInput *filterInput() const { return filterInput_; }
    Button *draftPgButton() const { return draftPgBtn_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }

signals:
    void createConnectionDraftRequested(const quesail::ConnectionProfile &draft);

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void applyThemeStyles();
    void updateActionStates();
    void setStatus(const QString &text, const QString &tone = QStringLiteral("muted"));
    QString engineDisplayName() const;
    QString selectedResourceId() const;
    QString selectedRecordId() const;
    QString selectedNeonEndpointHost() const;
    QString selectedNeonEndpointId() const;

    // Loaders
    void refreshSupabase();
    void refreshNeon();
    void refreshPocketBase();
    void loadSupabaseTableRows(const QString &tableName, int offset);
    void loadSupabaseAuxTabs();
    void loadNeonProjectDetails(const QString &projectId);
    void loadPocketBaseRecords(const QString &collectionName, int page);
    void checkPocketBaseHealthAsync();
    void runNeonEndpointAction(bool start);
    void createPocketBaseRecordInteractive();
    void deleteSelectedPocketBaseRecord();

    // Rendering
    void populateResourceTable();
    void populateRecordsPage(const quesail::CloudPlatformPageResult &page);
    void populateSupabaseBuckets();
    void populateSupabaseUsers();
    void populateNeonBranches();
    void populateNeonEndpoints();
    void updateDetailFromSelection();
    void onResourceSelectionChanged();
    void onFilterChanged();
    void applyLocalRowFilter();

    quesail::ConnectionProfile profile_;

    // Cached data
    QVector<quesail::CloudPlatformTableInfo> sbTables_;
    QVector<quesail::CloudPlatformStorageBucket> sbBuckets_;
    QVector<quesail::CloudPlatformAuthUser> sbUsers_;
    QVector<quesail::NeonProjectInfo> neonProjects_;
    QVector<quesail::NeonBranchInfo> neonBranches_;
    QVector<quesail::NeonEndpointInfo> neonEndpoints_;
    QVector<quesail::PocketBaseCollectionInfo> pbCollections_;
    quesail::CloudPlatformPageResult currentPage_;

    QString activeResourceId_;
    int currentOffset_ = 0;
    int currentPageNum_ = 1;
    bool busy_ = false;
    bool pageBusy_ = false;
    quint64 listGen_ = 0;
    quint64 detailGen_ = 0;

    // Widgets
    QLabel *engineBadge_ = nullptr;
    QLabel *hostLabel_ = nullptr;
    Button *refreshBtn_ = nullptr;
    Button *healthBtn_ = nullptr;
    Button *prevPageBtn_ = nullptr;
    Button *nextPageBtn_ = nullptr;
    Button *startEndpointBtn_ = nullptr;
    Button *suspendEndpointBtn_ = nullptr;
    Button *createRecordBtn_ = nullptr;
    Button *deleteRecordBtn_ = nullptr;
    Button *draftPgBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    QSplitter *mainSplitter_ = nullptr;
    QSplitter *rightSplitter_ = nullptr;
    TextInput *resourceSearchInput_ = nullptr;
    QTableWidget *resourceTable_ = nullptr;
    TextInput *filterInput_ = nullptr;
    Button *applyFilterBtn_ = nullptr;
    QTabWidget *rightTabs_ = nullptr;
    QTableWidget *recordsTable_ = nullptr;
    QTableWidget *auxTableA_ = nullptr; // Supabase Buckets / Neon Branches
    QTableWidget *auxTableB_ = nullptr; // Supabase Auth Users
    QPlainTextEdit *detailJsonEdit_ = nullptr;
};

} // namespace quesail::ui
