#include "application_settings.hpp"
#include "quesail/local_store.hpp"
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
        if (themeStr == QLatin1String("dark"))
            s.themeMode = QStringLiteral("dark");
        else if (themeStr == QLatin1String("system") || themeStr == QLatin1String("auto"))
            s.themeMode = QStringLiteral("system");
        else
            s.themeMode = QStringLiteral("light");
    }
    s.uiLanguage = root.value("uiLanguage").toString(QStringLiteral("zh_CN"));
    s.keymapPreset = root.value("keymapPreset").toString(QStringLiteral("default"));
    s.recordQueryHistory = flag("recordQueryHistory", true);
    s.piiMaskingEnabled = flag("piiMaskingEnabled", false);
    s.prodDefaultReadOnly = flag("prodDefaultReadOnly", true);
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
    s.defaultQueryRunCurrent = flag("defaultQueryRunCurrent", false);
    s.confirmBeforeExit = flag("confirmBeforeExit", false);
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
            s.fileAssociations.associateSqlite = assoc.value("sqlite").toBool(s.fileAssociations.associateSqlite);
            s.fileAssociations.associateDuckDb = assoc.value("duckdb").toBool(s.fileAssociations.associateDuckDb);
            s.fileAssociations.associateCsv = assoc.value("csv").toBool(s.fileAssociations.associateCsv);
            s.fileAssociations.associateParquet = assoc.value("parquet").toBool(s.fileAssociations.associateParquet);
        }
    }
    s.restoreWorkspace = flag("restoreWorkspace", true);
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
    s.editorWordWrap = flag("editorWordWrap", false);
    s.formatSqlOnSave = flag("formatSqlOnSave", false);
    s.autoReloadExternalScripts = flag("autoReloadExternalScripts", false);
    s.advanceCursorOnLineComment = flag("advanceCursorOnLineComment", false);
    s.showResultTabTooltips = flag("showResultTabTooltips", true);
    s.showIndentGuides = flag("showIndentGuides", true);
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
    {
        static const QRegularExpression kTzRe(
            QStringLiteral("^(?:System|UTC|GMT|[A-Za-z_]+(?:/[A-Za-z0-9_+.-]+){1,2}|(?:UTC|GMT)[+-](?:0\\d|1\\d|2[0-3]):[0-5]\\d)$"),
            QRegularExpression::CaseInsensitiveOption);
        const QString tz = root.value(QStringLiteral("displayTimezone")).toString(QStringLiteral("System")).trimmed();
        s.displayTimezone = kTzRe.match(tz).hasMatch() ? tz : QStringLiteral("System");
    }
    s.defaultTablePageSize = number("defaultTablePageSize", 100, 10, 10000);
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
    s.completionAcceptOnEnter = flag("completionAcceptOnEnter", true);
    s.completionQualifyWithAlias = flag("completionQualifyWithAlias", false);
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
        s.formatting = quesail::sql::compiler::parseFormatStyle(format.toString().toStdString());
    }
    return s;
}
void saveApplicationSettings(const QString &path, const ApplicationSettings &s) {
    auto format = quesail::sql::compiler::dumpFormatStyle(s.formatting);
    quesail::sql::compiler::parseFormatStyle(format);
    if (s.queryStatementLimit < 1 || s.queryStatementLimit > quesail::sql::maxQueryStatements ||
        s.sqlFileStatementLimit < 1 || s.sqlFileStatementLimit > quesail::maxSqlFileStatements)
        throw std::runtime_error("SQL 语句数量上限超出范围");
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
                     {"restoreWorkspace", s.restoreWorkspace},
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
                     {"defaultQueryRunCurrent", s.defaultQueryRunCurrent},
                     {"confirmBeforeExit", s.confirmBeforeExit},
                     {"damengVarcharUnit", s.damengVarcharUnit},
                     {"dataEditorInitialFocus", s.dataEditorInitialFocus},
                     {"multiResultLayout", s.multiResultLayout},
                     {"querySplitLayout", s.querySplitLayout},
                     {"fileAssociations", QJsonObject{
                         {"sql", s.fileAssociations.associateSql},
                         {"sqlite", s.fileAssociations.associateSqlite},
                         {"duckdb", s.fileAssociations.associateDuckDb},
                         {"csv", s.fileAssociations.associateCsv},
                         {"parquet", s.fileAssociations.associateParquet},
                     }},
                     {"sshDefaults", quesail::sshSessionOptionsJson(s.sshDefaults)},
                     {"sshCursorStyle", int(s.sshCursorStyle)},
                     {"sshCursorBlink", s.sshCursorBlink},
                     {"exportDirectory", s.exportDirectory},
                     {"themeMode", (s.themeMode == QLatin1String("dark") || s.themeMode == QLatin1String("system")) ? s.themeMode : QStringLiteral("light")},
                     {"uiLanguage", s.uiLanguage},
                     {"keymapPreset", s.keymapPreset},
                     {"recordQueryHistory", s.recordQueryHistory},
                     {"piiMaskingEnabled", s.piiMaskingEnabled},
                     {"prodDefaultReadOnly", s.prodDefaultReadOnly},
                     {"automaticUpdateCheck", s.automaticUpdateCheck},
                     {"editorWordWrap", s.editorWordWrap},
                     {"formatSqlOnSave", s.formatSqlOnSave},
                     {"autoReloadExternalScripts", s.autoReloadExternalScripts},
                     {"advanceCursorOnLineComment", s.advanceCursorOnLineComment},
                     {"showResultTabTooltips", s.showResultTabTooltips},
                     {"showIndentGuides", s.showIndentGuides},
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
                     {"displayTimezone", s.displayTimezone.trimmed().isEmpty() ? QStringLiteral("System") : s.displayTimezone.trimmed()},
                     {"defaultTablePageSize", qBound(10, s.defaultTablePageSize, 10000)},
                     {"gridFontFamily", s.gridFontFamily.trimmed()},
                     {"gridFontSize", s.gridFontSize},
                     {"lastExportFormat", s.lastExportFormat},
                     {"appLockEnabled", s.appLockEnabled},
                     {"appLockOnColdStart", s.appLockOnColdStart},
                     {"appLockIdleMinutes", s.appLockIdleMinutes},
                     {"appLockSaltHex", s.appLockSaltHex},
                     {"appLockHashHex", s.appLockHashHex},
                     {"resultsBeside", s.resultsBeside},
                     {"autoMetadata", s.autoMetadata},
                     {"editorCompletion", s.editorCompletion},
                     {"completionAcceptOnEnter", s.completionAcceptOnEnter},
                     {"completionQualifyWithAlias", s.completionQualifyWithAlias},
                     {"completionPrefixOnly", s.completionPrefixOnly},
                     {"completionMinPrefix", s.completionMinPrefix},
                     {"completionTriggerDelayMs", s.completionTriggerDelayMs},
                     {"editorLineSpacing", s.editorLineSpacing},
                     {"completionBehaviorVersion", 2},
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
                     {"formatting", QString::fromStdString(format)}};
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
    obj.insert(QStringLiteral("editorFontSize"), settings.editorFontSize);
    obj.insert(QStringLiteral("editorIndentWidth"), settings.editorIndentWidth);
    obj.insert(QStringLiteral("editorLineSpacing"), settings.editorLineSpacing);
    obj.insert(QStringLiteral("queryRowLimit"), settings.queryRowLimit);
    obj.insert(QStringLiteral("defaultQueryRunCurrent"), settings.defaultQueryRunCurrent);
    obj.insert(QStringLiteral("confirmBeforeExit"), settings.confirmBeforeExit);
    obj.insert(QStringLiteral("dataEditorInitialFocus"), settings.dataEditorInitialFocus);
    obj.insert(QStringLiteral("multiResultLayout"), settings.multiResultLayout);
    obj.insert(QStringLiteral("querySplitLayout"), settings.querySplitLayout);
    obj.insert(QStringLiteral("damengVarcharUnit"), settings.damengVarcharUnit);
    obj.insert(QStringLiteral("minimalSqlIdentifierQuoting"), settings.minimalSqlIdentifierQuoting);
    obj.insert(QStringLiteral("showGridColumnComments"), settings.showGridColumnComments);
    obj.insert(QStringLiteral("formatSqlOnSave"), settings.formatSqlOnSave);
    obj.insert(QStringLiteral("autoReloadExternalScripts"), settings.autoReloadExternalScripts);
    obj.insert(QStringLiteral("advanceCursorOnLineComment"), settings.advanceCursorOnLineComment);
    obj.insert(QStringLiteral("showResultTabTooltips"), settings.showResultTabTooltips);
    obj.insert(QStringLiteral("showIndentGuides"), settings.showIndentGuides);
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
    obj.insert(QStringLiteral("displayTimezone"), settings.displayTimezone.trimmed().isEmpty() ? QStringLiteral("System") : settings.displayTimezone.trimmed());
    obj.insert(QStringLiteral("defaultTablePageSize"), qBound(10, settings.defaultTablePageSize, 10000));
    obj.insert(QStringLiteral("gridFontFamily"), settings.gridFontFamily.trimmed());
    obj.insert(QStringLiteral("gridFontSize"), qBound(8, settings.gridFontSize, 24));
    obj.insert(QStringLiteral("lastExportFormat"), settings.lastExportFormat);
    obj.insert(QStringLiteral("appLockEnabled"), settings.appLockEnabled);
    obj.insert(QStringLiteral("appLockOnColdStart"), settings.appLockOnColdStart);
    obj.insert(QStringLiteral("appLockIdleMinutes"), settings.appLockIdleMinutes);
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
        if (k.contains(QStringLiteral("password")) || k.contains(QStringLiteral("secret")) ||
            k.contains(QStringLiteral("apikey")) || k.contains(QStringLiteral("token"))) {
            if (errorReason)
                *errorReason = QStringLiteral("Settings bundle must not contain credentials or tokens.");
            return false;
        }
    }

    if (obj.contains(QStringLiteral("theme"))) {
        const QString t = obj.value(QStringLiteral("theme")).toString().trimmed().toLower();
        if (t == QLatin1String("light") || t == QLatin1String("dark") || t == QLatin1String("system"))
            target.themeMode = t;
    }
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
    if (obj.contains(QStringLiteral("formatSqlOnSave")))
        target.formatSqlOnSave = obj.value(QStringLiteral("formatSqlOnSave")).toBool(target.formatSqlOnSave);
    if (obj.contains(QStringLiteral("autoReloadExternalScripts")))
        target.autoReloadExternalScripts = obj.value(QStringLiteral("autoReloadExternalScripts")).toBool(target.autoReloadExternalScripts);
    if (obj.contains(QStringLiteral("advanceCursorOnLineComment")))
        target.advanceCursorOnLineComment = obj.value(QStringLiteral("advanceCursorOnLineComment")).toBool(target.advanceCursorOnLineComment);
    if (obj.contains(QStringLiteral("showResultTabTooltips")))
        target.showResultTabTooltips = obj.value(QStringLiteral("showResultTabTooltips")).toBool(target.showResultTabTooltips);
    if (obj.contains(QStringLiteral("showIndentGuides")))
        target.showIndentGuides = obj.value(QStringLiteral("showIndentGuides")).toBool(target.showIndentGuides);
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
    if (obj.contains(QStringLiteral("appLockIdleMinutes")))
        target.appLockIdleMinutes = qBound(1, obj.value(QStringLiteral("appLockIdleMinutes")).toInt(target.appLockIdleMinutes), 1440);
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

