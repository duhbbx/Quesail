#include "driver_manager_pane.hpp"
#include "driver_release_resolver.hpp"
#include "main_window.hpp"
#include "background_job.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include "export_paths.hpp"
#include "java_launch_dialog.hpp"
#include "quesail/database.hpp"
#include "quesail/http_services.hpp"
#include "quesail/component_manifest.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/version.hpp"

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProgressBar>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QTemporaryDir>
#include <QTabWidget>
#include <QThreadPool>
#include <QTimer>
#include <QVariant>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <utility>

namespace {

using quesail::DatabaseKind;
using quesail::DriverDownload;
using quesail::DriverPackage;
using quesail::JavaRuntimePreference;
using quesail::JavaRuntimeSource;
using namespace quesail::ui;

constexpr auto kDownloadSourceKey = "drivers/downloadSource";
constexpr auto kReleaseMirrorKey = "drivers/releaseMirrorUrl";
constexpr auto kAliyunMavenMirrorUrl = "https://maven.aliyun.com/repository/public/";
constexpr auto kGitHubReleasePrefix = "https://github.com/duhbbx/Quesail/releases/download/";
constexpr auto kKb2999226SupportUrl = "https://support.microsoft.com/help/2999226";

enum class Family { All, Relational, Domestic, Embedded, Analytics, Document, Messaging };
enum class State { All, Available, Setup, Unavailable };

bool supportsManagedJdbc(DatabaseKind kind) {
    return quesail::usesJdbcDriver(kind) ||
           ((kind == DatabaseKind::Oracle || kind == DatabaseKind::SQLServer ||
             kind == DatabaseKind::OceanBaseOracle || kind == DatabaseKind::Firebird ||
             kind == DatabaseKind::Ignite3 || kind == DatabaseKind::IoTDb ||
             quesail::managedPackageForDriver(kind) == DriverPackage::PostgreSql) &&
            quesail::jdbcBridgeSupported());
}

Family driverFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Rqlite:
    case DatabaseKind::SQLite:
    case DatabaseKind::H2:
    case DatabaseKind::Access:
    case DatabaseKind::DuckDb:
        return Family::Embedded;
    case DatabaseKind::BigQuery:
    case DatabaseKind::Spanner:
    case DatabaseKind::SpannerPostgres:
    case DatabaseKind::Databend:
    case DatabaseKind::CnosDb:
    case DatabaseKind::IoTDb:
    case DatabaseKind::Tdengine:
    case DatabaseKind::Hive:
    case DatabaseKind::SparkSql:
    case DatabaseKind::Ignite3:
    case DatabaseKind::Ignite2:
    case DatabaseKind::Trino:
    case DatabaseKind::PrestoSql:
    case DatabaseKind::ClickHouse:
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
        return Family::Analytics;
    case DatabaseKind::RabbitMq:
    case DatabaseKind::Pulsar:
    case DatabaseKind::Artemis:
    case DatabaseKind::Sqs:
    case DatabaseKind::ServiceBus:
    case DatabaseKind::PubSub:
    case DatabaseKind::Nats:
    case DatabaseKind::Mqtt:
    case DatabaseKind::Kafka:
    case DatabaseKind::RocketMq:
        return Family::Messaging;
    case DatabaseKind::ZooKeeper:
    case DatabaseKind::Etcd:
    case DatabaseKind::EtcdV2:
    case DatabaseKind::Valkey: case DatabaseKind::AliyunTair: case DatabaseKind::Dragonfly: case DatabaseKind::Garnet: case DatabaseKind::FalkorDb: case DatabaseKind::Kvrocks:
    case DatabaseKind::Redis:
    case DatabaseKind::Qdrant:
    case DatabaseKind::Weaviate:
    case DatabaseKind::ChromaDb:
    case DatabaseKind::CouchDb:
    case DatabaseKind::Meilisearch:
    case DatabaseKind::Neo4j: case DatabaseKind::Memgraph:
    case DatabaseKind::NebulaGraph:
    case DatabaseKind::ScyllaDb:
    case DatabaseKind::DocumentDb:
    case DatabaseKind::Cassandra:
    case DatabaseKind::MongoDb:
        return Family::Document;
    case DatabaseKind::Dameng:
    case DatabaseKind::Kingbase:
    case DatabaseKind::UxDb:
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::GaussDb:
    case DatabaseKind::OpenGauss:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::TiDB:
        return Family::Domestic;
    default:
        return Family::Relational;
    }
}

QString stateLabel(State state) {
    switch (state) {
    case State::Available: return QStringLiteral("可用");
    case State::Setup: return QStringLiteral("待配置");
    case State::Unavailable: return QStringLiteral("当前构建不可用");
    default: return {};
    }
}

QLabel *label(QWidget *parent, const QString &text = {}, const QString &role = {}) {
    auto *value = new QLabel(text, parent);
    value->setTextFormat(Qt::PlainText);
    value->setObjectName(role);
    return value;
}

bool isValidMirrorPrefix(const QString &raw, QString *errorOut = nullptr) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return true;
    const QUrl parsed(trimmed, QUrl::StrictMode);
    if (!parsed.isValid() ||
        (parsed.scheme() != QStringLiteral("https") && parsed.scheme() != QStringLiteral("http")) ||
        parsed.host().isEmpty() || !parsed.userInfo().isEmpty() || parsed.hasQuery() || parsed.hasFragment()) {
        if (errorOut) {
            *errorOut = quesail::trText(
                QStringLiteral("镜像地址需为有效的 http/https 地址，且不能包含账号凭据或查询参数。"));
        }
        return false;
    }
    return true;
}

QString normalizeMirrorPrefix(const QString &raw) {
    QString clean = raw.trimmed();
    while (clean.endsWith(QLatin1Char('/')))
        clean.chop(1);
    return clean;
}

QString computeFileSha256Hex(const QString &filePath,
                             const std::shared_ptr<std::atomic_bool> &cancelled,
                             bool *okOut) {
    return quesail::ui::computeSha256HexFile(filePath, cancelled, okOut);
}

bool removeDirectoryWithFallback(const QString &dirPath) {
    if (dirPath.isEmpty() || !QFileInfo::exists(dirPath))
        return true;
    QDir dir(dirPath);
    return dir.removeRecursively();
}

class CurrentDriverRowDelegate final : public EnlargedItemIconDelegate {
public:
    explicit CurrentDriverRowDelegate(QTableView &view) : EnlargedItemIconDelegate(&view), view_(view) {}

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        if (index.row() == view_.currentIndex().row())
            option->state |= QStyle::State_Selected;
    }

private:
    const QTableView &view_;
};

} // namespace

namespace quesail::ui {

DriverMirrorSettings loadDriverMirrorSettings() {
    DriverMirrorSettings out;
    QSettings settings;
    const int rawSource = settings.value(kDownloadSourceKey, int(DriverDownloadSource::OfficialGitHub)).toInt();
    if (rawSource >= int(DriverDownloadSource::OfficialGitHub) &&
        rawSource <= int(DriverDownloadSource::CustomMirror)) {
        out.source = static_cast<DriverDownloadSource>(rawSource);
    }
    const QString releaseMirror = settings.value(kReleaseMirrorKey).toString().trimmed();
    if (isValidMirrorPrefix(releaseMirror))
        out.releaseMirrorPrefix = releaseMirror;
    out.mavenMirrorUrl = quesail::customMavenMirrorUrl();
    if (out.source == DriverDownloadSource::OfficialGitHub && !out.mavenMirrorUrl.isEmpty()) {
        out.source = (out.mavenMirrorUrl == QLatin1String(kAliyunMavenMirrorUrl))
                         ? DriverDownloadSource::ChinaMirror
                         : DriverDownloadSource::CustomMirror;
    }
    return out;
}

bool saveDriverMirrorSettings(const DriverMirrorSettings &settings, QString *errorOut) {
    QString err;
    if (!isValidMirrorPrefix(settings.releaseMirrorPrefix, &err)) {
        if (errorOut)
            *errorOut = err;
        return false;
    }

    QString effectiveMaven = settings.mavenMirrorUrl.trimmed();
    if (settings.source == DriverDownloadSource::OfficialGitHub) {
        effectiveMaven.clear();
    } else if (settings.source == DriverDownloadSource::ChinaMirror && effectiveMaven.isEmpty()) {
        effectiveMaven = QString::fromLatin1(kAliyunMavenMirrorUrl);
    }

    if (!quesail::saveCustomMavenMirrorUrl(effectiveMaven, &err)) {
        if (errorOut)
            *errorOut = err;
        return false;
    }

    QSettings qsettings;
    qsettings.setValue(kDownloadSourceKey, int(settings.source));
    const QString cleanRelease = settings.releaseMirrorPrefix.trimmed();
    if (cleanRelease.isEmpty())
        qsettings.remove(kReleaseMirrorKey);
    else
        qsettings.setValue(kReleaseMirrorKey, cleanRelease);
    qsettings.sync();
    return qsettings.status() == QSettings::NoError;
}

QString driverDownloadSourceLabel(DriverDownloadSource source) {
    switch (source) {
    case DriverDownloadSource::OfficialGitHub:
        return quesail::trText(QStringLiteral("GitHub 官方源（默认）"));
    case DriverDownloadSource::ChinaMirror:
        return quesail::trText(QStringLiteral("国内加速镜像（阿里云 Maven）"));
    case DriverDownloadSource::CustomMirror:
        return quesail::trText(QStringLiteral("自定义镜像源"));
    }
    return {};
}

QUrl resolveMirrorAssetUrl(const QUrl &officialUrl, const DriverMirrorSettings &settings) {
    if (!officialUrl.isValid())
        return officialUrl;
    if (settings.source == DriverDownloadSource::OfficialGitHub)
        return officialUrl;
    const QString mirrorBase = normalizeMirrorPrefix(settings.releaseMirrorPrefix);
    if (mirrorBase.isEmpty() || !isValidMirrorPrefix(mirrorBase))
        return officialUrl;

    const QString raw = officialUrl.toString(QUrl::FullyEncoded);
    const QString officialPrefix = QString::fromLatin1(kGitHubReleasePrefix);
    if (!raw.startsWith(officialPrefix))
        return officialUrl;

    const QString releaseSuffix = raw.mid(officialPrefix.size());
    if (mirrorBase.endsWith(QStringLiteral("/releases/download")))
        return QUrl(mirrorBase + QLatin1Char('/') + releaseSuffix);
    if (mirrorBase.endsWith(QStringLiteral("/github.com")))
        return QUrl(mirrorBase + QStringLiteral("/duhbbx/Quesail/releases/download/") + releaseSuffix);
    return QUrl(mirrorBase + QStringLiteral("/duhbbx/Quesail/releases/download/") + releaseSuffix);
}

QString formatWin7UcrtDiagnosticText(bool ucrtAvailable, bool legacyWinBuild, bool jdbcSupported) {
    if (!jdbcSupported)
        return {};
    if (!ucrtAvailable) {
        return quesail::trText(QStringLiteral(
            "检测到当前 Windows 7/8 系统缺少通用 C 运行库（UCRT / ucrtbase.dll）。\n"
            "• Quesail 主程序（Qt 5.15 MinGW）可直接运行，内置 SQLite 与原生驱动不受影响；\n"
            "• 启用托管 Java 17 运行时与 JDBC 桥接前，请确认系统已升级至 Windows 7 SP1 并安装微软补丁 KB2999226（或 Visual C++ 2015–2022 Redistributable x64），安装后重启 Quesail 并点击「重新检测 UCRT」。"));
    }
    if (legacyWinBuild) {
        return quesail::trText(QStringLiteral(
            "已检测到通用 C 运行库（UCRT / ucrtbase.dll），Windows 7 SP1 / Windows 8 环境可正常启动托管 Java 17 与 JDBC 桥接。"));
    }
    return {};
}

} // namespace quesail::ui

struct DriverManagerPane::DriverEntry {
    quesail::DriverInfo info;
    QString transport;
    QString version;
    QString artifact;
    QString localJar;
    std::optional<DriverPackage> package;
    QUrl docsUrl;
    QUrl downloadPageUrl;
    State state = State::Unavailable;
    bool installed = false;
    bool updateAvailable = false;
    bool outdatedProtocol = false;
    bool importableVendorJar = false;
    bool importableWorkerArchive = false;
};

