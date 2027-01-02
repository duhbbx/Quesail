#include "application_settings.hpp"
#include "quesail/app_lock.hpp"
#include "application_settings_editor_prefs.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/local_store.hpp"
#include "quesail/ui_theme.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace {
bool validFontFamily(const QString &family) {
    return family.size() <= 256 &&
           std::none_of(family.cbegin(), family.cend(), [](QChar ch) { return ch.category() == QChar::Other_Control; });
}

QByteArray read(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 65536)
        throw std::runtime_error("无法读取设置或设置超过 64 KiB");
    auto bytes = file.read(65537);
    if (bytes.size() > 65536 || file.error() != QFileDevice::NoError)
        throw std::runtime_error("无法完整读取设置");
    return bytes;
}
} // namespace

ApplicationSettings loadApplicationSettings(const QString &path) {
    ApplicationSettings s;
    const bool sqlite = path.endsWith(".sqlite");
    std::optional<QByteArray> stored;
    if (sqlite) {
        quesail::LocalStore db(path);
        stored = db.document("application-settings");
        if (!stored) {
            auto migrated = loadApplicationSettings(QFileInfo(path).dir().filePath("settings.json"));
            saveApplicationSettings(path, migrated);
            return migrated;
        }
    }
    if (!sqlite && !QFileInfo::exists(path)) {
        auto legacy = QFileInfo(path).dir().filePath("sql-format.yaml");
        if (QFileInfo::exists(legacy))
            s.formatting = quesail::sql::compiler::parseFormatStyle(read(legacy).toStdString());
        return s;
    }
    QJsonParseError error;
    auto doc = QJsonDocument::fromJson(sqlite ? *stored : read(path), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject())
        throw std::runtime_error("设置格式无效，未覆盖原文件");
    auto root = doc.object();
    if (root.value("version").toInt() != 1)
        throw std::runtime_error("不支持此设置版本，未覆盖原文件");
    auto flag = [&](const QString &key, bool fallback) {
        auto v = root.value(key);
        if (v.isUndefined())
            return fallback;
        if (!v.isBool())
            throw std::runtime_error("设置项必须是布尔值");
        return v.toBool();
    };
    auto number = [&](const QString &key, int fallback, int min, int max) {
        auto v = root.value(key);
        if (v.isUndefined())
            return fallback;
        if (!v.isDouble() || v.toDouble() != v.toInt() || v.toInt() < min || v.toInt() > max)
            throw std::runtime_error("设置项数值超出范围");
        return v.toInt();
    };
    const auto exportDirectory = root.value("exportDirectory");
    if (!exportDirectory.isUndefined() && !exportDirectory.isString())
        throw std::runtime_error("默认保存目录设置无效");
    s.exportDirectory = exportDirectory.toString();
    const auto themeMode = root.value("themeMode");
    if (!themeMode.isUndefined() && !themeMode.isString())
        throw std::runtime_error("界面主题设置无效");
    {
        const QString themeStr = themeMode.toString(QStringLiteral("light")).trimmed().toLower();
        if (themeStr == QLatin1String("system") || themeStr == QLatin1String("auto"))
            s.themeMode = QStringLiteral("system");
        else if (!themeStr.isEmpty())
            s.themeMode = themeStr;
        else
            s.themeMode = QStringLiteral("light");
    }
    s.uiLanguage = root.value("uiLanguage").toString(QStringLiteral("zh_CN"));
    s.keymapPreset = root.value("keymapPreset").toString(QStringLiteral("default"));
    s.recordQueryHistory = flag("recordQueryHistory", true);
    s.piiMaskingEnabled = flag("piiMaskingEnabled", false);
    s.prodDefaultReadOnly = flag("prodDefaultReadOnly", true);
    s.productionWatermark = readProductionWatermarkSettings(root.value(QStringLiteral("productionWatermark")).toObject());
    s.storageAlertJson = QString::fromUtf8(QJsonDocument(root.value(QStringLiteral("storageAlert")).toObject()).toJson(QJsonDocument::Compact));
    s.sshDefaults = quesail::readSshSessionOptions(root.value("sshDefaults").toObject());
    s.sshCursorStyle = SshCursorStyle(number("sshCursorStyle", int(SshCursorStyle::Remote), int(SshCursorStyle::Remote),
                                             int(SshCursorStyle::Underline)));
    s.sshCursorBlink = flag("sshCursorBlink", true);
    auto &navigation = s.objectNavigation;
    navigation.showSystemObjects = flag("navigationShowSystemObjects", navigation.showSystemObjects);
    navigation.showColumns = flag("navigationShowColumns", navigation.showColumns);
    navigation.showCounts = flag("navigationShowCounts", navigation.showCounts);
    navigation.showComments = flag("navigationShowComments", navigation.showComments);
    navigation.prefetchCounts = flag("navigationPrefetchCounts", navigation.prefetchCounts);
    navigation.showTableRowCounts = flag("navigationShowTableRowCounts", navigation.showTableRowCounts);
    navigation.showColumnNullability = flag("navigationShowColumnNullability", navigation.showColumnNullability);
    navigation.sortObjectsAlphabetically =
        flag("navigationSortObjectsAlphabetically", navigation.sortObjectsAlphabetically);
    navigation.sortColumnsAlphabetically =
        flag("navigationSortColumnsAlphabetically", navigation.sortColumnsAlphabetically);
    navigation.sortCaseInsensitive = flag("navigationSortCaseInsensitive", navigation.sortCaseInsensitive);
    navigation.skipLinkedServers = flag("navigationSkipLinkedServers", navigation.skipLinkedServers);
    navigation.autoRefreshOnExpand = flag("navigationAutoRefreshOnExpand", navigation.autoRefreshOnExpand);
    navigation.catalogObjectLimit = number("navigationCatalogObjectLimit", navigation.catalogObjectLimit, 100, 50000);
    navigation.hiddenTablePrefixes = root.value("navigationHiddenTablePrefixes").toString();
    s.defaultTablePkSortDescending = flag("defaultTablePkSortDescending", false);
    s.hoverDdlPreview = flag("hoverDdlPreview", true);
    s.minimalSqlIdentifierQuoting = flag("minimalSqlIdentifierQuoting", false);
    s.showGridColumnComments = flag("showGridColumnComments", true);
    s.gridTypeColorCoding = flag("gridTypeColorCoding", false);
    s.freezeTransposedFieldColumns = flag("freezeTransposedFieldColumns", true);
    s.allowExplicitColumnQueryEditing = flag("allowExplicitColumnQueryEditing", true);
    s.queryContinueOnError = flag("queryContinueOnError", false);
    s.preferDedicatedWorkbenchOnNewQuery = flag("preferDedicatedWorkbenchOnNewQuery", false);
    s.defaultQueryRunCurrent = flag("defaultQueryRunCurrent", false);
    s.confirmBeforeExit = flag("confirmBeforeExit", false);
    s.requireNameConfirmOnDrop = flag("requireNameConfirmOnDrop", true); s.checkExternalDepsOnTableSave = flag("checkExternalDepsOnTableSave", true);
    s.isolateHighRiskNativeDrivers = flag("isolateHighRiskNativeDrivers", false);
    const QString damengUnit = root.value("damengVarcharUnit").toString(QStringLiteral("auto")).trimmed().toUpper();
    if (damengUnit == QLatin1String("CHAR") || damengUnit == QLatin1String("BYTE"))
        s.damengVarcharUnit = damengUnit;
    else
        s.damengVarcharUnit = QStringLiteral("auto");
    const QString initialFocus = root.value("dataEditorInitialFocus").toString(QStringLiteral("grid")).trimmed().toLower();
    s.dataEditorInitialFocus = initialFocus == QLatin1String("filter") ? QStringLiteral("filter") : QStringLiteral("grid");
    const QString multiLayout = root.value("multiResultLayout").toString(QStringLiteral("tabs")).trimmed().toLower();
    s.multiResultLayout = multiLayout == QLatin1String("vertical") ? QStringLiteral("vertical") : QStringLiteral("tabs");
    const QString splitLayout = root.value("querySplitLayout").toString(QStringLiteral("vertical")).trimmed().toLower();
    s.querySplitLayout = splitLayout == QLatin1String("horizontal") ? QStringLiteral("horizontal") : QStringLiteral("vertical");
    {
        const QJsonObject assoc = root.value("fileAssociations").toObject();
        if (!assoc.isEmpty()) {
            s.fileAssociations.associateSql = assoc.value("sql").toBool(s.fileAssociations.associateSql);
            s.fileAssociations.associateModel = assoc.value("model").toBool(s.fileAssociations.associateModel);
            s.fileAssociations.associateSqlite = assoc.value("sqlite").toBool(s.fileAssociations.associateSqlite);
            s.fileAssociations.associateDuckDb = assoc.value("duckdb").toBool(s.fileAssociations.associateDuckDb);
            s.fileAssociations.associateCsv = assoc.value("csv").toBool(s.fileAssociations.associateCsv);
            s.fileAssociations.associateParquet = assoc.value("parquet").toBool(s.fileAssociations.associateParquet);
        }
    }
    s.restoreWorkspace = flag("restoreWorkspace", true); s.switchProjectSessions = flag("switchProjectSessions", true); s.disconnectPrivateConnectionsOnProjectSwitch = flag("disconnectPrivateConnectionsOnProjectSwitch", false);
    s.restoreNavigationState = normalizeRestoreNavigationState(
        root.value("restoreNavigationState").toString(QStringLiteral("groups")));
    auto &workspaceTabs = s.workspaceTabs;
    using Insertion = WorkspaceTabSettings::Insertion;
    workspaceTabs.insertion =
        Insertion(number("workspaceTabInsertion", int(Insertion::End), int(Insertion::End), int(Insertion::Start)));
    workspaceTabs.newButtonOnLeft = flag("workspaceNewTabButtonOnLeft", workspaceTabs.newButtonOnLeft);
    workspaceTabs.compact = flag("workspaceCompactTabs", workspaceTabs.compact);
    workspaceTabs.foldInactive = flag("workspaceFoldInactiveTabs", workspaceTabs.foldInactive);
    workspaceTabs.keepEditedVisible = flag("workspacePreferEditedTabs", workspaceTabs.keepEditedVisible);
    workspaceTabs.hoverClose = flag("workspaceHoverTabClose", workspaceTabs.hoverClose);
    workspaceTabs.showConnectionPrefix = flag("workspaceTabConnectionPrefix", workspaceTabs.showConnectionPrefix);
    workspaceTabs.showUserInConnectionPrefix = flag("workspaceTabUserInConnectionPrefix", workspaceTabs.showUserInConnectionPrefix);
    s.automaticUpdateCheck = flag("automaticUpdateCheck", true);
    s.debugLogEnabled = flag("debugLogEnabled", false); s.perfLogEnabled = flag("perfLogEnabled", true); s.hangWatchdogEnabled = flag("hangWatchdogEnabled", true); s.showStatusBarPerfBadge = flag("showStatusBarPerfBadge", false); s.perfLogThresholdMs = qBound(16, int(root.value("perfLogThresholdMs").toInt(100)), 5000); s.hangCaptureThresholdMs = qBound(300, int(root.value("hangCaptureThresholdMs").toInt(1000)), 15000);
    s.editorWordWrap = flag("editorWordWrap", false);
    s.formatSqlOnSave = flag("formatSqlOnSave", false);
    s.autoReloadExternalScripts = flag("autoReloadExternalScripts", false);
    s.advanceCursorOnLineComment = flag("advanceCursorOnLineComment", false);
    s.showResultTabTooltips = flag("showResultTabTooltips", true);
    s.showIndentGuides = flag("showIndentGuides", true); s.rainbowBrackets = flag("rainbowBrackets", true); s.showBracketPairGuides = flag("showBracketPairGuides", true);
    s.highlightCurrentStatement = flag("highlightCurrentStatement", true); s.statementFrameRiskHighlight = flag("statementFrameRiskHighlight", true); s.statementFrameStyle = parseStatementFrameStyle(root.value("statementFrameStyle").toString(QStringLiteral("compact")));
    s.editorStringFontBold = flag("editorStringFontBold", false);
    s.autoDetectUniqueKey = flag("autoDetectUniqueKey", true);
    s.prettyPrintJsonByDefault = flag("prettyPrintJsonByDefault", true);
    s.preservePostgresSearchPath = flag("preservePostgresSearchPath", false);
    s.caseInsensitiveTableSort = flag("caseInsensitiveTableSort", true);
    s.promptOnProductionDml = flag("promptOnProductionDml", true);
    s.preserveLocalhostSocketHostname = flag("preserveLocalhostSocketHostname", true);
    s.autoConnectOnStartup = flag("autoConnectOnStartup", false);
    s.showConnectionLostWarning = flag("showConnectionLostWarning", true);
    s.stackedMultiQueryResults = flag("stackedMultiQueryResults", false);
    s.disableFkDictionaryOnEdit = flag("disableFkDictionaryOnEdit", false);
    s.useMonospaceGridFont = flag("useMonospaceGridFont", false);
    s.prominentConnectionColorBanner = flag("prominentConnectionColorBanner", true);
    s.lowercaseGeneratedSqlKeywords = flag("lowercaseGeneratedSqlKeywords", false);
    s.autofocusEditorOnNewTab = flag("autofocusEditorOnNewTab", true);
    s.colorCodeTabsByConnection = flag("colorCodeTabsByConnection", true);
    s.confirmCloseUnsavedQueryTab = flag("confirmCloseUnsavedQueryTab", true);
    s.alwaysPrettyPrintJsonCells = flag("alwaysPrettyPrintJsonCells", false);
    s.disableAutoPkOrderOnPreview = flag("disableAutoPkOrderOnPreview", false);
    s.showColumnTypeInGridHeader = flag("showColumnTypeInGridHeader", false);
    s.capitalizeGeneratedTableAliases = flag("capitalizeGeneratedTableAliases", false);
    s.disableBackgroundMetadataQueries = flag("disableBackgroundMetadataQueries", false);
    s.autoCloseConnectionOnLastTabClose = flag("autoCloseConnectionOnLastTabClose", false);
    s.displayBinaryAsHex = flag("displayBinaryAsHex", false);
    s.disableResultDataExport = flag("disableResultDataExport", false);
    s.keepOutputTabsOpenAfterExport = flag("keepOutputTabsOpenAfterExport", true);
    s.skipInitialDataTypeCatalogRead = flag("skipInitialDataTypeCatalogRead", false);
    s.showMultiQueryStatisticsPane = flag("showMultiQueryStatisticsPane", true);
    s.alwaysShowTabBar = flag("alwaysShowTabBar", true);
    s.quoteSnowflakeIdentifiers = flag("quoteSnowflakeIdentifiers", false);
    s.openMultiQueryResultsInSeparateTabs = flag("openMultiQueryResultsInSeparateTabs", true);
    s.autoCommitReadOnlyTableBrowse = flag("autoCommitReadOnlyTableBrowse", true);
    s.closeAllTabsOnDisconnect = flag("closeAllTabsOnDisconnect", false);
    s.deferPasswordPromptUntilStartupComplete = flag("deferPasswordPromptUntilStartupComplete", true);
    s.lockProtectedConnectionEdits = flag("lockProtectedConnectionEdits", false);
    s.autoUppercaseTableIdentifiers = flag("autoUppercaseTableIdentifiers", false);
    s.hideFilterDropHint = flag("hideFilterDropHint", false);
    s.highContrastThemeMode = flag("highContrastThemeMode", false);
    s.enableAiFeatures = flag("enableAiFeatures", true);
    s.jsonViewerWordWrap = flag("jsonViewerWordWrap", true);
    s.compactDataGridHeader = flag("compactDataGridHeader", false);
    s.detachResultsIntoSeparateWindow = flag("detachResultsIntoSeparateWindow", false);
    s.alternatingPropertiesRowColors = flag("alternatingPropertiesRowColors", true);
    s.sqlLineCommentInsertSpace = flag("sqlLineCommentInsertSpace", true);
    s.persistCustomKeymapAcrossSessions = flag("persistCustomKeymapAcrossSessions", true);
    s.showIndentationGuides = flag("showIndentationGuides", false);
    s.showGutterExecutionStatus = flag("showGutterExecutionStatus", true);
    s.rememberWindowSize = flag("rememberWindowSize", true);
    s.compactCollapsedSidebar = flag("compactCollapsedSidebar", true);
    s.nonBlockingMqttSubscriptionEditor = flag("nonBlockingMqttSubscriptionEditor", true);
    s.sqlEditorWordWrap = flag("sqlEditorWordWrap", false);
    s.autoTriggerAutocomplete = flag("autoTriggerAutocomplete", true);
    s.insertSpaceAfterCompletion = flag("insertSpaceAfterCompletion", false);
    s.trimPastedCellWhitespace = flag("trimPastedCellWhitespace", false);
    s.keepQuickLookWindowOnAppSwitch = flag("keepQuickLookWindowOnAppSwitch", false);
    s.showResultRowNumbers = flag("showResultRowNumbers", true);
    s.navigatorRowHeightPx = number("navigatorRowHeightPx", 24, 16, 48);
    s.navigatorFontSizePt = number("navigatorFontSizePt", 13, 9, 24);
    {
        const QString propTab = root.value(QStringLiteral("defaultTablePropertiesTab")).toString(QStringLiteral("ddl")).trimmed().toLower();
        s.defaultTablePropertiesTab = (propTab == QLatin1String("columns") || propTab == QLatin1String("indexes") ||
                                       propTab == QLatin1String("constraints") || propTab == QLatin1String("data"))
                                          ? propTab
                                          : QStringLiteral("ddl");
    }
    {
        const QString copyFmt = root.value(QStringLiteral("defaultCopyFormat")).toString(QStringLiteral("tsv")).trimmed().toLower();
        s.defaultCopyFormat = (copyFmt == QLatin1String("csv") || copyFmt == QLatin1String("json") ||
                               copyFmt == QLatin1String("sql") || copyFmt == QLatin1String("markdown"))
                                  ? copyFmt
                                  : QStringLiteral("tsv");
    }
    s.tableDescriptionFontSize = number("tableDescriptionFontSize", 12, 9, 24);
    s.queryHistoryRetentionDays = number("queryHistoryRetentionDays", 90, 1, 3650);
    s.commentEditorVisibleLines = number("commentEditorVisibleLines", 5, 2, 20);
    {
        const QString iconStyle = root.value(QStringLiteral("gridHeaderSortIconStyle")).toString(QStringLiteral("default")).trimmed().toLower();
        s.gridHeaderSortIconStyle = (iconStyle == QLatin1String("minimal") || iconStyle == QLatin1String("arrows"))
                                        ? iconStyle
                                        : QStringLiteral("default");
    }
    {
        const QString sortMode = root.value(QStringLiteral("connectionListSortMode")).toString(QStringLiteral("manual")).trimmed().toLower();
        s.connectionListSortMode = (sortMode == QLatin1String("name_asc") || sortMode == QLatin1String("name_desc") || sortMode == QLatin1String("recent"))
                                       ? sortMode
                                       : QStringLiteral("manual");
    }
    s.defaultResultFetchSize = number("defaultResultFetchSize", 0, 0, 1000000);
    s.gridAlternatingRowGroupSize = number("gridAlternatingRowGroupSize", 1, 0, 50);
    s.lastFileDialogDirectory = root.value(QStringLiteral("lastFileDialogDirectory")).toString().trimmed();
    {
        static const QRegularExpression kTzRe(
            QStringLiteral("^(?:System|UTC|GMT|[A-Za-z_]+(?:/[A-Za-z0-9_+.-]+){1,2}|(?:UTC|GMT)[+-](?:0\\d|1\\d|2[0-3]):[0-5]\\d)$"),
            QRegularExpression::CaseInsensitiveOption);
        const QString tz = root.value(QStringLiteral("displayTimezone")).toString(QStringLiteral("System")).trimmed();
        s.displayTimezone = kTzRe.match(tz).hasMatch() ? tz : QStringLiteral("System");
    }
    s.defaultTablePageSize = number("defaultTablePageSize", 100, 10, 10000);
    s.maxGridColumnWidth = number("maxGridColumnWidth", 360, 120, 1200);
    {
        const auto gf = root.value(QStringLiteral("gridFontFamily"));
        if (!gf.isUndefined() && (!gf.isString() || !validFontFamily(gf.toString())))
            throw std::runtime_error("结果网格字体设置无效");
        s.gridFontFamily = gf.toString().trimmed();
    }
    s.gridFontSize = number("gridFontSize", 12, 8, 24);
    {
        const QString fmt = root.value(QStringLiteral("lastExportFormat")).toString(QStringLiteral("csv")).trimmed().toLower();
        if (fmt == QLatin1String("csv") || fmt == QLatin1String("tsv") ||
            fmt == QLatin1String("json") || fmt == QLatin1String("sql") ||
            fmt == QLatin1String("xlsx") || fmt == QLatin1String("markdown")) {
            s.lastExportFormat = fmt;
        } else {
            s.lastExportFormat = QStringLiteral("csv");
        }
    }
    s.appLockEnabled = flag("appLockEnabled", false);
    s.appLockOnColdStart = flag("appLockOnColdStart", false);
    s.appLockBiometricEnabled = flag("appLockBiometricEnabled", true);
    s.appLockOnSystemSleep = flag("appLockOnSystemSleep", true);
    s.appLockOnScreenLock = flag("appLockOnScreenLock", true);
    s.appLockPauseMcp = flag("appLockPauseMcp", true);
    s.appLockIdleMinutes = number("appLockIdleMinutes", 15, 1, 1440);
    {
        const auto saltVal = root.value(QStringLiteral("appLockSaltHex"));
        const auto hashVal = root.value(QStringLiteral("appLockHashHex"));
        if (!saltVal.isUndefined() && !saltVal.isString())
            throw std::runtime_error("锁屏盐值设置无效");
        if (!hashVal.isUndefined() && !hashVal.isString())
            throw std::runtime_error("锁屏哈希设置无效");
        s.appLockSaltHex = saltVal.toString().trimmed().left(128);
        s.appLockHashHex = hashVal.toString().trimmed().left(128);
    }
    s.resultsBeside = flag("resultsBeside", false);
    s.autoMetadata = flag("autoMetadata", true);
    s.editorCompletion = flag("editorCompletion", true);
    s.vimModeEnabled = flag("vimModeEnabled", false);
    s.completionAcceptOnEnter = flag("completionAcceptOnEnter", true);
    s.sqlStaticLintEnabled = flag("sqlStaticLintEnabled", true);
    s.sqlInlayHintsEnabled = flag("sqlInlayHintsEnabled", true);
    {
        s.sqlLintDisabledRules.clear();
        const auto arrVal = root.value("sqlLintDisabledRules");
        if (arrVal.isArray()) {
            const auto arr = arrVal.toArray();
            for (const auto &v : arr) {
                const QString r = v.toString().trimmed();
                if (!r.isEmpty() && !s.sqlLintDisabledRules.contains(r))
                    s.sqlLintDisabledRules.append(r);
                if (s.sqlLintDisabledRules.size() >= 128)
                    break;
            }
        } else if (arrVal.isString()) {
            for (const QString &part : arrVal.toString().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                const QString r = part.trimmed();
                if (!r.isEmpty() && !s.sqlLintDisabledRules.contains(r))
                    s.sqlLintDisabledRules.append(r);
            }
        }
    }
    s.sqlLintRuleConfigJson = root.value("sqlLintRuleConfigJson").toString().trimmed();
    readEditorBehaviorSettings(s, root);
    s.uppercaseKeywordsOnSpace = flag("uppercaseKeywordsOnSpace", false);
    s.smartFullwidthPunctuation = flag("smartFullwidthPunctuation", true);
    s.autoCloseBracketsAndQuotes = flag("autoCloseBracketsAndQuotes", true);
    s.completionQualifyWithAlias = flag("completionQualifyWithAlias", false);
    s.completionSequenceNames = flag("completionSequenceNames", true);
    s.completionPrefixOnly = flag("completionPrefixOnly", false);
    s.completionMinPrefix = number("completionMinPrefix", 1, 1, 4);
    s.completionTriggerDelayMs = number("completionTriggerDelayMs", 150, 0, 2000);
    {
        const auto lsVal = root.value("editorLineSpacing");
        if (!lsVal.isUndefined()) {
            if (!lsVal.isDouble() || !std::isfinite(lsVal.toDouble()) || lsVal.toDouble() < 1.0 || lsVal.toDouble() > 2.5)
                throw std::runtime_error("设置项数值超出范围");
            s.editorLineSpacing = lsVal.toDouble();
        }
    }
    // Migrate the previous two-character default to the requested
    // first-character behavior, while retaining deliberate longer thresholds
    // and future edits.
    if (number("completionBehaviorVersion", 1, 1, 2) < 2 && s.completionMinPrefix == 2)
        s.completionMinPrefix = 1;
    const auto fontFamily = root.value("editorFontFamily");
    if (!fontFamily.isUndefined() && (!fontFamily.isString() || !validFontFamily(fontFamily.toString())))
        throw std::runtime_error("SQL 字体设置无效");
    {
        const auto uf = root.value(QStringLiteral("uiFontFamily"));
        if (!uf.isUndefined() && (!uf.isString() || !validFontFamily(uf.toString())))
            throw std::runtime_error("界面字体设置无效");
        s.uiFontFamily = uf.toString().trimmed();
    }
    s.uiFontSize = number("uiFontSize", 12, 10, 20);
    s.editorFontFamily = fontFamily.toString().trimmed();
    s.editorFontSize = number("editorFontSize", 12, 8, 24);
    auto &console = s.databaseConsole;
    using Console = DatabaseConsoleSettings;
    console.inputFontSize =
        number("consoleInputFontSize", s.editorFontSize, Console::minFontSize, Console::maxFontSize);
    console.outputFontSize =
        number("consoleOutputFontSize", s.editorFontSize, Console::minFontSize, Console::maxFontSize);
    console.inputLines = number("consoleInputLines", console.inputLines, 1, Console::maxInputLines);
    console.resultRows = number("consoleResultRows", console.resultRows, 1, Console::maxResultRows);
    console.retainedLines = number("consoleRetainedLines", console.retainedLines, 1, Console::maxRetainedLines);
    s.editorIndentWidth = number("editorIndentWidth", 4, 1, 8);
    s.queryRowLimit = number("queryRowLimit", 1000, 1000, 10000);
    s.queryStatementLimit = number("queryStatementLimit", s.queryStatementLimit, 1, quesail::sql::maxQueryStatements);
    s.sqlFileStatementLimit =
        number("sqlFileStatementLimit", s.sqlFileStatementLimit, 1, quesail::maxSqlFileStatements);
    auto &safety = s.querySafety;
    safety.enabled = flag("sqlSafetyEnabled", safety.enabled);
    safety.confirm = flag("sqlSafetyConfirm", safety.confirm);
    safety.warnings = flag("sqlSafetyWarnings", safety.warnings);
    safety.previewBeforeRun = flag("sqlSafetyPreviewBeforeRun", safety.previewBeforeRun);
    safety.previewWhileEditing = flag("sqlSafetyPreviewWhileEditing", safety.previewWhileEditing);
    safety.confirmUnmeasured = flag("sqlSafetyConfirmUnmeasured", safety.confirmUnmeasured);
    safety.rowThreshold = number("sqlSafetyRowThreshold", safety.rowThreshold, 1, 10000);
    safety.percentThreshold = number("sqlSafetyPercentThreshold", safety.percentThreshold, 50, 100);
    safety.timeoutMs = number("sqlSafetyTimeoutMs", safety.timeoutMs, 250, 10000);
    safety.ddlGuard = quesail::DdlGuardMode(number("sqlSafetyDdlGuard", int(safety.ddlGuard),
                                                   int(quesail::DdlGuardMode::Allow),
                                                   int(quesail::DdlGuardMode::Block)));
    if (s.queryRowLimit != 1000 && s.queryRowLimit != 5000 && s.queryRowLimit != 10000)
        throw std::runtime_error("查询行数设置无效");
    s.optimizerAssumedRows = number("optimizerAssumedRows", 10000, 0, 1000000000);
    s.optimizerMemoryMiB = number("optimizerMemoryMiB", 64, 1, 4096);
    s.optimizerTimeMs = number("optimizerTimeMs", 2000, 50, 10000);
    s.optimizerGroups = number("optimizerGroups", 2048, 32, 8192);
    s.optimizerMemoMiB = number("optimizerMemoMiB", 64, 1, 256);
    auto weight = [&](const QString &key, double fallback) {
        const auto v = root.value(key);
        if (v.isUndefined())
            return fallback;
        const auto n = v.toDouble(-1);
        if (!v.isDouble() || !std::isfinite(n) || n < 0 || n > 1e6)
            throw std::runtime_error("优化成本权重超出范围");
        return n;
    };
    s.optimizerCpuWeight = weight("optimizerCpuWeight", 1);
    s.optimizerIoWeight = weight("optimizerIoWeight", 100);
    s.optimizerMemoryWeight = weight("optimizerMemoryWeight", 0);
    if (s.optimizerCpuWeight + s.optimizerIoWeight + s.optimizerMemoryWeight <= 0)
        throw std::runtime_error("成本权重不能全部为零");
    s.optimizerFilterPushdown = flag("optimizerFilterPushdown", true);
    s.optimizerJoinCommute = flag("optimizerJoinCommute", true);
    s.optimizerJoinAssociate = flag("optimizerJoinAssociate", true);
    s.optimizerHep = flag("optimizerHep", true);
    auto format = root.value("formatting");
    if (!format.isUndefined()) {
        if (!format.isString())
            throw std::runtime_error("格式化设置无效");
        s.formatting = quesail::sql::compiler::parseFormatStyleConfig(
                           format.toString().toStdString(), {}, /*strict=*/false)
                           .style;
    }
    if (root.value("activeFormatPreset").isString())
        s.activeFormatPreset = root.value("activeFormatPreset").toString().trimmed();
    if (s.activeFormatPreset.isEmpty())
        s.activeFormatPreset = QStringLiteral("Readable");
    s.discoverProjectFormatConfig = flag("discoverProjectFormatConfig", true);
    if (root.value("customFormatProfiles").isArray()) {
        const auto arr = root.value("customFormatProfiles").toArray();
        for (const auto &item : arr) {
            if (!item.isObject()) continue;
            const auto o = item.toObject();
            const QString name = o.value("name").toString().trimmed();
            const QString cfg = o.value("config").toString();
            if (!name.isEmpty() && cfg.size() <= 65536)
                s.customFormatProfiles.push_back({name, cfg});
        }
    }
    if (root.value("dialectFormatOverrides").isObject()) {
        const auto obj = root.value("dialectFormatOverrides").toObject();
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            if (it.value().isString() && it.value().toString().size() <= 65536)
                s.dialectFormatOverrides.insert(it.key().trimmed().toLower(), it.value().toString());
        }
    }
    return s;
}
void saveApplicationSettings(const QString &path, const ApplicationSettings &s) {
    auto format = quesail::sql::compiler::dumpFormatStyle(s.formatting);
    quesail::sql::compiler::parseFormatStyle(format);
    if (s.queryStatementLimit < 1 || s.queryStatementLimit > quesail::sql::maxQueryStatements ||
        s.sqlFileStatementLimit < 1 || s.sqlFileStatementLimit > quesail::maxSqlFileStatements)
        throw std::runtime_error("SQL 语句数量上限超出范围");
    if (!validFontFamily(s.uiFontFamily))
        throw std::runtime_error("界面字体设置无效");
    if (s.uiFontSize < 10 || s.uiFontSize > 20)
        throw std::runtime_error("界面字号设置超出范围");
    if (!validFontFamily(s.editorFontFamily))
        throw std::runtime_error("SQL 字体设置无效");
    if (s.completionMinPrefix < 1 || s.completionMinPrefix > 4 ||
        s.completionTriggerDelayMs < 0 || s.completionTriggerDelayMs > 2000 ||
        !std::isfinite(s.editorLineSpacing) || s.editorLineSpacing < 1.0 || s.editorLineSpacing > 2.5 ||
        s.editorFontSize < 8 || s.editorFontSize > 24 ||
        s.editorIndentWidth < 1 || s.editorIndentWidth > 8 ||
        (s.queryRowLimit != 1000 && s.queryRowLimit != 5000 && s.queryRowLimit != 10000))
        throw std::runtime_error("设置项数值超出范围");
    const auto &console = s.databaseConsole;
    using Console = DatabaseConsoleSettings;
    if (console.inputFontSize < Console::minFontSize || console.inputFontSize > Console::maxFontSize ||
        console.outputFontSize < Console::minFontSize || console.outputFontSize > Console::maxFontSize ||
        console.inputLines < 1 || console.inputLines > Console::maxInputLines || console.resultRows < 1 ||
        console.resultRows > Console::maxResultRows || console.retainedLines < 1 ||
        console.retainedLines > Console::maxRetainedLines)
        throw std::runtime_error("数据库命令行设置超出范围");
    if (s.optimizerAssumedRows < 0 || s.optimizerAssumedRows > 1000000000 || s.optimizerMemoryMiB < 1 ||
        s.optimizerMemoryMiB > 4096 || s.optimizerTimeMs < 50 || s.optimizerTimeMs > 10000 || s.optimizerGroups < 32 ||
        s.optimizerGroups > 8192 || s.optimizerMemoMiB < 1 || s.optimizerMemoMiB > 256)
        throw std::runtime_error("优化器预算超出范围");
    for (auto v : {s.optimizerCpuWeight, s.optimizerIoWeight, s.optimizerMemoryWeight})
        if (!std::isfinite(v) || v < 0 || v > 1e6)
            throw std::runtime_error("优化成本权重超出范围");
    if (s.optimizerCpuWeight + s.optimizerIoWeight + s.optimizerMemoryWeight <= 0)
        throw std::runtime_error("成本权重不能全部为零");
    const auto &safety = s.querySafety;
    if (safety.rowThreshold < 1 || safety.rowThreshold > 10000 || safety.percentThreshold < 50 ||
        safety.percentThreshold > 100 || safety.timeoutMs < 250 || safety.timeoutMs > 10000 ||
        s.objectNavigation.catalogObjectLimit < 100 || s.objectNavigation.catalogObjectLimit > 50000)
        throw std::runtime_error("SQL 安全预查或导航树上限设置超出范围");
    QJsonObject root{{"optimizerAssumedRows", s.optimizerAssumedRows},
                     {"optimizerMemoryMiB", s.optimizerMemoryMiB},
                     {"optimizerTimeMs", s.optimizerTimeMs},
                     {"optimizerGroups", s.optimizerGroups},
                     {"optimizerMemoMiB", s.optimizerMemoMiB},
                     {"optimizerCpuWeight", s.optimizerCpuWeight},
                     {"optimizerIoWeight", s.optimizerIoWeight},
                     {"optimizerMemoryWeight", s.optimizerMemoryWeight},
                     {"optimizerFilterPushdown", s.optimizerFilterPushdown},
                     {"optimizerJoinCommute", s.optimizerJoinCommute},
                     {"optimizerJoinAssociate", s.optimizerJoinAssociate},
                     {"optimizerHep", s.optimizerHep},
                     {"version", 1},
                     {"restoreWorkspace", s.restoreWorkspace}, {"switchProjectSessions", s.switchProjectSessions}, {"disconnectPrivateConnectionsOnProjectSwitch", s.disconnectPrivateConnectionsOnProjectSwitch},
                     {"restoreNavigationState", normalizeRestoreNavigationState(s.restoreNavigationState)},
                     {"workspaceTabInsertion", int(s.workspaceTabs.insertion)},
                     {"workspaceNewTabButtonOnLeft", s.workspaceTabs.newButtonOnLeft},
                     {"workspaceCompactTabs", s.workspaceTabs.compact},
                     {"workspaceFoldInactiveTabs", s.workspaceTabs.foldInactive},
                     {"workspacePreferEditedTabs", s.workspaceTabs.keepEditedVisible},
                     {"workspaceHoverTabClose", s.workspaceTabs.hoverClose},
                     {"workspaceTabConnectionPrefix", s.workspaceTabs.showConnectionPrefix},
                     {"workspaceTabUserInConnectionPrefix", s.workspaceTabs.showUserInConnectionPrefix},
                     {"navigationShowSystemObjects", s.objectNavigation.showSystemObjects},
                     {"navigationShowColumns", s.objectNavigation.showColumns},
                     {"navigationShowCounts", s.objectNavigation.showCounts},
                     {"navigationShowComments", s.objectNavigation.showComments},
                     {"navigationPrefetchCounts", s.objectNavigation.prefetchCounts},
                     {"navigationShowTableRowCounts", s.objectNavigation.showTableRowCounts},
                     {"navigationShowColumnNullability", s.objectNavigation.showColumnNullability},
                     {"navigationSortObjectsAlphabetically", s.objectNavigation.sortObjectsAlphabetically},
                     {"navigationSortColumnsAlphabetically", s.objectNavigation.sortColumnsAlphabetically},
                     {"navigationSortCaseInsensitive", s.objectNavigation.sortCaseInsensitive},
                     {"navigationSkipLinkedServers", s.objectNavigation.skipLinkedServers},
                     {"navigationAutoRefreshOnExpand", s.objectNavigation.autoRefreshOnExpand},
                     {"navigationCatalogObjectLimit", s.objectNavigation.catalogObjectLimit},
                     {"navigationHiddenTablePrefixes", s.objectNavigation.hiddenTablePrefixes.trimmed()},
                     {"defaultTablePkSortDescending", s.defaultTablePkSortDescending},
                     {"hoverDdlPreview", s.hoverDdlPreview},
                     {"minimalSqlIdentifierQuoting", s.minimalSqlIdentifierQuoting},
                     {"showGridColumnComments", s.showGridColumnComments},
                     {"gridTypeColorCoding", s.gridTypeColorCoding},
                     {"freezeTransposedFieldColumns", s.freezeTransposedFieldColumns},
                     {"allowExplicitColumnQueryEditing", s.allowExplicitColumnQueryEditing},
                     {"queryContinueOnError", s.queryContinueOnError},
                     {"preferDedicatedWorkbenchOnNewQuery", s.preferDedicatedWorkbenchOnNewQuery},
                     {"defaultQueryRunCurrent", s.defaultQueryRunCurrent},
                     {"confirmBeforeExit", s.confirmBeforeExit},
                     {"requireNameConfirmOnDrop", s.requireNameConfirmOnDrop}, {"checkExternalDepsOnTableSave", s.checkExternalDepsOnTableSave},
                     {"isolateHighRiskNativeDrivers", s.isolateHighRiskNativeDrivers},
                     {"damengVarcharUnit", s.damengVarcharUnit},
                     {"dataEditorInitialFocus", s.dataEditorInitialFocus},
                     {"multiResultLayout", s.multiResultLayout},
                     {"querySplitLayout", s.querySplitLayout},
                     {"fileAssociations", QJsonObject{
                         {"sql", s.fileAssociations.associateSql},
                         {"model", s.fileAssociations.associateModel},
                         {"sqlite", s.fileAssociations.associateSqlite},
                         {"duckdb", s.fileAssociations.associateDuckDb},
                         {"csv", s.fileAssociations.associateCsv},
                         {"parquet", s.fileAssociations.associateParquet},
                     }},
                     {"sshDefaults", quesail::sshSessionOptionsJson(s.sshDefaults)},
                     {"sshCursorStyle", int(s.sshCursorStyle)},
                     {"sshCursorBlink", s.sshCursorBlink},
                     {"exportDirectory", s.exportDirectory},
                     {"themeMode", s.themeMode.trimmed().isEmpty() ? QStringLiteral("light") : quesail::normalizeThemeSetting(s.themeMode)},
                     {"uiLanguage", s.uiLanguage},
                     {"keymapPreset", s.keymapPreset},
                     {"recordQueryHistory", s.recordQueryHistory},
                     {"piiMaskingEnabled", s.piiMaskingEnabled},
                     {"prodDefaultReadOnly", s.prodDefaultReadOnly},
                     {"productionWatermark", writeProductionWatermarkSettings(s.productionWatermark)},
                     {"storageAlert", QJsonDocument::fromJson(s.storageAlertJson.toUtf8()).object()},
                     {"automaticUpdateCheck", s.automaticUpdateCheck},
                     {"debugLogEnabled", s.debugLogEnabled}, {"perfLogEnabled", s.perfLogEnabled}, {"perfLogThresholdMs", s.perfLogThresholdMs}, {"hangWatchdogEnabled", s.hangWatchdogEnabled}, {"hangCaptureThresholdMs", s.hangCaptureThresholdMs}, {"showStatusBarPerfBadge", s.showStatusBarPerfBadge},
                     {"editorWordWrap", s.editorWordWrap},
                     {"formatSqlOnSave", s.formatSqlOnSave},
                     {"autoReloadExternalScripts", s.autoReloadExternalScripts},
                     {"advanceCursorOnLineComment", s.advanceCursorOnLineComment},
                     {"showResultTabTooltips", s.showResultTabTooltips},
                     {"showIndentGuides", s.showIndentGuides}, {"rainbowBrackets", s.rainbowBrackets}, {"showBracketPairGuides", s.showBracketPairGuides},
                     {"highlightCurrentStatement", s.highlightCurrentStatement}, {"statementFrameRiskHighlight", s.statementFrameRiskHighlight}, {"statementFrameStyle", statementFrameStyleKey(s.statementFrameStyle)},
                     {"editorStringFontBold", s.editorStringFontBold},
                     {"autoDetectUniqueKey", s.autoDetectUniqueKey},
                     {"prettyPrintJsonByDefault", s.prettyPrintJsonByDefault},
                     {"preservePostgresSearchPath", s.preservePostgresSearchPath},
                     {"caseInsensitiveTableSort", s.caseInsensitiveTableSort},
                     {"promptOnProductionDml", s.promptOnProductionDml},
                     {"preserveLocalhostSocketHostname", s.preserveLocalhostSocketHostname},
                     {"autoConnectOnStartup", s.autoConnectOnStartup},
                     {"showConnectionLostWarning", s.showConnectionLostWarning},
                     {"stackedMultiQueryResults", s.stackedMultiQueryResults},
                     {"disableFkDictionaryOnEdit", s.disableFkDictionaryOnEdit},
                     {"useMonospaceGridFont", s.useMonospaceGridFont},
                     {"prominentConnectionColorBanner", s.prominentConnectionColorBanner},
                     {"lowercaseGeneratedSqlKeywords", s.lowercaseGeneratedSqlKeywords},
                     {"autofocusEditorOnNewTab", s.autofocusEditorOnNewTab},
                     {"colorCodeTabsByConnection", s.colorCodeTabsByConnection},
                     {"confirmCloseUnsavedQueryTab", s.confirmCloseUnsavedQueryTab},
                     {"alwaysPrettyPrintJsonCells", s.alwaysPrettyPrintJsonCells},
                     {"disableAutoPkOrderOnPreview", s.disableAutoPkOrderOnPreview},
                     {"showColumnTypeInGridHeader", s.showColumnTypeInGridHeader},
                     {"capitalizeGeneratedTableAliases", s.capitalizeGeneratedTableAliases},
                     {"disableBackgroundMetadataQueries", s.disableBackgroundMetadataQueries},
                     {"autoCloseConnectionOnLastTabClose", s.autoCloseConnectionOnLastTabClose},
                     {"displayBinaryAsHex", s.displayBinaryAsHex},
                     {"disableResultDataExport", s.disableResultDataExport},
                     {"keepOutputTabsOpenAfterExport", s.keepOutputTabsOpenAfterExport},
                     {"skipInitialDataTypeCatalogRead", s.skipInitialDataTypeCatalogRead},
                     {"showMultiQueryStatisticsPane", s.showMultiQueryStatisticsPane},
                     {"alwaysShowTabBar", s.alwaysShowTabBar},
                     {"quoteSnowflakeIdentifiers", s.quoteSnowflakeIdentifiers},
                     {"openMultiQueryResultsInSeparateTabs", s.openMultiQueryResultsInSeparateTabs},
                     {"autoCommitReadOnlyTableBrowse", s.autoCommitReadOnlyTableBrowse},
                     {"closeAllTabsOnDisconnect", s.closeAllTabsOnDisconnect},
                     {"deferPasswordPromptUntilStartupComplete", s.deferPasswordPromptUntilStartupComplete},
                     {"lockProtectedConnectionEdits", s.lockProtectedConnectionEdits},
                     {"autoUppercaseTableIdentifiers", s.autoUppercaseTableIdentifiers},
                     {"hideFilterDropHint", s.hideFilterDropHint},
                     {"highContrastThemeMode", s.highContrastThemeMode},
                     {"enableAiFeatures", s.enableAiFeatures},
                     {"jsonViewerWordWrap", s.jsonViewerWordWrap},
                     {"compactDataGridHeader", s.compactDataGridHeader},
                     {"detachResultsIntoSeparateWindow", s.detachResultsIntoSeparateWindow},
                     {"alternatingPropertiesRowColors", s.alternatingPropertiesRowColors},
                     {"sqlLineCommentInsertSpace", s.sqlLineCommentInsertSpace},
                     {"persistCustomKeymapAcrossSessions", s.persistCustomKeymapAcrossSessions},
                     {"showIndentationGuides", s.showIndentationGuides},
                     {"showGutterExecutionStatus", s.showGutterExecutionStatus},
                     {"rememberWindowSize", s.rememberWindowSize},
                     {"compactCollapsedSidebar", s.compactCollapsedSidebar},
                     {"nonBlockingMqttSubscriptionEditor", s.nonBlockingMqttSubscriptionEditor},
                     {"sqlEditorWordWrap", s.sqlEditorWordWrap},
                     {"autoTriggerAutocomplete", s.autoTriggerAutocomplete},
                     {"insertSpaceAfterCompletion", s.insertSpaceAfterCompletion},
                     {"trimPastedCellWhitespace", s.trimPastedCellWhitespace},
                     {"keepQuickLookWindowOnAppSwitch", s.keepQuickLookWindowOnAppSwitch},
                     {"showResultRowNumbers", s.showResultRowNumbers},
                     {"navigatorRowHeightPx", qBound(16, s.navigatorRowHeightPx, 48)},
                     {"navigatorFontSizePt", qBound(9, s.navigatorFontSizePt, 24)},
                     {"defaultTablePropertiesTab", s.defaultTablePropertiesTab},
                     {"defaultCopyFormat", s.defaultCopyFormat},
                     {"tableDescriptionFontSize", qBound(9, s.tableDescriptionFontSize, 24)},
                     {"queryHistoryRetentionDays", qBound(1, s.queryHistoryRetentionDays, 3650)},
                     {"commentEditorVisibleLines", qBound(2, s.commentEditorVisibleLines, 20)},
                     {"gridHeaderSortIconStyle", s.gridHeaderSortIconStyle},
                     {"connectionListSortMode", s.connectionListSortMode},
                     {"defaultResultFetchSize", qBound(0, s.defaultResultFetchSize, 1000000)},
                     {"gridAlternatingRowGroupSize", qBound(0, s.gridAlternatingRowGroupSize, 50)},
                     {"lastFileDialogDirectory", s.lastFileDialogDirectory.trimmed()},
                     {"displayTimezone", s.displayTimezone.trimmed().isEmpty() ? QStringLiteral("System") : s.displayTimezone.trimmed()},
                     {"defaultTablePageSize", qBound(10, s.defaultTablePageSize, 10000)},
                     {"maxGridColumnWidth", qBound(120, s.maxGridColumnWidth, 1200)},
                     {"gridFontFamily", s.gridFontFamily.trimmed()},
                     {"gridFontSize", s.gridFontSize},
                     {"lastExportFormat", s.lastExportFormat},
                     {"appLockEnabled", s.appLockEnabled},
                     {"appLockOnColdStart", s.appLockOnColdStart},
                     {"appLockBiometricEnabled", s.appLockBiometricEnabled},
                     {"appLockOnSystemSleep", s.appLockOnSystemSleep},
                     {"appLockOnScreenLock", s.appLockOnScreenLock},
                     {"appLockPauseMcp", s.appLockPauseMcp},
                     {"appLockIdleMinutes", s.appLockIdleMinutes},
                     {"appLockSaltHex", s.appLockSaltHex},
                     {"appLockHashHex", s.appLockHashHex},
                     {"resultsBeside", s.resultsBeside},
                     {"autoMetadata", s.autoMetadata},
                     {"editorCompletion", s.editorCompletion},
                     {"vimModeEnabled", s.vimModeEnabled},
                     {"completionAcceptOnEnter", s.completionAcceptOnEnter},
                     {"sqlStaticLintEnabled", s.sqlStaticLintEnabled},
                     {"sqlInlayHintsEnabled", s.sqlInlayHintsEnabled},
                     {"sqlLintDisabledRules", QJsonArray::fromStringList(s.sqlLintDisabledRules)},
                     {"sqlLintRuleConfigJson", s.sqlLintRuleConfigJson},
                     {"uppercaseKeywordsOnSpace", s.uppercaseKeywordsOnSpace},
                     {"smartFullwidthPunctuation", s.smartFullwidthPunctuation},
                     {"autoCloseBracketsAndQuotes", s.autoCloseBracketsAndQuotes},
                     {"completionQualifyWithAlias", s.completionQualifyWithAlias},
                     {"completionSequenceNames", s.completionSequenceNames},
                     {"completionPrefixOnly", s.completionPrefixOnly},
                     {"completionMinPrefix", s.completionMinPrefix},
                     {"completionTriggerDelayMs", s.completionTriggerDelayMs},
                     {"editorLineSpacing", s.editorLineSpacing},
                     {"completionBehaviorVersion", 2},
                     {"uiFontFamily", s.uiFontFamily.trimmed()},
                     {"uiFontSize", qBound(10, s.uiFontSize, 20)},
                     {"editorFontFamily", s.editorFontFamily.trimmed()},
                     {"editorFontSize", s.editorFontSize},
                     {"editorIndentWidth", s.editorIndentWidth},
                     {"consoleInputFontSize", console.inputFontSize},
                     {"consoleOutputFontSize", console.outputFontSize},
                     {"consoleInputLines", console.inputLines},
                     {"consoleResultRows", console.resultRows},
                     {"consoleRetainedLines", console.retainedLines},
                     {"queryRowLimit", s.queryRowLimit},
                     {"queryStatementLimit", s.queryStatementLimit},
                     {"sqlFileStatementLimit", s.sqlFileStatementLimit},
                     {"sqlSafetyEnabled", safety.enabled},
                     {"sqlSafetyConfirm", safety.confirm},
                     {"sqlSafetyWarnings", safety.warnings},
                     {"sqlSafetyPreviewBeforeRun", safety.previewBeforeRun},
                     {"sqlSafetyPreviewWhileEditing", safety.previewWhileEditing},
                     {"sqlSafetyConfirmUnmeasured", safety.confirmUnmeasured},
                     {"sqlSafetyRowThreshold", safety.rowThreshold},
                     {"sqlSafetyPercentThreshold", safety.percentThreshold},
                     {"sqlSafetyTimeoutMs", safety.timeoutMs},
                     {"sqlSafetyDdlGuard", int(safety.ddlGuard)},
                     {"formatting", QString::fromStdString(format)},
                     {"activeFormatPreset", s.activeFormatPreset.trimmed().isEmpty() ? QStringLiteral("Readable") : s.activeFormatPreset.trimmed()},
                     {"discoverProjectFormatConfig", s.discoverProjectFormatConfig},
                     {"customFormatProfiles", [&] {
                          QJsonArray arr;
                          for (const auto &p : s.customFormatProfiles) {
                              if (!p.name.trimmed().isEmpty() && p.config.size() <= 65536)
                                  arr.append(QJsonObject{{"name", p.name.trimmed()}, {"config", p.config}});
                          }
                          return arr;
                      }()},
                     {"dialectFormatOverrides", [&] {
                          QJsonObject obj;
                          for (auto it = s.dialectFormatOverrides.begin(); it != s.dialectFormatOverrides.end(); ++it) {
                              if (!it.value().trimmed().isEmpty() && it.value().size() <= 65536)
                                  obj.insert(it.key().trimmed().toLower(), it.value());
                          }
                          return obj;
                      }()}};
    writeEditorBehaviorSettings(s, root);
    auto bytes = QJsonDocument(root).toJson();
    if (path.endsWith(".sqlite")) {
        quesail::LocalStore db(path);
        db.putDocument("application-settings", bytes);
        return;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error(file.errorString().toStdString());
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (file.write(bytes) != bytes.size() || !file.commit())
        throw std::runtime_error(file.errorString().toStdString());
}

quesail::sql::optimizer::PlannerOptions optimizationOptions(const ApplicationSettings &s) {
    quesail::sql::optimizer::PlannerOptions options;
    options.assumedRows = s.optimizerAssumedRows;
    options.memoryBytes = double(s.optimizerMemoryMiB) * 1048576;
    options.maxTimeMs = s.optimizerTimeMs;
    options.maxGroups = s.optimizerGroups;
    options.maxBytes = std::size_t(s.optimizerMemoMiB) * 1048576;
    options.maxExpressions = std::min<std::size_t>(32768, options.maxGroups * 4);
    options.maxRuleMatches = std::min<std::size_t>(65536, options.maxGroups * 8);
    options.weights = {s.optimizerCpuWeight, s.optimizerIoWeight, s.optimizerMemoryWeight};
    options.filterPushdown = s.optimizerFilterPushdown;
    options.joinCommutation = s.optimizerJoinCommute;
    options.joinAssociation = s.optimizerJoinAssociate;
    options.heuristic.enabled = s.optimizerHep;
    return options;
}

QRect clampWindowGeometryToScreens(const QRect &savedRect,
                                   const QVector<QRect> &availableScreens,
                                   const QSize &minSize) {
    const int safeMinW = qMax(320, minSize.width());
    const int safeMinH = qMax(240, minSize.height());
    if (availableScreens.isEmpty()) {
        return savedRect.isValid() ? savedRect : QRect(100, 100, safeMinW, safeMinH);
    }

    QRect target = availableScreens.first();
    qint64 bestOverlapArea = 0;
    if (savedRect.isValid()) {
        for (const QRect &screen : availableScreens) {
            if (!screen.isValid())
                continue;
            const QRect overlap = savedRect.intersected(screen);
            if (overlap.width() >= 100 && overlap.height() >= 60) {
                const qint64 area = static_cast<qint64>(overlap.width()) * overlap.height();
                if (area > bestOverlapArea) {
                    bestOverlapArea = area;
                    target = screen;
                }
            }
        }
    }

    const int clampedMinW = qMin(safeMinW, target.width());
    const int clampedMinH = qMin(safeMinH, target.height());
    const int w = savedRect.isValid()
        ? qBound(clampedMinW, savedRect.width(), target.width())
        : qMin(target.width(), qMax(safeMinW, (target.width() * 4) / 5));
    const int h = savedRect.isValid()
        ? qBound(clampedMinH, savedRect.height(), target.height())
        : qMin(target.height(), qMax(safeMinH, (target.height() * 4) / 5));

    if (bestOverlapArea == 0) {
        const int x = target.left() + qMax(0, (target.width() - w) / 2);
        const int y = target.top() + qMax(0, (target.height() - h) / 2);
        return QRect(x, y, w, h);
    }

    const int x = qBound(target.left(), savedRect.left(), qMax(target.left(), target.right() - w + 1));
    const int y = qBound(target.top(), savedRect.top(), qMax(target.top(), target.bottom() - h + 1));
    return QRect(x, y, w, h);
}

QByteArray exportSanitizedSettingsBundle(const ApplicationSettings &settings) {
    QJsonObject obj;
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("theme"), settings.themeMode);
    obj.insert(QStringLiteral("uiLanguage"), settings.uiLanguage);
    obj.insert(QStringLiteral("restoreWorkspace"), settings.restoreWorkspace);
    obj.insert(QStringLiteral("restoreNavigationState"),
               normalizeRestoreNavigationState(settings.restoreNavigationState));
    obj.insert(QStringLiteral("automaticUpdateCheck"), settings.automaticUpdateCheck);
    obj.insert(QStringLiteral("debugLogEnabled"), settings.debugLogEnabled); obj.insert(QStringLiteral("perfLogEnabled"), settings.perfLogEnabled); obj.insert(QStringLiteral("perfLogThresholdMs"), settings.perfLogThresholdMs); obj.insert(QStringLiteral("hangWatchdogEnabled"), settings.hangWatchdogEnabled); obj.insert(QStringLiteral("hangCaptureThresholdMs"), settings.hangCaptureThresholdMs); obj.insert(QStringLiteral("showStatusBarPerfBadge"), settings.showStatusBarPerfBadge);
    obj.insert(QStringLiteral("editorFontFamily"), settings.editorFontFamily);
    obj.insert(QStringLiteral("editorWordWrap"), settings.editorWordWrap);
    obj.insert(QStringLiteral("editorCompletion"), settings.editorCompletion);
    obj.insert(QStringLiteral("vimModeEnabled"), settings.vimModeEnabled);
    obj.insert(QStringLiteral("autoMetadata"), settings.autoMetadata);
    obj.insert(QStringLiteral("resultsBeside"), settings.resultsBeside);
    obj.insert(QStringLiteral("editorFontSize"), settings.editorFontSize);
    obj.insert(QStringLiteral("editorIndentWidth"), settings.editorIndentWidth);
    obj.insert(QStringLiteral("editorLineSpacing"), settings.editorLineSpacing);
    obj.insert(QStringLiteral("queryRowLimit"), settings.queryRowLimit);
    obj.insert(QStringLiteral("defaultQueryRunCurrent"), settings.defaultQueryRunCurrent);
    obj.insert(QStringLiteral("confirmBeforeExit"), settings.confirmBeforeExit);
    obj.insert(QStringLiteral("requireNameConfirmOnDrop"), settings.requireNameConfirmOnDrop); obj.insert(QStringLiteral("checkExternalDepsOnTableSave"), settings.checkExternalDepsOnTableSave);
    obj.insert(QStringLiteral("isolateHighRiskNativeDrivers"), settings.isolateHighRiskNativeDrivers);
    obj.insert(QStringLiteral("dataEditorInitialFocus"), settings.dataEditorInitialFocus);
    obj.insert(QStringLiteral("multiResultLayout"), settings.multiResultLayout);
    obj.insert(QStringLiteral("querySplitLayout"), settings.querySplitLayout);
    obj.insert(QStringLiteral("damengVarcharUnit"), settings.damengVarcharUnit);
    obj.insert(QStringLiteral("minimalSqlIdentifierQuoting"), settings.minimalSqlIdentifierQuoting);
    obj.insert(QStringLiteral("showGridColumnComments"), settings.showGridColumnComments);
    obj.insert(QStringLiteral("gridTypeColorCoding"), settings.gridTypeColorCoding);
    obj.insert(QStringLiteral("freezeTransposedFieldColumns"), settings.freezeTransposedFieldColumns);
    obj.insert(QStringLiteral("allowExplicitColumnQueryEditing"), settings.allowExplicitColumnQueryEditing);
    obj.insert(QStringLiteral("queryContinueOnError"), settings.queryContinueOnError);
    obj.insert(QStringLiteral("preferDedicatedWorkbenchOnNewQuery"), settings.preferDedicatedWorkbenchOnNewQuery);
    obj.insert(QStringLiteral("formatSqlOnSave"), settings.formatSqlOnSave);
    obj.insert(QStringLiteral("activeFormatPreset"), settings.activeFormatPreset);
    obj.insert(QStringLiteral("discoverProjectFormatConfig"), settings.discoverProjectFormatConfig);
    {
        QJsonArray arr;
        for (const auto &p : settings.customFormatProfiles) {
            if (!p.name.trimmed().isEmpty() && p.config.size() <= 65536)
                arr.append(QJsonObject{{QStringLiteral("name"), p.name.trimmed()},
                                       {QStringLiteral("config"), p.config}});
        }
        obj.insert(QStringLiteral("customFormatProfiles"), arr);
    }
    {
        QJsonObject ov;
        for (auto it = settings.dialectFormatOverrides.begin(); it != settings.dialectFormatOverrides.end(); ++it) {
            if (!it.value().trimmed().isEmpty() && it.value().size() <= 65536)
                ov.insert(it.key().trimmed().toLower(), it.value());
        }
        obj.insert(QStringLiteral("dialectFormatOverrides"), ov);
    }
    obj.insert(QStringLiteral("autoReloadExternalScripts"), settings.autoReloadExternalScripts);
    obj.insert(QStringLiteral("advanceCursorOnLineComment"), settings.advanceCursorOnLineComment);
    obj.insert(QStringLiteral("showResultTabTooltips"), settings.showResultTabTooltips);
    obj.insert(QStringLiteral("showIndentGuides"), settings.showIndentGuides); obj.insert(QStringLiteral("rainbowBrackets"), settings.rainbowBrackets); obj.insert(QStringLiteral("showBracketPairGuides"), settings.showBracketPairGuides);
    obj.insert(QStringLiteral("highlightCurrentStatement"), settings.highlightCurrentStatement); obj.insert(QStringLiteral("statementFrameRiskHighlight"), settings.statementFrameRiskHighlight); obj.insert(QStringLiteral("statementFrameStyle"), statementFrameStyleKey(settings.statementFrameStyle));
    obj.insert(QStringLiteral("editorStringFontBold"), settings.editorStringFontBold);
    obj.insert(QStringLiteral("autoDetectUniqueKey"), settings.autoDetectUniqueKey);
    obj.insert(QStringLiteral("prettyPrintJsonByDefault"), settings.prettyPrintJsonByDefault);
    obj.insert(QStringLiteral("preservePostgresSearchPath"), settings.preservePostgresSearchPath);
    obj.insert(QStringLiteral("caseInsensitiveTableSort"), settings.caseInsensitiveTableSort);
    obj.insert(QStringLiteral("promptOnProductionDml"), settings.promptOnProductionDml);
    obj.insert(QStringLiteral("preserveLocalhostSocketHostname"), settings.preserveLocalhostSocketHostname);
    obj.insert(QStringLiteral("autoConnectOnStartup"), settings.autoConnectOnStartup);
    obj.insert(QStringLiteral("showConnectionLostWarning"), settings.showConnectionLostWarning);
    obj.insert(QStringLiteral("stackedMultiQueryResults"), settings.stackedMultiQueryResults);
    obj.insert(QStringLiteral("disableFkDictionaryOnEdit"), settings.disableFkDictionaryOnEdit);
    obj.insert(QStringLiteral("useMonospaceGridFont"), settings.useMonospaceGridFont);
    obj.insert(QStringLiteral("prominentConnectionColorBanner"), settings.prominentConnectionColorBanner);
    obj.insert(QStringLiteral("lowercaseGeneratedSqlKeywords"), settings.lowercaseGeneratedSqlKeywords);
    obj.insert(QStringLiteral("autofocusEditorOnNewTab"), settings.autofocusEditorOnNewTab);
    obj.insert(QStringLiteral("colorCodeTabsByConnection"), settings.colorCodeTabsByConnection);
    obj.insert(QStringLiteral("confirmCloseUnsavedQueryTab"), settings.confirmCloseUnsavedQueryTab);
    obj.insert(QStringLiteral("alwaysPrettyPrintJsonCells"), settings.alwaysPrettyPrintJsonCells);
    obj.insert(QStringLiteral("disableAutoPkOrderOnPreview"), settings.disableAutoPkOrderOnPreview);
    obj.insert(QStringLiteral("showColumnTypeInGridHeader"), settings.showColumnTypeInGridHeader);
    obj.insert(QStringLiteral("capitalizeGeneratedTableAliases"), settings.capitalizeGeneratedTableAliases);
    obj.insert(QStringLiteral("disableBackgroundMetadataQueries"), settings.disableBackgroundMetadataQueries);
    obj.insert(QStringLiteral("autoCloseConnectionOnLastTabClose"), settings.autoCloseConnectionOnLastTabClose);
    obj.insert(QStringLiteral("displayBinaryAsHex"), settings.displayBinaryAsHex);
    obj.insert(QStringLiteral("disableResultDataExport"), settings.disableResultDataExport);
    obj.insert(QStringLiteral("keepOutputTabsOpenAfterExport"), settings.keepOutputTabsOpenAfterExport);
    obj.insert(QStringLiteral("skipInitialDataTypeCatalogRead"), settings.skipInitialDataTypeCatalogRead);
    obj.insert(QStringLiteral("showMultiQueryStatisticsPane"), settings.showMultiQueryStatisticsPane);
    obj.insert(QStringLiteral("alwaysShowTabBar"), settings.alwaysShowTabBar);
    obj.insert(QStringLiteral("quoteSnowflakeIdentifiers"), settings.quoteSnowflakeIdentifiers);
    obj.insert(QStringLiteral("openMultiQueryResultsInSeparateTabs"), settings.openMultiQueryResultsInSeparateTabs);
    obj.insert(QStringLiteral("autoCommitReadOnlyTableBrowse"), settings.autoCommitReadOnlyTableBrowse);
    obj.insert(QStringLiteral("closeAllTabsOnDisconnect"), settings.closeAllTabsOnDisconnect);
    obj.insert(QStringLiteral("deferPasswordPromptUntilStartupComplete"), settings.deferPasswordPromptUntilStartupComplete);
    obj.insert(QStringLiteral("lockProtectedConnectionEdits"), settings.lockProtectedConnectionEdits);
    obj.insert(QStringLiteral("autoUppercaseTableIdentifiers"), settings.autoUppercaseTableIdentifiers);
    obj.insert(QStringLiteral("hideFilterDropHint"), settings.hideFilterDropHint);
    obj.insert(QStringLiteral("highContrastThemeMode"), settings.highContrastThemeMode);
    obj.insert(QStringLiteral("enableAiFeatures"), settings.enableAiFeatures);
    obj.insert(QStringLiteral("jsonViewerWordWrap"), settings.jsonViewerWordWrap);
    obj.insert(QStringLiteral("compactDataGridHeader"), settings.compactDataGridHeader);
    obj.insert(QStringLiteral("detachResultsIntoSeparateWindow"), settings.detachResultsIntoSeparateWindow);
    obj.insert(QStringLiteral("alternatingPropertiesRowColors"), settings.alternatingPropertiesRowColors);
    obj.insert(QStringLiteral("sqlLineCommentInsertSpace"), settings.sqlLineCommentInsertSpace);
    obj.insert(QStringLiteral("persistCustomKeymapAcrossSessions"), settings.persistCustomKeymapAcrossSessions);
    obj.insert(QStringLiteral("showIndentationGuides"), settings.showIndentationGuides);
    obj.insert(QStringLiteral("showGutterExecutionStatus"), settings.showGutterExecutionStatus);
    obj.insert(QStringLiteral("rememberWindowSize"), settings.rememberWindowSize);
    obj.insert(QStringLiteral("compactCollapsedSidebar"), settings.compactCollapsedSidebar);
    obj.insert(QStringLiteral("nonBlockingMqttSubscriptionEditor"), settings.nonBlockingMqttSubscriptionEditor);
    obj.insert(QStringLiteral("sqlEditorWordWrap"), settings.sqlEditorWordWrap);
    obj.insert(QStringLiteral("autoTriggerAutocomplete"), settings.autoTriggerAutocomplete);
    obj.insert(QStringLiteral("insertSpaceAfterCompletion"), settings.insertSpaceAfterCompletion);
    obj.insert(QStringLiteral("trimPastedCellWhitespace"), settings.trimPastedCellWhitespace);
    obj.insert(QStringLiteral("keepQuickLookWindowOnAppSwitch"), settings.keepQuickLookWindowOnAppSwitch);
    obj.insert(QStringLiteral("showResultRowNumbers"), settings.showResultRowNumbers);
    obj.insert(QStringLiteral("navigatorRowHeightPx"), qBound(16, settings.navigatorRowHeightPx, 48));
    obj.insert(QStringLiteral("navigatorFontSizePt"), qBound(9, settings.navigatorFontSizePt, 24));
    obj.insert(QStringLiteral("defaultTablePropertiesTab"), settings.defaultTablePropertiesTab);
    obj.insert(QStringLiteral("defaultCopyFormat"), settings.defaultCopyFormat);
    obj.insert(QStringLiteral("tableDescriptionFontSize"), qBound(9, settings.tableDescriptionFontSize, 24));
    obj.insert(QStringLiteral("queryHistoryRetentionDays"), qBound(1, settings.queryHistoryRetentionDays, 3650));
    obj.insert(QStringLiteral("commentEditorVisibleLines"), qBound(2, settings.commentEditorVisibleLines, 20));
    obj.insert(QStringLiteral("gridHeaderSortIconStyle"), settings.gridHeaderSortIconStyle);
    obj.insert(QStringLiteral("connectionListSortMode"), settings.connectionListSortMode);
    obj.insert(QStringLiteral("defaultResultFetchSize"), qBound(0, settings.defaultResultFetchSize, 1000000));
    obj.insert(QStringLiteral("gridAlternatingRowGroupSize"), qBound(0, settings.gridAlternatingRowGroupSize, 50));
    obj.insert(QStringLiteral("lastFileDialogDirectory"), settings.lastFileDialogDirectory.trimmed());
    obj.insert(QStringLiteral("displayTimezone"), settings.displayTimezone.trimmed().isEmpty() ? QStringLiteral("System") : settings.displayTimezone.trimmed());
    obj.insert(QStringLiteral("defaultTablePageSize"), qBound(10, settings.defaultTablePageSize, 10000));
    obj.insert(QStringLiteral("maxGridColumnWidth"), qBound(120, settings.maxGridColumnWidth, 1200));
    obj.insert(QStringLiteral("uiFontFamily"), settings.uiFontFamily.trimmed());
    obj.insert(QStringLiteral("uiFontSize"), qBound(10, settings.uiFontSize, 20));
    obj.insert(QStringLiteral("gridFontFamily"), settings.gridFontFamily.trimmed());
    obj.insert(QStringLiteral("gridFontSize"), qBound(8, settings.gridFontSize, 24));
    obj.insert(QStringLiteral("lastExportFormat"), settings.lastExportFormat);
    obj.insert(QStringLiteral("appLockEnabled"), settings.appLockEnabled);
    obj.insert(QStringLiteral("appLockOnColdStart"), settings.appLockOnColdStart);
    obj.insert(QStringLiteral("appLockBiometricEnabled"), settings.appLockBiometricEnabled);
    obj.insert(QStringLiteral("appLockOnSystemSleep"), settings.appLockOnSystemSleep);
    obj.insert(QStringLiteral("appLockOnScreenLock"), settings.appLockOnScreenLock);
    obj.insert(QStringLiteral("appLockPauseMcp"), settings.appLockPauseMcp);
    obj.insert(QStringLiteral("appLockIdleMinutes"), settings.appLockIdleMinutes);
    obj.insert(QStringLiteral("sqlStaticLintEnabled"), settings.sqlStaticLintEnabled);
    obj.insert(QStringLiteral("sqlInlayHintsEnabled"), settings.sqlInlayHintsEnabled);
    obj.insert(QStringLiteral("sqlLintDisabledRules"), QJsonArray::fromStringList(settings.sqlLintDisabledRules));
    exportEditorBehaviorSettings(settings, obj);
    return QJsonDocument(obj).toJson(QJsonDocument::Indented);
}

