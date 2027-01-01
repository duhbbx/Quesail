#include "quesail/driver_packages.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "quesail/version.hpp"
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QSet>
#include <QStandardPaths>
#include <QSysInfo>
#include <QVersionNumber>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto releaseRepository = "https://github.com/duhbbx/Quesail/releases/download/";
constexpr auto maven = "https://repo.maven.apache.org/maven2/";
constexpr qint64 mib = 1024 * 1024;
constexpr auto javaPreferenceKey = "jdbc/javaRuntime";
#ifdef Q_OS_WIN
constexpr auto javaBinary = "bin/java.exe";
#else
constexpr auto javaBinary = "bin/java";
#endif

QString absoluteExecutable(const QString& path) {
    const QFileInfo executable(path);
    return executable.isAbsolute() && executable.isFile() && executable.isExecutable()
        ? executable.absoluteFilePath() : QString{};
}

QString supportedJava(const QString& path) {
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    const auto executable = absoluteExecutable(info.isDir()
        ? QDir(path).filePath(javaBinary) : path);
    const auto version = QVersionNumber::fromString(javaRuntimeVersion(executable));
    return !version.isNull() && version.majorVersion() >= 17 ? executable : QString{};
}

QString systemJava() {
    if (const auto java = supportedJava(qEnvironmentVariable("JAVA_HOME")); !java.isEmpty())
        return java;
    if (const auto java = supportedJava(QStandardPaths::findExecutable("java")); !java.isEmpty())
        return java;
#ifdef Q_OS_MACOS
    QString selected;
    QVersionNumber best;
    for (const auto& directory : {QDir::homePath() + "/Library/Java/JavaVirtualMachines",
                                  QString("/Library/Java/JavaVirtualMachines")}) {
        const QDir root(directory);
        for (const auto& bundle : root.entryList({"*.jdk", "*.jre"}, QDir::Dirs)) {
            const auto java = supportedJava(root.filePath(bundle + "/Contents/Home"));
            const auto version = QVersionNumber::fromString(javaRuntimeVersion(java));
            if (!java.isEmpty() && version > best) {
                selected = java;
                best = version;
            }
        }
    }
    return selected;
#else
    return {};
#endif
}

QString packageKey(DriverPackage package) {
    switch (package) {
    case DriverPackage::Java: return QStringLiteral("java");
    case DriverPackage::Redis: return QStringLiteral("redis");
    case DriverPackage::H2: return QStringLiteral("h2");
    case DriverPackage::Dameng: return QStringLiteral("dameng");
    case DriverPackage::Db2: return QStringLiteral("db2");
    case DriverPackage::Kingbase: return QStringLiteral("kingbase");
    case DriverPackage::GaussDb: return QStringLiteral("gaussdb");
    case DriverPackage::OpenGauss: return QStringLiteral("opengauss");
    case DriverPackage::Trino: return QStringLiteral("trino");
    case DriverPackage::PrestoSql: return QStringLiteral("prestosql");
    case DriverPackage::Access: return QStringLiteral("access");
    case DriverPackage::Ignite2: return QStringLiteral("ignite2");
    case DriverPackage::Hive: return QStringLiteral("hive");
    case DriverPackage::Neo4j: return QStringLiteral("neo4j");
    case DriverPackage::Iris: return QStringLiteral("iris");
    case DriverPackage::Spanner: return QStringLiteral("spanner");
    case DriverPackage::Oracle: return QStringLiteral("oracle");
    case DriverPackage::SqlServer: return QStringLiteral("sqlserver");
    case DriverPackage::PostgreSql: return QStringLiteral("postgresql");
    case DriverPackage::OceanBaseOracle: return QStringLiteral("oceanbase-oracle");
    case DriverPackage::Firebird: return QStringLiteral("firebird");
    case DriverPackage::FirebirdEmbedded: return QStringLiteral("firebird-embedded");
    case DriverPackage::SqlCipher: return QStringLiteral("sqlcipher");
    case DriverPackage::Ignite3: return QStringLiteral("ignite3");
    case DriverPackage::IoTDb: return QStringLiteral("iotdb");
    case DriverPackage::YashanDb: return QStringLiteral("yashandb");
    case DriverPackage::GBase8s: return QStringLiteral("gbase8s");
    case DriverPackage::XuguDb: return QStringLiteral("xugudb");
    case DriverPackage::H2Legacy: return QStringLiteral("h2-legacy");
    case DriverPackage::HsqlDb: return QStringLiteral("hsqldb");
    case DriverPackage::Derby: return QStringLiteral("derby");
    case DriverPackage::Informix: return QStringLiteral("informix");
    case DriverPackage::DatabricksSql: return QStringLiteral("databricks-sql");
    case DriverPackage::SapHana: return QStringLiteral("sap-hana");
    case DriverPackage::Teradata: return QStringLiteral("teradata");
    case DriverPackage::Vertica: return QStringLiteral("vertica");
    case DriverPackage::Exasol: return QStringLiteral("exasol");
    case DriverPackage::Snowflake: return QStringLiteral("snowflake");
    case DriverPackage::Redshift: return QStringLiteral("redshift");
    case DriverPackage::Kyuubi: return QStringLiteral("kyuubi");
    case DriverPackage::Dremio: return QStringLiteral("dremio");
    case DriverPackage::Phoenix: return QStringLiteral("phoenix");
    case DriverPackage::Kylin: return QStringLiteral("kylin");
    case DriverPackage::Impala: return QStringLiteral("impala");
    case DriverPackage::MongoWorker: return QStringLiteral("mongo-worker");
    case DriverPackage::CassandraWorker: return QStringLiteral("cassandra-worker");
    case DriverPackage::KafkaWorker: return QStringLiteral("kafka-worker");
    case DriverPackage::ZooKeeperWorker: return QStringLiteral("zookeeper-worker");
    case DriverPackage::DuckDbWorker: return QStringLiteral("duckdb-worker");
    case DriverPackage::NebulaWorker: return QStringLiteral("nebula-worker");
    case DriverPackage::ServiceBusWorker: return QStringLiteral("servicebus-worker");
    }
    return {};
}

constexpr auto mavenMirrorKey = "drivers/mavenMirrorUrl";

QString effectiveMavenBaseUrl() {
    const auto mirror = customMavenMirrorUrl();
    if (mirror.isEmpty())
        return QString::fromLatin1(maven);
    return mirror.endsWith(QLatin1Char('/')) ? mirror : (mirror + QLatin1Char('/'));
}

QString vendorJdbcDirectory(DatabaseKind kind) {
    const auto root = driverPackagesDirectory();
    const auto key = databaseKindKey(kind);
    if (root.isEmpty() || key.isEmpty())
        return {};
    return QDir(root).filePath(QStringLiteral("vendor-jdbc/") + key);
}
}

QString packagePlatform() {
    auto arch = QSysInfo::buildCpuArchitecture();
#if defined(Q_OS_MACOS)
    // A Universal executable must use the architecture of the active slice.
# if defined(__aarch64__) || defined(__arm64__)
    arch = "arm64";
# elif defined(__x86_64__)
    arch = "x86_64";
# endif
    const QString os = "macos";
#elif defined(Q_OS_WIN)
# if defined(QUESAIL_WIN7)
    const QString os = "windows7";
# else
    const QString os = "windows";
# endif
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    const QString os = "linux";
#else
    const QString os;
    return {};
#endif
    if (arch == "aarch64") arch = "arm64";
    if (arch != "arm64" && arch != "x86_64") return {};
#if defined(Q_OS_WIN)
    if (arch != "x86_64") return {}; // Hosted Windows release builds currently produce x64 packages.
#endif
    return os + '-' + arch;
}

QString driverPackagesDirectory() {
    const auto envDir = qEnvironmentVariable("QUESAIL_DRIVERS_DIR").trimmed();
    if (!envDir.isEmpty())
        return envDir;
    const auto data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return data.isEmpty() ? QString{} : QDir(data).filePath("components");
}

