#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/metadata_cache.hpp"
#include "query_pane.hpp"
#include "result_diff_dialog.hpp"
#include "query_error_location.hpp"
#include "quesail/sql/statement_cursor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "data_pane.hpp"
#include "quesail/etcd_commands.hpp"
#include "neo4j_graph_view.hpp"
#include "workspace_session_store.hpp"
#include "workspace_tabs.hpp"
#include "editor_sql_tools.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/result_filter.hpp"
#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"
#include <algorithm>
#include "env_watermark_overlay.hpp"
#include "message_dialog.hpp"
#include "ui_motion.hpp"
#include <QActionGroup>
#include <QCoreApplication>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QScrollBar>
#include <QSettings>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QRunnable>
#include <QThreadPool>
#include <QThread>
#include <QWheelEvent>
#include <atomic>
#include <string_view>
#include <utility>

namespace {
constexpr int draftByteLimit = quesail::editableScriptBytes * 2;
constexpr int maxEditableSqlLines = 2'000'000;
constexpr int maxEditableSqlLineLength = 2 * 1024 * 1024;
bool validateEditorSize(const QString &source) {
    int lines = 1;
    int lineStart = 0;
    bool longLine = false;
    for (int i = 0; i < source.size(); ++i) {
        if (source.at(i) == QChar('\n') || source.at(i) == QChar::ParagraphSeparator) {
            if (++lines > maxEditableSqlLines)
                throw std::runtime_error("SQL 文件超过编辑器的 200 万行上限");
            lineStart = i + 1;
        } else if (i - lineStart >= maxEditableSqlLineLength) {
            throw std::runtime_error("SQL 文件有单行超过 2 Mi 字符，无法在当前编辑器中流畅显示");
        } else if (i - lineStart >= 512 * 1024) {
            longLine = true;
        }
    }
    return longLine || lines > SqlEditor::largeLineCount ||
           source.size() > SqlEditor::largeTextThreshold;
}

struct ScriptReadResult {
    quesail::ScriptDocument document;
    std::unique_ptr<QTextDocument, void (*)(QTextDocument *)> prepared{
        nullptr, [](QTextDocument *doc) { doc->deleteLater(); }};
    QString error;
};

class ScriptReadTask final : public QObject, public QRunnable {
    Q_OBJECT
public:
    QString path;
    int byteLimit = quesail::editableScriptBytes;
    QThread *deliveryThread = nullptr;
    QFont editorFont;
    QTextOption editorTextOptions;
    std::shared_ptr<std::atomic_bool> canceled = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<ScriptReadResult> result = std::make_shared<ScriptReadResult>();

    void run() override {
        if (canceled->load())
            return;
        try {
            const quesail::OperationTimer elapsed(quesail::TimedOperation::ReadSqlFile);
            const auto size = QFileInfo(path).size();
            if (size > SqlEditor::largeTextThreshold) {
                const auto prefix = quesail::readScriptPrefix(path);
                if (!prefix.isEmpty())
                    emit previewReady(prefix);
            }
            auto source = quesail::readScriptDocument(path, byteLimit);
            const bool large = validateEditorSize(source.text) ||
                               source.byteSize > SqlEditor::largeTextThreshold;
            if (canceled->load())
                return;
            if (large) {
                auto document = std::make_unique<QTextDocument>();
                document->setDocumentMargin(0);
                document->setUndoRedoEnabled(false);
                document->setDefaultFont(editorFont);
                document->setDefaultTextOption(editorTextOptions);
                document->setPlainText(source.text);
                source.text.clear();
                // Allocate native block layouts before QPlainTextEdit's first relayout.
                // This prepares text structures without shaping every line.
                document->setDocumentLayout(new QPlainTextDocumentLayout(document.get()));
                for (auto block = document->firstBlock(); block.isValid(); block = block.next())
                    block.layout();
                if (canceled->load())
                    return;
                // The document remains detached from widgets until it reaches the GUI.
                document->moveToThread(deliveryThread);
                result->prepared.reset(document.release());
            }
            result->document = std::move(source);
        } catch (const std::exception &error) {
            result->error = QString::fromUtf8(error.what());
        } catch (...) {
            result->error = quesail::trText(QStringLiteral("未知内部异常"));
        }
        emit finished();
    }
signals:
    void previewReady(const QString &prefix);
    void finished();
};

QThreadPool &scriptReadPool() {
    static const auto pool = [] {
        // Keep the operation log alive until the file worker has stopped.
        quesail::operationLogSnapshot();
        auto worker = std::make_unique<QThreadPool>();
        worker->setMaxThreadCount(1);
        return worker;
    }();
    return *pool;
}

class TabWheelScrollFilter final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event && event->type() == QEvent::Wheel) {
            if (auto *bar = qobject_cast<QTabBar *>(watched);
                bar && quesail::ui::handleTabBarWheelEvent(bar, static_cast<QWheelEvent *>(event)))
                return true;
        }
        return QObject::eventFilter(watched, event);
    }
};

std::optional<ResultModel::FilterOperator> toResultFilterOp(quesail::DataFilter df) {
    using Op = ResultModel::FilterOperator;
    switch (df) {
    case quesail::DataFilter::Equal: return Op::Equals;
    case quesail::DataFilter::NotEqual: return Op::NotEquals;
    case quesail::DataFilter::Contains: return Op::Contains;
    case quesail::DataFilter::StartsWith: return Op::StartsWith;
    case quesail::DataFilter::Less: return Op::Less;
    case quesail::DataFilter::AtMost: return Op::AtMost;
    case quesail::DataFilter::Greater: return Op::Greater;
    case quesail::DataFilter::AtLeast: return Op::AtLeast;
    case quesail::DataFilter::IsNull: return Op::IsNull;
    case quesail::DataFilter::IsNotNull: return Op::IsNotNull;
    case quesail::DataFilter::None: return std::nullopt;
    }
    return std::nullopt;
}

quesail::DataFilter toDataFilterOp(ResultModel::FilterOperator op) {
    using Op = ResultModel::FilterOperator;
    switch (op) {
    case Op::Equals: return quesail::DataFilter::Equal;
    case Op::NotEquals: return quesail::DataFilter::NotEqual;
    case Op::Contains: return quesail::DataFilter::Contains;
    case Op::StartsWith: return quesail::DataFilter::StartsWith;
    case Op::Less: return quesail::DataFilter::Less;
    case Op::AtMost: return quesail::DataFilter::AtMost;
    case Op::Greater: return quesail::DataFilter::Greater;
    case Op::AtLeast: return quesail::DataFilter::AtLeast;
    case Op::IsNull: return quesail::DataFilter::IsNull;
    case Op::IsNotNull: return quesail::DataFilter::IsNotNull;
    }
    return quesail::DataFilter::None;
}

} // namespace

void QueryPane::connectControls() {
    resultTabs->tabBar()->setExpanding(false);
    resultTabs->tabBar()->setUsesScrollButtons(true);
    resultTabs->tabBar()->installEventFilter(new TabWheelScrollFilter(resultTabs->tabBar()));
    connect(resultTabs, &QTabWidget::currentChanged, this,
            [this] { materializeResultPage(); });
    connect(resultTabs->tabBar(), &QTabBar::tabBarDoubleClicked, this,
            &QueryPane::renameResultTab);

    wireResultPage(primaryPage_);

    if (formatDdlButton_) {
        connect(formatDdlButton_, &QToolButton::toggled, this, [this](bool checked) {
            if (kind != quesail::WorkspaceTabKind::Definition || togglingDefinitionDdl_)
                return;
            if (auto *returned = findChild<SqlReadOnlyView *>(QStringLiteral("returnedDefinitionSql"))) {
                returned->setDisplayMode(checked ? SqlReadOnlyView::DdlDisplayMode::Formatted
                                                 : SqlReadOnlyView::DdlDisplayMode::Raw);
            }
            const QString current = editor->toPlainText();
            if (rawDefinitionDdl_.isEmpty() && !current.trimmed().isEmpty())
                rawDefinitionDdl_ = current;
            if (rawDefinitionDdl_.isEmpty())
                return;
            const QScopedValueRollback<bool> guard(togglingDefinitionDdl_, true);
            QString nextText = rawDefinitionDdl_;
            if (checked) {
                const auto kindToUse = statementDriver_ != quesail::DatabaseKind::Unknown
                    ? statementDriver_ : resultExportDriver;
                const auto profile = quesail::compilerProfileFor(kindToUse);
                const auto dialect = profile ? profile->dialect : quesail::sql::compiler::Dialect::PostgreSQL;
                quesail::sql::compiler::FormatOptions options;
                if (profile)
                    options.language.extension = profile->extension;
                const QByteArray bytes = rawDefinitionDdl_.toUtf8();
                const auto formatted = quesail::sql::cst::formatSqlPreferred(dialect, bytes.toStdString(), quesail::sql::compiler::FormatStyle{}, options);
                if (formatted.ok() && !formatted.sql.empty())
                    nextText = QString::fromStdString(formatted.sql);
            }
            const QSignalBlocker blocker(editor);
            editor->setPlainText(nextText);
            editor->document()->setModified(false);
        });
        connect(editor, &QPlainTextEdit::textChanged, this, [this] {
            if (kind == quesail::WorkspaceTabKind::Definition && !togglingDefinitionDdl_) {
                rawDefinitionDdl_.clear();
                if (formatDdlButton_->isChecked()) {
                    const QScopedValueRollback<bool> guard(togglingDefinitionDdl_, true);
                    formatDdlButton_->setChecked(false);
                }
            }
        });
    }
    if (searchCommandMenu_) {
        connect(searchCommandMenu_, &QMenu::aboutToShow, this, &QueryPane::rebuildSearchCommandMenu);
        rebuildSearchCommandMenu();
    }
    updateMongoViewControls();
    updateResultColumnActions();

    connect(editor, &SqlEditor::largeDocumentChanged, this, [this] {
        updateScriptPolicy();
        updateSqlActions();
    });
    connect(editor, &QPlainTextEdit::selectionChanged, this, &QueryPane::updateSqlActions);
    connect(run, &QToolButton::clicked, this, &QueryPane::runRequested);
    connect(runStatement, &QToolButton::clicked, this, &QueryPane::runStatementRequested);
    connect(stop, &QToolButton::clicked, this, [this] {
        stop->setEnabled(false);
        emit stopRequested();
    });
    connect(format, &QToolButton::clicked, this, &QueryPane::formatRequested);
    connect(exportButton, &QToolButton::clicked, this, &QueryPane::triggerActiveResultExport);
    connect(explain, &QToolButton::clicked, this, &QueryPane::explainCurrent);
    connect(editor, &SqlEditor::conversionRequested, this,
            &QueryPane::requestConversion);
    connect(editor, &SqlEditor::optimizationRequested, this,
            &QueryPane::requestOptimization);
    if (problemsPane) {
        connect(editor, &SqlEditor::diagnosticsChanged, this, [this] {
            problemsPane->setDiagnostics(editor->diagnostics(), editor->document(), editor->isReadOnly());
            const int idx = resultTabs->indexOf(problemsPane);
            if (idx >= 0) {
                const int n = problemsPane->totalCount();
                resultTabs->setTabText(idx, n > 0 ? quesail::trText(QStringLiteral("问题 (%1)")).arg(n)
                                                  : quesail::trText(QStringLiteral("问题")));
            }
        });
        connect(problemsPane, &SqlProblemsPane::navigateRequested, this, [this](int begin, int) {
            if (!editor || !editor->document())
                return;
            const int maxPos = qMax(0, editor->document()->characterCount() - 1);
            QTextCursor tc(editor->document());
            tc.setPosition(qBound(0, begin, maxPos));
            editor->setTextCursor(tc);
            editor->centerCursor();
            editor->setFocus();
        });
        connect(problemsPane, &SqlProblemsPane::fixAllRequested, this, [this] {
            if (editor)
                editor->applyAllQuickFixes();
        });
        connect(problemsPane, &SqlProblemsPane::applyQuickFixRequested, this,
                [this](const SqlQuickFix &fix) {
            if (editor)
                editor->applyQuickFix(fix);
        });
    }
    connect(connection, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this] { emit contextChangeRequested(QueryContextPart::Connection); });
    connect(databaseContext, QOverload<int>::of(&QComboBox::activated), this,
            &QueryPane::requestDatabaseChange);
    connect(schemaContext, QOverload<int>::of(&QComboBox::activated), this,
            &QueryPane::requestSchemaChange);
    databaseContext->opening = [this] {
        if (databaseContext->property("databaseSelectable").toBool())
            emit namespaceListRequested(false);
    };
    schemaContext->opening = [this] {
        if (schemaContext->property("schemaSelectable").toBool())
            emit namespaceListRequested(true);
    };
    connect(beginTransaction, &QToolButton::clicked, this, [this] {
        {
            const QSignalBlocker blocker(autoCommit);
            autoCommit->setChecked(false);
        }
        emit transactionRequested(quesail::TransactionAction::Begin);
    });
    connect(commitTransaction, &QToolButton::clicked, this,
            [this] { emit transactionRequested(quesail::TransactionAction::Commit); });
    connect(rollbackTransaction, &QToolButton::clicked, this,
            [this] { emit transactionRequested(quesail::TransactionAction::Rollback); });
    connect(autoCommit, &QCheckBox::toggled, this, &QueryPane::toggleAutoCommit);
}

void QueryPane::requestConversion() { openSqlTool(EditorSqlTool::Convert); }

void QueryPane::requestOptimization() { openSqlTool(EditorSqlTool::Optimize); }

void QueryPane::openSqlTool(EditorSqlTool tool) {
    if (sqlTools_ && kind == quesail::WorkspaceTabKind::Query &&
        !property("closingWorkspace").toBool() && allowSqlAction())
        sqlTools_->open(*this, *editor, tool, profileId, database, schema);
}

void QueryPane::requestDatabaseChange() {
    emit contextChangeRequested(QueryContextPart::Database);
}

void QueryPane::requestSchemaChange() {
    emit contextChangeRequested(QueryContextPart::Schema);
}

void QueryPane::setContextEditable(bool databaseEditable, bool schemaEditable) {
    databaseContext->setProperty("databaseSelectable", databaseEditable);
    databaseContext->setEditable(databaseEditable);
    databaseContext->setInsertPolicy(QComboBox::NoInsert);
    schemaContext->setVisible(schemaEditable);
    schemaContext->setProperty("schemaSelectable", schemaEditable);
    schemaContext->setEditable(schemaEditable);
    schemaContext->setInsertPolicy(QComboBox::NoInsert);
    // setEditable can replace the line edit when a connection changes dialect.
    const auto configureEditor = [this](QComboBox* combo, const QString& kind, auto requestChange) {
        if (auto* edit = combo->lineEdit()) {
            if (!edit->findChild<QAction*>("queryContextIcon")) {
                auto* icon = edit->addAction(quesail::ui::objectIcon(kind), QLineEdit::LeadingPosition);
                icon->setObjectName("queryContextIcon");
            }
            connect(edit, &QLineEdit::editingFinished, this, requestChange, Qt::UniqueConnection);
        }
    };
    configureEditor(databaseContext, "database", &QueryPane::requestDatabaseChange);
    configureEditor(schemaContext, "schema", &QueryPane::requestSchemaChange);
}

