# Quesail

<img src="resources/branding/quesail.png" alt="Quesail app icon" width="112" height="112">

[简体中文](README.zh-CN.md) · [Roadmap](ROADMAP.md) · [Build guide](BUILDING.md) · [UI conventions](docs/ui-conventions.md) · [Apache 2.0](LICENSE)

Quesail is a native, cross-platform database and infrastructure workbench built with C++20 and Qt Widgets (with an optional Qt 5.15 / C++17 build for legacy Windows 7/8). Manage relational, analytical, NoSQL, graph, vector, time-series, streaming, SSH, and object-storage connections in one desktop workspace, alongside a built-in AI assistant and local MCP server.

## Features

### SQL Workspace & Language Tooling

- **Multi-tab SQL editor** — Independent query tabs with restorable drafts, bound `{{parameters}}`, transaction controls, and background SQL file execution.
- **Metadata-aware SQL completion** — Fuzzy subsequence completion (`abc` -> `axxxbxxxc`) with object comments, dialect keywords, schema/table context, and quiet SQL formatting.
- **Diagnostics & safety previews** — Live SQL diagnostics, query safety impact previews, SQL syntax-tree inspection, cross-dialect SQL conversion, local optimization suggestions, and server estimated execution plans.
- **Query snippets** — Save reusable SQL snippets organized into folders and compose nested `{{snippet: name}}` references with parameter binding ([Query snippets guide](docs/query-snippets.md)).
- **Result grid & export** — Bounded high-performance result table with inline editing and export to CSV, JSON, SQL, Excel, and related formats.
- **Standalone SQL tooling** — UI-independent C++ SQL frontend/compiler (`-DQUESAIL_COMPILER_ONLY=ON`, producing the `quesail-sql` CLI) supporting 100+ dialects without tying language tooling to the GUI.

### Database Objects, Schema Design & Data Editing

- **Grouped connection & object browser** — Organize connections in groups, filter system databases and schemas, browse object properties, inspect dependencies via an interactive dependency graph, and generate `CREATE`/`DROP` DDL drafts ([Database object support matrix](docs/database-object-support-matrix.md)).
- **Comprehensive object coverage** — Manage tables, views ([View guide](docs/view-objects.md)), materialized and indexed views, sequences ([Sequence guide](docs/sequence-objects.md)), functions, procedures, triggers ([Routine support](docs/routine-object-support.md)), packages with a side-by-side specification/body editor ([Package guide](docs/package-objects.md)), events and scheduled jobs (`pg_cron`, `pg_job`, MySQL events), synonyms, types/domains/extensions/foreign tables/publications/subscriptions/rules/collations, tablespaces, server accounts and ACLs, TiDB placement policies and resource groups, and Dolt branches/tags/remotes.
- **Schema & data tools** — Visual table designer, inline result-grid data editing, bulk table maintenance, synthetic data generation, cross-database search (across names, definitions, comments, and data), and database dictionary export (HTML, Markdown, Word, PDF).
- **ER modeling** — Reverse-engineer selected schemas or tables, edit relationships visually, generate `CREATE` or migration SQL, and export diagrams to PNG, Markdown, Word, or PDF (with table of contents).

### Routine Debugging

- **Interactive debugger** — Set breakpoints, inspect variables, and step through call stacks on supported PostgreSQL, Oracle, openGauss, Dameng, YashanDB, and InterSystems ObjectScript engines.
- **Trace & output workflows** — Execute routines with output inspection and trace workflows on other supported engines ([Database debugger guide](docs/design/database-debugger.md)).

### AI Assistant, Local MCP Server & Agent CLI

- **Built-in AI assistant sidebar** — Connect OpenAI-compatible or Anthropic APIs, or use local Codex / Claude Code CLIs with streaming replies, SQL preflight validation, a human-in-the-loop SQL review queue, and direct execution controls.
- **Local MCP server & Agent CLI (`quesail-cli`)** — Expose Quesail over MCP (`stdio` and loopback HTTP with Bearer token) alongside the bundled Agent Skill ([skills/quesail/SKILL.md](skills/quesail/SKILL.md)).
- **Fine-grained access control** — Per-connection permission levels (`Disabled`, `Schema`, `ReadOnly`, `DataWrite`, `FullAccess`), per-database scoping, audit logging, and desktop UI handoff (`quesail_open_object`, `quesail_open_sql_draft`).
- **Full-category MCP toolsets** — Inspect catalogs, schemas, objects, DDL, dependencies, search results, execution plans, queries, samples, statements, and snapshot sessions across SQL engines, plus dedicated tools for Redis/Valkey, MongoDB/DocumentDB, universal command/service engines, and remote SSH/SFTP hosts.

