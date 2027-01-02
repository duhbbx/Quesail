#pragma once
#include "quesail/ai_profiles.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql_file_task.hpp"
namespace quesail { struct AppLockPolicyConfig; }
namespace quesail::sql::optimizer { struct PlannerOptions; }
#include "workspace_tab_settings.hpp"
#include <QHash>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>
#include <Qt>
#include <functional>
#include <memory>
class QJsonObject;
class QWidget;
class AgentMcpRuntime;
enum class SshCursorStyle { Remote, Block, Bar, Underline };
enum class StatementFrameStyle : int { FullWidth = 0, Compact = 1 };
inline QString statementFrameStyleKey(StatementFrameStyle style) {
    return style == StatementFrameStyle::Compact ? QStringLiteral("compact") : QStringLiteral("full");
}
inline StatementFrameStyle parseStatementFrameStyle(const QString &raw) {
    return raw.trimmed().compare(QStringLiteral("full"), Qt::CaseInsensitive) == 0
        ? StatementFrameStyle::FullWidth
        : StatementFrameStyle::Compact;
}
struct DatabaseConsoleSettings {
    static constexpr int minFontSize = 8, maxFontSize = 24;
    static constexpr int maxInputLines = 10000, maxResultRows = 5000, maxRetainedLines = 20000;
    int inputFontSize = 12, outputFontSize = 12;
    int inputLines = 1000, resultRows = 100, retainedLines = 500;
};

struct ObjectNavigationSettings {
    bool showSystemObjects = true;
    bool showColumns = true;
    bool showCounts = true;
    bool showComments = false;
    bool prefetchCounts = true;
    bool showTableRowCounts = false;
    bool showColumnNullability = false;
    bool sortObjectsAlphabetically = true;
    bool sortColumnsAlphabetically = false;
    bool sortCaseInsensitive = true;
    bool skipLinkedServers = false;
    bool autoRefreshOnExpand = false;
    int catalogObjectLimit = 1000;
    QString hiddenTablePrefixes;
};

struct ProductionWatermarkSettings {
    bool enabled = true;
    QString customText;
    bool showConnectionInfo = true;
    bool showTimestamp = false;
    QString tone = QStringLiteral("danger"); // danger | warning | accent | neutral
    int fontSize = 12;        // 8..32 pt
    int opacityPercent = 8;   // 2..45 %
    int angle = -24;          // -90..90 deg
    int gapX = 110;           // 20..400 px
    int gapY = 92;            // 20..400 px
    bool operator==(const ProductionWatermarkSettings &o) const {
        return enabled == o.enabled && customText == o.customText &&
               showConnectionInfo == o.showConnectionInfo &&
               showTimestamp == o.showTimestamp && tone == o.tone &&
               fontSize == o.fontSize && opacityPercent == o.opacityPercent &&
               angle == o.angle && gapX == o.gapX && gapY == o.gapY;
    }
    bool operator!=(const ProductionWatermarkSettings &o) const { return !(*this == o); }
};

struct SqlParamSyntaxPolicy {
    bool positional = true;
    bool colon = true;
    bool mustache = true;
    bool dollarBrace = true;
    bool operator==(const SqlParamSyntaxPolicy &o) const {
        return positional == o.positional && colon == o.colon &&
               mustache == o.mustache && dollarBrace == o.dollarBrace;
    }
    bool operator!=(const SqlParamSyntaxPolicy &o) const { return !(*this == o); }
};

struct SqlParamSubstitutionSettings {
    bool enabled = true;
    SqlParamSyntaxPolicy defaultPolicy;
    QHash<QString, SqlParamSyntaxPolicy> perDialect;
    bool operator==(const SqlParamSubstitutionSettings &o) const {
        return enabled == o.enabled && defaultPolicy == o.defaultPolicy &&
               perDialect == o.perDialect;
    }
    bool operator!=(const SqlParamSubstitutionSettings &o) const { return !(*this == o); }
};

struct ApplicationSettings {
    QString uiFontFamily;   // Empty uses the platform default UI font chain.
    int uiFontSize = 12;    // Base UI font size in px (10..20).
    int perfLogThresholdMs = 100;
    int hangCaptureThresholdMs = 1000;
    QString editorFontFamily; // Empty uses the default SQL font.
    QString exportDirectory;  // Empty follows the operating system download directory.
    QString themeMode = QStringLiteral("light");
    QString uiLanguage = QStringLiteral("zh_CN");
    QString keymapPreset = QStringLiteral("default");
    QString restoreNavigationState = QStringLiteral("groups");