void QueryPane::toggleAutoCommit(bool enabled) {
    const auto active = transactionState == quesail::TransactionState::Active ||
                        transactionState == quesail::TransactionState::Failed;
    if (enabled && active) {
        const auto answer = quesail::ui::MessageDialog::question(
            window(), "切换自动提交",
            "启用自动提交前是否提交当前事务？选择“否”将回滚。",
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (answer == QMessageBox::Cancel) {
            const QSignalBlocker blocker(autoCommit);
            autoCommit->setChecked(false);
            return;
        }
        emit transactionRequested(answer == QMessageBox::Yes
            ? quesail::TransactionAction::Commit : quesail::TransactionAction::Rollback);
    }
    emit autoCommitChanged();
}

void QueryPane::setConnectionCapabilities(quesail::DatabaseKind driver,
                                          bool transactionsSupported) {
    statementDriver_ = driver;
    statementDialect_ = quesail::scriptDialect(driver);
    if (!quesail::isRedisFamily(driver)) redisSessionDatabase->hide();
    messages->setDatabaseKind(driver);
    transactionsSupported_ = transactionsSupported;
    rebuildSearchCommandMenu();
    updateMongoViewControls();
    updateSqlActions();
}

QVector<QueryResultPage *> QueryPane::resultPages() const {
    QVector<QueryResultPage *> pages;
    if (!resultTabs)
        return pages;
    for (int i = 0; i < resultTabs->count(); ++i) {
        if (auto *page = qobject_cast<QueryResultPage *>(resultTabs->widget(i)))
            pages.append(page);
    }
    return pages;
}

QueryResultPage *QueryPane::pageForGrid(const QTableView *grid) const {
    if (!grid)
        return nullptr;
    for (auto *page : resultPages()) {
        if (page->grid == grid)
            return page;
    }
    return nullptr;
}

QueryResultPage *QueryPane::activeResultPage() const {
    return resultTabs ? qobject_cast<QueryResultPage *>(resultTabs->currentWidget()) : nullptr;
}

void QueryPane::wireResultPage(QueryResultPage *page) {
    if (!page || !page->initialized || page->wired)
        return;
    page->wired = true;
    prepareResultGrid(page);
    if (page->filterColumn && page->filterOp && page->filterValue) {
        rebuildResultFilterOperatorItems(page);
        connect(page->filterColumn, QOverload<int>::of(&QComboBox::activated), page, [this, page](int) {
            const int col = page->filterColumn->currentData().toInt();
            if (col >= 0 && static_cast<quesail::DataFilter>(page->filterOp->currentData().toInt()) == quesail::DataFilter::None) {
                if (const int idx = page->filterOp->findData(int(DataPane::defaultFilterOperator())); idx >= 0)
                    page->filterOp->setCurrentIndex(idx);
                if (page->filterValue->isEnabled())
                    page->filterValue->setFocus();
            }
            updatePageColumnActions(page);
        });
        connect(page->filterOp, QOverload<int>::of(&QComboBox::currentIndexChanged), page, [this, page](int) {
            updatePageColumnActions(page);
        });
        connect(page->filterOp, &QWidget::customContextMenuRequested, page, [this, page](const QPoint& pos) {
            quesail::ui::ContextMenu menu(page->filterOp);
            auto* defaultMenu = menu.addMenu(QStringLiteral("设为默认筛选条件"));
            const auto currentDefault = DataPane::defaultFilterOperator();
            for (const auto& [label, op] : DataPane::orderedFilterOperations()) {
                auto* act = defaultMenu->addAction(label, this, [this, op] {
                    DataPane::setDefaultFilterOperator(op);
                    for (auto *p : resultPages()) {
                        if (p->initialized)
                            rebuildResultFilterOperatorItems(p);
                    }
                });
                act->setCheckable(true);
                act->setChecked(op == currentDefault);
            }
            menu.execAt(page->filterOp->mapToGlobal(pos), page->filterOp);
        });
        connect(page->filterValue, &QLineEdit::returnPressed, page, [this, page] { applyInlineResultFilter(page); });
        connect(page->filterApplyBtn, &QToolButton::clicked, page, [this, page] { applyInlineResultFilter(page); });
        connect(page->filterClearBtn, &QToolButton::clicked, page, [this, page] { clearInlineResultFilter(page); });
        connect(page->sortColumn, QOverload<int>::of(&QComboBox::activated), page, [this, page] { applyInlineResultSort(page); });
        connect(page->sortDirection, QOverload<int>::of(&QComboBox::activated), page, [this, page] { applyInlineResultSort(page); });
        connect(page->advancedCriteriaBtn, &QToolButton::clicked, page, [page] {
            if (page->filterBtn)
                page->filterBtn->click();
        });
        connect(page->filterHistoryBtn, &QToolButton::clicked, page, [this, page] {
            using Icon = quesail::ui::QuickActionIcon;
            auto* grid = page->grid;
            const QString key = resultFilterHistoryKey(grid);
            const auto history = DataPane::loadFilterHistory(key);
            quesail::ui::ContextMenu menu(page);
            if (history.isEmpty()) {
                auto* emptyAct = menu.addAction(QStringLiteral("暂无筛选历史"));
                emptyAct->setEnabled(false);
            } else {
                for (const auto& entry : history) {
                    const QString opText = DataPane::filterOperatorLabel(entry.op);
                    const QString caption = entry.value.isEmpty()
                        ? QStringLiteral("%1 · %2").arg(entry.column, opText)
                        : QStringLiteral("%1 · %2 · %3").arg(entry.column, opText, entry.value.left(48));
                    quesail::ui::addIconAction(menu, Icon::Filter, caption, page, [this, grid, entry] {
                        auto* src = editableSourceModel(grid);
                        if (!grid || !src)
                            return;
                        int matchedCol = -1;
                        for (int c = 0; c < src->columnCount(); ++c) {
                            if (src->headerData(c, Qt::Horizontal, Qt::UserRole).toString() == entry.column) {
                                matchedCol = c;
                                break;
                            }
                        }
                        if (matchedCol < 0)
                            return;
                        if (const auto mapped = toResultFilterOp(entry.op))
                            applyResultQuickFilter(grid, ResultModel::Filter{matchedCol, *mapped, entry.value});
                    });
                }
                menu.addSeparator();
                quesail::ui::addIconAction(menu, Icon::Erase, QStringLiteral("清空筛选历史"), page, [key] {
                    DataPane::clearFilterHistory(key);
                });
            }
            menu.execAt(page->filterHistoryBtn->mapToGlobal(QPoint(0, page->filterHistoryBtn->height())), page->filterHistoryBtn);
        });
    }

    const auto refreshModelView = [this, page] {
        if (page->editor && !pageHasResultEdits(page) && !pageCommittingResultEdits(page) &&
            page->dataSource && page->dataSource->editableSnapshot) {
            const auto target = *page->dataSource;
            closeCleanResultEditor(page);
            emit autoEditResultRequested(target, page);
        }
    };
    connect(page->model, &QAbstractItemModel::layoutChanged, page, refreshModelView);
    connect(page->model, &QAbstractItemModel::modelReset, page, refreshModelView);

    connect(page->filterBtn, &QToolButton::clicked, page, [this, page] {
        if (page->editor && !pageHasResultEdits(page) && !pageCommittingResultEdits(page)) {
            const auto target = page->dataSource;
            closeCleanResultEditor(page);
            editResultFilter(*page->grid);
            if (target && target->editableSnapshot && !page->editor)
                emit autoEditResultRequested(*target, page);
            return;
        }
        editResultFilter(*page->grid);
    });
    connect(page->sortBtn, &QToolButton::clicked, page, [this, page] {
        auto* header = page->grid->horizontalHeader();
        auto column = page->grid->currentIndex().column();
        for (int visual = 0; column < 0 && visual < header->count(); ++visual) {
            const int candidate = header->logicalIndex(visual);
            if (!header->isSectionHidden(candidate)) column = candidate;
        }
        const auto position = page->sortBtn->mapToGlobal(QPoint(0, page->sortBtn->height()));
        if (page->editor && !pageHasResultEdits(page) && !pageCommittingResultEdits(page)) {
            const auto target = page->dataSource;
            closeCleanResultEditor(page);
            showResultSortMenu(*page->grid, column, position);
            if (target && target->editableSnapshot && !page->editor)
                emit autoEditResultRequested(*target, page);
            return;
        }
        showResultSortMenu(*page->grid, column, position);
    });
    connect(page->columnsBtn, &QToolButton::clicked, page, [page] {
        quesail::ui::editResultColumns(*page->grid);
    });
    connect(page->columnJumpBtn, &QToolButton::clicked, page, [page] {
        quesail::ui::jumpToResultColumn(*page->grid);
    });
    if (page->inspectorBtn) {
        connect(page->inspectorBtn, &QToolButton::toggled, page, [this, page](bool checked) {
            if (checked && page->bodySplitter && !page->transposedGrid) {
                page->transposedGrid = quesail::ui::createTransposedResultGrid();
                page->transposedGrid->setObjectName(page->isPinned ? QStringLiteral("pinnedTransposedResultTable") : QStringLiteral("transposedResultTable"));
                quesail::ui::configureResultGrid(page->transposedGrid);
                page->transposedGrid->hide();
                page->bodySplitter->insertWidget(1, page->transposedGrid); page->bodySplitter->setStretchFactor(1, 1);
            }
            if (checked && page->bodySplitter && !page->inspectorDrawer) {
                page->inspectorDrawer = new quesail::ui::CellInspectorDrawer; page->inspectorDrawer->setObjectName("cellInspectorDrawer");
                page->inspectorDrawer->hide(); page->bodySplitter->addWidget(page->inspectorDrawer);
                page->bodySplitter->setStretchFactor(page->bodySplitter->indexOf(page->inspectorDrawer), 0);
                connect(page->inspectorDrawer, &quesail::ui::CellInspectorDrawer::closeRequested, page, [page] {
                    if (page->inspectorDrawer && page->bodySplitter)
                        quesail::ui::animateSplitterPane(page->bodySplitter, page->bodySplitter->indexOf(page->inspectorDrawer), false, 340);
                });
            }
            syncTransposedGrid(page);
            if (!page->inspectorDrawer || !page->bodySplitter) return;
            quesail::ui::animateSplitterPane(page->bodySplitter, page->bodySplitter->indexOf(page->inspectorDrawer), checked, 340);
            if (checked) updateSelectionInspector(page->grid);
        });
    }
    if (page->piiMaskBtn) {
        connect(page->piiMaskBtn, &QToolButton::toggled, page, [this, page](bool checked) {
            if (page->applyingMask || page->editor || page->unmaskedResult.columns.isEmpty())
                return;
            const QScopedValueRollback<bool> guard(page->applyingMask, true);
            if (checked && piiMaskConfig_.enabled)
                page->model->setResult(quesail::maskQueryResult(page->unmaskedResult, piiMaskConfig_));
            else
                page->model->setResult(page->unmaskedResult);
            if (page->isPrimary && chartView && resultTabs->currentWidget() == chartView)
                chartView->setResult(page->model->displayedResult());
            syncTransposedGrid(page);
            updateSelectionInspector(page->grid);
        });
    }
    if (page->pinBtn)
        connect(page->pinBtn, &QToolButton::clicked, page, [this, page] { pinPageResult(page); });
    if (page->compareBtn)
        connect(page->compareBtn, &QToolButton::clicked, page, [this, page] { comparePageResults(page); });
    if (page->sourceBtn) {
        connect(page->sourceBtn, &QToolButton::clicked, page, [this, page] {
            if (page->dataSource && page->sourceBtn->isEnabled()) {
                const auto target = *page->dataSource;
                emit editSourceTableRequested(target);
            }
        });
    }
    if (page->locateSearchBtn && page->searchBar) {
        connect(page->locateSearchBtn, &QToolButton::toggled, page, [this, page](bool open) {
            page->searchBar->setVisible(open);
            if (open) {
                page->searchInput->setFocus();
                page->searchInput->selectAll();
                updateResultSearchHighlight(page);
            } else {
                page->searchInput->clear();
                updateResultSearchHighlight(page);
            }
        });
        connect(page->searchInput, &QLineEdit::textChanged, page, [this, page] {
            updateResultSearchHighlight(page);
        });
        connect(page->searchInput, &QLineEdit::returnPressed, page, [this, page] {
            stepResultSearchMatch(1, page);
        });
        connect(page->searchPrevBtn, &QToolButton::clicked, page, [this, page] { stepResultSearchMatch(-1, page); });
        connect(page->searchNextBtn, &QToolButton::clicked, page, [this, page] { stepResultSearchMatch(1, page); });
        connect(page->searchCloseBtn, &QToolButton::clicked, page, [page] {
            page->locateSearchBtn->setChecked(false);
        });
    }
    if (page->footerExportBtn)
        connect(page->footerExportBtn, &QToolButton::clicked, page, [this, page] { triggerPageExport(page); });
    if (page->firstPageBtn)
        connect(page->firstPageBtn, &QToolButton::clicked, page, [this, page] { navigateResultPage(page, 0); });
    if (page->prevPageBtn) {
        connect(page->prevPageBtn, &QToolButton::clicked, page, [this, page] {
            if (page->model)
                navigateResultPage(page, page->model->pageIndex() - 1);
        });
    }
    if (page->nextPageBtn) {
        connect(page->nextPageBtn, &QToolButton::clicked, page, [this, page] {
            if (page->model)
                navigateResultPage(page, page->model->pageIndex() + 1);
        });
    }
    if (page->lastPageBtn) {
        connect(page->lastPageBtn, &QToolButton::clicked, page, [this, page] {
            if (page->model)
                navigateResultPage(page, page->model->pageCount() - 1);
        });
    }
    if (page->pageSizeBox) {
        connect(page->pageSizeBox, QOverload<int>::of(&QComboBox::activated), page, [this, page](int) {
            changeResultPageSize(page, page->pageSizeBox->currentData().toInt());
        });
    }
    if (page->isPrimary) {
        if (page->mongoViewTable && page->mongoViewDocument && page->mongoViewJson) {
            connect(page->mongoViewTable, &QToolButton::clicked, page, [this] { applyMongoViewMode(QStringLiteral("table")); });
            connect(page->mongoViewDocument, &QToolButton::clicked, page, [this] { applyMongoViewMode(QStringLiteral("document")); });
            connect(page->mongoViewJson, &QToolButton::clicked, page, [this] { applyMongoViewMode(QStringLiteral("json")); });
        }
        if (page->mongoJsonCopyAll && page->mongoJsonView) {
            connect(page->mongoJsonCopyAll, &QToolButton::clicked, page, [page] {
                QApplication::clipboard()->setText(page->mongoJsonView->toPlainText());
            });
        }
        if (page->mongoJsonFormatBtn) {
            auto *fmtMenu = new QMenu(page->mongoJsonFormatBtn);
            fmtMenu->setObjectName(QStringLiteral("mongoJsonFormatDropdown"));
            auto *fmtGroup = new QActionGroup(fmtMenu);
            fmtGroup->setExclusive(true);
            const struct {
                quesail::MongoJsonFormat fmt;
                const char *label;
            } formatChoices[] = {
                {quesail::MongoJsonFormat::RelaxedIndented, "Relaxed Extended JSON（格式化）"},
                {quesail::MongoJsonFormat::RelaxedCompact, "Relaxed Extended JSON（紧凑）"},
                {quesail::MongoJsonFormat::CanonicalIndented, "Canonical Extended JSON"},
                {quesail::MongoJsonFormat::ShellStyle, "Mongo Shell 风格"},
                {quesail::MongoJsonFormat::Ndjson, "NDJSON（每行一条文档）"},
            };
            QSettings settings;
            const int savedFmt = qBound(0, settings.value(QStringLiteral("queryPane/mongoJsonFormat"), 0).toInt(), 4);
            page->mongoJsonFormat = static_cast<quesail::MongoJsonFormat>(savedFmt);
            for (const auto &item : formatChoices) {
                auto *act = fmtMenu->addAction(QString::fromUtf8(item.label), page, [this, page, f = item.fmt] {
                    page->mongoJsonFormat = f;
                    QSettings s;
                    s.setValue(QStringLiteral("queryPane/mongoJsonFormat"), int(f));
                    refreshMongoJsonView();
                });
                act->setCheckable(true);
                act->setChecked(item.fmt == page->mongoJsonFormat);
                fmtGroup->addAction(act);
            }
            page->mongoJsonFormatBtn->setMenu(fmtMenu);
        }
    }
    updatePageColumnActions(page);
}

void QueryPane::retranslatePageControls(QueryResultPage *page) {
    if (!page || !page->initialized)
        return;
    if (page->titleLabel) {
        const QString titleKey = page->isPinned ? QStringLiteral("固定结果")
            : (page->queryTab ? QStringLiteral("查询结果")
                              : page->definitionTab ? QStringLiteral("对象定义 / 结构")
                                                    : QStringLiteral("数据预览"));
        page->titleLabel->setText(quesail::trText(titleKey));
    }
    rebuildResultFilterOperatorItems(page);
    if (page->sortDirection && page->sortDirection->count() >= 2) {
        page->sortDirection->setItemText(0, quesail::trText(QStringLiteral("升序")));
        page->sortDirection->setItemText(1, quesail::trText(QStringLiteral("降序")));
    }
    syncResultFilterBar(page);
    if (page->pageSizeBox) {
        const QString perPageFmt = quesail::trText(QStringLiteral("%1 行 / 页"));
        for (int i = 0; i < page->pageSizeBox->count(); ++i) {
            const int sz = page->pageSizeBox->itemData(i).toInt();
            page->pageSizeBox->setItemText(i, sz > 0 ? perPageFmt.arg(sz) : quesail::trText(QStringLiteral("全部")));
        }
    }
    updatePageColumnActions(page);
    if (page->grid)
        updateSelectionInspector(page->grid);
}

void QueryPane::updateMongoViewControls() {
    if (!primaryPage_ || !primaryPage_->initialized)
        return;
    const quesail::DatabaseKind effectiveKind =
        statementDriver_ != quesail::DatabaseKind::Unknown ? statementDriver_ : resultExportDriver;
    const bool isMongo = quesail::isMongoFamily(effectiveKind) &&
                         kind != quesail::WorkspaceTabKind::Definition;
    if (primaryPage_->mongoViewSwitchBar)
        primaryPage_->mongoViewSwitchBar->setVisible(isMongo);
    if (!isMongo) {
        if (primaryPage_->mongoJsonPanel)
            primaryPage_->mongoJsonPanel->hide();
        if (primaryPage_->grid)
            primaryPage_->grid->show();
        updateResultFooter(primaryPage_);
        return;
    }
    QSettings settings;
    const QString saved = settings.value(QStringLiteral("queryPane/mongoViewMode"), QStringLiteral("document")).toString();
    const QString normalized = (saved == QLatin1String("table") ||
                                saved == QLatin1String("document") ||
                                saved == QLatin1String("json"))
        ? saved
        : QStringLiteral("document");
    applyMongoViewMode(normalized);
}

void QueryPane::applyMongoViewMode(const QString &mode) {
    if (!primaryPage_ || !primaryPage_->initialized)
        return;
    const QString effective = (mode == QLatin1String("table") ||
                               mode == QLatin1String("document") ||
                               mode == QLatin1String("json"))
        ? mode
        : QStringLiteral("document");
    QSettings settings;
    settings.setValue(QStringLiteral("queryPane/mongoViewMode"), effective);
    if (primaryPage_->mongoViewTable) primaryPage_->mongoViewTable->setChecked(effective == QLatin1String("table"));
    if (primaryPage_->mongoViewDocument) primaryPage_->mongoViewDocument->setChecked(effective == QLatin1String("document"));
    if (primaryPage_->mongoViewJson) primaryPage_->mongoViewJson->setChecked(effective == QLatin1String("json"));

    const quesail::DatabaseKind effectiveKind =
        statementDriver_ != quesail::DatabaseKind::Unknown ? statementDriver_ : resultExportDriver;
    const bool isMongo = quesail::isMongoFamily(effectiveKind) &&
                         kind != quesail::WorkspaceTabKind::Definition;
    const bool jsonActive = isMongo && effective == QLatin1String("json");
    if (primaryPage_->mongoJsonPanel)
        primaryPage_->mongoJsonPanel->setVisible(jsonActive);
    if (primaryPage_->grid)
        primaryPage_->grid->setVisible(!jsonActive);
    if (effective == QLatin1String("document") || effective == QLatin1String("table")) {
        if (!rawMongoResult_.columns.isEmpty() && primaryPage_->model) {
            const quesail::QueryResult nextView = (effective == QLatin1String("table"))
                ? quesail::flattenMongoResultTable(rawMongoResult_)
                : rawMongoResult_;
            primaryPage_->unmaskedResult = nextView;
            primaryPage_->model->setResult(nextView);
        }
    }
    if (primaryPage_->grid) {
        if (effective == QLatin1String("document")) {
            primaryPage_->grid->setWordWrap(true);
            if (primaryPage_->model && primaryPage_->model->rowCount() <= 100) primaryPage_->grid->resizeRowsToContents(); // perf-allow: capped at <=100 document rows
        } else if (effective == QLatin1String("table")) {
            primaryPage_->grid->setWordWrap(false);
        }
    }
    if (jsonActive)
        refreshMongoJsonView();
    if (primaryPage_->inspectorBtn && primaryPage_->inspectorBtn->isChecked()) {
        if (jsonActive)
            primaryPage_->inspectorBtn->setChecked(false);
        else
            syncTransposedGrid(primaryPage_);
    }
    updatePageColumnActions(primaryPage_);
}

void QueryPane::syncTransposedGrid(QueryResultPage *page) {
    if (!page || !page->initialized || !page->transposedGrid)
        return;
    const bool active = page->inspectorBtn && page->inspectorBtn->isChecked();
    const bool mongoJsonVisible = page->isPrimary && page->mongoJsonPanel && page->mongoJsonPanel->isVisible();
    if (!active) {
        page->transposedGrid->hide();
        if (page->grid)
            page->grid->setVisible(!mongoJsonVisible);
        return;
    }

    QAbstractTableModel *prevModel = page->transposedModel;
    page->transposedModel.clear();
    if (auto *oldSel = page->transposedGrid->selectionModel(); oldSel && oldSel->parent() == page->transposedGrid)
        oldSel->deleteLater();
    page->transposedGrid->setModel(nullptr);
    if (prevModel)
        prevModel->deleteLater();

    auto *srcModel = page->grid ? page->grid->model() : nullptr;
    auto *transposed = quesail::ui::createTransposedResultModel(srcModel, 500, page->transposedGrid);
    page->transposedModel = transposed;
    page->transposedGrid->setModel(transposed);

    bool hasTypes = false;
    bool hasComments = false;
    if (transposed) {
        const int fieldCount = transposed->rowCount();
        for (int r = 0; r < fieldCount; ++r) {
            if (!transposed->index(r, 1).data(Qt::DisplayRole).toString().trimmed().isEmpty())
                hasTypes = true;
            if (!transposed->index(r, 2).data(Qt::DisplayRole).toString().trimmed().isEmpty())
                hasComments = true;
            if (hasTypes && hasComments)
                break;
        }
    }
    page->transposedGrid->setColumnHidden(1, !hasTypes);
    page->transposedGrid->setColumnHidden(2, !hasComments);
    quesail::ui::autoFitGridColumns(page->transposedGrid, maxGridColumnWidth_);
    quesail::ui::setTransposedResultGridFreezeFieldColumns(page->transposedGrid, freezeTransposedFieldColumns_);
    quesail::ui::syncTransposedResultGridFrozenColumns(page->transposedGrid);

    if (auto *sel = page->transposedGrid->selectionModel()) {
        const QPointer<QueryResultPage> pageGuard(page);
        connect(sel, &QItemSelectionModel::currentChanged, page,
                [this, pageGuard](const QModelIndex &cur, const QModelIndex &) {
                    if (!pageGuard || !pageGuard->grid || !pageGuard->grid->model() || !cur.isValid())
                        return;
                    auto *gridModel = pageGuard->grid->model();
                    const int fieldRow = cur.row();
                    if (fieldRow < 0 || fieldRow >= gridModel->columnCount() || gridModel->rowCount() <= 0)
                        return;
                    const int srcRow = cur.column() >= 3
                        ? qBound(0, cur.column() - 3, gridModel->rowCount() - 1)
                        : qMax(0, pageGuard->grid->currentIndex().row());
                    const QModelIndex targetIdx = gridModel->index(srcRow, fieldRow);
                    if (targetIdx.isValid() && pageGuard->grid->currentIndex() != targetIdx) {
                        pageGuard->grid->setCurrentIndex(targetIdx);
                        updateSelectionInspector(pageGuard->grid);
                    }
                });
    }

    if (page->isPrimary && page->mongoJsonPanel)
        page->mongoJsonPanel->hide();
    if (page->grid)
        page->grid->hide();
    page->transposedGrid->show();
    if (srcModel && srcModel->rowCount() > 0 && srcModel->columnCount() > 0 &&
        page->grid && !page->grid->currentIndex().isValid()) {
        page->grid->setCurrentIndex(srcModel->index(0, 0));
    }
    quesail::ui::syncTransposedResultGridFrozenColumns(page->transposedGrid);
}

void QueryPane::refreshMongoJsonView() {
    if (!primaryPage_ || !primaryPage_->mongoJsonView || !primaryPage_->mongoJsonStatus)
        return;
    if (executing) {
        primaryPage_->mongoJsonStatus->setText(QStringLiteral("正在加载文档"));
        primaryPage_->mongoJsonView->setPlainText(QStringLiteral("// 正在查询 MongoDB 文档…"));
        if (primaryPage_->mongoJsonCopyAll)
            primaryPage_->mongoJsonCopyAll->setEnabled(false);
        return;
    }
    if (!lastQueryError_.isEmpty()) {
        primaryPage_->mongoJsonStatus->setText(QStringLiteral("查询失败"));
        primaryPage_->mongoJsonView->setPlainText(lastQueryError_);
        if (primaryPage_->mongoJsonCopyAll)
            primaryPage_->mongoJsonCopyAll->setEnabled(false);
        return;
    }
    const quesail::QueryResult displayed = primaryPage_->model ? primaryPage_->model->displayedResult() : quesail::QueryResult{};
    if (displayed.rows.isEmpty()) {
        primaryPage_->mongoJsonStatus->setText(QStringLiteral("当前页暂无文档"));
        primaryPage_->mongoJsonView->setPlainText(QStringLiteral("[]"));
        if (primaryPage_->mongoJsonCopyAll)
            primaryPage_->mongoJsonCopyAll->setEnabled(true);
        return;
    }
    bool truncated = false;
    const QString formatted = quesail::formatMongoResultJson(displayed, primaryPage_->mongoJsonFormat, 4 * 1024 * 1024, &truncated);
    primaryPage_->mongoJsonView->setPlainText(formatted);
    primaryPage_->mongoJsonStatus->setText(quesail::trText(QStringLiteral("当前页共 %1 条文档%2"))
        .arg(displayed.rows.size())
        .arg(truncated ? QStringLiteral("（超出 4 MiB 上限已截断）") : QString{}));
    if (primaryPage_->mongoJsonCopyAll)
        primaryPage_->mongoJsonCopyAll->setEnabled(true);
}

void QueryPane::updateEnvironmentBadge(quesail::ConnectionEnvironment env) {
    if (!envBadge_)
        return;
    const QString key = quesail::connectionEnvironmentKey(env);
    if (key.isEmpty()) {
        envBadge_->hide();
        envBadge_->clear();
        return;
    }
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    QString bg = p.bgSubtle, fg = p.textSecondary, border = p.border;
    if (env == quesail::ConnectionEnvironment::Production) {
        bg = p.badgeProdBg; fg = p.badgeProdFg; border = fg;
    } else if (env == quesail::ConnectionEnvironment::Staging) {
        bg = p.badgeStagingBg; fg = p.badgeStagingFg; border = fg;
    } else if (env == quesail::ConnectionEnvironment::Testing) {
        bg = p.badgeTestBg; fg = p.badgeTestFg; border = fg;
    } else if (env == quesail::ConnectionEnvironment::Development) {
        bg = p.badgeDevBg; fg = p.badgeDevFg; border = fg;
    }
    envBadge_->setText(quesail::connectionEnvironmentLabel(env));
    envBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                       "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
            .arg(bg, fg, border));
    envBadge_->setToolTip(quesail::trText(QStringLiteral("当前连接环境：%1")).arg(quesail::connectionEnvironmentLabel(env)));
    envBadge_->show();
}

void QueryPane::setPiiMaskingConfig(const quesail::PiiMaskingConfig &config, bool enabledByDefault) {
    piiMaskConfig_ = config;
    piiMaskedByDefault_ = enabledByDefault;
    for (auto *page : resultPages()) {
        if (page->initialized && page->piiMaskBtn) {
            const QScopedValueRollback<bool> guard(page->applyingMask, true);
            page->piiMaskBtn->setChecked(enabledByDefault);
        }
    }
}

void QueryPane::setPiiMaskingConfig(const quesail::PiiMaskingConfig &config) {
    piiMaskConfig_ = config;
    for (auto *page : resultPages()) {
        if (!page->initialized || !page->piiMaskBtn || !page->piiMaskBtn->isChecked() ||
            page->editor || page->unmaskedResult.columns.isEmpty())
            continue;
        const QScopedValueRollback<bool> guard(page->applyingMask, true);
        page->model->setResult(config.enabled
                                   ? quesail::maskQueryResult(page->unmaskedResult, piiMaskConfig_)
                                   : page->unmaskedResult);
        updateSelectionInspector(page->grid);
    }
}

void QueryPane::hookGridSelection(QTableView *grid) {
    if (!grid || !grid->selectionModel())
        return;
    auto *sel = grid->selectionModel();
    if (sel->property("_quesailSelectionHooked").toBool())
        return;
    sel->setProperty("_quesailSelectionHooked", true);
    connect(sel, &QItemSelectionModel::selectionChanged, this,
            [this, g = QPointer<QTableView>(grid)](const QItemSelection &, const QItemSelection &) {
                if (g)
                    updateSelectionInspector(g);
            });
    connect(sel, &QItemSelectionModel::currentChanged, this,
            [this, g = QPointer<QTableView>(grid)](const QModelIndex &, const QModelIndex &) {
                if (g)
                    updateSelectionInspector(g);
            });
}