QString bundledDriverPackagesDirectory() {
    const auto base = QCoreApplication::applicationDirPath();
    if (base.isEmpty())
        return {};
#if defined(Q_OS_MACOS)
    const QStringList candidates{base + QStringLiteral("/../Resources/components"),
                                 base + QStringLiteral("/components")};
#elif defined(Q_OS_WIN)
    const QStringList candidates{base + QStringLiteral("/components")};
#else
    const QStringList candidates{base + QStringLiteral("/../lib/quesail/components"),
                                 base + QStringLiteral("/components")};
#endif
    for (const auto& candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.exists() && info.isDir())
            return info.absoluteFilePath();
    }
    return {};
}

QString driverPluginsDirectory() {
    const auto envDir = qEnvironmentVariable("QUESAIL_DRIVER_PLUGINS_DIR").trimmed();
    if (!envDir.isEmpty())
        return envDir;
    const auto data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return data.isEmpty() ? QString{} : QDir(data).filePath(QStringLiteral("plugins/drivers"));
}

QString bundledDriverPluginsDirectory() {
    const auto base = QCoreApplication::applicationDirPath();
    if (base.isEmpty())
        return {};
#if defined(Q_OS_MACOS)
    const QStringList candidates{
        base + QStringLiteral("/../PlugIns/drivers"),
        base + QStringLiteral("/../Frameworks/drivers"),
        base + QStringLiteral("/plugins/drivers"),
        base + QStringLiteral("/../plugins/drivers"),
        base + QStringLiteral("/../../../plugins/drivers")
    };
#elif defined(Q_OS_WIN)
    const QStringList candidates{
        base + QStringLiteral("/plugins/drivers"),
        base + QStringLiteral("/../plugins/drivers")
    };
#else
    const QStringList candidates{
        base + QStringLiteral("/../lib/quesail/plugins/drivers"),
        base + QStringLiteral("/plugins/drivers"),
        base + QStringLiteral("/../plugins/drivers")
    };
#endif
    for (const auto& candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.exists() && info.isDir())
            return info.absoluteFilePath();
    }
    return {};
}

QString driverPackageDirectory(DriverPackage package) {
    const auto root = driverPackagesDirectory();
    if (root.isEmpty()) return {};
    QString key = packageKey(package);
    // Java's module set now includes the compiler, RMI and extended sockets.
    // An older managed image must not shadow the expanded runtime.
    if (package == DriverPackage::Java)
        key += '/' + packagePlatform() + "/0.57.13";
    else if (package == DriverPackage::Redis)
        key += '/' + packagePlatform() + "/0.54.23";
    else if (package == DriverPackage::FirebirdEmbedded) {
        const auto platform = packagePlatform();
        if (platform.isEmpty()) return {};
        key += QLatin1Char('/') + platform + QStringLiteral("/5.0.4");
    }
    else if (package == DriverPackage::SqlCipher) {
        const auto platform = packagePlatform();
        if (platform.isEmpty()) return {};
        key += QLatin1Char('/') + platform + QStringLiteral("/4.6.1");
    }
    else if (isWorkerPackage(package)) {
        const auto platform = packagePlatform();
        if (platform.isEmpty()) return {};
        key += '/' + platform + '/' + workerProtocolDirSegment(package);
    }
    return QDir(root).filePath(key);
}

QString javaPackageExecutable() {
    return QDir(driverPackageDirectory(DriverPackage::Java)).filePath(javaBinary);
}

QString javaRuntimeVersion(const QString& executable) {
    const auto path = QFileInfo(executable).canonicalFilePath();
    if (path.isEmpty()) return {};
    QFile release(QDir(QFileInfo(path).absolutePath()).filePath("../release"));
    if (!release.open(QIODevice::ReadOnly) || release.size() > 65536) return {};
    for (const auto& property : release.readAll().split('\n')) {
        const auto line = property.trimmed();
        if (line.startsWith("JAVA_VERSION=\"") && line.endsWith('"'))
            return QString::fromLatin1(line.mid(14, line.size() - 15));
    }
    return {};
}

JavaLaunchSettings javaLaunchSettings() {
    const auto values = QSettings().value("jdbc/javaLaunch").toMap();
    JavaLaunchSettings out;
    out.initialHeapMiB = values.value("initialHeapMiB", 0).toInt();
    out.maximumHeapMiB = values.value("maximumHeapMiB", 384).toInt();
    out.vmOptions = values.value("vmOptions").toStringList();
    const auto environment = values.value("environment").toMap();
    for (auto it = environment.cbegin(); it != environment.cend(); ++it)
        out.environment.insert(it.key(), it.value().toString());
    out.removedEnvironment = values.value("removedEnvironment").toStringList();
    return out;
}

QString javaLaunchSettingsError(const JavaLaunchSettings& settings) {
    if (settings.maximumHeapMiB < 16 || settings.maximumHeapMiB > 1048576)
        return "最大堆内存应在 16 至 1048576 MiB 之间。";
    if (settings.initialHeapMiB < 0 || settings.initialHeapMiB > settings.maximumHeapMiB)
        return "初始堆内存不能超过最大堆内存；设为 0 表示自动。";
    if (settings.vmOptions.size() > 128)
        return "额外 JVM 参数不能超过 128 项。";
    qsizetype total = 0;
    const QStringList reserved{"-cp", "-classpath", "--class-path", "-jar", "-m", "--module",
                               "--", "-version", "--version", "-help", "--help", "-h", "-?", "-X"};
    for (const auto& option : settings.vmOptions) {
        total += option.size();
        if (!option.startsWith('-') || option.contains(QChar::Null) ||
            option.contains('\n') || option.contains('\r') || total > 32768)
            return "JVM 参数请逐行填写，每行一个以 - 开头的参数，总长度不能超过 32768 个字符。";
        if (option.startsWith("-Xms", Qt::CaseInsensitive) || option.startsWith("-Xmx", Qt::CaseInsensitive))
            return "请使用上方的初始堆和最大堆设置内存，不要重复填写 -Xms / -Xmx。";
        for (const auto& name : reserved)
            if (option == name || option.startsWith(name + '=') || option.startsWith(name + ' '))
                return "JVM 参数不能替换 Quesail 的 Java 入口或类路径，也不能使用帮助 / 版本退出参数。";
        if (option.startsWith("-Djava.class.path="))
            return "JVM 参数不能替换 Quesail 的 Java 类路径。";
    }
    if (settings.environment.size() + settings.removedEnvironment.size() > 128)
        return "环境变量配置不能超过 128 项。";
    static const QRegularExpression name("^[A-Za-z_][A-Za-z0-9_]*$");
    QSet<QString> seen;
    const auto validName = [&](QString key) {
        if (!name.match(key).hasMatch()) return false;
#ifdef Q_OS_WIN
        key = key.toUpper();
#endif
        if (seen.contains(key)) return false;
        seen.insert(key);
        return true;
    };
    total = 0;
    for (auto it = settings.environment.cbegin(); it != settings.environment.cend(); ++it) {
        if (!validName(it.key())) return "环境变量名无效或重复，请使用字母、数字和下划线，且不要以数字开头。";
        total += it.key().size() + it.value().size();
        if (it.value().contains(QChar::Null) || total > 32768)
            return "环境变量不能包含空字符，总长度不能超过 32768 个字符。";
    }
    for (const auto& key : settings.removedEnvironment)
        if (!validName(key)) return "移除的环境变量名无效、重复或与覆盖项冲突。";
    return {};
}

bool saveJavaLaunchSettings(const JavaLaunchSettings& value) {
    if (!javaLaunchSettingsError(value).isEmpty()) return false;
    QVariantMap environment;
    for (auto it = value.environment.cbegin(); it != value.environment.cend(); ++it)
        environment.insert(it.key(), it.value());
    QSettings settings;
    settings.setValue("jdbc/javaLaunch", QVariantMap{
        {"initialHeapMiB", value.initialHeapMiB}, {"maximumHeapMiB", value.maximumHeapMiB},
        {"vmOptions", value.vmOptions}, {"environment", environment},
        {"removedEnvironment", value.removedEnvironment}});
    settings.sync();
    return settings.status() == QSettings::NoError;
}

