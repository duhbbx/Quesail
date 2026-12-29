// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

struct TairModuleTypeInfo {
    QByteArray rawType;
    QString displayName;
    bool supportsTextViewer = false;
};

const QVector<TairModuleTypeInfo> &tairModuleTypes();
bool isTairModuleType(const QByteArray &rawType);
QString tairModuleDisplayName(const QString &rawType);
bool isTairTextPreviewType(const QString &rawType);

bool isTairEditKind(RedisEditKind kind);
std::optional<RedisEditKind> tairEditKindForRawType(const QString &rawType);
bool isTairEditableType(const QString &rawType);
bool isTairMemberRemovableType(const QString &rawType);
bool isValidTairZsetScore(const QString &scoreText);

QStringList tairCommandNames();
bool isTairReadCommand(const QVector<QByteArray> &arguments);
bool isTairKeyedCommand(const QByteArray &verb);

QStringList parseTairLoadedModules(const QStringList &moduleNames);
bool looksLikeTairOrProxyInfo(const QByteArray &infoServerReply);
bool shouldFallbackSingleArgAuth(const QByteArray &authError, DatabaseKind kind);
bool isClusterSlotsUnsupportedOnProxy(const QByteArray &errorReply);

} // namespace quesail
