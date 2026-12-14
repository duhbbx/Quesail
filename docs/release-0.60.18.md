# Quesail 0.60.18 发布说明

- 修复右键菜单中在有二级菜单项与普通菜单项之间切换 hover 时的明显卡顿问题：
  - 在 `ChromeStyle` 与 `ContextMenu::ColumnStyle` 中统一配置 `SH_Menu_SloppySubMenus`、`SH_Menu_SubMenuPopupDelay`、`SH_Menu_SubMenuSloppyCloseTimeout`、`SH_Menu_SubMenuSloppySelectOtherActions`、`SH_Menu_SubMenuUniDirection` 与 `SH_Menu_SubMenuUniDirectionFailCount`，消除平台默认 1000 ms 延迟锁定，并保留向子菜单斜向移动时的防误关保护。
  - 在 `preparePopupWindow` 中对窗口属性与不透明度设置增加状态守卫，减少无意义重复调用。
- 顺带优化同类弹窗与悬停渲染开销：
  - 优化 `UiAutoTranslator` 对 `QMenu` 显示事件的本地化快路径：普通菜单直接翻译并仅在文本变化时调用 `adjustSize()`，避免每次弹出/切换子菜单时重建翻译队列或派发冗余 `LanguageChange` 与重排，同时保持 `aboutToShow` 动态项与 `QWidgetAction` 子控件翻译完整有效。
  - 优化 `Select` 下拉框 `showPopup` 与 `eventFilter`：合并单次 `setGeometry` 定位并增加 `windowOpacity` 守卫，减少弹出抖动。
  - 缓存 `DiagnosticCard` 的主题样式表与标题颜色，避免每次悬停弹出重复解析 QSS。
- 新增 `UiTest::submenuHoverSwitchingIsResponsiveAndPreservesDiagonalEntry` 与 `ThemeSystemTest::menuShowRetranslationSkipsRedundantRelayoutAndTranslatesDynamicActions` 回归测试。
