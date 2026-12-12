#include "quesail/i18n.hpp"

#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {

constexpr int kMaxTranslationJsonBytes = 8 * 1024 * 1024;
constexpr int kMaxCustomTranslationEntries = 50000;

QMutex &translationMutex() {
    static QMutex mutex;
    return mutex;
}

QHash<QString, QString> &customTranslationsStorage() {
    static QHash<QString, QString> overrides;
    return overrides;
}

const QHash<QString, QString> &builtinTranslations() {
    static const QHash<QString, QString> dict = {
        // Core menus
        {QStringLiteral("文件"), QStringLiteral("File")},
        {QStringLiteral("编辑"), QStringLiteral("Edit")},
        {QStringLiteral("视图"), QStringLiteral("View")},
        {QStringLiteral("连接"), QStringLiteral("Connections")},
        {QStringLiteral("表"), QStringLiteral("Table")},
        {QStringLiteral("查询"), QStringLiteral("Query")},
        {QStringLiteral("工具"), QStringLiteral("Tools")},
        {QStringLiteral("建模"), QStringLiteral("Modeling")},
        {QStringLiteral("帮助"), QStringLiteral("Help")},
        {QStringLiteral("新建连接"), QStringLiteral("New Connection")},
        {QStringLiteral("新建连接分组"), QStringLiteral("New Connection Group")},
        {QStringLiteral("导入连接"), QStringLiteral("Import Connections")},
        {QStringLiteral("导入第三方连接"), QStringLiteral("Import Third-Party Connections")},
        {QStringLiteral("导出连接"), QStringLiteral("Export Connections")},
        {QStringLiteral("团队工作区同步"), QStringLiteral("Team Workspace Sync")},
        {QStringLiteral("打开新实例"), QStringLiteral("New Window")},
        {QStringLiteral("新建查询"), QStringLiteral("New Query")},
        {QStringLiteral("打开 SQL 文件"), QStringLiteral("Open SQL File")},
        {QStringLiteral("保存"), QStringLiteral("Save")},
        {QStringLiteral("SQL 另存为"), QStringLiteral("Save SQL As")},
        {QStringLiteral("导出查询结果"), QStringLiteral("Export Query Result")},
        {QStringLiteral("关闭窗口"), QStringLiteral("Close Window")},
        {QStringLiteral("关闭标签"), QStringLiteral("Close Tab")},
        {QStringLiteral("退出"), QStringLiteral("Exit")},
        {QStringLiteral("撤销"), QStringLiteral("Undo")},
        {QStringLiteral("重做"), QStringLiteral("Redo")},
        {QStringLiteral("剪切"), QStringLiteral("Cut")},
        {QStringLiteral("复制"), QStringLiteral("Copy")},
        {QStringLiteral("粘贴"), QStringLiteral("Paste")},
        {QStringLiteral("查找"), QStringLiteral("Find")},
        {QStringLiteral("替换"), QStringLiteral("Replace")},
        {QStringLiteral("查找下一个"), QStringLiteral("Find Next")},
        {QStringLiteral("查找上一个"), QStringLiteral("Find Previous")},
        {QStringLiteral("增加缩进"), QStringLiteral("Increase Indent")},
        {QStringLiteral("减少缩进"), QStringLiteral("Decrease Indent")},
        {QStringLiteral("切换行注释"), QStringLiteral("Toggle Line Comment")},
        {QStringLiteral("转到行"), QStringLiteral("Go to Line")},
        {QStringLiteral("补全 SQL"), QStringLiteral("Complete SQL")},
        {QStringLiteral("连接资源"), QStringLiteral("Connection Explorer")},
        {QStringLiteral("刷新选中对象"), QStringLiteral("Refresh Selected Object")},
        {QStringLiteral("深色主题"), QStringLiteral("Dark Theme")},
        {QStringLiteral("快速连接 SSH"), QStringLiteral("Quick SSH Connect")},
        {QStringLiteral("导入 OpenSSH 配置"), QStringLiteral("Import OpenSSH Config")},
        {QStringLiteral("打开连接"), QStringLiteral("Open Connection")},
        {QStringLiteral("编辑连接"), QStringLiteral("Edit Connection")},
        {QStringLiteral("关闭连接"), QStringLiteral("Close Connection")},
        {QStringLiteral("重命名"), QStringLiteral("Rename")},
        {QStringLiteral("删除连接"), QStringLiteral("Delete Connection")},
        {QStringLiteral("新建表"), QStringLiteral("New Table")},
        {QStringLiteral("修改表"), QStringLiteral("Alter Table")},
        {QStringLiteral("新建 ER 模型"), QStringLiteral("New ER Model")},
        {QStringLiteral("打开 ER 模型"), QStringLiteral("Open ER Model")},
        {QStringLiteral("从数据库逆向导入"), QStringLiteral("Reverse Engineer from Database")},

        // Toolbar & common buttons
        {QStringLiteral("运行"), QStringLiteral("Run")},
        {QStringLiteral("停止"), QStringLiteral("Stop")},
        {QStringLiteral("格式化"), QStringLiteral("Format")},
        {QStringLiteral("刷新"), QStringLiteral("Refresh")},
        {QStringLiteral("导出"), QStringLiteral("Export")},
        {QStringLiteral("导入"), QStringLiteral("Import")},
        {QStringLiteral("确定"), QStringLiteral("OK")},
        {QStringLiteral("取消"), QStringLiteral("Cancel")},
        {QStringLiteral("应用"), QStringLiteral("Apply")},
        {QStringLiteral("关闭"), QStringLiteral("Close")},
        {QStringLiteral("删除"), QStringLiteral("Delete")},
        {QStringLiteral("添加"), QStringLiteral("Add")},
        {QStringLiteral("新建"), QStringLiteral("New")},
        {QStringLiteral("重置"), QStringLiteral("Reset")},
        {QStringLiteral("筛选"), QStringLiteral("Filter")},
        {QStringLiteral("搜索"), QStringLiteral("Search")},
        {QStringLiteral("清除"), QStringLiteral("Clear")},
        {QStringLiteral("详情"), QStringLiteral("Details")},
        {QStringLiteral("预览"), QStringLiteral("Preview")},
        {QStringLiteral("复制 SQL"), QStringLiteral("Copy SQL")},
        {QStringLiteral("执行"), QStringLiteral("Execute")},
        {QStringLiteral("提交"), QStringLiteral("Commit")},
        {QStringLiteral("回滚"), QStringLiteral("Rollback")},
        {QStringLiteral("自动提交"), QStringLiteral("Auto-Commit")},
        {QStringLiteral("首选项"), QStringLiteral("Preferences")},
        {QStringLiteral("设置"), QStringLiteral("Settings")},

        // Status messages
        {QStringLiteral("就绪"), QStringLiteral("Ready")},
        {QStringLiteral("正在连接"), QStringLiteral("Connecting")},
        {QStringLiteral("连接已关闭"), QStringLiteral("Connection closed")},
        {QStringLiteral("正在关闭连接…"), QStringLiteral("Closing connection…")},
        {QStringLiteral("正在加载…"), QStringLiteral("Loading…")},
        {QStringLiteral("正在执行"), QStringLiteral("Executing")},
        {QStringLiteral("查询完成"), QStringLiteral("Query completed")},
        {QStringLiteral("查询已取消"), QStringLiteral("Query cancelled")},
        {QStringLiteral("设置已保存"), QStringLiteral("Settings saved")},
        {QStringLiteral("表结构已就绪"), QStringLiteral("Table schema ready")},
        {QStringLiteral("对象已保存"), QStringLiteral("Object saved")},
        {QStringLiteral("对象已删除"), QStringLiteral("Object deleted")},
        {QStringLiteral("删除失败"), QStringLiteral("Delete failed")},
        {QStringLiteral("已格式化 JSON"), QStringLiteral("JSON formatted")},
        {QStringLiteral("请等待当前操作完成"), QStringLiteral("Please wait for the current operation to finish")},

        // Connection configuration
        {QStringLiteral("连接名称"), QStringLiteral("Connection Name")},
        {QStringLiteral("主机"), QStringLiteral("Host")},
        {QStringLiteral("端口"), QStringLiteral("Port")},
        {QStringLiteral("数据库"), QStringLiteral("Database")},
        {QStringLiteral("用户名"), QStringLiteral("Username")},
        {QStringLiteral("密码"), QStringLiteral("Password")},
        {QStringLiteral("只读模式"), QStringLiteral("Read-Only Mode")},
        {QStringLiteral("测试连接"), QStringLiteral("Test Connection")},
        {QStringLiteral("连接成功"), QStringLiteral("Connection succeeded")},
        {QStringLiteral("连接失败"), QStringLiteral("Connection failed")},
        {QStringLiteral("SSH 隧道"), QStringLiteral("SSH Tunnel")},
        {QStringLiteral("SSL/TLS"), QStringLiteral("SSL/TLS")},
        {QStringLiteral("凭据来源"), QStringLiteral("Credential Source")},
        {QStringLiteral("保存密码"), QStringLiteral("Save Password")},
        {QStringLiteral("环境标签"), QStringLiteral("Environment")},
        {QStringLiteral("开发"), QStringLiteral("Development")},
        {QStringLiteral("测试"), QStringLiteral("Testing")},
        {QStringLiteral("预发"), QStringLiteral("Staging")},
        {QStringLiteral("生产"), QStringLiteral("Production")},
        {QStringLiteral("驱动与运行时"), QStringLiteral("Drivers & Runtime")},

        // Query, result grid & FK navigation
        {QStringLiteral("查询库"), QStringLiteral("Query Library")},
        {QStringLiteral("保存到查询库"), QStringLiteral("Save to Query Library")},
        {QStringLiteral("将选中 SQL 另存为片段"), QStringLiteral("Save Selection as Snippet")},
        {QStringLiteral("插入片段引用"), QStringLiteral("Insert Snippet Reference")},
        {QStringLiteral("解释当前语句"), QStringLiteral("Explain Statement")},
        {QStringLiteral("停止当前查询"), QStringLiteral("Stop Current Query")},
        {QStringLiteral("转换 SQL"), QStringLiteral("Convert SQL")},
        {QStringLiteral("本地优化"), QStringLiteral("Local Optimize")},
        {QStringLiteral("格式化 SQL"), QStringLiteral("Format SQL")},
        {QStringLiteral("AI 助手"), QStringLiteral("AI Assistant")},
        {QStringLiteral("发送 SQL 选区给 AI"), QStringLiteral("Send SQL Selection to AI")},
        {QStringLiteral("查询结果"), QStringLiteral("Query Results")},
        {QStringLiteral("执行计划"), QStringLiteral("Execution Plan")},
        {QStringLiteral("消息"), QStringLiteral("Messages")},
        {QStringLiteral("受影响行数"), QStringLiteral("Affected Rows")},
        {QStringLiteral("耗时"), QStringLiteral("Elapsed")},
        {QStringLiteral("仅选中语句"), QStringLiteral("Selected Statement Only")},
        {QStringLiteral("快速筛选"), QStringLiteral("Quick Filter")},
        {QStringLiteral("单元格预览"), QStringLiteral("Cell Inspector")},
        {QStringLiteral("选区统计"), QStringLiteral("Selection Summary")},
        {QStringLiteral("外键导航"), QStringLiteral("Foreign Key Navigation")},
        {QStringLiteral("跳转到引用行"), QStringLiteral("Jump to Referenced Row")},
        {QStringLiteral("查看引用此行"), QStringLiteral("View Referencing Rows")},
        {QStringLiteral("暂无关联外键"), QStringLiteral("No Foreign Key References")},
        {QStringLiteral("复制为 INSERT"), QStringLiteral("Copy as INSERT")},
        {QStringLiteral("复制为 JSON"), QStringLiteral("Copy as JSON")},
        {QStringLiteral("复制为 CSV"), QStringLiteral("Copy as CSV")},

        // Schema & data compare
        {QStringLiteral("结构比对"), QStringLiteral("Schema Compare")},
        {QStringLiteral("数据比对"), QStringLiteral("Data Compare")},
        {QStringLiteral("源连接"), QStringLiteral("Source Connection")},
        {QStringLiteral("目标连接"), QStringLiteral("Target Connection")},
        {QStringLiteral("开始比对"), QStringLiteral("Start Compare")},
        {QStringLiteral("生成同步脚本"), QStringLiteral("Generate Sync Script")},
        {QStringLiteral("仅显示差异"), QStringLiteral("Differences Only")},
        {QStringLiteral("结构一致"), QStringLiteral("Schemas Match")},
        {QStringLiteral("数据一致"), QStringLiteral("Data Matches")},

        // Data transfer & import
        {QStringLiteral("跨库迁移"), QStringLiteral("Data Transfer")},
        {QStringLiteral("数据导入向导"), QStringLiteral("Data Import Wizard")},
        {QStringLiteral("对象映射"), QStringLiteral("Object Mapping")},
        {QStringLiteral("批量大小"), QStringLiteral("Batch Size")},
        {QStringLiteral("冲突策略"), QStringLiteral("Conflict Strategy")},
        {QStringLiteral("开始迁移"), QStringLiteral("Start Transfer")},
        {QStringLiteral("迁移完成"), QStringLiteral("Transfer Completed")},

        // Query history
        {QStringLiteral("执行历史"), QStringLiteral("Query History")},
        {QStringLiteral("清空历史"), QStringLiteral("Clear History")},
        {QStringLiteral("重新执行"), QStringLiteral("Re-run")},
        {QStringLiteral("收藏语句"), QStringLiteral("Starred Queries")},

        // Monitoring
        {QStringLiteral("数据库监控"), QStringLiteral("Database Monitor")},
        {QStringLiteral("内存监控"), QStringLiteral("Memory Monitor")},
        {QStringLiteral("活跃会话"), QStringLiteral("Active Sessions")},
        {QStringLiteral("锁等待"), QStringLiteral("Lock Waits")},
        {QStringLiteral("慢查询"), QStringLiteral("Slow Queries")},
        {QStringLiteral("终止会话"), QStringLiteral("Terminate Session")},
        {QStringLiteral("自动刷新"), QStringLiteral("Auto Refresh")},

        // Analytics & PII masking
        {QStringLiteral("本地文件分析"), QStringLiteral("Local File Analytics")},
        {QStringLiteral("敏感数据脱敏规则"), QStringLiteral("PII Masking Rules")},
        {QStringLiteral("数据预览"), QStringLiteral("Data Preview")},
        {QStringLiteral("列分布"), QStringLiteral("Column Distribution")},

        // Lineage & plan comparison
        {QStringLiteral("血缘与计划对比"), QStringLiteral("Lineage & Plan Diff")},
        {QStringLiteral("列级血缘"), QStringLiteral("Column Lineage")},
        {QStringLiteral("计划对比"), QStringLiteral("Plan Diff")},
        {QStringLiteral("基准计划"), QStringLiteral("Baseline Plan")},
        {QStringLiteral("当前计划"), QStringLiteral("Current Plan")},

        // Federated query
        {QStringLiteral("跨库联邦查询"), QStringLiteral("Federated Query")},
        {QStringLiteral("联邦数据源"), QStringLiteral("Federated Sources")},
        {QStringLiteral("执行联邦查询"), QStringLiteral("Execute Federated Query")},
        {QStringLiteral("注册数据源"), QStringLiteral("Register Source")},

        // BI & Visual Query Builder
        {QStringLiteral("BI 看板"), QStringLiteral("BI Dashboard")},
        {QStringLiteral("可视化查询构建"), QStringLiteral("Visual Query Builder")},
        {QStringLiteral("新建看板"), QStringLiteral("New Dashboard")},
        {QStringLiteral("添加图表"), QStringLiteral("Add Chart")},
        {QStringLiteral("导出看板"), QStringLiteral("Export Dashboard")},
        {QStringLiteral("生成 SQL"), QStringLiteral("Generate SQL")},

        // Automation
        {QStringLiteral("自动化批处理"), QStringLiteral("Automation Pipeline")},
        {QStringLiteral("新建任务"), QStringLiteral("New Job")},
        {QStringLiteral("执行任务"), QStringLiteral("Run Job")},
        {QStringLiteral("任务步骤"), QStringLiteral("Job Steps")},
        {QStringLiteral("调度计划"), QStringLiteral("Schedule")},
        {QStringLiteral("运行日志"), QStringLiteral("Execution Log")},

        // Team sync
        {QStringLiteral("同步配置"), QStringLiteral("Sync Profile")},
        {QStringLiteral("导入团队配置"), QStringLiteral("Import Team Config")},
        {QStringLiteral("导出团队配置"), QStringLiteral("Export Team Config")},
        {QStringLiteral("同步预览"), QStringLiteral("Sync Preview")},

        // Plugins, ops & language settings
        {QStringLiteral("插件管理"), QStringLiteral("Plugin Manager")},
        {QStringLiteral("安装插件"), QStringLiteral("Install Plugin")},
        {QStringLiteral("启用插件"), QStringLiteral("Enable Plugin")},
        {QStringLiteral("卸载插件"), QStringLiteral("Uninstall Plugin")},
        {QStringLiteral("对象存储管理"), QStringLiteral("Object Storage")},
        {QStringLiteral("服务器运维与集群"), QStringLiteral("Server Ops & Cluster")},
        {QStringLiteral("服务器管理与集群"), QStringLiteral("Server Ops & Cluster")},
        {QStringLiteral("通信工具"), QStringLiteral("Communication Tools")},
        {QStringLiteral("通信调试"), QStringLiteral("Communication Debugger")},
        {QStringLiteral("界面语言"), QStringLiteral("UI Language")},
        {QStringLiteral("简体中文"), QStringLiteral("Simplified Chinese")},
        {QStringLiteral("英文"), QStringLiteral("English")},
        {QStringLiteral("导出翻译词典"), QStringLiteral("Export Translation JSON")},
        {QStringLiteral("导入自定义翻译"), QStringLiteral("Import Custom Translations")},
    };
    return dict;
}

} // namespace