QStringList javaLaunchVmOptions(const JavaLaunchSettings& settings) {
    const auto error = javaLaunchSettingsError(settings);
    if (!error.isEmpty()) throw std::runtime_error(error.toStdString());
    QStringList options;
    if (settings.initialHeapMiB)
        options << QString("-Xms%1m").arg(settings.initialHeapMiB);
    options << QString("-Xmx%1m").arg(settings.maximumHeapMiB) << "-Djava.awt.headless=true";
    return options + settings.vmOptions;
}

QProcessEnvironment javaLaunchEnvironment(const JavaLaunchSettings& settings,
                                         QProcessEnvironment environment) {
    const auto error = javaLaunchSettingsError(settings);
    if (!error.isEmpty()) throw std::runtime_error(error.toStdString());
    for (auto it = settings.environment.cbegin(); it != settings.environment.cend(); ++it)
        environment.insert(it.key(), it.value());
    for (const auto& key : settings.removedEnvironment) environment.remove(key);
    return environment;
}

std::optional<JavaRuntimePreference> javaRuntimePreference() {
    const auto setting = QSettings().value(javaPreferenceKey).toMap();
    const auto source = setting.value("source").toString();
    if (source == "managed") return JavaRuntimePreference{};
    if (source == "system") return JavaRuntimePreference{JavaRuntimeSource::System, {}};
    if (source == "custom")
        return JavaRuntimePreference{JavaRuntimeSource::Custom, setting.value("path").toString()};
    return {};
}

bool saveJavaRuntimePreference(const JavaRuntimePreference& preference) {
    QString source;
    switch (preference.source) {
    case JavaRuntimeSource::Managed: source = "managed"; break;
    case JavaRuntimeSource::System: source = "system"; break;
    case JavaRuntimeSource::Custom:
        if (supportedJava(preference.path).isEmpty()) return false;
        source = "custom";
        break;
    }
    QSettings settings;
    settings.setValue(javaPreferenceKey, QVariantMap{
        {"source", source},
        {"path", preference.source == JavaRuntimeSource::Custom ? preference.path : QString{}}
    });
    settings.sync();
    return settings.status() == QSettings::NoError;
}

QString javaRuntimeExecutable(const std::optional<JavaRuntimePreference>& preference,
                              const QString& bundledExecutable) {
    if (preference) {
        if (preference->source == JavaRuntimeSource::System) return systemJava();
        if (preference->source == JavaRuntimeSource::Custom) return supportedJava(preference->path);
    }
    if (const auto managed = absoluteExecutable(javaPackageExecutable()); !managed.isEmpty())
        return managed;
    if (!preference)
        if (const auto external = absoluteExecutable(qEnvironmentVariable("QUESAIL_JAVA")); !external.isEmpty())
            return external;
    return absoluteExecutable(bundledExecutable);
}

QString redisPackageLibraryName() {
#ifdef Q_OS_WIN
    return "quesail-hiredis.dll";
#elif defined(Q_OS_MACOS)
    return "libquesail-hiredis.dylib";
#else
    return "libquesail-hiredis.so";
#endif
}

QString sqlCipherPackageLibraryName() {
#ifdef Q_OS_WIN
    return QStringLiteral("sqlcipher.dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("libsqlcipher.dylib");
#else
    return QStringLiteral("libsqlcipher.so");
#endif
}

QString driverPackageKey(DriverPackage package) {
    return packageKey(package);
}

DriverComponentKind packageComponentKind(DriverPackage package) {
    if (package == DriverPackage::Java) return DriverComponentKind::JavaRuntime;
    if (package == DriverPackage::Redis || package == DriverPackage::FirebirdEmbedded ||
        package == DriverPackage::SqlCipher)
        return DriverComponentKind::NativeSharedLibrary;
    if (package == DriverPackage::MongoWorker ||
        package == DriverPackage::CassandraWorker ||
        package == DriverPackage::KafkaWorker ||
        package == DriverPackage::ZooKeeperWorker ||
        package == DriverPackage::DuckDbWorker ||
        package == DriverPackage::NebulaWorker ||
        package == DriverPackage::ServiceBusWorker)
        return DriverComponentKind::WorkerExecutable;
    return DriverComponentKind::JdbcJar;
}

bool isWorkerPackage(DriverPackage package) {
    return packageComponentKind(package) == DriverComponentKind::WorkerExecutable;
}

bool isJdbcPackage(DriverPackage package) {
    return packageComponentKind(package) == DriverComponentKind::JdbcJar;
}

std::optional<DriverPackage> managedPackageForDriver(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey:
    case DatabaseKind::AliyunTair:
    case DatabaseKind::Dragonfly:
    case DatabaseKind::Garnet:
    case DatabaseKind::FalkorDb:
    case DatabaseKind::Kvrocks:
        return managedRedisSupported() ? std::optional<DriverPackage>(DriverPackage::Redis) : std::nullopt;
    case DatabaseKind::H2: return DriverPackage::H2;
    case DatabaseKind::Dameng: return DriverPackage::Dameng;
    case DatabaseKind::Db2: return DriverPackage::Db2;
    case DatabaseKind::Kingbase: return DriverPackage::Kingbase;
    case DatabaseKind::GaussDb: return DriverPackage::GaussDb;
    case DatabaseKind::OpenGauss:
    case DatabaseKind::MogDb: return DriverPackage::OpenGauss;
    case DatabaseKind::Trino: return DriverPackage::Trino;
    case DatabaseKind::PrestoSql: return DriverPackage::PrestoSql;
    case DatabaseKind::Access: return DriverPackage::Access;
    case DatabaseKind::Ignite2: return DriverPackage::Ignite2;
    case DatabaseKind::Hive:
    case DatabaseKind::SparkSql: return DriverPackage::Hive;
    case DatabaseKind::Neo4j: case DatabaseKind::Memgraph: return DriverPackage::Neo4j;
    case DatabaseKind::Iris: return DriverPackage::Iris;
    case DatabaseKind::Spanner:
    case DatabaseKind::SpannerPostgres: return DriverPackage::Spanner;
    case DatabaseKind::Oracle: return DriverPackage::Oracle;
    case DatabaseKind::SQLServer: return DriverPackage::SqlServer;
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
        return hasNativeDriverCompiled(DatabaseKind::PostgreSQL)
            ? std::nullopt
            : std::optional<DriverPackage>(DriverPackage::PostgreSql);
    case DatabaseKind::OceanBaseOracle: return DriverPackage::OceanBaseOracle;
    case DatabaseKind::Firebird: return DriverPackage::Firebird;
    case DatabaseKind::Ignite3: return DriverPackage::Ignite3;
    case DatabaseKind::IoTDb: return DriverPackage::IoTDb;
    case DatabaseKind::YashanDb: return DriverPackage::YashanDb;
    case DatabaseKind::GBase8s: return DriverPackage::GBase8s;
    case DatabaseKind::XuguDb: return DriverPackage::XuguDb;
    case DatabaseKind::H2Legacy: return DriverPackage::H2Legacy;
    case DatabaseKind::HsqlDb: return DriverPackage::HsqlDb;
    case DatabaseKind::Derby: return DriverPackage::Derby;
    case DatabaseKind::Informix: return DriverPackage::Informix;
    case DatabaseKind::DatabricksSql: return DriverPackage::DatabricksSql;
    case DatabaseKind::SapHana: return DriverPackage::SapHana;
    case DatabaseKind::Teradata: return DriverPackage::Teradata;
    case DatabaseKind::Vertica: return DriverPackage::Vertica;
    case DatabaseKind::Exasol: return DriverPackage::Exasol;
    case DatabaseKind::Snowflake: return DriverPackage::Snowflake;
    case DatabaseKind::Redshift: return DriverPackage::Redshift;
    case DatabaseKind::Kyuubi: return DriverPackage::Kyuubi;
    case DatabaseKind::Dremio: return DriverPackage::Dremio;
    case DatabaseKind::Phoenix: return DriverPackage::Phoenix;
    case DatabaseKind::Kylin: return DriverPackage::Kylin;
    case DatabaseKind::Impala: return DriverPackage::Impala;
    case DatabaseKind::MongoDb:
    case DatabaseKind::DocumentDb: return DriverPackage::MongoWorker;
    case DatabaseKind::Cassandra:
    case DatabaseKind::ScyllaDb: return DriverPackage::CassandraWorker;
    case DatabaseKind::Kafka: return DriverPackage::KafkaWorker;
    case DatabaseKind::ZooKeeper: return DriverPackage::ZooKeeperWorker;
    case DatabaseKind::DuckDb: return DriverPackage::DuckDbWorker;
    case DatabaseKind::NebulaGraph: return DriverPackage::NebulaWorker;
    case DatabaseKind::ServiceBus: return DriverPackage::ServiceBusWorker;
    default:
        if (!hasNativeDriverCompiled(DatabaseKind::PostgreSQL)) {
            if (usesNativePostgres(kind))
                return DriverPackage::PostgreSql;
            if (const auto* wire = nativeWireProfile(kind); wire && wire->protocol == DatabaseKind::PostgreSQL)
                return DriverPackage::PostgreSql;
        }
        return std::nullopt;
    }
}

