#include "components.hpp"
#include "quesail/i18n.hpp"
#include "sql_text_view.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql_folding.hpp"
#include <QAbstractTextDocumentLayout>
#include <QContextMenuEvent>
#include <QHelpEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QRunnable>
#include <QScopedValueRollback>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <QToolTip>
#include <QtMath>
#include <algorithm>
#include <chrono>
#include <map>

namespace sc = quesail::sql::compiler;
namespace lex = quesail::sql;

namespace {
constexpr int maxFoldBytes = 1024 * 1024;
constexpr int maxFoldLines = 50000;
constexpr int foldColumnWidth = 15;

class SqlDocumentLayout final : public QPlainTextDocumentLayout {
public:
    explicit SqlDocumentLayout(QTextDocument* document) : QPlainTextDocumentLayout(document) {}

    QRectF blockBoundingRect(const QTextBlock& block) const override {
        auto rect = QPlainTextDocumentLayout::blockBoundingRect(block);
        if (!block.isValid() || !block.isVisible() || block.layout()->lineCount()!=1) return rect;
        const auto font = document()->defaultFont();
        if (font != font_ || lineHeight_==0) {
            // Measure the actual fallback glyphs used for CJK input at this editor font size.
            QTextLayout metrics(QStringLiteral("SELECT 中文"),font);
            metrics.beginLayout();
            auto line = metrics.createLine();
            line.setLineWidth(4096);
            metrics.endLayout();
            lineHeight_ = qCeil(line.height());
            font_ = font;
        }
        const auto margin = block.next().isValid() ? 0 : document()->documentMargin();
        rect.setHeight(qMax(rect.height(), lineHeight_+margin));
        return rect;
    }
private:
    mutable QFont font_;
    mutable qreal lineHeight_=0;
};

QThreadPool &foldPool() {
    static auto pool = [] {
        auto p = std::make_unique<QThreadPool>();
        p->setMaxThreadCount(2);
        p->setStackSize(quesail::sql::compiler::workerStackBytes);
        return p;
    }();
    return *pool;
}

QMap<int, int> findFolds(const QByteArray &source, sc::Dialect dialect, lex::Dialect lexicalDialect,
                        sc::SqlExtension extension, const std::shared_ptr<std::atomic_bool> &cancel) {
    if (source.size() > maxFoldBytes || cancel->load())
        return {};
    const std::string_view bytes(source.constData(), std::size_t(source.size()));
    std::vector<std::size_t> lines{0};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        if (bytes[i] == '\n')
            lines.push_back(i + 1);
    // First and last are inclusive document line numbers. Leave an ending
    // line visible when unrelated tokens follow the range on the same line.
    std::map<int, int> candidates;
    auto add = [&](std::size_t begin, std::size_t end) {
        if (begin >= end || end > bytes.size())
            return;
        const int first = int(std::upper_bound(lines.begin(), lines.end(), begin) - lines.begin()) - 1;
        const int last = quesail::sqlFoldDisplayEnd(bytes, lines, end);
        if (last > first)
            candidates[first] = std::max(candidates[first], last);
    };
    sc::LanguageOptions options;
    options.extension = extension;
    options.limits.sourceBytes = maxFoldBytes;
    options.limits.tokens = 60000;
    options.limits.nodes = 3000;
    options.limits.nesting = 48;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    options.shouldStop = [&] { return cancel->load() || std::chrono::steady_clock::now() >= deadline; };
    const auto outline = sc::outlineSql(dialect, std::string(bytes), options);
    const auto visit = [&](auto &&self, const auto &nodes) -> void {
        for (const auto &node : nodes) {
            if (cancel->load())
                return;
            add(node.range.begin, node.range.end);
            self(self, node.children);
        }
    };
    visit(visit, outline.roots);
    if (cancel->load())
        return {};
    // Lexical pairs supplement the outline when the SQL is still being
    // edited. Strings, quoted names and comment contents cannot start pairs.
    std::vector<std::size_t> parens;
    const auto lexed = lex::lex(bytes, lexicalDialect);
    if (cancel->load()) return {};
    for (const auto &span : quesail::sqlNamedFolds(bytes, lexed.tokens))
        add(span.begin, span.end);
    if (cancel->load()) return {};
    for (const auto &span : quesail::sqlJoinFolds(bytes, lexed.tokens))
        add(span.begin, span.end);
    if (cancel->load()) return {};
    for (const auto &pair : quesail::sqlBlockPairs(bytes, lexicalDialect, lexed.tokens)) {
        if (cancel->load()) return {};
        auto end = pair.closing.end;
        if (lexicalDialect == lex::Dialect::MySQL && bytes.substr(end, 2) == "$$") end += 2;
        add(pair.opening.begin, end);
    }
    for (const auto &token : lexed.tokens) {
        if (cancel->load())
            return {};
        if (token.kind == lex::TokenKind::Comment && token.end >= token.begin + 4 &&
            bytes.substr(token.begin, 2) == "/*" && bytes.substr(token.end - 2, 2) == "*/") {
            add(token.begin, token.end);
        } else if (token.kind == lex::TokenKind::Symbol && token.end == token.begin + 1) {
            if (bytes[token.begin] == '(')
                parens.push_back(token.begin);
            else if (bytes[token.begin] == ')' && !parens.empty()) {
                add(parens.back(), token.end);
                parens.pop_back();
            }
        }
    }
    QMap<int, int> result;
    std::vector<int> parents;
    for (const auto &[first, last] : candidates) {
        while (!parents.empty() && first > parents.back())
            parents.pop_back();
        if (parents.empty() || last <= parents.back()) {
            result.insert(first, last);
            parents.push_back(last);
        }
    }
    return result;
}

class FoldTask final : public QObject, public QRunnable {
    Q_OBJECT
public:
    quint64 revision;
    QString text;
    sc::Dialect dialect;
    lex::Dialect lexicalDialect;
    sc::SqlExtension extension;
    std::shared_ptr<std::atomic_bool> cancel;
    std::shared_ptr<QMap<int, int>> result = std::make_shared<QMap<int, int>>();
    void run() override {
        try {
            *result = findFolds(text.toUtf8(), dialect, lexicalDialect, extension, cancel);
        } catch (const std::exception &) {
            result->clear();
        } catch (...) {
            result->clear();
        }
        emit finished();
    }
signals:
    void finished();
};
}

