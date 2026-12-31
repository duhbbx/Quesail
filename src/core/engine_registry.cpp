// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/engine_registry.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <functional>

static void initQuesailEnginesResource() {
    Q_INIT_RESOURCE(engines);
}

namespace quesail {
namespace {

void applyCapabilitiesOverride(const QJsonObject &capsObj, EngineCapabilities &caps) {
    if (capsObj.contains(QStringLiteral("transactions")))
        caps.transactions = capsObj.value(QStringLiteral("transactions")).toBool(caps.transactions);
    if (capsObj.contains(QStringLiteral("storageUsage")))
        caps.storageUsage = capsObj.value(QStringLiteral("storageUsage")).toBool(caps.storageUsage);
    if (capsObj.contains(QStringLiteral("catalogDdl")))
        caps.catalogDdl = capsObj.value(QStringLiteral("catalogDdl")).toBool(caps.catalogDdl);
    if (capsObj.contains(QStringLiteral("typedPgwire")))
        caps.typedPgwire = capsObj.value(QStringLiteral("typedPgwire")).toBool(caps.typedPgwire);
    if (capsObj.contains(QStringLiteral("gaussCatalog")))
        caps.gaussCatalog = capsObj.value(QStringLiteral("gaussCatalog")).toBool(caps.gaussCatalog);
    if (capsObj.contains(QStringLiteral("renamedCatalog")))
        caps.renamedCatalog = capsObj.value(QStringLiteral("renamedCatalog")).toBool(caps.renamedCatalog);
    if (capsObj.contains(QStringLiteral("distributed")))
        caps.distributed = capsObj.value(QStringLiteral("distributed")).toBool(caps.distributed);
    if (capsObj.contains(QStringLiteral("tableDesignJdbc")))
        caps.tableDesignJdbc = capsObj.value(QStringLiteral("tableDesignJdbc")).toBool(caps.tableDesignJdbc);
    if (capsObj.contains(QStringLiteral("supportsSchemas")))
        caps.supportsSchemas = capsObj.value(QStringLiteral("supportsSchemas")).toBool(caps.supportsSchemas);
    if (capsObj.contains(QStringLiteral("supportsSequences")))
        caps.supportsSequences = capsObj.value(QStringLiteral("supportsSequences")).toBool(caps.supportsSequences);
    if (capsObj.contains(QStringLiteral("supportsExplain")))
        caps.supportsExplain = capsObj.value(QStringLiteral("supportsExplain")).toBool(caps.supportsExplain);
    if (capsObj.contains(QStringLiteral("supportsTransactionalDdl")))
        caps.supportsTransactionalDdl = capsObj.value(QStringLiteral("supportsTransactionalDdl")).toBool(caps.supportsTransactionalDdl);
    if (capsObj.contains(QStringLiteral("supportsReturning")))
        caps.supportsReturning = capsObj.value(QStringLiteral("supportsReturning")).toBool(caps.supportsReturning);
    if (capsObj.contains(QStringLiteral("supportsSavepoints")))
        caps.supportsSavepoints = capsObj.value(QStringLiteral("supportsSavepoints")).toBool(caps.supportsSavepoints);
    if (capsObj.contains(QStringLiteral("statementErrorAbortsTransaction")))
        caps.statementErrorAbortsTransaction = capsObj.value(QStringLiteral("statementErrorAbortsTransaction")).toBool(caps.statementErrorAbortsTransaction);
    if (capsObj.contains(QStringLiteral("supportsReleaseSavepoint")))
        caps.supportsReleaseSavepoint = capsObj.value(QStringLiteral("supportsReleaseSavepoint")).toBool(caps.supportsReleaseSavepoint);
    if (capsObj.contains(QStringLiteral("isNoSql")))
        caps.isNoSql = capsObj.value(QStringLiteral("isNoSql")).toBool(caps.isNoSql);
    if (capsObj.contains(QStringLiteral("isSearchEngine")))
        caps.isSearchEngine = capsObj.value(QStringLiteral("isSearchEngine")).toBool(caps.isSearchEngine);
    if (capsObj.contains(QStringLiteral("isMessageQueue")))
        caps.isMessageQueue = capsObj.value(QStringLiteral("isMessageQueue")).toBool(caps.isMessageQueue);
    if (capsObj.contains(QStringLiteral("isTimeSeries")))
        caps.isTimeSeries = capsObj.value(QStringLiteral("isTimeSeries")).toBool(caps.isTimeSeries);
    if (capsObj.contains(QStringLiteral("isGraphDb")))
        caps.isGraphDb = capsObj.value(QStringLiteral("isGraphDb")).toBool(caps.isGraphDb);
}

void setError(QString *errorOut, const QString &message) {
    if (errorOut)
        *errorOut = message;
}

} // namespace

const EngineRegistry &EngineRegistry::instance() {
    static EngineRegistry registry = [] {
        initQuesailEnginesResource();
        EngineRegistry r;
        const QStringList packs{
            QStringLiteral(":/engines/postgres_family.json"),
            QStringLiteral(":/engines/mysql_family.json"),
            QStringLiteral(":/engines/oracle_family.json"),
            QStringLiteral(":/engines/core_sql_family.json"),
            QStringLiteral(":/engines/redis_family.json"),
            QStringLiteral(":/engines/nosql_extended_family.json"),
        };
        for (int i = 0; i < int(packs.size()); ++i) {
            QString err;
            if (!r.loadManifestResource(packs.at(i), &err))
                r.loadErrors_.append(err);
        }
        return r;
    }();
    return registry;
}

bool EngineRegistry::loadManifestJson(const QByteArray &jsonBytes, QString *errorOut) {
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        setError(errorOut, QStringLiteral("Invalid engine manifest JSON: %1").arg(parseError.errorString()));
        return false;
    }
    const QJsonObject root = doc.object();
    const QJsonValue enginesValue = root.value(QStringLiteral("engines"));
    if (!enginesValue.isArray()) {
        setError(errorOut, QStringLiteral("Engine manifest JSON must contain an 'engines' array."));
        return false;
    }
    const QString packFamily = root.value(QStringLiteral("family")).toString().trimmed();
    const QJsonArray enginesArray = enginesValue.toArray();