QVector<DriverManagerPane::DriverEntry> DriverManagerPane::buildDriverEntries() {
    QVector<DriverManagerPane::DriverEntry> entries;
    for (const auto &info : quesail::driverRegistry()) {
        DriverManagerPane::DriverEntry entry;
        entry.info = info;
        entry.state = info.ready ? State::Available : State::Unavailable;
        const bool jdbc = quesail::usesJdbcDriver(info.id);
        entry.transport = jdbc ? QStringLiteral("JDBC") : QStringLiteral("原生");
        const auto managedPkg = quesail::managedPackageForDriver(info.id);
        if (managedPkg && quesail::isWorkerPackage(*managedPkg) &&
            (info.tier == quesail::DriverTier::WorkerComponent || info.id == DatabaseKind::ServiceBus)) {
            const bool optionalWorker = info.id == DatabaseKind::ServiceBus;
            entry.package = *managedPkg;
            entry.importableWorkerArchive = true;
            if (!optionalWorker) entry.transport = QStringLiteral("独立组件");
            quesail::WorkerManifest m; const auto ws = quesail::inspectWorkerInstallState(*managedPkg, &m);
            entry.installed = (ws == quesail::WorkerInstallState::Ready || ws == quesail::WorkerInstallState::UpdateAvailable);
            entry.updateAvailable = (ws == quesail::WorkerInstallState::UpdateAvailable);
            entry.outdatedProtocol = (ws == quesail::WorkerInstallState::OutdatedProtocol);
            if (!optionalWorker) entry.state = entry.installed ? State::Available : State::Setup;
            if (entry.outdatedProtocol) entry.info.status = QStringLiteral("独立驱动组件版本过旧，请更新以匹配当前主程序。");
            else if (entry.updateAvailable) entry.info.status = QStringLiteral("已安装旧版独立驱动组件，可按需更新至最新版本。");
            if (m.valid && !(m.engineVersion.isEmpty() && m.workerVersion.isEmpty())) entry.version = QStringLiteral("%1 (p%2)").arg(!m.engineVersion.isEmpty() ? m.engineVersion : m.workerVersion).arg(m.protocolVersion);
        }
        if (jdbc) {
            entry.localJar = quesail::managedJdbcJar(info.id);
            entry.installed = !entry.localJar.isEmpty();
            if (quesail::jdbcBridgeSupported()) {
                entry.state = info.ready && entry.installed ? State::Available : State::Setup;
                if (managedPkg && quesail::isJdbcPackage(*managedPkg))
                    entry.package = *managedPkg;
                else
                    entry.importableVendorJar = !quesail::isGenericJdbc(info.id);
                if (info.ready && !entry.installed) {
                    if (entry.package)
                        entry.info.status = QStringLiteral("可下载安装或选择官方 JDBC JAR。");
                    else if (!quesail::isGenericJdbc(info.id))
                        entry.info.status = QStringLiteral("可导入本地厂商 JAR 全局复用，或在连接高级设置中覆盖。");
                }
            }
        }
        if (const auto service = quesail::httpServiceInfo(info.id)) {
            entry.transport = info.id == DatabaseKind::ServiceBus
                ? QStringLiteral("HTTP(S) / AMQP")
                : QStringLiteral("HTTP(S)");
            entry.docsUrl = QUrl(QString::fromLatin1(service->documentation));
        }
        switch (info.id) {
        case DatabaseKind::Mqtt:
            entry.transport = QStringLiteral("MQTT");
            entry.docsUrl = QUrl(QStringLiteral("https://mqtt.org/mqtt-specification/"));
            break;
        case DatabaseKind::ZooKeeper:
            entry.docsUrl = QUrl(QStringLiteral("https://zookeeper.apache.org/doc/current/zookeeperProgrammers.html"));
            break;
        case DatabaseKind::RocketMq:
            entry.transport = QStringLiteral("RocketMQ Remoting");
            entry.docsUrl = QUrl(QStringLiteral("https://rocketmq.apache.org/docs/cli-admin-tool/"));
            break;
        case DatabaseKind::Kafka:
            entry.docsUrl = QUrl(QStringLiteral("https://kafka.apache.org/"));
            break;
        case DatabaseKind::Ignite3:
            entry.docsUrl = QUrl(QStringLiteral("https://ignite.apache.org/docs/ignite3/latest/"));
            if (info.tier == quesail::DriverTier::ManagedJdbc && quesail::jdbcBridgeSupported()) {
                entry.transport = QStringLiteral("JDBC Thin");
                entry.package = DriverPackage::Ignite3;
                entry.localJar = quesail::managedJdbcJar(DatabaseKind::Ignite3);
                entry.installed = !entry.localJar.isEmpty();
                entry.state = (info.ready && entry.installed) ? State::Available : State::Setup;
            }
            break;
        case DatabaseKind::IoTDb:
            entry.docsUrl = QUrl(QStringLiteral("https://iotdb.apache.org/UserGuide/latest/API/Programming-JDBC.html"));
            if (info.tier == quesail::DriverTier::ManagedJdbc && quesail::jdbcBridgeSupported()) {
                entry.transport = QStringLiteral("JDBC");
                entry.package = DriverPackage::IoTDb;
                entry.localJar = quesail::managedJdbcJar(DatabaseKind::IoTDb);
                entry.installed = !entry.localJar.isEmpty();
                entry.state = (info.ready && entry.installed) ? State::Available : State::Setup;
            }
            break;
        case DatabaseKind::OceanBaseOracle:
            entry.docsUrl = QUrl(QStringLiteral("https://www.oceanbase.com/docs"));
            if (info.tier == quesail::DriverTier::ManagedJdbc && quesail::jdbcBridgeSupported()) {
                entry.transport = QStringLiteral("JDBC");
                entry.package = DriverPackage::OceanBaseOracle;
                entry.localJar = quesail::managedJdbcJar(DatabaseKind::OceanBaseOracle);
                entry.installed = !entry.localJar.isEmpty();
                entry.state = (info.ready && entry.installed) ? State::Available : State::Setup;
            }
            break;
        case DatabaseKind::Firebird:
            entry.docsUrl = QUrl(QStringLiteral("https://firebirdsql.github.io/jaybird-manual/jaybird_manual.html"));
            if (info.tier == quesail::DriverTier::ManagedJdbc && quesail::jdbcBridgeSupported()) {
                entry.transport = QStringLiteral("JDBC");
                entry.package = DriverPackage::Firebird;
                entry.localJar = quesail::managedJdbcJar(DatabaseKind::Firebird);
                entry.installed = !entry.localJar.isEmpty();
                entry.state = (info.ready && entry.installed) ? State::Available : State::Setup;
            }
            break;
        case DatabaseKind::Tdengine:
            entry.transport = QStringLiteral("REST / WS");
            entry.docsUrl = QUrl(QStringLiteral("https://docs.tdengine.com/"));
            entry.state = State::Available;
            break;
        case DatabaseKind::ClickHouse:
            if (info.tier == quesail::DriverTier::BuiltinProtocol)
                entry.transport = QStringLiteral("HTTP(S)");
            entry.docsUrl = QUrl(QStringLiteral("https://clickhouse.com/docs/interfaces/http"));
            entry.state = State::Available;
            break;
        case DatabaseKind::Nats:
            entry.transport = QStringLiteral("TCP / JetStream");
            entry.docsUrl = QUrl(QStringLiteral("https://docs.nats.io/nats-concepts/jetstream"));
            entry.state = State::Available;
            break;
        case DatabaseKind::CnosDb:
            entry.transport = QStringLiteral("HTTP(S)");
            entry.docsUrl = QUrl(QStringLiteral("https://docs.cnosdb.com/en/docs/reference/rest_api/"));
            break;
        case DatabaseKind::Databend:
            entry.transport = QStringLiteral("HTTP(S)");
            entry.docsUrl = QUrl(QStringLiteral("https://docs.databend.com/developer/apis/http"));
            break;
        case DatabaseKind::Trino:
            entry.docsUrl = QUrl(QStringLiteral("https://trino.io/docs/current/client/jdbc.html"));
            break;
        case DatabaseKind::PrestoSql:
            entry.docsUrl = QUrl(QStringLiteral("https://trino.io/blog/2021/01/04/migrating-from-prestosql-to-trino"));
            break;
        case DatabaseKind::Etcd:
        case DatabaseKind::EtcdV2:
            entry.transport = QStringLiteral("HTTP(S)");
            entry.docsUrl = QUrl(info.id == DatabaseKind::Etcd
                                     ? QStringLiteral("https://etcd.io/docs/v3.6/dev-guide/api_grpc_gateway/")
                                     : QStringLiteral("https://etcd.io/docs/v2.3/api/"));
            break;
        case DatabaseKind::RabbitMq:
            entry.transport = QStringLiteral("HTTP(S)");
            entry.docsUrl = QUrl(QStringLiteral("https://www.rabbitmq.com/docs/http-api-reference"));
            break;
        case DatabaseKind::Oracle:
            if (quesail::jdbcBridgeSupported()) {
                entry.transport = QStringLiteral("JDBC Thin / OCI");
                entry.package = DriverPackage::Oracle;
                entry.localJar = quesail::managedJdbcJar(DatabaseKind::Oracle);
                entry.installed = !entry.localJar.isEmpty();
                entry.docsUrl = QUrl(QStringLiteral("https://www.oracle.com/database/technologies/appdev/jdbc-downloads.html"));
                entry.state = (info.ready && entry.installed) ? State::Available : State::Setup;
            } else {
                entry.transport = QStringLiteral("OCI");
                entry.downloadPageUrl = QUrl(QStringLiteral("https://www.oracle.com/database/technologies/instant-client/downloads.html"));
                if (info.ready)
                    entry.state = State::Setup;
            }
            break;
        case DatabaseKind::SQLServer:
            if (quesail::jdbcBridgeSupported()) {
                entry.transport = QStringLiteral("JDBC Thin / ODBC");
                entry.package = DriverPackage::SqlServer;
                entry.localJar = quesail::managedJdbcJar(DatabaseKind::SQLServer);
                entry.installed = !entry.localJar.isEmpty();
                entry.docsUrl = QUrl(QStringLiteral("https://learn.microsoft.com/sql/connect/jdbc/download-microsoft-jdbc-driver-for-sql-server"));
                entry.state = info.ready && (entry.installed || info.status.contains(QStringLiteral("ODBC Driver"), Qt::CaseInsensitive))
                                  ? State::Available
                                  : State::Setup;
            } else {
                entry.transport = QStringLiteral("ODBC");
                entry.downloadPageUrl = QUrl(QStringLiteral("https://learn.microsoft.com/sql/connect/odbc/download-odbc-driver-for-sql-server"));
                if (!info.ready && info.status.startsWith(QStringLiteral("未安装")))
                    entry.state = State::Setup;
            }
            break;
        case DatabaseKind::Rqlite:
        case DatabaseKind::Qdrant:
        case DatabaseKind::Weaviate:
        case DatabaseKind::ChromaDb:
        case DatabaseKind::CouchDb:
        case DatabaseKind::Meilisearch:
            entry.transport = QStringLiteral("HTTP(S)");
            entry.docsUrl = QUrl(QString::fromLatin1(quesail::httpServiceInfo(info.id)->documentation));
            break;
        case DatabaseKind::NebulaGraph:
            entry.docsUrl = QUrl(QStringLiteral("https://docs.nebula-graph.io/3.8.0/"));
            break;
        case DatabaseKind::BigQuery:
            entry.transport = QStringLiteral("HTTP(S)");
            entry.docsUrl = QUrl(QStringLiteral("https://cloud.google.com/bigquery/docs/reference/rest/v2/jobs"));
            break;
        case DatabaseKind::Spanner:
        case DatabaseKind::SpannerPostgres:
            entry.docsUrl = QUrl(QStringLiteral("https://docs.cloud.google.com/spanner/docs/use-oss-jdbc"));
            break;
        case DatabaseKind::Iris:
            entry.docsUrl = QUrl(QStringLiteral("https://docs.intersystems.com/components/csp/docbook/DocBook.UI.Page.cls?KEY=GDRIVE_iris"));
            break;
        case DatabaseKind::Cache:
            entry.downloadPageUrl = QUrl(QStringLiteral("https://docs.intersystems.com/latest/csp/docbook/DocBook.UI.Page.cls?KEY=BGJD_connecting"));
            if (info.ready && !entry.installed)
                entry.info.status = QStringLiteral("请导入与服务版本匹配的 cachejdbc.jar，或在连接高级设置中选择");
            break;
        case DatabaseKind::UxDb:
            entry.downloadPageUrl = QUrl(QStringLiteral("https://license.uxsino.com/download"));
            break;
        case DatabaseKind::GBase8a:
            entry.downloadPageUrl = QUrl(QStringLiteral("https://www.gbase.cn/download/gbase-8a"));
            break;
        case DatabaseKind::Oscar:
            entry.downloadPageUrl = QUrl(QStringLiteral("https://www.shentongdata.com/"));
            break;
        case DatabaseKind::SunDb:
            entry.downloadPageUrl = QUrl(QStringLiteral("https://www.csii.com.cn/"));
            break;
        case DatabaseKind::Inceptor:
        case DatabaseKind::ArgoDb:
            entry.downloadPageUrl = QUrl(QStringLiteral("https://www.transwarp.cn/"));
            break;
        case DatabaseKind::Impala:
            entry.docsUrl = QUrl(QStringLiteral("https://www.cloudera.com/downloads/connectors/impala/jdbc.html"));
            break;
        case DatabaseKind::Kylin:
            entry.docsUrl = QUrl(QStringLiteral("https://kylin.apache.org/download/"));
            break;
        case DatabaseKind::Valkey: case DatabaseKind::AliyunTair: case DatabaseKind::Dragonfly: case DatabaseKind::Garnet: case DatabaseKind::FalkorDb: case DatabaseKind::Kvrocks:
        case DatabaseKind::Redis:
            if (quesail::managedRedisSupported()) {
                entry.package = DriverPackage::Redis;
                const auto dir = quesail::driverPackageDirectory(DriverPackage::Redis);
                entry.installed = !dir.isEmpty() &&
                                  QFileInfo(QDir(dir).filePath(quesail::redisPackageLibraryName())).isFile();
                if (!info.ready)
                    entry.state = State::Setup;
            }
            break;
        case DatabaseKind::PostgreSQL:
            entry.docsUrl = QUrl(QStringLiteral("https://jdbc.postgresql.org/documentation/"));
            [[fallthrough]];
        case DatabaseKind::PolarDbPostgres:
        case DatabaseKind::CockroachDb:
        case DatabaseKind::YugabyteDb:
        case DatabaseKind::TimescaleDb:
        case DatabaseKind::IvorySql:
        case DatabaseKind::MogDb:
            if (info.tier == quesail::DriverTier::ManagedJdbc &&
                managedPkg == DriverPackage::PostgreSql &&
                quesail::jdbcBridgeSupported()) {
                entry.transport = QStringLiteral("JDBC");
                entry.package = DriverPackage::PostgreSql;
                entry.localJar = quesail::managedJdbcJar(info.id);
                entry.installed = !entry.localJar.isEmpty();
                entry.state = (info.ready && entry.installed) ? State::Available : State::Setup;
            }
            break;
        default:
            break;
        }
        if (entry.package) {
            const auto spec = quesail::driverDownload(*entry.package);
            entry.artifact = spec.asset;
            const bool isJdbc = quesail::isJdbcPackage(*entry.package);
            if (spec.asset.isEmpty())
                entry.package.reset();
            if (supportsManagedJdbc(entry.info.id) && isJdbc)
                entry.version = spec.url.path().section(QLatin1Char('/'), -2, -2);
        }
        entries.push_back(std::move(entry));
    }
    std::stable_sort(entries.begin(), entries.end(), [](const auto &left, const auto &right) {
        return left.info.name.compare(right.info.name, Qt::CaseInsensitive) < 0;
    });
    return entries;
}

