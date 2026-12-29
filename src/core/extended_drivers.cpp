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
