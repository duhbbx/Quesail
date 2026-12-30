# 界面交互规范

## 操作名称

- 所有按钮、工具栏、菜单和右键菜单的操作名称，末尾不追加 `…` 或 `...`。
- 打开对话框、文件选择器、参数表单或确认窗口的操作也遵守此规则，例如使用“设置”“导出 SQL”“删除表”，不使用“设置…”“导出 SQL…”“删除表…”。
- 动态生成的对象操作、按钮状态切换后的名称及工具栏溢出菜单保持一致，不在拼接名称时添加省略号。
- 避免平台菜单角色自动改名并补回省略号；“设置”保留在“工具”菜单，继续支持 Cmd/Ctrl + 逗号快捷键。
- 操作是否需要输入、确认或等待，由实际交互流程表达，不通过操作名称末尾的省略号表达。
- 状态栏的进度文字、输入框提示和长内容截断标记可以保留有实际含义的省略号；不要为遵守操作名称规则而改动 SQL、示例语法或用户内容。

## 共用组件

- 交互控件使用 `apps/desktop/components.hpp` 中的共用组件。
- 数据库对象的右键菜单遵守 `node_actions.hpp`，不在数据库对象节点上加入连接管理操作。

## 扁平化与圆角规范

- 桌面端统一采用硬朗极简扁平风格，圆角集中定义在 `apps/desktop/theme_style.hpp` 的 `quesail::ui::UiRadius` 四级常量中：
  - `UiRadius::None`（`0px`）：工作区面板、`QSplitter` 子区、`QTabBar::tab`（全直角 + `2px` 底部高亮条）、工具条、树/表行选中态。
  - `UiRadius::Micro`（`2px`）：复选框、Badge/Pill 角标、筛选 Chip、菜单与列表项、紧凑小按钮、进度条、滚动条滑块。
  - `UiRadius::Control`（`3px`）：按钮、输入框、下拉框、搜索框、`QGroupBox`、`cardPanel`、查找条、`QToolTip`。
  - `UiRadius::Popup`（`4px`）：顶层右键菜单、`PopupSurface`、下拉与补全浮层（同步驱动 `popupCornerRadius`）。
- 禁止在 `QSplitter` 内直接放入经 `styleCardPanel(...)` 修饰的圆角卡片，以免产生“直线分割条紧贴圆角顶边”的双线割裂；工作区分栏子面板统一使用 `styleFlatPanel(...)`，顶部贴边配置/工具区使用 `styleToolbarStrip(...)`。
- 禁止在 `apps/desktop/` 的局部 QSS 或 HTML 模板中新增 `border-radius >= 5px`（含 `999px`、以及 `border-(top|bottom)-(left|right)-radius`）。确属真实几何正圆（如 `QRadioButton::indicator`、等宽高圆形发送按钮或状态圆徽）时，须在同行标注 `radius-allow: <原因>`（CSS 原始字符串内使用 `/* radius-allow: <原因> */`，单行 C++ 字符串行尾使用 `// radius-allow: <原因>`）。
- 由 `scripts/check-ui-flat-style.py --all`（`scripts/check-ui-standards.sh` 的 `[18/18]`）全量强制拦截回归。

## 弹层圆角与边框

- 下拉框、筛选候选列表、工具栏菜单和自定义弹层统一使用 `apps/desktop/popup_surface.hpp` 定义的外观。自定义容器复用 `PopupSurface`，补全候选列表使用 `stylePopupList`。
- 弹层只保留一层连续的圆角外边框。容器绘制外边框和不透明底色，内部列表移除额外外框，搜索框可保留自身的焦点边框。
- 应用自行绘制的顶层弹层使用无边框窗口，四角与弹层轮廓一致，仅轮廓外透明。若系统阴影带出矩形描边，关闭该窗口的系统阴影。
- **macOS 双重边框成因与防线**：在 macOS 上若对非透明或未关闭系统阴影的 `Qt::ToolTip` / `Qt::Popup` 顶层 `NSWindow` 直接应用 QSS `border-radius`，系统窗口边框/阴影会叠加一层直角外框，形成“外直内圆”双重边框。
  - `MenuPopupStyle` 会在 `QEvent::Polish` 时统一对 `QMenu`、Qt 内置 `QToolTip`（`QTipLabel`）调用 `preparePopupWindow(...)`（同时关闭 `autoFillBackground`），并对未显式调用 `stylePopupList(...)` 的顶层 `Qt::Popup` `QAbstractItemView`（如 `QCompleter` 弹框）做兜底接管。
  - `scripts/check-qt-native-widgets.py` 已静态拦截：① `select.cpp` 外直接使用 `new QComboBox`；② 使用 `QCompleter` / `setCompleter(...)` 但同文件未调用 `stylePopupList`；③ `popup_surface.hpp` 外直接 `new QWidget/QFrame/QLabel(..., Qt::Popup|Qt::ToolTip)`。
