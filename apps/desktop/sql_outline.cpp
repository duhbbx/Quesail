#include "sql_outline.hpp"
#include "sql_document_snapshot.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "editor_offsets.hpp"
#include "theme_style.hpp"
#include "ui_motion.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QRunnable>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QSet>
#include <QSignalBlocker>
#include <QToolButton>
#include <QTreeWidgetItemIterator>
#include <QTextBlock>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <QVBoxLayout>
#include <chrono>
#include <functional>
#include <limits>

namespace sc = quesail::sql::compiler;

namespace {
constexpr int outlineBytes = 1024 * 1024;
constexpr int outlineNodes = 2000;
enum ItemRole { BeginRole = Qt::UserRole, EndRole, KeyRole };

struct OutlineResult {
    sc::SqlOutline outline;
    QVector<int> offsets;
    std::shared_ptr<const sc::SqlOutline> sharedOutline;
    std::shared_ptr<const QVector<int>> sharedOffsets;
};

class OutlineTask final : public QObject, public QRunnable {
    Q_OBJECT
public:
    QString source;
    sc::Dialect dialect;
    sc::SqlExtension extension = sc::SqlExtension::None;
    SqlDocumentSnapshotPtr docSnapshot;
    std::shared_ptr<std::atomic_bool> cancel;
    std::shared_ptr<OutlineResult> result = std::make_shared<OutlineResult>();

    void run() override {
        try {
            const bool useDocSnap = docSnapshot &&
                                    docSnapshot->dialect() == dialect &&
                                    docSnapshot->extension() == extension &&
                                    docSnapshot->text() == source;
            const QByteArray bytes = useDocSnap ? docSnapshot->utf8() : source.toUtf8();
            if (bytes.size() > outlineBytes) {
                result->outline.truncated = true;
            } else if (!cancel->load()) {
                sc::LanguageOptions options;
                options.extension = useDocSnap ? docSnapshot->extension() : extension;
                if (useDocSnap)
                    static_cast<sc::ServerVersionOptions &>(options) = docSnapshot->versions();
                options.limits.sourceBytes = outlineBytes;
                options.limits.nodes = outlineNodes;
                options.limits.tokens = 60000;
                options.limits.nesting = 40;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(450);
                options.shouldStop = [flag = cancel, deadline] {
                    return flag->load() || std::chrono::steady_clock::now() >= deadline;
                };
                if (useDocSnap) {
                    result->sharedOutline = docSnapshot->outline(options);
                    if (!cancel->load() && result->sharedOutline && !result->sharedOutline->roots.empty()) {
                        result->sharedOffsets = docSnapshot->utf16Offsets();
                    }
                } else {
                    result->outline = sc::outlineSql(dialect, bytes.toStdString(), options);
                    if (!cancel->load() && !result->outline.roots.empty()) {
                        result->offsets.resize(bytes.size() + 1);
                        int utf16 = 0;
                        for (int i = 0; i < bytes.size(); ++i) {
                            const auto lead = static_cast<unsigned char>(bytes[i]);
                            result->offsets[i] = utf16;
                            if ((lead & 0xc0) != 0x80) utf16 += lead >= 0xf0 ? 2 : 1;
                        }
                        result->offsets[bytes.size()] = utf16;
                    }
                }
            }
        } catch (const std::exception &) {
            result->sharedOutline.reset();
            result->sharedOffsets.reset();
            result->outline = {};
            result->outline.partial = true;
        } catch (...) {
            result->sharedOutline.reset();
            result->sharedOffsets.reset();
            result->outline = {};
            result->outline.partial = true;
        }
        emit finished();
    }
signals:
    void finished();
};

QThreadPool &outlinePool() {
    static auto pool = [] {
        auto threads = std::make_unique<QThreadPool>();
        threads->setMaxThreadCount(2);
        threads->setStackSize(quesail::sql::compiler::workerStackBytes);
        return threads;
    }();
    return *pool;
}

void expandedKeys(QTreeWidgetItem &item, QSet<QString> &keys) {
    for (int i = 0; i < item.childCount(); ++i) {
        auto *child = item.child(i);
        if (child->isExpanded()) keys.insert(child->data(0, KeyRole).toString());
        expandedKeys(*child, keys);
    }
}

void populateTree(QTreeWidgetItem &parent, const std::vector<sc::SqlOutlineNode> &nodes,
                  const QVector<int> &offsets, const QTextDocument &document,
                  const QString &prefix, const QSet<QString> &expanded, int depth, bool first) {
    QHash<QString, int> repetitions;
    for (const auto &node : nodes) {
        if (node.range.begin >= node.range.end || node.range.end >= std::size_t(offsets.size()))
            continue;
        const int begin = offsets[int(node.range.begin)], end = offsets[int(node.range.end)];
        const auto label = QString::fromStdString(node.label).simplified();
        const auto key = prefix + "/" + label + "#" + QString::number(repetitions[label]++);
        auto *item = new QTreeWidgetItem(&parent, {label});
        item->setData(0, BeginRole, begin);
        item->setData(0, EndRole, end);
        item->setData(0, KeyRole, key);
        item->setToolTip(0, quesail::trText(QString("第 %1 行 · %2"))
            .arg(document.findBlock(begin).blockNumber() + 1)
            .arg(node.recovered ? QString("已识别的结构") : QString("点击定位并选中 SQL")));
        populateTree(*item, node.children, offsets, document, key, expanded, depth + 1, first);
        if (item->childCount() && ((first && depth <= 2) || expanded.contains(key)))
            item->setExpanded(true);
    }
}
} // namespace

