// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_profile_page.hpp"

#include "quesail/i18n.hpp"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QStringList>
#include <QVBoxLayout>

#include <stdexcept>

namespace quesail::ui {

DorisProfilePage::DorisProfilePage(DorisPageHost host, QWidget *parent)
    : QWidget(parent), host_(std::move(host)) {
    setObjectName(QStringLiteral("dorisProfilePage"));

    auto *outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outerLayout->addWidget(scroll);

    auto *content = new QWidget(scroll);
    auto *root = new QVBoxLayout(content);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(10);
    scroll->setWidget(content);

    // -----------------------------------------------------------------------
    // Card 1: Explain SQL Runner
    // -----------------------------------------------------------------------
    auto *explainCard = dorisUi::makeCard(content, cards_);
    auto *explainLayout = dorisUi::makeCardLayout(explainCard);
    explainLayout->addWidget(
        dorisUi::makeSectionTitle(trText(QStringLiteral("Explain 执行计划与 Analyze")), explainCard));

    auto *explainHint = new QLabel(
        trText(QStringLiteral("支持 Normal、Verbose、Graph 与 Analyze 模式；执行成功后将自动填入下方诊断分析器并运行本地分析。")),
        explainCard);
    explainHint->setWordWrap(true);
    explainHint->setProperty("muted", true);
    explainLayout->addWidget(explainHint);

    auto *explainForm = new QFormLayout;
    explainForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    explainForm->setHorizontalSpacing(12);
    explainForm->setVerticalSpacing(8);

    auto *modeRow = new QHBoxLayout;
    modeRow->setContentsMargins(0, 0, 0, 0);
    modeRow->setSpacing(10);

    explainModeSelect_ = new Select(explainCard);
    explainModeSelect_->setObjectName(QStringLiteral("dorisProfileExplainMode"));
    explainModeSelect_->addItem(QStringLiteral("Normal"), int(DorisExplainMode::Normal));
    explainModeSelect_->addItem(QStringLiteral("Verbose"), int(DorisExplainMode::Verbose));
    explainModeSelect_->addItem(QStringLiteral("Graph"), int(DorisExplainMode::Graph));
    explainModeSelect_->addItem(QStringLiteral("Analyze"), int(DorisExplainMode::Analyze));
    modeRow->addWidget(explainModeSelect_);

    enableProfileCheck_ = new CheckBox(trText(QStringLiteral("启用会话 Profile")), explainCard);
    enableProfileCheck_->setObjectName(QStringLiteral("dorisProfileEnableCheck"));
    enableProfileCheck_->setChecked(true);
    modeRow->addWidget(enableProfileCheck_);

    applyProfileBtn_ = new PushButton(trText(QStringLiteral("应用开关")), explainCard);
    applyProfileBtn_->setObjectName(QStringLiteral("dorisProfileApplyToggleBtn"));
    modeRow->addWidget(applyProfileBtn_);
    modeRow->addStretch(1);
    explainForm->addRow(trText(QStringLiteral("Explain 模式")), modeRow);

    explainSqlInput_ = new MultiLineInput(explainCard);
    explainSqlInput_->setObjectName(QStringLiteral("dorisProfileExplainSqlInput"));
    explainSqlInput_->setPlaceholderText(
        trText(QStringLiteral("输入待分析的 SELECT SQL，例如 SELECT * FROM orders WHERE dt = '2026-01-01'")));
    explainSqlInput_->setMinimumHeight(88);
    explainSqlInput_->setMaximumHeight(140);
    explainForm->addRow(trText(QStringLiteral("目标 SQL")), explainSqlInput_);

    explainLayout->addLayout(explainForm);

    auto *explainBtnRow = new QHBoxLayout;
    explainBtnRow->setContentsMargins(0, 0, 0, 0);
    explainBtnRow->setSpacing(8);
    explainBtnRow->addStretch(1);
    previewExplainBtn_ = new PushButton(trText(QStringLiteral("预览 SQL")), explainCard);
    previewExplainBtn_->setObjectName(QStringLiteral("dorisProfilePreviewExplainBtn"));
    execExplainBtn_ = new PushButton(trText(QStringLiteral("执行 Explain")), explainCard);
    execExplainBtn_->setObjectName(QStringLiteral("dorisProfileExecExplainBtn"));
    explainBtnRow->addWidget(previewExplainBtn_);
    explainBtnRow->addWidget(execExplainBtn_);
    explainLayout->addLayout(explainBtnRow);

    root->addWidget(explainCard);

    // -----------------------------------------------------------------------
    // Card 2: Recent Query Profiles
    // -----------------------------------------------------------------------
    auto *recentCard = dorisUi::makeCard(content, cards_);
    auto *recentLayout = dorisUi::makeCardLayout(recentCard);
    recentLayout->addWidget(
        dorisUi::makeSectionTitle(trText(QStringLiteral("最近查询 Profile (SHOW QUERY PROFILE)")), recentCard));

    auto *recentTopRow = new QHBoxLayout;
    recentTopRow->setContentsMargins(0, 0, 0, 0);
    recentTopRow->setSpacing(8);
    queryIdInput_ = new TextInput(recentCard);
    queryIdInput_->setObjectName(QStringLiteral("dorisProfileQueryIdInput"));
    queryIdInput_->setPlaceholderText(trText(QStringLiteral("输入或点击表格选择 Query ID")));
    fetchProfileBtn_ = new PushButton(trText(QStringLiteral("获取 Profile")), recentCard);
    fetchProfileBtn_->setObjectName(QStringLiteral("dorisProfileFetchBtn"));
    refreshProfilesBtn_ = new PushButton(trText(QStringLiteral("刷新列表")), recentCard);
    refreshProfilesBtn_->setObjectName(QStringLiteral("dorisProfileRefreshListBtn"));
    recentTopRow->addWidget(new QLabel(QStringLiteral("Query ID"), recentCard));
    recentTopRow->addWidget(queryIdInput_, 1);
    recentTopRow->addWidget(fetchProfileBtn_);
    recentTopRow->addWidget(refreshProfilesBtn_);
    recentLayout->addLayout(recentTopRow);

    profileTable_ = dorisUi::makeReadOnlyTable(
        QStringList{
            QStringLiteral("Query ID"),
            trText(QStringLiteral("用户")),
            trText(QStringLiteral("数据库")),
            trText(QStringLiteral("状态")),
            trText(QStringLiteral("开始时间")),
            trText(QStringLiteral("耗时")),
            QStringLiteral("SQL")
        },
        QVector<int>{190, 80, 100, 80, 145, 90, 240},
        QStringLiteral("dorisProfileListTable"),
        recentCard);
    profileTable_->setMinimumHeight(140);
    profileTable_->setMaximumHeight(200);
    recentLayout->addWidget(profileTable_);

    root->addWidget(recentCard);

    // -----------------------------------------------------------------------
    // Card 3: Offline / Live Profile Analyzer
    // -----------------------------------------------------------------------
    auto *analyzeCard = dorisUi::makeCard(content, cards_);
    auto *analyzeLayout = dorisUi::makeCardLayout(analyzeCard);
    analyzeLayout->addWidget(
        dorisUi::makeSectionTitle(trText(QStringLiteral("Explain / Profile 诊断分析器")), analyzeCard));

    analyzeInput_ = new MultiLineInput(analyzeCard);
    analyzeInput_->setObjectName(QStringLiteral("dorisProfileAnalyzeInput"));
    analyzeInput_->setPlaceholderText(
        trText(QStringLiteral("粘贴 EXPLAIN、EXPLAIN VERBOSE、EXPLAIN GRAPH、EXPLAIN ANALYZE 或 SHOW QUERY PROFILE 输出文本")));
    analyzeInput_->setMinimumHeight(110);
    analyzeInput_->setMaximumHeight(180);
    analyzeLayout->addWidget(analyzeInput_);

    auto *analyzeActionRow = new QHBoxLayout;
    analyzeActionRow->setContentsMargins(0, 0, 0, 0);
    analyzeActionRow->setSpacing(8);
    analyzeBtn_ = new PushButton(trText(QStringLiteral("分析诊断")), analyzeCard);
    analyzeBtn_->setObjectName(QStringLiteral("dorisProfileAnalyzeBtn"));
    clearAnalyzeBtn_ = new PushButton(trText(QStringLiteral("清空")), analyzeCard);
    clearAnalyzeBtn_->setObjectName(QStringLiteral("dorisProfileClearBtn"));
    summaryLabel_ = new QLabel(
        trText(QStringLiteral("尚未执行分析。可粘贴文本或运行 Explain 后点击“分析诊断”。")),
        analyzeCard);
    summaryLabel_->setObjectName(QStringLiteral("dorisProfileSummaryLabel"));
    summaryLabel_->setWordWrap(true);
    summaryLabel_->setProperty("muted", true);
    analyzeActionRow->addWidget(summaryLabel_, 1);
    analyzeActionRow->addWidget(clearAnalyzeBtn_);
    analyzeActionRow->addWidget(analyzeBtn_);
    analyzeLayout->addLayout(analyzeActionRow);

    auto *opTitle = new QLabel(trText(QStringLiteral("算子明细")), analyzeCard);
    applyRelativeFont(opTitle, 0, true);
    analyzeLayout->addWidget(opTitle);

    operatorTable_ = dorisUi::makeReadOnlyTable(
        QStringList{
            QStringLiteral("ID"),
            trText(QStringLiteral("算子名称")),
            QStringLiteral("Fragment"),
            trText(QStringLiteral("耗时 (ms)")),
            trText(QStringLiteral("占比")),
            trText(QStringLiteral("返回行数")),
            trText(QStringLiteral("读取行数")),
            trText(QStringLiteral("读取字节")),
            trText(QStringLiteral("分区")),
            trText(QStringLiteral("分桶")),
            trText(QStringLiteral("Join 分布"))
        },
        QVector<int>{50, 175, 75, 85, 65, 90, 90, 85, 70, 70, 110},
        QStringLiteral("dorisProfileOperatorTable"),
        analyzeCard);
    operatorTable_->setMinimumHeight(160);
    analyzeLayout->addWidget(operatorTable_);

    auto *diagTitle = new QLabel(trText(QStringLiteral("诊断发现与优化建议")), analyzeCard);
    applyRelativeFont(diagTitle, 0, true);
    analyzeLayout->addWidget(diagTitle);

    diagnosticTable_ = dorisUi::makeReadOnlyTable(
        QStringList{
            trText(QStringLiteral("级别")),
            trText(QStringLiteral("诊断码")),
            trText(QStringLiteral("标题")),
            trText(QStringLiteral("详情")),
            trText(QStringLiteral("优化建议"))
        },
        QVector<int>{72, 185, 165, 250, 260},
        QStringLiteral("dorisProfileDiagnosticTable"),
        analyzeCard);
    diagnosticTable_->setMinimumHeight(150);
    analyzeLayout->addWidget(diagnosticTable_);

    root->addWidget(analyzeCard);
    root->addStretch(1);

    // Connections
    connect(applyProfileBtn_, &QPushButton::clicked, this, [this] { applyProfileToggle(); });
    connect(previewExplainBtn_, &QPushButton::clicked, this, [this] { previewExplainSql(); });
    connect(execExplainBtn_, &QPushButton::clicked, this, [this] { executeExplainSql(); });
    connect(refreshProfilesBtn_, &QPushButton::clicked, this, [this] { refreshProfileList(); });
    connect(fetchProfileBtn_, &QPushButton::clicked, this, [this] { fetchProfileById(); });
    connect(analyzeBtn_, &QPushButton::clicked, this, [this] { runLocalAnalysis(); });
    connect(clearAnalyzeBtn_, &QPushButton::clicked, this, [this] { clearAnalysis(); });
    connect(profileTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        if (auto *item = profileTable_->item(row, 0)) {
            QString qid = item->text().trimmed();
            if (qid.startsWith(QLatin1Char('/')))
                qid = qid.mid(1);
            queryIdInput_->setText(qid);
        }
    });
}