QString DriverManagerPane::assetPath() const {
    return stage_->filePath(
        download_.asset.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive)
            ? QStringLiteral("download.zip")
            : QStringLiteral("download.tar.gz"));
}

void DriverManagerPane::updateChecksumReadout(const QString &text, const QString &stateToken) {
    if (!checksumReadout_)
        return;
    checksumReadout_->setText(text);
    checksumReadout_->setVisible(!text.isEmpty());
    if (!stateToken.isEmpty())
        checksumReadout_->setProperty("checksumState", stateToken);
    else
        checksumReadout_->setProperty("checksumState", QVariant());
    if (checksumReadout_->style()) {
        checksumReadout_->style()->unpolish(checksumReadout_);
        checksumReadout_->style()->polish(checksumReadout_);
    }
}

void DriverManagerPane::reset(const QString &message, bool completedSuccess) {
    const bool shouldAutoReturn = completedSuccess && autoReturnAfterInstall_ && resumeConnection_;
    autoReturnAfterInstall_ = false;
    stage_.reset();
    downloadFile_.reset();
    jdbcAfterJava_.reset();
    progress_->hide();
    if (cancelDownload_) {
        cancelDownload_->setEnabled(false);
        cancelDownload_->hide();
    }
    installing_ = false;
    returnToConnection_->setEnabled(true);
    if (mirrorSource_)
        mirrorSource_->setEnabled(true);
    status_->setText(message);
    if (!completedSuccess && checksumReadout_ &&
        checksumReadout_->text().contains(quesail::trText(QStringLiteral("等待获取官方校验摘要")))) {
        updateChecksumReadout(quesail::trText(QStringLiteral("SHA-256 校验：未能获取官方校验摘要")),
                              QStringLiteral("error"));
    }
    refreshCatalog();
    if (navigation_->currentRow() == int(Page::Storage))
        scanStorage();
    if (shouldAutoReturn) {
        QTimer::singleShot(0, this, [this] { returnToConnection(); });
    }
}

void DriverManagerPane::cancelActiveInstall() {
    if (!installing_)
        return;
    ++installGeneration_;
    if (installCancelled_)
        installCancelled_->store(true);
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
        reply_->deleteLater();
        reply_ = nullptr;
    }
    if (extract_) {
        extract_->disconnect(this);
        if (extract_->state() != QProcess::NotRunning) {
            extract_->kill();
            extract_->waitForFinished(500);
        }
    }
    if (downloadFile_) {
        downloadFile_->cancelWriting();
        downloadFile_.reset();
    }
    updateChecksumReadout(quesail::trText(QStringLiteral("SHA-256 校验：已取消当前任务")), QStringLiteral("muted"));
    reset(quesail::trText(QStringLiteral("已取消组件下载与安装。")));
}

QNetworkReply *DriverManagerPane::request(const QUrl &url) {
    reply_ = quesail::ui::createDriverNetworkReply(network_, url, 30000);
    return reply_;
}

void DriverManagerPane::readRelease() {
    const quint64 gen = installGeneration_;
    const auto mirror = quesail::ui::loadDriverMirrorSettings();
    quesail::ui::resolveDriverReleaseAsset(
        this,
        [this](const QUrl &url) { reply_ = quesail::ui::createDriverNetworkReply(network_, url, 10000); return reply_; },
        [this, gen] { return gen != installGeneration_; },
        [this] { reply_ = nullptr; },
        package_,
        download_,
        mirror,
        [this](quesail::DriverDownload asset) {
            download_ = std::move(asset);
            startDownload();
        },
        [this](const QString &errorMessage) {
            updateChecksumReadout(quesail::trText(QStringLiteral("SHA-256 校验：未能获取官方校验摘要")),
                                  QStringLiteral("error"));
            reset(errorMessage);
        },
        [this](const QString &msg) { status_->setText(msg); });
}

void DriverManagerPane::startDownload() {
    const auto target = quesail::driverPackageDirectory(package_);
    if (target.isEmpty()) {
        reset(quesail::trText(QStringLiteral("无法定位组件目录")));
        return;
    }
    if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
        reset(quesail::trText(QStringLiteral("无法创建组件目录")));
        return;
    }
    if (download_.archive) {
        stage_ = std::make_unique<QTemporaryDir>(QFileInfo(target).absolutePath() + QStringLiteral("/.install-XXXXXX"));
        if (!stage_->isValid()) {
            reset(quesail::trText(QStringLiteral("无法创建临时组件目录")));
            return;
        }
    } else if (!QDir().mkpath(target)) {
        reset(quesail::trText(QStringLiteral("无法创建 JDBC 驱动目录")));
        return;
    }

    const QString file = download_.archive ? assetPath() : QDir(target).filePath(download_.asset);
    downloadFile_ = std::make_unique<QSaveFile>(file);
    if (!downloadFile_->open(QIODevice::WriteOnly)) {
        reset(quesail::trText(QStringLiteral("无法写入组件文件")));
        return;
    }

    downloaded_ = 0;
    const QString expectedHex = QString::fromLatin1(download_.sha256.toHex()).toLower();
    if (!expectedHex.isEmpty()) {
        updateChecksumReadout(
            quesail::trText(QStringLiteral("SHA-256 预期摘要：%1")).arg(expectedHex),
            QStringLiteral("muted"));
    }
    status_->setText(quesail::trText(QStringLiteral("正在从 %1 下载 %2"))
                         .arg(download_.url.host(), download_.asset));
    progress_->setRange(0, 100);
    progress_->setValue(0);

    const quint64 gen = installGeneration_;
    auto *reply = request(download_.url);
    const auto consume = [this, reply, gen] {
        if (gen != installGeneration_)
            return;
        const auto bytes = reply->readAll();
        downloaded_ += bytes.size();
        if (downloaded_ > download_.maxBytes ||
            !downloadFile_ ||
            downloadFile_->write(bytes) != bytes.size()) {
            reply->abort();
            return;
        }
    };
    connect(reply, &QIODevice::readyRead, this, consume);
    connect(reply, &QNetworkReply::downloadProgress, this, [this, gen](qint64 received, qint64 total) {
        if (gen != installGeneration_)
            return;
        const QLocale loc;
        if (total > 0 && total <= download_.maxBytes) {
            progress_->setRange(0, 100);
            progress_->setValue(int(received * 100 / total));
            status_->setText(quesail::trText(QStringLiteral("正在下载 %1（%2 / %3）"))
                                 .arg(download_.asset,
                                      loc.formattedDataSize(received),
                                      loc.formattedDataSize(total)));
        } else if (received > 0) {
            progress_->setRange(0, 0);
            status_->setText(quesail::trText(QStringLiteral("正在下载 %1（已接收 %2）"))
                                 .arg(download_.asset, loc.formattedDataSize(received)));
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, consume, file, gen] {
        if (gen != installGeneration_) {
            reply->deleteLater();
            return;
        }
        // A network error or an abort may complete synchronously during a read.
        if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() > 0)
            consume();
        reply_ = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError || downloaded_ > download_.maxBytes) {
            if (downloadFile_) {
                downloadFile_->cancelWriting();
                downloadFile_.reset();
            }
            updateChecksumReadout(quesail::trText(QStringLiteral("SHA-256 校验：下载中断，未能完成校验")),
                                  QStringLiteral("error"));
            reset(quesail::trText(QStringLiteral("组件下载未完成：%1")).arg(reply->errorString()));
            return;
        }
        if (!downloadFile_ || !downloadFile_->commit()) {
            updateChecksumReadout(quesail::trText(QStringLiteral("SHA-256 校验：保存下载文件失败")),
                                  QStringLiteral("error"));
            reset(quesail::trText(QStringLiteral("无法保存已下载的组件文件")));
            return;
        }
        downloadFile_.reset();
        verifyStagedDownloadInBackground(file, download_.sha256, download_.archive);
    });
}

void DriverManagerPane::verifyStagedDownloadInBackground(const QString &stagedFilePath,
                                                         const QByteArray &expectedSha256,
                                                         bool isArchive) {
    progress_->setRange(0, 0);
    status_->setText(quesail::trText(QStringLiteral("下载完成，正在后台校验 SHA-256 摘要…")));
    updateChecksumReadout(quesail::trText(QStringLiteral("SHA-256 校验：正在计算摘要…")),
                          QStringLiteral("muted"));

    const QPointer<DriverManagerPane> guard(this);
    const quint64 gen = installGeneration_;
    const auto cancelFlag = installCancelled_;
    const DriverPackage activePackage = package_;
    const QString expectedHex = QString::fromLatin1(expectedSha256.toHex()).toLower();

    quesail::ui::startGuardedRunnable(
        workerPool_.get(),
        "driver-sha256",
        [guard, gen, cancelFlag, stagedFilePath, expectedHex, isArchive, activePackage]() {
            bool readOk = false;
            const QString actualHex = computeFileSha256Hex(stagedFilePath, cancelFlag, &readOk);
            if (cancelFlag && cancelFlag->load())
                return;

            bool zipMagicOk = true;
            if (readOk && !isArchive) {
                QFile jarFile(stagedFilePath);
                zipMagicOk = jarFile.open(QIODevice::ReadOnly) && jarFile.read(2) == QByteArrayLiteral("PK");
            }

            const bool matched = readOk && !expectedHex.isEmpty() && actualHex == expectedHex && zipMagicOk;
            quesail::ui::postToGui(guard, [guard, gen, cancelFlag, stagedFilePath, expectedHex, actualHex,
                                           readOk, zipMagicOk, matched, isArchive, activePackage]() {
                if (!guard || (cancelFlag && cancelFlag->load()) || guard->installGeneration_ != gen)
                    return;

                if (!readOk) {
                    guard->updateChecksumReadout(
                        quesail::trText(QStringLiteral("SHA-256 校验失败：无法读取暂存文件")),
                        QStringLiteral("error"));
                    guard->reset(quesail::trText(QStringLiteral("无法读取已下载的组件文件以校验完整性。")));
                    return;
                }
                if (!zipMagicOk) {
                    guard->updateChecksumReadout(
                        quesail::trText(QStringLiteral("SHA-256 校验失败：下载文件不是有效的 JAR 包")),
                        QStringLiteral("error"));
                    QFile::remove(stagedFilePath);
                    guard->reset(quesail::trText(QStringLiteral("下载的驱动文件不是有效的 JAR 压缩包，已自动清理。")));
                    return;
                }
                if (!matched) {
                    guard->updateChecksumReadout(
                        quesail::trText(QStringLiteral("SHA-256 校验失败：期望 %1，实际 %2"))
                            .arg(expectedHex, actualHex),
                        QStringLiteral("error"));
                    QFile::remove(stagedFilePath);
                    guard->reset(quesail::trText(QStringLiteral("组件 SHA-256 摘要校验失败，文件已丢弃。")));
                    return;
                }

                guard->updateChecksumReadout(
                    quesail::trText(QStringLiteral("SHA-256 校验通过：%1")).arg(actualHex),
                    QStringLiteral("ok"));

                if (isArchive) {
                    guard->unpack();
                    return;
                }

                const QString nativePath = QDir::toNativeSeparators(stagedFilePath);
                if (guard->runtimePathReadout_) {
                    guard->runtimePathReadout_->setText(
                        quesail::trText(QStringLiteral("已激活驱动路径：%1")).arg(nativePath));
                    guard->runtimePathReadout_->show();
                }
                if (guard->runtimeActivatedHook_) {
                    guard->runtimeActivatedHook_(quesail::ui::DriverActivationOutcome{
                        true,
                        activePackage,
                        stagedFilePath,
                        actualHex,
                        quesail::trText(QStringLiteral("JDBC 驱动已完成 SHA-256 校验并激活。")),
                    });
                }
                guard->reset(quesail::trText(QStringLiteral("JDBC 驱动已通过 SHA-256 校验并安装，可返回连接窗口测试。")),
                             true);
            });
        });
}

