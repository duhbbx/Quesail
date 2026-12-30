// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include <optional>
#include <utility>

namespace quesail::ui {

struct ConnectorBrandBadge {
    const char *colorHex;
    const char *label;
};

inline std::optional<ConnectorBrandBadge> extendedConnectorBrandBadge(DatabaseKind kind) {
    using K = DatabaseKind;
    switch (kind) {
    case K::Dragonfly:        return ConnectorBrandBadge{"#4d3df5", "DF"};    // theme-allow: database brand icon fallback
    case K::Garnet:           return ConnectorBrandBadge{"#b91c1c", "GRN"};   // theme-allow: database brand icon fallback
    case K::Smb:              return ConnectorBrandBadge{"#0284c7", "SMB"};   // theme-allow: database brand icon fallback
    case K::Jaeger:           return ConnectorBrandBadge{"#60d0e4", "JGR"};   // theme-allow: database brand icon fallback
    case K::GrafanaTempo:     return ConnectorBrandBadge{"#f46800", "TMP"};   // theme-allow: database brand icon fallback
    case K::SchemaRegistry:   return ConnectorBrandBadge{"#173361", "SR"};    // theme-allow: database brand icon fallback
    case K::DockerRegistry:   return ConnectorBrandBadge{"#2496ed", "OCI"};   // theme-allow: database brand icon fallback
    case K::Nessie:           return ConnectorBrandBadge{"#0e7490", "NES"};   // theme-allow: database brand icon fallback
    case K::LanceDb:          return ConnectorBrandBadge{"#ff6b4a", "LNC"};   // theme-allow: database brand icon fallback
    case K::FalkorDb:         return ConnectorBrandBadge{"#7c3aed", "FKR"};   // theme-allow: database brand icon fallback
    case K::Sftp:             return ConnectorBrandBadge{"#0f766e", "SFTP"};  // theme-allow: database brand icon fallback
    case K::FeishuBitable:    return ConnectorBrandBadge{"#3370ff", "FS"};    // theme-allow: database brand icon fallback
    case K::NotionDb:         return ConnectorBrandBadge{"#37352f", "NTN"};   // theme-allow: database brand icon fallback
    case K::Airtable:         return ConnectorBrandBadge{"#18bfff", "ATB"};   // theme-allow: database brand icon fallback
    case K::Airflow:          return ConnectorBrandBadge{"#017cee", "AF"};    // theme-allow: database brand icon fallback
    case K::DolphinScheduler: return ConnectorBrandBadge{"#0097e0", "DS"};    // theme-allow: database brand icon fallback
    case K::Temporal:         return ConnectorBrandBadge{"#4f46e5", "TMPR"};  // theme-allow: database brand icon fallback
    case K::BackblazeB2:      return ConnectorBrandBadge{"#e21e29", "B2"};    // theme-allow: database brand icon fallback
    case K::Wasabi:           return ConnectorBrandBadge{"#00ce3e", "WSB"};   // theme-allow: database brand icon fallback
    case K::BaiduBos:         return ConnectorBrandBadge{"#2932e1", "BOS"};   // theme-allow: database brand icon fallback
    case K::JdOss:            return ConnectorBrandBadge{"#e1251b", "JD"};    // theme-allow: database brand icon fallback
    case K::GreptimeDb:       return ConnectorBrandBadge{"#7c3aed", "GRPT"};  // theme-allow: database brand icon fallback
    case K::Kvrocks:          return ConnectorBrandBadge{"#ea580c", "KVR"};   // theme-allow: database brand icon fallback
    case K::UnityCatalog:     return ConnectorBrandBadge{"#0f766e", "UC"};    // theme-allow: database brand icon fallback
    case K::Memgraph:         return ConnectorBrandBadge{"#9333ea", "MG"};    // theme-allow: database brand icon fallback
    case K::Supabase:         return ConnectorBrandBadge{"#3ecf8e", "SB"};    // theme-allow: database brand icon fallback
    case K::Neon:             return ConnectorBrandBadge{"#00e599", "NEON"};  // theme-allow: database brand icon fallback
    case K::PocketBase:       return ConnectorBrandBadge{"#18181b", "PB"};    // theme-allow: database brand icon fallback
    case K::GoogleSheets:     return ConnectorBrandBadge{"#0f9d58", "GS"};    // theme-allow: database brand icon fallback
    case K::Alertmanager:     return ConnectorBrandBadge{"#e6522c", "AM"};    // theme-allow: database brand icon fallback
    case K::Grafana:          return ConnectorBrandBadge{"#f46800", "GFN"};   // theme-allow: database brand icon fallback
    case K::Sentry:           return ConnectorBrandBadge{"#362d59", "SNT"};   // theme-allow: database brand icon fallback
    case K::Pyroscope:        return ConnectorBrandBadge{"#7e22ce", "PYR"};   // theme-allow: database brand icon fallback
    case K::ArgoCd:           return ConnectorBrandBadge{"#ef7b4d", "ARGO"};  // theme-allow: database brand icon fallback
    case K::Apisix:           return ConnectorBrandBadge{"#e8433e", "APX"};   // theme-allow: database brand icon fallback
    case K::Kong:             return ConnectorBrandBadge{"#003459", "KONG"};  // theme-allow: database brand icon fallback
    case K::Keycloak:         return ConnectorBrandBadge{"#4d4d4d", "KC"};    // theme-allow: database brand icon fallback
    case K::XxlJob:           return ConnectorBrandBadge{"#0284c7", "XXL"};   // theme-allow: database brand icon fallback
    case K::Vespa:            return ConnectorBrandBadge{"#0e7490", "VSP"};   // theme-allow: database brand icon fallback
    case K::Dgraph:           return ConnectorBrandBadge{"#e50695", "DGR"};   // theme-allow: database brand icon fallback
    case K::TiKvPd:           return ConnectorBrandBadge{"#2563eb", "TiKV"};  // theme-allow: database brand icon fallback
    case K::Emqx:             return ConnectorBrandBadge{"#00b173", "EMQX"};  // theme-allow: database brand icon fallback
    case K::Jenkins:          return ConnectorBrandBadge{"#d33833", "JNK"};   // theme-allow: database brand icon fallback
    default:                  return std::nullopt;
    }
}

} // namespace quesail::ui