void DorisProfilePage::setBusy(bool busy) {
    applyProfileBtn_->setEnabled(!busy);
    previewExplainBtn_->setEnabled(!busy);
    execExplainBtn_->setEnabled(!busy);
    refreshProfilesBtn_->setEnabled(!busy);
    fetchProfileBtn_->setEnabled(!busy);
    analyzeBtn_->setEnabled(!busy);
    clearAnalyzeBtn_->setEnabled(!busy);
}

void DorisProfilePage::refreshThemeStyles() {
    dorisUi::refreshCardsTheme(cards_);
}

void DorisProfilePage::setAnalyzeInputText(const QString &text) {
    analyzeInput_->setPlainText(text);
}

int DorisProfilePage::operatorRowCount() const {
    return operatorTable_ ? operatorTable_->rowCount() : 0;
}

int DorisProfilePage::diagnosticRowCount() const {
    return diagnosticTable_ ? diagnosticTable_->rowCount() : 0;
}

QString DorisProfilePage::currentExplainSql() const {
    const auto mode = static_cast<DorisExplainMode>(explainModeSelect_->currentData().toInt());
    return buildDorisExplainSql(explainSqlInput_->toPlainText(), mode);
}

void DorisProfilePage::applyProfileToggle() {
    const bool enable = enableProfileCheck_->isChecked();
    const QString sql = buildDorisEnableProfileSessionSql(enable);
    if (host_.previewSql) {
        host_.previewSql(
            trText(QStringLiteral("切换当前会话 Profile 采集开关")),
            sql,
            trText(QStringLiteral("已生成 enable_profile 设置语句")));
    }
    if (host_.runSqlAction) {
        host_.runSqlAction(
            trText(QStringLiteral("设置 enable_profile")),
            sql,
            enable ? trText(QStringLiteral("已开启")) : trText(QStringLiteral("已关闭")));
    }
}

