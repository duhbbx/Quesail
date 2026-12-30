// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_health_report_pane.hpp"
#include "main_window.hpp"
#include "quesail/database_types.hpp"
#include "workspace_tabs.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMarginsF>
#include <QMetaObject>
#include <QPageLayout>
#include <QPageSize>
#include <QPalette>
#include <QPdfWriter>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextBrowser>
#include <QTextDocument>
#include <QThread>
#include <QVBoxLayout>

#include <stdexcept>

namespace quesail::ui {
namespace {

QTableWidgetItem *makeTextItem(const QString &text,
                               Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(align);
    return item;
}

QString scoreBadgeKind(int score) {
    if (score >= 80)
        return QStringLiteral("success");
    if (score >= 50)
        return QStringLiteral("warning");
    return QStringLiteral("danger");
}

QString scoreBandText(int score) {
    if (score >= 85)
        return trText(QStringLiteral("整体健康，运行平稳"));
    if (score >= 65)
        return trText(QStringLiteral("整体良好，存在少量优化项"));
    if (score >= 45)
        return trText(QStringLiteral("存在风险项，建议尽快跟进"));
    return trText(QStringLiteral("高风险状态，需立即排查"));
}

QString severityTokenColor(DbaCheckSeverity sev, const ThemeColorTokens &colors) {
    switch (sev) {
    case DbaCheckSeverity::Pass: return colors.success;
    case DbaCheckSeverity::Info: return colors.accent;
    case DbaCheckSeverity::Warn: return colors.warning;
    case DbaCheckSeverity::Critical: return colors.danger;
    }
    return colors.textPrimary;
}

QString sanitizeFileToken(const QString &raw) {
    QString out;
    out.reserve(int(raw.size()));
    for (int i = 0; i < int(raw.size()); ++i) {
        const QChar ch = raw.at(i);
        if (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_'))
            out.append(ch);
        else if (ch.isSpace())
            out.append(QLatin1Char('_'));
    }
    return out.isEmpty() ? QStringLiteral("database") : out.left(40);
}

QVector<DbaCheckCategory> allCategories() {
    return QVector<DbaCheckCategory>{
        DbaCheckCategory::Connectivity,
        DbaCheckCategory::Performance,
        DbaCheckCategory::Locks,
        DbaCheckCategory::Storage,
        DbaCheckCategory::ReplicationBackup,
        DbaCheckCategory::SecurityParams
    };
}

} // namespace

DbaHealthReportPane::DbaHealthReportPane(const ConnectionProfile &profile,
                                         bool embeddedInTab,
                                         QWidget *parent)
    : WorkspacePane(parent), profile_(profile), embeddedInTab_(embeddedInTab) {
    kind = WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = profile_.database;
    setObjectName(QStringLiteral("dbaHealthPane"));

    buildUi();
    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    setStatusMessage(trText(QStringLiteral("点击“执行实机体检”或“生成演示报告”开始")));
}

DbaHealthReportPane::~DbaHealthReportPane() {
    if (activeCancel_)
        activeCancel_->store(true);
}

QString DbaHealthReportPane::connectionKey() const {
    if (!profile_.id.trimmed().isEmpty())
        return profile_.id.trimmed();
    return QStringLiteral("%1|%2|%3|%4")
        .arg(databaseKindKey(profile_.driver), profile_.host.trimmed())
        .arg(profile_.port)
        .arg(profile_.database.trimmed());
}

QJsonObject DbaHealthReportPane::sessionState() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("tool"), QStringLiteral("dbaHealthReport"));
    obj.insert(QStringLiteral("profileId"), profile_.id);
    obj.insert(QStringLiteral("database"), profile_.database);
    obj.insert(QStringLiteral("page"), currentPageIndex());
    return obj;
}

void DbaHealthReportPane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    root->addWidget(buildHeaderCard());

    auto *body = new QWidget(this);
    auto *bodyLayout = new QHBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(10);

    sidebar_ = new CategoryList(body);
    sidebar_->setObjectName(QStringLiteral("dbaHealthSidebar"));
    sidebar_->setFixedWidth(188);
    sidebar_->addItem(trText(QStringLiteral("体检总览与评分")));
    sidebar_->addItem(trText(QStringLiteral("明细项与修复建议")));
    sidebar_->addItem(trText(QStringLiteral("HTML 预览")));
    sidebar_->addItem(trText(QStringLiteral("Markdown 源码")));
    bodyLayout->addWidget(sidebar_);

    pages_ = new QStackedWidget(body);
    pages_->setObjectName(QStringLiteral("dbaHealthPages"));
    pages_->addWidget(buildOverviewPage());
    pages_->addWidget(buildFindingsPage());
    pages_->addWidget(buildHtmlPreviewPage());
    pages_->addWidget(buildMarkdownPage());
    bodyLayout->addWidget(pages_, 1);

    connect(sidebar_, &CategoryList::currentRowChanged, pages_, &QStackedWidget::setCurrentIndex);
    sidebar_->setCurrentRow(0);

    root->addWidget(body, 1);
    root->addWidget(buildFooterBar());
}