bool importSanitizedSettingsBundle(const QByteArray &jsonBytes,
                                   ApplicationSettings &target,
                                   QString *errorReason) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorReason)
            *errorReason = QStringLiteral("Settings bundle must be a valid JSON object.");
        return false;
    }
    const QJsonObject obj = doc.object();
    if (obj.contains(QStringLiteral("version")) && obj.value(QStringLiteral("version")).toInt(0) != 1) {
        if (errorReason)
            *errorReason = QStringLiteral("Unsupported settings bundle version.");
        return false;
    }
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString k = it.key().toLower();
        if (k == QLatin1String("deferpasswordpromptuntilstartupcomplete") && it.value().isBool())
            continue;
        if (k.contains(QStringLiteral("password")) || k.contains(QStringLiteral("secret")) ||
            k.contains(QStringLiteral("apikey")) || k.contains(QStringLiteral("token"))) {
            if (errorReason)
                *errorReason = QStringLiteral("Settings bundle must not contain credentials or tokens.");
            return false;
        }
    }

    if (obj.contains(QStringLiteral("theme"))) {
        const QString t = obj.value(QStringLiteral("theme")).toString().trimmed().toLower();
        if (!t.isEmpty())
            target.themeMode = quesail::normalizeThemeSetting(t);
    }
    if (obj.contains(QStringLiteral("uiLanguage"))) {
        const QString lang = obj.value(QStringLiteral("uiLanguage")).toString().trimmed();
        if (!lang.isEmpty() && lang.size() <= 32 && validFontFamily(lang))
            target.uiLanguage = lang;
    }
    if (obj.contains(QStringLiteral("restoreWorkspace")))
        target.restoreWorkspace = obj.value(QStringLiteral("restoreWorkspace")).toBool(target.restoreWorkspace);
    if (obj.contains(QStringLiteral("restoreNavigationState")))
        target.restoreNavigationState =
            normalizeRestoreNavigationState(obj.value(QStringLiteral("restoreNavigationState")).toString());
    if (obj.contains(QStringLiteral("automaticUpdateCheck")))
        target.automaticUpdateCheck = obj.value(QStringLiteral("automaticUpdateCheck")).toBool(target.automaticUpdateCheck);
    if (obj.contains(QStringLiteral("debugLogEnabled"))) target.debugLogEnabled = obj.value(QStringLiteral("debugLogEnabled")).toBool(target.debugLogEnabled);
    if (obj.contains(QStringLiteral("perfLogEnabled"))) target.perfLogEnabled = obj.value(QStringLiteral("perfLogEnabled")).toBool(target.perfLogEnabled); if (obj.contains(QStringLiteral("perfLogThresholdMs"))) target.perfLogThresholdMs = qBound(16, obj.value(QStringLiteral("perfLogThresholdMs")).toInt(100), 5000); if (obj.contains(QStringLiteral("hangWatchdogEnabled"))) target.hangWatchdogEnabled = obj.value(QStringLiteral("hangWatchdogEnabled")).toBool(target.hangWatchdogEnabled); if (obj.contains(QStringLiteral("hangCaptureThresholdMs"))) target.hangCaptureThresholdMs = qBound(300, obj.value(QStringLiteral("hangCaptureThresholdMs")).toInt(1000), 15000); if (obj.contains(QStringLiteral("showStatusBarPerfBadge"))) target.showStatusBarPerfBadge = obj.value(QStringLiteral("showStatusBarPerfBadge")).toBool(target.showStatusBarPerfBadge);
    if (obj.contains(QStringLiteral("editorFontFamily"))) {
        const QString ef = obj.value(QStringLiteral("editorFontFamily")).toString().trimmed();
        if (validFontFamily(ef))
            target.editorFontFamily = ef;
    }
    if (obj.contains(QStringLiteral("editorWordWrap")))
        target.editorWordWrap = obj.value(QStringLiteral("editorWordWrap")).toBool(target.editorWordWrap);
    if (obj.contains(QStringLiteral("editorCompletion")))
        target.editorCompletion = obj.value(QStringLiteral("editorCompletion")).toBool(target.editorCompletion);
    if (obj.contains(QStringLiteral("vimModeEnabled")))
        target.vimModeEnabled = obj.value(QStringLiteral("vimModeEnabled")).toBool(target.vimModeEnabled);
    if (obj.contains(QStringLiteral("autoMetadata")))
        target.autoMetadata = obj.value(QStringLiteral("autoMetadata")).toBool(target.autoMetadata);
    if (obj.contains(QStringLiteral("resultsBeside")))
        target.resultsBeside = obj.value(QStringLiteral("resultsBeside")).toBool(target.resultsBeside);
    if (obj.contains(QStringLiteral("uiFontFamily"))) {
        const QString uf = obj.value(QStringLiteral("uiFontFamily")).toString().trimmed();
        if (validFontFamily(uf))
            target.uiFontFamily = uf;
    }
    if (obj.contains(QStringLiteral("uiFontSize")))
        target.uiFontSize = qBound(10, obj.value(QStringLiteral("uiFontSize")).toInt(target.uiFontSize), 20);
    if (obj.contains(QStringLiteral("editorFontSize")))
        target.editorFontSize = qBound(8, obj.value(QStringLiteral("editorFontSize")).toInt(target.editorFontSize), 32);
    if (obj.contains(QStringLiteral("editorIndentWidth")))
        target.editorIndentWidth = qBound(1, obj.value(QStringLiteral("editorIndentWidth")).toInt(target.editorIndentWidth), 16);
    if (obj.contains(QStringLiteral("editorLineSpacing"))) {
        const double sp = obj.value(QStringLiteral("editorLineSpacing")).toDouble(target.editorLineSpacing);
        if (std::isfinite(sp))
            target.editorLineSpacing = qBound(0.8, sp, 2.5);
    }
    if (obj.contains(QStringLiteral("queryRowLimit")))
        target.queryRowLimit = qBound(10, obj.value(QStringLiteral("queryRowLimit")).toInt(target.queryRowLimit), 100000);
    if (obj.contains(QStringLiteral("defaultQueryRunCurrent")))
        target.defaultQueryRunCurrent = obj.value(QStringLiteral("defaultQueryRunCurrent")).toBool(target.defaultQueryRunCurrent);
    if (obj.contains(QStringLiteral("confirmBeforeExit")))
        target.confirmBeforeExit = obj.value(QStringLiteral("confirmBeforeExit")).toBool(target.confirmBeforeExit);
    if (obj.contains(QStringLiteral("requireNameConfirmOnDrop")))
        target.requireNameConfirmOnDrop = obj.value(QStringLiteral("requireNameConfirmOnDrop")).toBool(target.requireNameConfirmOnDrop);
    if (obj.contains(QStringLiteral("checkExternalDepsOnTableSave"))) target.checkExternalDepsOnTableSave = obj.value(QStringLiteral("checkExternalDepsOnTableSave")).toBool(target.checkExternalDepsOnTableSave);
    if (obj.contains(QStringLiteral("isolateHighRiskNativeDrivers"))) target.isolateHighRiskNativeDrivers = obj.value(QStringLiteral("isolateHighRiskNativeDrivers")).toBool(target.isolateHighRiskNativeDrivers);
    if (obj.contains(QStringLiteral("dataEditorInitialFocus"))) {
        const QString f = obj.value(QStringLiteral("dataEditorInitialFocus")).toString().trimmed().toLower();
        target.dataEditorInitialFocus = (f == QLatin1String("filter")) ? QStringLiteral("filter") : QStringLiteral("grid");
    }
    if (obj.contains(QStringLiteral("multiResultLayout"))) {
        const QString m = obj.value(QStringLiteral("multiResultLayout")).toString().trimmed().toLower();
        target.multiResultLayout = (m == QLatin1String("vertical")) ? QStringLiteral("vertical") : QStringLiteral("tabs");
    }
    if (obj.contains(QStringLiteral("querySplitLayout"))) {
        const QString q = obj.value(QStringLiteral("querySplitLayout")).toString().trimmed().toLower();
        target.querySplitLayout = (q == QLatin1String("horizontal")) ? QStringLiteral("horizontal") : QStringLiteral("vertical");
    }
    if (obj.contains(QStringLiteral("minimalSqlIdentifierQuoting")))
        target.minimalSqlIdentifierQuoting = obj.value(QStringLiteral("minimalSqlIdentifierQuoting")).toBool(target.minimalSqlIdentifierQuoting);
    if (obj.contains(QStringLiteral("showGridColumnComments")))
        target.showGridColumnComments = obj.value(QStringLiteral("showGridColumnComments")).toBool(target.showGridColumnComments);
    if (obj.contains(QStringLiteral("gridTypeColorCoding")))
        target.gridTypeColorCoding = obj.value(QStringLiteral("gridTypeColorCoding")).toBool(target.gridTypeColorCoding);
    if (obj.contains(QStringLiteral("freezeTransposedFieldColumns")))
        target.freezeTransposedFieldColumns = obj.value(QStringLiteral("freezeTransposedFieldColumns")).toBool(target.freezeTransposedFieldColumns);
    if (obj.contains(QStringLiteral("allowExplicitColumnQueryEditing")))
        target.allowExplicitColumnQueryEditing = obj.value(QStringLiteral("allowExplicitColumnQueryEditing")).toBool(target.allowExplicitColumnQueryEditing);
    if (obj.contains(QStringLiteral("queryContinueOnError")))
        target.queryContinueOnError = obj.value(QStringLiteral("queryContinueOnError")).toBool(target.queryContinueOnError);
    if (obj.contains(QStringLiteral("preferDedicatedWorkbenchOnNewQuery")))
        target.preferDedicatedWorkbenchOnNewQuery = obj.value(QStringLiteral("preferDedicatedWorkbenchOnNewQuery")).toBool(target.preferDedicatedWorkbenchOnNewQuery);
    if (obj.contains(QStringLiteral("formatSqlOnSave")))
        target.formatSqlOnSave = obj.value(QStringLiteral("formatSqlOnSave")).toBool(target.formatSqlOnSave);
    if (obj.contains(QStringLiteral("activeFormatPreset")) && obj.value(QStringLiteral("activeFormatPreset")).isString())
        target.activeFormatPreset = obj.value(QStringLiteral("activeFormatPreset")).toString().trimmed();
    if (obj.contains(QStringLiteral("discoverProjectFormatConfig")))
        target.discoverProjectFormatConfig = obj.value(QStringLiteral("discoverProjectFormatConfig")).toBool(target.discoverProjectFormatConfig);
    if (obj.contains(QStringLiteral("customFormatProfiles")) && obj.value(QStringLiteral("customFormatProfiles")).isArray()) {
        target.customFormatProfiles.clear();
        for (const auto &item : obj.value(QStringLiteral("customFormatProfiles")).toArray()) {
            if (!item.isObject()) continue;
            const auto o = item.toObject();
            const QString name = o.value(QStringLiteral("name")).toString().trimmed();
            const QString cfg = o.value(QStringLiteral("config")).toString();
            if (!name.isEmpty() && cfg.size() <= 65536)
                target.customFormatProfiles.push_back({name, cfg});
        }
    }
    if (obj.contains(QStringLiteral("dialectFormatOverrides")) && obj.value(QStringLiteral("dialectFormatOverrides")).isObject()) {
        target.dialectFormatOverrides.clear();
        const auto ov = obj.value(QStringLiteral("dialectFormatOverrides")).toObject();
        for (auto it = ov.begin(); it != ov.end(); ++it) {
            if (it.value().isString() && it.value().toString().size() <= 65536)
                target.dialectFormatOverrides.insert(it.key().trimmed().toLower(), it.value().toString());
        }
    }
    if (obj.contains(QStringLiteral("autoReloadExternalScripts")))
        target.autoReloadExternalScripts = obj.value(QStringLiteral("autoReloadExternalScripts")).toBool(target.autoReloadExternalScripts);
    if (obj.contains(QStringLiteral("advanceCursorOnLineComment")))
        target.advanceCursorOnLineComment = obj.value(QStringLiteral("advanceCursorOnLineComment")).toBool(target.advanceCursorOnLineComment);
    if (obj.contains(QStringLiteral("showResultTabTooltips")))
        target.showResultTabTooltips = obj.value(QStringLiteral("showResultTabTooltips")).toBool(target.showResultTabTooltips);
    if (obj.contains(QStringLiteral("showIndentGuides")))
        target.showIndentGuides = obj.value(QStringLiteral("showIndentGuides")).toBool(target.showIndentGuides);
    if (obj.contains(QStringLiteral("rainbowBrackets"))) target.rainbowBrackets = obj.value(QStringLiteral("rainbowBrackets")).toBool(target.rainbowBrackets);
    if (obj.contains(QStringLiteral("showBracketPairGuides"))) target.showBracketPairGuides = obj.value(QStringLiteral("showBracketPairGuides")).toBool(target.showBracketPairGuides);
    if (obj.contains(QStringLiteral("highlightCurrentStatement"))) target.highlightCurrentStatement = obj.value(QStringLiteral("highlightCurrentStatement")).toBool(target.highlightCurrentStatement);
    if (obj.contains(QStringLiteral("statementFrameRiskHighlight"))) target.statementFrameRiskHighlight = obj.value(QStringLiteral("statementFrameRiskHighlight")).toBool(target.statementFrameRiskHighlight); if (obj.contains(QStringLiteral("statementFrameStyle"))) target.statementFrameStyle = parseStatementFrameStyle(obj.value(QStringLiteral("statementFrameStyle")).toString());
    if (obj.contains(QStringLiteral("editorStringFontBold")))
        target.editorStringFontBold = obj.value(QStringLiteral("editorStringFontBold")).toBool(target.editorStringFontBold);
    if (obj.contains(QStringLiteral("autoDetectUniqueKey")))
        target.autoDetectUniqueKey = obj.value(QStringLiteral("autoDetectUniqueKey")).toBool(target.autoDetectUniqueKey);
    if (obj.contains(QStringLiteral("prettyPrintJsonByDefault")))
        target.prettyPrintJsonByDefault = obj.value(QStringLiteral("prettyPrintJsonByDefault")).toBool(target.prettyPrintJsonByDefault);
    if (obj.contains(QStringLiteral("preservePostgresSearchPath")))
        target.preservePostgresSearchPath = obj.value(QStringLiteral("preservePostgresSearchPath")).toBool(target.preservePostgresSearchPath);
    if (obj.contains(QStringLiteral("caseInsensitiveTableSort")))
        target.caseInsensitiveTableSort = obj.value(QStringLiteral("caseInsensitiveTableSort")).toBool(target.caseInsensitiveTableSort);
    if (obj.contains(QStringLiteral("promptOnProductionDml")))
        target.promptOnProductionDml = obj.value(QStringLiteral("promptOnProductionDml")).toBool(target.promptOnProductionDml);
    if (obj.contains(QStringLiteral("preserveLocalhostSocketHostname")))
        target.preserveLocalhostSocketHostname = obj.value(QStringLiteral("preserveLocalhostSocketHostname")).toBool(target.preserveLocalhostSocketHostname);
    if (obj.contains(QStringLiteral("autoConnectOnStartup")))
        target.autoConnectOnStartup = obj.value(QStringLiteral("autoConnectOnStartup")).toBool(target.autoConnectOnStartup);
    if (obj.contains(QStringLiteral("showConnectionLostWarning")))
        target.showConnectionLostWarning = obj.value(QStringLiteral("showConnectionLostWarning")).toBool(target.showConnectionLostWarning);
    if (obj.contains(QStringLiteral("stackedMultiQueryResults")))
        target.stackedMultiQueryResults = obj.value(QStringLiteral("stackedMultiQueryResults")).toBool(target.stackedMultiQueryResults);
    if (obj.contains(QStringLiteral("disableFkDictionaryOnEdit")))
        target.disableFkDictionaryOnEdit = obj.value(QStringLiteral("disableFkDictionaryOnEdit")).toBool(target.disableFkDictionaryOnEdit);
    if (obj.contains(QStringLiteral("useMonospaceGridFont")))
        target.useMonospaceGridFont = obj.value(QStringLiteral("useMonospaceGridFont")).toBool(target.useMonospaceGridFont);
    if (obj.contains(QStringLiteral("prominentConnectionColorBanner")))
        target.prominentConnectionColorBanner = obj.value(QStringLiteral("prominentConnectionColorBanner")).toBool(target.prominentConnectionColorBanner);
    if (obj.contains(QStringLiteral("lowercaseGeneratedSqlKeywords")))
        target.lowercaseGeneratedSqlKeywords = obj.value(QStringLiteral("lowercaseGeneratedSqlKeywords")).toBool(target.lowercaseGeneratedSqlKeywords);
    if (obj.contains(QStringLiteral("autofocusEditorOnNewTab")))
        target.autofocusEditorOnNewTab = obj.value(QStringLiteral("autofocusEditorOnNewTab")).toBool(target.autofocusEditorOnNewTab);
    if (obj.contains(QStringLiteral("colorCodeTabsByConnection")))
        target.colorCodeTabsByConnection = obj.value(QStringLiteral("colorCodeTabsByConnection")).toBool(target.colorCodeTabsByConnection);
    if (obj.contains(QStringLiteral("confirmCloseUnsavedQueryTab")))
        target.confirmCloseUnsavedQueryTab = obj.value(QStringLiteral("confirmCloseUnsavedQueryTab")).toBool(target.confirmCloseUnsavedQueryTab);
    if (obj.contains(QStringLiteral("alwaysPrettyPrintJsonCells")))
        target.alwaysPrettyPrintJsonCells = obj.value(QStringLiteral("alwaysPrettyPrintJsonCells")).toBool(target.alwaysPrettyPrintJsonCells);
    if (obj.contains(QStringLiteral("disableAutoPkOrderOnPreview")))
        target.disableAutoPkOrderOnPreview = obj.value(QStringLiteral("disableAutoPkOrderOnPreview")).toBool(target.disableAutoPkOrderOnPreview);
    if (obj.contains(QStringLiteral("showColumnTypeInGridHeader")))
        target.showColumnTypeInGridHeader = obj.value(QStringLiteral("showColumnTypeInGridHeader")).toBool(target.showColumnTypeInGridHeader);
    if (obj.contains(QStringLiteral("capitalizeGeneratedTableAliases")))
        target.capitalizeGeneratedTableAliases = obj.value(QStringLiteral("capitalizeGeneratedTableAliases")).toBool(target.capitalizeGeneratedTableAliases);
    if (obj.contains(QStringLiteral("disableBackgroundMetadataQueries")))
        target.disableBackgroundMetadataQueries = obj.value(QStringLiteral("disableBackgroundMetadataQueries")).toBool(target.disableBackgroundMetadataQueries);
    if (obj.contains(QStringLiteral("autoCloseConnectionOnLastTabClose")))
        target.autoCloseConnectionOnLastTabClose = obj.value(QStringLiteral("autoCloseConnectionOnLastTabClose")).toBool(target.autoCloseConnectionOnLastTabClose);
    if (obj.contains(QStringLiteral("displayBinaryAsHex")))
        target.displayBinaryAsHex = obj.value(QStringLiteral("displayBinaryAsHex")).toBool(target.displayBinaryAsHex);
    if (obj.contains(QStringLiteral("disableResultDataExport")))
        target.disableResultDataExport = obj.value(QStringLiteral("disableResultDataExport")).toBool(target.disableResultDataExport);
    if (obj.contains(QStringLiteral("keepOutputTabsOpenAfterExport")))
        target.keepOutputTabsOpenAfterExport = obj.value(QStringLiteral("keepOutputTabsOpenAfterExport")).toBool(target.keepOutputTabsOpenAfterExport);
    if (obj.contains(QStringLiteral("skipInitialDataTypeCatalogRead")))
        target.skipInitialDataTypeCatalogRead = obj.value(QStringLiteral("skipInitialDataTypeCatalogRead")).toBool(target.skipInitialDataTypeCatalogRead);
    if (obj.contains(QStringLiteral("showMultiQueryStatisticsPane")))
        target.showMultiQueryStatisticsPane = obj.value(QStringLiteral("showMultiQueryStatisticsPane")).toBool(target.showMultiQueryStatisticsPane);
    if (obj.contains(QStringLiteral("alwaysShowTabBar")))
        target.alwaysShowTabBar = obj.value(QStringLiteral("alwaysShowTabBar")).toBool(target.alwaysShowTabBar);
    if (obj.contains(QStringLiteral("quoteSnowflakeIdentifiers")))
        target.quoteSnowflakeIdentifiers = obj.value(QStringLiteral("quoteSnowflakeIdentifiers")).toBool(target.quoteSnowflakeIdentifiers);
    if (obj.contains(QStringLiteral("openMultiQueryResultsInSeparateTabs")))
        target.openMultiQueryResultsInSeparateTabs = obj.value(QStringLiteral("openMultiQueryResultsInSeparateTabs")).toBool(target.openMultiQueryResultsInSeparateTabs);
    if (obj.contains(QStringLiteral("autoCommitReadOnlyTableBrowse")))
        target.autoCommitReadOnlyTableBrowse = obj.value(QStringLiteral("autoCommitReadOnlyTableBrowse")).toBool(target.autoCommitReadOnlyTableBrowse);
    if (obj.contains(QStringLiteral("closeAllTabsOnDisconnect")))
        target.closeAllTabsOnDisconnect = obj.value(QStringLiteral("closeAllTabsOnDisconnect")).toBool(target.closeAllTabsOnDisconnect);
    if (obj.contains(QStringLiteral("deferPasswordPromptUntilStartupComplete")))
        target.deferPasswordPromptUntilStartupComplete = obj.value(QStringLiteral("deferPasswordPromptUntilStartupComplete")).toBool(target.deferPasswordPromptUntilStartupComplete);
    if (obj.contains(QStringLiteral("lockProtectedConnectionEdits")))
        target.lockProtectedConnectionEdits = obj.value(QStringLiteral("lockProtectedConnectionEdits")).toBool(target.lockProtectedConnectionEdits);
    if (obj.contains(QStringLiteral("autoUppercaseTableIdentifiers")))
        target.autoUppercaseTableIdentifiers = obj.value(QStringLiteral("autoUppercaseTableIdentifiers")).toBool(target.autoUppercaseTableIdentifiers);
    if (obj.contains(QStringLiteral("hideFilterDropHint")))
        target.hideFilterDropHint = obj.value(QStringLiteral("hideFilterDropHint")).toBool(target.hideFilterDropHint);
    if (obj.contains(QStringLiteral("highContrastThemeMode")))
        target.highContrastThemeMode = obj.value(QStringLiteral("highContrastThemeMode")).toBool(target.highContrastThemeMode);
    if (obj.contains(QStringLiteral("enableAiFeatures")))
        target.enableAiFeatures = obj.value(QStringLiteral("enableAiFeatures")).toBool(target.enableAiFeatures);
    if (obj.contains(QStringLiteral("jsonViewerWordWrap")))
        target.jsonViewerWordWrap = obj.value(QStringLiteral("jsonViewerWordWrap")).toBool(target.jsonViewerWordWrap);
    if (obj.contains(QStringLiteral("compactDataGridHeader")))
        target.compactDataGridHeader = obj.value(QStringLiteral("compactDataGridHeader")).toBool(target.compactDataGridHeader);
    if (obj.contains(QStringLiteral("detachResultsIntoSeparateWindow")))
        target.detachResultsIntoSeparateWindow = obj.value(QStringLiteral("detachResultsIntoSeparateWindow")).toBool(target.detachResultsIntoSeparateWindow);
    if (obj.contains(QStringLiteral("alternatingPropertiesRowColors")))
        target.alternatingPropertiesRowColors = obj.value(QStringLiteral("alternatingPropertiesRowColors")).toBool(target.alternatingPropertiesRowColors);
    if (obj.contains(QStringLiteral("sqlLineCommentInsertSpace")))
        target.sqlLineCommentInsertSpace = obj.value(QStringLiteral("sqlLineCommentInsertSpace")).toBool(target.sqlLineCommentInsertSpace);
    if (obj.contains(QStringLiteral("persistCustomKeymapAcrossSessions")))
        target.persistCustomKeymapAcrossSessions = obj.value(QStringLiteral("persistCustomKeymapAcrossSessions")).toBool(target.persistCustomKeymapAcrossSessions);
    if (obj.contains(QStringLiteral("showIndentationGuides")))
        target.showIndentationGuides = obj.value(QStringLiteral("showIndentationGuides")).toBool(target.showIndentationGuides);
    if (obj.contains(QStringLiteral("showGutterExecutionStatus")))
        target.showGutterExecutionStatus = obj.value(QStringLiteral("showGutterExecutionStatus")).toBool(target.showGutterExecutionStatus);
    if (obj.contains(QStringLiteral("rememberWindowSize")))
        target.rememberWindowSize = obj.value(QStringLiteral("rememberWindowSize")).toBool(target.rememberWindowSize);
    if (obj.contains(QStringLiteral("compactCollapsedSidebar")))
        target.compactCollapsedSidebar = obj.value(QStringLiteral("compactCollapsedSidebar")).toBool(target.compactCollapsedSidebar);
    if (obj.contains(QStringLiteral("nonBlockingMqttSubscriptionEditor")))
        target.nonBlockingMqttSubscriptionEditor = obj.value(QStringLiteral("nonBlockingMqttSubscriptionEditor")).toBool(target.nonBlockingMqttSubscriptionEditor);
    if (obj.contains(QStringLiteral("sqlEditorWordWrap")))
        target.sqlEditorWordWrap = obj.value(QStringLiteral("sqlEditorWordWrap")).toBool(target.sqlEditorWordWrap);
    if (obj.contains(QStringLiteral("autoTriggerAutocomplete")))
        target.autoTriggerAutocomplete = obj.value(QStringLiteral("autoTriggerAutocomplete")).toBool(target.autoTriggerAutocomplete);
    if (obj.contains(QStringLiteral("insertSpaceAfterCompletion")))
        target.insertSpaceAfterCompletion = obj.value(QStringLiteral("insertSpaceAfterCompletion")).toBool(target.insertSpaceAfterCompletion);
    if (obj.contains(QStringLiteral("trimPastedCellWhitespace")))
        target.trimPastedCellWhitespace = obj.value(QStringLiteral("trimPastedCellWhitespace")).toBool(target.trimPastedCellWhitespace);
    if (obj.contains(QStringLiteral("keepQuickLookWindowOnAppSwitch")))
        target.keepQuickLookWindowOnAppSwitch = obj.value(QStringLiteral("keepQuickLookWindowOnAppSwitch")).toBool(target.keepQuickLookWindowOnAppSwitch);
    if (obj.contains(QStringLiteral("showResultRowNumbers")))
        target.showResultRowNumbers = obj.value(QStringLiteral("showResultRowNumbers")).toBool(target.showResultRowNumbers);
    if (obj.contains(QStringLiteral("navigatorRowHeightPx")))
        target.navigatorRowHeightPx = qBound(16, obj.value(QStringLiteral("navigatorRowHeightPx")).toInt(target.navigatorRowHeightPx), 48);
    if (obj.contains(QStringLiteral("navigatorFontSizePt")))
        target.navigatorFontSizePt = qBound(9, obj.value(QStringLiteral("navigatorFontSizePt")).toInt(target.navigatorFontSizePt), 24);
    if (obj.contains(QStringLiteral("defaultTablePropertiesTab"))) {
        const QString propTab = obj.value(QStringLiteral("defaultTablePropertiesTab")).toString().trimmed().toLower();
        if (propTab == QLatin1String("ddl") || propTab == QLatin1String("columns") ||
            propTab == QLatin1String("indexes") || propTab == QLatin1String("constraints") ||
            propTab == QLatin1String("data")) {
            target.defaultTablePropertiesTab = propTab;
        }
    }
    if (obj.contains(QStringLiteral("defaultCopyFormat"))) {
        const QString copyFmt = obj.value(QStringLiteral("defaultCopyFormat")).toString().trimmed().toLower();
        if (copyFmt == QLatin1String("tsv") || copyFmt == QLatin1String("csv") ||
            copyFmt == QLatin1String("json") || copyFmt == QLatin1String("sql") ||
            copyFmt == QLatin1String("markdown")) {
            target.defaultCopyFormat = copyFmt;
        }
    }
    if (obj.contains(QStringLiteral("tableDescriptionFontSize")))
        target.tableDescriptionFontSize = qBound(9, obj.value(QStringLiteral("tableDescriptionFontSize")).toInt(target.tableDescriptionFontSize), 24);
    if (obj.contains(QStringLiteral("queryHistoryRetentionDays")))
        target.queryHistoryRetentionDays = qBound(1, obj.value(QStringLiteral("queryHistoryRetentionDays")).toInt(target.queryHistoryRetentionDays), 3650);
    if (obj.contains(QStringLiteral("commentEditorVisibleLines")))
        target.commentEditorVisibleLines = qBound(2, obj.value(QStringLiteral("commentEditorVisibleLines")).toInt(target.commentEditorVisibleLines), 20);
    if (obj.contains(QStringLiteral("gridHeaderSortIconStyle"))) {
        const QString iconStyle = obj.value(QStringLiteral("gridHeaderSortIconStyle")).toString().trimmed().toLower();
        if (iconStyle == QLatin1String("default") || iconStyle == QLatin1String("minimal") || iconStyle == QLatin1String("arrows"))
            target.gridHeaderSortIconStyle = iconStyle;
    }
    if (obj.contains(QStringLiteral("connectionListSortMode"))) {
        const QString sortMode = obj.value(QStringLiteral("connectionListSortMode")).toString().trimmed().toLower();
        if (sortMode == QLatin1String("manual") || sortMode == QLatin1String("name_asc") ||
            sortMode == QLatin1String("name_desc") || sortMode == QLatin1String("recent")) {
            target.connectionListSortMode = sortMode;
        }
    }
    if (obj.contains(QStringLiteral("defaultResultFetchSize")))
        target.defaultResultFetchSize = qBound(0, obj.value(QStringLiteral("defaultResultFetchSize")).toInt(target.defaultResultFetchSize), 1000000);
    if (obj.contains(QStringLiteral("gridAlternatingRowGroupSize")))
        target.gridAlternatingRowGroupSize = qBound(0, obj.value(QStringLiteral("gridAlternatingRowGroupSize")).toInt(target.gridAlternatingRowGroupSize), 50);
    if (obj.contains(QStringLiteral("lastFileDialogDirectory"))) {
        const QString dir = obj.value(QStringLiteral("lastFileDialogDirectory")).toString().trimmed();
        if (!dir.contains(QChar::Null))
            target.lastFileDialogDirectory = dir;
    }
    if (obj.contains(QStringLiteral("displayTimezone"))) {
        static const QRegularExpression kTzRe(
            QStringLiteral("^(?:System|UTC|GMT|[A-Za-z_]+(?:/[A-Za-z0-9_+.-]+){1,2}|(?:UTC|GMT)[+-](?:0\\d|1\\d|2[0-3]):[0-5]\\d)$"),
            QRegularExpression::CaseInsensitiveOption);
        const QString tz = obj.value(QStringLiteral("displayTimezone")).toString().trimmed();
        if (kTzRe.match(tz).hasMatch())
            target.displayTimezone = tz;
    }
    if (obj.contains(QStringLiteral("defaultTablePageSize")))
        target.defaultTablePageSize = qBound(10, obj.value(QStringLiteral("defaultTablePageSize")).toInt(target.defaultTablePageSize), 10000);
    if (obj.contains(QStringLiteral("maxGridColumnWidth")))
        target.maxGridColumnWidth = qBound(120, obj.value(QStringLiteral("maxGridColumnWidth")).toInt(target.maxGridColumnWidth), 1200);
    if (obj.contains(QStringLiteral("gridFontFamily"))) {
        const QString gf = obj.value(QStringLiteral("gridFontFamily")).toString().trimmed();
        if (validFontFamily(gf))
            target.gridFontFamily = gf;
    }
    if (obj.contains(QStringLiteral("gridFontSize")))
        target.gridFontSize = qBound(8, obj.value(QStringLiteral("gridFontSize")).toInt(target.gridFontSize), 24);
    if (obj.contains(QStringLiteral("lastExportFormat"))) {
        const QString fmt = obj.value(QStringLiteral("lastExportFormat")).toString().trimmed().toLower();
        if (fmt == QLatin1String("csv") || fmt == QLatin1String("tsv") ||
            fmt == QLatin1String("json") || fmt == QLatin1String("sql") ||
            fmt == QLatin1String("xlsx") || fmt == QLatin1String("markdown")) {
            target.lastExportFormat = fmt;
        }
    }
    if (obj.contains(QStringLiteral("appLockEnabled")))
        target.appLockEnabled = obj.value(QStringLiteral("appLockEnabled")).toBool(target.appLockEnabled);
    if (obj.contains(QStringLiteral("appLockOnColdStart")))
        target.appLockOnColdStart = obj.value(QStringLiteral("appLockOnColdStart")).toBool(target.appLockOnColdStart);
    if (obj.contains(QStringLiteral("appLockBiometricEnabled")))
        target.appLockBiometricEnabled = obj.value(QStringLiteral("appLockBiometricEnabled")).toBool(target.appLockBiometricEnabled);
    if (obj.contains(QStringLiteral("appLockOnSystemSleep")))
        target.appLockOnSystemSleep = obj.value(QStringLiteral("appLockOnSystemSleep")).toBool(target.appLockOnSystemSleep);
    if (obj.contains(QStringLiteral("appLockOnScreenLock")))
        target.appLockOnScreenLock = obj.value(QStringLiteral("appLockOnScreenLock")).toBool(target.appLockOnScreenLock);
    if (obj.contains(QStringLiteral("appLockPauseMcp")))
        target.appLockPauseMcp = obj.value(QStringLiteral("appLockPauseMcp")).toBool(target.appLockPauseMcp);
    if (obj.contains(QStringLiteral("appLockIdleMinutes")))
        target.appLockIdleMinutes = qBound(1, obj.value(QStringLiteral("appLockIdleMinutes")).toInt(target.appLockIdleMinutes), 1440);
    if (obj.contains(QStringLiteral("sqlStaticLintEnabled")))
        target.sqlStaticLintEnabled = obj.value(QStringLiteral("sqlStaticLintEnabled")).toBool(target.sqlStaticLintEnabled);
    if (obj.contains(QStringLiteral("sqlInlayHintsEnabled")))
        target.sqlInlayHintsEnabled = obj.value(QStringLiteral("sqlInlayHintsEnabled")).toBool(target.sqlInlayHintsEnabled);
    if (obj.contains(QStringLiteral("sqlLintDisabledRules"))) {
        QStringList rules;
        const auto rv = obj.value(QStringLiteral("sqlLintDisabledRules"));
        if (rv.isArray()) {
            for (const auto &v : rv.toArray()) {
                const QString r = v.toString().trimmed();
                if (!r.isEmpty() && !rules.contains(r))
                    rules.append(r);
                if (rules.size() >= 128)
                    break;
            }
        } else if (rv.isString()) {
            for (const QString &part : rv.toString().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                const QString r = part.trimmed();
                if (!r.isEmpty() && !rules.contains(r))
                    rules.append(r);
            }
        }
        target.sqlLintDisabledRules = rules;
    }
    importEditorBehaviorSettings(obj, target);
    return true;
}