SqlEditorArea::SqlEditorArea(SqlEditor *editor, QToolButton *outlineToggle, bool open, QWidget *parent)
    : QSplitter(Qt::Horizontal, parent), editor_(editor), toggle_(outlineToggle),
      outline_(new QWidget(this)), tree_(new quesail::ui::ObjectTree(outline_)),
      status_(new QLabel(outline_)) {
    setObjectName("sqlEditorArea");
    setChildrenCollapsible(false);
    outline_->setObjectName("sqlOutline");
    outline_->setMinimumWidth(156);
    auto *layout = new QVBoxLayout(outline_);
    layout->setContentsMargins(6, 5, 6, 4);
    layout->setSpacing(4);
    auto *headerRow = new QHBoxLayout;
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(2);
    auto *title = new QLabel("SQL 结构", outline_);
    title->setObjectName("sectionTitle");
    headerRow->addWidget(title);
    headerRow->addStretch(1);
    auto makeHeaderIconBtn = [this](const QString &objName, quesail::ui::QuickActionIcon icon, const QString &labelKey) {
        auto *btn = new quesail::ui::Button({}, objName, icon, outline_);
        btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        btn->setAutoRaise(true);
        btn->setFixedSize(22, 22);
        btn->setIconSize(QSize(14, 14));
        const QString tip = quesail::trText(labelKey);
        btn->setToolTip(tip);
        btn->setAccessibleName(tip);
        btn->setEnabled(false);
        return btn;
    };
    expandAllBtn_ = makeHeaderIconBtn(QStringLiteral("sqlOutlineExpandAll"), quesail::ui::QuickActionIcon::Unfold, QStringLiteral("展开全部"));
    collapseAllBtn_ = makeHeaderIconBtn(QStringLiteral("sqlOutlineCollapseAll"), quesail::ui::QuickActionIcon::Fold, QStringLiteral("折叠全部"));
    headerRow->addWidget(expandAllBtn_);
    headerRow->addWidget(collapseAllBtn_);
    layout->addLayout(headerRow);
    connect(expandAllBtn_, &QToolButton::clicked, this, [this] {
        if (tree_ && tree_->isEnabled())
            tree_->expandAll();
    });
    connect(collapseAllBtn_, &QToolButton::clicked, this, [this] {
        if (tree_ && tree_->isEnabled())
            tree_->collapseAll();
    });
    tree_->setObjectName("sqlOutlineTree");
    tree_->setAccessibleName("SQL 结构导航");
    tree_->setHeaderHidden(true);
    tree_->setUniformRowHeights(true);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setMinimumWidth(0);
    tree_->setMouseTracking(true);
    tree_->viewport()->setMouseTracking(true);
    tree_->viewport()->installEventFilter(this);
    layout->addWidget(tree_, 1);
    status_->setObjectName("sqlOutlineStatus");
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    layout->addWidget(status_);
    addWidget(outline_);
    editorContainer_ = new QWidget(this);
    editorContainer_->setObjectName("sqlEditorContainer");
    auto *editorBox = new QVBoxLayout(editorContainer_);
    editorBox->setContentsMargins(0, 0, 0, 0);
    editorBox->setSpacing(0);
    editorBox->addWidget(editor_, 1);
    breadcrumbsBar_ = new QWidget(editorContainer_);
    breadcrumbsBar_->setObjectName("sqlBreadcrumbsBar");
    breadcrumbsBar_->setAttribute(Qt::WA_StyledBackground, true);
    breadcrumbsBar_->setFixedHeight(24);
    auto *crumbLayout = new QHBoxLayout(breadcrumbsBar_);
    crumbLayout->setContentsMargins(8, 1, 8, 1);
    crumbLayout->setSpacing(2);
    crumbLayout->addStretch(1);
    breadcrumbsEnabled_ = false;
    editorBox->addWidget(breadcrumbsBar_);
    breadcrumbsBar_->setVisible(false);
    addWidget(editorContainer_);
    setStretchFactor(0, 0);
    setStretchFactor(1, 1);
    setSizes({226, 650});

    breadcrumbDebounce_.setSingleShot(true);
    connect(&breadcrumbDebounce_, &QTimer::timeout, this, &SqlEditorArea::refreshBreadcrumbsNow);
    cursorSyncDebounce_.setSingleShot(true);
    connect(&cursorSyncDebounce_, &QTimer::timeout, this, &SqlEditorArea::syncOutlineSelectionToCursor);
    connect(editor_, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        scheduleBreadcrumbs();
        scheduleOutlineCursorSync();
    });
    connect(editor_, &QPlainTextEdit::selectionChanged, this, &SqlEditorArea::scheduleOutlineCursorSync);
    connect(editor_, &SqlEditor::highlightDialectChanged, this, &SqlEditorArea::scheduleBreadcrumbs);
    connect(editor_, &SqlEditor::largeDocumentChanged, this, &SqlEditorArea::scheduleBreadcrumbs);
    quesail::ui::bindThemeRefresh(this, [this] {
        refreshBreadcrumbsNow();
        if (expandAllBtn_)
            expandAllBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Unfold, false));
        if (collapseAllBtn_)
            collapseAllBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Fold, false));
    });

    toggle_->setCheckable(true);
    toggle_->setToolTip("显示或隐藏当前编辑器的 SQL 结构导航");
    connect(toggle_, &QToolButton::toggled, this, &SqlEditorArea::setOutlineOpen);
    connect(tree_, &QTreeWidget::itemEntered, this, [this](QTreeWidgetItem *item) { previewOutlineItem(item); });
    connect(tree_, &QTreeWidget::itemClicked, this, [this](auto *item) { locate(item, true); });
    connect(tree_, &QTreeWidget::itemActivated, this, [this](auto *item) { locate(item, true); });
    connect(tree_, &QWidget::customContextMenuRequested, this, &SqlEditorArea::nodeMenu);
    debounce_.setSingleShot(true);
    connect(&debounce_, &QTimer::timeout, this, &SqlEditorArea::launch);
    connect(editor_, &SqlEditor::highlightDialectChanged, this, &SqlEditorArea::refresh);
    connect(editor_, &SqlEditor::largeDocumentChanged, this, &SqlEditorArea::refresh);
    connect(editor_, &SqlEditor::sourceDocumentReplaced, this, &SqlEditorArea::observeDocument);
    observeDocument();
    setOutlineOpen(open);
}

