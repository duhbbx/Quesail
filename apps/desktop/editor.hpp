#pragma once
#include "sql_text_view.hpp"
#include "sql_document_snapshot.hpp"
#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QMap>
#include <QPointer>
#include <QTextBlock>
#include <QVector>
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "editor_diagnostics.hpp"
#include "editor_completion.hpp"
#include "sql_workspace_usages_dialog.hpp"
struct MetadataAvailabilityInfo;
#include <functional>
#include <optional>
namespace quesail { struct CachedObjectName; struct ObjectIdentifierAtCursor; class SemanticGraph; }
namespace quesail::ui { class InlineFindBar; }
namespace quesail::sql { enum class Dialect; }
namespace quesail::sql::compiler { enum class RefactoringKind; }
namespace quesail::sql::optimizer { class SqlQueryGraph; }
struct ApplicationSettings;
struct BracketAnalysis;
struct ActiveStatementFrame;
enum class StatementFrameStyle : int;
class EditorStatementGutter;
class EditorGitGutter;
class EditorDebugOverlay;
// Appearance follows the nearest settings scope, including windows and dialogs.
QFont sqlTextFont(const QString &family = {}, int size = 12);
void setSqlTextAppearance(QWidget &, const QString &family, int size, int indent);
void installSqlTextAppearance(QWidget &);
void refreshSqlTextAppearances(QWidget &);
void bindLiveSqlDiagnosticStatus(class SqlEditor *editor, class QLabel *statusLabel, bool includeInsertHint = false);
void appendSqlToLog(QPlainTextEdit &, const QString &, quesail::DatabaseKind, const QString &prefix = {},
                    const std::shared_ptr<const QString> &copyText = {});
void appendQueryFailureToLog(QPlainTextEdit &, const QString &timestamp, const QString &summary);
void appendColoredLogText(QPlainTextEdit &, const QString &, const QColor &,
                          const std::shared_ptr<const QString> &copyText = {});
class QTextEdit;
void appendPlainLogText(QTextEdit &, const QString &);
void appendSqlToLog(QTextEdit &, const QString &, quesail::DatabaseKind,
                    const std::shared_ptr<const QString> &copyText = {});
void appendColoredLogText(QTextEdit &, const QString &, const QColor &,
                          const std::shared_ptr<const QString> &copyText = {});
QString logCopyTextAt(const QTextBlock &);
struct SqlHighlightState {
    std::size_t commentDepth = 0;
    QByteArray opener;
    bool operator==(const SqlHighlightState &other) const {
        return commentDepth == other.commentDepth && opener == other.opener;
    }
};
SqlHighlightState applySqlBlockColors(const QString &text, quesail::DatabaseKind kind, SqlHighlightState state,
                                      const std::function<void(int, int, const QColor &)> &apply);
bool applySqlBlockColors(const QString &text, quesail::DatabaseKind kind, bool inComment,
                         const std::function<void(int, int, const QColor &)> &apply);
QImage renderSqlCodeScreenshot(const QString &code, quesail::DatabaseKind kind, bool darkTheme = false);

class QContextMenuEvent;
class QDialog;
class QLineEdit;
class QCheckBox;
class QLabel;
class QHideEvent;
class QFrame;
class QTreeView;
namespace quesail { struct DebugVariable; struct DebugLineProfile; }
namespace quesail::ui { class DiagnosticCard; }