    QStringList packOrder;
    QHash<QString, QJsonObject> rawByKey;
    for (int i = 0; i < int(enginesArray.size()); ++i) {
        const QJsonValue item = enginesArray.at(i);
        if (!item.isObject()) {
            setError(errorOut, QStringLiteral("Engine manifest entry at index %1 must be an object.").arg(i));
            return false;
        }
        const QJsonObject obj = item.toObject();
        const QString key = obj.value(QStringLiteral("key")).toString().trimmed();
        if (key.isEmpty()) {
            setError(errorOut, QStringLiteral("Engine manifest entry at index %1 is missing 'key'.").arg(i));
            return false;
        }
        if (rawByKey.contains(key)) {
            setError(errorOut, QStringLiteral("Duplicate engine key in manifest pack: %1").arg(key));
            return false;
        }
        packOrder.append(key);
        rawByKey.insert(key, obj);
    }

    QHash<QString, EngineManifest> resolved;
    QSet<QString> visiting;
    QString resolveErr;

    std::function<bool(const QString &, EngineManifest *)> resolveKey =
        [&](const QString &key, EngineManifest *out) -> bool {
        if (resolved.contains(key)) {
            if (out)
                *out = resolved.value(key);
            return true;
        }
        if (!rawByKey.contains(key)) {
            if (byKey_.contains(key)) {
                if (out)
                    *out = byKey_.value(key);
                return true;
            }
            resolveErr = QStringLiteral("Missing parent engine manifest: %1").arg(key);
            return false;
        }
        if (visiting.contains(key)) {
            resolveErr = QStringLiteral("Engine manifest inheritance cycle involving: %1").arg(key);
            return false;
        }

        visiting.insert(key);
        const QJsonObject obj = rawByKey.value(key);
        EngineManifest manifest;
        const QString inherits = obj.value(QStringLiteral("inherits")).toString().trimmed();
        if (!inherits.isEmpty()) {
            if (!resolveKey(inherits, &manifest)) {
                visiting.remove(key);
                return false;
            }
        }
        visiting.remove(key);

        manifest.key = key;
        manifest.inherits = inherits;
        const bool isAbstract = obj.value(QStringLiteral("abstract")).toBool(false);
        manifest.kind = databaseKindFromKey(key);
        if (!isAbstract && manifest.kind == DatabaseKind::Unknown) {
            resolveErr = QStringLiteral("Unknown database kind key in manifest: %1").arg(key);
            return false;
        }

        if (obj.contains(QStringLiteral("family")))
            manifest.family = obj.value(QStringLiteral("family")).toString().trimmed();
        else if (manifest.family.isEmpty())
            manifest.family = packFamily;

        if (obj.contains(QStringLiteral("protocol")))
            manifest.protocol = obj.value(QStringLiteral("protocol")).toString().trimmed();
        if (obj.contains(QStringLiteral("dialect")))
            manifest.dialect = obj.value(QStringLiteral("dialect")).toString().trimmed();
        if (obj.contains(QStringLiteral("scopeMode")))
            manifest.scopeMode = obj.value(QStringLiteral("scopeMode")).toString().trimmed();
        if (obj.contains(QStringLiteral("upsertStyle")))
            manifest.upsertStyle = obj.value(QStringLiteral("upsertStyle")).toString().trimmed();
        if (obj.contains(QStringLiteral("dummyFromClause")))
            manifest.dummyFromClause = obj.value(QStringLiteral("dummyFromClause")).toString();
        if (obj.contains(QStringLiteral("identifierQuoteOpen")))
            manifest.identifierQuoteOpen = obj.value(QStringLiteral("identifierQuoteOpen")).toString();
        if (obj.contains(QStringLiteral("identifierQuoteClose")))
            manifest.identifierQuoteClose = obj.value(QStringLiteral("identifierQuoteClose")).toString();
        if (obj.contains(QStringLiteral("paginationStyle")))
            manifest.paginationStyle = obj.value(QStringLiteral("paginationStyle")).toString().trimmed();
        if (obj.contains(QStringLiteral("defaultSchema")))
            manifest.defaultSchema = obj.value(QStringLiteral("defaultSchema")).toString().trimmed();
        if (obj.contains(QStringLiteral("uriScheme")))
            manifest.uriScheme = obj.value(QStringLiteral("uriScheme")).toString().trimmed();
        if (obj.contains(QStringLiteral("savepointStyle")))
            manifest.savepointStyle = obj.value(QStringLiteral("savepointStyle")).toString().trimmed();
        if (obj.contains(QStringLiteral("defaultPort")))
            manifest.defaultPort = obj.value(QStringLiteral("defaultPort")).toInt(manifest.defaultPort);
        if (obj.contains(QStringLiteral("capabilities")) && obj.value(QStringLiteral("capabilities")).isObject())
            applyCapabilitiesOverride(obj.value(QStringLiteral("capabilities")).toObject(), manifest.capabilities);

        resolved.insert(key, manifest);
        if (out)
            *out = manifest;
        return true;
    };

