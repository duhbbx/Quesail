#include "json_code_view.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"
#include "search_highlights.hpp"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPolygonF>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QShortcut>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <vector>

namespace quesail::ui {
namespace {

constexpr int kMaxJsonDetectBytes = 4 * 1024 * 1024;
constexpr int kMaxFoldScanBytes = 2 * 1024 * 1024;
constexpr int kMaxSyncFoldBytes = 256 * 1024;
constexpr int kMaxHighlightLineChars = 16384;
constexpr int kFoldChevronWidth = 14;

QColor tokenColor(const QString &primaryHex, const QString &fallbackHex) {
    QColor c(primaryHex);
    if (!c.isValid())
        c = QColor(fallbackHex);
    return c;
}

bool isJsonKeywordChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

bool isValidJsonNumberAt(const QString &text, int start, int &endOut) {
    const int n = text.size();
    int i = start;
    if (i < n && text.at(i) == QLatin1Char('-'))
        ++i;
    if (i >= n || !text.at(i).isDigit())
        return false;
    if (text.at(i) == QLatin1Char('0')) {
        ++i;
    } else {
        while (i < n && text.at(i).isDigit())
            ++i;
    }
    if (i < n && text.at(i) == QLatin1Char('.')) {
        ++i;
        if (i >= n || !text.at(i).isDigit())
            return false;
        while (i < n && text.at(i).isDigit())
            ++i;
    }
    if (i < n && (text.at(i) == QLatin1Char('e') || text.at(i) == QLatin1Char('E'))) {
        ++i;
        if (i < n && (text.at(i) == QLatin1Char('+') || text.at(i) == QLatin1Char('-')))
            ++i;
        if (i >= n || !text.at(i).isDigit())
            return false;
        while (i < n && text.at(i).isDigit())
            ++i;
    }
    if (i < n && isJsonKeywordChar(text.at(i)))
        return false;
    endOut = i;
    return true;
}

bool nextNonWhitespaceIsColon(const QString &text, int from) {
    const int n = text.size();
    for (int i = from; i < n; ++i) {
        const QChar ch = text.at(i);
        if (!ch.isSpace())
            return ch == QLatin1Char(':');
    }
    return false;
}

bool parseJsonDocumentFromText(const QString &text, QJsonDocument &docOut, QString *errorOut) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("JSON 内容为空"));
        return false;
    }
    const QByteArray utf8 = text.toUtf8();
    if (utf8.size() > kMaxJsonDetectBytes) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("JSON 内容超过解析上限（4 MB）"));
        return false;
    }
    QJsonParseError err{};
    QJsonDocument doc = QJsonDocument::fromJson(utf8, &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("JSON 语法错误（偏移 %1）：%2"))
                            .arg(err.offset)
                            .arg(err.errorString());
        }
        return false;
    }
    docOut = std::move(doc);
    return true;
}

QPair<int, int> findMatchingBracket(const QString &text, int cursorPos) {
    const int n = text.size();
    if (n == 0 || n > kMaxFoldScanBytes)
        return {-1, -1};

    auto scanTarget = [&](int pos) -> QPair<int, int> {
        if (pos < 0 || pos >= n)
            return {-1, -1};
        const QChar ch = text.at(pos);
        if (ch != QLatin1Char('{') && ch != QLatin1Char('[') &&
            ch != QLatin1Char('}') && ch != QLatin1Char(']')) {
            return {-1, -1};
        }

        struct StackEntry {
            int pos = -1;
            QChar ch;
        };
        std::vector<StackEntry> stack;
        bool inString = false;
        bool escaped = false;
        for (int i = 0; i < n; ++i) {
            const QChar cur = text.at(i);
            if (inString) {
                if (escaped) {
                    escaped = false;
                } else if (cur == QLatin1Char('\\')) {
                    escaped = true;
                } else if (cur == QLatin1Char('"')) {
                    inString = false;
                }
                if (i == pos)
                    return {-1, -1};
                continue;
            }
            if (cur == QLatin1Char('"')) {
                inString = true;
                if (i == pos)
                    return {-1, -1};
                continue;
            }
            if (cur == QLatin1Char('{') || cur == QLatin1Char('[')) {
                stack.push_back({i, cur});
            } else if (cur == QLatin1Char('}') || cur == QLatin1Char(']')) {
                const QChar expected = (cur == QLatin1Char('}')) ? QLatin1Char('{') : QLatin1Char('[');
                if (stack.empty() || stack.back().ch != expected) {
                    if (i == pos)
                        return {-1, -1};
                    continue;
                }
                const StackEntry open = stack.back();
                stack.pop_back();
                if (open.pos == pos || i == pos)
                    return {open.pos, i};
            }
        }
        return {-1, -1};
    };

    QPair<int, int> match = scanTarget(cursorPos);
    if (match.first < 0 && cursorPos > 0)
        match = scanTarget(cursorPos - 1);
    return match;
}

} // namespace