SqlEditorArea::~SqlEditorArea() {
    if (cancel_) cancel_->store(true);
    if (editor_) editor_->clearHoverHighlightRange();
}

bool SqlEditorArea::outlineOpen() const { return outlineOpen_; }

void SqlEditorArea::setOutlineOpen(bool open) {
    const bool changed = outlineOpen_ != open;
    outlineOpen_ = open;
    if (!open && outline_ && outline_->isVisible() && outline_->width() >= 120)
        lastOutlineWidth_ = outline_->width();
    if (isVisible() && outline_ && indexOf(outline_) >= 0) {
        quesail::ui::animateSplitterPane(this, indexOf(outline_), open, lastOutlineWidth_);
    } else if (outline_) {
        outline_->setVisible(open);
    }
    if (toggle_->isChecked() != open) {
        const QSignalBlocker block(toggle_);
        toggle_->setChecked(open);
    }
    if (changed) {
        if (!open && editor_) editor_->clearHoverHighlightRange();
        refresh();
    }
}

void SqlEditorArea::showEvent(QShowEvent *event) {
    QSplitter::showEvent(event);
    refresh();
}

void SqlEditorArea::hideEvent(QHideEvent *event) {
    QSplitter::hideEvent(event);
    debounce_.stop();
    cursorSyncDebounce_.stop();
    if (cancel_) cancel_->store(true);
    if (editor_) editor_->clearHoverHighlightRange();
    ++generation_;
}

