// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_dialect_override.hpp"

#include "quesail/kyuubi_backend.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"

namespace quesail {
namespace {

const QVector<SqlDialectChoice> &kyuubiDialectChoices() {
    static const QVector<SqlDialectChoice> choices{
        {QString{}, QStringLiteral("自动识别（从 URL）")},
        {QStringLiteral("sparksql"), QStringLiteral("Spark SQL")},
        {QStringLiteral("hive"), QStringLiteral("Hive SQL")},
        {QStringLiteral("flink"), QStringLiteral("Flink SQL")},
        {QStringLiteral("trino"), QStringLiteral("Trino")},
        {QStringLiteral("doris"), QStringLiteral("Apache Doris")},
        {QStringLiteral("starrocks"), QStringLiteral("StarRocks")},
        {QStringLiteral("clickhouse"), QStringLiteral("ClickHouse")},
        {QStringLiteral("mysql"), QStringLiteral("MySQL")},
        {QStringLiteral("postgresql"), QStringLiteral("PostgreSQL")},
        {QStringLiteral("oracle"), QStringLiteral("Oracle")},
        {QStringLiteral("impala"), QStringLiteral("Apache Impala")},
        {QStringLiteral("phoenix"), QStringLiteral("Apache Phoenix")},
    };
    return choices;
}

} // namespace

bool supportsUserDialectSelection(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Kyuubi:
        return true;
    default:
        return false;
    }
}

QVector<SqlDialectChoice> availableDialectChoices(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Kyuubi:
        return kyuubiDialectChoices();
    default:
        return {};
    }
}

QString dialectChoiceLabel(DatabaseKind kind, const QString &key) {
    const QString normalized = key.trimmed().toLower();
    const auto choices = availableDialectChoices(kind);
    for (const auto &choice : choices) {
        if (choice.key == normalized)
            return choice.label;
    }
    return normalized.isEmpty() ? QStringLiteral("自动识别（从 URL）") : normalized;
}

QString kyuubiEngineForDialectOverride(const QString &overrideKey) {
    const QString key = overrideKey.trimmed().toLower();
    if (key.isEmpty())
        return {};
    if (key == QLatin1String("sparksql"))
        return QStringLiteral("SPARK_SQL");
    if (key == QLatin1String("hive"))
        return QStringLiteral("HIVE_SQL");
    if (key == QLatin1String("flink"))
        return QStringLiteral("FLINK_SQL");
    if (key == QLatin1String("trino"))
        return QStringLiteral("TRINO");
    if (sql::compiler::parseDialectProfile(key.toStdString()).has_value())
        return QStringLiteral("JDBC");
    return {};
}

QString kyuubiDialectKeyFromEngine(const QString &engineType, const QString &jdbcType) {
    const QString engine = engineType.trimmed().toUpper();
    const QString jdbc = jdbcType.trimmed().toLower();
    if (engine == QLatin1String("SPARK_SQL"))
        return QStringLiteral("sparksql");
    if (engine == QLatin1String("HIVE_SQL"))
        return QStringLiteral("hive");
    if (engine == QLatin1String("FLINK_SQL"))
        return QStringLiteral("flink");
    if (engine == QLatin1String("TRINO"))
        return QStringLiteral("trino");
    if (engine == QLatin1String("JDBC") &&
        (jdbc == QLatin1String("doris") || jdbc == QLatin1String("mysql") ||
         jdbc == QLatin1String("postgresql") || jdbc == QLatin1String("phoenix") ||
         jdbc == QLatin1String("starrocks") || jdbc == QLatin1String("impala") ||
         jdbc == QLatin1String("clickhouse") || jdbc == QLatin1String("oracle"))) {
        return jdbc;
    }
    return {};
}

QString resolvedDialectLabel(const ConnectionProfile &profile) {
    if (!supportsUserDialectSelection(profile.driver))
        return {};
    const QString over = profile.sqlDialectOverride.trimmed().toLower();
    if (!over.isEmpty())
        return dialectChoiceLabel(profile.driver, over);
    if (profile.driver == DatabaseKind::Kyuubi) {
        const QString engine = configuredKyuubiEngine(profile);
        const QString key = kyuubiDialectKeyFromEngine(engine);
        if (!key.isEmpty())
            return dialectChoiceLabel(profile.driver, key);
        if (engine == QLatin1String("JDBC"))
            return QStringLiteral("JDBC");
    }
    return QStringLiteral("自动");
}

ConnectionProfile profileWithSqlDialectOverride(const ConnectionProfile &profile,
                                                  const QString &overrideKey) {
    if (!supportsUserDialectSelection(profile.driver))
        return profile;
    const QString key = overrideKey.trimmed().toLower();
    if (key.isEmpty())
        return profile;
    ConnectionProfile copy = profile;
    copy.sqlDialectOverride = key;
    return copy;
}

} // namespace quesail