class SqlLineGutter final : public QWidget {
public:
    explicit SqlLineGutter(SqlTextView &view) : QWidget(&view), view_(view) {
        setObjectName("sqlLineNumbers");
        setAccessibleName("SQL 行号与代码折叠");
        setMouseTracking(true);
    }
    QSize sizeHint() const override { return {view_.gutterWidth(), 0}; }
protected:
    void paintEvent(QPaintEvent *event) override { view_.paintGutter(event); }
    void mousePressEvent(QMouseEvent *event) override {
        const auto block = view_.blockAtY(event->pos().y());
        if (!block.isValid() || event->button() != Qt::LeftButton) {
            event->ignore();
            return;
        }
        if (event->pos().x() >= width() - foldColumnWidth)
            view_.toggleFold(block.blockNumber());
        else
            view_.markerClickedAt(block, event->pos().x(), event->modifiers());
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        const auto block = view_.blockAtY(event->pos().y());
        if (!block.isValid()) {
            view_.markerHoverLeft();
            unsetCursor();
            return;
        }
        if (event->pos().x() >= width() - foldColumnWidth) {
            view_.markerHoverLeft();
            const int line = block.blockNumber();
            const bool foldable = view_.collapsedEnds_.contains(line) || view_.folds_.contains(line);
            setCursor(foldable ? Qt::PointingHandCursor : Qt::ArrowCursor);
        } else {
            view_.markerHovered(block, event->pos().x());
        }
    }
    void leaveEvent(QEvent *) override {
        view_.markerHoverLeft();
        unsetCursor();
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        event->setAccepted(event->button() == Qt::LeftButton);
    }
    bool event(QEvent *event) override {
        if (event->type() != QEvent::ToolTip)
            return QWidget::event(event);
        auto *help = static_cast<QHelpEvent *>(event);
        const auto block = view_.blockAtY(help->pos().y());
        QString tip;
        if (block.isValid()) {
            if (help->pos().x() >= width() - foldColumnWidth) {
                const auto first = block.blockNumber();
                const auto last = view_.collapsedEnds_.value(first, -1);
                if (last >= 0)
                    tip = quesail::trText(QString("展开代码块（已隐藏 %1 行）")).arg(last - first);
                else if (view_.folds_.contains(first))
                    tip = "折叠代码块";
            } else {
                tip = view_.markerTooltipAt(block, help->pos().x());
            }
        }
        if (tip.isEmpty()) {
            QToolTip::hideText();
            event->ignore();
        } else {
            QToolTip::showText(help->globalPos(), tip, this);
        }
        return true;
    }
private:
    SqlTextView &view_;
};

