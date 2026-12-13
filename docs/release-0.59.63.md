# Quesail 0.59.63

## SQL 编辑器

- 补全在尚未闭合的子查询中恢复可见的外层别名，区分普通派生表、关联子查询和横向连接。
- 语法提示显示缺失的表达式或标识符及出错位置。语句末尾有空白时将下划线移到可见字符，合并相同位置的重复提示。
- 表别名不可见时标出限定名，帮助区分作用域问题与元数据缺失。
- MySQL 系列增加修改表注释的解析、补全、脚本内元数据更新及 SQL 生成。
- SQL Server 支持同一 ADD 声明多个字段及约束。常用 OPTION 查询提示进入 AST 和统一模型，支持提示名补全和同方言回写。跨方言转换和本地优化遇到无法保留的执行要求时会明确提示。
- Oracle 的 N 和 NQ 字符串支持国家字符集标记，替代引号内的分号与单引号不再干扰脚本切分。
- Oracle 的 ROWID 和 ROWNUM 按作用域检查，保留带引号的真实列名。新增多表更新、分组表达式、复合主键和跨语句引用测试。

## SQL 语法和统一模型

- 达梦增加 `TIMESTAMPADD`、`TIMESTAMPDIFF`、`ADD_MONTHS`、`ADD_DAYS` 和 `ADD_WEEKS` 的参数、单位及返回类型检查。
- 达梦支持 `DATE_PART(created_at, 'year')`。首个参数可补全字段，第二个参数可补全带引号的日期单位。字段名与单位缩写相同时也能正确识别。
- SQL Server 的 `DATEADD` 可区分偏移量超限和计算后的日期越界。对 ISO 时间字符串中的非法日期、时间、时区偏移或超长小数秒，错误标记会定位到对应参数。
- SQL Server 2012 起支持 `DATEFROMPARTS`、`EOMONTH` 等七种日期时间函数的参数补全和检查。识别非法日期、时间、精度与时区偏移，定位到对应参数。SQL Server 2022 起检查 `DATETRUNC` 的单位与输入精度。
- Oracle 的 `TRUNC`、`ROUND` 区分数值精度和日期格式，输入第二个日期参数可补全带引号的格式字符串。日期版 `CEIL` 和 `FLOOR` 按 Oracle 23 检查版本。补充 `ADD_MONTHS`、`LAST_DAY` 和 `MONTHS_BETWEEN` 的参数与返回类型校验。
- PostgreSQL 支持日期截断、提取和分桶的参数提示与重载检查。识别 PostgreSQL 12 起的指定时区截断、14 起的日期分桶，提示非法步长和依赖会话时区的索引表达式。
- MySQL 的 `TIMESTAMPADD`、`TIMESTAMPDIFF` 支持日期单位补全与诊断。同名字段仍可用于 `DATEDIFF` 和普通参数。改进日期、时间、小数秒精度推断，标出超出月份、日或时钟范围的字面量。
- SQL Server 支持 `DATEADD`、`DATEDIFF`、`DATEDIFF_BIG`、`DATEPART`、`DATENAME` 和 `DATETRUNC` 的日期单位补全与校验。检查 SQL Server 2016、2022 和 2025 的功能差异、时间精度和偏移范围。
- 达梦支持 `DATEADD`、`DATEDIFF`、`BIGDATEDIFF`、`DATEPART` 和 `DATE_PART` 的单位检查与补全。`DATEDIFF(dd, finish)` 中的 `dd` 可引用字段，`DATEDIFF(dd, start_at, finish)` 中则表示天。
- Oracle 的 `INTERVAL` 补全区分列类型和字面量。检查默认前导精度、月份和时间字段的范围，标出年月与日秒间隔混用和 `EXTRACT` 字段不匹配。
- 达梦支持 13 类 `INTERVAL` 列定义、转换表达式和字面量。检查年月、日时分秒各字段的取值范围，在补全和 SQL 回写中保留精度。
- 达梦新增 `DATETIME` 字面量、时区列和时钟函数补全，检查日期、偏移和小数秒精度。脚本中新建表或添加列后，后续查询会沿用达梦的类型规则。
- 达梦的 `EXTRACT` 按字段推断整数或小数，提示 `WEEK` 需要兼容模式 4。Oracle 保留其时区区域名和缩写字段。
- Oracle 和达梦补齐 `NULLIF`、`COALESCE` 参数检查、补全和返回值推断。Oracle 会标出 `NULLIF(NULL, ...)` 的首参错误。
- 达梦支持 `TIME` 字面量和 `TIME(p) WITH TIME ZONE` 列定义，校验时间和时区偏移，保留小数秒精度。
- Oracle 的 `GREATEST` 和 `LEAST` 区分首参数类型、字符集与数值优先级，日期和数值混用时标出冲突参数。达梦增加双参数 `GREAT` 的解析、补全和校验。
- `GREATEST` 和 `LEAST` 按 MySQL、PostgreSQL、SQL Server 的规则检查参数和推断可空性。SQL Server 2022 起提供补全，早期版本会提示版本要求。
- SQL Server 2012 起支持 `CHOOSE` 的语法检查与补全。候选值决定返回类型，下标越界或为 NULL 时返回 NULL。
- Oracle 的 `LNNVL` 会检查条件参数和不允许的复合条件。补全与语义检查使用相同的 `LNNVL`、`DECODE` 参数上限。
- Oracle 和达梦的 `DECODE` 可检查参数个数和标量位置，结合结果分支和默认值推断类型及可空性。Oracle 支持首个结果为 NULL 时的字符类型推断。
- PostgreSQL 的 `NULLIF` 和 `COALESCE` 区分关键字与带引号的同名例程，支持限定整行参数。按 `NULLIF` 的相等比较推断参数与返回类型，标出已知不兼容的类型和行宽。
- MySQL 的 `IF`、`IFNULL`、`CASE` 和 `COALESCE` 结合结果分支推断小数精度、有符号和无符号整数、字符与二进制长度。标出显式排序规则冲突和误用的行值。
- SQL Server 支持 `ISNULL` 的解析和补全，按首参数推断结果宽度并处理字面量 NULL。改进 `IIF`、`CASE`、`COALESCE` 的混合分支类型推导。空值函数中的非法谓词和行值会定位到具体参数。
- Oracle 的 `NVL`、`NVL2` 区分条件和结果，改进字符、数字类型及可空性推导。达梦新增 `IFNULL`、`ISNULL` 解析、参数检查、补全及同方言回写。
- H2 支持空值安全比较和真假测试，补全可提示相关关键字。独立的 `UNKNOWN` 保留布尔类型，带双引号的同名列仍按标识符解析。
- SQL Server 2012 起，`IIF` 按带有显式 ELSE 的条件表达式处理。校验条件、分支值和 CASE 混合嵌套深度，区分带 schema 或引号的同名调用。
- MySQL、MariaDB、TiDB 和 OceanBase 的 `IF` 从两个返回分支推导结果类型，`IFNULL` 保留非空默认值信息。条件函数收到行值时会标出对应参数。

