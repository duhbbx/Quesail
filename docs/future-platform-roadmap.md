# Quesail 远期平台与企业级堡垒机演进规划（Phase 2+）

> 本文聚焦于当前 [桌面增强与企业级自托管 Web 平台 PRD（v2）](platform-and-workbench-prd.md) 完成之后的 **中长期演进方向**——涵盖 **统一堡垒机/跳板机、数据库协议代理、内网穿透 Edge Agent、特权账号托管（PAM）、数据合规治理、GitOps / 无锁变更、AIOps 容灾演练**，以及将 **Quesail 原生桌面端与企业 Web 平台打通的混合协同架构**。

---

## 演进全景总览

```mermaid
flowchart LR
  P1["Phase 1（当前 PRD）<br/>Web 工作台 + Go/Worker<br/>RBAC + 工单审批流 + 巡检/慢SQL"] --> P2["Phase 2 · 堡垒机与统一安全接入<br/>协议级 DB Proxy + Edge Agent<br/>多级跳板机 + 改密托管 + 桌面连平台"]
  P2 --> P3["Phase 3 · DataOps 与安全合规<br/>敏感数据自动分级 + 导出隐写水印<br/>GitOps PR 评审 + gh-ost 无锁变更"]
  P3 --> P4["Phase 4 · AIOps 与高可用集群<br/>K8s Helm HA + S3/Redis 解耦<br/>异常自动归因 + 定期自动恢复演练"]
```

---

## 一、统一堡垒机、跳板机与特权访问管理（PAM / Bastion）

当前 PRD 已经覆盖 Web SSH、asciinema 录屏、高危命令拦截与 SFTP；下一步可以升级为完整意义的企业级堡垒机与特权接入中心：

### 1. 数据库协议代理堡垒机（Zero-Password Wire Proxy）
- **核心价值**：用户即使使用自己的本地 Navicat / DataGrip / `psql` / `mysql` CLI，也**无需知道生产数据库真实密码**，全部通过 Quesail 代理连接。
- **能力设计**：
  - Go 网关监听 MySQL / PostgreSQL / Redis / SQL Server / Oracle 等原生协议代理端口；
  - 用户通过工单或权限授权获取一次性或有时效的 **Proxy 临时票据**（如 2 小时有效）；
  - 客户端连代理端口，Go 网关代持真实凭据转发至后端库，并在协议层实时应用 `sql_policy_guard` 高危拦截、动态字段脱敏与全量 SQL 审计。

### 2. 内网穿透与跨 VPC 边缘代理（Edge Agent）
- **核心价值**：解决“控制面部署在总部云/内网，而被管理数据库和服务器分布在不同客户 VPC / 客户现场机房且没有公网 IP”的痛点。
- **能力设计**：
  - 提供纯 Go 静态编译的轻量单二进制 `quesail-edge`（可运行在 Linux / macOS / Docker）；
  - 内网节点**主动出站**通过 mTLS + WebSocket/QUIC 反向注册到中心 `quesail-web`（无需在防火墙开放任何入站端口）；
  - 按 **网域（Network Zone）** 分组管理内网集群，SQL 查询、SSH 会话、健康巡检自动经由所属网域的健康 Edge 节点隧道转发。

### 3. 多级跳板机编排与统一资产网域（Jump Host Pool）
- **核心价值**：把分散在单个连接里的 SSH 跳板配置升级为平台级**可复用跳转拓扑**。
- **能力设计**：
  - **网域与跳板机组**：配置 `网域 -> [主跳板机 A, 备跳板机 B] -> 多级链式网关`（例如 `总部堡垒机 -> IDC 跳板机 -> 内网目标主机/数据库`），支持健康检查与故障自动切换；
  - 复用桌面端已沉淀的 `ssh_network_profiles` 与多跳能力，在平台侧统一分发网络配置，团队成员建连或 Web SSH 登录自动继承路由。

### 4. 特权账号托管、定期改密、JIT 提权与协同会话
- **特权账号托管与自动改密（Password Vault & Rotation）**：
  - 自动纳管数据库 `root`/`sa`/`SYS` 与服务器管理员账号；
  - 支持按 Cron 策略自动生成强密码并登录目标库/主机改密，同时双写新旧密码校验确保平滑过渡，内置 Vault 加密存储并对接 HashiCorp Vault / 云 KMS。