QString workerExecutableName(DriverPackage package) {
    QString base;
    switch (package) {
    case DriverPackage::MongoWorker: base = QStringLiteral("quesail-mongo-worker"); break;
    case DriverPackage::CassandraWorker: base = QStringLiteral("quesail-cassandra-worker"); break;
    case DriverPackage::KafkaWorker: base = QStringLiteral("quesail-kafka-worker"); break;
    case DriverPackage::ZooKeeperWorker: base = QStringLiteral("quesail-zookeeper-worker"); break;
    case DriverPackage::DuckDbWorker: base = QStringLiteral("quesail-duckdb-worker"); break;
    case DriverPackage::NebulaWorker: base = QStringLiteral("quesail-nebula-worker"); break;
    case DriverPackage::ServiceBusWorker: base = QStringLiteral("quesail-servicebus-worker"); break;
    default: return {};
    }
#ifdef Q_OS_WIN
    base += QStringLiteral(".exe");
#endif
    return base;
}

QString workerExecutablePath(DriverPackage package) {
    const auto name = workerExecutableName(package);
    if (name.isEmpty()) return {};
    const auto appDir = QCoreApplication::applicationDirPath();
    QStringList candidates;
    if (!appDir.isEmpty()) {
#ifdef Q_OS_MACOS
        candidates << (appDir + QStringLiteral("/../Helpers/") + name);
        if (appDir.endsWith(QStringLiteral("/quesail.app/Contents/MacOS")))
            candidates << (appDir + QStringLiteral("/../../../") + name);
#endif
        candidates << (appDir + QLatin1Char('/') + name);
    }
    if (const auto bundled = bundledDriverPackagesDirectory(); !bundled.isEmpty()) {
        const auto key = packageKey(package);
        candidates << (bundled + QStringLiteral("/workers/") + key + QLatin1Char('/') + name)
                   << (bundled + QLatin1Char('/') + key + QLatin1Char('/') + name);
    }
    if (const auto managedDir = driverPackageDirectory(package); !managedDir.isEmpty())
        candidates << QDir(managedDir).filePath(name);
    for (const auto& candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.isFile() && info.isExecutable())
            return info.absoluteFilePath();
    }
    return {};
}

WorkerProtocolSpec workerProtocolSpec(DriverPackage package) {
    if (package == DriverPackage::DuckDbWorker)
        return {2, 2};
    return {1, 1};
}

QString workerProtocolDirSegment(DriverPackage package) {
    return QStringLiteral("p%1").arg(workerProtocolSpec(package).targetProtocolVersion);
}

QString workerLegacyPackageDirectory(DriverPackage package) {
    if (!isWorkerPackage(package)) return {};
    const auto root = driverPackagesDirectory();
    const auto platform = packagePlatform();
    if (root.isEmpty() || platform.isEmpty()) return {};
    return QDir(root).filePath(packageKey(package) + QLatin1Char('/') + platform);
}

WorkerManifest parseWorkerInfoJson(const QByteArray& json) {
    WorkerManifest out;
    const auto doc = QJsonDocument::fromJson(json);
    if (!doc.isObject())
        return out;
    const auto obj = doc.object();
    out.packageKey = obj.value(QStringLiteral("package")).toString();
    if (out.packageKey.isEmpty())
        out.packageKey = obj.value(QStringLiteral("worker")).toString();
    out.platform = obj.value(QStringLiteral("platform")).toString();
    out.protocolVersion = obj.value(QStringLiteral("protocolVersion")).toInt(0);
    out.workerVersion = obj.value(QStringLiteral("workerVersion")).toString().trimmed();
    out.engineVersion = obj.value(QStringLiteral("engineVersion")).toString().trimmed();
    out.asset = obj.value(QStringLiteral("asset")).toString().trimmed();
    out.sha256 = obj.value(QStringLiteral("sha256")).toString().trimmed();
    const auto caps = obj.value(QStringLiteral("capabilities")).toArray();
    for (int i = 0; i < int(caps.size()); ++i) {
        const QString c = caps.at(i).toString().trimmed();
        if (!c.isEmpty())
            out.capabilities << c;
    }
    out.valid = out.protocolVersion > 0 || !out.workerVersion.isEmpty() || !out.packageKey.isEmpty();
    return out;
}

WorkerManifest readWorkerManifest(const QString& directory) {
    if (directory.isEmpty())
        return {};
    QFile file(QDir(directory).filePath(QStringLiteral("manifest.json")));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 65536)
        return {};
    return parseWorkerInfoJson(file.readAll());
}

bool writeWorkerManifest(const QString& directory, const WorkerManifest& manifest) {
    if (directory.isEmpty())
        return false;
    QJsonObject obj{
        {QStringLiteral("package"), manifest.packageKey},
        {QStringLiteral("platform"), manifest.platform},
        {QStringLiteral("protocolVersion"), manifest.protocolVersion},
        {QStringLiteral("workerVersion"), manifest.workerVersion},
        {QStringLiteral("engineVersion"), manifest.engineVersion},
        {QStringLiteral("capabilities"), QJsonArray::fromStringList(manifest.capabilities)},
    };
    if (!manifest.asset.isEmpty())
        obj.insert(QStringLiteral("asset"), manifest.asset);
    if (!manifest.sha256.isEmpty())
        obj.insert(QStringLiteral("sha256"), manifest.sha256);
    QSaveFile file(QDir(directory).filePath(QStringLiteral("manifest.json")));
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return file.write(bytes) == bytes.size() && file.commit();
}

WorkerManifest probeWorkerInfo(const QString& executablePath, int timeoutMs) {
    const QFileInfo info(executablePath);
    if (!info.isFile() || !info.isExecutable())
        return {};
    QProcess proc;
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    proc.start(info.absoluteFilePath(), QStringList{QStringLiteral("--info")});
    if (!proc.waitForStarted(qBound(200, timeoutMs, 5000)))
        return {};
    if (!proc.waitForFinished(qBound(200, timeoutMs, 5000))) {
        proc.kill();
        proc.waitForFinished(300);
        return {};
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0)
        return {};
    const QByteArray out = proc.readAllStandardOutput().trimmed();
    if (out.isEmpty() || out.size() > 65536)
        return {};
    return parseWorkerInfoJson(out);
}

