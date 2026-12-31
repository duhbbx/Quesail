// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include <QByteArray>
#include <QUrl>
#include <QMap>
#include <QProcessEnvironment>
#include <QStringList>

namespace quesail {
struct ConnectionProfile;
enum class DriverTier { BuiltinNative, BuiltinProtocol, ManagedJdbc, WorkerComponent, VendorJdbc };
enum class DriverComponentKind { None, JavaRuntime, JdbcJar, NativeSharedLibrary, WorkerExecutable };
enum class DriverPackage {
    Java,
    Redis,
    H2,
    Dameng,
    Db2,
    Kingbase,
    GaussDb,
    OpenGauss,
    Trino,
    PrestoSql,
    Access,
    Ignite2,
    Hive,
    Neo4j,
    Iris,
    Spanner,
    Oracle,
    SqlServer,
    PostgreSql,
    // Extended Maven Central JDBC packages (Tier 2)
    OceanBaseOracle,
    Firebird,
    FirebirdEmbedded,
    SqlCipher,
    Ignite3,
    IoTDb,
    YashanDb,
    GBase8s,
    XuguDb,
    H2Legacy,
    HsqlDb,
    Derby,
    Informix,
    DatabricksSql,
    SapHana,
    Teradata,
    Vertica,
    Exasol,
    Snowflake,
    Redshift,
    Kyuubi,
    Dremio,
    Phoenix,
    Kylin,
    Impala,
    // Route A Out-of-process worker components (Tier 3)
    MongoWorker,
    CassandraWorker,
    KafkaWorker,
    ZooKeeperWorker,
    DuckDbWorker,
    NebulaWorker,
    ServiceBusWorker,
};
enum class MissingDriverReason { None, JdbcBridgeUnavailable, JavaRuntime, JdbcJar, RedisLibrary, WorkerComponent };
struct MissingDriverCheck {
    MissingDriverReason reason = MissingDriverReason::None;
    DatabaseKind driver = DatabaseKind::Unknown;
    bool managedDownloadAvailable = false;
    QString message;
};
struct DriverDownload {
    QString asset;
    QUrl url;
    QByteArray sha256;
    qint64 maxBytes = 0;
    bool archive = false;
};
enum class JavaRuntimeSource { Managed, System, Custom };
struct JavaRuntimePreference {
    JavaRuntimeSource source = JavaRuntimeSource::Managed;
    QString path;
};
struct JavaLaunchSettings {
    int initialHeapMiB = 0; // Zero leaves the initial heap to the JVM.
    int maximumHeapMiB = 384;
    QStringList vmOptions;
    QMap<QString, QString> environment;
    QStringList removedEnvironment;
};
JavaLaunchSettings javaLaunchSettings();
QString javaLaunchSettingsError(const JavaLaunchSettings&);
bool saveJavaLaunchSettings(const JavaLaunchSettings&);
QStringList javaLaunchVmOptions(const JavaLaunchSettings&);
QProcessEnvironment javaLaunchEnvironment(const JavaLaunchSettings&,
    QProcessEnvironment inherited = QProcessEnvironment::systemEnvironment());

QString driverPackagesDirectory();
QString bundledDriverPackagesDirectory();
QString driverPluginsDirectory();
QString bundledDriverPluginsDirectory();
QString driverPackageDirectory(DriverPackage);
QString packagePlatform();
QString javaPackageExecutable();
std::optional<JavaRuntimePreference> javaRuntimePreference();
bool saveJavaRuntimePreference(const JavaRuntimePreference&);
QString javaRuntimeExecutable(const std::optional<JavaRuntimePreference>&,
                              const QString& bundledExecutable = {});
QString javaRuntimeVersion(const QString& executable);
QString managedJdbcJar(DatabaseKind);
QString customManagedJdbcJar(DatabaseKind);
bool installLocalJdbcJar(DatabaseKind, const QString& sourcePath, QString* errorOut = nullptr);
QString jdbcJarPath(DatabaseKind, const QString& selected);
DriverDownload driverDownload(DriverPackage);
QUrl releaseAssetDownloadUrl(const QString& assetName);
QUrl releaseAssetSha256Url(const QString& assetName);
QUrl releaseSha256SumsUrl();
DriverDownload driverAssetFromSha256Text(DriverDownload, const QByteArray& checksumText);
DriverDownload githubDriverAsset(DriverDownload, const QByteArray& releaseJson);
QString redisPackageLibraryName();
QString sqlCipherPackageLibraryName();
std::optional<DriverPackage> managedPackageForDriver(DatabaseKind);
DriverComponentKind packageComponentKind(DriverPackage);
bool isWorkerPackage(DriverPackage);
bool isJdbcPackage(DriverPackage);
QString driverPackageKey(DriverPackage);
QString workerExecutableName(DriverPackage);
QString workerExecutablePath(DriverPackage);

struct WorkerProtocolSpec {
    int minProtocolVersion = 1;
    int targetProtocolVersion = 1;
};

struct WorkerManifest {
    QString packageKey;
    QString platform;
    int protocolVersion = 0;
    QString workerVersion;
    QString engineVersion;
    QString asset;
    QString sha256;
    QStringList capabilities;
    bool valid = false;
};

enum class WorkerInstallState {
    NotInstalled,
    Ready,
    UpdateAvailable,
    OutdatedProtocol,
};

WorkerProtocolSpec workerProtocolSpec(DriverPackage);
QString workerProtocolDirSegment(DriverPackage);
QString workerLegacyPackageDirectory(DriverPackage);
WorkerManifest parseWorkerInfoJson(const QByteArray& json);
WorkerManifest readWorkerManifest(const QString& directory);
bool writeWorkerManifest(const QString& directory, const WorkerManifest& manifest);
WorkerManifest probeWorkerInfo(const QString& executablePath, int timeoutMs = 1500);
WorkerInstallState inspectWorkerInstallState(DriverPackage, WorkerManifest* manifestOut = nullptr);
void cleanupOutdatedWorkerDirectories(DriverPackage);

QString customMavenMirrorUrl();
bool saveCustomMavenMirrorUrl(const QString& url, QString* errorOut = nullptr);
QString driverTierLabel(DriverTier);
bool jdbcBridgeSupported();
bool managedRedisSupported();
bool isLegacyWindowsBuild();
int managedJavaMajorVersion();
bool windowsUcrtAvailable();
QString missingWindowsUcrtMessage();
MissingDriverCheck checkMissingDriverForConnection(const ConnectionProfile&);
}
