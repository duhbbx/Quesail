# Quesail 0.60.3

## 变更说明

- **全仓库国际化彻底清零（8 语种 21,724 词条 100% 覆盖）**：
  - 修复全仓 9 处 `QTreeWidgetItem` / `QStandardItem` 未包装中文条目与 71 处混排 HTML 标记的中文模板，将 HTML 标签与 `quesail::trText(...)` 译文彻底分离。
  - 重构全仓约 951 处中文 `+` 字符串拼接（覆盖 `apps/desktop/`、`src/core/`、`include/quesail/`、`src/drivers/`），统一改用 `quesail::trText("...%1...").arg(...)` 参数化模板，实现零内联豁免。
  - 扩展 [extract-i18n.py](../scripts/extract-i18n.py) 与 [wrap-i18n-arg.py](../scripts/wrap-i18n-arg.py) 扫描范围至 `src/drivers/`、`apps/tools/` 与 `src/sql/`（`src/sql/` 保持纯 C++20 独立提取且不引入 Qt 依赖，并在桌面展示边界与 [i18n.cpp](../src/core/i18n.cpp) 兜底翻译），完成 `src/drivers/` 41 处 `.arg()` 包装及全部 13 个模块、8 语种、21,724 词条提取与翻译校验。
- **CI 源码与打包脚本门禁严格化**：
  - [check-i18n-code.py](../scripts/check-i18n-code.py) 与 [check-ui-standards.sh](../scripts/check-ui-standards.sh) 启用 `--all-strict` 全量严格拦截源码中文 `+` 拼接、未包装 `drawText`/`setHtml`、HTML 标签混排与 `Q*Item` 字面量；同步更新 [i18n-guide.md](../docs/i18n-guide.md)。
  - 修复 [check-ui-standards.sh](../scripts/check-ui-standards.sh) 与 [prune-app-copies.sh](../scripts/prune-app-copies.sh) 在 macOS `bash 3.2` `set -u` 下空数组展开报错的问题。
