// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "driver_host_protocol.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_plugin_abi.hpp"
#include "quesail/driver_plugin_registry.hpp"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUuid>

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

namespace {

using namespace quesail;
using namespace quesail::driver_host_protocol;

struct HostedSession {
    std::unique_ptr<Database> db;
    QString password;
};

void writeReply(const QJsonObject &obj) {
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    std::cout.write(bytes.constData(), std::streamsize(bytes.size()));
    std::cout.put('\n');
    std::cout.flush();
}

QJsonObject errorReply(const QString &id, const QString &message, const QString &secret = {}) {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("ok"), false);
    obj.insert(QStringLiteral("error"), redactSecret(message, secret));
    return obj;
}

QJsonObject okReply(const QString &id, QJsonObject body = {}) {
    body.insert(QStringLiteral("id"), id);
    body.insert(QStringLiteral("ok"), true);
    return body;
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("quesail-driver-host"));

    const QStringList args = app.arguments();
    for (int i = 1; i < int(args.size()); ++i) {
        if (args.at(i) == QLatin1String("--plugin-dir") && i + 1 < int(args.size())) {
            DriverPluginRegistry::instance().registerSearchDirectory(args.at(i + 1));
            ++i;
        }
    }

    QHash<QString, std::shared_ptr<HostedSession>> sessions;
    const bool simulateCrashOnExecute =
        qEnvironmentVariableIntValue("QUESAIL_DRIVER_HOST_TEST_CRASH_ON_EXECUTE") != 0;

    std::string rawLine;
    while (std::getline(std::cin, rawLine)) {
        const QByteArray trimmed = QByteArray::fromStdString(rawLine).trimmed();
        if (trimmed.isEmpty())
            continue;

        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            writeReply(errorReply({}, QStringLiteral("Invalid JSON request: %1").arg(parseErr.errorString())));
            continue;
        }

        const QJsonObject req = doc.object();
        const QString id = req.value(QStringLiteral("id")).toString();
        const QString method = req.value(QStringLiteral("method")).toString();
        const QJsonObject params = req.value(QStringLiteral("params")).toObject();

        try {
            if (method == QLatin1String("host.ping")) {
                auto &reg = DriverPluginRegistry::instance();
                reg.discoverManifests();
                QJsonObject body;
                body.insert(QStringLiteral("pid"), QString::number(QCoreApplication::applicationPid()));
                body.insert(QStringLiteral("abiVersion"), int(QUESAIL_DRIVER_PLUGIN_ABI_VERSION));
                QJsonArray loaded;
                for (const QString &pid : reg.loadedPluginIds())
                    loaded.append(pid);
                body.insert(QStringLiteral("loadedPlugins"), loaded);
                QJsonArray avail;
                for (const auto &m : reg.availablePlugins())
                    avail.append(m.pluginId);
                body.insert(QStringLiteral("availablePlugins"), avail);
                writeReply(okReply(id, body));
            } else if (method == QLatin1String("host.open")) {
                const ConnectionProfile profile =
                    decodeProfile(params.value(QStringLiteral("profile")).toObject());
                std::unique_ptr<Database> db;
                QString pluginErr;
                if (DriverPluginRegistry::instance().supports(profile.driver))
                    db = DriverPluginRegistry::instance().createDatabase(profile, &pluginErr);
                if (!db)
                    db = connectDatabase(profile);

                auto session = std::make_shared<HostedSession>();
                session->password = profile.password;
                QString version;
                try {
                    version = db->serverVersion();
                } catch (...) {
                    version.clear();
                }
                session->db = std::move(db);
                const QString sid = QUuid::createUuid().toString(QUuid::WithoutBraces);
                sessions.insert(sid, session);

                QJsonObject body;
                body.insert(QStringLiteral("sessionId"), sid);
                body.insert(QStringLiteral("pid"), QString::number(QCoreApplication::applicationPid()));
                body.insert(QStringLiteral("serverVersion"), version);
                writeReply(okReply(id, body));
            } else if (method == QLatin1String("host.tables")) {
                const QString sid = params.value(QStringLiteral("sessionId")).toString();
                const auto it = sessions.constFind(sid);
                if (it == sessions.constEnd()) {
                    writeReply(errorReply(id, QStringLiteral("Unknown sessionId")));
                    continue;
                }
                QJsonArray arr;
                for (const QString &t : it.value()->db->tables())
                    arr.append(t);
                QJsonObject body;
                body.insert(QStringLiteral("tables"), arr);
                writeReply(okReply(id, body));
            } else if (method == QLatin1String("host.execute")) {
                if (simulateCrashOnExecute) {
                    std::fflush(nullptr);
                    std::abort();
                }
                const QString sid = params.value(QStringLiteral("sessionId")).toString();
                const auto it = sessions.constFind(sid);
                if (it == sessions.constEnd()) {
                    writeReply(errorReply(id, QStringLiteral("Unknown sessionId")));
                    continue;
                }
                const QString sql = params.value(QStringLiteral("sql")).toString();
                const QueryLimits limits = decodeLimits(params.value(QStringLiteral("limits")).toObject());
                const bool defMode = params.value(QStringLiteral("definitionMode")).toBool(false);
                const QJsonArray jparams = params.value(QStringLiteral("params")).toArray();
                QVector<QVariant> bound;
                bound.reserve(int(jparams.size()));
                for (int i = 0; i < int(jparams.size()); ++i)
                    bound.push_back(decodeVariant(jparams.at(i)));

                const auto cancel = cancellation();
                QueryResult res;
                if (defMode)
                    res = it.value()->db->executeDefinition(sql, limits, cancel, bound);
                else if (bound.isEmpty())
                    res = it.value()->db->execute(sql, limits, cancel);
                else
                    res = it.value()->db->executeBound(sql, bound, limits, cancel);

                res.error = redactSecret(res.error, it.value()->password);
                QJsonObject body;
                body.insert(QStringLiteral("result"), encodeQueryResult(res));
                writeReply(okReply(id, body));
            } else if (method == QLatin1String("host.transaction")) {
                const QString sid = params.value(QStringLiteral("sessionId")).toString();
                const auto it = sessions.constFind(sid);
                if (it == sessions.constEnd()) {
                    writeReply(errorReply(id, QStringLiteral("Unknown sessionId")));
                    continue;
                }
                const auto action = static_cast<TransactionAction>(
                    params.value(QStringLiteral("action")).toInt(0));
                const QueryResult res = it.value()->db->transaction(action, cancellation());
                QJsonObject body;
                body.insert(QStringLiteral("result"), encodeQueryResult(res));
                writeReply(okReply(id, body));
            } else if (method == QLatin1String("host.healthy")) {
                const QString sid = params.value(QStringLiteral("sessionId")).toString();
                const auto it = sessions.constFind(sid);
                if (it == sessions.constEnd()) {
                    writeReply(errorReply(id, QStringLiteral("Unknown sessionId")));
                    continue;
                }
                QJsonObject body;
                body.insert(QStringLiteral("healthy"), it.value()->db->healthy());
                writeReply(okReply(id, body));
            } else if (method == QLatin1String("host.close")) {
                sessions.clear();
                writeReply(okReply(id));
                break;
            } else {
                writeReply(errorReply(id, QStringLiteral("Unknown method: %1").arg(method)));
            }
        } catch (const std::exception &e) {
            const QString sid = params.value(QStringLiteral("sessionId")).toString();
            const QString secret = sessions.contains(sid)
                ? sessions.value(sid)->password
                : params.value(QStringLiteral("profile")).toObject().value(QStringLiteral("password")).toString();
            writeReply(errorReply(id, QString::fromUtf8(e.what()), secret));
        }
    }

    sessions.clear();
    return 0;
}
