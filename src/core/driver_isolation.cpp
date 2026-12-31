#include "quesail/driver_isolation.hpp"
#include "quesail/database.hpp"

#include <QMutex>
#include <QMutexLocker>

namespace quesail {
namespace {

class InProcessDriverIsolationHost final : public NativeDriverIsolationHost {
public:
    QString hostId() const override { return QStringLiteral("in-process"); }
    bool supports(DatabaseKind) const override { return true; }
    bool isOutOfProcess() const override { return false; }
    std::unique_ptr<Database> openSession(
        const ConnectionProfile &,
        const std::function<std::unique_ptr<Database>()> &inProcessFactory) override {
        return inProcessFactory ? inProcessFactory() : nullptr;
    }
};

std::shared_ptr<NativeDriverIsolationHost> defaultInProcessHost() {
    static const auto instance = std::make_shared<InProcessDriverIsolationHost>();
    return instance;
}

QMutex &isolationHostMutex() {
    static QMutex mutex;
    return mutex;
}

std::shared_ptr<NativeDriverIsolationHost> &customIsolationHostStorage() {
    static std::shared_ptr<NativeDriverIsolationHost> custom;
    return custom;
}

} // namespace

DriverCrashRisk classifyNativeDriverRisk(DatabaseKind kind) noexcept {
    switch (kind) {
    case DatabaseKind::SQLServer:
    case DatabaseKind::Oracle:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::Firebird:
    case DatabaseKind::DuckDb:
    case DatabaseKind::ClickHouse:
    case DatabaseKind::Cassandra:
    case DatabaseKind::ScyllaDb:
    case DatabaseKind::IoTDb:
    case DatabaseKind::Tdengine:
    case DatabaseKind::Ignite3:
    case DatabaseKind::Kafka:
    case DatabaseKind::ZooKeeper:
    case DatabaseKind::MongoDb:
    case DatabaseKind::DocumentDb:
    case DatabaseKind::CosmosDb:
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey:
    case DatabaseKind::AliyunTair:
    case DatabaseKind::Dragonfly:
    case DatabaseKind::Garnet:
    case DatabaseKind::FalkorDb:
    case DatabaseKind::Kvrocks:
        return DriverCrashRisk::HighNativeLibrary;

    case DatabaseKind::PostgreSQL:
    case DatabaseKind::MySQL:
    case DatabaseKind::MariaDB:
    case DatabaseKind::TiDB:
    case DatabaseKind::OceanBase:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::OpenGauss:
    case DatabaseKind::Dolt:
    case DatabaseKind::Doltgres:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::CustomPostgres:
        return DriverCrashRisk::Moderate;

    default:
        return DriverCrashRisk::Low;
    }
}

DriverIsolationDescriptor describeDriverIsolation(const ConnectionProfile &profile) noexcept {
    DriverIsolationDescriptor out;
    out.driver = profile.driver;
    out.risk = classifyNativeDriverRisk(profile.driver);

    try {
        const auto host = activeNativeDriverIsolationHost();
        const bool supported = host && host->supports(profile.driver);
        const bool outOfProc = supported && host->isOutOfProcess();
        out.effectiveMode = outOfProc ? DriverIsolationMode::OutOfProcess : DriverIsolationMode::InProcess;
        out.outOfProcessImplemented = outOfProc;
        out.hostId = supported ? host->hostId() : QStringLiteral("in-process");
        out.policyNote = outOfProc ? QStringLiteral("out-of-process-host") : QStringLiteral("in-process-default");
    } catch (...) {
        out.effectiveMode = DriverIsolationMode::InProcess;
        out.outOfProcessImplemented = false;
        out.hostId = QStringLiteral("in-process");
        out.policyNote = QStringLiteral("in-process-default");
    }
    return out;
}

std::shared_ptr<NativeDriverIsolationHost> activeNativeDriverIsolationHost() {
    QMutexLocker lock(&isolationHostMutex());
    return customIsolationHostStorage() ? customIsolationHostStorage() : defaultInProcessHost();
}

void registerNativeDriverIsolationHost(std::shared_ptr<NativeDriverIsolationHost> host) {
    QMutexLocker lock(&isolationHostMutex());
    customIsolationHostStorage() = std::move(host);
}

void resetNativeDriverIsolationHost() {
    QMutexLocker lock(&isolationHostMutex());
    customIsolationHostStorage().reset();
}

std::unique_ptr<Database> openNativeDriverWithIsolationSeam(
    const ConnectionProfile &profile,
    const std::function<std::unique_ptr<Database>()> &inProcessFactory) {
    const auto host = activeNativeDriverIsolationHost();
    if (host && host->supports(profile.driver))
        return host->openSession(profile, inProcessFactory);
    return inProcessFactory ? inProcessFactory() : nullptr;
}

} // namespace quesail
