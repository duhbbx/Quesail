#pragma once

#include "quesail/database_types.hpp"

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

namespace quesail {

QJsonObject handleWorkerOutlineSql(const QJsonValue &id,
                                   const QJsonObject &params,
                                   DatabaseKind (*parseDriverKind)(const QString &),
                                   QJsonObject (*makeSuccess)(const QJsonValue &, const QJsonValue &),
                                   QJsonObject (*makeError)(const QJsonValue &, int, const QString &));

} // namespace quesail
