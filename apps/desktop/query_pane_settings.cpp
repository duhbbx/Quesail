#include "query_pane.hpp"
#include "data_pane.hpp"
#include <QTableView>

void QueryPane::setShowColumnComments(bool show) {
    showColumnComments_ = show;
    for (auto *page : resultPages()) {
        if (page->model)
            page->model->setShowColumnComments(show);
        if (page && page->initialized && page->grid && page->model && page->model->columnCount() > 0)
            quesail::ui::autoFitGridColumns(page->grid, maxGridColumnWidth_);
    }
    for (auto *tv : findChildren<QTableView *>()) {
        if (auto *grid = dynamic_cast<quesail::ui::ObjectGrid *>(tv)) {
            if (auto *rm = dynamic_cast<ResultModel *>(grid->model())) {
                rm->setShowColumnComments(show);
                if (rm->columnCount() > 0)
                    quesail::ui::autoFitGridColumns(grid, maxGridColumnWidth_);
            }
        }
    }
}

void QueryPane::setTypeColorCodingEnabled(bool enabled) {
    typeColorCoding_ = enabled;
    for (auto *page : resultPages()) {
        if (page->model)
            page->model->setTypeColorCodingEnabled(enabled);
        if (page->editor && page->editor->model())
            page->editor->model()->setTypeColorCodingEnabled(enabled);
    }
    for (auto *tv : findChildren<QTableView *>()) {
        if (auto *grid = dynamic_cast<quesail::ui::ObjectGrid *>(tv)) {
            if (auto *rm = dynamic_cast<ResultModel *>(grid->model()))
                rm->setTypeColorCodingEnabled(enabled);
            else if (auto *dm = dynamic_cast<DataGridModel *>(grid->model()))
                dm->setTypeColorCodingEnabled(enabled);
        }
    }
}

void QueryPane::setFreezeTransposedFieldColumns(bool freeze) {
    freezeTransposedFieldColumns_ = freeze;
    for (auto *page : resultPages()) {
        if (page && page->initialized && page->transposedGrid)
            quesail::ui::setTransposedResultGridFreezeFieldColumns(page->transposedGrid, freeze);
    }
}

void QueryPane::setMaxGridColumnWidth(int px) {
    maxGridColumnWidth_ = qBound(quesail::ui::kMinMaxGridColumnWidth, px, quesail::ui::kMaxMaxGridColumnWidth);
    for (auto *page : resultPages()) {
        if (!page || !page->initialized)
            continue;
        if (page->grid && page->grid->model() && page->grid->model()->columnCount() > 0)
            quesail::ui::autoFitGridColumns(page->grid, maxGridColumnWidth_);
        if (page->transposedGrid && page->transposedGrid->model() && page->transposedGrid->model()->columnCount() > 0) {
            quesail::ui::autoFitGridColumns(page->transposedGrid, maxGridColumnWidth_);
            quesail::ui::syncTransposedResultGridFrozenColumns(page->transposedGrid);
        }
    }
}

void QueryPane::setEditorFocus(bool value) {
    editorFocus = value && kind == quesail::WorkspaceTabKind::Query;
    resultArea->setVisible(!editorFocus);
    focusEditor->setChecked(editorFocus);
}

void QueryPane::setResultsLayout(bool horizontal) {
    if (kind != quesail::WorkspaceTabKind::Query)
        return;
    setEditorFocus(false);
    resultsBelow->setChecked(!horizontal);
    resultsBeside->setChecked(horizontal);
    resultSplitter->setOrientation(horizontal ? Qt::Horizontal : Qt::Vertical);
    resultSplitter->setSizes(horizontal ? QList<int>{600, 600} : QList<int>{360, 350});
}

bool QueryPane::continueOnErrorEnabled() const {
    return continueOnError && continueOnError->isChecked();
}

void QueryPane::setContinueOnError(bool enabled) {
    if (!continueOnError)
        return;
    const QSignalBlocker blocker(continueOnError);
    continueOnError->setChecked(enabled);
}