Qt::WindowStates normalizeRestoredWindowState(Qt::WindowStates savedState) {
    return savedState & ~Qt::WindowMinimized;
}

QString computePerUserInstanceLockKey(const QString &osUsername,
                                      const QString &dataDirectory) {
    const QString normalizedUser = osUsername.trimmed().toLower();
    const QString rawDir = dataDirectory.trimmed();
    const QString normalizedDir = rawDir.isEmpty() ? QStringLiteral(".") : QDir::cleanPath(rawDir).toLower();

    QString safeUser;
    safeUser.reserve(16);
    for (const QChar ch : normalizedUser) {
        if ((ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) ||
            (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) ||
            ch == QLatin1Char('_') || ch == QLatin1Char('-')) {
            safeUser.append(ch);
            if (safeUser.size() >= 16)
                break;
        }
    }
    if (safeUser.isEmpty())
        safeUser = QStringLiteral("default");

    const QByteArray payload = (normalizedUser + QLatin1Char('\0') + normalizedDir).toUtf8();
    const QString digest = QString::fromLatin1(
        QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex().left(24));
    return QStringLiteral("quesail-user-%1-%2").arg(safeUser, digest);
}

QStringList parseEditorFontFamilyChain(const QString &rawFontFamily) {
    QStringList out;
    QSet<QString> seenLower;
    const QStringList parts = rawFontFamily.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (QString item : parts) {
        if (out.size() >= 16)
            break;
        item = item.trimmed();
        if (item.size() >= 2 &&
            ((item.startsWith(QLatin1Char('\'')) && item.endsWith(QLatin1Char('\''))) ||
             (item.startsWith(QLatin1Char('"')) && item.endsWith(QLatin1Char('"'))))) {
            item = item.mid(1, item.size() - 2).trimmed();
        }
        if (item.isEmpty() || !validFontFamily(item))
            continue;
        const QString lower = item.toLower();
        if (seenLower.contains(lower))
            continue;
        seenLower.insert(lower);
        out.append(item);
    }
    return out;
}