static bool hasOlderWorkerSibling(const QString& legacyDir, const QString& exeName, const QString& currentSeg) {
    if (legacyDir.isEmpty() || exeName.isEmpty())
        return false;
    if (QFileInfo(QDir(legacyDir).filePath(exeName)).isFile())
        return true;
    const QDir dir(legacyDir);
    if (!dir.exists())
        return false;
    const auto entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    static const QRegularExpression genPattern(QStringLiteral("^p\\d+$"));
    for (int i = 0; i < int(entries.size()); ++i) {
        const QString sub = entries.at(i);
        if (sub == currentSeg || !genPattern.match(sub).hasMatch())
            continue;
        if (QFileInfo(dir.filePath(sub + QLatin1Char('/') + exeName)).isFile())
            return true;
    }
    return false;
}

WorkerInstallState inspectWorkerInstallState(DriverPackage package, WorkerManifest* manifestOut) {
    if (!isWorkerPackage(package))
        return WorkerInstallState::NotInstalled;
    const QString exeName = workerExecutableName(package);
    const auto spec = workerProtocolSpec(package);
    const QString resolvedExe = workerExecutablePath(package);
    if (!resolvedExe.isEmpty()) {
        const QString exeDir = QFileInfo(resolvedExe).absolutePath();
        WorkerManifest manifest = readWorkerManifest(exeDir);
        if (!manifest.valid)
            manifest = probeWorkerInfo(resolvedExe, 800);
        if (manifestOut)
            *manifestOut = manifest;
        const QString managedDir = driverPackageDirectory(package);
        const bool isManaged = !managedDir.isEmpty() &&
            QFileInfo(exeDir).canonicalFilePath() == QFileInfo(managedDir).canonicalFilePath();
        if (isManaged && manifest.protocolVersion > 0 && manifest.protocolVersion < spec.minProtocolVersion)
            return WorkerInstallState::OutdatedProtocol;
        if (isManaged && !manifest.workerVersion.isEmpty() && manifest.workerVersion != QStringLiteral("dev")) {
            const auto installedVer = QVersionNumber::fromString(manifest.workerVersion);
            const auto hostVer = QVersionNumber::fromString(quesail::coreVersionString());
            if (!installedVer.isNull() && !hostVer.isNull() &&
                installedVer.majorVersion() == 0 &&
                QVersionNumber::compare(installedVer, hostVer) < 0) {
                return WorkerInstallState::UpdateAvailable;
            }
        }
        return WorkerInstallState::Ready;
    }
    const QString legacyDir = workerLegacyPackageDirectory(package);
    if (hasOlderWorkerSibling(legacyDir, exeName, workerProtocolDirSegment(package)))
        return WorkerInstallState::OutdatedProtocol;
    return WorkerInstallState::NotInstalled;
}

void cleanupOutdatedWorkerDirectories(DriverPackage package) {
    if (!isWorkerPackage(package))
        return;
    const QString legacyDir = workerLegacyPackageDirectory(package);
    if (legacyDir.isEmpty())
        return;
    const QString currentSeg = workerProtocolDirSegment(package);
    const QString exeName = workerExecutableName(package);
    QDir dir(legacyDir);
    if (!dir.exists())
        return;
    const QString legacyExe = dir.filePath(exeName);
    if (QFileInfo(legacyExe).isFile())
        QFile::remove(legacyExe);
    const QString legacyManifest = dir.filePath(QStringLiteral("manifest.json"));
    if (QFileInfo(legacyManifest).isFile())
        QFile::remove(legacyManifest);
    static const QRegularExpression genPattern(QStringLiteral("^p\\d+$"));
    const auto entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (int i = 0; i < int(entries.size()); ++i) {
        const QString sub = entries.at(i);
        if (sub == currentSeg || !genPattern.match(sub).hasMatch())
            continue;
        QDir(dir.filePath(sub)).removeRecursively();
    }
}

QString customMavenMirrorUrl() {
    const auto saved = QSettings().value(mavenMirrorKey).toString().trimmed();
    if (saved.isEmpty()) return {};
    const QUrl url(saved, QUrl::StrictMode);
    if (!url.isValid() || (url.scheme() != QStringLiteral("https") && url.scheme() != QStringLiteral("http")) ||
        url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment())
        return {};
    return saved;
}

bool saveCustomMavenMirrorUrl(const QString& url, QString* errorOut) {
    const auto trimmed = url.trimmed();
    if (!trimmed.isEmpty()) {
        const QUrl parsed(trimmed, QUrl::StrictMode);
        if (!parsed.isValid() ||
            (parsed.scheme() != QStringLiteral("https") && parsed.scheme() != QStringLiteral("http")) ||
            parsed.host().isEmpty() || !parsed.userInfo().isEmpty() || parsed.hasQuery() || parsed.hasFragment()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("镜像地址需为有效的 http/https 地址，且不能包含账号凭据或查询参数。"));
            return false;
        }
    }
    QSettings settings;
    if (trimmed.isEmpty()) settings.remove(mavenMirrorKey);
    else settings.setValue(mavenMirrorKey, trimmed);
    settings.sync();
    return settings.status() == QSettings::NoError;
}

QString driverTierLabel(DriverTier tier) {
    switch (tier) {
    case DriverTier::BuiltinNative: return quesail::trText(QStringLiteral("内置原生"));
    case DriverTier::BuiltinProtocol: return quesail::trText(QStringLiteral("内置协议"));
    case DriverTier::ManagedJdbc: return quesail::trText(QStringLiteral("托管 JDBC"));
    case DriverTier::WorkerComponent: return quesail::trText(QStringLiteral("独立组件"));
    case DriverTier::VendorJdbc: return quesail::trText(QStringLiteral("厂商 JDBC"));
    }
    return {};
}

QString customManagedJdbcJar(DatabaseKind kind) {
    auto firstJarInDir = [](const QString& dirPath) -> QString {
        if (dirPath.isEmpty()) return {};
        const QDir dir(dirPath);
        if (!dir.exists()) return {};
        const auto files = dir.entryInfoList(QStringList{QStringLiteral("*.jar")}, QDir::Files | QDir::Readable, QDir::Name);
        for (const auto& info : files) {
            if (info.isFile() && info.isReadable())
                return info.absoluteFilePath();
        }
        return {};
    };
    if (const auto found = firstJarInDir(vendorJdbcDirectory(kind)); !found.isEmpty())
        return found;
    if (const auto bundled = bundledDriverPackagesDirectory(); !bundled.isEmpty()) {
        const auto key = databaseKindKey(kind);
        if (!key.isEmpty()) {
            if (const auto found = firstJarInDir(QDir(bundled).filePath(QStringLiteral("vendor-jdbc/") + key)); !found.isEmpty())
                return found;
        }
    }
    return {};
}

bool installLocalJdbcJar(DatabaseKind kind, const QString& sourcePath, QString* errorOut) {
    const auto failInstall = [&](const QString& msg) {
        if (errorOut) *errorOut = msg;
        return false;
    };
    const QFileInfo source(sourcePath);
    if (!source.exists() || !source.isFile() || !source.isReadable() ||
        source.suffix().compare(QStringLiteral("jar"), Qt::CaseInsensitive) != 0)
        return failInstall(quesail::trText(QStringLiteral("请选择可读取的 .jar 驱动文件。")));
    if (source.size() <= 0 || source.size() > 256 * mib)
        return failInstall(quesail::trText(QStringLiteral("驱动 JAR 文件大小超出允许范围（1B ~ 256 MiB）。")));
    QFile input(source.absoluteFilePath());
    if (!input.open(QIODevice::ReadOnly))
        return failInstall(quesail::trText(QStringLiteral("无法读取所选 JAR 文件。")));
    if (input.read(2) != QByteArray("PK"))
        return failInstall(quesail::trText(QStringLiteral("所选文件不是有效的 JAR/ZIP 压缩包。")));
    input.seek(0);

    const auto targetDirPath = vendorJdbcDirectory(kind);
    if (targetDirPath.isEmpty() || !QDir().mkpath(targetDirPath))
        return failInstall(quesail::trText(QStringLiteral("无法创建本地驱动存储目录。")));
    QDir targetDir(targetDirPath);
    const auto fileName = source.fileName();
    if (fileName.isEmpty() || fileName.contains('/') || fileName.contains('\\'))
        return failInstall(quesail::trText(QStringLiteral("驱动文件名无效。")));
    const auto targetPath = targetDir.filePath(fileName);

    QSaveFile output(targetPath);
    if (!output.open(QIODevice::WriteOnly))
        return failInstall(quesail::trText(QStringLiteral("无法写入本地驱动目录。")));
    QByteArray chunk;
    while (!(chunk = input.read(1024 * 1024)).isEmpty()) {
        if (output.write(chunk) != chunk.size()) {
            output.cancelWriting();
            return failInstall(quesail::trText(QStringLiteral("复制 JAR 文件失败。")));
        }
    }
    if (!output.commit())
        return failInstall(quesail::trText(QStringLiteral("无法保存 JAR 文件到驱动目录。")));

    for (const auto& existing : targetDir.entryInfoList(QStringList{QStringLiteral("*.jar")}, QDir::Files)) {
        if (existing.absoluteFilePath() != QFileInfo(targetPath).absoluteFilePath())
            QFile::remove(existing.absoluteFilePath());
    }
    return true;
}

