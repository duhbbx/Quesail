#pragma once

#include <QJsonDocument>
#include <QMap>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTimer>
#include <QVector>
#include <QWidget>

class QContextMenuEvent;
class QEvent;
class QLabel;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QSyntaxHighlighter;

namespace quesail::ui {

class Button;
class JsonCodeEdit;
class TextInput;

/**
 * Checks whether @p text looks like a valid JSON object or array within bounded size.
 */
bool looksLikeJsonText(const QString &text, QJsonDocument *parsedOut = nullptr);

/**
 * Computes string-aware multi-line `{ ... }` and `[ ... ]` fold ranges mapping
 * zero-based start line -> inclusive end line.
 */
QMap<int, int> computeJsonFoldRanges(const QString &text, int maxLines = 50000);

/**
 * Unified, theme-aware JSON code editor & viewer supporting syntax highlighting,
 * bracket pair highlights, 2-space formatting, compaction, and line/brace folding.
 */
class JsonCodeEdit : public QPlainTextEdit {
    Q_OBJECT

public:
    explicit JsonCodeEdit(QWidget *parent = nullptr);
    ~JsonCodeEdit() override;

    void setJsonFeaturesEnabled(bool enabled);
    bool jsonFeaturesEnabled() const { return jsonEnabled_; }

    void setPlainText(const QString &text);
    bool formatJson(QString *error = nullptr);
    bool minifyJson(QString *error = nullptr);
    bool isValidJson(QString *error = nullptr) const;

    void foldCurrentBlock();
    void foldAll();
    void unfoldAll();
    bool toggleFoldAtLine(int line);

    int foldableBlockCount() const { return folds_.size(); }
    int collapsedBlockCount() const { return collapsed_.size(); }
    int gutterWidth() const;
    int setSearchHighlight(const QString &query, int activePos = -1);

public slots:
    void refreshTheme();

protected:
    void changeEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    int appendSearchHighlightSelections(QList<QTextEdit::ExtraSelection> &extras) const;
    const QString &searchHighlightQuery() const { return searchHighlightQuery_; }
    int searchHighlightActivePos() const { return searchActivePos_; }

private:
    class Gutter;
    class Highlighter;
    struct CollapsedRange {
        QTextBlock first;
        QTextBlock last;
    };

    void updateMargins();
    void scheduleFoldRecompute(int delayMs = 200);
    void recomputeFoldRanges();
    void applyFolds();
    void updateBracketMatchSelections();
    int foldStartForCursor() const;
    void paintGutter(QPaintEvent *event);
    bool handleGutterPress(QMouseEvent *event);
    QTextBlock blockAtViewportY(int y) const;

    Gutter *gutter_ = nullptr;
    Highlighter *highlighter_ = nullptr;
    QTimer foldTimer_;
    QMap<int, int> folds_;
    QMap<int, int> collapsedEnds_;
    QVector<CollapsedRange> collapsed_;
    bool jsonEnabled_ = true;
    bool updatingVisibility_ = false;
    QString searchHighlightQuery_;
    int searchActivePos_ = -1;
};

/**
 * Reusable JSON viewer/editor panel with a compact toolbar (Format, Minify,
 * Fold All, Unfold All, Word Wrap, Find, Copy) and collapsible inline search bar.
 */
class JsonViewerWidget final : public QWidget {
    Q_OBJECT

public:
    explicit JsonViewerWidget(QWidget *parent = nullptr);

    JsonCodeEdit *editor() const { return editor_; }
    void setPlainText(const QString &text);
    QString toPlainText() const;
    void setReadOnly(bool readOnly);
    bool isReadOnly() const;
    void setToolbarVisible(bool visible);
    void setJsonFeaturesEnabled(bool enabled);
    void setEditorObjectName(const QString &objectName);
    void openFindBar();

private:
    void runFormat(bool compact);
    void findMatch(bool backward);
    void updateStatus(const QString &text, bool isError = false);

    QWidget *toolbar_ = nullptr;
    Button *formatBtn_ = nullptr;
    Button *minifyBtn_ = nullptr;
    Button *foldAllBtn_ = nullptr;
    Button *unfoldAllBtn_ = nullptr;
    Button *wrapBtn_ = nullptr;
    Button *findBtn_ = nullptr;
    Button *copyBtn_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QWidget *findBar_ = nullptr;
    TextInput *findInput_ = nullptr;
    Button *findPrevBtn_ = nullptr;
    Button *findNextBtn_ = nullptr;
    Button *findCloseBtn_ = nullptr;

    JsonCodeEdit *editor_ = nullptr;
};

} // namespace quesail::ui
