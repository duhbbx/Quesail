// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mariadb_table_ui.hpp"

QStringList mariaDbTableColumnTypeChoices() {
    return QStringList{
        QStringLiteral("INT"),
        QStringLiteral("BIGINT"),
        QStringLiteral("SMALLINT"),
        QStringLiteral("TINYINT"),
        QStringLiteral("VARCHAR(255)"),
        QStringLiteral("CHAR(36)"),
        QStringLiteral("TEXT"),
        QStringLiteral("LONGTEXT"),
        QStringLiteral("DECIMAL(18,2)"),
        QStringLiteral("DOUBLE"),
        QStringLiteral("BOOLEAN"),
        QStringLiteral("DATE"),
        QStringLiteral("DATETIME"),
        QStringLiteral("DATETIME(6)"),
        QStringLiteral("TIMESTAMP"),
        QStringLiteral("TIMESTAMP(6)"),
        QStringLiteral("JSON"),
        QStringLiteral("UUID"),
        QStringLiteral("INET4"),
        QStringLiteral("INET6"),
        QStringLiteral("VECTOR(1536)"),
        QStringLiteral("VECTOR(768)"),
        QStringLiteral("BLOB"),
        QStringLiteral("LONGBLOB"),
    };
}
