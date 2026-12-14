# Quesail 0.60.12

## 文件打开与保存路径统一优化

- **保存文件默认文件名与位置**：在 `apps/desktop/export_paths.hpp/.cpp` 新增 `defaultSaveFilePath()` 与文件名安全清洗逻辑，覆盖 AI 回复导出、自动化流水线与执行报告、单元格抽屉导出、代码截图、ER 画布 SVG、快捷键/团队/知识库/主题/语言包导出、内存火焰图与折叠栈导出、SQLite 新建数据库、对象源码导出、Redis 备份、SFTP 远程另存及对象存储下载等全部保存对话框，打开保存窗时默认给出合法文件名与默认保存目录。
- **打开文件默认位置与兜底逻辑**：新增 `isAccessibleDirectory()`、`resolveDownloadDirectory()`、`resolveDefaultFileDirectory()` 与 `defaultOpenDirectory()`，并在 `setExportDirectory()` 中为独立弹窗通过 `QMainWindow` 同步配置；打开文件时优先从偏好设置中配置的默认下载目录打开（未配置时使用系统下载目录），若配置目录或系统下载目录不存在或无权打开/写入，自动回退到用户主目录（`QDir::homePath()`）。
- **回归测试**：在 `tests/theme_system_test.cpp` 新增 `defaultFileDialogDirectoriesAndSaveFilenames`，验证可用配置目录、缺失配置目录、空配置+缺失系统下载目录、无权限/只读目录（POSIX `chmod 000`/`555`）回退至用户主目录、文件名清洗及无父窗口对话框继承场景。
