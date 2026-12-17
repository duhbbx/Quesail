# Quesail 离线驱动与 Full-OSS 免安装包指南

Quesail 默认安装包与 Portable 版已内置 SQLite、PostgreSQL、MySQL/MariaDB、ClickHouse、DuckDB、MongoDB、Elasticsearch、Kafka、RabbitMQ、MQTT、NATS、Pulsar、etcd、Consul、ZooKeeper、Nacos、主流向量库及对象存储等原生驱动，并附带 `quesail-jdbc-bridge.jar`。

对于需要 JDBC 桥接的 16 种数据库，GitHub Release 与本地脚本提供两种补充方案。

---

## 一、公开 Release 随附的 OSS 离线包与 Full-OSS 版

每次正式发版与 Beta 预览都会自动在 GitHub Releases 提供以下可直接公开再分发的开源驱动产物（均经过 `src/core/driver_packages.cpp` 中的 SHA-256 校验）：

1. **`Quesail-<version>-Drivers-Offline-OSS.tar.gz`**（跨平台通用）
   包含 10 个开源协议 JDBC 驱动：`h2`、`opengauss`、`trino`、`prestosql`、`access`、`ignite2`、`hive`、`neo4j`、`spanner`、`sqlserver`。
2. **`Quesail-<version>-Win11-x64-Full-OSS-Portable.zip`** / **`Quesail-<version>-Win7-x64-Full-OSS-Portable.zip`**（Windows 全开源驱动开箱离线版）
   在标准 Windows Portable 基础上内置对应平台 JRE（Win11 内置 JRE，Win7/8 内置 JRE 17）、托管 Redis 原生库与上述 10 个开源 JDBC 驱动，解压即可离线运行 JDBC 驱动（无需再联网下载 JRE）。
3. **`Quesail-<version>-Linux-x86_64-Full-OSS-Portable.tar.gz`** / **`Quesail-<version>-Linux-aarch64-Full-OSS-Portable.tar.gz`**（通用 Linux 全开源驱动开箱离线版）
   基于 Rocky 9（`glibc >= 2.34`）Portable 组装，内置对应架构 JRE、托管 Redis 与上述 10 个开源 JDBC 驱动，解压即可离线使用。
4. **`Quesail-<version>-JRE-<platform>.tar.gz` / `.zip`**（独立 JRE 运行时按需下载组件）
   供标准安装包或标准 Portable 版客户端在「工具 → 驱动与运行时」自动/手动按需下载使用，或直接使用系统 Java 17+。

> 为遵循各数据库厂商的许可条款，Oracle（`ojdbc11`）、IBM DB2（`jcc`）、达梦（Dameng）、人大金仓（Kingbase）、华为高斯（GaussDB）、InterSystems IRIS 共 6 个专有协议驱动**不直接附带**在公开 GitHub Release 压缩包中；需要内网全量离线包请按第三节脚本自行拉取组装。

---

## 二、安装 OSS 离线驱动包（macOS / Windows / Linux）

### 方式 1：使用 `bundle-offline-drivers.py` 自动校验安装（推荐）

```bash
python3 scripts/bundle-offline-drivers.py install --from Quesail-0.61.0-Drivers-Offline-OSS.tar.gz
```

脚本会逐个核对 JAR 的 SHA-256 并自动复制到当前系统 Quesail 默认识别的 `components/` 目录：

- **macOS**：`~/Library/Application Support/Quesail/Quesail/components/<driver>/<jar>`
- **Windows**：`%LOCALAPPDATA%\Quesail\Quesail\components\<driver>\<jar>`
- **Linux**：`${XDG_DATA_HOME:-~/.local/share}/Quesail/Quesail/components/<driver>/<jar>`

### 方式 2：手动解压放入应用目录

也可以直接解压 `Quesail-*-Drivers-Offline-OSS.tar.gz`，将其中的 `components/<driver>/<jar>` 复制到上述用户目录，或直接放到便携版身旁：

- **Windows Portable**：`<Quesail 目录>\components\<driver>\<jar>`
- **Linux Portable**：`<Quesail 目录>/lib/quesail/components/<driver>/<jar>`

> 说明：macOS `.app` 已做代码签名封装，建议将驱动安装到 `~/Library/Application Support/Quesail/Quesail/components/`，避免修改 `Quesail.app` 内部破坏签名校验。

---

## 三、内网 / 离线环境自制「全 16 驱动」包（含 Oracle / 达梦 / DB2 等）

在一台可连外网的机器上执行：

```bash
# 查看全部 16 个受管驱动及协议分类
python3 scripts/bundle-offline-drivers.py list --verify-catalog --show-table

# 拉取并校验全部 16 个驱动（含 6 个专有协议驱动）并打成离线归档
python3 scripts/bundle-offline-drivers.py fetch \
  --include-proprietary \
  --out-archive Quesail-Drivers-All-Offline.tar.gz
```

如果外网访问官方 Maven Central 较慢，可指定镜像源（下载后仍严格以 `src/core/driver_packages.cpp` 的官方 SHA-256 校验，防篡改）：

```bash
python3 scripts/bundle-offline-drivers.py fetch \
  --include-proprietary \
  --mirror https://maven.aliyun.com/repository/public/ \
  --out-archive Quesail-Drivers-All-Offline.tar.gz
```

拷入内网目标机后一键安装：

```bash
python3 scripts/bundle-offline-drivers.py install --from Quesail-Drivers-All-Offline.tar.gz
```

也可在本地将专有驱动（以及仅用于内网极简分发的独立 Redis / 可选 `--jre-tar`）一并打入 Windows 或 Linux Portable 中自用（`--platform macos` 需显式加 `--allow-unsigned-macos` 并自行重签名）：

```bash
python3 scripts/bundle-offline-drivers.py fetch --include-proprietary --out-dir dist/all-drivers
python3 scripts/bundle-offline-drivers.py assemble-full \
  --platform windows \
  --include-proprietary \
  --portable Quesail-0.61.0-Win11-x64-Portable.zip \
  --drivers-dir dist/all-drivers/components \
  --redis-tar Quesail-0.61.0-Driver-Redis-windows-x86_64.tar.gz \
  --output Quesail-0.61.0-Win11-x64-Full-All-Portable.zip
```
