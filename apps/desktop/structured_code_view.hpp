#pragma once

#include "json_code_view.hpp"

#include <QMap>
#include <QString>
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

namespace quesail::ui {

class Button;
class Select;
class TextInput;

/**
 * Supported structured content formats for theme-aware lexing, formatting, and folding.
 */
enum class StructuredCodeFormat {
    Plain,
    Json,
    Xml,
    Yaml,
    Toml,
    Properties
};

/**
 * Normalizes a format key ("json", "xml", "yaml", "yml", "toml", "properties", "ini", "text", etc.).
 */
StructuredCodeFormat structuredCodeFormatFromName(const QString &name);

/**
 * Returns a short display label for a structured code format.
 */
QString structuredCodeFormatLabel(StructuredCodeFormat format);

/**
 * Checks whether @p text looks like XML within bounded size; optionally returns 2-space indented XML.
 */
bool looksLikeXmlText(const QString &text, QString *formattedOut = nullptr);

/**
 * Heuristic check for YAML documents (key: value hierarchy, document markers, or list items).
 */
bool looksLikeYamlText(const QString &text);

/**
 * Heuristic check for TOML configuration text ([section] headers and key = value assignments).
 */
bool looksLikeTomlText(const QString &text);

/**
 * Heuristic check for Java/Spring `.properties` / INI-like key=value or key:value text.
 */
bool looksLikePropertiesText(const QString &text);

/**
 * Detects the best-matching structured format for @p text (Json -> Xml -> Toml -> Yaml -> Properties -> Plain).
 */
StructuredCodeFormat detectStructuredCodeFormat(const QString &text);

/**
 * Computes multi-line fold ranges (zero-based start line -> inclusive end line) for XML `<tag>...</tag>` blocks.
 */
QMap<int, int> computeXmlFoldRanges(const QString &text, int maxLines = 50000);

/**
 * Computes multi-line indent-based fold ranges for YAML documents.
 */
QMap<int, int> computeYamlFoldRanges(const QString &text, int maxLines = 50000);

/**
 * Computes `[section]` / `[[array]]` and multi-line table/array fold ranges for TOML documents.
 */
QMap<int, int> computeTomlFoldRanges(const QString &text, int maxLines = 50000);

/**
 * Computes `[section]` or grouped comment/prefix fold ranges for `.properties` files.
 */
QMap<int, int> computePropertiesFoldRanges(const QString &text, int maxLines = 50000);

/**
 * Dispatches fold range calculation for any StructuredCodeFormat.
 */
QMap<int, int> computeStructuredFoldRanges(const QString &text,
                                           StructuredCodeFormat format,
                                           int maxLines = 50000);

/**
 * Formats @p text according to @p format (2-space indentation for JSON/XML, normalized indentation for YAML/TOML/Properties).
 */
bool formatStructuredText(const QString &text,
                          StructuredCodeFormat format,
                          QString *formattedOut,
                          QString *error = nullptr);

/**
 * Compacts @p text for formats supporting minification (JSON and XML).
 */
bool minifyStructuredText(const QString &text,
                          StructuredCodeFormat format,
                          QString *minifiedOut,
                          QString *error = nullptr);

/**
 * Multi-format theme-aware structured code editor extending JsonCodeEdit so existing
 * `JsonCodeEdit*` callers and objectName lookups remain seamlessly compatible.
 */
class StructuredCodeEdit : public JsonCodeEdit {
    Q_OBJECT

public:
    explicit StructuredCodeEdit(QWidget *parent = nullptr);
    ~StructuredCodeEdit() override;

    void setFormat(StructuredCodeFormat format);
    StructuredCodeFormat format() const { return format_; }

    void setPlainText(const QString &text);
    bool formatContent(QString *error = nullptr);
    bool minifyContent(QString *error = nullptr);
    bool isValidContent(QString *error = nullptr) const;
    bool supportsMinify() const;

    void foldCurrentBlock();
    void foldAll();
    void unfoldAll();
    bool toggleFoldAtLine(int line);

    int foldableBlockCount() const;
    int collapsedBlockCount() const;
    int structuredGutterWidth() const;

public slots:
    void refreshStructuredTheme();

protected:
    void changeEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

private:
    class StructuredGutter;
    class StructuredHighlighter;
    struct CollapsedRange {
        QTextBlock first;
        QTextBlock last;
    };

    bool usesStructuredMode() const;
    void updateStructuredMargins();
    void scheduleStructuredFoldRecompute(int delayMs = 200);
    void recomputeStructuredFoldRanges();
    void applyStructuredFolds();
    void updateStructuredMatchSelections();
    int structuredFoldStartForCursor() const;
    void paintStructuredGutter(QPaintEvent *event);
    bool handleStructuredGutterPress(QMouseEvent *event);
    QTextBlock structuredBlockAtViewportY(int y) const;

    StructuredCodeFormat format_ = StructuredCodeFormat::Plain;
    StructuredGutter *structuredGutter_ = nullptr;
    StructuredHighlighter *structuredHighlighter_ = nullptr;
    QTimer structuredFoldTimer_;
    QMap<int, int> structuredFolds_;
    QMap<int, int> structuredCollapsedEnds_;
    QVector<CollapsedRange> structuredCollapsed_;
    bool updatingVisibility_ = false;
};

/**
 * Reusable multi-format structured viewer/editor panel with Format, Minify, Fold All,
 * Unfold All, Word Wrap, Find, Copy, and optional format selector.
 */
class StructuredCodeViewerWidget final : public QWidget {
    Q_OBJECT

public:
    explicit StructuredCodeViewerWidget(QWidget *parent = nullptr);

    StructuredCodeEdit *editor() const { return editor_; }
    void setFormat(StructuredCodeFormat format);
    StructuredCodeFormat format() const;
    void setFormatSelectorVisible(bool visible);
    void setPlainText(const QString &text);
    QString toPlainText() const;
    void setReadOnly(bool readOnly);
    bool isReadOnly() const;
    void setToolbarVisible(bool visible);
    void setEditorObjectName(const QString &objectName);
    void openFindBar();

signals:
    void formatChanged(quesail::ui::StructuredCodeFormat format);

private:
    void runFormat(bool compact);
    void findMatch(bool backward);
    void updateStatus(const QString &text, bool isError = false);
    void syncToolbarButtons();

    QWidget *toolbar_ = nullptr;
    Select *formatSelect_ = nullptr;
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

    StructuredCodeEdit *editor_ = nullptr;
};

} // namespace quesail::ui