## 转换和本地优化

- 达梦日期运算区分跨过的日历边界和经过的完整时间单位，支持可确定的月末、闰日与负时间差常量计算。转换到 PostgreSQL 时保留结果类型。依赖兼容模式或舍入规则不确定时提示限制。
- 达梦的日期提取和部分 `DATEADD` 表达式可直接计算常量。转为 PostgreSQL 时，日期加减结果保留时间戳或时间类型和六位小数秒。
- SQL Server 的 `DATEADD` 支持月末、跨日和亚秒级常量计算。转换为 PostgreSQL 时保留来源类型的精度，遇到依赖会话日期格式或无法精确保留的舍入行为会提示。
- SQL Server 可对已知日期时间常量计算月末、ISO 周周一和跨秒等边界。转到 PostgreSQL 时保留日期类型、时间精度和整数宽度。遇到差值溢出、依赖会话周首日或丢失时区偏移的情况会提示无法安全转换。
- Oracle 取整常量可用于本地条件判断。转换为 PostgreSQL 时，可确定的直接投影分别保留为秒级时间戳或精确数值。对依赖会话日历、地区周首日或隐式类型转换的表达式给出提示。
- 对 PostgreSQL 的 `date_part` 和确定的 DATE 常量，优化器能判断部分日期条件是否恒真或恒假。转换为 SQL Server 时保留双精度结果，遇到时区依赖、非确定日期或重载不明时提示原因。
- MySQL 的时间差按完整单位计算，日期差只比较日期。优化和 PostgreSQL 转换会核对月底、闰年和负偏移。可确定的日历加法保留 DATE 类型，时间差保留 64 位整数。涉及不确定日期、时区或溢出时保留原表达式，跨方言转换会提示原因。
- SQL Server 日期常量可按年、季度、月和日计算跨越的边界。转换为 PostgreSQL 时，明确的八位日期常量可直接输出整数结果并保留整数宽度。涉及会话设置、未确定日期或不支持的精度时给出诊断。
- 达梦可化简公历日期常量的年月、季度和日期差比较。将直接查询的按天日期差转换为 PostgreSQL 日期减法时，按原函数的参数顺序确定正负号。
- Oracle 可按纳秒精度化简同类间隔的常量比较。直接投影到 PostgreSQL 时展开间隔缩写并保留各字段的符号，需要舍入、超过六位小数秒或月份溢出时提示无法无损转换。
- 达梦可化简字段范围相同、无需舍入的间隔常量比较。将间隔字面量直接投影到 PostgreSQL 时保留各字段的正负号，月数溢出或需要舍入时给出诊断。
- 达梦支持化简同类型的日期时间常量比较。直接投影转换到 PostgreSQL 时保留小数秒精度，遇到时区、历史历法或精度损失风险时给出诊断。
- 本地优化可化简 Oracle 与达梦 `NULLIF`、`COALESCE` 的整数常量比较和空值判断。转至 PostgreSQL 时保留 Oracle 精确数值的类型边界，达梦仅转换已验证的整数和 NULL 组合，无法保证等价时标出原因。
- 五种方言支持化简带符号整数常量的极值比较。Oracle 转 PostgreSQL 时保留数值类型和 NULL 传播。达梦仅转换不含 NULL 的整数常量极值，避免依赖未确认的兼容模式。
- PostgreSQL 与 SQL Server 支持可验证的整数极值互转。MySQL 整数字面量极值转这两种方言时保留 NULL 传播及整数宽度。优化器可化简常量空值测试及 PostgreSQL 重复列的空值矛盾。
- SQL Server 的 `CHOOSE` 支持整数候选值转 PostgreSQL `CASE`。定点下标按 SQL Server 规则向零截断，本地优化可判断常量选择的空值结果。遇到不明确的类型转换或可能改变求值行为的表达式时给出诊断。
- Oracle 的 `LNNVL` 在可验证的数值条件下可转为 PostgreSQL 的 `IS NOT TRUE`，保留 NULL 的匹配行为。优化器能识别常量条件及包含 NULL 的整数列表。
- Oracle 和达梦的整数常量 `DECODE` 可转为 PostgreSQL 的 `CASE`，保留首次命中及省略默认值的行为。优化器可化简已知结果的空值判断。遇到隐式字符转换、达梦的 NULL 比较或可能重复求值的表达式时，转换会提示限制。
- 本地解释器支持 PostgreSQL 整数、精确数值和布尔值的 `NULLIF`，两个参数各求值一次。优化器能化简已绑定整数列的 `NULLIF(n,n)` 和 `NULLIF(n,NULL)` 空值判断。转 MySQL 时保留对重复求值、精度和排序规则的检查。
- MySQL 转 PostgreSQL 支持小数位数相同的定点字面量分支和 NULL。本地优化能直接判断精确小数条件的零值。遇到可能改变精度的分支，或无法保证 `NULLIF` 的比较规则和求值次数时，会提示转换限制。
- SQL Server 的 `ISNULL` 转 PostgreSQL 时校验整数宽度，两个参数均为字面量 NULL 时保留整型。可能截断字符串或改变类型时提示转换限制。
- Oracle 的 `NVL`、`NVL2` 和达梦的 `NVL`、`ISNULL`、`IFNULL` 支持在整数或 NULL 字面量范围内转换到 PostgreSQL，Oracle 数值结果显式转换为 `NUMERIC`。本地优化可以简化相同范围内的空值判断。达梦兼容模式未知时保留空串判断。
- MySQL 系列转 PostgreSQL 支持可验证的整数和 NULL 条件表达式，`IF` 转为 `CASE WHEN`，`IFNULL` 转为 `COALESCE`。数值条件会显式与零比较，涉及隐式字符串转换、未知字段类型或无法确认返回类型时保留诊断。
- PostgreSQL 本地解释器支持布尔、整数和精确数值的 `COALESCE` 短路求值，本地优化器可以据此判断常量过滤条件。
- H2 与 PostgreSQL 之间保留布尔常量的类型。对可验证的整数和 NULL 比较，支持 H2、Trino、Firebird 与 MySQL 间的空值安全比较转换。引用 Firebird 系统列时保留转换限制。
- SQL Server 的 `IIF` 转换为 `CASE WHEN`，改动记录包含源位置。需要额外类型转换策略的混合分支会提示原因。
- 本地优化可识别已绑定有符号整型列与 NULL 作空值安全比较时的矛盾过滤条件。存在 PostgreSQL 运算符遮蔽风险时跳过这项推断。