QFrame *DbaHealthReportPane::makeCard(QWidget *parent) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cards_.append(card);
    return card;
}

QWidget *DbaHealthReportPane::wrapInScrollPage(QWidget *content) {
    auto *scroll = new QScrollArea(pages_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    return scroll;
}

QTableWidget *DbaHealthReportPane::makeStyledTable(const QStringList &headers,
                                                     const QVector<int> &widths,
                                                     QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setHorizontalHeaderLabels(headers);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(30);
    table->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i) {
        if (widths.at(i) > 0)
            table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

QWidget *DbaHealthReportPane::buildHeaderCard() {
    auto *card = makeCard(this);
    auto *outer = new QVBoxLayout(card);
    outer->setContentsMargins(16, 12, 16, 12);
    outer->setSpacing(10);

    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(12);

    auto *iconLabel = new QLabel(card);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setPixmap(databaseIcon(profile_.driver).pixmap(28, 28));
    topRow->addWidget(iconLabel);

    auto *textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(2);

    auto *title = new QLabel(trText(QStringLiteral("DBA 一键健康体检")), card);
    applyRelativeFont(title, 3, true);
    textCol->addWidget(title);

    auto *subtitle = new QLabel(sanitizeHealthConnectionLabel(profile_), card);
    subtitle->setProperty("i18nSkip", true);
    subtitle->setProperty("muted", true);
    textCol->addWidget(subtitle);
    topRow->addLayout(textCol, 1);

    const QString engineLabel = profile_.driver == DatabaseKind::Unknown
                                    ? QStringLiteral("Generic SQL")
                                    : databaseKindName(profile_.driver);
    engineBadge_ = makeBadgeLabel(engineLabel, QStringLiteral("default"), card);
    engineBadge_->setObjectName(QStringLiteral("dbaHealthEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    topRow->addWidget(engineBadge_);

    scoreBadge_ = makeBadgeLabel(trText(QStringLiteral("未体检")), QStringLiteral("default"), card);
    scoreBadge_->setObjectName(QStringLiteral("dbaHealthScoreBadge"));
    topRow->addWidget(scoreBadge_);
    outer->addLayout(topRow);

    auto *actionRow = new QHBoxLayout();
    actionRow->setSpacing(8);

    liveBtn_ = new PushButton(trText(QStringLiteral("执行实机体检")), card);
    liveBtn_->setObjectName(QStringLiteral("dbaHealthLiveBtn"));
    liveBtn_->setProperty("primary", true);
    connect(liveBtn_, &PushButton::clicked, this, [this] { onRunLiveInspection(); });
    actionRow->addWidget(liveBtn_);

    demoBtn_ = new PushButton(trText(QStringLiteral("生成演示报告")), card);
    demoBtn_->setObjectName(QStringLiteral("dbaHealthDemoBtn"));
    connect(demoBtn_, &PushButton::clicked, this, [this] { loadDemoReport(); });
    actionRow->addWidget(demoBtn_);

    actionRow->addStretch(1);

    exportMdBtn_ = new PushButton(trText(QStringLiteral("导出 Markdown")), card);
    exportMdBtn_->setObjectName(QStringLiteral("dbaHealthExportMdBtn"));
    connect(exportMdBtn_, &PushButton::clicked, this, [this] { onExportMarkdown(); });
    actionRow->addWidget(exportMdBtn_);

    exportHtmlBtn_ = new PushButton(trText(QStringLiteral("导出 HTML")), card);
    exportHtmlBtn_->setObjectName(QStringLiteral("dbaHealthExportHtmlBtn"));
    connect(exportHtmlBtn_, &PushButton::clicked, this, [this] { onExportHtml(); });
    actionRow->addWidget(exportHtmlBtn_);

    exportPdfBtn_ = new PushButton(trText(QStringLiteral("导出 PDF")), card);
    exportPdfBtn_->setObjectName(QStringLiteral("dbaHealthExportPdfBtn"));
    connect(exportPdfBtn_, &PushButton::clicked, this, [this] { onExportPdf(); });
    actionRow->addWidget(exportPdfBtn_);

    outer->addLayout(actionRow);
    return card;
}

QWidget *DbaHealthReportPane::buildOverviewPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Score summary card
    auto *summaryCard = makeCard(container);
    auto *sLayout = new QHBoxLayout(summaryCard);
    sLayout->setContentsMargins(16, 16, 16, 16);
    sLayout->setSpacing(18);

    overviewScoreValue_ = new QLabel(QStringLiteral("--"), summaryCard);
    overviewScoreValue_->setObjectName(QStringLiteral("dbaHealthOverviewScore"));
    overviewScoreValue_->setProperty("i18nSkip", true);
    applyRelativeFont(overviewScoreValue_, 16, true);
    sLayout->addWidget(overviewScoreValue_);

    auto *metaCol = new QVBoxLayout();
    metaCol->setSpacing(4);
    auto *scoreHeading = new QLabel(trText(QStringLiteral("综合健康评分（满分 100）")), summaryCard);
    applyRelativeFont(scoreHeading, 1, true);
    metaCol->addWidget(scoreHeading);

    overviewScoreBand_ = new QLabel(trText(QStringLiteral("尚未生成体检报告")), summaryCard);
    applyRelativeFont(overviewScoreBand_, 0, false);
    metaCol->addWidget(overviewScoreBand_);

    overviewMetaLabel_ = new QLabel(sanitizeHealthConnectionLabel(profile_), summaryCard);
    overviewMetaLabel_->setProperty("i18nSkip", true);
    overviewMetaLabel_->setProperty("muted", true);
    metaCol->addWidget(overviewMetaLabel_);
    sLayout->addLayout(metaCol, 1);
    pageLayout->addWidget(summaryCard);

    // 4 Stat Cards Row
    auto *statsRow = new QHBoxLayout();
    statsRow->setSpacing(10);
    auto addStatCard = [&](const QString &title, QLabel *&valueOut, const QString &objName) {
        auto *card = makeCard(container);
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(14, 12, 14, 12);
        layout->setSpacing(4);

        auto *caption = new QLabel(title, card);
        caption->setProperty("muted", true);
        layout->addWidget(caption);

        valueOut = new QLabel(QStringLiteral("0"), card);
        valueOut->setObjectName(objName);
        valueOut->setProperty("i18nSkip", true);
        applyRelativeFont(valueOut, 10, true);
        layout->addWidget(valueOut);
        statsRow->addWidget(card, 1);
    };
    addStatCard(trText(QStringLiteral("通过")), statPassValue_, QStringLiteral("dbaHealthPassStat"));
    addStatCard(trText(QStringLiteral("提示")), statInfoValue_, QStringLiteral("dbaHealthInfoStat"));
    addStatCard(trText(QStringLiteral("警告")), statWarnValue_, QStringLiteral("dbaHealthWarnStat"));
    addStatCard(trText(QStringLiteral("严重")), statCriticalValue_, QStringLiteral("dbaHealthCriticalStat"));
    pageLayout->addLayout(statsRow);

    // Category Breakdown Table Card
    auto *catCard = makeCard(container);
    auto *catLayout = new QVBoxLayout(catCard);
    catLayout->setContentsMargins(16, 16, 16, 16);
    catLayout->setSpacing(10);

    auto *catTitle = new QLabel(trText(QStringLiteral("六大维度体检分布")), catCard);
    applyRelativeFont(catTitle, 1, true);
    catLayout->addWidget(catTitle);

    categoryTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("检查维度")),
            trText(QStringLiteral("通过")),
            trText(QStringLiteral("提示")),
            trText(QStringLiteral("警告")),
            trText(QStringLiteral("严重")),
            trText(QStringLiteral("维度评估"))
        },
        QVector<int>{170, 72, 72, 72, 72, 180},
        catCard);
    categoryTable_->setObjectName(QStringLiteral("dbaHealthCategoryTable"));
    categoryTable_->setMinimumHeight(230);
    catLayout->addWidget(categoryTable_, 1);
    pageLayout->addWidget(catCard, 1);

    return wrapInScrollPage(container);
}

