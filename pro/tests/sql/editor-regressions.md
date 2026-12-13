# Quesail SQL 编辑器回归测试

## 从故障到用例

在 `syntax/<方言>/` 下新建或追加一个 `.sqltest` 文件。文件名用英文。同一个文件可以放多条用例，每条用例都有独立上下文。跨语句共享表结构时，将建表和后续查询写在同一个 `script-valid` 或 `script-error` 块里。结束标记单独占一行，SQL 里的注释和分号不承担分隔用例的职责。

例如，在 `syntax/postgresql/` 下可以这样检查别名可见性和主键依赖。

```sql
case scoped-alias valid <<SQL
SELECT p.id FROM parcels AS p
WHERE EXISTS (SELECT 1 FROM events AS e WHERE e.ref = p.id);
SQL

case leaked-alias semantic-error UnknownColumn <<SQL
SELECT e.ref FROM parcels AS p
WHERE EXISTS (SELECT 1 FROM events AS e WHERE e.ref = p.id);
SQL

case missing-operand syntax-error ExpectedToken <<SQL
SELECT 1 WHERE 2 = AND 3 = 3;
SQL

case group-without-complete-key script-error InvalidQueryShape <<SQL
CREATE TABLE bins (rack int, slot int, item text, PRIMARY KEY(rack,slot));
SELECT rack, item FROM bins GROUP BY rack;
SQL
```

## 各层的职责

| 测试入口 | 需要验证的行为 |
| --- | --- |
| `syntax_fixture_test.cpp` | 区分词法、语法、语义、脚本和例程错误。附上具体错误码，避免别的错误让负例意外通过。只在明确超出当前方言覆盖范围时使用 `unsupported`。 |
| `compiler_test.cpp` | 断言诊断的源字节区间、预期类别和实际类别，检查 AST、统一模型、格式化后重解析和同方言回写。跨方言遇到无法保留的查询提示要明确拒绝。 |
| `completion_test.cpp` | 用竖线标出光标，在内存目录中同时断言应出现和不应出现的候选。覆盖别名遮蔽、同级隔离、未闭合查询和动态 SQL。 |
| `tests/core_test.cpp` | 检查脚本切分、引号和注释，以及各方言是否保留末尾分号。 |
| `tests/workbench_regression_test.cpp` | 检查 Qt 的 UTF-16 下划线区间、消息和严重程度，包含中文、非 BMP 字符和行尾空白。 |

编译器用半开字节区间记录位置，编辑器在展示前统一转换。语法恢复只对补全分析副本生效，最多重试一次，限制为 128 KiB、8192 个词法单元和 32 层嵌套，并遵守更小的编译器限制。实际执行继续检查原文。新增方言语法时，先在对应前端解析，再把下游需要的语义保存到模型中。字符串分隔符涉及脚本切分时应同时覆盖公共词法入口和编译器。

## 本地运行

在仓库根目录使用已启用本地编译器的构建目录，测试只使用内存目录或项目测试库。

```sh
cmake --build build --target quesail-sql-syntax-tests quesail-sql-tests quesail-sql-completion-tests quesail-tests quesail-workbench-regression-tests
build/quesail_pro_build/sql/compiler/quesail-sql-syntax-tests pro/tests/sql/syntax/postgresql/grouping-context.sqltest
ctest --test-dir build -R '^quesail-(sql-(syntax|foundation|completion)|workbench-regression|core)$' --output-on-failure
```

语法测试会按目录自动发现新文件。新增 SQL 用例无需改 CMake。运行单文件时保留方言父目录，方便测试器选择正确的前端。
