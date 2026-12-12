#pragma once

#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <optional>

namespace quesail {

QStringList parseHiddenTablePrefixes(const QString &raw);
QString formatTableDisplayName(const QString &tableName, const QStringList &hiddenPrefixes);
QString formatCompactRowCount(qint64 count);
std::optional<qint64> extractTableRowCount(const QVariantMap &tableProperties);
QString defaultCloneTableName(const QString &tableName);

} // namespace quesail