QString managedJdbcJar(DatabaseKind kind) {
    const auto managedPkg = managedPackageForDriver(kind);
    if (managedPkg && isJdbcPackage(*managedPkg)) {
        const auto package = *managedPkg;
        const auto asset = driverDownload(package).asset;
        if (!asset.isEmpty()) {
            const auto jar = QFileInfo(QDir(driverPackageDirectory(package)).filePath(asset));
            if (jar.isFile() && jar.isReadable())
                return jar.absoluteFilePath();
            const auto bundledRoot = bundledDriverPackagesDirectory();
            if (!bundledRoot.isEmpty()) {
                const QFileInfo bundled(QDir(bundledRoot).filePath(packageKey(package) + QLatin1Char('/') + asset));
                if (bundled.isFile() && bundled.isReadable())
                    return bundled.absoluteFilePath();
            }
        }
    }
    return customManagedJdbcJar(kind);
}

QString jdbcJarPath(DatabaseKind kind, const QString& selected) {
    if (!selected.isEmpty()) return selected;
    const auto managed = managedJdbcJar(kind);
    if (!managed.isEmpty() || kind != DatabaseKind::Trino) return managed;
    const QFileInfo previous(QDir(driverPackageDirectory(DriverPackage::Trino)).filePath("trino-jdbc-480.jar"));
    return previous.isFile() && previous.isReadable() ? previous.absoluteFilePath() : QString{};
}