### SSH, Server & Cluster Operations

- **SSH & SFTP workspace** — Standalone SSH/SFTP connections with an interactive terminal, SFTP file browser and editor, jump-host chains, and local/remote port forwarding (including SQLite over SSH).
- **Server & cluster operations** — Inspect remote processes, Systemd units, and Docker containers, validate and reload Nginx/FRP configs, run DNS and firewall checks, search remote files, and broadcast commands across multiple hosts in a cluster.

### Object Storage & Communication Tools

- **Object storage browser** — Browse buckets and objects, upload, and download with SigV4 signing across Amazon S3, Aliyun OSS, MinIO, Qiniu Kodo, and Custom S3 endpoints.
- **Communication debugging tools** — Off-GUI-thread TCP client/server, Telnet (RFC 854), and Serial port utilities for protocol and hardware testing.

### Architecture, Security & Diagnostics

- **Responsive native architecture** — Worker-thread execution keeps network and query I/O off the GUI thread; result caches bound row count, cell copy size, and total cached bytes with no widget per cell.
- **Credential safety** — Database passwords are never stored in plain profiles, logs, test fixtures, or source control; desktop connections use manual credentials, the encrypted local store, or explicit passwordless mode.
- **Memory & profiling tools** — Built-in memory monitor dialog, multi-instance awareness, and profiling/leak-diagnostics scripts ([Profiling & memory diagnostics](docs/profiling-and-memory-diagnostics.md)).

## Supported Connections & Engines

Quesail organizes 130+ connection types across 11 categories:

| Category | Supported Engines & Services |
| --- | --- |
| **Relational** | MySQL, PostgreSQL, Oracle, SQL Server, MariaDB, IBM Db2, Firebird, Informix, InterSystems IRIS & Caché, HSQLDB, Apache Derby, Spanner (GoogleSQL / PostgreSQL) |
| **Analytics & Data Warehouses** | ClickHouse, Apache Doris, SelectDB, StarRocks, Snowflake, Amazon Redshift, Google BigQuery, Databricks SQL, Trino, PrestoSQL, Apache Hive, Spark SQL, Apache Kyuubi, Apache Impala, Dremio, Apache Phoenix, Apache Kylin, SAP HANA, Teradata, Vertica, Exasol, Databend, SingleStore, RisingWave, Materialize, Apache Cloudberry, Apache Ignite 2 & 3, Salesforce (SOQL) |
| **Distributed & Regional SQL** | OceanBase (MySQL / Oracle), TiDB, PolarDB (MySQL / PostgreSQL), PolarDB-X, GreatSQL, TDSQL MySQL, GoldenDB, Dolt, DoltgreSQL, Dameng DM8, KingbaseES, openGauss, MogDB, Huawei GaussDB, UXDB, HighGo, Vastbase, IvorySQL, YashanDB, OpenTenBase, GBase 8a / 8c / 8s, Hologres, KWDB, SUNDB, OSCAR, XuguDB, Transwarp Inceptor & ArgoDB, CockroachDB, YugabyteDB YSQL |
| **Lightweight & Edge SQL** | SQLite (local & over SSH), DuckDB, H2 / H2 Legacy, Microsoft Access, rqlite, Turso, Cloudflare D1 |
| **Document, Cache, Wide-Column & Search** | Redis, Valkey, MongoDB, Amazon DocumentDB, Elasticsearch, OpenSearch, Easysearch, Apache Solr, Meilisearch, Manticore Search, Apache Cassandra, ScyllaDB, Amazon DynamoDB, CouchDB, Couchbase, Firestore, Azure Cosmos DB, RavenDB, Apache HBase |
| **Graph & Vector** | Neo4j, NebulaGraph, Qdrant, Milvus, Weaviate, ChromaDB |
| **Time-Series** | TimescaleDB, QuestDB, TDengine, CnosDB, Apache IoTDB, InfluxDB v2 / v3, VictoriaMetrics |
| **Messaging & Streaming** | Apache Kafka, RabbitMQ, Apache RocketMQ, Apache Pulsar, MQTT, NATS JetStream, ActiveMQ Artemis, Amazon SQS, Azure Service Bus, Google Cloud Pub/Sub |
| **Configuration & Service Discovery** | etcd v3 / v2, Apache ZooKeeper, Nacos, Consul |
| **Object Storage** | Amazon S3, Aliyun OSS, MinIO, Qiniu Kodo, Custom S3 |
| **Remote SSH & Custom** | SSH / SFTP, Custom MySQL, Custom PostgreSQL, Custom JDBC, JDBCX |