    bool restoreWorkspace = true, switchProjectSessions = true, disconnectPrivateConnectionsOnProjectSwitch = false, editorWordWrap = false, resultsBeside = false, autoMetadata = true,
         editorCompletion = true, vimModeEnabled = false, automaticUpdateCheck = true, debugLogEnabled = false,
         perfLogEnabled = true, hangWatchdogEnabled = true, showStatusBarPerfBadge = false,
         recordQueryHistory = true,
         piiMaskingEnabled = false, prodDefaultReadOnly = true,
         defaultTablePkSortDescending = false, hoverDdlPreview = true,
         minimalSqlIdentifierQuoting = false, showGridColumnComments = true,
         gridTypeColorCoding = false,
         freezeTransposedFieldColumns = true,
         allowExplicitColumnQueryEditing = true,
         queryContinueOnError = false,
         preferDedicatedWorkbenchOnNewQuery = false,
         defaultQueryRunCurrent = false, confirmBeforeExit = false,
         formatSqlOnSave = false, autoReloadExternalScripts = false,
         advanceCursorOnLineComment = false, showResultTabTooltips = true,
         showIndentGuides = true, rainbowBrackets = true, showBracketPairGuides = true, editorStringFontBold = false,
         highlightCurrentStatement = true, statementFrameRiskHighlight = true,
         autoDetectUniqueKey = true,
         appLockEnabled = false, appLockOnColdStart = false,
         appLockBiometricEnabled = true, appLockOnSystemSleep = true,
         appLockOnScreenLock = true, appLockPauseMcp = true,
         prettyPrintJsonByDefault = true, preservePostgresSearchPath = false,
         caseInsensitiveTableSort = true,
         promptOnProductionDml = true, preserveLocalhostSocketHostname = true,
         autoConnectOnStartup = false, showConnectionLostWarning = true,
         stackedMultiQueryResults = false,
         disableFkDictionaryOnEdit = false, useMonospaceGridFont = false,
         prominentConnectionColorBanner = true, lowercaseGeneratedSqlKeywords = false,
         autofocusEditorOnNewTab = true, colorCodeTabsByConnection = true,
         confirmCloseUnsavedQueryTab = true, alwaysPrettyPrintJsonCells = false,
         disableAutoPkOrderOnPreview = false, showColumnTypeInGridHeader = false,
         capitalizeGeneratedTableAliases = false,
         disableBackgroundMetadataQueries = false, autoCloseConnectionOnLastTabClose = false,
         displayBinaryAsHex = false,
         disableResultDataExport = false, keepOutputTabsOpenAfterExport = true,
         skipInitialDataTypeCatalogRead = false, showMultiQueryStatisticsPane = true,
         alwaysShowTabBar = true, quoteSnowflakeIdentifiers = false,
         openMultiQueryResultsInSeparateTabs = true, autoCommitReadOnlyTableBrowse = true,
         closeAllTabsOnDisconnect = false, deferPasswordPromptUntilStartupComplete = true,
         lockProtectedConnectionEdits = false, autoUppercaseTableIdentifiers = false,
         hideFilterDropHint = false, highContrastThemeMode = false,
         enableAiFeatures = true, jsonViewerWordWrap = true,
         compactDataGridHeader = false, detachResultsIntoSeparateWindow = false,
         alternatingPropertiesRowColors = true, sqlLineCommentInsertSpace = true,
         persistCustomKeymapAcrossSessions = true,
         showIndentationGuides = false, showGutterExecutionStatus = true,
         rememberWindowSize = true, compactCollapsedSidebar = true,
         nonBlockingMqttSubscriptionEditor = true,
         sqlEditorWordWrap = false, autoTriggerAutocomplete = true,
         insertSpaceAfterCompletion = false, trimPastedCellWhitespace = false,
         keepQuickLookWindowOnAppSwitch = false, showResultRowNumbers = true,
         requireNameConfirmOnDrop = true, checkExternalDepsOnTableSave = true,
         isolateHighRiskNativeDrivers = false;
    int navigatorRowHeightPx = 24;
    int navigatorFontSizePt = 13;
    QString defaultTablePropertiesTab = QStringLiteral("ddl");
    QString defaultCopyFormat = QStringLiteral("tsv");
    int appLockIdleMinutes = 15;
    int idleSessionTimeoutMinutes = 15;
    int defaultResultFetchSize = 0;
    int gridAlternatingRowGroupSize = 1;
    int tableDescriptionFontSize = 12;
    int queryHistoryRetentionDays = 90;
    int commentEditorVisibleLines = 5;
    QString lastFileDialogDirectory;
    QString gridHeaderSortIconStyle = QStringLiteral("default");
    QString connectionListSortMode = QStringLiteral("manual");
    QString appLockSaltHex;
    QString appLockHashHex;
    QString gridFontFamily;
    int gridFontSize = 12;
    QString gridFontPreset = QStringLiteral("tabular");
    bool gridTabularNumbers = true;
    QString gridNumericAlign = QStringLiteral("right");
    QString gridRowDensity = QStringLiteral("standard");
    bool gridHighlightMatchingValues = false;
    bool gridShowInvisibleChars = false;
    QString lastExportFormat = QStringLiteral("csv");
    int defaultTablePageSize = 100;
    int maxGridColumnWidth = 360;
    QString displayTimezone = QStringLiteral("System");
    QString damengVarcharUnit = QStringLiteral("auto");
    QString dataEditorInitialFocus = QStringLiteral("grid");
    QString multiResultLayout = QStringLiteral("tabs");
    QString querySplitLayout = QStringLiteral("vertical");
    struct FileAssociationSettings {
        bool associateSql = true;
        bool associateModel = true;
        bool associateSqlite = true;
        bool associateDuckDb = true;
        bool associateCsv = false;
        bool associateParquet = false;
    } fileAssociations;
    bool completionAcceptOnEnter = true;
    bool sqlStaticLintEnabled = true;
    bool sqlInlayHintsEnabled = true;
    QStringList sqlLintDisabledRules;
    QString sqlLintRuleConfigJson;
    bool uppercaseKeywordsOnSpace = false;
    bool smartFullwidthPunctuation = true;
    bool autoCloseBracketsAndQuotes = true;
    bool completionQualifyWithAlias = false;
    QString completionAutoTableAlias = QStringLiteral("off");
    QString completionTableAliasStyle = QStringLiteral("initials");
    bool completionTableAliasUseAs = false;
    bool completionSequenceNames = true;
    bool completionPrefixOnly = false;
    int completionMinPrefix = 1;
    int completionTriggerDelayMs = 150;
    int multiCursorMaxSelections = 1000;
    QString savedSqlOpenTarget = QStringLiteral("saved");
    QString aiGeneratedSqlTarget = QStringLiteral("current");
    QString unsavedSqlOnExit = QStringLiteral("keep");
    bool includeDatabaseInGeneratedSql = false;
    SqlParamSubstitutionSettings sqlParamSubstitution;
    double editorLineSpacing = 1.0;
    int editorFontSize = 12, editorIndentWidth = 4, queryRowLimit = 1000;
    int queryStatementLimit = quesail::sql::defaultQueryStatements;
    int sqlFileStatementLimit = quesail::defaultSqlFileStatements;
    quesail::QuerySafetyPolicy querySafety;
    ProductionWatermarkSettings productionWatermark;
    QString storageAlertJson;
    DatabaseConsoleSettings databaseConsole;
    ObjectNavigationSettings objectNavigation;
    WorkspaceTabSettings workspaceTabs;
    quesail::SshSessionOptions sshDefaults;
    SshCursorStyle sshCursorStyle = SshCursorStyle::Remote;
    StatementFrameStyle statementFrameStyle = StatementFrameStyle::Compact;
    bool sshCursorBlink = true;