namespace {
QByteArray deriveAppLockDigest(const QByteArray &saltBytes, const QString &passcode) {
    QByteArray current = saltBytes + QByteArrayLiteral(":") + passcode.toUtf8();
    for (int iter = 0; iter < 10000; ++iter) {
        current = QCryptographicHash::hash(current + QByteArrayLiteral(":") + passcode.toUtf8(),
                                         QCryptographicHash::Sha256);
    }
    return current;
}
} // namespace

AppLockConfig configureAppLockPasscode(const QString &passcode,
                                       bool enabled,
                                       bool lockOnColdStart,
                                       int idleMinutes) {
    AppLockConfig cfg;
    cfg.idleMinutes = qBound(1, idleMinutes, 1440);
    if (!enabled || passcode.trimmed().isEmpty()) {
        cfg.enabled = false;
        cfg.lockOnColdStart = false;
        return cfg;
    }

    QByteArray salt(16, Qt::Uninitialized);
    for (int i = 0; i < 4; ++i) {
        const quint32 r = QRandomGenerator::global()->generate();
        salt[i * 4 + 0] = char((r >> 24) & 0xFF);
        salt[i * 4 + 1] = char((r >> 16) & 0xFF);
        salt[i * 4 + 2] = char((r >> 8) & 0xFF);
        salt[i * 4 + 3] = char(r & 0xFF);
    }

    const QByteArray digest = deriveAppLockDigest(salt, passcode);
    cfg.enabled = true;
    cfg.lockOnColdStart = lockOnColdStart;
    cfg.passcodeSaltHex = QString::fromLatin1(salt.toHex());
    cfg.passcodeHashHex = QString::fromLatin1(digest.toHex());
    return cfg;
}

bool verifyAppLockPasscode(const AppLockConfig &config, const QString &candidatePasscode) {
    if (config.passcodeSaltHex.isEmpty() || config.passcodeHashHex.isEmpty())
        return false;
    const QByteArray salt = QByteArray::fromHex(config.passcodeSaltHex.toLatin1());
    const QByteArray expected = QByteArray::fromHex(config.passcodeHashHex.toLatin1());
    if (salt.isEmpty() || expected.size() != 32)
        return false;
    const QByteArray actual = deriveAppLockDigest(salt, candidatePasscode);
    if (actual.size() != expected.size())
        return false;
    unsigned char diff = 0;
    for (int i = 0; i < expected.size(); ++i)
        diff |= static_cast<unsigned char>(actual.at(i) ^ expected.at(i));
    return diff == 0;
}

bool shouldTriggerIdleScreenLock(const AppLockConfig &config,
                                 qint64 idleSeconds,
                                 bool isLockedAlready) {
    if (!config.enabled || isLockedAlready || config.passcodeHashHex.isEmpty())
        return false;
    const qint64 thresholdSeconds = qint64(qBound(1, config.idleMinutes, 1440)) * 60;
    return idleSeconds >= thresholdSeconds;
}
