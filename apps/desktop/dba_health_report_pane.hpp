// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/dba_health_report.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QPointer>
#include <QVector>

class MainWindow;
class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;
class QTextBrowser;
class QThread;
class QWidget;

namespace quesail::ui {

class Select;

/**
 * Cross-database DBA health inspection, scoring, preview, and Markdown/HTML/PDF exporter pane.
 */
class DbaHealthReportPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit DbaHealthReportPane(const ConnectionProfile &profile,
                                 bool embeddedInTab = true,
                                 QWidget *parent = nullptr);
    ~DbaHealthReportPane() override;

    DatabaseKind driver() const { return profile_.driver; }
    QString connectionKey() const;
    QJsonObject sessionState() const override;

    void loadDemoReport();
    void switchToPage(int index);
    int currentPageIndex() const;
    int healthScore() const;
    void refreshThemeStyles();

signals:
    void closeRequested();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildOverviewPage();
    QWidget *buildFindingsPage();
    QWidget *buildHtmlPreviewPage();
    QWidget *buildMarkdownPage();
    QWidget *buildFooterBar();
    QWidget *wrapInScrollPage(QWidget *content);
    QFrame *makeCard(QWidget *parent);
    QTableWidget *makeStyledTable(const QStringList &headers,
                                  const QVector<int> &widths,
                                  QWidget *parent);

    void applyReport(const DbaHealthReport &report);
    void populateOverview();
    void populateFindingsTable();
    void updateRemediationPreview(int row);
    void setScoreBadge(int score, bool hasReport);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void applyLabelColor(QLabel *label, const QString &colorValue);

    void onRunLiveInspection();
    void onExportMarkdown();
    void onExportHtml();
    void onExportPdf();
    void onCopyMarkdown();
    bool writeTextExport(const QString &path, const QString &content, const QString &formatLabel);
    QString defaultExportBaseName() const;

    ConnectionProfile profile_;
    bool embeddedInTab_ = true;
    DbaHealthReport report_;
    bool hasReport_ = false;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QVector<int> filteredItemIndices_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *scoreBadge_ = nullptr;
    PushButton *liveBtn_ = nullptr;
    PushButton *demoBtn_ = nullptr;
    PushButton *exportMdBtn_ = nullptr;
    PushButton *exportHtmlBtn_ = nullptr;
    PushButton *exportPdfBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Overview & Scoring
    QLabel *overviewScoreValue_ = nullptr;
    QLabel *overviewScoreBand_ = nullptr;
    QLabel *overviewMetaLabel_ = nullptr;
    QLabel *statPassValue_ = nullptr;
    QLabel *statInfoValue_ = nullptr;
    QLabel *statWarnValue_ = nullptr;
    QLabel *statCriticalValue_ = nullptr;
    QTableWidget *categoryTable_ = nullptr;

    // Page 1: Findings & Remediation
    Select *severityFilter_ = nullptr;
    QLabel *findingsCountLabel_ = nullptr;
    QTableWidget *findingsTable_ = nullptr;
    MultiLineInput *remediationView_ = nullptr;

    // Page 2: HTML Preview
    QTextBrowser *htmlView_ = nullptr;

    // Page 3: Markdown Source
    MultiLineInput *markdownView_ = nullptr;

    // Footer
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

void openDbaHealthReportPane(MainWindow *window, const ConnectionProfile &profile);

} // namespace quesail::ui