DriverDownload driverDownload(DriverPackage package) {
    const auto mavenBase = effectiveMavenBaseUrl();
    auto jar = [&mavenBase](const QString& path, const char* digest, qint64 maxBytes = 24 * mib) -> DriverDownload {
        return {path.section('/', -1), QUrl(mavenBase + path), QByteArray::fromHex(digest), maxBytes, false};
    };
    switch (package) {
    case DriverPackage::H2:
        return jar("com/h2database/h2/2.3.232/h2-2.3.232.jar",
                   "8dae62d22db8982c3dcb3826edb9c727c5d302063a67eef7d63d82de401f07d3");
    case DriverPackage::Dameng:
        return jar("com/dameng/DmJdbcDriver18/8.1.3.140/DmJdbcDriver18-8.1.3.140.jar",
                   "9af4ff4d6ed15948507f528a18ab9b7196b3600d9169ad7998c19869031a3c6f");
    case DriverPackage::Db2:
        return jar("com/ibm/db2/jcc/12.1.3.0/jcc-12.1.3.0.jar",
                   "6380b30ba7ce3262c775720066dbd2a3abc14dd0212619068e589866894029c7");
    case DriverPackage::Kingbase:
        return jar("cn/com/kingbase/kingbase8/9.0.1/kingbase8-9.0.1.jar",
                   "662ad6f0646cc3fb9b552c9fff93e09bf9eb12e4a9f33f0dec18a624cb48104c");
    case DriverPackage::GaussDb:
        return jar("com/huaweicloud/gaussdb/gaussdbjdbc/506.0.0.b058/gaussdbjdbc-506.0.0.b058.jar",
                   "f7cbac0cb554a408bbe683167f9b25e61fc2b21552098ac12e925a205e342765");
    case DriverPackage::OpenGauss:
        return jar("org/opengauss/opengauss-jdbc/7.0.0-og/opengauss-jdbc-7.0.0-og.jar",
                   "976a3eb98a9ca537a667be672d9bd8f6bc6415fcc6f4a782217a5bd7be30dc4f");
    case DriverPackage::Trino:
        return jar("io/trino/trino-jdbc/484/trino-jdbc-484.jar",
                   "46476af2968e6f3234e8b22d7e29c26e6d7213ce88ab546a29c4c318c921cd34");
    case DriverPackage::Spanner:
        return jar("com/google/cloud/google-cloud-spanner-jdbc/2.50.0/google-cloud-spanner-jdbc-2.50.0-single-jar-with-dependencies.jar",
                   "2ac13fcfac356f480c8b6b48131446693926c3c4fee20912f28b21654422a245", 96 * mib);
    case DriverPackage::Iris:
        return jar("com/intersystems/intersystems-jdbc/3.11.0/intersystems-jdbc-3.11.0.jar",
                   "08469804eadbfe62f8139b42cd81af814180300f006d5132dd1ab11c8f9d80ce");
    case DriverPackage::Neo4j:
        return jar("org/neo4j/neo4j-jdbc-full-bundle/6.9.1/neo4j-jdbc-full-bundle-6.9.1.jar",
                   "ad2ea00288bd1ec40c65674cb8c44cf3e1e5c2975d997272149f10229be4c511");
    case DriverPackage::Hive:
        return jar("org/apache/hive/hive-jdbc/4.0.1/hive-jdbc-4.0.1-standalone.jar",
                   "5d74bb0130aae6a8a2fad9cf5ffa1608974a55f1013464334490f7e06311959e", 64 * mib);
    case DriverPackage::Ignite2:
        return jar("org/apache/ignite/ignite-core/2.17.0/ignite-core-2.17.0.jar",
                   "99eb9daa15208b6aaf39adb11403b5f6a6380ace134a5100b9be349bc81901da");
    case DriverPackage::Access:
        return jar("io/github/spannm/ucanaccess/5.2.0/ucanaccess-5.2.0-uber.jar",
                   "3512cd32fa8b5cd96a37f2bedf1e240a79be26104422476b0f1b915a5dfc8b02");
    case DriverPackage::PrestoSql:
        return jar("io/prestosql/presto-jdbc/350/presto-jdbc-350.jar",
                   "664a23e517c120c1d5a9bb88b215612b117415b9f1649bc22c48298eaf3f979b");
    case DriverPackage::Oracle:
        return jar("com/oracle/database/jdbc/ojdbc11/23.26.4.0.0/ojdbc11-23.26.4.0.0.jar",
                   "df977e9291499cd4ceee7d577462c285987dd2ad0216637c0865eb98956a9e6e");
    case DriverPackage::SqlServer:
        return jar("com/microsoft/sqlserver/mssql-jdbc/13.6.3.jre11/mssql-jdbc-13.6.3.jre11.jar",
                   "68d62bf746aebd53379d85d98dcf52f71c1ea959341f3e649bd15eedd43964a6");
    case DriverPackage::PostgreSql:
        return jar("org/postgresql/postgresql/42.7.5/postgresql-42.7.5.jar",
                   "69020b3bd20984543e817393f2e6c01a890ef2e37a77dd11d6d8508181d079ab");
    case DriverPackage::OceanBaseOracle:
        return jar("com/oceanbase/oceanbase-client/2.4.19/oceanbase-client-2.4.19.jar",
                   "d7c1511600b3e82e4c0dc5d426ec43aa39be9501fc6550713cb1c1a964d2ba60");
    case DriverPackage::Firebird:
        return jar("org/firebirdsql/jdbc/jaybird/6.0.7/jaybird-6.0.7.jar",
                   "c0186747e4d56c6083095b722a6da2ae513735c9e6f53c17e48a42f4c4a12158");
    case DriverPackage::FirebirdEmbedded: {
        const auto platform = packagePlatform();
        constexpr auto base = "https://github.com/FirebirdSQL/firebird/releases/download/v5.0.4/";
        auto fbPkg = [&](const char* asset, const char* hex) -> DriverDownload {
            const QString name = QString::fromLatin1(asset);
            return {name, QUrl(QString::fromLatin1(base) + name), QByteArray::fromHex(hex), 96 * mib, true};
        };
        if (platform == QStringLiteral("macos-arm64"))
            return fbPkg("Firebird-5.0.4.1812-0-macos-arm64.pkg",
                         "0c3495ec457720f3b3b51e1be0f36485f589732d6af38c9b04f1eb171d8d5509");
        if (platform == QStringLiteral("macos-x86_64"))
            return fbPkg("Firebird-5.0.4.1812-0-macos-x64.pkg",
                         "f6b587d8d16f528b9ce94bf006e204cc171620fbb64b90730790e7af612c2325");
        if (platform == QStringLiteral("windows-x86_64") || platform == QStringLiteral("windows7-x86_64"))
            return fbPkg("Firebird-5.0.4.1812-0-windows-x64.zip",
                         "01e844fce4d5f53272a76205dbc3a1ba4b782ab8e8eadcd808cdbccd9ce13b72");
        if (platform == QStringLiteral("linux-x86_64"))
            return fbPkg("Firebird-5.0.4.1812-0-linux-x64.tar.gz",
                         "ab6a15a0258f38b022be496bb5e038c14e8628ce9acd0f9a06288a3baedd917b");
        if (platform == QStringLiteral("linux-arm64"))
            return fbPkg("Firebird-5.0.4.1812-0-linux-arm64.tar.gz",
                         "1a3eb3d46b82e96c784800aeec37287d4c47acec4d8caed6c7897beb4ff6cee0");
        return {};
    }
    case DriverPackage::SqlCipher: {
        const auto platform = packagePlatform();
        if (platform.isEmpty()) return {};
        const auto ext = platform.startsWith(QLatin1String("windows"))
            ? QStringLiteral(".zip") : QStringLiteral(".tar.gz");
        return {QStringLiteral("Quesail-Driver-SqlCipher-4.6.1-p1-%1%2").arg(platform, ext),
                {}, {}, 16 * mib, true};
    }
    case DriverPackage::Ignite3:
        return jar("org/apache/ignite/ignite-jdbc/3.1.0/ignite-jdbc-3.1.0-all.jar",
                   "7dc532e7aee33257c13595539e47f04ff776f431a28569d1658fe41cf97737df", 48 * mib);
    case DriverPackage::IoTDb:
        return jar("org/apache/iotdb/iotdb-jdbc/2.0.12/iotdb-jdbc-2.0.12-jar-with-dependencies.jar",
                   "0947e82028e48861d416e37ad1dafe9b049d3d6e9f01d91325e3c8fccb734c47", 48 * mib);
    case DriverPackage::YashanDb:
        return jar("com/yashandb/yashandb-jdbc/1.10.19/yashandb-jdbc-1.10.19.jar",
                   "8858d381801d82930b2f7ea378e50abcc4ee265fe5d35e073c8d08a379c301bc");
    case DriverPackage::GBase8s:
        return jar("com/gbasedbt/jdbc/3.6.5.218_nobson/jdbc-3.6.5.218_nobson.jar",
                   "4d3b1dd24c454693d1a13d1dc0d5629b7ade62614ca5398eca3b1c29e890c904");
    case DriverPackage::XuguDb:
        return jar("com/xugudb/xugu-jdbc/12.3.9/xugu-jdbc-12.3.9.jar",
                   "eab7e0ad4ea8c462f76dee11f0c0513dbff04da40005ec582d626ffca7eb3ced");
    case DriverPackage::H2Legacy:
        return jar("com/h2database/h2/2.1.214/h2-2.1.214.jar",
                   "d623cdc0f61d218cf549a8d09f1c391ff91096116b22e2475475fce4fbe72bd0");
    case DriverPackage::HsqlDb:
        return jar("org/hsqldb/hsqldb/2.7.4/hsqldb-2.7.4.jar",
                   "5fab2bb4384ac06b762638c8fa2740c944b8d080e4796c0c6c2af8b90dd4e5ad");
    case DriverPackage::Derby:
        return jar("org/apache/derby/derbyclient/10.14.2.0/derbyclient-10.14.2.0.jar",
                   "2fdcd2a01cec01315c497e321940b7d39c1e8310d31922b3a0099ccefdd8bfbd");
    case DriverPackage::Informix:
        return jar("com/ibm/informix/jdbc/15.0.1.4/jdbc-15.0.1.4.jar",
                   "152fe3380e414261266d7bde6bacae348c94b6db0cf16f969d1094368449cec7");
    case DriverPackage::DatabricksSql:
        return jar("com/databricks/databricks-jdbc/3.4.6/databricks-jdbc-3.4.6.jar",
                   "e9a4c0735804d7d5440232198659ddd7a177f898634d128d9cbdac694a9f8de7", 64 * mib);
    case DriverPackage::SapHana:
        return jar("com/sap/cloud/db/jdbc/ngdbc/2.31.8/ngdbc-2.31.8.jar",
                   "22ef2b215829852f944069764e12071ce789117213ab2e4a73c98e1a9f3de419");
    case DriverPackage::Teradata:
        return jar("com/teradata/jdbc/terajdbc/20.00.00.65/terajdbc-20.00.00.65.jar",
                   "6621b83b46497a47b41ac3acb4cff07703cffae176e87ddf6274b52ce1798bf2");
    case DriverPackage::Vertica:
        return jar("com/vertica/jdbc/vertica-jdbc/25.3.0-0/vertica-jdbc-25.3.0-0.jar",
                   "f43c4ed61a9639d95214e00c888fd21c4ea283d60ca2ce06c6855a774ff5e583");
    case DriverPackage::Exasol:
        return jar("com/exasol/exasol-jdbc/26.2.11/exasol-jdbc-26.2.11.jar",
                   "b56c690c01c190c79b4062452db69de250c28dd087477a619f79b2350c65e0af");
    case DriverPackage::Snowflake:
        return jar("net/snowflake/snowflake-jdbc/4.4.2/snowflake-jdbc-4.4.2.jar",
                   "8dcc192a7d5452f29c49a21d2f4e347ec3591fb138345ce9a00f15cafb67d2f8", 128 * mib);
    case DriverPackage::Redshift:
        return jar("com/amazon/redshift/redshift-jdbc42/2.3.0/redshift-jdbc42-2.3.0.jar",
                   "133009e292b583654c45e37bce15947d4e17a60a5804f730cb8abd22320b4295");
    case DriverPackage::Kyuubi:
        return jar("org/apache/kyuubi/kyuubi-hive-jdbc-shaded/1.13.0/kyuubi-hive-jdbc-shaded-1.13.0.jar",
                   "9a41fcb10709381e811b186802ea317f2b7e2f1ebf4ff2d4e26a7ca9b5239021", 48 * mib);
    case DriverPackage::Dremio:
        return jar("org/apache/arrow/flight-sql-jdbc-driver/20.0.0/flight-sql-jdbc-driver-20.0.0.jar",
                   "dcab7a551324d02bda3ebf2e4e5e29ec62f40d12eb561b8991e144a6bcc7a2a9", 64 * mib);
    case DriverPackage::Phoenix:
        return jar("org/apache/phoenix/phoenix-queryserver-client/6.0.0/phoenix-queryserver-client-6.0.0.jar",
                   "94e634ded958525f1dee090999c77ab1d0e7e022ea2767b0c73416cc67c8ebcf");
    case DriverPackage::Kylin:
        return jar("org/apache/kylin/kylin-jdbc/5.0.5/kylin-jdbc-5.0.5.jar",
                   "e4ec598dac5a05b46c0f9f7032068bde6a55fec46a6ed3a35a21880ef14b3c87");
    case DriverPackage::Impala:
        // Hosted on Cloudera's official repository rather than Maven Central mirrors.
        return {QStringLiteral("ImpalaJDBC42-2.6.26.1031.jar"),
                QUrl(QStringLiteral("https://repository.cloudera.com/repository/cloudera-repos/Impala/ImpalaJDBC42/2.6.26.1031/ImpalaJDBC42-2.6.26.1031.jar")),
                QByteArray::fromHex("22d4f3a39d11e8a75ce335b76c44383c8c66c11bc0bfb0b87f5c3012382b790c"),
                24 * mib, false};
    case DriverPackage::Java:
    case DriverPackage::Redis: {
        const auto platform = packagePlatform();
        if (platform.isEmpty()) return {};
        if (package == DriverPackage::Redis && platform == QStringLiteral("windows7-x86_64"))
            return {};
        const auto prefix = package == DriverPackage::Java ? "JRE" : "Driver-Redis";
        const auto ext = (package == DriverPackage::Java && platform == QStringLiteral("windows7-x86_64"))
            ? QStringLiteral(".zip") : QStringLiteral(".tar.gz");
        return {QString("Quesail-%1-%2-%3%4").arg(quesail::coreVersionString(), prefix, platform, ext), {},
                {}, package == DriverPackage::Java ? 180 * mib : 8 * mib, true};
    }
    case DriverPackage::MongoWorker:
    case DriverPackage::CassandraWorker:
    case DriverPackage::KafkaWorker:
    case DriverPackage::ZooKeeperWorker:
    case DriverPackage::DuckDbWorker:
    case DriverPackage::NebulaWorker:
    case DriverPackage::ServiceBusWorker: {
        const auto platform = packagePlatform();
        if (platform.isEmpty() || platform == QStringLiteral("windows7-x86_64"))
            return {};
        const char* label = nullptr;
        switch (package) {
        case DriverPackage::MongoWorker: label = "Mongo"; break;
        case DriverPackage::CassandraWorker: label = "Cassandra"; break;
        case DriverPackage::KafkaWorker: label = "Kafka"; break;
        case DriverPackage::ZooKeeperWorker: label = "ZooKeeper"; break;
        case DriverPackage::DuckDbWorker: label = "DuckDB"; break;
        case DriverPackage::NebulaWorker: label = "Nebula"; break;
        case DriverPackage::ServiceBusWorker: label = "ServiceBus"; break;
        default: break;
        }
        const auto ext = platform.startsWith(QStringLiteral("windows"))
            ? QStringLiteral(".zip") : QStringLiteral(".tar.gz");
        const qint64 maxBytes = package == DriverPackage::DuckDbWorker ? 96 * mib : 48 * mib;
        return {QString("Quesail-%1-Worker-%2-%3%4").arg(quesail::coreVersionString(), QLatin1String(label), platform, ext),
                {}, {}, maxBytes, true};
    }
    }
    return {};
}