bool looksLikeJsonText(const QString &text, QJsonDocument *parsedOut) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QChar first = trimmed.at(0);
    if (first != QLatin1Char('{') && first != QLatin1Char('['))
        return false;
    QJsonDocument doc;
    if (!parseJsonDocumentFromText(trimmed, doc, nullptr))
        return false;
    if (doc.isNull())
        return false;
    if (parsedOut)
        *parsedOut = std::move(doc);
    return true;
}

QMap<int, int> computeJsonFoldRanges(const QString &text, int maxLines) {
    QMap<int, int> result;
    if (text.isEmpty() || text.size() > kMaxFoldScanBytes)
        return result;

    struct OpenFrame {
        int line = 0;
        QChar ch;
    };
    std::vector<OpenFrame> stack;
    int line = 0;
    bool inString = false;
    bool escaped = false;
    const int n = text.size();

    for (int i = 0; i < n; ++i) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\n')) {
            ++line;
            if (line >= maxLines)
                break;
            inString = false;
            escaped = false;
            continue;
        }
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                inString = false;
            }
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inString = true;
            continue;
        }
        if (ch == QLatin1Char('{') || ch == QLatin1Char('[')) {
            stack.push_back({line, ch});
        } else if (ch == QLatin1Char('}') || ch == QLatin1Char(']')) {
            const QChar expected = (ch == QLatin1Char('}')) ? QLatin1Char('{') : QLatin1Char('[');
            while (!stack.empty() && stack.back().ch != expected)
                stack.pop_back();
            if (!stack.empty()) {
                const OpenFrame open = stack.back();
                stack.pop_back();
                if (line > open.line) {
                    const int prev = result.value(open.line, -1);
                    if (line > prev)
                        result.insert(open.line, line);
                }
            }
        }
    }
    return result;
}

class JsonCodeEdit::Highlighter final : public QSyntaxHighlighter {
public:
    explicit Highlighter(QTextDocument *doc) : QSyntaxHighlighter(doc) {}

    void setEnabled(bool enabled) {
        if (enabled_ == enabled)
            return;
        enabled_ = enabled;
        rehighlight();
    }

    bool isEnabled() const { return enabled_; }

protected:
    void highlightBlock(const QString &text) override {
        if (!enabled_ || text.isEmpty() || text.size() > kMaxHighlightLineChars)
            return;

        const auto spec = quesail::activeThemeSpec();
        const auto &ed = spec.editor;

        QTextCharFormat keyFmt;
        keyFmt.setForeground(tokenColor(ed.identifierSchema, ed.functionName));
        keyFmt.setFontWeight(QFont::DemiBold);

        QTextCharFormat stringFmt;
        stringFmt.setForeground(tokenColor(ed.stringLiteral, ed.foreground));

        QTextCharFormat escapeFmt;
        escapeFmt.setForeground(tokenColor(ed.keyword, ed.operatorSymbol));

        QTextCharFormat numberFmt;
        numberFmt.setForeground(tokenColor(ed.number, ed.foreground));

        QTextCharFormat keywordFmt;
        keywordFmt.setForeground(tokenColor(ed.keyword, ed.foreground));
        keywordFmt.setFontWeight(QFont::DemiBold);

        QTextCharFormat punctFmt;
        punctFmt.setForeground(tokenColor(ed.operatorSymbol, ed.foreground));

        QTextCharFormat errorFmt;
        errorFmt.setForeground(tokenColor(ed.errorText, spec.colors.danger));
        errorFmt.setUnderlineStyle(QTextCharFormat::WaveUnderline);
        errorFmt.setUnderlineColor(tokenColor(ed.errorUnderline, spec.colors.danger));

        const int n = text.size();
        int i = 0;
        while (i < n) {
            const QChar ch = text.at(i);
            if (ch.isSpace()) {
                ++i;
                continue;
            }
            if (ch == QLatin1Char('"')) {
                const int start = i++;
                bool closed = false;
                QVector<QPair<int, int>> escapes;
                while (i < n) {
                    const QChar sc = text.at(i);
                    if (sc == QLatin1Char('\\') && i + 1 < n) {
                        int escLen = 2;
                        if (text.at(i + 1) == QLatin1Char('u') && i + 5 < n)
                            escLen = 6;
                        escapes.push_back({i, escLen});
                        i += escLen;
                        continue;
                    }
                    if (sc == QLatin1Char('"')) {
                        ++i;
                        closed = true;
                        break;
                    }
                    ++i;
                }
                if (!closed) {
                    setFormat(start, n - start, errorFmt);
                    break;
                }
                const bool isKey = nextNonWhitespaceIsColon(text, i);
                setFormat(start, i - start, isKey ? keyFmt : stringFmt);
                if (!isKey) {
                    for (const auto &esc : escapes)
                        setFormat(esc.first, esc.second, escapeFmt);
                }
                continue;
            }

            if (ch == QLatin1Char('{') || ch == QLatin1Char('}') ||
                ch == QLatin1Char('[') || ch == QLatin1Char(']') ||
                ch == QLatin1Char(':') || ch == QLatin1Char(',')) {
                setFormat(i, 1, punctFmt);
                ++i;
                continue;
            }

            if (ch == QLatin1Char('-') || ch.isDigit()) {
                int end = i;
                if (isValidJsonNumberAt(text, i, end)) {
                    setFormat(i, end - i, numberFmt);
                    i = end;
                    continue;
                }
            }

            if (ch.isLetter()) {
                const int start = i;
                while (i < n && isJsonKeywordChar(text.at(i)))
                    ++i;
                const QString word = text.mid(start, i - start);
                if (word == QLatin1String("true") ||
                    word == QLatin1String("false") ||
                    word == QLatin1String("null")) {
                    setFormat(start, i - start, keywordFmt);
                } else {
                    setFormat(start, i - start, errorFmt);
                }
                continue;
            }

            setFormat(i, 1, errorFmt);
            ++i;
        }
    }

private:
    bool enabled_ = true;
};