void QueryPane::updateSelectionInspector(QTableView *grid) {
    auto *page = pageForGrid(grid);
    if (!page || !page->initialized || !grid || !grid->model() || !grid->selectionModel()) {
        if (page && page->selectionSummary) {
            page->selectionSummary->hide();
            page->selectionSummary->clear();
            updateResultStatusStripVisibility(page);
        }
        return;
    }
    const auto selected = grid->selectionModel()->selectedIndexes();
    if (page->selectionSummary) {
        if (selected.size() <= 1) {
            page->selectionSummary->hide();
        } else {
            QVector<QVariant> values;
            const int take = qMin(int(selected.size()), 50000);
            values.reserve(take);
            for (int i = 0; i < take; ++i)
                values.push_back(selected[i].data(Qt::UserRole));
            const auto stats = quesail::computeSelectionSummary(values, 50000);
            if (!stats.formattedStatus.isEmpty()) {
                page->selectionSummary->setText(stats.formattedStatus);
                page->selectionSummary->show();
            } else {
                page->selectionSummary->hide();
            }
        }
    }
    updateResultStatusStripVisibility(page);
    if (page->inspectorDrawer && page->inspectorDrawer->isVisible()) {
        const QModelIndex cur = grid->currentIndex().isValid()
                                    ? grid->currentIndex()
                                    : (selected.isEmpty() ? QModelIndex() : selected.first());
        if (!cur.isValid()) {
            page->inspectorDrawer->clear();
            return;
        }
        const int colCount = grid->model()->columnCount();
        QStringList cols;
        QVector<QVariant> rowVals;
        cols.reserve(colCount);
        rowVals.reserve(colCount);
        for (int c = 0; c < colCount; ++c) {
            cols.append(grid->model()->headerData(c, Qt::Horizontal, Qt::UserRole).toString());
            rowVals.append(grid->model()->index(cur.row(), c).data(Qt::UserRole));
        }
        QString colTypeHint;
        QStringList colComments;
        QStringList colTypes;
        if (auto *rm = dynamic_cast<ResultModel *>(grid->model())) {
            const auto &types = rm->result().columnTypes;
            colTypes = types;
            if (cur.column() >= 0 && cur.column() < types.size())
                colTypeHint = types[cur.column()];
            colComments = rm->columnComments();
        } else if (auto *dm = dynamic_cast<DataGridModel *>(grid->model())) {
            if (cur.column() >= 0 && cur.column() < dm->schema.columns.size())
                colTypeHint = dm->schema.columns.at(cur.column()).type;
            colComments.reserve(dm->schema.columns.size());
            colTypes.reserve(dm->schema.columns.size());
            for (const auto &col : dm->schema.columns) {
                colComments.append(col.comment);
                colTypes.append(col.type);
            }
        }
        if (colTypes.size() < colCount) {
            colTypes.reserve(colCount);
            for (int c = colTypes.size(); c < colCount; ++c) {
                const QString hdr = grid->model()->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
                colTypes.append(hdr.section(QLatin1Char('\n'), 1, 1).trimmed());
            }
        }
        page->inspectorDrawer->inspectRow(cols, rowVals, cur.column(), colTypeHint, colComments, colTypes);
    }
}

void QueryPane::updateEditorContext(const quesail::ConnectionProfile &profile) {
    statementDialect_ = quesail::connectionScriptDialect(profile);
    updateEnvironmentBadge(profile.environment);
    if (!watermarkOverlay_)
        watermarkOverlay_ = new quesail::ui::EnvWatermarkOverlay(this);
    watermarkOverlay_->configure(profile.environment, profile.name, profile.user);
    if (table)
        table->setProperty("quesailDialect", int(profile.driver));
    if (scriptReady()) {
        const auto kind = profile.driver;
        editor->setPlaceholderText(kind == quesail::DatabaseKind::Neo4j ? QString("输入 Cypher 查询") :
            kind == quesail::DatabaseKind::NebulaGraph ? QString("输入 nGQL 查询") :
            kind == quesail::DatabaseKind::InfluxDb ? QString("输入查询 · InfluxQL（1.x）或 Flux（2.x）") :
            kind == quesail::DatabaseKind::InfluxDb3 ? QString("输入 SQL 查询") :
            kind == quesail::DatabaseKind::VictoriaMetrics ? QString("输入 MetricsQL 查询，例如 up") :
            quesail::supportsSearchIndexManagement(kind) ? QString(R"({"operation":"search","index":"my_index","body":{"query":{"match_all":{}}}})") :
            quesail::supportsVectorService(kind) ? quesail::vectorServiceCommandText({{"operation","collections"}}) :
            ((quesail::isHttpMetadataService(kind) && !quesail::usesRemoteSqliteDialect(kind)) || kind==quesail::DatabaseKind::Mqtt || kind==quesail::DatabaseKind::Nats) ? QString(R"({"operation":"info"})") : QString{});
    }
    if (kind == quesail::WorkspaceTabKind::Query)
        editor->setDatabaseContext(profile, database, schema);
    else
        editor->setDiagnosticContext(quesail::DatabaseKind::Unknown, quesail::metadataDatabase(profile, database),
            schema, false, quesail::compilerServerVersions(quesail::DatabaseKind::Unknown, profile.version,
                                                           profile.detectedVersion, profile.serverVersion));
}

bool QueryPane::canRun(bool exclusiveOperation) const {
    return scriptReady() && !exclusiveOperation && !executing && !safetyReviewPending_ &&
        !hasResultEdits() && !committingResultEdits() &&
        !property("closingWorkspace").toBool();
}

void QueryPane::setSafetyReviewPending(bool pending) {
    safetyReviewPending_ = pending;
    updateWorkspaceActivity(activity_);
}

void QueryPane::updateWorkspaceActivity(Activity activity) {
    activity_ = activity;
    const bool interactive = canRun(activity.exclusiveOperation);
    databaseContext->setEnabled(interactive && databaseContext->property("databaseSelectable").toBool());
    schemaContext->setEnabled(interactive && schemaContext->property("schemaSelectable").toBool());
    connection->setEnabled(interactive && kind == quesail::WorkspaceTabKind::Query);
    stop->setEnabled(executing || safetyReviewPending_);
    updateTransaction(!interactive);
    updateResultColumnActions();
    updateSqlActions();
}

void QueryPane::updateSqlActions() {
    const bool selected = !editor->largeDocument() || editor->hasBoundedSqlSelection();
    const bool sourceAvailable = scriptReady() && selected;
    const bool interactive = canRun(activity_.exclusiveOperation);
    run->setEnabled(interactive && sourceAvailable);
    runStatement->setEnabled(interactive && !editor->largeDocument());
    const bool searchNoSql = quesail::supportsSearchIndexManagement(statementDriver_);
    const bool jsonFormatSupported = searchNoSql || quesail::isMongoFamily(statementDriver_) ||
        quesail::supportsVectorService(statementDriver_);
    if (kind == quesail::WorkspaceTabKind::Query) {
        if (transactionTools_) transactionTools_->setVisible(!searchNoSql);
        runStatement->setVisible(!searchNoSql);
        for (auto *sqlOnly : {parseAst, conversion, optimize, explain, outlineToggle_}) {
            if (!sqlOnly) continue;
            sqlOnly->setProperty("overflowExcluded", searchNoSql);
            sqlOnly->setVisible(!searchNoSql);
        }
        if (checkStatus_) checkStatus_->setVisible(!searchNoSql);
        const QString formatKey = jsonFormatSupported ? QStringLiteral("格式化 JSON") : QStringLiteral("格式化 SQL");
        const QString formatLabel = quesail::trText(formatKey);
        format->setProperty("_qI18nKey", formatKey);
        format->setProperty("_qI18nOut", formatLabel);
        format->setProperty("_qI18nTouched", true);
        format->setText(formatLabel);
    }
    if (searchCommands_) {
        const bool visible = kind == quesail::WorkspaceTabKind::Query && searchNoSql;
        searchCommands_->setProperty("overflowExcluded", !visible);
        searchCommands_->setVisible(visible);
        searchCommands_->setEnabled(visible && scriptReady() && !editor->largeDocument() && !editor->isReadOnly());
    }
    if (searchWorkbench_) {
        const bool visible = kind == quesail::WorkspaceTabKind::Query && quesail::isSearchService(statementDriver_);
        searchWorkbench_->setProperty("overflowExcluded", !visible);
        searchWorkbench_->setVisible(visible);
        searchWorkbench_->setEnabled(visible && !profileId.isEmpty());
    }
    updateResultTabVisibility();
    const bool command = quesail::isCommandDatabase(statementDriver_);
    const bool cql = quesail::isCqlFamily(statementDriver_);
    const bool influxSql = statementDriver_ == quesail::DatabaseKind::InfluxDb3;
    const bool hasCompiler =
        (!command || influxSql) && (!cql || quesail::compilerProfileFor(statementDriver_).has_value());
    parseAst->setEnabled(interactive && sourceAvailable && hasCompiler);
    explain->setEnabled(interactive && sourceAvailable &&
                        (!command || quesail::isMongoFamily(statementDriver_)) && !cql);
    format->setEnabled(sourceAvailable && (hasCompiler || jsonFormatSupported));
    conversion->setEnabled(sourceAvailable && hasCompiler);
    optimize->setEnabled(sourceAvailable && (!command || influxSql) && !cql);
    if (auto *save = findChild<QToolButton *>("saveSqlFile"))
        save->setEnabled(scriptReady());
    if (auto *library = findChild<QToolButton *>("saveSqlToLibrary"))
        library->setEnabled(scriptReady() && !editor->largeDocument());
}

bool QueryPane::allowSqlAction() {
    if (!scriptReady()) {
        emit statusRequested("请等待 SQL 文件装入完毕");
        return false;
    }
    if (editor->largeDocument() && !editor->hasBoundedSqlSelection()) {
        emit statusRequested("大文件模式下，请选中至多 256 Ki 字符的 SQL 再操作");
        return false;
    }
    return true;
}

void QueryPane::updateResultTabVisibility() {
    if (kind != quesail::WorkspaceTabKind::Query || !resultTabs)
        return;
    const bool showSqlTabs = !quesail::supportsSearchIndexManagement(statementDriver_);
    QWidget *current = resultTabs->currentWidget();
    bool currentHidden = false;
    for (QWidget *sqlTab : {static_cast<QWidget *>(problemsPane),
                            static_cast<QWidget *>(analysis),
                            static_cast<QWidget *>(astView),
                            generatedSqlPage_,
                            static_cast<QWidget *>(planView)}) {
        if (!sqlTab)
            continue;
        const int idx = resultTabs->indexOf(sqlTab);
        if (idx < 0)
            continue;
        resultTabs->setTabVisible(idx, showSqlTabs);
        if (!showSqlTabs && current == sqlTab)
            currentHidden = true;
    }
    if (currentHidden) {
        const int primaryIdx = primaryPage_ ? resultTabs->indexOf(primaryPage_) : -1;
        QWidget *fallback = (primaryIdx >= 0 && resultTabs->isTabVisible(primaryIdx))
            ? static_cast<QWidget *>(primaryPage_)
            : static_cast<QWidget *>(messages);
        if (fallback && resultTabs->indexOf(fallback) >= 0)
            resultTabs->setCurrentWidget(fallback);
    }
    relayoutResultTabBar();
}

void QueryPane::insertSearchCommandTemplate(const QJsonObject &command) {
    if (!editor || editor->isReadOnly() || !scriptReady() || editor->largeDocument())
        return;
    const QString text = QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented));
    QTextCursor cursor(editor->document());
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(text);
    cursor.endEditBlock();
    editor->setTextCursor(cursor);
    editor->setFocus();
}

void QueryPane::rebuildSearchCommandMenu() {
    if (!searchCommandMenu_)
        return;
    searchCommandMenu_->clear();
    if (!quesail::supportsSearchIndexManagement(statementDriver_))
        return;

    using Icon = quesail::ui::QuickActionIcon;
    const bool isSolr = statementDriver_ == quesail::DatabaseKind::Solr;
    const bool isMeili = statementDriver_ == quesail::DatabaseKind::Meilisearch;
    const bool isSearch = quesail::isSearchService(statementDriver_);

    const auto addTemplate = [&](Icon icon, const QString &label, const QJsonObject &command) {
        quesail::ui::addIconAction(*searchCommandMenu_, icon, label, this, [this, command] {
            insertSearchCommandTemplate(command);
        });
    };

    addTemplate(Icon::Info, QStringLiteral("查看服务信息"), QJsonObject{{"operation", "info"}});
    addTemplate(Icon::Tables, QStringLiteral("列出索引"), QJsonObject{{"operation", "indices"}});
    if (!isMeili)
        addTemplate(Icon::Link, QStringLiteral("列出别名"), QJsonObject{{"operation", "aliases"}});
    addTemplate(Icon::Columns, QStringLiteral("查看字段映射"),
                QJsonObject{{"operation", "mapping"}, {"index", "my_index"}});

    QJsonObject searchBody;
    if (isSolr) {
        searchBody = QJsonObject{{"query", "*:*"}, {"limit", 20}};
    } else if (isMeili) {
        searchBody = QJsonObject{{"q", ""}, {"limit", 20}};
    } else {
        searchBody = QJsonObject{{"query", QJsonObject{{"match_all", QJsonObject{}}}}, {"size", 20}};
    }
    addTemplate(Icon::Search, QStringLiteral("搜索文档"),
                QJsonObject{{"operation", "search"}, {"index", "my_index"}, {"body", searchBody}});

    if (isSearch) {
        addTemplate(Icon::Filter, QStringLiteral("条件过滤搜索"),
                    QJsonObject{{"operation", "search"},
                                {"index", "my_index"},
                                {"body", QJsonObject{{"query", QJsonObject{{"bool", QJsonObject{
                                    {"filter", QJsonArray{QJsonObject{{"term", QJsonObject{{"status", "active"}}}}}}}}}},
                                    {"size", 20}}}});
        addTemplate(Icon::Bi, QStringLiteral("聚合统计搜索"),
                    QJsonObject{{"operation", "search"},
                                {"index", "my_index"},
                                {"body", QJsonObject{{"size", 0},
                                    {"aggs", QJsonObject{{"by_status", QJsonObject{
                                        {"terms", QJsonObject{{"field", "status"}, {"size", 10}}}}}}}}}});
    }

    searchCommandMenu_->addSeparator();

    QJsonObject createBody;
    if (isSolr) {
        createBody = QJsonObject{{"configSet", "_default"}, {"numShards", 1}, {"replicationFactor", 1}};
    } else if (isMeili) {
        createBody = QJsonObject{{"primaryKey", "id"}};
    } else {
        createBody = QJsonObject{
            {"settings", QJsonObject{{"number_of_shards", 1}}},
            {"mappings", QJsonObject{{"properties", QJsonObject{{"title", QJsonObject{{"type", "text"}}}}}}}};
    }
    addTemplate(Icon::Add, QStringLiteral("新建索引"),
                QJsonObject{{"operation", "createIndex"}, {"index", "my_index"}, {"body", createBody}});

    QJsonObject settingsBody;
    if (isSolr)
        settingsBody = QJsonObject{{"readOnly", false}};
    else if (isMeili)
        settingsBody = QJsonObject{{"searchableAttributes", QJsonArray{"title"}}};
    else
        settingsBody = QJsonObject{{"index", QJsonObject{{"refresh_interval", "1s"}}}};
    addTemplate(Icon::Settings, QStringLiteral("更新索引设置"),
                QJsonObject{{"operation", "updateIndexSettings"},
                            {"index", "my_index"},
                            {"uuid", ""},
                            {"body", settingsBody}});

    if (!isSolr) {
        const QJsonObject mappingBody = isMeili
            ? QJsonObject{{"primaryKey", "id"}}
            : QJsonObject{{"properties", QJsonObject{{"title", QJsonObject{{"type", "text"}}}}}};
        addTemplate(Icon::Edit, QStringLiteral("更新字段映射"),
                    QJsonObject{{"operation", "updateIndexMapping"},
                                {"index", "my_index"},
                                {"uuid", ""},
                                {"body", mappingBody}});
    }

    addTemplate(Icon::Remove, QStringLiteral("删除索引"),
                QJsonObject{{"operation", "deleteIndex"},
                            {"index", "my_index"},
                            {"uuid", ""},
                            {"confirm", "my_index"}});

    if (isSearch) {
        searchCommandMenu_->addSeparator();
        addTemplate(Icon::Info, QStringLiteral("集群健康检查"), QJsonObject{{"operation", "clusterHealth"}});
        addTemplate(Icon::Network, QStringLiteral("查看集群节点"), QJsonObject{{"operation", "nodes"}});
        addTemplate(Icon::Tables, QStringLiteral("查看分片分布"), QJsonObject{{"operation", "shards"}});
        addTemplate(Icon::Document, QStringLiteral("列出索引模板"), QJsonObject{{"operation", "indexTemplates"}});
        addTemplate(Icon::Add, QStringLiteral("写入/更新单条文档"),
                    QJsonObject{{"operation", "indexDocument"},
                                {"index", "my_index"},
                                {"id", "doc-1"},
                                {"body", QJsonObject{{"title", "示例"}, {"status", "active"}}}});
        addTemplate(Icon::Edit, QStringLiteral("局部更新文档"),
                    QJsonObject{{"operation", "updateDocument"},
                                {"index", "my_index"},
                                {"id", "doc-1"},
                                {"body", QJsonObject{{"doc", QJsonObject{{"status", "published"}}}}}});
        addTemplate(Icon::Remove, QStringLiteral("删除单条文档"),
                    QJsonObject{{"operation", "deleteDocument"},
                                {"index", "my_index"},
                                {"id", "doc-1"}});
        addTemplate(Icon::Import, QStringLiteral("Bulk 批量操作"),
                    QJsonObject{{"operation", "bulk"},
                                {"index", "my_index"},
                                {"actions", QJsonArray{
                                    QJsonObject{{"action", "index"}, {"id", "1"}, {"doc", QJsonObject{{"title", "Item 1"}}}}
                                }}});
        addTemplate(Icon::Link, QStringLiteral("更新别名 (updateAliases)"),
                    QJsonObject{{"operation", "updateAliases"},
                                {"body", QJsonObject{{"actions", QJsonArray{
                                    QJsonObject{{"add", QJsonObject{{"index", "my_index"}, {"alias", "my_alias"}}}}
                                }}}}});
        addTemplate(Icon::Terminal, QStringLiteral("自由 REST 请求"),
                    QJsonObject{{"operation", "rest"},
                                {"method", "GET"},
                                {"path", "/_cluster/health"}});
    }

    if (isMeili) {
        addTemplate(Icon::Refresh, QStringLiteral("查看异步任务"),
                    QJsonObject{{"operation", "task"}, {"taskUid", 0}});
    }
}

void QueryPane::updateScriptPolicy(const QString &progress) {
    if (!progress.isEmpty()) {
        scriptPolicy_->setText(progress);
        scriptPolicy_->show();
    } else if (!scriptReady()) {
        scriptPolicy_->setText("正在读取 SQL 文件…");
        scriptPolicy_->show();
    } else if (editor->largeDocument()) {
        scriptPolicy_->setText("大文件模式 · 可见行快速高亮 · 已暂停实时检查、补全和自动换行 · 运行与分析仅处理选区");
        scriptPolicy_->setToolTip("保留编辑、撤销、查找和保存。超长行仅高亮前 8192 个字符；格式化、转换、解释和运行需先选中至多 256 Ki 字符。");
        scriptPolicy_->show();
    } else {
        scriptPolicy_->hide();
    }
}

QString QueryPane::statementAtCursor(int *documentStart, QString *hint) const {
    if (hint) hint->clear();
    if (documentStart) *documentStart = 0;
    if (quesail::isCommandDatabase(statementDriver_) && !quesail::isRedisFamily(statementDriver_)) {
        if (documentStart) *documentStart = editor->textCursor().selectionStart();
        return editor->selectedSqlOrAll();
    }
    if (!scriptReady() || editor->largeDocument())
        return {};
    if (quesail::isRedisFamily(statementDriver_)) {
        auto cursor = editor->textCursor();
        cursor.select(QTextCursor::LineUnderCursor);
        if (documentStart) *documentStart = cursor.selectionStart();
        return cursor.selectedText();
    }
    const auto sql = editor->textSnapshot();
    const auto bytes = sql.toUtf8();
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    const auto offset = std::size_t(sql.left(editor->textCursor().position()).toUtf8().size());
    const auto target = quesail::sql::statementAtOffset(source, statementDialect_, offset,
        {quesail::sql::ScriptLimits{}.bytes, quesail::sql::maxQueryStatements});
    if (!target.span) {
        if (hint && target.clientCommand)
            *hint = quesail::trText("编辑器会自动处理脚本分隔指令，请将光标移到 SQL 语句中。");
        return {};
    }
    const auto &current = *target.span;
    if (documentStart) *documentStart = quesail::ui::editorLength(source.substr(0, current.begin));
    // Use the same dialect-aware source range as script execution. In
    // particular, SQL Server MERGE needs its original semicolon.
    const auto statement = quesail::sql::statementSource(source, current, statementDialect_);
    const auto prefix = QString::fromStdString(target.scriptPrefix);
    // The message links and live diagnostics add script-relative UTF-16
    // positions to documentStart. Keep the original SQL aligned.
    if (documentStart) *documentStart -= int(prefix.size());
    return prefix + QString::fromUtf8(statement.data(), int(statement.size()));
}

void QueryPane::explainCurrent() {
    if (kind != quesail::WorkspaceTabKind::Query ||
        statementDriver_ == quesail::DatabaseKind::Unknown || !allowSqlAction())
        return;

    const auto cursor = editor->textCursor();
    auto sql = cursor.hasSelection() ? editor->selectedSqlOrAll() : QString{};
    int begin = cursor.selectionStart();
    QString hint;
    if (sql.trimmed().isEmpty()) {
        try {
            sql = statementAtCursor(&begin, &hint);
        } catch (const std::exception &error) {
            emit errorRequested("SQL 无法解释", QString::fromUtf8(error.what()));
            return;
        }
    }
    if (sql.isEmpty()) {
        emit statusRequested(hint.isEmpty() ? quesail::trText("当前位置没有可解释的 SQL") : hint);
        return;
    }
    emit explainRequested(sql, begin);
}

QString QueryPane::resultSummary(const quesail::QueryResult &result) {
    if (result.cancelled)
        return quesail::trText(QStringLiteral("查询已停止"));
    if (!result.error.isEmpty()) {
        const QString heading = quesail::trText(QStringLiteral("执行失败："));
        const QString gap = (!heading.isEmpty() && !heading.endsWith(QLatin1Char(' ')) &&
                             !heading.endsWith(QChar(0xFF1A)))
                                ? QStringLiteral(" ")
                                : QString{};
        return heading + gap + result.error;
    }
    if (result.columns.isEmpty())
        return quesail::trText(QString("执行成功 · 影响 %1 行 · %2 ms"))
            .arg(result.affectedRows).arg(result.elapsedMs);
    const QString truncSuffix = result.truncated
        ? (QStringLiteral(" · ") + quesail::trText(QStringLiteral("已到缓存上限")))
        : QString{};
    const QString cellSuffix = result.cellTruncated
        ? (QStringLiteral(" · ") + quesail::trText(QStringLiteral("部分单元格已截断")))
        : QString{};
    return quesail::trText(QString("%1 行 · %2 ms%3%4"))
        .arg(result.rows.size()).arg(result.elapsedMs)
        .arg(truncSuffix)
        .arg(cellSuffix);
}

bool QueryPane::hasActiveTransaction() const {
    return transactionState == quesail::TransactionState::Active ||
           transactionState == quesail::TransactionState::Failed;
}

void QueryPane::updateCommitMode(quesail::TransactionState state, bool sqlTransaction) {
    const QSignalBlocker blocker(autoCommit);
    // START TRANSACTION suspends automatic commits for one transaction.
    // The toolbar's manual mode, by contrast, also covers the next statement.
    if (state == quesail::TransactionState::Active || state == quesail::TransactionState::Failed) {
        if (sqlTransaction && !hasActiveTransaction() && autoCommit->isChecked())
            resumeAutoCommit_ = true;
        autoCommit->setChecked(false);
    } else if (state == quesail::TransactionState::Idle && resumeAutoCommit_) {
        resumeAutoCommit_ = false;
        autoCommit->setChecked(true);
    }
    transactionState = state;
}