void DriverManagerPane::unpack() {
    if (!stage_) {
        reset(quesail::trText(QStringLiteral("临时解压目录不可用")));
        return;
    }
    const QString payload = stage_->filePath(QStringLiteral("payload"));
    if (!QDir().mkdir(payload)) {
        reset(quesail::trText(QStringLiteral("无法创建组件解压目录")));
        return;
    }
#ifdef Q_OS_WIN
    const QString system32 = qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32");
    const QString tar = QStandardPaths::findExecutable(QStringLiteral("tar.exe"), {system32});
    const bool isZip = download_.asset.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive);
    if (isZip) {
        if (!tar.isEmpty()) {
            status_->setText(quesail::trText(QStringLiteral("SHA-256 校验通过，正在解压组件…")));
            progress_->setRange(0, 0);
            if (extract_) {
                extract_->setProcessEnvironment(QProcessEnvironment::systemEnvironment());
                extract_->start(tar, {QStringLiteral("-xf"), assetPath(), QStringLiteral("-C"), payload});
            }
            return;
        }
        auto ps = QStandardPaths::findExecutable(QStringLiteral("powershell.exe"),
                                                 {system32 + QStringLiteral("/WindowsPowerShell/v1.0")});
        if (ps.isEmpty())
            ps = QStandardPaths::findExecutable(QStringLiteral("powershell.exe"));
        if (ps.isEmpty()) {
            reset(quesail::trText(QStringLiteral("系统缺少 tar 或 PowerShell，无法解压组件")));
            return;
        }
        status_->setText(quesail::trText(QStringLiteral("SHA-256 校验通过，正在解压组件…")));
        progress_->setRange(0, 0);
        if (extract_) {
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("QUESAIL_ZIP"), QDir::toNativeSeparators(assetPath()));
            env.insert(QStringLiteral("QUESAIL_DEST"), QDir::toNativeSeparators(payload));
            extract_->setProcessEnvironment(env);
            extract_->start(ps, {
                QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                QStringLiteral("-Command"),
                QStringLiteral(
                    "$z=$env:QUESAIL_ZIP; $d=$env:QUESAIL_DEST; "
                    "if (Get-Command Expand-Archive -ErrorAction SilentlyContinue) { "
                    "Expand-Archive -LiteralPath $z -DestinationPath $d -Force "
                    "} else { "
                    "try { Add-Type -AssemblyName System.IO.Compression.FileSystem -ErrorAction Stop; "
                    "[System.IO.Compression.ZipFile]::ExtractToDirectory($z, $d) } "
                    "catch { $s=New-Object -ComObject Shell.Application; "
                    "$s.NameSpace($d).CopyHere($s.NameSpace($z).Items(), 16) } }")
            });
        }
        return;
    }
#else
    const QString tar = QStandardPaths::findExecutable(QStringLiteral("tar"),
                                                       {QStringLiteral("/usr/bin"), QStringLiteral("/bin")});
#endif
    if (tar.isEmpty()) {
        reset(quesail::trText(QStringLiteral("系统缺少 tar，无法解压组件")));
        return;
    }
    status_->setText(quesail::trText(QStringLiteral("SHA-256 校验通过，正在解压组件…")));
    progress_->setRange(0, 0);
    if (extract_) {
        extract_->setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        extract_->start(tar, {QStringLiteral("-xzf"), assetPath(), QStringLiteral("--no-same-owner"),
                              QStringLiteral("-C"), payload});
    }
}

void DriverManagerPane::activateExtractedArchiveInBackground() {
    if (!stage_) return;
    const QString payloadPath = stage_->filePath(QStringLiteral("payload"));
    const QString targetPath = quesail::driverPackageDirectory(package_);
    const bool isJava = (package_ == DriverPackage::Java), isWorker = quesail::isWorkerPackage(package_);
    const QString installedRelPath = isJava ? QDir(targetPath).relativeFilePath(quesail::javaPackageExecutable())
        : (isWorker ? quesail::workerExecutableName(package_) : quesail::redisPackageLibraryName());
    const DriverPackage activePackage = package_;
    const QString shaHex = QString::fromLatin1(download_.sha256.toHex()).toLower();
    const int disconnected = (isWorker && preparePackageReplaceHook_) ? preparePackageReplaceHook_(activePackage) : 0;
    status_->setText(disconnected > 0
        ? quesail::trText(QStringLiteral("已自动断开 %1 个使用该组件的活动连接，正在替换组件…")).arg(disconnected)
        : quesail::trText(QStringLiteral("正在后台验证并激活运行时路径…")));
    const QPointer<DriverManagerPane> guard(this);
    const quint64 gen = installGeneration_;
    const auto cancelFlag = installCancelled_;
    quesail::ui::startGuardedRunnable(workerPool_.get(), "driver-activate",
        [guard, gen, cancelFlag, payloadPath, targetPath, installedRelPath, activePackage, shaHex, isJava]() {
            const auto outcome = quesail::ui::activateExtractedComponentDir(
                activePackage, payloadPath, targetPath, installedRelPath, shaHex, gen, cancelFlag);
            quesail::ui::postToGui(guard, [guard, gen, cancelFlag, outcome, isJava]() {
                if (!guard || (cancelFlag && cancelFlag->load()) || guard->installGeneration_ != gen) return;
                if (!outcome.ok) { guard->reset(outcome.message); return; }
                if (isJava) {
                    const auto currentPref = quesail::javaRuntimePreference();
                    if (!currentPref || currentPref->source == JavaRuntimeSource::Managed)
                        quesail::saveJavaRuntimePreference(JavaRuntimePreference{JavaRuntimeSource::Managed, {}});
                }
                if (guard->runtimePathReadout_ && !outcome.activatedPath.isEmpty()) {
                    guard->runtimePathReadout_->setText(quesail::trText(QStringLiteral("已激活路径：%1"))
                        .arg(QDir::toNativeSeparators(outcome.activatedPath)));
                    guard->runtimePathReadout_->show();
                }
                if (guard->runtimeActivatedHook_) guard->runtimeActivatedHook_(outcome);
                const auto next = guard->jdbcAfterJava_;
                const bool keepAutoReturn = isJava && next && guard->autoReturnAfterInstall_;
                guard->reset(outcome.message, !(isJava && next));
                if (isJava && next) { guard->autoReturnAfterInstall_ = keepAutoReturn; guard->install(*next); }
            });
        });
}

void DriverManagerPane::installLocalComponentArchive(DriverPackage package, const QString &sourcePath) {
    if (installing_ || !quesail::isWorkerPackage(package)) return;
    if (!quesail::ui::isSupportedLocalWorkerArchive(sourcePath)) { status_->setText(quesail::trText(QStringLiteral("请选择有效的独立组件压缩包（.tar.gz / .tgz / .zip，不超过 512 MiB）。"))); return; }
    const auto target = quesail::driverPackageDirectory(package);
    if (target.isEmpty() || !QDir().mkpath(QFileInfo(target).absolutePath())) { status_->setText(quesail::trText(QStringLiteral("无法创建组件目录"))); return; }
    auto tempStage = std::make_unique<QTemporaryDir>(QFileInfo(target).absolutePath() + QStringLiteral("/.import-XXXXXX"));
    if (!tempStage->isValid()) { status_->setText(quesail::trText(QStringLiteral("无法创建临时组件目录"))); return; }
    const QFileInfo src(sourcePath);
    package_ = package; download_ = DriverDownload{src.fileName(), {}, {}, src.size(), true};
    stage_ = std::move(tempStage); ++installGeneration_; installCancelled_ = std::make_shared<std::atomic_bool>(false); installing_ = true;
    returnToConnection_->setEnabled(false); if (mirrorSource_) mirrorSource_->setEnabled(false);
    if (cancelDownload_) { cancelDownload_->show(); cancelDownload_->setEnabled(true); }
    updateDetails(); progress_->setRange(0, 0); progress_->show();
    status_->setText(quesail::trText(QStringLiteral("正在导入并校验本地组件包…")));
    const QString stagedPath = assetPath(); const QPointer<DriverManagerPane> guard(this);
    const quint64 gen = installGeneration_; const auto cancelFlag = installCancelled_;
    quesail::ui::startGuardedRunnable(workerPool_.get(), "driver-local-import", [guard, gen, cancelFlag, srcPath = src.absoluteFilePath(), stagedPath]() {
        QString shaHex; const bool ok = quesail::ui::validateAndStageLocalArchive(srcPath, stagedPath, cancelFlag, &shaHex);
        quesail::ui::postToGui(guard, [guard, gen, cancelFlag, ok, shaHex]() {
            if (!guard || (cancelFlag && cancelFlag->load()) || guard->installGeneration_ != gen) return;
            if (!ok) { guard->reset(quesail::trText(QStringLiteral("读取本地组件包失败。"))); return; }
            guard->download_.sha256 = QByteArray::fromHex(shaHex.toLatin1());
            guard->updateChecksumReadout(quesail::trText(QStringLiteral("本地包 SHA-256：%1")).arg(shaHex), QStringLiteral("ok"));
            guard->unpack();
        });
    });
}

void DriverManagerPane::install(DriverPackage package) {
    if (installing_)
        return;
    const bool jdbcPackage = quesail::isJdbcPackage(package);
    const auto java = quesail::javaRuntimePreference().value_or(JavaRuntimePreference{});
    if (jdbcPackage && java.source == JavaRuntimeSource::Managed &&
        std::none_of(entries_.cbegin(), entries_.cend(), [](const auto &entry) {
            return supportsManagedJdbc(entry.info.id) && entry.info.ready;
        }) && !quesail::driverDownload(DriverPackage::Java).asset.isEmpty()) {
        jdbcAfterJava_ = package;
        package = DriverPackage::Java;
    }
    package_ = package;
    download_ = quesail::driverDownload(package);
    if (download_.asset.isEmpty())
        return;

    ++installGeneration_;
    installCancelled_ = std::make_shared<std::atomic_bool>(false);
    installing_ = true;
    returnToConnection_->setEnabled(false);
    if (mirrorSource_)
        mirrorSource_->setEnabled(false);
    if (cancelDownload_) {
        cancelDownload_->show();
        cancelDownload_->setEnabled(true);
    }
    updateDetails();
    updateJava();
    updateChecksumReadout(quesail::trText(QStringLiteral("SHA-256 校验：等待获取官方校验摘要…")),
                          QStringLiteral("muted"));
    status_->setText(quesail::trText(QStringLiteral("正在读取组件信息…")));
    progress_->setRange(0, 0);
    progress_->show();
    if (download_.archive)
        readRelease();
    else
        startDownload();
}

DriverManagerPane::Page DriverManagerPane::page() const {
    return static_cast<Page>(navigation_->currentRow());
}

DatabaseKind DriverManagerPane::currentKind() const {
    const auto cell = model_->index(grid_->currentIndex().row(), 0);
    return cell.isValid() ? static_cast<DatabaseKind>(cell.data(Qt::UserRole).toInt())
                          : DatabaseKind::Unknown;
}

const DriverManagerPane::DriverEntry *DriverManagerPane::currentEntry() const {
    const auto kind = currentKind();
    const auto found = std::find_if(entries_.cbegin(), entries_.cend(),
                                    [kind](const auto &entry) { return entry.info.id == kind; });
    return found == entries_.cend() ? nullptr : &*found;
}

void DriverManagerPane::updateDetails() {
    const auto *entry = currentEntry();
    details_->setVisible(entry != nullptr);
    if (!entry)
        return;
    detailName_->setText(quesail::trText(entry->info.name));
    auto description = quesail::trText(entry->info.provider) + QLatin1Char('\n') +
                       quesail::trText(entry->info.status);
    if (!entry->artifact.isEmpty()) {
        description += QLatin1Char('\n') + entry->artifact;
        if (!entry->localJar.isEmpty()) {
            description += QStringLiteral("  ·  ") +
                           QLocale().formattedDataSize(QFileInfo(entry->localJar).size());
        }
    }
    detailText_->setText(description);
    detailText_->setToolTip(entry->localJar);
    const bool needsUpdate = entry->package && (entry->updateAvailable || entry->outdatedProtocol);
    const bool installable = entry->package && (!entry->installed || needsUpdate);
    const bool hasDownloadPage = !entry->downloadPageUrl.isEmpty();
    const bool hasDocs = !entry->docsUrl.isEmpty();
    action_->setVisible(installable || hasDownloadPage || hasDocs);
    if (needsUpdate)
        action_->setText(quesail::trText(QStringLiteral("更新组件")));
    else if (installable)
        action_->setText(quesail::trText(QStringLiteral("下载安装")));
    else if (hasDownloadPage)
        action_->setText(quesail::trText(QStringLiteral("打开厂商下载页")));
    else if (hasDocs)
        action_->setText(quesail::trText(QStringLiteral("查看官方文档")));
    action_->setEnabled(!installing_);
    const bool canImportJar = entry->importableVendorJar && quesail::jdbcBridgeSupported();
    const bool canImportWorker = entry->importableWorkerArchive;
    importJar_->setVisible(canImportJar || canImportWorker);
    importJar_->setEnabled(!installing_);
    if (canImportWorker)
        importJar_->setText(entry->installed ? quesail::trText(QStringLiteral("离线更新组件"))
                                             : quesail::trText(QStringLiteral("导入组件包")));
    else
        importJar_->setText(entry->installed ? quesail::trText(QStringLiteral("更新导入 JAR"))
                                             : quesail::trText(QStringLiteral("导入驱动 JAR")));
    const bool canChoose = resumeConnection_ && selected_ == entry->info.id && supportsManagedJdbc(selected_) &&
                           quesail::jdbcBridgeSupported();
    localJar_->setVisible(canChoose);
    localJar_->setEnabled(!installing_);
}

