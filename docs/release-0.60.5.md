# Quesail 0.60.5

## 变更说明

- **构建修复与合并收尾**：
  - [document_commands.hpp](file:///Users/a9/Projects/Quesail/include/quesail/document_commands.hpp)、[document_commands.cpp](file:///Users/a9/Projects/Quesail/src/core/document_commands.cpp) 与 [workbench_regression_test.cpp](file:///Users/a9/Projects/Quesail/tests/workbench_regression_test.cpp)：将与既有 `MongoReplicaSetConfig parseMongoConnectionUri(...)` 同参重名的函数重命名为 `parseDetailedMongoConnectionUri(...)`，消除返回类型不同的重载编译错误。
- **Sprints BM-BW 国际化补全与校验通过**：
  - 补充 16 个核心与驱动文件中的 37 处动态 `.arg(...)` `quesail::trText(...)` 包装，提取并补全 134 条新增词条的 8 语种译文（`21,858` 词条 100.0% 覆盖），通过 `check-ui-standards.sh` 全部 6 项门禁校验。
- **瞬时主题/语言切换合并落地**：
  - 承接 `0.60.4` 合入 `main` 分支的语言包后台无锁预热、QSS/调色板缓存、工作区无闪烁延迟刷新与动态面板实时重译能力，在 `main` 分支完成全量测试验证与本地打包安装。
