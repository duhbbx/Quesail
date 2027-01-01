#include "quesail/compare_runtime.hpp"
#include "quesail/migration_runtime.hpp"
#include "quesail/version.hpp"
#include "quesail/worker_protocol.hpp"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QSocketNotifier>
#include <QTextStream>

#include <csignal>
#include <cstdio>

#ifndef Q_OS_WIN
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

#ifndef Q_OS_WIN
int gSignalFd[2] = {-1, -1};

void handleUnixShutdownSignal(int) {
    const char sigByte = 1;
    if (gSignalFd[0] >= 0) {
        const ssize_t ignored = ::write(gSignalFd[0], &sigByte, sizeof(sigByte));
        Q_UNUSED(ignored);
    }
}
#endif

bool parsePositiveIntOption(const QCommandLineParser &parser,
                            const QCommandLineOption &option,
                            int fallback,
                            int minVal,
                            int maxVal,
                            int &out,
                            QString *error) {
    if (!parser.isSet(option)) {
        out = fallback;
        return true;
    }
    bool ok = false;
    const int val = parser.value(option).trimmed().toInt(&ok);
    if (!ok || val < minVal || val > maxVal) {
        if (error) {
            *error = QStringLiteral("invalid value for --%1: expected integer in [%2, %3]")
                         .arg(option.names().last())
                         .arg(minVal)
                         .arg(maxVal);
        }
        return false;
    }
    out = val;
    return true;
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("quesail-worker"));
    QCoreApplication::setApplicationVersion(quesail::versionString());

#ifndef Q_OS_WIN
    std::signal(SIGPIPE, SIG_IGN);
#endif

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Quesail resident JSON-RPC 2.0 execution worker"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QString envSocket = qEnvironmentVariable("QUESAIL_WORKER_SOCKET").trimmed();
    const QString defaultSocket = envSocket.isEmpty()
        ? QStringLiteral("/tmp/quesail-worker.sock")
        : envSocket;

    const QCommandLineOption socketOption(
        QStringList{QStringLiteral("s"), QStringLiteral("socket")},
        QStringLiteral("Unix domain socket path to listen on"),
        QStringLiteral("path"),
        defaultSocket);
    const QCommandLineOption fastWorkersOption(
        QStringLiteral("fast-workers"),
        QStringLiteral("Fast-lane worker thread count (default 8)"),
        QStringLiteral("n"),
        QStringLiteral("8"));
    const QCommandLineOption queryWorkersOption(
        QStringLiteral("query-workers"),
        QStringLiteral("Query/diagnostics-lane worker thread count (default 32)"),
        QStringLiteral("n"),
        QStringLiteral("32"));
    const QCommandLineOption poolIdleOption(
        QStringLiteral("pool-idle-sec"),
        QStringLiteral("Database session pool idle eviction timeout in seconds (default 300)"),
        QStringLiteral("n"),
        QStringLiteral("300"));
    const QCommandLineOption maxPoolOption(
        QStringLiteral("max-pool-connections"),
        QStringLiteral("Maximum pooled database sessions (default 64)"),
        QStringLiteral("n"),
        QStringLiteral("64"));

    parser.addOption(socketOption);
    parser.addOption(fastWorkersOption);
    parser.addOption(queryWorkersOption);
    parser.addOption(poolIdleOption);
    parser.addOption(maxPoolOption);
    parser.process(app);

    quesail::WorkerServerConfig config;
    config.socketPath = parser.value(socketOption).trimmed();
    if (config.socketPath.isEmpty()) {
        std::fprintf(stderr, "quesail-worker: --socket path must not be empty\n");
        return 2;
    }

    QString optErr;
    if (!parsePositiveIntOption(parser, fastWorkersOption, 8, 1, 128, config.fastWorkers, &optErr) ||
        !parsePositiveIntOption(parser, queryWorkersOption, 32, 1, 256, config.queryWorkers, &optErr) ||
        !parsePositiveIntOption(parser, poolIdleOption, 300, 1, 86400, config.poolIdleSeconds, &optErr) ||
        !parsePositiveIntOption(parser, maxPoolOption, 64, 1, 1024, config.maxPoolConnections, &optErr)) {
        std::fprintf(stderr, "quesail-worker: %s\n", qPrintable(optErr));
        return 2;
    }

    quesail::installMigrationRuntimeHooks();
    quesail::installCompareRuntimeHooks();
    quesail::WorkerRpcServer server(config);
    QString startError;
    if (!server.start(&startError)) {
        std::fprintf(stderr, "quesail-worker: failed to listen on %s: %s\n",
                     qPrintable(config.socketPath),
                     qPrintable(startError));
        return 1;
    }

#ifndef Q_OS_WIN
    QSocketNotifier *signalNotifier = nullptr;
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, gSignalFd) == 0) {
        signalNotifier = new QSocketNotifier(gSignalFd[1], QSocketNotifier::Read, &app);
        QObject::connect(signalNotifier, &QSocketNotifier::activated, &app, [&](int) {
            signalNotifier->setEnabled(false);
            char buf[32];
            const ssize_t ignored = ::read(gSignalFd[1], buf, sizeof(buf));
            Q_UNUSED(ignored);
            server.stop();
            app.quit();
        });

        struct sigaction sa{};
        sa.sa_handler = handleUnixShutdownSignal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        ::sigaction(SIGINT, &sa, nullptr);
        ::sigaction(SIGTERM, &sa, nullptr);
    }
#endif

    QObject::connect(&app, &QCoreApplication::aboutToQuit, &server, &quesail::WorkerRpcServer::stop);

    std::fprintf(stderr,
                 "quesail-worker %s listening on %s (fastWorkers=%d queryWorkers=%d poolIdleSec=%d)\n",
                 quesail::versionCString(),
                 qPrintable(config.socketPath),
                 config.fastWorkers,
                 config.queryWorkers,
                 config.poolIdleSeconds);
    std::fflush(stderr);

    const int rc = app.exec();
    server.stop();

#ifndef Q_OS_WIN
    if (gSignalFd[0] >= 0) {
        ::close(gSignalFd[0]);
        gSignalFd[0] = -1;
    }
    if (gSignalFd[1] >= 0) {
        ::close(gSignalFd[1]);
        gSignalFd[1] = -1;
    }
#endif
    return rc;
}