SqlTextView::SqlTextView(QWidget *parent)
    : QPlainTextEdit(parent), gutter_(new SqlLineGutter(*this)) {
    auto* sqlDocument = new QTextDocument(this);
    sqlDocument->setDocumentLayout(new SqlDocumentLayout(sqlDocument));
    setDocument(sqlDocument);
    foldTimer_.setSingleShot(true);
    connect(&foldTimer_, &QTimer::timeout, this, &SqlTextView::computeFolds);
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &rect, int dy) {
        if (dy)
            gutter_->scroll(0, dy);
        else
            gutter_->update(0, rect.y(), gutter_->width(), rect.height());
        if (rect.contains(viewport()->rect()))
            updateMargins();
    });
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (!updatingVisibility_)
            revealSqlLine(textCursor().block());
    });
    observeSqlDocument();
    updateMargins();
}

SqlTextView::~SqlTextView() {
    disconnect(structureChanged_);
    disconnect(countChanged_);
    if (foldCancel_)
        foldCancel_->store(true);
}

void SqlTextView::showEvent(QShowEvent *event) {
    QPlainTextEdit::showEvent(event);
    if (foldingEnabled_ && !foldsCurrent_ && !foldBusy_)
        foldTimer_.start(0);
}

void SqlTextView::mouseDoubleClickEvent(QMouseEvent *event) {
    QPlainTextEdit::mouseDoubleClickEvent(event);
    // Qt treats # and @ as punctuation. Extend a normal word selection only
    // for actual T-SQL names, never lookalikes inside strings or comments.
    constexpr int maxSelectionChars = 256 * 1024;
    if (lexicalDialect_ != lex::Dialect::SQLServer || event->button() != Qt::LeftButton ||
        event->modifiers() != Qt::NoModifier || document()->characterCount() > maxSelectionChars + 1)
        return;
    auto hit = cursorForPosition(event->pos());
    const auto line = hit.block().text();
    if (!line.contains('#') && !line.contains('@')) return;
    if (hit.positionInBlock() && event->pos().x() < cursorRect(hit).left())
        hit.movePosition(QTextCursor::PreviousCharacter);
    if (hit.atBlockEnd()) return;

    // Scan through the hit line to preserve multiline quote/comment state.
    // Convert only the clicked token from UTF-8 bytes to Qt positions.
    const auto text = toPlainText().left(hit.block().position() + hit.block().length() - 1);
    const auto bytes = text.toUtf8();
    const auto offset = std::size_t(text.left(hit.position()).toUtf8().size());
    const auto source = std::string_view(bytes.constData(), std::size_t(bytes.size()));
    for (const auto &token : lex::lex(source, lexicalDialect_).tokens) {
        if (token.begin > offset) break;
        if (offset >= token.end) continue;
        auto begin = token.begin;
        auto end = token.end;
        if (token.kind == lex::TokenKind::Identifier && source[begin] == '[' && source[end - 1] == ']') {
            // Leave brackets intact so pasting another table name stays quoted.
            ++begin;
            --end;
            if (offset < begin || offset >= end || source[begin] != '#') return;
        } else if (token.kind != lex::TokenKind::Word || (source[begin] != '#' && source[begin] != '@')) {
            return;
        }
        const auto toUtf16 = [&](std::size_t from, std::size_t to) {
            return int(QString::fromUtf8(bytes.constData() + from, int(to - from)).size());
        };
        const int start = hit.position() - toUtf16(begin, offset);
        hit.setPosition(start);
        hit.setPosition(start + toUtf16(begin, end), QTextCursor::KeepAnchor);
        setTextCursor(hit);
        return;
    }
}

