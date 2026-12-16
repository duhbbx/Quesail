# Quesail Web Platform Deployment Guide

Quesail Self-Hosted Web Workbench & Governance Platform supports **Docker / Docker Compose** (`slim` and `full` images) as well as **Native Binary + systemd** deployment.

## 1. Docker Image Variants

| Variant | Dockerfile | Contents | Recommended For |
| --- | --- | --- | --- |
| **Slim (Default)** | `deploy/docker/Dockerfile.slim` | `apps/web` SPA + Go `quesail-web` (`CGO_ENABLED=0`) + C++ `quesail-worker` + native C/C++ DB/SSH libs | Production MySQL/PG/Oracle/SQLite/SSH deployments |
| **Full** | `deploy/docker/Dockerfile.full` | Everything in `slim` + **Eclipse Temurin JRE 21** + JDBC Bridge directory | Environments needing JDBC drivers (DM8, KingbaseES, Db2, Hive, Spanner) |

Build locally from repository root:

```bash
docker build -f deploy/docker/Dockerfile.slim -t quesail/web:v1.0.0-slim .
docker build -f deploy/docker/Dockerfile.full -t quesail/web:v1.0.0-full .
```

## 2. Docker Compose Quickstart & Production Wiring

### A. Single-Node SQLite Quickstart (Zero External DB)

> **Warning**: Embedded SQLite runs with WAL + single-writer serialization and is intended for single-instance evaluation/small teams. Use MySQL 8.0+, PostgreSQL 13+, or Oracle 19c+ for production.

```bash
cd deploy/docker
export QUESAIL_MASTER_KEY="$(openssl rand -hex 32)"
export QUESAIL_JWT_SECRET="$(openssl rand -hex 32)"
docker compose up -d
```

Open `http://localhost:8080` — first launch redirects to `/bootstrap` to initialize the `SuperAdmin` account.

### B. PostgreSQL / MySQL Production Stack + Caddy Auto-HTTPS

```bash
cd deploy/docker
export QUESAIL_MASTER_KEY="$(openssl rand -hex 32)"
export QUESAIL_JWT_SECRET="$(openssl rand -hex 32)"
export QUESAIL_DOMAIN="db.example.com"
export QUESAIL_DB_DRIVER="postgresql"
export POSTGRES_PASSWORD="<set-strong-password>"
export QUESAIL_DB_DSN="postgres://quesail:${POSTGRES_PASSWORD}@postgres:5432/quesail?sslmode=disable"

docker compose --profile postgres --profile tls up -d
```

For MySQL 8.0:

```bash
export QUESAIL_DB_DRIVER="mysql"
export MYSQL_PASSWORD="<set-strong-password>"
export QUESAIL_DB_DSN="quesail:${MYSQL_PASSWORD}@tcp(mysql:3306)/quesail?charset=utf8mb4&parseTime=true"
docker compose --profile mysql --profile tls up -d
```

### C. External Oracle 19c+ Business Metadata Database

`quesail-web` uses pure-Go `github.com/sijms/go-ora/v2` (`CGO_ENABLED=0`), requiring **no Oracle Instant Client** for the metadata store. Use standard EasyConnect DSN (`host:port/service_name`):

```bash
export QUESAIL_DB_DRIVER="oracle"
export QUESAIL_DB_DSN="oracle://quesail:strong_ora_pass@oracle-db.internal:1521/ORCLPDB1"
docker compose up -d
```

> Note: `go-ora` does not read local `tnsnames.ora` or legacy `cwallet.sso` Oracle Wallet files. If your metadata DB requires TNS/Wallet, host the metadata DB on MySQL/PostgreSQL and connect Oracle as a managed data asset through `quesail-worker`.

## 3. Native Linux Deployment (`systemd`)

1. Install binaries and static assets:
   - `/usr/local/bin/quesail-worker`
   - `/usr/local/bin/quesail-web`
   - `/opt/quesail/web/` (built `apps/web/dist`)
2. Create system user and state directories:

```bash
sudo useradd --system --home-dir /var/lib/quesail --shell /usr/sbin/nologin quesail
sudo mkdir -p /etc/quesail /var/lib/quesail/data /var/lib/quesail/recordings
sudo chown -R quesail:quesail /var/lib/quesail
```

3. Create `/etc/quesail/web.env` (`chmod 0600`):

```ini
QUESAIL_LISTEN_ADDR=:8080
QUESAIL_DB_DRIVER=postgresql
QUESAIL_DB_DSN=postgres://quesail:secret@127.0.0.1:5432/quesail?sslmode=disable
QUESAIL_MASTER_KEY=<64-hex-chars>
QUESAIL_JWT_SECRET=<64-hex-chars>
QUESAIL_RECORDINGS_DIR=/var/lib/quesail/recordings
QUESAIL_RECORDING_MAX_BYTES=52428800
```

4. Install and enable units:

```bash
sudo cp deploy/systemd/quesail-worker.service /etc/systemd/system/
sudo cp deploy/systemd/quesail-web.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now quesail-worker quesail-web
```

## 4. Security Baseline Notes

- **Master Key & Secrets**: Asset passwords and SSH private keys are encrypted at rest using AES-256-GCM via `QUESAIL_MASTER_KEY`. Back up `QUESAIL_MASTER_KEY` securely.
- **Worker Socket**: `/run/quesail/worker.sock` is created under mode `0700` directory with `0600` socket permissions so only `quesail` user processes can issue Worker RPCs.
- **SSH Recording Storage**: Recordings capture **stdout/stderr only** (never raw stdin passwords) as `.cast.gz` bounded by `QUESAIL_RECORDING_MAX_BYTES` (default 50 MiB). If running multiple replicas behind a load balancer, mount `/var/lib/quesail/recordings` on shared storage (NFS/EFS/S3).
