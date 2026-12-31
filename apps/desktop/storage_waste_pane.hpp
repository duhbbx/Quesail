// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/storage_waste_advisor.hpp"
#include "workspace_pane.hpp"

#include <QVector>

#include <atomic>
#include <functional>

class QEvent;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QThread;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class ObjectGrid;
class PushButton;
class ScopeCascadeController;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * Interactive workspace pane for Storage & Index Waste Advisor.
 * Runs bounded read-only catalog scans on a worker thread and sends reviewed
 * low-lock remediation SQL to the Query Editor (never executes DDL directly).
 */
class StorageWastePane final : public WorkspacePane {
    Q_OBJECT

public:
    StorageWastePane(const QVector<quesail::ConnectionProfile> &profiles,
                     const QString &initialProfileId = {},
                     const QString &initialDatabase = {},
                     const QString &initialSchema = {},
                     QWidget *parent = nullptr);
    ~StorageWastePane() override;

    QJsonObject sessionState() const override;
    void setBusy(bool busy) override;
    void setCachedNamespacesProvider(std::function<QVector<quesail::CatalogNode>(const QString &)> fn);

signals:
    void openSqlInEditor(const QString &sql,
                         const QString &profileId,
                         const QString &database,
                         const QString &schema);

protected:
    void changeEvent(QEvent *event) override;

private:
    class FindingsTableModel;

    void buildUi();
    void populateProfiles(const QString &initialProfileId);
    void applyThemeStyling();
    void startScan();
    void cancelScan();
    void finishScanOnGui(const quesail::StorageWasteReport &report, quint64 gen);
    void applyCategoryFilter();
    void updateKpiCards();
    void updateSelectionPreview();
    void updateActionStates();
    void exportReport();
    void copyPreviewSql();
    void emitOpenSelectedSql();
    quesail::ConnectionProfile currentProfile() const;
    QString buildCheckedOrSelectedSql() const;
    void waitForWorkerCleanup();

    QVector<quesail::ConnectionProfile> profiles_;
    QString initialSchema_;
    std::function<QVector<quesail::CatalogNode>(const QString &)> cachedNamespaces_;
    quesail::ui::ScopeCascadeController *scopeCascade_ = nullptr;

    QFrame *topCard_ = nullptr;
    quesail::ui::Select *connSelect_ = nullptr;
    quesail::ui::Select *dbInput_ = nullptr;
    quesail::ui::Select *schemaInput_ = nullptr;
    quesail::ui::CheckBox *chkUnused_ = nullptr;
    quesail::ui::CheckBox *chkRedundant_ = nullptr;
    quesail::ui::CheckBox *chkBloat_ = nullptr;
    quesail::ui::CheckBox *chkOversized_ = nullptr;
    quesail::ui::CheckBox *chkColdPart_ = nullptr;
    quesail::ui::NumberInput *coldDaysSpin_ = nullptr;

    quesail::ui::PushButton *scanBtn_ = nullptr;
    quesail::ui::Button *cancelBtn_ = nullptr;
    quesail::ui::Button *exportBtn_ = nullptr;
    quesail::ui::Button *openSqlBtn_ = nullptr;
    quesail::ui::Button *copySqlBtn_ = nullptr;

    QProgressBar *progressBar_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QFrame *kpiCardReclaim_ = nullptr;
    QFrame *kpiCardIndex_ = nullptr;
    QFrame *kpiCardBloat_ = nullptr;
    QFrame *kpiCardColPart_ = nullptr;
    QLabel *kpiValReclaim_ = nullptr;
    QLabel *kpiValIndex_ = nullptr;
    QLabel *kpiValBloat_ = nullptr;
    QLabel *kpiValColPart_ = nullptr;

    quesail::ui::Select *categoryFilter_ = nullptr;
    quesail::ui::Button *selectAllBtn_ = nullptr;
    quesail::ui::Button *clearAllBtn_ = nullptr;
    quesail::ui::ObjectGrid *findingsTable_ = nullptr;
    FindingsTableModel *findingsModel_ = nullptr;

    QFrame *previewCard_ = nullptr;
    QLabel *riskNoteLabel_ = nullptr;
    QPlainTextEdit *sqlPreviewEdit_ = nullptr;

    quesail::StorageWasteReport lastReport_;
    bool externalBusy_ = false;
    bool scanning_ = false;
    std::atomic<quint64> scanGen_{0};
    quesail::Cancellation activeCancel_;
    QThread *workerThread_ = nullptr;
};