class SqlHighlighter;
class SqlReadOnlyView final : public SqlTextView {
    Q_OBJECT
public:
    enum class DdlDisplayMode { Raw, Formatted };
    explicit SqlReadOnlyView(QWidget* parent=nullptr);
    DdlDisplayMode displayMode() const { return displayMode_; }
    void setDisplayMode(DdlDisplayMode mode);
    QString sourceSql() const { return sourceSql_; }
    void setDialect(quesail::sql::compiler::Dialect);
    void setDatabaseKind(quesail::DatabaseKind);
    void setFormatStyle(const quesail::sql::compiler::FormatStyle &);
    void setSourceSql(const QString &);
    void setFormattingEnabled(bool enabled);
    QWidget *withActions(bool showCopy = true);
    void formatSql();
    void copySql();
    void foldAll() { foldAllBlocks(); }
    void unfoldAll() { unfoldAllBlocks(); }
    void refreshTheme();
signals:
    void formatStatusChanged(const QString &);
    void formatAvailabilityChanged();
    void displayModeChanged(DdlDisplayMode);
protected:
    void contextMenuEvent(QContextMenuEvent *) override;
private:
    bool canFormat() const;
    SqlHighlighter* highlighter_;
    quesail::sql::compiler::Dialect dialect_ = quesail::sql::compiler::Dialect::PostgreSQL;
    quesail::sql::compiler::SqlExtension extension_ = quesail::sql::compiler::SqlExtension::None;
    std::optional<quesail::sql::compiler::FormatStyle> formatStyle_;
    QString sourceSql_;
    QString formattedSql_;
    quint64 formatContext_ = 0;
    DdlDisplayMode displayMode_ = DdlDisplayMode::Raw;
    bool formattingEnabled_ = true, formatting_ = false, hasFormattedSql_ = false;
};

class SqlEditor : public SqlTextView {
    mutable QString snapshotText_;
    mutable int snapshotRevision_ = -1;
    mutable const QTextDocument *snapshotDocument_ = nullptr;
    mutable SqlDocumentSnapshotPtr documentSnapshot_;
    Q_OBJECT
public:
    explicit SqlEditor(QWidget* parent = nullptr, QWidget* completionHost = nullptr);
    ~SqlEditor() override;
    QString selectedSqlOrAll() const;
    static constexpr int largeTextThreshold = 1024 * 1024;
    static constexpr int largeLineCount = 50000;
    static constexpr int highlightedLinePrefix = 8192;
    static constexpr int sqlSelectionLimit = 256 * 1024;
    bool largeDocument() const { return largeDocument_; }
    bool hasBoundedSqlSelection() const;
    QString textSnapshot() const;
    SqlDocumentSnapshotPtr documentSnapshot() const;
    void installLargeDocument(QTextDocument *source);
    void setPlainText(const QString &text);

    void applyPreferences(const ApplicationSettings &, int fontSizeOverride = 0);
    void applyPreferences(int fontSize,int indentWidth,bool wordWrap,bool completion=true,int completionPrefix=1,
                          int completionDelayMs=150, double lineSpacing=1.0);
    void setCompletionTriggerDelayMs(int ms);
    int completionTriggerDelayMs() const;
    int zoomFontBySteps(int steps);
    void resetFontZoom();
    int currentFontPointSize() const { return currentFontSize_; }
    void setLineSpacingFactor(double factor);
    double lineSpacingFactor() const { return lineSpacingFactor_; }
    quesail::DatabaseKind databaseKind() const { return diagnosticKind_; }
    void setSnippetCompletions(QVector<QPair<QString,QString>> items, QHash<QString, QString> abbreviations = {}) {
        completionController_->setSnippets(std::move(items), std::move(abbreviations));
    }
    void setSqlToolsEnabled(bool conversion,bool optimization){conversionEnabled_=conversion;optimizationEnabled_=optimization;}
    void setDebugGutterEnabled(bool);
    bool isDebugGutterEnabled() const { return debugGutter_; }
    void setStatementGutterEnabled(bool enabled);
    bool statementGutterEnabled() const;
    void setStatementExecutionError(int line, const QString &error);
    void clearStatementExecutionErrorAtLine(int line);
    void clearStatementExecutionErrorsInRange(int startPos, int endPos);
    void clearStatementExecutionErrors();
    int resolveStatementAnchorLine(int startPos, int endPos) const;
    int statementGutterAnchorCount() const;
    QVector<int> statementGutterAnchorLines() const;
    QString statementExecutionErrorAtLine(int line) const;
    void refreshStatementGutterNow();
    EditorGitGutter *gitGutter() const { return gitGutter_.get(); }
    void setIndentGuidesEnabled(bool enabled);
    bool indentGuidesEnabled() const { return indentGuidesEnabled_; }
    void setStatementFrameEnabled(bool enabled);
    bool statementFrameEnabled() const { return statementFrameEnabled_; }
    void setStatementFrameStyle(StatementFrameStyle style);
    StatementFrameStyle statementFrameStyle() const { return statementFrameStyle_; }
    void setStatementFrameRiskHighlightEnabled(bool enabled);
    bool statementFrameRiskHighlightEnabled() const { return statementFrameRiskHighlight_; }
    void setRainbowBracketsEnabled(bool enabled);
    bool rainbowBracketsEnabled() const { return rainbowBracketsEnabled_; }
    void rehighlightSyntax();
    void rehighlightSyntaxBlock(const QTextBlock &block);
    void setBracketPairGuidesEnabled(bool enabled);
    bool bracketPairGuidesEnabled() const { return bracketPairGuidesEnabled_; }
    void setDebugBreakpoints(const QMap<int,QPair<bool,QString>>&);
    void setDebugExecutionLine(int,const QString& error={});
    void setDebugVariables(const QVector<quesail::DebugVariable>&, int activeLine = 0, bool isReplay = false);
    void clearDebugVariables();
    void setDebugLineProfile(const QSet<int>&, const QMap<int, quesail::DebugLineProfile>&);
    void clearDebugLineProfile();
    void setDebugVariableSlice(const QString&, const QSet<int>&, const QSet<int>&);
    void clearDebugVariableSlice();
    EditorDebugOverlay *debugOverlay() const { return debugOverlay_.get(); }
    void setDebugAssistanceEnabled(bool enabled, bool splTrace = false, bool jdbcTrace = false){
        debugAssistance_=enabled;
        splTraceAssistance_=splTrace;
        jdbcTraceAssistance_=jdbcTrace;
    }
    int debugLineAt(int y)const;