QWidget *DbaHealthReportPane::buildFindingsPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(12);

    // Filter + Table Card
    auto *listCard = makeCard(container);
    auto *lLayout = new QVBoxLayout(listCard);
    lLayout->setContentsMargins(16, 16, 16, 16);
    lLayout->setSpacing(10);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(10);
    auto *listTitle = new QLabel(trText(QStringLiteral("检查项明细")), listCard);
    applyRelativeFont(listTitle, 1, true);
    filterRow->addWidget(listTitle);
    filterRow->addStretch(1);

    filterRow->addWidget(new QLabel(trText(QStringLiteral("严重度筛选")), listCard));
    severityFilter_ = new Select(listCard);
    severityFilter_->setObjectName(QStringLiteral("dbaHealthSeverityFilter"));
    severityFilter_->setMinimumWidth(140);
    severityFilter_->addItem(trText(QStringLiteral("全部")), QStringLiteral("all"));
    severityFilter_->addItem(trText(QStringLiteral("严重")), QStringLiteral("critical"));
    severityFilter_->addItem(trText(QStringLiteral("警告")), QStringLiteral("warn"));
    severityFilter_->addItem(trText(QStringLiteral("提示")), QStringLiteral("info"));
    severityFilter_->addItem(trText(QStringLiteral("通过")), QStringLiteral("pass"));
    connect(severityFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { populateFindingsTable(); });
    filterRow->addWidget(severityFilter_);

    findingsCountLabel_ = new QLabel(trText(QStringLiteral("共 0 项")), listCard);
    findingsCountLabel_->setProperty("i18nSkip", true);
    findingsCountLabel_->setProperty("muted", true);
    filterRow->addWidget(findingsCountLabel_);
    lLayout->addLayout(filterRow);

    findingsTable_ = makeStyledTable(
        QStringList{
            trText(QStringLiteral("严重度")),
            trText(QStringLiteral("维度")),
            trText(QStringLiteral("检查项")),
            trText(QStringLiteral("指标摘要")),
            trText(QStringLiteral("说明"))
        },
        QVector<int>{74, 108, 175, 160, 220},
        listCard);
    findingsTable_->setObjectName(QStringLiteral("dbaHealthFindingsTable"));
    findingsTable_->setMinimumHeight(260);
    connect(findingsTable_, &QTableWidget::currentCellChanged,
            this, [this](int row, int, int, int) { updateRemediationPreview(row); });
    lLayout->addWidget(findingsTable_, 1);
    pageLayout->addWidget(listCard, 2);

    // Remediation SQL Card
    auto *remCard = makeCard(container);
    auto *rLayout = new QVBoxLayout(remCard);
    rLayout->setContentsMargins(16, 14, 16, 14);
    rLayout->setSpacing(8);

    auto *remHeader = new QHBoxLayout();
    auto *remTitle = new QLabel(trText(QStringLiteral("选中项修复建议与参考 SQL")), remCard);
    applyRelativeFont(remTitle, 1, true);
    remHeader->addWidget(remTitle);
    remHeader->addStretch(1);

    auto *copySqlBtn = new PushButton(trText(QStringLiteral("复制 SQL")), remCard);
    connect(copySqlBtn, &PushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(remediationView_->toPlainText());
        setStatusMessage(trText(QStringLiteral("已复制修复参考 SQL")));
    });
    remHeader->addWidget(copySqlBtn);
    rLayout->addLayout(remHeader);

    remediationView_ = new MultiLineInput(remCard);
    remediationView_->setObjectName(QStringLiteral("dbaHealthRemediationView"));
    remediationView_->setReadOnly(true);
    remediationView_->setProperty("i18nSkip", true);
    remediationView_->setMinimumHeight(110);
    remediationView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    rLayout->addWidget(remediationView_);
    pageLayout->addWidget(remCard, 1);

    return wrapInScrollPage(container);
}

