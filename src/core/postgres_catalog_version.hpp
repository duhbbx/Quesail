#pragma once
#include <QVersionNumber>
#include <QString>

namespace quesail::design {
inline QVersionNumber postgresCatalogVersion(QString text) {
    text = text.trimmed();
    if (text.startsWith("PostgreSQL ", Qt::CaseInsensitive))
        text = text.mid(11).trimmed();
    return QVersionNumber::fromString(text);
}

// The key vector may have a lower bound of zero. Normalize the result
// to a one-based primary-key ordinal; zero means not in the key.
inline QString postgresKeyOrdinal(const QVersionNumber &version) {
    if (!version.isNull() && version < QVersionNumber(9, 5))
        return "COALESCE((SELECT s.pos-array_lower(i.indkey::smallint[],1)+1 "
               "FROM generate_subscripts(i.indkey::smallint[],1) AS s(pos) "
               "WHERE i.indkey[s.pos]=a.attnum LIMIT 1),0)";
    return "COALESCE(array_position(i.indkey::smallint[],a.attnum)-array_lower(i.indkey::smallint[],1)+1,0)";
}
} // namespace quesail::design