void DriverManagerPane::filterCatalog(DatabaseKind preferred) {
    const auto query = search_->text().trimmed();
    const auto family = static_cast<Family>(family_->currentData().toInt());
    const auto filter = static_cast<State>(filter_->currentData().toInt());
    const bool jdbcOnly = page() == Page::Jdbc;
    model_->removeRows(0, model_->rowCount());
    int selectedRow = -1;
    for (const auto &entry : entries_) {
        if (jdbcOnly && !supportsManagedJdbc(entry.info.id))
            continue;
        if (!jdbcOnly && family != Family::All && driverFamily(entry.info.id) != family)
            continue;
        if (filter != State::All && entry.state != filter)
            continue;
        const auto translatedProvider = quesail::trText(entry.info.provider);
        const auto translatedStatus = quesail::trText(entry.info.status);
        const QStringList terms{entry.info.name, quesail::trText(entry.info.name),
                                quesail::databaseKindKey(entry.info.id),
                                entry.transport, quesail::trText(entry.transport),
                                entry.info.provider, translatedProvider, entry.version,
                                entry.artifact, entry.localJar};
        if (!terms.join(QLatin1Char(' ')).contains(query, Qt::CaseInsensitive))
            continue;
        if (entry.info.id == preferred)
            selectedRow = model_->rowCount();

        const QStringList values{quesail::trText(entry.info.name), quesail::trText(entry.transport),
                                 quesail::trText(stateLabel(entry.state)),
                                 entry.version.isEmpty() ? QStringLiteral("—") : entry.version};
        QList<QStandardItem *> cells;
        for (const auto &value : values) {
            auto *cell = new QStandardItem(value);
            cell->setToolTip(translatedProvider + QLatin1Char('\n') + translatedStatus);
            cells.append(cell);
        }
        cells.front()->setIcon(databaseIcon(entry.info.id));
        cells.front()->setData(static_cast<int>(entry.info.id), Qt::UserRole);
        const auto &themeColors = quesail::activeThemeSpec().colors;
        if (entry.state == State::Available)
            cells[2]->setForeground(QColor(themeColors.success));
        if (entry.state == State::Setup)
            cells[2]->setForeground(QColor(themeColors.warning));
        model_->appendRow(cells);
    }
    const int visible = model_->rowCount();
    matchCount_->setText(quesail::trText(QStringLiteral("%1 项驱动")).arg(visible));
    results_->setCurrentIndex(visible == 0 ? 1 : 0);
    if (visible)
        grid_->setCurrentIndex(model_->index(selectedRow == -1 ? 0 : selectedRow, 0));
    updateDetails();
}

JavaRuntimePreference DriverManagerPane::pendingJava() const {
    return {static_cast<JavaRuntimeSource>(javaSource_->currentData().toInt()),
            javaPath_->text().trimmed()};
}

void DriverManagerPane::updateUcrtDiagnostic() {
    if (!ucrtBanner_ || !ucrtStatusLabel_)
        return;
    const bool jdbc = quesail::jdbcBridgeSupported();
    const bool ucrtOk = quesail::windowsUcrtAvailable();
    const bool legacyWin = quesail::isLegacyWindowsBuild();
    const QString text = quesail::ui::formatWin7UcrtDiagnosticText(ucrtOk, legacyWin, jdbc);
    ucrtStatusLabel_->setText(text);
    ucrtBanner_->setVisible(!text.isEmpty());
    ucrtBanner_->setProperty("ucrtMissing", !ucrtOk);
    if (ucrtBanner_->style()) {
        ucrtBanner_->style()->unpolish(ucrtBanner_);
        ucrtBanner_->style()->polish(ucrtBanner_);
    }
}

void DriverManagerPane::updateJava() {
    const auto preference = pendingJava();
    const auto executable = quesail::javaRuntimeExecutable(preference);
    const bool managed = preference.source == JavaRuntimeSource::Managed;
    const bool jdbc = quesail::jdbcBridgeSupported();
    const bool downloadable = !quesail::driverDownload(DriverPackage::Java).asset.isEmpty();
    const int jreMajor = quesail::managedJavaMajorVersion();
    QString statusText;
    if (!jdbc) {
        statusText = quesail::trText(QStringLiteral("此构建未包含 JDBC 连接组件。"));
    } else if (managed) {
        statusText = executable.isEmpty()
            ? (downloadable ? quesail::trText(QStringLiteral("JRE %1 未安装。可点击右侧「安装」或首次安装托管 JDBC 驱动时自动下载。")).arg(jreMajor)
                            : quesail::trText(QStringLiteral("当前平台暂无托管 JRE，请选择系统 Java 或自定义路径。")))
            : quesail::trText(QStringLiteral("JRE %1 已安装并就绪（%2）"))
                  .arg(jreMajor)
                  .arg(QDir::toNativeSeparators(executable));
    } else if (!executable.isEmpty()) {
        statusText = QStringLiteral("Java %1  ·  %2")
                         .arg(quesail::javaRuntimeVersion(executable), executable);
    } else {
        statusText = preference.source == JavaRuntimeSource::System
            ? quesail::trText(QStringLiteral("未找到系统 Java 17 或更新版本。"))
            : quesail::trText(QStringLiteral("请选择 Java 17 或更新版本的可执行文件或安装目录。"));
    }
    if (jdbc && !quesail::windowsUcrtAvailable()) {
        statusText = quesail::trText(QStringLiteral(
            "%1\n提示：当前 Windows 7/8 系统缺少通用 C 运行库（UCRT / ucrtbase.dll）。"
            "Quesail 主程序可正常运行，但使用 Java 17 连接 JDBC 数据库前，"
            "请先安装微软补丁 KB2999226（Windows 7 需 SP1）或 Visual C++ 2015–2022 Redistributable。"))
                         .arg(statusText);
    }
    javaStatus_->setText(statusText);
    javaStatus_->setToolTip(executable);
    javaPathRow_->setVisible(preference.source == JavaRuntimeSource::Custom);
    javaSource_->setEnabled(jdbc && !installing_);
    javaPathRow_->setEnabled(jdbc && !installing_);
    javaSave_->setEnabled(jdbc && !installing_);
    javaLaunch_->setEnabled(jdbc && !installing_);
    const auto launch = quesail::javaLaunchSettings();
    const auto launchError = quesail::javaLaunchSettingsError(launch);
    javaLaunchStatus_->setText(launchError.isEmpty()
        ? quesail::trText(QStringLiteral("每个 Java 进程最大堆 %1 MiB，初始堆%2；%3 项额外参数，%4 项环境变量配置。"))
              .arg(launch.maximumHeapMiB)
              .arg(launch.initialHeapMiB ? quesail::trText(QStringLiteral(" %1 MiB")).arg(launch.initialHeapMiB)
                                         : quesail::trText(QStringLiteral("自动")))
              .arg(launch.vmOptions.size())
              .arg(launch.environment.size() + launch.removedEnvironment.size())
        : quesail::trText(QStringLiteral("启动配置需要修正：%1")).arg(launchError));
    javaInstall_->setVisible(jdbc && managed && executable.isEmpty() && downloadable);
    javaInstall_->setEnabled(!installing_);
    updateUcrtDiagnostic();
}

void DriverManagerPane::updateMirrorControls() {
    const auto settings = quesail::ui::loadDriverMirrorSettings();
    if (mirrorSource_) {
        const QSignalBlocker blocker(mirrorSource_);
        const int idx = mirrorSource_->findData(int(settings.source));
        if (idx >= 0)
            mirrorSource_->setCurrentIndex(idx);
    }
    if (mavenMirrorInput_)
        mavenMirrorInput_->setText(settings.mavenMirrorUrl);
    if (releaseMirrorInput_)
        releaseMirrorInput_->setText(settings.releaseMirrorPrefix);
}

void DriverManagerPane::applyRemoteManifestToEntries() {
    if (!remoteManifest_ || !remoteManifest_->valid) return;
    for (int i = 0; i < int(entries_.size()); ++i) {
        auto &entry = entries_[i];
        const auto managedPkg = quesail::managedPackageForDriver(entry.info.id);
        if (!managedPkg || !quesail::isWorkerPackage(*managedPkg) || entry.info.tier == quesail::DriverTier::BuiltinNative) continue;
        const auto asset = quesail::selectComponentAsset(*remoteManifest_, *managedPkg);
        if (!asset) continue;
        entry.package = *managedPkg; entry.artifact = asset->file;
        if (!entry.installed) continue;
        quesail::WorkerManifest installed;
        quesail::inspectWorkerInstallState(*managedPkg, &installed);
        quesail::ComponentAssetEntry selected; QString remoteVer;
        if (quesail::isWorkerUpdateAvailableFromManifest(*managedPkg, installed, *remoteManifest_, &remoteVer, &selected)) {
            entry.updateAvailable = true; entry.artifact = selected.file;
            entry.info.status = quesail::trText(QStringLiteral("发现新版独立组件 %1，可点击更新组件。")).arg(remoteVer.isEmpty() ? selected.file : remoteVer);
        }
    }
}

void DriverManagerPane::refreshRemoteManifestAsync(bool forceRefresh) {
    if (forceRefresh) quesail::ui::invalidateComponentManifestCache();
    if (manifestReply_) { manifestReply_->disconnect(this); manifestReply_->abort(); manifestReply_->deleteLater(); manifestReply_ = nullptr; }
    const quint64 gen = ++manifestGeneration_;
    const auto mirror = quesail::ui::loadDriverMirrorSettings();
    QPointer<DriverManagerPane> guard(this);
    quesail::ui::fetchComponentManifestAsync(this,
        [this](const QUrl &url) { auto *r = quesail::ui::createDriverNetworkReply(network_, url, 10000); manifestReply_ = r; return r; },
        [guard, gen] { return !guard || gen != guard->manifestGeneration_; },
        [guard] { if (guard) guard->manifestReply_ = nullptr; },
        mirror, forceRefresh,
        [guard, gen](const quesail::ComponentManifest &manifest) {
            if (!guard || gen != guard->manifestGeneration_ || !manifest.valid) return;
            guard->remoteManifest_ = std::make_unique<quesail::ComponentManifest>(manifest);
            guard->applyRemoteManifestToEntries(); guard->filterCatalog(guard->currentKind());
        });
}

void DriverManagerPane::refreshCatalog() {
    const auto current = currentKind();
    entries_ = buildDriverEntries();
    applyRemoteManifestToEntries();
    int transportWidth = grid_->columnWidth(1);
    const auto metrics = grid_->fontMetrics();
    for (const auto &entry : entries_)
        transportWidth = qMax(transportWidth, metrics.horizontalAdvance(entry.transport) + 24);
    grid_->setColumnWidth(1, transportWidth);
    updateMirrorControls();
    updateJava();
    filterCatalog(current == DatabaseKind::Unknown ? selected_ : current);
}