class JsonCodeEdit::Gutter final : public QWidget {
public:
    explicit Gutter(JsonCodeEdit *editor) : QWidget(editor), editor_(editor) {}

    QSize sizeHint() const override { return {editor_->gutterWidth(), 0}; }

protected:
    void paintEvent(QPaintEvent *event) override { editor_->paintGutter(event); }
    void mousePressEvent(QMouseEvent *event) override {
        if (!editor_->handleGutterPress(event))
            QWidget::mousePressEvent(event);
    }

private:
    JsonCodeEdit *editor_ = nullptr;
};

JsonCodeEdit::JsonCodeEdit(QWidget *parent) : QPlainTextEdit(parent) {
    gutter_ = new Gutter(this);
    highlighter_ = new Highlighter(document());
    setProperty("multiLineInput", true);
    setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    setTabStopDistance(fontMetrics().horizontalAdvance(QLatin1Char(' ')) * 2);

    foldTimer_.setSingleShot(true);
    connect(&foldTimer_, &QTimer::timeout, this, &JsonCodeEdit::recomputeFoldRanges);

    connect(this, &QPlainTextEdit::blockCountChanged, this, [this](int) {
        updateMargins();
        if (gutter_)
            gutter_->update();
    });
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &rect, int dy) {
        if (gutter_) {
            if (dy != 0)
                gutter_->scroll(0, dy);
            else
                gutter_->update(0, rect.y(), gutter_->width(), rect.height());
        }
        if (rect.contains(viewport()->rect()))
            updateMargins();
    });
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        updateBracketMatchSelections();
        if (gutter_)
            gutter_->update();
    });
    connect(document(), &QTextDocument::contentsChange, this,
            [this](int pos, int removed, int added) {
                if (updatingVisibility_ || (!removed && !added))
                    return;
                const int before = collapsed_.size();
                collapsed_.erase(std::remove_if(collapsed_.begin(), collapsed_.end(),
                                                [pos, removed, added](const CollapsedRange &r) {
                                                    return !r.first.isValid() || !r.last.isValid() ||
                                                           (pos <= r.last.position() + r.last.length() &&
                                                            pos + std::max(removed, added) >= r.first.position());
                                                }),
                                 collapsed_.end());
                if (before != collapsed_.size() || !collapsed_.isEmpty())
                    QTimer::singleShot(0, this, [this] { applyFolds(); });
                scheduleFoldRecompute(220);
            });

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
    refreshTheme();
    updateMargins();
}

JsonCodeEdit::~JsonCodeEdit() = default;

void JsonCodeEdit::setJsonFeaturesEnabled(bool enabled) {
    if (jsonEnabled_ == enabled)
        return;
    jsonEnabled_ = enabled;
    if (!jsonEnabled_)
        unfoldAll();
    if (highlighter_)
        highlighter_->setEnabled(jsonEnabled_);
    scheduleFoldRecompute(0);
    if (jsonEnabled_)
        recomputeFoldRanges();
    updateMargins();
    updateBracketMatchSelections();
    if (gutter_)
        gutter_->update();
    viewport()->update();
}

void JsonCodeEdit::setPlainText(const QString &text) {
    unfoldAll();
    QPlainTextEdit::setPlainText(text);
    if (jsonEnabled_ && text.size() <= kMaxSyncFoldBytes)
        recomputeFoldRanges();
    else
        scheduleFoldRecompute(0);
    updateMargins();
    updateBracketMatchSelections();
}

bool JsonCodeEdit::formatJson(QString *error) {
    QJsonDocument doc;
    if (!parseJsonDocumentFromText(toPlainText(), doc, error))
        return false;
    unfoldAll();
    const QString formatted = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    if (isReadOnly()) {
        setPlainText(formatted);
    } else {
        QTextCursor cursor = textCursor();
        cursor.beginEditBlock();
        cursor.select(QTextCursor::Document);
        cursor.insertText(formatted);
        cursor.endEditBlock();
        cursor.movePosition(QTextCursor::Start);
        setTextCursor(cursor);
    }
    if (jsonEnabled_ && formatted.size() <= kMaxSyncFoldBytes)
        recomputeFoldRanges();
    return true;
}

