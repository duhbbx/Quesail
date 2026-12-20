// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/nacos_commands.hpp"
#include "quesail/server_accounts.hpp"

namespace quesail {

QJsonObject nacosAccountCommand(const ConnectionProfile&, const ServerAccountChange&);
NacosRequest nacosAccountRequest(const ConnectionProfile&, const QJsonObject&, const QString& password = {});
QueryResult decodeNacosAccounts(const NacosRequest&, int, const QByteArray&, QueryLimits, const Cancellation&);

}