void SqlTextView::setPlainText(const QString &text) {
    expandAll();
    QPlainTextEdit::setPlainText(text);
}

void SqlTextView::observeSqlDocument() {
    disconnect(structureChanged_);
    disconnect(countChanged_);
    countChanged_ = connect(document(), &QTextDocument::blockCountChanged,
                            this, &SqlTextView::updateMargins);
    structureChanged_ = connect(document(), &QTextDocument::contentsChange, this,
        [this](int position, int removed, int added) {
            if ((!removed && !added) || updatingVisibility_)
                return;
            const auto before = collapsed_.size();
            collapsed_.erase(std::remove_if(collapsed_.begin(), collapsed_.end(), [&](const auto &fold) {
                return !fold.first.isValid() || !fold.last.isValid() ||
                    (position <= fold.last.position() + fold.last.length() &&
                     position + std::max(removed, added) >= fold.first.position());
            }), collapsed_.end());
            if (before != collapsed_.size() || !collapsed_.isEmpty()) {
                // QTextDocument is still delivering its text edit signals.
                QTimer::singleShot(0, this, [this] { applyFolds(); });
            }
            invalidateFolds();
        });
    invalidateFolds();
}

void SqlTextView::setFoldDialect(sc::Dialect dialect, lex::Dialect lexicalDialect,
                                 sc::SqlExtension extension, bool enabled) {
    if (dialect_ == dialect && lexicalDialect_ == lexicalDialect && extension_ == extension &&
        foldingEnabled_ == enabled)
        return;
    dialect_ = dialect;
    lexicalDialect_ = lexicalDialect;
    extension_ = extension;
    foldingEnabled_ = enabled;
    expandAll();
    invalidateFolds();
}

void SqlTextView::disableFolding() {
    foldingEnabled_ = false;
    expandAll();
    invalidateFolds();
}

void SqlTextView::invalidateFolds() {
    ++foldRevision_;
    foldsCurrent_ = false;
    if (foldCancel_)
        foldCancel_->store(true);
    foldTimer_.stop();
    const bool eligible = foldingEnabled_ && document()->characterCount() <= maxFoldBytes + 1 &&
                          blockCount() > 1 && blockCount() <= maxFoldLines;
    if (!eligible) {
        if (!folds_.isEmpty()) {
            folds_.clear();
            gutter_->update();
        }
        return;
    }
    if (isVisible())
        foldTimer_.start(350);
}

void SqlTextView::computeFolds() {
    if (foldBusy_ || !foldingEnabled_ || !isVisible() || blockCount() <= 1 ||
        blockCount() > maxFoldLines || document()->characterCount() > maxFoldBytes + 1)
        return;
    auto *task = new FoldTask;
    task->revision = foldRevision_;
    task->text = toPlainText();
    task->dialect = dialect_;
    task->lexicalDialect = lexicalDialect_;
    task->extension = extension_;
    task->cancel = std::make_shared<std::atomic_bool>(false);
    connect(task, &FoldTask::finished, this, [this, stamp = task->revision, result = task->result] {
        foldBusy_ = false;
        foldCancel_.reset();
        if (stamp != foldRevision_) {
            if (!foldTimer_.isActive())
                foldTimer_.start(0);
            return;
        }
        folds_ = *result;
        foldsCurrent_ = true;
        collapsed_.erase(std::remove_if(collapsed_.begin(), collapsed_.end(), [this](const auto &fold) {
            return !fold.first.isValid() || !fold.last.isValid() ||
                folds_.value(fold.first.blockNumber(), -1) != fold.last.blockNumber();
        }), collapsed_.end());
        applyFolds();
    }, Qt::QueuedConnection);
    foldCancel_ = task->cancel;
    foldBusy_ = true;
    if (!foldPool().tryStart(task)) {
        foldCancel_.reset();
        foldBusy_ = false;
        delete task;
        foldTimer_.start(120);
    }
}