QString uiLanguageKey(UiLanguage lang) {
    switch (lang) {
    case UiLanguage::ZhCn:
        return QStringLiteral("zh_CN");
    case UiLanguage::EnUs:
        return QStringLiteral("en_US");
    }
    return QStringLiteral("zh_CN");
}

UiLanguage uiLanguageFromKey(const QString &key) {
    const QString normalized = key.trimmed().toLower();
    if (normalized == QLatin1String("en_us") ||
        normalized == QLatin1String("en-us") ||
        normalized == QLatin1String("en") ||
        normalized == QLatin1String("english")) {
        return UiLanguage::EnUs;
    }
    return UiLanguage::ZhCn;
}

QString uiLanguageLabel(UiLanguage lang) {
    switch (lang) {
    case UiLanguage::ZhCn:
        return QStringLiteral("简体中文");
    case UiLanguage::EnUs:
        return QStringLiteral("English");
    }
    return QStringLiteral("简体中文");
}

UiLanguage &currentUiLanguageStorage() {
    static UiLanguage storage = UiLanguage::ZhCn;
    return storage;
}

UiLanguage currentUiLanguage() {
    return currentUiLanguageStorage();
}

void setCurrentUiLanguage(UiLanguage lang) {
    currentUiLanguageStorage() = lang;
}

