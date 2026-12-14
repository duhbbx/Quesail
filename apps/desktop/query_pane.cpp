#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/metadata_cache.hpp"
#include "query_pane.hpp"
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
#include "message_dialog.hpp"
#include <QActionGroup>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QScrollBar>
#include <QSettings>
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

// The splitter attaches comments after a semicolon to the following
// statement. Keep the caret on the preceding statement while it is in
// whitespace or a comment on the terminator line, up to the next SQL token.
bool onStatementTail(std::string_view source, std::size_t end, std::size_t caret,
                     quesail::sql::Dialect dialect) {
    if (end >= caret || source[end] != ';') return false;
    const auto tail = source.substr(end + 1);
    const auto pos = caret - end - 1;
    const auto first = tail.find_first_not_of(" \t");
    if (first > pos) return true;
    if (tail[first] == '\r' || tail[first] == '\n') return first == pos;
    if (tail[first] != '-' && tail[first] != '#' && tail[first] != '/') return false;
    const auto line = tail.substr(0, tail.find_first_of("\r\n"));
    if (pos > line.size()) return false;
    // Use the dialect lexer so e.g. MySQL --5 isn't treated as a comment.
    const auto tokens = quesail::sql::lex(line, dialect);
    return std::none_of(tokens.tokens.begin(), tokens.tokens.end(), [pos](const auto &token) {
        return token.begin <= pos && token.kind != quesail::sql::TokenKind::Comment;
    });
}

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
    // Diagnostics finish asynchronously. Keep the current INSERT position
    // visible and restore the most recent check when the cursor leaves it.
    checkStatus_->setTextFormat(Qt::PlainText);
    currentCheckMessage_ = checkStatus_->text();
    refreshCheckStatus_ = [this] {
        static constexpr const char *kHelp =
            "本地实时语法检查，不连接数据库。红色波浪线标出语法错误或当前目录中的对象问题。琥珀色波浪线标出警告和检查说明。悬停可查看具体原因。元数据同步后参与检查；过期 / 不完整缓存不能断言对象不存在，完整类型与权限仍由服务器校验。";
        const QString help = quesail::trText(QString::fromUtf8(kHelp));
        const QString translatedMsg = quesail::trText(currentCheckMessage_);
        const QString translatedHint = quesail::trText(insertColumnHint_);
        const QString full = translatedHint.isEmpty() ? translatedMsg : translatedHint;
        checkStatus_->setProperty("_fullStatusText", full);
        const int cap = checkStatus_->maximumWidth() > 0 && checkStatus_->maximumWidth() < QWIDGETSIZE_MAX
                            ? checkStatus_->maximumWidth()
                            : 460;
        checkStatus_->setText(checkStatus_->fontMetrics().elidedText(full, Qt::ElideRight, cap));
        checkStatus_->setToolTip(translatedHint.isEmpty()
            ? (full.isEmpty() ? help : QStringLiteral("<qt>%1<br/><br/>%2</qt>").arg(full.toHtmlEscaped(), help.toHtmlEscaped()))
            : QStringLiteral("<qt>%1<br/>%2<br/><br/>%3</qt>").arg(translatedHint.toHtmlEscaped(),
                translatedMsg.toHtmlEscaped(), help.toHtmlEscaped()));
    };
    connect(editor, &SqlEditor::diagnosticStatusChanged, checkStatus_, [this](const QString &text) {
        currentCheckMessage_ = text;
        if (refreshCheckStatus_)
            refreshCheckStatus_();
    });
    connect(editor, &SqlEditor::insertPairHintChanged, checkStatus_, [this](const QString &hint) {
        insertColumnHint_ = hint;
        if (refreshCheckStatus_)
            refreshCheckStatus_();
    });

    resultTabs->tabBar()->setExpanding(false);
    resultTabs->tabBar()->setUsesScrollButtons(true);
    resultTabs->tabBar()->installEventFilter(new TabWheelScrollFilter(resultTabs->tabBar()));
    connect(resultTabs, &QTabWidget::currentChanged, this,
            [this] { materializeResultPage(); });
    connect(resultTabs->tabBar(), &QTabBar::tabBarDoubleClicked, this,
            &QueryPane::renameResultTab);
    const auto refreshResultModelView = [this] {
        if (resultEditor_ && !hasResultEdits() && !committingResultEdits() &&
            dataSource_ && dataSource_->editableSnapshot) {
            const auto target = *dataSource_;
            closeCleanResultEditor();
            emit autoEditResultRequested(target);
        }
    };
    connect(model, &QAbstractItemModel::layoutChanged, this, refreshResultModelView);
    connect(model, &QAbstractItemModel::modelReset, this, refreshResultModelView);
    if (resultFilterColumn_ && resultFilterOp_ && resultFilterValue_) {
        rebuildResultFilterOperatorItems();
        connect(resultFilterColumn_, QOverload<int>::of(&QComboBox::activated), this, [this](int) {
            const int col = resultFilterColumn_->currentData().toInt();
            if (col >= 0 && static_cast<quesail::DataFilter>(resultFilterOp_->currentData().toInt()) == quesail::DataFilter::None) {
                if (const int idx = resultFilterOp_->findData(int(DataPane::defaultFilterOperator())); idx >= 0)
                    resultFilterOp_->setCurrentIndex(idx);
                if (resultFilterValue_->isEnabled())
                    resultFilterValue_->setFocus();
            }
            updateResultColumnActions();
        });
        connect(resultFilterOp_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
            updateResultColumnActions();
        });
        connect(resultFilterOp_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
            quesail::ui::ContextMenu menu(resultFilterOp_);
            auto* defaultMenu = menu.addMenu(QStringLiteral("设为默认筛选条件"));
            const auto currentDefault = DataPane::defaultFilterOperator();
            for (const auto& [label, op] : DataPane::orderedFilterOperations()) {
                auto* act = defaultMenu->addAction(label, this, [this, op] {
                    DataPane::setDefaultFilterOperator(op);
                    rebuildResultFilterOperatorItems();
                });
                act->setCheckable(true);
                act->setChecked(op == currentDefault);
            }
            menu.execAt(resultFilterOp_->mapToGlobal(pos), resultFilterOp_);
        });
        connect(resultFilterValue_, &QLineEdit::returnPressed, this, &QueryPane::applyInlineResultFilter);
        connect(resultFilterApply_, &QToolButton::clicked, this, &QueryPane::applyInlineResultFilter);
        connect(resultFilterClear_, &QToolButton::clicked, this, &QueryPane::clearInlineResultFilter);
        connect(resultSortColumn_, QOverload<int>::of(&QComboBox::activated), this, &QueryPane::applyInlineResultSort);
        connect(resultSortDirection_, QOverload<int>::of(&QComboBox::activated), this, &QueryPane::applyInlineResultSort);
        connect(resultAdvancedCriteria_, &QToolButton::clicked, this, [this] {
            if (resultFilter_)
                resultFilter_->click();
        });
        connect(resultFilterHistory_, &QToolButton::clicked, this, [this] {
            using Icon = quesail::ui::QuickActionIcon;
            auto* grid = activeResultGrid();
            const QString key = resultFilterHistoryKey(grid);
            const auto history = DataPane::loadFilterHistory(key);
            quesail::ui::ContextMenu menu(this);
            if (history.isEmpty()) {
                auto* emptyAct = menu.addAction(QStringLiteral("暂无筛选历史"));
                emptyAct->setEnabled(false);
            } else {
                for (const auto& entry : history) {
                    const QString opText = DataPane::filterOperatorLabel(entry.op);
                    const QString caption = entry.value.isEmpty()
                        ? QStringLiteral("%1 · %2").arg(entry.column, opText)
                        : QStringLiteral("%1 · %2 · %3").arg(entry.column, opText, entry.value.left(48));
                    quesail::ui::addIconAction(menu, Icon::Filter, caption, this, [this, entry] {
                        auto* g = activeResultGrid();
                        auto* src = editableSourceModel(g);
                        if (!g || !src)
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
                            applyResultQuickFilter(g, ResultModel::Filter{matchedCol, *mapped, entry.value});
                    });
                }
                menu.addSeparator();
                quesail::ui::addIconAction(menu, Icon::Erase, QStringLiteral("清空筛选历史"), this, [key] {
                    DataPane::clearFilterHistory(key);
                });
            }
            menu.execAt(resultFilterHistory_->mapToGlobal(QPoint(0, resultFilterHistory_->height())), resultFilterHistory_);
        });
    }
    connect(resultFilter_, &QToolButton::clicked, this, [this] {
        if (resultEditor_ && !hasResultEdits() && !committingResultEdits()) {
            closeCleanResultEditor();
            editResultFilter(*table);
            if (dataSource_ && dataSource_->editableSnapshot && !resultEditor_)
                emit autoEditResultRequested(*dataSource_);
            return;
        }
        if (auto* grid = activeResultGrid()) editResultFilter(*grid);
    });
    connect(resultSort_, &QToolButton::clicked, this, [this] {
        if (resultEditor_ && !hasResultEdits() && !committingResultEdits()) {
            closeCleanResultEditor();
            auto* header = table->horizontalHeader();
            auto column = table->currentIndex().column();
            for (int visual = 0; column < 0 && visual < header->count(); ++visual) {
                const int candidate = header->logicalIndex(visual);
                if (!header->isSectionHidden(candidate)) column = candidate;
            }
            const auto position = resultSort_->mapToGlobal(QPoint(0, resultSort_->height()));
            showResultSortMenu(*table, column, position);
            if (dataSource_ && dataSource_->editableSnapshot && !resultEditor_)
                emit autoEditResultRequested(*dataSource_);
            return;
        }
        auto* grid = activeResultGrid();
        if (!grid) return;
        auto* header = grid->horizontalHeader();
        auto column = grid->currentIndex().column();
        for (int visual = 0; visual < header->count() && column < 0; ++visual) {
            const int candidate = header->logicalIndex(visual);
            if (!header->isSectionHidden(candidate)) column = candidate;
        }
        const auto position = resultSort_->mapToGlobal(QPoint(0, resultSort_->height()));
        showResultSortMenu(*grid, column, position);
    });
    connect(resultColumns_, &QToolButton::clicked, this, [this] {
        if (auto* grid = activeResultGrid())
            quesail::ui::editResultColumns(*grid);
    });
    connect(resultColumnJump_, &QToolButton::clicked, this, [this] {
        if (auto* grid = activeResultGrid())
            quesail::ui::jumpToResultColumn(*grid);
    });
    if (resultInspectorToggle_ && inspectorDrawer_) {
        connect(resultInspectorToggle_, &QToolButton::toggled, this, [this](bool checked) {
            inspectorDrawer_->setVisible(checked);
            if (checked) {
                if (resultBodySplitter_)
                    resultBodySplitter_->setSizes({qMax(400, width() - 340), 340});
                updateSelectionInspector(activeResultGrid());
            }
        });
        connect(inspectorDrawer_, &quesail::ui::CellInspectorDrawer::closeRequested, this, [this] {
            if (resultInspectorToggle_)
                resultInspectorToggle_->setChecked(false);
        });
    }
    if (piiMaskToggle_) {
        connect(piiMaskToggle_, &QToolButton::toggled, this, [this](bool checked) {
            if (applyingMask_ || resultEditor_ || unmaskedPrimaryResult_.columns.isEmpty())
                return;
            const QScopedValueRollback<bool> guard(applyingMask_, true);
            if (checked && piiMaskConfig_.enabled)
                model->setResult(quesail::maskQueryResult(unmaskedPrimaryResult_, piiMaskConfig_));
            else
                model->setResult(unmaskedPrimaryResult_);
            if (chartView && resultTabs->currentWidget() == chartView)
                chartView->setResult(model->displayedResult());
            updateSelectionInspector(activeResultGrid());
        });
    }
    if (pinResultButton_)
        connect(pinResultButton_, &QToolButton::clicked, this, &QueryPane::pinCurrentResult);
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
                const auto formatted = quesail::sql::compiler::formatSql(
                    dialect, bytes.toStdString(), quesail::sql::compiler::FormatStyle{}, options);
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
    if (mongoViewTable_ && mongoViewDocument_ && mongoViewJson_) {
        connect(mongoViewTable_, &QToolButton::clicked, this, [this] { applyMongoViewMode(QStringLiteral("table")); });
        connect(mongoViewDocument_, &QToolButton::clicked, this, [this] { applyMongoViewMode(QStringLiteral("document")); });
        connect(mongoViewJson_, &QToolButton::clicked, this, [this] { applyMongoViewMode(QStringLiteral("json")); });
    }
    if (mongoJsonCopyAll_ && mongoJsonView_) {
        connect(mongoJsonCopyAll_, &QToolButton::clicked, this, [this] {
            QApplication::clipboard()->setText(mongoJsonView_->toPlainText());
        });
    }
    if (mongoJsonFormatBtn_) {
        auto *fmtMenu = new QMenu(mongoJsonFormatBtn_);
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
        mongoJsonFormat_ = static_cast<quesail::MongoJsonFormat>(savedFmt);
        for (const auto &item : formatChoices) {
            auto *act = fmtMenu->addAction(QString::fromUtf8(item.label), this, [this, f = item.fmt] {
                mongoJsonFormat_ = f;
                QSettings s;
                s.setValue(QStringLiteral("queryPane/mongoJsonFormat"), int(f));
                refreshMongoJsonView();
            });
            act->setCheckable(true);
            act->setChecked(item.fmt == mongoJsonFormat_);
            fmtGroup->addAction(act);
        }
        mongoJsonFormatBtn_->setMenu(fmtMenu);
    }
    updateMongoViewControls();
    connect(resultSource_, &QToolButton::clicked, this, [this] {
        if (dataSource_ && resultSource_->isEnabled()) {
            const auto target = *dataSource_;
            emit editSourceTableRequested(target);
        }
    });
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
    connect(exportButton, &QToolButton::clicked, this, [this] {
        QStringList exportComments;
        if (auto* grid = activeResultGrid()) {
            if (auto* data = dynamic_cast<const ResultModel*>(grid->model()))
                exportComments = data->columnComments();
        }
        setProperty("quesailExportColumnComments", exportComments);
        emit exportRequested();
    });
    if (resultLocateSearch_ && resultSearchBar_) {
        connect(resultLocateSearch_, &QToolButton::toggled, this, [this](bool open) {
            resultSearchBar_->setVisible(open);
            if (open) {
                resultSearchInput_->setFocus();
                resultSearchInput_->selectAll();
                updateResultSearchHighlight();
            } else {
                resultSearchInput_->clear();
                updateResultSearchHighlight();
            }
        });
        connect(resultSearchInput_, &QLineEdit::textChanged, this, [this] {
            updateResultSearchHighlight();
        });
        connect(resultSearchInput_, &QLineEdit::returnPressed, this, [this] {
            stepResultSearchMatch(1);
        });
        connect(resultSearchPrev_, &QToolButton::clicked, this, [this] { stepResultSearchMatch(-1); });
        connect(resultSearchNext_, &QToolButton::clicked, this, [this] { stepResultSearchMatch(1); });
        connect(resultSearchClose_, &QToolButton::clicked, this, [this] {
            resultLocateSearch_->setChecked(false);
        });
    }
    connect(explain, &QToolButton::clicked, this, &QueryPane::explainCurrent);
    connect(editor, &SqlEditor::conversionRequested, this,
            &QueryPane::requestConversion);
    connect(editor, &SqlEditor::optimizationRequested, this,
            &QueryPane::requestOptimization);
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
    updateMongoViewControls();
    updateSqlActions();
}

