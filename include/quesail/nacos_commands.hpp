// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include <QJsonObject>

namespace quesail {

struct NacosRequest {
    QByteArray method, path, body, expectedMd5;
    QString operation, namespaceId, group, dataId, historyId;
    QString targetGroup, targetDataId;
    int page = 0;
    bool writes = false;
};

struct NacosRenamePlan {
    QJsonObject createCommand;
    QJsonObject deleteCommand;
};

bool isNacosMutation(const QString&);
NacosRequest nacosRequest(const ConnectionProfile&, const QJsonObject&);
NacosRenamePlan buildNacosRenamePlan(const QJsonObject &existingConfig,
                                     const QString &newGroup,
                                     const QString &newDataId);
QueryResult decodeNacos(const NacosRequest&, int status, const QByteArray&, QueryLimits, const Cancellation&);
QJsonObject nacosNodeCommand(const CatalogNode&);
CatalogResult nacosCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);

QString nacosPinEntryKey(const QString &namespaceId, const QString &group, const QString &dataId);
QStringList loadPinnedNacosConfigs(const QString &profileId);
bool isNacosConfigPinned(const QString &profileId, const QString &namespaceId,
                         const QString &group, const QString &dataId);
bool togglePinnedNacosConfig(const QString &profileId, const QString &namespaceId,
                             const QString &group, const QString &dataId);
void sortNacosCatalogNodesPinnedFirst(const QString &profileId, QVector<CatalogNode> &nodes);

struct NacosEndpointNormalization {
    QString basePath;
    bool isRnacosCompatible = true;
    QString configApiPath;
    QString authApiPath;
};

NacosEndpointNormalization normalizeNacosApiPaths(const QString &contextPath,
                                                  bool preferV1Auth = true);
QString resolveNacosConfigListApiPath(const QString &contextPath, int nacosMajorVersion = 3);
bool extractStructuredJsonPayload(const QString &rawText, QJsonValue *outStructured = nullptr);

}