bool JsonCodeEdit::minifyJson(QString *error) {
    QJsonDocument doc;
    if (!parseJsonDocumentFromText(toPlainText(), doc, error))
        return false;
    unfoldAll();
    const QString compact = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
    if (isReadOnly()) {
        setPlainText(compact);
    } else {
        QTextCursor cursor = textCursor();
        cursor.beginEditBlock();
        cursor.select(QTextCursor::Document);
        cursor.insertText(compact);
        cursor.endEditBlock();
        cursor.movePosition(QTextCursor::Start);
        setTextCursor(cursor);
    }
    if (jsonEnabled_)
        recomputeFoldRanges();
    return true;
}

bool JsonCodeEdit::isValidJson(QString *error) const {
    QJsonDocument doc;
    return parseJsonDocumentFromText(toPlainText(), doc, error);
}

int JsonCodeEdit::foldStartForCursor() const {
    const int curLine = textCursor().blockNumber();
    if (folds_.contains(curLine))
        return curLine;
    int bestStart = -1;
    for (auto it = folds_.cbegin(); it != folds_.cend(); ++it) {
        if (it.key() <= curLine && it.value() >= curLine && it.key() > bestStart)
            bestStart = it.key();
    }
    return bestStart;
}

void JsonCodeEdit::foldCurrentBlock() {
    if (!jsonEnabled_)
        return;
    if (folds_.isEmpty())
        recomputeFoldRanges();
    const int startLine = foldStartForCursor();
    if (startLine >= 0)
        toggleFoldAtLine(startLine);
}

void JsonCodeEdit::foldAll() {
    if (!jsonEnabled_)
        return;
    if (folds_.isEmpty())
        recomputeFoldRanges();
    if (folds_.isEmpty())
        return;

    QVector<CollapsedRange> topLevel;
    int coveredUntil = -1;
    for (auto it = folds_.cbegin(); it != folds_.cend(); ++it) {
        if (it.key() <= coveredUntil)
            continue;
        const QTextBlock first = document()->findBlockByNumber(it.key());
        const QTextBlock last = document()->findBlockByNumber(it.value());
        if (first.isValid() && last.isValid() && first.blockNumber() < last.blockNumber()) {
            topLevel.push_back({first, last});
            coveredUntil = it.value();
        }
    }
    collapsed_ = std::move(topLevel);
    applyFolds();
}

void JsonCodeEdit::unfoldAll() {
    if (collapsed_.isEmpty())
        return;
    collapsed_.clear();
    applyFolds();
}

bool JsonCodeEdit::toggleFoldAtLine(int line) {
    if (!jsonEnabled_ || !folds_.contains(line))
        return false;
    const int endLine = folds_.value(line);
    if (endLine <= line)
        return false;
    const QTextBlock first = document()->findBlockByNumber(line);
    const QTextBlock last = document()->findBlockByNumber(endLine);
    if (!first.isValid() || !last.isValid())
        return false;

    for (int i = 0; i < collapsed_.size(); ++i) {
        if (collapsed_.at(i).first.blockNumber() == line) {
            collapsed_.removeAt(i);
            applyFolds();
            return true;
        }
    }
    collapsed_.push_back({first, last});
    applyFolds();
    return true;
}

int JsonCodeEdit::gutterWidth() const {
    int digits = 2;
    int maxLines = std::max(1, blockCount());
    while (maxLines >= 100) {
        maxLines /= 10;
        ++digits;
    }
    const int textW = fontMetrics().horizontalAdvance(QLatin1Char('9')) * digits;
    return 10 + textW + (jsonEnabled_ ? kFoldChevronWidth + 4 : 6);
}

void JsonCodeEdit::refreshTheme() {
    const auto spec = quesail::activeThemeSpec();
    const auto &ed = spec.editor;
    QPalette pal = palette();
    pal.setColor(QPalette::Base, tokenColor(ed.background, spec.colors.bgSurface));
    pal.setColor(QPalette::Text, tokenColor(ed.foreground, spec.colors.textPrimary));
    pal.setColor(QPalette::Highlight, tokenColor(ed.selectionBg, spec.colors.accent));
    pal.setColor(QPalette::HighlightedText, tokenColor(ed.selectionFg, spec.colors.textSelected));
    setPalette(pal);

    if (jsonEnabled_ && highlighter_)
        highlighter_->rehighlight();
    updateBracketMatchSelections();
    if (gutter_)
        gutter_->update();
    viewport()->update();
}

void JsonCodeEdit::changeEvent(QEvent *event) {
    QPlainTextEdit::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange ||
                  event->type() == QEvent::StyleChange ||
                  event->type() == QEvent::FontChange)) {
        updateMargins();
        if (gutter_)
            gutter_->update();
        if (event->type() == QEvent::PaletteChange && jsonEnabled_ && highlighter_)
            highlighter_->rehighlight();
    }
}

void JsonCodeEdit::resizeEvent(QResizeEvent *event) {
    QPlainTextEdit::resizeEvent(event);
    if (gutter_) {
        const QRect cr = contentsRect();
        gutter_->setGeometry(cr.left(), cr.top(), gutterWidth(), cr.height());
    }
}