void QueryPane::updateMongoViewControls() {
    const quesail::DatabaseKind effectiveKind =
        statementDriver_ != quesail::DatabaseKind::Unknown ? statementDriver_ : resultExportDriver;
    const bool isMongo = quesail::isMongoFamily(effectiveKind) &&
                         kind != quesail::WorkspaceTabKind::Definition;
    if (mongoViewSwitchBar_)
        mongoViewSwitchBar_->setVisible(isMongo);
    if (!isMongo) {
        if (mongoJsonPanel_)
            mongoJsonPanel_->hide();
        if (resultTabs)
            resultTabs->show();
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
    const QString effective = (mode == QLatin1String("table") ||
                               mode == QLatin1String("document") ||
                               mode == QLatin1String("json"))
        ? mode
        : QStringLiteral("document");
    QSettings settings;
    settings.setValue(QStringLiteral("queryPane/mongoViewMode"), effective);
    if (mongoViewTable_) mongoViewTable_->setChecked(effective == QLatin1String("table"));
    if (mongoViewDocument_) mongoViewDocument_->setChecked(effective == QLatin1String("document"));
    if (mongoViewJson_) mongoViewJson_->setChecked(effective == QLatin1String("json"));

    const quesail::DatabaseKind effectiveKind =
        statementDriver_ != quesail::DatabaseKind::Unknown ? statementDriver_ : resultExportDriver;
    const bool isMongo = quesail::isMongoFamily(effectiveKind) &&
                         kind != quesail::WorkspaceTabKind::Definition;
    const bool jsonActive = isMongo && effective == QLatin1String("json");
    if (mongoJsonPanel_)
        mongoJsonPanel_->setVisible(jsonActive);
    if (resultTabs)
        resultTabs->setVisible(!jsonActive);
    if (effective == QLatin1String("document") || effective == QLatin1String("table")) {
        if (!rawMongoResult_.columns.isEmpty() && model) {
            const quesail::QueryResult nextView = (effective == QLatin1String("table"))
                ? quesail::flattenMongoResultTable(rawMongoResult_)
                : rawMongoResult_;
            unmaskedPrimaryResult_ = nextView;
            model->setResult(nextView);
        }
    }
    if (table) {
        if (effective == QLatin1String("document")) {
            table->setWordWrap(true);
            table->resizeRowsToContents();
        } else if (effective == QLatin1String("table")) {
            table->setWordWrap(false);
        }
    }
    if (jsonActive)
        refreshMongoJsonView();
}

void QueryPane::refreshMongoJsonView() {
    if (!mongoJsonView_ || !mongoJsonStatus_)
        return;
    if (executing) {
        mongoJsonStatus_->setText(QStringLiteral("正在加载文档"));
        mongoJsonView_->setPlainText(QStringLiteral("// 正在查询 MongoDB 文档…"));
        if (mongoJsonCopyAll_)
            mongoJsonCopyAll_->setEnabled(false);
        return;
    }
    if (!lastQueryError_.isEmpty()) {
        mongoJsonStatus_->setText(QStringLiteral("查询失败"));
        mongoJsonView_->setPlainText(lastQueryError_);
        if (mongoJsonCopyAll_)
            mongoJsonCopyAll_->setEnabled(false);
        return;
    }
    const quesail::QueryResult displayed = model ? model->displayedResult() : quesail::QueryResult{};
    if (displayed.rows.isEmpty()) {
        mongoJsonStatus_->setText(QStringLiteral("当前页暂无文档"));
        mongoJsonView_->setPlainText(QStringLiteral("[]"));
        if (mongoJsonCopyAll_)
            mongoJsonCopyAll_->setEnabled(true);
        return;
    }
    bool truncated = false;
    const QString formatted = quesail::formatMongoResultJson(displayed, mongoJsonFormat_, 4 * 1024 * 1024, &truncated);
    mongoJsonView_->setPlainText(formatted);
    mongoJsonStatus_->setText(quesail::trText(QStringLiteral("当前页共 %1 条文档%2"))
        .arg(displayed.rows.size())
        .arg(truncated ? QStringLiteral("（超出 4 MiB 上限已截断）") : QString{}));
    if (mongoJsonCopyAll_)
        mongoJsonCopyAll_->setEnabled(true);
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
    if (piiMaskToggle_) {
        const QScopedValueRollback<bool> guard(applyingMask_, true);
        piiMaskToggle_->setChecked(enabledByDefault);
    }
}

void QueryPane::setPiiMaskingConfig(const quesail::PiiMaskingConfig &config) {
    piiMaskConfig_ = config;
    if (piiMaskToggle_ && piiMaskToggle_->isChecked() && !resultEditor_ && !unmaskedPrimaryResult_.columns.isEmpty()) {
        const QScopedValueRollback<bool> guard(applyingMask_, true);
        model->setResult(config.enabled
                             ? quesail::maskQueryResult(unmaskedPrimaryResult_, piiMaskConfig_)
                             : unmaskedPrimaryResult_);
        updateSelectionInspector(activeResultGrid());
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
                if (g && g == activeResultGrid())
                    updateSelectionInspector(g);
            });
    connect(sel, &QItemSelectionModel::currentChanged, this,
            [this, g = QPointer<QTableView>(grid)](const QModelIndex &, const QModelIndex &) {
                if (g && g == activeResultGrid())
                    updateSelectionInspector(g);
            });
}