QUrl releaseAssetDownloadUrl(const QString& assetName) {
    const auto tag = QStringLiteral("v") + quesail::versionString();
    return QUrl(QLatin1String(releaseRepository) + tag + QLatin1Char('/') + assetName);
}

QUrl releaseAssetSha256Url(const QString& assetName) {
    return releaseAssetDownloadUrl(assetName + QStringLiteral(".sha256"));
}

QUrl releaseSha256SumsUrl() {
    return releaseAssetDownloadUrl(QStringLiteral("SHA256SUMS.txt"));
}

DriverDownload driverAssetFromSha256Text(DriverDownload download, const QByteArray& checksumText) {
    if (download.asset.isEmpty() || checksumText.isEmpty())
        return {};
    static const QRegularExpression hexPattern(QStringLiteral("^[0-9a-fA-F]{64}$"));
    const QList<QByteArray> rawLines = checksumText.split('\n');
    QStringList lines;
    for (int i = 0; i < int(rawLines.size()); ++i) {
        const QString line = QString::fromUtf8(rawLines.at(i)).trimmed();
        if (!line.isEmpty() && !line.startsWith(QLatin1Char('#')))
            lines << line;
    }
    if (lines.isEmpty())
        return {};
    const bool singleLine = int(lines.size()) == 1;
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i);
        const int sepIdx = line.indexOf(QRegularExpression(QStringLiteral("\\s+")));
        if (sepIdx < 0) {
            if (singleLine && hexPattern.match(line).hasMatch()) {
                download.url = releaseAssetDownloadUrl(download.asset);
                download.sha256 = QByteArray::fromHex(line.toLatin1());
                return download;
            }
            continue;
        }
        const QString hex = line.left(sepIdx);
        if (!hexPattern.match(hex).hasMatch())
            continue;
        QString fileToken = line.mid(sepIdx).trimmed();
        if (fileToken.startsWith(QLatin1Char('*')))
            fileToken.remove(0, 1);
        if (fileToken.startsWith(QLatin1String("./")))
            fileToken.remove(0, 2);
        const QString baseName = QFileInfo(fileToken).fileName();
        if (baseName == download.asset) {
            download.url = releaseAssetDownloadUrl(download.asset);
            download.sha256 = QByteArray::fromHex(hex.toLatin1());
            return download;
        }
    }
    return {};
}

DriverDownload githubDriverAsset(DriverDownload download, const QByteArray& releaseJson) {
    const auto release = QJsonDocument::fromJson(releaseJson).object();
    const auto tag = QStringLiteral("v") + quesail::versionString();
    if (release["tag_name"].toString() != tag || release["draft"].toBool()) return {};
    const auto expectedUrl = QUrl(releaseRepository + tag + '/' + download.asset);
    static const QRegularExpression hashPattern("^sha256:[0-9a-f]{64}$");
    for (const auto& value : release["assets"].toArray()) {
        const auto entry = value.toObject();
        if (entry["name"].toString() != download.asset) continue;
        const auto digest = entry["digest"].toString();
        const auto size = entry["size"].toDouble();
        if (!hashPattern.match(digest).hasMatch() || size <= 0 || size > download.maxBytes ||
            entry["state"].toString() != "uploaded" ||
            QUrl(entry["browser_download_url"].toString()) != expectedUrl) return {};
        download.url = expectedUrl;
        download.maxBytes = qint64(size);
        download.sha256 = QByteArray::fromHex(digest.mid(7).toLatin1());
        return download;
    }
    return {};
}

bool jdbcBridgeSupported() {
#ifdef QUESAIL_HAS_JDBC
    return true;
#else
    return false;
#endif
}
bool managedRedisSupported() {
#ifdef QUESAIL_MANAGED_REDIS
    return true;
#else
    return false;
#endif
}

bool isLegacyWindowsBuild() {
#ifdef QUESAIL_WIN7
    return true;
#else
    return false;
#endif
}

int managedJavaMajorVersion() {
#ifdef QUESAIL_WIN7
    return 17;
#else
    return 25;
#endif
}

bool windowsUcrtAvailable() {
#ifdef Q_OS_WIN
    if (HMODULE loaded = GetModuleHandleW(L"ucrtbase.dll"))
        return loaded != nullptr;
    if (HMODULE ucrt = LoadLibraryW(L"ucrtbase.dll")) {
        FreeLibrary(ucrt);
        return true;
    }
    return false;
#else
    return true;
#endif
}

QString missingWindowsUcrtMessage() {
    return quesail::trText(QStringLiteral(
        "无法启动 Java 辅助进程：检测到当前 Windows 7/8 系统缺少通用 C 运行库（UCRT / ucrtbase.dll）。"
        "请先安装微软系统更新补丁 KB2999226（Windows 7 需 SP1）或 Visual C++ 2015–2022 Redistributable 运行库后重试。"));
}
}