void JsonCodeEdit::paintEvent(QPaintEvent *event) {
    QPlainTextEdit::paintEvent(event);
    if (!jsonEnabled_ || collapsedEnds_.isEmpty())
        return;

    const auto spec = quesail::activeThemeSpec();
    const auto &ed = spec.editor;
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QColor badgeBg = tokenColor(ed.foldBadgeBg, spec.colors.bgSelected);
    const QColor badgeFg = tokenColor(ed.foldBadgeFg, spec.colors.textSecondary);
    const QFont badgeFont = quesail::ui::adjustedFont(font(), -1.5, 8.0);
    painter.setFont(badgeFont);
    const QFontMetrics fm(badgeFont);

    QTextBlock block = firstVisibleBlock();
    const qreal topBound = event->rect().top();
    const qreal bottomBound = event->rect().bottom();
    const int contentBottom = viewport()->height();

    while (block.isValid()) {
        if (!block.isVisible()) {
            block = block.next();
            continue;
        }
        const QRectF geom = blockBoundingGeometry(block).translated(contentOffset());
        if (geom.top() > bottomBound || geom.top() > contentBottom)
            break;
        if (geom.bottom() >= topBound && collapsedEnds_.contains(block.blockNumber())) {
            const int endLine = collapsedEnds_.value(block.blockNumber());
            const int hiddenLines = std::max(1, endLine - block.blockNumber());
            const QString badgeText = quesail::trText(QStringLiteral("{ … %1 行 }")).arg(hiddenLines);
            const QTextLayout *layout = block.layout();
            qreal textRight = geom.left() + 8.0;
            if (layout && layout->lineCount() > 0)
                textRight = geom.left() + layout->lineAt(0).naturalTextWidth() + 10.0;
            const int w = fm.horizontalAdvance(badgeText) + 12;
            const int h = std::max(14, fm.height() + 2);
            const QRectF pillRect(std::max(textRight, geom.left() + 12.0),
                                  geom.top() + (geom.height() - h) * 0.5,
                                  w, h);
            if (pillRect.right() <= viewport()->width() - 4) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(badgeBg);
                painter.drawRoundedRect(pillRect, 4.0, 4.0);
                painter.setPen(badgeFg);
                painter.drawText(pillRect, Qt::AlignCenter, badgeText);
            }
        }
        block = block.next();
    }
}

void JsonCodeEdit::mouseDoubleClickEvent(QMouseEvent *event) {
    if (jsonEnabled_ && event && event->button() == Qt::LeftButton) {
        const QTextBlock block = blockAtViewportY(event->pos().y());
        if (block.isValid() && collapsedEnds_.contains(block.blockNumber())) {
            toggleFoldAtLine(block.blockNumber());
            event->accept();
            return;
        }
    }
    QPlainTextEdit::mouseDoubleClickEvent(event);
}

void JsonCodeEdit::contextMenuEvent(QContextMenuEvent *event) {
    QMenu *menu = createStandardContextMenu();
    if (!menu)
        return;
    if (jsonEnabled_) {
        menu->addSeparator();
        QAction *fmtAct = menu->addAction(quesail::trText(QStringLiteral("格式化 JSON")));
        connect(fmtAct, &QAction::triggered, this, [this] { formatJson(); });
        QAction *minAct = menu->addAction(quesail::trText(QStringLiteral("压缩 JSON")));
        connect(minAct, &QAction::triggered, this, [this] { minifyJson(); });
        if (!folds_.isEmpty()) {
            menu->addSeparator();
            QAction *foldCurAct = menu->addAction(quesail::trText(QStringLiteral("折叠当前块")));
            connect(foldCurAct, &QAction::triggered, this, &JsonCodeEdit::foldCurrentBlock);
            QAction *foldAllAct = menu->addAction(quesail::trText(QStringLiteral("折叠全部")));
            connect(foldAllAct, &QAction::triggered, this, &JsonCodeEdit::foldAll);
            QAction *unfoldAllAct = menu->addAction(quesail::trText(QStringLiteral("展开全部")));
            connect(unfoldAllAct, &QAction::triggered, this, &JsonCodeEdit::unfoldAll);
        }
    }
    menu->exec(event->globalPos());
    menu->deleteLater();
}

void JsonCodeEdit::updateMargins() {
    setViewportMargins(gutterWidth(), 0, 0, 0);
    if (gutter_) {
        const QRect cr = contentsRect();
        gutter_->setGeometry(cr.left(), cr.top(), gutterWidth(), cr.height());
    }
}

void JsonCodeEdit::scheduleFoldRecompute(int delayMs) {
    if (!jsonEnabled_) {
        foldTimer_.stop();
        return;
    }
    foldTimer_.start(std::max(0, delayMs));
}

void JsonCodeEdit::recomputeFoldRanges() {
    if (!jsonEnabled_) {
        folds_.clear();
        collapsed_.clear();
        collapsedEnds_.clear();
        if (gutter_)
            gutter_->update();
        return;
    }
    folds_ = computeJsonFoldRanges(toPlainText());
    collapsed_.erase(std::remove_if(collapsed_.begin(), collapsed_.end(),
                                    [this](const CollapsedRange &r) {
                                        return !r.first.isValid() || !r.last.isValid() ||
                                               folds_.value(r.first.blockNumber(), -1) != r.last.blockNumber();
                                    }),
                     collapsed_.end());
    applyFolds();
}