void QueryPane::resetSession() {
    aiEvidence_ = {};
    sessionId = QUuid::createUuid().toString(QUuid::Id128);
    sessionDatabase.clear();
    redisSessionDatabase->clear();
    redisSessionDatabase->hide();
    editor->setRedisKeys({});
    sessionContextChanged = false;
    for (auto *page : resultPages()) {
        page->dataSource.reset();
        page->pendingDataSource.reset();
        if (page->editor)
            page->editor->invalidate();
    }
    updateResultColumnActions();
    updateCommitMode(quesail::TransactionState::Idle, false);
    executing = false;
    updateTransaction(false);
}

void QueryPane::resetResultDetails() {
    recordResultProfile_.clear();
    for (auto *page : resultPages()) {
        ++page->refreshGeneration;
        page->refreshingAfterCommit = false;
        page->dataSource.reset();
        page->pendingDataSource.reset();
        page->noticeText.clear();
        page->unmaskedResult = {};
        if (!page->initialized)
            continue;
        if (page->selectionSummary) {
            page->selectionSummary->hide();
            page->selectionSummary->clear();
        }
        if (page->editStatus) {
            page->editStatus->hide();
            page->editStatus->clear();
        }
        if (page->inspectorDrawer)
            page->inspectorDrawer->clear();
        if (page->filterColumn && page->filterOp && page->filterValue && page->sortColumn && page->sortDirection) {
            const QSignalBlocker b1(page->filterColumn), b2(page->filterOp), b3(page->filterValue),
                b4(page->sortColumn), b5(page->sortDirection);
            page->filterColumn->setCurrentIndex(0);
            page->filterOp->setCurrentIndex(0);
            page->filterValue->clear();
            page->sortColumn->setCurrentIndex(0);
            page->sortDirection->setCurrentIndex(0);
        }
        closeCleanResultEditor(page);
    }
    updateResultColumnActions();
    analysisOutcome_ = {};
    analysisPending_ = astPending_ = generatedPending_ = chartPending_ = false;
    astView->reset();
    generatedSql->setSourceSql({});
    if (chartView) {
        chartView->clear();
        resultTabs->setTabVisible(resultTabs->indexOf(chartView), false);
        relayoutResultTabBar();
    }
    for (auto *page : resultPages())
        syncTransposedGrid(page);
}

QTableView* QueryPane::activeResultGrid() const {
    auto* page = activeResultPage();
    if (!page || !page->initialized || !page->grid || !page->grid->model())
        return nullptr;
    return (dynamic_cast<const ResultModel*>(page->grid->model()) || page->editor) &&
        page->grid->model()->columnCount() > 0
        ? page->grid : nullptr;
}

ResultModel* QueryPane::activeResultSourceModel() const {
    if (auto* page = activeResultPage(); page && page->initialized && page->model)
        return page->model;
    return model;
}

int QueryPane::resultTabIndex(const QWidget* widget) const {
    if (!resultTabs || !widget)
        return -1;
    const int direct = resultTabs->indexOf(const_cast<QWidget*>(widget));
    if (direct >= 0)
        return direct;
    for (auto* page : resultPages()) {
        if (page->grid == widget || page->isAncestorOf(const_cast<QWidget*>(widget)))
            return resultTabs->indexOf(page);
    }
    return -1;
}

bool QueryPane::hasActiveResultEdits() const {
    const auto* page = activeResultPage();
    return page && (pageHasResultEdits(page) || pageCommittingResultEdits(page));
}

bool QueryPane::pageHasResultEdits(const QueryResultPage* page) const {
    return page && page->editor && (page->editor->dirty() || (page->grid && page->grid->isEditingCell()));
}

bool QueryPane::pageCommittingResultEdits(const QueryResultPage* page) const {
    return page && page->editor && page->editor->busy();
}

bool QueryPane::editingResultRows() const {
    for (const auto* page : resultPages()) {
        if (page->editor)
            return true;
    }
    return false;
}

bool QueryPane::hasResultEdits() const {
    for (const auto* page : resultPages()) {
        if (pageHasResultEdits(page))
            return true;
    }
    return false;
}

bool QueryPane::committingResultEdits() const {
    for (const auto* page : resultPages()) {
        if (pageCommittingResultEdits(page))
            return true;
    }
    return false;
}

void QueryPane::finishResultCellEditing() {
    for (auto* page : resultPages()) {
        if (page->editor)
            page->editor->finishCellEditing();
    }
}

void QueryPane::updateResultColumnActions() {
    for (auto* page : resultPages()) {
        if (page->initialized)
            updatePageColumnActions(page);
    }
    const auto* grid = activeResultGrid();
    const auto* activePage = activeResultPage();
    const bool activeGridAvailable = grid && dynamic_cast<const ResultModel*>(grid->model()) != nullptr;
    const bool cleanInlineEditor = activePage && activePage->editor &&
        !pageHasResultEdits(activePage) && !pageCommittingResultEdits(activePage);
    if (kind == quesail::WorkspaceTabKind::Query)
        exportButton->setEnabled(!activePage || !activePage->editor || cleanInlineEditor);
    else {
        exportButton->setVisible(activeGridAvailable);
        exportButton->setEnabled(activeGridAvailable && !executing && !previewing_);
    }
}

void QueryPane::updatePageColumnActions(QueryResultPage *page) {
    if (!page || !page->initialized || !page->grid || !page->model)
        return;
    const bool hasCols = page->grid->model() && page->grid->model()->columnCount() > 0 &&
        (dynamic_cast<const ResultModel*>(page->grid->model()) != nullptr || page->editor != nullptr);
    const bool jsonActive = page->isPrimary && page->mongoJsonPanel && page->mongoJsonPanel->isVisible();
    const bool gridUsable = hasCols && !jsonActive;
    const bool available = gridUsable && dynamic_cast<const ResultModel*>(page->grid->model()) != nullptr;
    const bool cleanInlineEditor = gridUsable && page->editor &&
        !pageHasResultEdits(page) && !pageCommittingResultEdits(page);
    if (page->editor) {
        page->editor->setVisible(!jsonActive);
        page->editor->updateActions();
    }
    if (kind != quesail::WorkspaceTabKind::Query) {
        for (auto* control : {page->filterBtn, page->sortBtn, page->columnsBtn, page->columnJumpBtn})
            control->setVisible(available);
    }
    const bool pageActive = (page == activeResultPage());
    page->filterBtn->setEnabled(pageActive && (available || cleanInlineEditor) && !executing && !previewing_);
    if (page->locateSearchBtn) {
        page->locateSearchBtn->setEnabled(pageActive && (available || (gridUsable && page->editor)) && !executing && !previewing_);
        if (page->searchBar && !gridUsable)
            page->searchBar->hide();
    }
    page->sortBtn->setEnabled(pageActive && (available || cleanInlineEditor) && !executing && !previewing_);
    const auto* filterSource = gridUsable ? page->model : nullptr;
    if (page->filteredRows) {
        page->filteredRows->setVisible(filterSource && filterSource->hasFilter() && !previewing_);
        if (filterSource && filterSource->hasFilter())
            page->filteredRows->setText(quesail::trText(QString("匹配 %1 / %2 行")).arg(filterSource->rowCount()).arg(filterSource->result().rows.size()));
    }
    page->columnsBtn->setEnabled(pageActive && gridUsable);
    page->columnJumpBtn->setEnabled(pageActive && gridUsable);
    if (page->pinBtn)
        page->pinBtn->setEnabled(pageActive && gridUsable && !page->isPinned);
    if (page->compareBtn) {
        const bool canCompare = (kind == quesail::WorkspaceTabKind::Query) && comparableResultCount() >= 2;
        page->compareBtn->setVisible(canCompare);
        page->compareBtn->setEnabled(canCompare && !executing && !previewing_);
    }
    const bool hasSource = gridUsable && page->dataSource.has_value();
    // Inline-editable results embed editing controls directly in the bottom footer without an explicit toggle button.
    page->sourceBtn->setVisible(hasSource && !page->editor && !page->dataSource->editableSnapshot);
    const bool cachedAutocommit = hasSource && page->dataSource->editableSnapshot &&
        transactionState == quesail::TransactionState::Unavailable;
    page->sourceBtn->setEnabled(hasSource && canRun(activity_.exclusiveOperation) && !property("bindingQueryParameters").toBool() &&
        (transactionState == quesail::TransactionState::Idle || cachedAutocommit) && !sessionContextChanged);
    if (hasSource) {
        QStringList location{page->dataSource->database};
        if (!page->dataSource->schema.isEmpty() && page->dataSource->schema != page->dataSource->database)
            location << page->dataSource->schema;
        location << page->dataSource->object;
        page->sourceBtn->setText(QString("编辑源表"));
        page->sourceBtn->setToolTip(quesail::trText(QString("在新标签页重新读取并编辑 %1")).arg(location.join(" / ")));
    }
    syncResultFilterBar(page);
    updateResultFooter(page);
}

void QueryPane::updateResultStatusStripVisibility(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->initialized || !page->statusStrip)
        return;
    const bool jsonActive = page->isPrimary && page->mongoJsonPanel && page->mongoJsonPanel->isVisible();
    const bool hasCols = page->grid && page->grid->model() && page->grid->model()->columnCount() > 0 &&
        (dynamic_cast<const ResultModel*>(page->grid->model()) != nullptr || page->editor != nullptr);
    const bool hasSelection = page->selectionSummary && !page->selectionSummary->isHidden() && !page->selectionSummary->text().isEmpty();
    const bool hasFiltered = page->filteredRows && !page->filteredRows->isHidden() && !page->filteredRows->text().isEmpty();
    const bool hasEditStatus = page->editStatus && !page->editStatus->isHidden() && !page->editStatus->text().isEmpty();
    page->statusStrip->setVisible(hasCols && !jsonActive && (hasSelection || hasFiltered || hasEditStatus));
}

void QueryPane::updateResultFooter(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->initialized || !page->footer)
        return;
    const auto* rm = page->model;
    const bool hasCols = page->grid && page->grid->model() && page->grid->model()->columnCount() > 0 &&
        (dynamic_cast<const ResultModel*>(page->grid->model()) != nullptr || page->editor != nullptr);
    const bool jsonActive = page->isPrimary && page->mongoJsonPanel && page->mongoJsonPanel->isVisible();
    const bool showFooter = hasCols && rm != nullptr && !jsonActive;
    page->footer->setVisible(showFooter);
    const bool inlineActive = showFooter && page->editor != nullptr;
    if (page->editHost)
        page->editHost->setVisible(inlineActive);
    if (page->editStatus) {
        if (inlineActive && !page->editor->statusText().isEmpty()) {
            page->editStatus->setText(page->editor->statusText());
            page->editStatus->show();
        } else if (showFooter && !page->noticeText.isEmpty()) {
            page->editStatus->setText(page->noticeText);
            page->editStatus->show();
        } else {
            page->editStatus->clear();
            page->editStatus->hide();
        }
    }
    if (showFooter) {
        const int pageIdx = rm->pageIndex();
        const int totalPages = rm->pageCount();
        const int totalRows = rm->totalViewRowCount();
        const bool dirtyEdits = inlineActive && (pageHasResultEdits(page) || pageCommittingResultEdits(page));
        const bool canPage = !executing && !previewing_ && !dirtyEdits;
        if (page->pageProgress)
            page->pageProgress->setText(quesail::trText(QStringLiteral("第 %1 / %2 页")).arg(pageIdx + 1).arg(totalPages));
        if (page->rowCountLabel)
            page->rowCountLabel->setText(quesail::trText(QStringLiteral("%1 行")).arg(totalRows));
        if (page->firstPageBtn)
            page->firstPageBtn->setEnabled(canPage && pageIdx > 0);
        if (page->prevPageBtn)
            page->prevPageBtn->setEnabled(canPage && pageIdx > 0);
        if (page->nextPageBtn)
            page->nextPageBtn->setEnabled(canPage && pageIdx + 1 < totalPages);
        if (page->lastPageBtn)
            page->lastPageBtn->setEnabled(canPage && pageIdx + 1 < totalPages);
        if (page->pageSizeBox) {
            page->pageSizeBox->setEnabled(canPage);
            const int targetIdx = page->pageSizeBox->findData(rm->pageSize());
            if (targetIdx >= 0 && page->pageSizeBox->currentIndex() != targetIdx) {
                const QSignalBlocker block(page->pageSizeBox);
                page->pageSizeBox->setCurrentIndex(targetIdx);
            }
        }
        if (page->footerExportBtn)
            page->footerExportBtn->setEnabled((!inlineActive || (!pageHasResultEdits(page) && !pageCommittingResultEdits(page))) && !executing && !previewing_);
    }
    updateResultStatusStripVisibility(page);
}

void QueryPane::navigateResultPage(QueryResultPage *page, int targetPage) {
    if (!page || !page->initialized || !page->model || executing || previewing_)
        return;
    if (pageHasResultEdits(page) || pageCommittingResultEdits(page))
        return;
    if (page->editor) {
        const auto target = page->dataSource;
        closeCleanResultEditor(page);
        page->model->setPageIndex(targetPage);
        if (target && target->editableSnapshot && !page->editor)
            emit autoEditResultRequested(*target, page);
    } else {
        page->model->setPageIndex(targetPage);
    }
    updateResultColumnActions();
    updateSelectionInspector(page->grid);
}

void QueryPane::changeResultPageSize(QueryResultPage *page, int newSize) {
    if (!page || !page->initialized || !page->model || executing || previewing_)
        return;
    if (pageHasResultEdits(page) || pageCommittingResultEdits(page))
        return;
    if (page->editor) {
        const auto target = page->dataSource;
        closeCleanResultEditor(page);
        page->model->setPageSize(newSize);
        if (target && target->editableSnapshot && !page->editor)
            emit autoEditResultRequested(*target, page);
    } else {
        page->model->setPageSize(newSize);
    }
    updateResultColumnActions();
    updateSelectionInspector(page->grid);
}

void QueryPane::triggerPageExport(QueryResultPage *page) {
    QStringList exportComments;
    if (page && page->initialized && page->model)
        exportComments = page->model->columnComments();
    else if (auto* src = activeResultSourceModel())
        exportComments = src->columnComments();
    if (page && resultTabs && resultTabs->currentWidget() != page)
        resultTabs->setCurrentWidget(page);
    setProperty("quesailExportColumnComments", exportComments);
    emit exportRequested();
}

void QueryPane::triggerActiveResultExport() {
    triggerPageExport(activeResultPage());
}

ResultModel* QueryPane::editableSourceModel(QTableView* grid) const {
    if (!grid)
        return nullptr;
    if (auto* page = pageForGrid(grid))
        return page->model;
    return dynamic_cast<ResultModel*>(grid->model());
}

void QueryPane::rebuildResultFilterOperatorItems(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->filterOp)
        return;
    const auto previous = page->filterOp->count() > 0
        ? page->filterOp->currentData()
        : QVariant(int(quesail::DataFilter::None));
    const QSignalBlocker block(page->filterOp);
    page->filterOp->clear();
    page->filterOp->addItem(quesail::trText(QStringLiteral("不筛选")), int(quesail::DataFilter::None));
    QString defaultLabel;
    const auto preferred = DataPane::defaultFilterOperator();
    for (const auto& [label, op] : DataPane::orderedFilterOperations()) {
        const QString trLabel = quesail::trText(label);
        page->filterOp->addItem(trLabel, int(op));
        if (op == preferred)
            defaultLabel = trLabel;
    }
    const int idx = page->filterOp->findData(previous);
    page->filterOp->setCurrentIndex(idx >= 0 ? idx : 0);
    page->filterOp->setToolTip(defaultLabel.isEmpty()
        ? quesail::trText(QStringLiteral("右键可设置默认筛选条件"))
        : quesail::trText(QStringLiteral("当前默认筛选条件：%1（右键可修改）")).arg(defaultLabel));
}

QString QueryPane::resultFilterHistoryKey(const QTableView* grid) const {
    const auto* page = pageForGrid(grid);
    if (page && page->dataSource && !page->dataSource->object.isEmpty()) {
        return QStringLiteral("queryResult/%1/%2/%3/%4")
            .arg(profileId, page->dataSource->database, page->dataSource->schema, page->dataSource->object);
    }
    const auto* src = editableSourceModel(const_cast<QTableView*>(grid));
    QByteArray sig;
    if (src)
        sig = src->result().columns.join(QLatin1Char('\0')).toUtf8();
    const QString digest = QString::fromLatin1(
        QCryptographicHash::hash(sig, QCryptographicHash::Sha256).toHex().left(16));
    return QStringLiteral("queryResult/%1/%2").arg(profileId, digest);
}

void QueryPane::syncResultFilterBar(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->initialized || !page->filterBar)
        return;
    auto* src = page->model;
    const bool jsonActive = page->isPrimary && page->mongoJsonPanel && page->mongoJsonPanel->isVisible();
    const bool hasCols = !jsonActive && page->grid && page->grid->model() && page->grid->model()->columnCount() > 0 &&
        (dynamic_cast<const ResultModel*>(page->grid->model()) != nullptr || page->editor != nullptr);
    if (!hasCols || !src || src->columnCount() == 0) {
        page->filterBar->hide();
        return;
    }
    page->filterBar->show();
    const bool blockedByEdits = pageHasResultEdits(page) || pageCommittingResultEdits(page);
    const bool interactive = !executing && !previewing_ && !blockedByEdits;
    const bool multiOrWhere = !src->whereFilter().isEmpty() || src->filters().size() > 1;
    const bool multiSort = src->sortColumns().size() > 1;
    const QSignalBlocker bCol(page->filterColumn), bOp(page->filterOp), bVal(page->filterValue),
        bSortCol(page->sortColumn), bSortDir(page->sortDirection);

    QHash<QString, int> nameCounts;
    for (int i = 0; i < src->columnCount(); ++i)
        nameCounts[src->headerData(i, Qt::Horizontal, Qt::UserRole).toString()]++;

    const int prevFilterCol = page->filterColumn->currentData().toInt();
    const int prevSortCol = page->sortColumn->currentData().toInt();

    QStringList desiredLabels;
    desiredLabels.reserve(src->columnCount());
    for (int i = 0; i < src->columnCount(); ++i) {
        const QString colName = src->headerData(i, Qt::Horizontal, Qt::UserRole).toString();
        desiredLabels << (nameCounts.value(colName) > 1
            ? quesail::trText(QStringLiteral("%1 · 第 %2 列")).arg(colName).arg(i + 1)
            : colName);
    }

    const QString filterColDefault = quesail::trText(QStringLiteral("筛选字段"));
    const QString sortColDefault = quesail::trText(QStringLiteral("默认顺序"));
    bool needRebuildCols = (page->filterColumn->count() != src->columnCount() + 1) ||
                           (page->sortColumn->count() != src->columnCount() + 1) ||
                           (page->filterColumn->count() > 0 && page->filterColumn->itemText(0) != filterColDefault) ||
                           (page->sortColumn->count() > 0 && page->sortColumn->itemText(0) != sortColDefault);
    if (!needRebuildCols) {
        for (int i = 0; i < desiredLabels.size(); ++i) {
            if (page->filterColumn->itemText(i + 1) != desiredLabels.at(i)) {
                needRebuildCols = true;
                break;
            }
        }
    }
    if (needRebuildCols) {
        page->filterColumn->clear();
        page->filterColumn->addItem(filterColDefault, -1);
        page->sortColumn->clear();
        page->sortColumn->addItem(sortColDefault, -1);
        for (int i = 0; i < desiredLabels.size(); ++i) {
            page->filterColumn->addItem(desiredLabels.at(i), i);
            page->sortColumn->addItem(desiredLabels.at(i), i);
        }
    }

    if (const auto single = src->filter()) {
        page->filterColumn->setCurrentIndex(qMax(0, page->filterColumn->findData(single->column)));
        page->filterOp->setCurrentIndex(qMax(0, page->filterOp->findData(int(toDataFilterOp(single->op)))));
        page->filterValue->setText(single->text);
    } else if (!multiOrWhere && src->filters().isEmpty()) {
        if (prevFilterCol >= 0 && prevFilterCol < src->columnCount())
            page->filterColumn->setCurrentIndex(qMax(0, page->filterColumn->findData(prevFilterCol)));
        else
            page->filterColumn->setCurrentIndex(0);
    }

    if (src->sortColumns().size() == 1) {
        page->sortColumn->setCurrentIndex(qMax(0, page->sortColumn->findData(src->sortColumns().first().column)));
        page->sortDirection->setCurrentIndex(src->sortColumns().first().order == Qt::DescendingOrder ? 1 : 0);
    } else if (src->sortColumns().isEmpty()) {
        if (prevSortCol >= 0 && prevSortCol < src->columnCount())
            page->sortColumn->setCurrentIndex(qMax(0, page->sortColumn->findData(prevSortCol)));
        else {
            page->sortColumn->setCurrentIndex(0);
            page->sortDirection->setCurrentIndex(0);
        }
    }

    const auto selectedOp = static_cast<quesail::DataFilter>(page->filterOp->currentData().toInt());
    const bool needsValue = selectedOp != quesail::DataFilter::IsNull &&
                            selectedOp != quesail::DataFilter::IsNotNull;
    page->filterColumn->setEnabled(interactive && !multiOrWhere);
    page->filterOp->setEnabled(interactive && !multiOrWhere);
    page->filterValue->setEnabled(interactive && !multiOrWhere && needsValue);
    page->filterHistoryBtn->setEnabled(interactive);
    page->filterApplyBtn->setEnabled(interactive && (!multiOrWhere || !multiSort));
    page->filterClearBtn->setEnabled(interactive && src->hasFilter());
    page->sortColumn->setEnabled(interactive && !multiSort);
    page->sortDirection->setEnabled(interactive && !multiSort && page->sortColumn->currentData().toInt() >= 0);
    page->advancedCriteriaBtn->setEnabled(interactive);
    if (blockedByEdits) {
        page->filterBar->setToolTip(quesail::trText(QStringLiteral("有未提交修改，请先提交或放弃修改后再筛选或排序")));
    } else {
        page->filterBar->setToolTip(QString{});
    }
    page->advancedCriteriaBtn->setToolTip((multiOrWhere || multiSort)
        ? quesail::trText(QStringLiteral("已应用多条件筛选或排序，点击查看或修改"))
        : quesail::trText(QStringLiteral("设置多条件筛选（AND / OR）、自定义 WHERE 或多列排序")));
}