void QueryPane::updateSelectionInspector(QTableView *grid) {
    if (!grid || !grid->model() || !grid->selectionModel()) {
        if (selectionSummary_) {
            selectionSummary_->hide();
            selectionSummary_->clear();
        }
        return;
    }
    const auto selected = grid->selectionModel()->selectedIndexes();
    if (selectionSummary_) {
        if (selected.size() <= 1) {
            selectionSummary_->hide();
        } else {
            QVector<QVariant> values;
            const int take = qMin(int(selected.size()), 50000);
            values.reserve(take);
            for (int i = 0; i < take; ++i)
                values.push_back(selected[i].data(Qt::UserRole));
            const auto stats = quesail::computeSelectionSummary(values, 50000);
            if (!stats.formattedStatus.isEmpty()) {
                selectionSummary_->setText(stats.formattedStatus);
                selectionSummary_->show();
            } else {
                selectionSummary_->hide();
            }
        }
    }
    if (inspectorDrawer_ && inspectorDrawer_->isVisible()) {
        const QModelIndex cur = grid->currentIndex().isValid()
                                    ? grid->currentIndex()
                                    : (selected.isEmpty() ? QModelIndex() : selected.first());
        if (!cur.isValid()) {
            inspectorDrawer_->clear();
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
        if (auto *rm = dynamic_cast<ResultModel *>(grid->model())) {
            const auto &types = rm->result().columnTypes;
            if (cur.column() >= 0 && cur.column() < types.size())
                colTypeHint = types[cur.column()];
            colComments = rm->columnComments();
        } else if (auto *dm = dynamic_cast<DataGridModel *>(grid->model())) {
            if (cur.column() >= 0 && cur.column() < dm->schema.columns.size())
                colTypeHint = dm->schema.columns.at(cur.column()).type;
            colComments.reserve(dm->schema.columns.size());
            for (const auto &col : dm->schema.columns)
                colComments.append(col.comment);
        }
        inspectorDrawer_->inspectRow(cols, rowVals, cur.column(), colTypeHint, colComments);
    }
}

void QueryPane::updateEditorContext(const quesail::ConnectionProfile &profile) {
    statementDialect_ = quesail::connectionScriptDialect(profile);
    updateEnvironmentBadge(profile.environment);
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
        (!resultEditor_ || (!hasResultEdits() && !committingResultEdits())) &&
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

QString QueryPane::statementAtCursor(int *documentStart) const {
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
    const auto spans = quesail::sql::splitStatements(source, statementDialect_,
        {quesail::sql::ScriptLimits{}.bytes, quesail::sql::maxQueryStatements});
    if (spans.empty())
        return {};
    const auto offset = std::size_t(sql.left(editor->textCursor().position()).toUtf8().size());
    auto span = std::find_if(spans.begin(), spans.end(), [offset](const auto &entry) {
        return offset <= entry.end;
    });
    if (span != spans.begin() && (span == spans.end() ||
        onStatementTail(source, (span - 1)->end, offset, statementDialect_)))
        --span;
    const auto &current = *span;
    if (documentStart) *documentStart = quesail::ui::editorLength(source.substr(0, current.begin));
    // Use the same dialect-aware source range as script execution. In
    // particular, SQL Server MERGE needs its original semicolon.
    const auto statement = quesail::sql::statementSource(source, current, statementDialect_);
    return QString::fromUtf8(statement.data(), int(statement.size()));
}

void QueryPane::explainCurrent() {
    if (kind != quesail::WorkspaceTabKind::Query ||
        statementDriver_ == quesail::DatabaseKind::Unknown || !allowSqlAction())
        return;

    const auto cursor = editor->textCursor();
    auto sql = cursor.hasSelection() ? editor->selectedSqlOrAll() : QString{};
    int begin = cursor.selectionStart();
    if (sql.trimmed().isEmpty()) {
        try {
            sql = statementAtCursor(&begin);
        } catch (const std::exception &error) {
            emit errorRequested("SQL 无法解释", QString::fromUtf8(error.what()));
            return;
        }
    }
    if (sql.isEmpty()) {
        emit statusRequested("当前位置没有可解释的 SQL");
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

void QueryPane::resetSession() {
    aiEvidence_ = {};
    sessionId = QUuid::createUuid().toString(QUuid::Id128);
    sessionDatabase.clear();
    redisSessionDatabase->clear();
    redisSessionDatabase->hide();
    editor->setRedisKeys({});
    sessionContextChanged = false;
    dataSource_.reset();
    if (resultEditor_) resultEditor_->invalidate();
    updateResultColumnActions();
    transactionState = quesail::TransactionState::Idle;
    executing = false;
    updateTransaction(false);
}

void QueryPane::resetResultDetails() {
    dataSource_.reset();
    unmaskedPrimaryResult_ = {};
    recordResultProfile_.clear();
    if (selectionSummary_) {
        selectionSummary_->hide();
        selectionSummary_->clear();
    }
    if (inspectorDrawer_)
        inspectorDrawer_->clear();
    if (resultFilterColumn_ && resultFilterOp_ && resultFilterValue_ && resultSortColumn_ && resultSortDirection_) {
        const QSignalBlocker b1(resultFilterColumn_), b2(resultFilterOp_), b3(resultFilterValue_),
            b4(resultSortColumn_), b5(resultSortDirection_);
        resultFilterColumn_->setCurrentIndex(0);
        resultFilterOp_->setCurrentIndex(0);
        resultFilterValue_->clear();
        resultSortColumn_->setCurrentIndex(0);
        resultSortDirection_->setCurrentIndex(0);
    }
    closeCleanResultEditor();
    updateResultColumnActions();
    analysisOutcome_ = {};
    analysisPending_ = astPending_ = generatedPending_ = chartPending_ = false;
    astView->reset();
    generatedSql->setSourceSql({});
    if (chartView) {
        chartView->clear();
        resultTabs->setTabVisible(resultTabs->indexOf(chartView), false);
    }
}

QTableView* QueryPane::activeResultGrid() const {
    auto* grid = qobject_cast<QTableView*>(resultTabs->currentWidget());
    return grid && (dynamic_cast<ResultModel*>(grid->model()) || (resultEditor_ && grid == table)) &&
        grid->model()->columnCount() > 0
        ? grid : nullptr;
}

void QueryPane::updateResultColumnActions() {
    const auto* grid = activeResultGrid();
    const auto* data = grid ? dynamic_cast<const ResultModel*>(grid->model()) : nullptr;
    const bool available = data != nullptr;
    const bool cleanInlineEditor = resultEditor_ && grid == table && !hasResultEdits() && !committingResultEdits();
    if (resultEditor_) {
        resultEditor_->setVisible(resultTabs->currentWidget() == table);
        resultEditor_->updateActions();
    }
    if (kind == quesail::WorkspaceTabKind::Query)
        exportButton->setEnabled(!resultEditor_ || cleanInlineEditor);
    if (kind != quesail::WorkspaceTabKind::Query) {
        for (auto* control : {resultFilter_, resultSort_, resultColumns_, resultColumnJump_, exportButton})
            control->setVisible(available);
        exportButton->setEnabled(available && !executing && !previewing_);
    }
    resultFilter_->setEnabled((available || cleanInlineEditor) && !executing && !previewing_);
    if (resultLocateSearch_) {
        resultLocateSearch_->setEnabled((available || (resultEditor_ && grid == table)) && !executing && !previewing_);
        if (resultSearchBar_ && !grid)
            resultSearchBar_->hide();
    }
    resultSort_->setEnabled((available || cleanInlineEditor) && !executing && !previewing_);
    const auto* filterSource = data ? data : (resultEditor_ && grid == table ? model : nullptr);
    resultFilteredRows_->setVisible(filterSource && filterSource->hasFilter() && !previewing_);
    if (filterSource && filterSource->hasFilter())
        resultFilteredRows_->setText(quesail::trText(QString("匹配 %1 / %2 行")).arg(filterSource->rowCount()).arg(filterSource->result().rows.size()));
    resultColumns_->setEnabled(grid != nullptr);
    resultColumnJump_->setEnabled(grid != nullptr);
    if (pinResultButton_)
        pinResultButton_->setEnabled(grid != nullptr && !grid->model()->property("isPinnedSnapshot").toBool());
    const bool hasSource = dataSource_ && resultTabs->currentWidget() == table && (available || resultEditor_);
    resultSource_->setVisible(hasSource && !resultEditor_);
    const bool cachedAutocommit=hasSource && dataSource_->editableSnapshot &&
        transactionState==quesail::TransactionState::Unavailable;
    resultSource_->setEnabled(hasSource && canRun(activity_.exclusiveOperation) && !property("bindingQueryParameters").toBool() &&
        (transactionState==quesail::TransactionState::Idle || cachedAutocommit) && !sessionContextChanged);
    if (hasSource) {
        QStringList location{dataSource_->database};
        if (!dataSource_->schema.isEmpty() && dataSource_->schema != dataSource_->database)
            location << dataSource_->schema;
        location << dataSource_->object;
        resultSource_->setText(dataSource_->editableSnapshot ? QString("编辑结果") : QString("编辑源表"));
        resultSource_->setToolTip((dataSource_->editableSnapshot ? QString("编辑本次结果中的 %1 记录")
            : QString("在新标签页重新读取并编辑 %1")).arg(location.join(" / ")));
    }
    syncResultFilterBar();
}

ResultModel* QueryPane::editableSourceModel(QTableView* grid) const {
    if (!grid)
        return nullptr;
    if (resultEditor_ && grid == table)
        return model;
    return dynamic_cast<ResultModel*>(grid->model());
}

void QueryPane::rebuildResultFilterOperatorItems() {
    if (!resultFilterOp_)
        return;
    const auto previous = resultFilterOp_->count() > 0
        ? resultFilterOp_->currentData()
        : QVariant(int(quesail::DataFilter::None));
    const QSignalBlocker block(resultFilterOp_);
    resultFilterOp_->clear();
    resultFilterOp_->addItem(quesail::trText(QStringLiteral("不筛选")), int(quesail::DataFilter::None));
    QString defaultLabel;
    const auto preferred = DataPane::defaultFilterOperator();
    for (const auto& [label, op] : DataPane::orderedFilterOperations()) {
        const QString trLabel = quesail::trText(label);
        resultFilterOp_->addItem(trLabel, int(op));
        if (op == preferred)
            defaultLabel = trLabel;
    }
    const int idx = resultFilterOp_->findData(previous);
    resultFilterOp_->setCurrentIndex(idx >= 0 ? idx : 0);
    resultFilterOp_->setToolTip(defaultLabel.isEmpty()
        ? quesail::trText(QStringLiteral("右键可设置默认筛选条件"))
        : quesail::trText(QStringLiteral("当前默认筛选条件：%1（右键可修改）")).arg(defaultLabel));
}

QString QueryPane::resultFilterHistoryKey(const QTableView* grid) const {
    if (grid == table && dataSource_ && !dataSource_->object.isEmpty()) {
        return QStringLiteral("queryResult/%1/%2/%3/%4")
            .arg(profileId, dataSource_->database, dataSource_->schema, dataSource_->object);
    }
    const auto* src = editableSourceModel(const_cast<QTableView*>(grid));
    QByteArray sig;
    if (src)
        sig = src->result().columns.join(QLatin1Char('\0')).toUtf8();
    const QString digest = QString::fromLatin1(
        QCryptographicHash::hash(sig, QCryptographicHash::Sha256).toHex().left(16));
    return QStringLiteral("queryResult/%1/%2").arg(profileId, digest);
}

void QueryPane::syncResultFilterBar() {
    if (!resultFilterBar_)
        return;
    auto* grid = activeResultGrid();
    const auto* src = editableSourceModel(grid);
    if (!grid || !src || src->columnCount() == 0) {
        resultFilterBar_->hide();
        return;
    }
    resultFilterBar_->show();
    const bool blockedByEdits = (resultEditor_ && grid == table && (hasResultEdits() || committingResultEdits()));
    const bool interactive = !executing && !previewing_ && !blockedByEdits;
    const bool multiOrWhere = !src->whereFilter().isEmpty() || src->filters().size() > 1;
    const bool multiSort = src->sortColumns().size() > 1;
    const QSignalBlocker bCol(resultFilterColumn_), bOp(resultFilterOp_), bVal(resultFilterValue_),
        bSortCol(resultSortColumn_), bSortDir(resultSortDirection_);

    QHash<QString, int> nameCounts;
    for (int i = 0; i < src->columnCount(); ++i)
        nameCounts[src->headerData(i, Qt::Horizontal, Qt::UserRole).toString()]++;

    const int prevFilterCol = resultFilterColumn_->currentData().toInt();
    const int prevSortCol = resultSortColumn_->currentData().toInt();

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
    bool needRebuildCols = (resultFilterColumn_->count() != src->columnCount() + 1) ||
                           (resultSortColumn_->count() != src->columnCount() + 1) ||
                           (resultFilterColumn_->count() > 0 && resultFilterColumn_->itemText(0) != filterColDefault) ||
                           (resultSortColumn_->count() > 0 && resultSortColumn_->itemText(0) != sortColDefault);
    if (!needRebuildCols) {
        for (int i = 0; i < desiredLabels.size(); ++i) {
            if (resultFilterColumn_->itemText(i + 1) != desiredLabels.at(i)) {
                needRebuildCols = true;
                break;
            }
        }
    }
    if (needRebuildCols) {
        resultFilterColumn_->clear();
        resultFilterColumn_->addItem(filterColDefault, -1);
        resultSortColumn_->clear();
        resultSortColumn_->addItem(sortColDefault, -1);
        for (int i = 0; i < desiredLabels.size(); ++i) {
            resultFilterColumn_->addItem(desiredLabels.at(i), i);
            resultSortColumn_->addItem(desiredLabels.at(i), i);
        }
    }

    if (const auto single = src->filter()) {
        resultFilterColumn_->setCurrentIndex(qMax(0, resultFilterColumn_->findData(single->column)));
        resultFilterOp_->setCurrentIndex(qMax(0, resultFilterOp_->findData(int(toDataFilterOp(single->op)))));
        resultFilterValue_->setText(single->text);
    } else if (!multiOrWhere && src->filters().isEmpty()) {
        if (prevFilterCol >= 0 && prevFilterCol < src->columnCount())
            resultFilterColumn_->setCurrentIndex(qMax(0, resultFilterColumn_->findData(prevFilterCol)));
        else
            resultFilterColumn_->setCurrentIndex(0);
    }

    if (src->sortColumns().size() == 1) {
        resultSortColumn_->setCurrentIndex(qMax(0, resultSortColumn_->findData(src->sortColumns().first().column)));
        resultSortDirection_->setCurrentIndex(src->sortColumns().first().order == Qt::DescendingOrder ? 1 : 0);
    } else if (src->sortColumns().isEmpty()) {
        if (prevSortCol >= 0 && prevSortCol < src->columnCount())
            resultSortColumn_->setCurrentIndex(qMax(0, resultSortColumn_->findData(prevSortCol)));
        else {
            resultSortColumn_->setCurrentIndex(0);
            resultSortDirection_->setCurrentIndex(0);
        }
    }

    const auto selectedOp = static_cast<quesail::DataFilter>(resultFilterOp_->currentData().toInt());
    const bool needsValue = selectedOp != quesail::DataFilter::IsNull &&
                            selectedOp != quesail::DataFilter::IsNotNull;
    resultFilterColumn_->setEnabled(interactive && !multiOrWhere);
    resultFilterOp_->setEnabled(interactive && !multiOrWhere);
    resultFilterValue_->setEnabled(interactive && !multiOrWhere && needsValue);
    resultFilterHistory_->setEnabled(interactive);
    resultFilterApply_->setEnabled(interactive && (!multiOrWhere || !multiSort));
    resultFilterClear_->setEnabled(interactive && src->hasFilter());
    resultSortColumn_->setEnabled(interactive && !multiSort);
    resultSortDirection_->setEnabled(interactive && !multiSort && resultSortColumn_->currentData().toInt() >= 0);
    resultAdvancedCriteria_->setEnabled(interactive);
    if (blockedByEdits) {
        resultFilterBar_->setToolTip(quesail::trText(QStringLiteral("有未提交修改，请先提交或放弃修改后再筛选或排序")));
    } else {
        resultFilterBar_->setToolTip(QString{});
    }
    resultAdvancedCriteria_->setToolTip((multiOrWhere || multiSort)
        ? quesail::trText(QStringLiteral("已应用多条件筛选或排序，点击查看或修改"))
        : quesail::trText(QStringLiteral("设置多条件筛选（AND / OR）、自定义 WHERE 或多列排序")));
}

void QueryPane::applyInlineResultFilter() {
    auto* grid = activeResultGrid();
    auto* src = editableSourceModel(grid);
    if (!grid || !src || executing || previewing_ || hasResultEdits() || committingResultEdits())
        return;

    const int filterCol = resultFilterColumn_->currentData().toInt();
    const auto dfOp = static_cast<quesail::DataFilter>(resultFilterOp_->currentData().toInt());
    const QString filterText = resultFilterValue_->text();
    const int sortCol = resultSortColumn_->currentData().toInt();
    const Qt::SortOrder sortOrder = resultSortDirection_->currentIndex() == 1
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

    const bool canReopen = resultEditor_ && grid == table && dataSource_ && dataSource_->editableSnapshot;
    const auto target = canReopen ? dataSource_ : std::nullopt;
    if (resultEditor_ && grid == table)
        closeCleanResultEditor();

    if (src->whereFilter().isEmpty() && src->filters().size() <= 1)
        src->setFilter(nextFilter);
    if (src->sortColumns().size() <= 1)
        src->setSortColumn(sortCol, sortOrder, false);

    if (target && !resultEditor_)
        emit autoEditResultRequested(*target);
    updateResultColumnActions();
}

void QueryPane::applyInlineResultSort() {
    auto* grid = activeResultGrid();
    auto* src = editableSourceModel(grid);
    if (!grid || !src || executing || previewing_ || hasResultEdits() || committingResultEdits())
        return;
    const int sortCol = resultSortColumn_->currentData().toInt();
    const Qt::SortOrder sortOrder = resultSortDirection_->currentIndex() == 1
        ? Qt::DescendingOrder : Qt::AscendingOrder;

    const bool canReopen = resultEditor_ && grid == table && dataSource_ && dataSource_->editableSnapshot;
    const auto target = canReopen ? dataSource_ : std::nullopt;
    if (resultEditor_ && grid == table)
        closeCleanResultEditor();

    src->setSortColumn(sortCol, sortOrder, false);

    if (target && !resultEditor_)
        emit autoEditResultRequested(*target);
    updateResultColumnActions();
}

void QueryPane::clearInlineResultFilter() {
    if (resultFilterColumn_ && resultFilterOp_ && resultFilterValue_) {
        const QSignalBlocker bCol(resultFilterColumn_), bOp(resultFilterOp_), bVal(resultFilterValue_);
        resultFilterColumn_->setCurrentIndex(0);
        resultFilterOp_->setCurrentIndex(0);
        resultFilterValue_->clear();
    }
    auto* grid = activeResultGrid();
    auto* src = editableSourceModel(grid);
    if (!grid || !src || executing || previewing_ || hasResultEdits() || committingResultEdits())
        return;
    const bool canReopen = resultEditor_ && grid == table && dataSource_ && dataSource_->editableSnapshot;
    const auto target = canReopen ? dataSource_ : std::nullopt;
    if (resultEditor_ && grid == table)
        closeCleanResultEditor();

    src->setFilters({});

    if (target && !resultEditor_)
        emit autoEditResultRequested(*target);
    updateResultColumnActions();
}

void QueryPane::applyResultQuickFilter(QTableView* grid, std::optional<ResultModel::Filter> filter) {
    auto* src = editableSourceModel(grid);
    if (!grid || !src || executing || previewing_ || hasResultEdits() || committingResultEdits())
        return;
    if (filter && filter->column >= 0 && filter->column < src->columnCount()) {
        const auto dfOp = toDataFilterOp(filter->op);
        const QString colName = src->headerData(filter->column, Qt::Horizontal, Qt::UserRole).toString();
        if (!colName.isEmpty() && dfOp != quesail::DataFilter::None)
            DataPane::recordFilterHistory(resultFilterHistoryKey(grid), {colName, dfOp, filter->text});
    }
    const bool canReopen = resultEditor_ && grid == table && dataSource_ && dataSource_->editableSnapshot;
    const auto target = canReopen ? dataSource_ : std::nullopt;
    if (resultEditor_ && grid == table)
        closeCleanResultEditor();
    src->setFilter(filter);
    if (target && !resultEditor_)
        emit autoEditResultRequested(*target);
    updateResultColumnActions();
}

void QueryPane::linkResultColumnToFilterBar(QTableView* grid, int column, const QVariant& initialValue) {
    auto* src = editableSourceModel(grid);
    if (!grid || !src || column < 0 || column >= src->columnCount() ||
        !resultFilterBar_ || !resultFilterColumn_ || !resultFilterOp_ || !resultFilterValue_)
        return;
    syncResultFilterBar();
    const auto preferred = DataPane::defaultFilterOperator();
    {
        const QSignalBlocker bCol(resultFilterColumn_), bOp(resultFilterOp_);
        if (const int colIdx = resultFilterColumn_->findData(column); colIdx >= 0)
            resultFilterColumn_->setCurrentIndex(colIdx);
        if (const int opIdx = resultFilterOp_->findData(int(preferred)); opIdx >= 0)
            resultFilterOp_->setCurrentIndex(opIdx);
    }
    const bool needsVal = preferred != quesail::DataFilter::None &&
                          preferred != quesail::DataFilter::IsNull &&
                          preferred != quesail::DataFilter::IsNotNull;
    if (initialValue.isValid() && !initialValue.isNull() && needsVal)
        resultFilterValue_->setText(initialValue.toString());
    else
        resultFilterValue_->clear();
    resultFilterBar_->show();
    resultFilterValue_->setEnabled(!hasResultEdits() && !committingResultEdits() && needsVal);
    if (resultFilterValue_->isEnabled()) {
        resultFilterValue_->setFocus();
        resultFilterValue_->selectAll();
    } else {
        resultFilterOp_->setFocus();
    }
}

void QueryPane::invalidateResultEditing() {
    dataSource_.reset();
    recordResultProfile_.clear();
    if (resultEditor_) resultEditor_->invalidate();
    updateResultColumnActions();
    emit statusRequested("请重新运行查询，读取最新结果");
}

bool QueryPane::hasResultEdits() const { return resultEditor_ && (resultEditor_->dirty() || table->isEditingCell()); }
bool QueryPane::committingResultEdits() const { return resultEditor_ && resultEditor_->busy(); }

void QueryPane::finishResultCellEditing() {
    if (resultEditor_) resultEditor_->finishCellEditing();
}

void QueryPane::replacePrimaryResultModel(QAbstractItemModel* replacement) {
    const auto header = table->horizontalHeader()->saveState();
    const int row = table->currentIndex().row(), column = table->currentIndex().column();
    auto* vertical = table->verticalScrollBar();
    auto* horizontal = table->horizontalScrollBar();
    const int top = vertical->value(), left = horizontal->value();
    auto* oldSelection = table->selectionModel();
    table->setModel(replacement);
    if (oldSelection && oldSelection->parent() == table) oldSelection->deleteLater();
    table->horizontalHeader()->restoreState(header);
    if (row >= 0 && column >= 0)
        table->setCurrentIndex(replacement->index(row, column));
    hookGridSelection(table);
    vertical->setValue(top);
    horizontal->setValue(left);
}

void QueryPane::closeCleanResultEditor() {
    if (!resultEditor_ || hasResultEdits() || committingResultEdits())
        return;
    finishResultCellEditing();
    auto* closing = std::exchange(resultEditor_, nullptr);
    closing->disconnect(this);
    closing->setObjectName({});
    closing->hide();
    table->setItemDelegate(resultReadDelegate_);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setEnabled(true);
    replacePrimaryResultModel(model);
    closing->deleteLater();
    updateWorkspaceActivity(activity_);
    emit resultEditActivityChanged();
}

void QueryPane::editResultRows(quesail::QueryService& service, const quesail::ConnectionProfile& profile,
                               const quesail::EditableQuerySnapshot& snapshot,
                               std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
                               bool focusGrid) {
    const bool cachedAutocommit = transactionState == quesail::TransactionState::Unavailable;
    if (resultTabs->currentWidget() != table || resultEditor_ ||
        !canRun(activity_.exclusiveOperation) ||
        (transactionState != quesail::TransactionState::Idle && !cachedAutocommit) ||
        sessionContextChanged || property("bindingQueryParameters").toBool() ||
        !dataSource_ || dataSource_->editableSnapshot.get() != &snapshot)
        return;
    resultReadDelegate_ = table->itemDelegate();
    resultEditor_ = new CachedQueryRowsEditor(*table, *model, service, profile, snapshot, std::move(resolveProfile));
    auto* resultLayout = static_cast<QVBoxLayout*>(resultArea->layout());
    const int searchIdx = resultSearchBar_ ? resultLayout->indexOf(resultSearchBar_) : -1;
    resultLayout->insertWidget(searchIdx >= 0 ? searchIdx : 1, resultEditor_);
    replacePrimaryResultModel(resultEditor_->model());
    if (table->horizontalHeader()) {
        const auto& order = model->sortColumns();
        table->horizontalHeader()->setSortIndicatorShown(!order.isEmpty());
        if (!order.isEmpty())
            table->horizontalHeader()->setSortIndicator(order.first().column, order.first().order);
    }
    resultEditor_->attach();
    connect(resultEditor_, &CachedQueryRowsEditor::activityChanged, this, &QueryPane::resultEditActivityChanged);
    connect(resultEditor_->model(), &DataGridModel::pendingChanged, this, [this] {
        updateWorkspaceActivity(activity_);
        updateResultColumnActions();
        emit resultEditActivityChanged();
    });
    connect(resultEditor_->model(), &QAbstractItemModel::dataChanged, this, [this] {
        if (inspectorDrawer_ && inspectorDrawer_->isVisible() && resultTabs->currentWidget() == table)
            updateSelectionInspector(table);
        if (resultLocateSearch_ && resultLocateSearch_->isChecked())
            updateResultSearchHighlight();
    });
    connect(resultEditor_, &CachedQueryRowsEditor::committed, this, [this](const quesail::DataCommitResult&) {
        if (!resultEditor_)
            return;
        if (!unmaskedPrimaryResult_.columns.isEmpty())
            resultEditor_->applyCommittedTo(unmaskedPrimaryResult_);
        auto updated = model->result();
        resultEditor_->applyCommittedTo(updated);
        model->setResultPreservingView(std::move(updated));
    });
    connect(resultEditor_, &CachedQueryRowsEditor::refreshRequested, this, [this] {
        if (!hasResultEdits() && !committingResultEdits() && canRun(activity_.exclusiveOperation))
            emit runRequested();
    });
    connect(resultEditor_, &CachedQueryRowsEditor::openSourceTableRequested, this, [this] {
        if (!dataSource_ || committingResultEdits())
            return;
        if (hasResultEdits()) {
            const auto answer = quesail::ui::MessageDialog::question(
                window(), QStringLiteral("打开表数据页"),
                QStringLiteral("当前结果中有尚未提交的修改，在独立数据页打开不会携带未提交草稿。是否仍要打开？"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (answer != QMessageBox::Yes)
                return;
        }
        emit openSourceDataPaneRequested(*dataSource_);
    });
    connect(resultEditor_, &CachedQueryRowsEditor::closed, this, [this](const QString& status, bool stale) {
        auto* closing = std::exchange(resultEditor_, nullptr);
        closing->setObjectName({});
        closing->hide();
        table->setItemDelegate(resultReadDelegate_);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setEnabled(true);
        replacePrimaryResultModel(model);
        closing->deleteLater();
        if (stale) {
            invalidateResultEditing();
            summary->setWordWrap(true);
            summary->setText(status);
            emit statusRequested(status);
        }
        updateWorkspaceActivity(activity_);
        emit resultEditActivityChanged();
    });
    if (focusGrid) table->setFocus();
    updateWorkspaceActivity(activity_);
    emit resultEditActivityChanged();
}

void QueryPane::setMinimalIdentifierQuoting(bool minimal) {
    minimalQuoting_ = minimal;
    setProperty("quesailMinimalQuoting", minimal);
    if (table)
        table->setProperty("quesailMinimalQuoting", minimal);
    for (auto *tv : findChildren<QTableView *>()) {
        if (auto *grid = dynamic_cast<quesail::ui::ObjectGrid *>(tv))
            grid->setProperty("quesailMinimalQuoting", minimal);
    }
}

void QueryPane::setShowColumnComments(bool show) {
    showColumnComments_ = show;
    if (model)
        model->setShowColumnComments(show);
    for (auto *tv : findChildren<QTableView *>()) {
        if (auto *grid = dynamic_cast<quesail::ui::ObjectGrid *>(tv)) {
            if (auto *rm = dynamic_cast<ResultModel *>(grid->model()))
                rm->setShowColumnComments(show);
        }
    }
}

void QueryPane::prepareResultGrid(quesail::ui::ObjectGrid* grid) {
    if (grid)
        grid->setProperty("quesailMinimalQuoting", minimalQuoting_);
    auto* source = static_cast<ResultModel*>(grid->model());
    if (source)
        source->setShowColumnComments(showColumnComments_);
    quesail::ui::configureResultGrid(grid,[this,source,grid](QMenu& menu,const QModelIndex& index) {
        if (resultEditor_ && grid == table) {
            using Icon = quesail::ui::QuickActionIcon;
            if (index.isValid()) {
                const bool editClean = !hasResultEdits() && !committingResultEdits();
                const int col = index.column();
                const auto* dm = resultEditor_->model();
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
                    clearAct->setEnabled(model && model->hasFilter());
                }
            }
            resultEditor_->appendCellActions(menu, index);
            return;
        }
        if (auto* rm = dynamic_cast<ResultModel*>(grid->model()); rm && index.isValid()) {
            using Icon = quesail::ui::QuickActionIcon;
            menu.addSeparator();
            const int col = index.column();
            const QVariant val = rm->data(index, Qt::UserRole);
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
    connect(header, &QHeaderView::sectionClicked, this, [this, grid, header, source](int column) {
        if (executing || previewing_) return;
        if (grid == table && resultEditor_ && (hasResultEdits() || committingResultEdits())) {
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
        if (resultEditor_ && grid == table) {
            const bool reopen = dataSource_ && dataSource_->editableSnapshot;
            const auto target = reopen ? dataSource_ : std::nullopt;
            closeCleanResultEditor();
            source->setSortColumn(column, nextOrder);
            if (target && !resultEditor_)
                emit autoEditResultRequested(*target);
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
    const auto source = QPointer<ResultModel>(editableSourceModel(&grid));
    if (!source || column >= source->columnCount()) return;
    const bool blockedByEdits = (resultEditor_ && &grid == table && (hasResultEdits() || committingResultEdits()));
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
    const auto applySort = [this, &grid, source](int col, Qt::SortOrder direction, bool append) {
        if (!source || executing || previewing_ || hasResultEdits() || committingResultEdits())
            return;
        const bool reopen = resultEditor_ && &grid == table && dataSource_ && dataSource_->editableSnapshot;
        const auto target = reopen ? dataSource_ : std::nullopt;
        if (resultEditor_ && &grid == table)
            closeCleanResultEditor();
        source->setSortColumn(col, direction, append);
        if (target && !resultEditor_)
            emit autoEditResultRequested(*target);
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
    const auto source = QPointer<ResultModel>(editableSourceModel(&grid));
    if (!source || source->columnCount() == 0) return;
    if (resultEditor_ && &grid == table && (hasResultEdits() || committingResultEdits()))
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
    if (resultEditor_ && &grid == table && (hasResultEdits() || committingResultEdits()))
        return;
    if (resultFilterCancellation_) resultFilterCancellation_->store(true);
    if (!cleared && where && mode->currentIndex() == 1) {
        if (resultEditor_ && &grid == table)
            closeCleanResultEditor();
        auto token = resultFilterCancellation_ = quesail::cancellation();
        auto snapshot = source->result();
        const auto expression = where->toPlainText().trimmed();
        const auto driver = resultExportDriver;
        const QPointer<QueryPane> pane(this);
        emit statusRequested("正在筛选已缓存结果…");
        QThreadPool::globalInstance()->start([pane, source, &grid, snapshot = std::move(snapshot), expression, driver, token, documentColumn] {
            QVector<int> rows;
            QString error;
            try {
                rows = documentColumn>=0 ? quesail::filterCachedDocuments(snapshot,expression,token,documentColumn)
                                      : quesail::filterCachedResult(snapshot,driver,expression,token);
            }
            catch (const std::exception& failure) { error = QString::fromUtf8(failure.what()); }
            QMetaObject::invokeMethod(QCoreApplication::instance(),
                [pane, source, &grid, snapshot, expression, token, rows = std::move(rows), error] {
                    if (!pane || !source || token->load() || pane->executing || pane->previewing_ ||
                        source->result().rows.constData() != snapshot.rows.constData()) return;
                    if (!error.isEmpty()) {
                        emit pane->statusRequested(quesail::trText(QStringLiteral("筛选失败 · %1")).arg(error.left(220)));
                        return;
                    }
                    const auto count = rows.size();
                    const bool reopen = pane->resultEditor_ && &grid == pane->table &&
                                        pane->dataSource_ && pane->dataSource_->editableSnapshot;
                    const auto target = reopen ? pane->dataSource_ : std::nullopt;
                    if (pane->resultEditor_ && &grid == pane->table)
                        pane->closeCleanResultEditor();
                    source->setWhereFilter(expression, rows);
                    if (target && !pane->resultEditor_)
                        emit pane->autoEditResultRequested(*target);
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
    const bool reopen = resultEditor_ && &grid == table && dataSource_ && dataSource_->editableSnapshot;
    const auto target = reopen ? dataSource_ : std::nullopt;
    if (resultEditor_ && &grid == table)
        closeCleanResultEditor();
    source->setFilters(std::move(nextFilters), matchMode->currentIndex() == 1);
    if (target && !resultEditor_)
        emit autoEditResultRequested(*target);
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
    } else if (auto entry = pendingResultGrids_.find(active); entry != pendingResultGrids_.end()) {
        auto *grid = static_cast<quesail::ui::ObjectGrid *>(active);
        auto *data = new ResultModel(grid);
        data->setResult(std::move(entry.value()));
        pendingResultGrids_.erase(entry);
        grid->setModel(data);
        prepareResultGrid(grid);
    }
    updateResultColumnActions();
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
        if (widget == table || widget == messages || widget == analysis || widget == astView ||
            widget == generatedSqlPage_ || widget == planView || widget == chartView ||
            pinnedResultTabs_.contains(widget))
            continue;
        pendingResultGrids_.remove(widget);
        resultTabs->removeTab(i);
        delete widget;
    }
    resultTabs->setTabVisible(resultTabs->indexOf(table), true);
    if (query) {
        planView->setExportContext(resultExportContext);
        planView->setPlan(outcome.explained ? outcome.estimatedPlan : quesail::EstimatedPlan{});
    }
    int count = 0;
    for (const auto &result : outcome.results) {
        if (result.columns.isEmpty())
            continue;
        if (count >= 32)
            break;
        if (count == 0) {
            rawMongoResult_ = quesail::isMongoFamily(statementDriver_) ? result : quesail::QueryResult{};
            quesail::QueryResult baseResult = result;
            if (quesail::isMongoFamily(statementDriver_) && mongoViewTable_ && mongoViewTable_->isChecked())
                baseResult = quesail::flattenMongoResultTable(rawMongoResult_);
            unmaskedPrimaryResult_ = baseResult;
            const auto displayResult = (piiMaskToggle_ && piiMaskToggle_->isChecked() && piiMaskConfig_.enabled && query && !outcome.explained && !previewing_)
                ? quesail::maskQueryResult(baseResult, piiMaskConfig_)
                : baseResult;
            if (previewing_ && !outcome.result.cancelled && outcome.result.error.isEmpty())
                model->finishPreview(displayResult);
            else
                model->setResult(displayResult);
            if (query) {
                const QString primaryTitle = outcome.explained
                    ? quesail::trText(QStringLiteral("执行计划"))
                    : (!customPrimaryResultTitle_.isEmpty()
                           ? customPrimaryResultTitle_
                           : (!result.title.isEmpty() ? result.title : quesail::trText(QStringLiteral("结果 %1")).arg(1)));
                resultTabs->setTabText(resultTabs->indexOf(table), primaryTitle);
            }
        } else {
            auto *grid = new quesail::ui::ObjectGrid;
            grid->setObjectName("resultTable");
            pendingResultGrids_.insert(grid, result);
            const QString tabTitle = !result.title.isEmpty() ? result.title : quesail::trText(QString("结果 %1")).arg(count + 1);
            resultTabs->insertTab(resultTabs->indexOf(messages), grid, tabTitle);
        }
        if (quesail::isGraphDatabase(statementDriver_)) {
            if (auto *graph = neo4jGraphView(result,resultTabs))
                resultTabs->insertTab(resultTabs->indexOf(messages),graph,quesail::trText(QStringLiteral("图结果")));
        }
        ++count;
    }
    if (count == 0) {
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
        resultTabs->setCurrentWidget(table);
    else
        resultTabs->setCurrentWidget(messages);
    if (query && outcome.explained && (outcome.estimatedPlan.complete ||
        (outcome.estimatedPlan.format == "h2-text" && !outcome.estimatedPlan.raw.isEmpty())))
        resultTabs->setCurrentWidget(planView);
    showReturnedDefinition(outcome);
    updateResultTabBar();
    lastQueryError_ = outcome.result.cancelled ? QStringLiteral("查询已停止") : outcome.result.error;
    updateMongoViewControls();
    refreshMongoJsonView();
}

void QueryPane::updateResultTabBar() {
    if (kind == quesail::WorkspaceTabKind::Query) return;
    int visiblePages = 0;
    for (int i = 0; i < resultTabs->count(); ++i)
        visiblePages += resultTabs->isTabVisible(i);
    resultTabs->tabBar()->setVisible(visiblePages > 1);
}

void QueryPane::showQueryPreview(const quesail::QueryResult &batch) {
    if (!executing || kind == quesail::WorkspaceTabKind::Definition)
        return;
    if (!previewing_) {
        if (editorFocus)
            setEditorFocus(false);
        model->setResult(batch);
        previewing_ = true;
        if (kind == quesail::WorkspaceTabKind::Query)
            resultTabs->setTabText(resultTabs->indexOf(table),
                                   !customPrimaryResultTitle_.isEmpty() ? customPrimaryResultTitle_ : QStringLiteral("结果 1"));
        resultTabs->setCurrentWidget(table);
    } else {
        model->appendPreview(batch);
    }
    summary->setText(quesail::trText(QString("正在接收… 已显示 %1 行")).arg(model->rowCount()));
}

qint64 QueryPane::cachedResultBytes() const {
    qint64 total = model->result().cachedBytes + analysisOutcome_.analysis.payloadBytes;
    for (const auto &result : pendingResultGrids_)
        total += result.cachedBytes;
    for (int i = 0; i < resultTabs->count(); ++i)
        if (auto *grid = qobject_cast<QTableView *>(resultTabs->widget(i)); grid && grid != table)
            if (auto *secondary = dynamic_cast<ResultModel *>(grid->model()))
                total += secondary->result().cachedBytes;
    return total;
}

void QueryPane::discardCachedResults() {
    if (resultEditor_) return;
    rawMongoResult_ = {};
    unmaskedPrimaryResult_ = {};
    customPrimaryResultTitle_.clear();
    model->setResult({});
    for (int i = resultTabs->count() - 1; i >= 0; --i) {
        auto *page = resultTabs->widget(i);
        if (page->objectName() != "neo4jGraphResults" && !pinnedResultTabs_.contains(page)) continue;
        pinnedResultTabs_.removeAll(page);
        resultTabs->removeTab(i);
        delete page;
    }
    for (int i = 0; i < resultTabs->count(); ++i)
        if (auto *grid = qobject_cast<QTableView *>(resultTabs->widget(i)); grid && grid != table)
            if (auto *secondary = dynamic_cast<ResultModel *>(grid->model()))
                secondary->setResult({});
    pendingResultGrids_.clear();
    analysis->clear();
    resetResultDetails();
    summary->setText("为释放内存，已清理此标签的缓存结果。可重新执行查询。");
}

void QueryPane::pinCurrentResult() {
    auto *grid = activeResultGrid();
    if (!grid) return;
    quesail::QueryResult snapshot;
    if (auto *rm = dynamic_cast<ResultModel *>(grid->model()))
        snapshot = rm->displayedResult();
    else if (resultEditor_ && grid == table)
        snapshot = resultEditor_->model()->exportResult();
    if (snapshot.columns.isEmpty()) return;
    constexpr int maxPinnedTabs = 8;
    if (pinnedResultTabs_.size() >= maxPinnedTabs) {
        summary->setText(quesail::trText(QString("最多同时固定 %1 个结果快照，请先关闭不需要的固定结果页。")).arg(maxPinnedTabs));
        return;
    }
    auto *pinnedGrid = new quesail::ui::ObjectGrid;
    pinnedGrid->setObjectName("pinnedResultTable");
    pinnedGrid->setProperty("quesailDialect", int(resultExportDriver));
    pinnedGrid->setProperty("quesailMinimalQuoting", minimalQuoting_);
    auto *pinnedModel = new ResultModel(pinnedGrid);
    pinnedModel->setProperty("isPinnedSnapshot", true);
    pinnedModel->setShowColumnComments(showColumnComments_);
    pinnedModel->setResult(std::move(snapshot));
    pinnedGrid->setModel(pinnedModel);
    quesail::ui::configureResultGrid(pinnedGrid, [this, pinnedGrid](QMenu &menu, const QModelIndex &) {
        menu.addSeparator();
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Close, "关闭固定结果", pinnedGrid, [this, pinnedGrid] {
            pinnedResultTabs_.removeAll(pinnedGrid);
            const int idx = resultTabs->indexOf(pinnedGrid);
            if (idx >= 0) resultTabs->removeTab(idx);
            pinnedGrid->deleteLater();
        });
    });
    hookGridSelection(pinnedGrid);
    pinnedGrid->horizontalHeader()->setSortIndicatorShown(true);
    pinnedGrid->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    connect(pinnedGrid->horizontalHeader(), &QHeaderView::sectionClicked, this, [this, pinnedGrid, pinnedModel](int column) {
        if (column < 0 || column >= pinnedModel->columnCount()) return;
        const auto order = pinnedGrid->horizontalHeader()->sortIndicatorSection() == column
            ? pinnedGrid->horizontalHeader()->sortIndicatorOrder() : Qt::AscendingOrder;
        pinnedModel->setSortColumn(column, order, false);
        updateResultColumnActions();
    });
    const QString sourceTitle = resultTabs->tabText(resultTabs->currentIndex());
    const int insertAt = resultTabs->indexOf(messages);
    const int tabIndex = resultTabs->insertTab(insertAt >= 0 ? insertAt : resultTabs->count(),
                                             pinnedGrid,
                                             quesail::trText(QStringLiteral("固定 · %1")).arg(sourceTitle));
    pinnedResultTabs_.append(pinnedGrid);
    resultTabs->setCurrentIndex(tabIndex);
}

void QueryPane::renameResultTab(int index) {
    if (index < 0 || index >= resultTabs->count())
        return;
    QWidget *widget = resultTabs->widget(index);
    if (!widget || widget == messages || widget == analysis || widget == astView ||
        widget == generatedSqlPage_ || widget == planView || widget == chartView)
        return;
    if (widget != table && !pinnedResultTabs_.contains(widget) && !qobject_cast<QTableView *>(widget))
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
    if (widget == table) {
        customPrimaryResultTitle_ = name;
        const QString effective = !name.isEmpty()
            ? name
            : (!unmaskedPrimaryResult_.title.isEmpty() ? unmaskedPrimaryResult_.title : QStringLiteral("结果 1"));
        resultTabs->setTabText(index, effective);
    } else if (!name.isEmpty()) {
        resultTabs->setTabText(index, name);
    }
}

void QueryPane::updateResultSearchHighlight() {
    if (!resultSearchCount_)
        return;
    auto* grid = activeResultGrid();
    auto* rm = grid ? dynamic_cast<ResultModel*>(grid->model()) : nullptr;
    auto* dm = grid ? dynamic_cast<DataGridModel*>(grid->model()) : nullptr;
    const QString query = resultSearchInput_ ? resultSearchInput_->text() : QString{};
    if (!rm && !dm) {
        resultSearchCount_->setText(quesail::trText(QStringLiteral("0 匹配")));
        if (resultSearchPrev_) resultSearchPrev_->setEnabled(false);
        if (resultSearchNext_) resultSearchNext_->setEnabled(false);
        return;
    }
    if (rm) rm->setSearchHighlight(query, false);
    else dm->setSearchHighlight(query, false);
    const auto& matches = rm ? rm->searchMatches() : dm->searchMatches();
    const int curIdx = rm ? rm->currentSearchMatchIndex() : dm->currentSearchMatchIndex();
    if (matches.isEmpty()) {
        resultSearchCount_->setText(quesail::trText(query.isEmpty() ? QStringLiteral("0 匹配") : QStringLiteral("无匹配")));
        if (resultSearchPrev_) resultSearchPrev_->setEnabled(false);
        if (resultSearchNext_) resultSearchNext_->setEnabled(false);
        return;
    }
    resultSearchCount_->setText(QStringLiteral("%1 / %2").arg(curIdx + 1).arg(matches.size()));
    if (resultSearchPrev_) resultSearchPrev_->setEnabled(true);
    if (resultSearchNext_) resultSearchNext_->setEnabled(true);
    if (curIdx >= 0 && curIdx < matches.size()) {
        const auto m = matches.at(curIdx);
        const QModelIndex idx = grid->model()->index(m.row, m.column);
        if (idx.isValid()) {
            grid->setCurrentIndex(idx);
            grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
        }
    }
}

void QueryPane::stepResultSearchMatch(int delta) {
    auto* grid = activeResultGrid();
    auto* rm = grid ? dynamic_cast<ResultModel*>(grid->model()) : nullptr;
    auto* dm = grid ? dynamic_cast<DataGridModel*>(grid->model()) : nullptr;
    if ((!rm && !dm) || !resultSearchCount_)
        return;
    const auto next = rm ? rm->navigateSearchMatch(delta) : dm->navigateSearchMatch(delta);
    if (!next)
        return;
    const auto& matches = rm ? rm->searchMatches() : dm->searchMatches();
    const int curIdx = rm ? rm->currentSearchMatchIndex() : dm->currentSearchMatchIndex();
    resultSearchCount_->setText(QStringLiteral("%1 / %2").arg(curIdx + 1).arg(matches.size()));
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
    if (mongoJsonPanel_ && mongoJsonPanel_->isVisible())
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
        if (onlyDefinition && outcome.results.size() <= 1)
            resultTabs->setTabVisible(resultTabs->indexOf(table), false);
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
        messages->appendOutcome(summaryText, !outcome.result.cancelled && !outcome.result.error.isEmpty());
    } else {
        summary->setWordWrap(!outcome.result.error.isEmpty());
    }
    if (hasResults)
        summary->setText(query && !outcome.result.cancelled && !outcome.result.error.isEmpty() ? QString{} : summaryText);
    if (hasResults) {
        resultExportContext = profile ? quesail::ui::exportContext(*profile, outcome.database, schema)
                                      : scriptExportContext();
        resultExportDriver = profile ? profile->driver : quesail::DatabaseKind::SQLite;
        recordResultProfile_ = profile && !profile->readOnly && kind==quesail::WorkspaceTabKind::Query &&
            !outcome.result.cancelled && outcome.result.error.isEmpty() ? profile->id : QString{};
        showResults(outcome);
    }
    transactionState = outcome.transactionState;
    if (hasResults)
        dataSource_ = profile && !profile->readOnly && kind == quesail::WorkspaceTabKind::Query &&
            !sessionContextChanged && !outcome.sessionClosed ? outcome.dataSource : std::nullopt;
    updateResultColumnActions();
    if (hasResults && dataSource_ && dataSource_->editableSnapshot &&
        outcome.result.error.isEmpty() && !outcome.result.cancelled)
        emit autoEditResultRequested(*dataSource_);
    if (transactionState == quesail::TransactionState::Active ||
        transactionState == quesail::TransactionState::Failed) {
        const QSignalBlocker blocker(autoCommit);
        autoCommit->setChecked(false);
    }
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
            if (table) {
                const int idx = resultTabs->indexOf(table);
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
        rebuildResultFilterOperatorItems();
        if (resultSortDirection_ && resultSortDirection_->count() >= 2) {
            resultSortDirection_->setItemText(0, quesail::trText(QStringLiteral("升序")));
            resultSortDirection_->setItemText(1, quesail::trText(QStringLiteral("降序")));
        }
        syncResultFilterBar();
        if (transactionStatus)
            updateTransaction(stop && stop->isEnabled());
        if (refreshCheckStatus_)
            refreshCheckStatus_();
        if (analysis && !analysisPending_ && analysisOutcome_.analysis.totalStatements > 0)
            analysis->setPlainText(quesail::queryAnalysisText(analysisOutcome_));
        if (astView && !astPending_ && analysisOutcome_.analysis.totalStatements > 0)
            astView->setReport(analysisOutcome_.analysis);
        if (generatedSql && !generatedPending_ && !analysisOutcome_.analysis.statements.isEmpty())
            renderGeneratedSql();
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
        {"autoCommit", autoCommit->isChecked()},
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
