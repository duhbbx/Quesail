#pragma once

#include <QDialog>
#include <QHash>
#include <QLabel>
#include <QString>
#include <QWidget>

namespace quesail::ui {

inline QString sqlFormatOptionHint(const QString &key, const QString &schemaTooltip) {
    if (!schemaTooltip.trimmed().isEmpty())
        return schemaTooltip;
    static const QHash<QString, QString> kHints = {
        {QStringLiteral("IndentWidth"), QStringLiteral("每一级缩进使用的空格数量。")},
        {QStringLiteral("ContinuationIndentWidth"), QStringLiteral("长语句自动换行时，续行相对于首行的额外缩进宽度。")},
        {QStringLiteral("TabWidth"), QStringLiteral("显示制表符（Tab）时占用的等效空格宽度。")},
        {QStringLiteral("UseTabs"), QStringLiteral("开启后使用制表符 Tab 缩进，关闭后使用空格缩进。")},
        {QStringLiteral("KeywordCase"), QStringLiteral("控制 SELECT、FROM、WHERE 等 SQL 关键字的大小写格式。")},
        {QStringLiteral("FunctionCase"), QStringLiteral("控制 COUNT、SUM、COALESCE 等 SQL 函数名的大小写格式。")},
        {QStringLiteral("DataTypeCase"), QStringLiteral("控制 VARCHAR、INT、TIMESTAMP 等数据类型的大小写格式。")},
        {QStringLiteral("LineEnding"), QStringLiteral("选择格式化后输出的换行符类型（保留原样、LF 或 CRLF）。")},
        {QStringLiteral("FinalNewline"), QStringLiteral("在格式化后的 SQL 文本末尾保留一个换行符。")},
        {QStringLiteral("BlankLinesBetweenStatements"), QStringLiteral("相邻两条 SQL 语句之间插入的空行数量。")},
        {QStringLiteral("MaxEmptyLines"), QStringLiteral("语句内部允许保留的连续空行上限。")},
        {QStringLiteral("SelectList"), QStringLiteral("控制 SELECT 投影字段列表的换行方式（同行、按行宽或每项一行）。")},
        {QStringLiteral("InsertColumns"), QStringLiteral("控制 INSERT INTO 列名列表的换行方式。")},
        {QStringLiteral("ValuesRows"), QStringLiteral("控制多行 INSERT VALUES 值元组的换行方式。")},
        {QStringLiteral("UpdateAssignments"), QStringLiteral("控制 UPDATE SET 赋值表达式列表的换行方式。")},
        {QStringLiteral("DdlColumns"), QStringLiteral("控制 CREATE TABLE 字段与约束定义的换行方式。")},
        {QStringLiteral("DdlOptions"), QStringLiteral("控制表级引擎、字符集与存储选项的换行方式。")},
        {QStringLiteral("FunctionArguments"), QStringLiteral("控制函数调用参数列表的换行方式。")},
        {QStringLiteral("CommaPosition"), QStringLiteral("选择多行列项中的逗号放在行末还是行首。")},
        {QStringLiteral("RiverWidth"), QStringLiteral("启用河流右对齐时主子句关键字列的固定宽度（0 表示自动计算）。")},
        {QStringLiteral("BreakBeforeClauses"), QStringLiteral("在 SELECT、FROM、WHERE、GROUP BY、ORDER BY 等主子句前换行。")},
        {QStringLiteral("BreakBeforeJoin"), QStringLiteral("在每个 JOIN 关键字前另起一行。")},
        {QStringLiteral("IndentJoin"), QStringLiteral("将 JOIN 子句相对 FROM 子句增加一级缩进。")},
        {QStringLiteral("BreakBeforeJoinOn"), QStringLiteral("将 JOIN 条件中的 ON 子句放到下一行缩进显示。")},
        {QStringLiteral("BreakBeforeBooleanOperators"), QStringLiteral("在 WHERE / ON 条件的 AND 或 OR 处自动换行。")},
        {QStringLiteral("BooleanOperatorPosition"), QStringLiteral("多行布尔条件中，将 AND / OR 放在行首还是行末。")},
        {QStringLiteral("BlankLinesAroundSetOperator"), QStringLiteral("在 UNION、INTERSECT、EXCEPT 等集合运算前后插入的空行数。")},
        {QStringLiteral("BreakBeforeSemicolon"), QStringLiteral("将语句结尾的分号放到单独一行。")},
        {QStringLiteral("IndentSubqueries"), QStringLiteral("为括号内的嵌套子查询增加缩进层级。")},
        {QStringLiteral("IndentCaseBranches"), QStringLiteral("将 CASE 表达式中的 WHEN / ELSE 分支缩进显示。")},
        {QStringLiteral("CaseWhenIndent"), QStringLiteral("控制多行 CASE 中 WHEN / ELSE 相对 CASE 是缩进一级还是与 CASE 同列对齐。")},
        {QStringLiteral("CaseThenStyle"), QStringLiteral("控制 CASE WHEN 中 THEN 与 WHEN 同行、仅嵌套 CASE 时换行，还是始终换行。")},
        {QStringLiteral("SpacesAroundOperators"), QStringLiteral("在 =、<>、<、>、+、- 等二元运算符两侧添加空格。")},
        {QStringLiteral("SpaceAfterComma"), QStringLiteral("在逗号分隔符后添加一个空格。")},
        {QStringLiteral("SpacesInParentheses"), QStringLiteral("在左括号后与右括号前保留内侧空格。")},
        {QStringLiteral("SpaceBeforeFunctionParen"), QStringLiteral("在函数名与参数左括号之间保留一个空格。")},
        {QStringLiteral("BreakAfterOpeningParen"), QStringLiteral("多行表达式中，在左括号后立即换行。")},
        {QStringLiteral("BreakBeforeClosingParen"), QStringLiteral("多行表达式中，在右括号前另起一行。")},
        {QStringLiteral("AlignAliases"), QStringLiteral("将 SELECT 列表中多个字段的 AS 别名垂直对齐。")},
        {QStringLiteral("AlignDdlColumns"), QStringLiteral("将 CREATE TABLE 中字段名、类型与约束垂直对齐。")},
        {QStringLiteral("AlignTrailingComments"), QStringLiteral("将相邻行的行尾注释对齐到同一列。")},
        {QStringLiteral("AssignmentAlignment"), QStringLiteral("控制 SET / DECLARE 语句中等号与赋值结果的对齐方式。")},
        {QStringLiteral("RoutineParameters"), QStringLiteral("控制函数与存储过程参数列表的换行方式。")},
        {QStringLiteral("FormatRoutineBodies"), QStringLiteral("对 PostgreSQL 美元引号（$$）包裹的函数体内部 SQL 也执行格式化。")},
    };
    return kHints.value(key);
}

inline void applyApplicationSettingsTooltips(QDialog &dialog) {
    static const QHash<QString, QString> kHints = {
        // 常规
        {QStringLiteral("settingsRestoreWorkspace"), QStringLiteral("重新启动应用时自动恢复上次关闭前的打开标签与未保存 SQL 草稿。")},
        {QStringLiteral("settingsAutomaticUpdateCheck"), QStringLiteral("启动完成后在后台检查 GitHub 正式版更新，不会阻塞启动速度。")},
        {QStringLiteral("settingsThemeMode"), QStringLiteral("切换应用界面与编辑器配色主题，支持跟随系统或选择内置及自定义主题。")},
        {QStringLiteral("settingsUiLanguage"), QStringLiteral("切换菜单、对话框与提示信息的界面语言，即时预览生效。")},
        {QStringLiteral("settingsUiFontFamily"), QStringLiteral("设置桌面界面与导航树使用的显示字体；选择系统默认可获得最佳系统集成度。")},
        {QStringLiteral("settingsUiFontSize"), QStringLiteral("调整应用界面文字的基础字号（10–20 px）。")},
        {QStringLiteral("settingsGeneralEditorFontFamily"), QStringLiteral("设置 SQL 编辑器、预览窗口与执行消息使用的等宽字体。")},
        {QStringLiteral("settingsGeneralEditorFontSize"), QStringLiteral("调整 SQL 编辑器文本的字号大小（pt）。")},
        {QStringLiteral("settingsCompactWorkspaceTabs"), QStringLiteral("缩小标签页内边距与宽度，在同一行显示更多工作区标签。")},
        {QStringLiteral("settingsFoldWorkspaceTabs"), QStringLiteral("当标签页超出窗口宽度时，自动将非当前标签折叠到溢出列表中。")},
        {QStringLiteral("settingsPreferEditedWorkspaceTabs"), QStringLiteral("自动折叠标签页时，优先在可见区域保留含有未保存改动的标签。")},
        {QStringLiteral("settingsHoverCloseWorkspaceTabs"), QStringLiteral("仅在鼠标悬停时显示非当前标签页的关闭按钮，减少误关操作。")},
        {QStringLiteral("settingsWorkspaceTabConnectionPrefix"), QStringLiteral("在工作区标签标题前显示所属连接名，便于区分同名表或查询。")},
        {QStringLiteral("settingsWorkspaceTabUserPrefix"), QStringLiteral("在标签的连接名称前缀中一并显示登录用户名。")},
        {QStringLiteral("settingsWorkspaceTabInsertion"), QStringLiteral("设置新建查询或打开对象时新标签页的插入位置。")},
        {QStringLiteral("settingsWorkspaceNewTabButtonPosition"), QStringLiteral("设置工作区标签栏中「新建查询」加号按钮停靠在左侧还是右侧。")},
        {QStringLiteral("settingsExportDirectory"), QStringLiteral("指定结果导出、脚本保存与文件下载的默认目标目录。")},
        // SQL 编辑器
        {QStringLiteral("settingsEditorFontFamily"), QStringLiteral("设置 SQL 编辑器、预览窗口与执行消息使用的等宽字体。")},
        {QStringLiteral("settingsEditorFontSize"), QStringLiteral("调整 SQL 编辑器文本的字号大小（pt）。")},
        {QStringLiteral("settingsEditorIndentWidth"), QStringLiteral("设置编辑器按 Tab 键与自动缩进时使用的空格宽度。")},
        {QStringLiteral("settingsEditorWordWrap"), QStringLiteral("开启后长 SQL 行会在视口边缘自动软换行显示，不会修改文件内容。")},
        {QStringLiteral("settingsEditorIndentGuides"), QStringLiteral("在 SQL 编辑器中显示垂直缩进参考线，并高亮当前光标所在层级的参考线。")},
        {QStringLiteral("settingsEditorRainbowBrackets"), QStringLiteral("按嵌套层级为成对括号着色，并用错误色标出未闭合括号。")},
        {QStringLiteral("settingsEditorBracketPairGuides"), QStringLiteral("在跨行成对括号之间显示彩色作用域参考线，并高亮当前光标所在括号层级。")},
        {QStringLiteral("settingsEditorLineSpacing"), QStringLiteral("调整 SQL 编辑器行与行之间的垂直间距倍率。")},
        {QStringLiteral("settingsCompletionMinPrefix"), QStringLiteral("输入至少指定数量的字符后才自动弹出补全候选列表。")},
        {QStringLiteral("settingsCompletionTriggerDelayMs"), QStringLiteral("停止输入后等待指定毫秒数再弹出补全列表（0 表示立即弹出）。")},
        {QStringLiteral("settingsHoverDdlPreview"), QStringLiteral("鼠标悬停在表、视图、字段或函数名上时显示注释与字段结构预览卡片。")},
        {QStringLiteral("settingsDebugKeymap"), QStringLiteral("选择存储过程与函数调试器使用的单步、断点快捷键方案。")},
        {QStringLiteral("settingsReplayDebugGuide"), QStringLiteral("重置引导状态，在下次进入调试器时重新展示三步操作提示。")},
        // 查询与结果
        {QStringLiteral("settingsQueryRowLimit"), QStringLiteral("设置新建查询页默认缓存的结果集最大行数，防止超大结果占用过多内存。")},
        {QStringLiteral("settingsDamengVarcharUnit"), QStringLiteral("控制达梦建表或迁移时 VARCHAR 字段长度单位使用自动保持、CHAR 或 BYTE。")},
        {QStringLiteral("settingsShowGridColumnComments"), QStringLiteral("在查询结果与表数据网格的列头中同时展示字段注释。")},
        // SQL 分析与优化
        {QStringLiteral("settingsOptimizerAssumedRows"), QStringLiteral("表缺少统计信息时，本地优化器默认假设的估算行数。")},
        {QStringLiteral("settingsOptimizerMemoryMiB"), QStringLiteral("本地优化器评估排序、哈希等算子时可用的内存预算（MiB）。")},
        {QStringLiteral("settingsOptimizerTimeMs"), QStringLiteral("单次本地查询计划搜索的最大耗时上限（毫秒）。")},
        {QStringLiteral("settingsOptimizerGroups"), QStringLiteral("Memo 搜索结构中允许保存的等价关系组数量上限。")},
        {QStringLiteral("settingsOptimizerMemoMiB"), QStringLiteral("本地优化器搜索空间允许占用的内存预算（MiB）。")},
        {QStringLiteral("settingsOptimizerCpuWeight"), QStringLiteral("成本模型中每单位 CPU 计算开销的相对权重。")},
        {QStringLiteral("settingsOptimizerIoWeight"), QStringLiteral("成本模型中每次页 I/O 读取开销的相对权重。")},
        {QStringLiteral("settingsOptimizerMemoryWeight"), QStringLiteral("成本模型中每字节内存占用的相对权重。")},
        {QStringLiteral("settingsOptimizerJoinCommute"), QStringLiteral("允许优化器尝试交换内连接左右表顺序以寻找更优计划。")},
        {QStringLiteral("settingsOptimizerJoinAssociate"), QStringLiteral("允许优化器重组多表内连接结合顺序以探索更多连接树。")},
        // SQL 执行安全
        {QStringLiteral("settingsSqlSafetyEnabled"), QStringLiteral("启用对 UPDATE / DELETE / DDL 等潜在风险语句的静态与预查保护。")},
        {QStringLiteral("settingsSqlSafetyWarnings"), QStringLiteral("在编辑器中用橙色波浪线和行号标记提示存在风险的语句。")},
        {QStringLiteral("settingsSqlSafetyConfirm"), QStringLiteral("检测到高风险写入或删除语句时，在执行前弹出二次确认对话框。")},
        {QStringLiteral("settingsSqlSafetyBeforeRun"), QStringLiteral("执行写入或删除语句前，使用独立只读会话估算将影响的行数与比例。")},
        {QStringLiteral("settingsSqlSafetyWhileEditing"), QStringLiteral("在编辑器停止输入后自动后台预查已连接查询的潜在影响范围。")},
        {QStringLiteral("settingsSqlSafetyUnmeasured"), QStringLiteral("无法通过只读预查确定影响范围时，仍强制要求人工确认后执行。")},
        {QStringLiteral("settingsSqlSafetyRows"), QStringLiteral("当预查受影响行数达到或超过此阈值时触发风险警告或确认。")},
        {QStringLiteral("settingsSqlSafetyPercent"), QStringLiteral("当预查受影响行占表总行数比例达到此百分比时触发风险警告或确认。")},
        {QStringLiteral("settingsSqlSafetyTimeout"), QStringLiteral("单次只读影响范围预查等待数据库响应的最长时间（毫秒）。")},
        // 生产环境水印
        {QStringLiteral("settingsProdWatermarkEnabled"), QStringLiteral("在标记为生产环境的查询、数据网格与 SSH 视图上叠加防误操作水印。")},
        {QStringLiteral("settingsProdWatermarkText"), QStringLiteral("设置水印主文案；留空时默认使用「生产环境 · PRODUCTION」。")},
        {QStringLiteral("settingsProdWatermarkShowConnection"), QStringLiteral("在水印文案后附加当前连接名称与登录用户名。")},
        {QStringLiteral("settingsProdWatermarkShowTimestamp"), QStringLiteral("在水印文案末尾附加当前时间（yyyy-MM-dd HH:mm）。")},
        {QStringLiteral("settingsProdWatermarkTone"), QStringLiteral("选择水印语义色调，自动适配当前浅色或深色主题。")},
        {QStringLiteral("settingsProdWatermarkFontSize"), QStringLiteral("设置水印文字字号（8–32 pt）。")},
        {QStringLiteral("settingsProdWatermarkOpacity"), QStringLiteral("设置水印不透明度（2–45%），建议保持较低数值避免遮挡内容。")},
        {QStringLiteral("settingsProdWatermarkAngle"), QStringLiteral("设置水印文字倾斜角度（-90° 至 90°）。")},
        {QStringLiteral("settingsProdWatermarkGapX"), QStringLiteral("设置同一行相邻水印之间的水平留白间距（20–400 px）。")},
        {QStringLiteral("settingsProdWatermarkGapY"), QStringLiteral("设置相邻两行水印之间的垂直留白间距（20–400 px）。")},
        {QStringLiteral("settingsProdWatermarkReset"), QStringLiteral("将全部生产环境水印样式参数恢复为系统默认值。")},
        // SSH
        {QStringLiteral("settingsSshConnectTimeout"), QStringLiteral("新建 SSH 连接或隧道建立时的 TCP / 握手超时时间（秒）。")},
        {QStringLiteral("settingsSshOperationTimeout"), QStringLiteral("SSH 会话中单次文件传输或命令通道操作的超时时间（秒）。")},
        {QStringLiteral("settingsSshCompression"), QStringLiteral("开启 SSH 通道数据压缩，在低带宽网络下可改善传输效率。")},
        {QStringLiteral("settingsSshCursorStyle"), QStringLiteral("设置内置 SSH 终端的光标形状（跟随远端、方块、竖线或下划线）。")},
        {QStringLiteral("settingsSshCursorBlink"), QStringLiteral("开启或关闭内置 SSH 终端的光标闪烁效果。")},
        // 数据库命令行
        {QStringLiteral("settingsConsoleInputFontSize"), QStringLiteral("设置数据库命令行输入区的文字大小（pt）。")},
        {QStringLiteral("settingsConsoleInputLines"), QStringLiteral("限制数据库命令行单条输入命令的最大行数。")},
        {QStringLiteral("settingsConsoleOutputFontSize"), QStringLiteral("设置数据库命令行输出日志与结果的文字大小（pt）。")},
        {QStringLiteral("settingsConsoleResultRows"), QStringLiteral("限制命令行模式下每个查询最多显示的结果行数。")},
        {QStringLiteral("settingsConsoleRetainedLines"), QStringLiteral("设置命令行输出缓冲区最多保留的历史行数，超出后自动淘汰最早内容。")},
        // 对象导航
        {QStringLiteral("settingsNavigationShowSystemObjects"), QStringLiteral("在左侧对象导航树中显示系统库、系统模式或内置系统对象。")},
        {QStringLiteral("settingsNavigationShowColumns"), QStringLiteral("允许在表与视图节点下直接展开查看字段列表。")},
        {QStringLiteral("settingsNavigationShowCounts"), QStringLiteral("在对象分类目录节点旁显示当前已加载的对象数量。")},
        {QStringLiteral("settingsNavigationPrefetchCounts"), QStringLiteral("展开数据库或模式节点时提前异步统计其子目录对象数量。")},
        {QStringLiteral("settingsNavigationShowTableRowCounts"), QStringLiteral("在导航树表节点旁显示统计估算的行数信息。")},
        {QStringLiteral("settingsNavigationShowComments"), QStringLiteral("在导航树对象名称后一并显示表或字段注释。")},
    };

    const auto widgets = dialog.findChildren<QWidget *>();
    for (QWidget *row : widgets) {
        const QString obj = row->objectName();
        if (obj != QLatin1String("preferenceFirstRow") && obj != QLatin1String("preferenceNextRow"))
            continue;
        QWidget *target = row->focusProxy();
        while (target && target->objectName().isEmpty() && target->focusProxy())
            target = target->focusProxy();
        QString tip;
        if (target && !target->toolTip().isEmpty()) {
            tip = target->toolTip();
        } else if (target) {
            tip = kHints.value(target->objectName());
        }
        if (tip.isEmpty())
            tip = row->property("preferenceDetail").toString();
        if (tip.isEmpty())
            continue;
        row->setToolTip(tip);
        if (auto *label = row->findChild<QLabel *>(QStringLiteral("preferenceLabel")))
            label->setToolTip(tip);
        if (target && target->toolTip().isEmpty())
            target->setToolTip(tip);
    }
}

} // namespace quesail::ui