- 修改弹层后，在内容密集的背景上检查四角、边框和正文遮挡，并验证过滤前后的样式一致。

## 国际化规范（i18n）

1. **以简体中文 (`zh_CN`) 为源键**：新增控件标签、菜单、对话框提示与核心层错误消息均保持简洁简体中文，不追加 `…` 或 `...`。
2. **静态控件与动态拼接规则**：
   - 静态 `QLabel`、`QAbstractButton`、`QGroupBox`、`QAction`/`QMenu`、`QComboBox` 条目、`QTabWidget` 页签（不含用户工作区标签）、`QTableWidget`/`QTreeWidget` 表头与输入框 `placeholderText` 由全局 `UiAutoTranslator` 自动接管或通过 `quesail::trText(...)` 翻译。
   - **禁止**在只读数据展示标签上被误译用户数据；若某个 `QLabel` 展示库名、表名、SQL 内容或动态数据且可能包含中文，设置 `label->setProperty("i18nSkip", true)`。
   - **所有**包含中文的 `.arg(...)` 动态格式化字符串必须先包裹 `quesail::trText(...)`：
     - 正确：`quesail::trText(QStringLiteral("已导出 %1 行到 %2")).arg(rows).arg(path)`
     - 错误：`QStringLiteral("已导出 %1 行到 %2").arg(rows).arg(path)`
     - 错误：`QStringLiteral("共 ") + QString::number(n) + QStringLiteral(" 条")`（禁止片段拼接，必须使用完整带 `%1` 的整句模板）
3. **模块边界**：禁止向 `src/sql/` 引入 Qt `i18n.hpp`，保持 SQL 编译器与前端纯 C++ 独立。
4. **同步语言包**：增删或修改中文文案后运行 `python3 scripts/extract-i18n.py` 更新 8 语种 × 13 模块 JSON 包（完整说明见 `docs/i18n-guide.md`）。

## 主题与配色规范（Theme）

1. **禁止新增硬编码颜色**：在 `apps/desktop/` 下新增或修改界面时，禁止出现硬编码 `#RGB` / `#RRGGBB` / `#AARRGGBB`、`rgb(...)` / `rgba(...)`、`QColor(r, g, b)` 或局部带颜色的 `setStyleSheet(...)`。
2. **统一从语义 Token 取色**：
   - 标准控件样式统一复用 `apps/desktop/components.hpp`，通过 `objectName` 或动态属性挂载，不在业务面板内手写色值。
   - 自定义绘制（`paintEvent`）、富文本/HTML、图标/高亮或编辑器扩展统一读取 `quesail::activeThemeSpec().colors` 与 `quesail::activeThemeSpec().editor`。
   - **禁止**仅按 `isDark ? 暗色字面量 : 亮色字面量` 二元分支，否则会破坏 `light-yellow`（浅黄护眼）、`light-green`（浅绿护眼）以及外部自定义主题。
3. **支持实时切换与例外豁免**：
   - 依赖缓存画刷或编辑器格式的自绘控件，应在主题切换刷新路径（或 `refreshTheme()` / `QEvent::PaletteChange`）重读 `activeThemeSpec()`。
   - 极少数固定语义色（如数据库环境色标识或品牌图标源文件）若确需保留字面量，必须在同行标注 `// theme-allow: <原因>`（详见 `docs/theme-guide.md`）。