QWidget *DbaHealthReportPane::buildHtmlPreviewPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    auto *card = makeCard(container);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(8);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("HTML 可打印报告预览")), card);
    applyRelativeFont(title, 1, true);
    header->addWidget(title);
    header->addStretch(1);
    layout->addLayout(header);

    htmlView_ = new QTextBrowser(card);
    htmlView_->setObjectName(QStringLiteral("dbaHealthHtmlView"));
    htmlView_->setProperty("i18nSkip", true);
    htmlView_->setOpenExternalLinks(false);
    htmlView_->setOpenLinks(false);
    htmlView_->setReadOnly(true);
    layout->addWidget(htmlView_, 1);
    pageLayout->addWidget(card, 1);

    return container;
}

QWidget *DbaHealthReportPane::buildMarkdownPage() {
    auto *container = new QWidget(pages_);
    auto *pageLayout = new QVBoxLayout(container);
    pageLayout->setContentsMargins(0, 0, 4, 0);
    pageLayout->setSpacing(10);

    auto *card = makeCard(container);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(8);

    auto *header = new QHBoxLayout();
    auto *title = new QLabel(trText(QStringLiteral("Markdown 源码")), card);
    applyRelativeFont(title, 1, true);
    header->addWidget(title);
    header->addStretch(1);

    auto *copyBtn = new PushButton(trText(QStringLiteral("复制 Markdown")), card);
    connect(copyBtn, &PushButton::clicked, this, [this] { onCopyMarkdown(); });
    header->addWidget(copyBtn);
    layout->addLayout(header);

    markdownView_ = new MultiLineInput(card);
    markdownView_->setObjectName(QStringLiteral("dbaHealthMarkdownView"));
    markdownView_->setReadOnly(true);
    markdownView_->setProperty("i18nSkip", true);
    markdownView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(markdownView_, 1);
    pageLayout->addWidget(card, 1);

    return container;
}

