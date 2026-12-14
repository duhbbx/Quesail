#include "quesail/document_commands.hpp"
#include "quesail/catalog.hpp"
#include "quesail/types.hpp"
#include <QJsonDocument>
#include <QJsonArray>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <QVariant>
#include <cmath>

namespace quesail {
namespace {
QString jsonValue(const QJsonValue& value) {
    const auto encoded = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(encoded.mid(1, encoded.size() - 2));
}
}
DocumentCommand parseDocumentCommand(const QString& text) {
    DocumentCommand out;
    if (text.trimmed().isEmpty()) return out;
    QJsonParseError error;
    const auto bytes = text.toUtf8();
    const auto document = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError) {
        out.error = "MongoDB 命令 JSON 无效 · " + error.errorString();
        out.position = QString::fromUtf8(bytes.left(error.offset)).size();
        return out;
    }
    if (!document.isObject() || document.object().isEmpty()) {
        out.error = "请输入一个包含 MongoDB 命令名的 JSON 对象";
        return out;
    }
    static const QRegularExpression first(R"re(^\s*\{\s*("(?:[^"\\]|\\.)*")\s*:)re");
    const auto match = first.match(text);
    if (!match.hasMatch()) {
        out.error = "无法读取 MongoDB 命令名";
        return out;
    }
    const auto decoded = QJsonDocument::fromJson(QString("{\"key\":%1}").arg(match.captured(1)).toUtf8());
    out.name = decoded.object().value("key").toString();
    out.position = match.capturedStart(1);
    out.options = document.object();
    const auto command = out.options.value(out.name);
    const auto collectionCommands = QStringList{"find", "insert", "update", "delete", "count", "distinct",
                                               "listIndexes", "create", "drop", "createIndexes", "dropIndexes", "collMod"};
    if (out.name.isEmpty()) out.error = "MongoDB 命令名不能为空";
    else if (collectionCommands.contains(out.name) && (!command.isString() || command.toString().isEmpty()))
        out.error = out.name + " 需要集合名";
    else if (out.name == "aggregate" && !out.options.value("pipeline").isArray())
        out.error = "aggregate 的 pipeline 需要 JSON 数组";
    else if (out.name == "find" && out.options.contains("filter") && !out.options.value("filter").isObject())
        out.error = "find 的 filter 需要 JSON 对象";
    else if (out.name == "insert" && !out.options.value("documents").isArray())
        out.error = "insert 的 documents 需要 JSON 数组";
    else if (out.name == "update" && !out.options.value("updates").isArray())
        out.error = "update 的 updates 需要 JSON 数组";
    else if (out.name == "delete" && !out.options.value("deletes").isArray())
        out.error = "delete 的 deletes 需要 JSON 数组";
    else if (out.name == "createIndexes" && !out.options.value("indexes").isArray())
        out.error = "createIndexes 的 indexes 需要 JSON 数组";
    else if (out.name == "collMod" && out.options.contains("index") && !out.options.value("index").isObject())
        out.error = "collMod 的 index 需要 JSON 对象";
    return out;
}
bool isSystemMongoDatabase(const QString& name) {
    const auto lower = name.toCaseFolded();
    return lower == "admin" || lower == "config" || lower == "local";
}
bool isMongoAccountCommand(const QString& command) {
    static const QStringList commands{"usersInfo","rolesInfo","createUser","updateUser","dropUser","createRole","dropRole",
        "grantRolesToUser","revokeRolesFromUser","grantRolesToRole","revokeRolesFromRole",
        "grantPrivilegesToRole","revokePrivilegesFromRole"};
    return commands.contains(command);
}

bool supportsDocumentDbCommand(const QString& command) {
    static const QStringList commands{"ping","buildInfo","dbStats","collStats","find","aggregate","count","distinct","explain",
        "listDatabases","listCollections","listIndexes","create","drop","dropDatabase","createIndexes","dropIndexes",
        "collMod","insert","update","delete","renameCollection"};
    return commands.contains(command) || isMongoAccountCommand(command);
}

QString mongoDatabaseLookupCommand(const QString& name) {
    return QString("{\"listDatabases\":1,\"nameOnly\":true,\"filter\":{\"name\":%1}}").arg(jsonValue(name));
}
QStringList mongoCommandNames() {
    return {"aggregate", "collMod", "count", "create", "createIndexes", "dbStats", "delete", "distinct", "drop",
            "dropDatabase", "dropIndexes", "explain", "find", "insert", "listCollections", "listDatabases",
            "listIndexes", "ping", "update"};
}
QStringList mongoCommandOptions(const QString& command) {
    if (command == "find") return {"filter", "projection", "sort", "limit", "skip", "hint", "batchSize", "maxTimeMS"};
    if (command == "aggregate") return {"pipeline", "cursor", "allowDiskUse", "hint", "maxTimeMS"};
    if (command == "insert") return {"documents", "ordered", "writeConcern"};
    if (command == "update") return {"updates", "ordered", "writeConcern"};
    if (command == "delete") return {"deletes", "ordered", "writeConcern"};
    if (command == "createIndexes") return {"indexes", "commitQuorum", "writeConcern"};
    if (command == "dropIndexes" || command == "collMod") return {"index", "writeConcern"};
    if (command == "listCollections") return {"filter", "nameOnly", "authorizedCollections", "cursor"};
    if (command == "explain") return {"verbosity", "comment"};
    return {};
}
CatalogNode mongoIndexNode(const CatalogNode& collection, const QJsonObject& definition) {
    CatalogNode index;
    index.kind="index";
    index.expandable=false;
    index.name=definition.value("name").toString();
    index.database=collection.database;
    index.object=collection.object;
    const auto key=definition.value("key").toObject();
    const bool primary=index.name=="_id_" || (key.size()==1 && key.value("_id").toInt()==1) ||
                       definition.value("clustered").toBool();
    index.detail=primary ? QString("主键") : definition.value("unique").toBool() ? QString("唯一") : QString{};
    index.tableProperties["mongoPrimaryIndex"]=primary;
    index.tableProperties["mongoIndexHidden"]=definition.value("hidden").toBool();
    if (definition.contains("expireAfterSeconds"))
        index.tableProperties["mongoIndexTtl"]=definition.value("expireAfterSeconds").toVariant();
    return index;
}

QString mongoCatalogCommand(const QString& command, const QString& collection) {
    // MongoDB takes the first field as the command name. Encode the value separately.
    const auto quoted = jsonValue(collection);
    if (command == "find") return QString("{\"find\":%1,\"limit\":100}").arg(quoted);
    if (command == "listIndexes") return QString("{\"listIndexes\":%1}").arg(quoted);
    if (command == "listDatabases") return "{\"listDatabases\":1,\"nameOnly\":true}";
    if (command == "listCollections") return "{\"listCollections\":1,\"nameOnly\":true,\"authorizedCollections\":true}";
    if (command == "collectionInfo") return QString("{\"listCollections\":1,\"filter\":{\"name\":%1}}").arg(quoted);
    return "{\"ping\":1}";
}
QString mongoCommandDraft(const QString& command, const QString& collection, const QString& index, const QJsonObject& indexOptions) {
    const auto target = jsonValue(collection);
    if (command == "create") return QString("{\"create\": %1}").arg(target);
    if (command == "insert") return QString("{\n  \"insert\": %1,\n  \"documents\": [{}]\n}").arg(target);
    if (command == "createIndexes")
        return QString("{\n  \"createIndexes\": %1,\n  \"indexes\": [{\"key\": {\"field\": 1}, \"name\": \"field_1\"}]\n}").arg(target);
    if (command == "collMod") {
        auto options=indexOptions;
        options["name"]=index;
        return QString("{\n  \"collMod\": %1,\n  \"index\": %2\n}").arg(target,jsonValue(options));
    }
    if (command == "dropIndexes")
        return QString("{\"dropIndexes\": %1, \"index\": %2}").arg(target, jsonValue(index));
    if (command == "drop") return QString("{\"drop\": %1}").arg(target);
    return {};
}

namespace {
QString toShellExtendedJson(QString text) {
    // Convert Relaxed/Canonical BSON Extended JSON wrappers to familiar shell notation.
    static const QRegularExpression oidRe(R"re(\{\s*"\$oid"\s*:\s*"([^"]+)"\s*\})re");
    text.replace(oidRe, QStringLiteral("ObjectId(\"\\1\")"));
    static const QRegularExpression dateRe(R"re(\{\s*"\$date"\s*:\s*"([^"]+)"\s*\})re");
    text.replace(dateRe, QStringLiteral("ISODate(\"\\1\")"));
    static const QRegularExpression longRe(R"re(\{\s*"\$numberLong"\s*:\s*"([^"]+)"\s*\})re");
    text.replace(longRe, QStringLiteral("NumberLong(\"\\1\")"));
    static const QRegularExpression decimalRe(R"re(\{\s*"\$numberDecimal"\s*:\s*"([^"]+)"\s*\})re");
    text.replace(decimalRe, QStringLiteral("NumberDecimal(\"\\1\")"));
    return text;
}

QString relaxCanonicalValueText(const QJsonValue &val, bool canonical) {
    if (canonical && val.isDouble()) {
        const double d = val.toDouble();
        if (std::floor(d) == d && d >= -9007199254740991.0 && d <= 9007199254740991.0)
            return QStringLiteral("{\"$numberLong\":\"%1\"}").arg(static_cast<qint64>(d));
    }
    const QByteArray bytes = QJsonDocument(QJsonArray{val}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(bytes.mid(1, bytes.size() - 2));
}

QJsonValue normalizeForCanonical(const QJsonValue &value) {
    if (value.isObject()) {
        const QJsonObject obj = value.toObject();
        QJsonObject out;
        for (auto it = obj.begin(); it != obj.end(); ++it)
            out.insert(it.key(), normalizeForCanonical(it.value()));
        return out;
    }
    if (value.isArray()) {
        const QJsonArray arr = value.toArray();
        QJsonArray out;
        for (const auto &item : arr)
            out.append(normalizeForCanonical(item));
        return out;
    }
    if (value.isDouble()) {
        const double d = value.toDouble();
        if (std::floor(d) == d) {
            if (d >= -2147483648.0 && d <= 2147483647.0)
                return QJsonObject{{QStringLiteral("$numberInt"), QString::number(static_cast<qint64>(d))}};
            return QJsonObject{{QStringLiteral("$numberLong"), QString::number(static_cast<qint64>(d))}};
        }
        return QJsonObject{{QStringLiteral("$numberDouble"), QString::number(d, 'g', 17)}};
    }
    return value;
}
} // namespace

QString formatMongoResultJson(const QueryResult &result,
                              MongoJsonFormat format,
                              int maxBytes,
                              bool *truncated) {
    if (truncated)
        *truncated = false;
    if (result.columns.isEmpty() || result.rows.isEmpty())
        return QStringLiteral("[]");
    const int byteCap = qMax(256, maxBytes);
    QJsonArray docs;
    for (const auto &row : result.rows) {
        if (result.columns.size() == 1 && !row.isEmpty()) {
            const QVariant &cell = row.first();
            const QByteArray utf8 = cell.toString().toUtf8();
            QJsonParseError err{};
            const QJsonDocument parsed = QJsonDocument::fromJson(utf8, &err);
            if (err.error == QJsonParseError::NoError) {
                if (parsed.isObject()) {
                    docs.append(format == MongoJsonFormat::CanonicalIndented
                                    ? normalizeForCanonical(parsed.object()).toObject()
                                    : parsed.object());
                    continue;
                }
                if (parsed.isArray()) {
                    docs.append(format == MongoJsonFormat::CanonicalIndented
                                    ? normalizeForCanonical(parsed.array())
                                    : QJsonValue(parsed.array()));
                    continue;
                }
            }
        }
        QJsonObject obj;
        for (int c = 0; c < result.columns.size() && c < row.size(); ++c) {
            const QVariant &cell = row.at(c);
            QJsonValue val;
            if (!cell.isValid() || cell.isNull()) {
                val = QJsonValue(QJsonValue::Null);
            } else if (cell.userType() == QMetaType::QByteArray) {
                val = QString::fromLatin1(cell.toByteArray().toBase64());
            } else {
                const QString s = cell.toString();
                if ((s.startsWith(QLatin1Char('{')) || s.startsWith(QLatin1Char('[')))) {
                    QJsonParseError err{};
                    const QJsonDocument sub = QJsonDocument::fromJson(s.toUtf8(), &err);
                    if (err.error == QJsonParseError::NoError && (sub.isObject() || sub.isArray()))
                        val = sub.isObject() ? QJsonValue(sub.object()) : QJsonValue(sub.array());
                    else
                        val = QJsonValue::fromVariant(cell);
                } else {
                    val = QJsonValue::fromVariant(cell);
                }
            }
            if (format == MongoJsonFormat::CanonicalIndented)
                val = normalizeForCanonical(val);
            obj.insert(result.columns.at(c), val);
        }
        docs.append(obj);
    }

    QString out;
    if (format == MongoJsonFormat::Ndjson) {
        QStringList lines;
        lines.reserve(docs.size());
        for (const auto &docVal : docs) {
            if (docVal.isObject())
                lines << QString::fromUtf8(QJsonDocument(docVal.toObject()).toJson(QJsonDocument::Compact));
            else if (docVal.isArray())
                lines << QString::fromUtf8(QJsonDocument(docVal.toArray()).toJson(QJsonDocument::Compact));
            else
                lines << relaxCanonicalValueText(docVal, false);
        }
        out = lines.join(QLatin1Char('\n'));
    } else {
        const auto jsonMode = (format == MongoJsonFormat::RelaxedCompact)
            ? QJsonDocument::Compact : QJsonDocument::Indented;
        out = QString::fromUtf8(QJsonDocument(docs).toJson(jsonMode)).trimmed();
        if (format == MongoJsonFormat::ShellStyle)
            out = toShellExtendedJson(std::move(out));
    }

    QByteArray outBytes = out.toUtf8();
    if (outBytes.size() > byteCap) {
        if (truncated)
            *truncated = true;
        int end = byteCap;
        while (end > 0 && (static_cast<unsigned char>(outBytes.at(end)) & 0xC0) == 0x80)
            --end;
        out = QString::fromUtf8(outBytes.constData(), end) + QStringLiteral("\n... [JSON 预览已达上限]");
    }
    return out;
}

QueryResult flattenMongoResultTable(const QueryResult &result, int maxColumns) {
    if (result.columns.size() != 1 || result.columnTypes.value(0) != QLatin1String("Extended JSON") ||
        result.rows.isEmpty())
        return result;

    QVector<QJsonObject> parsedRows;
    parsedRows.reserve(result.rows.size());
    bool anyObject = false;
    bool hasId = false;
    QStringList discoveredKeys;
    QSet<QString> seenKeys;
    const int columnCap = qBound(1, maxColumns, 1024);

    for (const auto &row : result.rows) {
        if (row.isEmpty()) {
            parsedRows.push_back(QJsonObject{});
            continue;
        }
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(row.first().toString().toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            return result;
        }
        anyObject = true;
        const QJsonObject obj = doc.object();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (it.key() == QLatin1String("_id")) {
                hasId = true;
                continue;
            }
            if (!seenKeys.contains(it.key()) &&
                discoveredKeys.size() + (hasId ? 1 : 0) < columnCap) {
                seenKeys.insert(it.key());
                discoveredKeys.append(it.key());
            }
        }
        parsedRows.push_back(obj);
    }

    if (!anyObject)
        return result;

    QStringList fields;
    if (hasId)
        fields.append(QStringLiteral("_id"));
    fields.append(discoveredKeys);
    if (fields.isEmpty())
        return result;

    QueryResult flat;
    flat.title = result.title;
    flat.affectedRows = result.affectedRows;
    flat.truncated = result.truncated;
    flat.cellTruncated = result.cellTruncated;
    flat.elapsedMs = result.elapsedMs;
    flat.columns = fields;
    flat.columnTypes = QStringList(fields.size(), QStringLiteral("BSON"));
    flat.rows.reserve(parsedRows.size());

    for (const QJsonObject &obj : parsedRows) {
        QVector<QVariant> rowOut;
        rowOut.reserve(fields.size());
        for (const QString &key : fields) {
            const auto it = obj.constFind(key);
            if (it == obj.constEnd() || it.value().isNull() || it.value().isUndefined()) {
                rowOut.append(QVariant{});
            } else if (it.value().isObject()) {
                rowOut.append(QString::fromUtf8(
                    QJsonDocument(it.value().toObject()).toJson(QJsonDocument::Compact)));
            } else if (it.value().isArray()) {
                rowOut.append(QString::fromUtf8(
                    QJsonDocument(it.value().toArray()).toJson(QJsonDocument::Compact)));
            } else {
                rowOut.append(it.value().toVariant());
            }
        }
        flat.rows.append(std::move(rowOut));
    }
    return flat;
}

bool isValidMongoCollectionName(const QString& name) {
    if (name.isEmpty() || name.trimmed() != name)
        return false;
    const QByteArray utf8 = name.toUtf8();
    if (utf8.isEmpty() || utf8.size() > 255)
        return false;
    if (name.contains(QChar(0)) || name.contains(QLatin1Char('$')))
        return false;
    if (name.startsWith(QStringLiteral("system.")))
        return false;
    return true;
}

QJsonObject mongoListCollectionsCommand(bool nameOnly, bool excludeSystem) {
    QJsonObject cmd;
    cmd.insert(QStringLiteral("listCollections"), 1);
    if (nameOnly)
        cmd.insert(QStringLiteral("nameOnly"), true);
    if (excludeSystem) {
        cmd.insert(QStringLiteral("filter"),
                   QJsonObject{{QStringLiteral("name"),
                                QJsonObject{{QStringLiteral("$not"),
                                             QJsonObject{{QStringLiteral("$regex"), QStringLiteral("^system\\.")}}}}}});
    }
    return cmd;
}

MongoReplicaSetConfig parseMongoConnectionUri(const QString& uri) {
    MongoReplicaSetConfig cfg;
    QString trimmed = uri.trimmed();
    if (trimmed.startsWith(QStringLiteral("mongodb+srv://"), Qt::CaseInsensitive)) {
        cfg.srv = true;
        cfg.tls = true;
        trimmed = trimmed.mid(14);
    } else if (trimmed.startsWith(QStringLiteral("mongodb://"), Qt::CaseInsensitive)) {
        trimmed = trimmed.mid(10);
    } else {
        cfg.error = QStringLiteral("MongoDB URI 必须以 mongodb:// 或 mongodb+srv:// 开头");
        return cfg;
    }

    QString queryPart;
    const int qPos = trimmed.indexOf(QLatin1Char('?'));
    if (qPos >= 0) {
        queryPart = trimmed.mid(qPos + 1);
        trimmed = trimmed.left(qPos);
    }

    const int slashPos = trimmed.indexOf(QLatin1Char('/'));
    QString authority = slashPos >= 0 ? trimmed.left(slashPos) : trimmed;
    if (slashPos >= 0)
        cfg.database = QUrl::fromPercentEncoding(trimmed.mid(slashPos + 1).toUtf8()).trimmed();

    const int atPos = authority.lastIndexOf(QLatin1Char('@'));
    if (atPos >= 0) {
        const QString userInfo = authority.left(atPos);
        authority = authority.mid(atPos + 1);
        const int colonPos = userInfo.indexOf(QLatin1Char(':'));
        if (colonPos >= 0) {
            cfg.username = QUrl::fromPercentEncoding(userInfo.left(colonPos).toUtf8());
            if (!userInfo.mid(colonPos + 1).isEmpty())
                cfg.hadEmbeddedPassword = true;
        } else {
            cfg.username = QUrl::fromPercentEncoding(userInfo.toUtf8());
        }
    }

    for (const QString& hostEntry : authority.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString h = hostEntry.trimmed();
        if (!h.isEmpty())
            cfg.hosts.append(h);
    }
    if (cfg.hosts.isEmpty()) {
        cfg.error = QStringLiteral("MongoDB URI 缺少服务器主机地址");
        return cfg;
    }

    if (!queryPart.isEmpty()) {
        const QUrlQuery q(queryPart);
        cfg.replicaSet = q.queryItemValue(QStringLiteral("replicaSet"), QUrl::FullyDecoded).trimmed();
        cfg.authSource = q.queryItemValue(QStringLiteral("authSource"), QUrl::FullyDecoded).trimmed();
        const QString tlsVal = q.queryItemValue(QStringLiteral("tls")).isEmpty()
            ? q.queryItemValue(QStringLiteral("ssl"))
            : q.queryItemValue(QStringLiteral("tls"));
        if (tlsVal.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0 || tlsVal == QLatin1String("1"))
            cfg.tls = true;
    }
    return cfg;
}

QString buildMongoAuthQueryString(const MongoFormAuthOptions& options) {
    QUrlQuery query;
    const QString authSource = options.authSource.trimmed();
    if (!authSource.isEmpty())
        query.addQueryItem(QStringLiteral("authSource"), authSource);

    static const QSet<QString> kAllowedMechanisms{
        QStringLiteral("SCRAM-SHA-256"),
        QStringLiteral("SCRAM-SHA-1"),
        QStringLiteral("MONGODB-X509"),
        QStringLiteral("PLAIN"),
        QStringLiteral("GSSAPI"),
        QStringLiteral("MONGODB-AWS")
    };
    const QString mech = options.authMechanism.trimmed().toUpper();
    if (kAllowedMechanisms.contains(mech))
        query.addQueryItem(QStringLiteral("authMechanism"), mech);

    const QString rs = options.replicaSet.trimmed();
    if (!rs.isEmpty())
        query.addQueryItem(QStringLiteral("replicaSet"), rs);
    if (options.directConnection)
        query.addQueryItem(QStringLiteral("directConnection"), QStringLiteral("true"));
    if (options.tls)
        query.addQueryItem(QStringLiteral("tls"), QStringLiteral("true"));
    return query.toString(QUrl::FullyEncoded);
}
}