void DriverManagerPane::scanStorage() {
    const auto root = quesail::driverPackagesDirectory();
    if (scanning_ || root.isEmpty())
        return;
    scanning_ = true;
    refresh_->setEnabled(false);
    for (auto *value : usage_)
        value->setText(quesail::trText(QStringLiteral("计算中…")));
    const auto cancel = scanCancelled_;
    QPointer<DriverManagerPane> guard(this);
    storageScan_->start(QRunnable::create([guard, cancel, root] {
        std::array<qint64, 5> sizes{};
        const QDir base(root);
        QDirIterator files(root, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while ((!cancel || !cancel->load()) && files.hasNext()) {
            const auto path = base.relativeFilePath(files.next());
            const auto kind = path.section(QLatin1Char('/'), 0, 0);
            const auto bytes = files.fileInfo().size();
            sizes[0] += bytes;
            if (kind == QLatin1String("java"))
                sizes[1] += bytes;
            else if (kind == QLatin1String("redis") || kind.endsWith(QLatin1String("-worker")))
                sizes[2] += bytes;
            else if (path.endsWith(QLatin1String(".jar"), Qt::CaseInsensitive) ||
                     kind == QLatin1String("vendor-jdbc"))
                sizes[3] += bytes;
            else
                sizes[4] += bytes;
        }
        if (cancel && cancel->load())
            return;
        quesail::ui::postToGui(guard, [guard, cancel, sizes] {
            if (!guard || (cancel && cancel->load()))
                return;
            for (size_t i = 0; i < guard->usage_.size(); ++i)
                guard->usage_[i]->setText(QLocale().formattedDataSize(sizes[i]));
            guard->scanning_ = false;
            guard->refresh_->setEnabled(true);
        });
    }));
}

void DriverManagerPane::changePage() {
    const auto next = page();
    pages_->setCurrentWidget(next == Page::Storage ? storage_ : catalog_);
    heading_->setText(navigation_->currentItem()->text());
    refresh_->setEnabled(next != Page::Storage || !scanning_);
    if (next == Page::Storage) {
        scanStorage();
        return;
    }
    const bool jdbc = next == Page::Jdbc;
    javaPanel_->setVisible(jdbc);
    family_->setVisible(!jdbc);
    filterCatalog(currentKind());
}

void DriverManagerPane::buildCatalog() {
    catalog_ = new QWidget(pages_);
    auto *layout = new QVBoxLayout(catalog_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    javaPanel_ = new QFrame(catalog_);
    javaPanel_->setObjectName(QStringLiteral("driverPanel"));
    auto *java = new QVBoxLayout(javaPanel_);
    auto *javaHeader = new QHBoxLayout;
    javaHeader->addWidget(label(javaPanel_, QStringLiteral("Java 运行时"), QStringLiteral("driverSection")));
    javaSource_ = new Select(javaPanel_);
    javaSource_->setObjectName(QStringLiteral("javaRuntimeSource"));
    javaSource_->setAccessibleName(QStringLiteral("Java 运行时来源"));
    javaSource_->addItem(QStringLiteral("Quesail 托管 JRE"), int(JavaRuntimeSource::Managed));
    javaSource_->addItem(QStringLiteral("系统 Java"), int(JavaRuntimeSource::System));
    javaSource_->addItem(QStringLiteral("自定义路径"), int(JavaRuntimeSource::Custom));
    javaHeader->addWidget(javaSource_);
    javaHeader->addStretch();
    javaLaunch_ = new PushButton(QStringLiteral("启动配置"), javaPanel_);
    javaLaunch_->setObjectName(QStringLiteral("configureJavaLaunch"));
    javaLaunch_->setAutoDefault(false);
    javaHeader->addWidget(javaLaunch_);
    javaSave_ = new PushButton(QStringLiteral("保存"), javaPanel_);
    javaSave_->setObjectName(QStringLiteral("saveJavaRuntime"));
    javaSave_->setAutoDefault(false);
    javaSave_->setProperty("primary", true);
    javaHeader->addWidget(javaSave_);
    java->addLayout(javaHeader);

    javaPathRow_ = new QWidget(javaPanel_);
    auto *location = new QHBoxLayout(javaPathRow_);
    location->setContentsMargins(0, 0, 0, 0);
    javaPath_ = new TextInput(javaPathRow_);
    javaPath_->setObjectName(QStringLiteral("javaRuntimePath"));
    javaPath_->setAccessibleName(QStringLiteral("Java 安装路径"));
    javaPath_->setPlaceholderText(QStringLiteral("Java 可执行文件或安装目录"));
    location->addWidget(javaPath_, 1);
    auto *browse = new PushButton(QStringLiteral("浏览"), javaPathRow_);
    browse->setAutoDefault(false);
    location->addWidget(browse);
    java->addWidget(javaPathRow_);
    const auto saved = quesail::javaRuntimePreference().value_or(JavaRuntimePreference{});
    javaSource_->setCurrentIndex(javaSource_->findData(int(saved.source)));
    javaPath_->setText(saved.path);

    auto *runtime = new QHBoxLayout;
    javaStatus_ = label(javaPanel_, {}, QStringLiteral("driverMuted"));
    javaStatus_->setAccessibleName(QStringLiteral("Java 运行时状态"));
    javaStatus_->setProperty("i18nSkip", true);
    javaStatus_->setWordWrap(true);
    javaStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    runtime->addWidget(javaStatus_, 1);
    javaInstall_ = new PushButton(QStringLiteral("安装"), javaPanel_);
    javaInstall_->setObjectName(QStringLiteral("installManagedJava"));
    javaInstall_->setAccessibleName(QStringLiteral("安装托管 Java"));
    javaInstall_->setAutoDefault(false);
    javaInstall_->setProperty("primary", true);
    runtime->addWidget(javaInstall_);
    java->addLayout(runtime);
    javaLaunchStatus_ = label(javaPanel_, {}, QStringLiteral("driverMuted"));
    javaLaunchStatus_->setObjectName(QStringLiteral("javaLaunchStatus"));
    javaLaunchStatus_->setWordWrap(true);
    java->addWidget(javaLaunchStatus_);

    ucrtBanner_ = new QFrame(javaPanel_);
    ucrtBanner_->setObjectName(QStringLiteral("driverUcrtDiagnosticPanel"));
    auto *ucrtLayout = new QVBoxLayout(ucrtBanner_);
    ucrtLayout->setContentsMargins(10, 8, 10, 8);
    ucrtLayout->setSpacing(6);
    auto *ucrtHeader = new QHBoxLayout;
    ucrtHeader->addWidget(label(ucrtBanner_, QStringLiteral("Windows 7 SP1 UCRT 运行库诊断（KB2999226）"),
                                QStringLiteral("driverUcrtTitle")));
    ucrtHeader->addStretch();
    auto *recheckUcrt = new PushButton(QStringLiteral("重新检测 UCRT"), ucrtBanner_);
    recheckUcrt->setObjectName(QStringLiteral("recheckWindowsUcrt"));
    recheckUcrt->setAutoDefault(false);
    ucrtHeader->addWidget(recheckUcrt);
    auto *openKbLink = new PushButton(QStringLiteral("查看 KB2999226 指南"), ucrtBanner_);
    openKbLink->setObjectName(QStringLiteral("openKb2999226Guide"));
    openKbLink->setAutoDefault(false);
    ucrtHeader->addWidget(openKbLink);
    ucrtLayout->addLayout(ucrtHeader);
    ucrtStatusLabel_ = label(ucrtBanner_, {}, QStringLiteral("driverMuted"));
    ucrtStatusLabel_->setObjectName(QStringLiteral("driverUcrtDiagnosticText"));
    ucrtStatusLabel_->setWordWrap(true);
    ucrtStatusLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    ucrtLayout->addWidget(ucrtStatusLabel_);
    ucrtBanner_->hide();
    java->addWidget(ucrtBanner_);

    connect(recheckUcrt, &QPushButton::clicked, this, [this] {
        updateJava();
        status_->setText(quesail::windowsUcrtAvailable()
                             ? quesail::trText(QStringLiteral("UCRT 运行库检测通过。"))
                             : quesail::trText(QStringLiteral("未检测到 UCRT (ucrtbase.dll)，请安装 KB2999226 后重启。")));
    });
    connect(openKbLink, &QPushButton::clicked, this, [] {
        QDesktopServices::openUrl(QUrl(QString::fromLatin1(kKb2999226SupportUrl)));
    });

    connect(javaLaunch_, &QPushButton::clicked, this, [this] {
        JavaLaunchDialog dialog(this);
        if (dialog.exec() != QDialog::Accepted)
            return;
        updateJava();
        status_->setText(quesail::trText(QStringLiteral("Java 启动配置已保存。已有连接不受影响，重新连接后使用新配置。")));
    });
    connect(javaSource_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { updateJava(); });
    connect(javaPath_, &QLineEdit::textChanged, this, [this] { updateJava(); });
    connect(browse, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(
            this, QStringLiteral("选择 Java 可执行文件"),
            quesail::ui::defaultOpenDirectory(this, javaPath_->text()));
        if (!path.isEmpty())
            javaPath_->setText(path);
    });
    connect(javaSave_, &QPushButton::clicked, this, [this] {
        const auto preference = pendingJava();
        if (preference.source != JavaRuntimeSource::Managed &&
            quesail::javaRuntimeExecutable(preference).isEmpty()) {
            status_->setText(quesail::trText(QStringLiteral("请选择可用的 Java 17 或更新版本后再保存。")));
            return;
        }
        if (!quesail::saveJavaRuntimePreference(preference)) {
            status_->setText(quesail::trText(QStringLiteral("无法保存 Java 运行时设置。")));
            return;
        }
        refreshCatalog();
        status_->setText(quesail::trText(QStringLiteral("Java 运行时设置已保存。新建 JDBC 连接将使用此设置。")));
    });
    connect(javaInstall_, &QPushButton::clicked, this, [this] { install(DriverPackage::Java); });
    layout->addWidget(javaPanel_);

    auto *controls = new QHBoxLayout;
    search_ = new TextInput(catalog_);
    search_->setObjectName(QStringLiteral("driverSearch"));
    search_->setAccessibleName(QStringLiteral("搜索驱动"));
    search_->setPlaceholderText(QStringLiteral("搜索驱动名称、协议或版本"));
    search_->setClearButtonEnabled(true);
    controls->addWidget(search_, 1);
    family_ = new Select(catalog_);
    family_->setObjectName(QStringLiteral("driverFamily"));
    family_->setAccessibleName(QStringLiteral("驱动分类"));
    family_->addItem(QStringLiteral("全部分类"), int(Family::All));
    family_->addItem(QStringLiteral("关系型数据库"), int(Family::Relational));
    family_->addItem(QStringLiteral("国产数据库"), int(Family::Domestic));
    family_->addItem(QStringLiteral("嵌入式数据库"), int(Family::Embedded));
    family_->addItem(QStringLiteral("数仓与分析"), int(Family::Analytics));
    family_->addItem(QStringLiteral("文档与缓存"), int(Family::Document));
    family_->addItem(QStringLiteral("消息系统"), int(Family::Messaging));
    controls->addWidget(family_);
    filter_ = new Select(catalog_);
    filter_->setObjectName(QStringLiteral("driverState"));
    filter_->setAccessibleName(QStringLiteral("驱动状态"));
    filter_->addItem(QStringLiteral("全部状态"), int(State::All));
    for (const auto state : {State::Available, State::Setup, State::Unavailable})
        filter_->addItem(stateLabel(state), int(state));
    controls->addWidget(filter_);
    layout->addLayout(controls);

    results_ = new QStackedWidget(catalog_);
    grid_ = new ObjectGrid(results_);
    grid_->setObjectName(QStringLiteral("driverTable"));
    grid_->setAccessibleName(QStringLiteral("驱动目录"));
    model_ = new QStandardItemModel(0, 4, grid_);
    model_->setHorizontalHeaderLabels({QStringLiteral("驱动"), QStringLiteral("接口"),
                                       QStringLiteral("状态"), QStringLiteral("组件版本")});
    grid_->setModel(model_);
    grid_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    // The current row controls the details. Avoid Qt Cocoa's synthetic
    // selected table cells, which can be invalidated by accessibility scans.
    grid_->setSelectionMode(QAbstractItemView::NoSelection);
    grid_->setItemDelegate(new CurrentDriverRowDelegate(*grid_));
    grid_->setAlternatingRowColors(true);
    grid_->setShowGrid(false);
    grid_->setWordWrap(false);
    grid_->setIconSize(QSize(24, 24));
    grid_->verticalHeader()->hide();
    grid_->verticalHeader()->setDefaultSectionSize(36);
    grid_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    grid_->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed); // autofit-allow: fixed status/action columns; col 0 stretches and col 1 is interactive
    grid_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    grid_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    grid_->setColumnWidth(1, 126);
    grid_->setColumnWidth(2, 125);
    grid_->setColumnWidth(3, 96);
    results_->addWidget(grid_);
    auto *empty = label(results_, QStringLiteral("没有匹配的驱动。请调整搜索或筛选条件。"), QStringLiteral("driverMuted"));
    empty->setAlignment(Qt::AlignCenter);
    empty->setWordWrap(true);
    results_->addWidget(empty);
    layout->addWidget(results_, 1);

    matchCount_ = label(catalog_, {}, QStringLiteral("driverMuted"));
    layout->addWidget(matchCount_);
    details_ = new QFrame(catalog_);
    details_->setObjectName(QStringLiteral("driverPanel"));
    auto *detail = new QHBoxLayout(details_);
    auto *detailCopy = new QVBoxLayout;
    detailName_ = label(details_, {}, QStringLiteral("driverSection"));
    detailText_ = label(details_, {}, QStringLiteral("driverMuted"));
    detailText_->setProperty("i18nSkip", true);
    detailText_->setWordWrap(true);
    detailText_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    detailCopy->addWidget(detailName_);
    detailCopy->addWidget(detailText_);
    detail->addLayout(detailCopy, 1);
    importJar_ = new PushButton(QStringLiteral("导入驱动 JAR"), details_);
    importJar_->setObjectName(QStringLiteral("importVendorDriverJar"));
    importJar_->setAutoDefault(false);
    localJar_ = new PushButton(QStringLiteral("为此连接选择 JAR"), details_);
    localJar_->setObjectName(QStringLiteral("chooseConnectionDriverJar"));
    localJar_->setAutoDefault(false);
    action_ = new PushButton(details_);
    action_->setAutoDefault(false);
    action_->setObjectName(QStringLiteral("driverInstall"));
    action_->setProperty("primary", true);
    detail->addWidget(importJar_, 0, Qt::AlignVCenter);
    detail->addWidget(localJar_, 0, Qt::AlignVCenter);
    detail->addWidget(action_, 0, Qt::AlignVCenter);
    layout->addWidget(details_);
    pages_->addWidget(catalog_);

    connect(grid_->selectionModel(), &QItemSelectionModel::currentRowChanged, this, [this] {
        grid_->viewport()->update();
        updateDetails();
    });
    const auto refilter = [this] { filterCatalog(currentKind()); };
    connect(search_, &QLineEdit::textChanged, this, refilter);
    connect(family_, qOverload<int>(&QComboBox::currentIndexChanged), this, refilter);
    connect(filter_, qOverload<int>(&QComboBox::currentIndexChanged), this, refilter);
    connect(action_, &QPushButton::clicked, this, [this] {
        const auto *entry = currentEntry();
        if (!entry)
            return;
        if (entry->package && (!entry->installed || entry->updateAvailable || entry->outdatedProtocol))
            install(*entry->package);
        else if (!entry->downloadPageUrl.isEmpty())
            QDesktopServices::openUrl(entry->downloadPageUrl);
        else if (!entry->docsUrl.isEmpty())
            QDesktopServices::openUrl(entry->docsUrl);
    });
    connect(importJar_, &QPushButton::clicked, this, [this] {
        const auto *entry = currentEntry();
        if (!entry)
            return;
        if (entry->importableWorkerArchive) {
            const auto managedPkg = quesail::managedPackageForDriver(entry->info.id);
            if (!managedPkg || !quesail::isWorkerPackage(*managedPkg))
                return;
            const auto path = QFileDialog::getOpenFileName(
                this,
                quesail::trText(QStringLiteral("导入独立驱动组件包（%1）")).arg(quesail::trText(entry->info.name)),
                quesail::ui::defaultOpenDirectory(this),
                QStringLiteral("独立组件包 (*.tar.gz *.tgz *.zip)"));
            if (!path.isEmpty())
                installLocalComponentArchive(*managedPkg, path);
            return;
        }
        const auto path = QFileDialog::getOpenFileName(
            this,
            quesail::trText(QStringLiteral("导入厂商 JDBC 驱动（%1）")).arg(quesail::trText(entry->info.name)),
            quesail::ui::defaultOpenDirectory(this),
            QStringLiteral("JDBC 驱动 (*.jar)"));
        if (path.isEmpty())
            return;
        QString err;
        if (!quesail::installLocalJdbcJar(entry->info.id, path, &err)) {
            status_->setText(err);
            return;
        }
        refreshCatalog();
        status_->setText(quesail::trText(QStringLiteral("已导入 %1 驱动 JAR，所有同类型连接均可直接复用。"))
                             .arg(quesail::trText(entry->info.name)));
    });
    connect(localJar_, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(
            this, QStringLiteral("选择此连接的厂商 JDBC JAR"),
            quesail::ui::defaultOpenDirectory(this),
            QStringLiteral("JDBC 驱动 (*.jar)"));
        const QFileInfo jar(path);
        if (path.isEmpty())
            return;
        if (!jar.isFile() || !jar.isReadable() || jar.suffix().compare(QStringLiteral("jar"), Qt::CaseInsensitive) != 0) {
            status_->setText(quesail::trText(QStringLiteral("请选择可读取的 .jar 文件。")));
            return;
        }
        returnToConnection(jar.absoluteFilePath());
    });
}

