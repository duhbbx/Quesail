// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "extended_drivers.hpp"
#include "../drivers/data_files_catalog.hpp"
#include "../drivers/local_kv.hpp"
#include "../drivers/memcached.hpp"

namespace quesail {

std::unique_ptr<Database> connectClickHouseHttp(const ConnectionProfile &profile);

QVector<DriverInfo> extendedDriverInfos() {
    QVector<DriverInfo> out;
    out << DriverInfo{DatabaseKind::DataFiles, QStringLiteral("数据文件目录"), QStringLiteral("DuckDB · 直连 Parquet / CSV / JSONL / Iceberg / Delta 目录"), {}, true, 0};
    out << DriverInfo{DatabaseKind::Memcached, QStringLiteral("Memcached"), QStringLiteral("Memcached 文本协议 · 键扫描、读写与 Stats"), {}, true, 11211};
    out << DriverInfo{DatabaseKind::ByteHouse, QStringLiteral("ByteHouse"), QStringLiteral("火山引擎 · ClickHouse 兼容 HTTP(S) 协议"), {}, true, 8123};
    out << DriverInfo{DatabaseKind::Docker, QStringLiteral("Docker / Podman"), QStringLiteral("Engine REST API · 容器、日志与镜像管理"), {}, true, 2375};
    out << DriverInfo{DatabaseKind::HttpApi, QStringLiteral("HTTP / GraphQL"), QStringLiteral("REST / GraphQL 请求构建与 JSON 响应调试"), {}, true, 443};
    out << DriverInfo{DatabaseKind::WebSocket, QStringLiteral("WebSocket / SSE"), QStringLiteral("RFC 6455 · 实时长连接握手与收发调试"), {}, true, 80};
    out << DriverInfo{DatabaseKind::Grpc, QStringLiteral("gRPC"), QStringLiteral("grpcurl · 服务反射与一元 JSON 调用"), {}, true, 50051};
    out << DriverInfo{DatabaseKind::RocksDb, QStringLiteral("RocksDB"), QStringLiteral("只读本地 SST / MANIFEST 解析与前缀扫描"), {}, true, 0};
    out << DriverInfo{DatabaseKind::LevelDb, QStringLiteral("LevelDB"), QStringLiteral("只读本地 LDB / SST 解析与前缀扫描"), {}, true, 0};
    out << DriverInfo{DatabaseKind::BoltDb, QStringLiteral("BoltDB (bbolt)"), QStringLiteral("只读 B+树 Bucket 与键值浏览"), {}, true, 0};
    out << DriverInfo{DatabaseKind::BadgerDb, QStringLiteral("BadgerDB"), QStringLiteral("只读目录、MANIFEST 与 SST/VLOG 清单"), {}, true, 0};
    out << DriverInfo{DatabaseKind::Lmdb, QStringLiteral("LMDB"), QStringLiteral("只读 data.mdb 元数据校验与 mdb_dump 导出"), {}, true, 0};
    out << DriverInfo{DatabaseKind::Rdp, QStringLiteral("RDP 远程桌面"), QStringLiteral("X.224 连通性探测与无密码 .rdp 会话导出"), {}, true, 3389};
    out << DriverInfo{DatabaseKind::Vnc, QStringLiteral("VNC 远程桌面"), QStringLiteral("RFB 协议探测与系统客户端快速启动"), {}, true, 5900};
    out << DriverInfo{DatabaseKind::Jaeger, QStringLiteral("Jaeger"), QStringLiteral("分布式链路追踪 · Trace 查询与 Span 瀑布流"), {}, true, 16686};
    out << DriverInfo{DatabaseKind::GrafanaTempo, QStringLiteral("Grafana Tempo"), QStringLiteral("OTLP 链路追踪 · TraceQL 搜索与 Span 瀑布流"), {}, true, 3200};
    out << DriverInfo{DatabaseKind::SchemaRegistry, QStringLiteral("Schema Registry"), QStringLiteral("Confluent / Apicurio · Avro / Protobuf / JSON Schema 版本与 Diff"), {}, true, 8081};
    out << DriverInfo{DatabaseKind::DockerRegistry, QStringLiteral("Docker Registry / Harbor"), QStringLiteral("OCI Registry V2 · 仓库浏览、Tag、Manifest 与镜像层"), {}, true, 5000};
    out << DriverInfo{DatabaseKind::Nessie, QStringLiteral("Project Nessie"), QStringLiteral("湖仓 Git 目录 · 分支、标签、提交历史与快照"), {}, true, 19120};
    out << DriverInfo{DatabaseKind::LanceDb, QStringLiteral("LanceDB"), QStringLiteral("本地多模态 AI 目录 · .lance 表、版本与向量索引"), {}, true, 0};
    out << DriverInfo{DatabaseKind::FeishuBitable, QStringLiteral("飞书多维表格"), QStringLiteral("Feishu OpenAPI · 多维表浏览、筛选与导出 CSV"), {}, true, 443};
    out << DriverInfo{DatabaseKind::NotionDb, QStringLiteral("Notion Database"), QStringLiteral("Notion API · 数据库视图、属性展开与导出 CSV"), {}, true, 443};
    out << DriverInfo{DatabaseKind::Airtable, QStringLiteral("Airtable"), QStringLiteral("Airtable Web API · Base 表格查询与导出 CSV"), {}, true, 443};
    out << DriverInfo{DatabaseKind::Airflow, QStringLiteral("Apache Airflow"), QStringLiteral("REST API v1 · DAG、运行实例、任务日志与触发"), {}, true, 8080};
    out << DriverInfo{DatabaseKind::DolphinScheduler, QStringLiteral("Apache DolphinScheduler"), QStringLiteral("OpenAPI · 工作流定义、实例状态与日志查看"), {}, true, 12345};
    out << DriverInfo{DatabaseKind::Temporal, QStringLiteral("Temporal"), QStringLiteral("HTTP API · Namespace、Workflow 执行与历史"), {}, true, 8233};
    return out;
}

QVector<DatabaseKind> extendedAvailableDriverKinds() {
    QVector<DatabaseKind> out;
    for (const auto &info : extendedDriverInfos())
        out.push_back(info.id);
    return out;
}

std::unique_ptr<Database> tryConnectExtendedDatabase(const ConnectionProfile &profile) {
    if (profile.driver == DatabaseKind::DataFiles) return connectDataFiles(profile);
    if (profile.driver == DatabaseKind::Memcached) return connectMemcached(profile);
    if (isLocalKvDatabase(profile.driver)) return connectLocalKv(profile);
    if (profile.driver == DatabaseKind::ByteHouse) {
        ConnectionProfile ch = profile;
        ch.driver = DatabaseKind::ClickHouse;
        return connectClickHouseHttp(ch);
    }
    return nullptr;
}

} // namespace quesail
