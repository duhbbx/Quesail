#include "query_pane.hpp"
#include "result_diff_dialog.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_filter.hpp"
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <algorithm>
#include <utility>

bool QueryPane::dirty() const {
    if (!scriptReady())
        return restoreModified_;
    return editor->document()->isModified() ||
        (!editor->largeDocument() && !script.path.isEmpty() && script.text != editor->textSnapshot());
}

void QueryPane::setScriptDocument(const quesail::ScriptDocument &document) {
    script = document;
    editor->setPlainText(document.text);
    finishScriptLoad();
}

void QueryPane::finishScriptLoad() {
    loadingScript_ = false;
    restoringScript_ = false;
    editor->document()->setModified(restoreModified_);
    restoreModified_ = false;
    draftRevision_ = editor->document()->revision();
    editor->setReadOnly(false);
    editor->setPlaceholderText({});
    emit documentChanged();
    emit scriptLoaded();
    updateScriptPolicy();
    updateWorkspaceActivity(activity_);
    emit statusRequested("已打开 SQL 文件，尚未执行");
}

void QueryPane::openScriptFile(const QString &path) {
    draftId_.clear();
    draftRevision_ = -1;
    script.path = path;
    pendingReadPath_ = path;
    restoringScript_ = true;
    editor->setReadOnly(true);
    editor->clear();
    updateScriptPolicy();
    updateWorkspaceActivity(activity_);
    emit documentChanged();
    if (isVisible())
        startReadingScript();
}

void QueryPane::restoreLargeScript(const QJsonObject &state, const QString &draftPath) {
    restoreScriptState(state);
    draftId_ = state["draft"].toString();
    restoreModified_ = state["file"].toObject()["modified"].toBool();
    restoringScript_ = true;
    pendingReadPath_ = draftId_.isEmpty() ? script.path : draftPath;
    editor->setReadOnly(true);
    editor->setPlaceholderText("切换到此标签后加载 SQL 文件");
    updateScriptPolicy(pendingReadPath_.isEmpty() ? "无法找到 SQL 草稿"
                                                  : "大文件 · 切换到此标签后加载");
    updateWorkspaceActivity(activity_);
    if (isVisible())
        startReadingScript();
}

void QueryPane::showEvent(QShowEvent *event) {
    WorkspacePane::showEvent(event);
    startReadingScript();
}

void QueryPane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange) {
        if (resultTabs) {
            if (primaryPage_) {
                const int idx = resultTabs->indexOf(primaryPage_);
                if (idx >= 0) {
                    const bool isDef = (kind == quesail::WorkspaceTabKind::Definition);
                    resultTabs->setTabText(idx, quesail::trText(isDef ? QStringLiteral("结构") : QStringLiteral("数据")));
                }
            }
            if (messages) {
                if (const int idx = resultTabs->indexOf(messages); idx >= 0)
                    resultTabs->setTabText(idx, quesail::trText(QStringLiteral("消息")));
            }
            if (analysis) {
                if (const int idx = resultTabs->indexOf(analysis); idx >= 0)
                    resultTabs->setTabText(idx, quesail::trText(QStringLiteral("SQL 分析")));
            }
            if (astView) {
                if (const int idx = resultTabs->indexOf(astView); idx >= 0)
                    resultTabs->setTabText(idx, quesail::trText(QStringLiteral("语法树")));
            }
            if (generatedSqlPage_) {
                if (const int idx = resultTabs->indexOf(generatedSqlPage_); idx >= 0)
                    resultTabs->setTabText(idx, quesail::trText(QStringLiteral("规范 SQL")));
            }
            if (planView) {
                if (const int idx = resultTabs->indexOf(planView); idx >= 0)
                    resultTabs->setTabText(idx, quesail::trText(QStringLiteral("执行计划视图")));
            }
            if (chartView) {
                if (const int idx = resultTabs->indexOf(chartView); idx >= 0)
                    resultTabs->setTabText(idx, quesail::trText(QStringLiteral("图表")));
            }
        }
        if (limit) {
            const QString rowSuffix = quesail::trText(QStringLiteral(" 行"));
            for (int i = 0; i < limit->count(); ++i) {
                const int n = limit->itemData(i).toInt();
                if (n > 0)
                    limit->setItemText(i, QString::number(n) + rowSuffix);
            }
        }
        for (auto *page : resultPages()) {
            if (page && page->initialized)
                retranslatePageControls(page);
        }
        updateResultColumnActions();
        updateSelectionInspector(activeResultGrid());
        if (transactionStatus)
            updateTransaction(stop && stop->isEnabled());
        if (analysis && !analysisPending_ && analysisOutcome_.analysis.totalStatements > 0)
            analysis->setPlainText(quesail::queryAnalysisText(analysisOutcome_));
        if (astView && !astPending_ && analysisOutcome_.analysis.totalStatements > 0)
            astView->setReport(analysisOutcome_.analysis);
        if (generatedSql && !generatedPending_ && !analysisOutcome_.analysis.statements.isEmpty())
            renderGeneratedSql();
        if (searchCommandMenu_)
            rebuildSearchCommandMenu();
        refreshResultPanelControls();
    } else if (event && (event->type() == QEvent::StyleChange || event->type() == QEvent::PaletteChange)) {
        refreshResultPanelControls();
    }
}

