// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QJsonObject>
#include <QUrl>

namespace quesail {

struct SqsMessageCommand {
    enum class Operation { Publish, Preview, Subscribe };
    Operation operation=Operation::Preview;
    QUrl queue;
    QJsonObject request;
    QString messageId;
    int wait=0;
};

QUrl sqsQueueUrl(const ConnectionProfile&,const QString& url);
SqsMessageCommand parseSqsMessageCommand(const ConnectionProfile&,const QJsonObject&,QueryLimits);

}