bool SqlEditorArea::eventFilter(QObject *watched, QEvent *event) {
    if (editor_ && tree_ && watched == tree_->viewport() && event) {
        if (event->type() == QEvent::MouseMove) {
            previewOutlineItem(tree_->itemAt(static_cast<QMouseEvent *>(event)->pos()));
        } else if (event->type() == QEvent::Leave || event->type() == QEvent::Hide) {
            editor_->clearHoverHighlightRange();
        }
    }
    if (editor_ && watched && event && watched->property("crumbBegin").isValid()) {
        if (event->type() == QEvent::Enter) {
            editor_->setHoverHighlightRange(watched->property("crumbBegin").toInt(),
                                            watched->property("crumbEnd").toInt());
        } else if (event->type() == QEvent::Leave) {
            editor_->clearHoverHighlightRange();
        }
    }
    return QSplitter::eventFilter(watched, event);
}

void SqlEditorArea::observeDocument() {
    disconnect(documentChanged_);
    documentChanged_ = connect(editor_->document(), &QTextDocument::contentsChanged, this, [this] {
        refresh();
        scheduleBreadcrumbs();
    });
    refresh();
    scheduleBreadcrumbs();
}

QStringList SqlEditorArea::breadcrumbLabels() const {
    return breadcrumbLabels_;
}

void SqlEditorArea::setBreadcrumbsEnabled(bool enabled) {
    if (breadcrumbsEnabled_ == enabled) return;
    breadcrumbsEnabled_ = enabled;
    refreshBreadcrumbsNow();
}

void SqlEditorArea::scheduleBreadcrumbs() {
    breadcrumbDebounce_.start(75);
}

