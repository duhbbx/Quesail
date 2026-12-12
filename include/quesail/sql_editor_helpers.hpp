#pragma once

#include "quesail/sql.hpp"
#include <QString>

namespace quesail {

struct InsertColumnValueMatch {
    bool valid = false;
    int columnIndex = -1;
    int columnCount = 0;
    QString columnName;
    int colStart = 0;
    int colLength = 0;
    int valStart = 0;
    int valLength = 0;
};

struct ObjectIdentifierAtCursor {
    bool valid = false;
    QString schema;
    QString object;
    int start = 0;
    int length = 0;
};

InsertColumnValueMatch findInsertColumnValuePair(const QString &sql, int cursorOffset, sql::Dialect dialect);
ObjectIdentifierAtCursor findObjectIdentifierAtCursor(const QString &sql, int cursorOffset, sql::Dialect dialect);

} // namespace quesail