void DriverManagerPane::buildStorage() {
    storage_ = new QWidget(pages_);
    auto *layout = new QVBoxLayout(storage_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto *summary = new QFrame(storage_);
    summary->setObjectName(QStringLiteral("driverPanel"));
    auto *overview = new QVBoxLayout(summary);
    overview->setContentsMargins(14, 12, 14, 14);
    overview->setSpacing(10);

    auto *header = new QHBoxLayout;
    header->addWidget(label(summary, QStringLiteral("托管组件"), QStringLiteral("driverSection")));
    header->addStretch();
    auto *totalLabel = label(summary, QStringLiteral("总占用"), QStringLiteral("driverMuted"));
    header->addWidget(totalLabel);
    usage_[0] = label(summary, QStringLiteral("—"), QStringLiteral("driverStorageTotal"));
    usage_[0]->setAccessibleName(totalLabel->text());
    header->addWidget(usage_[0]);
    overview->addLayout(header);

    struct Metric {
        const char *name;
        QuickActionIcon icon;
    };
    constexpr std::array metrics{
        Metric{"托管 Java", QuickActionIcon::Terminal},
        Metric{"原生组件", QuickActionIcon::Plug},
        Metric{"JDBC 驱动 JAR", QuickActionIcon::Document},
        Metric{"其他文件", QuickActionIcon::Folder},
    };
    auto *cards = new QHBoxLayout;
    cards->setSpacing(8);
    for (size_t i = 0; i < metrics.size(); ++i) {
        const auto &metric = metrics[i];
        auto *card = new QFrame(summary);
        card->setObjectName(QStringLiteral("driverStorageMetric"));
        auto *content = new QVBoxLayout(card);
        content->setContentsMargins(10, 9, 10, 9);
        content->setSpacing(5);
        auto *caption = new QHBoxLayout;
        caption->setSpacing(5);
        auto *glyph = label(card);
        glyph->setPixmap(quickActionIcon(metric.icon, false).pixmap(14, 14));
        caption->addWidget(glyph);
        caption->addWidget(label(card, QString::fromUtf8(metric.name), QStringLiteral("driverMuted")), 1);
        content->addLayout(caption);
        auto *value = label(card, QStringLiteral("—"), QStringLiteral("driverStorageValue"));
        value->setAccessibleName(QString::fromUtf8(metric.name));
        content->addWidget(value);
        usage_[i + 1] = value;
        cards->addWidget(card, 1);
    }
    overview->addLayout(cards);
    layout->addWidget(summary);

    auto *location = new QFrame(storage_);
    location->setObjectName(QStringLiteral("driverPanel"));
    auto *directory = new QVBoxLayout(location);
    directory->setContentsMargins(14, 12, 14, 12);
    directory->setSpacing(8);
    directory->addWidget(label(location, QStringLiteral("Quesail 组件目录"), QStringLiteral("driverSection")));
    const auto root = quesail::driverPackagesDirectory();
    auto *path = new TextInput(QDir::toNativeSeparators(root), location);
    path->setObjectName(QStringLiteral("driverStoragePath"));
    path->setAccessibleName(QStringLiteral("Quesail 组件目录"));
    path->setReadOnly(true);
    auto *row = new QHBoxLayout;
    row->addWidget(path, 1);
    auto *open = new PushButton(QStringLiteral("打开目录"), location);
    open->setAutoDefault(false);
    open->setObjectName(QStringLiteral("openDriverStoragePath"));
    open->setIcon(quickActionIcon(QuickActionIcon::Open, false));
    open->setEnabled(!root.isEmpty());
    row->addWidget(open);
    directory->addLayout(row);
    auto *explanation = label(location, QStringLiteral("空间统计仅包含 Quesail 托管目录中的可见文件。"),
                              QStringLiteral("driverMuted"));
    explanation->setWordWrap(true);
    directory->addWidget(explanation);
    connect(open, &QPushButton::clicked, this, [this, root] {
        if (!QDir().mkpath(root) || !QDesktopServices::openUrl(QUrl::fromLocalFile(root)))
            status_->setText(quesail::trText(QStringLiteral("无法打开组件目录，请检查路径和权限。")));
    });
    layout->addWidget(location);

    auto *mirrorCard = new QFrame(storage_);
    mirrorCard->setObjectName(QStringLiteral("driverPanel"));
    auto *mirrorLayout = new QVBoxLayout(mirrorCard);
    mirrorLayout->setContentsMargins(14, 12, 14, 12);
    mirrorLayout->setSpacing(8);
    mirrorLayout->addWidget(label(mirrorCard, QStringLiteral("Maven 与组件下载镜像源（可选）"), QStringLiteral("driverSection")));

    const auto currentMirrors = quesail::ui::loadDriverMirrorSettings();
    auto *mirrorRow = new QHBoxLayout;
    mavenMirrorInput_ = new TextInput(currentMirrors.mavenMirrorUrl, mirrorCard);
    mavenMirrorInput_->setObjectName(QStringLiteral("driverMavenMirrorUrl"));
    mavenMirrorInput_->setAccessibleName(QStringLiteral("Maven 驱动镜像源地址"));
    mavenMirrorInput_->setPlaceholderText(QStringLiteral("默认使用 Maven Central；可填写阿里云或企业私服地址"));
    mirrorRow->addWidget(mavenMirrorInput_, 1);
    auto *mirrorSave = new PushButton(QStringLiteral("保存镜像"), mirrorCard);
    mirrorSave->setObjectName(QStringLiteral("saveDriverMavenMirror"));
    mirrorSave->setAutoDefault(false);
    mirrorRow->addWidget(mirrorSave);
    mirrorLayout->addLayout(mirrorRow);

    auto *releaseRow = new QHBoxLayout;
    releaseMirrorInput_ = new TextInput(currentMirrors.releaseMirrorPrefix, mirrorCard);
    releaseMirrorInput_->setObjectName(QStringLiteral("driverReleaseMirrorUrl"));
    releaseMirrorInput_->setAccessibleName(QStringLiteral("Release 组件镜像前缀"));
    releaseMirrorInput_->setPlaceholderText(
        QStringLiteral("可选：GitHub Release 镜像前缀（如 https://mirror.example.com/releases/download）"));
    releaseRow->addWidget(releaseMirrorInput_, 1);
    mirrorLayout->addLayout(releaseRow);

    auto *mirrorNote = label(
        mirrorCard,
        QStringLiteral("仅替换下载 URL 前缀，所有驱动与 JRE 运行时仍严格校验官方 SHA-256 摘要。"),
        QStringLiteral("driverMuted"));
    mirrorNote->setWordWrap(true);
    mirrorLayout->addWidget(mirrorNote);
    connect(mirrorSave, &QPushButton::clicked, this, [this] {
        quesail::ui::DriverMirrorSettings next;
        next.mavenMirrorUrl = mavenMirrorInput_->text().trimmed();
        next.releaseMirrorPrefix = releaseMirrorInput_->text().trimmed();
        if (next.mavenMirrorUrl.isEmpty() && next.releaseMirrorPrefix.isEmpty())
            next.source = quesail::ui::DriverDownloadSource::OfficialGitHub;
        else if (next.mavenMirrorUrl == QLatin1String(kAliyunMavenMirrorUrl) && next.releaseMirrorPrefix.isEmpty())
            next.source = quesail::ui::DriverDownloadSource::ChinaMirror;
        else
            next.source = quesail::ui::DriverDownloadSource::CustomMirror;

        QString err;
        if (!quesail::ui::saveDriverMirrorSettings(next, &err)) {
            status_->setText(err.isEmpty() ? quesail::trText(QStringLiteral("无法保存驱动镜像地址。")) : err);
            return;
        }
        refreshCatalog();
        status_->setText((next.source == quesail::ui::DriverDownloadSource::OfficialGitHub)
                             ? quesail::trText(QStringLiteral("已恢复默认 GitHub 与 Maven Central 下载源。"))
                             : quesail::trText(QStringLiteral("已保存自定义下载镜像配置。")));
    });
    layout->addWidget(mirrorCard);
    layout->addStretch();
    pages_->addWidget(storage_);
}

DriverManagerPane::DriverManagerPane(QWidget *parent)
    : WorkspacePane(parent),
      network_(new QNetworkAccessManager(this)),
      workerPool_(std::make_unique<QThreadPool>()),
      storageScan_(std::make_unique<QThreadPool>()),
      scanCancelled_(std::make_shared<std::atomic_bool>(false)),
      installCancelled_(std::make_shared<std::atomic_bool>(false)) {
    kind = quesail::WorkspaceTabKind::DriverManager;
    setObjectName(QStringLiteral("driverManagerPane"));
    workerPool_->setMaxThreadCount(2);

    auto *shell = new QVBoxLayout(this);
    shell->setContentsMargins(16, 16, 16, 12);
    shell->setSpacing(12);
    auto *workspace = new QHBoxLayout;
    workspace->setSpacing(20);
    navigation_ = new CategoryList(this);
    navigation_->setObjectName(QStringLiteral("driverSections"));
    navigation_->setAccessibleName(QStringLiteral("驱动管理导航"));
    navigation_->addItems({QStringLiteral("驱动目录"), QStringLiteral("JDBC 与 Java"), QStringLiteral("存储占用")});
    navigation_->setFixedWidth(142);
    workspace->addWidget(navigation_);

    auto *right = new QVBoxLayout;
    right->setSpacing(12);
    auto *header = new QHBoxLayout;
    heading_ = label(this, {}, QStringLiteral("driverHeading"));
    header->addWidget(heading_, 1);

    header->addWidget(label(this, QStringLiteral("下载源"), QStringLiteral("driverMuted")));
    mirrorSource_ = new Select(this);
    mirrorSource_->setObjectName(QStringLiteral("driverMirrorSource"));
    mirrorSource_->setAccessibleName(QStringLiteral("下载镜像源"));
    mirrorSource_->addItem(quesail::ui::driverDownloadSourceLabel(quesail::ui::DriverDownloadSource::OfficialGitHub),
                           int(quesail::ui::DriverDownloadSource::OfficialGitHub));
    mirrorSource_->addItem(quesail::ui::driverDownloadSourceLabel(quesail::ui::DriverDownloadSource::ChinaMirror),
                           int(quesail::ui::DriverDownloadSource::ChinaMirror));
    mirrorSource_->addItem(quesail::ui::driverDownloadSourceLabel(quesail::ui::DriverDownloadSource::CustomMirror),
                           int(quesail::ui::DriverDownloadSource::CustomMirror));
    header->addWidget(mirrorSource_);

    refresh_ = new PushButton(QStringLiteral("刷新"), this);
    refresh_->setAutoDefault(false);
    refresh_->setObjectName(QStringLiteral("driverRefresh"));
    refresh_->setIcon(objectIcon(QStringLiteral("refresh")));
    header->addWidget(refresh_);
    right->addLayout(header);

    pages_ = new QStackedWidget(this);
    buildCatalog();
    buildStorage();
    right->addWidget(pages_, 1);
    workspace->addLayout(right, 1);
    shell->addLayout(workspace, 1);

    auto *footer = new QVBoxLayout;
    footer->setSpacing(6);
    auto *progressRow = new QHBoxLayout;
    status_ = new quesail::ui::SingleLineStatusLabel(this);
    status_->setObjectName(QStringLiteral("driverMuted"));
    status_->setProperty("i18nSkip", true);
    progressRow->addWidget(status_, 1);

    progress_ = new QProgressBar(this);
    progress_->setObjectName(QStringLiteral("driverDownloadProgress"));
    progress_->setAccessibleName(QStringLiteral("组件下载进度"));
    progress_->setMinimumWidth(180);
    progress_->setMaximumWidth(240);
    progress_->setTextVisible(true);
    progress_->hide();
    progressRow->addWidget(progress_);

    cancelDownload_ = new PushButton(QStringLiteral("取消下载"), this);
    cancelDownload_->setObjectName(QStringLiteral("driverDownloadCancel"));
    cancelDownload_->setAutoDefault(false);
    cancelDownload_->setEnabled(false);
    cancelDownload_->hide();
    progressRow->addWidget(cancelDownload_);

    returnToConnection_ = new PushButton(QStringLiteral("返回连接设置"), this);
    returnToConnection_->setObjectName(QStringLiteral("returnToDriverConnection"));
    returnToConnection_->setAutoDefault(false);
    returnToConnection_->setMinimumHeight(34);
    connectionForm::buttonIcon(returnToConnection_, QStringLiteral("arrow-left"));
    returnToConnection_->hide();
    progressRow->addWidget(returnToConnection_);
    footer->addLayout(progressRow);

    checksumReadout_ = label(this, {}, QStringLiteral("driverChecksumReadout"));
    checksumReadout_->setObjectName(QStringLiteral("driverChecksumReadout"));
    checksumReadout_->setProperty("i18nSkip", true);
    checksumReadout_->setWordWrap(true);
    checksumReadout_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    checksumReadout_->hide();
    footer->addWidget(checksumReadout_);

    runtimePathReadout_ = label(this, {}, QStringLiteral("driverRuntimePathReadout"));
    runtimePathReadout_->setObjectName(QStringLiteral("driverRuntimePathReadout"));
    runtimePathReadout_->setProperty("i18nSkip", true);
    runtimePathReadout_->setWordWrap(true);
    runtimePathReadout_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    runtimePathReadout_->hide();
    footer->addWidget(runtimePathReadout_);

    shell->addLayout(footer);

    connect(cancelDownload_, &QPushButton::clicked, this, [this] { cancelActiveInstall(); });
    connect(returnToConnection_, &QPushButton::clicked, this, [this] { returnToConnection(); });
    connect(navigation_, &QListWidget::currentRowChanged, this, [this] { changePage(); });
    connect(refresh_, &QPushButton::clicked, this, [this] {
        if (page() == Page::Storage) {
            scanStorage();
        } else {
            refreshCatalog();
            refreshRemoteManifestAsync(true);
        }
    });
    connect(mirrorSource_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        const auto selectedSource =
            static_cast<quesail::ui::DriverDownloadSource>(mirrorSource_->currentData().toInt());
        auto next = quesail::ui::loadDriverMirrorSettings();
        next.source = selectedSource;
        if (selectedSource == quesail::ui::DriverDownloadSource::OfficialGitHub) {
            next.mavenMirrorUrl.clear();
        } else if (selectedSource == quesail::ui::DriverDownloadSource::ChinaMirror) {
            next.mavenMirrorUrl = QString::fromLatin1(kAliyunMavenMirrorUrl);
        } else {
            next.mavenMirrorUrl = mavenMirrorInput_ ? mavenMirrorInput_->text().trimmed() : next.mavenMirrorUrl;
            next.releaseMirrorPrefix = releaseMirrorInput_ ? releaseMirrorInput_->text().trimmed()
                                                           : next.releaseMirrorPrefix;
        }
        QString err;
        if (!quesail::ui::saveDriverMirrorSettings(next, &err)) {
            status_->setText(err.isEmpty() ? quesail::trText(QStringLiteral("切换下载源失败。")) : err);
            return;
        }
        refreshCatalog();
        refreshRemoteManifestAsync(true);
        status_->setText(quesail::trText(QStringLiteral("下载源已切换为：%1"))
                             .arg(quesail::ui::driverDownloadSourceLabel(selectedSource)));
    });

    bindThemeRefresh(this, [this] {
        applyTheme(this);
        const auto &c = quesail::activeThemeSpec().colors;
        setStyleSheet(
            styleSheet() +
            QStringLiteral(R"(
                QLabel#driverHeading { font-size:22px; font-weight:600; color:%1; }
                QLabel#driverSection { font-size:13px; font-weight:600; color:%1; }
                QLabel#driverUcrtTitle { font-size:12px; font-weight:600; color:%1; }
                QLabel#driverMuted { color:%2; }
                QLabel#driverChecksumReadout { color:%2; font-size:12px; }
                QLabel#driverChecksumReadout[checksumState="ok"] { color:%10; }
                QLabel#driverChecksumReadout[checksumState="error"] { color:%11; }
                QLabel#driverRuntimePathReadout { color:%6; font-size:12px; }
                QFrame#driverPanel { background:%3; border:1px solid %4; border-radius:3px; }
                QFrame#driverUcrtDiagnosticPanel { background:%5; border:1px solid %4; border-radius:3px; }
                QFrame#driverUcrtDiagnosticPanel[ucrtMissing="true"] { border-color:%12; }
                QFrame#driverStorageMetric { background:%5; border:1px solid %4; border-radius:3px; }
                QLabel#driverStorageTotal { color:%6; font-size:20px; font-weight:600; }
                QLabel#driverStorageValue { color:%1; font-size:16px; font-weight:600; }
                QPushButton#openDriverStoragePath {
                    background:%5; border:1px solid %7; border-radius:2px; min-height:18px; padding:3px 10px; color:%1;
                }
                QPushButton#openDriverStoragePath:hover { background:%8; border-color:%9; }
            )")
                .arg(c.textPrimary, c.textSecondary, c.bgSubtle, c.borderSubtle, c.bgSurface,
                     c.accentText, c.border, c.bgHover, c.borderFocus, c.success, c.danger, c.warning) +
            QStringLiteral(R"(
                QTableView#driverTable { border:1px solid %1; }
                QProgressBar#driverDownloadProgress {
                    background:%8; border:1px solid %1; border-radius:4px;
                    color:%10; text-align:center; min-height:20px;
                }
                QProgressBar#driverDownloadProgress::chunk {
                    background:%11; border-radius:3px;
                }
                QPushButton#driverDownloadCancel {
                    min-height:18px; padding:3px 10px; border:1px solid %12; border-radius:2px;
                    background:%13; color:%12;
                }
                QPushButton#driverDownloadCancel:hover { background:%5; border-color:%12; }
                QPushButton#driverDownloadCancel:disabled { background:%8; color:%9; border-color:%1; }
                QPushButton#returnToDriverConnection {
                    min-height:18px; padding:3px 10px; border:1px solid %2; border-radius:3px;
                    background:%3; color:%4;
                }
                QPushButton#returnToDriverConnection:hover { background:%5; border-color:%6; }
                QPushButton#returnToDriverConnection:focus { border-color:%6; }
                QPushButton#returnToDriverConnection:pressed { background:%7; }
                QPushButton#returnToDriverConnection:disabled { background:%8; color:%9; }
            )")
                .arg(c.borderSubtle, c.accentBorder, c.accentSoft, c.accentText, c.bgHover,
                     c.borderFocus, c.bgPressed, c.bgDisabled, c.textDisabled, c.textPrimary,
                     c.accent, c.danger, c.bgSurface));
        navigation_->setStyleSheet(
            QStringLiteral(R"(
                QListWidget#driverSections { background:%1; border:1px solid %2; border-radius:3px; padding:6px; color:%3; }
                QListWidget#driverSections::item { padding:11px 9px; border-radius:4px; }
                QListWidget#driverSections::item:hover { background:%4; }
                QListWidget#driverSections::item:selected { background:%5; color:%6; }
            )")
                .arg(c.bgSubtle, c.borderSubtle, c.textPrimary, c.bgHover, c.accentSoft, c.accentText));
    });

    storageScan_->setMaxThreadCount(1);
    extract_ = new QProcess(this);
    connect(extract_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            reset(quesail::trText(QStringLiteral("无法运行系统解压工具")));
    });
    connect(extract_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus exit) {
        if (!stage_)
            return;
        if (code != 0 || exit != QProcess::NormalExit) {
            reset(quesail::trText(QStringLiteral("组件解压失败，或组件内容与平台不匹配。")));
            return;
        }
        activateExtractedArchiveInBackground();
    });

    navigation_->setCurrentRow(int(Page::Catalog));
    refreshCatalog();
    refreshRemoteManifestAsync(false);
}