QWidget *DbaHealthReportPane::buildFooterBar() {
    auto *bar = new QWidget(this);
    auto *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(8);

    footerStatus_ = new SingleLineStatusLabel(bar);
    footerStatus_->setObjectName(QStringLiteral("dbaHealthFooterStatus"));
    footerStatus_->setProperty("i18nSkip", true);
    layout->addWidget(footerStatus_, 1);

    cancelBtn_ = new PushButton(trText(QStringLiteral("取消任务")), bar);
    cancelBtn_->setObjectName(QStringLiteral("dbaHealthCancelBtn"));
    cancelBtn_->setEnabled(false);
    connect(cancelBtn_, &PushButton::clicked, this, [this] { cancelActiveTask(); });
    layout->addWidget(cancelBtn_);

    if (!embeddedInTab_) {
        closeBtn_ = new PushButton(trText(QStringLiteral("关闭")), bar);
        closeBtn_->setObjectName(QStringLiteral("dbaHealthCloseBtn"));
        connect(closeBtn_, &PushButton::clicked, this, [this] { emit closeRequested(); });
        layout->addWidget(closeBtn_);
    }
    return bar;
}

void DbaHealthReportPane::applyLabelColor(QLabel *label, const QString &colorValue) {
    if (!label || colorValue.isEmpty())
        return;
    QPalette pal = label->palette();
    pal.setColor(QPalette::WindowText, QColor(colorValue));
    label->setPalette(pal);
}

void DbaHealthReportPane::refreshThemeStyles() {
    applyTheme(this);
    const ThemeColorTokens colors = activeThemeSpec().colors;
    for (int i = 0; i < int(cards_.size()); ++i) {
        QFrame *card = cards_.at(i);
        if (!card)
            continue;
        styleCardPanel(card);
        if (auto *st = card->style()) {
            st->unpolish(card);
            st->polish(card);
        }
        card->update();
    }
    applyLabelColor(statPassValue_, colors.success);
    applyLabelColor(statInfoValue_, colors.accent);
    applyLabelColor(statWarnValue_, colors.warning);
    applyLabelColor(statCriticalValue_, colors.danger);
    if (hasReport_) {
        const QString scoreColor = report_.healthScore >= 80
                                       ? colors.success
                                       : (report_.healthScore >= 50 ? colors.warning : colors.danger);
        applyLabelColor(overviewScoreValue_, scoreColor);
    } else {
        applyLabelColor(overviewScoreValue_, colors.textMuted);
    }
}

void DbaHealthReportPane::loadDemoReport() {
    applyReport(buildDemoDbaHealthReport(profile_));
    setStatusMessage(trText(QStringLiteral("已生成演示健康体检报告（评分 %1 / 100）"))
                         .arg(report_.healthScore));
}

void DbaHealthReportPane::switchToPage(int index) {
    if (!sidebar_ || !pages_)
        return;
    if (index >= 0 && index < pages_->count()) {
        sidebar_->setCurrentRow(index);
        pages_->setCurrentIndex(index);
    }
}

int DbaHealthReportPane::currentPageIndex() const {
    return pages_ ? pages_->currentIndex() : -1;
}

int DbaHealthReportPane::healthScore() const {
    return hasReport_ ? report_.healthScore : -1;
}

void DbaHealthReportPane::applyReport(const DbaHealthReport &report) {
    report_ = report;
    finalizeDbaHealthReportCounts(report_);
    hasReport_ = true;

    setScoreBadge(report_.healthScore, true);
    if (engineBadge_ && !report_.engineName.isEmpty())
        engineBadge_->setText(report_.engineName);

    populateOverview();
    populateFindingsTable();

    if (htmlView_)
        htmlView_->setHtml(renderDbaHealthReportHtml(report_));
    if (markdownView_)
        markdownView_->setPlainText(renderDbaHealthReportMarkdown(report_));

    refreshThemeStyles();
}

