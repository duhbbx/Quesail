#pragma once

#include <QPoint>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>
#include <optional>

namespace quesail {

struct FuzzyMatchResult {
    bool matched = false;
    int score = 0;
    QVector<QPoint> ranges; // UTF-16 (start, length) highlight ranges in candidate
};

QStringList parseHiddenTablePrefixes(const QString &raw);
QString formatTableDisplayName(const QString &tableName, const QStringList &hiddenPrefixes);
QString formatCompactRowCount(qint64 count);
std::optional<qint64> extractTableRowCount(const QVariantMap &tableProperties);
QString defaultCloneTableName(const QString &tableName);
FuzzyMatchResult fuzzyMatchObjectName(const QString &query, const QString &candidate);

} // namespace quesail