void SqlTextView::applyFolds() {
    const QScopedValueRollback<bool> guard(updatingVisibility_, true);
    collapsedEnds_.clear();
    for (const auto &fold : collapsed_)
        if (fold.first.isValid() && fold.last.isValid() &&
            fold.first.blockNumber() < fold.last.blockNumber())
            collapsedEnds_.insert(fold.first.blockNumber(), fold.last.blockNumber());

    if (!hidden_.isEmpty() || !collapsedEnds_.isEmpty()) {
        for (auto &block : hidden_)
            if (block.isValid()) {
                block.setVisible(true);
                block.setLineCount(block.layout() ? qMax(1, block.layout()->lineCount()) : 1);
            }
        hidden_.clear();
        int hiddenThrough = -1;
        for (auto fold = collapsedEnds_.cbegin(); fold != collapsedEnds_.cend(); ++fold) {
            const auto first = qMax(fold.key(), hiddenThrough) + 1;
            auto block = document()->findBlockByNumber(first);
            for (; block.isValid() && block.blockNumber() <= fold.value(); block = block.next()) {
                block.setVisible(false);
                block.setLineCount(0);
                hidden_.push_back(block);
            }
            hiddenThrough = qMax(hiddenThrough, fold.value());
        }
        // Keep the caret visible without discarding a selection that may be run or copied.
        const auto cursor = textCursor();
        if (!cursor.hasSelection() && !cursor.block().isVisible()) {
            auto block = cursor.block();
            while (block.isValid() && !block.isVisible())
                block = block.previous();
            if (block.isValid())
                setTextCursor(QTextCursor(block));
        }
        document()->markContentsDirty(0, document()->characterCount());
        if (auto *layout = qobject_cast<QPlainTextDocumentLayout *>(document()->documentLayout())) {
            layout->requestUpdate();
            emit layout->documentSizeChanged(layout->documentSize());
        }
        viewport()->update();
    }
    gutter_->update();
}

void SqlTextView::toggleFold(int first) {
    auto active = std::find_if(collapsed_.begin(), collapsed_.end(), [=](const auto &fold) {
        return fold.first.blockNumber() == first;
    });
    if (active != collapsed_.end())
        collapsed_.erase(active);
    else if (const auto last = folds_.value(first, -1); last >= 0)
        collapsed_.append({document()->findBlockByNumber(first), document()->findBlockByNumber(last)});
    else
        return;
    applyFolds();
}

void SqlTextView::expandAll() {
    if (collapsed_.isEmpty() && hidden_.isEmpty())
        return;
    collapsed_.clear();
    applyFolds();
}

void SqlTextView::revealSqlLine(const QTextBlock &block) {
    if (!block.isValid() || block.isVisible() || updatingVisibility_)
        return;
    const int line = block.blockNumber();
    collapsed_.erase(std::remove_if(collapsed_.begin(), collapsed_.end(), [line](const auto &fold) {
        return fold.first.blockNumber() < line && fold.last.blockNumber() >= line;
    }), collapsed_.end());
    applyFolds();
}

int SqlTextView::foldAtLine(int line) const {
    if (collapsedEnds_.contains(line))
        return line;
    auto fold = folds_.upperBound(line);
    while (fold != folds_.cbegin()) {
        --fold;
        if (fold.value() >= line)
            return fold.key();
    }
    return -1;
}

void SqlTextView::addFoldActions(QMenu &menu, const QContextMenuEvent &event) {
    if (folds_.isEmpty() && collapsed_.isEmpty())
        return;
    menu.addSeparator();
    const auto block = event.reason() == QContextMenuEvent::Mouse ? blockAtY(event.pos().y()) : textCursor().block();
    const auto line = block.isValid() ? foldAtLine(block.blockNumber()) : -1;
    const bool collapsed = collapsedEnds_.contains(line);
    using Icon = quesail::ui::QuickActionIcon;
    quesail::ui::addIconAction(menu, collapsed ? Icon::Unfold : Icon::Fold,
                   collapsed ? "展开当前代码块" : "折叠当前代码块", this,
                   [this, line] { if (line >= 0) toggleFold(line); })->setEnabled(line >= 0);
    quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Fold, "折叠全部代码块", this, [this] {
        collapsed_.clear();
        for (auto fold = folds_.cbegin(); fold != folds_.cend(); ++fold)
            collapsed_.append({document()->findBlockByNumber(fold.key()),
                               document()->findBlockByNumber(fold.value())});
        applyFolds();
    })->setEnabled(!folds_.isEmpty());
    quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Unfold, "展开全部代码块", this, [this] { expandAll(); })->setEnabled(!collapsed_.isEmpty());
}