void DbaHealthReportPane::populateOverview() {
    if (overviewScoreValue_)
        overviewScoreValue_->setText(QString::number(report_.healthScore));
    if (overviewScoreBand_)
        overviewScoreBand_->setText(scoreBandText(report_.healthScore));
    if (overviewMetaLabel_) {
        overviewMetaLabel_->setText(
            trText(QStringLiteral("%1  ·  生成时间 %2  ·  共 %3 项检查"))
                .arg(report_.connectionLabel, report_.generatedAtIso)
                .arg(int(report_.items.size())));
    }
    if (statPassValue_)
        statPassValue_->setText(QString::number(report_.passCount));
    if (statInfoValue_)
        statInfoValue_->setText(QString::number(report_.infoCount));
    if (statWarnValue_)
        statWarnValue_->setText(QString::number(report_.warnCount));
    if (statCriticalValue_)
        statCriticalValue_->setText(QString::number(report_.criticalCount));

    if (!categoryTable_)
        return;
    const QVector<DbaCheckCategory> cats = allCategories();
    const ThemeColorTokens colors = activeThemeSpec().colors;
    categoryTable_->setRowCount(int(cats.size()));
    for (int row = 0; row < int(cats.size()); ++row) {
        const DbaCheckCategory cat = cats.at(row);
        int p = 0;
        int inf = 0;
        int w = 0;
        int c = 0;
        for (int i = 0; i < int(report_.items.size()); ++i) {
            const DbaCheckItem &item = report_.items.at(i);
            if (item.category != cat)
                continue;
            switch (item.severity) {
            case DbaCheckSeverity::Pass: ++p; break;
            case DbaCheckSeverity::Info: ++inf; break;
            case DbaCheckSeverity::Warn: ++w; break;
            case DbaCheckSeverity::Critical: ++c; break;
            }
        }
        QString verdict = trText(QStringLiteral("未采样"));
        QString verdictColor = colors.textMuted;
        if (c > 0) {
            verdict = trText(QStringLiteral("存在严重风险"));
            verdictColor = colors.danger;
        } else if (w > 0) {
            verdict = trText(QStringLiteral("建议优化关注"));
            verdictColor = colors.warning;
        } else if (p > 0) {
            verdict = trText(QStringLiteral("状态健康"));
            verdictColor = colors.success;
        } else if (inf > 0) {
            verdict = trText(QStringLiteral("已记录提示"));
            verdictColor = colors.accent;
        }

        categoryTable_->setItem(row, 0, makeTextItem(dbaCheckCategoryLabel(cat)));
        categoryTable_->setItem(row, 1, makeTextItem(QString::number(p), Qt::AlignCenter));
        categoryTable_->setItem(row, 2, makeTextItem(QString::number(inf), Qt::AlignCenter));
        categoryTable_->setItem(row, 3, makeTextItem(QString::number(w), Qt::AlignCenter));
        categoryTable_->setItem(row, 4, makeTextItem(QString::number(c), Qt::AlignCenter));
        auto *verdictItem = makeTextItem(verdict);
        verdictItem->setForeground(QColor(verdictColor));
        categoryTable_->setItem(row, 5, verdictItem);
    }
}

void DbaHealthReportPane::populateFindingsTable() {
    if (!findingsTable_)
        return;
    const QString filterKey = severityFilter_
                                  ? severityFilter_->currentData().toString()
                                  : QStringLiteral("all");
    filteredItemIndices_.clear();
    for (int i = 0; i < int(report_.items.size()); ++i) {
        const QString key = dbaCheckSeverityKey(report_.items.at(i).severity);
        if (filterKey == QLatin1String("all") || filterKey == key)
            filteredItemIndices_.append(i);
    }

    const ThemeColorTokens colors = activeThemeSpec().colors;
    findingsTable_->setRowCount(int(filteredItemIndices_.size()));
    for (int row = 0; row < int(filteredItemIndices_.size()); ++row) {
        const DbaCheckItem &item = report_.items.at(filteredItemIndices_.at(row));
        auto *sevItem = makeTextItem(dbaCheckSeverityLabel(item.severity), Qt::AlignCenter);
        sevItem->setForeground(QColor(severityTokenColor(item.severity, colors)));
        findingsTable_->setItem(row, 0, sevItem);
        findingsTable_->setItem(row, 1, makeTextItem(dbaCheckCategoryLabel(item.category)));
        findingsTable_->setItem(row, 2, makeTextItem(item.title));
        findingsTable_->setItem(row, 3, makeTextItem(item.metricSummary));
        findingsTable_->setItem(row, 4, makeTextItem(item.detail));
    }

    if (findingsCountLabel_) {
        findingsCountLabel_->setText(
            trText(QStringLiteral("共 %1 项")).arg(int(filteredItemIndices_.size())));
    }

    if (!filteredItemIndices_.isEmpty()) {
        findingsTable_->selectRow(0);
        updateRemediationPreview(0);
    } else if (remediationView_) {
        remediationView_->clear();
    }
}

