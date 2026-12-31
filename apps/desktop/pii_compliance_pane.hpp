// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "workspace_pane.hpp"

#include <QVector>
#include <functional>

class QEvent;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;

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
 * Workspace pane for one-click privacy compliance & residual sensitive data scanning
 * ("测试库排雷"), featuring KPI summaries, redacted finding inspection, report exports,
 * and transaction-wrapped in-place anonymization SQL generation.
 */
class PiiCompliancePane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit PiiCompliancePane(const QVector<quesail::ConnectionProfile> &profiles,
                               const QString &initialProfileId = {},
                               const QString &initialDatabase = {},
                               const QString &initialSchema = {},
                               QWidget *parent = nullptr);
    ~PiiCompliancePane() override;

    QJsonObject sessionState() const override;
    void setBusy(bool busy) override;
    void setCachedNamespacesProvider(std::function<QVector<quesail::CatalogNode>(const QString &)> fn);

signals:
    void openSqlInEditor(const QString &sql,
                         const QString &profileId,
                         const QString &database,
                         const QString &schema);
    void complianceReportReady(const QString &profileId,
                               const quesail::ComplianceScanReport &report);

protected:
    void changeEvent(QEvent *event) override;

private:
    class FindingsTableModel;

    void buildUi(const QString &initialProfileId,
                 const QString &initialDatabase,
                 const QString &initialSchema);
    QFrame *buildKpiCard(const QString &titleText,
                         QLabel **valueLabelOut,
                         QWidget *parent);
    void populateConnections(const QString &initialProfileId);
    void applyThemeStyling();
    void updateKpiCards();
    void updateSqlPreview();
    void updateActionStates();

    void startScan();
    void cancelScan();
    void applyScanReport(const quesail::ComplianceScanReport &report, quint64 generation);
    void onRiskFilterChanged();
    void exportMarkdown();
    void exportJson();
    void openSelectedSqlInEditor();

    const quesail::ConnectionProfile *selectedProfile() const;
    quesail::DatabaseKind activeDriverKind() const;
    quesail::ComplianceScanOptions collectScanOptions() const;

    QVector<quesail::ConnectionProfile> profiles_;
    QString initialSchema_;
    std::function<QVector<quesail::CatalogNode>(const QString &)> cachedNamespaces_;
    quesail::ui::ScopeCascadeController *scopeCascade_ = nullptr;

    QFrame *configCard_ = nullptr;
    quesail::ui::Select *connSelect_ = nullptr;
    quesail::ui::Select *dbInput_ = nullptr;
    quesail::ui::Select *schemaInput_ = nullptr;
    quesail::ui::NumberInput *sampleRowsSpin_ = nullptr;
    quesail::ui::NumberInput *maxTablesSpin_ = nullptr;
    quesail::ui::CheckBox *scanPiiCheck_ = nullptr;
    quesail::ui::CheckBox *scanSecretsCheck_ = nullptr;
    quesail::ui::CheckBox *ignorePlaceholderEmailsCheck_ = nullptr;
    quesail::ui::CheckBox *ignorePasswordHashesCheck_ = nullptr;
    quesail::ui::TextInput *customRegexInput_ = nullptr;
    quesail::ui::PushButton *startScanBtn_ = nullptr;
    quesail::ui::Button *cancelScanBtn_ = nullptr;
    quesail::ui::Button *exportMdBtn_ = nullptr;
    quesail::ui::Button *exportJsonBtn_ = nullptr;

    QFrame *kpiOverallCard_ = nullptr;
    QFrame *kpiTablesCard_ = nullptr;
    QFrame *kpiColumnsCard_ = nullptr;
    QFrame *kpiCriticalCard_ = nullptr;
    QLabel *kpiOverallValue_ = nullptr;
    QLabel *kpiTablesValue_ = nullptr;
    QLabel *kpiColumnsValue_ = nullptr;
    QLabel *kpiCriticalValue_ = nullptr;

    QLabel *statusLabel_ = nullptr;
    quesail::ui::Select *riskFilterSelect_ = nullptr;
    quesail::ui::ObjectGrid *findingsTable_ = nullptr;
    FindingsTableModel *findingsModel_ = nullptr;
    QPlainTextEdit *sqlPreviewEdit_ = nullptr;
    quesail::ui::PushButton *openSqlBtn_ = nullptr;

    quesail::ComplianceScanReport currentReport_;
    quesail::Cancellation scanCancel_;
    bool scanning_ = false;
    bool externalBusy_ = false;
    quint64 scanGen_ = 0;
};
