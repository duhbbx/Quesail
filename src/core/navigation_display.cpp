#include "quesail/navigation_display.hpp"

#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {

QStringList parseHiddenTablePrefixes(const QString &raw) {
    static const QRegularExpression separator(QStringLiteral("[,;\\r\\n]+"));
    const QStringList parts = raw.split(separator, Qt::SkipEmptyParts);
    QStringList prefixes;
    QSet<QString> seen;
    for (const QString &part : parts) {
        const QString trimmed = part.trimmed();
        if (trimmed.isEmpty())
            continue;
        const QString key = trimmed.toCaseFolded();
        if (seen.contains(key))
            continue;
        seen.insert(key);
        prefixes << trimmed;
    }
    std::sort(prefixes.begin(), prefixes.end(), [](const QString &a, const QString &b) {
        return a.size() > b.size();
    });
    return prefixes;
}

QString formatTableDisplayName(const QString &tableName, const QStringList &hiddenPrefixes) {
    for (const QString &prefix : hiddenPrefixes) {
        if (prefix.isEmpty() || tableName.size() <= prefix.size())
            continue;
        if (tableName.startsWith(prefix, Qt::CaseInsensitive))
            return tableName.mid(prefix.size());
    }
    return tableName;
}

QString formatCompactRowCount(qint64 count) {
    if (count < 0)
        return {};
    if (count < 1000)
        return QString::number(count);
    auto formatScaled = [](double value, char suffix) {
        const QString num = value >= 10.0
            ? QString::number(qRound64(value))
            : QString::number(value, 'f', 1);
        return num + QLatin1Char(suffix);
    };
    if (count < 1000000)
        return formatScaled(static_cast<double>(count) / 1000.0, 'K');
    if (count < 1000000000LL)
        return formatScaled(static_cast<double>(count) / 1000000.0, 'M');
    return formatScaled(static_cast<double>(count) / 1000000000.0, 'B');
}

std::optional<qint64> extractTableRowCount(const QVariantMap &tableProperties) {
    static constexpr const char *kKeys[] = {
        "TABLE_ROWS", "ROW_COUNT", "NUM_ROWS", "APPROX_ROWS", "REL_TUPLES"
    };
    for (const char *key : kKeys) {
        const QVariant val = tableProperties.value(QString::fromLatin1(key));
        if (!val.isValid() || val.isNull())
            continue;
        bool ok = false;
        const qint64 n = val.toLongLong(&ok);
        if (ok && n >= 0)
            return n;
    }
    return std::nullopt;
}

QString defaultCloneTableName(const QString &tableName) {
    const QString base = tableName.trimmed();
    return base.isEmpty() ? QStringLiteral("table_copy") : base + QStringLiteral("_copy");
}

} // namespace quesail