void DorisProfilePage::previewExplainSql() {
    try {
        const QString sql = currentExplainSql();
        if (host_.previewSql) {
            host_.previewSql(
                trText(QStringLiteral("Doris Explain 执行计划预览")),
                sql,
                trText(QStringLiteral("已生成 Explain SQL 预览")));
        }
    } catch (const std::exception &ex) {
        if (host_.setStatus)
            host_.setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void DorisProfilePage::executeExplainSql() {
    try {
        const QString sql = currentExplainSql();
        if (host_.previewSql) {
            host_.previewSql(
                trText(QStringLiteral("执行 Doris Explain")),
                sql,
                trText(QStringLiteral("正在执行 Explain")));
        }
        if (!host_.runFetchSql)
            return;
        host_.runFetchSql(
            trText(QStringLiteral("执行 Explain")),
            trText(QStringLiteral("Doris Explain")),
            sql,
            2000,
            [this](const QueryResult &result) {
                const QString text = formatResultAsText(result);
                if (host_.appendConsole)
                    host_.appendConsole(text);
                setAnalyzeInputText(text);
                runLocalAnalysis();
            });
    } catch (const std::exception &ex) {
        if (host_.setStatus)
            host_.setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void DorisProfilePage::refreshProfileList() {
    const QString sql = buildDorisShowQueryProfileSql();
    if (!host_.runFetchSql) {
        if (host_.previewSql) {
            host_.previewSql(
                trText(QStringLiteral("查询最近 Profile 列表")),
                sql,
                trText(QStringLiteral("已生成 SHOW QUERY PROFILE SQL")));
        }
        return;
    }
    host_.runFetchSql(
        trText(QStringLiteral("刷新 Profile 列表")),
        trText(QStringLiteral("SHOW QUERY PROFILE '/'")),
        sql,
        200,
        [this](const QueryResult &result) {
            populateProfileList(result);
        });
}

void DorisProfilePage::fetchProfileById() {
    try {
        const QString sql = buildDorisShowQueryProfileSql(queryIdInput_->text());
        if (host_.previewSql) {
            host_.previewSql(
                trText(QStringLiteral("获取指定查询 Profile")),
                sql,
                trText(QStringLiteral("正在获取 Profile")));
        }
        if (!host_.runFetchSql)
            return;
        host_.runFetchSql(
            trText(QStringLiteral("获取 Query Profile")),
            trText(QStringLiteral("SHOW QUERY PROFILE")),
            sql,
            4000,
            [this](const QueryResult &result) {
                const QString text = formatResultAsText(result);
                if (host_.appendConsole)
                    host_.appendConsole(text);
                setAnalyzeInputText(text);
                runLocalAnalysis();
            });
    } catch (const std::exception &ex) {
        if (host_.setStatus)
            host_.setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void DorisProfilePage::populateProfileList(const QueryResult &result) {
    const QVector<DorisQueryProfileSummary> rows = parseDorisQueryProfileList(result);
    profileTable_->setRowCount(int(rows.size()));
    for (int i = 0; i < int(rows.size()); ++i) {
        const DorisQueryProfileSummary &s = rows.at(i);
        dorisUi::setTableRow(
            profileTable_,
            i,
            QStringList{
                s.queryId,
                s.user,
                s.defaultDb,
                s.queryState,
                s.startTime,
                s.totalTimeMs,
                s.sqlStmt
            });
    }
    if (host_.setStatus) {
        host_.setStatus(
            trText(QStringLiteral("已加载 %1 条查询 Profile 记录")).arg(int(rows.size())),
            QStringLiteral("ok"));
    }
}

void DorisProfilePage::runLocalAnalysis() {
    const DorisProfileReport report =
        analyzeDorisExplainOrProfileText(analyzeInput_->toPlainText());
    summaryLabel_->setText(report.summaryText);

    operatorTable_->setRowCount(int(report.operators.size()));
    const QVector<Qt::Alignment> opAligns{
        Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignLeft | Qt::AlignVCenter,
        Qt::AlignCenter,
        Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignRight | Qt::AlignVCenter,
        Qt::AlignCenter,
        Qt::AlignCenter,
        Qt::AlignLeft | Qt::AlignVCenter
    };
    for (int i = 0; i < int(report.operators.size()); ++i) {
        const DorisProfileOperator &op = report.operators.at(i);
        const QString partStr = (op.partitionsTotal > 0)
            ? QStringLiteral("%1/%2").arg(op.partitionsSelected).arg(op.partitionsTotal)
            : QStringLiteral("-");
        const QString tabStr = (op.tabletsTotal > 0)
            ? QStringLiteral("%1/%2").arg(op.tabletsSelected).arg(op.tabletsTotal)
            : QStringLiteral("-");
        dorisUi::setTableRow(
            operatorTable_,
            i,
            QStringList{
                op.id,
                op.name,
                op.fragment,
                QString::number(op.timeMs, 'f', 2),
                QStringLiteral("%1%").arg(QString::number(op.timePct, 'f', 1)),
                QString::number(op.rowsReturned),
                QString::number(op.rowsRead),
                op.bytesRead.isEmpty() ? QStringLiteral("-") : op.bytesRead,
                partStr,
                tabStr,
                op.joinDistribution.isEmpty() ? QStringLiteral("-") : op.joinDistribution
            },
            opAligns);
    }

    diagnosticTable_->setRowCount(int(report.diagnostics.size()));
    for (int i = 0; i < int(report.diagnostics.size()); ++i) {
        const DorisProfileDiagnostic &d = report.diagnostics.at(i);
        dorisUi::setTableRow(
            diagnosticTable_,
            i,
            QStringList{
                severityLabel(d.severity),
                d.code,
                d.title,
                d.detail,
                d.suggestion
            });
    }

    if (host_.setStatus) {
        const QString tone = report.diagnostics.isEmpty()
            ? QStringLiteral("ok")
            : QStringLiteral("warning");
        host_.setStatus(report.summaryText, tone);
    }
}

void DorisProfilePage::clearAnalysis() {
    analyzeInput_->clear();
    operatorTable_->setRowCount(0);
    diagnosticTable_->setRowCount(0);
    summaryLabel_->setText(
        trText(QStringLiteral("已清空分析内容。可粘贴文本或运行 Explain 后点击“分析诊断”。")));
}

QString DorisProfilePage::formatResultAsText(const QueryResult &result) const {
    QStringList lines;
    lines.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        QStringList cells;
        cells.reserve(int(row.size()));
        for (int c = 0; c < int(row.size()); ++c) {
            cells.append(row.at(c).toString());
        }
        lines.append(cells.join(QLatin1Char('\t')));
    }
    return lines.join(QLatin1Char('\n'));
}

QString DorisProfilePage::severityLabel(const QString &severity) const {
    if (severity == QLatin1String("critical"))
        return trText(QStringLiteral("严重"));
    if (severity == QLatin1String("warning"))
        return trText(QStringLiteral("警告"));
    return trText(QStringLiteral("提示"));
}

} // namespace quesail::ui
