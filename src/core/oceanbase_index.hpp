#pragma once
#include <QRegularExpression>
#include <QString>

namespace quesail::design {
// The hidden physical column is not part of a logical CREATE INDEX.
inline bool oceanBaseShadowColumn(const QString &column) {
    static const QRegularExpression hidden(QStringLiteral(R"(^SYS_NC[0-9]+\$$)"));
    return hidden.match(column).hasMatch();
}

inline QString oceanBaseExpressionJoin(const QString &columnAlias) {
    return QStringLiteral(" LEFT JOIN SYS.ALL_IND_EXPRESSIONS e ON e.index_owner=%1.index_owner"
                          " AND e.index_name=%1.index_name AND e.table_owner=%1.table_owner"
                          " AND e.table_name=%1.table_name AND e.column_position=%1.column_position ")
        .arg(columnAlias);
}
} // namespace quesail::design