void DriverManagerPane::setRuntimeActivatedHook(quesail::ui::DriverRuntimeActivationHook hook) {
    runtimeActivatedHook_ = std::move(hook);
}

void DriverManagerPane::openForConnection(DatabaseKind driver, std::function<void(QString)> resume,
                                          bool autoDownload) {
    selected_ = driver;
    resumeConnection_ = std::move(resume);
    returnToConnection_->setVisible(static_cast<bool>(resumeConnection_));
    refreshCatalog();
    QString filterQuery;
    const DriverEntry *matched = nullptr;
    for (const auto &entry : entries_) {
        if (entry.info.id == driver) {
            matched = &entry;
            filterQuery = quesail::trText(entry.info.name);
            break;
        }
    }
    if (filterQuery.isEmpty() && driver != DatabaseKind::Unknown)
        filterQuery = quesail::databaseKindName(driver);
    {
        const QSignalBlocker searchBlock(search_), familyBlock(family_), filterBlock(filter_);
        search_->setText(filterQuery);
        family_->setCurrentIndex(0);
        filter_->setCurrentIndex(0);
        navigation_->setCurrentRow(supportsManagedJdbc(driver) ? int(Page::Jdbc) : int(Page::Catalog));
        filterCatalog(driver);
    }
    if (autoDownload && !installing_) {
        if (matched && matched->package && !matched->installed) {
            autoReturnAfterInstall_ = true;
            install(*matched->package);
            return;
        }
        const auto javaPref = quesail::javaRuntimePreference().value_or(JavaRuntimePreference{});
        if (supportsManagedJdbc(driver) && quesail::jdbcBridgeSupported() &&
            javaPref.source == JavaRuntimeSource::Managed &&
            quesail::javaRuntimeExecutable(javaPref).isEmpty() &&
            !quesail::driverDownload(DriverPackage::Java).asset.isEmpty()) {
            autoReturnAfterInstall_ = true;
            install(DriverPackage::Java);
            return;
        }
    }
    autoReturnAfterInstall_ = false;
    status_->setText(quesail::trText(resumeConnection_ ? QStringLiteral("已筛选当前连接所需的驱动。可在此下载安装或选择本地 JAR，完成后点击「返回连接设置」。")
        : QStringLiteral("已自动筛选对应驱动。可在此直接下载安装或导入本地驱动 JAR。")));
}

bool DriverManagerPane::returnToConnection(QString jar) {
    if (!resumeConnection_)
        return false;
    auto resume = std::exchange(resumeConnection_, {});
    selected_ = DatabaseKind::Unknown;
    returnToConnection_->hide();
    updateDetails();
    resume(std::move(jar));
    return true;
}

QJsonObject DriverManagerPane::sessionState() const {
    return {{QStringLiteral("kind"), QStringLiteral("driverManager")},
            {QStringLiteral("section"), navigation_->currentRow()}};
}

void DriverManagerPane::restoreSection(int section) {
    if (section >= 0 && section < navigation_->count())
        navigation_->setCurrentRow(section);
}

DriverManagerPane::~DriverManagerPane() {
    ++installGeneration_;
    ++manifestGeneration_;
    if (manifestReply_) {
        manifestReply_->disconnect(this);
        manifestReply_->abort();
    }
    if (scanCancelled_)
        scanCancelled_->store(true);
    if (installCancelled_)
        installCancelled_->store(true);
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
    }
    if (extract_) {
        QProcess *proc = extract_;
        extract_.clear();
        proc->disconnect(this);
        proc->setParent(nullptr);
        if (proc->state() == QProcess::NotRunning) {
            proc->deleteLater();
        } else {
            QObject::connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                             proc, &QObject::deleteLater);
            proc->kill();
            QTimer::singleShot(2000, proc, &QObject::deleteLater);
        }
    }
    if (workerPool_)
        workerPool_->waitForDone(2000);
    if (storageScan_)
        storageScan_->waitForDone(2000);
}

void DriverManagerPane::setPreparePackageReplaceHook(quesail::ui::DriverPreparePackageReplaceHook hook) {
    preparePackageReplaceHook_ = std::move(hook);
}

void MainWindow::openDriverManager(quesail::DatabaseKind selected, std::function<void(QString)> resume,
                                   int savedSection, bool autoDownload) {
    DriverManagerPane *pane = nullptr;
    for (int i = 0; i < tabs_->count() && !pane; ++i)
        pane = dynamic_cast<DriverManagerPane *>(tabs_->widget(i));
    if (!pane) {
        pane = new DriverManagerPane(tabs_);
        pane->setPreparePackageReplaceHook([this](quesail::DriverPackage pkg) {
            return disconnectProfilesUsingDriverPackage(pkg);
        });
        addTranslatedWorkspaceTab(pane, QStringLiteral("驱动与运行时"));
    }
    if (resume || selected != quesail::DatabaseKind::Unknown)
        pane->openForConnection(selected, std::move(resume), autoDownload);
    else if (savedSection >= 0)
        pane->restoreSection(savedSection);
    tabs_->setCurrentWidget(pane);
}

bool MainWindow::returnFromDriverManager(WorkspacePane *workspace) {
    auto *pane = dynamic_cast<DriverManagerPane *>(workspace);
    return pane && pane->returnToConnection();
}
