# Quesail Web Platform Docker 部署与构建指南

## 1. 镜像版本说明

- **`full`（推荐，`latest` / `full` / `vX.Y.Z-full`）**：包含 Web SPA + Go 控制面 + C++20 `quesail-worker` + 6 个多模 Go Worker + OpenJDK 17 JRE + `quesail-jdbc-bridge.jar`，支持全部内置原生驱动与自定义 JDBC 驱动扩展。
- **`slim`（`slim` / `vX.Y.Z-slim`）**：不包含 OpenJDK 与 JDBC 桥接，体积更小，适合仅使用 PostgreSQL / MySQL / MariaDB / Oracle / SQLite / MSSQL / MongoDB / Redis / Elasticsearch / MQ / K8s / SSH 等原生驱动的环境。

---

## 2. 快速部署（拉取镜像，零源码依赖）

### 2.1 默认单机开箱版（内置 SQLite）

```bash
cd deploy/docker
cp .env.example .env   # 可按需修改端口、域名或数据库密码
docker compose up -d
```

服务就绪后访问 `http://localhost:8080`。数据卷 `quesail_data` 会自动生成并持久化 `.jwt_secret`、`.master_key` 与业务库文件。

### 2.2 外置业务库与 HTTPS（Profile 组合）

```bash
# 启用 PostgreSQL 16 作为平台业务元数据库
QUESAIL_DB_DRIVER=postgresql \
QUESAIL_DB_DSN="postgres://quesail:${POSTGRES_PASSWORD}@postgres:5432/quesail?sslmode=disable" \
docker compose --profile postgres up -d

# 启用 MySQL 8.0 作为平台业务元数据库
QUESAIL_DB_DRIVER=mysql \
QUESAIL_DB_DSN="quesail:${MYSQL_PASSWORD}@tcp(mysql:3306)/quesail?charset=utf8mb4&parseTime=true" \
docker compose --profile mysql up -d

# 启用 Caddy 自动 HTTPS 反向代理（需将 QUESAIL_DOMAIN 指向公网域名）
QUESAIL_DOMAIN=db.example.com docker compose --profile tls up -d

# 使用外部 Oracle 19c+（纯 Go go-ora 驱动，无需 Instant Client）
QUESAIL_DB_DRIVER=oracle \
QUESAIL_DB_DSN="oracle://quesail:<ORACLE_PASSWORD>@oracle-host:1521/ORCLPDB1" \
docker compose up -d
```

---

## 3. 从本地源码构建并启动（Docker Compose Override）

```bash
# 从仓库根目录或 deploy/docker 目录执行
docker compose \
  -f deploy/docker/docker-compose.yml \
  -f deploy/docker/docker-compose.build.yml \
  up -d --build

# 仅构建 Slim 版：
QUESAIL_DOCKERFILE=Dockerfile.slim QUESAIL_TAG=local-slim \
docker compose \
  -f deploy/docker/docker-compose.yml \
  -f deploy/docker/docker-compose.build.yml \
  up -d --build
```

---

## 4. 构建并推送多架构镜像（`linux/amd64` + `linux/arm64`）

### 4.1 本地脚本一键构建/推送

```bash
# 先登录目标镜像仓库（例如 GHCR 或私有 Harbor）
echo "$CR_PAT" | docker login ghcr.io -u <username> --password-stdin

# 仅构建本机架构 Full 镜像
scripts/docker-build-push.sh --variant full

# 同时构建 Full + Slim 多架构镜像并推送至仓库（含 :latest / :full / :slim 标签）
scripts/docker-build-push.sh \
  --registry ghcr.io/duhbbx \
  --variant all \
  --tag v0.62.0 \
  --push \
  --latest
```

### 4.2 GitHub Actions 自动构建与推送

仓库已配置 [`.github/workflows/publish-docker.yml`](../../.github/workflows/publish-docker.yml)：
- 推送 `vX.Y.Z`、`vX.Y.Z-beta.N`、`vX.Y.Z-rc.N` 标签时自动触发原生 `ubuntu-24.04`（`amd64`）+ `ubuntu-24.04-arm`（`arm64`）构建、容器冒烟检查及多架构 Manifest 合并推送到 `ghcr.io/<owner>/quesail-web`。
- 支持在 GitHub Actions 页面手动触发 `workflow_dispatch`（可选 `variant`: `all`/`full`/`slim`、自定义 `tag_override`，以及可选同步推送至 Docker Hub）。