void QueryPane::applyInlineResultFilter(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->initialized || !page->grid || !page->model || executing || previewing_ ||
        pageHasResultEdits(page) || pageCommittingResultEdits(page))
        return;
    auto* src = page->model;
    auto* grid = page->grid;

    const int filterCol = page->filterColumn->currentData().toInt();
    const auto dfOp = static_cast<quesail::DataFilter>(page->filterOp->currentData().toInt());
    const QString filterText = page->filterValue->text();
    const int sortCol = page->sortColumn->currentData().toInt();
    const Qt::SortOrder sortOrder = page->sortDirection->currentIndex() == 1
        ? Qt::DescendingOrder : Qt::AscendingOrder;

    std::optional<ResultModel::Filter> nextFilter;
    if (filterCol >= 0 && filterCol < src->columnCount()) {
        if (const auto mapped = toResultFilterOp(dfOp)) {
            const bool needsText = *mapped != ResultModel::FilterOperator::IsNull &&
                                   *mapped != ResultModel::FilterOperator::IsNotNull;
            nextFilter = ResultModel::Filter{filterCol, *mapped, needsText ? filterText : QString{}};
            const QString colName = src->headerData(filterCol, Qt::Horizontal, Qt::UserRole).toString();
            if (!colName.isEmpty()) {
                DataPane::recordFilterHistory(resultFilterHistoryKey(grid),
                                              {colName, dfOp, needsText ? filterText : QString{}});
            }
        }
    }

    const bool canReopen = page->editor && page->dataSource && page->dataSource->editableSnapshot;
    const auto target = canReopen ? page->dataSource : std::nullopt;
    if (page->editor)
        closeCleanResultEditor(page);

    if (src->whereFilter().isEmpty() && src->filters().size() <= 1)
        src->setFilter(nextFilter);
    if (src->sortColumns().size() <= 1)
        src->setSortColumn(sortCol, sortOrder, false);

    if (target && !page->editor)
        emit autoEditResultRequested(*target, page);
    updateResultColumnActions();
}

void QueryPane::applyInlineResultSort(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->initialized || !page->model || executing || previewing_ ||
        pageHasResultEdits(page) || pageCommittingResultEdits(page))
        return;
    const int sortCol = page->sortColumn->currentData().toInt();
    const Qt::SortOrder sortOrder = page->sortDirection->currentIndex() == 1
        ? Qt::DescendingOrder : Qt::AscendingOrder;

    const bool canReopen = page->editor && page->dataSource && page->dataSource->editableSnapshot;
    const auto target = canReopen ? page->dataSource : std::nullopt;
    if (page->editor)
        closeCleanResultEditor(page);

    page->model->setSortColumn(sortCol, sortOrder, false);

    if (target && !page->editor)
        emit autoEditResultRequested(*target, page);
    updateResultColumnActions();
}

void QueryPane::clearInlineResultFilter(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->initialized)
        return;
    if (page->filterColumn && page->filterOp && page->filterValue) {
        const QSignalBlocker bCol(page->filterColumn), bOp(page->filterOp), bVal(page->filterValue);
        page->filterColumn->setCurrentIndex(0);
        page->filterOp->setCurrentIndex(0);
        page->filterValue->clear();
    }
    if (!page->model || executing || previewing_ || pageHasResultEdits(page) || pageCommittingResultEdits(page))
        return;
    const bool canReopen = page->editor && page->dataSource && page->dataSource->editableSnapshot;
    const auto target = canReopen ? page->dataSource : std::nullopt;
    if (page->editor)
        closeCleanResultEditor(page);

    page->model->setFilters({});

    if (target && !page->editor)
        emit autoEditResultRequested(*target, page);
    updateResultColumnActions();
}

void QueryPane::applyResultQuickFilter(QTableView* grid, std::optional<ResultModel::Filter> filter) {
    auto* page = pageForGrid(grid);
    auto* src = editableSourceModel(grid);
    if (!grid || !src || executing || previewing_ ||
        (page ? (pageHasResultEdits(page) || pageCommittingResultEdits(page)) : (hasResultEdits() || committingResultEdits())))
        return;
    if (filter && filter->column >= 0 && filter->column < src->columnCount()) {
        const auto dfOp = toDataFilterOp(filter->op);
        const QString colName = src->headerData(filter->column, Qt::Horizontal, Qt::UserRole).toString();
        if (!colName.isEmpty() && dfOp != quesail::DataFilter::None)
            DataPane::recordFilterHistory(resultFilterHistoryKey(grid), {colName, dfOp, filter->text});
    }
    const bool canReopen = page && page->editor && page->dataSource && page->dataSource->editableSnapshot;
    const auto target = canReopen ? page->dataSource : std::nullopt;
    if (page && page->editor)
        closeCleanResultEditor(page);
    src->setFilter(filter);
    if (target && page && !page->editor)
        emit autoEditResultRequested(*target, page);
    updateResultColumnActions();
}

void QueryPane::linkResultColumnToFilterBar(QTableView* grid, int column, const QVariant& initialValue) {
    auto* page = pageForGrid(grid);
    auto* src = editableSourceModel(grid);
    if (!page || !page->initialized || !grid || !src || column < 0 || column >= src->columnCount() ||
        !page->filterBar || !page->filterColumn || !page->filterOp || !page->filterValue)
        return;
    syncResultFilterBar(page);
    const auto preferred = DataPane::defaultFilterOperator();
    {
        const QSignalBlocker bCol(page->filterColumn), bOp(page->filterOp);
        if (const int colIdx = page->filterColumn->findData(column); colIdx >= 0)
            page->filterColumn->setCurrentIndex(colIdx);
        if (const int opIdx = page->filterOp->findData(int(preferred)); opIdx >= 0)
            page->filterOp->setCurrentIndex(opIdx);
    }
    const bool needsVal = preferred != quesail::DataFilter::None &&
                          preferred != quesail::DataFilter::IsNull &&
                          preferred != quesail::DataFilter::IsNotNull;
    if (initialValue.isValid() && !initialValue.isNull() && needsVal)
        page->filterValue->setText(initialValue.toString());
    else
        page->filterValue->clear();
    page->filterBar->show();
    page->filterValue->setEnabled(!pageHasResultEdits(page) && !pageCommittingResultEdits(page) && needsVal);
    if (page->filterValue->isEnabled()) {
        page->filterValue->setFocus();
        page->filterValue->selectAll();
    } else {
        page->filterOp->setFocus();
    }
}

void QueryPane::invalidatePageResultEditing(QueryResultPage *page, const QString &notice) {
    if (!page)
        return;
    ++page->refreshGeneration;
    page->refreshingAfterCommit = false;
    page->dataSource.reset();
    page->pendingDataSource.reset();
    if (!notice.isEmpty())
        page->noticeText = notice;
    if (page->editor) {
        if (!pageHasResultEdits(page) && !pageCommittingResultEdits(page))
            closeCleanResultEditor(page);
        else
            page->editor->invalidate();
    }
    updatePageColumnActions(page);
}

void QueryPane::invalidateSiblingEditorsForTable(QueryResultPage *committedPage, const quesail::QueryDataSource &source) {
    const auto sameTable = [&source](const std::optional<quesail::QueryDataSource> &candidate) {
        if (!candidate || source.object.isEmpty())
            return false;
        return candidate->database.compare(source.database, Qt::CaseInsensitive) == 0 &&
            candidate->schema.compare(source.schema, Qt::CaseInsensitive) == 0 &&
            candidate->object.compare(source.object, Qt::CaseInsensitive) == 0;
    };
    const QString staleNotice = quesail::trText(
        QStringLiteral("该表的另一结果集已提交修改，当前页快照已过期，请重新运行查询。"));
    for (auto *other : resultPages()) {
        if (other == committedPage)
            continue;
        if (sameTable(other->dataSource) || sameTable(other->pendingDataSource))
            invalidatePageResultEditing(other, staleNotice);
    }
}

void QueryPane::invalidateResultEditing() {
    recordResultProfile_.clear();
    for (auto *page : resultPages())
        invalidatePageResultEditing(page);
    updateResultColumnActions();
    emit statusRequested("请重新运行查询，读取最新结果");
}

void QueryPane::replacePageResultModel(QueryResultPage *page, QAbstractItemModel* replacement) {
    if (!page || !page->grid || !replacement)
        return;
    const auto header = page->grid->horizontalHeader()->saveState();
    const int row = page->grid->currentIndex().row(), column = page->grid->currentIndex().column();
    auto* vertical = page->grid->verticalScrollBar();
    auto* horizontal = page->grid->horizontalScrollBar();
    const int top = vertical->value(), left = horizontal->value();
    auto* oldSelection = page->grid->selectionModel();
    page->grid->setModel(replacement);
    if (oldSelection && oldSelection->parent() == page->grid) oldSelection->deleteLater();
    page->grid->horizontalHeader()->restoreState(header);
    quesail::ui::ensureGridHeaderColumnWidths(page->grid, maxGridColumnWidth_);
    if (row >= 0 && column >= 0) page->grid->setCurrentIndex(replacement->index(row, column));
    hookGridSelection(page->grid);
    syncTransposedGrid(page);
    vertical->setValue(top);
    horizontal->setValue(left);
}

void QueryPane::closeCleanResultEditor(QueryResultPage *page) {
    if (!page || !page->editor || pageHasResultEdits(page) || pageCommittingResultEdits(page))
        return;
    page->editor->finishCellEditing();
    auto* closing = std::exchange(page->editor, nullptr);
    closing->disconnect(this);
    closing->disconnect(page);
    closing->setObjectName({});
    closing->hide();
    page->grid->setItemDelegate(page->readDelegate);
    page->grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    page->grid->setEnabled(true);
    replacePageResultModel(page, page->model);
    closing->deleteLater();
    updateWorkspaceActivity(activity_);
    emit resultEditActivityChanged();
}

void QueryPane::closeCleanResultEditor() {
    for (auto *page : resultPages()) {
        ++page->refreshGeneration;
        page->refreshingAfterCommit = false;
        closeCleanResultEditor(page);
    }
}

