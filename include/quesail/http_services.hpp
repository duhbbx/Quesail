// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/database.hpp"
#include <QPair>
#include <QStringList>
#include <QVariantList>
#include <QVector>

namespace quesail {
enum class HttpServiceAuth { Basic, BasicOrApiKey, ApiKey, Bearer, ChromaToken, ConsulToken, Influx, Nacos, Dynamo };
struct HttpServiceInfo {
    DatabaseKind kind;
    const char *key;
    const char *name;
    int port;
    HttpServiceAuth auth;
    const char *documentation;
    const char *resourceLabel = nullptr;
};
const HttpServiceInfo *httpServiceInfo(DatabaseKind kind);
const QVector<HttpServiceInfo> &httpServiceInfos();
bool usesTimeSeriesHttpQuery(DatabaseKind kind);
void validateHttpService(const ConnectionProfile &profile);
std::unique_ptr<Database> connectHttpService(const ConnectionProfile &profile);
std::unique_ptr<Database> connectMqtt(const ConnectionProfile &profile);
int detectInfluxDbMajorVersion(const QString &versionHeaderOrBanner);
QVector<QVariantList> parseInfluxDb2FluxCsvTable(const QByteArray &csvPayload,
                                                 QStringList *outColumns = nullptr);
}