void JsonCodeEdit::applyFolds() {
    const QScopedValueRollback<bool> guard(updatingVisibility_, true);
    collapsedEnds_.clear();
    for (const CollapsedRange &r : std::as_const(collapsed_)) {
        if (r.first.isValid() && r.last.isValid() && r.first.blockNumber() < r.last.blockNumber())
            collapsedEnds_.insert(r.first.blockNumber(), r.last.blockNumber());
    }

    QVector<QPair<int, int>> ranges;
    ranges.reserve(collapsedEnds_.size());
    for (auto it = collapsedEnds_.cbegin(); it != collapsedEnds_.cend(); ++it)
        ranges.push_back({it.key(), it.value()});

    const int curLine = textCursor().blockNumber();
    QTextBlock block = document()->begin();
    bool anyChange = false;
    while (block.isValid()) {
        const int ln = block.blockNumber();
        bool shouldHide = false;
        for (const auto &rng : std::as_const(ranges)) {
            if (ln > rng.first && ln <= rng.second) {
                shouldHide = true;
                break;
            }
        }
        if (block.isVisible() == shouldHide) {
            block.setVisible(!shouldHide);
            anyChange = true;
        }
        block = block.next();
    }

    for (const auto &rng : std::as_const(ranges)) {
        if (curLine > rng.first && curLine <= rng.second) {
            const QTextBlock target = document()->findBlockByNumber(rng.first);
            if (target.isValid()) {
                QTextCursor c(target);
                setTextCursor(c);
            }
            break;
        }
    }

    if (anyChange) {
        document()->markContentsDirty(0, std::max(1, document()->characterCount()));
        if (auto *layout = document()->documentLayout())
            layout->update();
    }
    if (gutter_)
        gutter_->update();
    viewport()->update();
}

int JsonCodeEdit::appendSearchHighlightSelections(QList<QTextEdit::ExtraSelection> &extras) const {
    if (searchHighlightQuery_.isEmpty())
        return 0;
    return appendPlainTextSearchSelections(document(), searchHighlightQuery_, searchActivePos_, extras);
}

int JsonCodeEdit::setSearchHighlight(const QString &query, int activePos) {
    searchHighlightQuery_ = query;
    searchActivePos_ = activePos;
    QList<QTextEdit::ExtraSelection> extras;
    const int count = appendSearchHighlightSelections(extras);
    updateBracketMatchSelections();
    return count;
}

void JsonCodeEdit::updateBracketMatchSelections() {
    QList<QTextEdit::ExtraSelection> extras;
    if (jsonEnabled_) {
        const QString text = toPlainText();
        if (text.size() <= kMaxFoldScanBytes) {
            const QPair<int, int> matched = findMatchingBracket(text, textCursor().position());
            if (matched.first >= 0 && matched.second >= 0) {
                const auto spec = quesail::activeThemeSpec();
                const QColor pairBg = tokenColor(spec.editor.pairBg, spec.colors.bgSelected);
                for (int pos : {matched.first, matched.second}) {
                    QTextEdit::ExtraSelection sel;
                    sel.format.setBackground(pairBg);
                    QTextCursor c(document());
                    c.setPosition(pos);
                    c.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
                    sel.cursor = c;
                    extras.push_back(sel);
                }
            }
        }
    }
    appendSearchHighlightSelections(extras);
    setExtraSelections(extras);
}

QTextBlock JsonCodeEdit::blockAtViewportY(int y) const {
    QTextBlock block = firstVisibleBlock();
    while (block.isValid()) {
        if (block.isVisible()) {
            const QRectF geom = blockBoundingGeometry(block).translated(contentOffset());
            if (y >= geom.top() && y <= geom.bottom())
                return block;
            if (geom.top() > y)
                break;
        }
        block = block.next();
    }
    return {};
}

bool JsonCodeEdit::handleGutterPress(QMouseEvent *event) {
    if (!jsonEnabled_ || !event || event->button() != Qt::LeftButton)
        return false;
    const QTextBlock block = blockAtViewportY(event->pos().y());
    if (!block.isValid())
        return false;
    const int ln = block.blockNumber();
    if (folds_.contains(ln) && event->pos().x() >= gutter_->width() - kFoldChevronWidth - 4)
        return toggleFoldAtLine(ln);
    return false;
}