void SqlTextView::foldCurrentBlock() {
    if (!foldingEnabled_ || blockCount() <= 1 || blockCount() > maxFoldLines ||
        document()->characterCount() > maxFoldBytes + 1)
        return;
    const int curLine = textCursor().blockNumber();
    int targetStart = foldAtLine(curLine);
    if (targetStart < 0) {
        const auto regions = quesail::sqlEditorFoldRegions(toPlainText(), lexicalDialect_);
        for (const auto &r : regions) {
            folds_[r.startLine] = std::max(folds_.value(r.startLine, -1), r.endLine);
            if (r.startLine <= curLine && r.endLine >= curLine)
                targetStart = r.startLine;
        }
    }
    if (targetStart >= 0)
        toggleFold(targetStart);
}

void SqlTextView::foldAllBlocks() {
    if (!foldingEnabled_ || blockCount() <= 1 || blockCount() > maxFoldLines ||
        document()->characterCount() > maxFoldBytes + 1)
        return;
    if (folds_.isEmpty()) {
        const auto regions = quesail::sqlEditorFoldRegions(toPlainText(), lexicalDialect_);
        for (const auto &r : regions)
            folds_[r.startLine] = std::max(folds_.value(r.startLine, -1), r.endLine);
    }
    if (folds_.isEmpty())
        return;
    collapsed_.clear();
    for (auto fold = folds_.cbegin(); fold != folds_.cend(); ++fold)
        collapsed_.append({document()->findBlockByNumber(fold.key()),
                           document()->findBlockByNumber(fold.value())});
    applyFolds();
}

void SqlTextView::unfoldAllBlocks() {
    expandAll();
}

int SqlTextView::gutterWidth() const {
    const int lines = gutterBlockCountHint_ ? gutterBlockCountHint_ : blockCount();
    return markerWidth() + foldColumnWidth + 12 +
        fontMetrics().horizontalAdvance('9') * QString::number(lines).size();
}

void SqlTextView::updateMargins() {
    const int width = gutterWidth();
    if (viewportMargins().left() != width)
        setViewportMargins(width, 0, 0, 0);
    const auto area = viewport()->geometry();
    gutter_->setGeometry(area.left() - width, area.top(), width, area.height());
}

void SqlTextView::changeEvent(QEvent *event) {
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::FontChange)
        updateMargins();
}

