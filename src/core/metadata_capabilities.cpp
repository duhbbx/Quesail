// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/metadata_capabilities.hpp"

#include <QRegularExpression>

namespace quesail {
namespace {

bool extractTriplet(const QString &text, const QRegularExpression &rx, ParsedServerVersion &out) {
    const QRegularExpressionMatch m = rx.match(text);
    if (!m.hasMatch())
        return false;
    bool okMaj = false;
    const int maj = m.captured(1).toInt(&okMaj);
    if (!okMaj || maj < 0)
        return false;
    out.major = maj;
    out.minor = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
    out.patch = m.captured(3).isEmpty() ? 0 : m.captured(3).toInt();
    out.valid = true;
    return true;
}

bool meetsLowerBound(const ParsedServerVersion &v, const VersionedSqlVariant &var) noexcept {
    if (!v.valid)
        return false;
    return v.atLeast(var.minMajor, var.minMinor, var.minPatch);
}

bool meetsUpperBound(const ParsedServerVersion &v, const VersionedSqlVariant &var) noexcept {
    if (var.maxMajor < 0)
        return true;
    if (!v.valid)
        return false;
    const int maxMin = var.maxMinor < 0 ? 999999 : var.maxMinor;
    const int maxPat = var.maxPatch < 0 ? 999999 : var.maxPatch;
    if (v.major != var.maxMajor)
        return v.major < var.maxMajor;
    if (v.minor != maxMin)
        return v.minor < maxMin;
    return v.patch <= maxPat;
}

bool isMySqlVariantWithoutExpressiveStats(DatabaseKind kind) noexcept {
    return kind == DatabaseKind::TiDB || kind == DatabaseKind::OceanBase ||
           kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks ||
           kind == DatabaseKind::Dolt || kind == DatabaseKind::TdSql ||
           kind == DatabaseKind::GoldenDb;
}

} // namespace

ParsedServerVersion parseServerVersion(DatabaseKind kind, const QString &raw) {
    ParsedServerVersion out;
    out.raw = raw.trimmed();
    if (out.raw.isEmpty())
        return out;

    static const QRegularExpression kOpenGaussRx(
        QStringLiteral("openGauss\\s+(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kMariaRx(
        QStringLiteral("(\\d+)\\.(\\d+)(?:\\.(\\d+))?[^\\s]*MariaDB"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kTiDbRx(
        QStringLiteral("TiDB-v?(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kOceanBaseRx(
        QStringLiteral("OceanBase(?:_CE)?-v?(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kDamengRx(
        QStringLiteral("\\bV(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kOracleRx(
        QStringLiteral("Release\\s+(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kSqlServerRx(
        QStringLiteral("-\\s*(\\d+)\\.(\\d+)(?:\\.(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kGenericRx(
        QStringLiteral("(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?"));

    if (kind == DatabaseKind::OpenGauss || out.raw.contains(QLatin1String("openGauss"), Qt::CaseInsensitive)) {
        if (extractTriplet(out.raw, kOpenGaussRx, out)) {
            out.vendorTag = QStringLiteral("openGauss");
            return out;
        }
    }

    if (kind == DatabaseKind::MariaDB || out.raw.contains(QLatin1String("MariaDB"), Qt::CaseInsensitive)) {
        if (extractTriplet(out.raw, kMariaRx, out)) {
            out.vendorTag = QStringLiteral("MariaDB");
            return out;
        }
    }

    if (kind == DatabaseKind::TiDB || out.raw.contains(QLatin1String("TiDB"), Qt::CaseInsensitive)) {
        ParsedServerVersion vendor;
        if (extractTriplet(out.raw, kTiDbRx, vendor)) {
            out.vendorTag = QStringLiteral("TiDB-%1.%2.%3")
                                .arg(vendor.major).arg(vendor.minor).arg(vendor.patch);
        }
        if (extractTriplet(out.raw, kGenericRx, out))
            return out;
        if (vendor.valid) {
            out.major = vendor.major;
            out.minor = vendor.minor;
            out.patch = vendor.patch;
            out.valid = true;
            return out;
        }
    }

    if (kind == DatabaseKind::OceanBase || kind == DatabaseKind::OceanBaseOracle ||
        out.raw.contains(QLatin1String("OceanBase"), Qt::CaseInsensitive)) {
        ParsedServerVersion vendor;
        if (extractTriplet(out.raw, kOceanBaseRx, vendor)) {
            out.vendorTag = QStringLiteral("OceanBase-%1.%2.%3")
                                .arg(vendor.major).arg(vendor.minor).arg(vendor.patch);
        }
        if (extractTriplet(out.raw, kGenericRx, out))
            return out;
        if (vendor.valid) {
            out.major = vendor.major;
            out.minor = vendor.minor;
            out.patch = vendor.patch;
            out.valid = true;
            return out;
        }
    }

    if (kind == DatabaseKind::Dameng) {
        if (extractTriplet(out.raw, kDamengRx, out)) {
            out.vendorTag = QStringLiteral("DM");
            return out;
        }
    }

    if (kind == DatabaseKind::Oracle) {
        if (extractTriplet(out.raw, kOracleRx, out)) {
            out.vendorTag = QStringLiteral("Oracle");
            return out;
        }
    }

    if (kind == DatabaseKind::SQLServer) {
        if (extractTriplet(out.raw, kSqlServerRx, out)) {
            out.vendorTag = QStringLiteral("SQLServer");
            return out;
        }
    }

    extractTriplet(out.raw, kGenericRx, out);
    return out;
}

ParsedServerVersion parseVendorNativeVersion(DatabaseKind kind, const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression kTiDbRx(
        QStringLiteral("TiDB-v?(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kObRx(
        QStringLiteral("OceanBase(?:_CE)?-v?(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kCrdbRx(
        QStringLiteral("CockroachDB[^0-9]*v?(\\d+)(?:\\.(\\d+))?(?:\\.(\\d+))?"),
        QRegularExpression::CaseInsensitiveOption);
    ParsedServerVersion out;
    out.raw = trimmed;
    if (kind == DatabaseKind::TiDB || trimmed.contains(QLatin1String("TiDB"), Qt::CaseInsensitive)) {
        if (extractTriplet(trimmed, kTiDbRx, out)) {
            out.vendorTag = QStringLiteral("TiDB");
            return out;
        }
    }
    if (kind == DatabaseKind::OceanBase || kind == DatabaseKind::OceanBaseOracle ||
        trimmed.contains(QLatin1String("OceanBase"), Qt::CaseInsensitive)) {
        if (extractTriplet(trimmed, kObRx, out)) {
            out.vendorTag = QStringLiteral("OceanBase");
            return out;
        }
    }
    if (kind == DatabaseKind::CockroachDb || trimmed.contains(QLatin1String("CockroachDB"), Qt::CaseInsensitive)) {
        if (extractTriplet(trimmed, kCrdbRx, out)) {
            out.vendorTag = QStringLiteral("CockroachDB");
            return out;
        }
    }
    return parseServerVersion(kind, trimmed);
}

MetadataCapabilities resolveMetadataCapabilities(DatabaseKind kind, const QString &rawServerVersion) {
    MetadataCapabilities caps;
    caps.kind = kind;
    caps.version = parseServerVersion(kind, rawServerVersion);
    const ParsedServerVersion &v = caps.version;

    // MySQL / MariaDB / MySQL-compatible family
    if (isMySqlFamily(kind) || usesStandardMySqlDialect(kind) || kind == DatabaseKind::OceanBase ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbXStandard ||
        kind == DatabaseKind::GreatSql || kind == DatabaseKind::CustomMySql) {
        const bool isMaria = (kind == DatabaseKind::MariaDB) ||
                             (v.vendorTag == QLatin1String("MariaDB"));
        if (isMaria) {
            caps.set(MetadataFeature::MysqlGeneratedColumns, v.valid && v.atLeast(10, 2, 0));
            caps.set(MetadataFeature::MysqlCheckConstraintsView, v.valid && v.atLeast(10, 2, 1));
            caps.set(MetadataFeature::MysqlGlobalStatusInfoSchema, true);
            caps.set(MetadataFeature::MysqlRoles, v.valid && v.atLeast(10, 0, 5));
            caps.set(MetadataFeature::MysqlEventScheduler, true);
            caps.set(MetadataFeature::MariaDbSequences, v.valid && v.atLeast(10, 3, 0));
        } else if (kind == DatabaseKind::OceanBase) {
            const ParsedServerVersion nativeVer = parseVendorNativeVersion(kind, rawServerVersion);
            caps.set(MetadataFeature::MysqlInvisibleIndexes, true);
            caps.set(MetadataFeature::MysqlGeneratedColumns, true);
            caps.set(MetadataFeature::MysqlEventScheduler, nativeVer.valid && nativeVer.atLeast(4, 0, 0));
        } else if (kind == DatabaseKind::TiDB) {
            const ParsedServerVersion nativeVer = parseVendorNativeVersion(kind, rawServerVersion);
            caps.set(MetadataFeature::MysqlEventScheduler, nativeVer.valid && nativeVer.atLeast(6, 0, 0));
        } else if (!isMySqlVariantWithoutExpressiveStats(kind)) {
            const bool stdMysql = usesStandardMySqlDialect(kind);
            caps.set(MetadataFeature::MysqlStatisticsExpression, stdMysql && v.valid && v.atLeast(8, 0, 13));
            caps.set(MetadataFeature::MysqlInvisibleIndexes, v.valid && v.atLeast(8, 0, 0));
            caps.set(MetadataFeature::MysqlCheckConstraintsView, v.valid && v.atLeast(8, 0, 16));
            caps.set(MetadataFeature::MysqlCheckConstraintsEnforced, v.valid && v.atLeast(8, 0, 16));
            caps.set(MetadataFeature::MysqlGeneratedColumns, v.valid && v.atLeast(5, 7, 6));
            caps.set(MetadataFeature::MysqlGlobalStatusInfoSchema, v.valid && v.below(8, 0, 0));
            caps.set(MetadataFeature::MysqlRoles, v.valid && v.atLeast(8, 0, 0));
            caps.set(MetadataFeature::MysqlNativeAuthDefault, v.valid && v.below(8, 0, 0));
            caps.set(MetadataFeature::MysqlEventScheduler, !v.valid || v.atLeast(5, 1, 0));
        }
    }

    // PostgreSQL native family (strictly separate from openGauss)
    if (kind == DatabaseKind::PostgreSQL) {
        caps.set(MetadataFeature::PgDeclarativePartitions, v.valid && v.atLeast(10, 0, 0));
        caps.set(MetadataFeature::PgIdentityColumns, v.valid && v.atLeast(10, 0, 0));
        caps.set(MetadataFeature::PgProcProkind, v.valid && v.atLeast(11, 0, 0));
        caps.set(MetadataFeature::PgGeneratedColumns, v.valid && v.atLeast(12, 0, 0));
        caps.set(MetadataFeature::PgExplainSettings, v.valid && v.atLeast(12, 0, 0));
        caps.set(MetadataFeature::PgStatActivityQueryId, v.valid && v.atLeast(14, 0, 0));
        caps.set(MetadataFeature::PgIndexNullsNotDistinct, v.valid && v.atLeast(15, 0, 0));
    }

    // Oracle / OceanBase Oracle / Dameng family
    if (usesOracleSql(kind)) {
        caps.set(MetadataFeature::OracleCdbViews, !v.valid || v.atLeast(12, 1, 0));
        caps.set(MetadataFeature::OracleIdentityColumns, !v.valid || v.atLeast(12, 1, 0));
        caps.set(MetadataFeature::OracleMetadataFilter, !v.valid || v.atLeast(12, 1, 0));
        caps.set(MetadataFeature::OracleDbaViews, true);
    }
    if (kind == DatabaseKind::Dameng) {
        caps.set(MetadataFeature::OracleDbaViews, true);
        caps.set(MetadataFeature::DamengV8Views, !v.valid || v.atLeast(8, 0, 0));
    }

    // SQL Server
    if (kind == DatabaseKind::SQLServer) {
        caps.set(MetadataFeature::SqlServerJsonFunctions, !v.valid || v.atLeast(13, 0, 0));
        caps.set(MetadataFeature::SqlServerDropIfExists, !v.valid || v.atLeast(13, 0, 0));
        caps.set(MetadataFeature::SqlServerStringAgg, !v.valid || v.atLeast(14, 0, 0));
    }

    // Cassandra
    if (kind == DatabaseKind::Cassandra) {
        caps.set(MetadataFeature::CassandraStorageAttachedIndex, v.valid && v.atLeast(5, 0, 0));
    }

    return caps;
}

QString selectVersionedMetadataSql(const ParsedServerVersion &ver,
                                   const VersionedSqlVariant *variants,
                                   int count) {
    if (!variants || count <= 0)
        return {};
    const char *fallback = nullptr;
    for (int i = 0; i < count; ++i) {
        const VersionedSqlVariant &var = variants[i];
        if (!var.sql)
            continue;
        fallback = var.sql;
        if (ver.valid && meetsLowerBound(ver, var) && meetsUpperBound(ver, var))
            return QString::fromUtf8(var.sql);
    }
    return fallback ? QString::fromUtf8(fallback) : QString{};
}

bool isMissingMetadataSchemaError(const QString &error) {
    if (error.trimmed().isEmpty())
        return false;
    // Reject authentication, network, timeout, and syntax errors explicitly.
    if (error.contains(QLatin1String("access denied"), Qt::CaseInsensitive) ||
        error.contains(QLatin1String("permission denied"), Qt::CaseInsensitive) ||
        error.contains(QLatin1String("ORA-01031"), Qt::CaseInsensitive) ||
        error.contains(QLatin1String("ORA-01017"), Qt::CaseInsensitive) ||
        error.contains(QLatin1String("authentication"), Qt::CaseInsensitive) ||
        error.contains(QLatin1String("timeout"), Qt::CaseInsensitive) ||
        error.contains(QLatin1String("connection refused"), Qt::CaseInsensitive) ||
        error.contains(QLatin1String("syntax error"), Qt::CaseInsensitive)) {
        return false;
    }
    static const char *const kPatterns[] = {
        "Unknown column",
        "Unknown table",
        "does not exist",
        "ORA-00904",
        "ORA-00942",
        "Invalid column name",
        "Invalid object name",
        "not found in any table",
        "no such column",
        "no such table",
    };
    for (int i = 0; i < int(sizeof(kPatterns) / sizeof(kPatterns[0])); ++i) {
        if (error.contains(QLatin1String(kPatterns[i]), Qt::CaseInsensitive))
            return true;
    }
    return error.contains(QStringLiteral("无效的列名")) ||
           error.contains(QStringLiteral("无效的表或视图名"));
}

} // namespace quesail
