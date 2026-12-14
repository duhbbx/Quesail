# Quesail 主题系统开发与定制指南 (Theme Guide)

Quesail 桌面端与 SQL 编辑器的配色已抽离为基于语义 Token 的独立主题体系，支持 JSON 驱动主题定义、内置多套配色、跟随系统深浅色，以及运行时外部主题包热导入。

## 1. 内置主题一览

| 主题 ID (`id`) | 名称 | 深色 (`isDark`) | 适用场景 | JSON 路径 |
|---|---|---|---|---|
| `light` | 经典浅色 | `false` | 日间默认高对比浅灰蓝工作台 | `resources/themes/light.json` |
| `dark` | 经典深色 | `true` | 夜间低眩光深蓝灰工作台 | `resources/themes/dark.json` |
| `light-yellow` | 浅黄护眼 | `false` | 暖米黄纸张质感，减弱蓝光刺眼感 | `resources/themes/light-yellow.json` |
| `light-green` | 浅绿护眼 | `false` | 柔和薄荷浅绿底色，适合长时间查询开发 | `resources/themes/light-green.json` |

另外支持设置值为 `"system"`（**跟随系统**），桌面端会自动依据系统明暗偏好映射到 `"light"` 或 `"dark"`。

## 2. 主题 JSON 结构 (`resources/themes/theme-schema.json`)

每套主题为单个 JSON 文件，分为顶层元信息、`colors`（UI 控件 Token）与 `editor`（SQL/JSON/日志编辑器与语法高亮 Token）三部分：

```json
{
  "id": "my-custom-theme",
  "name": "我的自定义主题",
  "description": "简短描述",
  "author": "Author",
  "version": 1,
  "isDark": false,
  "colors": {
    "bgCanvas": "#...",
    "bgSurface": "#...",
    "bgSubtle": "#...",
    "bgToolbar": "#...",
    "bgPanelHeader": "#...",
    "bgHover": "#...",
    "bgSelected": "#...",
    "bgSelectedStrong": "#...",
    "bgPressed": "#...",
    "bgDisabled": "#...",
    "border": "#...",
    "borderSubtle": "#...",
    "borderToolbar": "#...",
    "borderFocus": "#...",
    "textPrimary": "#...",
    "textSecondary": "#...",
    "textMuted": "#...",
    "textDisabled": "#...",
    "textSelected": "#...",
    "accent": "#...",
    "accentHover": "#...",
    "accentSoft": "#...",
    "accentBorder": "#...",
    "accentText": "#...",
    "accentDisabledBg": "#...",
    "accentDisabledFg": "#...",
    "tabInactiveBg": "#...",
    "tabSelectedText": "#...",
    "tabSelectedBorder": "#...",
    "scrollTrack": "#...",
    "scrollHandle": "#...",
    "danger": "#...",
    "dangerHover": "#...",
    "warning": "#...",
    "success": "#...",
    "badgeProdBg": "#...",
    "badgeProdFg": "#...",
    "badgeStagingBg": "#...",
    "badgeStagingFg": "#...",
    "badgeTestBg": "#...",
    "badgeTestFg": "#...",
    "badgeDevBg": "#...",
    "badgeDevFg": "#...",
    "menuPopupBg": "rgba(...,0.98)",
    "menuPopupSelectedBg": "#...",
    "menuPopupSelectedFg": "#...",
    "toolbarPopupSelectedBg": "#...",
    "toolbarPopupSelectedFg": "#..."
  },
  "editor": {
    "background": "#...",
    "foreground": "#...",
    "currentLineBg": "#...",
    "selectionBg": "#...",
    "selectionFg": "#...",
    "gutterBg": "#...",
    "gutterText": "#...",
    "gutterMarker": "#...",
    "gutterErrorMarker": "#...",
    "gutterWarningMarker": "#...",
    "gutterBreakpoint": "#...",
    "gutterBookmark": "#...",
    "keyword": "#...",
    "stringLiteral": "#...",
    "number": "#...",
    "comment": "#...",
    "operatorSymbol": "#...",
    "identifierSchema": "#...",
    "identifierAlias": "#...",
    "functionName": "#...",
    "variableName": "#...",
    "quotedIdentifier": "#...",
    "errorText": "#...",
    "errorUnderline": "#...",
    "errorBg": "#...",
    "warningUnderline": "#...",
    "warningBg": "#...",
    "pairBg": "#...",
    "diffHighlightBg": "#...",
    "debugLineBg": "#...",
    "foldBadgeBg": "#...",
    "foldBadgeFg": "#...",
    "prefixColumn": "#..."
  }
}
```

如果省略部分可选 Token，解析器 `quesail::parseThemeSpecJson` 会自动按 `isDark` 从经典浅色或经典深色基准主题补齐缺省值。

## 3. 外部主题导入与开发工作流

- **运行时导入**：可通过桌面端菜单 **视图 → 界面主题 → 导入主题 JSON** 选择新主题，系统校验通过后会自动保存到 `<dataDir>/themes/<id>.json` 并立即生效。
- **导出基准模板**：点击 **视图 → 界面主题 → 导出当前主题模板** 可直接导出完整 Token 的 JSON 模板。
- **内置新主题**：将新 `<id>.json` 放入 `resources/themes/` 并在 `themes.qrc` 与 `src/core/ui_theme.cpp` 的内置列表登记即可。

## 4. 对比度与完整性校验

```bash
python3 scripts/check-themes.py
```

脚本会校验所有主题是否满足 `theme-schema.json` 必填字段、颜色格式合法性，以及主文字在画布/表面/编辑器背景上的对比度是否满足 WCAG AA（≥ 4.5:1）。

## 5. 给其他 AI 的新主题生成 Prompt 模板

```text
请以 `resources/themes/light.json`（或 `dark.json`）为基准，并遵循 `resources/themes/theme-schema.json` 规范，为 Quesail 设计一套名为 `<theme-id>` 的完整 JSON 主题。
要求：
1. 必须包含全部 `colors`（44 项）与 `editor`（33 项）语义色值，风格协调统一。
2. 保证 `textPrimary` 在 `bgCanvas`/`bgSurface` 上、以及 `editor.foreground` 在 `editor.background` 上的 WCAG 对比度均 ≥ 4.5:1。
3. 保证 SQL 关键字、字符串、数字、注释、别名与报错下划线在编辑器背景下清晰可辨。
4. 如放入 `resources/themes/<theme-id>.json`，请运行 `python3 scripts/check-themes.py` 验证全部检查通过。
```