    int optimizerAssumedRows = 10000, optimizerMemoryMiB = 64, optimizerTimeMs = 2000, optimizerGroups = 2048,
        optimizerMemoMiB = 64;

    double optimizerCpuWeight = 1, optimizerIoWeight = 100, optimizerMemoryWeight = 0;

    bool optimizerFilterPushdown = true, optimizerJoinCommute = true, optimizerJoinAssociate = true;

    bool optimizerHep = true;

    quesail::sql::compiler::FormatStyle formatting;
    struct CustomFormatProfile {
        QString name;
        QString config;
    };
    QString activeFormatPreset = QStringLiteral("Readable");
    QVector<CustomFormatProfile> customFormatProfiles;
    QHash<QString, QString> dialectFormatOverrides;
    bool discoverProjectFormatConfig = true;
};

QString normalizeProductionWatermarkTone(const QString &tone);
ProductionWatermarkSettings normalizedProductionWatermarkSettings(const ProductionWatermarkSettings &settings);
ProductionWatermarkSettings readProductionWatermarkSettings(const QJsonObject &obj);
QJsonObject writeProductionWatermarkSettings(const ProductionWatermarkSettings &settings);
void applyProductionWatermarkSettings(const ProductionWatermarkSettings &settings);

quesail::sql::optimizer::PlannerOptions