void JsonCodeEdit::paintGutter(QPaintEvent *event) {
    const auto spec = quesail::activeThemeSpec();
    const auto &ed = spec.editor;
    QPainter painter(gutter_);
    const QColor gutterBg = tokenColor(ed.gutterBg, spec.colors.bgPanelHeader);
    const QColor gutterBorder(spec.colors.borderSubtle);
    const QColor textColor = tokenColor(ed.gutterText, spec.colors.textMuted);
    const QColor activeLineColor = tokenColor(ed.foreground, spec.colors.textPrimary);
    const QColor markerColor = tokenColor(ed.gutterMarker, spec.colors.accent);

    painter.fillRect(event->rect(), gutterBg);
    painter.setPen(gutterBorder);
    painter.drawLine(gutter_->width() - 1, event->rect().top(), gutter_->width() - 1, event->rect().bottom());

    painter.setFont(font());
    const int currentLine = textCursor().blockNumber();
    const int foldReserve = jsonEnabled_ ? kFoldChevronWidth : 4;
    QTextBlock block = firstVisibleBlock();

    while (block.isValid()) {
        if (!block.isVisible()) {
            block = block.next();
            continue;
        }
        const QRectF geom = blockBoundingGeometry(block).translated(contentOffset());
        const int top = qRound(geom.top());
        const int height = qRound(geom.height());
        if (top > event->rect().bottom())
            break;
        if (top + height >= event->rect().top()) {
            const int ln = block.blockNumber();
            painter.setPen(ln == currentLine ? activeLineColor : textColor);
            painter.drawText(2, top, gutter_->width() - foldReserve - 4, height,
                             Qt::AlignRight | Qt::AlignVCenter, QString::number(ln + 1));

            if (jsonEnabled_ && folds_.contains(ln)) {
                const bool folded = collapsedEnds_.contains(ln);
                const QPointF center(gutter_->width() - foldReserve * 0.5 - 1.0,
                                     top + height * 0.5);
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setPen(QPen(folded ? markerColor : textColor, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.setBrush(Qt::NoBrush);
                QPolygonF chevron;
                if (folded) {
                    chevron << QPointF(center.x() - 2.2, center.y() - 3.8)
                            << QPointF(center.x() + 2.4, center.y())
                            << QPointF(center.x() - 2.2, center.y() + 3.8);
                } else {
                    chevron << QPointF(center.x() - 3.8, center.y() - 2.0)
                            << QPointF(center.x(), center.y() + 2.4)
                            << QPointF(center.x() + 3.8, center.y() - 2.0);
                }
                painter.drawPolyline(chevron);
            }
        }
        block = block.next();
    }
}

JsonViewerWidget::JsonViewerWidget(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    toolbar_ = new QWidget(this);
    auto *bar = new QHBoxLayout(toolbar_);
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(4);

    formatBtn_ = new Button(QStringLiteral("格式化"), QStringLiteral("jsonViewerFormat"),
                            QuickActionIcon::Format, toolbar_);
    minifyBtn_ = new Button(QStringLiteral("压缩"), QStringLiteral("jsonViewerMinify"),
                            QuickActionIcon::Indent, toolbar_);
    foldAllBtn_ = new Button(QStringLiteral("折叠全部"), QStringLiteral("jsonViewerFoldAll"),
                             QuickActionIcon::Fold, toolbar_);
    unfoldAllBtn_ = new Button(QStringLiteral("展开全部"), QStringLiteral("jsonViewerUnfoldAll"),
                               QuickActionIcon::Unfold, toolbar_);
    wrapBtn_ = new Button(QStringLiteral("自动换行"), QStringLiteral("jsonViewerWrap"),
                          QuickActionIcon::Outdent, toolbar_);
    wrapBtn_->setCheckable(true);
    findBtn_ = new Button(QStringLiteral("查找"), QStringLiteral("jsonViewerFind"),
                          QuickActionIcon::Search, toolbar_);
    copyBtn_ = new Button(QStringLiteral("复制"), QStringLiteral("jsonViewerCopy"),
                          QuickActionIcon::Copy, toolbar_);

    statusLabel_ = new QLabel(toolbar_);
    statusLabel_->setObjectName(QStringLiteral("jsonViewerStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);

    bar->addWidget(formatBtn_);
    bar->addWidget(minifyBtn_);
    bar->addWidget(foldAllBtn_);
    bar->addWidget(unfoldAllBtn_);
    bar->addWidget(wrapBtn_);
    bar->addWidget(findBtn_);
    bar->addWidget(copyBtn_);
    bar->addStretch(1);
    bar->addWidget(statusLabel_);
    root->addWidget(toolbar_);

    findBar_ = new QWidget(this);
    findBar_->setVisible(false);
    auto *findLayout = new QHBoxLayout(findBar_);
    findLayout->setContentsMargins(0, 0, 0, 0);
    findLayout->setSpacing(4);
    findInput_ = new TextInput(findBar_);
    findInput_->setObjectName(QStringLiteral("jsonViewerFindInput"));
    findInput_->setPlaceholderText(QStringLiteral("在 JSON 中查找"));
    findPrevBtn_ = new Button(QStringLiteral("上一个"), QStringLiteral("jsonViewerFindPrev"),
                              QuickActionIcon::Previous, findBar_);
    findNextBtn_ = new Button(QStringLiteral("下一个"), QStringLiteral("jsonViewerFindNext"),
                              QuickActionIcon::Next, findBar_);
    findCloseBtn_ = new Button(QStringLiteral("关闭"), QStringLiteral("jsonViewerFindClose"),
                               QuickActionIcon::Close, findBar_);
    findLayout->addWidget(findInput_, 1);
    findLayout->addWidget(findPrevBtn_);
    findLayout->addWidget(findNextBtn_);
    findLayout->addWidget(findCloseBtn_);
    root->addWidget(findBar_);

    editor_ = new JsonCodeEdit(this);
    editor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    root->addWidget(editor_, 1);

    connect(formatBtn_, &QToolButton::clicked, this, [this] { runFormat(false); });
    connect(minifyBtn_, &QToolButton::clicked, this, [this] { runFormat(true); });
    connect(foldAllBtn_, &QToolButton::clicked, editor_, &JsonCodeEdit::foldAll);
    connect(unfoldAllBtn_, &QToolButton::clicked, editor_, &JsonCodeEdit::unfoldAll);
    connect(wrapBtn_, &QToolButton::toggled, this, [this](bool checked) {
        editor_->setLineWrapMode(checked ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    });
    connect(findBtn_, &QToolButton::clicked, this, &JsonViewerWidget::openFindBar);
    connect(copyBtn_, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(editor_->toPlainText());
        updateStatus(quesail::trText(QStringLiteral("已复制 JSON")));
    });
    connect(findNextBtn_, &QToolButton::clicked, this, [this] { findMatch(false); });
    connect(findPrevBtn_, &QToolButton::clicked, this, [this] { findMatch(true); });
    connect(findInput_, &QLineEdit::textChanged, this, [this](const QString &query) {
        const int count = editor_->setSearchHighlight(query, -1);
        if (query.isEmpty())
            updateStatus(QString{});
        else
            updateStatus(count > 0 ? quesail::trText(QStringLiteral("%1 项")).arg(count)
                                   : quesail::trText(QStringLiteral("未找到匹配项")),
                         count == 0);
    });
    connect(findInput_, &QLineEdit::returnPressed, this, [this] { findMatch(false); });
    connect(findCloseBtn_, &QToolButton::clicked, this, [this] {
        findBar_->hide();
        editor_->setSearchHighlight({}, -1);
        updateStatus(QString{});
    });

    auto *findShortcut = new QShortcut(QKeySequence::Find, this);
    findShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(findShortcut, &QShortcut::activated, this, &JsonViewerWidget::openFindBar);
}

void JsonViewerWidget::setPlainText(const QString &text) {
    statusLabel_->clear();
    editor_->setPlainText(text);
    editor_->setSearchHighlight(findBar_->isVisible() ? findInput_->text() : QString{}, -1);
}

QString JsonViewerWidget::toPlainText() const {
    return editor_->toPlainText();
}

void JsonViewerWidget::setReadOnly(bool readOnly) {
    editor_->setReadOnly(readOnly);
}

bool JsonViewerWidget::isReadOnly() const {
    return editor_->isReadOnly();
}

void JsonViewerWidget::setToolbarVisible(bool visible) {
    toolbar_->setVisible(visible);
}

void JsonViewerWidget::setJsonFeaturesEnabled(bool enabled) {
    editor_->setJsonFeaturesEnabled(enabled);
    formatBtn_->setEnabled(enabled);
    minifyBtn_->setEnabled(enabled);
    foldAllBtn_->setEnabled(enabled);
    unfoldAllBtn_->setEnabled(enabled);
}

void JsonViewerWidget::setEditorObjectName(const QString &objectName) {
    editor_->setObjectName(objectName);
}

void JsonViewerWidget::openFindBar() {
    findBar_->show();
    findInput_->setFocus();
    findInput_->selectAll();
    if (!findInput_->text().isEmpty())
        editor_->setSearchHighlight(findInput_->text(), -1);
}

void JsonViewerWidget::runFormat(bool compact) {
    QString err;
    const bool ok = compact ? editor_->minifyJson(&err) : editor_->formatJson(&err);
    if (!ok) {
        updateStatus(err, true);
        return;
    }
    updateStatus(compact ? quesail::trText(QStringLiteral("已压缩 JSON"))
                         : quesail::trText(QStringLiteral("已格式化 JSON")));
}

void JsonViewerWidget::findMatch(bool backward) {
    const QString query = findInput_->text();
    if (query.isEmpty()) {
        editor_->setSearchHighlight({}, -1);
        updateStatus(QString{});
        return;
    }
    const QTextDocument::FindFlags flags =
        backward ? QTextDocument::FindBackward : QTextDocument::FindFlags{};
    bool found = editor_->find(query, flags);
    if (!found) {
        QTextCursor wrap = editor_->textCursor();
        wrap.movePosition(backward ? QTextCursor::End : QTextCursor::Start);
        editor_->setTextCursor(wrap);
        found = editor_->find(query, flags);
    }
    const int activePos = found ? editor_->textCursor().selectionStart() : -1;
    const int count = editor_->setSearchHighlight(query, activePos);
    if (!found)
        updateStatus(quesail::trText(QStringLiteral("未找到匹配项")), true);
    else
        updateStatus(count > 0 ? quesail::trText(QStringLiteral("%1 项")).arg(count) : QString{}, false);
}

void JsonViewerWidget::updateStatus(const QString &text, bool isError) {
    statusLabel_->setProperty("sqlSeverity", isError ? QStringLiteral("error") : QString{});
    statusLabel_->setText(text);
    if (statusLabel_->style()) {
        statusLabel_->style()->unpolish(statusLabel_);
        statusLabel_->style()->polish(statusLabel_);
    }
}

} // namespace quesail::ui
