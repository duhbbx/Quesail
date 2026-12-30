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
    default:                  return std::nullopt;
    }
}

} // namespace quesail::ui