void QueryPane::editResultRows(quesail::QueryService& service, const quesail::ConnectionProfile& profile,
                               const quesail::EditableQuerySnapshot& snapshot,
                               std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
                               bool focusGrid, QWidget *targetPage) {
    auto *page = targetPage ? qobject_cast<QueryResultPage *>(targetPage) : activeResultPage();
    if (!page)
        page = primaryPage_;
    const bool cachedAutocommit = transactionState == quesail::TransactionState::Unavailable;
    if (!page || !page->initialized || resultTabs->currentWidget() != page || page->editor ||
        !canRun(activity_.exclusiveOperation) ||
        (transactionState != quesail::TransactionState::Idle && !cachedAutocommit) ||
        sessionContextChanged || property("bindingQueryParameters").toBool() ||
        !page->dataSource || page->dataSource->editableSnapshot.get() != &snapshot)
        return;
    page->readDelegate = page->grid->itemDelegate();
    page->noticeText.clear();
    page->editor = new CachedQueryRowsEditor(*page->grid, *page->model, service, profile, snapshot, std::move(resolveProfile));
    if (page->editHost && page->editHost->layout())
        page->editHost->layout()->addWidget(page->editor);
    else if (page->layout())
        page->layout()->addWidget(page->editor);
    replacePageResultModel(page, page->editor->model());
    if (page->grid->horizontalHeader()) {
        const auto& order = page->model->sortColumns();
        page->grid->horizontalHeader()->setSortIndicatorShown(!order.isEmpty());
        if (!order.isEmpty())
            page->grid->horizontalHeader()->setSortIndicator(order.first().column, order.first().order);
    }
    page->editor->attach();
    connect(page->editor, &CachedQueryRowsEditor::statusTextChanged, page, [this, page](const QString&) {
        updateResultFooter(page);
    });
    connect(page->editor, &CachedQueryRowsEditor::activityChanged, this, &QueryPane::resultEditActivityChanged);
    connect(page->editor->model(), &DataGridModel::pendingChanged, page, [this] {
        updateWorkspaceActivity(activity_);
        updateResultColumnActions();
        emit resultEditActivityChanged();
    });
    connect(page->editor->model(), &DataGridModel::typeColorCodingChanged, page, [page](bool enabled) {
        if (page->model)
            page->model->setTypeColorCodingEnabled(enabled);
    });
    connect(page->editor->model(), &QAbstractItemModel::dataChanged, page, [this, page] {
        if (page->inspectorDrawer && page->inspectorDrawer->isVisible() && resultTabs->currentWidget() == page)
            updateSelectionInspector(page->grid);
        if (page->locateSearchBtn && page->locateSearchBtn->isChecked())
            updateResultSearchHighlight(page);
    });
    connect(page->editor, &CachedQueryRowsEditor::committed, page, [this, page](const quesail::DataCommitResult& result) {
        if (!page->editor)
            return;
        if (!page->unmaskedResult.columns.isEmpty())
            page->editor->applyCommittedTo(page->unmaskedResult);
        auto updated = page->model->result();
        page->editor->applyCommittedTo(updated);
        const int pageBefore = page->model->pageIndex();
        page->model->setResultPreservingView(std::move(updated));
        const int pageAfter = page->model->pageIndex();
        if (page->dataSource)
            invalidateSiblingEditorsForTable(page, *page->dataSource);
        if (page->isPrimary && page->summaryLabel) {
            page->summaryLabel->setWordWrap(false);
            page->summaryLabel->setText(
                quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3")).arg(result.inserted).arg(result.updated).arg(result.deleted));
        }
        updateResultFooter(page);
        if (pageBefore != pageAfter && page->dataSource && page->dataSource->editableSnapshot) {
            const QString msg = quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3。可继续编辑。"))
                .arg(result.inserted).arg(result.updated).arg(result.deleted);
            QTimer::singleShot(0, page, [this, page, msg] {
                if (!page || !page->dataSource || !page->dataSource->editableSnapshot ||
                    pageHasResultEdits(page) || page->refreshingAfterCommit)
                    return;
                closeCleanResultEditor(page);
                if (!(page->piiMaskBtn && page->piiMaskBtn->isChecked() && piiMaskConfig_.enabled))
                    emit autoEditResultRequested(*page->dataSource, page);
                if (page->editor)
                    page->editor->setCommittedStatus(msg);
                else
                    page->noticeText = msg;
                updateResultFooter(page);
            });
        }
    });
    connect(page->editor, &CachedQueryRowsEditor::refreshAfterCommitRequested, page, [this, page](const quesail::DataCommitResult& result) {
        if (!page->editor)
            return;
        if (page->dataSource && !page->dataSource->sourceSql.trimmed().isEmpty()) {
            page->refreshingAfterCommit = true;
            ++page->refreshGeneration;
            page->editor->setRefreshing(
                true,
                quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3，正在刷新最新数据…"))
                    .arg(result.inserted).arg(result.updated).arg(result.deleted));
            updateResultFooter(page);
            emit refreshResultPageRequested(page, page->dataSource->sourceSql, result);
            return;
        }
        const QString fallback = quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3。重新运行查询可查看最新结果。"))
            .arg(result.inserted).arg(result.updated).arg(result.deleted);
        closeCleanResultEditor(page);
        invalidatePageResultEditing(page, fallback);
        if (page->isPrimary && page->summaryLabel) {
            page->summaryLabel->setWordWrap(true);
            page->summaryLabel->setText(fallback);
        }
        emit statusRequested(fallback);
    });
    connect(page->editor, &CachedQueryRowsEditor::refreshRequested, page, [this] {
        if (!hasResultEdits() && !committingResultEdits() && canRun(activity_.exclusiveOperation))
            emit runRequested();
    });
    connect(page->editor, &CachedQueryRowsEditor::openSourceTableRequested, page, [this, page] {
        if (!page->dataSource || pageCommittingResultEdits(page))
            return;
        if (pageHasResultEdits(page)) {
            const auto answer = quesail::ui::MessageDialog::question(
                window(), QStringLiteral("打开表数据页"),
                QStringLiteral("当前结果中有尚未提交的修改，在独立数据页打开不会携带未提交草稿。是否仍要打开？"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (answer != QMessageBox::Yes)
                return;
        }
        emit openSourceDataPaneRequested(*page->dataSource);
    });
    connect(page->editor, &CachedQueryRowsEditor::closed, page, [this, page](const QString& status, bool stale) {
        auto* closing = std::exchange(page->editor, nullptr);
        closing->setObjectName({});
        closing->hide();
        page->grid->setItemDelegate(page->readDelegate);
        page->grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
        page->grid->setEnabled(true);
        replacePageResultModel(page, page->model);
        closing->deleteLater();
        if (stale) {
            if (page->dataSource)
                invalidateSiblingEditorsForTable(page, *page->dataSource);
            invalidatePageResultEditing(page, status);
            if (page->summaryLabel) {
                page->summaryLabel->setWordWrap(true);
                page->summaryLabel->setText(status);
            }
            emit statusRequested(status);
        }
        updateWorkspaceActivity(activity_);
        updateResultColumnActions();
        emit resultEditActivityChanged();
    });
    if (focusGrid) page->grid->setFocus();
    updateWorkspaceActivity(activity_);
    updateResultColumnActions();
    emit resultEditActivityChanged();
}

quint64 QueryPane::resultPageGeneration(const QWidget *targetPage) const {
    const auto *page = qobject_cast<const QueryResultPage *>(targetPage);
    return page ? page->refreshGeneration : 0;
}

void QueryPane::finishResultPageRefresh(QWidget *targetPage,
                                        std::optional<quesail::QueryResult> refreshedResult,
                                        std::optional<quesail::QueryDataSource> refreshedSource,
                                        const quesail::DataCommitResult &commitResult,
                                        const QString &error) {
    auto *page = qobject_cast<QueryResultPage *>(targetPage);
    if (!page || !page->initialized || !page->refreshingAfterCommit)
        return;
    page->refreshingAfterCommit = false;
    if (page->editor) {
        page->editor->setRefreshing(false);
        closeCleanResultEditor(page);
    }
    const bool ok = error.isEmpty() && refreshedResult && refreshedResult->error.isEmpty() &&
        !refreshedResult->cancelled && !refreshedResult->columns.isEmpty() &&
        refreshedSource && refreshedSource->editableSnapshot;
    if (ok) {
        page->unmaskedResult = *refreshedResult;
        const bool masked = page->piiMaskBtn && page->piiMaskBtn->isChecked() && piiMaskConfig_.enabled &&
            kind == quesail::WorkspaceTabKind::Query;
        const auto displayResult = masked
            ? quesail::maskQueryResult(page->unmaskedResult, piiMaskConfig_)
            : page->unmaskedResult;
        page->model->setResultPreservingView(displayResult);
        page->dataSource = refreshedSource;
        const QString status = quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3，已刷新最新数据，可继续编辑。"))
            .arg(commitResult.inserted).arg(commitResult.updated).arg(commitResult.deleted);
        updatePageColumnActions(page);
        if (!masked)
            emit autoEditResultRequested(*page->dataSource, page);
        if (page->editor)
            page->editor->setCommittedStatus(status);
        else
            page->noticeText = status;
        if (page->isPrimary && page->summaryLabel) {
            page->summaryLabel->setWordWrap(false);
            page->summaryLabel->setText(status);
        }
        updateResultFooter(page);
        emit statusRequested(status);
    } else {
        const QString fallback = quesail::trText(QString("已提交：新增 %1、修改 %2、删除 %3。重新运行查询可查看最新结果。"))
            .arg(commitResult.inserted).arg(commitResult.updated).arg(commitResult.deleted);
        invalidatePageResultEditing(page, fallback);
        if (page->isPrimary && page->summaryLabel) {
            page->summaryLabel->setWordWrap(true);
            page->summaryLabel->setText(fallback);
        }
        updateResultFooter(page);
        emit statusRequested(fallback);
    }
}

void QueryPane::setMinimalIdentifierQuoting(bool minimal) {
    minimalQuoting_ = minimal;
    setProperty("quesailMinimalQuoting", minimal);
    for (auto *page : resultPages()) {
        if (page->grid)
            page->grid->setProperty("quesailMinimalQuoting", minimal);
    }
    for (auto *tv : findChildren<QTableView *>()) {
        if (auto *grid = dynamic_cast<quesail::ui::ObjectGrid *>(tv))
            grid->setProperty("quesailMinimalQuoting", minimal);
    }
}

void QueryPane::prepareResultGrid(QueryResultPage *page) {
    if (!page || !page->grid || !page->model)
        return;
    auto* grid = page->grid;
    auto* source = page->model;
    grid->setProperty("quesailMinimalQuoting", minimalQuoting_);
    source->setShowColumnComments(showColumnComments_);
    source->setTypeColorCodingEnabled(typeColorCoding_);
    quesail::ui::configureResultGrid(grid, [this, page, source, grid](QMenu& menu, const QModelIndex& index) {
        if (page->editor) {
            using Icon = quesail::ui::QuickActionIcon;
            if (index.isValid()) {
                const bool editClean = !pageHasResultEdits(page) && !pageCommittingResultEdits(page);
                const int col = index.column();
                const auto* dm = page->editor->model();
                const QVariant val = dm->data(index, Qt::UserRole);
                const bool isNullVal = !val.isValid() || val.isNull();
                const QString valText = val.userType() == QMetaType::QByteArray
                    ? QString::fromLatin1(val.toByteArray().toHex()) : val.toString();
                menu.addSeparator();
                auto* freqAct = quesail::ui::addIconAction(menu, Icon::Bi, "列值分布与排序", grid, [this, grid, col, editClean] {
                    quesail::ui::showColumnValueFrequencyDialog(grid, col, editClean
                        ? std::function<void(const QString&, bool)>([this, grid, col](const QString& value, bool isNull) {
                              applyResultQuickFilter(grid, ResultModel::Filter{
                                  col,
                                  isNull ? ResultModel::FilterOperator::IsNull : ResultModel::FilterOperator::Equals,
                                  isNull ? QString{} : value});
                          })
                        : std::function<void(const QString&, bool)>{});
                });
                freqAct->setObjectName(QStringLiteral("gridColumnValueFrequency"));
                auto* filterMenu = quesail::ui::addIconMenu(menu, Icon::Filter, "按当前值筛选结果");
                filterMenu->setEnabled(editClean);
                if (editClean) {
                    quesail::ui::addIconAction(*filterMenu, Icon::Filter, "筛选此列", grid, [this, grid, col] {
                        linkResultColumnToFilterBar(grid, col);
                    });
                    if (!isNullVal) {
                        quesail::ui::addIconAction(*filterMenu, Icon::Edit, "在筛选栏编辑当前值", grid, [this, grid, col, valText] {
                            linkResultColumnToFilterBar(grid, col, valText);
                        });
                    }
                    filterMenu->addSeparator();
                    if (!isNullVal) {
                        quesail::ui::addIconAction(*filterMenu, Icon::Filter, "等于当前值", grid, [this, grid, col, valText] {
                            applyResultQuickFilter(grid, ResultModel::Filter{col, ResultModel::FilterOperator::Equals, valText});
                        });
                        quesail::ui::addIconAction(*filterMenu, Icon::Filter, "不等于当前值", grid, [this, grid, col, valText] {
                            applyResultQuickFilter(grid, ResultModel::Filter{col, ResultModel::FilterOperator::NotEquals, valText});
                        });
                        if (!valText.isEmpty()) {
                            quesail::ui::addIconAction(*filterMenu, Icon::Filter, "包含当前值", grid, [this, grid, col, valText] {
                                applyResultQuickFilter(grid, ResultModel::Filter{col, ResultModel::FilterOperator::Contains, valText});
                            });
                        }
                    }
                    quesail::ui::addIconAction(*filterMenu, Icon::Filter, "为 NULL", grid, [this, grid, col] {
                        applyResultQuickFilter(grid, ResultModel::Filter{col, ResultModel::FilterOperator::IsNull, {}});
                    });
                    quesail::ui::addIconAction(*filterMenu, Icon::Filter, "非 NULL", grid, [this, grid, col] {
                        applyResultQuickFilter(grid, ResultModel::Filter{col, ResultModel::FilterOperator::IsNotNull, {}});
                    });
                    filterMenu->addSeparator();
                    auto* clearAct = quesail::ui::addIconAction(*filterMenu, Icon::Undo, "清除结果筛选", grid, [this, grid] {
                        applyResultQuickFilter(grid, std::nullopt);
                    });
                    clearAct->setEnabled(source && source->hasFilter());
                }
            }
            page->editor->appendCellActions(menu, index);
            return;
        }
        if (dynamic_cast<ResultModel*>(grid->model()) && index.isValid()) {
            using Icon = quesail::ui::QuickActionIcon;
            menu.addSeparator();
            const int col = index.column();
            const QVariant val = source->data(index, Qt::UserRole);
            const bool isNullVal = !val.isValid() || val.isNull();
            const QString valText = val.userType() == QMetaType::QByteArray
                ? QString::fromLatin1(val.toByteArray().toHex()) : val.toString();
            quesail::ui::addIconAction(menu, Icon::Filter, "筛选此列", grid, [this, grid, col] {
                linkResultColumnToFilterBar(grid, col);
            });
            if (!isNullVal) {
                quesail::ui::addIconAction(menu, Icon::Edit, "在筛选栏编辑当前值", grid, [this, grid, col, valText] {
                    linkResultColumnToFilterBar(grid, col, valText);
                });
            }
        }
        if (page->isPinned) {
            menu.addSeparator();
            quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Close, "关闭固定结果", grid, [this, page] {
                pinnedResultTabs_.removeAll(page);
                const int idx = resultTabs->indexOf(page);
                if (idx >= 0) resultTabs->removeTab(idx);
                page->deleteLater();
            });
        }
        using namespace quesail;
        using Icon = ui::QuickActionIcon;
        const auto records=source->result().cachedRecordKind;
        const auto& vectorScope=source->result().vectorRecordScope;
        if (!vectorScope.isEmpty()) {
            if (!index.isValid() || recordResultProfile_!=profileId || recordResultProfile_.isEmpty() ||
                executing || previewing_ || sessionContextChanged) return;
            const bool chroma=resultExportDriver==DatabaseKind::ChromaDb;
            const bool weaviate=resultExportDriver==DatabaseKind::Weaviate;
            const bool qdrant=resultExportDriver==DatabaseKind::Qdrant;
            const bool milvus=resultExportDriver==DatabaseKind::Milvus;
            if (!chroma && !weaviate && !qdrant && !milvus) return;
            const auto idColumn=source->result().columns.indexOf(vectorScope.value("idColumn","id").toString());
            if (!milvus && idColumn<0) return;
            CatalogNode node;
            node.kind=chroma?"chromaRecord":weaviate?"weaviateRecord":qdrant?"qdrantRecord":"milvusRecord";
            node.schema=vectorScope.value(milvus?"partition":"tenant").toString();
            node.database=vectorScope.value("database").toString();
            node.object=vectorScope.value(chroma?"collectionId":"collection").toString();
            if (!milvus) node.key=source->index(index.row(),idColumn).data(Qt::UserRole).toString();
            if (weaviate) node.key=node.key.toLower();
            if ((!milvus && node.key.isEmpty()) || node.object.isEmpty() ||
                (chroma && (node.schema.isEmpty() || node.database.isEmpty()))) return;
            if (milvus) {
                QVariantMap cells;
                const auto& columns=source->result().columns;
                for (qsizetype i=0;i<columns.size();++i) {
                    const auto cell=source->index(index.row(),i).data(Qt::UserRole);
                    if (cell.isValid() && !cell.isNull()) cells.insert(columns.at(i),cell);
                }
                node.tableProperties["resultCells"]=cells;
            }
            if (qdrant) {
                const auto shardColumn=source->result().columns.indexOf("shard_key");
                if (shardColumn>=0) {
                    const auto key=source->index(index.row(),shardColumn).data(Qt::UserRole);
                    if (key.isValid() && !key.isNull()) node.tableProperties["shardKey"]=key;
                }
            }
            if (!menu.isEmpty()) menu.addSeparator();
            if (qdrant) {
                ui::addIconAction(menu,Icon::Edit,"编辑 Payload",grid,[this,node] {
                    emit editResultRecordRequested(node,"payload");
                });
                ui::addIconAction(menu,Icon::Edit,"编辑向量",grid,[this,node] {
                    emit editResultRecordRequested(node,"vector");
                });
            } else ui::addIconAction(menu,Icon::Edit,"编辑此记录",grid,[this,node] {
                emit editResultRecordRequested(node,"update");
            });
            ui::addIconAction(menu,Icon::Remove,"删除此记录",grid,[this,node] {
                emit editResultRecordRequested(node,"delete");
            });
            return;
        }
        if (records==CachedRecordKind::NacosHistory) {
            if (!index.isValid() || executing || previewing_) return;
            const auto value=[&](int column) { return source->index(index.row(),column).data(Qt::UserRole).toString(); };
            CatalogNode node;
            node.kind="nacosConfig";
            node.database=value(7);
            node.schema=value(6);
            node.name=node.object=value(5);
            ui::addIconAction(menu,Icon::Document,"查看此历史版本",grid,[this,node,version=value(0)] {
                emit openNacosHistoryVersionRequested(node,version);
            });
            return;
        }
        const bool legacy=records==CachedRecordKind::EtcdV2Key;
        if (recordResultProfile_.isEmpty() || recordResultProfile_!=profileId || executing || previewing_ ||
            (records!=CachedRecordKind::EtcdKey && !legacy && records!=CachedRecordKind::ZooKeeperNode &&
             records!=CachedRecordKind::ConsulKey && records!=CachedRecordKind::NacosConfig)) return;
        if (!menu.isEmpty()) menu.addSeparator();
        const auto add=[&](Icon icon,const QString& label,const QString& operation,const CatalogNode& node) {
            ui::addIconAction(menu,icon,label,grid,[this,operation,node] {
                emit editResultRecordRequested(node,operation);
            });
        };
        if (records==CachedRecordKind::ZooKeeperNode) {
            if (!index.isValid()) return;
            CatalogNode node;
            node.kind="zooNode";
            node.name=node.object=source->index(index.row(),0).data(Qt::UserRole).toString();
            node.tableProperties["zooDataVersion"]=source->index(index.row(),2).data(Qt::UserRole);
            node.tableProperties["zooChildCount"]=source->index(index.row(),3).data(Qt::UserRole);
            node.tableProperties["zooData"]=source->index(index.row(),1).data(Qt::UserRole);
            node.tableProperties["zooCreationZxid"]=source->index(index.row(),4).data(Qt::UserRole);
            if (node.object.isEmpty()) return;
            add(Icon::Add,"新建子节点","create",node);
            add(Icon::Edit,"编辑节点数据","set",node);
            if (node.object!="/" && !node.tableProperties.value("zooChildCount").toInt())
                add(Icon::Remove,"删除空节点","delete",node);
            return;
        }
        if (records==CachedRecordKind::NacosConfig) {
            CatalogNode node;
            node.kind="nacosConfig";
            if (index.isValid()) {
                node.name=node.object=source->index(index.row(),0).data(Qt::UserRole).toString();
                node.schema=source->index(index.row(),1).data(Qt::UserRole).toString();
                node.database=source->index(index.row(),2).data(Qt::UserRole).toString();
            }
            add(Icon::Add,"新增配置","createConfig",node);
            if (!node.object.isEmpty() && !node.database.isEmpty() && !node.schema.isEmpty()) {
                add(Icon::Edit,"编辑配置","updateConfig",node);
                add(Icon::Remove,"删除配置","deleteConfig",node);
            }
            return;
        }
        if (records==CachedRecordKind::ConsulKey) {
            CatalogNode node;
            node.kind="consulKeys";
            add(Icon::Add,"新增键","create",node);
            if (!index.isValid()) return;
            node.kind="consulKey";
            node.name=node.object=source->index(index.row(),0).data(Qt::UserRole).toString();
            const auto version=source->index(index.row(),2).data(Qt::UserRole).toString();
            if (node.object.isEmpty() || !version.toULongLong()) return;
            node.tableProperties["configurationRevision"]=version;
            node.tableProperties["configurationValue"]=source->index(index.row(),1).data(Qt::UserRole);
            node.tableProperties["consulFlags"]=source->index(index.row(),4).data(Qt::UserRole);
            add(Icon::Edit,"编辑此键","update",node);
            add(Icon::Remove,"删除此键","delete",node);
            return;
        }
        CatalogNode folder;
        folder.kind="etcdKeys";
        add(Icon::Add,"新增键","create",folder);
        if (legacy) add(Icon::NewFolder,"新增目录","createDirectory",folder);
        if (!index.isValid()) return;
        const auto key=source->index(index.row(),0).data(Qt::UserRole).toByteArray();
        const auto revision=source->index(index.row(),legacy ? 3 : 2).data(Qt::UserRole).toString();
        const bool directory=legacy && source->index(index.row(),2).data(Qt::UserRole).toBool();
        if (key.isEmpty() || (!directory && revision.toULongLong()<1)) return;
        auto node=folder;
        node.kind=directory ? "etcdDirectory" : "etcdKey";
        node.expandable=false;
        node.name=etcdKeyLabel(key);
        const auto selector=etcdKeySelector(key);
        node.object=selector.value("key").toString();
        node.key=selector.value("key_b64").toString();
        if (directory) {
            node.schema=node.object;
            add(Icon::Add,"在此目录新增键","create",node);
            add(Icon::NewFolder,"在此目录新增子目录","createDirectory",node);
            if (node.object!="/") add(Icon::Remove,"删除空目录","deleteDirectory",node);
            return;
        }
        node.tableProperties["configurationRevision"]=revision;
        node.tableProperties["configurationValue"]=source->index(index.row(),1).data(Qt::UserRole);
        if (legacy) {
            const auto ttl=source->index(index.row(),6).data(Qt::UserRole).toLongLong();
            if (ttl>0) node.tableProperties["etcdTtl"]=ttl;
        }
        add(Icon::Edit,"编辑此键","update",node);
        add(Icon::Remove,"删除此键","delete",node);
    });
    auto* header = grid->horizontalHeader();
    header->setSectionsClickable(true);
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(source, &QAbstractItemModel::modelReset, this, [this, header, source] {
        const auto& order = source->sortColumns();
        header->setSortIndicatorShown(!order.isEmpty());
        if (!order.isEmpty()) header->setSortIndicator(order.front().column, order.front().order);
        updateResultColumnActions();
    });
    connect(header, &QHeaderView::sectionClicked, this, [this, page, grid, header, source](int column) {
        if (executing || previewing_) return;
        if (page->editor && (pageHasResultEdits(page) || pageCommittingResultEdits(page))) {
            const auto& order = source->sortColumns();
            header->setSortIndicatorShown(!order.isEmpty());
            if (!order.isEmpty())
                header->setSortIndicator(order.front().column, order.front().order);
            return;
        }
        const auto& order = source->sortColumns();
        const auto descending = !order.isEmpty() && order.front().column == column &&
            order.front().order == Qt::AscendingOrder;
        const auto nextOrder = descending ? Qt::DescendingOrder : Qt::AscendingOrder;
        if (page->editor) {
            const auto target = page->dataSource;
            closeCleanResultEditor(page);
            source->setSortColumn(column, nextOrder);
            if (target && target->editableSnapshot && !page->editor)
                emit autoEditResultRequested(*target, page);
            updateResultColumnActions();
            return;
        }
        source->setSortColumn(column, nextOrder);
    });
    connect(header, &QHeaderView::customContextMenuRequested, this, [this, grid, header](const QPoint& position) {
        showResultSortMenu(*grid, header->logicalIndexAt(position), header->mapToGlobal(position));
    });
    grid->setProperty("quesailDialect", int(resultExportDriver));
    hookGridSelection(grid);
}

void QueryPane::showResultSortMenu(QTableView& grid, int column, const QPoint& screenPosition) {
    if (executing || previewing_ || column < 0) return;
    auto* page = pageForGrid(&grid);
    const auto source = QPointer<ResultModel>(editableSourceModel(&grid));
    if (!source || column >= source->columnCount()) return;
    const bool blockedByEdits = page ? (pageHasResultEdits(page) || pageCommittingResultEdits(page)) : (hasResultEdits() || committingResultEdits());
    using Icon = quesail::ui::QuickActionIcon;
    quesail::ui::ContextMenu menu(&grid);
    const auto name = source->headerData(column, Qt::Horizontal, Qt::UserRole).toString();
    menu.addSection(quesail::trText(QString("第 %1 列  %2")).arg(column + 1).arg(name));
    if (blockedByEdits) {
        auto* notice = menu.addAction(QStringLiteral("请先提交或放弃未保存修改后再排序"));
        notice->setEnabled(false);
        menu.execAt(screenPosition, &grid);
        return;
    }
    const auto applySort = [this, page, &grid, source](int col, Qt::SortOrder direction, bool append) {
        if (!source || executing || previewing_)
            return;
        if (page ? (pageHasResultEdits(page) || pageCommittingResultEdits(page)) : (hasResultEdits() || committingResultEdits()))
            return;
        const auto target = (page && page->editor && page->dataSource && page->dataSource->editableSnapshot)
            ? page->dataSource : std::nullopt;
        if (page && page->editor)
            closeCleanResultEditor(page);
        source->setSortColumn(col, direction, append);
        if (target && page && !page->editor)
            emit autoEditResultRequested(*target, page);
        updateResultColumnActions();
    };
    const auto sort = [&](const QString& text, Icon icon, Qt::SortOrder direction, bool append) {
        return quesail::ui::addIconAction(menu, icon, text, &grid, [applySort, column, direction, append] {
            applySort(column, direction, append);
        });
    };
    sort("升序", Icon::Up, Qt::AscendingOrder, false)->setObjectName("resultSortAscending");
    sort("降序", Icon::Down, Qt::DescendingOrder, false)->setObjectName("resultSortDescending");
    if (!source->sortColumns().isEmpty()) {
        sort("追加升序", Icon::Up, Qt::AscendingOrder, true);
        sort("追加降序", Icon::Down, Qt::DescendingOrder, true);
        menu.addSeparator();
        quesail::ui::addIconAction(menu, Icon::Undo, "恢复查询顺序", &grid, [applySort] {
            applySort(-1, Qt::AscendingOrder, false);
        })->setObjectName("resultSortReset");
    }
    menu.execAt(screenPosition, &grid);
}

void QueryPane::editResultFilter(QTableView& grid) {
    if (executing || previewing_) return;
    auto* page = pageForGrid(&grid);
    const auto source = QPointer<ResultModel>(editableSourceModel(&grid));
    if (!source || source->columnCount() == 0) return;
    if (page ? (pageHasResultEdits(page) || pageCommittingResultEdits(page)) : (hasResultEdits() || committingResultEdits()))
        return;
    using Op = ResultModel::FilterOperator;
    using Icon = quesail::ui::QuickActionIcon;
    quesail::ui::Dialog dialog(&grid);
    dialog.setObjectName("queryResultFilterDialog");
    dialog.setWindowTitle("筛选查询结果");
    dialog.setMinimumWidth(560);
    auto* layout = new QVBoxLayout(&dialog);
    const bool searchHits = quesail::supportsSearchIndexManagement(resultExportDriver) &&
        source->result().columns == QStringList{"文档 ID","结果"};
    const bool dynamoDocuments=resultExportDriver==quesail::DatabaseKind::DynamoDb &&
        source->result().columns==QStringList{"主键","文档","DynamoDB 属性值"};
    const auto& resultColumns=source->result().columns;
    const bool httpDocuments=(resultExportDriver==quesail::DatabaseKind::CosmosDb && resultColumns.value(1)=="资源") ||
        ((resultExportDriver==quesail::DatabaseKind::Couchbase || resultExportDriver==quesail::DatabaseKind::CouchDb ||
          resultExportDriver==quesail::DatabaseKind::RavenDb) && resultColumns.value(1)=="文档") ||
        (resultExportDriver==quesail::DatabaseKind::Firestore && resultColumns.value(1)=="字段") ||
        (resultExportDriver==quesail::DatabaseKind::HBase && resultColumns.value(1)=="单元格（JSON，值为 Base64）");
    const int documentColumn = searchHits || dynamoDocuments || httpDocuments ? 1 : quesail::isMongoFamily(resultExportDriver) ? 0 : -1;
    const bool documentFilter = documentColumn>=0;
    auto* topBar = new QHBoxLayout;
    auto* mode = (documentFilter || quesail::supportsCachedSqlWhere(resultExportDriver)) ? new quesail::ui::Select(&dialog) : nullptr;
    auto* where = mode ? new quesail::ui::MultiLineInput(&dialog) : nullptr;
    if (mode) {
        mode->setObjectName("queryResultFilterMode");
        mode->addItems({"按字段筛选", documentFilter ? "文档条件" : "WHERE 条件"});
        topBar->addWidget(mode);
        where->setObjectName("queryResultWhereCondition");
        where->setPlaceholderText(searchHits && quesail::isSearchService(resultExportDriver) ? R"(例如 {"_source.status":"active","_id":{"$exists":true}})" :
            documentFilter ? R"(例如 {"status":"active","total":{"$gte":100}})" :
            "例如 AMOUNT >= 100 AND STATUS IS NOT NULL");
        where->setMaximumHeight(110);
    }
    auto* matchMode = new quesail::ui::Select(&dialog);
    matchMode->setObjectName("queryResultFilterMatch");
    matchMode->setAccessibleName("条件匹配方式");
    matchMode->addItems({"满足所有条件（AND）", "满足任一条件（OR）"});
    matchMode->setCurrentIndex(source->matchAny() ? 1 : 0);
    topBar->addStretch();
    topBar->addWidget(matchMode);
    layout->addLayout(topBar);
    if (where)
        layout->addWidget(where);

    auto* basic = new QWidget(&dialog);
    auto* basicLayout = new QVBoxLayout(basic);
    basicLayout->setContentsMargins(0, 0, 0, 0);
    basicLayout->setSpacing(6);
    auto* conditionRowsLayout = new QVBoxLayout;
    conditionRowsLayout->setContentsMargins(0, 0, 0, 0);
    conditionRowsLayout->setSpacing(6);
    basicLayout->addLayout(conditionRowsLayout);
    auto* addConditionBtn = new quesail::ui::Button("添加条件", "addQueryResultCondition", Icon::Add);
    basicLayout->addWidget(addConditionBtn, 0, Qt::AlignLeft);
    layout->addWidget(basic);

    struct ConditionRow {
        QWidget* widget = nullptr;
        quesail::ui::Select* columns = nullptr;
        quesail::ui::Select* operations = nullptr;
        quesail::ui::TextInput* value = nullptr;
    };
    QVector<ConditionRow> conditionRows;
    QComboBox* primaryColumns = nullptr;
    QComboBox* primaryOperations = nullptr;
    QLineEdit* primaryValue = nullptr;

    auto* note = new QLabel("仅筛选当前已缓存的行。文本比较忽略大小写。", &dialog);
    note->setObjectName("muted");
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* buttons = new quesail::ui::FormButtons(&dialog);
    auto* apply = buttons->button(QDialogButtonBox::Save);
    apply->setText("应用筛选");
    apply->setObjectName("applyQueryResultFilter");
    auto* clear = new quesail::ui::PushButton("清除筛选", &dialog);
    clear->setObjectName("clearQueryResultFilter");
    clear->setIcon(quesail::ui::quickActionIcon(Icon::Undo, false));
    clear->setEnabled(source->hasFilter());
    buttons->addButton(clear, QDialogButtonBox::ResetRole);
    layout->addWidget(buttons);
    bool cleared = false;
    connect(clear, &QPushButton::clicked, &dialog, [&] {
        cleared = true;
        dialog.accept();
    });
    const auto update = [&] {
        const bool sql = mode && mode->currentIndex() == 1;
        basic->setVisible(!sql);
        matchMode->setVisible(!sql && conditionRows.size() > 1);
        if (where) where->setVisible(sql);
        addConditionBtn->setEnabled(!sql && conditionRows.size() < quesail::maxDataFilterTerms);
        note->setText(sql ? "仅匹配当前缓存。可用比较、NULL 和逻辑条件，文本按区分大小写的二进制规则比较。" :
                            "仅筛选当前已缓存的行。文本比较忽略大小写；数值字段支持范围比较。");
        if (sql) {
            apply->setEnabled(!where->toPlainText().trimmed().isEmpty());
            return;
        }
        bool ready = !conditionRows.isEmpty();
        for (const auto& row : conditionRows) {
            const auto op = Op(row.operations->currentData().toInt());
            const bool needsText = op != Op::IsNull && op != Op::IsNotNull;
            row.value->setEnabled(needsText);
            const bool rowOk = !needsText || op == Op::Equals || op == Op::NotEquals || !row.value->text().isEmpty();
            if (!rowOk)
                ready = false;
        }
        apply->setEnabled(ready);
    };

    const auto addConditionRow = [&](const ResultModel::Filter& initial, bool primary) {
        if (conditionRows.size() >= quesail::maxDataFilterTerms)
            return;
        ConditionRow cr;
        cr.widget = new QWidget(basic);
        auto* rowLayout = new QHBoxLayout(cr.widget);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(6);
        cr.columns = new quesail::ui::Select(cr.widget);
        cr.columns->setObjectName(primary ? "queryResultFilterColumn" : "queryResultFilterColumnExtra");
        for (int i = 0; i < source->columnCount(); ++i) {
            const auto label = source->headerData(i, Qt::Horizontal, Qt::UserRole).toString();
            cr.columns->addItem(quesail::trText(QString("%1  ·  第 %2 列")).arg(label).arg(i + 1), i);
        }
        if (initial.column >= 0 && initial.column < source->columnCount())
            cr.columns->setCurrentIndex(initial.column);
        cr.operations = new quesail::ui::Select(cr.widget);
        cr.operations->setObjectName(primary ? "queryResultFilterOperator" : "queryResultFilterOperatorExtra");
        cr.operations->addItem("包含文本", int(Op::Contains));
        cr.operations->addItem("文本等于", int(Op::Equals));
        cr.operations->addItem("文本不等于", int(Op::NotEquals));
        cr.operations->addItem("以文本开头", int(Op::StartsWith));
        cr.operations->addItem("小于", int(Op::Less));
        cr.operations->addItem("小于等于", int(Op::AtMost));
        cr.operations->addItem("大于", int(Op::Greater));
        cr.operations->addItem("大于等于", int(Op::AtLeast));
        cr.operations->addItem("为 NULL", int(Op::IsNull));
        cr.operations->addItem("非 NULL", int(Op::IsNotNull));
        if (const int opIdx = cr.operations->findData(int(initial.op)); opIdx >= 0)
            cr.operations->setCurrentIndex(opIdx);
        cr.value = new quesail::ui::TextInput(cr.widget);
        cr.value->setObjectName(primary ? "queryResultFilterValue" : "queryResultFilterValueExtra");
        cr.value->setPlaceholderText("筛选值");
        cr.value->setClearButtonEnabled(true);
        cr.value->setText(initial.text);
        rowLayout->addWidget(cr.columns, 2);
        rowLayout->addWidget(cr.operations, 1);
        rowLayout->addWidget(cr.value, 2);
        if (!primary) {
            auto* removeBtn = new quesail::ui::Button("移除", "removeQueryResultCondition", Icon::Remove);
            rowLayout->addWidget(removeBtn);
            connect(removeBtn, &QToolButton::clicked, &dialog, [&, w = cr.widget] {
                const auto it = std::find_if(conditionRows.begin(), conditionRows.end(),
                                             [w](const ConditionRow& entry) { return entry.widget == w; });
                if (it != conditionRows.end())
                    conditionRows.erase(it);
                w->hide();
                conditionRowsLayout->removeWidget(w);
                w->deleteLater();
                update();
            });
        } else {
            primaryColumns = cr.columns;
            primaryOperations = cr.operations;
            primaryValue = cr.value;
        }
        connect(cr.operations, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, update);
        connect(cr.value, &QLineEdit::textChanged, &dialog, update);
        conditionRows.append(cr);
        conditionRowsLayout->addWidget(cr.widget);
        update();
    };

    const auto existing = source->filters();
    if (!existing.isEmpty()) {
        for (int i = 0; i < existing.size(); ++i)
            addConditionRow(existing.at(i), i == 0);
    } else {
        ResultModel::Filter seed;
        seed.column = grid.currentIndex().isValid() ? grid.currentIndex().column() : 0;
        addConditionRow(seed, true);
    }
    connect(addConditionBtn, &QToolButton::clicked, &dialog, [&] {
        ResultModel::Filter seed;
        seed.column = grid.currentIndex().isValid() ? grid.currentIndex().column() : 0;
        addConditionRow(seed, false);
    });
    if (mode) connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, update);
    if (where) connect(where, &QPlainTextEdit::textChanged, &dialog, update);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(source.data(), &QAbstractItemModel::modelReset, &dialog, &QDialog::reject);
    if (where && !source->whereFilter().isEmpty()) {
        where->setPlainText(source->whereFilter());
        mode->setCurrentIndex(1);
    }
    update();
    if (where && mode->currentIndex() == 1) where->setFocus();
    else if (primaryValue) primaryValue->setFocus();
    if (dialog.exec() != QDialog::Accepted || !source || executing || previewing_)
        return;
    if (page ? (pageHasResultEdits(page) || pageCommittingResultEdits(page)) : (hasResultEdits() || committingResultEdits()))
        return;
    auto& cancelSlot = page ? page->filterCancellation : primaryPage_->filterCancellation;
    if (cancelSlot) cancelSlot->store(true);
    if (!cleared && where && mode->currentIndex() == 1) {
        if (page && page->editor)
            closeCleanResultEditor(page);
        auto token = cancelSlot = quesail::cancellation();
        auto snapshot = source->result();
        const auto expression = where->toPlainText().trimmed();
        const auto driver = resultExportDriver;
        const QPointer<QueryPane> pane(this);
        const QPointer<QueryResultPage> pagePtr(page);
        emit statusRequested("正在筛选已缓存结果…");
        QThreadPool::globalInstance()->start([pane, pagePtr, source, snapshot = std::move(snapshot), expression, driver, token, documentColumn] {
            QVector<int> rows;
            QString error;
            try {
                rows = documentColumn>=0 ? quesail::filterCachedDocuments(snapshot,expression,token,documentColumn)
                                      : quesail::filterCachedResult(snapshot,driver,expression,token);
            }
            catch (const std::exception& failure) { error = QString::fromUtf8(failure.what()); }
            QMetaObject::invokeMethod(QCoreApplication::instance(),
                [pane, pagePtr, source, snapshot, expression, token, rows = std::move(rows), error] {
                    if (!pane || !source || token->load() || pane->executing || pane->previewing_ ||
                        source->result().rows.constData() != snapshot.rows.constData()) return;
                    if (!error.isEmpty()) {
                        emit pane->statusRequested(quesail::trText(QStringLiteral("筛选失败 · %1")).arg(error.left(220)));
                        return;
                    }
                    const auto count = rows.size();
                    const auto target = (pagePtr && pagePtr->editor && pagePtr->dataSource && pagePtr->dataSource->editableSnapshot)
                        ? pagePtr->dataSource : std::nullopt;
                    if (pagePtr && pagePtr->editor)
                        pane->closeCleanResultEditor(pagePtr);
                    source->setWhereFilter(expression, rows);
                    if (target && pagePtr && !pagePtr->editor)
                        emit pane->autoEditResultRequested(*target, pagePtr);
                    pane->updateResultColumnActions();
                    emit pane->statusRequested(quesail::trText(QString("匹配 %1 行")).arg(count));
                }, Qt::QueuedConnection);
        });
        return;
    }
    QVector<ResultModel::Filter> nextFilters;
    if (!cleared) {
        nextFilters.reserve(conditionRows.size());
        for (const auto& row : conditionRows) {
            nextFilters.append(ResultModel::Filter{
                row.columns->currentData().toInt(),
                Op(row.operations->currentData().toInt()),
                row.value->text()});
        }
    }
    const auto target = (page && page->editor && page->dataSource && page->dataSource->editableSnapshot)
        ? page->dataSource : std::nullopt;
    if (page && page->editor)
        closeCleanResultEditor(page);
    source->setFilters(std::move(nextFilters), matchMode->currentIndex() == 1);
    if (target && page && !page->editor)
        emit autoEditResultRequested(*target, page);
    updateResultColumnActions();
}

void QueryPane::renderGeneratedSql() {
    QString text;
    for (const auto &statement : analysisOutcome_.analysis.statements) {
        text += quesail::trText(QString("-- 第 %1 条 · %2 · 同方言规范输出\n")).arg(statement.index + 1).arg(statement.kind);
        text += statement.generatedSql.isEmpty()
            ? quesail::trText(QStringLiteral("-- 未生成：%1"))
                  .arg(QString(statement.generationDetail.isEmpty()
                                   ? statement.detail : statement.generationDetail).replace('\n', ' '))
            : statement.generatedSql;
        text += "\n\n";
    }
    generatedSql->setDatabaseKind(analysisDriver_);
    generatedSql->setSourceSql(text);
}

void QueryPane::materializeResultPage() {
    const quesail::OperationTimer timing(quesail::TimedOperation::ApplyQueryDetails);
    auto *active = resultTabs->currentWidget();
    if (active == analysis && std::exchange(analysisPending_, false)) {
        analysis->setPlainText(quesail::queryAnalysisText(analysisOutcome_));
    } else if (active == astView && std::exchange(astPending_, false)) {
        astView->setReport(analysisOutcome_.analysis);
    } else if (active == generatedSqlPage_ && std::exchange(generatedPending_, false)) {
        renderGeneratedSql();
    } else if (active == chartView && std::exchange(chartPending_, false)) {
        chartView->setResult(model->displayedResult());
    } else if (auto *page = qobject_cast<QueryResultPage *>(active); page && page->pendingResult) {
        page->ensureInitialized();
        wireResultPage(page);
        auto pending = std::exchange(page->pendingResult, std::nullopt);
        page->dataSource = std::exchange(page->pendingDataSource, std::nullopt);
        page->unmaskedResult = *pending;
        const bool applyMask = piiMaskedByDefault_ && piiMaskConfig_.enabled &&
            kind == quesail::WorkspaceTabKind::Query && !analysisOutcome_.explained;
        if (page->piiMaskBtn) {
            const QSignalBlocker blocker(page->piiMaskBtn);
            page->piiMaskBtn->setChecked(applyMask);
        }
        const auto displayResult = applyMask
            ? quesail::maskQueryResult(page->unmaskedResult, piiMaskConfig_)
            : page->unmaskedResult;
        page->grid->setProperty("quesailDialect", int(resultExportDriver));
        page->grid->setProperty("quesailMinimalQuoting", minimalQuoting_);
        page->model->setShowColumnComments(showColumnComments_);
        page->model->setTypeColorCodingEnabled(typeColorCoding_);
        const bool willAutoEdit = page->dataSource && page->dataSource->editableSnapshot && !applyMask;
        QPointer<QWidget> guardedPage = willAutoEdit ? page : nullptr;
        const bool prevUpdates = guardedPage ? guardedPage->updatesEnabled() : true;
        if (guardedPage)
            guardedPage->setUpdatesEnabled(false);
        const auto restoreUpdates = qScopeGuard([guardedPage, prevUpdates] {
            if (guardedPage)
                guardedPage->setUpdatesEnabled(prevUpdates);
        });
        page->model->setPageSize(kind == quesail::WorkspaceTabKind::Definition ? 0 : 100);
        page->model->setResult(displayResult);
        prepareResultGrid(page);
        quesail::ui::autoFitGridColumns(page->grid, maxGridColumnWidth_);
        retranslatePageControls(page);
        if (willAutoEdit)
            emit autoEditResultRequested(*page->dataSource, page);
    } else if (auto *page = qobject_cast<QueryResultPage *>(active); page && page->initialized && !page->editor &&
               !page->refreshingAfterCommit && page->dataSource && page->dataSource->editableSnapshot) {
        const bool masked = page->piiMaskBtn && page->piiMaskBtn->isChecked() && piiMaskConfig_.enabled &&
            kind == quesail::WorkspaceTabKind::Query && !analysisOutcome_.explained;
        if (!masked)
            emit autoEditResultRequested(*page->dataSource, page);
    }
    updateResultColumnActions();
    updateSelectionInspector(activeResultGrid());
}

void QueryPane::showResults(const quesail::QueryOutcome &outcome) {
    if (editorFocus)
        setEditorFocus(false);
    const bool query = kind == quesail::WorkspaceTabKind::Query;
    if (query) {
        // The analysis text needs execution status and the report, not row storage.
        analysisOutcome_.analysis = outcome.analysis;
        analysisOutcome_.analyzedOnly = outcome.analyzedOnly;
        analysisOutcome_.explained = outcome.explained;
        analysisOutcome_.attemptedStatements = outcome.attemptedStatements;
        analysisOutcome_.failedStatement = outcome.failedStatement;
        analysisOutcome_.result.error = outcome.result.error;
        analysisOutcome_.result.cancelled = outcome.result.cancelled;
        analysisDriver_ = statementDriver_;
        analysisPending_ = astPending_ = generatedPending_ = true;
    }
    if (outcome.analyzedOnly) {
        resultTabs->setCurrentWidget(astView);
        materializeResultPage();
        return;
    }

    const QSignalBlocker pauseSelection(resultTabs);
    for (int i = resultTabs->count() - 1; i >= 0; --i) {
        auto *widget = resultTabs->widget(i);
        if (widget == primaryPage_ || widget == messages || widget == problemsPane || widget == analysis || widget == astView ||
            widget == generatedSqlPage_ || widget == planView || widget == chartView ||
            pinnedResultTabs_.contains(widget))
            continue;
        if (auto *page = qobject_cast<QueryResultPage *>(widget))
            closeCleanResultEditor(page);
        resultTabs->removeTab(i);
        delete widget;
    }
    if (primaryPage_) {
        ++primaryPage_->refreshGeneration;
        primaryPage_->refreshingAfterCommit = false;
        primaryPage_->ensureInitialized();
        wireResultPage(primaryPage_);
        resultTabs->setTabVisible(resultTabs->indexOf(primaryPage_), true);
    }
    if (query) {
        planView->setExportContext(resultExportContext);
        planView->setPlan(outcome.explained ? outcome.estimatedPlan : quesail::EstimatedPlan{});
    }
    int count = 0;
    const bool primaryOnly = outcome.results.isEmpty() && !outcome.result.columns.isEmpty() &&
                             outcome.result.error.isEmpty() && !outcome.result.cancelled;
    const auto resultCount = primaryOnly ? 1 : outcome.results.size();
    for (int resultIndex = 0; resultIndex < resultCount; ++resultIndex) {
        const auto &result = primaryOnly ? outcome.result : outcome.results.at(resultIndex);
        if (result.columns.isEmpty())
            continue;
        if (count >= 32)
            break;
        const auto resultDs = resultIndex < outcome.resultDataSources.size()
            ? outcome.resultDataSources.at(resultIndex)
            : std::nullopt;
        if (count == 0 && primaryPage_) {
            rawMongoResult_ = quesail::isMongoFamily(statementDriver_) ? result : quesail::QueryResult{};
            quesail::QueryResult baseResult = result;
            if (quesail::isMongoFamily(statementDriver_) &&
                primaryPage_->mongoViewTable && primaryPage_->mongoViewTable->isChecked())
                baseResult = quesail::flattenMongoResultTable(rawMongoResult_);
            primaryPage_->unmaskedResult = baseResult;
            const auto displayResult = (primaryPage_->piiMaskBtn && primaryPage_->piiMaskBtn->isChecked() &&
                                        piiMaskConfig_.enabled && query && !outcome.explained && !previewing_)
                ? quesail::maskQueryResult(baseResult, piiMaskConfig_)
                : baseResult;
            if (previewing_ && !outcome.result.cancelled && outcome.result.error.isEmpty())
                model->finishPreview(displayResult);
            else
                model->setResult(displayResult);
            if (primaryPage_ && primaryPage_->grid)
                quesail::ui::autoFitGridColumns(primaryPage_->grid, maxGridColumnWidth_);
            primaryPage_->dataSource = resultDs;
            primaryPage_->pendingDataSource.reset();
            if (query) {
                const QString primaryTitle = outcome.explained
                    ? quesail::trText(QStringLiteral("执行计划"))
                    : (!customPrimaryResultTitle_.isEmpty()
                           ? customPrimaryResultTitle_
                           : (!result.title.isEmpty() ? result.title : quesail::trText(QStringLiteral("结果 %1")).arg(1)));
                resultTabs->setTabText(resultTabs->indexOf(primaryPage_), primaryTitle);
            }
        } else {
            auto *page = new QueryResultPage(false, false, query,
                                             kind == quesail::WorkspaceTabKind::Definition, resultTabs);
            page->pendingResult = result;
            page->pendingDataSource = resultDs;
            const QString tabTitle = !result.title.isEmpty() ? result.title : quesail::trText(QString("结果 %1")).arg(count + 1);
            resultTabs->insertTab(resultTabs->indexOf(messages), page, tabTitle);
        }
        if (quesail::isGraphDatabase(statementDriver_)) {
            if (auto *graph = neo4jGraphView(result, resultTabs))
                resultTabs->insertTab(resultTabs->indexOf(messages), graph, quesail::trText(QStringLiteral("图结果")));
        }
        ++count;
    }
    if (count == 0 && primaryPage_) {
        primaryPage_->dataSource.reset();
        primaryPage_->pendingDataSource.reset();
        primaryPage_->unmaskedResult = {};
        if (outcome.results.isEmpty() && outcome.result.error.isEmpty() && !outcome.result.cancelled)
            model->setResult(outcome.result);
        else
            model->setResult({});
    }
    if (chartView) {
        const bool showChart = query && !outcome.explained && count > 0 &&
            !model->displayedResult().rows.isEmpty() && model->displayedResult().columns.size() >= 1;
        chartPending_ = showChart;
        resultTabs->setTabVisible(resultTabs->indexOf(chartView), showChart);
        if (!showChart)
            chartView->clear();
        else if (resultTabs->currentWidget() == chartView) {
            chartPending_ = false;
            chartView->setResult(model->displayedResult());
        }
    }
    previewing_ = false;
    if (!query || (outcome.result.error.isEmpty() && !outcome.result.cancelled && count))
        resultTabs->setCurrentWidget(primaryPage_);
    else
        resultTabs->setCurrentWidget(messages);
    if (query && outcome.explained && (outcome.estimatedPlan.complete ||
        (outcome.estimatedPlan.format == "h2-text" && !outcome.estimatedPlan.raw.isEmpty())))
        resultTabs->setCurrentWidget(planView);
    showReturnedDefinition(outcome);
    updateResultTabBar();
    relayoutResultTabBar();
    lastQueryError_ = outcome.result.cancelled ? QStringLiteral("查询已停止") : outcome.result.error;
    updateMongoViewControls();
    refreshMongoJsonView();
    if (primaryPage_)
        syncTransposedGrid(primaryPage_);
}

void QueryPane::relayoutResultTabBar() {
    if (!resultTabs || !resultTabs->tabBar())
        return;
    const QPointer<QTabWidget> tabsGuard(resultTabs);
    const auto relayout = [tabsGuard]() {
        if (!tabsGuard)
            return;
        auto *bar = tabsGuard->tabBar();
        if (!bar)
            return;
        bar->updateGeometry();
        tabsGuard->updateGeometry();
        QEvent req(QEvent::LayoutRequest);
        QCoreApplication::sendEvent(tabsGuard, &req);
        bar->adjustSize();
        bar->update();
    };
    relayout();
    QTimer::singleShot(0, resultTabs, relayout);
}

void QueryPane::updateResultTabBar() {
    if (kind == quesail::WorkspaceTabKind::Query) return;
    int visiblePages = 0;
    for (int i = 0; i < resultTabs->count(); ++i)
        visiblePages += resultTabs->isTabVisible(i);
    resultTabs->tabBar()->setVisible(visiblePages > 1);
    relayoutResultTabBar();
}

void QueryPane::showQueryPreview(const quesail::QueryResult &batch) {
    if (!executing || kind == quesail::WorkspaceTabKind::Definition)
        return;
    if (!previewing_) {
        if (editorFocus)
            setEditorFocus(false);
        if (primaryPage_) {
            primaryPage_->ensureInitialized();
            wireResultPage(primaryPage_);
        }
        model->setResult(batch);
        previewing_ = true;
        if (kind == quesail::WorkspaceTabKind::Query && primaryPage_) {
            resultTabs->setTabText(resultTabs->indexOf(primaryPage_),
                                   !customPrimaryResultTitle_.isEmpty() ? customPrimaryResultTitle_ : QStringLiteral("结果 1"));
            relayoutResultTabBar();
        }
        if (primaryPage_)
            resultTabs->setCurrentWidget(primaryPage_);
    } else {
        model->appendPreview(batch);
    }
    summary->setText(quesail::trText(QString("正在接收… 已显示 %1 行")).arg(model->rowCount()));
    updateResultColumnActions();
}

qint64 QueryPane::cachedResultBytes() const {
    qint64 total = analysisOutcome_.analysis.payloadBytes;
    for (const auto *page : resultPages()) {
        if (!page)
            continue;
        if (!page->initialized && page->pendingResult)
            total += page->pendingResult->cachedBytes;
        else if (page->model)
            total += page->model->result().cachedBytes;
    }
    return total;
}

void QueryPane::discardCachedResults() {
    if (hasResultEdits() || committingResultEdits())
        return;
    rawMongoResult_ = {};
    customPrimaryResultTitle_.clear();
    for (auto *page : resultPages()) {
        ++page->refreshGeneration;
        page->refreshingAfterCommit = false;
        closeCleanResultEditor(page);
    }
    if (primaryPage_) {
        primaryPage_->dataSource.reset();
        primaryPage_->pendingDataSource.reset();
        primaryPage_->unmaskedResult = {};
        if (primaryPage_->model)
            primaryPage_->model->setResult({});
    }
    for (int i = resultTabs->count() - 1; i >= 0; --i) {
        auto *widget = resultTabs->widget(i);
        if (widget->objectName() != "neo4jGraphResults" && !pinnedResultTabs_.contains(widget))
            continue;
        pinnedResultTabs_.removeAll(widget);
        resultTabs->removeTab(i);
        delete widget;
    }
    for (auto *page : resultPages()) {
        if (page == primaryPage_)
            continue;
        page->pendingResult.reset();
        page->pendingDataSource.reset();
        page->dataSource.reset();
        page->unmaskedResult = {};
        if (page->model)
            page->model->setResult({});
    }
    analysis->clear();
    resetResultDetails();
    summary->setText("为释放内存，已清理此标签的缓存结果。可重新执行查询。");
}

void QueryPane::pinCurrentResult() {
    pinPageResult(activeResultPage());
}

int QueryPane::comparableResultCount() const {
    if (!resultTabs)
        return 0;
    int count = 0;
    for (int i = 0; i < resultTabs->count(); ++i) {
        auto *page = qobject_cast<QueryResultPage *>(resultTabs->widget(i));
        if (!page)
            continue;
        if (!page->initialized) {
            if (page->pendingResult && !page->pendingResult->columns.isEmpty())
                ++count;
        } else if (page->editor && page->editor->model() && page->editor->model()->columnCount() > 0) {
            ++count;
        } else if (page->model && !page->model->result().columns.isEmpty()) {
            ++count;
        }
    }
    return count;
}

void QueryPane::compareResults() {
    comparePageResults(activeResultPage());
}

void QueryPane::comparePageResults(QueryResultPage *preferredLeft) {
    if (!resultTabs)
        return;
    QVector<quesail::ui::ResultDiffSource> sources;
    int leftIdx = 0;
    int rightIdx = 1;
    for (int i = 0; i < resultTabs->count(); ++i) {
        auto *page = qobject_cast<QueryResultPage *>(resultTabs->widget(i));
        if (!page)
            continue;
        quesail::QueryResult snapshot;
        if (!page->initialized) {
            if (page->pendingResult)
                snapshot = *page->pendingResult;
        } else if (page->editor && page->editor->model()) {
            snapshot = page->editor->model()->exportResult();
        } else if (page->model) {
            snapshot = page->model->displayedResult();
        }
        if (snapshot.columns.isEmpty())
            continue;
        if (page == preferredLeft)
            leftIdx = sources.size();
        QString tabTitle = resultTabs->tabText(i).trimmed();
        if (tabTitle.isEmpty())
            tabTitle = quesail::trText(QStringLiteral("结果 %1")).arg(sources.size() + 1);
        sources.append({tabTitle, std::move(snapshot)});
    }
    if (sources.size() < 2) {
        summary->setText(quesail::trText(QStringLiteral("至少需要 2 个非空结果集才可进行对比（可先固定一个结果后再执行）")));
        return;
    }
    if (leftIdx == rightIdx)
        rightIdx = (leftIdx + 1) % sources.size();
    quesail::ui::ResultDiffDialog dialog(sources, leftIdx, rightIdx, this);
    dialog.exec();
}

void QueryPane::pinPageResult(QueryResultPage *page) {
    if (!page || !page->initialized || !page->grid)
        return;
    quesail::QueryResult snapshot;
    if (auto *rm = dynamic_cast<ResultModel *>(page->grid->model()))
        snapshot = rm->displayedResult();
    else if (page->editor)
        snapshot = page->editor->model()->exportResult();
    if (snapshot.columns.isEmpty())
        return;
    constexpr int maxPinnedTabs = 8;
    if (pinnedResultTabs_.size() >= maxPinnedTabs) {
        summary->setText(quesail::trText(QString("最多同时固定 %1 个结果快照，请先关闭不需要的固定结果页。")).arg(maxPinnedTabs));
        return;
    }
    auto *pinnedPage = new QueryResultPage(false, true,
                                           kind == quesail::WorkspaceTabKind::Query,
                                           kind == quesail::WorkspaceTabKind::Definition,
                                           resultTabs);
    pinnedPage->ensureInitialized();
    wireResultPage(pinnedPage);
    pinnedPage->unmaskedResult = snapshot;
    pinnedPage->grid->setObjectName("pinnedResultTable");
    pinnedPage->grid->setProperty("quesailDialect", int(resultExportDriver));
    pinnedPage->grid->setProperty("quesailMinimalQuoting", minimalQuoting_);
    pinnedPage->model->setProperty("isPinnedSnapshot", true);
    pinnedPage->model->setShowColumnComments(showColumnComments_);
    pinnedPage->model->setTypeColorCodingEnabled(typeColorCoding_);
    pinnedPage->model->setPageSize(100);
    pinnedPage->model->setResult(std::move(snapshot));
    quesail::ui::configureResultGrid(pinnedPage->grid, [this, pinnedPage](QMenu &menu, const QModelIndex &) {
        menu.addSeparator();
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Close, "关闭固定结果", pinnedPage, [this, pinnedPage] {
            pinnedResultTabs_.removeAll(pinnedPage);
            const int idx = resultTabs->indexOf(pinnedPage);
            if (idx >= 0) resultTabs->removeTab(idx);
            pinnedPage->deleteLater();
            QTimer::singleShot(0, this, [this] { updateResultColumnActions(); });
        });
    });
    quesail::ui::autoFitGridColumns(pinnedPage->grid, maxGridColumnWidth_);
    hookGridSelection(pinnedPage->grid);
    pinnedPage->grid->horizontalHeader()->setSortIndicatorShown(true);
    pinnedPage->grid->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    connect(pinnedPage->grid->horizontalHeader(), &QHeaderView::sectionClicked, this, [this, pinnedPage](int column) {
        if (!pinnedPage->model || column < 0 || column >= pinnedPage->model->columnCount())
            return;
        const auto order = pinnedPage->grid->horizontalHeader()->sortIndicatorSection() == column
            ? pinnedPage->grid->horizontalHeader()->sortIndicatorOrder() : Qt::AscendingOrder;
        pinnedPage->model->setSortColumn(column, order, false);
        updatePageColumnActions(pinnedPage);
    });
    retranslatePageControls(pinnedPage);
    if (page->summaryLabel && pinnedPage->summaryLabel)
        pinnedPage->summaryLabel->setText(page->summaryLabel->text());
    const int sourceIdx = resultTabs->indexOf(page);
    const QString sourceTitle = sourceIdx >= 0 ? resultTabs->tabText(sourceIdx) : resultTabs->tabText(resultTabs->currentIndex());
    const int insertAt = resultTabs->indexOf(messages);
    const int tabIndex = resultTabs->insertTab(insertAt >= 0 ? insertAt : resultTabs->count(),
                                             pinnedPage,
                                             quesail::trText(QStringLiteral("固定 · %1")).arg(sourceTitle));
    pinnedResultTabs_.append(pinnedPage);
    resultTabs->setCurrentIndex(tabIndex);
    updateResultColumnActions();
}