quesail::AppLockPolicyConfig toAppLockPolicyConfig(const ApplicationSettings &settings) {
    quesail::AppLockPolicyConfig cfg;
    cfg.enabled = settings.appLockEnabled; cfg.lockOnColdStart = settings.appLockOnColdStart;
    cfg.biometricEnabled = settings.appLockBiometricEnabled; cfg.lockOnSystemSleep = settings.appLockOnSystemSleep;
    cfg.lockOnScreenLock = settings.appLockOnScreenLock; cfg.pauseMcp = settings.appLockPauseMcp;
    cfg.idleMinutes = qBound(1, settings.appLockIdleMinutes, 1440);
    cfg.passcodeSaltHex = settings.appLockSaltHex; cfg.passcodeHashHex = settings.appLockHashHex;
    return cfg;
}
void applyAppLockPolicyConfig(ApplicationSettings &settings, const quesail::AppLockPolicyConfig &cfg) {
    settings.appLockEnabled = cfg.enabled; settings.appLockOnColdStart = cfg.lockOnColdStart;
    settings.appLockBiometricEnabled = cfg.biometricEnabled; settings.appLockOnSystemSleep = cfg.lockOnSystemSleep;
    settings.appLockOnScreenLock = cfg.lockOnScreenLock; settings.appLockPauseMcp = cfg.pauseMcp;
    settings.appLockIdleMinutes = qBound(1, cfg.idleMinutes, 1440);
    settings.appLockSaltHex = cfg.passcodeSaltHex; settings.appLockHashHex = cfg.passcodeHashHex;
}
AppLockConfig configureAppLockPasscode(const QString &passcode, bool enabled, bool lockOnColdStart, int idleMinutes) {
    quesail::AppLockPolicyConfig base;
    base.enabled = enabled; base.lockOnColdStart = lockOnColdStart; base.idleMinutes = idleMinutes;
    const auto derived = quesail::configureMasterPasscode(passcode, base);
    return {derived.enabled, derived.lockOnColdStart, derived.biometricEnabled, derived.lockOnSystemSleep,
            derived.lockOnScreenLock, derived.pauseMcp, derived.idleMinutes, derived.passcodeSaltHex, derived.passcodeHashHex};
}
bool verifyAppLockPasscode(const AppLockConfig &c, const QString &candidatePasscode) {
    return quesail::verifyMasterPasscode({c.enabled, c.lockOnColdStart, c.biometricEnabled, c.lockOnSystemSleep,
                                          c.lockOnScreenLock, c.pauseMcp, c.idleMinutes, c.passcodeSaltHex, c.passcodeHashHex},
                                         candidatePasscode);
}
bool shouldTriggerIdleScreenLock(const AppLockConfig &c, qint64 idleSeconds, bool isLockedAlready) {
    return quesail::shouldTriggerAppIdleLock({c.enabled, c.lockOnColdStart, c.biometricEnabled, c.lockOnSystemSleep,
                                              c.lockOnScreenLock, c.pauseMcp, c.idleMinutes, c.passcodeSaltHex, c.passcodeHashHex},
                                             idleSeconds, isLockedAlready);
}