void SqlTextView::paintEvent(QPaintEvent *event) {
    QPlainTextEdit::paintEvent(event);

    const auto extras = extraSelections();
    const auto selection = textCursor();
    std::vector<const QTextEdit::ExtraSelection *> fullWidthExtras;
    std::vector<const QTextEdit::ExtraSelection *> multiLineRangeExtras;
    fullWidthExtras.reserve(extras.size());
    for (const auto &es : extras) {
        if (es.format.background().style() == Qt::NoBrush)
            continue;
        if (es.format.boolProperty(QTextFormat::FullWidthSelection)) {
            fullWidthExtras.push_back(&es);
        } else if (es.cursor.hasSelection()) {
            const int s = es.cursor.selectionStart();
            const int e = es.cursor.selectionEnd();
            const auto firstBlk = document()->findBlock(s);
            const auto lastBlk = document()->findBlock(qMax(s, e - 1));
            if (firstBlk != lastBlk ||
                (firstBlk.isValid() && firstBlk.layout() && firstBlk.layout()->lineCount() > 1)) {
                multiLineRangeExtras.push_back(&es);
            }
        }
    }
    if (fullWidthExtras.empty() && multiLineRangeExtras.empty() && !selection.hasSelection())
        return;

    QPainter painter(viewport());
    painter.setClipRegion(event->region());

    auto linePaintedBottom = [](const QRectF &bounds, const QTextLine &line) -> int {
        qreal h = line.height();
        if (line.leadingIncluded())
            h = qMax<qreal>(0.0, h - qMax<qreal>(0.0, line.leading()));
        const qreal glyphH = line.ascent() + line.descent() + 1.0;
        if (glyphH > 0.0 && glyphH < h)
            h = glyphH;
        return qCeil(bounds.top() + line.y() + h);
    };

    auto fillRangeGaps = [&](int start, int end, bool fullWidth, const QBrush &brush) {
        if (brush.style() == Qt::NoBrush || end <= start)
            return;
        for (auto block = firstVisibleBlock(); block.isValid() && block.position() < end;
             block = nextVisibleBlock(block)) {
            const auto bounds = blockBoundingGeometry(block).translated(contentOffset());
            if (bounds.top() > event->rect().bottom())
                break;
            if (block.position() + block.length() <= start || bounds.bottom() < event->rect().top())
                continue;
            const auto *layout = block.layout();
            if (!layout || !layout->lineCount())
                continue;
            const int lineCount = layout->lineCount();
            const auto next = nextVisibleBlock(block);
            const bool showsSeparators = layout->textOption().flags().testFlag(
                QTextOption::ShowLineAndParagraphSeparators);
            const bool rtl = block.textDirection() == Qt::RightToLeft;
            const qreal vpW = viewport()->width();
            for (int i = 0; i < lineCount; ++i) {
                const auto line = layout->lineAt(i);
                const bool lastVisual = (i + 1 == lineCount);
                const int lineEndPos = block.position() + line.textStart() + line.textLength();
                const bool spansNext = lastVisual
                    ? (next.isValid() && end > next.position())
                    : (start < lineEndPos && end > lineEndPos);
                if (!spansNext)
                    continue;
                const qreal nextTop = lastVisual
                    ? qCeil(bounds.bottom())
                    : qCeil(bounds.top() + layout->lineAt(i + 1).y());
                const int bottom = linePaintedBottom(bounds, line);
                if (nextTop <= bottom)
                    continue;
                const auto from = qMax(line.textStart(), start - block.position());
                const auto caret = bounds.left() + line.cursorToX(from);
                const auto text = line.naturalTextRect().translated(bounds.topLeft());
                const qreal newlineWidth = (lastVisual && !showsSeparators) ? line.height() / 4.0 : 0.0;
                const qreal left = rtl ? (fullWidth ? 0.0 : text.left()) : caret;
                const qreal right = rtl && from > line.textStart() ? caret :
                    fullWidth && !rtl ? vpW : text.right() + newlineWidth;
                if (right > left)
                    painter.fillRect(QRectF(left, bottom, right - left, nextTop - bottom), brush);
            }
        }
    };

    // 1. Fill CJK extra-descent and proportional-leading gaps beneath full-width ExtraSelections.
    if (!fullWidthExtras.empty()) {
        for (auto block = firstVisibleBlock(); block.isValid(); block = nextVisibleBlock(block)) {
            const auto bounds = blockBoundingGeometry(block).translated(contentOffset());
            if (bounds.top() > event->rect().bottom())
                break;
            const auto *layout = block.layout();
            if (bounds.bottom() < event->rect().top() || !layout || !layout->lineCount())
                continue;
            const int blockStart = block.position();
            const int blockEnd = blockStart + block.length();
            const int blockNum = block.blockNumber();
            QBrush gapBrush;
            for (const QTextEdit::ExtraSelection *es : fullWidthExtras) {
                const int selStart = es->cursor.selectionStart();
                const int selEnd = es->cursor.selectionEnd();
                const bool hitsBlock = es->cursor.hasSelection()
                                           ? (selStart < blockEnd && selEnd >= blockStart)
                                           : (es->cursor.blockNumber() == blockNum);
                if (hitsBlock)
                    gapBrush = es->format.background();
            }
            if (gapBrush.style() == Qt::NoBrush)
                continue;
            const int lineCount = layout->lineCount();
            for (int i = 0; i < lineCount; ++i) {
                const auto line = layout->lineAt(i);
                const int bottom = linePaintedBottom(bounds, line);
                const int nextTop = (i + 1 == lineCount)
                    ? qCeil(bounds.bottom())
                    : qCeil(bounds.top() + layout->lineAt(i + 1).y());
                if (nextTop > bottom)
                    painter.fillRect(QRectF(0, bottom, viewport()->width(), nextTop - bottom), gapBrush);
            }
        }
    }

    // 2. Fill inter-line gaps for non-full-width multi-line ExtraSelections (hover, multi-cursor, diagnostics, find).
    for (const QTextEdit::ExtraSelection *es : multiLineRangeExtras)
        fillRangeGaps(es->cursor.selectionStart(), es->cursor.selectionEnd(), false, es->format.background());

    // 3. Fill inter-line gaps for primary textCursor() selection.
    if (!selection.hasSelection())
        return;
    const auto context = getPaintContext();
    if (context.selections.isEmpty() || context.selections.back().cursor != selection)
        return;
    const auto &format = context.selections.back().format;
    fillRangeGaps(selection.selectionStart(), selection.selectionEnd(),
                  format.boolProperty(QTextFormat::FullWidthSelection), format.background());
}