QString trText(const QString &zhCnText, UiLanguage lang) {
    if (lang == UiLanguage::ZhCn || zhCnText.isEmpty())
        return zhCnText;

    {
        QMutexLocker locker(&translationMutex());
        const auto &custom = customTranslationsStorage();
        const auto it = custom.constFind(zhCnText);
        if (it != custom.constEnd() && !it.value().isEmpty())
            return it.value();
    }

    const auto &builtin = builtinTranslations();
    const auto it = builtin.constFind(zhCnText);
    if (it != builtin.constEnd() && !it.value().isEmpty())
        return it.value();

    return zhCnText;
}

QStringList availableTranslationKeys() {
    QSet<QString> keySet;
    const auto &builtin = builtinTranslations();
    for (auto it = builtin.constBegin(); it != builtin.constEnd(); ++it)
        keySet.insert(it.key());

    {
        QMutexLocker locker(&translationMutex());
        const auto &custom = customTranslationsStorage();
        for (auto it = custom.constBegin(); it != custom.constEnd(); ++it)
            keySet.insert(it.key());
    }

    QStringList keys = keySet.values();
    std::sort(keys.begin(), keys.end());
    return keys;
}

QByteArray exportTranslationJson() {
    QHash<QString, QString> merged = builtinTranslations();
    {
        QMutexLocker locker(&translationMutex());
        const auto &custom = customTranslationsStorage();
        for (auto it = custom.constBegin(); it != custom.constEnd(); ++it)
            merged.insert(it.key(), it.value());
    }

    QStringList keys = merged.keys();
    std::sort(keys.begin(), keys.end());

    QJsonObject obj;
    for (const QString &key : keys)
        obj.insert(key, merged.value(key));

    return QJsonDocument(obj).toJson(QJsonDocument::Indented);
}

bool loadCustomTranslations(const QByteArray &jsonBytes, QString *error) {
    if (jsonBytes.size() > kMaxTranslationJsonBytes) {
        if (error)
            *error = QStringLiteral("Translation JSON exceeds maximum allowed size.");
        return false;
    }

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        if (error)
            *error = parseError.errorString();
        return false;
    }
    if (!doc.isObject()) {
        if (error)
            *error = QStringLiteral("Translation JSON root must be an object mapping zh_CN keys to en_US strings.");
        return false;
    }

    const QJsonObject obj = doc.object();
    if (obj.size() > kMaxCustomTranslationEntries) {
        if (error)
            *error = QStringLiteral("Too many custom translation entries.");
        return false;
    }

    QHash<QString, QString> parsed;
    parsed.reserve(obj.size());
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!it.value().isString()) {
            if (error)
                *error = QStringLiteral("Translation value for key '%1' must be a string.").arg(it.key());
            return false;
        }
        if (it.key().isEmpty())
            continue;
        parsed.insert(it.key(), it.value().toString());
    }

    {
        QMutexLocker locker(&translationMutex());
        customTranslationsStorage() = std::move(parsed);
    }
    if (error)
        error->clear();
    return true;
}

} // namespace quesail
