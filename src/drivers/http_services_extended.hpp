// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/http_services.hpp"
#include <QVector>
#include <memory>

namespace quesail {

const QVector<HttpServiceInfo> &extendedHttpServiceInfos();
const HttpServiceInfo *extendedHttpServiceInfo(DatabaseKind kind);
bool usesExtendedTimeSeriesHttpQuery(DatabaseKind kind);
bool validateExtendedHttpService(const ConnectionProfile &profile);
std::unique_ptr<Database> tryConnectExtendedHttpService(const ConnectionProfile &profile);

} // namespace quesail