void SqlTextView::resizeEvent(QResizeEvent *event) {
    QPlainTextEdit::resizeEvent(event);
    updateMargins();
}

QWidget *SqlTextView::sqlGutter() const { return gutter_; }

void SqlTextView::refreshGutterTheme() {
    if (gutter_)
        gutter_->update();
    viewport()->update();
}

QColor SqlTextView::paintLineMarker(QPainter &, const QTextBlock &, int) {
    return QColor(quesail::activeThemeSpec().editor.gutterMarker);
}

QTextBlock SqlTextView::nextVisibleBlock(QTextBlock block) const {
    if (const auto last = collapsedEnds_.value(block.blockNumber(), -1); last >= 0)
        return document()->findBlockByNumber(last + 1);
    do {
        block = block.next();
    } while (block.isValid() && !block.isVisible());
    return block;
}

QTextBlock SqlTextView::blockAtY(int y) const {
    auto block = firstVisibleBlock();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    for (; block.isValid() && top <= y; block = nextVisibleBlock(block)) {
        top += qRound(blockBoundingRect(block).height());
        if (y < top)
            return block;
    }
    return {};
}

int SqlTextView::lineAtViewportY(int y) const {
    const auto block = blockAtY(y);
    return block.isValid() ? block.blockNumber() + 1 : blockCount();
}

void SqlTextView::paintGutter(QPaintEvent *event) {
    const auto ed = quesail::activeThemeSpec().editor;
    QPainter painter(gutter_);
    painter.fillRect(event->rect(), QColor(ed.gutterBg));
    painter.setFont(font());
    auto block = firstVisibleBlock();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    for (; block.isValid() && top <= event->rect().bottom(); block = nextVisibleBlock(block)) {
        const int height = qRound(blockBoundingRect(block).height());
        if (block.isVisible() && top + height >= event->rect().top()) {
            const auto trim = gutter_->width() - foldColumnWidth;
            painter.setPen(paintLineMarker(painter, block, top));
            painter.drawText(0, top, trim - 4, fontMetrics().height(), Qt::AlignRight,
                             QString::number(block.blockNumber() + 1));
            const auto line = block.blockNumber();
            if (collapsedEnds_.contains(line) || folds_.contains(line)) {
                const qreal x = trim + foldColumnWidth / 2.0;
                const qreal y = top + fontMetrics().height() / 2.0;
                const QPointF collapsed[]{{x - 2, y - 4}, {x - 2, y + 4}, {x + 3, y}};
                const QPointF expanded[]{{x - 4, y - 2}, {x + 4, y - 2}, {x, y + 3}};
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(ed.foldBadgeFg));
                painter.drawPolygon(collapsedEnds_.contains(line) ? collapsed : expanded, 3);
            }
        }
        top += height;
    }
    paintGutterOverlay(painter, event->rect());
}

#include "sql_text_view.moc"
