# Quesail 发版前多平台 15 分钟人工验收清单

适用于单人开发节奏（配合 CI 自动门禁与 `scripts/check-package-startup.py` 打包冒烟）。日常 `beta` 预览版完成第 1–4 项即可；正式版（`vX.Y.0`）额外完成第 5 项。

---

## 1. 自动化门禁核对（约 2 分钟）

- [ ] 本地门禁全部通过：`bash scripts/check-ui-standards.sh`（16/16，8 语言 i18n 100.0%）。
- [ ] GitHub Actions `Tagged release` / `Desktop builds` 全平台绿灯：
  - [ ] macOS Arm / Intel / Universal 打包与 `scripts/check-package-startup.py` 通过。
  - [ ] Windows 11 / 10 / 7 `scripts/check-windows-startup.py` 通过（含 Win7 PE 导入表与驱动检查）。
  - [ ] Linux 发行版（含 `rocky9`、`glibc231` / Ubuntu 20.04 容器）`ldd`、`--max-glibc 2.31`、工作区截图与 `quesail-cli` JSON 冒烟通过。
- [ ] 核对 `docs/release-<version>.md` 重点更新与 `SHA256SUMS.txt` 已生成。

---

## 2. Tier-1 五大真库黄金 6 步回归（有测试库时执行）

使用 `scripts/run-tier1-live-regression.py` 对当前可用的真库（MySQL 8 / PostgreSQL / 达梦 DM8 / Oracle / SQL Server）跑一遍端到端链路（建表与分区 → 导航树读取 → 增删改查 → 表设计读取 → 单对象批量生成 SQL → 分区清理与删表）：

```bash
# 查看各引擎环境变量配置情况
python3 scripts/run-tier1-live-regression.py --list

# 生成临时 docker-compose 模板（切勿提交密码到仓库）
python3 scripts/run-tier1-live-regression.py --compose-template

# 执行已配置的真库回归（默认必跑 SQLite 本地夹具）
python3 scripts/run-tier1-live-regression.py --env-file ~/.config/quesail/tier1-live.env
```

- [ ] `sqlite` 必过；当次改动涉及的 Tier-1 引擎全部 `PASS`（若踩到新坑，补成对应 Mock 单测）。

---

## 3. macOS 主力机验收（约 3 分钟）

- [ ] 按规范退出旧实例、替换 `/Applications/Quesail.app`、重启并确认单实例运行。
- [ ] 运行 `bash scripts/prune-app-copies.sh --apply` 清理临时打包副本，防止 Spotlight 出现多个 Quesail。
- [ ] 验证既有连接、已记住的密码与打开的查询标签页正常恢复。
- [ ] 抽查本版重点功能（例如：分区表展开含义、达梦建表引号、分区管理 SQL 高亮/格式化/复制）。
- [ ] 快速切换 `light` / `dark` 主题，用中文输入法在 SQL 编辑器与表格单元格输入正常。

---

## 4. Windows 11 VM 快照 6 步验收（约 5 分钟）

> 使用 VMware Fusion / UTM 保存干净快照，测完一键回滚。

- [ ] **覆盖安装**：安装新版本，确认旧连接与标签页保留、无弹窗报错。
- [ ] **DPI 缩放**：在 125% 或 150% 缩放下检查导航树、工具栏、表设计标签页与弹窗无文字裁切/重叠。
- [ ] **4 套主题**：依次切换 `light` / `dark` / `light-yellow` / `light-green`，确认按钮与状态文字对比度清晰。
- [ ] **中文输入法**：在 SQL 编辑器、搜索框、表单元格中输入中文无丢字或候选框偏移。
- [ ] **双通道驱动**：各测 1 次原生驱动（SQLite / MySQL / PG）与 1 次 JDBC 驱动（确认缺失 JRE 时可正常引导下载）。
- [ ] **文件对话框**：执行一次导出 SQL / 数据库转储，确认路径选择与保存成功。

---

## 5. 正式版专属：Windows 7 & 国产 Linux / 麒麟 V10 SP1（约 5 分钟）

仅在切 `vX.Y.0` 正式版前执行：

- [ ] **Windows 7 x64 快照**：安装/解压 Win7 包 → 正常启动 → 打开 1 个连接执行 `SELECT 1` → 若提示缺少 UCRT，确认引导文案清晰。
- [ ] **Linux / 麒麟 V10 SP1**：在对应虚拟机或桌面容器启动 `glibc231` 包 → 检查中文字体显示、系统文件框、窗口缩放无白屏或闪退。

---

## 6. Beta 通道观察与问题闭环

- [ ] 先发布 `vX.Y.0-beta.N`（GitHub Pre-release），观察 CI 与少量早期用户反馈。
- [ ] 遇到特定环境报错时，导出脱敏诊断包（`scripts/export-diagnostic-bundle.py`）定位原因。
- [ ] 修复后同步沉淀一条自动化单测，再打 `vX.Y.0` 正式版并切 `main` 到下一个 `X.(Y+1).0-dev`。