void QueryPane::renameResultTab(int index) {
    if (index < 0 || index >= resultTabs->count())
        return;
    QWidget *widget = resultTabs->widget(index);
    if (!widget || widget == messages || widget == analysis || widget == astView ||
        widget == generatedSqlPage_ || widget == planView || widget == chartView)
        return;
    if (widget != primaryPage_ && !pinnedResultTabs_.contains(widget) && !qobject_cast<QueryResultPage *>(widget))
        return;
    bool ok = false;
    QString name = QInputDialog::getText(this, QStringLiteral("重命名结果标签"),
                                         QStringLiteral("标签名称"), QLineEdit::Normal,
                                         resultTabs->tabText(index), &ok).trimmed();
    if (!ok)
        return;
    if (name.size() > 48) {
        int len = 48;
        if (len > 0 && name.at(len - 1).isHighSurrogate())
            --len;
        name = name.left(len).trimmed();
    }
    if (widget == primaryPage_) {
        customPrimaryResultTitle_ = name;
        const QString effective = !name.isEmpty()
            ? name
            : (primaryPage_ && !primaryPage_->unmaskedResult.title.isEmpty()
                   ? primaryPage_->unmaskedResult.title
                   : QStringLiteral("结果 1"));
        resultTabs->setTabText(index, effective);
    } else if (!name.isEmpty()) {
        resultTabs->setTabText(index, name);
    }
}