    void showFind(bool replace=false);
    void centerRangeInViewport(int start, int end, bool skipLeadingComments = false);
    void showCompletion(){if(!isReadOnly() && !largeDocument_){setFocus();completionController_->request(SqlCompletionController::Activation::Manual);}}
    void dismissCompletion();
    void showSignatureHelp();
    void dismissSignatureHelp();
    bool signatureHelpVisible() const;
    int signatureActiveParameter() const;
    int signatureActiveOverload() const;
    QString signaturePopupText() const;
    bool triggerDefinitionJump();
    QVector<SqlQuickFix> quickFixesAtCursor() const;
    bool applyQuickFix(const SqlQuickFix &fix);
    int applyAllQuickFixes();
    bool triggerQuickFix();
    bool findNext(bool backward=false);
    void replaceCurrent();
    void replaceAll();
    void indentLines(bool remove=false);
    void toggleLineComment();
    void setAdvanceCursorOnLineComment(bool enabled) { advanceCursorOnLineComment_ = enabled; }
    bool advanceCursorOnLineComment() const { return advanceCursorOnLineComment_; }
    static int computeSmartHomeColumn(const QString &lineText, int currentColumn);
    void moveCursorSmartHome(bool select = false);
    enum class LineTransformMode {
        QuoteSingle,
        QuoteDouble,
        WrapParens,
        TrimLines,
        SortAscending,
        DeduplicateLines,
        RemoveEmptyLines
    };
    static QString transformSelectedLines(const QString &text, LineTransformMode mode);
    bool convertSelectionToInList(bool quoteAllStrings = true);
    bool renameSqlAliasAtCursor(const QString &newAlias = {});
    bool renameSymbolAtCursor(const QString &newName = {});
    bool runRefactoring(quesail::sql::compiler::RefactoringKind kind);
    void setWorkspaceDocumentProvider(std::function<QVector<WorkspaceSqlDocument>()> provider);
    void invalidateWorkspaceAnalysis(std::uint64_t workspaceRevision);
    void goToLine();
    void copyCodeScreenshot();
    void saveCodeScreenshot();
    void setHighlightDialect(quesail::sql::compiler::Dialect);
    quesail::sql::compiler::Dialect highlightDialect() const { return highlightDialect_; }
    void setDatabaseContext(const quesail::ConnectionProfile&, const QString& database,
                            const QString& schema = {});
    void setDiagnosticContext(quesail::DatabaseKind, const QString& database={}, const QString& schema={},
                              bool calciteExtensions=false, quesail::sql::compiler::ServerVersionOptions versions = {});
    void setMetadataSyncState(const QString&);
    void setMetadataAvailability(const MetadataAvailabilityInfo &info);
    const MetadataAvailabilityInfo &metadataAvailability() const;
    void showCompletionInfoBanner(const QString &message, bool attention = false);
    void showCompletionAvailabilityBanner();
    void setCompletionMetadataPending(bool pending) { completionController_->setMetadataPending(pending); }
    void setScriptIncludeProvider(std::function<QStringList()> provider) { completionController_->setScriptIncludeProvider(std::move(provider)); }
    void setRedisKeys(QVector<QByteArray>);
    void setSearchCompletionContext(SearchCompletionContext);
    void setMetadataSnapshot(quesail::MetadataSnapshotPtr,
                             QVector<quesail::MetadataSnapshotPtr> related = {},
                             bool isolateDiagnostics = false);
    void setSemanticGraph(const quesail::SemanticGraph *graph) { semanticGraph_ = graph; }
    void setHoverDdlPreviewEnabled(bool enabled) { hoverDdlPreviewEnabled_ = enabled; }
    void setLocateInNavigationEnabled(bool enabled) { canLocateInNavigation_ = enabled; }
    void setEmacsKeybindingsEnabled(bool enabled);
    bool emacsKeybindingsEnabled() const;
    void setQuerySafetyPolicy(const quesail::QuerySafetyPolicy&);
    void setStaticLintEnabled(bool enabled);
    bool staticLintEnabled() const;
    void setDisabledLintRules(const QStringList &rules);
    QStringList disabledLintRules() const;
    void setInlayHintsEnabled(bool enabled);
    bool inlayHintsEnabled() const { return inlayHintsEnabled_; }
    void refreshInlayHintsNow() { refreshInlayHints(); }
    QVector<QPair<int, QString>> inlayHints() const;
    QPair<QString, QString> workspaceSymbolTargetAtCursor() const;
    std::shared_ptr<const quesail::sql::cst::RedNode> currentCstRoot() const;
    quesail::sql::cst::IncrementalCstStats lastCstEditStats() const;
    void setLiveSafetyMarks(QVector<SqlEditorDiagnostic>);
    const QVector<SqlEditorDiagnostic>& diagnostics() const { return diagnostics_; }
    QString diagnosticAtPosition(int position) const;
    QString diagnosticStatus() const { return diagnosticStatus_; }
    void setDiffLineHighlights(QVector<QPair<int, QColor>> highlights);
    void setHoverHighlightRange(int begin, int end);
    void clearHoverHighlightRange();
    QPair<int, int> hoverHighlightRange() const { return hoverHighlightRange_; }
    static QColor hoverHighlightColor();
    void refreshTheme();
    quesail::sql::compiler::SqlExtension sqlExtension() const { return extension_; }
    quesail::MetadataSnapshotPtr compilerMetadataSnapshot() const { return compilerMetadata_; }
    quesail::sql::compiler::ServerVersionOptions serverVersions() const;
    void setSessionLanguageState(const quesail::SessionLanguageState &state);
    void clearSessionLanguageState();
    const quesail::SessionLanguageState &sessionLanguageState() const { return sessionLanguageState_; }
    bool resolveNavigationTarget(int position, QString &schemaOut, QString &objectOut,
                                 QString *kindOut = nullptr) const;
    static bool shouldAutoTriggerCompletionOnSpace(const QString &inserted,
                                                   const QString &blockText,
                                                   int columnInBlock);
    static bool shouldAcceptCompletionOnKey(int key, Qt::KeyboardModifiers modifiers,
                                            bool acceptOnEnter = true);
    void setSmartFullwidthPunctuationEnabled(bool enabled) { smartFullwidthPunctuation_ = enabled; }
    bool smartFullwidthPunctuationEnabled() const { return smartFullwidthPunctuation_; }
    void setAutoCloseBracketsAndQuotesEnabled(bool enabled) { autoCloseBracketsAndQuotes_ = enabled; }
    bool autoCloseBracketsAndQuotesEnabled() const { return autoCloseBracketsAndQuotes_; }
    std::optional<QChar> convertTypedFullwidthPunctuation(const QString &prefixText,
                                                          QChar fullwidthChar) const;
    bool shouldConvertTypedFullwidthSemicolon(const QString &prefixText) const;
    bool expandAstSelection();
    bool shrinkAstSelection();
    std::pair<quesail::sql::compiler::Dialect, quesail::sql::compiler::LanguageOptions> sqlCompilerContext() const {
        return editorCompilerContext();
    }
    bool insertSnippetWithPlaceholders(const QString &rawSnippet);
    bool advanceSnippetTabStop();
    // Multi-cursor editing (Cmd+D / Cmd+Shift+L / Alt+Click / Esc) & local symbol linked editing
    bool selectNextOccurrence();
    bool selectAllOccurrences();
    bool addCursorAbove();
    bool addCursorBelow();
    bool toggleCursorAtViewportPos(const QPoint &viewportPos);
    bool handleMultiCursorMousePress(const QMouseEvent *event);
    bool handleMultiCursorShortcut(QKeyEvent *event);
    bool isMultiCursorShortcut(const QKeyEvent *event) const;
    bool wrapMultiCursorSelections(QChar openChar, QChar closeChar);
    bool startLinkedEditingAtCursor();
    void clearMultiCursors();
    void setMaxMultiCursors(int limit) { maxMultiCursors_ = qBound(100, limit, 10000); }
    int maxMultiCursors() const { return maxMultiCursors_; }
    bool hasMultiCursors() const { return !multiCursors_.isEmpty(); }
    int multiCursorCount() const { return multiCursors_.isEmpty() ? 1 : 1 + multiCursors_.size(); }
    QVector<QTextCursor> allCursors() const;
    // NoSQL JSON alignment (MongoDB / Elasticsearch)
    bool isJsonContext() const;
    bool formatJsonSelectionOrDocument(QString *error = nullptr);
    bool minifyJsonSelectionOrDocument(QString *error = nullptr);
    void foldAllJsonBlocks();
    void unfoldAllJsonBlocks();
    void foldAll() { if (isJsonContext()) foldAllJsonBlocks(); else foldAllBlocks(); }
    void unfoldAll() { if (isJsonContext()) unfoldAllJsonBlocks(); else unfoldAllBlocks(); }
    bool toggleJsonFoldAtLine(int line);
    int jsonFoldableBlockCount() const { return jsonFolds_.size(); }
    int jsonCollapsedBlockCount() const { return jsonCollapsed_.size(); }
    using SqlTextView::inputMethodQuery;
    QVariant inputMethodQuery(Qt::InputMethodQuery) const override;
signals:
    void largeDocumentChanged(bool);
    void highlightDialectChanged();
    void sourceDocumentReplaced();
    void diagnosticsChanged();
    void diagnosticStatusChanged(const QString&);
    void metadataAvailabilityChanged();
    void metadataRefreshRequested();
    void multiCursorCountChanged(int count);
    void insertPairHintChanged(const QString&);
    void objectNavigationRequested(const QString& schema, const QString& object, bool openDesign,
                                   const QString& kind);
    void locateInNavigationRequested(const quesail::CachedObjectName &target);
    void objectImportRequested(const QString& schema, const QString& object);
    void conversionRequested();
    void saveSnippetRequested();
    void aiSelectionRequested();
    void insertSnippetRequested();
    void optimizationRequested();
    void debugBreakpointRequested(int line,bool disable);
    void debugWatchRequested();
    void debugAssistRequested(int action);
    void workspaceUsagesRequested(const QString &objectName, const QString &columnName);
    void statementRunRequested(int documentOffset);
    void scriptIncludeOpenRequested(const QString &target, bool preferCurrentDir);
    void previewExpandedScriptRequested();

protected:
    bool eventFilter(QObject*,QEvent*) override;
    void paintEvent(QPaintEvent*) override;
    bool viewportEvent(QEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void hideEvent(QHideEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    bool handleCompletionKey(QKeyEvent*);
    bool completionVisible() const;
    int markerWidth() const override;
    QColor paintLineMarker(QPainter &, const QTextBlock &, int) override;
    void markerClicked(const QTextBlock &, Qt::KeyboardModifiers) override;
    void markerClickedAt(const QTextBlock &, int, Qt::KeyboardModifiers) override;
    QString markerTooltip(const QTextBlock &) const override;
    QString markerTooltipAt(const QTextBlock &, int) const override;
    void markerHovered(const QTextBlock &, int) override;
    void markerHoverLeft() override;
    void paintGutterOverlay(QPainter &painter, const QRect &clipRect) override;
    void contextMenuEvent(QContextMenuEvent*) override;
private:
    friend class EditorStatementGutter;
    friend class EditorGitGutter;
    friend class EditorDebugOverlay;
    friend void paintEditorIndentGuides(const SqlEditor &, const QRect &);
    friend void onEditorIndentGuideCursorMoved(SqlEditor &);
    friend const BracketAnalysis &ensureEditorBracketAnalysis(const SqlEditor &);
    friend void applyEditorRainbowBracketFormats(const SqlEditor &, int, const std::function<void(int, const QTextCharFormat &)> &);
    friend void syncEditorRainbowBracketHighlights(SqlEditor &);
    friend void appendEditorBracketPairSelections(const SqlEditor &, QList<QTextEdit::ExtraSelection> &);
    friend void paintEditorBracketPairMatch(const SqlEditor &, const QRect &);
    friend void paintEditorBracketPairGuides(const SqlEditor &, const QRect &);
    friend void onEditorBracketPairCursorMoved(SqlEditor &);
    friend void onEditorBracketPairViewportScrolled(SqlEditor &);
    friend const ActiveStatementFrame &ensureEditorStatementFrame(const SqlEditor &);
    friend void paintEditorStatementFrame(const SqlEditor &, const QRect &);
    friend void paintEditorStatementFrameGutterCap(const SqlEditor &, QPainter &, const QRect &);
    friend struct StatementFrameHelper;
    friend void onEditorStatementFrameCursorMoved(SqlEditor &);
    friend void onEditorStatementFrameDocumentChanged(SqlEditor &);
    quesail::sql::Dialect bracketLexicalDialect() const;
    std::unique_ptr<EditorStatementGutter> statementGutter_;
    std::unique_ptr<EditorGitGutter> gitGutter_;
    std::unique_ptr<EditorDebugOverlay> debugOverlay_;
    bool indentGuidesEnabled_ = true;
    bool rainbowBracketsEnabled_ = true;
    bool bracketPairGuidesEnabled_ = true;
    bool statementFrameEnabled_ = true;
    StatementFrameStyle statementFrameStyle_ = static_cast<StatementFrameStyle>(1);
    bool statementFrameRiskHighlight_ = true;
    mutable std::unique_ptr<ActiveStatementFrame> statementFrameCache_;
    QPair<int, int> lastStatementFrameBlocks_{-1, -1};
    int lastStatementFrameRisk_ = 0;
    bool lastStatementFrameHadSelection_ = false;
    int lastIndentGuideBlock_ = -1;
    mutable std::unique_ptr<BracketAnalysis> bracketCache_;
    QPair<int, int> lastActiveBracketPair_{-1, -1};
    QPair<int, int> lastMatchedCaretBracket_{-1, -1};
    int lastBracketScrollBlock_ = -1;
    bool rehighlightingRainbow_ = false;
    bool debugGutter_=false,debugAssistance_=false,splTraceAssistance_=false,jdbcTraceAssistance_=false;
    int debugLine_=0;
    QString debugError_;
    QMap<int,QPair<bool,QString>> debugBreakpoints_;
    SqlHighlighter* highlighter_;
    void enableLargeDocument();
    void checkDocumentSize(int position);
    void observeDocument();
    void highlightVisibleSql();
    struct HighlightedBlock {
        QTextBlock block;
        SqlHighlightState before;
        SqlHighlightState after;
    };
    QHash<int, HighlightedBlock> highlightedBlocks_;
    bool largeDocument_ = false;
    bool highlightInvalidated_ = true;
    quesail::sql::compiler::Dialect highlightDialect_ = quesail::sql::compiler::Dialect::PostgreSQL;
    int indentWidth_=4;
    int baseFontSize_ = 12;
    int currentFontSize_ = 12;
    void applyFontPointSize(int pt);
    bool completionEnabled_=true;
    bool completionAcceptOnEnter_ = true;
    bool uppercaseKeywordsOnSpace_ = false;
    bool smartFullwidthPunctuation_ = true;
    bool autoCloseBracketsAndQuotes_ = true;
    bool applyingAstSelection_ = false;
    QVector<QPair<int, int>> astSelectionStack_;
    std::pair<quesail::sql::compiler::Dialect, quesail::sql::compiler::LanguageOptions> editorCompilerContext() const;
    void syncCstEdit(int position, int removed, int added);
    mutable std::unique_ptr<quesail::sql::cst::IncrementalCstSession> cstSession_;
    mutable std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> queryGraph_;
    std::uint64_t catalogVersion_ = 1;
    mutable quesail::sql::compiler::Dialect cstDialect_ = quesail::sql::compiler::Dialect::PostgreSQL;
    mutable quesail::sql::compiler::SqlExtension cstExtension_ = quesail::sql::compiler::SqlExtension::None;
    mutable QString cstTrackedText_;
    mutable quesail::sql::cst::IncrementalCstStats lastCstStats_{};
    bool handleAutoCloseKey(QKeyEvent *event);
    bool completionPrefixOnly_ = false;
    int completionPrefix_=1;
    double lineSpacingFactor_ = 1.0;
    bool conversionEnabled_=false,optimizationEnabled_=false;
    SqlDiagnosticController* diagnosticController_;
    QVector<SqlUnreferencedOutput> unreferencedOutputs_;
    QVector<SqlNavigationReference> navigation_;
    QVector<SqlAliasReference> aliasReferences_;
    const SqlNavigationReference *navigationReference(int position) const;
    QVector<SqlEditorDiagnostic> diagnostics_, localDiagnostics_, liveSafetyMarks_;
    QVector<SqlQuickFix> localQuickFixes_;
    struct SqlInlayHint {
        int lineNumber = 0;
        QString text;
    };
    QVector<SqlInlayHint> inlayHints_;
    bool inlayHintsEnabled_ = true;
    int cachedSymbolHighlightRev_ = -1;
    int cachedSymbolHighlightPos_ = -1;
    QVector<QPair<int, int>> cachedSymbolHighlightRanges_;
    QVector<bool> cachedSymbolHighlightIsWrite_;
    void refreshInlayHints();
    QVector<QPair<int, QColor>> diffLineHighlights_;
    void refreshDiagnostics();
    QString diagnosticStatus_;
    QString lastEmittedDiagnosticStatus_;
    std::shared_ptr<MetadataAvailabilityInfo> metadataAvailability_;
    quesail::sql::compiler::ServerVersionOptions serverVersions_;
    quesail::SessionLanguageState sessionLanguageState_;
    quesail::DatabaseKind diagnosticKind_ = quesail::DatabaseKind::Unknown;
    QString diagnosticDatabase_, diagnosticSchema_;
    quesail::MetadataSnapshotPtr compilerMetadata_;
    QVector<quesail::MetadataSnapshotPtr> compilerRelatedMetadata_;
    const quesail::SemanticGraph *semanticGraph_ = nullptr;
    quesail::sql::compiler::SqlExtension extension_ = quesail::sql::compiler::SqlExtension::None;
    bool hoverDdlPreviewEnabled_ = true;
    bool canLocateInNavigation_ = false;
    bool emacsKeybindings_ = false;
    bool advanceCursorOnLineComment_ = false;
    bool handleEmacsKey(QKeyEvent*);
    bool handCursorActive_ = false;
    QString lastInsertPairHint_;
    mutable bool insertKeywordScanDirty_ = true;
    mutable bool docHasInsertKeyword_ = false;
    std::optional<quesail::MetadataObject> metadataObjectAt(
        int position, quesail::ObjectIdentifierAtCursor *unbound = nullptr) const;
    QVector<QTextCursor> snippetTabStops_;
    QTextCursor snippetExtent_;
    void clearSnippetStops();
    QVector<QTextCursor> multiCursors_;
    int maxMultiCursors_ = 1000;
    bool handleMultiCursorKey(QKeyEvent *event);
    void applyMultiCursorEdit(const std::function<void(QTextCursor &)> &fn);
    void normalizeMultiCursors();
    struct JsonCollapsedRange {
        QTextBlock first;
        QTextBlock last;
    };
    QTimer jsonFoldTimer_;
    QMap<int, int> jsonFolds_;
    QMap<int, int> jsonCollapsedEnds_;
    QVector<JsonCollapsedRange> jsonCollapsed_;
    QVector<QTextBlock> jsonHidden_;
    bool updatingJsonVisibility_ = false;
    void scheduleJsonFolds(int delayMs = 200);
    void recomputeJsonFolds();
    void applyJsonFolds();
    void expandAllJsonFolds();
    void revealJsonLine(const QTextBlock &block);
    int jsonFoldAtLine(int line) const;
    bool transformJsonSelectionOrDocument(bool compact, QString *error);
    void updateEditorSelections();
    void appendHoverHighlightSelection(int maxDocPos, QList<QTextEdit::ExtraSelection> &selections) const;
    QPair<int, int> hoverHighlightRange_{-1, -1};
    void scheduleEditorSelections();
    void requestCompletionForText(const QString&);
    bool selectionUpdatePending_=false;
    quesail::ui::DiagnosticCard* diagnosticCard_;
    QPointer<QTreeView> completionList_;
    QPointer<QFrame> signaturePopup_;
    quint64 signatureRequestId_ = 0;
    void positionSignaturePopup();
    SqlCompletionController* completionController_;
    int completionRevision_=0;
    bool acceptCompletion(const QModelIndex&);
    void showCompletionList();
    QLabel *completionLoading_ = nullptr;
    void setCompletionWaiting(bool);
    quesail::ui::InlineFindBar *findBar_ = nullptr;
    QVector<QPair<int, int>> findMatches_;
    int activeFindMatch_ = -1;
    bool findMatchesCapped_ = false;
    QPair<int, int> findSelectionBounds_{-1, -1};
    bool findSelectionDirty_ = false;
    bool editorMouseDown_ = false;
    bool windowWasInactive_ = false;
    bool suppressActivationDrag_ = false;
    bool resettingMousePress_ = false;
    QElapsedTimer lastWindowActivate_;
    void handleEditorActivationEvent(QEvent *event);
    bool filterViewportMouseSelection(QEvent *event);
    void repositionFindBar();
    bool closeFindBar();
    void refreshFindMatches(bool jumpToNearest);
    void appendFindHighlightSelections(int maxDocPos, QList<QTextEdit::ExtraSelection> &selections) const;
    std::function<QVector<WorkspaceSqlDocument>()> workspaceDocumentProvider_;
    void transformLines(int operation);
    void addSqlFormatContextMenu(QMenu &menu);
    bool formatCurrentStatement();
    bool formatSelectionOrDocumentWithPreset(const QString &presetId);
    bool copySelectionOrDocumentAsCodeString(quesail::sql::compiler::CodeStringStyle codeStyle);
};

struct CommentFoldRegion {
    QString label;
    int startLine = 0; // 1-based inclusive
    int endLine = 0;   // 1-based inclusive
    int depth = 0;     // 0 for top-level
};
QVector<CommentFoldRegion> extractCommentFoldRegions(const QString& text);
QVector<QVector<int>> computeIndentGuideColumns(const QString& text, int indentWidth = 4);

struct EditorCursorRange {
    int start = 0;
    int end = 0;
};
struct MultiCursorPasteEdit {
    int start = 0;
    int end = 0;
    QString text;
};
QVector<MultiCursorPasteEdit> planMultiCursorPaste(const QVector<EditorCursorRange>& selections,
                                                   const QString& clipboardText);
QString computeNextLineIndentation(const QString& previousLineText,
                                   bool autoIndentEnabled = true,
                                   bool indentAfterBlankLine = false);