void SqlEditorArea::refreshBreadcrumbsNow() {
    if (!breadcrumbsBar_ || !editor_) return;
    editor_->clearHoverHighlightRange();
    breadcrumbLabels_.clear();
    auto *lay = qobject_cast<QHBoxLayout *>(breadcrumbsBar_->layout());
    if (!lay) return;
    while (lay->count() > 0) {
        QLayoutItem *item = lay->takeAt(0);
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }

    if (!breadcrumbsEnabled_ || editor_->largeDocument() || editor_->isJsonContext()) {
        lay->addStretch(1);
        breadcrumbsBar_->hide();
        return;
    }

    const auto &colors = quesail::activeThemeSpec().colors;
    QPalette barPal = breadcrumbsBar_->palette();
    barPal.setColor(QPalette::Window, QColor(colors.bgSubtle));
    breadcrumbsBar_->setAutoFillBackground(true);
    breadcrumbsBar_->setPalette(barPal);
    breadcrumbsBar_->show();

    auto showEmptyHint = [&] {
        auto *placeholder = new QLabel(quesail::trText(QStringLiteral("SQL 结构路径")), breadcrumbsBar_);
        QPalette pal = placeholder->palette();
        pal.setColor(QPalette::WindowText, QColor(colors.textMuted));
        placeholder->setPalette(pal);
        lay->addWidget(placeholder);
        lay->addStretch(1);
    };

    if (editor_->document()->isEmpty()) {
        showEmptyHint();
        return;
    }

    const QString text = editor_->toPlainText();
    const QByteArray utf8 = text.toUtf8();
    if (utf8.isEmpty() || utf8.size() > 256 * 1024) {
        showEmptyHint();
        return;
    }

    const int cursorUtf16 = editor_->textCursor().position();
    const std::size_t byteOff = std::size_t(text.left(qBound(0, cursorUtf16, text.size())).toUtf8().size());
    const std::string_view sqlView(utf8.constData(), std::size_t(utf8.size()));
    const auto red = editor_->currentCstRoot();
    if (!red) {
        showEmptyHint();
        return;
    }

    const auto crumbs = quesail::sql::cst::computeCstBreadcrumbs(*red, byteOff, sqlView);
    if (crumbs.empty()) {
        showEmptyHint();
        return;
    }

    const std::size_t maxShown = std::min<std::size_t>(crumbs.size(), 6);
    for (std::size_t i = 0; i < maxShown; ++i) {
        const auto &c = crumbs[i];
        if (i > 0) {
            auto *sep = new QLabel(QStringLiteral(">"), breadcrumbsBar_);
            sep->setProperty("i18nSkip", true);
            QPalette sepPal = sep->palette();
            sepPal.setColor(QPalette::WindowText, QColor(colors.textMuted));
            sep->setPalette(sepPal);
            lay->addWidget(sep);
        }
        const QString label = QString::fromStdString(c.label).left(28);
        breadcrumbLabels_.append(label);
        auto *btn = new QToolButton(breadcrumbsBar_);
        btn->setProperty("i18nSkip", true);
        btn->setProperty("breadcrumbLeaf", i + 1 == maxShown);
        btn->setAutoRaise(true);
        btn->setText(label);
        btn->setCursor(Qt::PointingHandCursor);
        QPalette btnPal = btn->palette();
        btnPal.setColor(QPalette::ButtonText,
                        i + 1 == maxShown ? QColor(colors.textPrimary) : QColor(colors.textSecondary));
        btn->setPalette(btnPal);
        const int targetBegin =
            quesail::ui::editorLength(sqlView.substr(0, std::min(c.range.begin, sqlView.size())));
        const int targetEnd =
            quesail::ui::editorLength(sqlView.substr(0, std::min(c.range.end, sqlView.size())));
        btn->setProperty("crumbBegin", targetBegin);
        btn->setProperty("crumbEnd", targetEnd);
        btn->installEventFilter(this);
        connect(btn, &QToolButton::clicked, this, [this, targetBegin, targetEnd] {
            editor_->clearHoverHighlightRange();
            const int maxDoc = qMax(0, editor_->document()->characterCount() - 1);
            const int b = qBound(0, targetBegin, maxDoc);
            const int e = qBound(b, targetEnd, maxDoc);
            editor_->centerRangeInViewport(b, e, false);
            editor_->setFocus();
        });
        lay->addWidget(btn);
    }
    lay->addStretch(1);
    breadcrumbsBar_->show();
}