QSize clampDialogSizeToMonitor(const QSize &requestedSize,
                               const QRect &availableMonitorGeometry,
                               const QSize &minSize) {
    if (!availableMonitorGeometry.isValid() || availableMonitorGeometry.isEmpty())
        return requestedSize;
    const int maxW = qMax(1, availableMonitorGeometry.width());
    const int maxH = qMax(1, availableMonitorGeometry.height());
    const int effMinW = qMin(qMax(1, minSize.width()), maxW);
    const int effMinH = qMin(qMax(1, minSize.height()), maxH);
    const int w = qBound(effMinW, requestedSize.width(), maxW);
    const int h = qBound(effMinH, requestedSize.height(), maxH);
    return QSize(w, h);
}

QVector<PreferenceSearchEntry> filterPreferenceEntries(const QVector<PreferenceSearchEntry> &entries,
                                                       const QString &query) {
    const QString q = query.trimmed();
    if (q.isEmpty())
        return entries;
    QVector<PreferenceSearchEntry> matched;
    for (const PreferenceSearchEntry &e : entries) {
        bool hit = e.key.contains(q, Qt::CaseInsensitive) ||
                   e.section.contains(q, Qt::CaseInsensitive) ||
                   e.label.contains(q, Qt::CaseInsensitive);
        if (!hit) {
            for (const QString &kw : e.keywords) {
                if (kw.contains(q, Qt::CaseInsensitive)) {
                    hit = true;
                    break;
                }
            }
        }
        if (hit)
            matched.append(e);
    }
    return matched;
}