optimizationOptions(const ApplicationSettings &);

ApplicationSettings loadApplicationSettings(const QString &path);

void saveApplicationSettings(const QString &path, const ApplicationSettings &);

inline constexpr int aiSettingsCategory = 10;
inline constexpr int mcpSettingsCategory = 11;
inline constexpr int aboutSettingsCategory = 12;

class ApplicationSettingsEditor {
public:
    ApplicationSettingsEditor(QWidget *parent, const QString &path, const ApplicationSettings &initial,
                              QHash<QString, quesail::AiProfileSecrets> *secrets = nullptr,
                              AgentMcpRuntime *runtime = nullptr);
    ~ApplicationSettingsEditor();
    bool open(quesail::sql::compiler::Dialect dialect, std::function<QString()> sample, int category,
              const QVector<quesail::ConnectionProfile> &profiles, const QString &connection = {},
              const QString &database = {});
    void setLiveAppearancePreviewCallback(
        std::function<void(const QString &themeMode, const QString &uiLanguage,
                           const QString &uiFontFamily, int uiFontSize)> callback);
    void setLiveAppearancePreviewCallback(
        std::function<void(const QString &themeMode, const QString &uiLanguage)> callback);
    void setApplySettingsCallback(std::function<void(const ApplicationSettings &)> callback);
    const ApplicationSettings &settings() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

void applyDriverIsolationSetting(bool enabled);
bool editApplicationSettings(QWidget *, const QString &path, quesail::sql::compiler::Dialect, const QString &sample,
                             int category = 0, QHash<QString, quesail::AiProfileSecrets> *aiSessionSecrets = nullptr,
                             AgentMcpRuntime *mcpRuntime = nullptr,
                             const QVector<quesail::ConnectionProfile> &profiles = {},
                             const QString &mcpConnection = {}, const QString &mcpDatabase = {});

QRect clampWindowGeometryToScreens(const QRect &savedRect,
                                   const QVector<QRect> &availableScreens,
                                   const QSize &minSize = QSize(800, 560));

QString normalizeRestoreNavigationState(const QString &value);
QByteArray exportSanitizedSettingsBundle(const ApplicationSettings &settings);
bool importSanitizedSettingsBundle(const QByteArray &jsonBytes,
                                   ApplicationSettings &target,
                                   QString *errorReason = nullptr);
Qt::WindowStates normalizeRestoredWindowState(Qt::WindowStates savedState);
QString computePerUserInstanceLockKey(const QString &osUsername,
                                      const QString &dataDirectory);
QStringList parseEditorFontFamilyChain(const QString &rawFontFamily);

struct AppLockConfig {
    bool enabled = false;
    bool lockOnColdStart = false;
    bool biometricEnabled = true;
    bool lockOnSystemSleep = true;
    bool lockOnScreenLock = true;
    bool pauseMcp = true;
    int idleMinutes = 15;
    QString passcodeSaltHex;
    QString passcodeHashHex;
};

quesail::AppLockPolicyConfig toAppLockPolicyConfig(const ApplicationSettings &settings);
void applyAppLockPolicyConfig(ApplicationSettings &settings, const quesail::AppLockPolicyConfig &config);

AppLockConfig configureAppLockPasscode(const QString &passcode,
                                       bool enabled,
                                       bool lockOnColdStart,
                                       int idleMinutes);
bool verifyAppLockPasscode(const AppLockConfig &config,
                           const QString &candidatePasscode);
bool shouldTriggerIdleScreenLock(const AppLockConfig &config,
                                 qint64 idleSeconds,
                                 bool isLockedAlready);
QSize clampDialogSizeToMonitor(const QSize &requestedSize,
                               const QRect &availableMonitorGeometry,
                               const QSize &minSize = QSize(360, 240));
struct PreferenceSearchEntry {
    QString key;
    QString section;
    QString label;
    QStringList keywords;
};
QVector<PreferenceSearchEntry> filterPreferenceEntries(const QVector<PreferenceSearchEntry> &entries,
                                                       const QString &query);
int clampReadableUiFontSizePt(int requestedPt);
QVector<PreferenceSearchEntry> buildBuiltinPreferenceSearchCatalog();
QSize resolveDefaultMainWindowSize(const QRect &availableScreenGeometry);