void DbaHealthReportPane::updateRemediationPreview(int row) {
    if (!remediationView_)
        return;
    if (row < 0 || row >= int(filteredItemIndices_.size())) {
        remediationView_->clear();
        return;
    }
    const DbaCheckItem &item = report_.items.at(filteredItemIndices_.at(row));
    remediationView_->setPlainText(item.remediationSql);
}

void DbaHealthReportPane::setScoreBadge(int score, bool hasReport) {
    if (!scoreBadge_)
        return;
    if (!hasReport) {
        scoreBadge_->setText(trText(QStringLiteral("未体检")));
        scoreBadge_->setProperty("badgeKind", QStringLiteral("default"));
    } else {
        scoreBadge_->setText(trText(QStringLiteral("健康分 %1")).arg(score));
        scoreBadge_->setProperty("badgeKind", scoreBadgeKind(score));
    }
    if (auto *st = scoreBadge_->style()) {
        st->unpolish(scoreBadge_);
        st->polish(scoreBadge_);
    }
}

void DbaHealthReportPane::setStatusMessage(const QString &text, const QString &tone) {
    if (footerStatus_) {
        footerStatus_->setText(text);
        setStatusLabelTone(footerStatus_, tone);
    }
}

void DbaHealthReportPane::setBusy(bool busy, const QString &message) {
    busy_ = busy;
    if (cancelBtn_)
        cancelBtn_->setEnabled(busy);
    PushButton *const buttons[] = {
        liveBtn_, demoBtn_, exportMdBtn_, exportHtmlBtn_, exportPdfBtn_
    };
    for (PushButton *btn : buttons) {
        if (btn)
            btn->setEnabled(!busy);
    }
    if (busy) {
        if (scoreBadge_) {
            scoreBadge_->setText(trText(QStringLiteral("体检中")));
            scoreBadge_->setProperty("badgeKind", QStringLiteral("warning"));
            if (auto *st = scoreBadge_->style()) {
                st->unpolish(scoreBadge_);
                st->polish(scoreBadge_);
            }
        }
        if (!message.isEmpty())
            setStatusMessage(message);
    }
}

void DbaHealthReportPane::cancelActiveTask() {
    if (activeCancel_) {
        activeCancel_->store(true);
        setStatusMessage(trText(QStringLiteral("正在取消实机体检")), QStringLiteral("warning"));
    }
}

void DbaHealthReportPane::onRunLiveInspection() {
    if (busy_) {
        setStatusMessage(trText(QStringLiteral("已有体检任务正在运行")), QStringLiteral("warning"));
        return;
    }
    activeCancel_ = cancellation();
    const Cancellation cancel = activeCancel_;
    const ConnectionProfile prof = profile_;
    QPointer<DbaHealthReportPane> self(this);
    setBusy(true, trText(QStringLiteral("正在执行实机只读体检")));

    QThread *thread = QThread::create([prof, cancel, self] {
        try {
            const DbaHealthReport report = runDbaHealthInspection(prof, cancel);
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, report] {
                    if (self.isNull())
                        return;
                    self->applyReport(report);
                    self->setBusy(false);
                    self->setStatusMessage(
                        trText(QStringLiteral("实机体检完成（评分 %1 / 100，共 %2 项）"))
                            .arg(report.healthScore)
                            .arg(int(report.items.size())),
                        report.criticalCount > 0 ? QStringLiteral("danger") : QString{});
                }, Qt::QueuedConnection);
            }
        } catch (const std::exception &e) {
            const QString err = redactSensitiveText(QString::fromUtf8(e.what()), prof.password);
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self, err] {
                    if (self.isNull())
                        return;
                    self->setBusy(false);
                    self->setScoreBadge(self->report_.healthScore, self->hasReport_);
                    self->setStatusMessage(
                        trText(QStringLiteral("体检异常：%1")).arg(err), QStringLiteral("danger"));
                }, Qt::QueuedConnection);
            }
        } catch (...) {
            if (!self.isNull()) {
                QMetaObject::invokeMethod(self.data(), [self] {
                    if (self.isNull())
                        return;
                    self->setBusy(false);
                    self->setScoreBadge(self->report_.healthScore, self->hasReport_);
                    self->setStatusMessage(
                        trText(QStringLiteral("体检执行发生未知异常")), QStringLiteral("danger"));
                }, Qt::QueuedConnection);
            }
        }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

QString DbaHealthReportPane::defaultExportBaseName() const {
    const QString eng = sanitizeFileToken(report_.engineName.isEmpty()
                                              ? databaseKindName(profile_.driver)
                                              : report_.engineName);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    return QStringLiteral("dba_health_%1_%2").arg(eng, stamp);
}

