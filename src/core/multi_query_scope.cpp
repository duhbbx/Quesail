#include "quesail/multi_query.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <exception>

namespace quesail {
namespace {

bool isNamespaceSchemaKind(const QString &kind) {
    return kind == QLatin1String("schema") ||
           kind == QLatin1String("keyspace") ||
           kind == QLatin1String("dataset");
}

void appendUniqueNamespace(QVector<MultiQueryNamespaceEntry> &out,
                           QSet<QString> &seen,
                           const QString &database,
                           const QString &schema) {
    const QString key = database + QLatin1Char('\x1f') + schema;
    if (seen.contains(key))
        return;
    if (database.isEmpty() && schema.isEmpty())
        return;
    seen.insert(key);
    out.push_back({database, schema});
}

} // namespace

QString makeMultiQueryTargetId(const QString &profileId,
                               const QString &database,
                               const QString &schema) {
    if (database.isEmpty() && schema.isEmpty())
        return profileId;
    return QStringLiteral("%1::%2::%3").arg(profileId, database, schema);
}

QString multiQueryTargetNamespaceLabel(const QString &database, const QString &schema) {
    if (!database.isEmpty() && !schema.isEmpty())
        return database + QLatin1Char('.') + schema;
    return !database.isEmpty() ? database : schema;
}

QString multiQueryTargetDisplayName(const QString &profileName,
                                    const QString &database,
                                    const QString &schema) {
    const QString ns = multiQueryTargetNamespaceLabel(database, schema);
    if (ns.isEmpty())
        return profileName;
    return QStringLiteral("%1 · %2").arg(profileName, ns);
}

bool supportsMultiQueryInSessionDatabaseSwitch(DatabaseKind kind) {
    using K = DatabaseKind;
    return isMySqlFamily(kind) || isAnalyticalMySql(kind) ||
           kind == K::GoldenDb || kind == K::TdSql ||
           kind == K::SelectDb || kind == K::Dolt ||
           kind == K::ClickHouse || kind == K::SQLServer;
}

QString multiQuerySessionReuseKey(const ConnectionProfile &profile,
                                  const MultiQueryPreparedTarget &prepared,
                                  const MultiQueryOptions &options) {
    if (!options.reuseSessionPerConnection)
        return {};
    const bool effectiveReadOnly =
        profile.readOnly && !(!options.readOnlyGuard && prepared.readOnly && prepared.allowReadOnlyWriteOverride);
    const auto caps = multiQueryScopeCapabilities(profile.driver);
    if (caps.supportsDatabase && !supportsMultiQueryInSessionDatabaseSwitch(profile.driver)) {
        const QString effectiveDb = prepared.database.isEmpty() ? profile.database : prepared.database;
        return QStringLiteral("%1|ro=%2|db=%3")
            .arg(profile.id)
            .arg(effectiveReadOnly ? 1 : 0)
            .arg(effectiveDb);
    }
    return QStringLiteral("%1|ro=%2")
        .arg(profile.id)
        .arg(effectiveReadOnly ? 1 : 0);
}

bool matchesMultiQueryNamespacePattern(const QString &text, const QString &pattern) {
    const QString trimmed = pattern.trimmed();
    if (trimmed.isEmpty())
        return true;
    static const QRegularExpression kSplitRe(QStringLiteral("[,;\\s]+"));
    const QStringList tokens = trimmed.split(kSplitRe, Qt::SkipEmptyParts);
    if (tokens.isEmpty())
        return true;
    for (const QString &tok : tokens) {
        if (tok.contains(QLatin1Char('*')) || tok.contains(QLatin1Char('?'))) {
            const QRegularExpression wildRe(
                QRegularExpression::wildcardToRegularExpression(tok),
                QRegularExpression::CaseInsensitiveOption);
            if (wildRe.match(text).hasMatch())
                return true;
        } else if (text.contains(tok, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QVector<MultiQueryNamespaceEntry> extractMultiQueryNamespacesFromCatalog(
    DatabaseKind driver,
    const QVector<CatalogNode> &nodes,
    const QString &databaseFilter,
    bool wantSchemas) {
    QVector<MultiQueryNamespaceEntry> out;
    QSet<QString> seen;
    const auto caps = multiQueryScopeCapabilities(driver);

    for (const auto &node : nodes) {
        if (wantSchemas) {
            if (!isNamespaceSchemaKind(node.kind))
                continue;
            const QString schemaName = node.schema.isEmpty() ? node.name : node.schema;
            const QString dbName = !node.database.isEmpty() ? node.database : databaseFilter;
            if (!databaseFilter.isEmpty() && !node.database.isEmpty() &&
                node.database.compare(databaseFilter, Qt::CaseInsensitive) != 0) {
                continue;
            }
            appendUniqueNamespace(out, seen, dbName, schemaName);
        } else {
            if (node.kind == QLatin1String("database")) {
                const QString dbName = node.database.isEmpty() ? node.name : node.database;
                appendUniqueNamespace(out, seen, dbName, QString());
            } else if (!caps.supportsDatabase && caps.supportsSchema && isNamespaceSchemaKind(node.kind)) {
                const QString schemaName = node.schema.isEmpty() ? node.name : node.schema;
                appendUniqueNamespace(out, seen, QString(), schemaName);
            }
        }
    }
    return out;
}

MultiQueryNamespaceListResult listMultiQueryNamespaces(
    const ConnectionProfile &authenticatedProfile,
    const QString &databaseFilter,
    bool wantSchemas,
    const Cancellation &cancel) {
    MultiQueryNamespaceListResult result;
    const Cancellation effectiveCancel = cancel ? cancel : cancellation();
    if (effectiveCancel->load()) {
        result.cancelled = true;
        return result;
    }

    try {
        ConnectionProfile scopedProfile = authenticatedProfile;
        const auto caps = multiQueryScopeCapabilities(scopedProfile.driver);
        const QString targetDb = databaseFilter.trimmed();
        if (caps.supportsDatabase && !targetDb.isEmpty()) {
            if (isInterSystems(scopedProfile.driver)) {
                CatalogNode scopeNode;
                scopeNode.kind = QStringLiteral("database");
                scopeNode.database = targetDb;
                scopedProfile = scopeDatabase(scopedProfile, scopeNode);
            } else {
                scopedProfile.database = targetDb;
            }
        }

        auto db = connectDatabase(scopedProfile);
        if (!db) {
            result.error = quesail::trText(QStringLiteral("无法建立数据库连接。"));
            return result;
        }

        CatalogNode root;
        root.kind = QStringLiteral("connection");
        root.database = scopedProfile.database;
        const auto top = loadCatalog(*db, scopedProfile, root, effectiveCancel);
        if (effectiveCancel->load() || top.cancelled) {
            result.cancelled = true;
            return result;
        }
        if (!top.error.isEmpty()) {
            result.error = top.error;
            return result;
        }

        QSet<QString> seen;
        const auto appendNodes = [&](const QVector<CatalogNode> &nodes, const QString &dbCtx) {
            const auto extracted = extractMultiQueryNamespacesFromCatalog(
                scopedProfile.driver, nodes, dbCtx, wantSchemas);
            for (const auto &entry : extracted)
                appendUniqueNamespace(result.entries, seen, entry.database, entry.schema);
        };

        appendNodes(top.nodes, wantSchemas ? targetDb : QString());

        for (const auto &node : top.nodes) {
            if (effectiveCancel->load()) {
                result.cancelled = true;
                return result;
            }
            if ((wantSchemas && node.kind == QLatin1String("schemas")) ||
                (!wantSchemas && (node.kind == QLatin1String("databases") ||
                                  (!caps.supportsDatabase && caps.supportsSchema &&
                                   node.kind == QLatin1String("schemas"))))) {
                const auto nested = loadCatalog(*db, scopedProfile, node, effectiveCancel);
                if (effectiveCancel->load() || nested.cancelled) {
                    result.cancelled = true;
                    return result;
                }
                if (nested.error.isEmpty())
                    appendNodes(nested.nodes, wantSchemas ? targetDb : QString());
            }
        }

        if (wantSchemas && result.entries.isEmpty() && caps.supportsDatabase) {
            const QString chosenDb = !targetDb.isEmpty() ? targetDb : scopedProfile.database;
            const auto dbIt = std::find_if(top.nodes.cbegin(), top.nodes.cend(),
                                           [&chosenDb](const CatalogNode &n) {
                if (n.kind != QLatin1String("database"))
                    return false;
                const QString name = n.database.isEmpty() ? n.name : n.database;
                return chosenDb.isEmpty() || name.compare(chosenDb, Qt::CaseInsensitive) == 0;
            });
            if (dbIt != top.nodes.cend()) {
                const QString dbName = dbIt->database.isEmpty() ? dbIt->name : dbIt->database;
                const auto dbChildren = loadCatalog(*db, scopedProfile, *dbIt, effectiveCancel);
                if (effectiveCancel->load() || dbChildren.cancelled) {
                    result.cancelled = true;
                    return result;
                }
                if (dbChildren.error.isEmpty()) {
                    appendNodes(dbChildren.nodes, dbName);
                    for (const auto &child : dbChildren.nodes) {
                        if (child.kind != QLatin1String("schemas"))
                            continue;
                        const auto nested = loadCatalog(*db, scopedProfile, child, effectiveCancel);
                        if (effectiveCancel->load() || nested.cancelled) {
                            result.cancelled = true;
                            return result;
                        }
                        if (nested.error.isEmpty())
                            appendNodes(nested.nodes, dbName);
                    }
                }
            }
        }
    } catch (const std::exception &ex) {
        if (effectiveCancel->load())
            result.cancelled = true;
        else
            result.error = QString::fromUtf8(ex.what());
    } catch (...) {
        if (effectiveCancel->load())
            result.cancelled = true;
        else
            result.error = quesail::trText(QStringLiteral("读取库/Schema 列表时发生未知异常。"));
    }
    return result;
}

QJsonObject serializeMultiQueryPreset(const MultiQueryPreset &preset) {
    QJsonObject optObj;
    optObj.insert(QStringLiteral("sourceDialect"), databaseKindKey(preset.options.sourceDialect));
    optObj.insert(QStringLiteral("autoConvertHeterogeneous"), preset.options.autoConvertHeterogeneous);
    optObj.insert(QStringLiteral("readOnlyGuard"), preset.options.readOnlyGuard);
    optObj.insert(QStringLiteral("allowDegradedConversion"), preset.options.allowDegradedConversion);
    optObj.insert(QStringLiteral("perTargetTransaction"), preset.options.perTargetTransaction);
    optObj.insert(QStringLiteral("failurePolicy"),
                  preset.options.failurePolicy == MultiQueryFailurePolicy::FailFast
                      ? QStringLiteral("fail_fast")
                      : QStringLiteral("continue"));
    optObj.insert(QStringLiteral("maxConcurrency"), preset.options.maxConcurrency);
    optObj.insert(QStringLiteral("maxConcurrencyPerConnection"), preset.options.maxConcurrencyPerConnection);
    optObj.insert(QStringLiteral("reuseSessionPerConnection"), preset.options.reuseSessionPerConnection);
    optObj.insert(QStringLiteral("maxRowsPerTarget"), preset.options.maxRowsPerTarget);
    optObj.insert(QStringLiteral("caseInsensitiveColumnMerge"), preset.options.caseInsensitiveColumnMerge);

    QJsonArray targetArray;
    for (const auto &t : preset.targets) {
        QJsonObject obj;
        obj.insert(QStringLiteral("targetId"), t.targetId);
        obj.insert(QStringLiteral("profileId"), t.profileId);
        obj.insert(QStringLiteral("profileName"), t.profileName);
        obj.insert(QStringLiteral("driver"), databaseKindKey(t.driver));
        obj.insert(QStringLiteral("database"), t.database);
        obj.insert(QStringLiteral("schema"), t.schema);
        obj.insert(QStringLiteral("enabled"), t.enabled);
        obj.insert(QStringLiteral("allowReadOnlyWriteOverride"), t.allowReadOnlyWriteOverride);
        obj.insert(QStringLiteral("sqlMode"), static_cast<int>(t.sqlMode));
        obj.insert(QStringLiteral("customSql"), t.customSql);
        obj.insert(QStringLiteral("timeoutMs"), t.timeoutMs);
        targetArray.append(obj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("id"), preset.id.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : preset.id);
    root.insert(QStringLiteral("name"), preset.name);
    root.insert(QStringLiteral("masterSql"), preset.masterSql);
    root.insert(QStringLiteral("options"), optObj);
    root.insert(QStringLiteral("targets"), targetArray);
    return root;
}

MultiQueryPreset parseMultiQueryPreset(const QJsonObject &obj, QString *error) {
    MultiQueryPreset preset;
    preset.id = obj.value(QStringLiteral("id")).toString();
    preset.name = obj.value(QStringLiteral("name")).toString().trimmed();
    if (preset.name.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("方案名称不能为空。"));
        return {};
    }
    preset.masterSql = obj.value(QStringLiteral("masterSql")).toString();

    const QJsonObject optObj = obj.value(QStringLiteral("options")).toObject();
    if (!optObj.value(QStringLiteral("sourceDialect")).toString().isEmpty())
        preset.options.sourceDialect = databaseKindFromKey(optObj.value(QStringLiteral("sourceDialect")).toString());
    preset.options.autoConvertHeterogeneous = optObj.value(QStringLiteral("autoConvertHeterogeneous")).toBool(true);
    preset.options.readOnlyGuard = optObj.value(QStringLiteral("readOnlyGuard")).toBool(true);
    preset.options.allowDegradedConversion = optObj.value(QStringLiteral("allowDegradedConversion")).toBool(false);
    preset.options.perTargetTransaction = optObj.value(QStringLiteral("perTargetTransaction")).toBool(false);
    preset.options.failurePolicy = optObj.value(QStringLiteral("failurePolicy")).toString() == QLatin1String("fail_fast")
        ? MultiQueryFailurePolicy::FailFast
        : MultiQueryFailurePolicy::ContinueOnError;
    preset.options.maxConcurrency = qBound(1, optObj.value(QStringLiteral("maxConcurrency")).toInt(4), 16);
    preset.options.maxConcurrencyPerConnection =
        qBound(1, optObj.value(QStringLiteral("maxConcurrencyPerConnection")).toInt(2), 16);
    preset.options.reuseSessionPerConnection =
        optObj.value(QStringLiteral("reuseSessionPerConnection")).toBool(true);
    preset.options.maxRowsPerTarget = qBound(10, optObj.value(QStringLiteral("maxRowsPerTarget")).toInt(1000), 100000);
    preset.options.caseInsensitiveColumnMerge = optObj.value(QStringLiteral("caseInsensitiveColumnMerge")).toBool(true);

    const QJsonArray targetArray = obj.value(QStringLiteral("targets")).toArray();
    for (const auto &entry : targetArray) {
        const QJsonObject to = entry.toObject();
        MultiQueryTargetSpec spec;
        spec.targetId = to.value(QStringLiteral("targetId")).toString();
        spec.profileId = to.value(QStringLiteral("profileId")).toString();
        spec.profileName = to.value(QStringLiteral("profileName")).toString();
        spec.driver = databaseKindFromKey(to.value(QStringLiteral("driver")).toString());
        spec.database = to.value(QStringLiteral("database")).toString();
        spec.schema = to.value(QStringLiteral("schema")).toString();
        spec.enabled = to.value(QStringLiteral("enabled")).toBool(true);
        spec.allowReadOnlyWriteOverride = to.value(QStringLiteral("allowReadOnlyWriteOverride")).toBool(false);
        const int modeInt = to.value(QStringLiteral("sqlMode")).toInt(static_cast<int>(MultiQuerySqlMode::AutoConvert));
        if (modeInt >= 0 && modeInt <= static_cast<int>(MultiQuerySqlMode::CustomOverride))
            spec.sqlMode = static_cast<MultiQuerySqlMode>(modeInt);
        spec.customSql = to.value(QStringLiteral("customSql")).toString();
        spec.timeoutMs = qBound(1000, to.value(QStringLiteral("timeoutMs")).toInt(30000), 600000);
        if (!spec.profileId.isEmpty())
            preset.targets.push_back(spec);
    }
    return preset;
}

QJsonArray serializeMultiQueryPresets(const QVector<MultiQueryPreset> &presets) {
    QJsonArray array;
    for (const auto &p : presets)
        array.append(serializeMultiQueryPreset(p));
    return array;
}

QVector<MultiQueryPreset> parseMultiQueryPresets(const QJsonArray &array) {
    QVector<MultiQueryPreset> out;
    for (const auto &val : array) {
        if (!val.isObject())
            continue;
        QString err;
        MultiQueryPreset p = parseMultiQueryPreset(val.toObject(), &err);
        if (err.isEmpty() && !p.name.isEmpty())
            out.push_back(p);
    }
    return out;
}

QVector<MultiQueryPreset> loadMultiQueryPresetsFile(const QString &path, QString *error) {
    QFile file(path);
    if (!file.exists())
        return {};
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isArray()) {
        if (error)
            *error = quesail::trText(QStringLiteral("多连接 SQL 方案文件格式无效。"));
        return {};
    }
    return parseMultiQueryPresets(doc.array());
}

bool saveMultiQueryPresetsFile(const QString &path,
                               const QVector<MultiQueryPreset> &presets,
                               QString *error) {
    const QFileInfo info(path);
    QDir().mkpath(info.absolutePath());
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = out.errorString();
        return false;
    }
    const QJsonDocument doc(serializeMultiQueryPresets(presets));
    out.write(doc.toJson(QJsonDocument::Indented));
    if (!out.commit()) {
        if (error)
            *error = out.errorString();
        return false;
    }
    return true;
}

} // namespace quesail