Check **Tools → Drivers & Runtime** in Quesail to see which client drivers and runtime adapters are active on your machine. The Windows 7/8 compatibility package includes SQLite out of the box; optional native client SDKs and vendor JDBC drivers expand engine coverage. See the [Product roadmap](docs/product-roadmap.md) for priority and parity tracking.

## Downloads and Building

Prebuilt installers and portable archives for Windows, macOS, and supported Linux distributions are published on [GitHub Releases (Latest)](https://github.com/duhbbx/Quesail/releases/latest) (see [GitHub Actions](https://github.com/duhbbx/Quesail/actions/workflows/build.yml) for CI build artifacts and the [Build guide](BUILDING.md) for the full platform matrix and vendor SDK options).

### Download Matrix (Installers + Portable Archives)

> **Quick pick guide**:
> - **Windows 10 / 11**: pick `Win10-x64` or `Win11-x64` (`Setup.exe` for install, `Portable.zip` for unpack-and-run). **Windows 7 / 8**: use the dedicated `Win7-x64` / `Win8-x64` legacy packages (Qt 5.15, no UCRT needed).
> - **macOS**: choose `macOS-Arm` on Apple Silicon (M1–M4), `macOS-Intel` on Intel Macs, or `macOS-Universal` for a single fat binary (`Portable.zip` contains `Quesail.app`; `Setup.pkg` is the macOS installer).
> - **Linux**: for any modern distribution (`glibc >= 2.34`), download **`Quesail-<version>-Linux-x86_64-Portable.tar.gz`** (built on the low-glibc Rocky 9 baseline and works across Ubuntu 22.04+/24.04, Debian 12/13, RHEL/Rocky/Alma 9+, Fedora, Arch, openSUSE, Mint, etc.), unpack, and run `./Quesail`; or pick your distro's native `.deb` / `.rpm` / `.pkg.tar.zst`.

#### Windows (x64)

| OS Version | Installer (Daily use) | Portable (No install, extract & run `quesail.exe`) | Notes |
|---|---|---|---|
| **Windows 11 (x64)** | `Quesail-<version>-Win11-x64-Setup.exe` | `Quesail-<version>-Win11-x64-Portable.zip` | Modern Qt 6.8 MSVC edition |
| **Windows 10 (x64)** | `Quesail-<version>-Win10-x64-Setup.exe` | `Quesail-<version>-Win10-x64-Portable.zip` | Modern Qt 6.8 MSVC edition |
| **Windows 8 / 8.1 (x64)** | `Quesail-<version>-Win8-x64-Setup.exe` | `Quesail-<version>-Win8-x64-Portable.zip` | Legacy Qt 5.15 MinGW (no UCRT required; built-in SQLite) |
| **Windows 7 SP1 (x64)** | `Quesail-<version>-Win7-x64-Setup.exe` | `Quesail-<version>-Win7-x64-Portable.zip` | Legacy Qt 5.15 MinGW (no UCRT required; built-in SQLite) |

#### macOS

| Architecture | Installer (`.pkg`) | Portable (`.zip`, unpack `Quesail.app`) | Notes |
|---|---|---|---|
| **Apple Silicon (M1–M4, arm64)** *(Recommended)* | `Quesail-<version>-macOS-Arm-Setup.pkg` | `Quesail-<version>-macOS-Arm-Portable.zip` | Native arm64 build |
| **Intel (x86_64)** | `Quesail-<version>-macOS-Intel-Setup.pkg` | `Quesail-<version>-macOS-Intel-Portable.zip` | Native x86_64 build |
| **Universal (arm64 + x86_64)** | `Quesail-<version>-macOS-Universal-Setup.pkg` | `Quesail-<version>-macOS-Universal-Portable.zip` | Single binary for both architectures |

#### Linux (x86_64)

| Scope / Distribution | Native Package | Portable (`.tar.gz`, unpack & run `./Quesail`) | Install Command / Compatibility |
|---|---|---|---|
| **Universal Linux *(Recommended, glibc >= 2.34)*** | — | `Quesail-<version>-Linux-x86_64-Portable.tar.gz` | Built on Rocky Linux 9 (`glibc 2.34`); compatible with Ubuntu 22.04+/24.04, Debian 12/13, RHEL/Rocky/Alma 9+, Fedora, Arch, openSUSE, Mint, etc. |
| **Ubuntu 24.04 LTS** | `Quesail-<version>-Ubuntu-24.04-amd64.deb` | `Quesail-<version>-ubuntu-24.04-x86_64-Portable.tar.gz` | `sudo apt install ./Quesail-*.deb` |
| **Debian 12 (Bookworm)** | `Quesail-<version>-Debian-12-amd64.deb` | `Quesail-<version>-debian-12-x86_64-Portable.tar.gz` | `sudo apt install ./Quesail-*.deb` |
| **Debian 13 (Trixie)** | `Quesail-<version>-Debian-13-amd64.deb` | `Quesail-<version>-debian-13-x86_64-Portable.tar.gz` | `sudo apt install ./Quesail-*.deb` |
| **RHEL / Rocky / AlmaLinux 9** | `Quesail-<version>-RockyLinux-9*-x86_64.rpm` | `Quesail-<version>-rocky9-*-x86_64-Portable.tar.gz` | `sudo dnf install ./Quesail-*.rpm` (low-glibc EL9 baseline) |
| **Fedora** | `Quesail-<version>-Fedora-*-x86_64.rpm` | `Quesail-<version>-fedora-*-x86_64-Portable.tar.gz` | `sudo dnf install ./Quesail-*.rpm` |
| **Arch Linux / Manjaro** | `quesail-<version>-1-x86_64.pkg.tar.zst` | `Quesail-<version>-archlinux-rolling-x86_64-Portable.tar.gz` | `sudo pacman -U ./quesail-*.pkg.tar.zst` |

> Releases include `SHA256SUMS.txt` and per-file `.sha256` files; verify integrity via `sha256sum -c SHA256SUMS.txt` (`shasum -a 256 -c` on macOS).

### Building from Source

Build the desktop app with CMake 3.24+, a C++20 compiler, Qt 6.4+ (with Core5Compat), and SQLite development libraries:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

Use `-DCMAKE_PREFIX_PATH=/path/to/Qt` for a custom Qt installation. To build only the standalone SQL CLI tool without Qt Widgets, configure a separate build directory with `-DQUESAIL_COMPILER_ONLY=ON` and run `build/bin/quesail-sql`.

## Prerequisites & Known Limitations

- **Optional database client libraries**:
  - **SQLite** works out of the box with no external runtime dependencies.
  - **PostgreSQL / MySQL / MariaDB** native adapters link against `libpq` and the official `libmysqlclient` (with non-blocking API) when available on the build host/distribution.
  - **ODBC** connections require `unixODBC` (Linux) and the target database's preinstalled ODBC driver (for example `odbc-postgresql` or vendor drivers).
  - **Oracle / SQL Server / Dameng / JDBC engines** require installing the vendor native client or provisioning the official JDBC driver + Java 25 runtime via **Tools → Drivers & Runtime**.
- **Verified platforms & boundaries**:
  - Desktop CI builds and tests target **macOS (Arm / Intel / Universal)**, **Windows 10/11 x64** (plus legacy **Windows 7/8** compatibility builds), **Ubuntu 24.04**, **Debian 12 & 13**, **Arch Linux**, **Fedora 44**, and **Rocky Linux 9** (`x86_64`). Live container integration in CI verifies **PostgreSQL 16**, **MySQL 8.0**, **SQLite**, and **`unixODBC` (`odbc-postgresql`)**.
  - Unlisted Linux distributions, older/newer major database releases, or vendor-specific SQL extensions outside the verified matrix are not guaranteed; consult **Tools → Drivers & Runtime** and the **Untested Boundaries** section in each release note.

## Documentation

- [Build guide](BUILDING.md) — Platform support, dependencies, packaging, and vendor driver targets
- [Release & CI acceptance checklist](docs/release-checklist.md) — Branch protection checks, SHA-256 verification, log/crash paths, and pre-release QA steps
- [Roadmap](ROADMAP.md) & [Product roadmap](docs/product-roadmap.md) — Project direction and engine/feature parity matrix
- [Database object support matrix](docs/database-object-support-matrix.md) — Engine-by-engine object operations matrix
- [UI conventions](docs/ui-conventions.md) — Desktop UI and interaction rules
- [Database debugger guide](docs/design/database-debugger.md) — Routine debugging design and engine capabilities
- [Packages](docs/package-objects.md) · [Views](docs/view-objects.md) · [Sequences](docs/sequence-objects.md) · [Routines](docs/routine-object-support.md) · [Query snippets](docs/query-snippets.md)
- [Profiling & memory diagnostics](docs/profiling-and-memory-diagnostics.md)
- [Agent Skill](skills/quesail/SKILL.md) — Quesail MCP and `quesail-cli` usage guide
- [License (Apache 2.0)](LICENSE) & [Notice](NOTICE)