int clampReadableUiFontSizePt(int requestedPt) {
    return qBound(9, requestedPt, 36);
}

QVector<PreferenceSearchEntry> buildBuiltinPreferenceSearchCatalog() {
    return {
        {QStringLiteral("editor.font"), QStringLiteral("Editor"), QStringLiteral("SQL Editor Font & Size"),
         {QStringLiteral("font"), QStringLiteral("size"), QStringLiteral("lineSpacing"), QStringLiteral("indent")}},
        {QStringLiteral("grid.display"), QStringLiteral("Grid"), QStringLiteral("Result Grid Display & Whitespace"),
         {QStringLiteral("whitespace"), QStringLiteral("spaces"), QStringLiteral("tabs"), QStringLiteral("wrap"),
          QStringLiteral("font"), QStringLiteral("null"), QStringLiteral("compact"), QStringLiteral("header")}},
        {QStringLiteral("appearance.theme"), QStringLiteral("Appearance"), QStringLiteral("Theme & High Contrast"),
         {QStringLiteral("theme"), QStringLiteral("dark"), QStringLiteral("light"), QStringLiteral("contrast")}},
        {QStringLiteral("appearance.uiFont"), QStringLiteral("Appearance"), QStringLiteral("UI Font & Size"),
         {QStringLiteral("ui"), QStringLiteral("font"), QStringLiteral("size"), QStringLiteral("inter"), QStringLiteral("xihai")}},
        {QStringLiteral("ai.features"), QStringLiteral("AI Assistant"), QStringLiteral("AI Assistant Toggle"),
         {QStringLiteral("ai"), QStringLiteral("assistant"), QStringLiteral("llm")}},
    };
}

QString normalizeRestoreNavigationState(const QString &value) {
    const QString v = value.trimmed().toLower();
    if (v == QLatin1String("off") || v == QLatin1String("groups") || v == QLatin1String("full"))
        return v;
    return QStringLiteral("groups");
}

QSize resolveDefaultMainWindowSize(const QRect &availableScreenGeometry) {
    if (!availableScreenGeometry.isValid() || availableScreenGeometry.width() <= 0 ||
        availableScreenGeometry.height() <= 0) {
        return QSize(1280, 820);
    }
    const int targetW = qBound(1024, (availableScreenGeometry.width() * 82) / 100, availableScreenGeometry.width());
    const int targetH = qBound(680, (availableScreenGeometry.height() * 84) / 100, availableScreenGeometry.height());
    return QSize(targetW, targetH);
}