bool DbaHealthReportPane::writeTextExport(const QString &path,
                                            const QString &content,
                                            const QString &formatLabel) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        setStatusMessage(
            trText(QStringLiteral("无法写入 %1 文件：%2")).arg(formatLabel, file.errorString()),
            QStringLiteral("danger"));
        return false;
    }
    const QByteArray bytes = content.toUtf8();
    if (file.write(bytes) != bytes.size()) {
        setStatusMessage(
            trText(QStringLiteral("写入 %1 文件失败")).arg(formatLabel),
            QStringLiteral("danger"));
        return false;
    }
    file.close();
    setStatusMessage(trText(QStringLiteral("已导出 %1：%2")).arg(formatLabel, path));
    return true;
}

void DbaHealthReportPane::onExportMarkdown() {
    if (!hasReport_) {
        setStatusMessage(trText(QStringLiteral("请先执行实机体检或生成演示报告")),
                         QStringLiteral("warning"));
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this,
        trText(QStringLiteral("导出 Markdown 报告")),
        defaultExportBaseName() + QStringLiteral(".md"),
        QStringLiteral("Markdown (*.md)"));
    if (path.isEmpty())
        return;
    writeTextExport(path, renderDbaHealthReportMarkdown(report_), QStringLiteral("Markdown"));
}

void DbaHealthReportPane::onExportHtml() {
    if (!hasReport_) {
        setStatusMessage(trText(QStringLiteral("请先执行实机体检或生成演示报告")),
                         QStringLiteral("warning"));
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this,
        trText(QStringLiteral("导出 HTML 报告")),
        defaultExportBaseName() + QStringLiteral(".html"),
        QStringLiteral("HTML (*.html *.htm)"));
    if (path.isEmpty())
        return;
    writeTextExport(path, renderDbaHealthReportHtml(report_), QStringLiteral("HTML"));
}

void DbaHealthReportPane::onExportPdf() {
    if (!hasReport_) {
        setStatusMessage(trText(QStringLiteral("请先执行实机体检或生成演示报告")),
                         QStringLiteral("warning"));
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this,
        trText(QStringLiteral("导出 PDF 报告")),
        defaultExportBaseName() + QStringLiteral(".pdf"),
        QStringLiteral("PDF (*.pdf)"));
    if (path.isEmpty())
        return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setStatusMessage(
            trText(QStringLiteral("无法写入 PDF 文件：%1")).arg(file.errorString()),
            QStringLiteral("danger"));
        return;
    }

    QPdfWriter writer(&file);
    writer.setResolution(150);
    writer.setTitle(trText(QStringLiteral("DBA 健康体检报告")));
    writer.setCreator(QStringLiteral("Quesail"));
    writer.setPageLayout(QPageLayout(QPageSize(QPageSize::A4),
                                     QPageLayout::Portrait,
                                     QMarginsF(12.0, 12.0, 12.0, 12.0),
                                     QPageLayout::Millimeter));
    QTextDocument doc;
    doc.setHtml(renderDbaHealthReportHtml(report_));
    doc.print(&writer);
    file.close();
    setStatusMessage(trText(QStringLiteral("已导出 PDF：%1")).arg(path));
}

void DbaHealthReportPane::onCopyMarkdown() {
    if (!markdownView_)
        return;
    if (auto *cb = QApplication::clipboard())
        cb->setText(markdownView_->toPlainText());
    setStatusMessage(trText(QStringLiteral("已复制 Markdown 源码")));
}

void openDbaHealthReportPane(MainWindow *window, const ConnectionProfile &profile) {
    if (!window || !window->tabs_)
        return;
    const QString targetKey = !profile.id.trimmed().isEmpty()
        ? profile.id.trimmed()
        : QStringLiteral("%1|%2|%3|%4")
              .arg(databaseKindKey(profile.driver), profile.host.trimmed())
              .arg(profile.port)
              .arg(profile.database.trimmed());

    for (int i = 0; i < window->tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<DbaHealthReportPane *>(window->tabs_->widget(i))) {
            if (existing->driver() == profile.driver && existing->connectionKey() == targetKey) {
                window->tabs_->setCurrentIndex(i);
                return;
            }
        }
    }

    auto *pane = new DbaHealthReportPane(profile, true, window);
    const QString engineName = databaseKindName(profile.driver);
    const QString connName = profile.name.trimmed().isEmpty()
        ? (profile.host.trimmed().isEmpty() ? engineName : profile.host.trimmed())
        : profile.name.trimmed();
    const QString title = trText(QStringLiteral("%1 · 健康体检报告")).arg(connName);
    const int idx = window->addWorkspaceTab(pane, title, databaseIcon(profile.driver));
    window->tabs_->setCurrentIndex(idx);
}

} // namespace quesail::ui