QString SqlEditorArea::unavailableReason() const {
    if (editor_->largeDocument() || editor_->document()->characterCount() > outlineBytes + 1)
        return "大文件模式下暂停结构导航";
    if (editor_->document()->isEmpty()) return "输入 SQL 后显示结构";
    return {};
}

void SqlEditorArea::refresh() {
    ++generation_;
    debounce_.stop();
    cursorSyncDebounce_.stop();
    if (cancel_) cancel_->store(true);
    if (editor_) editor_->clearHoverHighlightRange();
    if (!outlineOpen() || !isVisible()) return;
    tree_->setEnabled(false);
    updateOutlineHeaderActions();
    const auto unavailable = unavailableReason();
    if (!unavailable.isEmpty()) {
        tree_->clear();
        status_->setText(unavailable);
        return;
    }
    status_->setText("正在更新结构…");
    debounce_.start(220);
}

void SqlEditorArea::launch() {
    if (running_ || !outlineOpen() || !isVisible() || !unavailableReason().isEmpty()) return;
    auto *task = new OutlineTask;
    task->dialect = editor_->highlightDialect();
    task->extension = editor_->sqlExtension();
    task->cancel = std::make_shared<std::atomic_bool>(false);
    task->docSnapshot = editor_->documentSnapshot();
    task->source = task->docSnapshot ? task->docSnapshot->text() : editor_->textSnapshot();
    const auto stamp = generation_;
    auto cancel = task->cancel;
    connect(task, &OutlineTask::finished, this, [this, result = task->result, stamp] {
        running_ = false;
        cancel_.reset();
        if (stamp == generation_ && outlineOpen() && isVisible()) {
            static const QVector<int> emptyOffsets;
            const auto &outlineRef = result->sharedOutline ? *result->sharedOutline : result->outline;
            const auto &offsetsRef = result->sharedOffsets ? *result->sharedOffsets : emptyOffsets;
            showOutline(outlineRef, result->sharedOutline ? offsetsRef : result->offsets);
        }
        else if (!debounce_.isActive() && outlineOpen() && isVisible() && unavailableReason().isEmpty())
            debounce_.start(0);
    }, Qt::QueuedConnection);
    if (!outlinePool().tryStart(task)) {
        delete task;
        debounce_.start(120);
        return;
    }
    running_ = true;
    cancel_ = std::move(cancel);
}

void SqlEditorArea::showOutline(const sc::SqlOutline &result, const QVector<int> &offsets) {
    QSet<QString> expanded;
    expandedKeys(*tree_->invisibleRootItem(), expanded);
    const bool first = !tree_->topLevelItemCount();
    const auto selected = tree_->currentItem() ? tree_->currentItem()->data(0, KeyRole).toString() : QString{};
    tree_->setUpdatesEnabled(false);
    const auto restoreOutlineUpdates = qScopeGuard([this] { tree_->setUpdatesEnabled(true); });
    tree_->clear();
    populateTree(*tree_->invisibleRootItem(), result.roots, offsets, *editor_->document(), {}, expanded, 0, first);
    if (!selected.isEmpty()) {
        QTreeWidgetItemIterator iter(tree_);
        while (*iter && (*iter)->data(0, KeyRole).toString() != selected) ++iter;
        if (*iter) tree_->setCurrentItem(*iter);
    }
    shownGeneration_ = generation_;
    tree_->setEnabled(tree_->topLevelItemCount() != 0);
    updateOutlineHeaderActions();
    syncOutlineSelectionToCursor();
    if (result.truncated)
        status_->setText("已达到本地分析上限，显示已找到的结构");
    else if (result.partial)
        status_->setText("部分语法未完整解析，显示已识别的结构");
    else if (!tree_->topLevelItemCount())
        status_->setText("暂无可导航语句");
    else
        status_->setText(quesail::trText(QString("%1 条顶层语句")).arg(tree_->topLevelItemCount()));
}