    for (int i = 0; i < int(packOrder.size()); ++i) {
        if (!resolveKey(packOrder.at(i), nullptr)) {
            setError(errorOut, resolveErr);
            return false;
        }
    }

    // Commit atomically after the entire manifest pack validates cleanly.
    for (int i = 0; i < int(packOrder.size()); ++i) {
        const QString key = packOrder.at(i);
        const EngineManifest manifest = resolved.value(key);
        if (!byKey_.contains(key))
            order_.append(key);
        byKey_.insert(key, manifest);
        if (manifest.kind != DatabaseKind::Unknown)
            keyByKind_.insert(manifest.kind, key);
    }
    return true;
}

bool EngineRegistry::loadManifestResource(const QString &resourcePath, QString *errorOut) {
    QFile file(resourcePath);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(errorOut, QStringLiteral("Failed to open engine manifest resource: %1").arg(resourcePath));
        return false;
    }
    return loadManifestJson(file.readAll(), errorOut);
}

bool EngineRegistry::contains(DatabaseKind kind) const {
    return keyByKind_.contains(kind);
}

bool EngineRegistry::containsKey(const QString &key) const {
    return byKey_.contains(key);
}

int EngineRegistry::count() const {
    return int(byKey_.size());
}

std::optional<EngineManifest> EngineRegistry::find(DatabaseKind kind) const {
    const auto keyIt = keyByKind_.constFind(kind);
    if (keyIt == keyByKind_.constEnd())
        return std::nullopt;
    return findByKey(keyIt.value());
}

std::optional<EngineManifest> EngineRegistry::findByKey(const QString &key) const {
    const auto it = byKey_.constFind(key);
    if (it == byKey_.constEnd())
        return std::nullopt;
    return it.value();
}

QVector<EngineManifest> EngineRegistry::enginesInFamily(const QString &family) const {
    QVector<EngineManifest> out;
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byKey_.constFind(order_.at(i));
        if (it != byKey_.constEnd() && it.value().family == family)
            out.append(it.value());
    }
    return out;
}

QVector<EngineManifest> EngineRegistry::allEngines() const {
    QVector<EngineManifest> out;
    out.reserve(int(order_.size()));
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byKey_.constFind(order_.at(i));
        if (it != byKey_.constEnd())
            out.append(it.value());
    }
    return out;
}

QStringList EngineRegistry::families() const {
    QStringList out;
    for (int i = 0; i < int(order_.size()); ++i) {
        const auto it = byKey_.constFind(order_.at(i));
        if (it != byKey_.constEnd() && !it.value().family.isEmpty() && !out.contains(it.value().family))
            out.append(it.value().family);
    }
    return out;
}

int EngineRegistry::defaultPortFor(DatabaseKind kind, int fallback) const {
    const auto manifest = find(kind);
    if (manifest.has_value() && manifest->defaultPort > 0)
        return manifest->defaultPort;
    return fallback;
}

bool EngineRegistry::isInFamily(DatabaseKind kind, const QString &family) const {
    const auto manifest = find(kind);
    return manifest.has_value() && manifest->family == family;
}

QStringList EngineRegistry::loadErrors() const {
    return loadErrors_;
}

} // namespace quesail