- **Just-In-Time (JIT) 零常驻特权**：平时所有人对生产资产“零默认权限”，需要排障时发起限时工单审批通过后自动下发 30 分钟～4 小时临时权限，到期毫秒级自动回收并断连。
- **实时会话协同（Session Shadowing & Takeover）**：管理员实时观摩正在操作生产终端的 SSH 会话，支持双人配对指导（协同键入）、只读旁观、紧急接管或一键阻断。

### 5. 图形化远程桌面纳管（RDP / VNC / Windows Server）
- 对于 Windows 数据库服务器、Jumpbox 桌面或内部 B/S 后台，集成 `guacd`（Apache Guacamole）网关协议，在浏览器内免客户端访问 **RDP / VNC**，并支持鼠标键盘权限开关、剪贴板管控、画面水印与视频录屏审计。

---

## 二、数据安全治理与合规中心（Data Security & Compliance）

1. **敏感数据自动发现与分类分级（PII Discovery）**
   - 定时对新上线库表执行有界抽样 + 列名/注释语义扫描（结合正则规则与可选本地 AI 分类），自动识别手机号、身份证、银行卡、密码哈希、API Key 并打上 `L1公开 / L2内部 / L3敏感 / L4机密` 标签；
   - 分级标签自动联动 **动态脱敏规则** 与 **高敏感表导出/查询强制审批**。
2. **导出文件隐写溯源水印（Data Leakage Forensics）**
   - 对平台导出的 `.xlsx` / `.csv` / `.pdf` 文件，自动注入可见页眉水印与**不可见零宽字符/元数据数字指纹**（编码 `导出人ID + 工单ID + 时间戳`），一旦发生文件截图或二次传播外泄可反向溯源。
3. **异常访问行为风控与合规报告**
   - 内置风控规则：非工作时间访问生产敏感表、短时间内大量遍历全库导数、高频尝试高危指令/提权操作；命中后支持企业 IM 实时告警并可选自动冻结临时票据；
   - 一键生成面向 **等保 2.0 / SOC 2 / ISO 27001** 的季度/月度数据库运维审计报告。

---

## 三、数据库 DevOps、GitOps 与无锁变更流水线