bool SqlEditorArea::current() const {
    return shownGeneration_ == generation_ && tree_->isEnabled() && outlineOpen();
}

void SqlEditorArea::updateOutlineHeaderActions() {
    const bool hasItems = tree_ && tree_->isEnabled() && tree_->topLevelItemCount() > 0;
    if (expandAllBtn_)
        expandAllBtn_->setEnabled(hasItems);
    if (collapseAllBtn_)
        collapseAllBtn_->setEnabled(hasItems);
}

void SqlEditorArea::previewOutlineItem(QTreeWidgetItem *item) {
    if (!editor_) return;
    if (!item || !current()) {
        editor_->clearHoverHighlightRange();
        return;
    }
    editor_->setHoverHighlightRange(item->data(0, BeginRole).toInt(), item->data(0, EndRole).toInt());
}

void SqlEditorArea::locate(QTreeWidgetItem *item, bool select) {
    if (!item || !current()) return;
    QScopedValueRollback<bool> syncing(syncingFromOutline_, true);
    cursorSyncDebounce_.stop();
    editor_->clearHoverHighlightRange();
    const int begin = item->data(0, BeginRole).toInt(), end = item->data(0, EndRole).toInt();
    if (select) {
        editor_->centerRangeInViewport(begin, end, false);
    } else {
        QTextCursor cursor(editor_->document());
        cursor.setPosition(begin);
        editor_->setTextCursor(cursor);
        editor_->centerCursor();
    }
    editor_->setFocus();
}

void SqlEditorArea::scheduleOutlineCursorSync() {
    if (!current() || syncingFromOutline_) return;
    cursorSyncDebounce_.start(60);
}

void SqlEditorArea::syncOutlineSelectionToCursor() {
    if (!current() || syncingFromOutline_ || !editor_ || !tree_) return;
    struct Match {
        QTreeWidgetItem *item = nullptr;
        int depth = -1;
        int span = std::numeric_limits<int>::max();
    };
    auto findBest = [&](QTreeWidgetItem *parent, int targetBegin, int targetEnd) -> QTreeWidgetItem * {
        Match best;
        std::function<void(QTreeWidgetItem *, int)> walk = [&](QTreeWidgetItem *node, int depth) {
            for (int i = 0; i < node->childCount(); ++i) {
                auto *child = node->child(i);
                const int b = child->data(0, BeginRole).toInt();
                const int e = child->data(0, EndRole).toInt();
                if (e > b && b <= targetBegin && targetEnd <= e) {
                    const int span = e - b;
                    if (depth > best.depth || (depth == best.depth && span < best.span)) {
                        best = {child, depth, span};
                    }
                    walk(child, depth + 1);
                }
            }
        };
        walk(parent, 0);
        return best.item;
    };

    const QTextCursor tc = editor_->textCursor();
    QTreeWidgetItem *root = tree_->invisibleRootItem();
    QTreeWidgetItem *match = nullptr;
    if (tc.hasSelection()) {
        int selStart = tc.selectionStart();
        int selEnd = tc.selectionEnd();
        const int maxDoc = qMax(0, editor_->document()->characterCount() - 1);
        selStart = qBound(0, selStart, maxDoc);
        selEnd = qBound(selStart, selEnd, maxDoc);
        while (selStart < selEnd && editor_->document()->characterAt(selStart).isSpace())
            ++selStart;
        while (selEnd > selStart && editor_->document()->characterAt(selEnd - 1).isSpace())
            --selEnd;
        if (selEnd > selStart)
            match = findBest(root, selStart, selEnd);
        if (!match)
            match = findBest(root, tc.position(), tc.position());
    } else {
        match = findBest(root, tc.position(), tc.position());
    }

    if (!match) {
        if (!tree_->selectedItems().isEmpty() || tree_->currentItem()) {
            const QSignalBlocker block(tree_);
            tree_->clearSelection();
            tree_->setCurrentItem(nullptr);
        }
        return;
    }

    for (auto *anc = match->parent(); anc && anc != root; anc = anc->parent()) {
        if (!anc->isExpanded()) {
            const QSignalBlocker block(tree_);
            anc->setExpanded(true);
        }
    }
    if (tree_->currentItem() != match || !match->isSelected()) {
        const QSignalBlocker block(tree_);
        tree_->setCurrentItem(match);
    }
    tree_->scrollToItem(match, QAbstractItemView::EnsureVisible);
}

