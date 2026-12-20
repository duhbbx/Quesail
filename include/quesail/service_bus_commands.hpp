// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QJsonObject>

namespace quesail {

bool serviceBusMessageWorkerAvailable();
QJsonObject serviceBusMessageCommand(const ConnectionProfile&,const QJsonObject&,QueryLimits);
QueryResult serviceBusMessageResult(const ConnectionProfile&,QJsonObject,QueryLimits,const Cancellation&);

}