1. **GitOps Schema 管线与 PR/MR 自动 SQL 评审机器人**
   - 对接 GitHub / GitLab / Gitee Webhook；开发提交 Flyway / Liquibase / 纯 `.sql` 迁移脚本 PR 时，后端调用 `quesail-worker` 的 66+ 方言编译器与 [sql_policy_guard.hpp](file:///Users/a9/Projects/Quesail/include/quesail/sql_policy_guard.hpp) 自动在 PR 评论区贴出：语法风险、破坏性变更告警、估算影响范围与缺失索引提醒，合入主干后自动创建或触发对应发布工单。
2. **大表无锁在线变更编排（Online DDL）**
   - 针对千万级以上大表的 `ALTER TABLE`，工单执行引擎自动识别行数/体积阈值，支持调用 **MySQL `gh-ost` / `pt-online-schema-change`**、**PostgreSQL `CREATE INDEX CONCURRENTLY` / `pg_repack`**；
   - 执行面板实时监控目标库主从复制延迟（Replication Lag）与活跃连接数，超阈值自动降速或暂停，支持人工一键 Cut-Over 切表。
3. **影子库 / 沙箱 Dry-Run 仿真校验**
   - 高风险工单在正式上生产前，允许自动在只读/快照克隆库上预执行一遍 DDL/DML，实测耗时、锁类型与校验结果，验证通过后再进入 DBA 最终放行。

---

## 四、AIOps 自治值守、容量预测与自动化容灾演练

1. **全栈指标采集与表空间/磁盘容量预测**
   - 提供指标 exporter 对接 Prometheus / Grafana，持续采集 QPS、TPS、连接池水位、Buffer Hit、主从延迟与表空间增长曲线，提前 N 天预测磁盘/自增 ID 耗尽风险。
2. **AIOps 自动故障归因值守**
   - 当监控发现连接数打满、锁等待雪崩、CPU 突发飙升或慢查询突增时，平台自动抓取现场（会话/锁树/执行计划/最近变更工单），交由 AI 生成根因时间线与可执行止损/索引优化工单草案推送至值班人。
3. **自动备份编排与“定期自动恢复演练”**
   - 在现有 [recovery_wizard.cpp](file:///Users/a9/Projects/Quesail/src/core/recovery_wizard.cpp) 与 [backup](file:///Users/a9/Projects/Quesail/apps/desktop/quick_backup.cpp) 能力基础上增加**自动化恢复演练**：定时自动取最近一次备份在隔离容器/沙箱库中还原并跑 `COUNT(*)` / 业务校验 SQL，确保“备份真正可恢复”，而不是等到真故障才发现备份坏了。

---

## 五、桌面端 ↔ 企业 Web 平台双向协同（混合云工作模式）

这是 Quesail 相比纯 Web 工具（CloudBeaver / Bytebase）和纯单机工具（Navicat）最独特的**双端协同护城河**：

- **零配置安全登录团队工作区**：个人打开本地 Qt 原生 **Quesail 桌面端**，登录企业自托管 Web 平台（支持 OIDC/SSO）；
- **零密码受控接入**：桌面端从平台同步可见的受权连接列表与环境分级水印，通过平台代理端口/临时票据直接建立连接——**本地完全不存数据库密码与私钥，全部受 RBAC 与审计中心约束**；
- **原生极致工具链 + 企业审批闭环**：开发者在桌面端享受 66+ 方言本地编译器、ER 建模、多屏查询网格与本地调试器；写好的 DDL/DML 变更直接在桌面端点击“**提交到企业审批流**”发起工单，审核人也能在桌面端或 IM 收到提醒并批复。

---

## 六、外部审批联动、K8s 深化与多副本高可用架构

1. **外部 IM / ITSM 审批双向联动**
   - 支持 **飞书 / 钉钉 / 企业微信** 交互式消息卡片（审核人在聊天框直接点击“同意 / 驳回 / 填写意见”通过签名回调推进 Quesail 审批流节点），以及 Jira / ServiceNow / 飞书审批单双向状态同步。
2. **Kubernetes 云原生资产动态发现与 Pod 运维**
   - 接入 K8s API 自动发现集群内 StatefulSet / Service / Operator 托管的数据库实例；
   - 在 Web 工作台内直接支持受 RBAC 管控的 Pod 日志流查看、`kubectl exec` 审计终端（同样走 asciinema 录屏与高危拦截）。
3. **多副本高可用与生态开放**
   - **Helm Chart 高可用部署**：Go 控制面无状态水平扩展，会话与限流状态外置至 **Redis**，asciinema 录屏与导出大文件统一写入 **S3 / 阿里云 OSS / 腾讯云 COS / MinIO**（解决多副本本地盘分裂问题）；
   - **完整开放 OpenAPI + Terraform Provider**：支持基础设施即代码（IaC）自动化纳管数千个团队数据源、环境策略、脱敏规则与 RBAC 角色。

---

## 七、分期演进节奏与 Phase 1 预留设计清单

| 阶段 | 聚焦主题 | 关键交付项 | 价值定位 |
| --- | --- | --- | --- |
| **Phase 2** | **堡垒机接入与混合协同** | 多级跳板机/网域、`quesail-edge` 内网穿透、数据库协议代理、桌面端登录企业 Web 平台、IM 审批卡片 | 让个人桌面端与内网隔离资产无缝、零密码安全纳入企业治理 |
| **Phase 3** | **DataOps 与深度合规** | 特权账号自动改密 + JIT 提权、GitOps PR 评审、`gh-ost` 无锁变更、敏感数据自动扫描分级、导出隐写水印 | 满足中大型研发团队自动化发布与等保/金融级安全审计要求 |
| **Phase 4** | **AIOps 与多副本高可用** | Helm 多副本 HA + Redis/S3 存储解耦、Prometheus 监控与容量预测、AIOps 现场归因、定期自动恢复演练、RDP/VNC | 升级为可支撑千人以上研发与运维集群的高可用自治数据平台 |

### Phase 1（当前 PRD）必须顺手预留的扩展接缝

为了让后续 Phase 2–4 可以**零推翻重构、平滑插拔演进**，在即将冻结的 Wave 0 契约中需提前预留以下抽象接口：

1. **文件存储抽象接口（`RecordingStorage` / `ArtifactStorage`）**：当前录屏与导出包写本地磁盘，接口按 `Put / OpenStream / Delete` 抽象，Phase 4 接入 S3/MinIO 只需新增一个实现类。
2. **连接网域与代理通道字段**：资产表 `data_asset` 预留 `network_zone_id` 与 `jump_profile_id`，Go 网关派发任务预留路由判断，方便 Phase 2 无缝接入 `quesail-edge` 与多级跳板机。
3. **工单事件总线与外部审批回调钩子**：审批节点驱动逻辑通过内部事件发出（`ticket.pending_approval`、`ticket.executed`），外发 Webhook 与回调接口从 Day 1 设计好幂等签名验签，后续直接对接飞书/钉钉/GitHub PR 机器人。