void SqlEditorArea::copy(QTreeWidgetItem *item) {
    if (!item || !current()) return;
    QTextCursor cursor(editor_->document());
    cursor.setPosition(item->data(0, BeginRole).toInt());
    cursor.setPosition(item->data(0, EndRole).toInt(), QTextCursor::KeepAnchor);
    QApplication::clipboard()->setText(cursor.selectedText().replace(QChar::ParagraphSeparator, '\n'));
}

void SqlEditorArea::nodeMenu(const QPoint &position) {
    auto *item = tree_->itemAt(position);
    if (!item || !current()) return;
    tree_->setCurrentItem(item);
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    quesail::ui::ContextMenu menu(this);
    auto *jump = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Locate, "定位到开头", this, [this, index] { if (index.isValid()) locate(tree_->itemFromIndex(index), false); });
    jump->setObjectName("sqlOutlineLocate");
    auto *select = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::SelectAll, "选中 SQL", this, [this, index] { if (index.isValid()) locate(tree_->itemFromIndex(index), true); });
    select->setObjectName("sqlOutlineSelect");
    auto *copyAction = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Copy, "复制 SQL", this, [this, index] { if (index.isValid()) copy(tree_->itemFromIndex(index)); });
    copyAction->setObjectName("sqlOutlineCopy");
    menu.execAt(tree_->viewport()->mapToGlobal(position), tree_);
}

QColor SqlEditor::hoverHighlightColor() {
    const auto &spec = quesail::activeThemeSpec();
    QColor bg(spec.editor.identifierSchema);
    if (bg.isValid()) {
        bg.setAlpha(spec.isDark ? 48 : 34);
        return bg;
    }
    QColor fallback(spec.editor.pairBg);
    if (fallback.isValid())
        fallback.setAlpha(spec.isDark ? 96 : 120);
    return fallback;
}

void SqlEditor::setHoverHighlightRange(int begin, int end) {
    const QPair<int, int> next = (begin >= 0 && end > begin) ? QPair<int, int>{begin, end}
                                                             : QPair<int, int>{-1, -1};
    if (hoverHighlightRange_ == next)
        return;
    hoverHighlightRange_ = next;
    updateEditorSelections();
}

void SqlEditor::clearHoverHighlightRange() {
    setHoverHighlightRange(-1, -1);
}

void SqlEditor::appendHoverHighlightSelection(int maxDocPos,
                                              QList<QTextEdit::ExtraSelection> &selections) const {
    if (hoverHighlightRange_.first < 0 || hoverHighlightRange_.second <= hoverHighlightRange_.first)
        return;
    const int b = qBound(0, hoverHighlightRange_.first, maxDocPos);
    const int e = qBound(0, hoverHighlightRange_.second, maxDocPos);
    if (e <= b)
        return;
    QTextEdit::ExtraSelection mark;
    mark.cursor = QTextCursor(document());
    mark.cursor.setPosition(b);
    mark.cursor.setPosition(e, QTextCursor::KeepAnchor);
    mark.format.setBackground(hoverHighlightColor());
    selections << mark;
}

#include "sql_outline.moc"