void QueryPane::updateResultSearchHighlight(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->searchCount)
        return;
    auto* grid = page->grid;
    auto* rm = grid ? dynamic_cast<ResultModel*>(grid->model()) : nullptr;
    auto* dm = grid ? dynamic_cast<DataGridModel*>(grid->model()) : nullptr;
    const QString query = page->searchInput ? page->searchInput->text() : QString{};
    if (!rm && !dm) {
        page->searchCount->setText(quesail::trText(QStringLiteral("0 匹配")));
        if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(false);
        if (page->searchNextBtn) page->searchNextBtn->setEnabled(false);
        return;
    }
    if (rm) rm->setSearchHighlight(query, false);
    else dm->setSearchHighlight(query, false);
    const auto& matches = rm ? rm->searchMatches() : dm->searchMatches();
    const int curIdx = rm ? rm->currentSearchMatchIndex() : dm->currentSearchMatchIndex();
    if (matches.isEmpty()) {
        page->searchCount->setText(quesail::trText(query.isEmpty() ? QStringLiteral("0 匹配") : QStringLiteral("无匹配")));
        if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(false);
        if (page->searchNextBtn) page->searchNextBtn->setEnabled(false);
        return;
    }
    page->searchCount->setText(QStringLiteral("%1 / %2").arg(curIdx + 1).arg(matches.size()));
    if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(true);
    if (page->searchNextBtn) page->searchNextBtn->setEnabled(true);
    if (curIdx >= 0 && curIdx < matches.size()) {
        const auto m = matches.at(curIdx);
        const QModelIndex idx = grid->model()->index(m.row, m.column);
        if (idx.isValid()) {
            grid->setCurrentIndex(idx);
            grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
        }
    }
}

void QueryPane::stepResultSearchMatch(int delta, QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page)
        return;
    auto* grid = page->grid;
    auto* rm = grid ? dynamic_cast<ResultModel*>(grid->model()) : nullptr;
    auto* dm = grid ? dynamic_cast<DataGridModel*>(grid->model()) : nullptr;
    if ((!rm && !dm) || !page->searchCount)
        return;
    const auto next = rm ? rm->navigateSearchMatch(delta) : dm->navigateSearchMatch(delta);
    if (!next)
        return;
    const auto& matches = rm ? rm->searchMatches() : dm->searchMatches();
    const int curIdx = rm ? rm->currentSearchMatchIndex() : dm->currentSearchMatchIndex();
    page->searchCount->setText(QStringLiteral("%1 / %2").arg(curIdx + 1).arg(matches.size()));
    const QModelIndex idx = grid->model()->index(next->row, next->column);
    if (idx.isValid()) {
        grid->setCurrentIndex(idx);
        grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
    }
}

void QueryPane::startExecution(bool analyzeOnly, quesail::TransactionAction action) {
    executing = true;
    executedStatements_.clear();
    lastQueryError_.clear();
    updateResultColumnActions();
    if (primaryPage_ && primaryPage_->mongoJsonPanel && primaryPage_->mongoJsonPanel->isVisible())
        refreshMongoJsonView();
    if (action != quesail::TransactionAction::None)
        return;
    if (!analyzeOnly) {
        summary->setWordWrap(false);
        summary->setText("正在执行…");
        if (kind == quesail::WorkspaceTabKind::Query && messages)
            messages->clear();
    }
    if (kind == quesail::WorkspaceTabKind::Query)
        analysis->setPlainText(quesail::trText(analyzeOnly ? QStringLiteral("正在本地解析 · SQL 未执行") : QStringLiteral("正在解析和执行…")));
    else
        summary->setWordWrap(false);
    resetResultDetails();
}

void QueryPane::onStatementProgress(const quesail::StatementExecutionProgress &progress) {
    if (!executing)
        return;
    if (!progress.completed) {
        if (progress.totalStatements > 1) {
            summary->setText(quesail::trText(QStringLiteral("正在执行第 %1 / %2 条 SQL"))
                .arg(progress.statementIndex).arg(progress.totalStatements));
        }
        return;
    }
    executedStatements_.append(progress);
    const QString statusLabel = quesail::trText(progress.cancelled ? QStringLiteral("已取消")
        : progress.succeeded ? QStringLiteral("成功") : QStringLiteral("失败"));
    if (progress.totalStatements > 1) {
        summary->setText(quesail::trText(QStringLiteral("已执行 %1 / %2 条 SQL（最近 %3 ms）"))
            .arg(progress.statementIndex).arg(progress.totalStatements).arg(progress.elapsedMs));
    }
    if (kind == quesail::WorkspaceTabKind::Query && messages && progress.totalStatements > 1) {
        messages->appendPlainText(quesail::trText(QStringLiteral("#%1/%2 [%3] %4 ms · 影响/返回 %5 · %6"))
            .arg(progress.statementIndex)
            .arg(progress.totalStatements)
            .arg(statusLabel)
            .arg(progress.elapsedMs)
            .arg(progress.rowOrAffectedCount)
            .arg(progress.sqlPreview));
    }
}

void QueryPane::showReturnedDefinition(const quesail::QueryOutcome &outcome) {
    if (kind != quesail::WorkspaceTabKind::Definition || outcome.result.cancelled ||
        !outcome.result.error.isEmpty())
        return;
    const auto &result = outcome.results.isEmpty() ? outcome.result : outcome.results.front();
    if (result.rows.size() != 1)
        return;
    for (int i = 0; i < result.columns.size(); ++i) {
        const auto column = result.columns.at(i);
        if (column.compare("sql", Qt::CaseInsensitive) != 0 &&
            column.compare("definition", Qt::CaseInsensitive) != 0 &&
            column.compare("create_statement", Qt::CaseInsensitive) != 0 &&
            !(statementDriver_ == quesail::DatabaseKind::ClickHouse && column == "statement") &&
            !column.startsWith("Create ", Qt::CaseInsensitive))
            continue;
        const auto sql = result.rows.front().value(i).toString();
        if (sql.trimmed().isEmpty())
            continue;
        auto *preview = new SqlReadOnlyView;
        preview->setObjectName("returnedDefinitionSql");
        preview->setDatabaseKind(statementDriver_);
        preview->setSourceSql(sql);
        preview->setFormattingEnabled(!result.cellTruncated);
        auto *page = preview->withActions();
        resultTabs->insertTab(0, page, quesail::trText(QStringLiteral("对象 SQL")));
        resultTabs->setCurrentWidget(page);
        const bool onlyDefinition = result.columns.size() == 1 ||
            (result.columns.size() == 2 && result.columns.at(1 - i).compare("table", Qt::CaseInsensitive) == 0);
        if (onlyDefinition && outcome.results.size() <= 1 && primaryPage_)
            resultTabs->setTabVisible(resultTabs->indexOf(primaryPage_), false);
        return;
    }
}

bool QueryPane::hasCurrentAiError() const {
    return !aiEvidence_.error.isEmpty() && !aiEvidence_.failedSql.isEmpty() &&
        aiEvidence_.profile == profileId && aiEvidence_.database == database && aiEvidence_.schema == schema &&
        aiEvidence_.revision == editor->document()->revision();
}

void QueryPane::applyOutcome(const quesail::QueryOutcome &outcome,
                             const QString &summaryText,
                             const quesail::ConnectionProfile *profile,
                             const QueryMessageSource& source) {
    executing = false;
    if (outcome.sessionClosed) {
        redisSessionDatabase->clear();
        redisSessionDatabase->hide();
        editor->setRedisKeys({});
    } else if (const auto db = outcome.result.redisSelectedDatabase) {
        if (redisSessionDatabase->text() != quesail::trText(QString("会话 db%1")).arg(*db))
            editor->setRedisKeys({});
        redisSessionDatabase->setText(quesail::trText(QString("会话 db%1")).arg(*db));
        redisSessionDatabase->show();
    }
    sessionContextChanged |= outcome.sessionContextChanged;
    if (outcome.analyzedOnly) {
        showResults(outcome);
        messages->appendPlainText(quesail::trText(
            outcome.result.cancelled
                ? QStringLiteral("本地解析已停止；SQL 未执行")
                : QStringLiteral("本地 AST 解析完成；SQL 未执行")));
        return;
    }

    const bool hasResults = outcome.transactionAction == quesail::TransactionAction::None;
    if (hasResults && !outcome.explained && !outcome.result.cancelled && outcome.sessionId == sessionId &&
        source.document == editor->document() && source.revision == editor->document()->revision()) {
        aiEvidence_ = {profileId, database, schema, outcome.result.error.left(2500),
                       source.revision, !outcome.result.columns.isEmpty() || !outcome.results.isEmpty(), {}};
        if (!aiEvidence_.error.isEmpty()) {
            int begin = 0;
            int end = source.length;
            const auto statement = std::find_if(outcome.statementTrace.cbegin(), outcome.statementTrace.cend(),
                [&outcome](const auto &trace) { return trace.index == outcome.failedStatement; });
            if (statement != outcome.statementTrace.cend() && statement->begin >= 0 &&
                statement->end > statement->begin && statement->end <= source.length) {
                begin = statement->begin;
                end = statement->end;
            }
            if (end > begin && source.start >= 0 && source.start + end < editor->document()->characterCount()) {
                QTextCursor slice(editor->document());
                slice.setPosition(source.start + begin);
                slice.setPosition(source.start + begin + qMin(12001, end - begin), QTextCursor::KeepAnchor);
                aiEvidence_.failedSql = slice.selectedText().replace(QChar::ParagraphSeparator, '\n');
            }
        }
    } else {
        aiEvidence_ = {};
    }
    const bool query = kind == quesail::WorkspaceTabKind::Query;
    if (query) {
        for (const auto& statement : outcome.statementTrace)
            messages->appendSql(quesail::trText(QString("执行 SQL · 第 %1 条")).arg(statement.index + 1),
                                statement.sql, source, statement.begin, statement.end);
        if (outcome.explained) {
            for (const auto& command : outcome.estimatedPlan.request.commands)
                messages->appendSql(quesail::trText(QStringLiteral("执行计划请求")), quesail::queryTraceText(command), source, 0, source.length);
            if (outcome.estimatedPlan.request.genericParameters)
                messages->appendPlainText(quesail::trText(QStringLiteral("执行计划使用占位符估算，参数值未发送。")));
        }
        if (profile && profile->driver == quesail::DatabaseKind::Oracle && !outcome.result.cancelled &&
            !outcome.explained && outcome.failedStatement >= 0 && source.document == editor->document()) {
            for (const auto &statement : outcome.statementTrace) {
                if (statement.index == outcome.failedStatement) {
                    quesail::ui::linkOracleError(*messages, source, statement, outcome.result.error);
                    break;
                }
            }
        }
        messages->appendOutcome(summaryText, !outcome.result.cancelled && !outcome.result.error.isEmpty());
    } else {
        summary->setWordWrap(!outcome.result.error.isEmpty());
    }
    if (hasResults)
        summary->setText(query && !outcome.result.cancelled && !outcome.result.error.isEmpty() ? QString{} : summaryText);
    const bool canTrackSource = hasResults && profile && !profile->readOnly &&
        kind == quesail::WorkspaceTabKind::Query && !sessionContextChanged && !outcome.sessionClosed;
    const bool hasEditablePrimary = canTrackSource && outcome.result.error.isEmpty() && !outcome.result.cancelled &&
        ((outcome.resultDataSources.isEmpty() && outcome.dataSource && outcome.dataSource->editableSnapshot) ||
         (!outcome.resultDataSources.isEmpty() && outcome.resultDataSources.first() &&
          outcome.resultDataSources.first()->editableSnapshot));
    QPointer<QWidget> guardedPrimary = hasEditablePrimary ? primaryPage_ : nullptr;
    const bool prevPrimaryUpdates = guardedPrimary ? guardedPrimary->updatesEnabled() : true;
    if (guardedPrimary)
        guardedPrimary->setUpdatesEnabled(false);
    const auto restorePrimaryUpdates = qScopeGuard([guardedPrimary, prevPrimaryUpdates] {
        if (guardedPrimary)
            guardedPrimary->setUpdatesEnabled(prevPrimaryUpdates);
    });
    if (hasResults) {
        resultExportContext = profile ? quesail::ui::exportContext(*profile, outcome.database, schema)
                                      : scriptExportContext();
        resultExportDriver = profile ? profile->driver : quesail::DatabaseKind::SQLite;
        recordResultProfile_ = profile && !profile->readOnly && kind==quesail::WorkspaceTabKind::Query &&
            !outcome.result.cancelled && outcome.result.error.isEmpty() ? profile->id : QString{};
        showResults(outcome);
    }
    updateCommitMode(outcome.transactionState,
                     profile && quesail::isMySqlFamily(profile->driver) &&
                     outcome.transactionAction == quesail::TransactionAction::None);
    if (hasResults && !canTrackSource) {
        for (auto *page : resultPages()) {
            page->dataSource.reset();
            page->pendingDataSource.reset();
        }
    }
    if (canTrackSource && outcome.resultDataSources.isEmpty() && primaryPage_)
        primaryPage_->dataSource = outcome.dataSource;
    updateResultColumnActions();
    if (canTrackSource && primaryPage_ && primaryPage_->dataSource &&
        primaryPage_->dataSource->editableSnapshot &&
        outcome.result.error.isEmpty() && !outcome.result.cancelled)
        emit autoEditResultRequested(*primaryPage_->dataSource, primaryPage_);
    if (query && outcome.executedStatements > 1)
        messages->appendPlainText(quesail::trText(QString("已执行 %1 条语句 · %2 个结果"))
            .arg(outcome.executedStatements).arg(outcome.results.size()));
    if (query && outcome.sessionClosed)
        messages->appendPlainText("此查询会话已关闭；未提交事务已终止。提交时断线的结果请重新查询确认。");
}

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
    }
}

void QueryPane::startReadingScript() {
    if (pendingReadPath_.isEmpty() || loadingScript_)
        return;
    loadingScript_ = true;
    const auto path = std::exchange(pendingReadPath_, {});
    updateScriptPolicy("正在读取 SQL 文件…");
    auto *task = new ScriptReadTask;
    task->path = path;
    task->deliveryThread = thread();
    task->editorFont = editor->font();
    task->editorTextOptions = editor->document()->defaultTextOption();
    task->editorTextOptions.setWrapMode(QTextOption::NoWrap);
    if (!draftId_.isEmpty())
        task->byteLimit = draftByteLimit;
    const auto lifetime = connect(this, &QObject::destroyed, [flag = task->canceled] { flag->store(true); });
    connect(task, &ScriptReadTask::previewReady, this, [this](const QString &prefix) {
        editor->setLineWrapMode(QPlainTextEdit::NoWrap);
        editor->setPlainText(prefix);
        updateScriptPolicy("已显示文件开头 · 正在后台装入全文，完成后可编辑");
    }, Qt::QueuedConnection);
    connect(task, &ScriptReadTask::finished, this, [this, result = task->result, lifetime] {
        disconnect(lifetime);
        if (!result->error.isEmpty()) {
            loadingScript_ = false;
            updateScriptPolicy((editor->document()->isEmpty() ? QString("SQL 文件未能打开 · ")
                                                             : QString("仅预览文件开头 · ")) + result->error);
            return;
        }
        if (result->prepared) {
            if (draftId_.isEmpty())
                script = std::move(result->document);
            editor->installLargeDocument(result->prepared.release());
            finishScriptLoad();
        } else if (draftId_.isEmpty()) {
            setScriptDocument(result->document);
        } else {
            editor->setPlainText(result->document.text);
            finishScriptLoad();
        }
    }, Qt::QueuedConnection);
    scriptReadPool().start(task);
}

void QueryPane::restoreScriptState(const QJsonObject &state) {
    const auto file = state["file"].toObject();
    script.path = file["path"].toString();
    script.text = editor->toPlainText();
    script.fingerprint = QByteArray::fromBase64(file["fingerprint"].toString().toLatin1());
    script.encoding = static_cast<quesail::ScriptEncoding>(std::clamp(file["encoding"].toInt(), 0, 3));
    script.crlf = file["crlf"].toBool();
    editor->document()->setModified(file["modified"].toBool());
    emit documentChanged();
}

QString QueryPane::reusableDraft() const {
    if (!scriptReady() || (needsExternalDraft() && editor->document()->revision() == draftRevision_))
        return draftId_;
    return {};
}

bool QueryPane::externalScriptState() const {
    return editor->largeDocument() || !scriptReady();
}

bool QueryPane::needsExternalDraft() const {
    return scriptReady() && editor->largeDocument() && (dirty() || script.path.isEmpty());
}

QJsonObject QueryPane::sessionState() const {
    if (property("mysqlEventList").toBool())
        return {{"kind", "mysqlEventList"}, {"profileId", profileId}, {"database", database}, {"schema", schema}};
    QJsonObject state{
        {"file", QJsonObject{{"path", script.path},
                             {"fingerprint", QString::fromLatin1(script.fingerprint.toBase64())},
                             {"encoding", static_cast<int>(script.encoding)},
                             {"crlf", script.crlf}, {"modified", dirty()}}},
        {"resultLayout", resultSplitter->orientation() == Qt::Horizontal ? "beside" : "below"},
        {"editorFocus", editorFocus}, {"outlineOpen", editorArea_->outlineOpen()},
        {"autoCommit", requestedAutoCommit()},
        {"kind", kind == quesail::WorkspaceTabKind::Preview ? "preview" :
                 kind == quesail::WorkspaceTabKind::Definition ? "definition" : "query"},
        {"profileId", profileId}, {"database", database}, {"schema", schema},
        {"rowLimit", limit->currentData().toInt()}};
    if (externalScriptState()) {
        state["externalSql"] = true;
        if (const auto draft = reusableDraft(); !draft.isEmpty())
            state["draft"] = draft;
    } else {
        state["sql"] = editor->textSnapshot();
    }
    return state;
}
quesail::ui::ExportContext QueryPane::scriptExportContext() const {
    auto context = selectedExportContext;
    context.connection = connection->itemText(connection->findData(profileId));
    return context;
}
bool QueryPane::saveSqlFile(bool saveAs) {
    if (kind != quesail::WorkspaceTabKind::Query || !scriptReady() || savingScript_)
        return false;
    const QScopedValueRollback<bool> saving(savingScript_, true);
    auto path = script.path;
    const bool chosen = saveAs || path.isEmpty();
    if (chosen) {
        path = quesail::ui::chooseExportFile(this, "保存 SQL 文件", scriptExportContext(),
            "查询脚本", "SQL 文件 (*.sql);;所有文件 (*)");
        if (path.isEmpty())
            return false;
    }
    const auto revision = editor->document()->revision();
    const auto text = editor->toPlainText();
    const auto original = script;
    const bool large = editor->largeDocument();
    const auto save = [&](bool allowChanged) {
        quesail::ScriptDocument saved;
        const auto write = [&] {
            saved = quesail::writeScriptDocument(original, path, text, allowChanged, quesail::editableScriptBytes);
            if (large)
                saved.text.clear();
        };
        if (large)
            runWorkspaceDiskWrite(write);
        else
            write();
        return saved;
    };
    try {
        try {
            script = save(chosen);
        } catch (const quesail::ScriptConflict &) {
            if (quesail::ui::MessageDialog::question(this, "SQL 文件已改变",
                    "磁盘上的文件已被其他程序修改或删除。是否用当前编辑内容覆盖？",
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
                return false;
            script = save(true);
        }
        if (editor->document()->revision() == revision)
            editor->document()->setModified(false);
        emit documentChanged();
        return true;
    } catch (const std::exception &error) {
        quesail::ui::MessageDialog::warning(this, "保存 SQL 失败", QString::fromUtf8(error.what()));
        return false;
    }
}

#include "query_pane.moc"
