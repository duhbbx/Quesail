// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"

#include <QByteArray>
#include <QMap>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

/**
 * Specification for a user-registered custom JDBC driver with multi-JAR isolation metadata.
 */
struct CustomJdbcDriverSpec {
    QString id;
    QString name;
    QString driverClass;
    QString urlTemplate;
    int defaultPort = 0;
    QString versionTag;
    QStringList jarPaths;
    QMap<QString, QString> jarSha256Map;
    bool isolatedProcess = true;
    QString licenseNote;
    QString sampleTestSql = QStringLiteral("SELECT 1");

    bool operator==(const CustomJdbcDriverSpec &other) const;
    bool operator!=(const CustomJdbcDriverSpec &other) const { return !(*this == other); }
};

/**
 * Enterprise download mirror configuration for GitHub Releases and Maven Central artifacts.
 */
struct DriverMirrorConfig {
    QString releaseMirrorBaseUrl;
    QString mavenMirrorBaseUrl;
    bool allowCustomMirrors = false;
    bool verifyTls = true;

    bool operator==(const DriverMirrorConfig &other) const;
    bool operator!=(const DriverMirrorConfig &other) const { return !(*this == other); }
};

/**
 * Single file entry inside an offline driver/JRE bundle manifest.
 */
struct OfflineDriverBundleEntry {
    QString id;
    QString assetName;
    QString relativePath;
    QString sha256Hex;
    qint64 maxBytes = 0;
    bool isJre = false;

    bool operator==(const OfflineDriverBundleEntry &other) const;
    bool operator!=(const OfflineDriverBundleEntry &other) const { return !(*this == other); }
};

/**
 * Parsed offline driver bundle manifest describing checksum-pinned assets.
 */
struct OfflineDriverBundleManifest {
    QString bundleVersion;
    QString platform;
    QVector<OfflineDriverBundleEntry> entries;

    bool operator==(const OfflineDriverBundleManifest &other) const;
    bool operator!=(const OfflineDriverBundleManifest &other) const { return !(*this == other); }
};

/**
 * Result of verifying an offline driver bundle directory against a manifest.
 */
struct OfflineBundleVerification {
    bool valid = false;
    int verifiedFiles = 0;
    QStringList missingFiles;
    QStringList checksumMismatches;
    QString error;
};

/**
 * Offline readiness & ephemeral container recipe report for deferred priority engines.
 */
struct PriorityEngineReadiness {
    DatabaseKind kind = DatabaseKind::Unknown;
    QString engineName;
    QString protocol;
    bool driverReady = false;
    QString readinessNote;
    QString ephemeralContainerRecipe;
};

/**
 * Expands host/port/database/schema placeholders in a custom JDBC URL template without credential expansion.
 */
QString expandCustomJdbcUrl(const QString &urlTemplate,
                            const QString &host,
                            int port,
                            const QString &database,
                            const QString &schema = {});

/**
 * Validates a custom JDBC driver specification, rejecting traversal, duplicates, and malformed SHA-256 hashes.
 */
bool validateCustomJdbcDriverSpec(const CustomJdbcDriverSpec &spec,
                                  bool checkFilesOnDisk,
                                  QString *error = nullptr);

/**
 * Validates mirror URLs, requiring HTTPS except for explicit loopback hosts (localhost, 127.0.0.1, [::1]).
 */
bool validateDriverMirrorConfig(const DriverMirrorConfig &cfg, QString *error = nullptr);

/**
 * Rewrites an upstream GitHub Release or Maven Central URL through configured enterprise mirrors when enabled.
 */
QString resolveMirroredAssetUrl(const QString &originalUrl, const DriverMirrorConfig &cfg);

/**
 * Loads custom JDBC driver specs and mirror config from a JSON registry file (missing file returns empty cleanly).
 */
bool loadCustomJdbcRegistry(const QString &filePath,
                            QVector<CustomJdbcDriverSpec> &specs,
                            DriverMirrorConfig &mirrorOut,
                            QString *error = nullptr);

/**
 * Saves custom JDBC driver specs and mirror config atomically to JSON without persisting any credentials.
 */
bool saveCustomJdbcRegistry(const QString &filePath,
                            const QVector<CustomJdbcDriverSpec> &specs,
                            const DriverMirrorConfig &mirror,
                            QString *error = nullptr);

/**
 * Parses and validates an offline driver bundle manifest JSON document.
 */
OfflineDriverBundleManifest parseOfflineDriverBundleManifest(const QByteArray &jsonBytes,
                                                             QString *error = nullptr);

/**
 * Computes lowercase SHA-256 hex digest of a local file using bounded streaming reads.
 */
QString computeFileSha256Hex(const QString &filePath,
                             const Cancellation &cancel = cancellation(),
                             QString *error = nullptr);

/**
 * Verifies an offline driver bundle directory against its manifest, blocking path traversal and tampering.
 */
OfflineBundleVerification verifyOfflineDriverBundle(const QString &bundleDir,
                                                    const OfflineDriverBundleManifest &manifest,
                                                    const Cancellation &cancel = cancellation());

/**
 * Inspects local readiness of Oracle, Dameng DM8, KingbaseES, OceanBase, and Kafka without connecting live.
 */
QVector<PriorityEngineReadiness> inspectDeferredPriorityEnginesReadiness(const QString &customRegistryPath = {});

} // namespace quesail

Q_DECLARE_METATYPE(quesail::CustomJdbcDriverSpec)
Q_DECLARE_METATYPE(quesail::DriverMirrorConfig)
Q_DECLARE_METATYPE(quesail::OfflineDriverBundleEntry)
Q_DECLARE_METATYPE(quesail::OfflineDriverBundleManifest)
Q_DECLARE_METATYPE(quesail::OfflineBundleVerification)
Q_DECLARE_METATYPE(quesail::PriorityEngineReadiness)
