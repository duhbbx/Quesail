// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "http_services_extended.hpp"
#include "http_services_modern.hpp"
#include "http_services_observability.hpp"

namespace quesail {

const QVector<HttpServiceInfo> &extendedHttpServiceInfos() {
    static const QVector<HttpServiceInfo> cached = [] {
        QVector<HttpServiceInfo> out;
        out += observabilityHttpServiceInfos();
        out += modernHttpServiceInfos();
        return out;
    }();
    return cached;
}

const HttpServiceInfo *extendedHttpServiceInfo(DatabaseKind kind) {
    for (const auto &info : extendedHttpServiceInfos()) {
        if (info.kind == kind) return &info;
    }
    return nullptr;
}

bool usesExtendedTimeSeriesHttpQuery(DatabaseKind kind) {
    return isObservabilityTimeSeriesKind(kind);
}

bool validateExtendedHttpService(const ConnectionProfile &profile) {
    return validateObservabilityHttpService(profile) || validateModernHttpService(profile);
}

std::unique_ptr<Database> tryConnectExtendedHttpService(const ConnectionProfile &profile) {
    if (auto db = tryConnectObservabilityHttpService(profile)) return db;
    if (auto db = tryConnectModernHttpService(profile)) return db;
    return nullptr;
}

} // namespace quesail