## 原生窗口与显存卫生（防止 macOS `IOSurface` 膨胀）

1. **先挂载父对象，再调 `setVisible(expr)` / `show()`**：
   - 创建子控件时优先传入父对象 `parent`。
   - 若创建时未传父对象，**必须先** `layout->addWidget(w)`（且 `layout` 已绑定到父 `QWidget` 或已 `addLayout` 到父布局）后再调用 `setVisible(...)` 或 `show()`。仅 `hide()` / `setVisible(false)` 允许在挂载前调用。
   - 否则在 macOS Qt Cocoa 下，`setVisible(true)` 会先生成一个顶层 `NSWindow` 并打上 `Qt::WA_NativeWindow`，加入布局后会连带把祖先与兄弟控件升级成原生 `QCocoaWindow`，造成数百 MB 的重复 Retina `IOSurface` 帧缓冲。
2. **禁止在子控件上设置 `Qt::WA_TranslucentBackground` 或 `Qt::WA_NativeWindow`**：
   - `Qt::WA_TranslucentBackground` 仅允许用于无边框顶层弹层（统一走 `apps/desktop/popup_surface.hpp`）；子控件透明覆盖一律使用 `Qt::WA_NoSystemBackground`。
   - 禁止在 `context_menu_mac.mm` / `window_appearance.cpp` 之外直接调用 `winId()`、`effectiveWinId()`、`createWinId()`；确需例外的极少数场景必须在同行标注 `// native-widget-allow: <原因>`。
3. **堆上非模态对话框显式销毁**：
   - `new *Dialog(...)` 必须设置 `Qt::WA_DeleteOnClose`（或绑定 `finished -> deleteLater`），避免关闭后长期隐藏占用窗口与图形缓冲。
4. **全局防线与自动门禁**：
   - `apps/desktop/main.cpp` 保持开启 `Qt::AA_DontCreateNativeWidgetSiblings`。
   - 由 `scripts/check-qt-native-widgets.py`（`scripts/check-ui-standards.sh` 的 `[11/11]`）与 `quesail-memory-diagnostics` 单测共同拦截回归。

## 流畅度与主线程性能规范

1. **主线程目标预算**：事件循环滞后 P95 < 8 ms；普通交互（输入、切 Tab、滚动）无 >50 ms 同步阻塞。
2. **热路径零锁取色与早退**：`ResultModel::data()` / `DataGridModel::data()` 等高频回调必须先过滤不支持的 `role`，并复用基于 `quesail::activeThemeGeneration()` 的无锁缓存（`ResultModel::gridThemeColors()`），禁止在 `data()` 中反复调用 `activeThemeSpec()` 或构造非 `static` 正则。
3. **批量树/表更新与尺寸计算**：批量增删树节点或表格行时使用 `setUpdatesEnabled(false)`（配合 `qScopeGuard` 恢复）；大表列宽自适应使用采样 `autoFitGridColumns`，禁止无上限 `resizeColumnsToContents()` / `resizeRowsToContents()`。
4. **运行时卡顿探针**：`apps/desktop/ui_perf_monitor.hpp` 默认在应用活跃时以 50ms 心跳采集滞后与卡顿事件（窗口切后台自动暂停零 CPU），可在「内存与性能监控 → 界面流畅度」查看；设置 `QUESAIL_UI_STALL_MS=<阈值>` 可在控制台打印超阈值卡顿告警。
5. **自动门禁与压测**：`scripts/check-ui-perf.py --all`（`scripts/check-ui-standards.sh` 的 `[12/12]`）全量扫描拦截嵌套 `QEventLoop::exec()`、`processEvents()`、无上限 `resize*ToContents()` 与热路径 `activeThemeSpec()`；`quesail-ui-perf-tests` 已接入 CI，离线覆盖卡顿监控、50,000 行网格热路径、大脚本编辑与 4 主题往返切换。

## 提交前自动检查

开发完成后，在提交前运行：

```bash
bash scripts/check-ui-standards.sh
```

如需在本地 `git commit` 时自动拦截违规改动，可启用仓库内置 Hook：

```bash
git config core.hooksPath .githooks
```
