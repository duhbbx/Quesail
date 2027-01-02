// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"

#include <QString>
#include <QtGlobal>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace quesail {

// Layer 1: Structured server version parsed once per connection / metadata session.
struct ParsedServerVersion {
    int major = 0;
    int minor = 0;
    int patch = 0;
    bool valid = false;
    QString vendorTag;
    QString raw;

    bool atLeast(int maj, int min = 0, int pat = 0) const noexcept {
        if (!valid)
            return false;
        if (major != maj)
            return major > maj;
        if (minor != min)
            return minor > min;
        return patch >= pat;
    }

    bool below(int maj, int min = 0, int pat = 0) const noexcept {
        if (!valid)
            return false;
        if (major != maj)
            return major < maj;
        if (minor != min)
            return minor < min;
        return patch < pat;
    }
};

ParsedServerVersion parseServerVersion(DatabaseKind kind, const QString &raw);
ParsedServerVersion parseVendorNativeVersion(DatabaseKind kind, const QString &raw);

// Layer 2: Session-level metadata capability flags mapped from version + engine family.
enum class MetadataFeature : quint8 {
    MysqlStatisticsExpression = 0,   // MySQL >= 8.0.13
    MysqlInvisibleIndexes = 1,       // MySQL >= 8.0.0, OceanBase, PolarDB/GreatSQL >= 8.0
    MysqlCheckConstraintsView = 2,   // MySQL >= 8.0.16, MariaDB >= 10.2.1
    MysqlGlobalStatusInfoSchema = 3, // MySQL < 8.0, MariaDB
    MysqlGeneratedColumns = 4,       // MySQL >= 5.7.6, MariaDB >= 10.2.0
    PgDeclarativePartitions = 5,     // PostgreSQL >= 10.0
    PgProcProkind = 6,               // PostgreSQL >= 11.0 (false for openGauss & PG < 11)
    PgGeneratedColumns = 7,          // PostgreSQL >= 12.0
    PgStatActivityQueryId = 8,       // PostgreSQL >= 14.0
    PgIndexNullsNotDistinct = 9,     // PostgreSQL >= 15.0
    OracleCdbViews = 10,             // Oracle >= 12.1
    OracleIdentityColumns = 11,      // Oracle >= 12.1
    OracleDbaViews = 12,             // Oracle / Dameng / OceanBaseOracle (runtime-downgradable)
    DamengV8Views = 13,              // Dameng >= 8.0
    SqlServerJsonFunctions = 14,     // SQL Server >= 13.0 (2016)
    MysqlRoles = 15,                 // MySQL >= 8.0.0, MariaDB >= 10.0.5
    MysqlNativeAuthDefault = 16,     // MySQL < 8.0
    MysqlCheckConstraintsEnforced = 17, // MySQL >= 8.0.16
    MysqlEventScheduler = 18,        // MySQL >= 5.1, MariaDB, OceanBase >= 4.0, TiDB >= 6.0
    PgIdentityColumns = 19,          // PostgreSQL >= 10.0
    PgExplainSettings = 20,          // PostgreSQL >= 12.0
    SqlServerDropIfExists = 21,      // SQL Server >= 13.0 (2016)
    SqlServerStringAgg = 22,         // SQL Server >= 14.0 (2017)
    OracleMetadataFilter = 23,       // Oracle >= 12.1
    MariaDbSequences = 24,           // MariaDB >= 10.3.0
    CassandraStorageAttachedIndex = 25, // Cassandra >= 5.0
};

struct MetadataCapabilities {
    DatabaseKind kind = DatabaseKind::Unknown;
    ParsedServerVersion version;
    quint64 supportedMask = 0;

    bool supports(MetadataFeature feature) const noexcept {
        const quint8 bit = static_cast<quint8>(feature);
        return bit < 64 && ((supportedMask & (quint64{1} << bit)) != 0);
    }

    void set(MetadataFeature feature, bool enabled = true) noexcept {
        const quint8 bit = static_cast<quint8>(feature);
        if (bit >= 64)
            return;
        if (enabled)
            supportedMask |= (quint64{1} << bit);
        else
            supportedMask &= ~(quint64{1} << bit);
    }
};

MetadataCapabilities resolveMetadataCapabilities(DatabaseKind kind, const QString &rawServerVersion);

// Layer 3: Version-ranged SQL variant selection keeping downstream parsers single-path.
struct VersionedSqlVariant {
    int minMajor = 0;
    int minMinor = 0;
    int minPatch = 0;
    int maxMajor = -1; // -1 means unbounded
    int maxMinor = -1;
    int maxPatch = -1;
    const char *sql = nullptr;
};

QString selectVersionedMetadataSql(const ParsedServerVersion &ver,
                                   const VersionedSqlVariant *variants,
                                   int count);

// Layer 4: Runtime probe error classifier and per-session lock-free downgrade helper.
bool isMissingMetadataSchemaError(const QString &error);

inline bool effectiveMetadataFeature(const Database &db,
                                     const MetadataCapabilities &caps,
                                     MetadataFeature feature) noexcept {
    return caps.supports(feature) && !db.isMetadataFeatureDisabled(static_cast<quint8>(feature));
}

template <typename PrimaryFn, typename FallbackFn>
auto executeMetadataWithFallback(const Database &db,
                                 const MetadataCapabilities &caps,
                                 MetadataFeature feature,
                                 const Cancellation &cancel,
                                 PrimaryFn &&primary,
                                 FallbackFn &&fallback) -> decltype(fallback()) {
    if (!effectiveMetadataFeature(db, caps, feature))
        return fallback();
    try {
        return primary();
    } catch (const std::runtime_error &e) {
        if ((cancel && cancel->load()) || !isMissingMetadataSchemaError(QString::fromUtf8(e.what())))
            throw;
        db.disableMetadataFeature(static_cast<quint8>(feature));
        return fallback();
    }
}

} // namespace quesail
